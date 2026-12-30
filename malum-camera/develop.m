#import "develop.h"
#import <Foundation/Foundation.h>

/* Two passes. "steady" turns the frame upright and averages it with those before it, except where something moved: there the difference, averaged over
 * the neighbours of the same colour, is larger than noise explains. "develop" makes colours and writes two pixels at once. */
static NSString *const kSource = @"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct Settings { float red, blue, brightness, noise; uint fresh; };\n"
"constant int W = 1280, H = 720;\n"
"constant float kBlack = 16.0, kSteps = 64.0;\n"
"static float raw_at(device const uchar *raw, int x, int y) {\n"
"    x = W - 1 - clamp(x, 0, W - 1); y = H - 1 - clamp(y, 0, H - 1);\n"
"    device const uchar *four = raw + y * (W / 4 * 5) + x / 4 * 5;\n"
"    return float(uint(four[x & 3]) << 2 | (uint(four[4]) >> (2 * (x & 3)) & 3u));\n"
"}\n"
"kernel void steady(device const uchar *raw [[buffer(0)]], device ushort *kept [[buffer(1)]], device const ushort *before [[buffer(2)]],\n"
"                   constant Settings &s [[buffer(3)]], uint2 at [[thread_position_in_grid]]) {\n"
"    int x = int(at.x), y = int(at.y), i = y * W + x;\n"
"    float now = raw_at(raw, x, y), result = now;\n"
"    if (s.fresh == 0u && x >= 2 && y >= 2 && x < W - 2 && y < H - 2) {\n"
"        float moved = 0.0, level = 0.0;\n"
"        for (int dy = -2; dy <= 2; dy += 2)\n"
"            for (int dx = -2; dx <= 2; dx += 2) {\n"
"                float old = float(before[i + dy * W + dx]) / kSteps;\n"
"                moved += raw_at(raw, x + dx, y + dy) - old; level += old;\n"
"            }\n"
"        moved = fabs(moved) / 9.0; level = max(level / 9.0 - kBlack, 0.0);\n"
"        float expected = sqrt(s.noise * s.noise + level * s.noise * 0.35) / 3.0;\n"
"        float weight = mix(0.2, 1.0, smoothstep(2.0, 4.0, moved / expected));\n"
"        result = mix(float(before[i]) / kSteps, now, weight);\n"
"    }\n"
"    kept[i] = ushort(clamp(result * kSteps + 0.5, 0.0, 65535.0));\n"
"}\n"
"static float k(device const ushort *p, int x, int y) {\n"
"    if (x < 0) x += 2; if (y < 0) y += 2; if (x >= W) x -= 2; if (y >= H) y -= 2;\n"
"    return float(p[y * W + x]) / kSteps - kBlack;\n"
"}\n"
"static float3 colour(device const ushort *p, int x, int y, constant Settings &s) {\n"
"    float here = k(p, x, y), cross = (k(p, x - 1, y) + k(p, x + 1, y) + k(p, x, y - 1) + k(p, x, y + 1)) * 0.25;\n"
"    float corners = (k(p, x - 1, y - 1) + k(p, x + 1, y - 1) + k(p, x - 1, y + 1) + k(p, x + 1, y + 1)) * 0.25;\n"
"    float sides = (k(p, x - 1, y) + k(p, x + 1, y)) * 0.5, ends = (k(p, x, y - 1) + k(p, x, y + 1)) * 0.5;\n"
"    bool odd_x = (x & 1) != 0, odd_y = (y & 1) != 0;\n"
"    float3 c = !odd_x && !odd_y ? float3(here, cross, corners) : odd_x && odd_y ? float3(corners, cross, here)\n"
"             : odd_x ? float3(sides, here, ends) : float3(ends, here, sides);\n"
"    c = max(c * float3(s.red, 1.0, s.blue) * (s.brightness / (1023.0 - kBlack)), 0.0);\n"
"    c = c / (1.0 + max(c - 0.8, 0.0));\n"
"    c = min(c, 1.0);\n"
"    return select(1.099 * pow(c, float3(0.45)) - 0.099, 4.5 * c, c < 0.018);\n"
"}\n"
"kernel void develop(device const ushort *p [[buffer(0)]], device uint *out [[buffer(1)]], constant Settings &s [[buffer(2)]],\n"
"                    uint2 at [[thread_position_in_grid]]) {\n"
"    int x = int(at.x) * 2, y = int(at.y);\n"
"    float3 a = colour(p, x, y, s), b = colour(p, x + 1, y, s), both = (a + b) * 0.5;\n"
"    float3 kY = float3(0.2126, 0.7152, 0.0722);\n"
"    float ya = dot(a, kY), yb = dot(b, kY), yc = dot(both, kY);\n"
"    uint cb = uint(clamp(128.5 + 224.0 * (both.b - yc) / 1.8556, 16.0, 240.0)), cr = uint(clamp(128.5 + 224.0 * (both.r - yc) / 1.5748, 16.0, 240.0));\n"
"    out[y * (W / 2) + int(at.x)] = cb | uint(16.5 + 219.0 * ya) << 8 | cr << 16 | uint(16.5 + 219.0 * yb) << 24;\n"
"}\n";

