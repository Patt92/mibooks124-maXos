/* mfadreno_pipe.c - a Metal render pipeline as a Vulkan pipeline of Turnip. Both functions go from AIR through air2nir, are changed here to name Vulkan's
 * resources (mfadreno_vk.h), and are handed over as NIR; Mesa's ir3 compiles them. Cull mode, topology, depth, stencil and vertex strides are set per
 * draw, so a Metal pipeline is one Vulkan pipeline. */
#include "mfadreno_vk.h"

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "mfcpu.h"
#include "mfcpu_render.h"
#include "vulkan/util/vk_internal_exts.h"

#include <pthread.h>
#include <pthread/qos.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define vk mfadreno_vk

/* ---- buffers ---- */
struct slot_use {
    uint32_t read_to;   /* end of the reads at fixed places */
    bool pointer;       /* read elsewhere, or written */
    bool written;
};
struct buffers {
    struct slot_use use[31];
    struct mfadreno_stage *st;
    unsigned set;
    const char *why;
};

static bool buffer_access(const nir_intrinsic_instr *in, unsigned *index_src, unsigned *offset_src, bool *write) {
    *write = false;
    switch (in->intrinsic) {
    case nir_intrinsic_load_ubo:
    case nir_intrinsic_load_ssbo: *index_src = 0, *offset_src = 1; return true;
    case nir_intrinsic_store_ssbo: *index_src = 1, *offset_src = 2, *write = true; return true;
    case nir_intrinsic_ssbo_atomic:
    case nir_intrinsic_ssbo_atomic_swap: *index_src = 0, *offset_src = 1, *write = true; return true;
    default: return false;
    }
}

static bool survey_buffer(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    (void)b;
    struct buffers *s = data;
    unsigned index, offset;
    bool write;
    if (in->intrinsic == nir_intrinsic_get_ssbo_size) s->why = "asks for the size of a buffer";
    if (!buffer_access(in, &index, &offset, &write)) return false;
    if (!nir_src_is_const(in->src[index]) || nir_src_as_uint(in->src[index]) >= 31) {
        s->why = "picks a buffer at run time";
        return false;
    }
    struct slot_use *u = &s->use[nir_src_as_uint(in->src[index])];
    u->written |= write;
    if (write || !nir_src_is_const(in->src[offset])) {
        u->pointer = true;
        return false;
    }
    const uint64_t end = nir_src_as_uint(in->src[offset]) + (uint64_t)in->def.num_components * MAX2(in->def.bit_size / 8u, 1u);
    if (end > MAX_UBO) u->pointer = true;
    else u->read_to = MAX2(u->read_to, (uint32_t)end);
    return false;
}

