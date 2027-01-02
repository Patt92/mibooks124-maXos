/* On the device: passes the GPU has to draw itself. Loads a MalumMetal.bundle, draws and compares pixels; its log must not name the CPU.
 *   pass-test BUNDLE     built by hand: clang --target=arm64-apple-macos15.0 -isysroot SDK -fobjc-arc ... -framework Metal -framework IOKit -framework Foundation */
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <Metal/Metal.h>
#include <objc/runtime.h>
#include <stdio.h>

@interface NSObject (Malum)
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
@end
static int bad;
#define CHECK(c, ...) do { if (!(c)) { ++bad; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)
static NSString *const kSource = @"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 at [[position]]; };\n"
    "vertex V corner(uint i [[vertex_id]], constant float4 &box [[buffer(0)]]) {\n"
    "  float2 p = float2(i & 1 ? box.z : box.x, i & 2 ? box.w : box.y); return {float4(p, 0.5, 1)}; }\n"
    "vertex V slope(uint i [[vertex_id]]) { float2 p[3] = {{-1, -1}, {1, -1}, {-1, 1}}; return {float4(p[i], 0.5, 1)}; }\n"
    "vertex V deep(uint i [[vertex_id]], constant float4 &box [[buffer(0)]], constant float &z [[buffer(1)]]) {\n"
    "  return {float4(i & 1 ? box.z : box.x, i & 2 ? box.w : box.y, z, 1)}; }\n"
    "fragment float4 more(V v [[stage_in]], texture2d<float> t [[texture(0)]]) { return t.read(uint2(v.at.xy)) + float4(1, 2, 3, 0) / 255; }\n"
    "fragment float4 darker(float4 under [[color(0)]]) { return under * 0.5 + float4(0, 0, 0.25, 0.5); }\n"
    "fragment float4 green() { return float4(0, 1, 0, 1); }\n"
    "fragment float4 red() { return float4(1, 0, 0, 1); }\n"
    "kernel void square(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]]) { out[i] = i * i + 1; }\n"
    "kernel void twice(texture2d<float, access::read_write> t [[texture(0)]], uint2 p [[thread_position_in_grid]]) {\n"
    "  t.write(t.read(p) * 2 + 1, p); }\n"
    "struct Whole { float2 at [[attribute(0)]]; float4 colour [[attribute(1)]]; };\n"
    "struct Shown { float4 at [[position]]; float4 colour; };\n"
    "vertex Shown whole(Whole v [[stage_in]]) { return {float4(v.at / 32 - 1, 0.5, 1), v.colour / 200}; }\n"
    "fragment float4 shown(Shown v [[stage_in]]) { return v.colour; }\n"
    "constexpr sampler near(filter::nearest, mip_filter::nearest);\n"
    "kernel void layers(texture2d_array<float> t [[texture(0)]], device float *out [[buffer(0)]], uint2 p [[thread_position_in_grid]]) {\n"
    "  const uint2 q(p.x, p.y % 8);\n"
    "  out[p.y * 8 + p.x] = t.sample(near, (float2(q) + 0.5) / 8, p.y / 8, level(0)).x + 1000 * t.read(q / 2, p.y / 8, 1).x; }\n"
    "constant float3 kAt[3] = {{1, 0.5, 0.5}, {-1, 0.5, 0.5}, {0.5, 1, 0.5}};\n"
    "kernel void cubes(texturecube<float> c [[texture(0)]], texturecube_array<float> a [[texture(1)]], device float *out [[buffer(0)]],\n"
    "                  uint i [[thread_position_in_grid]]) {\n"
    "  out[i] = i < 3 ? c.sample(near, kAt[i], level(0)).x : a.sample(near, kAt[i - 3], 1, level(0)).x; }\n";
static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static id<MTLCommandBuffer> frame; /* the passes of run() go here, if set */
static id<MTLLibrary> lib;

