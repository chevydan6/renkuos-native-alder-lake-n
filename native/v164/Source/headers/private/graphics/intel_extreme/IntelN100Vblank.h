// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_VBLANK_H
#define INTEL_N100_VBLANK_H

#include <stdint.h>


// One logical screen exposes one retrace semaphore. Drive it from one clock,
// even when the firmware leaves several display pipes scanning out.
struct IntelN100Vblank {
	enum {
		kPipeA = 1 << 0,
		kPipeB = 1 << 1,
		kPipeC = 1 << 2
	};

	uint64_t seen[3];
	uint64_t accepted[3];
	uint64_t switches;
	unsigned source; // zero until selected, then A=1, B=2 or C=3
	uint8_t alternate[3];
	uint8_t bObservations;
	bool interveningTick;

	// One mask of confirmed vblank identities per display interrupt. Return
	// true for a tick of the logical screen, even if nobody is waiting.
	bool Observe(unsigned mask)
	{
		unsigned next = 0;
		for (unsigned i = 0; i < 3; i++) {
			if ((mask & (1u << i)) == 0)
				continue;
			seen[i]++;
			if (source == i + 1) {
				// Preserve the incumbent on ordinary fallback ties.
				next = source;
			} else {
				// Two almost equal clocks can drift past one another, giving
				// two alternate ticks between selected ticks. Require three
				// from one pipe to take over (about 50 ms at 60 Hz).
				alternate[i]++;
				if (next == 0 && (source == 0 || alternate[i] == 3))
					next = i + 1;
			}
		}

		// In the private N100 clone trial pipe B feeds HDMI. Follow a real
		// B tick at startup, or qualify three while the incumbent stays
		// live. Never add together isolated B events across two ticks of
		// the incumbent. A handoff may give one short A-to-B interval.
		if ((mask & kPipeB) != 0) {
			interveningTick = false;
			if (source == 0 || source == 2 || ++bObservations == 3)
				next = 2;
		} else if (next != 0 && bObservations != 0) {
			if (interveningTick)
				bObservations = 0;
			interveningTick = bObservations != 0;
		}

		if (next == 0)
			return false;
		if (next != source) {
			bObservations = 0;
			interveningTick = false;
		}
		if (source != 0 && next != source)
			switches++;
		source = next;
		accepted[source - 1]++;
		alternate[0] = alternate[1] = alternate[2] = 0;
		return true;
	}
};


#endif // INTEL_N100_VBLANK_H
