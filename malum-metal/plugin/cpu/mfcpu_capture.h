/* mfcpu_capture.h - diagnostics: one recorded draw with everything it reads, in a file that tests/adreno/replay.c draws again on the device.
 * The structures are written as they are in memory, so the program that reads a file has to come from the same sources. */
#ifndef MFCPU_CAPTURE_H
#define MFCPU_CAPTURE_H

#include "mfcpu_render.h"

struct mfcpu_capture_head {
    char magic[8]; /* "MFDRAW01" */
    uint32_t objects;
    uint32_t has_vs_constants, has_fs_constants;
    uint32_t vs_name, fs_name; /* bytes, without a terminator */
    struct mfrp_pass_desc pass;
    struct mfrp_pipeline_desc pipeline; /* pointers mean nothing */
    struct mfcs_constants vs_constants, fs_constants;
    struct mfrp_draw_state state;
    struct mfrp_draw draw;
};
/* then: names, bitcode of both functions, the setBytes data of both stages' buffers and of the index buffer (bytes_len each), and the objects */
struct mfcpu_capture_object {
    uint32_t handle;
    uint64_t length;      /* of the object */
    uint64_t from, bytes; /* the part that follows */
};

/* start: the contents of the colour attachments before the draw. */
bool mfcpu_capture_draw(const struct mfrp_pass *pass, const struct mfcpu_recorded_draw *d, uint8_t *const start[MFRP_MAX_RTS], const char *path);

#endif
