/* mfadreno_kernel.c - a Metal compute function as a Vulkan compute pipeline of Turnip. The function goes the way of the render functions
 * (mfadreno_pipe.c); what Metal gives only with the dispatch, the size of a threadgroup and of its memory, is compiled in, so there is one pipeline for
 * every combination. */
#include "mfadreno_vk.h"

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_format_convert.h"
#include "mfcpu_cache.h"
#include "util/mesa-blake3.h"
#include "vulkan/util/vk_internal_exts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define vk mfadreno_vk
enum { kMostShared = 32768 };

struct lowering {
    const struct mfadreno_kernel_desc *d;
    struct mfadreno_stage *st;
    uint32_t block[2], tg_offset[MF_AIR_MAX_TG_BUFFERS];
    uint32_t sampled;
    bool sampled_table; /* reads textures whose number comes from a buffer */
    bool texture_fence;
    const char *why;
};

static uint32_t align16(uint32_t v) { return (v + 15u) & ~15u; }

/* Threadgroup memory: the function's own, its imageblock, then the [[threadgroup(n)]] arguments; as mfcs_dispatch lays it out for the CPU. */
static uint32_t shared_layout(struct lowering *l, uint32_t own) {
    const struct mf_air_info *air = &l->st->air;
    uint64_t end = own;
    for (unsigned k = 0; k < 2; ++k) l->block[k] = l->d->block[k] ? l->d->block[k] : l->d->threads[k];
    if (air->imageblock_pixel_bytes) end = MAX2(end, air->imageblock_shared_base + (uint64_t)l->block[0] * l->block[1] * air->imageblock_pixel_bytes);
    if (end > kMostShared) return UINT32_MAX;
    end = align16((uint32_t)end);
    for (unsigned n = 0; n < MF_AIR_MAX_TG_BUFFERS; ++n) {
        if (!(air->tg_buffer_mask >> n & 1)) continue;
        l->tg_offset[n] = (uint32_t)end;
        end += MAX2(l->d->threadgroup_length[n], air->tg_buffer_size[n]);
        if (end > kMostShared) return UINT32_MAX;
        end = align16((uint32_t)end);
    }
    return (uint32_t)end;
}

/* The block of parameters the CPU back end fills for each dispatch. */
static bool parameter(const struct lowering *l, uint32_t at, uint32_t *v) {
    if (at == MF_AIR_IB_PARAM_OFF || at == MF_AIR_IB_PARAM_OFF + 4) {
        *v = l->block[(at - MF_AIR_IB_PARAM_OFF) / 4];
        return true;
    }
    if (at < MF_AIR_TG_PARAM_OFF || at >= MF_AIR_TG_PARAM_OFF + 4 * MF_AIR_MAX_TG_BUFFERS || at % 4) return false;
    *v = l->tg_offset[(at - MF_AIR_TG_PARAM_OFF) / 4];
    return true;
}

