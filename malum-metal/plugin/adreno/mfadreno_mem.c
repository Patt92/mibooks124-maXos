/* mfadreno_mem.c - memory of the Adreno render path: the plug-in's objects as imports, upload memory of a pass, the driver's own images, samplers.
 * Everything but mfadreno_dev_forget wants mfadreno_lock held. */
#include "mfadreno_vk.h"

#include "mfcpu.h"
#include "mfcpu_mem.h"
#include "mfcpu_render.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define vk mfadreno_vk
enum { MAX_IMPORTS = 768, MAX_CHUNKS = 64, CHUNK = 1 << 20, MAX_IMAGES = 96, MAX_SAMPLER_STATES = 256 };
static const uint64_t kMostImported = 768ull << 20, kMostImages = 256ull << 20;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
void mfadreno_lock(void) { pthread_mutex_lock(&lock); }
void mfadreno_unlock(void) { pthread_mutex_unlock(&lock); }

extern bool tu_malum_coherent; /* malum-metal/mesa/turnip/tu_knl_malum.cc */
void mfadreno_cache_flush(const void *p, size_t bytes) {
    __asm__ volatile("dsb sy" ::: "memory");
    if (tu_malum_coherent) return;
    for (uintptr_t a = (uintptr_t)p & ~(uintptr_t)63, end = (uintptr_t)p + bytes; a < end; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

/* ---- the plug-in's objects ---- */
struct entry {
    uint32_t handle, serial;
    bool fixed; /* a program knows its address */
    struct mfadreno_import im;
};
static struct entry imports[MAX_IMPORTS];
static uint64_t imported;

static void drop_import(struct entry *e) {
    mfadreno_idle();
    vk.DestroyBuffer(vk.device, e->im.buffer, NULL);
    vk.FreeMemory(vk.device, e->im.memory, NULL);
    imported -= e->im.bytes;
    memset(e, 0, sizeof(*e));
}

static struct entry *oldest(uint32_t serial) {
    struct entry *best = NULL;
    for (unsigned i = 0; i < MAX_IMPORTS; ++i)
        if (imports[i].handle && !imports[i].fixed && imports[i].serial != serial && (!best || imports[i].serial < best->serial)) best = &imports[i];
    return best;
}

static bool make_import(struct entry *e, uint8_t *host, uint64_t bytes) {
    e->im = (struct mfadreno_import){.host = host, .bytes = bytes, .skew = (uint32_t)((uintptr_t)host & 4095u)};
    const uint64_t whole = (e->im.skew + bytes + 4095u) & ~4095ull;
    const VkImportMemoryHostPointerInfoEXT import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, .pHostPointer = host - e->im.skew};
    const VkMemoryAllocateFlagsInfo flags = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = &import,
                                             .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    const VkMemoryAllocateInfo memory = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &flags, .allocationSize = whole,
                                         .memoryTypeIndex = vk.local_type};
    if (vk.AllocateMemory(vk.device, &memory, NULL, &e->im.memory) != VK_SUCCESS) return false;
    const VkBufferCreateInfo buffer = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = whole,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
                 VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT};
    if (vk.CreateBuffer(vk.device, &buffer, NULL, &e->im.buffer) != VK_SUCCESS ||
        vk.BindBufferMemory(vk.device, e->im.buffer, e->im.memory, 0) != VK_SUCCESS) {
        vk.DestroyBuffer(vk.device, e->im.buffer, NULL);
        vk.FreeMemory(vk.device, e->im.memory, NULL);
        return false;
    }
    e->im.address = e->im.skew + vk.GetBufferDeviceAddress(vk.device, &(VkBufferDeviceAddressInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                                                                                                    .buffer = e->im.buffer});
    imported += bytes;
    return true;
}

