/* Questions of Metal's protocols that are answered from what a resource or pipeline is. An unanswered one ends the program that asks (VFX in Weather asks
 * every texture for its hazard tracking). Included at the end of MalumV3DMetal.m. */

/* Passes run in the order they were committed and the CPU waits for the GPU, so every resource is tracked. */
enum { RV_HAZARD_TRACKED = 2, RV_KERN_NOT_SUPPORTED = 46, RV_VALIDATION_DISABLED = 2 };
static NSUInteger rv_resource_options(id resource) {
    return rv_msg_u(resource, @selector(cpuCacheMode), 0) | rv_msg_u(resource, @selector(storageMode), 0) << 4 | (NSUInteger)RV_HAZARD_TRACKED << 8;
}

@implementation MalumV3DTexture (Queries)
- (NSUInteger)hazardTrackingMode { return RV_HAZARD_TRACKED; }
- (NSUInteger)resourceOptions { return rv_resource_options(self); }
- (int)setOwnerWithIdentity:(mach_port_t)task { (void)task; return RV_KERN_NOT_SUPPORTED; }
- (float)minLOD { return 0; }
- (NSUInteger)sparseTextureTier { return 0; /* none */ }
- (id)remoteStorageTexture { return nil; }
- (id)newRemoteTextureViewForDevice:(id)device { (void)device; return nil; /* one GPU */ }
- (id)newSharedTextureHandle { return nil; /* not shareable between processes */ }
- (id)newTextureViewWithDescriptor:(id)d {
    if (!d) return nil;
    const NSRange levels = ((NSRange(*)(id, SEL))objc_msgSend)(d, @selector(levelRange));
    const NSRange slices = ((NSRange(*)(id, SEL))objc_msgSend)(d, @selector(sliceRange));
    return [self rvViewWithPixelFormat:rv_msg_u(d, @selector(pixelFormat), 0) textureType:rv_msg_u(d, @selector(textureType), 0) levels:levels slices:slices
                               swizzle:rv_desc_swizzle(d)];
}
@end

@implementation MalumV3DBuffer (Queries)
- (NSUInteger)hazardTrackingMode { return RV_HAZARD_TRACKED; }
- (NSUInteger)resourceOptions { return rv_resource_options(self); }
- (int)setOwnerWithIdentity:(mach_port_t)task { (void)task; return RV_KERN_NOT_SUPPORTED; }
- (NSUInteger)sparseBufferTier { return 0; /* none */ }
- (id)remoteStorageBuffer { return nil; }
- (id)newRemoteBufferViewForDevice:(id)device { (void)device; return nil; /* one GPU */ }
- (void)addDebugMarker:(id)marker range:(NSRange)range { (void)marker, (void)range; /* for a frame capture, which there is not */ }
- (void)removeAllDebugMarkers { }
@end