static bool lower_buffer(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    struct buffers *s = data;
    unsigned index, offset;
    bool write;
    if (!buffer_access(in, &index, &offset, &write)) return false;
    const unsigned slot = nir_src_as_uint(in->src[index]);
    b->cursor = nir_before_instr(&in->instr);
    nir_def *def = NULL;
    if (!s->use[slot].pointer) {
        nir_def *at = nir_vulkan_resource_index(b, 3, 32, nir_imm_int(b, 0), .desc_set = s->set, .binding = BIND_UBO + slot,
                                                .desc_type = (nir_descriptor_type)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
        nir_def *desc = nir_load_vulkan_descriptor(b, 3, 32, at, .desc_type = (nir_descriptor_type)VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
        def = nir_load_ubo(b, in->def.num_components, in->def.bit_size, nir_trim_vector(b, desc, 2), in->src[offset].ssa,
                           .align_mul = nir_intrinsic_align_mul(in), .align_offset = nir_intrinsic_align_offset(in), .range_base = 0,
                           .range = s->use[slot].read_to);
        nir_def_replace(&in->def, def);
        return true;
    }
    unsigned k = 0;
    while (s->st->pointer[k] != slot) ++k;
    nir_def *base = nir_pack_64_2x32(b, nir_load_push_constant(b, 2, 32, nir_imm_int(b, (int)(s->set * PUSH_STAGE + 8 * k)), .base = 0,
                                                              .range = 2 * PUSH_STAGE));
    nir_def *at = nir_iadd(b, base, nir_u2u64(b, in->src[offset].ssa));
    switch (in->intrinsic) {
    case nir_intrinsic_load_ubo:
    case nir_intrinsic_load_ssbo:
        def = nir_load_global(b, in->def.num_components, in->def.bit_size, at, .align_mul = nir_intrinsic_align_mul(in),
                              .align_offset = nir_intrinsic_align_offset(in));
        break;
    case nir_intrinsic_store_ssbo:
        nir_store_global(b, in->src[0].ssa, at, .write_mask = nir_intrinsic_write_mask(in), .align_mul = nir_intrinsic_align_mul(in),
                         .align_offset = nir_intrinsic_align_offset(in));
        break;
    case nir_intrinsic_ssbo_atomic:
        def = nir_global_atomic(b, in->def.bit_size, at, in->src[2].ssa, .atomic_op = nir_intrinsic_atomic_op(in));
        break;
    default:
        def = nir_global_atomic_swap(b, in->def.bit_size, at, in->src[2].ssa, in->src[3].ssa, .atomic_op = nir_intrinsic_atomic_op(in));
        break;
    }
    if (def) nir_def_rewrite_uses(&in->def, def);
    nir_instr_remove(&in->instr);
    return true;
}

/* ---- textures and samplers ---- */
static nir_variable *resource(nir_shader *s, const struct glsl_type *type, unsigned set, unsigned binding, const char *name) {
    nir_foreach_variable_with_modes(v, s, nir_var_uniform)
        if (v->type == type && v->data.binding == binding && v->data.descriptor_set == set) return v;
    nir_variable *v = nir_variable_create(s, nir_var_uniform, type, name);
    v->data.descriptor_set = set;
    v->data.binding = binding;
    return v;
}

/* An entry of the table of textures or samplers (mfadreno_table_set), taken from the instruction's offset source. */
static nir_def *table_entry(nir_builder *b, nir_tex_instr *tex, nir_tex_src_type source, const struct glsl_type *type, unsigned binding, unsigned count) {
    const int at = nir_tex_instr_src_index(tex, source);
    if (at < 0) return NULL;
    nir_def *entry = tex->src[at].src.ssa;
    if (binding == BIND_TABLE_SAMPLER) entry = nir_iand_imm(b, entry, count - 1u);
    nir_tex_instr_remove_src(tex, (unsigned)at);
    const unsigned set = b->shader->info.stage == MESA_SHADER_COMPUTE ? TABLE_KERNEL_SET : TABLE_SET;
    return &nir_build_deref_array(b, nir_build_deref_var(b, resource(b->shader, glsl_array_type(type, count, 0), set, binding, "table")), entry)->def;
}

static bool lower_texture(nir_builder *b, nir_tex_instr *tex, void *data) {
    struct buffers *const s = data;
    const unsigned set = s->set;
    const nir_alu_type base = nir_alu_type_get_base_type(tex->dest_type);
    b->cursor = nir_before_instr(&tex->instr);
    const struct glsl_type *type = glsl_texture_type(tex->sampler_dim, tex->is_array,
                                                     base == nir_type_int ? GLSL_TYPE_INT : base == nir_type_uint ? GLSL_TYPE_UINT : GLSL_TYPE_FLOAT);
    nir_def *t = table_entry(b, tex, nir_tex_src_texture_offset, type, tex->sampler_dim == GLSL_SAMPLER_DIM_BUF ? BIND_TABLE_BUFFER : BIND_TABLE_TEXTURE,
                             TABLE_TEXTURES);
    if (t) s->st->table = tex->texture_non_uniform = true; /* every thread may name another; undone below where they cannot */
    else t = &nir_build_deref_var(b, resource(b->shader, type, set, BIND_TEXTURE + tex->texture_index, "texture"))->def;
    const unsigned sampler = tex->sampler_index;
    const struct glsl_type *const plain = tex->is_shadow ? glsl_bare_shadow_sampler_type() : glsl_bare_sampler_type();
    nir_def *p = table_entry(b, tex, nir_tex_src_sampler_offset, plain, BIND_TABLE_SAMPLER, TABLE_SAMPLERS);
    if (p) s->st->table = tex->sampler_non_uniform = true;
    if (nir_tex_instr_need_sampler(tex)) {
        if (!p) p = &nir_build_deref_var(b, resource(b->shader, plain, set, BIND_SAMPLER + sampler, "sampler"))->def;
        nir_tex_instr_add_src(tex, nir_tex_src_sampler_deref, p);
    }
    nir_tex_instr_add_src(tex, nir_tex_src_texture_deref, t);
    tex->texture_index = tex->sampler_index = 0;
    return true;
}

static bool survey_global(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    (void)b;
    if (in->intrinsic == nir_intrinsic_store_global || in->intrinsic == nir_intrinsic_global_atomic || in->intrinsic == nir_intrinsic_global_atomic_swap)
        ((struct mfadreno_stage *)data)->global_stored = true;
    return false;
}

/* Writes to a texture_buffer, whose number comes from a buffer. */
static bool lower_buffer_store(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    struct mfadreno_stage *const st = data;
    if (in->intrinsic != nir_intrinsic_image_store || nir_intrinsic_image_dim(in) != GLSL_SAMPLER_DIM_BUF) return false;
    b->cursor = nir_before_instr(&in->instr);
    const nir_alu_type base = nir_alu_type_get_base_type(nir_intrinsic_src_type(in));
    const enum glsl_base_type element = base == nir_type_int ? GLSL_TYPE_INT : base == nir_type_uint ? GLSL_TYPE_UINT : GLSL_TYPE_FLOAT;
    const unsigned set = b->shader->info.stage == MESA_SHADER_COMPUTE ? TABLE_KERNEL_SET : TABLE_SET;
    const struct glsl_type *const type = glsl_array_type(glsl_image_type(GLSL_SAMPLER_DIM_BUF, false, element), TABLE_TEXTURES, 0);
    nir_variable *var = NULL;
    nir_foreach_variable_with_modes(v, b->shader, nir_var_image)
        if (v->data.descriptor_set == set && v->data.binding == BIND_TABLE_BUFFER_STORED && v->type == type) var = v;
    if (!var) {
        var = nir_variable_create(b->shader, nir_var_image, type, "stored");
        var->data.descriptor_set = set;
        var->data.binding = BIND_TABLE_BUFFER_STORED;
        var->data.access = ACCESS_NON_READABLE;
    }
    nir_deref_instr *const deref = nir_build_deref_array(b, nir_build_deref_var(b, var), in->src[0].ssa);
    nir_image_deref_store(b, &deref->def, in->src[1].ssa, nir_imm_int(b, 0), in->src[3].ssa, nir_imm_int(b, 0), .image_dim = GLSL_SAMPLER_DIM_BUF,
                          .image_array = false, .format = PIPE_FORMAT_NONE, .access = ACCESS_NON_READABLE | ACCESS_NON_UNIFORM,
                          .src_type = nir_intrinsic_src_type(in));
    nir_instr_remove(&in->instr);
    st->table = st->buffer_stored = true;
    return true;
}

/* [[color(n)]] arguments: air2nir reads the tile buffer with V3D's intrinsic, one component at a time; here that is an input attachment, which Turnip
 * reads from tile memory. */
static bool lower_fetch(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    const char **why = data;
    if (in->intrinsic != nir_intrinsic_load_tlb_color_brcm) return false;
    const unsigned rt = nir_src_is_const(in->src[0]) ? nir_src_as_uint(in->src[0]) : MFRP_MAX_RTS;
    if (rt >= MFRP_MAX_RTS) {
        *why = "reads a render target past the fourth";
        return false;
    }
    b->cursor = nir_before_instr(&in->instr);
    const struct glsl_type *type = glsl_image_type(GLSL_SAMPLER_DIM_SUBPASS, false, GLSL_TYPE_FLOAT);
    nir_variable *var = NULL;
    nir_foreach_variable_with_modes(v, b->shader, nir_var_image)
        if (v->data.binding == BIND_FETCH + rt) var = v;
    if (!var) {
        var = nir_variable_create(b->shader, nir_var_image, type, "target");
        var->data.descriptor_set = 1;
        var->data.binding = BIND_FETCH + rt;
        var->data.index = rt;
        var->data.access = ACCESS_NON_WRITEABLE;
    }
    nir_deref_instr *d = nir_build_deref_var(b, var);
    nir_def *texel = nir_image_deref_input_attachment_load(b, 4, 32, &d->def, nir_imm_ivec2(b, 0, 0), nir_undef(b, 1, 32), nir_imm_int(b, 0),
                                                           .image_dim = GLSL_SAMPLER_DIM_SUBPASS, .image_array = false, .dest_type = nir_type_float32,
                                                           .access = ACCESS_NON_WRITEABLE, .base = (int)rt, .range = 1);
    nir_def_replace(&in->def, nir_channel(b, texel, nir_intrinsic_component(in)));
    return true;
}

/* The fragment's position and point coordinate are inputs for V3D and system values for Vulkan. */
static bool special_location(int location) { return location == VARYING_SLOT_POS || location == VARYING_SLOT_PNTC; }
static bool lower_special(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    (void)data;
    if (in->intrinsic != nir_intrinsic_load_deref) return false;
    nir_variable *v = nir_intrinsic_get_var(in, 0);
    if (!v || v->data.mode != nir_var_shader_in || !special_location(v->data.location)) return false;
    b->cursor = nir_before_instr(&in->instr);
    nir_def *value = v->data.location == VARYING_SLOT_PNTC ? nir_load_point_coord(b) : nir_load_frag_coord(b);
    nir_def_replace(&in->def, nir_trim_vector(b, value, in->def.num_components));
    return true;
}
static bool remove_special(nir_variable *v, void *data) {
    (void)data;
    return special_location(v->data.location);
}

static bool readable(uint8_t dim) {
    return dim == MF_AIR_TEX_1D || dim == MF_AIR_TEX_1D_ARRAY || dim == MF_AIR_TEX_2D || dim == MF_AIR_TEX_2D_ARRAY || dim == MF_AIR_TEX_3D ||
           dim == MF_AIR_TEX_CUBE || dim == MF_AIR_TEX_CUBE_ARRAY || dim == MF_AIR_TEX_2D_MS;
}

nir_shader *mfadreno_from_air(const void *bitcode, size_t size, const char *name, const struct mf_air_constants *fc,
                              const struct mfrp_linked_function *linked, unsigned linked_count, struct mf_air_varyings *varyings,
                              const struct mfadreno_kernel_desc *kernel, struct mfadreno_stage *st, char *err, size_t err_size) {
    nir_shader *s = mf_air_to_nir_linked(NULL, bitcode, size, name, fc, (const struct mf_air_linked_function *)linked, linked_count, varyings, &st->air,
                                         err, err_size);
    if (!s) return NULL;
    const bool fragment = s->info.stage == MESA_SHADER_FRAGMENT;
    const struct mf_air_info *air = &st->air;
    struct buffers buffers = {.st = st, .set = fragment ? 1u : 0u};
    nir_shader_intrinsics_pass(s, lower_buffer_store, nir_metadata_control_flow, st);
    if (kernel) buffers.why = mfadreno_lower_kernel(s, kernel, st);
    else if (s->info.stage == MESA_SHADER_COMPUTE) buffers.why = "is a compute function";
    NIR_PASS(_, s, nir_lower_variable_initializers, nir_var_function_temp | nir_var_shader_out);
    NIR_PASS(_, s, nir_lower_returns);
    NIR_PASS(_, s, nir_lower_global_vars_to_local);
    NIR_PASS(_, s, nir_split_var_copies);
    NIR_PASS(_, s, nir_lower_var_copies);
    NIR_PASS(_, s, nir_lower_vars_to_ssa);
    NIR_PASS(_, s, nir_opt_constant_folding);
    if (fragment) {
        NIR_PASS(_, s, nir_shader_intrinsics_pass, lower_special, nir_metadata_control_flow, NULL);
        NIR_PASS(_, s, nir_shader_intrinsics_pass, lower_fetch, nir_metadata_control_flow, &buffers.why);
        const nir_remove_dead_variables_options special = {.can_remove_var = remove_special};
        NIR_PASS(_, s, nir_remove_dead_variables, nir_var_shader_in, &special);
    }
    for (unsigned i = 0; i < 16; ++i)
        if ((air->texture_mask >> i & 1) && !readable(air->texture_dim[i])) buffers.why = "has a texture of a kind not known here";
    if (air->reads_layer) buffers.why = "reads its layer"; /* writing it is fine: passes with more than one do not come here */
    if (air->stores_table && !kernel) buffers.why = "writes to a texture out of a buffer";
    if (air->texture_mask >> 16 || air->inline_sampler_count > MAX_SAMPLERS - 16) buffers.why = "has too many textures or samplers";
    nir_shader_intrinsics_pass(s, survey_buffer, nir_metadata_all, &buffers);
    nir_shader_intrinsics_pass(s, survey_global, nir_metadata_all, st); /* before the buffers below become addresses too */
    for (unsigned i = 0; i < 31 && !buffers.why; ++i) {
        const struct slot_use *u = &buffers.use[i];
        if (u->pointer) {
            if (st->pointers == MAX_POINTERS) buffers.why = "has too many buffers";
            else st->pointer[st->pointers++] = (uint8_t)i;
            if (u->written) st->written |= 1u << i;
        } else {
            st->ubo_bytes[i] = u->read_to;
        }
    }
    if (buffers.why) {
        snprintf(err, err_size, "GPU: %s %s", name, buffers.why);
        ralloc_free(s);
        return NULL;
    }
    nir_shader_intrinsics_pass(s, lower_buffer, nir_metadata_control_flow, &buffers);
    const nir_lower_tex_options flat = {.lower_1d = true};
    NIR_PASS(_, s, nir_lower_tex, &flat);
    nir_shader_tex_pass(s, lower_texture, nir_metadata_control_flow, &buffers);
    if (st->table) NIR_PASS(_, s, nir_opt_non_uniform_access);
    for (unsigned i = 0; i < air->inline_sampler_count; ++i) mfcpu_inline_sampler(air->inline_sampler_bits[i], &st->inline_samplers[i]);
    nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
    return s;
}

/* Mesa ends in a trap or a fault on NIR it does not know. In WindowServer that would end the session: while a pipeline is built, such a signal on the
 * building thread jumps back here and the pipeline stays on the CPU. On other threads the previous handler gets it. */
static const int kGuarded[] = {SIGTRAP, SIGABRT, SIGILL, SIGSEGV, SIGBUS};
enum { GUARDED = sizeof(kGuarded) / sizeof(kGuarded[0]) };
static struct sigaction guard_old[GUARDED];
static unsigned guard_users;
static pthread_mutex_t guard_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread sigjmp_buf *guard_jump;
/* Where the compiler ended: return addresses, innermost first, for llvm-symbolizer. */
static uintptr_t guard_trace[16];

static void guard_handler(int sig, siginfo_t *info, void *context) {
    (void)info;
    if (guard_jump) {
        const ucontext_t *u = context;
        guard_trace[0] = (uintptr_t)u->uc_mcontext->__ss.__pc;
        guard_trace[1] = (uintptr_t)u->uc_mcontext->__ss.__lr;
        const uintptr_t here = (uintptr_t)&u, end = here + (8u << 20); /* the frames lie above, on the stack of mfadreno_on_deep_stack */
        uintptr_t fp = (uintptr_t)u->uc_mcontext->__ss.__fp;
        for (unsigned i = 2; i < 16; ++i) {
            const bool good = fp > here && fp < end && fp % 16 == 0;
            guard_trace[i] = good ? ((const uintptr_t *)fp)[1] : 0;
            fp = good ? ((const uintptr_t *)fp)[0] : 0;
        }
        siglongjmp(*guard_jump, sig);
    }
    for (unsigned i = 0; i < GUARDED; ++i)
        if (kGuarded[i] == sig) sigaction(sig, &guard_old[i], NULL);
}
static void guard(bool on) {
    pthread_mutex_lock(&guard_lock);
    if (on && guard_users++ == 0) {
        struct sigaction sa = {.sa_flags = SA_SIGINFO};
        sa.sa_sigaction = guard_handler;
        sigemptyset(&sa.sa_mask);
        for (unsigned i = 0; i < GUARDED; ++i) sigaction(kGuarded[i], &sa, &guard_old[i]);
    } else if (!on && --guard_users == 0) {
        for (unsigned i = 0; i < GUARDED; ++i) sigaction(kGuarded[i], &guard_old[i], NULL);
    }
    pthread_mutex_unlock(&guard_lock);
}

static void log_trace(int sig) {
    extern const char __dso_handle[];
    char line[400] = "";
    int n = 0;
    for (unsigned i = 0; i < 16 && guard_trace[i]; ++i)
        n += snprintf(line + n, sizeof(line) - (size_t)n, " %#lx", (unsigned long)(guard_trace[i] - (uintptr_t)__dso_handle));
    mfcpu_log("GPU: the compiler ended with signal %d at%s in this bundle; what it has not compiled yet stays on the CPU", sig, line);
}

VkResult mfadreno_create_pipeline(const VkGraphicsPipelineCreateInfo *render, const VkComputePipelineCreateInfo *kernel, VkPipelineCache cache,
                                  VkPipeline *out, int *sig) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER; /* a jump may leave a lock of Mesa held; then no further pipeline is built */
    static bool broken;
    sigjmp_buf jump;
    volatile VkResult r = VK_ERROR_UNKNOWN;
    pthread_mutex_lock(&one);
    guard(true);
    *sig = broken ? -1 : sigsetjmp(jump, 1);
    if (*sig == 0) {
        guard_jump = &jump;
        r = render ? vk.CreateGraphicsPipelines(vk.device, cache, 1, render, NULL, out) : vk.CreateComputePipelines(vk.device, cache, 1, kernel, NULL, out);
    }
    guard_jump = NULL;
    guard(false);
    if (*sig > 0) log_trace(*sig);
    broken |= *sig > 0;
    pthread_mutex_unlock(&one);
    return r;
}

static VkBlendFactor blend_factor(uint8_t mtl) {
    static const VkBlendFactor f[15] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
        VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_CONSTANT_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA};
    return f[mtl < 15 ? mtl : 0];
}

