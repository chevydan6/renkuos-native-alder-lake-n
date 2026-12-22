// SPDX-License-Identifier: MIT
#pragma once

// Context startup is independent of how the owner retains writeback
// destinations. The paired frame has D32 clears and VS/PS push packets.
struct RenderQueueStartup {
	bool depth;
	bool push;

	template<class Completion>
	static RenderQueueStartup ForRetained(const Completion& completion)
	{
		const bool frame = completion.HasPreparedFrame();
		return {frame, frame};
	}

	// The validated path and its retained completion must agree. In
	// particular a cancelled or armed frame must not look like an upload
	// merely because HasPreparedFrame() is false after preparation.
	template<class Completion>
	static bool SelectRetained(const Completion& completion, bool expectedFrame,
		RenderQueueStartup& out)
	{
		out = {};
		if (completion.CurrentStage() != Completion::Prepared
			|| completion.HasPreparedFrame() != expectedFrame)
			return false;
		out = ForRetained(completion);
		return true;
	}

	template<class Input>
	void Apply(Input& input) const
	{
		input.initializeDepthState = depth;
		input.allocatePushConstants = push;
	}
};
