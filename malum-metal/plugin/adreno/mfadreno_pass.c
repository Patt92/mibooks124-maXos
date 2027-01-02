/* mfadreno_pass.c - a recorded pass as one Vulkan submission (mfadreno.h). */
#include "mfadreno_vk.h"

#include "mfcpu_internal.h"
#include "mfcpu_mem.h"
#include "mfcpu_render.h"
#include "../../pixels.h"

#include <mach/mach.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>

#define vk mfadreno_vk
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
enum { MAX_VIEWS = 512, MAX_RANGES = 256, SETS_PER_POOL = 128, MAX_POOLS = 32, INLINE_BYTES = 4096, INLINE_INDICES = 65536 };
static const uint64_t kLinear = 0; /* DRM_FORMAT_MOD_LINEAR */

struct view {
    struct mfcs_texture t; /* the key */
    bool each;             /* so is this: the function reads the samples of a 4x texture one by one */
    VkImage image;         /* in the plug-in's memory; null: a scratch image */
    VkImageView view;
    VkBufferView texels;   /* a texture_buffer instead */
};
struct range {
    uint32_t handle;
    uint64_t offset, bytes;
};
/* An attachment that is drawn in an image of the driver and copied back. */
struct stand_in {
    VkImage image; /* null: drawn in place */
    VkBuffer buffer;
    VkBufferImageCopy copy;
    uint32_t step; /* bytes from one pixel to the next if other data lies between them, else 0 */
};
/* One pass or kernel, from its recording (mfadreno_lock) to the end of its run. */
struct recorder {
    struct mfrp_pass *pass; /* NULL: a compute function */
    char *err;
    size_t err_size;
    uint32_t serial;
    VkCommandBuffer cb;
    struct view views[MAX_VIEWS];
    unsigned nviews;
    struct range flushed[MAX_RANGES], written[MAX_RANGES];
    unsigned nflushed, nwritten;
    unsigned sets;
    bool table;  /* it was there when the recording looked for textures: programs may be made meanwhile */
    bool unseen; /* the targets hold something that functions reading them would not see yet */
    VkImage targets[MFRP_MAX_RTS];
    VkImageView target_views[MFRP_MAX_RTS];
    struct stand_in stand_in[MFRP_MAX_RTS], zs[2], stored[16];
    VkImage resolves[MFRP_MAX_RTS]; /* of a pass with 4 samples, whose targets are images of the driver */
    VkImageView resolve_views[MFRP_MAX_RTS];
    unsigned nstored;
};
/* Number n of the line (mfadreno_line.c) in jobs[n % MFADRENO_JOBS]; guarded by mfadreno_lock. */
static struct job {
    struct recorder rec;
    VkCommandPool command_pool;
    VkCommandBuffer command_buffer;
    VkDescriptorPool pools[MAX_POOLS], table_pool;
    VkDescriptorSet table; /* of all textures and samplers buffers may name; written again for every pass that uses it */
    struct mfcpu_recorded_draw *draws; /* of a pass that may run later: held until it has */
    uint32_t ndraws;
    const struct mfcpu_recorded_draw *shown; /* for mfadreno_report_failed: what the job is */
    uint32_t nshown;
    bool draws_only; /* mfadreno_draws_only */
    char what[160];
} jobs[MFADRENO_JOBS];
static uint64_t cleaned; /* jobs whose objects are gone */
static bool failed;      /* since mfadreno_finish */
static struct old_draws {
    struct old_draws *next;
    struct mfcpu_recorded_draw *draws;
    uint32_t count;
} *old_draws; /* to be released without the lock, which freeing a pipeline takes */
static uint32_t serial;
static struct job *job_of(struct recorder *r) { return (struct job *)((char *)r - offsetof(struct job, rec)); }
static struct {
    uint64_t flush_us, flush_bytes, record_us, gpu_us; /* flush: part of record */
    uint32_t passes, draws;
} spent; /* since the last line in the log */

#define refuse(r, ...) (snprintf((r)->err, (r)->err_size, "GPU: " __VA_ARGS__), false)

static bool prepare_commands(struct job *j) {
    if (j->command_buffer) return true;
    const VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    if (vk.CreateCommandPool(vk.device, &pool, NULL, &j->command_pool) != VK_SUCCESS) return false;
    const VkCommandBufferAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = j->command_pool, .commandBufferCount = 1};
    return vk.AllocateCommandBuffers(vk.device, &info, &j->command_buffer) == VK_SUCCESS;
}

static VkDescriptorSet new_set(struct recorder *r) {
    VkDescriptorPool *const pools = job_of(r)->pools;
    const unsigned k = r->sets / SETS_PER_POOL;
    if (k == MAX_POOLS) return VK_NULL_HANDLE;
    if (!pools[k]) {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 31 * SETS_PER_POOL}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 16 * SETS_PER_POOL},
            {VK_DESCRIPTOR_TYPE_SAMPLER, MAX_SAMPLERS * SETS_PER_POOL}, {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 4 * SETS_PER_POOL},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16 * SETS_PER_POOL}};
        const VkDescriptorPoolCreateInfo info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = SETS_PER_POOL, .poolSizeCount = 5,
                                                 .pPoolSizes = sizes};
        if (vk.CreateDescriptorPool(vk.device, &info, NULL, &pools[k]) != VK_SUCCESS) return VK_NULL_HANDLE;
    }
    const VkDescriptorSetAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pools[k], .descriptorSetCount = 1,
                                              .pSetLayouts = r->pass ? &vk.set_layout : &vk.kernel_set_layout};
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vk.AllocateDescriptorSets(vk.device, &info, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    r->sets++;
    return set;
}

/* Writes the CPU's cached lines of a range back before the GPU reads it, once per pass. */
static void flush(struct recorder *r, uint32_t handle, const struct mfadreno_import *im, uint64_t offset, uint64_t bytes) {
    for (unsigned i = 0; i < r->nflushed; ++i) {
        const struct range *f = &r->flushed[i];
        if (f->handle == handle && f->offset <= offset && offset + bytes <= f->offset + f->bytes) return;
    }
    const uint64_t t = mfcpu_now_us();
    mfadreno_cache_flush(im->host + offset, bytes);
    spent.flush_us += mfcpu_now_us() - t;
    spent.flush_bytes += bytes;
    if (r->nflushed < MAX_RANGES) r->flushed[r->nflushed++] = (struct range){handle, offset, bytes};
}
/* The CPU must not see old lines of what the GPU writes: dropped now, and again when the pass has ended. */
static bool will_write(struct recorder *r, uint32_t handle, const struct mfadreno_import *im, uint64_t offset, uint64_t bytes) {
    if (r->nwritten == MAX_RANGES) return refuse(r, "too many written ranges");
    flush(r, handle, im, offset, bytes);
    r->written[r->nwritten++] = (struct range){handle, offset, bytes};
    mfadreno_copies_stale(handle);
    return true;
}

static const struct mfadreno_import *object(struct recorder *r, uint32_t handle, uint64_t offset, uint64_t bytes) {
    const struct mfadreno_import *im = mfadreno_object(handle, r->serial, r->err, r->err_size);
    if (im && (offset > im->bytes || bytes > im->bytes - offset)) {
        refuse(r, "object %u has no %llu bytes at %llu", handle, (unsigned long long)bytes, (unsigned long long)offset);
        return NULL;
    }
    return im;
}

/* Rows in the plug-in's memory as an image. The hardware wants 64-byte aligned pixels and rows of at least 16 pixels' alignment. */
static bool in_place(const struct mfadreno_import *im, uint64_t offset, uint32_t pitch, uint32_t bpp) {
    return ((im->address + offset) & 63u) == 0 && pitch % MAX(64u, 16u * bpp) == 0;
}
static bool linear_image(struct recorder *r, const struct mfadreno_import *im, uint64_t offset, VkFormat format, uint32_t w, uint32_t h, uint32_t pitch,
                         VkImageUsageFlags usage, uint32_t swizzle, VkImage *image, VkImageView *view) {
    const VkSubresourceLayout plane = {.offset = im->skew + offset, .rowPitch = pitch};
    const VkImageDrmFormatModifierExplicitCreateInfoEXT layout = {.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
        .drmFormatModifier = kLinear, .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &plane};
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &layout, .imageType = VK_IMAGE_TYPE_2D, .format = format,
        .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
        .usage = usage};
    if (vk.CreateImage(vk.device, &info, NULL, image) != VK_SUCCESS) return refuse(r, "no image for format %d %ux%u pitch %u", format, w, h, pitch);
    const VkImageViewCreateInfo v = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = *image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .components = mfadreno_swizzle(swizzle), .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vk.BindImageMemory(vk.device, *image, im->memory, 0) != VK_SUCCESS || vk.CreateImageView(vk.device, &v, NULL, view) != VK_SUCCESS) {
        vk.DestroyImage(vk.device, *image, NULL);
        *image = VK_NULL_HANDLE;
        return refuse(r, "no view for format %d", format);
    }
    return true;
}

