// SPDX-License-Identifier: MIT
#include <assert.h>

#include "IntelVtdObservation.h"

static void
TestDirectDmaRequiresEveryUnitDisabled()
{
	assert(intel_vtd_status_translation(0) == IntelVtdDisabled);
	assert(intel_vtd_status_translation(UINT32_C(1) << 31)
		== IntelVtdEnabled);
	assert(intel_vtd_status_translation(UINT32_MAX) == IntelVtdUnknown);

	const IntelVtdTranslation disabled[] = {
		IntelVtdDisabled, IntelVtdDisabled
	};
	assert(intel_vtd_all_disabled(disabled, 2));

	const IntelVtdTranslation enabled[] = {
		IntelVtdDisabled, IntelVtdEnabled
	};
	assert(!intel_vtd_all_disabled(enabled, 2));

	const IntelVtdTranslation unknown[] = {
		IntelVtdDisabled, IntelVtdUnknown
	};
	assert(!intel_vtd_all_disabled(unknown, 2));
	assert(!intel_vtd_all_disabled(disabled, 0));
	assert(!intel_vtd_all_disabled(0, 2));
	assert(!intel_vtd_all_disabled(disabled, kIntelVtdMaximumUnits + 1));
}


int
main()
{
	TestDirectDmaRequiresEveryUnitDisabled();
	return 0;
}
