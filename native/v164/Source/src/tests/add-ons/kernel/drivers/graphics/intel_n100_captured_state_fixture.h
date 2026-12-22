// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_CAPTURED_STATE_FIXTURE_H
#define INTEL_N100_CAPTURED_STATE_FIXTURE_H
struct CapturedBinding { uint64 address; size_t bytes; uint64 handle; };
struct CapturedWords { uint64 address; uint32 word; };
#endif