/* A texture the GPU cannot read where it lies (mip levels, layers, depth slices, narrow rows) is copied into an image of the driver first. */
static bool copied_image(struct recorder *r, const struct mfadreno_import *im, const struct mfcs_texture *t, VkFormat format, uint32_t bpp, VkImageView *view) {
    const uint32_t levels = MAX(t->levels, 1u), count = MAX(t->layers, 1u), depth = t->kind == MFCS_TEX_3D ? count : 1u, layers = t->kind == MFCS_TEX_3D ? 1u : count;
    bool known;
    struct mfadreno_image image;
    VkBufferImageCopy copy[MFCS_MAX_LEVELS];
    if (!mfadreno_copy_image(format, t, count, levels, r->serial, &known, &image)) return refuse(r, "no memory for a texture");
    *view = image.view;
    if (known) return true;
    for (uint32_t l = 0; l < levels; ++l) {
        const uint64_t offset = l ? t->level_offset[l] : t->offset;
        const uint32_t pitch = l ? t->level_pitch[l] : t->pitch, w = MAX(t->width >> l, 1u), h = MAX(t->height >> l, 1u), d = MAX(depth >> l, 1u);
        const uint32_t side = (uint32_t)malum_block_side(t->pixel_format), rows = (h + side - 1u) / side; /* compressed: rows of blocks */
        const uint64_t bytes = (uint64_t)pitch * rows * d * layers;
        if (pitch % bpp || (im->skew + offset) % bpp || offset > im->bytes || bytes > im->bytes - offset)
            return refuse(r, "texture level %u: pitch %u at %llu", l, pitch, (unsigned long long)offset);
        flush(r, t->handle, im, offset, bytes);
        copy[l] = (VkBufferImageCopy){.bufferOffset = im->skew + offset, .bufferRowLength = pitch / bpp * side, .bufferImageHeight = rows * side,
                                      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, layers}, .imageExtent = {w, h, d}};
    }
    VkImageMemoryBarrier to = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = image.image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers}};
    vk.CmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &to);
    vk.CmdCopyBufferToImage(r->cb, im->buffer, image.image, VK_IMAGE_LAYOUT_GENERAL, levels, copy);
    to.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    to.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    vk.CmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &to);
    return true;
}

static bool kind_fits(const struct mfcs_texture *t) {
    const bool square = t->width == t->height;
    return t->kind == MFCS_TEX_2D || t->kind == MFCS_TEX_2D_MS ? t->layers <= 1
           : t->kind == MFCS_TEX_CUBE       ? square && t->layers == 6
           : t->kind == MFCS_TEX_CUBE_ARRAY ? square && t->layers && t->layers % 6 == 0
                                            : t->kind == MFCS_TEX_3D || t->kind == MFCS_TEX_2D_ARRAY;
}

/* The functions take 1D textures for 2D ones of height 1 (mfadreno_from_air). */
static struct mfcs_texture without_1d(const struct mfcs_texture *t) {
    struct mfcs_texture flat = *t;
    if (t->kind == MFCS_TEX_1D) flat.kind = MFCS_TEX_2D;
    if (t->kind == MFCS_TEX_1D_ARRAY) flat.kind = MFCS_TEX_2D_ARRAY;
    return flat;
}

static void image_barrier(struct recorder *r, VkImage image, VkPipelineStageFlags from, VkAccessFlags written, VkPipelineStageFlags to, VkAccessFlags used) {
    const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = written, .dstAccessMask = used,
        .oldLayout = written ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vk.CmdPipelineBarrier(r->cb, from, to, 0, 0, NULL, 0, NULL, 1, &b);
}

/* A texture of 4 samples, which are in an image of the driver. MoltenVK also gives one to functions that declare a texture2d: they get the average. */
static bool samples_view(struct recorder *r, const struct mfcs_texture *t, VkFormat format, bool each, VkImageView *view) {
    struct mfadreno_image from, to;
    const enum mfadreno_kept held = mfadreno_kept_read(format, t->width, t->height, t->handle, t->offset, &from);
    *view = VK_NULL_HANDLE; /* nothing was ever drawn there: reads zero */
    if (held == KEPT_FRESH) return true;
    if (held == KEPT_LOST || (each && t->swizzle)) return refuse(r, "reads 4 samples per pixel that are not on the GPU as format %u", t->pixel_format);
    *view = from.view;
    if (each) return true;
    if (!mfadreno_scratch_image(format, t->width, t->height, MFCS_TEX_2D, 1, 1, t->swizzle, USE_READ, r->serial, &to)) return refuse(r, "no memory for a texture");
    image_barrier(r, to.image, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    const VkImageResolve all = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                .extent = {t->width, t->height, 1}};
    vk.CmdResolveImage(r->cb, from.image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &all);
    image_barrier(r, to.image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_READ_BIT);
    *view = to.view;
    return true;
}

/* each: the function declares a texture2d_ms. */
static bool texture_view(struct recorder *r, const struct mfcs_texture *given, bool each, VkImageView *view) {
    const struct mfcs_texture flat = without_1d(given), *const t = &flat;
    for (unsigned i = 0; i < r->nviews; ++i)
        if (!memcmp(&r->views[i].t, t, sizeof(*t)) && r->views[i].each == each) {
            *view = r->views[i].view;
            return true;
        }
    const VkFormat format = mfadreno_pixel_format(t->pixel_format);
    const uint32_t side = (uint32_t)malum_block_side(t->pixel_format), bpp = side > 1 ? (uint32_t)malum_block_bytes(t->pixel_format) : mfcpu_format_bytes(t->pixel_format);
    if (!format || !bpp || !kind_fits(t) || t->levels > MFCS_MAX_LEVELS)
        return refuse(r, "texture of format %u, kind %u, %ux%u, %u layers, %u levels", t->pixel_format, t->kind, t->width, t->height, t->layers, t->levels);
    if (r->nviews == MAX_VIEWS) return refuse(r, "more than %u textures in a pass", MAX_VIEWS);
    if (t->kind == MFCS_TEX_2D_MS) {
        struct view v = {.t = *t, .each = each};
        if (!samples_view(r, t, format, each, &v.view)) return false;
        r->views[r->nviews++] = v;
        *view = v.view;
        return true;
    }
    const uint32_t rows = (t->height + side - 1u) / side, columns = (t->width + side - 1u) / side;
    const struct mfadreno_import *im = object(r, t->handle, t->offset, (uint64_t)t->pitch * (rows - 1u) + (uint64_t)columns * bpp);
    if (!im) return false;
    struct view v = {.t = *t, .each = each};
    if (side == 1 && t->levels <= 1 && t->kind == MFCS_TEX_2D && in_place(im, t->offset, t->pitch, bpp)) {
        flush(r, t->handle, im, t->offset, (uint64_t)t->pitch * (t->height - 1u) + t->width * bpp);
        if (!linear_image(r, im, t->offset, format, t->width, t->height, t->pitch, VK_IMAGE_USAGE_SAMPLED_BIT, t->swizzle, &v.image, &v.view)) return false;
    } else if (!copied_image(r, im, t, format, bpp, &v.view)) {
        return false;
    }
    r->views[r->nviews++] = v;
    *view = v.view;
    return true;
}

/* A texture a compute function writes, where it lies; of several mip levels the first. */
static bool stored_view(struct recorder *r, const struct mfcs_texture *given, bool levels, VkImageView *view) {
    struct mfcs_texture flat = without_1d(given);
    const struct mfcs_texture *const t = &flat;
    if (t->pixel_format == 11 || t->pixel_format == 31 || t->pixel_format == 71 || t->pixel_format == 81)
        flat.pixel_format -= 1; /* the plain format of the same bits: the function has encoded the values */
    const VkFormat format = mfadreno_pixel_format(t->pixel_format);
    const uint32_t bpp = mfcpu_format_bytes(t->pixel_format);
    if (!format || !bpp || t->kind != MFCS_TEX_2D || t->layers > 1 || (levels && t->levels > 1))
        return refuse(r, "writes a texture of format %u, kind %u, %u layers, %u levels", t->pixel_format, t->kind, t->layers, t->levels);
    if (r->nviews == MAX_VIEWS) return refuse(r, "more than %u textures", MAX_VIEWS);
    const uint64_t bytes = (uint64_t)t->pitch * (t->height - 1u) + (uint64_t)t->width * bpp;
    const struct mfadreno_import *im = object(r, t->handle, t->offset, bytes);
    if (!im) return false;
    if (!in_place(im, t->offset, t->pitch, bpp)) { /* in an image of the driver, with the old contents, and copied back */
        struct mfadreno_image image;
        if (t->pitch % bpp || (im->skew + t->offset) % MAX(bpp, 4u) || r->nstored == 16)
            return refuse(r, "writes a texture with pitch %u at offset %u", t->pitch, t->offset);
        if (!mfadreno_scratch_image(format, t->width, t->height, MFCS_TEX_2D, 1, 1, 0, USE_STORED, r->serial, &image)) return refuse(r, "no memory for a texture");
        if (!will_write(r, t->handle, im, t->offset, bytes)) return false;
        const VkBufferImageCopy copy = {.bufferOffset = im->skew + t->offset, .bufferRowLength = t->pitch / bpp, .bufferImageHeight = t->height,
                                        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {t->width, t->height, 1}};
        VkImageMemoryBarrier to = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = image.image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vk.CmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &to);
        vk.CmdCopyBufferToImage(r->cb, im->buffer, image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        to.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        to.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        vk.CmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &to);
        r->stored[r->nstored++] = (struct stand_in){image.image, im->buffer, copy};
        *view = image.view;
        return true;
    }
    struct view v = {.t = {.handle = UINT32_MAX}}; /* never found as one to read */
    if (!will_write(r, t->handle, im, t->offset, bytes) ||
        !linear_image(r, im, t->offset, format, t->width, t->height, t->pitch, VK_IMAGE_USAGE_STORAGE_BIT, 0, &v.image, &v.view))
        return false;
    r->views[r->nviews++] = v;
    *view = v.view;
    return true;
}

/* A texture_buffer where it lies. */
static bool buffer_view(struct recorder *r, const struct mfcs_texture *t, bool stored, VkBufferView *view) {
    const VkFormat format = mfadreno_pixel_format(t->pixel_format);
    const uint64_t bytes = (uint64_t)t->width * mfcpu_format_bytes(t->pixel_format);
    if (!format || !bytes) return refuse(r, "texture_buffer of format %u", t->pixel_format);
    if (r->nviews == MAX_VIEWS) return refuse(r, "more than %u textures", MAX_VIEWS);
    const struct mfadreno_import *im = object(r, t->handle, t->offset, bytes);
    if (!im) return false;
    if ((im->skew + t->offset) % 64u) return refuse(r, "texture_buffer at offset %llu", (unsigned long long)t->offset);
    if (!stored) flush(r, t->handle, im, t->offset, bytes);
    else if (!will_write(r, t->handle, im, t->offset, bytes)) return false;
    const VkBufferViewCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = im->buffer, .format = format,
                                         .offset = im->skew + t->offset, .range = bytes};
    struct view v = {.t = {.handle = UINT32_MAX}};
    if (vk.CreateBufferView(vk.device, &info, NULL, &v.texels) != VK_SUCCESS) return refuse(r, "no view of %llu bytes", (unsigned long long)bytes);
    r->views[r->nviews++] = v;
    *view = v.texels;
    return true;
}

