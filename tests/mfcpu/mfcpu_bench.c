/* mfcpu_bench - time and pixels of the CPU back end over extracted shaders, to compare two builds.
 * usage: mfcpu_bench DIR [--small]
 * Every fragment function of DIR (its closest vertex function only names the inputs) is run over a 512 x 512 target
 * with buffers and textures of a fixed pattern. Prints milliseconds and a checksum of the pixels for each. --small: one pass
 * of 2000 draws of 24 x 24 pixels with RenderBox's plane functions, as user interfaces draw them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mfcpu.h"
#include "mfcpu_render.h"
#include "mfcs.h"

uint32_t mfcpu_mem_register(void *p, size_t size, uint32_t *va);
enum { W = 512, H = 512, BYTES = 65536 };

static void *slurp(const char *dir, const char *name, size_t *size) {
    char path[1400];
    snprintf(path, sizeof(path), "%s/%s.bc", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    rewind(f);
    void *p = malloc(*size);
    if (p && fread(p, 1, *size, f) != *size) { free(p); p = NULL; }
    fclose(f);
    return p;
}
static uint64_t sum(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}
struct fill {
    struct mfrp_pass *pass;
    const struct mfrp_pipeline *pl;
    const struct mfrp_draw_state *st;
    const struct mfcpu_vertex *v;
    const uint32_t (*tri)[3];
    int failed[8];
};
static void fill_band(unsigned i, void *ctx) {
    struct fill *f = ctx;
    char err[256];
    uint64_t fragments;
    f->failed[i] = !mfcpu_draw_triangles(f->pass, f->pl, f->st, f->v, f->tri, 2, i, 8,
#ifndef BENCH_OLD
                                         &fragments,
#endif
                                         err, sizeof(err));
}
static int compare(const void *a, const void *b) { return strcmp(a, b); }

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const int small = argc > 2 && !strcmp(argv[2], "--small");
    static char names[1024][128], err[256];
    char cmd[1500];
    snprintf(cmd, sizeof(cmd), "ls '%s'", argv[1]);
    FILE *ls = popen(cmd, "r");
    int n = 0;
    while (ls && n < 1024 && fgets(names[n], sizeof(names[n]), ls)) {
        char *dot = strstr(names[n], ".bc");
        if (dot) *dot = 0, n++;
    }
    if (ls) pclose(ls);
    qsort(names, (size_t)n, sizeof(names[0]), compare);
    mfcs_init(0);
    static uint8_t data[BYTES], texels[256 * 256 * 4];
    for (int i = 0; i < BYTES / 4; i++) { const float f = i % 5 == 4 ? 0.0f : (float)(i % 7) * 0.15f; memcpy(data + 4 * i, &f, 4); }
    for (size_t i = 0; i < sizeof(texels); i++) texels[i] = (uint8_t)(i * 7 + i / 1024);
    uint8_t *img = calloc(W * H, 4);
    uint32_t va = 0, h_img = mfcpu_mem_register(img, W * H * 4, &va), h_tex = mfcpu_mem_register(texels, sizeof(texels), &va);
    uint64_t total = 0;
    int drawn = 0;
    for (int f = 0; f < n; f++) {
        const char *fn = names[f], *at = strstr(fn, "_frag");
        if (!at || (small && strcmp(fn, "plane_color_fragment"))) continue;
        int best = -1;
        size_t best_len = 0;
        for (int v = 0; v < n; v++) {
            if (!strstr(names[v], "_vert")) continue;
            size_t k = 0;
            while (fn[k] && fn[k] == names[v][k]) k++;
            if (k > best_len) best_len = k, best = v;
        }
        if (small) for (int v = 0; v < n; v++) if (!strcmp(names[v], "plane__vertex")) best = v;
        if (best < 0) continue;
        struct mfrp_pipeline_desc d = {0};
        d.vs_bitcode = slurp(argv[1], names[best], &d.vs_size);
        d.vs_name = names[best];
        d.fs_bitcode = slurp(argv[1], fn, &d.fs_size);
        d.fs_name = fn;
        d.rasterization_enabled = 1;
        d.color[0] = (struct mfrp_color_desc){.pixel_format = 80, .blend = 1, .src_rgb = 1, .dst_rgb = 5, .src_a = 1, .dst_a = 5, .write_mask = 15};
        struct mfrp_pipeline *pl = mfrp_pipeline_create(&d, err, sizeof(err));
        if (!pl) continue;
        struct mfrp_pass_desc pd = {.width = W, .height = H};
        pd.color[0] = (struct mfrp_attachment){.pixel_format = 80, .handle = h_img, .width = W, .height = H, .pitch = W * 4, .load = 1, .store = 1};
        for (size_t i = 0; i < W * H * 4; i++) img[i] = (uint8_t)(i % 4 == 3 ? 255 : 40 + i % 4 * 60);
        struct mfrp_pass *pass = mfrp_pass_begin(&pd, err, sizeof(err));
        static struct mfrp_draw_state st;
        memset(&st, 0, sizeof(st));
        st.pipeline = pl;
        for (int b = 0; b < MFCS_MAX_BUFFERS; b++) {
            st.vs.buffers[b].bytes = st.fs.buffers[b].bytes = data;
            st.vs.buffers[b].bytes_len = st.fs.buffers[b].bytes_len = small ? 256 : BYTES;
        }
        for (int t = 0; t < 4; t++) {
            st.fs.textures[t] = (struct mfcs_texture){.handle = h_tex, .width = 256, .height = 256, .pitch = 1024, .pixel_format = 80, .levels = 1};
            st.fs.samplers[t] = (struct mfcs_sampler){.valid = 1, .normalized = 1, .min_linear = 1, .mag_linear = 1};
        }
        st.depth_compare = 7;
        int ok = pass != NULL;
        static const float transform[7] = {1, 0, 0, 1, -0.5f, -0.5f, 0};
        static const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
        struct mfrp_draw dr = {.primitive = 3, .vertex_count = 6, .instance_count = 1, .indexed = 1};
        dr.index.bytes = (const void *)idx;
        dr.index.bytes_len = sizeof(idx);
        for (int i = 0; small && ok && i < 2000; i++) {
            st.vs.buffers[0].bytes = (const void *)transform;
            st.vs.buffers[0].bytes_len = sizeof(transform);
            const double vp[6] = {(i % 20) * 25, i / 20 % 20 * 25, 48, 48, 0, 1};
            memcpy(st.viewport, vp, sizeof(vp));
            ok = mfrp_draw(pass, &st, &dr, err, sizeof(err));
        }
        const double vp[6] = {0, 0, W, H, 0, 1};
        if (!small) memcpy(st.viewport, vp, sizeof(vp));
        static struct mfcpu_vertex v[4];
        for (int i = 0; i < 4; i++) {
            const float x = i & 1 ? 1.0f : -1.0f, y = i & 2 ? 1.0f : -1.0f;
            const float pos[4] = {x, y, 0.5f, 1};
            memcpy(v[i].pos, pos, sizeof(pos));
            for (unsigned k = 0; k < MFCPU_MAX_VARYING_COMPS; k++) {
                const float c = k % 4 == 0 ? (x + 1) * 0.5f : k % 4 == 1 ? (y + 1) * 0.5f : 0.3f * (x + y) + 0.5f;
                memcpy(&v[i].var[k], &c, 4);
            }
        }
        static const uint32_t tri[2][3] = {{0, 1, 2}, {2, 1, 3}};
        if (!small && ok) ok = mfcpu_pipeline_cpu(pl, err, sizeof(err));
        struct fill fill = {pass, pl, &st, v, tri, {0}};
        const uint64_t t0 = mfcpu_now_us();
        if (!small && ok) {
            mfcpu_parallel(8, &fill, fill_band);
            for (int i = 0; i < 8; i++) ok = ok && !fill.failed[i];
        }
        uint64_t us;
        ok = ok && mfrp_pass_end(pass, &us, err, sizeof(err));
        const uint64_t t1 = mfcpu_now_us() - t0;
        if (ok) total += t1, drawn++;
        printf("%-60s %8.2f ms %016llx%s\n", fn, t1 / 1000.0, (unsigned long long)sum(img, W * H * 4), ok ? "" : " FAILED");
        mfrp_pipeline_destroy(pl);
    }
    printf("total %d pipelines %.1f ms\n", drawn, total / 1000.0);
    return 0;
}
