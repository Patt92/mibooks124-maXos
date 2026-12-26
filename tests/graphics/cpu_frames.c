// Whole frames through the plug-in's CPU rasterizer, compared pixel by pixel with an integer reference.
// rv_cpu.inc is the rv_raster_tri section of MalumV3DMetal.m, extracted by tests/test_metal_raster.py.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rv_cpu.inc"

enum { FRAME_WIDTH = 1920, FRAME_HEIGHT = 1080 };
enum { FRAME_TILE_W = 960, FRAME_TILE_H = 420, FRAME_MASK_W = 640, FRAME_MASK_H = 112, FRAME_FRAMES = 12 };
static uint32_t tile[FRAME_TILE_H][FRAME_TILE_W];
static uint8_t mask[FRAME_MASK_H][FRAME_MASK_W];

// A tiled blue background, a translucent moving red panel and A8 text CPU 01..12.
// All three are rendered as triangle pairs, not written directly into the target.
static void frame_inputs(unsigned frame) {
    static const uint8_t glyphs[][7] = {
        {14, 17, 19, 21, 25, 17, 14}, {4, 12, 4, 4, 4, 4, 14},      {14, 17, 1, 2, 4, 8, 31},
        {30, 1, 1, 14, 1, 1, 30},     {2, 6, 10, 18, 31, 2, 2},     {31, 16, 16, 30, 1, 1, 30},
        {14, 16, 16, 30, 17, 17, 14}, {31, 1, 2, 4, 8, 8, 8},       {14, 17, 17, 14, 17, 17, 14},
        {14, 17, 17, 15, 1, 1, 14},   {15, 16, 16, 16, 16, 16, 15}, {30, 17, 17, 30, 16, 16, 16},
        {17, 17, 17, 17, 17, 17, 14}};
    unsigned text[] = {10, 11, 12, (frame + 1) / 10, (frame + 1) % 10};
    memset(mask, 0, sizeof mask);
    for (unsigned i = 0; i < 5; i++) {
        unsigned start = 32 + 112 * i + (i >= 3 ? 48 : 0);
        for (unsigned y = 0; y < FRAME_MASK_H; y++)
            for (unsigned x = 0; x < 80; x++)
                if (glyphs[text[i]][y / 16] & (16u >> (x / 16))) mask[y][start + x] = 255;
    }
    if (!frame)
        for (unsigned y = 0; y < FRAME_TILE_H; y++)
            for (unsigned x = 0; x < FRAME_TILE_W; x++)
                tile[y][x] = ((x / 60 + y / 60) & 1) ? 0xff2054b6u : 0xff128fadu;
}

static void frame_quad(RvRaster *r, float x, float y, float w, float h, float red, float green, float blue,
                    float alpha) {
    RvVert a = {.x = x, .y = y, .r = red, .g = green, .b = blue, .a = alpha}, b = a, c = a, d = a;
    b.x = c.x = x + w;
    d.y = c.y = y + h;
    b.u0 = c.u0 = w;
    c.v0 = d.v0 = h;
    rv_raster_tri(r, &a, &b, &c);
    rv_raster_tri(r, &a, &c, &d);
}