/* What a buffer binding holds from its offset on, for the CPU. */
static const uint8_t *bound(const struct mfcs_buffer *b, uint64_t *avail) {
    if (b->bytes && b->bytes_len) {
        *avail = b->bytes_len;
        return b->bytes;
    }
    *avail = 0;
    const uint8_t *p = b->handle ? mfcpu_mem_host(b->handle, b->offset, 1, avail) : NULL;
    if (p && b->size) *avail = MIN(*avail, b->size);
    return p;
}

/* A copy of the first bytes of a binding in the pass's upload memory; what lies past its end, or an unbound one, reads as zero. */
static bool copy_buffer(struct recorder *r, const struct mfcs_buffer *b, uint32_t bytes, struct mfadreno_upload *u) {
    uint64_t avail;
    const uint8_t *p = bound(b, &avail);
    if (!mfadreno_upload(bytes, u)) return refuse(r, "no upload memory");
    const uint32_t n = p ? (uint32_t)MIN(avail, bytes) : 0;
    if (n) memcpy(u->host, p, n);
    if (n < bytes) memset((uint8_t *)u->host + n, 0, bytes - n);
    return true;
}

static bool bind_stage(struct recorder *r, const struct mfadreno_stage *st, const struct mfrp_stage_bindings *b, unsigned stage, VkDescriptorSet *set) {
    VkWriteDescriptorSet w[BIND_KERNEL_COUNT];
    VkDescriptorBufferInfo buffers[31];
    VkDescriptorImageInfo images[16 + MAX_SAMPLERS + 16];
    unsigned n = 0, k = 0;
    uint64_t push[MAX_POINTERS];
    if (!(*set = new_set(r))) return refuse(r, "too many draws in a pass");
#define WRITE(at, type, ...) w[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = *set, .dstBinding = (at), \
                                                             .descriptorCount = 1, .descriptorType = (type), __VA_ARGS__}
    for (unsigned i = 0; i < 31; ++i) {
        const uint32_t bytes = (st->ubo_bytes[i] + 15u) & ~15u;
        if (!bytes) continue;
        const struct mfcs_buffer *s = &b->buffers[i];
        const struct mfadreno_import *im = NULL;
        if (bytes > INLINE_BYTES && s->handle && !s->bytes && !(im = object(r, s->handle, s->offset, 1))) return false;
        if (im && ((im->address + s->offset) & 63u) == 0 && bytes <= im->bytes - s->offset) {
            flush(r, s->handle, im, s->offset, bytes);
            buffers[i] = (VkDescriptorBufferInfo){im->buffer, im->skew + s->offset, bytes};
        } else {
            struct mfadreno_upload u;
            if (!copy_buffer(r, s, bytes, &u)) return false;
            buffers[i] = (VkDescriptorBufferInfo){u.buffer, u.offset, bytes};
        }
        WRITE(BIND_UBO + i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &buffers[i]);
    }
    for (unsigned i = 0; i < 16; ++i) {
        if (st->stored >> i & 1) {
            if (!b->textures[i].handle) return refuse(r, "writes texture %u, which is not bound", i);
            images[k] = (VkDescriptorImageInfo){.imageLayout = VK_IMAGE_LAYOUT_GENERAL};
            if (!stored_view(r, &b->textures[i], st->stored_levels, &images[k].imageView)) return false;
            WRITE(BIND_STORE + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &images[k]);
            ++k;
            if (!(st->reread >> i & 1)) continue;
        }
        if (!(st->air.texture_mask >> i & 1)) continue;
        VkImageView view = VK_NULL_HANDLE; /* an unbound slot reads zero */
        if (b->textures[i].handle && !texture_view(r, &b->textures[i], st->air.texture_dim[i] == MF_AIR_TEX_2D_MS, &view)) return false;
        images[k] = (VkDescriptorImageInfo){VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
        WRITE(BIND_TEXTURE + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &images[k]);
        ++k;
    }
    for (unsigned i = 0; i < MAX_SAMPLERS; ++i) {
        static const struct mfcs_sampler plain = {.valid = 1, .normalized = 1};
        const bool own = i >= MF_AIR_INLINE_SAMPLER_BASE;
        if (own ? i - MF_AIR_INLINE_SAMPLER_BASE >= st->air.inline_sampler_count : !(st->air.sampler_mask >> i & 1)) continue;
        const struct mfcs_sampler *s = own ? &st->inline_samplers[i - MF_AIR_INLINE_SAMPLER_BASE] : b->samplers[i].valid ? &b->samplers[i] : &plain;
        images[k] = (VkDescriptorImageInfo){.sampler = mfadreno_sampler(s)};
        if (!images[k].sampler) return refuse(r, "too many samplers");
        WRITE(BIND_SAMPLER + i, VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &images[k]);
        ++k;
    }
    for (unsigned i = 0; stage && i < MFRP_MAX_RTS; ++i) {
        if (!(st->air.fb_fetch_mask >> i & 1)) continue;
        if (!r->target_views[i]) return refuse(r, "reads colour attachment %u, which the pass does not have", i);
        images[k] = (VkDescriptorImageInfo){VK_NULL_HANDLE, r->target_views[i], VK_IMAGE_LAYOUT_GENERAL};
        WRITE(BIND_FETCH + i, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, .pImageInfo = &images[k]);
        ++k;
    }
#undef WRITE
    vk.UpdateDescriptorSets(vk.device, n, w, 0, NULL);
    for (unsigned i = 0; i < st->pointers; ++i) {
        const unsigned slot = st->pointer[i];
        const struct mfcs_buffer *s = &b->buffers[slot];
        if (!s->handle || (s->bytes && s->bytes_len)) {
            struct mfadreno_upload u;
            if (!copy_buffer(r, s, s->bytes && s->bytes_len ? MAX(s->bytes_len, 256u) : 65536u, &u)) return false;
            push[i] = u.address;
            continue;
        }
        const struct mfadreno_import *im = object(r, s->handle, s->offset, 1);
        if (!im) return false;
        const uint64_t bytes = s->size ? MIN(s->size, im->bytes - s->offset) : im->bytes - s->offset;
        if (!(st->written >> slot & 1)) flush(r, s->handle, im, s->offset, bytes);
        else if (!will_write(r, s->handle, im, s->offset, bytes)) return false;
        push[i] = im->address + s->offset;
    }
    if (st->pointers)
        vk.CmdPushConstants(r->cb, r->pass ? vk.layout : vk.kernel_layout, r->pass ? VK_SHADER_STAGE_ALL_GRAPHICS : VK_SHADER_STAGE_COMPUTE_BIT,
                            stage * PUSH_STAGE, 8 * st->pointers, push);
    return true;
}

static bool vertex_buffers(struct recorder *r, const struct mfrp_pipeline *pl, const struct mfrp_draw_state *st) {
    const struct mfrp_pipeline_desc *d = &pl->d;
    uint32_t used = 0;
    for (unsigned i = 0; i < MFRP_MAX_ATTRS; ++i)
        if (pl->gpu->vs.air.vertex_input_mask >> i & 1) used |= 1u << d->attr[i].buffer;
    for (unsigned i = 0; i < 31; ++i) {
        if (!(used >> i & 1)) continue;
        const struct mfcs_buffer *b = &st->vs.buffers[i];
        const VkDeviceSize stride = d->layout[i].stride == MFRP_STRIDE_DYNAMIC ? b->attr_stride : d->layout[i].stride;
        VkBuffer buffer;
        VkDeviceSize offset, size;
        uint64_t avail;
        const uint8_t *p = bound(b, &avail);
        if (!p) return refuse(r, "%s: no vertex buffer %u", pl->name, i);
        if (b->bytes || avail <= INLINE_BYTES) {
            struct mfadreno_upload u;
            if (!copy_buffer(r, b, (uint32_t)avail, &u)) return false;
            buffer = u.buffer, offset = u.offset, size = avail;
        } else {
            const struct mfadreno_import *im = object(r, b->handle, b->offset, avail);
            if (!im) return false;
            flush(r, b->handle, im, b->offset, avail);
            buffer = im->buffer, offset = im->skew + b->offset, size = avail;
        }
        vk.CmdBindVertexBuffers2(r->cb, i, 1, &buffer, &offset, &size, &stride);
    }
    return true;
}

