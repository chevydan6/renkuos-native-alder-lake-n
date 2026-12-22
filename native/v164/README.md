<!-- SPDX-License-Identifier: MIT -->
# Intel N100 graphics source • V165 integration on the V164 base

This directory contains the native graphics changes for the Intel N100
(8086:46d1) on RenkuOS. The source is public. GPU queue admission is
still restricted to the private test configuration.

- [Memory owner, command validation and execution](Source/src/add-ons/kernel/bus_managers/intel_memory_owner/)
- [Display driver](Source/src/add-ons/kernel/drivers/graphics/intel_extreme/) and [accelerant](Source/src/add-ons/accelerants/intel_extreme/)
- [Private graphics interfaces](Source/headers/private/graphics/intel_extreme/)
- [Mesa 26.3.0 ANV patches](Source/3rdparty/mesa/patches/mesa-26.3.0/) and [Vulkan loader](Source/3rdparty/vulkan-loader/)
- [Graphics regression tests](Source/src/tests/add-ons/kernel/drivers/graphics/)

## Reconstruct the graphics sources at the pinned revision

Use a new directory. The commands below assume this repository is the
current directory. The pinned base is available from the public Source fork.

```sh
overlay="$PWD/native/v164"
(cd "$overlay/Source" && sha256sum -c ../SHA256SUMS)
git clone --filter=blob:none --no-checkout https://github.com/chevydan6/Source.git ../renku-v164
git -C ../renku-v164 checkout --detach d1c95db0420a50a429fef33d899baae22e6b0ce3
cp -a "$overlay/Source/." ../renku-v164/
cd ../renku-v164
sha256sum -c "$overlay/SHA256SUMS"
```

## Merge the graphics changes into a newer tree

Use a separate, clean checkout at the pinned revision as the patch base.
The reconstruction above copies whole files, so its resulting checkout
has local changes. Choose absolute paths for the clean base, generated
patch and newer target. Run the first commands from this repository root.

```sh
base=/absolute/path/to/clean-v164-base
patch=/absolute/path/to/v164.patch
target=/absolute/path/to/newer/RenkuOS/Source
revision=d1c95db0420a50a429fef33d899baae22e6b0ce3
git clone --filter=blob:none --no-checkout https://github.com/chevydan6/Source.git "$base"
git -C "$base" checkout --detach "$revision"
bash native/v164/make-patch.sh "$base" "$patch"
git -C "$target" fetch https://github.com/chevydan6/Source.git "$revision"
git -C "$target" apply -3 --index "$patch"
```

The fetch gives git the base blobs it needs for the three-way merge.
Resolve any conflicts and review the resulting diff. Build the drivers and
test the newer tree independently before deployment. A clean apply only
checks that Git can combine the changes.

The overlay contains 595 graphics, packaging and test
files from integration revision `71532a8bd623b6fb2db52169a098d20e25af2dd5`.
The V164 installer still contains the original driver and package metadata.
For the original overlay use repository commit `8c2b44eb46f04cfc59af82f955d5428b3e9695a5`.
It omits unrelated media server changes and local operations material.
The revision identifies the original integration checkout. This repository
has its own commit history. See [source commit attribution](CONTRIBUTORS.txt).
Original copyright notices and licenses apply to each file.

With a configured x86_64 Haiku build tree, run
`jam -j6 intel_memory_owner intel_extreme '<agp_gart>intel'` from the configured build directory.
The Mesa and loader builds are separate. See the [ANV packaging notes](Source/3rdparty/mesa/packaging/)
and [patch application script](Source/build/scripts/apply_mesa_anv_patches).
The test harness also uses external capture files. This publication contains
no game assets, operational logs, private boot images or prebuilt driver binaries.

## Private test admission

Queue admission is disabled by default. The administrator controls it
through `/boot/system/settings/kernel/drivers/intel_extreme_private_rcs`.

```
enabled true
```