static bool frame_raster(uint8_t *base, size_t pitch, size_t length, unsigned frame) {
    if (!base || ((uintptr_t)base & 3) || frame >= FRAME_FRAMES || pitch < FRAME_WIDTH * 4 || pitch > 16384 ||
        pitch % 4 || length < FRAME_HEIGHT * pitch)
        return false;
    // Use the plug-in's Float2 vertex decoder for the moving panel origin.
    const float xy[2] = {220.0f + 100.0f * frame, 460.0f};
    const uint8_t *vertex = (const uint8_t *)xy;
    float pos[4];
    if (!rv_fetch_attr(vertex, vertex + sizeof xy, 29, pos)) return false;
    RvRaster r = {.dst = base,
                  .dstPitch = pitch,
                  .dstLen = length,
                  .dstW = FRAME_WIDTH,
                  .dstH = FRAME_HEIGHT,
                  .dstPf = 80,
                  .clipX1 = FRAME_WIDTH,
                  .clipY1 = FRAME_HEIGHT,
                  .fs = RV_FS_COLOR,
                  .wmask = 15};
    frame_quad(&r, 0, 0, FRAME_WIDTH, FRAME_HEIGHT, 8.f / 256, 24.f / 256, 45.f / 256, 1);
    r.fs = RV_FS_TEX;
    r.hasT0 = 1;
    r.t0 = (RvTex){.base = (const uint8_t *)tile,
                   .pitch = sizeof tile[0],
                   .len = sizeof tile,
                   .w = FRAME_TILE_W,
                   .h = FRAME_TILE_H,
                   .pf = 80};
    frame_quad(&r, 480, 390, FRAME_TILE_W, FRAME_TILE_H, 1, 1, 1, 1);
    r.clipX0 = 320;
    r.clipX1 = 1600;
    r.fs = RV_FS_COLOR;
    r.hasT0 = 0;
    r.blendOn = 1;
    r.sRGB = r.sA = 1;
    r.dRGB = r.dA = 5;
    frame_quad(&r, pos[0], pos[1], 380, 280, 0.5f, 0, 0, 0.5f);
    r.fs = RV_FS_TEX_ALPHA;
    r.hasT0 = 1;
    r.t0 = (RvTex){.base = (const uint8_t *)mask,
                   .pitch = FRAME_MASK_W,
                   .len = sizeof mask,
                   .w = FRAME_MASK_W,
                   .h = FRAME_MASK_H,
                   .pf = 1,
                   .alphaOnly = 1};
    frame_quad(&r, 640, 170, FRAME_MASK_W, FRAME_MASK_H, 1, 1, 1, 1);
    return true;
}

// Independent, integer reference for every active BGRA pixel, including the
// shared diagonal of both triangles. Padding is not part of the image.
static unsigned frame_diff(const uint8_t *base, size_t pitch, unsigned frame) {
    const unsigned left = 220 + 100 * frame;
    unsigned errors = 0;
    for (unsigned y = 0; y < FRAME_HEIGHT; y++) {
        const uint32_t *row = (const uint32_t *)(base + y * pitch);
        for (unsigned x = 0; x < FRAME_WIDTH; x++) {
            uint32_t color = 0xff08182d;
            if (x >= 480 && x < 1440 && y >= 390 && y < 810) color = tile[y - 390][x - 480];
            if (x >= 320 && x < 1600 && x >= left && x < left + 380 && y >= 460 && y < 740) {
                uint32_t result = 0xff800000;
                for (unsigned n = 0; n < 24; n += 8)
                    result += ((((color >> n) & 255) * 127 + 127) / 255) << n;
                color = result;
            }
            if (x >= 640 && x < 1280 && y >= 170 && y < 282 && mask[y - 170][x - 640]) color = 0xffffffff;
            if (row[x] != color) ++errors;
        }
    }
    return errors;
}

#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                       \
            abort();                                                                                         \
        }                                                                                                    \
    } while (0)

int main(void) {
    enum { stride = FRAME_WIDTH + 4 };
    static uint32_t rows[FRAME_HEIGHT][stride];
    uint8_t *base = (uint8_t *)rows;
    size_t pitch = sizeof rows[0], length = sizeof rows;
    memset(rows, 0x55, length);
    CHECK(!frame_raster(base, pitch, length - 1, 0));
    CHECK(!frame_raster(base, pitch, length, FRAME_FRAMES));
    CHECK(!frame_raster(base, 0, length, 0));
    CHECK(!frame_raster(base + 1, pitch, length, 0));
    for (unsigned i = 0; i < FRAME_FRAMES; i++) {
        frame_inputs(i);
        CHECK(frame_raster(base, pitch, length, i));
        CHECK(frame_diff(base, pitch, i) == 0);
        CHECK(rows[0][0] == 0xff08182d && rows[170][688] == 0xffffffff);
        CHECK(rows[390][480] == 0xff128fad && rows[390][540] == 0xff2054b6);
        for (unsigned y = 0; y < FRAME_HEIGHT; y++)
            for (unsigned x = FRAME_WIDTH; x < stride; x++)
                CHECK(rows[y][x] == 0x55555555);
        rows[500][700] ^= 0x010000;
        CHECK(frame_diff(base, pitch, i) == 1);
    }
    puts("12 CPU frames OK, including padded rows and deliberate one-pixel errors");
}