/* Integers for a function that takes floats: Metal hands it their values (5 becomes 5.0). Undefined for 32 bits, which the hardware does not convert. */
static VkFormat as_float(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UINT: return VK_FORMAT_R8_USCALED;
    case VK_FORMAT_R8_SINT: return VK_FORMAT_R8_SSCALED;
    case VK_FORMAT_R8G8_UINT: return VK_FORMAT_R8G8_USCALED;
    case VK_FORMAT_R8G8_SINT: return VK_FORMAT_R8G8_SSCALED;
    case VK_FORMAT_R8G8B8_UINT: return VK_FORMAT_R8G8B8_USCALED;
    case VK_FORMAT_R8G8B8_SINT: return VK_FORMAT_R8G8B8_SSCALED;
    case VK_FORMAT_R8G8B8A8_UINT: return VK_FORMAT_R8G8B8A8_USCALED;
    case VK_FORMAT_R8G8B8A8_SINT: return VK_FORMAT_R8G8B8A8_SSCALED;
    case VK_FORMAT_R16_UINT: return VK_FORMAT_R16_USCALED;
    case VK_FORMAT_R16_SINT: return VK_FORMAT_R16_SSCALED;
    case VK_FORMAT_R16G16_UINT: return VK_FORMAT_R16G16_USCALED;
    case VK_FORMAT_R16G16_SINT: return VK_FORMAT_R16G16_SSCALED;
    case VK_FORMAT_R16G16B16_UINT: return VK_FORMAT_R16G16B16_USCALED;
    case VK_FORMAT_R16G16B16_SINT: return VK_FORMAT_R16G16B16_SSCALED;
    case VK_FORMAT_R16G16B16A16_UINT: return VK_FORMAT_R16G16B16A16_USCALED;
    case VK_FORMAT_R16G16B16A16_SINT: return VK_FORMAT_R16G16B16A16_SSCALED;
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32_UINT:
    case VK_FORMAT_R32G32B32_SINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: return VK_FORMAT_UNDEFINED;
    default: return f;
    }
}
static bool vertex_input(const struct mfrp_pipeline_desc *d, const struct mfadreno_program *p, VkVertexInputAttributeDescription *a, uint32_t *attributes,
                         VkVertexInputBindingDescription *b, VkVertexInputBindingDivisorDescription *v, uint32_t *bindings, uint32_t *divisors, char *err,
                         size_t err_size) {
    uint32_t seen = 0;
    for (unsigned i = 0; i < MFRP_MAX_ATTRS; ++i) {
        if (!(p->vs.air.vertex_input_mask >> i & 1)) continue;
        const struct mfrp_vertex_attr *in = &d->attr[i];
        VkFormat format = d->has_vertex_desc ? mfadreno_vertex_format(in->format) : VK_FORMAT_UNDEFINED;
        if (p->vs.air.vertex_input_float >> i & 1) format = as_float(format);
        if (!format || in->buffer >= 31 || d->layout[in->buffer].step_function > 2) {
            snprintf(err, err_size, "GPU: attribute %u: vertex format %u in buffer %u", i, in->format, in->buffer);
            return false;
        }
        a[(*attributes)++] = (VkVertexInputAttributeDescription){i, in->buffer, format, in->offset};
        if (seen >> in->buffer & 1) continue;
        seen |= 1u << in->buffer;
        const struct mfrp_vertex_layout *l = &d->layout[in->buffer];
        b[(*bindings)++] = (VkVertexInputBindingDescription){in->buffer, 0, l->step_function == 1 ? VK_VERTEX_INPUT_RATE_VERTEX : VK_VERTEX_INPUT_RATE_INSTANCE};
        if (l->step_function != 1) v[(*divisors)++] = (VkVertexInputBindingDivisorDescription){in->buffer, l->step_function == 0 ? 0 : MAX2(l->step_rate, 1u)};
    }
    return true;
}

