// texture_buffer_test.m - a fragment shader copies a picture into a texture_buffer it finds in an argument buffer, as Zink and MoltenVK do to hand a
// picture to another process; kernels read it back and write one. Runs on the device:
//   clang -fobjc-arc -framework Metal -framework Foundation -o texture_buffer_test texture_buffer_test.m && ./texture_buffer_test
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>

enum { W = 320, H = 200, PITCH = 384, FIRST = 128 }; /* in texels: rows of the copy, and where it starts in the texture_buffer */

static NSString *const kSource = @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct In { texture2d<float> from [[id(0)]]; };\n"
    "struct Out { constant uint *first [[id(0)]]; texture_buffer<float, access::write> to [[id(1)]]; };\n"
    "struct Back { texture_buffer<float, access::read> from [[id(0)]]; device uint *to [[id(1)]]; };\n"
    "struct Fill { texture_buffer<uint, access::write> to [[id(0)]]; };\n"
    "vertex float4 corner(uint i [[vertex_id]]) { return float4(i & 1 ? 3 : -1, i & 2 ? 3 : -1, 0, 1); }\n"
    "fragment void copy(float4 at [[position]], constant In &in [[buffer(2)]], constant Out &out [[buffer(4)]], constant uint &pitch [[buffer(9)]]) {\n"
    "    const uint2 p = uint2(at.xy);\n"
    "    const uint n = p.y * pitch + p.x;\n"
    "    if (!is_null_texture(out.to) && n < out.to.get_width() - *out.first) out.to.write(in.from.read(p), n + *out.first);\n"
    "}\n"
    "kernel void back(constant Back &b [[buffer(0)]], uint i [[thread_position_in_grid]]) {\n"
    "    b.to[i] = pack_float_to_unorm4x8(b.from.read(i));\n"
    "    if (!i) b.to[b.from.get_width()] = b.from.get_width();\n"
    "}\n"
    "kernel void fill(constant Fill &f [[buffer(0)]], uint i [[thread_position_in_grid]]) { f.to.write(uint4(i * 7u), i); }\n";

