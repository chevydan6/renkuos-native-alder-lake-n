// SPDX-License-Identifier: MIT
// Copyright © 2014 Intel Corporation
// Native integration Copyright (c) 2026 chevydan6
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/gt/intel_execlists_submission.c
// Ported-from-license: MIT
#ifndef NATIVE_GPU_RCS_ENGINE_H
#define NATIVE_GPU_RCS_ENGINE_H
#include "IntelN100ContextStatus.h"

namespace NativeGpu {
// Fixed Gen12LP RCS0 setup and ELSQ publication, adapted from Linux v6.6
// reset_csb_pointers(), enable_execlists()/enable_error_interrupt(), write_desc() and
// execlists_submit_ports(). No Linux scheduler/device objects are required.
//
// Offline-tested publication helper only, NOT complete RCS initialization or rendering.
// Caller establishes RCS ownership/reset, topology/RPCS, GT/engine/context WA,
// default-state bootstrap, PAT/MOCS/TLB/DMA admission and holds full forcewake.
// No constructor or descriptor grants permission to touch hardware.
// IO.safe must revalidate that same owner/device/power/memory contract. The
// HWSP is an already initialized, exclusively owned engine status page; it
// is distinct from the context image ppHWSP. Callbacks must return boundedly.
// IO.visible orders CPU request/context/table stores and establishes visibility
// for the selected mappings; a compiler barrier alone is not sufficient.
//
// This helper neither acquires ownership nor retires it. After any attempted
// register store, retain the HWSP/mappings and power on failure. In particular,
// loadAttempted is set BEFORE issuing LOAD, including ambiguous write failures.
// Published means only that LOAD was issued; it does not prove GPU completion.
// Serialize calls and retain this ledger through completion/reset/reboot.
class RcsEngine {
public:
	enum Stage : uint32_t { Empty, Initializing, Initialized, Publishing, Published, Failed };
	enum Error : uint32_t { None, InvalidInput, Unsafe, Clock, Deadline,
		ReadFailed, WriteFailed, VisibilityFailed, UnexpectedRegister };
	struct IO {
		void* context;
		uint64_t (*now)(void*);
		bool (*safe)(void*);
		bool (*read)(void*, uint32_t offset, uint32_t& value);
		bool (*write)(void*, uint32_t offset, uint32_t value);
		bool (*visible)(void*);
	};
	struct Report {
		Stage stage;
		Error error;
		uint32_t reads, writes, publicationWrites, lastOffset, lastValue;
		uint32_t attemptedOffset, attemptedValue, engineTouched, loadAttempted;
		uint64_t start, previous, deadline;
	};
	RcsEngine() : fReport(), fPublicationEpoch(0) {}
	const Report& LastReport() const { return fReport; }
	uint64_t PublicationEpoch() const { return fPublicationEpoch; }
	bool Initialize(const IO& io, uint32_t identity, uint32_t revision,
		uint64_t statusGgtt, uint64_t deadline, uint32_t initialCsb = 11)
	{
		if (fReport.stage != Empty) return false;
		if (!Valid(io) || identity != 0x46d18086 || revision != 0
			|| (statusGgtt & 4095) || statusGgtt > (1ULL << 32) - 4096 || initialCsb >= 12)
			return Fail(InvalidInput);
		fReport.stage = Initializing;
		fReport.start = fReport.previous = io.now(io.context);
		fReport.deadline = deadline;
		if (fReport.start == UINT64_MAX || deadline <= fReport.start
			|| deadline - fReport.start > 100000) return Fail(InvalidInput);
		uint32_t value;
		if (!Read(io, 0x203c, value)) return false; // RING_CTL, not active.
		if (value & 1) return Fail(UnexpectedRegister);
		if (!Read(io, 0x209c, value)) return false; // RING_MI_MODE idle.
		if (!(value & 0x200)) return Fail(UnexpectedRegister);
		if (!Visible(io)) return false;
		// First CSB cursor reset; HWSP memory must use this same initial index.
		const uint32_t cursor = initialCsb | (initialCsb << 8);
		if (!Store(io, 0x23a0, 0xffff0000 | cursor) || !Read(io, 0x23a0, value)) return false;
		if ((value & 0xffff) != cursor) return Fail(UnexpectedRegister);
		// HWSTAM then Gen11+ disable-legacy-mode, retaining reset's prefetch
		// disable bit. Clear STOP_RING only with the engine in execlists mode.
		if (!Store(io, 0x2098, UINT32_MAX)
			|| !Store(io, 0x229c, 0x00080008)
			|| !Store(io, 0x209c, 0x01000000)
			|| !Store(io, 0x2080, uint32_t(statusGgtt))
			|| !Read(io, 0x2080, value)) return false;
		if (value != statusGgtt) return Fail(UnexpectedRegister);
		// Polling owner has no IRQ integration. Unlike Linux's interrupt path,
		// keep engine error interrupts masked; errors must be polled by owner.
		if (!Store(io, 0x20b4, UINT32_MAX)
			|| !Store(io, 0x20b0, UINT32_MAX) // EIR W1C, same as Linux.
			|| !Read(io, 0x20b8, value)) return false; // ESR must be clear.
		if (value) return Fail(UnexpectedRegister);
		if (!Visible(io)
			|| !Store(io, 0x23a0, 0xffff0000 | cursor)
			|| !Read(io, 0x23a0, value)) return false;
		if ((value & 0xffff) != cursor) return Fail(UnexpectedRegister);
		fReport.stage = Initialized;
		return true;
	}
	// Owner calls only after CSB switch-away, ordered breadcrumb, visibility
	// and idle verification. This renews the software deadline, not hardware.
	bool Rearm(const IO& io, uint64_t deadline)
	{
		if (fReport.stage != Published || !Valid(io)) return false;
		uint64_t now = io.now(io.context);
		// Preserve the publication ledger if the clock regressed across rearm.
		if (now < fReport.previous) return Fail(Clock);
		if (now == UINT64_MAX || deadline <= now || deadline - now > 100000)
			return Fail(InvalidInput);
		fReport = {};
		fReport.stage = Initialized;
		fReport.start = fReport.previous = now;
		fReport.deadline = deadline;
		return Check(io);
	}
	// A failed publication can restore software readiness only when the
	// publication epoch advanced but no register store (including LOAD) was
	// attempted. The caller must separately prove the previously active context
	// remains idle and owner/DMA admission is still valid.
	bool RecoverAfterPreStoreFailure(const IO& io, uint64_t deadline)
	{
		if (fReport.stage != Failed || fPublicationEpoch == 0
			|| fReport.publicationWrites != 0 || fReport.loadAttempted != 0
			|| !Valid(io) || !io.safe(io.context))
			return false;
		const uint64_t now = io.now(io.context);
		if (now == UINT64_MAX || deadline <= now || deadline - now > 100000)
			return false;
		fReport = {};
		fReport.stage = Initialized;
		fReport.start = fReport.previous = now;
		fReport.deadline = deadline;
		return Check(io);
	}
	bool Publish(const IO& io, uint64_t descriptor)
	{
		if (fReport.stage != Initialized) return false;
		if (!Valid(io) || !DescriptorValid(descriptor))
			return Fail(InvalidInput);
		return PublishPorts(io, descriptor, 0);
	}
	// Publish one client context followed by a distinct owner-controlled retire
	// context. The owner must retain all client mappings until CSB switch-away,
	// retire-cookie readback, engine-idle and required TLB invalidation are proven.
	bool Publish(const IO& io, uint64_t clientDescriptor,
		uint64_t retirementDescriptor)
	{
		if (fReport.stage != Initialized) return false;
		if (!Valid(io) || !DescriptorValid(clientDescriptor)
			|| !DescriptorValid(retirementDescriptor)
			|| clientDescriptor == retirementDescriptor
			|| ((clientDescriptor >> 37) & 0x7ff)
				== ((retirementDescriptor >> 37) & 0x7ff)
			|| (clientDescriptor & 0xfffff000ULL)
				== (retirementDescriptor & 0xfffff000ULL))
			return Fail(InvalidInput);
		return PublishPorts(io, clientDescriptor, retirementDescriptor);
	}
private:
	static bool Valid(const IO& io)
	{ return io.now && io.safe && io.read && io.write && io.visible; }
	static bool DescriptorValid(uint64_t descriptor)
	{
		uint64_t expected = 0;
		return intel_n100_rcs_descriptor(0x46d18086, 0,
			descriptor & 0xfffff000ULL,
			uint32_t((descriptor >> 37) & 0x7ff), &expected)
			&& descriptor == expected;
	}
	bool PublishPorts(const IO& io, uint64_t port0, uint64_t port1)
	{
		if (fPublicationEpoch == UINT64_MAX)
			return Fail(InvalidInput);
		// Advance before the first publication store so every possibly visible
		// attempt invalidates proofs tied to an earlier request.
		++fPublicationEpoch;
		fReport.stage = Publishing;
		if (!Visible(io)) return false;
		// ELSQ contents persist after LOAD. Write port1 before port0, then LOAD.
		if (!Store(io, 0x2518, uint32_t(port1))
			|| !Store(io, 0x251c, uint32_t(port1 >> 32))
			|| !Store(io, 0x2510, uint32_t(port0))
			|| !Store(io, 0x2514, uint32_t(port0 >> 32))
			|| !Store(io, 0x2550, 1)) return false;
		fReport.stage = Published;
		return true;
	}
	bool Fail(Error error) { fReport.stage = Failed; fReport.error = error; return false; }
	bool Check(const IO& io)
	{
		uint64_t now = io.now(io.context);
		if (now == UINT64_MAX || now < fReport.previous) return Fail(Clock);
		fReport.previous = now;
		if (now >= fReport.deadline) return Fail(Deadline);
		if (!io.safe(io.context)) return Fail(Unsafe);
		now = io.now(io.context);
		if (now == UINT64_MAX || now < fReport.previous) return Fail(Clock);
		fReport.previous = now;
		return now < fReport.deadline || Fail(Deadline);
	}
	bool Read(const IO& io, uint32_t offset, uint32_t& value)
	{
		if (!Check(io)) return false;
		fReport.reads++;
		fReport.lastOffset = offset;
		if (!io.read(io.context, offset, value)) return Fail(ReadFailed);
		fReport.lastValue = value;
		if (value == UINT32_MAX) return Fail(ReadFailed);
		return Check(io);
	}
	bool Store(const IO& io, uint32_t offset, uint32_t value)
	{
		if (!Check(io)) return false;
		fReport.attemptedOffset = offset;
		fReport.attemptedValue = value;
		fReport.engineTouched = 1;
		if (offset == 0x2550) fReport.loadAttempted = 1;
		fReport.writes++;
		if (fReport.stage == Publishing)
			fReport.publicationWrites++;
		if (!io.write(io.context, offset, value)) return Fail(WriteFailed);
		return Check(io);
	}
	bool Visible(const IO& io)
	{
		if (!Check(io)) return false;
		if (!io.visible(io.context)) return Fail(VisibilityFailed);
		return Check(io);
	}
	RcsEngine(const RcsEngine&) = delete;
	RcsEngine& operator=(const RcsEngine&) = delete;
	Report fReport;
	uint64_t fPublicationEpoch;
};
}
#endif