const struct mfadreno_import *mfadreno_object(uint32_t handle, uint32_t serial, char *err, size_t err_size) {
    uint64_t bytes = 0;
    uint8_t *host = mfcpu_mem_host(handle, 0, 1, &bytes);
    if (!host) {
        snprintf(err, err_size, "GPU: object %u is not mapped", handle);
        return NULL;
    }
    struct entry *slot = NULL;
    for (unsigned i = 0; i < MAX_IMPORTS; ++i) {
        struct entry *e = &imports[i];
        if (e->handle == handle) {
            if (e->im.host == host && e->im.bytes == bytes) {
                e->serial = serial;
                return &e->im;
            }
            drop_import(e); /* the handle names other memory now */
        }
        if (!e->handle && !slot) slot = e;
    }
    for (;;) {
        if (slot && imported + bytes <= kMostImported && make_import(slot, host, bytes)) {
            slot->handle = handle;
            slot->serial = serial;
            return &slot->im;
        }
        struct entry *old = oldest(serial);
        if (!old) break;
        drop_import(old);
        if (!slot) slot = old;
    }
    if (slot) memset(slot, 0, sizeof(*slot));
    snprintf(err, err_size, "GPU: object %u (%llu bytes) cannot be imported", handle, (unsigned long long)bytes);
    return NULL;
}

static void drop_kept(uint32_t handle);
static void forget_lost(uint32_t handle, const uint64_t *offset);
void mfadreno_dev_forget(uint32_t handle) {
    if (!handle || !vk.device) return;
    mfadreno_lock();
    for (unsigned i = 0; i < MAX_IMPORTS; ++i)
        if (imports[i].handle == handle) drop_import(&imports[i]);
    drop_kept(handle);
    forget_lost(handle, NULL);
    mfadreno_unlock();
}

uint64_t mfadreno_dev_address(uint32_t handle) {
    char why[160];
    uint64_t address = 0;
    if (!handle || !mfadreno_dev_ready()) return 0;
    mfadreno_lock();
    const struct mfadreno_import *im = mfadreno_object(handle, 0, why, sizeof(why));
    for (unsigned i = 0; im && i < MAX_IMPORTS; ++i)
        if (&imports[i].im == im) imports[i].fixed = true, address = im->address;
    mfadreno_unlock();
    if (!im) mfcpu_log("%s", why);
    return address;
}

/* ---- textures and samplers that buffers name ---- */
static struct {
    struct mfcs_texture t;
    const uint64_t *gen;
} *table;
static uint32_t table_end; /* no texture from here on */
static struct mfcs_sampler table_samplers[TABLE_SAMPLERS] = {{.valid = 1, .normalized = 1}};
static uint32_t table_sampler_count = 1;

void mfadreno_table_set(uint32_t slot, const struct mfcs_texture *t, const uint64_t *gen) {
    if (!slot || slot >= TABLE_TEXTURES) return;
    mfadreno_lock();
    if (t && !table) table = calloc(TABLE_TEXTURES, sizeof(*table));
    if (table) {
        memset(&table[slot], 0, sizeof(table[slot]));
        if (t) table[slot].t = *t, table[slot].gen = gen, table_end = slot >= table_end ? slot + 1u : table_end;
    }
    mfadreno_unlock();
}
bool mfadreno_table_texture(uint32_t *slot, struct mfcs_texture *out) {
    for (; *slot < table_end; ++*slot) {
        if (!table[*slot].t.handle) continue;
        *out = table[*slot].t;
        if (out->gen && table[*slot].gen) out->gen = __atomic_load_n(table[*slot].gen, __ATOMIC_ACQUIRE);
        return true;
    }
    return false;
}
uint32_t mfadreno_table_sampler(const struct mfcs_sampler *s) {
    uint32_t i = 0;
    mfadreno_lock();
    while (i < table_sampler_count && memcmp(&table_samplers[i], s, sizeof(*s))) ++i;
    if (i == TABLE_SAMPLERS) i = 0;
    else if (i == table_sampler_count) table_samplers[table_sampler_count++] = *s;
    mfadreno_unlock();
    return i;
}
uint32_t mfadreno_table_samplers(const struct mfcs_sampler **all) {
    *all = table_samplers;
    return table_sampler_count;
}

