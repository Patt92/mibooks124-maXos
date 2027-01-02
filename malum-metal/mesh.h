/* Mesh pipelines and draws: the object and the mesh function become one vertex function (air/air_mesh.h), so a mesh draw is a plain draw whose vertex
 * bindings are put together from the two stages'. Included at the end of MalumV3DMetal.m. */

@implementation MalumV3DAppRenderEncoder (Mesh)
/* One thread in each threadgroup is what the joined function can do; grid is counted in threadgroups. */
- (void)rvDrawMesh:(MTLSize)grid object:(MTLSize)object mesh:(MTLSize)mesh {
    if (_failed || _ended) return;
    const struct mf_air_mesh *const m = _meshPso ? (const struct mf_air_mesh *)_meshPso->_mesh : NULL;
    if (!m) {
        [self rvFail:"mesh draw without a mesh pipeline"];
        return;
    }
    if (mesh.width != 1 || mesh.height != 1 || mesh.depth != 1 || (m->has_object && (object.width != 1 || object.height != 1 || object.depth != 1))) {
        [self rvFail:"mesh draw with more than one thread in a threadgroup"];
        return;
    }
    if (!grid.width || !grid.height || !grid.depth) return;
    const uint32_t size[3] = {(uint32_t)grid.width, (uint32_t)grid.height, (uint32_t)grid.depth};
    uint32_t vertices = m->vertices;
    for (unsigned k = 0; k < 3; ++k)
        if (size[k] != (&grid.width)[k] || __builtin_mul_overflow(vertices, size[k], &vertices)) {
            [self rvFail:"mesh draw with more than 2^32 vertices"];
            return;
        }
    struct mfrp_stage_bindings *const vs = &_st.vs;
    const struct mfrp_stage_bindings vertex = *vs; /* a vertex pipeline bound later finds its own again */
    memset(vs, 0, sizeof(*vs));
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; ++i)
        if (m->buffers[i].stage != MF_AIR_MESH_UNUSED) vs->buffers[i] = _meshStages[m->buffers[i].stage].buffers[m->buffers[i].slot];
    for (unsigned i = 0; i < MFCS_MAX_TEXTURES; ++i)
        if (m->textures[i].stage != MF_AIR_MESH_UNUSED) vs->textures[i] = _meshStages[m->textures[i].stage].textures[m->textures[i].slot];
    for (unsigned i = 0; i < MFCS_MAX_SAMPLERS; ++i)
        if (m->samplers[i].stage != MF_AIR_MESH_UNUSED) vs->samplers[i] = _meshStages[m->samplers[i].stage].samplers[m->samplers[i].slot];
    vs->buffers[m->grid_slot].bytes = size;
    vs->buffers[m->grid_slot].bytes_len = sizeof(size);
    struct mfrp_draw draw;
    memset(&draw, 0, sizeof(draw));
    draw.primitive = m->primitive;
    draw.vertex_count = vertices;
    draw.instance_count = 1;
    _meshDraw = YES;
    [self rvDraw:&draw];
    _meshDraw = NO;
    *vs = vertex;
}
- (void)drawMeshThreadgroups:(MTLSize)grid threadsPerObjectThreadgroup:(MTLSize)object threadsPerMeshThreadgroup:(MTLSize)mesh {
    [self rvDrawMesh:grid object:object mesh:mesh];
}
- (void)drawMeshThreads:(MTLSize)threads threadsPerObjectThreadgroup:(MTLSize)object threadsPerMeshThreadgroup:(MTLSize)mesh {
    [self rvDrawMesh:threads object:object mesh:mesh]; /* as many threadgroups as threads, or refused */
}
- (void)drawMeshThreadgroupsWithIndirectBuffer:(id)b
                          indirectBufferOffset:(NSUInteger)o
                   threadsPerObjectThreadgroup:(MTLSize)object
                     threadsPerMeshThreadgroup:(MTLSize)mesh {
    const uint32_t *const a = (const uint32_t *)rv_indirect_args(self, b, o, 12);
    if (a) [self rvDrawMesh:(MTLSize){a[0], a[1], a[2]} object:object mesh:mesh];
}

