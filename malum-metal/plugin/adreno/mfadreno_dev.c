/* mfadreno_dev.c - the Vulkan device of the Adreno render path (mfadreno.h) and the tables from Metal's formats to Vulkan's. */
#include "mfadreno_vk.h"

#include "mfcpu_render.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *name);

extern void (*tu_malum_report)(const char *message); /* malum-metal/mesa/turnip/tu_knl_malum.cc */

struct mfadreno_vk mfadreno_vk;
#define vk mfadreno_vk
static bool ready;
static const char kOff[] = "/private/var/db/malum_gpu_off";

VkFormat mfadreno_pixel_format(uint32_t mtl) {
    switch (mtl) {
    case 1: return VK_FORMAT_A8_UNORM;
    case 10: return VK_FORMAT_R8_UNORM;
    case 12: return VK_FORMAT_R8_SNORM;
    case 13: return VK_FORMAT_R8_UINT;
    case 14: return VK_FORMAT_R8_SINT;
    case 20: return VK_FORMAT_R16_UNORM;
    case 22: return VK_FORMAT_R16_SNORM;
    case 23: return VK_FORMAT_R16_UINT;
    case 24: return VK_FORMAT_R16_SINT;
    case 25: return VK_FORMAT_R16_SFLOAT;
    case 30: return VK_FORMAT_R8G8_UNORM;
    case 32: return VK_FORMAT_R8G8_SNORM;
    case 33: return VK_FORMAT_R8G8_UINT;
    case 34: return VK_FORMAT_R8G8_SINT;
    case 53: return VK_FORMAT_R32_UINT;
    case 54: return VK_FORMAT_R32_SINT;
    case 55: return VK_FORMAT_R32_SFLOAT;
    case 60: return VK_FORMAT_R16G16_UNORM;
    case 62: return VK_FORMAT_R16G16_SNORM;
    case 63: return VK_FORMAT_R16G16_UINT;
    case 64: return VK_FORMAT_R16G16_SINT;
    case 65: return VK_FORMAT_R16G16_SFLOAT;
    case 70: return VK_FORMAT_R8G8B8A8_UNORM;
    case 71: return VK_FORMAT_R8G8B8A8_SRGB;
    case 72: return VK_FORMAT_R8G8B8A8_SNORM;
    case 73: return VK_FORMAT_R8G8B8A8_UINT;
    case 74: return VK_FORMAT_R8G8B8A8_SINT;
    case 80: return VK_FORMAT_B8G8R8A8_UNORM;
    case 81: return VK_FORMAT_B8G8R8A8_SRGB;
    case 90: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 91: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
    case 92: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 93: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case 94: return VK_FORMAT_A2R10G10B10_UNORM_PACK32;
    case 103: return VK_FORMAT_R32G32_UINT;
    case 104: return VK_FORMAT_R32G32_SINT;
    case 105: return VK_FORMAT_R32G32_SFLOAT;
    case 110: return VK_FORMAT_R16G16B16A16_UNORM;
    case 112: return VK_FORMAT_R16G16B16A16_SNORM;
    case 113: return VK_FORMAT_R16G16B16A16_UINT;
    case 114: return VK_FORMAT_R16G16B16A16_SINT;
    case 115: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 123: return VK_FORMAT_R32G32B32A32_UINT;
    case 124: return VK_FORMAT_R32G32B32A32_SINT;
    case 125: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 130: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case 131: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case 132: return VK_FORMAT_BC2_UNORM_BLOCK;
    case 133: return VK_FORMAT_BC2_SRGB_BLOCK;
    case 134: return VK_FORMAT_BC3_UNORM_BLOCK;
    case 135: return VK_FORMAT_BC3_SRGB_BLOCK;
    case 140: return VK_FORMAT_BC4_UNORM_BLOCK;
    case 141: return VK_FORMAT_BC4_SNORM_BLOCK;
    case 142: return VK_FORMAT_BC5_UNORM_BLOCK;
    case 143: return VK_FORMAT_BC5_SNORM_BLOCK;
    case 150: return VK_FORMAT_BC6H_SFLOAT_BLOCK;
    case 151: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case 152: return VK_FORMAT_BC7_UNORM_BLOCK;
    case 153: return VK_FORMAT_BC7_SRGB_BLOCK;
    case 170: return VK_FORMAT_EAC_R11_UNORM_BLOCK;
    case 172: return VK_FORMAT_EAC_R11_SNORM_BLOCK;
    case 174: return VK_FORMAT_EAC_R11G11_UNORM_BLOCK;
    case 176: return VK_FORMAT_EAC_R11G11_SNORM_BLOCK;
    case 178: return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
    case 179: return VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
    case 180: return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
    case 181: return VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK;
    case 182: return VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;
    case 183: return VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK;
    case 186: return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
    case 188: return VK_FORMAT_ASTC_5x5_SRGB_BLOCK;
    case 190: return VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
    case 194: return VK_FORMAT_ASTC_8x8_SRGB_BLOCK;
    case 198: return VK_FORMAT_ASTC_10x10_SRGB_BLOCK;
    case 200: return VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
    case 204: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case 206: return VK_FORMAT_ASTC_5x5_UNORM_BLOCK;
    case 208: return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
    case 212: return VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
    case 216: return VK_FORMAT_ASTC_10x10_UNORM_BLOCK;
    case 218: return VK_FORMAT_ASTC_12x12_UNORM_BLOCK;
    default: return VK_FORMAT_UNDEFINED;
    }
}

