/* SPDX-License-Identifier: MIT */
// Fake ICD for the vkRenkuCreateWindowSurface loader host test.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

struct fake_instance { uintptr_t loader_magic; int surface_enabled; };
struct fake_surface { void *view; };

int fake_create_calls, fake_destroy_calls, fake_live_surfaces;
void *fake_last_view;
VkInstance fake_last_instance;

static VKAPI_ATTR VkResult VKAPI_CALL fake_EnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
                                                                             VkExtensionProperties *props) {
    (void)layer;
    if (!props) { *count = 1; return VK_SUCCESS; }
    if (*count < 1) return VK_INCOMPLETE;
    memset(props, 0, sizeof(*props));
    strcpy(props[0].extensionName, VK_KHR_SURFACE_EXTENSION_NAME);
    props[0].specVersion = 25;
    *count = 1;
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL fake_EnumerateInstanceVersion(uint32_t *v) { *v = VK_API_VERSION_1_3; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_CreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a,
                                                          VkInstance *out) {
    (void)a;
    struct fake_instance *i = calloc(1, sizeof(*i));
    i->loader_magic = ICD_LOADER_MAGIC;
    for (uint32_t n = 0; n < ci->enabledExtensionCount; n++)
        if (!strcmp(ci->ppEnabledExtensionNames[n], VK_KHR_SURFACE_EXTENSION_NAME)) i->surface_enabled = 1;
    *out = (VkInstance)i;
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL fake_DestroyInstance(VkInstance i, const VkAllocationCallbacks *a) { (void)a; free(i); }
static VKAPI_ATTR VkResult VKAPI_CALL fake_EnumeratePhysicalDevices(VkInstance i, uint32_t *count, VkPhysicalDevice *d) {
    (void)i; (void)d; *count = 0; return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL fake_RenkuCreateWindowSurface(VkInstance instance, void *view,
                                                                   const VkAllocationCallbacks *a, VkSurfaceKHR *out) {
    (void)a;
    fake_create_calls++;
    fake_last_view = view;
    fake_last_instance = instance;
    *out = VK_NULL_HANDLE;
    if (view == (void *)0xbad) return VK_ERROR_OUT_OF_HOST_MEMORY;
    struct fake_surface *s = calloc(1, sizeof(*s));
    s->view = view;
    fake_live_surfaces++;
    *out = (VkSurfaceKHR)(uintptr_t)s;
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL fake_DestroySurfaceKHR(VkInstance i, VkSurfaceKHR s, const VkAllocationCallbacks *a) {
    (void)i; (void)a;
    if (!s) return;
    fake_destroy_calls++;
    fake_live_surfaces--;
    free((void *)(uintptr_t)s);
}

static void VKAPI_CALL fake_stub(void) { abort(); }

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char *name) {
#define F(n) if (!strcmp(name, "vk" #n)) return (PFN_vkVoidFunction)fake_##n;
    F(EnumerateInstanceExtensionProperties) F(EnumerateInstanceVersion) F(CreateInstance)
    F(DestroyInstance) F(EnumeratePhysicalDevices) F(DestroySurfaceKHR)
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)vk_icdGetInstanceProcAddr;
    // Mirrors anv_GetInstanceProcAddr: only with VK_KHR_surface enabled.
    if (!strcmp(name, "vkRenkuCreateWindowSurface") && instance && ((struct fake_instance *)instance)->surface_enabled)
        return (PFN_vkVoidFunction)fake_RenkuCreateWindowSurface;
    if (!strcmp(name, "vkRenkuCreateWindowSurface") || strncmp(name, "vk", 2) || !strncmp(name, "vk_icd", 6)) return NULL;
    // The loader only checks that core entry points exist; none are called here.
    return (PFN_vkVoidFunction)fake_stub;
#undef F
}
VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *v) {
    if (*v > 7) *v = 7;
    return VK_SUCCESS;
}