static bool draw(struct recorder *r, const struct mfcpu_recorded_draw *rd) {
    const struct mfrp_draw_state *st = &rd->st;
    const struct mfrp_draw *dr = &rd->dr;
    const struct mfrp_pipeline *pl = st->pipeline;
    const struct mfadreno_program *p = __atomic_load_n(&pl->gpu, __ATOMIC_ACQUIRE); /* may be made in the background */
    const uint32_t pw = r->pass->d.width, ph = r->pass->d.height;
    if (!p) return refuse(r, "%s", pl->gpu_err[0] ? pl->gpu_err + (strncmp(pl->gpu_err, "GPU: ", 5) ? 0 : 5) : "the pipeline is still being compiled");
    VkRect2D scissor = {{0, 0}, {pw, ph}};
    if (st->has_scissor) {
        const uint32_t x = MIN(st->scissor[0], pw), y = MIN(st->scissor[1], ph);
        scissor = (VkRect2D){{(int32_t)x, (int32_t)y}, {(uint32_t)MIN(st->scissor[2], pw - x), (uint32_t)MIN(st->scissor[3], ph - y)}};
    }
    if (!dr->vertex_count || !dr->instance_count || !scissor.extent.width || !scissor.extent.height) return true;
    if (dr->primitive > 4) return refuse(r, "%s: primitive %u", pl->name, dr->primitive);
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i)
        if (pl->d.color[i].pixel_format && r->target_views[i] && pl->d.color[i].pixel_format != r->pass->d.color[i].pixel_format)
            return refuse(r, "%s draws format %u into colour attachment %u of format %u", pl->name, pl->d.color[i].pixel_format, i,
                          r->pass->d.color[i].pixel_format);
    if (!p->fs.air.fb_fetch_mask) {
        r->unseen = true;
    } else if (r->unseen) { /* draws that read the targets are ordered among themselves only */
        const VkMemoryBarrier written = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                         .dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT};
        vk.CmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1,
                              &written, 0, NULL, 0, NULL);
        r->unseen = false;
    }
    vk.CmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipeline);
    VkDescriptorSet sets[2];
    if (!bind_stage(r, &p->vs, &st->vs, 0, &sets[0]) || !bind_stage(r, &p->fs, &st->fs, 1, &sets[1]) || !vertex_buffers(r, pl, st)) return false;
    vk.CmdBindDescriptorSets(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, 0, 2, sets, 0, NULL);
    if (p->vs.table || p->fs.table) {
        if (!r->table) return refuse(r, "%s has only just been compiled", pl->name);
        vk.CmdBindDescriptorSets(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, TABLE_SET, 1, &job_of(r)->table, 0, NULL);
    }
    /* Metal's clip space has y up over a window with y down: Vulkan does that with a negative height */
    const double *v = st->viewport;
    const VkViewport viewport = {(float)v[0], (float)(v[1] + v[3]), (float)v[2], (float)-v[3], (float)v[4], (float)v[5]};
    static const VkPrimitiveTopology topology[5] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    vk.CmdSetViewport(r->cb, 0, 1, &viewport);
    vk.CmdSetScissor(r->cb, 0, 1, &scissor);
    vk.CmdSetCullMode(r->cb, st->cull_mode == 1 ? VK_CULL_MODE_FRONT_BIT : st->cull_mode == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE);
    vk.CmdSetFrontFace(r->cb, st->winding ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    vk.CmdSetPrimitiveTopology(r->cb, topology[dr->primitive]);
    vk.CmdSetPrimitiveRestartEnable(r->cb, dr->indexed && (dr->primitive == 2 || dr->primitive == 4));
    vk.CmdSetDepthTestEnable(r->cb, st->depth_compare != 7 || st->depth_write);
    vk.CmdSetDepthWriteEnable(r->cb, st->depth_write);
    vk.CmdSetDepthCompareOp(r->cb, (VkCompareOp)(st->depth_compare & 7)); /* Metal's values of comparisons and stencil operations are Vulkan's */
    vk.CmdSetDepthBiasEnable(r->cb, st->depth_bias != 0.0f || st->depth_slope != 0.0f);
    vk.CmdSetDepthBias(r->cb, st->depth_bias, st->depth_bias_clamp, st->depth_slope);
    vk.CmdSetDepthClampEnableEXT(r->cb, st->depth_clamp);
    vk.CmdSetDepthBoundsTestEnable(r->cb, st->depth_bounds);
    if (st->depth_bounds) vk.CmdSetDepthBounds(r->cb, st->depth_bounds_min, st->depth_bounds_max);
    vk.CmdSetStencilTestEnable(r->cb, st->stencil_enabled);
    for (unsigned i = 0; i < 2; ++i) {
        const struct mfrp_stencil_face *f = i ? &st->stencil_back : &st->stencil_front;
        const VkStencilFaceFlags face = i ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
        vk.CmdSetStencilOp(r->cb, face, (VkStencilOp)(f->fail & 7), (VkStencilOp)(f->pass & 7), (VkStencilOp)(f->depth_fail & 7), (VkCompareOp)(f->compare & 7));
        vk.CmdSetStencilCompareMask(r->cb, face, f->read_mask);
        vk.CmdSetStencilWriteMask(r->cb, face, f->write_mask);
        vk.CmdSetStencilReference(r->cb, face, (i ? st->stencil_ref_back : st->stencil_ref_front) & 0xffu);
    }
    vk.CmdSetBlendConstants(r->cb, st->blend_color);
    if (!dr->indexed) {
        vk.CmdDraw(r->cb, dr->vertex_count, dr->instance_count, dr->vertex_start, dr->base_instance);
        return true;
    }
    const uint32_t size = dr->index_type ? 4 : 2;
    const uint64_t first = (uint64_t)dr->vertex_start * size, bytes = (uint64_t)dr->vertex_count * size;
    uint64_t avail;
    const uint8_t *indices = bound(&dr->index, &avail);
    if (!indices || first + bytes > avail) return refuse(r, "%s: indices outside their buffer", pl->name);
    VkBuffer buffer;
    VkDeviceSize offset;
    if (dr->index.bytes || bytes <= INLINE_INDICES || ((dr->index.offset + first) & (size - 1u))) {
        struct mfadreno_upload u;
        if (bytes > UINT32_MAX || !mfadreno_upload((uint32_t)bytes, &u)) return refuse(r, "no upload memory");
        memcpy(u.host, indices + first, bytes);
        buffer = u.buffer, offset = u.offset;
    } else {
        const struct mfadreno_import *im = object(r, dr->index.handle, dr->index.offset + first, bytes);
        if (!im) return false;
        flush(r, dr->index.handle, im, dr->index.offset + first, bytes);
        buffer = im->buffer, offset = im->skew + dr->index.offset + first;
    }
    vk.CmdBindIndexBuffer(r->cb, buffer, offset, size == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    vk.CmdDrawIndexed(r->cb, dr->vertex_count, dr->instance_count, 0, dr->base_vertex, dr->base_instance);
    return true;
}

/* Depth or stencil whose values are to be in memory after the pass. */
static bool kept(const struct mfrp_attachment *a) { return a->pixel_format && a->handle && a->store; }

/* The pixels a pass can change: everything if it clears, else the union of its draws' scissors. */
static VkRect2D area(const struct mfrp_pass *pass) {
    const uint32_t w = pass->d.width, h = pass->d.height;
    uint32_t x0 = w, y0 = h, x1 = 0, y1 = 0;
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i)
        if (pass->color[i].p && pass->d.color[i].load == 2) return (VkRect2D){{0, 0}, {w, h}};
    if (pass->d.samples == 4) return (VkRect2D){{0, 0}, {w, h}}; /* resolves all, and may start with zeros */
    if ((kept(&pass->d.depth) && pass->d.depth.load == 2) || (kept(&pass->d.stencil) && pass->d.stencil.load == 2)) return (VkRect2D){{0, 0}, {w, h}};
    for (uint32_t i = 0; i < pass->rec_count; ++i) {
        const struct mfrp_draw_state *st = &pass->rec[i].st;
        const uint32_t x = st->has_scissor ? MIN(st->scissor[0], w) : 0, y = st->has_scissor ? MIN(st->scissor[1], h) : 0;
        const uint32_t sw = st->has_scissor ? MIN(st->scissor[2], w - x) : w, sh = st->has_scissor ? MIN(st->scissor[3], h - y) : h;
        if (!sw || !sh) continue;
        x0 = MIN(x0, x), y0 = MIN(y0, y), x1 = MAX(x1, x + sw), y1 = MAX(y1, y + sh);
    }
    return x0 < x1 && y0 < y1 ? (VkRect2D){{(int32_t)x0, (int32_t)y0}, {x1 - x0, y1 - y0}} : (VkRect2D){{0, 0}, {0, 0}};
}

/* The format the pipelines of the pass name. */
static VkFormat zs_format(const struct mfrp_pass *pass) {
    return pass->d.depth.pixel_format && pass->d.stencil.pixel_format ? VK_FORMAT_D32_SFLOAT_S8_UINT
           : pass->d.depth.pixel_format                               ? VK_FORMAT_D32_SFLOAT
                                                                      : VK_FORMAT_S8_UINT;
}

/* For rows the hardware cannot draw into (IOSurfaces of other alignment): what the pass may change is copied to an image of the driver now, and back
 * when the pass has drawn (copy_back). */
