// SPDX-License-Identifier: MIT
// Copyright © 2014 Intel Corporation
// Native adaptation Copyright (c) 2026 chevydan6
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/intel_step.c
// Ported-from-license: MIT
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/i915_pci.c
// Ported-from-license: MIT
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/gt/intel_sseu.c
// Ported-from-license: MIT
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/gt/intel_gt_mcr.c
// Ported-from-license: MIT
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/gt/intel_workarounds.c
// Ported-from-license: MIT
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/gt/intel_mocs.c
// Ported-from-license: MIT
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/gt/intel_gt_regs.h
// Ported-from-license: MIT
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/gt/intel_engine_regs.h
// Ported-from-license: MIT
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/i915_reg.h
// Ported-from-license: MIT
#ifndef NATIVE_GPU_RCS_HARDWARE_PROFILE_H
#define NATIVE_GPU_RCS_HARDWARE_PROFILE_H
#include <stdint.h>
namespace NativeGpu {
// Linux v6.6 ADL-P_N A0 topology/workaround selection. The separate GFX120
// queue-profile builder below adds Mesa's ANV-only context mode. No IO,
// ownership or readiness grant.
class RcsHardwareProfile {
public:
 enum Step { A0, D0 };
 enum Kind { Masked16, ReadModifyWrite, WriteOnly, McrMasked16, McrReadModifyWrite };
 enum Scope { Context=1, Engine=2, SharedRender=4, SharedGt=8 };
 static constexpr unsigned kMaxContextOperations = 9;
 struct Operation {
  uint32_t offset, clear, set, readMask;
  Kind kind;
  unsigned scope; // flags: merged engine/shared-render entries retain both.
 };
 struct Snapshot {
  uint32_t identity, revision;
  uint32_t sliceEnable;       // MMIO 0x9138, low 8 bits defined
  uint32_t geometryDssEnable; // MMIO 0x913c; six DSS slots
  uint32_t euDisable;         // MMIO 0x9134, low 8: one fuse per EU pair
  uint32_t vcsMask;           // already discovered/admitted VCS instances 0/2
  uint32_t mirrorFuse3;       // MMIO 0x9118, low 4 L3 bank-disable fuses
 };
 struct Profile {
  uint32_t sliceMask, dssMask, euMask, euCount, dssCount, rpcs, steeringDss;
  uint32_t l3BankMask, l3SteeringBank;
  bool defaultSteeringL3Valid;
  Step graphicsStep, mediaStep, displayStep;
  bool slicePowerGating, dssPowerGating, euPowerGating;
  unsigned contextCount, engineCount, gtCount;
  Operation context[kMaxContextOperations], engine[9], gt[5];
 };
 // Mesa 26.3 GFX120 queue setup programs these CS_CHICKEN1 fields with
 // MI_LOAD_REGISTER_IMM. GenXML defines the value and mask bits; Linux v6.6
 // documents CS_CHICKEN1 as saved/restored per context. Keep these masked
 // fields in the owner restore value alongside the Gen12 media preemption WA.
 static uint32_t Gfx120AnvCsChicken1ContextValue()
 {
  const uint32_t replayModeMidCommandBuffer = 0;
  const uint32_t replayModeMask = UINT32_C(1) << 16;
  const uint32_t mediaPreemptionThreadGroup = UINT32_C(1) << 1;
  const uint32_t mediaPreemptionMask = UINT32_C(3) << 17;
  const uint32_t disablePrimitivePreemption = UINT32_C(1) << 10;
  const uint32_t disablePrimitivePreemptionMask = UINT32_C(1) << 26;
  return replayModeMidCommandBuffer | replayModeMask
   | mediaPreemptionThreadGroup | mediaPreemptionMask
   | disablePrimitivePreemption | disablePrimitivePreemptionMask;
 }
 // Mesa 26.3 emits this masked register write in its GFX120 queue setup
 // whenever context isolation is available. It is added only by
 // BuildGfx120AnvQueueProfile, not to the shared diagnostic-render profile.
 // This does not prove ADL-N permits the LRI or automatically saves/restores
 // this register; hardware qualification must establish those behaviors before
 // advertising queue isolation.
 static uint32_t Gfx120AnvCsDebugMode2ContextValue()
 {
  const uint32_t addressOffsetDisable = UINT32_C(1) << 4;
  const uint32_t addressOffsetDisableMask = UINT32_C(1) << 20;
  return addressOffsetDisable | addressOffsetDisableMask;
 }
 static bool Equal(const Operation& a, const Operation& b)
 {
  return a.offset==b.offset && a.clear==b.clear && a.set==b.set
   && a.readMask==b.readMask && a.kind==b.kind && a.scope==b.scope;
 }
 static bool HasScopedOperation(const Profile& profile, uint32_t offset,
  unsigned requiredScope)
 {
  if (!requiredScope || profile.contextCount>kMaxContextOperations
   || profile.engineCount>9
   || profile.gtCount>5) return false;
  for (unsigned i=0;i<profile.contextCount;++i)
   if (profile.context[i].offset==offset
    && (profile.context[i].scope&requiredScope)==requiredScope) return true;
  for (unsigned i=0;i<profile.engineCount;++i)
   if (profile.engine[i].offset==offset
    && (profile.engine[i].scope&requiredScope)==requiredScope) return true;
  for (unsigned i=0;i<profile.gtCount;++i)
   if (profile.gt[i].offset==offset
    && (profile.gt[i].scope&requiredScope)==requiredScope) return true;
  return false;
 }
 static bool Build(const Snapshot& snapshot, Profile& output)
 {
  const Snapshot s=snapshot;
  // Fail closed on unsupported topology instead of Linux's WARN-and-continue.
  // The private ANV profile reserves 32 URB ways and the command analyzer
  // bounds that allocation at 512 KiB: 4 KiB per way across four L3 banks.
  // Reject fused-bank variants until the URB limit is derived from their
  // live bank count instead of assuming the full N100 bank set.
  if (s.identity!=0x46d18086 || s.revision!=0 || (s.sliceEnable&255)!=1
   || !s.geometryDssEnable || (s.geometryDssEnable&~63U)
   || (s.euDisable&255)==255 || (s.vcsMask&~5U) || (s.mirrorFuse3&15)!=0) return false;
  Profile p{};
  p.sliceMask=s.sliceEnable&255;
  p.dssMask=s.geometryDssEnable;
  for (unsigned i=0;i<8;++i)
   if (!(s.euDisable&(1U<<i))) p.euMask|=3U<<(2*i);
  p.dssCount=Count(p.dssMask);
  p.euCount=Count(p.euMask)*p.dssCount;
  p.slicePowerGating=true;
  // gen12_sseu_info_init: no DSS/EU PG; RPCS uses actual observed slice mask.
  p.rpcs=(1U<<31)|(1U<<18)|(Count(p.sliceMask)<<12);
  while (!(p.dssMask&(1U<<p.steeringDss))) ++p.steeringDss;
  // intel_gt_mcr_init + icl_wa_init_mcr: keep explicit L3 steering when
  // the lowest live DSS does not select a live L3 bank.
  p.l3BankMask=(~s.mirrorFuse3)&15;
  while (!(p.l3BankMask&(1U<<p.l3SteeringBank))) ++p.l3SteeringBank;
  p.defaultSteeringL3Valid=(p.l3BankMask&(1U<<p.steeringDss))!=0;
  p.graphicsStep=A0; p.mediaStep=A0; p.displayStep=D0;
  // gen12_ctx_workarounds_init; sorted as _wa_add. CPU must not apply these.
  p.context[0]={0x2580,0,Gfx120AnvCsChicken1ContextValue(),6,Masked16,Context};
  // Wa_1608008084: readback lies; Mesa GFX12 also sets HS=224, matching GS.
  p.context[1]={0x6604,~0U,0xe004e000,0,WriteOnly,Context};
  p.context[2]={0x7018,0,0x20002000,0x2000,Masked16,Context};
  p.context[3]={0x7300,0,0x00400040,0x40,Masked16,Context};
  p.context[4]={0x7304,0,0x02000200,0x200,Masked16,Context};
  p.contextCount=5;
  // engine_fake_wa_init + general_render_compute_wa_init + rcs_engine_wa_init.
  // CMD_CCTL UC index 3 (gen12_mocs_table): read/write values are index << 1.
  p.engine[0]={0x2050,0,0x10801080,0x1080,Masked16,Engine};
  p.engine[1]={0x20a0,0x80000,0x80000,0x80000,ReadModifyWrite,Engine};
  p.engine[2]={0x20c4,0,0x3fff0306,0x3fff,Masked16,Engine};
  p.engine[3]={0x20e0,0,0x40004000,0x4000,Masked16,Engine};
  p.engine[4]={0x20ec,0,0x00020002,2,Masked16,Engine};
  p.engine[5]={0xb004,0x80,0,0x80,ReadModifyWrite,SharedRender};
  // Linux _wa_add OR-merges disjoint masked sampler fields (bit0 + bit15).
  p.engine[6]={0xe18c,0,0x80018001,0x8001,McrMasked16,Engine|SharedRender};
  p.engine[7]={0xe48c,0,0x02000200,0x200,McrMasked16,Engine};
  // Same merge for early-read bit14 and push-constant hold-disable bit8.
  p.engine[8]={0xe4f4,0,0x41004100,0x4100,McrMasked16,Engine};
  p.engineCount=9;
  // gen12_gt_workarounds_init: gt_tuning_settings has no selected ADL branch.
  // icl_wa_init_mcr: preserve multicast bit31; only replace steering fields.
  p.gt[0]={0xfdc,0x7f000000,p.steeringDss<<24,0x7f000000,ReadModifyWrite,SharedGt};
  // Firmware may lock MISCCPCTL. Linux intentionally skips verification.
  p.gt[1]={0x9424,2,0,0,ReadModifyWrite,SharedGt};
  p.gt[2]={0x9550,0x200,0x200,0x200,McrReadModifyWrite,SharedGt};
  p.gtCount=3;
  // wa_14011060649 affects ALL enabled even video-decode engines, not RCS.
  if (s.vcsMask&1) p.gt[p.gtCount++]={0x1c3f10,0x400000,0x400000,0x400000,ReadModifyWrite,SharedGt};
  if (s.vcsMask&4) p.gt[p.gtCount++]={0x1d3f10,0x400000,0x400000,0x400000,ReadModifyWrite,SharedGt};
  output=p;
  return true;
 }
 // Build the distinct context profile used by the native GFX120 ANV queue.
 // Keep the general render/diagnostic profile unchanged: its draw stream
 // configures constant buffer 0 with a zero address, whose interpretation
 // changes when CONSTANT_BUFFERAddressOffsetDisable is enabled.
 static bool BuildGfx120AnvQueueProfile(const Profile& base, Profile& output)
 {
  if (base.contextCount != 5 || base.engineCount > 9 || base.gtCount > 5)
   return false;
  const uint32_t csDebugMode = Gfx120AnvCsDebugMode2ContextValue();
  // Mesa 26.3 GFX120 queue defaults. The private owner uses the same layout
  // in the client and retirement contexts. The raw client LRI stays gated.
  // COMMON_SLICE_CHICKEN1 disables RHWO; CCS resolves are outside admission.
  // 3D_CHICKEN3 enables the AA line algorithm. L3ALLOC uses Mesa's first TGL
  // configuration (32 ways URB, 88 ways all clients), documented as context
  // state in Intel's TGL PRM, Volume 9, Engine State.
  const uint32_t l3Allocation = (UINT32_C(32) << 1) | (UINT32_C(88) << 25);
  const Operation queueOperations[] = {
   {0x20d8, 0, csDebugMode, csDebugMode, Masked16, Context},
   {0x7010, 0, 0x40004000, 0, Masked16, Context},
   {0x2090, 0, 0x00200020, 0, Masked16, Context},
   {0xb134, ~0U, l3Allocation, 0, WriteOnly, Context},
  };
  Profile profile = base;
  for (const Operation& operation : queueOperations) {
   for (unsigned i = 0; i < profile.contextCount; ++i) {
    if (profile.context[i].offset == operation.offset)
     return false;
   }
   profile.context[profile.contextCount++] = operation;
  }
  output = profile;
  return true;
 }
private:
 static unsigned Count(uint32_t v) { unsigned n=0; for (;v;v&=v-1) ++n; return n; }
};
}
#endif
