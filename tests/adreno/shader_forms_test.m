/* shader_forms_test: forms of shader code that once kept a function off the GPU, with their results. Runs on the device; with MFCPU_LOG=- the driver says on
 * stderr where each function ran. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

static int fails;
#define CHECK(c, ...) do { printf((c) ? "ok   " : "FAIL "); printf(__VA_ARGS__); puts(""); fails += !(c); } while (0)

static NSString *const kSource = @"#include <metal_stdlib>\n"
"using namespace metal;\n"
"kernel void encode(texture2d<half, access::write> out [[texture(0)]], uint2 at [[thread_position_in_grid]]) {\n"
"    out.write(half4(0.5h, 0.25h, 0.002h, 0.5h), at);\n"
"}\n"
"kernel void line_write(texture1d<float, access::write> out [[texture(0)]], uint at [[thread_position_in_grid]]) { out.write(float4(at * 10.0), at); }\n"
"kernel void line_read(texture1d<float> in [[texture(0)]], device float *out [[buffer(0)]], uint at [[thread_position_in_grid]]) {\n"
"    constexpr sampler linear(filter::linear, address::clamp_to_edge);\n"
"    out[at] = in.read(at).x; out[4 + at] = in.sample(linear, (at + 1.0) / 4.0).x;\n"
"}\n"
"kernel void first_level(texture2d<float, access::write> out [[texture(0)]], uint2 at [[thread_position_in_grid]]) { out.write(float4(at.x, at.y, 7, 1), at); }\n"
"kernel void second_level(texture2d<float, access::write> out [[texture(0)]], uint2 at [[thread_position_in_grid]]) { out.write(float4(9), at, 1); }\n"
"kernel void pick(device const float *in [[buffer(0)]], device float *out [[buffer(1)]], uint at [[thread_position_in_grid]]) {\n"
"    half2 v = half2(in[at], in[at] + 100.0); out[at] = v[in[at] > 1.5];\n"
"}\n"
"struct V { float4 at [[position]]; float id [[flat]]; };\n"
"vertex V amplified(uint v [[vertex_id]], ushort id [[amplification_id]], ushort n [[amplification_count]]) {\n"
"    return {float4(v == 1 ? 3.0 : -1.0, v == 2 ? 3.0 : -1.0, 0.0, 1.0), float(id * 100 + n)};\n"
"}\n"
"fragment float4 shown(V in [[stage_in]]) { return float4(in.id); }\n";

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        NSError *error = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:kSource options:nil error:&error];
        if (!lib) return printf("FAIL %s\n", error.description.UTF8String), 1;
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        void (^run)(NSString *, NSArray *, NSArray *, MTLSize) = ^(NSString *name, NSArray *textures, NSArray *buffers, MTLSize grid) {
            NSError *why = nil;
            id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:name] error:&why];
            if (!pso) { CHECK(0, "%s: %s", name.UTF8String, why.description.UTF8String); return; }
            id<MTLCommandBuffer> work = [queue commandBuffer];
            id<MTLComputeCommandEncoder> e = [work computeCommandEncoder];
            [e setComputePipelineState:pso];
            for (NSUInteger i = 0; i < textures.count; ++i) [e setTexture:textures[i] atIndex:i];
            for (NSUInteger i = 0; i < buffers.count; ++i) [e setBuffer:buffers[i] offset:0 atIndex:i];
            [e dispatchThreads:grid threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
            [e endEncoding];
            [work commit];
            [work waitUntilCompleted];
            CHECK(work.status == MTLCommandBufferStatusCompleted, "%s ran", name.UTF8String);
        };
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB width:64 height:64 mipmapped:NO];
        d.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
        id<MTLTexture> srgb = [dev newTextureWithDescriptor:d];
        run(@"encode", @[srgb], @[], MTLSizeMake(64, 64, 1));
        uint8_t p[4];
        [srgb getBytes:p bytesPerRow:256 fromRegion:MTLRegionMake2D(63, 63, 1, 1) mipmapLevel:0];
        CHECK(abs(p[0] - 188) < 2 && abs(p[1] - 137) < 2 && abs(p[2] - 7) < 2 && abs(p[3] - 128) < 2, "sRGB written: %u %u %u %u", p[0], p[1], p[2], p[3]);

        d = [MTLTextureDescriptor new];
        d.textureType = MTLTextureType1D, d.pixelFormat = MTLPixelFormatR32Float, d.width = 4, d.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
        id<MTLTexture> line = [dev newTextureWithDescriptor:d];
        id<MTLBuffer> out = [dev newBufferWithLength:64 options:0];
        run(@"line_write", @[line], @[], MTLSizeMake(4, 1, 1));
        run(@"line_read", @[line], @[out], MTLSizeMake(4, 1, 1));
        const float *v = out.contents;
        CHECK(v[0] == 0 && v[1] == 10 && v[3] == 30, "1D written and read: %g %g %g", v[0], v[1], v[3]);
        CHECK(fabsf(v[4] - 5) < 0.1f && fabsf(v[6] - 25) < 0.1f && v[7] == 30, "1D sampled: %g %g %g", v[4], v[6], v[7]);

        /* a texture with mip levels: each write reaches its own level */
        d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float width:32 height:32 mipmapped:YES];
        d.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
        id<MTLTexture> levels = [dev newTextureWithDescriptor:d];
        float texel[2][4];
        for (int round = 0; round < 2; ++round) {
            run(@"second_level", @[levels], @[], MTLSizeMake(16, 16, 1));
            run(@"first_level", @[levels], @[], MTLSizeMake(32, 32, 1));
            [levels getBytes:texel[0] bytesPerRow:512 fromRegion:MTLRegionMake2D(20, 30, 1, 1) mipmapLevel:0];
            [levels getBytes:texel[1] bytesPerRow:256 fromRegion:MTLRegionMake2D(15, 15, 1, 1) mipmapLevel:1];
            CHECK(texel[0][0] == 20 && texel[0][1] == 30 && texel[0][2] == 7 && texel[1][0] == 9, "levels written: %g %g %g, %g", texel[0][0], texel[0][1],
                  texel[0][2], texel[1][0]);
        }

        const float in[4] = {0, 1, 2, 3};
        id<MTLBuffer> from = [dev newBufferWithBytes:in length:sizeof(in) options:0];
        run(@"pick", @[], @[from, out], MTLSizeMake(4, 1, 1));
        CHECK(v[0] == 0 && v[1] == 1 && v[2] == 102 && v[3] == 103, "element picked by a bool: %g %g %g %g", v[0], v[1], v[2], v[3]);

        MTLRenderPipelineDescriptor *r = [MTLRenderPipelineDescriptor new];
        r.vertexFunction = [lib newFunctionWithName:@"amplified"], r.fragmentFunction = [lib newFunctionWithName:@"shown"];
        r.colorAttachments[0].pixelFormat = MTLPixelFormatR32Float;
        id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:r error:&error];
        d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float width:16 height:16 mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> target = [dev newTextureWithDescriptor:d];
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
        pass.colorAttachments[0].texture = target, pass.colorAttachments[0].loadAction = MTLLoadActionClear, pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        CHECK(pso != nil, "amplified pipeline %s", error ? error.description.UTF8String : "made");
        if (pso) {
            id<MTLCommandBuffer> work = [queue commandBuffer];
            id<MTLRenderCommandEncoder> e = [work renderCommandEncoderWithDescriptor:pass];
            [e setRenderPipelineState:pso];
            [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [e endEncoding];
            [work commit];
            [work waitUntilCompleted];
            float shown = -1;
            [target getBytes:&shown bytesPerRow:64 fromRegion:MTLRegionMake2D(8, 8, 1, 1) mipmapLevel:0];
            CHECK(shown == 1, "view 0 of 1: %g", shown);
        }
        puts(fails ? "FAILED" : "PASSED");
        return fails != 0;
    }
}