static id<MTLTexture> texture(MTLPixelFormat f, NSUInteger w, NSUInteger h, NSUInteger samples) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    d.storageMode = samples > 1 ? MTLStorageModePrivate : MTLStorageModeShared;
    if (samples > 1) d.textureType = MTLTextureType2DMultisample, d.sampleCount = samples;
    return [dev newTextureWithDescriptor:d];
}
static id<MTLRenderPipelineState> pipeline(NSString *vs, NSString *fs, MTLPixelFormat colour, MTLPixelFormat depth, MTLPixelFormat stencil, NSUInteger samples) {
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:vs];
    d.fragmentFunction = fs ? [lib newFunctionWithName:fs] : nil;
    d.colorAttachments[0].pixelFormat = colour;
    d.depthAttachmentPixelFormat = depth;
    d.stencilAttachmentPixelFormat = stencil;
    d.rasterSampleCount = samples;
    NSError *e = nil;
    id<MTLRenderPipelineState> p = [dev newRenderPipelineStateWithDescriptor:d error:&e];
    if (!p) printf("no pipeline %s: %s\n", vs.UTF8String, e.description.UTF8String), ++bad;
    return p;
}
static MTLRenderPassDescriptor *pass(id<MTLTexture> colour, MTLLoadAction load) {
    MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
    d.colorAttachments[0].texture = colour;
    d.colorAttachments[0].loadAction = load;
    d.colorAttachments[0].storeAction = MTLStoreActionStore;
    d.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
    return d;
}
static void run(MTLRenderPassDescriptor *d, void (^draw)(id<MTLRenderCommandEncoder>)) {
    id<MTLCommandBuffer> cb = frame ? frame : [queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:d];
    draw(e);
    [e endEncoding];
    if (frame) return;
    [cb commit];
    [cb waitUntilCompleted];
    CHECK(cb.status == MTLCommandBufferStatusCompleted, "%s", cb.error.description.UTF8String);
}
static void box(id<MTLRenderCommandEncoder> e, float x0, float y0, float x1, float y1) {
    const float b[4] = {x0, y0, x1, y1};
    [e setVertexBytes:b length:sizeof(b) atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}
static uint32_t at(id<MTLTexture> t, NSUInteger x, NSUInteger y) {
    uint32_t v = 0;
    [t getBytes:&v bytesPerRow:4 fromRegion:MTLRegionMake2D(x, y, 1, 1) mipmapLevel:0];
    return v;
}
enum { RED = 0xffff0000u, GREEN = 0xff00ff00u, BLUE = 0xff0000ffu }; /* BGRA in memory */

static void four_samples(NSUInteger w, NSUInteger h) {
    id<MTLTexture> ms = texture(MTLPixelFormatBGRA8Unorm, w, h, 4), out = texture(MTLPixelFormatBGRA8Unorm, w, h, 1);
    id<MTLRenderPipelineState> p = pipeline(@"slope", @"red", MTLPixelFormatBGRA8Unorm, 0, 0, 4);
    if (!p) return;
    MTLRenderPassDescriptor *d = pass(ms, MTLLoadActionClear);
    d.colorAttachments[0].resolveTexture = out;
    d.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
    run(d, ^(id<MTLRenderCommandEncoder> e) { [e setRenderPipelineState:p]; [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; });
    CHECK(at(out, 2, h - 3) == RED, "%08x", at(out, 2, h - 3));
    CHECK(at(out, w - 3, 2) == BLUE, "%08x", at(out, w - 3, 2));
    unsigned mixed = 0;
    for (NSUInteger i = 0; i < h; ++i)
        for (NSUInteger x = 0; x < w; ++x) { const uint32_t c = at(out, x, i); mixed += c != RED && c != BLUE; }
    CHECK(mixed >= h / 4 && mixed <= 4 * (w + h), "%u pixels between the colours", mixed);
    printf("4 samples %lux%lu: %u pixels on the edge\n", (unsigned long)w, (unsigned long)h, mixed);
}
/* A new texture of 4 samples whose first pass loads it, as Steam's browser does: it holds zeros, and the second pass finds what the first has drawn. */
static void fresh_samples(NSUInteger w, NSUInteger h) {
    id<MTLTexture> ms = texture(MTLPixelFormatBGRA8Unorm, w, h, 4), out = texture(MTLPixelFormatBGRA8Unorm, w, h, 1);
    id<MTLRenderPipelineState> g = pipeline(@"corner", @"green", MTLPixelFormatBGRA8Unorm, 0, 0, 4), r = pipeline(@"corner", @"red", MTLPixelFormatBGRA8Unorm, 0, 0, 4);
    if (!g || !r) return;
    for (int i = 0; i < 2; ++i) {
        MTLRenderPassDescriptor *d = pass(ms, MTLLoadActionLoad);
        d.colorAttachments[0].resolveTexture = out;
        d.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
        run(d, ^(id<MTLRenderCommandEncoder> e) {
            [e setRenderPipelineState:i ? r : g];
            if (i) box(e, 0, 0, 1, 1);
            else box(e, -1, -1, 0, 1);
        });
    }
    const uint32_t left = at(out, 2, h / 2), upper = at(out, w - 3, 2), lower = at(out, w - 3, h - 3);
    CHECK(left == GREEN && upper == RED && lower == 0, "%08x %08x %08x", left, upper, lower);
    printf("new texture of 4 samples, loaded, %lux%lu: %08x %08x %08x\n", (unsigned long)w, (unsigned long)h, left, upper, lower);
}

/* Samples and their depth kept by one pass for the next, as Maps does: a red slope, then a box behind it and one in front. */
static void kept_samples(NSUInteger w, NSUInteger h, BOOL together) {
    id<MTLTexture> ms = texture(MTLPixelFormatBGRA8Unorm, w, h, 4), out = texture(MTLPixelFormatBGRA8Unorm, w, h, 1), z = texture(MTLPixelFormatDepth32Float, w, h, 4);
    id<MTLRenderPipelineState> slope = pipeline(@"slope", @"red", MTLPixelFormatBGRA8Unorm, MTLPixelFormatDepth32Float, 0, 4),
                               green = pipeline(@"deep", @"green", MTLPixelFormatBGRA8Unorm, MTLPixelFormatDepth32Float, 0, 4);
    if (!slope || !green) return;
    MTLDepthStencilDescriptor *s = [MTLDepthStencilDescriptor new];
    s.depthCompareFunction = MTLCompareFunctionLess, s.depthWriteEnabled = YES;
    id<MTLDepthStencilState> test = [dev newDepthStencilStateWithDescriptor:s];
    frame = together ? [queue commandBuffer] : nil; /* one command buffer: the driver may draw the three as one */
    for (int i = 0; i < 3; ++i) {
        MTLRenderPassDescriptor *d = pass(ms, i ? MTLLoadActionLoad : MTLLoadActionClear);
        d.depthAttachment.texture = z;
        d.depthAttachment.clearDepth = 1;
        d.depthAttachment.loadAction = i ? MTLLoadActionLoad : MTLLoadActionClear;
        d.depthAttachment.storeAction = i == 2 ? MTLStoreActionDontCare : MTLStoreActionStore;
        if (i == 2) d.colorAttachments[0].resolveTexture = out, d.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
        run(d, ^(id<MTLRenderCommandEncoder> e) {
            [e setDepthStencilState:test];
            if (i == 0) { [e setRenderPipelineState:slope]; [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; }
            if (i == 1) { [e setRenderPipelineState:green]; const float deep = 0.75f; [e setVertexBytes:&deep length:4 atIndex:1]; box(e, -1, -1, 1, 1); }
        });
    }
    [frame commit];
    [frame waitUntilCompleted];
    frame = nil;
    CHECK(at(out, 2, h - 3) == RED, "%08x", at(out, 2, h - 3));
    CHECK(at(out, w - 3, 2) == 0xff00ff00u, "%08x", at(out, w - 3, 2));
    unsigned mixed = 0, blue = 0;
    for (NSUInteger y = 0; y < h; ++y)
        for (NSUInteger x = 0; x < w; ++x) { const uint32_t c = at(out, x, y); mixed += c != RED && c != 0xff00ff00u; blue += (c & 0xffu) != 0; }
    CHECK(mixed >= h / 4 && mixed <= 4 * (w + h) && !blue, "%u mixed, %u with the clear colour", mixed, blue);
    printf("4 samples and depth kept%s, %lux%lu: %u pixels on the edge, %u with the clear colour\n", together ? ", one command buffer" : "", (unsigned long)w, (unsigned long)h, mixed, blue);
}
/* pass-test BUNDLE time: a frame as Maps draws it, three passes over the same samples and depth, in one command buffer or in three. */
static void frame_time(NSUInteger w, NSUInteger h, BOOL together) {
    id<MTLTexture> ms = texture(MTLPixelFormatBGRA8Unorm, w, h, 4), out = texture(MTLPixelFormatBGRA8Unorm, w, h, 1), z = texture(MTLPixelFormatDepth32Float, w, h, 4);
    id<MTLRenderPipelineState> green = pipeline(@"deep", @"green", MTLPixelFormatBGRA8Unorm, MTLPixelFormatDepth32Float, 0, 4);
    enum { WARM = 5, FRAMES = 60 };
    double start = 0;
    for (int n = 0; n < WARM + FRAMES; ++n) {
        if (n == WARM) start = CFAbsoluteTimeGetCurrent();
        frame = together ? [queue commandBuffer] : nil;
        for (int i = 0; i < 3; ++i) {
            MTLRenderPassDescriptor *d = pass(ms, i ? MTLLoadActionLoad : MTLLoadActionClear);
            d.depthAttachment.texture = z;
            d.depthAttachment.loadAction = i ? MTLLoadActionLoad : MTLLoadActionClear;
            d.depthAttachment.storeAction = i == 2 ? MTLStoreActionDontCare : MTLStoreActionStore;
            if (i == 2) d.colorAttachments[0].resolveTexture = out, d.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
            run(d, ^(id<MTLRenderCommandEncoder> e) {
                [e setRenderPipelineState:green];
                const float deep = 0.75f;
                [e setVertexBytes:&deep length:4 atIndex:1];
                for (int k = 0; k < (i ? 4 : 300); ++k) box(e, -1, -1 + k * 0.006f, 1, -1 + k * 0.006f + 0.02f);
            });
        }
        [frame commit];
        [frame waitUntilCompleted];
    }
    frame = nil;
    printf("%lux%lu, %s: %.2f ms a frame\n", (unsigned long)w, (unsigned long)h, together ? "one command buffer" : "three", (CFAbsoluteTimeGetCurrent() - start) * 1000 / FRAMES);
}
/* A mask made by a pipeline without a fragment function, in the same pass or kept in memory for the next one. */
static void mask(BOOL kept, NSUInteger w, NSUInteger h, NSUInteger samples) {
    id<MTLTexture> out = texture(MTLPixelFormatBGRA8Unorm, w, h, 1), ms = samples > 1 ? texture(MTLPixelFormatBGRA8Unorm, w, h, samples) : nil;
    id<MTLTexture> st = texture(MTLPixelFormatStencil8, w, h, samples);
    id<MTLRenderPipelineState> make = pipeline(@"corner", nil, MTLPixelFormatBGRA8Unorm, 0, MTLPixelFormatStencil8, samples),
                               use = pipeline(@"corner", @"red", MTLPixelFormatBGRA8Unorm, 0, MTLPixelFormatStencil8, samples);
    if (!make || !use) return;
    MTLDepthStencilDescriptor *s = [MTLDepthStencilDescriptor new];
    MTLStencilDescriptor *f = [MTLStencilDescriptor new];
    f.depthStencilPassOperation = MTLStencilOperationReplace;
    s.frontFaceStencil = s.backFaceStencil = f;
    id<MTLDepthStencilState> write = [dev newDepthStencilStateWithDescriptor:s];
    f.depthStencilPassOperation = MTLStencilOperationKeep;
    f.stencilCompareFunction = MTLCompareFunctionEqual;
    s.frontFaceStencil = s.backFaceStencil = f;
    id<MTLDepthStencilState> test = [dev newDepthStencilStateWithDescriptor:s];
    MTLRenderPassDescriptor *(^one)(MTLLoadAction) = ^(MTLLoadAction load) {
        MTLRenderPassDescriptor *d = pass(ms ?: out, load);
        if (ms) d.colorAttachments[0].resolveTexture = out, d.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
        d.stencilAttachment.texture = st;
        d.stencilAttachment.loadAction = load;
        d.stencilAttachment.storeAction = kept ? MTLStoreActionStore : MTLStoreActionDontCare;
        return d;
    };
    void (^first)(id<MTLRenderCommandEncoder>) = ^(id<MTLRenderCommandEncoder> e) {
        [e setStencilReferenceValue:7]; [e setRenderPipelineState:make]; [e setDepthStencilState:write]; box(e, -0.5f, -0.5f, 0.5f, 0.5f); };
    void (^second)(id<MTLRenderCommandEncoder>) = ^(id<MTLRenderCommandEncoder> e) {
        [e setStencilReferenceValue:7]; [e setRenderPipelineState:use]; [e setDepthStencilState:test]; box(e, -1, -1, 1, 1); };
    if (kept) run(one(MTLLoadActionClear), first), run(one(MTLLoadActionLoad), second);
    else run(one(MTLLoadActionClear), ^(id<MTLRenderCommandEncoder> e) { first(e); second(e); });
    unsigned wrong = 0;
    for (NSUInteger y = 0; y < h; ++y)
        for (NSUInteger x = 0; x < w; ++x) wrong += at(out, x, y) != (x >= w / 4 && x < 3 * w / 4 && y >= h / 4 && y < 3 * h / 4 ? RED : BLUE);
    CHECK(!wrong, "%u wrong", wrong);
    printf("mask, %s, %lux%lu, %lu samples: %u wrong\n", kept ? "kept in memory" : "in one pass", (unsigned long)w, (unsigned long)h, (unsigned long)samples, wrong);
}
/* Depth kept by one pass and loaded by the next. */
static void depth(void) {
    enum { W = 128, H = 80 };
    id<MTLTexture> out = texture(MTLPixelFormatBGRA8Unorm, W, H, 1), z = texture(MTLPixelFormatDepth32Float, W, H, 1);
    id<MTLRenderPipelineState> make = pipeline(@"corner", nil, MTLPixelFormatBGRA8Unorm, MTLPixelFormatDepth32Float, 0, 1),
                               use = pipeline(@"corner", @"red", MTLPixelFormatBGRA8Unorm, MTLPixelFormatDepth32Float, 0, 1);
    if (!make || !use) return;
    MTLDepthStencilDescriptor *s = [MTLDepthStencilDescriptor new];
    s.depthCompareFunction = MTLCompareFunctionAlways, s.depthWriteEnabled = YES;
    id<MTLDepthStencilState> write = [dev newDepthStencilStateWithDescriptor:s];
    s.depthCompareFunction = MTLCompareFunctionLess, s.depthWriteEnabled = NO;
    id<MTLDepthStencilState> test = [dev newDepthStencilStateWithDescriptor:s];
    for (int i = 0; i < 2; ++i) {
        MTLRenderPassDescriptor *d = pass(out, i ? MTLLoadActionLoad : MTLLoadActionClear);
        d.depthAttachment.texture = z;
        d.depthAttachment.loadAction = i ? MTLLoadActionLoad : MTLLoadActionClear;
        d.depthAttachment.storeAction = MTLStoreActionStore;
        d.depthAttachment.clearDepth = 1;
        run(d, ^(id<MTLRenderCommandEncoder> e) { [e setRenderPipelineState:i ? use : make]; [e setDepthStencilState:i ? test : write];
            if (i) box(e, -1, -1, 1, 1); else box(e, -1, -1, 0, 1); });
    }
    unsigned wrong = 0;
    for (NSUInteger y = 0; y < H; ++y)
        for (NSUInteger x = 0; x < W; ++x) wrong += at(out, x, y) != (x < W / 2 ? BLUE : RED);
    CHECK(!wrong, "%u wrong", wrong);
    printf("depth kept in memory: %u wrong\n", wrong);
}
/* Depth and stencil in one texture, kept by one pass and loaded by the next: red where the depth says so, green where the stencil does. */
static void depth_and_stencil(NSUInteger w, NSUInteger h) {
    const MTLPixelFormat both = MTLPixelFormatDepth32Float_Stencil8;
    id<MTLTexture> out = texture(MTLPixelFormatBGRA8Unorm, w, h, 1), zs = texture(both, w, h, 1);
    id<MTLRenderPipelineState> make = pipeline(@"corner", nil, MTLPixelFormatBGRA8Unorm, both, both, 1),
                               red = pipeline(@"corner", @"red", MTLPixelFormatBGRA8Unorm, both, both, 1),
                               green = pipeline(@"corner", @"green", MTLPixelFormatBGRA8Unorm, both, both, 1);
    if (!make || !red || !green) return;
    MTLDepthStencilDescriptor *s = [MTLDepthStencilDescriptor new];
    MTLStencilDescriptor *f = [MTLStencilDescriptor new];
    f.depthStencilPassOperation = MTLStencilOperationReplace;
    s.depthCompareFunction = MTLCompareFunctionAlways, s.depthWriteEnabled = YES, s.frontFaceStencil = s.backFaceStencil = f;
    id<MTLDepthStencilState> write = [dev newDepthStencilStateWithDescriptor:s];
    s.depthCompareFunction = MTLCompareFunctionLess, s.depthWriteEnabled = NO, s.frontFaceStencil = s.backFaceStencil = nil;
    id<MTLDepthStencilState> nearer = [dev newDepthStencilStateWithDescriptor:s];
    f.depthStencilPassOperation = MTLStencilOperationKeep, f.stencilCompareFunction = MTLCompareFunctionEqual;
    s.depthCompareFunction = MTLCompareFunctionAlways, s.frontFaceStencil = s.backFaceStencil = f;
    id<MTLDepthStencilState> marked = [dev newDepthStencilStateWithDescriptor:s];
    for (int i = 0; i < 2; ++i) {
        MTLRenderPassDescriptor *d = pass(out, i ? MTLLoadActionLoad : MTLLoadActionClear);
        d.depthAttachment.texture = d.stencilAttachment.texture = zs;
        d.depthAttachment.loadAction = d.stencilAttachment.loadAction = i ? MTLLoadActionLoad : MTLLoadActionClear;
        d.depthAttachment.storeAction = d.stencilAttachment.storeAction = i ? MTLStoreActionDontCare : MTLStoreActionStore;
        d.depthAttachment.clearDepth = 1;
        run(d, ^(id<MTLRenderCommandEncoder> e) {
            [e setStencilReferenceValue:7];
            if (!i) { [e setRenderPipelineState:make]; [e setDepthStencilState:write]; box(e, -1, -1, 0, 1); return; }
            [e setRenderPipelineState:red]; [e setDepthStencilState:nearer]; box(e, -1, -1, 1, 1);
            [e setRenderPipelineState:green]; [e setDepthStencilState:marked]; box(e, -1, -1, 1, 1); });
    }
    unsigned wrong = 0;
    for (NSUInteger y = 0; y < h; ++y)
        for (NSUInteger x = 0; x < w; ++x) wrong += at(out, x, y) != (x < w / 2 ? GREEN : RED);
    CHECK(!wrong, "%u wrong", wrong);
    printf("depth and stencil in one texture, %lux%lu: %u wrong\n", (unsigned long)w, (unsigned long)h, wrong);
}
/* A few threads: also on the GPU, at the first dispatch. */
static void small_kernel(void) {
    NSError *e = nil;
    id<MTLComputePipelineState> p = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"square"] error:&e];
    id<MTLBuffer> b = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];
    CHECK(p && b, "%s", e.description.UTF8String);
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
    [c setComputePipelineState:p];
    [c setBuffer:b offset:0 atIndex:0];
    [c dispatchThreadgroups:MTLSizeMake(2, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
    [c endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    unsigned wrong = 0;
    for (uint32_t i = 0; i < 1024; ++i) wrong += ((const uint32_t *)b.contents)[i] != (i < 64 ? i * i + 1 : 0);
    CHECK(!wrong, "%u wrong", wrong);
    printf("kernel of 64 threads: %u wrong\n", wrong);
}
/* A kernel that reads a texture and writes it, twice. */
static void read_and_write(NSUInteger w, NSUInteger h) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    d.storageMode = MTLStorageModeShared;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    NSError *e = nil;
    id<MTLComputePipelineState> p = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"twice"] error:&e];
    CHECK(t && p, "%s", e.description.UTF8String);
    float *v = malloc(w * h * 4);
    for (NSUInteger i = 0; i < w * h; ++i) v[i] = i;
    [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:v bytesPerRow:w * 4];
    for (int i = 0; i < 2; ++i) {
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
        [c setComputePipelineState:p];
        [c setTexture:t atIndex:0];
        [c dispatchThreads:MTLSizeMake(w, h, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [c endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    [t getBytes:v bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
    unsigned wrong = 0;
    for (NSUInteger i = 0; i < w * h; ++i) wrong += v[i] != 4.0f * i + 3.0f;
    CHECK(!wrong, "%u wrong; the first four %g %g %g %g instead of 3 7 11 15", wrong, v[0], v[1], v[2], v[3]);
    free(v);
    printf("read and written texture %lux%lu: %u wrong\n", (unsigned long)w, (unsigned long)h, wrong);
}
/* Passes in one command buffer that each read what the one before drew, into a new private texture that is let go at once or (reuse) two in turn; the driver may run them
 * while more are encoded. every: a kernel in between, which has to wait for them. */
static void chain(NSUInteger w, NSUInteger h, int steps, int every, BOOL reuse) {
    id<MTLRenderPipelineState> more = pipeline(@"corner", @"more", MTLPixelFormatBGRA8Unorm, 0, 0, 1);
    id<MTLComputePipelineState> square = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"square"] error:NULL];
    id<MTLBuffer> squares = [dev newBufferWithLength:256 options:MTLResourceStorageModeShared];
    id<MTLTexture> out = texture(MTLPixelFormatBGRA8Unorm, w, h, 1);
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    unsigned wrong = 0;
    double start = 0;
    enum { ROUNDS = 12 };
    for (int round = 0; round < ROUNDS; ++round) {
        if (round == 2) start = CFAbsoluteTimeGetCurrent();
        @autoreleasepool {
            frame = [queue commandBuffer];
            id<MTLTexture> last = [dev newTextureWithDescriptor:d], spare = [dev newTextureWithDescriptor:d];
            MTLRenderPassDescriptor *first = pass(last, MTLLoadActionClear);
            first.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
            run(first, ^(id<MTLRenderCommandEncoder> e) { (void)e; });
            for (int i = 0; i < steps; ++i) {
                @autoreleasepool {
                    id<MTLTexture> next = i == steps - 1 ? out : reuse ? spare : [dev newTextureWithDescriptor:d], from = last;
                    run(pass(next, MTLLoadActionDontCare), ^(id<MTLRenderCommandEncoder> e) {
                        [e setRenderPipelineState:more];
                        [e setFragmentTexture:from atIndex:0];
                        box(e, -1, -1, 1, 1);
                    });
                    spare = last;
                    last = next;
                    if (every && i % every == every - 1) {
                        id<MTLComputeCommandEncoder> c = [frame computeCommandEncoder];
                        [c setComputePipelineState:square];
                        [c setBuffer:squares offset:0 atIndex:0];
                        [c dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
                        [c endEncoding];
                    }
                }
            }
            [frame commit];
            [frame waitUntilCompleted];
            CHECK(frame.status == MTLCommandBufferStatusCompleted, "%s", frame.error.description.UTF8String);
            frame = nil;
            const uint32_t want = 0xff000000u | (uint32_t)steps << 16 | (uint32_t)steps * 2 << 8 | (uint32_t)steps * 3;
            for (NSUInteger y = 0; y < h; y += 7)
                for (NSUInteger x = 0; x < w; x += 5) wrong += at(out, x, y) != want;
        }
    }
    CHECK(!wrong, "%u wrong", wrong);
    printf("%d passes on each other, %lux%lu%s%s: %u wrong, %.2f ms\n", steps, (unsigned long)w, (unsigned long)h, every ? ", kernels between" : "", reuse ? ", two textures" : "", wrong,
           (CFAbsoluteTimeGetCurrent() - start) * 1000 / (ROUNDS - 2));
}
/* Passes that add some small boxes to a large picture, as WindowServer's do: what they do not touch should cost nothing. */
static void sparse(NSUInteger w, NSUInteger h, MTLPixelFormat format, int boxes) {
    id<MTLRenderPipelineState> red = pipeline(@"corner", @"red", format, 0, 0, 1);
    id<MTLTexture> out = texture(format, w, h, 1);
    run(pass(out, MTLLoadActionClear), ^(id<MTLRenderCommandEncoder> e) { (void)e; });
    enum { WARM = 5, PASSES = 60 };
    double start = 0;
    for (int n = 0; n < WARM + PASSES; ++n) {
        if (n == WARM) start = CFAbsoluteTimeGetCurrent();
        run(pass(out, MTLLoadActionLoad), ^(id<MTLRenderCommandEncoder> e) {
            [e setRenderPipelineState:red];
            for (int k = 0; k < boxes; ++k) box(e, -0.9f + 0.05f * k, -0.9f, -0.87f + 0.05f * k, -0.8f);
        });
    }
    printf("%d boxes on %lux%lu, format %lu: %.2f ms a pass\n", boxes, (unsigned long)w, (unsigned long)h, (unsigned long)format,
           (CFAbsoluteTimeGetCurrent() - start) * 1000 / PASSES);
    if (format == MTLPixelFormatBGRA8Unorm) CHECK(at(out, w / 2, h / 2) == 0xff0000ffu, "%08x between the boxes", at(out, w / 2, h / 2));
}
/* Draws that read the target themselves ([[color(0)]]), each on top of the ones before: loaded from memory and then changed in the pass. */
static void reads_target(NSUInteger w, NSUInteger h) {
    id<MTLRenderPipelineState> darker = pipeline(@"corner", @"darker", MTLPixelFormatBGRA8Unorm, 0, 0, 1), red = pipeline(@"corner", @"red", MTLPixelFormatBGRA8Unorm, 0, 0, 1);
    id<MTLTexture> out = texture(MTLPixelFormatBGRA8Unorm, w, h, 1);
    run(pass(out, MTLLoadActionClear), ^(id<MTLRenderCommandEncoder> e) { [e setRenderPipelineState:red]; box(e, -1, -1, 0, 1); });
    run(pass(out, MTLLoadActionLoad), ^(id<MTLRenderCommandEncoder> e) {
        [e setRenderPipelineState:darker];
        box(e, -1, -1, 1, 0); box(e, -1, -1, 1, 0); box(e, -1, -1, 1, 0);
    });
    /* red (1, 0, 0) and blue (0, 0, 1), three times halved with a quarter of blue added */
    unsigned wrong = 0;
    for (NSUInteger y = 0; y < h; y += 3)
        for (NSUInteger x = 1; x < w; x += 3) {
            const uint32_t c = at(out, x, y);
            const int red_ = c >> 16 & 255, blue = c & 255, left = x < w / 2, below = y >= h / 2;
            const int want_red = left ? (below ? 32 : 255) : 0, want_blue = left ? (below ? 112 : 0) : (below ? 143 : 255);
            wrong += abs(red_ - want_red) > 2 || abs(blue - want_blue) > 2;
        }
    CHECK(!wrong, "%u wrong; %08x %08x", wrong, at(out, 1, h - 1), at(out, w - 1, h - 1));
    printf("draws that read their target, %lux%lu: %u wrong\n", (unsigned long)w, (unsigned long)h, wrong);
}
static void fill(id<MTLTexture> t, NSUInteger slice, NSUInteger level, float base) {
    const NSUInteger w = t.width >> level, h = t.height >> level;
    float v[64];
    for (NSUInteger i = 0; i < w * h; ++i) v[i] = base + i;
    [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:level slice:slice withBytes:v bytesPerRow:w * 4 bytesPerImage:0];
}
static id<MTLBuffer> compute(NSString *name, NSArray<id<MTLTexture>> *textures, MTLSize grid) {
    NSError *e = nil;
    id<MTLComputePipelineState> p = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:name] error:&e];
    CHECK(p, "%s", e.description.UTF8String);
    id<MTLBuffer> out = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
    [c setComputePipelineState:p];
    for (NSUInteger i = 0; i < textures.count; ++i) [c setTexture:textures[i] atIndex:i];
    [c setBuffer:out offset:0 atIndex:0];
    [c dispatchThreads:grid threadsPerThreadgroup:MTLSizeMake(8, 1, 1)];
    [c endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    return out;
}
static id<MTLTexture> stack(MTLTextureType type, NSUInteger size, NSUInteger levels, NSUInteger length) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = type, d.pixelFormat = MTLPixelFormatR32Float, d.width = d.height = size, d.mipmapLevelCount = levels, d.arrayLength = length;
    d.usage = MTLTextureUsageShaderRead, d.storageMode = MTLStorageModeShared;
    return [dev newTextureWithDescriptor:d];
}
/* Layers with a second mip level; read again unchanged, and after one layer has changed. */
static void array(void) {
    id<MTLTexture> t = stack(MTLTextureType2DArray, 8, 2, 3);
    float base[3] = {0, 100, 200};
    for (NSUInteger i = 0; i < 3; ++i) fill(t, i, 0, base[i]), fill(t, i, 1, base[i]);
    for (int round = 0; round < 3; ++round) {
        if (round == 2) base[1] = 500, fill(t, 1, 0, 500), fill(t, 1, 1, 500);
        const float *v = compute(@"layers", @[t], MTLSizeMake(8, 24, 1)).contents;
        unsigned wrong = 0;
        for (unsigned y = 0; y < 24; ++y)
            for (unsigned x = 0; x < 8; ++x)
                wrong += v[y * 8 + x] != base[y / 8] + y % 8 * 8 + x + 1000 * (base[y / 8] + y % 8 / 2 * 4 + x / 2);
        CHECK(!wrong, "%u wrong", wrong);
        printf("array of 3 layers, round %d: %u wrong\n", round, wrong);
    }
}
static void cube(void) {
    id<MTLTexture> c = stack(MTLTextureTypeCube, 2, 1, 1), a = stack(MTLTextureTypeCubeArray, 2, 1, 2);
    for (NSUInteger i = 0; i < 6; ++i) fill(c, i, 0, 10 * i);
    for (NSUInteger i = 0; i < 12; ++i) fill(a, i, 0, 100 + 10 * i);
    const float *v = compute(@"cubes", @[c, a], MTLSizeMake(6, 1, 1)).contents;
    static const float want[6] = {0, 11, 23, 160, 171, 183}; /* texels (0, 0), (1, 0) and (1, 1) of the faces +x, -x and +y */
    for (unsigned i = 0; i < 6; ++i) CHECK(v[i] == want[i], "cube %u: %g instead of %g", i, v[i], want[i]);
    printf("cube and array of cubes: %g %g %g %g %g %g\n", v[0], v[1], v[2], v[3], v[4], v[5]);
}
/* Depth outside 0 to 1: cut off, or clamped; and draws only where the depth already there lies within bounds. */
static void depth_range(void) {
    const MTLPixelFormat c = MTLPixelFormatBGRA8Unorm, z = MTLPixelFormatDepth32Float;
    id<MTLTexture> t = texture(c, 64, 64, 1), d = texture(z, 64, 64, 1);
    id<MTLRenderPipelineState> green = pipeline(@"deep", @"green", c, z, MTLPixelFormatInvalid, 1), red = pipeline(@"deep", @"red", c, z, MTLPixelFormatInvalid, 1);
    MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new];
    ds.depthWriteEnabled = YES;
    id<MTLDepthStencilState> writes = [dev newDepthStencilStateWithDescriptor:ds], plain = [dev newDepthStencilStateWithDescriptor:[MTLDepthStencilDescriptor new]];
    MTLRenderPassDescriptor *p = pass(t, MTLLoadActionClear);
    p.depthAttachment.texture = d;
    p.depthAttachment.loadAction = MTLLoadActionClear;
    p.depthAttachment.clearDepth = 0.25;
    run(p, ^(id<MTLRenderCommandEncoder> e) {
        const float beyond = 1.5f, far = 0.75f;
        [e setRenderPipelineState:green];
        [e setVertexBytes:&beyond length:4 atIndex:1];
        box(e, -1, -1, 0, 0); /* bottom left: cut off */
        [e setDepthClipMode:MTLDepthClipModeClamp];
        box(e, 0, -1, 1, 0); /* bottom right */
        [e setDepthClipMode:MTLDepthClipModeClip];
        [e setDepthStencilState:writes];
        [e setVertexBytes:&far length:4 atIndex:1];
        box(e, 0, 0, 1, 1); /* top right: 0.75 */
        [e setDepthStencilState:plain];
        [e setRenderPipelineState:red];
        [e setDepthTestMinBound:0.5f maxBound:1.0f];
        box(e, -1, 0, 1, 1); /* the top: only where it is 0.75 */
    });
    CHECK(at(t, 16, 48) == 0xff0000ff, "%08x", at(t, 16, 48));
    CHECK(at(t, 48, 48) == 0xff00ff00, "%08x", at(t, 48, 48));
    CHECK(at(t, 48, 16) == 0xffff0000, "%08x", at(t, 48, 16));
    CHECK(at(t, 16, 16) == 0xff0000ff, "%08x", at(t, 16, 16));
}

/* Corners and colours in whole numbers, which the vertex function takes as floats. 32 bits: the hardware cannot convert them. */
static void whole_numbers(BOOL wide) {
    id<MTLTexture> t = texture(MTLPixelFormatBGRA8Unorm, 64, 64, 1);
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"whole"];
    d.fragmentFunction = [lib newFunctionWithName:@"shown"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    d.vertexDescriptor = [MTLVertexDescriptor vertexDescriptor];
    d.vertexDescriptor.attributes[0].format = wide ? MTLVertexFormatInt2 : MTLVertexFormatShort2;
    d.vertexDescriptor.attributes[0].bufferIndex = d.vertexDescriptor.attributes[1].bufferIndex = 3;
    d.vertexDescriptor.attributes[1].format = MTLVertexFormatUChar4;
    d.vertexDescriptor.attributes[1].offset = 8;
    d.vertexDescriptor.layouts[3].stride = 12;
    NSError *e = nil;
    id<MTLRenderPipelineState> p = [dev newRenderPipelineStateWithDescriptor:d error:&e];
    CHECK(p, "%s", e.description.UTF8String);
    if (!p) return;
    uint8_t corners[4][12] = {{0}};
    for (int i = 0; i < 4; ++i) {
        const int at[2] = {i & 1 ? 64 : -64, i & 2 ? 64 : 32};
        const int16_t narrow[2] = {(int16_t)at[0], (int16_t)at[1]};
        memcpy(corners[i], wide ? (const void *)at : narrow, wide ? 8 : 4);
        corners[i][8] = 200, corners[i][11] = 200;
    }
    const void *bytes = corners;
    run(pass(t, MTLLoadActionClear), ^(id<MTLRenderCommandEncoder> r) {
        [r setRenderPipelineState:p];
        [r setVertexBytes:bytes length:48 atIndex:3];
        [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    });
    CHECK(at(t, 32, 8) == 0xffff0000, "%08x", at(t, 32, 8));
    CHECK(at(t, 32, 56) == 0xff0000ff, "%08x", at(t, 32, 56));
}

int main(int argc, char **argv) {
    @autoreleasepool {
        setbuf(stdout, NULL);
        if (argc < 2) return 2;
        NSBundle *b = [NSBundle bundleWithPath:@(argv[1])];
        NSError *e = nil;
        if (![b loadAndReturnError:&e]) return printf("not loaded: %s\n", e.description.UTF8String), 1;
        dev = (id<MTLDevice>)[[b.principalClass alloc] initWithAcceleratorPort:IOServiceGetMatchingService(0, IOServiceMatching("MalumAccelerator"))];
        if (!dev) return puts("no device"), 1;
        printf("%s, %s\n", dev.name.UTF8String, class_getImageName([b principalClass]) ?: "?");
        queue = [dev newCommandQueue];
        lib = [dev newLibraryWithSource:kSource options:nil error:&e];
        if (!lib || !queue) return printf("no library: %s\n", e.description.UTF8String), 1;
        if (argc > 2) {
            frame_time(2048, 1384, NO), frame_time(2048, 1384, YES);
            static const NSUInteger sizes[][2] = {{32, 32}, {128, 128}, {512, 512}, {1280, 800}, {2560, 1600}};
            sparse(2560, 1600, MTLPixelFormatBGRA8Unorm, 3); sparse(2560, 1600, MTLPixelFormatBGRA8Unorm, 33);
            sparse(2560, 1600, MTLPixelFormatRGBA16Float, 33); sparse(1280, 800, MTLPixelFormatBGRA8Unorm, 33);
            for (int i = 0; i < 5; ++i) chain(sizes[i][0], sizes[i][1], 60, 0, YES);
            return bad != 0;
        }
        four_samples(256, 200); four_samples(70, 45);
        fresh_samples(256, 200); fresh_samples(90, 61);
        kept_samples(256, 200, NO); kept_samples(90, 61, NO); kept_samples(256, 200, YES); kept_samples(1024, 700, YES);
        mask(NO, 64, 64, 1); mask(NO, 200, 120, 1); mask(YES, 64, 64, 1); mask(YES, 200, 120, 1); mask(NO, 128, 128, 4);
        depth();
        depth_range();
        whole_numbers(NO); whole_numbers(YES);
        depth_and_stencil(16, 16); depth_and_stencil(200, 120);
        small_kernel();
        read_and_write(256, 64); read_and_write(37, 21);
        array(); cube();
        reads_target(200, 120); reads_target(1280, 800);
        chain(200, 120, 70, 0, NO); chain(200, 120, 70, 0, YES); chain(64, 64, 70, 9, YES); chain(1280, 800, 30, 0, YES);
        puts(bad ? "FAILED" : "ALL PASS");
    }
    return bad != 0;
}
