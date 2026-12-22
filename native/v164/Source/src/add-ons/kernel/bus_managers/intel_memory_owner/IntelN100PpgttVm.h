// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_PPGTT_VM_H
#define INTEL_N100_PPGTT_VM_H

#include "IntelN100Ppgtt.h"

#include <stdlib.h>
#include <string.h>

// Software-only 48-bit PPGTT address space for Gen12 4 KiB pages.
// This class does not pin buffer pages, publish a root, invalidate GPU TLBs,
// or wait for in-flight work. Callers must serialize it, keep mapped backing
// pinned, and prove the GPU is idle before unmapping or releasing its tables.
// CPU cache writeback, memory barriers, and PAT/MOCS programming are also
// caller responsibilities before hardware publication.
class IntelN100PpgttVm {
public:
	struct Page {
		uint64_t token;
		uint64_t* cpu;
		uint64_t dma;
	};

	struct Backend {
		void* context;
		bool (*retain)(void*);
		void (*release)(void*);
		bool (*allocate)(void*, Page&);
		bool (*free)(void*, uint64_t);
	};

	enum State { Empty, Ready, Retained, Ambiguous };

	IntelN100PpgttVm()
		: fBackend(), fTables(NULL), fRoot(NULL), fTableCount(0),
		  fState(Empty), fDirectoryCache(IntelN100DirectoryUncached)
	{
	}

	IntelN100PpgttVm(const IntelN100PpgttVm&) = delete;
	IntelN100PpgttVm& operator=(const IntelN100PpgttVm&) = delete;

	State CurrentState() const { return fState; }
	uint32_t PageTablePageCount() const { return fTableCount; }

	bool Initialize(const Backend& backend, IntelN100DirectoryCache cache)
	{
		if (fState != Empty || fTables != NULL || fTableCount != 0
			|| backend.retain == NULL || backend.release == NULL
			|| backend.allocate == NULL || backend.free == NULL
			|| (cache != IntelN100DirectoryCached
				&& cache != IntelN100DirectoryUncached))
			return false;

		Table* root = AllocateRecord();
		if (root == NULL)
			return false;
		if (!backend.retain(backend.context)) {
			free(root);
			return false;
		}

		fBackend = backend;
		fDirectoryCache = cache;
		fState = Retained;
		Page page = {};
		if (!fBackend.allocate(fBackend.context, page)) {
			if (HasDescriptor(page)) {
				root->page = page;
				root->level = 4;
				root->prefix = 0;
				root->linked = false;
				root->next = NULL;
				fTables = root;
				fTableCount = 1;
				fState = Ambiguous;
			} else {
				free(root);
				fBackend.release(fBackend.context);
				ResetBackend();
			}
			return false;
		}

		root->page = page;
		root->level = 4;
		root->prefix = 0;
		root->linked = true;
		root->next = NULL;
		fTables = root;
		fTableCount = 1;
		if (!ValidTablePage(page)) {
			fState = Ambiguous;
			return false;
		}

		memset(page.cpu, 0, 4096);
		fRoot = root;
		fState = Ready;
		return true;
	}

	bool Root(uint64_t& dma) const
	{
		if (fState != Ready || fRoot == NULL)
			return false;
		dma = fRoot->page.dma;
		return true;
	}

	// Revalidate every page-table allocation against the active DMA domain
	// before a future hardware context can reference the root.
	bool TablePagesAllowed(void* context,
		bool (*allowed)(void*, uint64_t)) const
	{
		if (fState != Ready || fRoot == NULL || allowed == NULL)
			return false;
		for (const Table* table = fTables; table != NULL;
			table = table->next) {
			if (!ValidTablePage(table->page)
				|| !allowed(context, table->page.dma))
				return false;
		}
		return true;
	}

