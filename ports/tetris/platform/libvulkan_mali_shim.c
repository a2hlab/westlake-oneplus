#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <pthread.h>
#include <vulkan/vulkan.h>

/* Stub Android ServiceManager symbols so libGLES_mali.so does not block on missing binder servicemanager. */
__attribute__((visibility("default"))) void *AServiceManager_checkService(const char *instance) { (void)instance; return NULL; }
__attribute__((visibility("default"))) void *AServiceManager_waitForService(const char *instance) { (void)instance; return NULL; }
__attribute__((visibility("default"))) void *AServiceManager_getService(const char *instance) { (void)instance; return NULL; }

struct hw_module_t;
struct hw_device_t;
struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *module, const char *id, struct hw_device_t **device);
};
struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    struct hw_module_methods_t *methods;
    void *dso;
    uint64_t reserved[25];
};
struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t *module;
    uint64_t reserved[12];
    int (*close)(struct hw_device_t *device);
};
struct hwvulkan_device_t {
    struct hw_device_t common;
    PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
    PFN_vkCreateInstance CreateInstance;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
};

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static struct hwvulkan_device_t *g_vk = NULL;
static PFN_vkEnumerateDeviceExtensionProperties g_real_enum_dev_exts = NULL;
static PFN_vkGetPhysicalDeviceProperties2 g_real_get_props2 = NULL;
static PFN_vkGetPhysicalDeviceFeatures2 g_real_get_feats2 = NULL;
static PFN_vkCreateDevice g_real_create_device = NULL;
static PFN_vkGetDeviceProcAddr g_real_gdpa = NULL;
static PFN_vkCreateGraphicsPipelines g_real_create_gfx_pipelines = NULL;

static void init_mali_vk(void) {
    void *h = dlopen("/vendor/lib64/egl/mt6878/libGLES_mali.so", RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "libvulkan_mali_shim: dlopen libGLES_mali.so failed: %s\n", dlerror());
        return;
    }
    struct hw_module_t *hmi = (struct hw_module_t *)dlsym(h, "HMI");
    if (!hmi || !hmi->methods || !hmi->methods->open) {
        fprintf(stderr, "libvulkan_mali_shim: HMI missing\n");
        return;
    }
    struct hw_device_t *raw = NULL;
    if (hmi->methods->open(hmi, "vk0", &raw) != 0 || !raw) {
        fprintf(stderr, "libvulkan_mali_shim: HMI->open(vk0) failed\n");
        return;
    }
    g_vk = (struct hwvulkan_device_t *)raw;
}

/*
 * ARM Mali-G615 (r44p1) does not advertise VK_EXT_vertex_attribute_divisor, which
 * causes Mesa Zink to disable PIPE_CAP_VERTEX_ELEMENT_INSTANCE_DIVISOR and GLES 3.0
 * glVertexAttribDivisor(index, 1) to fail with GL_INVALID_OPERATION (breaking Skia's
 * instanced GrFillRRectOp / GrCircleOp / GrPathTessellateOp draws).
 *
 * Emulate VK_EXT_vertex_attribute_divisor with maxVertexAttribDivisor = 1:
 * divisor == 1 is already core Vulkan 1.0 VK_VERTEX_INPUT_RATE_INSTANCE, so we
 * simply strip the extension name/feature on vkCreateDevice and omit
 * VkPipelineVertexInputDivisorStateCreateInfoEXT from pVertexInputState->pNext.
 */
static VKAPI_ATTR VkResult VKAPI_CALL shim_EnumerateDeviceExtensionProperties(
    VkPhysicalDevice pd, const char *layer, uint32_t *pCount, VkExtensionProperties *pProps)
{
    uint32_t total = 0;
    VkResult r = g_real_enum_dev_exts(pd, layer, &total, NULL);
    if (r != VK_SUCCESS) return r;
    VkExtensionProperties *all = (VkExtensionProperties *)calloc(total ? total : 1, sizeof(*all));
    if (!all) return VK_ERROR_OUT_OF_HOST_MEMORY;
    r = g_real_enum_dev_exts(pd, layer, &total, all);
    if (r != VK_SUCCESS) {
        free(all);
        return r;
    }
    int has_vdiv = 0;
    for (uint32_t i = 0; i < total; i++) {
        if (strcmp(all[i].extensionName, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME) == 0) {
            has_vdiv = 1;
            break;
        }
    }
    uint32_t out_cnt = total + (has_vdiv ? 0 : 1);
    if (!pProps) {
        free(all);
        *pCount = out_cnt;
        return VK_SUCCESS;
    }
    uint32_t copied = *pCount < total ? *pCount : total;
    if (copied > 0) memcpy(pProps, all, copied * sizeof(*all));
    if (!has_vdiv && *pCount > total) {
        memset(&pProps[total], 0, sizeof(pProps[total]));
        strncpy(pProps[total].extensionName, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME,
                VK_MAX_EXTENSION_NAME_SIZE - 1);
        pProps[total].specVersion = 3;
        copied = total + 1;
    }
    free(all);
    if (*pCount < out_cnt) {
        *pCount = copied;
        return VK_INCOMPLETE;
    }
    *pCount = out_cnt;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL shim_GetPhysicalDeviceProperties2(
    VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *pProps)
{
    g_real_get_props2(pd, pProps);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)pProps->pNext; s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_EXT) {
            ((VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT *)s)->maxVertexAttribDivisor = 1;
        }
    }
}

