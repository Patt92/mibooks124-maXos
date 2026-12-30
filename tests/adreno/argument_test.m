/* argument_test: addresses, textures and samplers that a program writes into a buffer itself (gpuAddress, gpuResourceID), and shaders that follow them.
 * Runs on the device; with MFCPU_LOG=- the driver says on stderr where each function ran.
 *   clang --target=arm64-apple-macos15.0 -isysroot SDK -fobjc-arc ... -framework Metal -framework Foundation */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <simd/simd.h>

static int fails;
#define CHECK(c, ...) do { const bool good = (c); printf(good ? "ok   " : "FAIL "); printf(__VA_ARGS__); puts(""); fails += !good; } while (0)

static NSString *const kSource = @"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct Inner { float4 v; constant Inner *next; };\n"
"struct Args { float4x4 m; float f; constant Inner *in; texture2d<float> t; sampler s; device float4 *out; device atomic_uint *n; constant Inner *none;\n"
"              constant float4 *one, *two; };\n"
"kernel void follow(constant Args &a [[buffer(0)]], uint i [[thread_position_in_grid]]) {\n"
"    a.out[4 * i] = a.in->v + a.in->next->v + a.f + a.m[1];\n"
"    a.out[4 * i + 1] = a.t.sample(a.s, float2((i + 0.5) / 4, 0.5), level(0));\n"
"    constant float4 *p = i & 1 ? a.one : a.two;\n"
"    for (uint k = 0; k < i; ++k) p = p == a.one ? a.two : a.one;\n"
"    a.out[4 * i + 2] = *p;\n"
"    a.out[4 * i + 3] = a.none ? a.none->v : float4(-1, a.t.get_width(), a.t.get_height(), is_null_texture(a.t));\n"
"    atomic_fetch_add_explicit(a.n, i + 1, memory_order_relaxed);\n"
"}\n"
"struct Part { float4 v; texture2d<float> t; };\n"
"struct Layout { float4x4 m [[id(3)]]; float f; array<texture2d<float>, 4> ts; sampler s; device float4 *bufs[3]; Part in; float weights[5];\n"
"                constant Inner *last [[id(40)]]; Part many[2]; };\n"
"kernel void placed(constant Layout &a [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
"    a.bufs[1][i] = a.ts[i].sample(a.s, float2(0.5), level(0));\n"
"    a.bufs[1][4 + i] = float4(a.m[1].x, a.f, a.weights[i], a.in.v.y);\n"
"    a.bufs[2][i] = a.many[i & 1].t.read(uint2(1)) + a.many[1].v + a.last->v;\n"
"}\n"
"struct V { float4 at [[position]]; };\n"
"vertex V cover(uint i [[vertex_id]]) { return {float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1)}; }\n"
"fragment float4 shade(V v [[stage_in]], constant Args &a [[buffer(0)]]) { return a.t.read(uint2(v.at.xy) / 8) * a.f + a.in->v; }\n";

struct inner { simd_float4 v; uint64_t next; };
struct args { simd_float4x4 m; float f; uint64_t in, t, s, out, n, none, one, two; };

static bool near(const float *p, float a, float b, float c, float d) {
    return fabsf(p[0] - a) < 0.01f && fabsf(p[1] - b) < 0.01f && fabsf(p[2] - c) < 0.01f && fabsf(p[3] - d) < 0.01f;
}

