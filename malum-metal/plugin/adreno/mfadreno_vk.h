/* mfadreno_vk.h - inside the Adreno render path: the Vulkan device and what the parts share. */
#ifndef MFADRENO_VK_H
#define MFADRENO_VK_H

#include "mfadreno.h"

#include <vulkan/vulkan.h>

#define VK_DEVICE_FUNCTIONS(X) \
    X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceFeatures2) X(CreateDevice) X(GetDeviceQueue) X(CreateImage) X(DestroyImage) \
    X(GetImageMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindImageMemory) X(CreateImageView) X(DestroyImageView) X(CreateBuffer) X(CreateBufferView) X(DestroyBufferView) \
    X(DestroyBuffer) X(BindBufferMemory) X(GetBufferMemoryRequirements) X(GetBufferDeviceAddress) X(MapMemory) X(CreateDescriptorSetLayout) \
    X(CreateDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreatePipelineLayout) \
    X(CreateGraphicsPipelines) X(CreateComputePipelines) X(DestroyPipeline) X(CreatePipelineCache) X(DestroyPipelineCache) X(GetPipelineCacheData) X(CreateSampler) X(CreateCommandPool) \
    X(ResetCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(QueueSubmit) X(CreateFence) X(ResetFences) \
    X(WaitForFences) X(CmdBeginRendering) X(CmdEndRendering) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdSetViewport) \
    X(CmdSetScissor) X(CmdSetCullMode) X(CmdSetFrontFace) X(CmdSetPrimitiveTopology) X(CmdSetPrimitiveRestartEnable) X(CmdSetDepthTestEnable) \
    X(CmdSetDepthWriteEnable) X(CmdSetDepthCompareOp) X(CmdSetDepthBiasEnable) X(CmdSetDepthBias) X(CmdSetDepthClampEnableEXT) X(CmdSetDepthBoundsTestEnable) X(CmdSetDepthBounds) X(CmdSetStencilTestEnable) X(CmdSetStencilOp) \
    X(CmdSetStencilCompareMask) X(CmdSetStencilWriteMask) X(CmdSetStencilReference) X(CmdSetBlendConstants) X(CmdBindVertexBuffers2) \
    X(CmdBindIndexBuffer) X(CmdDraw) X(CmdDrawIndexed) X(CmdDispatch) X(CmdPipelineBarrier) X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer) X(CmdResolveImage) X(CmdCopyImage) X(CmdClearColorImage)

struct mfadreno_vk {
#define X(n) PFN_vk##n n;
    VK_DEVICE_FUNCTIONS(X)
#undef X
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    VkDescriptorSetLayout set_layout, kernel_set_layout, table_layout;
    VkPipelineLayout layout, kernel_layout;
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
    BIND_STORE = 71,    /* compute functions have one set, with the textures they write in place of the render targets */
    BIND_KERNEL_COUNT = 87,
    TABLE_SET = 2, TABLE_KERNEL_SET = 1, /* the set of all textures and samplers that buffers may name */
    BIND_TABLE_TEXTURE = 0, BIND_TABLE_SAMPLER = 1, BIND_TABLE_STORED = 2,
    BIND_TABLE_BUFFER = 3, BIND_TABLE_BUFFER_STORED = 4, BIND_TABLE_COUNT = 5, /* its entries that are texture_buffers */
    TABLE_TEXTURES = MF_AIR_TABLE_SLOT, TABLE_SAMPLERS = 256,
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
    uint32_t stored;          /* texture slots a compute function writes */
    bool stored_levels;       /* may write another mip level than the first */
    bool barriers;            /* its threads wait for each other */
    bool table;               /* takes textures or samplers out of buffers */
    bool table_stored;        /* and writes such textures */
    bool buffer_stored;       /* writes texture_buffers it takes out of buffers */
    bool global_stored;       /* writes to addresses it takes out of buffers */
    uint32_t reread;          /* textures of those written that the function reads too */
};
struct mfadreno_program {
    struct mfadreno_stage vs, fs; /* a compute function: vs */
    VkPipeline pipeline;
};

/* Making pipelines (mfadreno_pipe.c, mfadreno_kernel.c). kernel: NULL for render functions. */
struct nir_shader *mfadreno_from_air(const void *bitcode, size_t size, const char *name, const struct mf_air_constants *fc,
                                     const struct mfrp_linked_function *linked, unsigned linked_count, struct mf_air_varyings *varyings,
                                     const struct mfadreno_kernel_desc *kernel, struct mfadreno_stage *st, char *err, size_t err_size);
/* NULL, or why the function cannot run on the GPU. */
const char *mfadreno_lower_kernel(struct nir_shader *s, const struct mfadreno_kernel_desc *d, struct mfadreno_stage *st);
/* One of the two; a trap of the compiler comes back as *sig. */
VkResult mfadreno_create_pipeline(const VkGraphicsPipelineCreateInfo *render, const VkComputePipelineCreateInfo *kernel, VkPipelineCache cache,
                                  VkPipeline *out, int *sig);
bool mfadreno_on_deep_stack(void (*f)(void *), void *arg);

VkFormat mfadreno_pixel_format(uint32_t mtl);   /* VK_FORMAT_UNDEFINED: not supported */
VkFormat mfadreno_vertex_format(uint8_t mtl);

