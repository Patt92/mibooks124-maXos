/* A filled path as Skia draws it: a fan of triangles counts into the stencil buffer without writing a colour, then a rectangle paints where the count is not 0. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

enum { SIZE = 64, CORNERS = 7 };
static NSString *const SOURCE =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 p [[position]]; };\n"
    "static float4 at(constant float2 *c, uint t, uint i) { float2 p = t == 99 ? float2(i & 1, i >> 1) * 128 : i ? c[t + i] : c[0]; return float4(p / 32 - 1, 0, 1); }\n"
    "vertex V plain(uint i [[vertex_id]], constant float2 *c [[buffer(0)]]) { return {at(c, i / 3, i % 3)}; }\n"
    "vertex V cover(uint i [[vertex_id]], constant float2 *c [[buffer(0)]]) { return {at(c, 99, i)}; }\n"
    "struct P { V v[3]; };\n"
    "[[object]] void ob(object_data P &o [[payload]], mesh_grid_properties g, constant float2 *c [[buffer(0)]], constant uint &kind [[buffer(1)]], uint t [[thread_position_in_grid]]) {\n"
    "    for (uint i = 0; i < 3; i++) o.v[i].p = at(c, kind ? 99 : t, i);\n    g.set_threadgroups_per_grid(uint3(1)); }\n"
    "[[mesh]] void me(mesh<V, void, 3, 1, topology::triangle> m, const object_data P &o [[payload]]) {\n"
    "    for (uint i = 0; i < 3; i++) m.set_vertex(i, o.v[i]), m.set_index(i, i);\n    m.set_primitive_count(1); }\n"
    "fragment void nothing() {}\n"
    "fragment float4 white() { return 1; }\n";

/* an arrow to the right, concave */
static const float ARROW[CORNERS][2] = {{56, 32}, {36, 52}, {36, 38}, {8, 38}, {8, 26}, {36, 26}, {36, 12}};