static unsigned failures;
static void check(bool good, const char *what) {
    printf("%s %s\n", good ? "ok  " : "FAIL", what);
    failures += !good;
}
static uint32_t pixel(uint32_t x, uint32_t y) { return (x & 255u) | (y & 255u) << 8 | ((x * 3u + y) & 255u) << 16 | 0xff000000u; }
static id<MTLTexture> texels(id<MTLBuffer> b, MTLPixelFormat format, NSUInteger count, NSUInteger offset, MTLTextureUsage usage) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:format width:count resourceOptions:0 usage:usage];
    return [b newTextureWithDescriptor:d offset:offset bytesPerRow:(count * 4 + 63) & ~63ul];
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:kSource options:nil error:&e];
        if (!l) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [l newFunctionWithName:@"corner"];
        pd.fragmentFunction = [l newFunctionWithName:@"copy"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        pd.colorAttachments[0].writeMask = MTLColorWriteMaskNone;
        id<MTLRenderPipelineState> copy = [d newRenderPipelineStateWithDescriptor:pd error:&e];
        if (!copy) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatInvalid;
        pd.colorAttachments[0].writeMask = MTLColorWriteMaskAll;
        id<MTLRenderPipelineState> bare = [d newRenderPipelineStateWithDescriptor:pd error:&e];
        if (!bare) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        id<MTLComputePipelineState> back = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"back"] error:&e];
        id<MTLComputePipelineState> fill = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"fill"] error:&e];
        if (!back || !fill) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;

        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:W height:H mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        id<MTLTexture> from = [d newTextureWithDescriptor:td], target = [d newTextureWithDescriptor:td];
        static uint32_t picture[W * H];
        for (uint32_t i = 0; i < W * H; ++i) picture[i] = pixel(i % W, i / W);
        [from replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:picture bytesPerRow:W * 4];

        const NSUInteger count = FIRST + PITCH * H;
        id<MTLBuffer> in = [d newBufferWithLength:64 options:0], out = [d newBufferWithLength:64 options:0], first = [d newBufferWithLength:4 options:0];
        *(MTLResourceID *)in.contents = from.gpuResourceID;
        *(uint32_t *)first.contents = FIRST;
        for (int without = 0; without < 2; ++without) {
            id<MTLBuffer> memory = [d newBufferWithLength:count * 4 + 4096 options:0];
            memset(memory.contents, 0x55, memory.length);
            id<MTLTexture> to = texels(memory, MTLPixelFormatRGBA8Unorm, count, 256, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
            check(to.textureType == MTLTextureTypeTextureBuffer && to.width == count, "a texture_buffer on a buffer");
            ((uint64_t *)out.contents)[0] = first.gpuAddress;
            ((MTLResourceID *)out.contents)[1] = to.gpuResourceID;
            MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor new];
            if (without) {
                r.renderTargetWidth = W, r.renderTargetHeight = H, r.defaultRasterSampleCount = 1;
            } else {
                r.colorAttachments[0].texture = target;
                r.colorAttachments[0].loadAction = MTLLoadActionDontCare;
                r.colorAttachments[0].storeAction = MTLStoreActionStore;
            }
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:r];
            const uint32_t pitch = PITCH;
            [enc setRenderPipelineState:without ? bare : copy];
            [enc setFragmentBuffer:in offset:0 atIndex:2];
            [enc setFragmentBuffer:out offset:0 atIndex:4];
            [enc setFragmentBytes:&pitch length:4 atIndex:9];
            [enc useResource:from usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
            [enc useResource:first usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
            [enc useResource:to usage:MTLResourceUsageWrite stages:MTLRenderStageFragment];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            check(cb.status == MTLCommandBufferStatusCompleted, without ? "a pass without targets" : "a pass whose target stays as it is");
            const uint32_t *got = (const uint32_t *)((const uint8_t *)memory.contents + 256) + FIRST;
            unsigned wrong = 0, spilled = 0;
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < PITCH; ++x)
                    if (x < W) wrong += got[y * PITCH + x] != pixel(x, y);
                    else spilled += got[y * PITCH + x] != 0x55555555u;
            for (int i = -FIRST - 64; i < 0; ++i) spilled += got[i] != 0x55555555u;
            if (wrong || spilled) printf("     %u texels wrong, %u written beside; first %08x\n", wrong, spilled, got[0]);
            check(!wrong, "every pixel is in the texture_buffer");
            check(!spilled, "nothing else was written");

            id<MTLBuffer> args = [d newBufferWithLength:64 options:0], result = [d newBufferWithLength:(count + 1) * 4 options:0];
            ((MTLResourceID *)args.contents)[0] = to.gpuResourceID;
            ((uint64_t *)args.contents)[1] = result.gpuAddress;
            cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
            [c setComputePipelineState:back];
            [c setBuffer:args offset:0 atIndex:0];
            [c useResource:to usage:MTLResourceUsageRead];
            [c useResource:result usage:MTLResourceUsageWrite];
            [c dispatchThreads:MTLSizeMake(count, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            [c endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            check(!memcmp(result.contents, got - FIRST, count * 4), "a kernel reads the same");
            check(((const uint32_t *)result.contents)[count] == count, "its width");
        }
        id<MTLBuffer> memory = [d newBufferWithLength:65536 options:0], args = [d newBufferWithLength:64 options:0];
        id<MTLTexture> to = texels(memory, MTLPixelFormatR32Uint, 10000, 0, MTLTextureUsageShaderWrite);
        *(MTLResourceID *)args.contents = to.gpuResourceID;
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
        [c setComputePipelineState:fill];
        [c setBuffer:args offset:0 atIndex:0];
        [c useResource:to usage:MTLResourceUsageWrite];
        [c dispatchThreads:MTLSizeMake(10000, 1, 1) threadsPerThreadgroup:MTLSizeMake(50, 1, 1)];
        [c endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        unsigned wrong = 0;
        for (uint32_t i = 0; i < 16384; ++i) wrong += ((const uint32_t *)memory.contents)[i] != (i < 10000 ? i * 7u : 0u);
        check(!wrong, "a kernel writes one");
    }
    printf("%u failed\n", failures);
    return failures != 0;
}