static bool lower_intrinsic(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    struct lowering *l = data;
    b->cursor = nir_before_instr(&in->instr);
    switch (in->intrinsic) {
    case nir_intrinsic_load_ubo: {
        if (!nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0]) != MF_AIR_IB_PARAM_UBO) return false;
        nir_def *v[4];
        if (!nir_src_is_const(in->src[1]) || in->def.bit_size != 32 || in->def.num_components > 4) {
            l->why = "reads its parameters in an unknown way";
            return false;
        }
        for (unsigned i = 0; i < in->def.num_components; ++i) {
            uint32_t word = 0;
            if (!parameter(l, nir_src_as_uint(in->src[1]) + 4 * i, &word)) l->why = "reads an unknown parameter";
            v[i] = nir_imm_int(b, (int)word);
        }
        nir_def_replace(&in->def, nir_vec(b, v, in->def.num_components));
        return true;
    }
    case nir_intrinsic_image_store: {
        const bool line = nir_intrinsic_image_dim(in) == GLSL_SAMPLER_DIM_1D; /* a 2D one of height 1 */
        const bool table = (nir_intrinsic_access(in) & ACCESS_NON_UNIFORM) != 0; /* its number comes from a buffer */
        const enum glsl_sampler_dim dim = GLSL_SAMPLER_DIM_2D;
        if ((!table && (!nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0]) >= 16)) || (nir_intrinsic_image_dim(in) != dim && !line) ||
            nir_intrinsic_image_array(in)) {
            l->why = "writes a texture that is not 1D or 2D, or an imageblock";
            return false;
        }
        const unsigned slot = table ? 0 : nir_src_as_uint(in->src[0]);
        const nir_alu_type base = nir_alu_type_get_base_type(nir_intrinsic_src_type(in));
        const enum glsl_base_type element = base == nir_type_int ? GLSL_TYPE_INT : base == nir_type_uint ? GLSL_TYPE_UINT : GLSL_TYPE_FLOAT;
        nir_def *value = in->src[3].ssa;
        if (value->bit_size == 16) value = base == nir_type_int ? nir_i2i32(b, value) : base == nir_type_uint ? nir_u2u32(b, value) : nir_f2f32(b, value);
        if (!table && base == nir_type_float && (l->d->srgb >> slot & 1)) {
            nir_def *rgb = nir_format_linear_to_srgb(b, nir_fsat(b, nir_trim_vector(b, value, 3)));
            value = nir_vec4(b, nir_channel(b, rgb, 0), nir_channel(b, rgb, 1), nir_channel(b, rgb, 2), nir_channel(b, value, 3));
        }
        if (!nir_src_is_const(in->src[4]) || nir_src_as_uint(in->src[4])) l->st->stored_levels = true;
        nir_def *at = in->src[1].ssa;
        if (line) at = nir_vec4(b, nir_channel(b, at, 0), nir_imm_int(b, 0), nir_imm_int(b, 0), nir_imm_int(b, 0));
        const struct glsl_type *one = glsl_image_type(dim, false, element), *type = table ? glsl_array_type(one, TABLE_TEXTURES, 0) : one;
        const unsigned set = table ? TABLE_KERNEL_SET : 0, binding = table ? BIND_TABLE_STORED : BIND_STORE + slot;
        const enum gl_access_qualifier access = ACCESS_NON_READABLE | (table ? ACCESS_NON_UNIFORM : 0);
        nir_variable *var = NULL;
        nir_foreach_variable_with_modes(v, b->shader, nir_var_image)
            if (v->data.descriptor_set == set && v->data.binding == binding && v->type == type) var = v;
        if (!var) {
            var = nir_variable_create(b->shader, nir_var_image, type, "stored");
            var->data.descriptor_set = set;
            var->data.binding = binding;
            var->data.access = ACCESS_NON_READABLE;
        }
        nir_deref_instr *deref = nir_build_deref_var(b, var);
        if (table) deref = nir_build_deref_array(b, deref, in->src[0].ssa);
        nir_image_deref_store(b, &deref->def, at, nir_imm_int(b, 0), value, nir_imm_int(b, 0), .image_dim = dim, .image_array = false,
                              .format = PIPE_FORMAT_NONE, .access = access,
                              .src_type = base == nir_type_int ? nir_type_int32 : base == nir_type_uint ? nir_type_uint32 : nir_type_float32);
        nir_instr_remove(&in->instr);
        if (table) l->st->table = l->st->table_stored = true;
        else l->st->stored |= 1u << slot;
        return true;
    }
    case nir_intrinsic_barrier: {
        if (nir_intrinsic_execution_scope(in) != SCOPE_NONE) l->st->barriers = true;
        const nir_variable_mode modes = nir_intrinsic_memory_modes(in);
        l->texture_fence |= (modes & nir_var_image) != 0;
        if (!(modes & nir_var_mem_ssbo)) return false;
        nir_intrinsic_set_memory_modes(in, modes | nir_var_mem_global); /* buffers are reached by address */
        return true;
    }
    case nir_intrinsic_image_deref_store: return false; /* of a texture_buffer: done */
    default:
        if (nir_intrinsic_has_image_dim(in)) l->why = "uses a texture in a way not known here";
        return false;
    }
}
static bool see_texture(nir_builder *b, nir_tex_instr *tex, void *data) {
    (void)b;
    if (nir_tex_instr_src_index(tex, nir_tex_src_texture_offset) >= 0) ((struct lowering *)data)->sampled_table = true;
    else if (tex->texture_index < 32) ((struct lowering *)data)->sampled |= 1u << tex->texture_index;
    return false;
}

const char *mfadreno_lower_kernel(struct nir_shader *s, const struct mfadreno_kernel_desc *d, struct mfadreno_stage *st) {
    struct lowering l = {.d = d, .st = st};
    if (s->info.stage != MESA_SHADER_COMPUTE) return "is not a compute function";
    if (st->air.tile_rt_mask) return "works on a render pass's tiles";
    const uint32_t shared = shared_layout(&l, s->info.shared_size);
    if (shared == UINT32_MAX) return "needs too much threadgroup memory";
    s->info.shared_size = shared;
    s->info.shared_memory_explicit_layout = true;
    s->info.workgroup_size_variable = false;
    for (unsigned k = 0; k < 3; ++k) s->info.workgroup_size[k] = (uint16_t)d->threads[k];
    if (d->clip) { /* threads outside the grid end at once */
        nir_builder b = nir_builder_at(nir_before_impl(nir_shader_get_entrypoint(s)));
        nir_def *size = nir_imm_ivec3(&b, (int)d->threads[0], (int)d->threads[1], (int)d->threads[2]);
        nir_def *at = nir_iadd(&b, nir_imul(&b, nir_load_workgroup_id(&b), size), nir_load_local_invocation_id(&b));
        nir_def *grid = nir_load_push_constant(&b, 3, 32, nir_imm_int(&b, PUSH_STAGE), .base = 0, .range = 2 * PUSH_STAGE);
        nir_push_if(&b, nir_bany(&b, nir_uge(&b, at, grid)));
        nir_jump(&b, nir_jump_return);
        nir_pop_if(&b, NULL);
    }
    nir_shader_intrinsics_pass(s, lower_intrinsic, nir_metadata_control_flow, &l);
    if (!l.why) nir_shader_tex_pass(s, see_texture, nir_metadata_all, &l);
    /* Reads go through a view of their own and see what was there before the dispatch. Metal promises more only after a fence for textures. */
    if (!l.why && ((l.sampled & st->stored) || (l.sampled_table && st->table_stored)) && l.texture_fence) l.why = "reads back what it has written to a texture";
    st->reread = l.sampled & st->stored;
    if (!l.why && d->clip && st->barriers) l.why = "has barriers in incomplete threadgroups";
    return l.why;
}

