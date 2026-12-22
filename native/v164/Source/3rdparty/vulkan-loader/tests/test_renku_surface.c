/* SPDX-License-Identifier: MIT */
// Host test: the loader exports vkRenkuCreateWindowSurface and dispatches it to the ICD.
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <vulkan/vulkan.h>

typedef VkResult(VKAPI_PTR *PFN_renku)(VkInstance, void *, const VkAllocationCallbacks *, VkSurfaceKHR *);
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static VkInstance make_instance(int with_surface) {
    const char *ext = VK_KHR_SURFACE_EXTENSION_NAME;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "t", 1, "t", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, with_surface ? 1u : 0u, &ext};
    VkInstance i = VK_NULL_HANDLE;
    VkResult r = vkCreateInstance(&ci, NULL, &i);
    CHECK(r == VK_SUCCESS);
    return i;
}

int main(int argc, char **argv) {
    void *icd = dlopen(argv[1], RTLD_NOW | RTLD_NOLOAD);
    (void)argc;
    VkInstance inst = make_instance(1);
    if (!inst) return 1;
    icd = icd ? icd : dlopen(argv[1], RTLD_NOW | RTLD_NOLOAD);
    CHECK(icd != NULL);
    if (!icd) return 1;
    int *creates = dlsym(icd, "fake_create_calls"), *destroys = dlsym(icd, "fake_destroy_calls");
    int *live = dlsym(icd, "fake_live_surfaces");
    void **last_view = dlsym(icd, "fake_last_view");
    VkInstance *last_inst = dlsym(icd, "fake_last_instance");

    PFN_renku create = (PFN_renku)vkGetInstanceProcAddr(inst, "vkRenkuCreateWindowSurface");
    CHECK(create != NULL);
    if (!create) { printf("%d failures\n", failures); return 1; }

    VkSurfaceKHR s = VK_NULL_HANDLE;
    CHECK(create(inst, (void *)0x1234, NULL, &s) == VK_SUCCESS);
    CHECK(s != VK_NULL_HANDLE);
    CHECK(*creates == 1 && *last_view == (void *)0x1234);
    CHECK(*last_inst != VK_NULL_HANDLE && *last_inst != inst);  // ICD's own instance, not the loader's
    vkDestroySurfaceKHR(inst, s, NULL);
    CHECK(*destroys == 1 && *live == 0);

    // A NULL view is refused before the ICD is called.
    s = (VkSurfaceKHR)(uintptr_t)1;
    CHECK(create(inst, NULL, NULL, &s) == VK_ERROR_SURFACE_LOST_KHR && s == VK_NULL_HANDLE);
    CHECK(*creates == 1);

    // ICD failure is returned and leaves nothing behind; the index is reusable.
    CHECK(create(inst, (void *)0xbad, NULL, &s) == VK_ERROR_OUT_OF_HOST_MEMORY && s == VK_NULL_HANDLE);
    CHECK(*live == 0);
    CHECK(create(inst, (void *)0x5678, NULL, &s) == VK_SUCCESS && *live == 1);
    vkDestroySurfaceKHR(inst, s, NULL);
    CHECK(*live == 0);
    vkDestroyInstance(inst, NULL);

    // Without VK_KHR_surface the entry point is not offered.
    inst = make_instance(0);
    CHECK(vkGetInstanceProcAddr(inst, "vkRenkuCreateWindowSurface") == NULL);
    vkDestroyInstance(inst, NULL);

    printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures != 0;
}
