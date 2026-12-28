/* On the device: Turnip (Vulkan) on the service MalumAccelerator. Clears an image, draws a triangle that covers it with a shader that writes each pixel's
 * position, copies both into memory and compares every pixel. Then draws into memory of this program, which must stay as it was outside of the image.
 * The shaders are SPIR-V from tests/adreno/ (scripts/build-turnip.py --tests). TU_DEBUG=gmem or sysmem chooses the way of rendering.
 *   turnip-test [width height] */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <vulkan/vulkan.h>

#include "turnip_test_vert.h"
#include "turnip_test_frag.h"

extern PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *name);
#define CHECK(x) do { const VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("FAIL line %d: %s = %d\n", __LINE__, #x, r_); exit(1); } } while (0)
#define FUNCTIONS(X) X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceMemoryProperties) X(CreateDevice) \
    X(GetDeviceQueue) X(CreateImage) X(GetImageMemoryRequirements) X(AllocateMemory) X(BindImageMemory) X(CreateImageView) X(CreateBuffer) \
    X(GetBufferMemoryRequirements) X(BindBufferMemory) X(MapMemory) X(InvalidateMappedMemoryRanges) X(CreateRenderPass) X(CreateFramebuffer) \
    X(CreateShaderModule) X(CreatePipelineLayout) X(CreateGraphicsPipelines) X(CreateCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) \
    X(EndCommandBuffer) X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdBindPipeline) X(CmdDraw) X(CmdCopyImageToBuffer) X(CmdPipelineBarrier) \
    X(QueueSubmit) X(CreateFence) X(WaitForFences) X(ResetFences) X(DestroyDevice) \
    X(CmdSetViewport) X(CmdSetScissor)
#define DECLARE(n) static PFN_vk##n n;
FUNCTIONS(DECLARE)

static double now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }
static VkPhysicalDeviceMemoryProperties memory_types;
static uint32_t memory_type(uint32_t allowed, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < memory_types.memoryTypeCount; ++i)
        if ((allowed >> i & 1u) && (memory_types.memoryTypes[i].propertyFlags & want) == want) return i;
    printf("FAIL: no memory type 0x%x\n", want);
    exit(1);
}

static void set_area(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    CmdSetViewport(cb, 0, 1, &(VkViewport){0, 0, w, h, 0, 1});
    CmdSetScissor(cb, 0, 1, &(VkRect2D){{0, 0}, {w, h / 2}});
}

/* An image of w x h in the program's memory, loaded and half drawn over. spare: rows behind it that belong to the import. Returns the wrong pixels,
 * those outside of the image included. */
