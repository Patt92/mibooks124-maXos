/* mfadreno_vk.h - inside the Adreno render path: the Vulkan device and what the parts share. */
#ifndef MFADRENO_VK_H
#define MFADRENO_VK_H

#include "mfadreno.h"

#include <vulkan/vulkan.h>

#define VK_DEVICE_FUNCTIONS(X) \
    X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceFeatures2) X(CreateDevice) X(GetDeviceQueue) X(CreateImage) X(DestroyImage) \
    X(GetImageMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindImageMemory) X(CreateImageView) X(DestroyImageView) X(CreateBuffer) \
    X(DestroyBuffer) X(BindBufferMemory) X(GetBufferMemoryRequirements) X(GetBufferDeviceAddress) X(MapMemory) X(CreateDescriptorSetLayout) \
    X(CreateDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreatePipelineLayout) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreatePipelineCache) X(DestroyPipelineCache) X(GetPipelineCacheData) X(CreateSampler) X(CreateCommandPool) \
    X(ResetCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(QueueSubmit) X(CreateFence) X(ResetFences) \
    X(WaitForFences) X(CmdBeginRendering) X(CmdEndRendering) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdSetViewport) \
    X(CmdSetScissor) X(CmdSetCullMode) X(CmdSetFrontFace) X(CmdSetPrimitiveTopology) X(CmdSetPrimitiveRestartEnable) X(CmdSetDepthTestEnable) \
    X(CmdSetDepthWriteEnable) X(CmdSetDepthCompareOp) X(CmdSetDepthBiasEnable) X(CmdSetDepthBias) X(CmdSetStencilTestEnable) X(CmdSetStencilOp) \
    X(CmdSetStencilCompareMask) X(CmdSetStencilWriteMask) X(CmdSetStencilReference) X(CmdSetBlendConstants) X(CmdBindVertexBuffers2) \
    X(CmdBindIndexBuffer) X(CmdDraw) X(CmdDrawIndexed) X(CmdPipelineBarrier) X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer)

struct mfadreno_vk {
#define X(n) PFN_vk##n n;
    VK_DEVICE_FUNCTIONS(X)
#undef X
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    uint32_t shared_type, local_type; /* memory types: mapped uncached; any */
};
extern struct mfadreno_vk mfadreno_vk;

/* One descriptor set per stage (0 vertex, 1 fragment), all with this layout. */
enum {
    BIND_UBO = 0,       /* buffers read at fixed places only, by [[buffer(n)]] */
    BIND_TEXTURE = 31,  /* by [[texture(n)]] */
    BIND_SAMPLER = 47,  /* by [[sampler(n)]], then the function's constexpr samplers */
    BIND_FETCH = 71,    /* render targets the function reads */
    BIND_COUNT = 75,
    MAX_SAMPLERS = 24,
    MAX_POINTERS = 16,  /* other buffers: their addresses are pushed, 128 bytes per stage */
    PUSH_STAGE = 128,
    MAX_UBO = 65536,
};

struct mfadreno_stage {
    struct mf_air_info air;
    struct mfcs_sampler inline_samplers[MF_AIR_MAX_INLINE_SAMPLERS];
    uint32_t ubo_bytes[31];   /* bytes read of a buffer bound as uniform buffer, 0: not one */
    uint8_t pointer[MAX_POINTERS]; /* buffer slots whose address is pushed */
    uint32_t pointers;
    uint32_t written;         /* buffer slots the function writes */
};
struct mfadreno_program {
    struct mfadreno_stage vs, fs;
    VkPipeline pipeline;
};

VkFormat mfadreno_pixel_format(uint32_t mtl);   /* VK_FORMAT_UNDEFINED: not supported */
VkFormat mfadreno_vertex_format(uint8_t mtl);

/* Programs kept over processes (mfadreno_cache.c). The key also names both functions to Vulkan. */
enum { MFADRENO_KEY_BYTES = 32 };
/* false: this process has no cache directory */
bool mfadreno_cache_key(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc, const struct mf_air_constants *fs_fc,
                        uint8_t key[MFADRENO_KEY_BYTES]);
/* Fills everything of p but the pipeline; the caller destroys the cache. */
bool mfadreno_cache_load(const uint8_t key[MFADRENO_KEY_BYTES], struct mfadreno_program *p, VkPipelineCache *cache);
void mfadreno_cache_store(const uint8_t key[MFADRENO_KEY_BYTES], const struct mfadreno_program *p, VkPipelineCache cache);

/* Memory (mfadreno_mem.c); the caller holds mfadreno_lock. */
void mfadreno_lock(void);
void mfadreno_unlock(void);
void mfadreno_cache_flush(const void *p, size_t bytes);
struct mfadreno_import {
    VkBuffer buffer;       /* over all of the object */
    VkDeviceMemory memory;
    uint64_t address;      /* GPU address of byte 0 of the object */
    uint32_t skew;         /* bytes from the start of memory and buffer to it */
    uint8_t *host;
    uint64_t bytes;
};
/* The object behind a plug-in handle. serial: the pass that uses it; imports of older passes may be dropped for room. */
const struct mfadreno_import *mfadreno_object(uint32_t handle, uint32_t serial, char *err, size_t err_size);
/* Memory of one pass that the CPU writes and the GPU reads. */
struct mfadreno_upload {
    void *host;
    VkBuffer buffer;
    uint64_t offset, address;
};
bool mfadreno_upload(uint32_t bytes, struct mfadreno_upload *u);
void mfadreno_upload_reset(void);
/* A tiled image of the driver's own (textures and colour attachments the GPU cannot use in place, depth and stencil), kept for later passes. */
struct mfadreno_image {
    VkImage image;
    VkImageView view;
};
bool mfadreno_scratch_image(VkFormat format, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels, uint32_t swizzle, bool attachment, uint32_t serial,
                            struct mfadreno_image *out);
VkSampler mfadreno_sampler(const struct mfcs_sampler *s);
VkComponentMapping mfadreno_swizzle(uint32_t swizzle);

#endif