/* key: names the functions in the cache, NULL: no cache. Without vs the pipeline must come from the cache. */
static bool build(struct mfadreno_program *p, const struct mfrp_pipeline_desc *d, nir_shader *vs, nir_shader *fs, const uint8_t *key, VkPipelineCache cache,
                  char *err, size_t err_size) {
    VkVertexInputAttributeDescription attributes[MFRP_MAX_ATTRS];
    VkVertexInputBindingDescription bindings[MFRP_MAX_ATTRS];
    VkVertexInputBindingDivisorDescription divisors[MFRP_MAX_ATTRS];
    uint32_t nattributes = 0, nbindings = 0, ndivisors = 0;
    if (!vertex_input(d, p, attributes, &nattributes, bindings, divisors, &nbindings, &ndivisors, err, err_size)) return false;
    const VkPipelineVertexInputDivisorStateCreateInfo divisor = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO,
        .vertexBindingDivisorCount = ndivisors, .pVertexBindingDivisors = divisors};
    const VkPipelineVertexInputStateCreateInfo input = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .pNext = ndivisors ? &divisor : NULL,
        .vertexBindingDescriptionCount = nbindings, .pVertexBindingDescriptions = bindings, .vertexAttributeDescriptionCount = nattributes,
        .pVertexAttributeDescriptions = attributes};
    VkPipelineColorBlendAttachmentState blend[MFRP_MAX_RTS];
    VkFormat formats[MFRP_MAX_RTS];
    uint32_t targets = 0;
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) {
        const struct mfrp_color_desc *c = &d->color[i];
        formats[i] = c->pixel_format ? mfadreno_pixel_format(c->pixel_format) : VK_FORMAT_UNDEFINED;
        if (c->pixel_format && !formats[i]) {
            snprintf(err, err_size, "GPU: colour attachment %u has format %u", i, c->pixel_format);
            return false;
        }
        if (c->pixel_format) targets = i + 1;
        blend[i] = (VkPipelineColorBlendAttachmentState){c->blend, blend_factor(c->src_rgb), blend_factor(c->dst_rgb), (VkBlendOp)c->op_rgb,
            blend_factor(c->src_a), blend_factor(c->dst_a), (VkBlendOp)c->op_a,
            (c->write_mask & 8 ? VK_COLOR_COMPONENT_R_BIT : 0u) | (c->write_mask & 4 ? VK_COLOR_COMPONENT_G_BIT : 0u) |
                (c->write_mask & 2 ? VK_COLOR_COMPONENT_B_BIT : 0u) | (c->write_mask & 1 ? VK_COLOR_COMPONENT_A_BIT : 0u)};
    }
    const bool depth = d->depth_format != 0, stencil = d->stencil_format != 0;
    const VkFormat zs = depth && stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : depth ? VK_FORMAT_D32_SFLOAT : stencil ? VK_FORMAT_S8_UINT : VK_FORMAT_UNDEFINED;
    const uint32_t indices[MFRP_MAX_RTS] = {0, 1, 2, 3};
    const VkRenderingInputAttachmentIndexInfo fetch = {.sType = VK_STRUCTURE_TYPE_RENDERING_INPUT_ATTACHMENT_INDEX_INFO, .colorAttachmentCount = targets,
                                                       .pColorAttachmentInputIndices = indices};
    const VkPipelineRenderingCreateInfo rendering = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .pNext = &fetch,
        .colorAttachmentCount = targets, .pColorAttachmentFormats = formats, .depthAttachmentFormat = depth ? zs : VK_FORMAT_UNDEFINED,
        .stencilAttachmentFormat = stencil ? zs : VK_FORMAT_UNDEFINED};
    const VkPipelineShaderStageModuleIdentifierCreateInfoEXT named = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT,
                                                                      .identifierSize = MFADRENO_KEY_BYTES, .pIdentifier = key};
    const void *const name = key ? &named : NULL;
    const VkPipelineShaderStageNirCreateInfoMESA nir[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, .pNext = name, .nir = vs},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, .pNext = name, .nir = fs}};
    const VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = vs ? &nir[0] : name, .stage = VK_SHADER_STAGE_VERTEX_BIT, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = fs ? &nir[1] : name, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .pName = "main"}};
    static const VkPrimitiveTopology topology[4] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineInputAssemblyStateCreateInfo assembly = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                             .topology = topology[d->topology_class & 3]};
    const VkPipelineViewportStateCreateInfo viewport = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo raster = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .rasterizerDiscardEnable = !d->rasterization_enabled, .lineWidth = 1.0f};
    const VkPipelineMultisampleStateCreateInfo samples = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                          .rasterizationSamples = d->sample_count == 4 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT,
        .alphaToCoverageEnable = d->alpha_to_coverage};
    const VkPipelineDepthStencilStateCreateInfo zstate = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    const VkPipelineColorBlendStateCreateInfo colour = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .flags = p->fs.air.fb_fetch_mask ? VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT : 0,
        .attachmentCount = targets, .pAttachments = blend};
    static const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
        VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS,
        VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
        VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_BOUNDS};
    const VkPipelineDynamicStateCreateInfo dynamic = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                      .dynamicStateCount = sizeof(states) / sizeof(states[0]), .pDynamicStates = states};
    const VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
        .flags = vs ? 0 : VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, .stageCount = d->fs_bitcode ? 2 : 1, .pStages = stages,
        .pVertexInputState = &input, .pInputAssemblyState = &assembly, .pViewportState = &viewport, .pRasterizationState = &raster,
        .pMultisampleState = &samples, .pDepthStencilState = &zstate, .pColorBlendState = &colour, .pDynamicState = &dynamic, .layout = vk.layout};
    int sig = 0;
    const VkResult r = mfadreno_create_pipeline(&info, NULL, cache, &p->pipeline, &sig);
    if (r != VK_SUCCESS) snprintf(err, err_size, "GPU: %s/%s does not compile (%d, signal %d)", d->vs_name, d->fs_name, r, sig);
    return r == VK_SUCCESS;
}