	// Map is all-or-nothing for the requested PTE range. Existing mappings are
	// never overwritten, and missing directory pages are allocated before any
	// new directory or leaf entry is made visible in the software tree.
	bool MapPages(uint64_t gpuAddress, const Page* pages, size_t count,
		unsigned pat, bool writable)
	{
		uint64_t length;
		if (fState != Ready || pages == NULL || count == 0 || pat > 7
			|| count > UINT64_MAX / 4096)
			return false;
		length = (uint64_t)count * 4096;
		if (!intel_n100_ppgtt_range(gpuAddress, length))
			return false;

		for (size_t i = 0; i < count; ++i) {
			if (!ValidDataPage(pages[i], NULL))
				return false;
			uint64_t* entry = NULL;
			LeafResult result = FindLeaf(gpuAddress + (uint64_t)i * 4096,
				entry);
			if (result == LeafCorrupt) {
				fState = Ambiguous;
				return false;
			}
			if ((result == LeafFound || result == LeafHugeFound)
				&& *entry != 0)
				return false;
		}

		Table* pending = NULL;
		for (size_t i = 0; i < count; ++i) {
			if (!EnsurePath(gpuAddress + (uint64_t)i * 4096, pending)) {
				if (fState == Ambiguous)
					RetainPending(pending);
				else
				RollbackPending(pending);
				return false;
			}
		}

		if (PendingAliasesData(pending, pages, count)
			|| !PendingLinksValid(pending)) {
			RetainPending(pending);
			fState = Ambiguous;
			return false;
		}

		CommitPending(pending);
		if (!LinkPendingTables()) {
			fState = Ambiguous;
			return false;
		}

		for (size_t i = 0; i < count; ++i) {
			uint64_t* entry = NULL;
			if (FindLeaf(gpuAddress + (uint64_t)i * 4096, entry) != LeafFound
				|| !intel_n100_ppgtt_leaf(pages[i].dma, pat, writable, entry)) {
				fState = Ambiguous;
				return false;
			}
		}
		return true;
	}

	// Map driver-owned null VA with Gen12 2 MiB PDE leaves. The hardware
	// returns zeroes for reads and drops writes; this range has no RAM backing.
	// The caller must serialize the VM and keep the root unpublished or retired
	// while changing the table.
	bool MapNullRange(uint64_t gpuAddress, uint64_t length)
	{
		if (fState != Ready
			|| !intel_n100_ppgtt_null_range(gpuAddress, length))
			return false;

		const uint64_t pageCount = length >> 21;
		for (uint64_t i = 0; i < pageCount; ++i) {
			uint64_t* entry = NULL;
			const LeafResult result = FindPde(gpuAddress + (i << 21), entry);
			if (result == LeafCorrupt) {
				fState = Ambiguous;
				return false;
			}
			if (result == LeafFound && *entry != 0) {
				if ((*entry & (UINT64_C(1) << 7)) != 0)
					return false;
				const uint64_t prefix =
					(gpuAddress + (i << 21)) >> 21;
				Table* pageTable = FindTable(1, prefix);
				if (pageTable == NULL || !pageTable->linked
					|| (*entry & AddressMask()) != pageTable->page.dma
					|| (*entry & 1) == 0) {
					fState = Ambiguous;
					return false;
				}
				for (unsigned pte = 0; pte < 512; ++pte) {
					if (pageTable->page.cpu[pte] != 0)
						return false;
				}
			}
		}

		Table* pending = NULL;
		for (uint64_t i = 0; i < pageCount; ++i) {
			if (!EnsurePdePath(gpuAddress + (i << 21), pending)) {
				if (fState == Ambiguous)
					RetainPending(pending);
				else
					RollbackPending(pending);
				return false;
			}
		}

		if (!PendingLinksValid(pending)) {
			RetainPending(pending);
			fState = Ambiguous;
			return false;
		}
		CommitPending(pending);
		if (!LinkPendingTables()) {
			fState = Ambiguous;
			return false;
		}

		for (uint64_t i = 0; i < pageCount; ++i) {
			uint64_t* entry = NULL;
			const uint64_t address = gpuAddress + (i << 21);
			if (FindPde(address, entry) != LeafFound) {
				fState = Ambiguous;
				return false;
			}
			if (*entry != 0) {
				if ((*entry & (UINT64_C(1) << 7)) != 0) {
					fState = Ambiguous;
					return false;
				}
				Table* pageTable = FindTable(1, address >> 21);
				if (pageTable == NULL || !pageTable->linked
					|| (*entry & AddressMask()) != pageTable->page.dma
					|| (*entry & 1) == 0) {
					fState = Ambiguous;
					return false;
				}
				pageTable->linked = false;
				pageTable->suppressed = true;
			}
			*entry = intel_n100_ppgtt_null_pde_2m();
		}
		return true;
	}

