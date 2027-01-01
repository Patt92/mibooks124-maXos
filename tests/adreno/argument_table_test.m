// argument_table_test: argument buffers as tier 2 allows them: addresses and resource IDs written straight into memory, arrays, empty entries
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>
static NSString *msl = @"#include <metal_stdlib>\nusing namespace metal;\n"
                        "struct Set{ device uint *out; constant uint *in; texture2d<float> tex; sampler smp; texture2d<float,access::write> img; "
                        "texture2d<float> arr[4]; device uint *none; texture2d<float> empty; array<texture2d<float>,3> more; };\n"
                        "kernel void all(constant Set &s [[buffer(0)]], constant uint &k [[buffer(1)]], uint2 g [[thread_position_in_grid]]){\n"
                        " uint i=g.y*4+g.x; float4 t=s.tex.sample(s.smp,(float2(g)+0.5)/4,level(0)); float4 a=s.arr[(i+k)&3].read(uint2(0)); float4 "
                        "e=s.empty.read(g); float4 m=s.more[i%3].read(uint2(1,1));\n"
                        " s.out[i]=s.in[i]+uint(round(t.r*255))*1000u+uint(round(a.r*255))*1000000u+(e.r==0&&e.g==0&&e.b==0?0u:7u)+(s.none==nullptr?0u:5u)+(is_"
                        "null_texture(s.empty)?0u:3u)+(is_null_texture(s.tex)?11u:0u);\n"
                        " s.out[16+i]=uint(round(m.g*255)); s.img.write(float4(float(i)/255,t.r,0,1),g);}\n"
                        "struct V{float4 p [[position]];float2 uv;};\n"
                        "vertex V vs(uint i [[vertex_id]]){V v;float2 q=float2((i<<1)&2,i&2);v.p=float4(q*2-1,0,1);v.uv=float2(q.x,1-q.y);return v;}\n"
                        "fragment float4 fs(V v [[stage_in]], constant Set *sets [[buffer(3)]]){ constant Set &s=sets[1]; return "
                        "s.tex.sample(s.smp,v.uv)+float4(0,float(s.in[3])/255,0,0);}\n"
                        "kernel void atom(constant Set &s [[buffer(0)]], uint g [[thread_position_in_grid]]){ atomic_fetch_add_explicit((device "
                        "atomic_uint*)s.out+40,g,memory_order_relaxed); }\n";
struct Set {
    uint64_t out, in;
    MTLResourceID tex, smp, img, arr[4];
    uint64_t none;
    MTLResourceID empty, more[3];
};
#define T(c, ...)                                                                                                                                              \
    do {                                                                                                                                                       \
        int ok_ = (c);                                                                                                                                         \
        bad += !ok_;                                                                                                                                           \
        printf("%s ", ok_ ? "ok    " : "WRONG");                                                                                                               \
        printf(__VA_ARGS__);                                                                                                                                   \
        puts("");                                                                                                                                              \
    } while (0)