VkFormat mfadreno_vertex_format(uint8_t mtl) {
    static const VkFormat formats[54] = { /* MTLVertexFormat */
        [1] = VK_FORMAT_R8G8_UINT, [2] = VK_FORMAT_R8G8B8_UINT, [3] = VK_FORMAT_R8G8B8A8_UINT, [4] = VK_FORMAT_R8G8_SINT, [5] = VK_FORMAT_R8G8B8_SINT,
        [6] = VK_FORMAT_R8G8B8A8_SINT, [7] = VK_FORMAT_R8G8_UNORM, [8] = VK_FORMAT_R8G8B8_UNORM, [9] = VK_FORMAT_R8G8B8A8_UNORM,
        [10] = VK_FORMAT_R8G8_SNORM, [11] = VK_FORMAT_R8G8B8_SNORM, [12] = VK_FORMAT_R8G8B8A8_SNORM, [13] = VK_FORMAT_R16G16_UINT,
        [14] = VK_FORMAT_R16G16B16_UINT, [15] = VK_FORMAT_R16G16B16A16_UINT, [16] = VK_FORMAT_R16G16_SINT, [17] = VK_FORMAT_R16G16B16_SINT,
        [18] = VK_FORMAT_R16G16B16A16_SINT, [19] = VK_FORMAT_R16G16_UNORM, [20] = VK_FORMAT_R16G16B16_UNORM, [21] = VK_FORMAT_R16G16B16A16_UNORM,
        [22] = VK_FORMAT_R16G16_SNORM, [23] = VK_FORMAT_R16G16B16_SNORM, [24] = VK_FORMAT_R16G16B16A16_SNORM, [25] = VK_FORMAT_R16G16_SFLOAT,
        [26] = VK_FORMAT_R16G16B16_SFLOAT, [27] = VK_FORMAT_R16G16B16A16_SFLOAT, [28] = VK_FORMAT_R32_SFLOAT, [29] = VK_FORMAT_R32G32_SFLOAT,
        [30] = VK_FORMAT_R32G32B32_SFLOAT, [31] = VK_FORMAT_R32G32B32A32_SFLOAT, [32] = VK_FORMAT_R32_SINT, [33] = VK_FORMAT_R32G32_SINT,
        [34] = VK_FORMAT_R32G32B32_SINT, [35] = VK_FORMAT_R32G32B32A32_SINT, [36] = VK_FORMAT_R32_UINT, [37] = VK_FORMAT_R32G32_UINT,
        [38] = VK_FORMAT_R32G32B32_UINT, [39] = VK_FORMAT_R32G32B32A32_UINT, [40] = VK_FORMAT_A2B10G10R10_SNORM_PACK32,
        [41] = VK_FORMAT_A2B10G10R10_UNORM_PACK32, [42] = VK_FORMAT_B8G8R8A8_UNORM, [45] = VK_FORMAT_R8_UINT, [46] = VK_FORMAT_R8_SINT,
        [47] = VK_FORMAT_R8_UNORM, [48] = VK_FORMAT_R8_SNORM, [49] = VK_FORMAT_R16_UINT, [50] = VK_FORMAT_R16_SINT, [51] = VK_FORMAT_R16_UNORM,
        [52] = VK_FORMAT_R16_SNORM, [53] = VK_FORMAT_R16_SFLOAT};
    return mtl < 54 ? formats[mtl] : VK_FORMAT_UNDEFINED;
}

static bool memory_types(void) {
    VkPhysicalDeviceMemoryProperties p;
    vk.GetPhysicalDeviceMemoryProperties(vk.physical, &p);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < p.memoryTypeCount; ++i)
        if ((p.memoryTypes[i].propertyFlags & want) == want) {
            vk.shared_type = vk.local_type = i;
            return true;
        }
    return false;
}