	// The caller must first stop work, retire every root lease and invalidate
	// the GPU TLB. Only the exact null leaf encoding may be removed.
	bool UnmapNullRange(uint64_t gpuAddress, uint64_t length)
	{
		if (fState != Ready
			|| !intel_n100_ppgtt_null_range(gpuAddress, length))
			return false;

		const uint64_t pageCount = length >> 21;
		for (uint64_t i = 0; i < pageCount; ++i) {
			uint64_t* entry = NULL;
			const LeafResult result = FindPde(gpuAddress + (i << 21), entry);
			if (result == LeafCorrupt) {
				fState = Ambiguous;
				return false;
			}
			if (result != LeafFound
				|| *entry != intel_n100_ppgtt_null_pde_2m())
				return false;
		}

		for (uint64_t i = 0; i < pageCount; ++i) {
			uint64_t* entry = NULL;
			const uint64_t address = gpuAddress + (i << 21);
			FindPde(address, entry);
			Table* pageTable = FindTable(1, address >> 21);
			if (pageTable != NULL && pageTable->suppressed)
				pageTable->suppressed = false;
			*entry = 0;
		}
		return true;
	}

	// The caller must first stop work that can reference this range and perform
	// the required GPU page-table/TLB invalidation. Empty table pages are kept
	// until Release so they are never freed while hardware may cache a pointer.
	bool UnmapPages(uint64_t gpuAddress, size_t count)
	{
		uint64_t length;
		if (fState != Ready || count == 0 || count > UINT64_MAX / 4096)
			return false;
		length = (uint64_t)count * 4096;
		if (!intel_n100_ppgtt_range(gpuAddress, length))
			return false;

		for (size_t i = 0; i < count; ++i) {
			uint64_t* entry = NULL;
			LeafResult result = FindLeaf(gpuAddress + (uint64_t)i * 4096,
				entry);
			if (result == LeafCorrupt) {
				fState = Ambiguous;
				return false;
			}
			if (result != LeafFound || (*entry & 1) == 0)
				return false;
		}

		for (size_t i = 0; i < count; ++i) {
			uint64_t* entry = NULL;
			FindLeaf(gpuAddress + (uint64_t)i * 4096, entry);
			*entry = 0;
		}
		return true;
	}

	bool Translate(uint64_t gpuAddress, uint64_t& physicalAddress,
		bool& writable) const
	{
		uint64_t* entry = NULL;
		if (fState != Ready || gpuAddress >= (UINT64_C(1) << 48)
			|| FindLeaf(gpuAddress, entry) != LeafFound || (*entry & 1) == 0)
			return false;

		const uint64_t physical = (*entry & AddressMask())
			| (gpuAddress & 4095);
		const bool canWrite = (*entry & (UINT64_C(1) << 1)) != 0;
		physicalAddress = physical;
		writable = canWrite;
		return true;
	}

	// Legal only after the caller has unpublished the root, stopped all GPU
	// references, and completed invalidation. Failed page frees remain recorded
	// in Retained state so a later Release can retry without losing ownership.
	bool Release()
	{
		if (fState == Empty)
			return true;
		if (fState == Ambiguous)
			return false;

		bool complete = true;
		Table** link = &fTables;
		while (*link != NULL) {
			Table* table = *link;
			if (fBackend.free(fBackend.context, table->page.token)) {
				*link = table->next;
				free(table);
				--fTableCount;
			} else {
				complete = false;
				link = &table->next;
			}
		}
		if (!complete) {
			fState = Retained;
			return false;
		}

		fBackend.release(fBackend.context);
		ResetBackend();
		return true;
	}

private:
	struct Table {
		Page page;
		uint64_t prefix;
		uint8_t level;
		bool linked;
		bool suppressed;
		Table* next;
	};

	enum LeafResult { LeafMissing, LeafFound, LeafHugeFound, LeafCorrupt };

	static uint64_t AddressMask()
	{
		return (UINT64_C(1) << 39) - 4096;
	}

	static bool HasDescriptor(const Page& page)
	{
		return page.token != 0 || page.cpu != NULL || page.dma != 0;
	}

	static Table* AllocateRecord()
	{
		Table* table = (Table*)malloc(sizeof(Table));
		if (table != NULL)
			memset(table, 0, sizeof(*table));
		return table;
	}

	static bool ValidTablePage(const Page& page)
	{
		uintptr_t cpu = (uintptr_t)page.cpu;
		return page.token != 0 && cpu != 0 && (cpu & 4095) == 0
			&& cpu <= UINTPTR_MAX - 4095
			&& intel_n100_ppgtt_page(page.dma);
	}

	bool ValidDataPage(const Page& page, const Table* pending) const
	{
		if (!ValidTablePage(page))
			return false;
		for (const Table* table = fTables; table != NULL; table = table->next) {
			if (page.dma == table->page.dma || page.cpu == table->page.cpu)
				return false;
		}
		for (const Table* table = pending; table != NULL; table = table->next) {
			if (page.dma == table->page.dma || page.cpu == table->page.cpu)
				return false;
		}
		return true;
	}

