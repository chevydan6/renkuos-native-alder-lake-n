// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100PpgttTree.h"
#include "RcsQueueBank.h"

namespace NativeGpu {

// The active retire descriptor may remain resident after the client exits.
// Give it its own sealed root with one batch and one cookie per context
// bank. No page from a client VM is bound here. The store stays resident
// for the lifetime of the queue pool, including failed publications.
class RcsRetirementStore {
public:
	struct View {
		uint64_t root, batchGpu, cookieGpu;
		uint32_t* batch;
		uint32_t* cookie;
	};

	bool Initialize(const IntelN100PpgttTree::Backend& backend)
	{
		return fTree.Build(backend, kWindow, 2 * RcsQueueBank::kCount,
				3, 3, IntelN100DirectoryUncached)
			&& fTree.SealBindings();
	}

	bool Lookup(unsigned bank, View& view) const
	{
		view = {};
		uint64_t root;
		IntelN100PpgttTree::Page batch, cookie;
		if (bank >= RcsQueueBank::kCount || !fTree.BindingsSealed()
			|| !fTree.Root(root) || !root || !fTree.Describe(8 + bank * 2, batch)
			|| !fTree.Describe(9 + bank * 2, cookie) || !batch.token || !cookie.token)
			return false;
		const uint64_t gpu = kWindow + bank * 8192;
		view = {root, gpu, gpu + 4096, reinterpret_cast<uint32_t*>(batch.cpu),
			reinterpret_cast<uint32_t*>(cookie.cpu)};
		return true;
	}

private:
	enum { kWindow = 0x200000 };
	IntelN100PpgttTree fTree;
};

}