static bool cache_key(const struct mfadreno_kernel_desc *d, uint8_t key[MFADRENO_KEY_BYTES]) {
    struct mesa_blake3 h;
    if (!mfadreno_cache_begin(&h)) return false;
    mfcpu_cache_hash(&h, "kernel", 6);
    mfadreno_cache_function(&h, d->bitcode, d->size, d->name, d->constants, d->linked, d->linked_count);
    _mesa_blake3_update(&h, d->threads, sizeof(d->threads));
    _mesa_blake3_update(&h, d->block, sizeof(d->block));
    _mesa_blake3_update(&h, d->threadgroup_length, sizeof(d->threadgroup_length));
    const uint32_t clip = d->clip;
    _mesa_blake3_update(&h, &clip, sizeof(clip));
    _mesa_blake3_update(&h, &d->srgb, sizeof(d->srgb));
    _mesa_blake3_final(&h, key);
    return true;
}

static bool create(struct mfadreno_program *p, const struct mfadreno_kernel_desc *d, nir_shader *s, const uint8_t *key, VkPipelineCache cache, char *err,
                   size_t err_size) {
    const VkPipelineShaderStageModuleIdentifierCreateInfoEXT named = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT,
                                                                      .identifierSize = MFADRENO_KEY_BYTES, .pIdentifier = key};
    const VkPipelineShaderStageNirCreateInfoMESA nir = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, .pNext = key ? &named : NULL,
                                                        .nir = s};
    const VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .flags = s ? 0 : VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = s ? (const void *)&nir : &named, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .pName = "main"},
        .layout = vk.kernel_layout};
    int sig = 0;
    const VkResult r = mfadreno_create_pipeline(NULL, &info, cache, &p->pipeline, &sig);
    if (r != VK_SUCCESS) snprintf(err, err_size, "GPU: %s does not compile (%d, signal %d)", d->name, r, sig);
    return r == VK_SUCCESS;
}

struct build_call {
    const struct mfadreno_kernel_desc *d;
    char *err;
    size_t err_size;
    struct mfadreno_program *result;
};
static void build(void *arg) {
    struct build_call *c = arg;
    const struct mfadreno_kernel_desc *d = c->d;
    struct mfadreno_program *p = calloc(1, sizeof(*p));
    struct mf_air_varyings *varyings = calloc(1, sizeof(*varyings));
    nir_shader *s = NULL;
    if (!p || !varyings) snprintf(c->err, c->err_size, "GPU: out of memory");
    else s = mfadreno_from_air(d->bitcode, d->size, d->name, d->constants, d->linked, d->linked_count, varyings, d, &p->vs, c->err, c->err_size);
    uint8_t key[MFADRENO_KEY_BYTES];
    VkPipelineCache cache = VK_NULL_HANDLE;
    const VkPipelineCacheCreateInfo empty = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    const bool keep = s && cache_key(d, key) && vk.CreatePipelineCache(vk.device, &empty, NULL, &cache) == VK_SUCCESS;
    const bool ok = s && create(p, d, s, keep ? key : NULL, cache, c->err, c->err_size);
    if (ok && keep) mfadreno_cache_store(key, p, cache);
    if (keep) vk.DestroyPipelineCache(vk.device, cache, NULL);
    if (s) ralloc_free(s);
    free(varyings);
    if (ok) c->result = p;
    else free(p);
}
struct mfadreno_program *mfadreno_kernel_build(const struct mfadreno_kernel_desc *d, char *err, size_t err_size) {
    struct build_call c = {d, err, err_size, NULL};
    if (!mfadreno_on_deep_stack(build, &c)) snprintf(err, err_size, "GPU: no thread to compile on");
    return c.result;
}

struct mfadreno_program *mfadreno_kernel_cached(const struct mfadreno_kernel_desc *d) {
    uint8_t key[MFADRENO_KEY_BYTES];
    VkPipelineCache cache = VK_NULL_HANDLE;
    char err[256] = "";
    struct mfadreno_program *p = calloc(1, sizeof(*p));
    if (p && cache_key(d, key) && mfadreno_cache_load(key, p, &cache)) {
        const bool ok = create(p, d, NULL, key, cache, err, sizeof(err));
        vk.DestroyPipelineCache(vk.device, cache, NULL);
        if (ok) return p;
    }
    free(p);
    return NULL;
}