	static Table* FindInList(Table* tables, uint8_t level, uint64_t prefix)
	{
		for (Table* table = tables; table != NULL; table = table->next) {
			if (table->level == level && table->prefix == prefix)
				return table;
		}
		return NULL;
	}

	Table* FindTable(uint8_t level, uint64_t prefix,
		Table* pending = NULL) const
	{
		Table* table = FindInList(fTables, level, prefix);
		return table != NULL ? table : FindInList(pending, level, prefix);
	}

	LeafResult FindLeaf(uint64_t address, uint64_t*& entry) const
	{
		uint16_t indices[4];
		if (!intel_n100_ppgtt_indices(address, indices) || fRoot == NULL)
			return LeafCorrupt;

		Table* table = fRoot;
		for (uint8_t level = 4; level > 1; --level) {
			const unsigned index = 4 - level;
			const uint64_t directory = table->page.cpu[indices[index]];
			if (directory == 0)
				return LeafMissing;
			if (level == 2 && (directory & (UINT64_C(1) << 7)) != 0) {
				entry = &table->page.cpu[indices[index]];
				return LeafHugeFound;
			}

			const uint8_t childLevel = level - 1;
			const uint64_t childPrefix = address >> (12 + 9 * childLevel);
			Table* child = FindTable(childLevel, childPrefix);
			if (child == NULL || !child->linked || (directory & 1) == 0
				|| (directory & AddressMask()) != child->page.dma)
				return LeafCorrupt;
			table = child;
		}

		entry = &table->page.cpu[indices[3]];
		return LeafFound;
	}

	LeafResult FindPde(uint64_t address, uint64_t*& entry) const
	{
		uint16_t indices[4];
		if (!intel_n100_ppgtt_indices(address, indices) || fRoot == NULL)
			return LeafCorrupt;

		Table* table = fRoot;
		for (uint8_t childLevel = 3; childLevel >= 2; --childLevel) {
			const unsigned parentIndex = 3 - childLevel;
			const uint64_t directory = table->page.cpu[indices[parentIndex]];
			if (directory == 0)
				return LeafMissing;
			if (childLevel == 3 && (directory & (UINT64_C(1) << 7)) != 0)
				return LeafCorrupt;

			const uint64_t childPrefix = address >> (12 + 9 * childLevel);
			Table* child = FindTable(childLevel, childPrefix);
			if (child == NULL || !child->linked || (directory & 1) == 0
				|| (directory & AddressMask()) != child->page.dma)
				return LeafCorrupt;
			table = child;
		}

		entry = &table->page.cpu[indices[2]];
		return LeafFound;
	}

	bool EnsurePdePath(uint64_t address, Table*& pending)
	{
		uint16_t indices[4];
		if (!intel_n100_ppgtt_indices(address, indices))
			return false;

		Table* parent = fRoot;
		for (uint8_t childLevel = 3; childLevel >= 2; --childLevel) {
			const uint64_t childPrefix = address >> (12 + 9 * childLevel);
			const unsigned parentIndex = 3 - childLevel;
			Table* child = FindTable(childLevel, childPrefix, pending);
			const uint64_t existing = parent->page.cpu[indices[parentIndex]];
			if (child != NULL) {
				if ((child->linked && (existing == 0
						|| (existing & AddressMask()) != child->page.dma
						|| (existing & 1) == 0))
					|| (!child->linked && existing != 0)) {
					fState = Ambiguous;
					return false;
				}
			} else {
				if (existing != 0) {
					fState = Ambiguous;
					return false;
				}
				if (!AllocatePendingTable(childLevel, childPrefix, pending))
					return false;
				child = FindTable(childLevel, childPrefix, pending);
				if (child == NULL)
					return false;
			}
			parent = child;
		}
		return true;
	}

	bool EnsurePath(uint64_t address, Table*& pending)
	{
		uint16_t indices[4];
		if (!intel_n100_ppgtt_indices(address, indices))
			return false;

		Table* parent = fRoot;
		for (uint8_t childLevel = 3; childLevel > 0; --childLevel) {
			const uint64_t childPrefix = address >> (12 + 9 * childLevel);
			const unsigned parentIndex = 3 - childLevel;
			Table* child = FindTable(childLevel, childPrefix, pending);
			const uint64_t existing = parent->page.cpu[indices[parentIndex]];
			if (child != NULL) {
				if ((child->linked && (existing == 0
						|| (existing & AddressMask()) != child->page.dma
						|| (existing & 1) == 0))
					|| (!child->linked && existing != 0)) {
					fState = Ambiguous;
					return false;
				}
			} else {
				if (existing != 0) {
					fState = Ambiguous;
					return false;
				}
				if (!AllocatePendingTable(childLevel, childPrefix, pending))
					return false;
				child = FindTable(childLevel, childPrefix, pending);
				if (child == NULL)
					return false;
			}
			parent = child;
		}
		return true;
	}