static bool possible(const struct mfrp_pipeline_desc *d) { return (d->sample_count <= 1 || d->sample_count == 4) && !d->alpha_to_one; }

static struct mfadreno_program *build_program(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc,
                                              const struct mf_air_constants *fs_fc, char *err, size_t err_size) {
    if (!possible(d)) {
        snprintf(err, err_size, "GPU: no pipeline for %u samples, alpha to one %d", d->sample_count, d->alpha_to_one);
        return NULL;
    }
    struct mfadreno_program *p = calloc(1, sizeof(*p));
    struct mf_air_varyings *varyings = calloc(1, sizeof(*varyings));
    nir_shader *vs = NULL, *fs = NULL;
    bool ok = p && varyings;
    if (!ok) snprintf(err, err_size, "GPU: out of memory");
    if (ok) vs = mfadreno_from_air(d->vs_bitcode, d->vs_size, d->vs_name, vs_fc, d->vs_linked, d->vs_linked_count, varyings, NULL, &p->vs, err, err_size);
    if (vs && d->fs_bitcode) /* without one the pipeline writes only depth and stencil */
        fs = mfadreno_from_air(d->fs_bitcode, d->fs_size, d->fs_name, fs_fc, d->fs_linked, d->fs_linked_count, varyings, NULL, &p->fs, err, err_size);
    const bool made = vs && (fs || !d->fs_bitcode);
    if (made && p->fs.air.fb_fetch_mask && d->sample_count > 1) {
        snprintf(err, err_size, "GPU: %s reads a target of 4 samples", d->fs_name);
        ok = false;
    }
    uint8_t key[MFADRENO_KEY_BYTES];
    VkPipelineCache cache = VK_NULL_HANDLE; /* of this pipeline alone, for its file */
    const VkPipelineCacheCreateInfo empty = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    const bool keep = made && ok && mfadreno_cache_key(d, vs_fc, fs_fc, key) && vk.CreatePipelineCache(vk.device, &empty, NULL, &cache) == VK_SUCCESS;
    ok = made && ok && build(p, d, vs, fs, keep ? key : NULL, cache, err, err_size);
    if (ok && keep) mfadreno_cache_store(key, p, cache);
    if (keep) vk.DestroyPipelineCache(vk.device, cache, NULL);
    if (vs) ralloc_free(vs);
    if (fs) ralloc_free(fs);
    free(varyings);
    if (ok) return p;
    free(p);
    return NULL;
}

