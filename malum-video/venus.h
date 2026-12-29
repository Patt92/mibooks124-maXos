#pragma once
/* Decoding sessions on the chip's video decoder, through /dev/malum-venus. One thread at a time may use a struct venus and its sessions,
 * except for venus_wait(). The callbacks come from venus_pump(), and from everything that waits for an answer: starting, ending and flushing a session. They
 * may map memory, give pictures and decode. */

#include <stdbool.h>
#include <stdint.h>

struct venus;
struct venus_session;

enum venus_codec { VENUS_H264 = 0x2, VENUS_HEVC = 0x2000, VENUS_VP9 = 0x4000 };
enum { VENUS_LAST = 0x1, VENUS_CORRUPT = 0x8, VENUS_DROPPED = 0x20000000 }; /* flags of a picture; dropped: not to be shown, bytes is 0 */

struct venus_memory {
    void *bytes;
    uint64_t size;
    uint32_t at; /* for the decoder */
};
/* What the stream turned out to be, and what its pictures need: two planes, NV12 or P010, at 0 and stride * lines. */
struct venus_layout {
    uint32_t width, height;                  /* coded */
    uint32_t left, top, shown_width, shown_height;
    uint32_t stride, lines, size, pictures; /* pictures: how many the decoder needs at once */
    bool deep;                               /* 10 bits */
};
struct venus_calls {
    void (*layout)(void *context, const struct venus_layout *layout); /* at the start, and when it changes: all pictures are back */
    void (*consumed)(void *context, uint32_t tag);                   /* the input is not needed any more */
    void (*picture)(void *context, uint32_t tag, uint64_t time, uint32_t bytes, uint32_t flags); /* bytes 0: nothing in it */
    void (*failed)(void *context, uint32_t error);
};

struct venus *venus_open(uint32_t mhz, bool talkative); /* NULL: errno */
void venus_close(struct venus *v);
/* Waits at most ms for something to happen, and returns what venus_pump() wants to know. */
uint32_t venus_wait(struct venus *v, uint32_t ms);
/* Works off what has come. False: the firmware is gone; close it. */
bool venus_pump(struct venus *v, uint32_t cause);
bool venus_alive(const struct venus *v);
void venus_stop(struct venus *v); /* takes the power away; from then on the decoder writes nothing. Memory can still be unmapped. */

/* bytes NULL: new memory, not cached. */
bool venus_map(struct venus *v, struct venus_memory *m, void *bytes, uint64_t size, bool writable);
void venus_unmap(struct venus *v, struct venus_memory *m);

/* width, height: what the container says; the stream decides. at_once: pictures come in the order of decoding, each without waiting for the next input;
 * otherwise in the order they are shown. */
struct venus_session *venus_session_start(struct venus *v, enum venus_codec codec, uint32_t width, uint32_t height, bool at_once, const struct venus_calls *calls,
                                          void *context);
void venus_session_end(struct venus_session *s);
/* One access unit with start codes. last: nothing follows; the pictures come out, the last one with VENUS_LAST. */
bool venus_session_decode(struct venus_session *s, uint32_t tag, uint32_t at, uint32_t room, uint32_t bytes, uint64_t time, bool last);
/* Memory for a picture. */
bool venus_session_give(struct venus_session *s, uint32_t tag, uint32_t at, uint32_t size);
/* Everything given comes back, inputs and pictures; then decoding goes on with the next key frame. */
bool venus_session_flush(struct venus_session *s);
