#ifndef INTEL_N100_RCS_QUEUE_BANK_H
#define INTEL_N100_RCS_QUEUE_BANK_H

#include <stdint.h>

namespace NativeGpu {
namespace RcsQueueBank {

static const unsigned kCount = 2;
static const int kNone = -1;

inline unsigned Inactive(int active)
{
	return active == 0 ? 1 : 0;
}

inline bool CanPromote(int active, unsigned candidate)
{
	return candidate < kCount && (active == kNone
		|| (active >= 0 && active < (int)kCount
			&& candidate != (unsigned)active));
}

inline bool AllowsStandaloneRequest(int active, bool probe)
{
	return probe || active == kNone;
}

inline bool ResetAfterQuiescence(bool proven, int& active, uint32_t& priorTag)
{
	if (!proven)
		return false;
	active = kNone;
	priorTag = 0;
	return true;
}

inline bool InitialAwayTag(uint32_t priorTag, uint32_t bootstrapTag,
	uint32_t& output)
{
	output = priorTag != 0 ? priorTag : bootstrapTag;
	return output <= 0x7ff;
}

} // namespace RcsQueueBank
} // namespace NativeGpu

#endif