static bool stand_in(struct recorder *r, unsigned i, const struct mfrp_attachment *c, const struct mfadreno_import *im, VkFormat format, uint32_t bpp,
                     VkRect2D at, VkImageView *view) {
    struct stand_in *s = &r->stand_in[i];
    struct mfadreno_image image;
    if (c->pitch % bpp || (im->skew + c->offset) % MAX(bpp, 4u))
        return refuse(r, "colour attachment of format %u with pitch %u at offset %u", c->pixel_format, c->pitch, c->offset);
    if (!mfadreno_scratch_image(format, r->pass->d.width, r->pass->d.height, MFCS_TEX_2D, 1, 1, 0, USE_ATTACHMENT, r->serial, &image)) return refuse(r, "no memory for a colour attachment");
    *s = (struct stand_in){image.image, im->buffer,
        {.bufferOffset = im->skew + c->offset + (uint64_t)at.offset.y * c->pitch + (uint64_t)at.offset.x * bpp, .bufferRowLength = c->pitch / bpp,
         .bufferImageHeight = at.extent.height, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageOffset = {at.offset.x, at.offset.y, 0},
         .imageExtent = {at.extent.width, at.extent.height, 1}}};
    *view = image.view;
    image_barrier(r, s->image, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    if (c->load != 2) vk.CmdCopyBufferToImage(r->cb, s->buffer, s->image, VK_IMAGE_LAYOUT_GENERAL, 1, &s->copy);
    image_barrier(r, s->image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT);
    return true;
}
/* Depth and stencil images, whole and in the layout they always have. */
static void zs_barrier(struct recorder *r, VkImage image, VkPipelineStageFlags from, VkAccessFlags written, VkPipelineStageFlags to, VkAccessFlags used) {
    const VkFormat format = zs_format(r->pass);
    const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = written, .dstAccessMask = used,
        .oldLayout = written ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = image,
        .subresourceRange = {(format != VK_FORMAT_S8_UINT ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (format != VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u),
                             0, 1, 0, 1}};
    vk.CmdPipelineBarrier(r->cb, from, to, 0, 0, NULL, 0, NULL, 1, &b);
}
/* Copies depth or stencil between memory and its image. Pixels with other data between them go column by column: within a column they are a pitch apart,
 * which a copy can express. */
static void copy_zs(struct recorder *r, const struct stand_in *s, bool to_image) {
    VkBufferImageCopy part[64];
    const uint32_t count = s->step ? s->copy.imageExtent.width : 1;
    for (uint32_t done = 0, n; done < count; done += n) {
        n = count - done < 64 ? count - done : 64;
        for (uint32_t i = 0; i < n; ++i) {
            part[i] = s->copy;
            if (!s->step) continue;
            part[i].bufferOffset += (uint64_t)(done + i) * s->step;
            part[i].imageOffset.x += (int32_t)(done + i);
            part[i].imageExtent.width = 1;
        }
        if (to_image)
            vk.CmdCopyBufferToImage(r->cb, s->buffer, s->image, VK_IMAGE_LAYOUT_GENERAL, n, part);
        else
            vk.CmdCopyImageToBuffer(r->cb, s->image, VK_IMAGE_LAYOUT_GENERAL, s->buffer, n, part);
    }
}

static void copy_back(struct recorder *r) {
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) {
        const struct stand_in *s = &r->stand_in[i];
        if (!s->image) continue;
        image_barrier(r, s->image, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_TRANSFER_READ_BIT);
        vk.CmdCopyImageToBuffer(r->cb, s->image, VK_IMAGE_LAYOUT_GENERAL, s->buffer, 1, &s->copy);
    }
    for (unsigned i = 0; i < 2; ++i) {
        const struct stand_in *s = &r->zs[i];
        if (!s->image) continue;
        zs_barrier(r, s->image, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_ACCESS_TRANSFER_READ_BIT);
        copy_zs(r, s, false);
    }
}

/* A target of 4 samples: an image of the driver, whose average goes to the resolve texture. */
static bool target_4x(struct recorder *r, unsigned i, VkFormat format, uint32_t bpp, VkRect2D at, VkRenderingAttachmentInfo *a) {
    const struct mfrp_pass *pass = r->pass;
    const struct mfrp_attachment *c = &pass->d.color[i];
    struct mfadreno_image image;
    enum mfadreno_kept held = KEPT_LOST;
    if (c->load == 1 || c->store ? !mfadreno_kept_image(format, pass->d.width, pass->d.height, c->handle, c->offset, c->load == 1, r->serial, &held, &image)
                                 : !mfadreno_scratch_image(format, pass->d.width, pass->d.height, MFCS_TEX_2D, 1, 1, 0, USE_ATTACHMENT_4X, r->serial, &image))
        return refuse(r, "no memory for a target of 4 samples");
    if (c->load == 1 && held == KEPT_LOST) return refuse(r, "loads 4 samples per pixel that no pass on the GPU left");
    if (c->load == 1 && held == KEPT_FRESH) {
        a->loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        memset(&a->clearValue, 0, sizeof(a->clearValue));
    }
    if (held == KEPT_KNOWN)
        image_barrier(r, image.image, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    r->target_views[i] = image.view;
    if (c->load != 1 && c->load != 2) a->loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a->storeOp = c->store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    if (!pass->color[i].do_resolve) return true;
    struct mfrp_attachment to = *c;
    to.handle = c->resolve_handle, to.offset = c->resolve_offset, to.pitch = c->resolve_pitch, to.load = 2;
    const uint64_t bytes = (uint64_t)to.pitch * (pass->d.height - 1u) + pass->d.width * bpp;
    const struct mfadreno_import *im = object(r, to.handle, to.offset, bytes);
    if (!im || !will_write(r, to.handle, im, to.offset, bytes)) return false;
    if (in_place(im, to.offset, to.pitch, bpp)
            ? !linear_image(r, im, to.offset, format, pass->d.width, pass->d.height, to.pitch, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0, &r->resolves[i],
                            &r->resolve_views[i])
            : !stand_in(r, i, &to, im, format, bpp, at, &r->resolve_views[i]))
        return false;
    const int class = mfcpu_format_class(c->pixel_format);
    a->resolveMode = class == MFCPU_TEX_UINT || class == MFCPU_TEX_INT ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_AVERAGE_BIT;
    a->resolveImageView = r->resolve_views[i];
    a->resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    return true;
}

static bool colour_targets(struct recorder *r, VkRect2D at, VkRenderingAttachmentInfo *a, uint32_t *count) {
    const struct mfrp_pass *pass = r->pass;
    *count = 0;
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) {
        const struct mfrp_attachment *c = &pass->d.color[i];
        a[i] = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        if (!pass->color[i].p) continue;
        const VkFormat format = mfadreno_pixel_format(c->pixel_format);
        const uint32_t bpp = pass->color[i].bpp;
        if (!format) return refuse(r, "colour attachment of format %u", c->pixel_format);
        a[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        a[i].loadOp = c->load == 2 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        a[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        const int class = mfcpu_format_class(c->pixel_format);
        for (unsigned k = 0; k < 4; ++k)
            if (class == MFCPU_TEX_UINT) a[i].clearValue.color.uint32[k] = (uint32_t)c->clear[k];
            else if (class == MFCPU_TEX_INT) a[i].clearValue.color.int32[k] = (int32_t)c->clear[k];
            else a[i].clearValue.color.float32[k] = (float)c->clear[k];
        *count = i + 1;
        if (pass->d.samples == 4) {
            if (!target_4x(r, i, format, bpp, at, &a[i])) return false;
            a[i].imageView = r->target_views[i];
            continue;
        }
        const struct mfadreno_import *im = object(r, c->handle, c->offset, (uint64_t)c->pitch * (pass->d.height - 1u) + pass->d.width * bpp);
        if (!im) return false;
        const uint64_t rows = (uint64_t)(at.extent.height - 1u) * c->pitch + pass->d.width * bpp;
        if (!will_write(r, c->handle, im, c->offset + (uint64_t)at.offset.y * c->pitch, rows)) return false;
        if (in_place(im, c->offset, c->pitch, bpp)
                ? !linear_image(r, im, c->offset, format, pass->d.width, pass->d.height, c->pitch,
                                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT, 0, &r->targets[i], &r->target_views[i])
                : !stand_in(r, i, c, im, format, bpp, at, &r->target_views[i]))
            return false;
        a[i].imageView = r->target_views[i];
    }
    return true;
}

/* Depth (4 bytes a pixel) or stencil (1) that the pass loads or keeps: copied from and to the program's memory. Format 260 holds both in 8 bytes a pixel,
 * the depth first and the stencil in byte 4. */
static bool zs_memory(struct recorder *r, unsigned stencil, VkImage image, VkRect2D at) {
    const struct mfrp_attachment *a = stencil ? &r->pass->d.stencil : &r->pass->d.depth;
    const uint32_t bpp = stencil ? 1u : 4u;
    if ((a->load != 1 && !kept(a)) || r->pass->d.samples == 4) return true; /* 4 samples: they stay in the image */
    const bool both = a->pixel_format == 260u;
    const uint32_t step = both ? 8u : bpp, lane = both && stencil ? 4u : 0u;
    if (!a->handle || (!both && a->pixel_format != (stencil ? 253u : 252u)) || a->pitch % step || a->offset % 4u)
        return refuse(r, "%s of format %u, %u samples, in memory (load %u, store %u)", stencil ? "stencil" : "depth", a->pixel_format, r->pass->d.samples,
                      a->load, a->store);
    const uint64_t first = (uint64_t)at.offset.y * a->pitch + (uint64_t)at.offset.x * step + lane;
    const uint64_t bytes = (uint64_t)a->pitch * (at.extent.height - 1u) + (uint64_t)(at.extent.width - 1u) * step + bpp;
    const struct mfadreno_import *im = object(r, a->handle, a->offset + first, bytes);
    if (!im) return false;
    if ((im->skew + a->offset + first) % 4u) return refuse(r, "stencil at an odd address");
    const struct stand_in s = {image, im->buffer,
        {.bufferOffset = im->skew + a->offset + first, .bufferRowLength = a->pitch / bpp, .bufferImageHeight = at.extent.height,
         .imageSubresource = {stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, .imageOffset = {at.offset.x, at.offset.y, 0},
         .imageExtent = {at.extent.width, at.extent.height, 1}}, both ? step : 0u};
    if (a->load == 1) {
        flush(r, a->handle, im, a->offset + first, bytes);
        copy_zs(r, &s, true);
    }
    if (!kept(a)) return true;
    r->zs[stencil] = s;
    return will_write(r, a->handle, im, a->offset + first, bytes);
}

static bool depth_targets(struct recorder *r, VkRect2D at, VkRenderingAttachmentInfo *z, VkRenderingAttachmentInfo *s, bool *has_z, bool *has_s) {
    const struct mfrp_attachment *d = &r->pass->d.depth, *t = &r->pass->d.stencil;
    *has_z = *has_s = false;
    for (uint32_t i = 0; i < r->pass->rec_count; ++i) {
        const struct mfrp_draw_state *st = &r->pass->rec[i].st;
        *has_z |= d->pixel_format && (st->depth_compare != 7 || st->depth_write || st->depth_bounds);
        *has_s |= t->pixel_format && st->stencil_enabled;
    }
    *has_z |= kept(d) && d->load == 2; /* the cleared values */
    *has_s |= kept(t) && t->load == 2;
    if (!*has_z && !*has_s) return true;
    struct mfadreno_image image;
    const struct mfrp_attachment *const memory = d->pixel_format ? d : t;
    const bool ms = r->pass->d.samples == 4, loaded = (*has_z && d->load == 1) || (*has_s && t->load == 1);
    const bool stays = ms && memory->handle && (loaded || kept(d) || kept(t));
    enum mfadreno_kept held = KEPT_LOST;
    if (stays ? !mfadreno_kept_image(zs_format(r->pass), r->pass->d.width, r->pass->d.height, memory->handle, memory->offset, loaded, r->serial, &held, &image)
              : !mfadreno_scratch_image(zs_format(r->pass), r->pass->d.width, r->pass->d.height, MFCS_TEX_2D, 1, 1, 0, ms ? USE_ATTACHMENT_4X : USE_ATTACHMENT, r->serial,
                                        &image))
        return refuse(r, "no memory for depth");
    if (ms && loaded && held == KEPT_LOST) return refuse(r, "loads depth of 4 samples that no pass on the GPU left");
    if (held == KEPT_KNOWN)
        zs_barrier(r, image.image, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT);
    else
        zs_barrier(r, image.image, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    if ((*has_z && !zs_memory(r, 0, image.image, at)) || (*has_s && !zs_memory(r, 1, image.image, at))) return false;
    zs_barrier(r, image.image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    *has_z = d->pixel_format != 0;
    *has_s = t->pixel_format != 0;
    *z = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = image.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                     .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE};
    *s = *z;
    if (d->load == 1) z->loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    if (t->load == 1) s->loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    const bool fresh = ms && loaded && held == KEPT_FRESH;
    if (fresh) z->loadOp = s->loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    if (r->zs[0].image || (stays && kept(d))) z->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    if (r->zs[1].image || (stays && kept(t))) s->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    z->clearValue.depthStencil.depth = d->load == 2 ? (float)d->clear[0] : fresh && d->load == 1 ? 0.0f : 1.0f;
    s->clearValue.depthStencil.stencil = t->load == 2 ? (uint32_t)t->clear[1] : 0;
    return true;
}

/* Any draw or kernel that finds textures by a number out of a buffer may read any of them. It writes only those the program has declared
 * (useResource:usage:); kernel: the bindings that name them, or NULL. buffers_stored: it may write any texture_buffer. */
static bool fill_table(struct recorder *r, const struct mfcs_bindings *kernel, bool buffers_stored) {
    struct job *const j = job_of(r);
    if (!j->table) {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, TABLE_TEXTURES}, {VK_DESCRIPTOR_TYPE_SAMPLER, TABLE_SAMPLERS},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, TABLE_TEXTURES}, {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, TABLE_TEXTURES},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, TABLE_TEXTURES}};
        const VkDescriptorPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 5, .pPoolSizes = sizes};
        if (!j->table_pool && vk.CreateDescriptorPool(vk.device, &pool, NULL, &j->table_pool) != VK_SUCCESS) return refuse(r, "no memory for the texture table");
        const VkDescriptorSetAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = j->table_pool,
                                                  .descriptorSetCount = 1, .pSetLayouts = &vk.table_layout};
        if (vk.AllocateDescriptorSets(vk.device, &info, &j->table) != VK_SUCCESS) return refuse(r, "no memory for the texture table");
    }