- The private query requires `enabled true` and effective UID 0 for
  the team that opened the render device. Set `RENKUOS_PRIVATE_RCS=1`
  in the Vulkan application's environment so ANV selects this query.
  Vulkan swapchains also require `RENKUOS_EXPERIMENTAL_WSI=1`.
- The ordinary device query can advertise validated queue submission
  when both `enabled true` and `public_enabled true` are set. It has
  no effective UID requirement. ANV with patch 0069 creates a Vulkan
  physical device only from the private capability set.
- Both admission paths require Intel PCI device `8086:46d1`, graphics
  generation 12, a buffer session with CPU buffer objects and VM bind,
  and an initially empty engine mask. Admission enables the render
  engine. The render device checks the calling team on each ioctl,
  and queue and buffer operations use that open client's session.
  The ioctl layer validates requests before dispatch. The memory owner
  validates submitted commands and resource ranges. The qualification
  configuration keeps public submission disabled.

The driver reads the settings when evaluating an admission query.
Successful admission is recorded on the open render-device client
and remains in effect until that client is closed.

## Integrated driver checks

Ian (@idumych) contributed the patch workflow, package dependencies,
GTT selection, failure-record synchronization and test portability in
PRs #4 through #7. The 8 MiB GTT offset applies to `INTEL_GROUP_ALD`,
including the N100. Other groups use their earlier fallback. This does
not establish hardware support for other devices.

From this directory run the following host test with Python 3 and C++17.

```sh
for mode in normal address undefined; do
    set --
    if [ "$mode" != normal ]; then set -- --sanitize "$mode"; fi
    python3 Source/src/tests/add-ons/kernel/drivers/graphics/run_intel_render_client_host_test.py "$@" || exit 1
done
```

The test uses production functions with simulated PCI and kernel services.
The Python suite reports skips for missing base-tree data, private smoke
fixtures, capture instructions or Pillow. Set `RENKU_PRIVATE_RCS_SMOKE_DIR`
to a directory with the private smoke source and header when available.

## Standalone binding regression

Run from the overlay's Source directory or the reconstructed source root.

```sh
owner=src/add-ons/kernel/bus_managers/intel_memory_owner
testfile=src/tests/add-ons/kernel/drivers/graphics/k-frame/mesh_bindings_test.cpp
clang++ -std=c++17 -Wall -Wextra -Werror -O1 -I"$owner" "$testfile" -o mesh-bindings-test
./mesh-bindings-test
```

## Verification scope

V163 rejected a 33,396-dword primary at the binding capture guard of
32,768 dwords. V164 uses the analyzer's 1 MiB primary bound through mesh
capture and packing, preserves full-width packet positions and keeps draw,
mapping and byte limits independent. A separate host replay with synthetic
index and descriptor contents exposed pressure on the temporary span list.
V164 budgets 4,096 spans while retaining the 512 KiB frozen source limit.

The original V164 checkout passed 117 owner scenarios in each of the normal,
ASan and UBSan configurations, the frame regressions, 305 Python checks,
the Haiku driver build and offline package checks. The large-batch replay
used modeled resources and retirement. The standalone binding regression
also passed in all three modes from this exported source.

The first physical V164 run scored 12/14. Both checks rejected one
partially closed RM005 window capture. Earlier hardware results
remain specific to their own builds. V163 passed 14 RenkuMark checks,
V162 completed the two-launch Quake II protocol at 640×480, and V154
passed the selected 15 CTS cases and four diagnostics. These measurements
do not establish Vulkan conformance.

### Original build identities

| Artifact | SHA-256 |
| --- | --- |
| intel_memory_owner | `f7a2328b2ef104a757c4ecb3f65921b373c38a167d7f788a2a5b2b2a8bee6855` |
| intel_extreme | `61dfa5ffaa62c8967429092dca23f9d99daf1911893286a16dd2406d79c52f7f` |
| libvulkan_intel.so | `8640fd93baf6df76c9294ce584d8e5f32ee8cf7827ed7b6d8b257f0eb6a2a950` |
| Mesa patch series through 0085 | `65faaea5ca4afbc6337d1247ddbe805fc874106796e8b0ee51ae422949592c46` |
