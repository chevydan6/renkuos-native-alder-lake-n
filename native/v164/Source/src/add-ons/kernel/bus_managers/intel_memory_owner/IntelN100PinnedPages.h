// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_PINNED_PAGES_H
#define INTEL_N100_PINNED_PAGES_H

#include "IntelN100PpgttVm.h"

#include <stdlib.h>
#include <string.h>

// Owns a contiguous CPU range's device pins and exposes its physical pages to
// the software PPGTT builder. It does not bind, publish or invalidate a VM.
// Callers serialize access and may release pins only after GPU retirement and
// required TLB invalidation. Cache writeback, barriers and PAT/MOCS setup stay
// with the eventual hardware publication path.
class IntelN100PinnedPages {
public:
	struct Backend {
		void* context;
		// Failure acquires no pin. A false unpin result must leave that pin
		// owned and retryable. deviceWrote requires dirty/accessed VM state
		// updates before the pin is released.
		bool (*pin)(void*, void*, uint64_t&);
		bool (*unpin)(void*, void*, uint64_t, bool deviceWrote);
		void* validationContext;
		bool (*validatePage)(void*, uint64_t physical);
	};

	enum State { Empty, Ready, Retained };

	IntelN100PinnedPages()
		: fBackend(), fPages(NULL), fPinned(NULL), fCount(0), fState(Empty),
		  fDeviceWrote(false)
	{
	}

	IntelN100PinnedPages(const IntelN100PinnedPages&) = delete;
	IntelN100PinnedPages& operator=(const IntelN100PinnedPages&) = delete;

	State CurrentState() const { return fState; }
	size_t Count() const { return fCount; }
	const IntelN100PpgttVm::Page* Pages() const
	{
		return fState == Ready ? fPages : NULL;
	}

	// PinRange is all-or-nothing unless the backend cannot undo a pin. In that
	// case it enters Retained and Release() retries the remaining unpins.
	bool PinRange(void* address, size_t length, const Backend& backend)
	{
		if (fState != Empty || fPages != NULL || fPinned != NULL || fCount != 0
			|| address == NULL || length == 0 || (length & 4095) != 0
			|| ((uintptr_t)address & 4095) != 0 || backend.pin == NULL
			|| backend.unpin == NULL || backend.validatePage == NULL)
			return false;

		const uintptr_t base = (uintptr_t)address;
		if (length - 1 > UINTPTR_MAX - base)
			return false;
		const size_t count = length / 4096;
		if (count > SIZE_MAX / sizeof(*fPages)
			|| count > SIZE_MAX / sizeof(*fPinned))
			return false;

		IntelN100PpgttVm::Page* pages = (IntelN100PpgttVm::Page*)
			malloc(count * sizeof(*pages));
		bool* pinned = (bool*)calloc(count, sizeof(*pinned));
		if (pages == NULL || pinned == NULL) {
			free(pages);
			free(pinned);
			return false;
		}

		fBackend = backend;
		fPages = pages;
		fPinned = pinned;
		fCount = count;
		fState = Retained;
		fDeviceWrote = false;
		memset(fPages, 0, count * sizeof(*fPages));
		for (size_t i = 0; i < count; ++i) {
			uintptr_t pageAddress = base + i * 4096;
			fPages[i].token = (uint64_t)pageAddress + 1;
			fPages[i].cpu = (uint64_t*)pageAddress;
			uint64_t physical = 0;
			if (!fBackend.pin(fBackend.context, (void*)pageAddress, physical)) {
				UnpinTracked(false);
				return false;
			}
			fPinned[i] = true;
			fPages[i].dma = physical;
			if (!intel_n100_ppgtt_page(physical)
				|| !fBackend.validatePage(fBackend.validationContext,
					physical)) {
				UnpinTracked(false);
				return false;
			}
		}
		fState = Ready;
		return true;
	}

	// The caller must already have removed every mapping and retired all work
	// that could reference these pages before calling Release().
	bool Release(bool deviceWrote = false)
	{
		if (fState == Empty)
			return true;
		fDeviceWrote = fDeviceWrote || deviceWrote;
		UnpinTracked(fDeviceWrote);
		return fState == Empty;
	}

private:
	void UnpinTracked(bool deviceWrote)
	{
		bool retained = false;
		for (size_t i = fCount; i > 0; --i) {
			const size_t index = i - 1;
			if (!fPinned[index])
				continue;
			if (fBackend.unpin(fBackend.context, fPages[index].cpu,
					fPages[index].dma, deviceWrote))
				fPinned[index] = false;
			else
				retained = true;
		}
		if (retained) {
			fState = Retained;
			return;
		}

		free(fPages);
		free(fPinned);
		fPages = NULL;
		fPinned = NULL;
		fCount = 0;
		fBackend = {};
		fState = Empty;
		fDeviceWrote = false;
	}

	Backend fBackend;
	IntelN100PpgttVm::Page* fPages;
	bool* fPinned;
	size_t fCount;
	State fState;
	bool fDeviceWrote;
};

#endif