	bool AllocatePendingTable(uint8_t level, uint64_t prefix,
		Table*& pending)
	{
		Table* table = AllocateRecord();
		if (table == NULL)
			return false;
		Page page = {};
		if (!fBackend.allocate(fBackend.context, page)) {
			if (HasDescriptor(page)) {
				table->page = page;
				table->level = level;
				table->prefix = prefix;
				table->next = fTables;
				fTables = table;
				++fTableCount;
				fState = Ambiguous;
			} else
				free(table);
			return false;
		}

		table->page = page;
		table->level = level;
		table->prefix = prefix;
		table->linked = false;
		if (!ValidTablePage(page) || !UniqueTablePage(page, pending)) {
			table->next = fTables;
			fTables = table;
			++fTableCount;
			fState = Ambiguous;
			return false;
		}
		memset(page.cpu, 0, 4096);
		table->next = pending;
		pending = table;
		return true;
	}

	bool UniqueTablePage(const Page& page, const Table* pending) const
	{
		for (const Table* table = fTables; table != NULL; table = table->next) {
			if (page.token == table->page.token || page.cpu == table->page.cpu
				|| page.dma == table->page.dma)
				return false;
		}
		for (const Table* table = pending; table != NULL; table = table->next) {
			if (page.token == table->page.token || page.cpu == table->page.cpu
				|| page.dma == table->page.dma)
				return false;
		}
		return true;
	}

	bool PendingAliasesData(const Table* pending, const Page* pages,
		size_t count) const
	{
		for (const Table* table = pending; table != NULL; table = table->next) {
			for (size_t i = 0; i < count; ++i) {
				if (pages[i].dma == table->page.dma
					|| pages[i].cpu == table->page.cpu)
					return true;
			}
		}
		return false;
	}

	bool PendingLinksValid(const Table* pending) const
	{
		for (const Table* table = pending; table != NULL; table = table->next) {
			Table* parent = FindTable(table->level + 1, table->prefix >> 9,
				(Table*)pending);
			uint64_t entry = 0;
			if (parent == NULL || parent->page.cpu[table->prefix & 0x1ff] != 0
				|| !intel_n100_ppgtt_directory(table->page.dma,
					fDirectoryCache, &entry))
				return false;
		}
		return true;
	}

	void CommitPending(Table*& pending)
	{
		while (pending != NULL) {
			Table* table = pending;
			pending = table->next;
			table->next = fTables;
			fTables = table;
			++fTableCount;
		}
	}

	bool LinkPendingTables()
	{
		for (int level = 3; level > 0; --level) {
			for (Table* table = fTables; table != NULL; table = table->next) {
				if (table->linked || table->suppressed
					|| table->level != level)
					continue;
				Table* parent = FindTable(table->level + 1,
					table->prefix >> 9);
				uint64_t entry = 0;
				if (parent == NULL
					|| !intel_n100_ppgtt_directory(table->page.dma,
						fDirectoryCache, &entry))
					return false;
				const unsigned index = table->prefix & 0x1ff;
				if (parent->page.cpu[index] != 0)
					return false;
				parent->page.cpu[index] = entry;
				table->linked = true;
			}
		}
		return true;
	}

	void RollbackPending(Table*& pending)
	{
		bool retained = false;
		while (pending != NULL) {
			Table* table = pending;
			pending = table->next;
			if (fBackend.free(fBackend.context, table->page.token))
				free(table);
			else {
				table->next = fTables;
				fTables = table;
				++fTableCount;
				retained = true;
			}
		}
		if (retained)
			fState = Retained;
	}

	void RetainPending(Table*& pending)
	{
		while (pending != NULL) {
			Table* table = pending;
			pending = table->next;
			table->next = fTables;
			fTables = table;
			++fTableCount;
		}
	}

	void ResetBackend()
	{
		fBackend = {};
		fTables = NULL;
		fRoot = NULL;
		fTableCount = 0;
		fState = Empty;
		fDirectoryCache = IntelN100DirectoryUncached;
	}

	Backend fBackend;
	Table* fTables;
	Table* fRoot;
	uint32_t fTableCount;
	State fState;
	IntelN100DirectoryCache fDirectoryCache;
};

#endif