@implementation MalumV3DRenderPipelineState (Queries)
- (id)reflection { return nil; /* only given out when the pipeline is made */ }
- (NSInteger)shaderValidation { return RV_VALIDATION_DISABLED; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
@end

@implementation MalumV3DComputePipelineState (Queries)
- (id)reflection { return nil; }
- (NSInteger)shaderValidation { return RV_VALIDATION_DISABLED; }
- (MTLSize)requiredThreadsPerThreadgroup { return (MTLSize){0, 0, 0}; /* any */ }
@end

/* What this device does not have: tables of functions, functions added to a finished pipeline, mesh and object stages, indirect command buffers, sparse
 * memory, acceleration structures. nil and 0 are how Metal says so; an NSError has the reason where there is one. */
typedef struct { uint64_t _impl; } MTLResourceID;
static id rv_absent(NSError **error, const char *what) {
    if (error) *error = rv_make_error(1, what);
    malum_public_log(what);
    return nil;
}

@implementation MalumV3DRenderPipelineState (Absent)
- (NSUInteger)allocatedSize { return 0; /* not counted */ }
- (MTLResourceID)gpuResourceID { return (MTLResourceID){0}; }
- (NSUInteger)imageblockSampleLength { return 0; }
- (NSUInteger)imageblockMemoryLengthForDimensions:(MTLSize)size { (void)size; return 0; }
- (NSUInteger)maxTotalThreadsPerObjectThreadgroup { return 0; }
- (NSUInteger)maxTotalThreadsPerMeshThreadgroup { return 0; }
- (NSUInteger)maxTotalThreadgroupsPerMeshGrid { return 0; }
- (NSUInteger)objectThreadExecutionWidth { return 0; }
- (NSUInteger)meshThreadExecutionWidth { return 0; }
- (MTLSize)requiredThreadsPerTileThreadgroup { return (MTLSize){0, 0, 0}; }
- (MTLSize)requiredThreadsPerObjectThreadgroup { return (MTLSize){0, 0, 0}; }
- (MTLSize)requiredThreadsPerMeshThreadgroup { return (MTLSize){0, 0, 0}; }
- (id)functionHandleWithFunction:(id)f stage:(NSUInteger)s { (void)f, (void)s; return nil; }
- (id)functionHandleWithName:(id)n stage:(NSUInteger)s { (void)n, (void)s; return nil; }
- (id)functionHandleWithBinaryFunction:(id)f stage:(NSUInteger)s { (void)f, (void)s; return nil; }
- (id)newVisibleFunctionTableWithDescriptor:(id)d stage:(NSUInteger)s { (void)d, (void)s; return rv_absent(NULL, "render pipeline: no visible function tables"); }
- (id)newIntersectionFunctionTableWithDescriptor:(id)d stage:(NSUInteger)s { (void)d, (void)s; return rv_absent(NULL, "render pipeline: no intersection function tables"); }
- (id)newRenderPipelineDescriptorForSpecialization { return nil; }
- (id)newRenderPipelineStateWithAdditionalBinaryFunctions:(id)f error:(NSError **)e { (void)f; return rv_absent(e, "functions cannot be added to a finished render pipeline"); }
- (id)newRenderPipelineStateWithBinaryFunctions:(id)f error:(NSError **)e { (void)f; return rv_absent(e, "functions cannot be added to a finished render pipeline"); }
@end

@implementation MalumV3DComputePipelineState (Absent)
- (NSUInteger)allocatedSize { return 0; }
- (MTLResourceID)gpuResourceID { return (MTLResourceID){0}; }
- (NSInteger)forwardProgressUsage { return 0; }
- (MTLSize)recommendedPersistentThreadgroupsPerGridForThreadsPerThreadgroup:(MTLSize)size { (void)size; return (MTLSize){0, 0, 0}; }
- (id)functionHandleWithFunction:(id)f { (void)f; return nil; }
- (id)functionHandleWithName:(id)n { (void)n; return nil; }
- (id)functionHandleWithBinaryFunction:(id)f { (void)f; return nil; }
- (id)newVisibleFunctionTableWithDescriptor:(id)d { (void)d; return rv_absent(NULL, "compute pipeline: no visible function tables"); }
- (id)newIntersectionFunctionTableWithDescriptor:(id)d { (void)d; return rv_absent(NULL, "compute pipeline: no intersection function tables"); }
- (id)newComputePipelineStateWithAdditionalBinaryFunctions:(id)f error:(NSError **)e { (void)f; return rv_absent(e, "functions cannot be added to a finished compute pipeline"); }
- (id)newComputePipelineStateWithBinaryFunctions:(id)f error:(NSError **)e { (void)f; return rv_absent(e, "functions cannot be added to a finished compute pipeline"); }
@end

@implementation MalumV3DDepthStencilState (Absent)
- (MTLResourceID)gpuResourceID { return (MTLResourceID){0}; }
@end

@implementation MalumV3DHeap (Queries)
- (NSUInteger)allocatedSize { return [self currentAllocatedSize]; }
- (NSUInteger)resourceOptions { return rv_resource_options(self); }
- (id)newAccelerationStructureWithSize:(NSUInteger)n { (void)n; return nil; }
- (id)newAccelerationStructureWithSize:(NSUInteger)n offset:(NSUInteger)o { (void)n, (void)o; return nil; }
- (id)newAccelerationStructureWithDescriptor:(id)d { (void)d; return nil; }
- (id)newAccelerationStructureWithDescriptor:(id)d offset:(NSUInteger)o { (void)d, (void)o; return nil; }
@end

@implementation MalumV3DBuffer (Absent)
- (id)newTensorWithDescriptor:(id)d offset:(NSUInteger)o error:(NSError **)e { (void)d, (void)o; return rv_absent(e, "this device has no tensors"); }
@end

@implementation RavynV3DMTLDevice (Absent)
- (id)newIndirectCommandBufferWithDescriptor:(id)d maxCommandCount:(NSUInteger)n options:(NSUInteger)o {
    (void)d, (void)n, (void)o;
    return rv_absent(NULL, "this device has no indirect command buffers");
}
- (MTLSize)sparseTileSizeWithTextureType:(NSUInteger)t pixelFormat:(NSUInteger)f sampleCount:(NSUInteger)n { (void)t, (void)f, (void)n; return (MTLSize){0, 0, 0}; }
- (MTLSize)sparseTileSizeWithTextureType:(NSUInteger)t pixelFormat:(NSUInteger)f sampleCount:(NSUInteger)n sparsePageSize:(NSInteger)p {
    (void)t, (void)f, (void)n, (void)p;
    return (MTLSize){0, 0, 0};
}
@end

/* The field stays null, which a shader can ask for. */
@implementation MalumV3DArgumentEncoder (Absent)
- (void)rvNone:(NSUInteger)index of:(const char *)what {
    uint8_t *field = argument_field(self, index);
    if (field) malum_encode(field, 0);
    malum_public_log(what);
}
#define RV_NONE(one, many, what) \
    - (void)one:(id)x atIndex:(NSUInteger)i { (void)x; [self rvNone:i of:"argument encoder: " what " cannot be set"]; } \
    - (void)many:(const id *)x withRange:(NSRange)r { (void)x; for (NSUInteger i = 0; i < r.length; ++i) [self rvNone:r.location + i of:"argument encoder: " what " cannot be set"]; }
RV_NONE(setRenderPipelineState, setRenderPipelineStates, "render pipelines")
RV_NONE(setComputePipelineState, setComputePipelineStates, "compute pipelines")
RV_NONE(setDepthStencilState, setDepthStencilStates, "depth stencil states")
RV_NONE(setIndirectCommandBuffer, setIndirectCommandBuffers, "indirect command buffers")
RV_NONE(setVisibleFunctionTable, setVisibleFunctionTables, "visible function tables")
RV_NONE(setIntersectionFunctionTable, setIntersectionFunctionTables, "intersection function tables")
#undef RV_NONE
- (void)setAccelerationStructure:(id)x atIndex:(NSUInteger)i { (void)x; [self rvNone:i of:"argument encoder: acceleration structures cannot be set"]; }
@end