/* ---- upload memory ---- */
struct chunk {
    VkBuffer buffer;
    uint8_t *host;
    uint64_t address;
    uint32_t bytes, used;
};
static struct chunk all_chunks[MFADRENO_JOBS][MAX_CHUNKS], *chunks = all_chunks[0];

static bool make_chunk(struct chunk *c, uint32_t bytes) {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const VkBufferCreateInfo buffer = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes,
        .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
    const VkMemoryAllocateFlagsInfo flags = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    const VkMemoryAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &flags, .allocationSize = bytes,
                                       .memoryTypeIndex = vk.shared_type};
    void *host = NULL;
    if (vk.CreateBuffer(vk.device, &buffer, NULL, &c->buffer) != VK_SUCCESS) return false;
    if (vk.AllocateMemory(vk.device, &info, NULL, &memory) != VK_SUCCESS || vk.BindBufferMemory(vk.device, c->buffer, memory, 0) != VK_SUCCESS ||
        vk.MapMemory(vk.device, memory, 0, VK_WHOLE_SIZE, 0, &host) != VK_SUCCESS) {
        vk.DestroyBuffer(vk.device, c->buffer, NULL);
        vk.FreeMemory(vk.device, memory, NULL);
        memset(c, 0, sizeof(*c));
        return false;
    }
    c->host = host;
    c->bytes = bytes;
    c->used = 0;
    c->address = vk.GetBufferDeviceAddress(vk.device, &(VkBufferDeviceAddressInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = c->buffer});
    return true;
}

bool mfadreno_upload(uint32_t bytes, struct mfadreno_upload *u) {
    for (unsigned i = 0; i < MAX_CHUNKS; ++i) {
        struct chunk *c = &chunks[i];
        if (!c->bytes && !make_chunk(c, bytes > CHUNK ? (bytes + CHUNK - 1u) & ~(uint32_t)(CHUNK - 1) : CHUNK)) return false;
        const uint32_t at = (c->used + 255u) & ~255u;
        if (at > c->bytes || bytes > c->bytes - at) continue;
        c->used = at + bytes;
        *u = (struct mfadreno_upload){c->host + at, c->buffer, at, c->address + at};
        return true;
    }
    return false;
}
void mfadreno_upload_reset(unsigned job) {
    chunks = all_chunks[job];
    for (unsigned i = 0; i < MAX_CHUNKS; ++i) chunks[i].used = 0;
}

/* ---- images of the driver ---- */
VkComponentMapping mfadreno_swizzle(uint32_t swizzle) {
    static const VkComponentSwizzle map[6] = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R,
                                              VK_COMPONENT_SWIZZLE_G,    VK_COMPONENT_SWIZZLE_B,   VK_COMPONENT_SWIZZLE_A};
    const uint32_t s = swizzle ? swizzle : MFCS_SWIZZLE_IDENTITY;
    VkComponentSwizzle c[4];
    for (unsigned i = 0; i < 4; ++i) c[i] = (s >> 8 * i & 0xffu) < 6u ? map[s >> 8 * i & 0xffu] : VK_COMPONENT_SWIZZLE_IDENTITY;
    return (VkComponentMapping){c[0], c[1], c[2], c[3]};
}

struct scratch {
    VkFormat format;
    uint32_t w, h, kind, count, levels, swizzle, serial;
    enum mfadreno_use use;
    VkDeviceMemory memory;
    uint64_t bytes;
    struct mfadreno_image im;
    uint32_t owner; /* 0: for any pass; else the memory whose 4x samples, or a copy of which, it holds */
    uint64_t owner_offset;
    uint64_t gen;   /* a copy: the texture's contents (mfcs.h) it was made from */
    bool filled;    /* the pass that puts them here has run */
};
static struct scratch images[MAX_IMAGES];
static uint64_t image_bytes;

