// SPDX-License-Identifier: MIT
#ifndef NATIVE_GPU_RCS_VARYING_BATCH_H
#define NATIVE_GPU_RCS_VARYING_BATCH_H
#include "RcsDrawImage.h"
#include "RcsResourceRange.h"
#include <string.h>

namespace NativeGpu {
// One vec4 position and one vec4 color at 32-byte vertex pitch. The Mesa
// compiler reports VS VUE slot 2, FS input 0, and SBE read offset/length 1/1.
// Only the owner-approved 176-byte VS and 368-byte FS may use this patch.
class RcsVaryingBatch {
public:
 static bool Patch(uint32_t* batch,unsigned dwords,unsigned vertexCount=3) {
  const unsigned vertexBytes=vertexCount*32;
  if(!batch || dwords!=1024 || vertexCount<3 || vertexCount>126
   || vertexCount%3 || batch[199]!=0x781f0004
   || batch[200]!=0x30200000 || batch[205]!=0x78510009
   || batch[238]!=0x7820000a || batch[241]!=0x00040000
   || batch[245]!=0x00020002
   || batch[225]!=0x78140000 || batch[226]
   || batch[239]<RcsResourceRange::Base-RcsDrawImage::GpuBase
   || batch[239]>RcsResourceRange::End-RcsDrawImage::GpuBase-4096
   || (batch[239]&4095)
   || batch[248]!=batch[239]+0x80
   || batch[292]!=0x78080003 || batch[293]!=0x00064010
   || batch[294]<RcsResourceRange::Base
   || batch[294]>RcsResourceRange::End-vertexBytes
   || (batch[294]&15) || (batch[294]&4095)>4096-vertexBytes
   || batch[295] || batch[296]!=48
   || batch[323] || batch[324])return false;
  for(unsigned i=206;i<216;i++)if(batch[i])return false;
  for(unsigned i=297;i<323;i++)
   if(batch[i]!=RcsDrawData::Batch[i])return false;
  memmove(batch+302,batch+300,(323-300)*sizeof(uint32_t));
  batch[200]=0x30600820; // SBE: one XYZW varying, URB offset/length 1/1.
  batch[203]=0xffffffff; // All SBE attributes have active XYZW components.
  batch[204]=0xffffffff;
  batch[226]=0x00000800; // WM perspective pixel barycentrics (mode 1).
  batch[245]=0x00040006; // FS SIMD8 GRF4, SIMD16 GRF6.
  batch[248]+=0x40;     // SIMD16 code follows 192-byte SIMD8 program.
  batch[293]=0x00064020; // 32-byte vertex pitch.
  batch[296]=vertexBytes;
  batch[297]=0x78090003; // Two vertex element records follow.
  batch[300]=0x02000010; // Element 1: float4 from offset 16.
  batch[301]=0x11110000;
  batch[313]=vertexCount; // 3DPRIMITIVE vertex count after VE insertion.
  return true;
 }
};
static_assert(RcsDrawData::Batch[199]==0x781f0004
 && RcsDrawData::Batch[200]==0x30200000
 && RcsDrawData::Batch[205]==0x78510009
 && RcsDrawData::Batch[292]==0x78080003
 && RcsDrawData::Batch[293]==0x00064010
 && RcsDrawData::Batch[297]==0x78090001
 && RcsDrawData::Batch[298]==0x02000000
 && RcsDrawData::Batch[299]==0x11110000
 && RcsDrawData::Batch[322]==0x05000000,
 "Mesa 26.3.0 N100 varying packet locations changed");
}
#endif