int main(void) {
    @autoreleasepool {
        int bad = 0;
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        printf("%s, Tier %lu, sizeof Set %zu\n", d.name.UTF8String, (unsigned long)d.argumentBuffersSupport + 1, sizeof(struct Set));
        NSError *er = nil;
        MTLCompileOptions *o = [MTLCompileOptions new];
        o.languageVersion = MTLLanguageVersion3_0;
        id<MTLLibrary> l = [d newLibraryWithSource:msl options:o error:&er];
        if (!l) {
            printf("lib %s\n", er.description.UTF8String);
            return 1;
        }
        id<MTLComputePipelineState> p = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"all"] error:&er];
        if (!p) {
            printf("pipe %s\n", er.description.UTF8String);
            return 1;
        }
        id<MTLComputePipelineState> pa = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"atom"] error:&er];
        if (!pa)
            printf("atom %s\n", er.description.UTF8String);
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
        td.usage = 3;
        td.storageMode = MTLStorageModeShared;
        id<MTLTexture> t[8];
        for (int i = 0; i < 8; i++) {
            t[i] = [d newTextureWithDescriptor:td];
            uint8_t px[64];
            for (int j = 0; j < 16; j++) {
                px[j * 4] = i ? i * 10 : j * 3;
                px[j * 4 + 1] = 100 + i;
                px[j * 4 + 2] = 0;
                px[j * 4 + 3] = 255;
            }
            [t[i] replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:px bytesPerRow:16];
        }
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.supportArgumentBuffers = YES;
        id<MTLSamplerState> sm = [d newSamplerStateWithDescriptor:sd];
        id<MTLBuffer> out = [d newBufferWithLength:256 options:0], in = [d newBufferWithLength:256 options:0], ab = [d newBufferWithLength:1024 options:0];
        for (int i = 0; i < 64; i++)
            ((uint32_t *)in.contents)[i] = i;
        struct Set s = {out.gpuAddress,
                        in.gpuAddress,
                        t[0].gpuResourceID,
                        sm.gpuResourceID,
                        t[7].gpuResourceID,
                        {t[1].gpuResourceID, t[2].gpuResourceID, t[3].gpuResourceID, t[4].gpuResourceID},
                        0,
                        {0},
                        {t[4].gpuResourceID, t[5].gpuResourceID, t[6].gpuResourceID}};
        memcpy(ab.contents, &s, sizeof s);
        memcpy((char *)ab.contents + sizeof s, &s, sizeof s);
        id<MTLCommandQueue> q = [d newCommandQueue];
        uint32_t *w = out.contents;
        for (uint32_t k = 0; k < 3; k++) {
            if (k == 2) {
                struct Set *z = ab.contents;
                z->arr[0] = t[6].gpuResourceID;
            } /* changed between two submissions */
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
            [e setComputePipelineState:p];
            [e setBuffer:ab offset:0 atIndex:0];
            [e setBytes:&k length:4 atIndex:1];
            id<MTLResource> rs[] = {out, in, t[0], t[1], t[2], t[3], t[4], t[5], t[6]};
            [e useResources:rs count:9 usage:MTLResourceUsageRead | MTLResourceUsageWrite];
            [e useResource:t[7] usage:MTLResourceUsageWrite];
            [e dispatchThreads:MTLSizeMake(4, 4, 1) threadsPerThreadgroup:MTLSizeMake(4, 4, 1)];
            [e endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            int w1 = 0, w2 = 0, w3 = 0, first = -1;
            uint8_t im[64];
            [t[7] getBytes:im bytesPerRow:16 fromRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0];
            for (int i = 0; i < 16; i++) {
                int a = (i + k) & 3;
                int v = (k == 2 && a == 0) ? 60 : (a + 1) * 10;
                uint32_t x = i + i * 3 * 1000u + v * 1000000u;
                if (w[i] != x) {
                    w1++;
                    if (first < 0) {
                        first = i;
                        printf("  [%d] %u instead of %u\n", i, w[i], x);
                    }
                }
                w2 += w[16 + i] != 104 + i % 3;
                w3 += im[i * 4] != i || im[i * 4 + 1] != i * 3;
            }
            T(!w1, "run %u: buffer, texture, sampler, array, empty entries (%d wrong, error %s)", k, w1, cb.error ? cb.error.description.UTF8String : "none");
            T(!w2, "run %u: array<texture> (%d wrong)", k, w2);
            T(!w3, "run %u: writing to a texture (%d wrong)", k, w3);
        }
        if (pa) {
            w[40] = 0;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
            [e setComputePipelineState:pa];
            [e setBuffer:ab offset:0 atIndex:0];
            [e useResource:out usage:3];
            [e dispatchThreads:MTLSizeMake(1000, 1, 1) threadsPerThreadgroup:MTLSizeMake(50, 1, 1)];
            [e endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            T(w[40] == 499500, "atomic through a pointer: %u", w[40]);
        }
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [l newFunctionWithName:@"vs"];
        rd.fragmentFunction = [l newFunctionWithName:@"fs"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLRenderPipelineState> rp = [d newRenderPipelineStateWithDescriptor:rd error:&er];
        if (!rp) {
            printf("render %s\n", er.description.UTF8String);
            bad++;
        } else {
            td.usage = MTLTextureUsageRenderTarget | 1;
            id<MTLTexture> rt = [d newTextureWithDescriptor:td];
            MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor new];
            pd.colorAttachments[0].texture = rt;
            pd.colorAttachments[0].loadAction = MTLLoadActionClear;
            pd.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:pd];
            [e setRenderPipelineState:rp];
            [e setFragmentBuffer:ab offset:0 atIndex:3];
            [e useResource:t[0] usage:1 stages:MTLRenderStageFragment];
            [e useResource:in usage:1 stages:MTLRenderStageFragment];
            [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [e endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            uint8_t im[64];
            [rt getBytes:im bytesPerRow:16 fromRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0];
            int b = 0;
            for (int i = 0; i < 16; i++)
                b += im[i * 4] != i * 3 || im[i * 4 + 1] != 103;
            T(!b, "drawing with sets[1] (%d wrong, pixel 5: %d %d)", b, im[20], im[21]);
        }
        printf("%d failed\n", bad);
        return bad;
    }
}
