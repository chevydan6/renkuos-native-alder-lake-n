<!-- SPDX-License-Identifier: Apache-2.0 -->

# Khronos Vulkan Loader for RenkuOS

The initial downstream adapter targets Khronos Vulkan-Loader `v1.4.363`,
commit `9e9518d2cf00054a220ae1a40f4406804b420ef5`. This matches Mesa 26.3.0's
Vulkan-Headers version (`VK_HEADER_VERSION 363`). Apply
[`0001-haiku-core-runtime.patch`](patches/1.4.363/0001-haiku-core-runtime.patch)
to that source revision.

The patch adds Haiku to the loader's POSIX platform path, uses Haiku's image
API to identify the running application for app-specific settings and override
layers, applies the loader's elevated-identity environment-variable policy,
and sets the default manifest roots to `/boot/system/data` and
`/boot/system/settings`.

The loader retains Khronos ICD and layer dispatch, so its runtime interface
supports multiple ICD manifests. The selected RenkuOS architecture is Intel
ANV only for this phase. The CMake platform branch intentionally builds
without a native window-system backend; the loader's generic headless
trampoline is available when an ICD advertises `VK_EXT_headless_surface`.
The ANV native ICD and its WSI are not part of this patch. They are in the Mesa
patches.

The Haiku patch checks real, effective, and saved user and group IDs before
allowing environment overrides. `tests/run_secure_getenv_haiku_test` exercises
identity mismatches and failed ID queries against the patched loader source.
The cross-toolchain links the loader with `-z noexecstack` and checks that its
ELF `GNU_STACK` header is non-executable. Haiku's kernel and runtime loader
currently ignore that header, so this verifies ELF metadata only and does not
claim runtime stack execute protection.

The Haiku executable-path helper was checked with a host-compiled harness using
a stub of Haiku's `get_next_image_info` API. It passes application-image
selection, missing-application, and too-small-output-buffer cases. The test
used `cc -std=c99 -D_GNU_SOURCE -Wall -Wextra -Werror -U__linux__ -D__HAIKU__`;
it is not a native Haiku build or Vulkan conformance test.

The N100 image has GCC and Ninja but no `cmake` or `cmake3` command in `PATH`;
its Haiku package repositories offer `cmake3`. A native compile probe failed
when `/boot/system/bin/gcc` returned `I/O error` (exit 126). A home-only
`cmake3` package install failed while creating its package transaction, and
the package remains absent. No native loader build or ICD enumeration test has
run. No loader or driver files have been copied to or installed on the
hardware.

## RenkuOS window surfaces

The patch also adds the loader side of the private RenkuOS surface that Mesa's
WSI (patch 0053) creates. There is no Khronos extension for it; the loader
exports one function:

```c
VkResult vkRenkuCreateWindowSurface(VkInstance instance, void *view,
                                    const VkAllocationCallbacks *pAllocator,
                                    VkSurfaceKHR *pSurface);
```

`view` is a `BView *` that is attached to a `BWindow`. The caller must hold
that window's lock during the call. Create the instance with `VK_KHR_surface`
enabled. Without it, `vkGetInstanceProcAddr` returns `NULL` for this name and
the call returns `VK_ERROR_EXTENSION_NOT_PRESENT`. A null `view` returns
`VK_ERROR_SURFACE_LOST_KHR`. Destroy the surface with `vkDestroySurfaceKHR`.

```c
typedef VkResult (VKAPI_PTR *PFN_vkRenkuCreateWindowSurface)(
    VkInstance, void *, const VkAllocationCallbacks *, VkSurfaceKHR *);
PFN_vkRenkuCreateWindowSurface create = (PFN_vkRenkuCreateWindowSurface)
    vkGetInstanceProcAddr(instance, "vkRenkuCreateWindowSurface");
VkSurfaceKHR surface = VK_NULL_HANDLE;
if (create != NULL && view->LockLooper()) {
    VkResult result = create(instance, view, NULL, &surface);
    view->UnlockLooper();
}
```

In SDL2's Haiku backend, `SDL_Vulkan_CreateSurface` can do this with a
`BView` attached to the window's `SDL_BWin`. `SDL_Vulkan_GetInstanceExtensions`
must report `VK_KHR_surface`. The loader creates the surface right away in every
ICD that returns `vkRenkuCreateWindowSurface` from its
`vkGetInstanceProcAddr`. It cannot wait until later, because the window lock
is only held during this call. Layers do not see the call. ANV offers
`VK_KHR_surface` and `VK_KHR_swapchain` only when the process runs with
`RENKUOS_PRIVATE_RCS=1` and `RENKUOS_EXPERIMENTAL_WSI=1`, as root, and with the
private-RCS kernel setting enabled.

`tests/run_renku_surface_host_test <patched-source> <VulkanHeaders-cmake-dir>
[cflags]` builds the patched loader for the host with this code enabled. It
then runs it against a fake ICD to check creation, destruction, a null view,
ICD failure and the `VK_KHR_surface` gate.

## x86_64 Jam package build

The optional `vulkan_loader` build feature builds the pinned loader and
packages `libvulkan.so.1.4.363` with its `libvulkan.so.1` and `libvulkan.so`
symlinks. It does not include an ICD manifest. The ANV manifest template stays
under `3rdparty/mesa/packaging` for a future Mesa/ANV package that also ships
`/boot/system/lib/libvulkan_intel.so`.

Enable the feature in `UserBuildConfig` and set the build tools and inputs to
the local paths available on the build host:

```jam
EnableBuildFeatures vulkan_loader ;
HAIKU_VULKAN_LOADER_SOURCE = /path/to/Vulkan-Loader ;
HAIKU_VULKAN_LOADER_CMAKE = /path/to/cmake ;
HAIKU_VULKAN_LOADER_NINJA = /path/to/ninja ;
HAIKU_VULKAN_LOADER_TOOLCHAIN_FILE = /path/to/toolchain.cmake ;
HAIKU_VULKAN_HEADERS_DIR = /path/to/VulkanHeaders/share/cmake/VulkanHeaders ;
```

The Jam recipe defaults `HAIKU_VULKAN_LOADER_TOOLCHAIN_FILE` to the
project-owned `toolchain-haiku-x86_64.cmake`. It uses the cross tools from the
`tools` directory beside this repository and the extracted
`generated.haiku-sdk-only-20261128` SDK directory. Set
`RENKUOS_HAIKU_CROSS_TOOLS` or `RENKUOS_HAIKU_SYSROOT` in the build environment
to override either location; both paths are checked before CMake configures.

The source directory must be a Git checkout at commit
`9e9518d2cf00054a220ae1a40f4406804b420ef5`. The Jam action exports a clean
archive of that commit, applies the repository patch, builds with CMake and
Ninja, then passes the DSO through the usual `HaikuPackage` rules. The feature
is opt-in; it does not enable ANV device discovery or submit.

Run `build/scripts/test_vulkan_loader_package <package-tool>
<libvulkan.so.1.4.363> <output-dir>` to create and inspect a temporary HPKG
with the loader library and symlink destinations. It also asserts that the
Mesa ICD manifest is absent. The loader package does not enable ICD discovery;
a Mesa/ANV package must own both the manifest and referenced ICD library.