static VkResult create_device(void) {
    static const float priority = 1.0f;
    static const char *const extensions[] = {"VK_EXT_image_drm_format_modifier", "VK_EXT_rasterization_order_attachment_access",
                                             "VK_EXT_dynamic_rendering_unused_attachments", "VK_KHR_dynamic_rendering_local_read",
                                             "VK_KHR_vertex_attribute_divisor", "VK_KHR_maintenance5", "VK_EXT_extended_dynamic_state3"};
    /* everything the driver has, but no bounds checks in every access: the kernel confines the process to its own memory */
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT dynamic = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceMaintenance5Features m5 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES, .pNext = &dynamic};
    VkPhysicalDeviceVertexAttributeDivisorFeatures divisor = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES, .pNext = &m5};
    VkPhysicalDeviceDynamicRenderingLocalReadFeatures local = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES,
                                                               .pNext = &divisor};
    VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT unused = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT, .pNext = &local};
    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT order = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT, .pNext = &unused};
    VkPhysicalDeviceVulkan13Features v13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &order};
    VkPhysicalDeviceVulkan12Features v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &v13};
    VkPhysicalDeviceVulkan11Features v11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &v12};
    VkPhysicalDeviceFeatures2 all = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v11};
    vk.GetPhysicalDeviceFeatures2(vk.physical, &all);
    all.features.robustBufferAccess = VK_FALSE;
    v13.robustImageAccess = VK_FALSE;
    const VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &priority};
    const VkDeviceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &all, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
                                     .enabledExtensionCount = sizeof(extensions) / sizeof(extensions[0]), .ppEnabledExtensionNames = extensions};
    return vk.CreateDevice(vk.physical, &info, NULL, &vk.device);
}

static VkResult create_table_layout(void) {
    const VkShaderStageFlags all = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding b[BIND_TABLE_COUNT] = {{BIND_TABLE_TEXTURE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, TABLE_TEXTURES, all, NULL},
                                               {BIND_TABLE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLER, TABLE_SAMPLERS, all, NULL},
                                               {BIND_TABLE_STORED, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, TABLE_TEXTURES, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                               {BIND_TABLE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, TABLE_TEXTURES, all, NULL},
                                               {BIND_TABLE_BUFFER_STORED, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, TABLE_TEXTURES, all, NULL}};
    const VkDescriptorBindingFlags part = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT, flags[BIND_TABLE_COUNT] = {part, part, part, part, part};
    const VkDescriptorSetLayoutBindingFlagsCreateInfo extra = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                                                               .bindingCount = BIND_TABLE_COUNT, .pBindingFlags = flags};
    const VkDescriptorSetLayoutCreateInfo set = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .pNext = &extra, .bindingCount = BIND_TABLE_COUNT,
                                                 .pBindings = b};
    return vk.CreateDescriptorSetLayout(vk.device, &set, NULL, &vk.table_layout);
}
static VkResult create_layout(void) {
    const VkResult table = create_table_layout();
    if (table != VK_SUCCESS) return table;
    VkDescriptorSetLayoutBinding b[BIND_COUNT];
    VkDescriptorBindingFlags flags[BIND_COUNT];
    for (uint32_t i = 0; i < BIND_COUNT; ++i) {
        const VkDescriptorType type = i < BIND_TEXTURE   ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                      : i < BIND_SAMPLER ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                                      : i < BIND_FETCH   ? VK_DESCRIPTOR_TYPE_SAMPLER
                                                         : VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        b[i] = (VkDescriptorSetLayoutBinding){.binding = i, .descriptorType = type, .descriptorCount = 1,
                                              .stageFlags = type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT ? VK_SHADER_STAGE_FRAGMENT_BIT
                                                                                                         : VK_SHADER_STAGE_ALL_GRAPHICS};
        flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    }
    const VkDescriptorSetLayoutBindingFlagsCreateInfo extra = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                                                               .bindingCount = BIND_COUNT, .pBindingFlags = flags};
    const VkDescriptorSetLayoutCreateInfo set = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .pNext = &extra, .bindingCount = BIND_COUNT,
                                                 .pBindings = b};
    const VkResult r = vk.CreateDescriptorSetLayout(vk.device, &set, NULL, &vk.set_layout);
    if (r != VK_SUCCESS) return r;
    const VkDescriptorSetLayout sets[3] = {vk.set_layout, vk.set_layout, vk.table_layout};
    const VkPushConstantRange push = {VK_SHADER_STAGE_ALL_GRAPHICS, 0, 2 * PUSH_STAGE};
    const VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 3, .pSetLayouts = sets,
                                               .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    return vk.CreatePipelineLayout(vk.device, &layout, NULL, &vk.layout);
}
static VkResult create_kernel_layout(void) {
    VkDescriptorSetLayoutBinding b[BIND_KERNEL_COUNT];
    VkDescriptorBindingFlags flags[BIND_KERNEL_COUNT];
    for (uint32_t i = 0; i < BIND_KERNEL_COUNT; ++i) {
        b[i] = (VkDescriptorSetLayoutBinding){.binding = i, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
                                              .descriptorType = i < BIND_TEXTURE   ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                                                : i < BIND_SAMPLER ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                                                                : i < BIND_STORE   ? VK_DESCRIPTOR_TYPE_SAMPLER
                                                                                   : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    }
    const VkDescriptorSetLayoutBindingFlagsCreateInfo extra = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                                                               .bindingCount = BIND_KERNEL_COUNT, .pBindingFlags = flags};
    const VkDescriptorSetLayoutCreateInfo set = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .pNext = &extra,
                                                 .bindingCount = BIND_KERNEL_COUNT, .pBindings = b};
    const VkResult r = vk.CreateDescriptorSetLayout(vk.device, &set, NULL, &vk.kernel_set_layout);
    if (r != VK_SUCCESS) return r;
    const VkDescriptorSetLayout sets[2] = {vk.kernel_set_layout, vk.table_layout};
    const VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 2 * PUSH_STAGE};
    const VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2,
                                               .pSetLayouts = sets, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    return vk.CreatePipelineLayout(vk.device, &layout, NULL, &vk.kernel_layout);
}

