// SPDX-License-Identifier: MIT
#ifndef RCS_PRIVATE_QUEUE_BOOTSTRAP_H
#define RCS_PRIVATE_QUEUE_BOOTSTRAP_H

#include <stddef.h>

#include "IntelN100ContextStatus.h"
#include "../RequestImage.h"

namespace NativeGpu {

class RcsPrivateQueueBootstrap {
public:
	enum State {
		Ready,
		Cold,
		Reject
	};
	static const uint32_t kIdleContextTag = 0x7ff;

	// The first bootstrap follows sequence zero. After confirmed quiescence the
	// previous sequence is retained and a fresh completion cookie is required.
	static uint32_t NextSequence(uint32_t resetSequence, uint32_t current)
	{
		if (current != resetSequence || current == UINT32_MAX)
			return 0;
		uint32_t next = current + 1;
		return next == kPoison ? next + 1 : next;
	}

	static uint32_t ContextTag(uint32_t sequence)
	{
		return sequence ? 1 + (sequence - 1) % 0x7fe : 0;
	}

	struct IO {
		void* context;
		State (*state)(void*);
		bool (*bootstrap)(void*);
		bool (*prepareClient)(void*);
		bool (*submit)(void*);
	};

	// The cold worker resets and publishes the trusted context before polling.
	// Leave the client its 20 ms CSB wait plus 10 ms for the remaining work.
	// Both phases run under the same absolute owner/forcewake deadline.
	static bool
	ColdDeadline(uint64_t now, uint64_t deadline, uint64_t& bootstrapDeadline)
	{
		if (deadline <= now || deadline - now < 80000)
			return false;
		bootstrapDeadline = deadline - 30000;
		return true;
	}

	static bool
	Completed(const IntelN100ContextStatus::Report& events, uint32_t tag)
	{
		if (events.state != IntelN100ContextStatus::SwitchedAway
			|| events.accepted != 2 || events.tag != tag)
			return false;
		const IntelN100CsbEvent completion = intel_n100_csb_decode(events.raw[1]);
		return completion.awayTag == tag && completion.toTag == kIdleContextTag;
	}

	static bool
	Run(const IO& io)
	{
		if (io.context == NULL || io.state == NULL || io.bootstrap == NULL
			|| io.prepareClient == NULL || io.submit == NULL)
			return false;

		const State state = io.state(io.context);
		if (state != Ready && (state != Cold || !io.bootstrap(io.context)
				|| io.state(io.context) != Ready))
			return false;
		return io.prepareClient(io.context) && io.submit(io.context);
	}
};

} // namespace NativeGpu

#endif // RCS_PRIVATE_QUEUE_BOOTSTRAP_H
