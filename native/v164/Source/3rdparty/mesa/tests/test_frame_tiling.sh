#!/bin/bash
# SPDX-License-Identifier: MIT
# Pass the patched Mesa tree. Use real ISL masks and Vulkan types with
# modeled ANV inputs. This tests selection, not hardware surface creation.
set -euo pipefail
src=${1:?patched Mesa tree required}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
cat <<'C'
#include <assert.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <vulkan/vulkan_core.h>
#define UNREACHABLE(msg) abort()
#define INTEL_DEBUG(x) false
#define INTEL_KMD_TYPE_RENKUOS 1
struct intel_device_info { int kmd_type, verx10; bool has_tiling_uapi; };
struct anv_image {
   struct { uint64_t usage, stencil_usage, external_handle_types;
            bool wsi_legacy_scanout; } vk;
};
struct anv_image_create_info {
   const VkImageCreateInfo *vk_info;
   uint32_t isl_tiling_flags;
};
struct isl_drm_modifier_info { int tiling; };
C
sed -n '/^enum isl_tiling {/,/^#define ISL_TILING_STANDARD_MASK/{p; /^#define ISL_TILING_STANDARD_MASK/{n;p;}}' "$src/src/intel/isl/isl.h"
echo 'static isl_tiling_flags_t'
sed -n '/^choose_isl_tiling_flags(/,/^}/p' "$src/src/intel/vulkan/anv_image.c"
cat <<'C'
int main(void)
{
   struct intel_device_info dev = {INTEL_KMD_TYPE_RENKUOS, 120, true};
   VkImageCreateInfo info = {.imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_D32_SFLOAT_S8_UINT, .tiling = VK_IMAGE_TILING_OPTIMAL,
      .samples = VK_SAMPLE_COUNT_1_BIT, .mipLevels = 1, .arrayLayers = 1};
   struct anv_image_create_info create = {&info, 0};
   struct anv_image image = {.vk.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT};
#define CHECK(mask) assert(choose_isl_tiling_flags(&dev, &image, &create, NULL) == (mask))
#ifdef ANV_USE_RENKUOS_DISCOVERY
   const uint32_t expected = ISL_TILING_ICL_Ys_BIT;
#else
   const uint32_t expected = ISL_TILING_ANY_MASK;
#endif
   CHECK(expected);
   info.format = VK_FORMAT_D32_SFLOAT;
   CHECK(expected);
   info.format = VK_FORMAT_R8G8B8A8_UNORM;
   CHECK(ISL_TILING_ANY_MASK);
   image.vk.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   CHECK(expected);
#define VAR(field, value, mask) do { __typeof__(field) old = field; \
   field = value; CHECK(mask); field = old; } while (0)
   VAR(dev.kmd_type, 0, ISL_TILING_ANY_MASK);
   VAR(dev.verx10, 125, ISL_TILING_ANY_MASK);
   VAR(info.samples, VK_SAMPLE_COUNT_4_BIT, ISL_TILING_ANY_MASK);
   VAR(info.mipLevels, 2, ISL_TILING_ANY_MASK);
   VAR(info.arrayLayers, 2, ISL_TILING_ANY_MASK);
   VAR(info.flags, VK_IMAGE_CREATE_SPARSE_BINDING_BIT, ISL_TILING_ANY_MASK);
   VAR(info.flags, VK_IMAGE_CREATE_DISJOINT_BIT, ISL_TILING_ANY_MASK);
   VAR(info.tiling, VK_IMAGE_TILING_LINEAR, ISL_TILING_LINEAR_BIT);
   VAR(image.vk.external_handle_types, 1, ISL_TILING_ANY_MASK);
   VAR(image.vk.stencil_usage, VK_IMAGE_USAGE_2_HOST_TRANSFER_BIT_KHR,
       ~ISL_TILING_STANDARD_MASK);
   VAR(image.vk.wsi_legacy_scanout, true, ISL_TILING_LINEAR_BIT | ISL_TILING_X_BIT);
   VAR(create.isl_tiling_flags, ISL_TILING_ICL_Yf_BIT, ISL_TILING_ICL_Yf_BIT);
   return 0;
}
C
} > "$tmp/test.c"
for flag in -DANV_USE_RENKUOS_DISCOVERY -UANV_USE_RENKUOS_DISCOVERY; do
   "${CC:-cc}" -std=c11 -Wall -Wextra -Werror "$flag" -I"$src/include" "${@:2}" "$tmp/test.c" -o "$tmp/test"
   "$tmp/test"
   echo "PASS choose_isl_tiling_flags $flag"
done
