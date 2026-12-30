#pragma once
/* /dev/malum-camera, for bring-up (root, only with malum_camera=1): takes one raw frame; read() then gives the memory it went to. C, for programs too. */

#include <stdint.h>

enum { MALUM_CAMERA_COUNTING = 1, MALUM_CAMERA_ALTERNATING = 2, /* the decoder's own generator: bytes counting up, or 0x55 and 0xaa */
       MALUM_CAMERA_SENSOR_PATTERN = 3, MALUM_CAMERA_PICTURE = 4 };
struct malum_camera_capture {
    uint32_t source;
    uint32_t exposure; /* 3, 4: lines of 1/73728 s, 4 to 4911; from 1533 on fewer pictures a second */
    uint32_t gain;     /* 3, 4: step, 0 to 16, about 1 to 16 times */
    uint32_t width, height; /* out; 10 bits per pixel, four pixels in five bytes */
    uint32_t stage;         /* out: 0 a frame was written, else the step that failed */
    uint32_t reason;        /* out: of that step */
    uint32_t version;       /* out: the writer's */
    uint32_t writer[2], bus[2]; /* out: status registers when it ended */
    uint32_t receiver, path;
    uint32_t fault, syndrome; /* out: an access the SMMU refused; fault 0: none */
    uint64_t address;
};
#define MALUM_CAMERA_CAPTURE (0xc0004300u | (uint32_t)sizeof(struct malum_camera_capture) << 16 | 1u) /* _IOWR('C', 1, ...) */