/* LLVM and ir3 recurse deeply; the threads Metal's callers bring may have only 512 KiB of stack. */
struct build_call {
    const struct mfrp_pipeline_desc *d;
    const struct mf_air_constants *vs_fc, *fs_fc;
    char *err;
    size_t err_size;
    struct mfadreno_program *result;
};
static void build_call(void *arg) {
    struct build_call *c = arg;
    c->result = build_program(c->d, c->vs_fc, c->fs_fc, c->err, c->err_size);
}
struct deep_call {
    void (*f)(void *);
    void *arg;
};
static void *deep_thread(void *arg) {
    const struct deep_call *c = arg;
    c->f(c->arg);
    return NULL;
}
bool mfadreno_on_deep_stack(void (*f)(void *), void *arg) {
    struct deep_call c = {f, arg};
    pthread_attr_t attr;
    pthread_t t;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8u << 20);
    pthread_attr_set_qos_class_np(&attr, qos_class_self(), 0);
    const bool ok = pthread_create(&t, &attr, deep_thread, &c) == 0;
    pthread_attr_destroy(&attr);
    if (ok) pthread_join(t, NULL);
    return ok;
}
struct mfadreno_program *mfadreno_program_build(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc,
                                                const struct mf_air_constants *fs_fc, char *err, size_t err_size) {
    struct build_call c = {d, vs_fc, fs_fc, err, err_size, NULL};
    if (!mfadreno_on_deep_stack(build_call, &c)) snprintf(err, err_size, "GPU: no thread to compile on");
    return c.result;
}

struct mfadreno_program *mfadreno_program_cached(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc,
                                                 const struct mf_air_constants *fs_fc) {
    uint8_t key[MFADRENO_KEY_BYTES];
    VkPipelineCache cache;
    char err[160];
    if (!possible(d)) return NULL;
    if (!mfadreno_cache_key(d, vs_fc, fs_fc, key)) return NULL;
    struct mfadreno_program *p = calloc(1, sizeof(*p));
    if (!p || !mfadreno_cache_load(key, p, &cache)) {
        free(p);
        return NULL;
    }
    const bool ok = build(p, d, NULL, NULL, key, cache, err, sizeof(err));
    vk.DestroyPipelineCache(vk.device, cache, NULL);
    if (ok) return p;
    mfcpu_log("%s: its file in the program cache does not fit", err);
    free(p);
    return NULL;
}

void mfadreno_program_free(struct mfadreno_program *p) {
    if (!p) return;
    mfadreno_lock(); /* no pass that uses it is running then */
    vk.DestroyPipeline(vk.device, p->pipeline, NULL);
    mfadreno_unlock();
    free(p);
}
