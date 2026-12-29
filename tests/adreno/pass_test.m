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
    "fragment float4 red() { return float4(1, 0, 0, 1); }\n"
    "kernel void square(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]]) { out[i] = i * i + 1; }\n";
static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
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
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:d];
    draw(e);
    [e endEncoding];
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
enum { RED = 0xffff0000u, BLUE = 0xff0000ffu }; /* BGRA in memory */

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
        four_samples(256, 200); four_samples(70, 45);
        mask(NO, 64, 64, 1); mask(NO, 200, 120, 1); mask(YES, 64, 64, 1); mask(YES, 200, 120, 1); mask(NO, 128, 128, 4);
        depth();
        small_kernel();
        puts(bad ? "FAILED" : "ALL PASS");
    }
    return bad != 0;
}