#define WRITE(at, slot, type) vk.UpdateDescriptorSets(vk.device, 1, &(VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,         .dstSet = j->table, .dstBinding = (at), .dstArrayElement = (slot), .descriptorCount = 1, .descriptorType = (type), .pImageInfo = &image}, 0, NULL)
    VkDescriptorImageInfo image = {.imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    WRITE(BIND_TABLE_TEXTURE, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    struct mfcs_texture t;
    for (uint32_t slot = 1; mfadreno_table_texture(&slot, &t); ++slot) {
        if (t.kind == MFCS_TEX_BUFFER) {
            VkBufferView texels = VK_NULL_HANDLE;
            if (!buffer_view(r, &t, buffers_stored, &texels)) {
                if (buffers_stored) return false; /* what is written there would be lost */
                r->err[0] = 0;
            }
            for (unsigned k = 0; k < 2; ++k)
                vk.UpdateDescriptorSets(vk.device, 1, &(VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = j->table,
                    .dstBinding = k ? BIND_TABLE_BUFFER_STORED : BIND_TABLE_BUFFER, .dstArrayElement = slot, .descriptorCount = 1,
                    .descriptorType = k ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, .pTexelBufferView = &texels}, 0, NULL);
            continue;
        }
        image.imageView = VK_NULL_HANDLE; /* reads zero */
        if (!texture_view(r, &t, true, &image.imageView)) {
            static uint32_t told;
            if (told++ < 8) mfcpu_log("%s; it reads zero where a shader finds it in a buffer", r->err);
            r->err[0] = 0;
            image.imageView = VK_NULL_HANDLE;
        }
        WRITE(BIND_TABLE_TEXTURE, slot, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    }
    const struct mfcs_sampler *samplers;
    const uint32_t count = mfadreno_table_samplers(&samplers);
    for (uint32_t i = 0; i < count; ++i) {
        image = (VkDescriptorImageInfo){.sampler = mfadreno_sampler(&samplers[i])};
        if (!image.sampler) return refuse(r, "too many samplers");
        WRITE(BIND_TABLE_SAMPLER, i, VK_DESCRIPTOR_TYPE_SAMPLER);
    }
    if (kernel && kernel->table_stored_count > MFCS_MAX_TABLE_STORED) return refuse(r, "may write more than %u textures out of buffers", MFCS_MAX_TABLE_STORED);
    for (uint32_t i = 0; kernel && i < kernel->table_stored_count; ++i) {
        uint32_t slot = kernel->table_stored[i];
        if (!mfadreno_table_texture(&slot, &t) || slot != kernel->table_stored[i]) continue; /* gone meanwhile */
        if (t.pixel_format == 11 || t.pixel_format == 31 || t.pixel_format == 71 || t.pixel_format == 81) return refuse(r, "writes an sRGB texture out of a buffer");
        image = (VkDescriptorImageInfo){.imageLayout = VK_IMAGE_LAYOUT_GENERAL};
        if (!stored_view(r, &t, true, &image.imageView)) return false;
        WRITE(BIND_TABLE_STORED, slot, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    }
#undef WRITE
    return true;
}

/* Textures are looked at first: copies must be recorded before rendering begins. */
static bool collect_textures(struct recorder *r) {
    bool table = false, buffers_stored = false;
    for (uint32_t i = 0; i < r->pass->rec_count; ++i) {
        const struct mfcpu_recorded_draw *d = &r->pass->rec[i];
        const struct mfadreno_program *p = __atomic_load_n(&d->st.pipeline->gpu, __ATOMIC_ACQUIRE);
        table |= p && (p->vs.table || p->fs.table);
        buffers_stored |= p && (p->vs.buffer_stored || p->fs.buffer_stored);
        for (unsigned stage = 0; p && stage < 2; ++stage) {
            const struct mfrp_stage_bindings *b = stage ? &d->st.fs : &d->st.vs;
            const uint32_t mask = stage ? p->fs.air.texture_mask : p->vs.air.texture_mask;
            VkImageView view;
            for (unsigned k = 0; k < 16; ++k)
                if ((mask >> k & 1) && b->textures[k].handle && !texture_view(r, &b->textures[k], (stage ? p->fs : p->vs).air.texture_dim[k] == MF_AIR_TEX_2D_MS, &view)) return false;
        }
    }
    if (table && !fill_table(r, NULL, buffers_stored)) return false;
    r->table = table;
    return true;
}

/* The start of every recording: it may run in one submission with those before it, so it asks itself for what they have written. */
static bool begin_commands(struct recorder *r) {
    const VkCommandBufferBeginInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vk.BeginCommandBuffer(r->cb, &info) != VK_SUCCESS) return refuse(r, "no command buffer");
    const VkMemoryBarrier all = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                 .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.CmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &all, 0, NULL, 0, NULL);
    return true;
}
/* The end of every recording: what was written becomes visible to the CPU. */
static bool end_commands(struct recorder *r) {
    const VkMemoryBarrier all = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.CmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &all, 0, NULL, 0, NULL);
    return vk.EndCommandBuffer(r->cb) == VK_SUCCESS || refuse(r, "command buffer not recorded");
}

static bool record(struct recorder *r, VkRect2D at) {
    VkRenderingAttachmentInfo colour[MFRP_MAX_RTS], z, s;
    uint32_t count;
    bool has_z, has_s;
    if (!begin_commands(r)) return false;
    if (!colour_targets(r, at, colour, &count) || !depth_targets(r, at, &z, &s, &has_z, &has_s) || !collect_textures(r)) return false;
    const VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = at, .layerCount = 1, .colorAttachmentCount = count,
        .pColorAttachments = colour, .pDepthAttachment = has_z ? &z : NULL, .pStencilAttachment = has_s ? &s : NULL};
    vk.CmdBeginRendering(r->cb, &info);
    for (uint32_t i = 0; i < r->pass->rec_count; ++i)
        if (!draw(r, &r->pass->rec[i])) return false;
    vk.CmdEndRendering(r->cb);
    copy_back(r);
    return end_commands(r);
}

bool mfadreno_draws_only(uint64_t n, uint32_t count) {
    bool all = true;
    for (uint32_t k = 0; k < count; ++k) all &= jobs[(n + k) % MFADRENO_JOBS].draws_only;
    return all;
}
static bool only_draws(const struct mfrp_pass *pass) {
    for (uint32_t i = 0; i < pass->rec_count; ++i) {
        const struct mfadreno_program *p = pass->rec[i].st.pipeline->gpu;
        if (!p || p->vs.written || p->fs.written || p->vs.buffer_stored || p->fs.buffer_stored || p->vs.global_stored || p->fs.global_stored) return false;
    }
    return true;
}