@implementation Developer {
    id<MTLCommandQueue> _queue;
    id<MTLComputePipelineState> _steady, _develop;
    id<MTLBuffer> _kept[2];
    unsigned _newest;
}
- (instancetype)initWithDevice:(id<MTLDevice>)device error:(NSError **)error {
    if (!(self = [super init])) return nil;
    id<MTLLibrary> library = [device newLibraryWithSource:kSource options:nil error:error];
    id<MTLFunction> steady = [library newFunctionWithName:@"steady"], develop = [library newFunctionWithName:@"develop"];
    if (!steady || !develop) return nil;
    _steady = [device newComputePipelineStateWithFunction:steady error:error];
    _develop = _steady ? [device newComputePipelineStateWithFunction:develop error:error] : nil;
    _queue = [device newCommandQueue];
    for (int i = 0; i < 2; ++i)
        _kept[i] = [device newBufferWithLength:kDevelopWidth * kDevelopHeight * 2 options:MTLResourceStorageModeShared];
    return _develop && _queue && _kept[0] && _kept[1] ? self : nil;
}
- (const uint16_t *)steady { return _kept[_newest].contents; }
- (NSError *)develop:(id<MTLBuffer>)raw into:(id<MTLBuffer>)out with:(struct develop_settings)settings {
    const unsigned before = _newest, now = 1 - _newest;
    id<MTLCommandBuffer> work = [_queue commandBuffer];
    id<MTLComputeCommandEncoder> pass = [work computeCommandEncoder];
    [pass setComputePipelineState:_steady];
    [pass setBuffer:raw offset:0 atIndex:0];
    [pass setBuffer:_kept[now] offset:0 atIndex:1];
    [pass setBuffer:_kept[before] offset:0 atIndex:2];
    [pass setBytes:&settings length:sizeof(settings) atIndex:3];
    [pass dispatchThreadgroups:MTLSizeMake(kDevelopWidth / 16, kDevelopHeight / 16, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
    [pass endEncoding];
    pass = [work computeCommandEncoder];
    [pass setComputePipelineState:_develop];
    [pass setBuffer:_kept[now] offset:0 atIndex:0];
    [pass setBuffer:out offset:0 atIndex:1];
    [pass setBytes:&settings length:sizeof(settings) atIndex:2];
    [pass dispatchThreadgroups:MTLSizeMake(kDevelopWidth / 2 / 16, kDevelopHeight / 16, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
    [pass endEncoding];
    [work commit];
    [work waitUntilCompleted];
    if (work.status != MTLCommandBufferStatusCompleted) return work.error ?: [NSError errorWithDomain:@"malum.camera" code:1 userInfo:nil];
    _newest = now;
    return nil;
}
@end
