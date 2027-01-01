/* On the device: small triangles whose fragments take their texture out of a buffer, as text in a browser does. Their edges have helper
 * invocations, which a loop over the textures in use must not wait for. */
#import <Metal/Metal.h>
#include <stdio.h>
static int bad;
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *er = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\n"
            "struct S { texture2d<float> t; sampler s; texture2d<float> more[4]; };\n"
            "struct V { float4 at [[position]]; float2 uv; float4 colour; float which; };\n"
            "vertex V vs(uint i [[vertex_id]], constant float &size [[buffer(0)]]) {\n"
            "  const uint n = i / 3, k = i % 3; const float2 cell = float2(n % 64, n / 64) * 20 + 3.3;\n"
            "  const float2 p = cell + float2(k == 1 ? size : 0, k == 2 ? size * 0.7 : 0); V v;\n"
            "  v.at = float4(p.x / 640 - 1, 1 - p.y / 128, 0, 1); v.uv = float2(k == 1, k == 2); v.colour = float4(1); v.which = n % 4; return v; }\n"
            "fragment float4 one(V v [[stage_in]], constant S &s [[buffer(2)]]) { return (is_null_texture(s.t) ? float4(0) : s.t.sample(s.s, v.uv)).xxxx * v.colour; }\n"
            "fragment float4 many(V v [[stage_in]], constant S &s [[buffer(2)]]) { return s.more[uint(v.which + 0.5)].sample(s.s, v.uv); }\n" options:nil error:&er];
        if (!l) return printf("no library: %s\n", er.description.UTF8String), 1;
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> t[5];
        for (int i = 0; i < 5; ++i) {
            uint32_t px[256];
            for (int k = 0; k < 256; ++k) px[k] = i ? 0xff000000u | (uint32_t)(i * 50) : 0xffffffffu;
            t[i] = [d newTextureWithDescriptor:td];
            [t[i] replaceRegion:MTLRegionMake2D(0, 0, 16, 16) mipmapLevel:0 withBytes:px bytesPerRow:64];
        }
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.supportArgumentBuffers = YES;
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
        id<MTLSamplerState> s = [d newSamplerStateWithDescriptor:sd];
        id<MTLBuffer> b = [d newBufferWithLength:256 options:0];
        struct { MTLResourceID t, s, more[4]; } set = {t[0].gpuResourceID, s.gpuResourceID, {t[1].gpuResourceID, t[2].gpuResourceID, t[3].gpuResourceID, t[4].gpuResourceID}};
        memcpy(b.contents, &set, sizeof(set));
        td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1280 height:256 mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> out = [d newTextureWithDescriptor:td];
        id<MTLCommandQueue> q = [d newCommandQueue];
        static uint32_t got[1280 * 256];
        for (int kind = 0; kind < 2; ++kind) {
            MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
            pd.vertexFunction = [l newFunctionWithName:@"vs"];
            pd.fragmentFunction = [l newFunctionWithName:kind ? @"many" : @"one"];
            pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
            id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:&er];
            if (!p) return printf("no pipeline: %s\n", er.description.UTF8String), 1;
            for (float size = 18; size > 0.5f; size /= 2) {
                MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor new];
                r.colorAttachments[0].texture = out;
                r.colorAttachments[0].loadAction = MTLLoadActionClear;
                r.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLCommandBuffer> c = [q commandBuffer];
                id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:r];
                [e setRenderPipelineState:p];
                [e setVertexBytes:&size length:4 atIndex:0];
                [e setFragmentBuffer:b offset:0 atIndex:2];
                for (int i = 0; i < 5; ++i) [e useResource:t[i] usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
                [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3 * 64 * 12];
                [e endEncoding];
                const CFAbsoluteTime t0 = CFAbsoluteTimeGetCurrent();
                [c commit];
                [c waitUntilCompleted];
                [out getBytes:got bytesPerRow:5120 fromRegion:MTLRegionMake2D(0, 0, 1280, 256) mipmapLevel:0];
                unsigned drawn = 0, wrong = 0;
                for (unsigned i = 0; i < 1280 * 256; ++i) {
                    if (!got[i] || got[i] == 0xff000000u) continue;
                    ++drawn;
                    const unsigned n = (unsigned)((i % 1280 - 3.0f) / 20);
                    wrong += got[i] != (kind ? 0xff000000u | (n % 4 + 1) * 50 : 0xffffffffu);
                }
                const int ok = !c.error && !wrong && (drawn || size < 3);
                bad += !ok;
                printf("%s %s, %g pixels: %u drawn, %u wrong, %.1f ms%s%s\n", ok ? "ok    " : "FAILED", kind ? "a texture per triangle" : "one texture", size, drawn, wrong,
                       (CFAbsoluteTimeGetCurrent() - t0) * 1e3, c.error ? ", " : "", c.error ? c.error.localizedDescription.UTF8String : "");
                if (c.error) return printf("%d failed\n", bad), 1;
            }
        }
        printf("%d failed\n", bad);
        return bad != 0;
    }
}
