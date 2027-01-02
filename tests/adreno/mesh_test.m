/* mesh_test: object and mesh functions on the GPU, with the pixels they make. Runs on the device; with MFCPU_LOG=- the driver says on stderr where each
 * function ran. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

static int fails;
#define CHECK(c, ...) do { printf((c) ? "ok   " : "FAIL "); printf(__VA_ARGS__); puts(""); fails += !(c); } while (0)

static NSString *const kSource = @"#include <metal_stdlib>\n"
"using namespace metal;\n"
/* a geometry shader as MoltenVK makes one: the object function fetches a triangle, the mesh function passes it on */
"struct Draw { long indices; uint stride; };\n"
"struct Corner { float4 at; uint more[4][4]; };\n"
"struct Triangle { uint id; uint pad[3]; Corner corner[3]; };\n"
"[[object]] void fetch(object_data Triangle &out [[payload]], mesh_grid_properties grid, constant Draw *draw [[buffer(3)]], device const uchar *in [[buffer(5)]],\n"
"                      constant float &shift [[buffer(0)]], uint3 at [[thread_position_in_grid]], uint3 size [[threadgroups_per_grid]]) {\n"
"    out.id = at.y * size.x + at.x;\n"
"    for (int i = 0; i < 3; ++i) {\n"
"        const uint v = ((constant ushort *)draw->indices)[at.x * 3 + i];\n"
"        if (v == 0xffff) return;\n"
"        out.corner[i].at = float4(*(device const packed_float2 *)(in + v * draw->stride), 0.5, 1) + float4(0, at.y * shift, 0, 0);\n"
"        out.corner[i].more[1][0] = as_type<uint>(float(v));\n"
"    }\n"
"    grid.set_threadgroups_per_grid(uint3(1, 1, 1));\n"
"}\n"
"struct V { float4 at [[position]]; float v; };\n"
"struct P { float green [[flat]]; uint id [[primitive_id]]; };\n"
"using Out = metal::mesh<V, P, 3, 1, topology::triangle>;\n"
"struct Stream { thread Out &out; thread V &v; int n = 0; Stream(thread Out &o, thread V &w) : out(o), v(w) {} void emit() { out.set_vertex(n, v); out.set_index(n, n); ++n; } };\n"
"[[mesh]] void pass(Out out, const object_data Triangle &in [[payload]], constant float &green [[buffer(0)]]) {\n"
"    V v; Stream s(out, v);\n"
"    for (int i = 0; i < 3; ++i) { v.at = in.corner[(i + 1) % 3].at; v.v = as_type<float>(in.corner[(i + 1) % 3].more[1][0]); s.emit(); }\n"
"    out.set_primitive(0, {green, in.id}); out.set_primitive_count(1);\n"
"}\n"
"struct F { float4 at [[position]]; float v; float green [[flat]]; uint id [[primitive_id]]; };\n"
"fragment float4 show(F in [[stage_in]]) { return float4(in.id + 1, in.green, 0, 1); }\n"
/* several mesh threadgroups for each object threadgroup, quads, culled and missing primitives, clip distances, textures in the mesh function */
"struct Row { float y; };\n"
"[[object, max_total_threadgroups_per_mesh_grid(8)]] void rows(object_data Row &out [[payload]], mesh_grid_properties grid, uint3 at [[threadgroup_position_in_grid]]) {\n"
"    out.y = at.x; grid.set_threadgroups_per_grid(uint3(at.x + 1, 1, 1));\n"
"}\n"
"struct CV { float4 at [[position]]; float clip [[clip_distance]] [1]; half2 c; };\n"
"struct CP { uint n [[flat]]; bool gone [[primitive_culled]]; };\n"
"[[mesh]] void cells(metal::mesh<CV, CP, 4, 6, topology::triangle> out, const object_data Row &row [[payload]], uint3 at [[threadgroup_position_in_grid]],\n"
"                    uint3 size [[threadgroups_per_grid]], texture2d<float> colours [[texture(0)]], constant float &cell [[buffer(0)]]) {\n"
"    for (uint i = 0; i < 4; ++i) {\n"
"        const float2 p = float2(at.x + (i & 1), row.y + (i >> 1)) * cell - 1;\n"
"        CV v; v.at = float4(p, 0, 1); v.clip[0] = p.x < 0.5 ? 1 : -1; v.c = half2(colours.read(uint2(at.x, row.y)).xy); out.set_vertex(i, v);\n"
"    }\n"
"    out.set_indices(0, uchar4(0, 1, 2, 2)); out.set_indices(4, uchar2(1, 3));\n"
"    out.set_primitive(0, {size.x, false}); out.set_primitive(1, {size.x, at.x == 1}); out.set_primitive_count(2);\n"
"}\n"
"struct CF { float4 at [[position]]; half2 c; uint n [[flat]]; };\n"
"fragment float4 cell_colour(CF in [[stage_in]]) { return float4(float2(in.c), in.n, 1); }\n"
"struct PV { float4 at [[position]]; float size [[point_size]]; };\n"
"[[mesh]] void dots(metal::mesh<PV, void, 1, 1, topology::point> out, uint3 at [[threadgroup_position_in_grid]]) {\n"
"    out.set_vertex(0, {float4(at.x * 0.5 - 0.75, at.y * 0.5 - 0.75, 0, 1), 4}); out.set_index(0, 0); out.set_primitive_count(at.x != 2);\n"
"}\n"
"fragment float4 white() { return 1; }\n"
"struct WP { uint view [[viewport_array_index]]; };\n"
"[[mesh]] void views(metal::mesh<V, WP, 3, 1, topology::triangle> out) { out.set_primitive(0, {1}); out.set_primitive_count(1); }\n"
"vertex float4 plain(uint i [[vertex_id]], constant packed_float2 *p [[buffer(0)]]) { return float4(p[i], 0, 1); }\n";

