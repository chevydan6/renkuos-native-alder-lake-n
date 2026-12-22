// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <initializer_list>

#include <render/RcsHardwareProfile.h>

using ProfileBuilder = NativeGpu::RcsHardwareProfile;

int
main()
{
	ProfileBuilder::Snapshot snapshot = {};
	snapshot.identity = UINT32_C(0x46d18086);
	snapshot.revision = 0;
	snapshot.sliceEnable = 1;
	snapshot.geometryDssEnable = 1;
	snapshot.euDisable = 0;
	snapshot.vcsMask = 0;
	snapshot.mirrorFuse3 = 0;

	ProfileBuilder::Profile profile = {};
	assert(ProfileBuilder::Build(snapshot, profile));
	assert(profile.contextCount == 5);
	assert(!ProfileBuilder::HasScopedOperation(profile, 0x20d8,
		ProfileBuilder::Context));
	ProfileBuilder::Profile anvQueueProfile = {};
	assert(ProfileBuilder::BuildGfx120AnvQueueProfile(profile,
		anvQueueProfile));
	assert(anvQueueProfile.contextCount == 9);
	assert(ProfileBuilder::HasScopedOperation(profile, 0x2580,
		ProfileBuilder::Context));
	assert(!ProfileBuilder::HasScopedOperation(profile, 0x20d8,
		ProfileBuilder::Context));
	assert(ProfileBuilder::HasScopedOperation(anvQueueProfile, 0x20d8,
		ProfileBuilder::Context));
	assert(ProfileBuilder::HasScopedOperation(profile, 0x6604,
		ProfileBuilder::Context));
	assert(ProfileBuilder::HasScopedOperation(profile, 0xe18c,
		ProfileBuilder::Engine | ProfileBuilder::SharedRender));
	assert(!ProfileBuilder::HasScopedOperation(profile, 0x2580,
		ProfileBuilder::Engine));
	const uint32_t uncovered[] = {0x7010, 0x2090, 0xb134, 0x20d8, 0x2668, 0x266c};
	for (size_t i = 0; i < sizeof(uncovered) / sizeof(uncovered[0]); ++i) {
		assert(!ProfileBuilder::HasScopedOperation(profile, uncovered[i],
			ProfileBuilder::Context));
		assert(!ProfileBuilder::HasScopedOperation(profile, uncovered[i],
			ProfileBuilder::Engine));
	}
	for (uint32_t reg : {UINT32_C(0x7010), UINT32_C(0x2090),
			UINT32_C(0xb134)}) {
		assert(ProfileBuilder::HasScopedOperation(anvQueueProfile, reg,
			ProfileBuilder::Context));
		assert(!ProfileBuilder::HasScopedOperation(anvQueueProfile, reg,
			ProfileBuilder::Engine));
	}
	profile.contextCount = 10;
	assert(!ProfileBuilder::HasScopedOperation(profile, 0x2580,
		ProfileBuilder::Context));
	ProfileBuilder::Profile rejected = {};
	assert(!ProfileBuilder::BuildGfx120AnvQueueProfile(profile, rejected));

	// The queue profile allocates 32 URB ways. The stream analyzer's 512 KiB
	// limit is safe only with the four live ADL-N L3 banks (4 KiB per way and
	// bank); a partially fused bank topology must not enter this profile.
	snapshot.mirrorFuse3 = 1;
	ProfileBuilder::Profile reducedBankProfile = {};
	assert(!ProfileBuilder::Build(snapshot, reducedBankProfile));
	return 0;
}
