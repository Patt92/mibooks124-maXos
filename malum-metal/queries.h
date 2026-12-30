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