enum { SIDE = 32 };

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        NSError *error = nil;
        MTLCompileOptions *options = [MTLCompileOptions new];
        options.languageVersion = MTLLanguageVersion3_2;
        id<MTLLibrary> lib = [dev newLibraryWithSource:kSource options:options error:&error];
        if (!lib) return printf("FAIL %s\n", error.description.UTF8String), 1;
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        id<MTLRenderPipelineState> (^make)(NSString *, NSString *, NSString *) = ^(NSString *object, NSString *mesh, NSString *fragment) {
            MTLMeshRenderPipelineDescriptor *d = [MTLMeshRenderPipelineDescriptor new];
            if (object) d.objectFunction = [lib newFunctionWithName:object];
            d.meshFunction = [lib newFunctionWithName:mesh];
            d.fragmentFunction = [lib newFunctionWithName:fragment];
            d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
            NSError *why = nil;
            id<MTLRenderPipelineState> p = [dev newRenderPipelineStateWithMeshDescriptor:d options:0 reflection:nil error:&why];
            printf("     %s: %s\n", mesh.UTF8String, p ? "made" : why.localizedDescription.UTF8String);
            return p;
        };
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float width:SIDE height:SIDE mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        id<MTLTexture> target = [dev newTextureWithDescriptor:td];
        static float pixels[SIDE][SIDE][4];
        float (*shown)[SIDE][4] = pixels;
        MTLCommandBufferStatus (^draw)(void (^)(id<MTLRenderCommandEncoder>)) = ^(void (^body)(id<MTLRenderCommandEncoder>)) {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
            pass.colorAttachments[0].texture = target, pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> work = [queue commandBuffer];
            id<MTLRenderCommandEncoder> e = [work renderCommandEncoderWithDescriptor:pass];
            body(e);
            [e endEncoding];
            [work commit];
            [work waitUntilCompleted];
            [target getBytes:shown bytesPerRow:sizeof(pixels[0]) fromRegion:MTLRegionMake2D(0, 0, SIDE, SIDE) mipmapLevel:0];
            return work.status;
        };
        const MTLSize one = MTLSizeMake(1, 1, 1);

        /* two triangles side by side and one with an index that ends it, two instances */
        id<MTLRenderPipelineState> pass = make(@"fetch", @"pass", @"show");
        const float corners[][2] = {{-1, 0}, {0, 0}, {-1, -1}, {0, -1}, {1, 0}, {1, -1}};
        const uint16_t order[] = {0, 1, 2, 1, 0xffff, 3, 1, 4, 3, 4, 5, 3};
        id<MTLBuffer> at = [dev newBufferWithBytes:corners length:sizeof(corners) options:0], indices = [dev newBufferWithBytes:order length:sizeof(order) options:0];
        CHECK(pass != nil, "object and mesh pipeline");
        if (pass) {
            const MTLCommandBufferStatus s = draw(^(id<MTLRenderCommandEncoder> e) {
                const struct { uint64_t indices; uint32_t stride, pad; } d = {indices.gpuAddress, 8, 0};
                const float shift = 1, green = 0.25f;
                [e setRenderPipelineState:pass];
                [e useResource:indices usage:MTLResourceUsageRead stages:MTLRenderStageObject];
                [e setObjectBytes:&d length:sizeof(d) atIndex:3];
                [e setObjectBuffer:at offset:0 atIndex:5];
                [e setObjectBytes:&shift length:4 atIndex:0];
                [e setMeshBytes:&green length:4 atIndex:0];
                [e drawMeshThreadgroups:MTLSizeMake(4, 2, 1) threadsPerObjectThreadgroup:one threadsPerMeshThreadgroup:one];
            });
            /* pixel (x, y): the primitive there, 0 for none; row 0 is the top, where instance 1 is */
            const struct { int x, y; float id; } want[] = {{2, 2, 5}, {13, 13, 0}, {18, 2, 7}, {30, 13, 8}, {2, 18, 1}, {13, 29, 0}, {18, 18, 3}, {30, 29, 4}};
            CHECK(s == MTLCommandBufferStatusCompleted, "drawn");
            for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]); ++i) {
                const float *p = shown[want[i].y][want[i].x];
                CHECK(p[0] == want[i].id && p[1] == (want[i].id ? 0.25f : 0), "primitive at %d %d: %g, %g", want[i].x, want[i].y, p[0], p[1]);
            }
        }

        /* row y has y + 1 cells of 8 pixels; the second triangle of cell 1 is culled, cell 3 is clipped away */
        id<MTLRenderPipelineState> cells = make(@"rows", @"cells", @"cell_colour");
        td.width = td.height = 4, td.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> colours = [dev newTextureWithDescriptor:td];
        float colour[4][4][4];
        for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) colour[y][x][0] = (x + 1) * 0.125f, colour[y][x][1] = (y + 1) * 0.125f;
        [colours replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:colour bytesPerRow:sizeof(colour[0])];
        CHECK(cells != nil && cells.maxTotalThreadgroupsPerMeshGrid == 8, "several mesh threadgroups for each object threadgroup");
        if (cells) {
            const MTLCommandBufferStatus s = draw(^(id<MTLRenderCommandEncoder> e) {
                const float cell = 0.5f;
                [e setRenderPipelineState:cells];
                [e setMeshTexture:colours atIndex:0];
                [e setMeshBytes:&cell length:4 atIndex:0];
                [e drawMeshThreadgroups:MTLSizeMake(4, 1, 1) threadsPerObjectThreadgroup:one threadsPerMeshThreadgroup:one];
            });
            int wrong = 0;
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x)
                    for (int half = 0; half < 2; ++half) {
                        const float *p = shown[SIDE - 1 - (y * 8 + (half ? 6 : 1))][x * 8 + (half ? 6 : 1)];
                        const int lit = x <= y && x < 3 && !(x >= 1 && half); /* cell 2 is clipped in its middle */
                        const int good = lit ? p[0] == (x + 1) * 0.125f && p[1] == (y + 1) * 0.125f && p[2] == y + 1 : p[0] == 0;
                        if (!good) printf("     cell %d %d half %d: %g %g %g %g\n", x, y, half, p[0], p[1], p[2], p[3]);
                        wrong += !good;
                    }
            CHECK(s == MTLCommandBufferStatusCompleted && !wrong, "%d of 32 half cells wrong", wrong);
        }

        /* no object function, points; then a vertex pipeline with the bindings it had */
        id<MTLRenderPipelineState> dots = make(nil, @"dots", @"white");
        MTLRenderPipelineDescriptor *v = [MTLRenderPipelineDescriptor new];
        v.vertexFunction = [lib newFunctionWithName:@"plain"], v.fragmentFunction = [lib newFunctionWithName:@"white"];
        v.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
        id<MTLRenderPipelineState> plain = [dev newRenderPipelineStateWithDescriptor:v error:&error];
        CHECK(dots && plain, "points without an object function");
        if (dots && plain) {
            const MTLCommandBufferStatus s = draw(^(id<MTLRenderCommandEncoder> e) {
                [e setVertexBuffer:at offset:3 * 8 atIndex:0]; /* the triangle at the lower right */
                [e setRenderPipelineState:dots];
                [e drawMeshThreadgroups:MTLSizeMake(4, 4, 1) threadsPerObjectThreadgroup:one threadsPerMeshThreadgroup:one];
                [e setRenderPipelineState:plain];
                [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            });
            int lit = 0;
            for (int y = 0; y < SIDE / 2; ++y) for (int x = 0; x < SIDE; ++x) lit += shown[y][x][0] == 1;
            CHECK(s == MTLCommandBufferStatusCompleted && lit == 2 * 3 * 16, "%d pixels of points in the upper half", lit);
            CHECK(shown[30][30][0] == 1 && shown[18][18][0] == 0, "the vertex pipeline kept its buffer");
        }

        CHECK(!make(nil, @"views", @"white"), "viewport index refused");
        if (dots) {
            const MTLCommandBufferStatus s = draw(^(id<MTLRenderCommandEncoder> e) {
                [e setRenderPipelineState:dots];
                [e drawMeshThreadgroups:one threadsPerObjectThreadgroup:one threadsPerMeshThreadgroup:MTLSizeMake(2, 1, 1)];
            });
            CHECK(s == MTLCommandBufferStatusError, "two threads in a threadgroup refused");
        }
        puts(fails ? "FAILED" : "PASSED");
        return fails != 0;
    }
}
