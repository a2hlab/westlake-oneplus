/* Open a Vulkan driver library directly (no loader), as zink does on this port,
 * and report what it finds: physical device, extensions that the GLES-on-Vulkan
 * path depends on, and whether a logical device can be created.
 *
 *   vk_probe [/path/to/libvulkan_freedreno.so]
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(e[i].extensionName, name))
            return 1;
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "libvulkan_freedreno.so";
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) { printf("dlopen %s: %s\n", path, dlerror()); return 1; }

    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    VkResult (*negotiate)(uint32_t *) = (VkResult (*)(uint32_t *))dlsym(lib, "vk_icdNegotiateLoaderICDInterfaceVersion");
    if (!gipa) { printf("no vk_icdGetInstanceProcAddr in %s\n", path); return 1; }
    uint32_t iface = 5;
    if (negotiate) printf("negotiate: result %d, interface version %u\n", negotiate(&iface), iface);

#define I(name) PFN_vk##name name = (PFN_vk##name)gipa(inst, "vk" #name); \
    if (!name) { printf("missing vk" #name "\n"); return 1; }

    VkInstance inst = VK_NULL_HANDLE;
    I(EnumerateInstanceVersion) I(CreateInstance) I(EnumerateInstanceExtensionProperties)
    uint32_t iver = 0;
    EnumerateInstanceVersion(&iver);
    printf("instance version %u.%u.%u\n", VK_VERSION_MAJOR(iver), VK_VERSION_MINOR(iver), VK_VERSION_PATCH(iver));
    uint32_t nie = 0;
    EnumerateInstanceExtensionProperties(NULL, &nie, NULL);
    VkExtensionProperties *ie = calloc(nie ? nie : 1, sizeof *ie);
    EnumerateInstanceExtensionProperties(NULL, &nie, ie);
    printf("instance extensions (%u):", nie);
    for (uint32_t i = 0; i < nie; i++) printf(" %s", ie[i].extensionName);
    printf("\n");

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vk_probe", 1, "none", 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkResult r = CreateInstance(&ici, NULL, &inst);
    if (r != VK_SUCCESS) { printf("vkCreateInstance: %d\n", r); return 1; }

    I(EnumeratePhysicalDevices) I(GetPhysicalDeviceProperties) I(EnumerateDeviceExtensionProperties)
    I(GetPhysicalDeviceMemoryProperties) I(GetPhysicalDeviceQueueFamilyProperties) I(CreateDevice)
    I(GetPhysicalDeviceFeatures) I(DestroyInstance) I(GetDeviceProcAddr)

    uint32_t npd = 0;
    r = EnumeratePhysicalDevices(inst, &npd, NULL);
    printf("vkEnumeratePhysicalDevices: result %d, count %u\n", r, npd);
    if (r != VK_SUCCESS || !npd) return 1;
    VkPhysicalDevice pd[4];
    if (npd > 4) npd = 4;
    EnumeratePhysicalDevices(inst, &npd, pd);

    VkPhysicalDeviceProperties p;
    GetPhysicalDeviceProperties(pd[0], &p);
    printf("device: %s\n", p.deviceName);
    printf("  type %d vendor 0x%04x device 0x%08x\n", p.deviceType, p.vendorID, p.deviceID);
    printf("  api %u.%u.%u driver 0x%08x\n", VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion),
           VK_VERSION_PATCH(p.apiVersion), p.driverVersion);
    printf("  maxImageDimension2D %u maxColorAttachments %u\n", p.limits.maxImageDimension2D, p.limits.maxColorAttachments);

    VkPhysicalDeviceMemoryProperties mp;
    GetPhysicalDeviceMemoryProperties(pd[0], &mp);
    for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
        printf("  heap %u: %llu MiB flags 0x%x\n", i, (unsigned long long)(mp.memoryHeaps[i].size >> 20), mp.memoryHeaps[i].flags);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        printf("  memory type %u: heap %u flags 0x%x\n", i, mp.memoryTypes[i].heapIndex, mp.memoryTypes[i].propertyFlags);

    uint32_t nde = 0;
    EnumerateDeviceExtensionProperties(pd[0], NULL, &nde, NULL);
    VkExtensionProperties *de = calloc(nde ? nde : 1, sizeof *de);
    EnumerateDeviceExtensionProperties(pd[0], NULL, &nde, de);
    printf("  device extensions: %u\n", nde);
    static const char *want[] = {
        "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf", "VK_EXT_image_drm_format_modifier",
        "VK_EXT_queue_family_foreign", "VK_KHR_external_semaphore_fd", "VK_KHR_external_fence_fd",
        "VK_KHR_timeline_semaphore", "VK_KHR_imageless_framebuffer", "VK_KHR_dynamic_rendering",
        "VK_EXT_custom_border_color", "VK_EXT_transform_feedback", "VK_KHR_sampler_ycbcr_conversion",
        "VK_KHR_maintenance5", "VK_EXT_physical_device_drm", "VK_KHR_swapchain", "VK_OHOS_native_buffer",
    };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++)
        printf("    %-36s %s\n", want[i], has_ext(de, nde, want[i]) ? "yes" : "NO");

    uint32_t nq = 0;
    GetPhysicalDeviceQueueFamilyProperties(pd[0], &nq, NULL);
    VkQueueFamilyProperties q[8];
    if (nq > 8) nq = 8;
    GetPhysicalDeviceQueueFamilyProperties(pd[0], &nq, q);
    for (uint32_t i = 0; i < nq; i++)
        printf("  queue family %u: flags 0x%x count %u\n", i, q[i].queueFlags, q[i].queueCount);

    VkPhysicalDeviceFeatures f;
    GetPhysicalDeviceFeatures(pd[0], &f);
    printf("  features: geometryShader %u tessellationShader %u samplerAnisotropy %u textureCompressionETC2 %u "
           "textureCompressionASTC_LDR %u independentBlend %u\n", f.geometryShader, f.tessellationShader,
           f.samplerAnisotropy, f.textureCompressionETC2, f.textureCompressionASTC_LDR, f.independentBlend);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 0, NULL, NULL };
    VkDevice dev = VK_NULL_HANDLE;
    r = CreateDevice(pd[0], &dci, NULL, &dev);
    printf("vkCreateDevice: result %d\n", r);
    if (r != VK_SUCCESS) return 1;

    PFN_vkDestroyDevice DestroyDevice = (PFN_vkDestroyDevice)GetDeviceProcAddr(dev, "vkDestroyDevice");
    PFN_vkDeviceWaitIdle DeviceWaitIdle = (PFN_vkDeviceWaitIdle)GetDeviceProcAddr(dev, "vkDeviceWaitIdle");
    if (DeviceWaitIdle) printf("vkDeviceWaitIdle: result %d\n", DeviceWaitIdle(dev));
    if (DestroyDevice) DestroyDevice(dev, NULL);
    DestroyInstance(inst, NULL);
    printf("vk_probe: OK\n");
    return 0;
}