/* The encoder puts every field where the shader looks for it. red, green: textures of one colour. */
static void encoders(id<MTLDevice> dev, id<MTLLibrary> lib, id<MTLCommandQueue> queue, id<MTLTexture> red, id<MTLTexture> green, id<MTLSamplerState> sampler) {
    id<MTLFunction> f = [lib newFunctionWithName:@"placed"];
    id<MTLArgumentEncoder> e = [f newArgumentEncoderWithBufferIndex:1];
    CHECK(e && e.encodedLength == 272 && e.alignment == 16, "encoder of a function: %lu bytes, aligned to %lu", (unsigned long)e.encodedLength, (unsigned long)e.alignment);
    CHECK(![f newArgumentEncoderWithBufferIndex:5], "none for a buffer the function does not have");
    NSError *error = nil;
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:f error:&error];
    if (!e || !pso) { CHECK(0, "%s", error.description.UTF8String); return; }
    id<MTLBuffer> arguments = [dev newBufferWithLength:2 * e.encodedLength options:0], out = [dev newBufferWithLength:1024 options:0],
                  inner = [dev newBufferWithLength:64 options:0];
    id<MTLArgumentEncoder> deep = [e newArgumentEncoderForBufferAtIndex:40];
    CHECK(deep && deep.encodedLength == 32, "encoder of a buffer in the buffer: %lu bytes", (unsigned long)deep.encodedLength);
    [deep setArgumentBuffer:inner offset:0];
    *(simd_float4 *)[deep constantDataAtIndex:0] = (simd_float4){1000, 2000, 3000, 4000};
    [e setArgumentBuffer:arguments startOffset:0 arrayElement:1];
    ((simd_float4x4 *)[e constantDataAtIndex:3])->columns[1].x = 7;
    *(float *)[e constantDataAtIndex:4] = 8;
    id<MTLTexture> four[] = {red, green, green, red};
    [e setTextures:four withRange:NSMakeRange(5, 4)];
    [e setSamplerState:sampler atIndex:9];
    [e setBuffer:out offset:0 atIndex:11];
    [e setBuffer:out offset:512 atIndex:12];
    *(simd_float4 *)[e constantDataAtIndex:13] = (simd_float4){0, 9, 0, 0};
    for (int i = 0; i < 5; ++i) *(float *)[e constantDataAtIndex:15 + i] = 10 + i;
    [e setBuffer:inner offset:0 atIndex:40];
    [e setTexture:red atIndex:42];
    *(simd_float4 *)[e constantDataAtIndex:43] = (simd_float4){10, 20, 30, 40};
    [e setTexture:green atIndex:44];
    id<MTLCommandBuffer> work = [queue commandBuffer];
    id<MTLComputeCommandEncoder> c = [work computeCommandEncoder];
    [c setComputePipelineState:pso];
    [c setBuffer:arguments offset:e.encodedLength atIndex:1];
    [c dispatchThreads:MTLSizeMake(4, 1, 1) threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
    [c endEncoding];
    [work commit];
    [work waitUntilCompleted];
    const float *r = out.contents;
    bool textures = true, constants = true, nested = true;
    for (int i = 0; i < 4; ++i) {
        const bool g = i == 1 || i == 2;
        textures &= near(r + 4 * i, !g, g, 0, 1);
        constants &= near(r + 16 + 4 * i, 7, 8, 10 + i, 9);
        nested &= near(r + 128 + 4 * i, 1010 + !(i & 1), 2020 + (i & 1), 3030, 4041);
    }
    CHECK(work.status == MTLCommandBufferStatusCompleted && textures, "array of textures: %g %g, %g %g", r[0], r[1], r[4], r[5]);
    CHECK(constants, "constants: %g %g %g %g", r[16], r[17], r[18], r[19]);
    CHECK(nested, "structs in the struct: %g %g %g %g", r[128], r[129], r[130], r[131]);
    MTLArgumentDescriptor *one = [MTLArgumentDescriptor argumentDescriptor], *two = [MTLArgumentDescriptor argumentDescriptor], *three = [MTLArgumentDescriptor argumentDescriptor];
    one.index = 0, one.dataType = MTLDataTypeFloat;
    two.index = 1, two.dataType = MTLDataTypeFloat3;
    three.index = 2, three.dataType = MTLDataTypeTexture, three.arrayLength = 2, three.textureType = MTLTextureType2D;
    id<MTLArgumentEncoder> packed = [dev newArgumentEncoderWithArguments:@[three, one, two]];
    CHECK(packed.encodedLength == 48, "encoder of descriptors: %lu bytes", (unsigned long)packed.encodedLength);
    [packed setArgumentBuffer:arguments offset:0];
    CHECK((char *)[packed constantDataAtIndex:1] - (char *)arguments.contents == 16, "a float3 after a float");
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        NSError *error = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:kSource options:nil error:&error];
        if (!lib) return printf("FAIL %s\n", error.description.UTF8String), 1;
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        id<MTLBuffer> table = [dev newBufferWithLength:sizeof(struct args) options:0], in = [dev newBufferWithLength:4096 options:0],
                      out = [dev newBufferWithLength:4096 options:0], count = [dev newBufferWithLength:256 options:0];
        MTLHeapDescriptor *hd = [MTLHeapDescriptor new];
        hd.size = 1 << 16, hd.storageMode = MTLStorageModeShared;
        id<MTLHeap> heap = [dev newHeapWithDescriptor:hd];
        id<MTLBuffer> first = [heap newBufferWithLength:256 options:0], second = [heap newBufferWithLength:256 options:0];
        CHECK(first && second && second.gpuAddress != first.gpuAddress, "buffers of a heap have addresses of their own");
        *(simd_float4 *)first.contents = 5, *(simd_float4 *)second.contents = 6;
        struct inner *link = in.contents;
        link[0] = (struct inner){{1, 2, 3, 4}, in.gpuAddress + sizeof(*link)}, link[1] = (struct inner){{10, 20, 30, 40}, 0};
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> red = [dev newTextureWithDescriptor:d], green = [dev newTextureWithDescriptor:d];
        uint32_t texels[16];
        for (int i = 0; i < 16; ++i) texels[i] = 0xff0000ffu;
        [red replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:texels bytesPerRow:16];
        for (int i = 0; i < 16; ++i) texels[i] = 0xff00ff00u;
        [green replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:texels bytesPerRow:16];
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.supportArgumentBuffers = YES;
        id<MTLSamplerState> sampler = [dev newSamplerStateWithDescriptor:sd];
        struct args *a = table.contents;
        *a = (struct args){.f = 0.5f, .in = in.gpuAddress, .t = red.gpuResourceID._impl, .s = sampler.gpuResourceID._impl, .out = out.gpuAddress, .n = count.gpuAddress,
                           .one = first.gpuAddress, .two = second.gpuAddress};
        a->m.columns[1] = (simd_float4){100, 200, 300, 400};
        id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"follow"] error:&error];
        if (!pso) return printf("FAIL %s\n", error.description.UTF8String), 1;
        const float *r = out.contents;
        for (int round = 0; round < 3; ++round) {
            memset(out.contents, 0, 4096);
            memset(count.contents, 0, 256);
            if (round == 1) a->t = green.gpuResourceID._impl, a->none = in.gpuAddress;
            if (round == 2) { /* the same number, other texels */
                for (int i = 0; i < 16; ++i) texels[i] = 0xffff0000u;
                [green replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:texels bytesPerRow:16];
                a->none = 0;
            }
            id<MTLCommandBuffer> work = [queue commandBuffer];
            id<MTLComputeCommandEncoder> e = [work computeCommandEncoder];
            [e setComputePipelineState:pso];
            [e setBuffer:table offset:0 atIndex:0];
            NSArray *used = @[in, out, count, red, green];
            for (id<MTLResource> x in used) [e useResource:x usage:MTLResourceUsageRead | MTLResourceUsageWrite];
            [e useHeap:heap];
            [e dispatchThreads:MTLSizeMake(4, 1, 1) threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
            [e endEncoding];
            [work commit];
            [work waitUntilCompleted];
            CHECK(work.status == MTLCommandBufferStatusCompleted, "round %d ran", round);
            bool links = true, texture = true, chosen = true, none = true;
            for (int i = 0; i < 4; ++i) {
                links &= near(r + 16 * i, 111.5f, 222.5f, 333.5f, 444.5f);
                texture &= near(r + 16 * i + 4, round == 0, round == 1, round == 2, 1);
                const float want = (i & 1) == (i & 1) && ((i & 1 ? 0 : 1) + i) % 2 ? 6 : 5;
                chosen &= near(r + 16 * i + 8, want, want, want, want);
                none &= round == 1 ? near(r + 16 * i + 12, 1, 2, 3, 4) : near(r + 16 * i + 12, -1, 4, 4, 0);
            }
            CHECK(links, "pointer to a pointer: %g %g %g %g", r[0], r[1], r[2], r[3]);
            CHECK(texture, "texture and sampler: %g %g %g %g", r[4], r[5], r[6], r[7]);
            CHECK(chosen, "chosen at run time: %g %g %g %g", r[8], r[24], r[40], r[56]);
            CHECK(none, "null pointer, size: %g %g %g %g", r[12], r[13], r[14], r[15]);
            CHECK(*(uint32_t *)count.contents == 10, "atomic: %u", *(uint32_t *)count.contents);
        }
        for (int i = 0; i < 16; ++i) texels[i] = 0xff00ff00u;
        [green replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:texels bytesPerRow:16];
        encoders(dev, lib, queue, red, green, sampler);
        d.width = d.height = 32, d.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> target = [dev newTextureWithDescriptor:d];
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [lib newFunctionWithName:@"cover"], pd.fragmentFunction = [lib newFunctionWithName:@"shade"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLRenderPipelineState> draw = [dev newRenderPipelineStateWithDescriptor:pd error:&error];
        if (!draw) return printf("FAIL %s\n", error.description.UTF8String), 1;
        link[0].v = (simd_float4){0.25f, 0, 0, 0.5f};
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = target, rp.colorAttachments[0].loadAction = MTLLoadActionClear, rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> work = [queue commandBuffer];
        id<MTLRenderCommandEncoder> e = [work renderCommandEncoderWithDescriptor:rp];
        [e setRenderPipelineState:draw];
        [e setFragmentBuffer:table offset:0 atIndex:0];
        [e useResource:in usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
        [e useResource:green usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
        [work commit];
        [work waitUntilCompleted];
        uint32_t shown[32 * 32], wrong = 0;
        [target getBytes:shown bytesPerRow:128 fromRegion:MTLRegionMake2D(0, 0, 32, 32) mipmapLevel:0];
        for (int i = 0; i < 32 * 32; ++i) { const uint8_t *c = (uint8_t *)&shown[i]; wrong += abs(c[0] - 64) > 1 || abs(c[1] - 128) > 1 || c[2] || c[3] < 254; }
        CHECK(!wrong, "drawn with a texture out of a buffer: %u wrong, %08x", wrong, shown[0]);
        puts(fails ? "FAILED" : "PASSED");
    }
    return fails != 0;
}
