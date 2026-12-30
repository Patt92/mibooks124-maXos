/* conformance_test: every method Metal's protocols require, asked of the driver's own objects. A program that calls one that is missing ends there.
 * Runs on the device and prints what is missing; built like argument_test.m. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <objc/runtime.h>

static unsigned asked, missing;
static void protocol(id object, Protocol *p, NSMutableSet *seen, NSMutableArray *absent) {
    if (!p || [seen containsObject:@(protocol_getName(p))]) return;
    [seen addObject:@(protocol_getName(p))];
    unsigned n = 0;
    struct objc_method_description *m = protocol_copyMethodDescriptionList(p, YES, YES, &n);
    for (unsigned i = 0; i < n; ++i) {
        ++asked;
        if (![object respondsToSelector:m[i].name]) [absent addObject:NSStringFromSelector(m[i].name)];
    }
    free(m);
    unsigned k = 0;
    Protocol *__unsafe_unretained *up = protocol_copyProtocolList(p, &k);
    for (unsigned i = 0; i < k; ++i)
        if (strcmp(protocol_getName(up[i]), "NSObject")) protocol(object, up[i], seen, absent);
    free(up);
}
static void check(const char *name, id object) {
    if (!object) { printf("%s: no such object\n", name); ++missing; return; }
    NSMutableArray *absent = [NSMutableArray new];
    protocol(object, objc_getProtocol(name), [NSMutableSet new], absent);
    [absent sortUsingSelector:@selector(compare:)];
    missing += absent.count;
    printf("%s (%s): %lu missing%s%s\n", name, object_getClassName(object), (unsigned long)absent.count, absent.count ? ": " : "",
           [absent componentsJoinedByString:@" "].UTF8String);
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\nstruct A { device float *p; };\n"
            "kernel void k(device A &a [[buffer(0)]]) { a.p[0] = 1; }\nvertex float4 v(uint i [[vertex_id]]) { return float4(i); }\nfragment float4 f() { return 1; }\n"
            options:nil error:&e];
        id<MTLFunction> k = [lib newFunctionWithName:@"k"];
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        id<MTLCommandBuffer> work = [queue commandBuffer];
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        id<MTLTexture> texture = [dev newTextureWithDescriptor:td];
        MTLHeapDescriptor *hd = [MTLHeapDescriptor new];
        hd.size = 65536;
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [lib newFunctionWithName:@"v"], pd.fragmentFunction = [lib newFunctionWithName:@"f"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = texture, rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        check("MTLDevice", dev);
        check("MTLLibrary", lib);
        check("MTLFunction", k);
        check("MTLCommandQueue", queue);
        check("MTLCommandBuffer", work);
        check("MTLBuffer", [dev newBufferWithLength:64 options:0]);
        check("MTLTexture", texture);
        check("MTLHeap", [dev newHeapWithDescriptor:hd]);
        check("MTLSamplerState", [dev newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]]);
        check("MTLDepthStencilState", [dev newDepthStencilStateWithDescriptor:[MTLDepthStencilDescriptor new]]);
        check("MTLFence", [dev newFence]);
        check("MTLEvent", [dev newEvent]);
        check("MTLSharedEvent", [dev newSharedEvent]);
        check("MTLArgumentEncoder", [k newArgumentEncoderWithBufferIndex:0]);
        check("MTLComputePipelineState", [dev newComputePipelineStateWithFunction:k error:&e]);
        check("MTLRenderPipelineState", [dev newRenderPipelineStateWithDescriptor:pd error:&e]);
        id<MTLBlitCommandEncoder> blit = [work blitCommandEncoder];
        check("MTLBlitCommandEncoder", blit);
        [blit endEncoding];
        id<MTLComputeCommandEncoder> compute = [work computeCommandEncoder];
        check("MTLComputeCommandEncoder", compute);
        [compute endEncoding];
        id<MTLRenderCommandEncoder> render = [work renderCommandEncoderWithDescriptor:rp];
        check("MTLRenderCommandEncoder", render);
        [render endEncoding];
        if ([dev respondsToSelector:@selector(newResidencySetWithDescriptor:error:)])
            check("MTLResidencySet", [dev newResidencySetWithDescriptor:[MTLResidencySetDescriptor new] error:&e]);
        printf("%u methods asked for, %u missing\n", asked, missing);
    }
    return 0;
}