static VKAPI_ATTR void VKAPI_CALL shim_GetPhysicalDeviceFeatures2(
    VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *pFeats)
{
    g_real_get_feats2(pd, pFeats);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)pFeats->pNext; s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT) {
            VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT *vf =
                (VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT *)s;
            vf->vertexAttributeInstanceRateDivisor = VK_TRUE;
            vf->vertexAttributeInstanceRateZeroDivisor = VK_FALSE;
        }
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL shim_CreateDevice(
    VkPhysicalDevice pd, const VkDeviceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAlloc, VkDevice *pDevice)
{
    VkDeviceCreateInfo ci = *pCreateInfo;
    const char **exts = NULL;
    if (ci.enabledExtensionCount > 0 && ci.ppEnabledExtensionNames) {
        exts = (const char **)calloc(ci.enabledExtensionCount, sizeof(char *));
        if (!exts) return VK_ERROR_OUT_OF_HOST_MEMORY;
        uint32_t out = 0;
        for (uint32_t i = 0; i < ci.enabledExtensionCount; i++) {
            if (strcmp(ci.ppEnabledExtensionNames[i], VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME) != 0) {
                exts[out++] = ci.ppEnabledExtensionNames[i];
            }
        }
        ci.enabledExtensionCount = out;
        ci.ppEnabledExtensionNames = exts;
    }

    VkBaseOutStructure *removed_prev = NULL;
    VkBaseOutStructure *removed_node = NULL;
    VkBaseOutStructure *prev = (VkBaseOutStructure *)&ci;
    for (VkBaseOutStructure *cur = (VkBaseOutStructure *)ci.pNext; cur; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT) {
            removed_prev = prev;
            removed_node = cur;
            prev->pNext = cur->pNext;
            break;
        }
        prev = cur;
    }

    VkResult r = g_real_create_device(pd, &ci, pAlloc, pDevice);
    if (removed_prev && removed_prev != (VkBaseOutStructure *)&ci) {
        removed_prev->pNext = removed_node;
    }
    free(exts);
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL shim_CreateGraphicsPipelines(
    VkDevice dev, VkPipelineCache cache, uint32_t count,
    const VkGraphicsPipelineCreateInfo *pCreateInfos,
    const VkAllocationCallbacks *pAlloc, VkPipeline *pPipelines)
{
    VkGraphicsPipelineCreateInfo *infos =
        (VkGraphicsPipelineCreateInfo *)calloc(count ? count : 1, sizeof(*infos));
    VkPipelineVertexInputStateCreateInfo *vis =
        (VkPipelineVertexInputStateCreateInfo *)calloc(count ? count : 1, sizeof(*vis));
    VkBaseOutStructure **saved_prev =
        (VkBaseOutStructure **)calloc(count ? count : 1, sizeof(*saved_prev));
    VkBaseOutStructure **saved_node =
        (VkBaseOutStructure **)calloc(count ? count : 1, sizeof(*saved_node));
    if (!infos || !vis || !saved_prev || !saved_node) {
        free(infos); free(vis); free(saved_prev); free(saved_node);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    for (uint32_t i = 0; i < count; i++) {
        infos[i] = pCreateInfos[i];
        if (infos[i].pVertexInputState && infos[i].pVertexInputState->pNext) {
            vis[i] = *infos[i].pVertexInputState;
            VkBaseOutStructure *prev = (VkBaseOutStructure *)&vis[i];
            for (VkBaseOutStructure *cur = (VkBaseOutStructure *)vis[i].pNext; cur; cur = cur->pNext) {
                if (cur->sType == VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT) {
                    if (prev != (VkBaseOutStructure *)&vis[i]) {
                        saved_prev[i] = prev;
                        saved_node[i] = cur;
                    }
                    prev->pNext = cur->pNext;
                    break;
                }
                prev = cur;
            }
            infos[i].pVertexInputState = &vis[i];
        }
    }

    VkResult r = g_real_create_gfx_pipelines(dev, cache, count, infos, pAlloc, pPipelines);
    for (uint32_t i = 0; i < count; i++) {
        if (saved_prev[i]) saved_prev[i]->pNext = saved_node[i];
    }
    free(saved_node);
    free(saved_prev);
    free(vis);
    free(infos);
    return r;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL shim_GetDeviceProcAddr(VkDevice dev, const char *pName) {
    PFN_vkVoidFunction fn = g_real_gdpa(dev, pName);
    if (fn && pName && strcmp(pName, "vkCreateGraphicsPipelines") == 0) {
        g_real_create_gfx_pipelines = (PFN_vkCreateGraphicsPipelines)fn;
        return (PFN_vkVoidFunction)shim_CreateGraphicsPipelines;
    }
    return fn;
}

static VKAPI_ATTR VkResult VKAPI_CALL shim_EnumerateInstanceVersion(uint32_t *pApiVersion) {
    if (!pApiVersion) return VK_ERROR_INITIALIZATION_FAILED;
    *pApiVersion = VK_MAKE_VERSION(1, 3, 247);
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL shim_EnumerateInstanceLayerProperties(uint32_t *pCount, VkLayerProperties *pProps) {
    (void)pProps;
    if (pCount) *pCount = 0;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL shim_EnumerateInstanceExtensionProperties(
    const char *pLayerName, uint32_t *pCount, VkExtensionProperties *pProps) {
    pthread_once(&g_once, init_mali_vk);
    if (!g_vk) { if (pCount) *pCount = 0; return VK_ERROR_INITIALIZATION_FAILED; }
    return g_vk->EnumerateInstanceExtensionProperties(pLayerName, pCount, pProps);
}

static VKAPI_ATTR VkResult VKAPI_CALL shim_CreateInstance(
    const VkInstanceCreateInfo *pCreateInfo, const VkAllocationCallbacks *pAlloc, VkInstance *pInstance) {
    pthread_once(&g_once, init_mali_vk);
    if (!g_vk) return VK_ERROR_INITIALIZATION_FAILED;
    return g_vk->CreateInstance(pCreateInfo, pAlloc, pInstance);
}

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *pName) {
    pthread_once(&g_once, init_mali_vk);
    if (!g_vk || !pName) return NULL;
    if (strcmp(pName, "vkGetInstanceProcAddr") == 0) return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (instance == VK_NULL_HANDLE) {
        if (strcmp(pName, "vkEnumerateInstanceVersion") == 0) return (PFN_vkVoidFunction)shim_EnumerateInstanceVersion;
        if (strcmp(pName, "vkEnumerateInstanceLayerProperties") == 0) return (PFN_vkVoidFunction)shim_EnumerateInstanceLayerProperties;
        if (strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0) return (PFN_vkVoidFunction)shim_EnumerateInstanceExtensionProperties;
        if (strcmp(pName, "vkCreateInstance") == 0) return (PFN_vkVoidFunction)shim_CreateInstance;
    }
    PFN_vkVoidFunction fn = g_vk->GetInstanceProcAddr(instance, pName);
    if (!fn) return NULL;
    if (strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0) {
        g_real_enum_dev_exts = (PFN_vkEnumerateDeviceExtensionProperties)fn;
        return (PFN_vkVoidFunction)shim_EnumerateDeviceExtensionProperties;
    }
    if (strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0 ||
        strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0) {
        g_real_get_props2 = (PFN_vkGetPhysicalDeviceProperties2)fn;
        return (PFN_vkVoidFunction)shim_GetPhysicalDeviceProperties2;
    }
    if (strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0 ||
        strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0) {
        g_real_get_feats2 = (PFN_vkGetPhysicalDeviceFeatures2)fn;
        return (PFN_vkVoidFunction)shim_GetPhysicalDeviceFeatures2;
    }
    if (strcmp(pName, "vkCreateDevice") == 0) {
        g_real_create_device = (PFN_vkCreateDevice)fn;
        return (PFN_vkVoidFunction)shim_CreateDevice;
    }
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        g_real_gdpa = (PFN_vkGetDeviceProcAddr)fn;
        return (PFN_vkVoidFunction)shim_GetDeviceProcAddr;
    }
    if (strcmp(pName, "vkCreateGraphicsPipelines") == 0) {
        g_real_create_gfx_pipelines = (PFN_vkCreateGraphicsPipelines)fn;
        return (PFN_vkVoidFunction)shim_CreateGraphicsPipelines;
    }
    return fn;
}
