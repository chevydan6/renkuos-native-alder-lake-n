/* SPDX-License-Identifier: MIT */
#include "renkuos_frame_capture.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct reads {
   unsigned records, tables, singles, doubles, descriptors, fail;
};

static bool
record(void *ctx, unsigned kind, unsigned word, uint64_t address, uint32_t size,
       void *out)
{
   struct reads *r = ctx;
   assert(word && address && size && size <= 64);
   if (++r->records == r->fail)
      return false;
   memset(out, 0, size);
   if (kind == 2) {
      assert(address >= 0xc0050000 && address + size <= 0xc0060000);
      for (unsigned i = 0; i < size / 4; ++i)
         ((uint32_t *)out)[i] = 0x40000000 + 64 * i;
      r->tables++;
   } else if (kind == 3) {
      assert(size == 16 || size == 32);
      if (size == 32)
         r->doubles++;
      else
         r->singles++;
   } else if (kind == 4) {
      assert(size == 64);
      r->descriptors++;
   }
   return true;
}

int main(void)
{
   static uint32_t w[23868];
   assert(fread(w, 1, sizeof(w), stdin) == sizeof(w) && fgetc(stdin) == EOF);
   struct reads r = {0};
   assert(!renkuos_capture_frame(w, sizeof(w), record, &r));
   assert(!r.records);
   assert(renkuos_capture_frame_records(w, sizeof(w), record, &r, true));
   printf("records=%u tables=%u singles=%u pairs=%u surfaces=%u\n",
          r.records, r.tables, r.singles, r.doubles, r.descriptors);
   assert(r.tables == 640 && r.singles == 15 && r.doubles == 216);
   assert(r.descriptors == 1939 && r.records < 4096);
   unsigned total = r.records;
   for (unsigned j = 1; j <= total; j += 131) {
      r = (struct reads){.fail = j};
      assert(!renkuos_capture_frame_records(w, sizeof(w), record, &r, true));
      assert(r.records == j);
   }
   r = (struct reads){0};
   for (unsigned j = 0; j < sizeof(w); ++j)
      assert(!renkuos_capture_frame_records(w, j, record, &r, true));
   assert(!r.records);
   w[478] |= 1;
   assert(!renkuos_capture_frame_records(w, sizeof(w), record, &r, true));
   puts("PASS mesh capture shape, truncations, callback failures and sampler alignment");
}