/* Programs kept over processes (mfadreno_cache.c). The key also names both functions to Vulkan. */
enum { MFADRENO_KEY_BYTES = 32 };
/* false: this process has no cache directory */
bool mfadreno_cache_key(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc, const struct mf_air_constants *fs_fc,
                        uint8_t key[MFADRENO_KEY_BYTES]);
/* The parts of a key: the compiler (false: no cache directory) and a function. */
struct blake3_hasher;
bool mfadreno_cache_begin(struct blake3_hasher *h);
void mfadreno_cache_function(struct blake3_hasher *h, const void *code, size_t size, const char *name, const struct mf_air_constants *constants,
                             const struct mfrp_linked_function *linked, unsigned linked_count);
/* Fills everything of p but the pipeline; the caller destroys the cache. */
bool mfadreno_cache_load(const uint8_t key[MFADRENO_KEY_BYTES], struct mfadreno_program *p, VkPipelineCache *cache);
void mfadreno_cache_store(const uint8_t key[MFADRENO_KEY_BYTES], const struct mfadreno_program *p, VkPipelineCache cache);

/* Memory (mfadreno_mem.c); the caller holds mfadreno_lock. */
void mfadreno_lock(void);
void mfadreno_unlock(void);
enum { MFADRENO_JOBS = 24 }; /* recorded or running at a time */
/* mfadreno_line.c. Runs the commands after all before them; not later: they have ended when it returns. The caller holds mfadreno_lock. */
void mfadreno_line_add(VkCommandBuffer commands, bool later);
uint64_t mfadreno_line_queued(void), mfadreno_line_ended(void); /* ever */
void mfadreno_line_wait(uint64_t n);                             /* until n have ended */
VkResult mfadreno_line_result(uint64_t n, uint64_t *us);         /* of number n, which has ended; adds its time */
bool mfadreno_line_lost(void);
/* Whether those numbers are render passes that write nothing but their targets. Done again after a hang, one may blend over pixels it had already drawn:
 * a flaw in one picture. What a function counts or adds up in a buffer would stay wrong. */
bool mfadreno_draws_only(uint64_t n, uint32_t count);
void mfadreno_report_failed(uint64_t n, uint32_t count); /* mfadreno_pass.c: what numbers n to n + count - 1 were */
void mfadreno_idle(void); /* returns when the GPU has nothing left to do; before anything it may use is destroyed */
/* Before the GPU reads and after it has written; costs nothing where the GPU looks into the CPU's caches. */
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
/* The next texture of the table from *slot on, as it is now; false: no more. */
bool mfadreno_table_texture(uint32_t *slot, struct mfcs_texture *out);
uint32_t mfadreno_table_samplers(const struct mfcs_sampler **all); /* their number */
/* Memory of one pass that the CPU writes and the GPU reads. */
struct mfadreno_upload {
    void *host;
    VkBuffer buffer;
    uint64_t offset, address;
};
bool mfadreno_upload(uint32_t bytes, struct mfadreno_upload *u);
void mfadreno_upload_reset(unsigned job); /* the job recorded from now on; its last run has ended */
/* A tiled image of the driver's own (textures and colour attachments the GPU cannot use in place, depth and stencil), kept for later passes. */
struct mfadreno_image {
    VkImage image;
    VkImageView view;
};
enum mfadreno_use { USE_READ, USE_ATTACHMENT, USE_ATTACHMENT_4X, USE_STORED };
/* kind: MFCS_TEX_*; count: its layers, or its depth. */
bool mfadreno_scratch_image(VkFormat format, uint32_t w, uint32_t h, uint32_t kind, uint32_t count, uint32_t levels, uint32_t swizzle, enum mfadreno_use use,
                            uint32_t serial, struct mfadreno_image *out);
/* The image for a copy of a texture to read. known: it still holds what the texture does, nothing has to be copied. */
bool mfadreno_copy_image(VkFormat format, const struct mfcs_texture *t, uint32_t count, uint32_t levels, uint32_t serial, bool *known,
                         struct mfadreno_image *out);
void mfadreno_copies_stale(uint32_t handle); /* the GPU writes to the memory */
/* After every pass and kernel, when it is on its way: whether the images it filled hold what was meant for them. */
void mfadreno_images_done(uint32_t serial, bool drawn);
/* The same for the 4x samples a pass keeps for a later one: they stay in the image, not in the program's memory, until the memory at handle is given
 * back (mfadreno_dev_forget). loads: the pass goes on with what is there. */
enum mfadreno_kept {
    KEPT_KNOWN, /* an earlier pass left something in the image */
    KEPT_FRESH, /* nothing was ever drawn there: it holds zeros, as new memory does, but the image does not yet */
    KEPT_LOST,  /* something was drawn that the image does not have */
};
bool mfadreno_kept_image(VkFormat format, uint32_t w, uint32_t h, uint32_t handle, uint64_t offset, bool loads, uint32_t serial, enum mfadreno_kept *held,
                         struct mfadreno_image *out);
/* The same image for a shader to read; out is set for KEPT_KNOWN alone. */
enum mfadreno_kept mfadreno_kept_read(VkFormat format, uint32_t w, uint32_t h, uint32_t handle, uint64_t offset, struct mfadreno_image *out);
void mfadreno_kept_lost(uint32_t handle, uint64_t offset); /* the CPU draws a pass with them */
VkSampler mfadreno_sampler(const struct mfcs_sampler *s);
VkComponentMapping mfadreno_swizzle(uint32_t swizzle);

#endif