static void drop_image(struct scratch *s) {
    mfadreno_idle();
    vk.DestroyImageView(vk.device, s->im.view, NULL);
    vk.DestroyImage(vk.device, s->im.image, NULL);
    vk.FreeMemory(vk.device, s->memory, NULL);
    image_bytes -= s->bytes;
    memset(s, 0, sizeof(*s));
}

static VkImageAspectFlags aspect(VkFormat f) {
    return f == VK_FORMAT_S8_UINT                ? VK_IMAGE_ASPECT_STENCIL_BIT
           : f == VK_FORMAT_D32_SFLOAT_S8_UINT ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
           : f == VK_FORMAT_D32_SFLOAT         ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                : VK_IMAGE_ASPECT_COLOR_BIT;
}

static bool same_shape(const struct scratch *s, VkFormat format, uint32_t w, uint32_t h, uint32_t kind, uint32_t count, uint32_t levels, uint32_t swizzle,
                       enum mfadreno_use use) {
    return s->format == format && s->w == w && s->h == h && s->kind == kind && s->count == count && s->levels == levels && s->swizzle == swizzle &&
           s->use == use;
}

static VkImageViewType view_type(uint32_t kind) {
    switch (kind) {
    case MFCS_TEX_2D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case MFCS_TEX_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case MFCS_TEX_CUBE: return VK_IMAGE_VIEW_TYPE_CUBE;
    case MFCS_TEX_CUBE_ARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

bool mfadreno_scratch_image(VkFormat format, uint32_t w, uint32_t h, uint32_t kind, uint32_t count, uint32_t levels, uint32_t swizzle, enum mfadreno_use use,
                            uint32_t serial, struct mfadreno_image *out) {
    struct scratch *slot = NULL;
    for (unsigned i = 0; i < MAX_IMAGES; ++i) {
        struct scratch *s = &images[i];
        if (same_shape(s, format, w, h, kind, count, levels, swizzle, use) && s->serial != serial && !s->owner) {
            s->serial = serial;
            *out = s->im;
            return true;
        }
        if (!s->format && !slot) slot = s;
    }
    while (!slot || image_bytes > kMostImages) {
        struct scratch *old = NULL;
        for (unsigned i = 0; i < MAX_IMAGES; ++i)
            if (images[i].format && images[i].serial != serial && (!images[i].owner || images[i].gen) && (!old || images[i].serial < old->serial)) old = &images[i];
        if (!old) break;
        drop_image(old);
        if (!slot) slot = old;
    }
    if (!slot) return false;
    const bool volume = kind == MFCS_TEX_3D, cube = kind == MFCS_TEX_CUBE || kind == MFCS_TEX_CUBE_ARRAY;
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
        .imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, .format = format, .extent = {w, h, volume ? count : 1}, .mipLevels = levels,
        .arrayLayers = volume ? 1 : count,
        .samples = use == USE_ATTACHMENT_4X ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT,
        .usage = use == USE_STORED                             ? VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                 : use == USE_READ                             ? VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                 : use == USE_ATTACHMENT_4X ? (aspect(format) == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                                                                                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                                                                                           : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
                 : aspect(format) == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
                                                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                                                               : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    struct scratch s = {.format = format, .w = w, .h = h, .kind = kind, .count = count, .levels = levels, .swizzle = swizzle, .serial = serial, .use = use};
    if (vk.CreateImage(vk.device, &info, NULL, &s.im.image) != VK_SUCCESS) return false;
    VkMemoryRequirements need;
    vk.GetImageMemoryRequirements(vk.device, s.im.image, &need);
    const VkMemoryAllocateInfo memory = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size, .memoryTypeIndex = vk.local_type};
    const VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = s.im.image,
        .viewType = view_type(kind), .format = format, .components = mfadreno_swizzle(use == USE_READ ? swizzle : 0),
        .subresourceRange = {aspect(format), 0, levels, 0, volume ? 1 : count}};
    if (vk.AllocateMemory(vk.device, &memory, NULL, &s.memory) != VK_SUCCESS || vk.BindImageMemory(vk.device, s.im.image, s.memory, 0) != VK_SUCCESS ||
        vk.CreateImageView(vk.device, &view, NULL, &s.im.view) != VK_SUCCESS) {
        vk.DestroyImage(vk.device, s.im.image, NULL);
        vk.FreeMemory(vk.device, s.memory, NULL);
        return false;
    }
    s.bytes = need.size;
    image_bytes += s.bytes;
    *slot = s;
    *out = s.im;
    return true;
}

/* The images that hold something for the memory at handle. */
static void drop_kept(uint32_t handle) {
    for (unsigned i = 0; i < MAX_IMAGES; ++i)
        if (images[i].format && images[i].owner == handle) drop_image(&images[i]);
}

/* Memory whose 4x samples are gone: the CPU has drawn there, or an image with them was dropped. With more than fit, all counts as lost. */
static struct {
    uint32_t handle;
    uint64_t offset;
} lost[64];
static unsigned lost_count;
static bool lost_all;
static bool is_lost(uint32_t handle, uint64_t offset) {
    for (unsigned i = 0; i < lost_count; ++i)
        if (lost[i].handle == handle && lost[i].offset == offset) return true;
    return lost_all;
}
static void set_lost(uint32_t handle, uint64_t offset) {
    if (is_lost(handle, offset)) return;
    if (lost_count == sizeof(lost) / sizeof(lost[0])) lost_all = true;
    else lost[lost_count].handle = handle, lost[lost_count++].offset = offset;
}
static void forget_lost(uint32_t handle, const uint64_t *offset) { /* NULL: at every offset */
    for (unsigned i = 0; i < lost_count;)
        if (lost[i].handle == handle && (!offset || lost[i].offset == *offset)) lost[i] = lost[--lost_count];
        else ++i;
}

void mfadreno_images_done(uint32_t serial, bool drawn) {
    for (unsigned i = 0; i < MAX_IMAGES; ++i)
        if (images[i].format && images[i].serial == serial) images[i].filled = drawn;
}
void mfadreno_copies_stale(uint32_t handle) {
    for (unsigned i = 0; i < MAX_IMAGES; ++i)
        if (images[i].format && images[i].owner == handle && images[i].gen) images[i].gen = UINT64_MAX;
}

bool mfadreno_copy_image(VkFormat format, const struct mfcs_texture *t, uint32_t count, uint32_t levels, uint32_t serial, bool *known,
                         struct mfadreno_image *out) {
    const bool lasts = t->gen && t->owned_bo && !t->surface_id;
    *known = false;
    for (unsigned i = 0; lasts && i < MAX_IMAGES; ++i) {
        struct scratch *s = &images[i];
        if (!s->gen || s->owner != t->handle || s->owner_offset != t->offset ||
            !same_shape(s, format, t->width, t->height, t->kind, count, levels, t->swizzle, USE_READ))
            continue;
        *known = s->filled && s->gen == t->gen;
        if (!*known && s->serial == serial) continue; /* the pass reads what it holds */
        s->filled = *known;
        s->gen = t->gen;
        s->serial = serial;
        *out = s->im;
        return true;
    }
    if (!mfadreno_scratch_image(format, t->width, t->height, t->kind, count, levels, t->swizzle, USE_READ, serial, out)) return false;
    for (unsigned i = 0; lasts && i < MAX_IMAGES; ++i)
        if (images[i].format && images[i].im.image == out->image)
            images[i].owner = t->handle, images[i].owner_offset = t->offset, images[i].gen = t->gen, images[i].filled = false;
    return true;
}

void mfadreno_kept_lost(uint32_t handle, uint64_t offset) {
    if (!handle) return;
    drop_kept(handle);
    set_lost(handle, offset);
}

bool mfadreno_kept_image(VkFormat format, uint32_t w, uint32_t h, uint32_t handle, uint64_t offset, bool loads, uint32_t serial, enum mfadreno_kept *held,
                         struct mfadreno_image *out) {
    if (!loads) forget_lost(handle, &offset); /* all of it is written anew */
    *held = is_lost(handle, offset) ? KEPT_LOST : KEPT_FRESH;
    for (unsigned i = 0; i < MAX_IMAGES; ++i) {
        struct scratch *s = &images[i];
        if (!s->format || s->gen || s->owner != handle || s->owner_offset != offset) continue;
        if (s->format == format && s->w == w && s->h == h) {
            s->serial = serial;
            if (s->filled) *held = KEPT_KNOWN;
            *out = s->im;
            return true;
        }
        if (s->filled && loads) *held = KEPT_LOST;
        drop_image(s); /* the memory is another texture's now */
    }
    if (!mfadreno_scratch_image(format, w, h, MFCS_TEX_2D, 1, 1, 0, USE_ATTACHMENT_4X, serial, out)) return false;
    for (unsigned i = 0; i < MAX_IMAGES; ++i)
        if (images[i].format && images[i].im.image == out->image) images[i].owner = handle, images[i].owner_offset = offset, images[i].filled = false;
    return true;
}

enum mfadreno_kept mfadreno_kept_read(VkFormat format, uint32_t w, uint32_t h, uint32_t handle, uint64_t offset, struct mfadreno_image *out) {
    for (unsigned i = 0; i < MAX_IMAGES; ++i) {
        const struct scratch *s = &images[i];
        if (!s->format || s->gen || s->owner != handle || s->owner_offset != offset || !s->filled) continue;
        if (s->format != format || s->w != w || s->h != h) return KEPT_LOST;
        *out = s->im;
        return KEPT_KNOWN;
    }
    return is_lost(handle, offset) ? KEPT_LOST : KEPT_FRESH;
}

/* ---- samplers ---- */
VkSampler mfadreno_sampler(const struct mfcs_sampler *s) {
    static struct {
        struct mfcs_sampler state;
        VkSampler sampler;
    } known[MAX_SAMPLER_STATES];
    static unsigned count;
    static const VkSamplerAddressMode address[6] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    for (unsigned i = 0; i < count; ++i)
        if (!memcmp(&known[i].state, s, sizeof(*s))) return known[i].sampler;
    if (count == MAX_SAMPLER_STATES) return VK_NULL_HANDLE;
    const bool zero = s->addr_s == MFCS_ADDR_CLAMP_ZERO || s->addr_t == MFCS_ADDR_CLAMP_ZERO || s->addr_r == MFCS_ADDR_CLAMP_ZERO;
    const VkSamplerCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = s->mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST, .minFilter = s->min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = s->mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = address[s->addr_s < 6 ? s->addr_s : 0], .addressModeV = address[s->addr_t < 6 ? s->addr_t : 0],
        .addressModeW = address[s->addr_r < 6 ? s->addr_r : 0], .anisotropyEnable = s->max_aniso > 1 && s->normalized, .maxAnisotropy = s->max_aniso,
        .compareEnable = s->compare != 0, .compareOp = (VkCompareOp)(s->compare & 7),
        .minLod = s->mip && s->lod_clamp ? s->lod_min : 0.0f, .maxLod = !s->mip ? 0.0f : s->lod_clamp ? s->lod_max : VK_LOD_CLAMP_NONE,
        .borderColor = zero || s->border == MFCS_BORDER_TRANSPARENT_BLACK ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                       : s->border == MFCS_BORDER_OPAQUE_BLACK            ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                                                          : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
        .unnormalizedCoordinates = !s->normalized};
    VkSampler sampler;
    if (vk.CreateSampler(vk.device, &info, NULL, &sampler) != VK_SUCCESS) return VK_NULL_HANDLE;
    known[count].state = *s;
    known[count++].sampler = sampler;
    return sampler;
}