static void report(const char *message) { mfcpu_log("GPU: %s", message); }

static void open_device(void) {
    tu_malum_report = report;
    if (access(kOff, F_OK) == 0) {
        mfcpu_log("CPU: %s exists, drawing on the CPU", kOff);
        return;
    }
    const PFN_vkCreateInstance create = (PFN_vkCreateInstance)vk_icdGetInstanceProcAddr(NULL, "vkCreateInstance");
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pEngineName = "Malum", .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance = NULL;
    VkResult r = create ? create(&info, NULL, &instance) : VK_ERROR_INITIALIZATION_FAILED;
    const char *step = "instance";
    uint32_t count = 1;
    if (r == VK_SUCCESS) {
        const PFN_vkEnumeratePhysicalDevices enumerate =
            (PFN_vkEnumeratePhysicalDevices)vk_icdGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
        step = "GPU";
        r = enumerate(instance, &count, &vk.physical);
        if (r == VK_SUCCESS && !count) r = VK_ERROR_INCOMPATIBLE_DRIVER;
    }
#define X(n) \
    if (r == VK_SUCCESS && !(vk.n = (PFN_vk##n)vk_icdGetInstanceProcAddr(instance, "vk" #n))) step = "vk" #n, r = VK_ERROR_EXTENSION_NOT_PRESENT;
    VK_DEVICE_FUNCTIONS(X)
#undef X
    if (r == VK_SUCCESS) step = "device", r = create_device();
    if (r == VK_SUCCESS) step = "memory types", r = memory_types() ? VK_SUCCESS : VK_ERROR_UNKNOWN;
    if (r == VK_SUCCESS) step = "layout", r = create_layout();
    if (r == VK_SUCCESS) r = create_kernel_layout();
    if (r != VK_SUCCESS) {
        mfcpu_log("CPU: no Adreno GPU (%s: %d), drawing on the CPU", step, r);
        return;
    }
    vk.GetDeviceQueue(vk.device, 0, 0, &vk.queue);
    ready = true;
    mfcpu_log("GPU: Adreno 680 render path ready");
}

bool mfadreno_dev_ready(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, open_device);
    return ready;
}

bool mfadreno_knob(char c) {
    static char letters[16];
    static uint64_t looked;
    const uint64_t now = mfcpu_now_us();
    if (!looked || now - __atomic_load_n(&looked, __ATOMIC_RELAXED) > 1000000u) {
        char in[sizeof(letters)] = "";
        FILE *f = fopen("/private/tmp/malum_gpu_knobs", "r");
        if (f) {
            if (!fgets(in, sizeof(in), f)) in[0] = 0;
            fclose(f);
        }
        memcpy(letters, in, sizeof(letters));
        __atomic_store_n(&looked, now, __ATOMIC_RELAXED);
    }
    return strchr(letters, c) != NULL;
}