static uint32_t draw_into_host(VkDevice d, VkQueue queue, VkCommandBuffer cb, VkFence fence, VkPipeline pipeline, VkFormat format, uint32_t w, uint32_t h,
                               uint32_t spare) {
    enum { ROW = 1024 }; /* pixels; a page */
    const bool bgra = format == VK_FORMAT_B8G8R8A8_UNORM;
    const size_t bytes = 4ull * ROW * (h + spare);
    uint32_t *const host = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (host == MAP_FAILED) { puts("FAIL: mmap"); exit(1); }
    for (size_t i = 0; i < bytes / 4; ++i) host[i] = 0xff000000u | (uint32_t)i;
    for (uintptr_t a = (uintptr_t)host; a < (uintptr_t)host + bytes; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    VkDeviceMemory memory;
    CHECK(AllocateMemory(d, &(VkMemoryAllocateInfo){.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &(VkImportMemoryHostPointerInfoEXT){.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, .pHostPointer = host},
        .allocationSize = bytes, .memoryTypeIndex = memory_type(~0u, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)}, NULL, &memory));
    VkImage image;
    CHECK(CreateImage(d, &(VkImageCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &(VkImageDrmFormatModifierExplicitCreateInfoEXT){.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
            .drmFormatModifier = 0 /* linear */, .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &(VkSubresourceLayout){.rowPitch = 4 * ROW}},
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = 1,
        .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT}, NULL, &image));
    CHECK(BindImageMemory(d, image, memory, 0));
    VkImageView view;
    CHECK(CreateImageView(d, &(VkImageViewCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}, NULL, &view));
    VkRenderPass pass;
    CHECK(CreateRenderPass(d, &(VkRenderPassCreateInfo){.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
        .pAttachments = &(VkAttachmentDescription){.format = format, .samples = 1, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_GENERAL,
            .finalLayout = VK_IMAGE_LAYOUT_GENERAL},
        .subpassCount = 1, .pSubpasses = &(VkSubpassDescription){.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
            .pColorAttachments = &(VkAttachmentReference){0, VK_IMAGE_LAYOUT_GENERAL}}}, NULL, &pass));
    VkFramebuffer framebuffer;
    CHECK(CreateFramebuffer(d, &(VkFramebufferCreateInfo){.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass, .attachmentCount = 1,
        .pAttachments = &view, .width = w, .height = h, .layers = 1}, NULL, &framebuffer));
    CHECK(BeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}));
    CmdBeginRenderPass(cb, &(VkRenderPassBeginInfo){.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass, .framebuffer = framebuffer,
        .renderArea = {{0, 0}, {w, h}}}, VK_SUBPASS_CONTENTS_INLINE);
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    set_area(cb, w, h);
    CmdDraw(cb, 3, 1, 0, 0);
    CmdEndRenderPass(cb);
    CHECK(EndCommandBuffer(cb));
    CHECK(ResetFences(d, 1, &fence));
    CHECK(QueueSubmit(queue, 1, &(VkSubmitInfo){.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb}, fence));
    CHECK(WaitForFences(d, 1, &fence, VK_TRUE, 5000000000ull));
    for (uintptr_t a = (uintptr_t)host; a < (uintptr_t)host + bytes; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t wrong = 0;
    for (uint32_t y = 0; y < h + spare; ++y)
        for (uint32_t x = 0; x < ROW; ++x) {
            const uint32_t first = x & 255, third = (x >> 8) << 4 | (y >> 8), i = y * ROW + x;
            const uint32_t drawn = (bgra ? third : first) | (y & 255) << 8 | (bgra ? first : third) << 16 | 0xff000000u;
            const uint32_t want = x < w && y < h / 2 ? drawn : 0xff000000u | i;
            if (host[i] != want && wrong++ < 4) printf("  host pixel %u,%u: %08x, expected %08x\n", x, y, host[i], want);
        }
    printf("host memory %ux%u %s, %u spare rows: %u wrong\n", w, h, bgra ? "BGRA" : "RGBA", spare, wrong);
    return wrong; /* the objects go with the process */
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const uint32_t w = argc > 2 ? (uint32_t)atoi(argv[1]) : 512, h = argc > 2 ? (uint32_t)atoi(argv[2]) : 512;
    const double begin = now_ms();
    VkInstance instance;
    CHECK(((PFN_vkCreateInstance)vk_icdGetInstanceProcAddr(NULL, "vkCreateInstance"))(
        &(VkInstanceCreateInfo){.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                .pApplicationInfo = &(VkApplicationInfo){.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3}},
        NULL, &instance));
#define LOAD(n) if (!(n = (PFN_vk##n)vk_icdGetInstanceProcAddr(instance, "vk" #n))) { puts("FAIL: no vk" #n); return 1; }
    FUNCTIONS(LOAD)
    VkPhysicalDevice physical = NULL;
    uint32_t count = 1;
    CHECK(EnumeratePhysicalDevices(instance, &count, &physical));
    if (!count) { puts("FAIL: no GPU"); return 1; }
    VkPhysicalDeviceProperties p;
    GetPhysicalDeviceProperties(physical, &p);
    GetPhysicalDeviceMemoryProperties(physical, &memory_types);
    printf("%s, Vulkan %u.%u.%u\n", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
    VkDevice d;
    const float priority = 1;
    CHECK(CreateDevice(physical, &(VkDeviceCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &(VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &priority},
        /* host memory is taken without being announced as an extension */
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = (const char *const[]){VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME}},
        NULL, &d));
    VkQueue queue;
    GetDeviceQueue(d, 0, 0, &queue);
    printf("device ready after %.1f ms\n", now_ms() - begin);

    const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkImage image;
    CHECK(CreateImage(d, &(VkImageCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {w, h, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = 1, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT}, NULL, &image));
    VkMemoryRequirements need;
    GetImageMemoryRequirements(d, image, &need);
    VkDeviceMemory memory, read_memory;
    CHECK(AllocateMemory(d, &(VkMemoryAllocateInfo){.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
        .memoryTypeIndex = memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)}, NULL, &memory));
    CHECK(BindImageMemory(d, image, memory, 0));
    VkImageView view;
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    CHECK(CreateImageView(d, &(VkImageViewCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format, .subresourceRange = all}, NULL, &view));
    VkBuffer buffer;
    CHECK(CreateBuffer(d, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4ull * w * h, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT}, NULL,
                       &buffer));
    GetBufferMemoryRequirements(d, buffer, &need);
    CHECK(AllocateMemory(d, &(VkMemoryAllocateInfo){.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
        .memoryTypeIndex = memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)}, NULL, &read_memory));
    CHECK(BindBufferMemory(d, buffer, read_memory, 0));
    uint8_t *pixels;
    CHECK(MapMemory(d, read_memory, 0, VK_WHOLE_SIZE, 0, (void **)&pixels));

    VkRenderPass pass;
    CHECK(CreateRenderPass(d, &(VkRenderPassCreateInfo){.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
        .pAttachments = &(VkAttachmentDescription){.format = format, .samples = 1, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
        .subpassCount = 1, .pSubpasses = &(VkSubpassDescription){.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
            .pColorAttachments = &(VkAttachmentReference){0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}}}, NULL, &pass));
    VkFramebuffer framebuffer;
    CHECK(CreateFramebuffer(d, &(VkFramebufferCreateInfo){.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass, .attachmentCount = 1,
        .pAttachments = &view, .width = w, .height = h, .layers = 1}, NULL, &framebuffer));
    VkShaderModule vert, frag;
    CHECK(CreateShaderModule(d, &(VkShaderModuleCreateInfo){.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(turnip_test_vert),
        .pCode = turnip_test_vert}, NULL, &vert));
    CHECK(CreateShaderModule(d, &(VkShaderModuleCreateInfo){.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(turnip_test_frag),
        .pCode = turnip_test_frag}, NULL, &frag));
    VkPipelineLayout layout;
    CHECK(CreatePipelineLayout(d, &(VkPipelineLayoutCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}, NULL, &layout));
    const VkPipelineShaderStageCreateInfo stages[] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main"}};
    /* the same for images of the other byte order */
    VkRenderPass bgra_pass;
    CHECK(CreateRenderPass(d, &(VkRenderPassCreateInfo){.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
        .pAttachments = &(VkAttachmentDescription){.format = VK_FORMAT_B8G8R8A8_UNORM, .samples = 1, .finalLayout = VK_IMAGE_LAYOUT_GENERAL},
        .subpassCount = 1, .pSubpasses = &(VkSubpassDescription){.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
            .pColorAttachments = &(VkAttachmentReference){0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}}}, NULL, &bgra_pass));
    VkPipeline pipelines[2];
    double t = now_ms();
    for (int i = 0; i < 2; ++i)
        CHECK(CreateGraphicsPipelines(d, NULL, 1, &(VkGraphicsPipelineCreateInfo){.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = stages,
            .pVertexInputState = &(VkPipelineVertexInputStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO},
            .pInputAssemblyState = &(VkPipelineInputAssemblyStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST},
            .pViewportState = &(VkPipelineViewportStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                .scissorCount = 1},
            .pDynamicState = &(VkPipelineDynamicStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2,
                .pDynamicStates = (const VkDynamicState[]){VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}},
            .pRasterizationState = &(VkPipelineRasterizationStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1},
            .pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = 1},
            .pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                .pAttachments = &(VkPipelineColorBlendAttachmentState){.colorWriteMask = 15}},
            .layout = layout, .renderPass = i ? bgra_pass : pass}, NULL, &pipelines[i]));
    printf("two pipelines: %.1f ms\n", now_ms() - t);

    VkCommandPool pool;
    CHECK(CreateCommandPool(d, &(VkCommandPoolCreateInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}, NULL, &pool));
    VkCommandBuffer cb[8]; /* 0: draw and copy, 1: draw only, for the time, others: draw_into_host */
    CHECK(AllocateCommandBuffers(d, &(VkCommandBufferAllocateInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 8}, cb));
    for (int i = 0; i < 2; ++i) {
        CHECK(BeginCommandBuffer(cb[i], &(VkCommandBufferBeginInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT}));
        CmdBeginRenderPass(cb[i], &(VkRenderPassBeginInfo){.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass, .framebuffer = framebuffer,
            .renderArea = {{0, 0}, {w, h}}, .clearValueCount = 1, .pClearValues = &(VkClearValue){.color.float32 = {0.2f, 0.4f, 0.6f, 1}}}, VK_SUBPASS_CONTENTS_INLINE);
        CmdBindPipeline(cb[i], VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[0]);
        set_area(cb[i], w, h);
        CmdDraw(cb[i], 3, 1, 0, 0);
        CmdEndRenderPass(cb[i]);
        if (i == 0) {
            CmdPipelineBarrier(cb[i], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                &(VkMemoryBarrier){.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT},
                0, NULL, 0, NULL);
            CmdCopyImageToBuffer(cb[i], image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1,
                &(VkBufferImageCopy){.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}});
            CmdPipelineBarrier(cb[i], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                &(VkMemoryBarrier){.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT},
                0, NULL, 0, NULL);
        }
        CHECK(EndCommandBuffer(cb[i]));
    }
    VkFence fence;
    CHECK(CreateFence(d, &(VkFenceCreateInfo){.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}, NULL, &fence));
    t = now_ms();
    CHECK(QueueSubmit(queue, 1, &(VkSubmitInfo){.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb[0]}, fence));
    CHECK(WaitForFences(d, 1, &fence, VK_TRUE, 5000000000ull));
    printf("draw and copy %ux%u: %.2f ms\n", w, h, now_ms() - t);
    CHECK(InvalidateMappedMemoryRanges(d, 1, &(VkMappedMemoryRange){.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = read_memory, .size = VK_WHOLE_SIZE}));
    uint32_t wrong = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t *c = pixels + 4ull * (y * w + x);
            const uint8_t drawn[4] = {x & 255, y & 255, (x >> 8) << 4 | (y >> 8), 255}, cleared[4] = {51, 102, 153, 255};
            const uint8_t *want = y < h / 2 ? drawn : cleared;
            if (memcmp(c, want, 4) && wrong++ < 6)
                printf("  pixel %u,%u: %u %u %u %u, expected %u %u %u %u\n", x, y, c[0], c[1], c[2], c[3], want[0], want[1], want[2], want[3]);
        }
    printf("%u of %u pixels wrong\n", wrong, w * h);
    t = now_ms();
    for (int i = 0; i < 100; ++i) {
        CHECK(ResetFences(d, 1, &fence));
        CHECK(QueueSubmit(queue, 1, &(VkSubmitInfo){.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb[1]}, fence));
        CHECK(WaitForFences(d, 1, &fence, VK_TRUE, 5000000000ull));
    }
    printf("clear and draw: %.3f ms each\n", (now_ms() - t) / 100);
    static const uint32_t sizes[6][4] = {{1024, 32, 0, 0}, {1024, 30, 2, 0}, {1000, 29, 3, 0}, {1024, 30, 0, 0}, {1024, 32, 0, 1}, {1024, 30, 0, 1}};
    for (int i = 0; i < 6; ++i)
        wrong += draw_into_host(d, queue, cb[2 + i], fence, pipelines[sizes[i][3]], sizes[i][3] ? VK_FORMAT_B8G8R8A8_UNORM : format, sizes[i][0], sizes[i][1],
                                sizes[i][2]);
    puts(wrong ? "FAILED" : "ALL PASS");
    return wrong != 0;
}