/* What the GPU did not get through. Their jobs are not cleaned before their numbers have ended. */
void mfadreno_report_failed(uint64_t first, uint32_t count) {
    for (uint32_t k = 0; k < count; ++k) {
        const struct job *const j = &jobs[(first + k) % MFADRENO_JOBS];
        mfcpu_log("GPU: failed submission, part %u of %u: %s", k + 1u, count, j->what);
        for (uint32_t i = 0; i < j->nshown && i < 48; ++i) {
            const struct mfrp_draw_state *st = &j->shown[i].st;
            const struct mfrp_draw *dr = &j->shown[i].dr;
            mfcpu_log("GPU:   draw %u: %s (%p), primitive %u, %u %s from %u, %u instances from %u, base vertex %d, scissor %u %ux%u+%u+%u", i,
                      st->pipeline->name, (const void *)st->pipeline, dr->primitive, dr->vertex_count, dr->indexed ? "indices" : "vertices",
                      dr->vertex_start, dr->instance_count, dr->base_instance, dr->base_vertex, st->has_scissor, st->scissor[2], st->scissor[3],
                      st->scissor[0], st->scissor[1]);
        }
    }
}

static void clean(struct job *j);
/* Clears up after the first n jobs, which have ended. */
static void clean_to(uint64_t n) {
    for (; cleaned < n; ++cleaned) {
        struct job *j = &jobs[cleaned % MFADRENO_JOBS];
        for (unsigned i = 0; i < j->rec.nwritten; ++i) {
            const struct range *w = &j->rec.written[i];
            const uint8_t *p = mfcpu_mem_host(w->handle, w->offset, w->bytes, NULL);
            if (p) mfadreno_cache_flush(p, w->bytes);
        }
        failed |= mfadreno_line_result(cleaned, &spent.gpu_us) != VK_SUCCESS;
        clean(j);
        if (!j->draws) continue;
        struct old_draws *old = malloc(sizeof(*old));
        if (old) *old = (struct old_draws){old_draws, j->draws, j->ndraws}, old_draws = old; /* else they stay for good */
        j->draws = NULL;
    }
}
static void unlock_and_release(void) {
    struct old_draws *old = old_draws;
    old_draws = NULL;
    mfadreno_unlock();
    while (old) {
        struct old_draws *next = old->next;
        struct mfrp_pass p = {.rec = old->draws, .rec_count = old->count};
        mfcpu_pass_drop_draws(&p);
        free(old);
        old = next;
    }
}
bool mfadreno_finish(void) {
    mfadreno_lock();
    mfadreno_idle();
    clean_to(mfadreno_line_queued());
    const bool good = !failed;
    failed = false;
    unlock_and_release();
    return good;
}

/* The next free job, for both kinds of work, with the lock held. */
static struct recorder *begin(struct mfrp_pass *pass, char *why, size_t why_size) {
    const uint64_t n = mfadreno_line_queued();
    if (n >= MFADRENO_JOBS) mfadreno_line_wait(n - MFADRENO_JOBS + 1u);
    clean_to(mfadreno_line_ended());
    struct job *j = &jobs[n % MFADRENO_JOBS];
    struct recorder *r = &j->rec;
    r->pass = pass;
    r->err = why;
    r->err_size = why_size;
    r->serial = ++serial;
    r->nviews = r->nflushed = r->nwritten = r->nstored = r->sets = 0;
    r->unseen = true;
    memset(r->targets, 0, sizeof(r->targets));
    memset(r->target_views, 0, sizeof(r->target_views));
    memset(r->stand_in, 0, sizeof(r->stand_in));
    memset(r->zs, 0, sizeof(r->zs));
    memset(r->resolves, 0, sizeof(r->resolves));
    mfadreno_upload_reset((unsigned)(n % MFADRENO_JOBS));
    if (!prepare_commands(j)) {
        (void)refuse(r, "no command pool");
        return NULL;
    }
    r->cb = j->command_buffer;
    return r;
}
static void clean(struct job *j) {
    struct recorder *r = &j->rec;
    if (j->command_buffer) (void)vk.ResetCommandPool(vk.device, j->command_pool, 0);
    for (unsigned i = 0; i < r->nviews; ++i) {
        if (r->views[i].texels) vk.DestroyBufferView(vk.device, r->views[i].texels, NULL);
        if (!r->views[i].image) continue;
        vk.DestroyImageView(vk.device, r->views[i].view, NULL);
        vk.DestroyImage(vk.device, r->views[i].image, NULL);
    }
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) {
        if (r->resolves[i]) {
            vk.DestroyImageView(vk.device, r->resolve_views[i], NULL);
            vk.DestroyImage(vk.device, r->resolves[i], NULL);
        }
        if (!r->targets[i]) continue; /* a stand-in is kept for later passes */
        vk.DestroyImageView(vk.device, r->target_views[i], NULL);
        vk.DestroyImage(vk.device, r->targets[i], NULL);
    }
    for (unsigned i = 0; i < MAX_POOLS && j->pools[i]; ++i) (void)vk.ResetDescriptorPool(vk.device, j->pools[i], 0);
}

/* For diagnostics: another thread may give the memory back meanwhile. */
static bool peek(uint32_t handle, uint64_t offset, void *to, size_t bytes) {
    const uint8_t *p = mfcpu_mem_host(handle, offset, bytes, NULL);
    vm_size_t got = 0;
    return p && vm_read_overwrite(mach_task_self(), (vm_address_t)p, bytes, (vm_address_t)to, &got) == KERN_SUCCESS && got == bytes;
}
/* Knob N: what a pass left in its first target. The first 80 large ones are written to /private/tmp/mfpass. */
static void tell_pass(const struct mfrp_pass *pass) {
    static uint32_t told, kept_files;
    const struct mfrp_attachment *c = &pass->d.color[0];
    const bool ms = pass->d.samples == 4;
    const uint32_t handle = ms ? c->resolve_handle : c->handle, pitch = ms ? c->resolve_pitch : c->pitch, bpp = mfcpu_format_bytes(c->pixel_format);
    const uint64_t offset = ms ? c->resolve_offset : c->offset, bytes = (uint64_t)pitch * pass->d.height;
    if (pass->d.width < 256 || !handle || !bpp || told++ >= 2000) return;
    uint8_t *copy = malloc(bytes);
    uint64_t lit = 0;
    if (copy && peek(handle, offset, copy, bytes))
        for (uint32_t y = 0; y < pass->d.height; ++y)
            for (uint32_t x = 0; x < pass->d.width; ++x) {
                const uint8_t *at = copy + (uint64_t)y * pitch + (uint64_t)x * bpp;
                lit += at[0] || (bpp > 1 && at[1]) || (bpp > 2 && at[2]);
            }
    const uint32_t n = lit && kept_files < 80 ? ++kept_files : 0;
    mfcpu_log("GPU: pass into %u+%llu: %ux%u format %u, %u samples, load %u, %u draws, %llu pixels lit, file %u", handle, (unsigned long long)offset,
              pass->d.width, pass->d.height, c->pixel_format, pass->d.samples, c->load, pass->rec_count, (unsigned long long)lit, n);
    for (uint32_t i = 0; i < pass->rec_count && i < 6; ++i) {
        const struct mfrp_draw *dr = &pass->rec[i].dr;
        const struct mfrp_draw_state *st = &pass->rec[i].st;
        const struct mfadreno_program *p = st->pipeline->gpu;
        mfcpu_log("GPU:   %p: %u %s, %u instances, primitive %u, scissor %u %ux%u+%u+%u, viewport %g %g %g %g, blend %u mask %u, table %u", (const void *)st->pipeline, dr->vertex_count,
                  dr->indexed ? "indices" : "vertices", dr->instance_count, dr->primitive, st->has_scissor, st->scissor[2], st->scissor[3], st->scissor[0],
                  st->scissor[1], (double)st->viewport[0], (double)st->viewport[1], (double)st->viewport[2], (double)st->viewport[3], st->pipeline->d.color[0].blend,
                  st->pipeline->d.color[0].write_mask, p ? p->fs.table : 9);
    }
    if (n) {
        char path[128];
        mkdir("/private/tmp/mfpass", 0777);
        snprintf(path, sizeof(path), "/private/tmp/mfpass/%03u-%ux%u-%u-%u.raw", n, pass->d.width, pass->d.height, c->pixel_format, pitch);
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(copy, 1, bytes, f);
            fclose(f);
        }
    }
    free(copy);
}
/* Diagnostics (knob N): whether anything but zero is in the textures a kernel can find by their number, and which ones it may write. */
static void tell_textures(const struct mfadreno_program *p, const struct mfcs_bindings *b, const uint32_t groups[3]) {
    static uint32_t told;
    if (!p->vs.table || told++ >= 300) return;
    mfcpu_log("GPU: kernel %p, %ux%u groups, writes out of buffers %u, %u declared", (const void *)p, groups[0], groups[1], p->vs.table_stored,
              b->table_stored_count);
    struct mfcs_texture t;
    for (uint32_t slot = 1; mfadreno_table_texture(&slot, &t); ++slot) {
        const uint32_t bpp = mfcpu_format_bytes(t.pixel_format);
        bool stored = false;
        for (uint32_t i = 0; i < b->table_stored_count && i < MFCS_MAX_TABLE_STORED; ++i) stored |= b->table_stored[i] == slot;
        uint32_t lit = 0;
        for (uint32_t i = 0; i < 256 && bpp; ++i) {
            const uint32_t x = (i % 16u) * t.width / 16u + t.width / 32u, y = (i / 16u) * t.height / 16u + t.height / 32u;
            uint8_t at[16] = {0};
            peek(t.handle, t.offset + (uint64_t)y * t.pitch + (uint64_t)x * bpp, at, bpp);
            for (uint32_t k = 0; k < MIN(bpp, 3u); ++k)
                if (at[k]) {
                    ++lit;
                    break;
                }
        }
        if (stored || t.width >= 256) mfcpu_log("GPU:   texture %u%s: %ux%u format %u kind %u, %u of 256 points lit", slot, stored ? " (written)" : "", t.width, t.height, t.pixel_format, t.kind, lit);
    }
}