#define RV_MESH_STAGE(Name, STAGE)                                                                                                                 \
    -(void)set##Name##Bytes : (const void *)p length : (NSUInteger)n atIndex : (NSUInteger)i { [self rvSetBytes:p length:n index:i stage:STAGE]; } \
    -(void)set##Name##Buffer : (id)b offset : (NSUInteger)o atIndex : (NSUInteger)i { [self rvSetBuffer:b offset:o index:i stage:STAGE]; }         \
    -(void)set##Name##BufferOffset : (NSUInteger)o atIndex : (NSUInteger)i { [self rvSetOffset:o index:i stage:STAGE]; }                           \
    -(void)set##Name##Buffers : (const id *)b offsets : (const NSUInteger *)o withRange : (NSRange)r {                                             \
        for (NSUInteger k = 0; k < r.length; ++k) [self rvSetBuffer:b ? b[k] : nil offset:o ? o[k] : 0 index:r.location + k stage:STAGE];          \
    }                                                                                                                                              \
    -(void)set##Name##Texture : (id)t atIndex : (NSUInteger)i { [self rvSetTexture:t index:i stage:STAGE]; }                                       \
    -(void)set##Name##Textures : (const id *)t withRange : (NSRange)r {                                                                            \
        for (NSUInteger k = 0; k < r.length; ++k) [self rvSetTexture:t ? t[k] : nil index:r.location + k stage:STAGE];                             \
    }                                                                                                                                              \
    -(void)set##Name##SamplerState : (id)s atIndex : (NSUInteger)i { [self rvSetSampler:s index:i stage:STAGE]; }                                  \
    -(void)set##Name##SamplerStates : (const id *)s withRange : (NSRange)r {                                                                       \
        for (NSUInteger k = 0; k < r.length; ++k) [self rvSetSampler:s ? s[k] : nil index:r.location + k stage:STAGE];                             \
    }                                                                                                                                              \
    -(void)set##Name##SamplerState : (id)s lodMinClamp : (float)a lodMaxClamp : (float)b atIndex : (NSUInteger)i {                                 \
        [self rvSetSampler:s lodMin:a lodMax:b index:i stage:STAGE];                                                                               \
    }                                                                                                                                              \
    -(void)set##Name##SamplerStates : (const id *)s lodMinClamps : (const float *)a lodMaxClamps : (const float *)b withRange : (NSRange)r {       \
        for (NSUInteger k = 0; k < r.length; ++k)                                                                                                  \
            [self rvSetSampler:s ? s[k] : nil lodMin:a ? a[k] : 0.0f lodMax:b ? b[k] : RV_FLT_MAX index:r.location + k stage:STAGE];               \
    }
RV_MESH_STAGE(Object, 2 + MF_AIR_MESH_OBJECT)
RV_MESH_STAGE(Mesh, 2 + MF_AIR_MESH_MESH)
- (void)setObjectThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
    (void)n, (void)i; /* functions that have threadgroup memory are refused when the pipeline is made */
}
@end

@implementation MalumV3DRenderPipelineState (Mesh)
- (NSUInteger)maxTotalThreadsPerObjectThreadgroup { return _mesh && ((struct mf_air_mesh *)_mesh)->has_object; }
- (NSUInteger)maxTotalThreadsPerMeshThreadgroup { return _mesh != NULL; }
- (NSUInteger)maxTotalThreadgroupsPerMeshGrid { return _mesh ? ((struct mf_air_mesh *)_mesh)->grids : 0; }
- (NSUInteger)objectThreadExecutionWidth { return [self maxTotalThreadsPerObjectThreadgroup]; }
- (NSUInteger)meshThreadExecutionWidth { return [self maxTotalThreadsPerMeshThreadgroup]; }
@end

/* Metal's own methods check the descriptor first and end the program where it has no pixel format. */
@implementation RavynV3DMTLDevice (Mesh)
- (id)newRenderPipelineStateWithMeshDescriptor:(id)desc error:(NSError **)err { return [self newRenderPipelineStateWithDescriptor:desc error:err]; }
- (id)newRenderPipelineStateWithMeshDescriptor:(id)desc options:(NSUInteger)opts reflection:(id *)refl error:(NSError **)err {
    return [self newRenderPipelineStateWithDescriptor:desc options:opts reflection:refl error:err];
}
- (void)newRenderPipelineStateWithMeshDescriptor:(id)desc options:(NSUInteger)opts completionHandler:(void (^)(id, id, NSError *))handler {
    [self newRenderPipelineStateWithDescriptor:desc options:opts completionHandler:handler];
}
@end
