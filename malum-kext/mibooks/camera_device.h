#pragma once
/* /dev/malum-camera, for bring-up (root, only with malum_camera=1): takes one raw frame, or one after the other. read() gives
 * the memory a single frame went to, or the frame last waited for. C, for programs too. */

#include <stdint.h>

enum { MALUM_CAMERA_COUNTING = 1, MALUM_CAMERA_ALTERNATING = 2, /* the decoder's own generator: bytes counting up, or 0x55 and 0xaa */
       MALUM_CAMERA_SENSOR_PATTERN = 3, MALUM_CAMERA_PICTURE = 4 };
struct malum_camera_capture {
    uint32_t source;
    uint32_t exposure; /* 3, 4: lines of 1/59835 s, 4 to 3985; from 1997 on less than 30 pictures a second */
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
struct malum_camera_frame {
    uint32_t ms;         /* the longest to wait, at most 1000 */
    uint32_t sequence;   /* out: number of the newest frame, from 1; 0: none came. It stays untouched until the next wait. */
    uint32_t incomplete; /* out: frames since the start without a first or last part */
    uint32_t late;       /* out: times a frame was missed */
    uint32_t bytes;      /* out */
    uint32_t period_us;  /* out: expected time between two frames */
    uint64_t time_us;    /* out: when it was complete */
};
struct malum_camera_light {
    uint32_t exposure, gain; /* as above */
};
#define MALUM_CAMERA_CALL(n, type) (0xc0004300u | (uint32_t)sizeof(type) << 16 | (n)) /* _IOWR('C', n, type) */
#define MALUM_CAMERA_START MALUM_CAMERA_CALL(2, struct malum_camera_capture) /* as capture, but goes on; only sources 3 and 4 */
#define MALUM_CAMERA_WAIT MALUM_CAMERA_CALL(3, struct malum_camera_frame)
#define MALUM_CAMERA_LIGHT MALUM_CAMERA_CALL(4, struct malum_camera_light)
#define MALUM_CAMERA_STOP 0x20004305u /* _IO('C', 5) */
#define MALUM_CAMERA_CAPTURE MALUM_CAMERA_CALL(1, struct malum_camera_capture)