int mfadreno_kernel_run(const struct mfadreno_program *p, const struct mfcs_bindings *b, const uint32_t groups[3], const uint32_t grid[3], char *why,
                        size_t why_size) {
    /* bind_stage takes a render stage's bindings, with which a compute function's begin */
    _Static_assert(offsetof(struct mfcs_bindings, buffers) == offsetof(struct mfrp_stage_bindings, buffers) &&
                       offsetof(struct mfcs_bindings, textures) == offsetof(struct mfrp_stage_bindings, textures) &&
                       offsetof(struct mfcs_bindings, samplers) == offsetof(struct mfrp_stage_bindings, samplers), "bindings");
    if (!mfadreno_dev_ready() || mfadreno_line_lost() || groups[0] > 65535 || groups[1] > 65535 || groups[2] > 65535) {
        snprintf(why, why_size, mfadreno_line_lost() ? "GPU: stopped after a failure" : "GPU: not available, or too many threadgroups");
        return 0;
    }
    int result = 0;
    mfadreno_lock();
    struct recorder *const r = begin(NULL, why, why_size);
    VkDescriptorSet set;
    if (r && begin_commands(r) &&
        (!p->vs.table || fill_table(r, p->vs.table_stored ? b : NULL, p->vs.buffer_stored)) && bind_stage(r, &p->vs, (const struct mfrp_stage_bindings *)b, 0, &set)) {
        vk.CmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipeline);
        vk.CmdBindDescriptorSets(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, vk.kernel_layout, 0, 1, &set, 0, NULL);
        if (p->vs.table)
            vk.CmdBindDescriptorSets(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, vk.kernel_layout, TABLE_KERNEL_SET, 1, &job_of(r)->table, 0, NULL);
        const uint32_t all[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
        vk.CmdPushConstants(r->cb, vk.kernel_layout, VK_SHADER_STAGE_COMPUTE_BIT, PUSH_STAGE, sizeof(all), grid ? grid : all);
        vk.CmdDispatch(r->cb, groups[0], groups[1], groups[2]);
        const VkMemoryBarrier written = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
        if (r->nstored)
            vk.CmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &written, 0, NULL, 0, NULL);
        for (unsigned i = 0; i < r->nstored; ++i)
            vk.CmdCopyImageToBuffer(r->cb, r->stored[i].image, VK_IMAGE_LAYOUT_GENERAL, r->stored[i].buffer, 1, &r->stored[i].copy);
        if (end_commands(r)) {
            struct job *const j = job_of(r);
            snprintf(j->what, sizeof(j->what), "compute program %p, %ux%ux%u threadgroups", (const void *)p, groups[0], groups[1], groups[2]);
            j->nshown = 0;
            j->draws_only = false;
            mfadreno_line_add(r->cb, false);
            uint64_t us = 0;
            const VkResult v = mfadreno_line_result(mfadreno_line_queued() - 1u, &us);
            result = v == VK_SUCCESS ? 1 : -1;
            if (result < 0) snprintf(why, why_size, "GPU: %d", v);
            if (mfadreno_knob('N')) tell_textures(p, b, groups);
        }
    }
    if (r) mfadreno_images_done(r->serial, result == 1);
    if (r && !result) clean(job_of(r)); /* never queued */
    unlock_and_release();
    return result;
}

int mfadreno_samples_copy(const struct mfcs_texture *from, const struct mfcs_texture *to, const uint32_t at[6], char *why, size_t why_size) {
    const VkFormat format = mfadreno_pixel_format(from->pixel_format);
    const struct mfcs_texture *const t[2] = {from, to};
    if (!mfadreno_dev_ready() || mfadreno_line_lost() || !format) return 0;
    int result = 0;
    mfadreno_lock();
    struct mfadreno_image im[2];
    const enum mfadreno_kept source = mfadreno_kept_read(format, from->width, from->height, from->handle, from->offset, &im[0]);
    const bool whole = !at[2] && !at[3] && at[4] == to->width && at[5] == to->height;
    struct recorder *const r = source == KEPT_LOST ? NULL : begin(NULL, why, why_size);
    bool ok = r && begin_commands(r);
    for (unsigned i = 0; ok && i < 2; ++i) {
        enum mfadreno_kept held;
        ok = mfadreno_kept_image(format, t[i]->width, t[i]->height, t[i]->handle, t[i]->offset, !i || !whole, r->serial, &held, &im[i]) && (held != KEPT_LOST || (i && whole));
        if (!ok) (void)refuse(r, "copies 4 samples per pixel that are not on the GPU");
        if (!ok || held == KEPT_KNOWN) continue;
        const VkClearColorValue zero = {.uint32 = {0}};
        const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        image_barrier(r, im[i].image, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vk.CmdClearColorImage(r->cb, im[i].image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
        image_barrier(r, im[i].image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    if (ok) {
        const VkImageCopy copy = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffset = {(int32_t)at[0], (int32_t)at[1], 0},
                                  .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffset = {(int32_t)at[2], (int32_t)at[3], 0}, .extent = {at[4], at[5], 1}};
        vk.CmdCopyImage(r->cb, im[0].image, VK_IMAGE_LAYOUT_GENERAL, im[1].image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        if (end_commands(r)) {
            struct job *const j = job_of(r);
            snprintf(j->what, sizeof(j->what), "copy of %ux%u pixels of 4 samples", at[4], at[5]);
            j->nshown = 0;
            j->draws_only = false;
            mfadreno_line_add(r->cb, false);
            uint64_t us = 0;
            const VkResult v = mfadreno_line_result(mfadreno_line_queued() - 1u, &us);
            result = v == VK_SUCCESS ? 1 : -1;
            if (result < 0) snprintf(why, why_size, "GPU: copy of 4 samples per pixel failed (%d)", v);
        }
    }
    if (r) {
        mfadreno_images_done(r->serial, result == 1);
        if (!result) clean(job_of(r)), result = -1; /* never queued; the memory does not have the samples */
    } else if (source == KEPT_LOST) {
        mfadreno_kept_lost(to->handle, to->offset); /* the caller copies the memory */
    } else {
        result = -1;
    }
    unlock_and_release();
    return result;
}
void mfadreno_kernel_writes(const struct mfadreno_program *p, uint32_t *textures, uint32_t *buffers) {
    *textures = p->vs.stored;
    *buffers = p->vs.written;
}

/* The CPU draws the pass: the samples in the images are not what its memory holds after that. */
static void kept_lost(const struct mfrp_pass_desc *d) {
    for (unsigned i = 0; d->samples == 4 && i < MFRP_MAX_RTS; ++i) mfadreno_kept_lost(d->color[i].handle, d->color[i].offset);
    if (d->samples == 4) mfadreno_kept_lost(d->depth.handle, d->depth.offset), mfadreno_kept_lost(d->stencil.handle, d->stencil.offset);
}

int mfadreno_pass_run(struct mfrp_pass *pass, char *why, size_t why_size) {
    if (!mfadreno_dev_ready() || mfadreno_line_lost()) {
        snprintf(why, why_size, mfadreno_line_lost() ? "GPU: stopped after a failure" : "GPU: not available");
        return 0;
    }
    if (pass->d.layers > 1) {
        snprintf(why, why_size, "GPU: %u layers", pass->d.layers);
        return 0;
    }
    const VkRect2D at = area(pass);
    if (!at.extent.width) return 1; /* changes nothing */
    int result = 0;
    const bool telling = mfadreno_knob('N');
    if (telling) pass->later = false;
    mfadreno_lock();
    struct recorder *const r = begin(pass, why, why_size);
    const uint64_t t0 = mfcpu_now_us();
    if (r && record(r, at)) {
        const uint64_t t1 = mfcpu_now_us();
        struct job *const j = job_of(r);
        j->draws_only = only_draws(pass);
        spent.record_us += t1 - t0;
        spent.draws += pass->rec_count;
        if (pass->later) {
            j->draws = pass->rec;
            j->ndraws = pass->rec_count;
            pass->rec = NULL;
            pass->rec_count = pass->rec_cap = 0;
            r->pass = NULL;
        }
        snprintf(j->what, sizeof(j->what), "pass %ux%u, format %u, %u samples, %u draws", pass->d.width, pass->d.height, pass->d.color[0].pixel_format,
                 pass->d.samples, pass->later ? j->ndraws : pass->rec_count);
        j->shown = pass->later ? j->draws : pass->rec;
        j->nshown = pass->later ? j->ndraws : pass->rec_count;
        mfadreno_line_add(r->cb, pass->later);
        uint64_t us = 0;
        const VkResult v = pass->later ? VK_SUCCESS : mfadreno_line_result(mfadreno_line_queued() - 1u, &us);
        if (telling && v == VK_SUCCESS) tell_pass(pass);
        result = v == VK_SUCCESS ? 1 : -1;
        if (result < 0)
            snprintf(why, why_size, "GPU: pass %ux%u with %u draws failed (%d), first %s", pass->d.width, pass->d.height, pass->rec_count, v,
                     pass->rec_count ? pass->rec[0].st.pipeline->name : "-");
        if (++spent.passes == 512) {
            mfcpu_log("GPU: 512 passes, %u draws; on average %llu us to record (%llu us of it cache, %llu KiB), %llu us on the GPU",
                      spent.draws, (unsigned long long)spent.record_us / 512, (unsigned long long)spent.flush_us / 512,
                      (unsigned long long)spent.flush_bytes / 512 / 1024, (unsigned long long)spent.gpu_us / 512);
            memset(&spent, 0, sizeof(spent));
        }
    }
    if (r) mfadreno_images_done(r->serial, result == 1);
    if (r && !result) clean(job_of(r)); /* never queued */
    if (!result) kept_lost(&pass->d);
    unlock_and_release();
    return result;
}