static int inside(float x, float y) {
    int in = 0;
    for (int i = 0, j = CORNERS - 1; i < CORNERS; j = i++)
        if ((ARROW[i][1] > y) != (ARROW[j][1] > y) && x < (ARROW[j][0] - ARROW[i][0]) * (y - ARROW[i][1]) / (ARROW[j][1] - ARROW[i][1]) + ARROW[i][0]) in = !in;
    return in;
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:SOURCE options:nil error:&e];
        if (!lib) return printf("library: %s\n", e.description.UTF8String), 1;
        id<MTLFunction> (^fn)(NSString *) = ^(NSString *n) { return [lib newFunctionWithName:n]; };
        id<MTLCommandQueue> q = [dev newCommandQueue];
        int failed = 0;
        const MTLPixelFormat colours[] = {MTLPixelFormatR8Unorm, MTLPixelFormatRGBA8Unorm}, zs[] = {MTLPixelFormatStencil8, MTLPixelFormatDepth32Float_Stencil8};
        for (int mode = 0; mode < 96; mode++) {
            if (mode >= 64 && !(mode & 1)) continue;
            const int samples = mode & 1 ? 4 : 1, mesh = mode >> 1 & 1, empty = mode >> 2 & 1, two = mode >> 5; /* 2: the second pass only resolves, without a draw */
            const MTLPixelFormat cf = colours[mode >> 3 & 1], zf = zs[mode >> 4 & 1];
            id<MTLRenderPipelineState> pso[2];
            for (int k = 0; k < 2; k++) {
                id d = mesh ? (id)[MTLMeshRenderPipelineDescriptor new] : (id)[MTLRenderPipelineDescriptor new];
                if (mesh) [d setObjectFunction:fn(@"ob")], [d setMeshFunction:fn(@"me")];
                else [d setVertexFunction:fn(k ? @"cover" : @"plain")];
                [d setFragmentFunction:k ? fn(@"white") : empty ? fn(@"nothing") : nil];
                MTLRenderPipelineColorAttachmentDescriptor *c = [d colorAttachments][0];
                c.pixelFormat = cf;
                c.writeMask = k ? MTLColorWriteMaskAll : MTLColorWriteMaskNone;
                [d setRasterSampleCount:samples];
                [d setStencilAttachmentPixelFormat:zf];
                if (zf != MTLPixelFormatStencil8) [d setDepthAttachmentPixelFormat:zf];
                pso[k] = mesh ? [dev newRenderPipelineStateWithMeshDescriptor:d options:0 reflection:nil error:&e] : [dev newRenderPipelineStateWithDescriptor:d error:&e];
                if (!pso[k]) return printf("pipeline: %s\n", e.description.UTF8String), 1;
            }
            id<MTLDepthStencilState> ds[2];
            for (int k = 0; k < 2; k++) {
                MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
                d.frontFaceStencil.stencilCompareFunction = d.backFaceStencil.stencilCompareFunction = k ? MTLCompareFunctionNotEqual : MTLCompareFunctionAlways;
                d.frontFaceStencil.depthStencilPassOperation = k ? MTLStencilOperationZero : MTLStencilOperationIncrementWrap;
                d.backFaceStencil.depthStencilPassOperation = k ? MTLStencilOperationZero : MTLStencilOperationDecrementWrap;
                ds[k] = [dev newDepthStencilStateWithDescriptor:d];
            }
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:cf width:SIZE height:SIZE mipmapped:NO];
            td.usage = MTLTextureUsageRenderTarget;
            id<MTLTexture> out = [dev newTextureWithDescriptor:td], ms = out;
            if (samples > 1) td.textureType = MTLTextureType2DMultisample, td.sampleCount = samples, td.storageMode = MTLStorageModePrivate, ms = [dev newTextureWithDescriptor:td];
            td.pixelFormat = zf, td.storageMode = MTLStorageModePrivate;
            id<MTLTexture> st = [dev newTextureWithDescriptor:td];
            id<MTLCommandBuffer> cb = [q commandBuffer];
            const int last = two != 0;
            for (int part = 0; part <= last; part++) { /* in one pass, or the stencil kept between two */
                MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor new];
                pd.colorAttachments[0].texture = ms;
                pd.colorAttachments[0].loadAction = part ? MTLLoadActionLoad : MTLLoadActionClear;
                pd.colorAttachments[0].storeAction = part < last ? MTLStoreActionStore : samples > 1 ? MTLStoreActionMultisampleResolve : MTLStoreActionStore;
                if (samples > 1 && part == last) pd.colorAttachments[0].resolveTexture = out;
                pd.stencilAttachment.texture = st;
                pd.stencilAttachment.loadAction = part ? MTLLoadActionLoad : MTLLoadActionClear;
                pd.stencilAttachment.storeAction = part < last ? MTLStoreActionStore : MTLStoreActionDontCare;
                if (zf != MTLPixelFormatStencil8) pd.depthAttachment.texture = st, pd.depthAttachment.loadAction = MTLLoadActionClear;
                id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:pd];
                for (int k = two == 2 ? 2 * part : part; k <= (two == 1 ? part : 1); k++) {
                    [en setRenderPipelineState:pso[k]];
                    [en setDepthStencilState:ds[k]];
                    if (mesh) {
                        uint32_t kind = k;
                        [en setObjectBytes:ARROW length:sizeof ARROW atIndex:0];
                        [en setObjectBytes:&kind length:4 atIndex:1];
                        [en drawMeshThreadgroups:MTLSizeMake(k ? 1 : CORNERS - 2, 1, 1) threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1) threadsPerMeshThreadgroup:MTLSizeMake(1, 1, 1)];
                    } else {
                        [en setVertexBytes:ARROW length:sizeof ARROW atIndex:0];
                        [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:k ? 3 : 3 * (CORNERS - 2)];
                    }
                }
                [en endEncoding];
            }
            [cb commit];
            [cb waitUntilCompleted];
            uint8_t px[SIZE][SIZE][4] = {0};
            const int bpp = cf == MTLPixelFormatR8Unorm ? 1 : 4;
            [out getBytes:px bytesPerRow:SIZE * bpp fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE) mipmapLevel:0];
            int wrong = 0, lit = 0;
            for (int y = 0; y < SIZE; y++)
                for (int x = 0; x < SIZE; x++) {
                    const int v = ((uint8_t *)px)[(y * SIZE + x) * bpp], up = SIZE - 1 - y;
                    lit += v > 127;
                    int n = 0; /* pixels on the edge may be either */
                    for (int a = 0; a < 9; a++) n += inside(x + a % 3 * 0.5f, up + a / 3 * 0.5f);
                    wrong += n == 9 ? v != 255 : n == 0 ? v != 0 : 0;
                }
            const int bad = wrong || cb.status != MTLCommandBufferStatusCompleted;
            failed += bad;
            printf("%s %d sample(s), %s, %s, format %d, stencil in %d, %s: %d wrong, %d lit%s%s\n", bad ? "FAIL" : "ok  ", samples, mesh ? "mesh" : "vertex", empty ? "empty fragment" : "no fragment", (int)cf, (int)zf,
                   two == 2 ? "a pass that only resolves" : two ? "two passes" : "one pass", wrong, lit, cb.error ? ", " : "", cb.error ? cb.error.description.UTF8String : "");
        }
        printf("%d failed\n", failed);
        return failed != 0;
    }
}
