/* Sessions on the chip's video decoder: the messages of HFI 4xx. The order of a session is that of vdec.c and helpers.c of Linux v6.18's Venus
 * driver as github.com/lhf1a/googlebookos_surface_pro_x uses it on this chip. The decoder keeps its reference pictures compressed in memory of its own
 * and writes a second, plain copy for us. */

#include "venus.h"
#include "../malum-kext/venus_device.h"
#include "venus_queue.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

enum { AREA = 0x40000000, FIRST = 0x41000000, PAGE = 16384, MOST_MEMORY = 480, MOST_SESSIONS = 8, MOST_REFERENCES = 34, MOST_INTERNAL = 24 };
#define END 0xbf000000u
enum { INPUT = 1, REFERENCE = 2, PICTURE = 3 }; /* kinds of buffers; 4 to 8 are the firmware's own */
enum { NV12 = 0x2, P010 = 0x4003, NV12_PACKED = 0x8002, TP10_PACKED = 0xc002 };
enum {
    SYS_INIT = 0x10001, SYS_SET = 0x10005, SYS_GET = 0x10006, SESSION_INIT = 0x10007, SESSION_END = 0x10008, SET = 0x11001, SET_BUFFERS = 0x11002,
    LOAD = 0x211001, START = 0x211002, STOP = 0x211003, EMPTY = 0x211004, FILL = 0x211005, FLUSH = 0x211008, GET = 0x211009, RELEASE_BUFFERS = 0x21100b,
    RELEASE = 0x21100c, CONTINUE = 0x21100d
};
enum {
    DID_SYS_INIT = 0x20001, DEBUG = 0x20004, DID_SESSION_INIT = 0x20006, DID_SESSION_END = 0x20007, EVENT = 0x21001, DID_LOAD = 0x221001,
    DID_START = 0x221002, DID_STOP = 0x221003, DID_FLUSH = 0x221006, DID_EMPTY = 0x221007, DID_FILL = 0x221008, IS = 0x221009, DID_RELEASE = 0x22100a,
    DID_RELEASE_BUFFERS = 0x22100c
};
enum { SIZE = 0x1001, FORMAT = 0x1003, WORK_MODE = 0x1015, COUNT = 0x201001, PLANES = 0x201002, BYTES = 0x20100c, NEEDS = 0x202001, ORDER = 0x1203005, STREAMS = 0x1003001 };

struct need {
    uint32_t kind, size, region, least, host_least, count, contiguous, alignment;
};
struct reference {
    struct venus_memory memory;
    bool away;
};
struct venus_session {
    struct venus *v;
    struct venus_calls calls;
    void *context;
    uint32_t id, codec, waiting, error; /* waiting: the message somebody waits for */
    bool failed, running, changing;
    struct venus_layout layout;
    struct need needs[12];
    uint32_t need_count;
    struct reference reference[MOST_REFERENCES];
    uint32_t references;
    struct { struct venus_memory memory; uint32_t kind, size; } internal[MOST_INTERNAL];
    uint32_t internals;
    uint32_t change[128], change_words; /* a new layout to be handled once the pump has emptied the queue */
};
struct venus {
    int fd;
    bool talkative, dead, ready;
    volatile uint32_t *area;
    struct { uint32_t at; uint32_t size; } used[MOST_MEMORY];
    struct venus_session *session[MOST_SESSIONS];
    uint32_t next_id;
};

static void say(const struct venus *v, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void say(const struct venus *v, const char *format, ...) {
    if (!v->talkative) return;
    va_list a;
    va_start(a, format);
    vfprintf(stderr, format, a);
    va_end(a);
}
static uint32_t up(uint32_t v, uint32_t to) { return (v + to - 1) / to * to; }
static uint64_t now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000; }

/* ---- memory ---- */
bool venus_map(struct venus *v, struct venus_memory *m, void *bytes, uint64_t size, bool writable) {
    *m = (struct venus_memory){0};
    size = (size + PAGE - 1) / PAGE * PAGE;
    if (!size || size > END - FIRST) return errno = EINVAL, false;
    int slot = -1;
    for (int i = 0; i < MOST_MEMORY && slot < 0; ++i)
        if (!v->used[i].size) slot = i;
    if (slot < 0) return errno = ENOMEM, false;
    uint32_t at = FIRST;
    for (bool moved = true; moved;) { /* first fit, with a page nobody has between two */
        moved = false;
        for (int i = 0; i < MOST_MEMORY; ++i)
            if (v->used[i].size && at < v->used[i].at + v->used[i].size + PAGE && v->used[i].at < at + size + PAGE) {
                at = v->used[i].at + v->used[i].size + PAGE;
                moved = true;
            }
        if (at > END - size) return errno = ENOMEM, false;
    }
    struct malum_venus_memory a = {.address = (uint64_t)bytes, .bytes = size, .at = at, .writable = writable};
    if (ioctl(v->fd, MALUM_VENUS_MAP, &a)) return false;
    v->used[slot].at = at;
    v->used[slot].size = (uint32_t)size;
    *m = (struct venus_memory){(void *)a.address, size, at};
    return true;
}
void venus_unmap(struct venus *v, struct venus_memory *m) {
    if (!m->size) return;
    struct malum_venus_memory a = {.at = m->at};
    if (ioctl(v->fd, MALUM_VENUS_UNMAP, &a)) say(v, "venus: 0x%x stays mapped: %s\n", m->at, strerror(errno));
    else
        for (int i = 0; i < MOST_MEMORY; ++i)
            if (v->used[i].at == m->at) v->used[i].at = v->used[i].size = 0;
    *m = (struct venus_memory){0};
}

/* ---- messages ---- */
static bool put(struct venus *v, const uint32_t *packet) {
    if (v->dead) return false;
    for (int i = 0; i < 100; ++i) {
        bool ring;
        if (vq_put(v->area, packet, &ring)) return !ring || !ioctl(v->fd, MALUM_VENUS_RING);
        (void)ioctl(v->fd, MALUM_VENUS_RING);
        usleep(1000);
    }
    say(v, "venus: no room for command 0x%x\n", packet[1]);
    return false;
}
#define TELL(s, command, ...)                                                                          \
    ({                                                                                                 \
        const uint32_t p_[] = {0, command, (s)->id, ##__VA_ARGS__};                                    \
        uint32_t q_[sizeof(p_) / 4];                                                                   \
        memcpy(q_, p_, sizeof(p_));                                                                    \
        q_[0] = sizeof(p_);                                                                            \
        put((s)->v, q_);                                                                               \
    })
#define PROPERTY(s, which, ...) TELL(s, SET, 1, which, __VA_ARGS__)

static struct venus_session *find(struct venus *v, uint32_t id) {
    for (int i = 0; i < MOST_SESSIONS; ++i)
        if (v->session[i] && v->session[i]->id == id) return v->session[i];
    return NULL;
}
static void fail(struct venus_session *s, uint32_t error) {
    if (s->failed) return;
    s->failed = true;
    s->error = error;
    if (s->running) s->calls.failed(s->context, error);
}
static void die(struct venus *v, const char *why) {
    if (v->dead) return;
    v->dead = true;
    char reason[256];
    for (int i = 0; i < 64; ++i)
        ((uint32_t *)reason)[i] = v->area[VQ_REASON_AT / 4 + 1 + i];
    reason[255] = 0;
    fprintf(stderr, "venus: %s; the firmware says \"%s\"\n", why, reason);
    for (int i = 0; i < MOST_SESSIONS; ++i)
        if (v->session[i]) fail(v->session[i], 1);
}
static bool give_reference(struct venus_session *s, uint32_t i) {
    struct reference *r = &s->reference[i];
    r->away = TELL(s, FILL, 0, 0, (uint32_t)r->memory.size, 0, 0x1000 + i, r->memory.at, 0, 0);
    return r->away;
}
static void event(struct venus *v, struct venus_session *s, const uint32_t *m, uint32_t n) {
    if (n < 6) return;
    if (m[3] == 1) return die(v, "the firmware reports a fatal error");
    if (!s) return;
    if (m[3] == 2) {
        say(v, "venus: session error 0x%x, 0x%x\n", m[4], m[5]);
        if (m[4] != 0x1008 && m[4] != 0x1010 && m[4] != 0x1012 && m[4] != 0x1013) fail(s, m[4]); /* those four are only complaints */
    } else if (m[3] == 0x1000003) {
        s->change_words = n < 128 ? n : 128;
        memcpy(s->change, m, s->change_words * 4);
        s->changing = true;
    } else if (m[3] == 0x1000006 && n >= 9) {
        const uint32_t i = m[8] - 0x1000;
        if (i < s->references && !s->reference[i].away && !s->changing) (void)give_reference(s, i);
    }
}
static void message(struct venus *v, const uint32_t *m, uint32_t n) {
    if (m[1] == DID_SYS_INIT) {
        v->ready = n > 2 && m[2] == 0;
        return;
    }
    if (n < 3) return;
    struct venus_session *s = m[1] == EVENT || m[1] >= 0x220000 || m[1] == DID_SESSION_INIT || m[1] == DID_SESSION_END ? find(v, m[2]) : NULL;
    if (m[1] == EVENT) return event(v, s, m, n);
    if (!s) return;
    switch (m[1]) {
    case DID_EMPTY:
        if (n > 6) s->calls.consumed(s->context, m[6]);
        return;
    case DID_FILL: {
        if (n < 24) return;
        const uint32_t tag = m[21], i = tag - 0x1000;
        if (m[3] != 0) /* the hidden frames of VP9 come, too, marked as dropped */
            return s->calls.picture(s->context, tag, (uint64_t)m[6] << 32 | m[7], m[8] & VENUS_DROPPED ? 0 : m[13], m[8]);
        if (i >= s->references) return;
        s->reference[i].away = false;
        if (!(m[8] & 0x200) && !s->changing) (void)give_reference(s, i); /* 0x200: still needed; an event tells when not */
        return;
    }
    case IS:
        if (n > 5 && m[4] == NEEDS) {
            s->need_count = (n - 5) / 8 < 12 ? (n - 5) / 8 : 12;
            memcpy(s->needs, m + 5, s->need_count * 32);
        }
        break;
    case DID_FLUSH: break;
    default:
        if (n > 3 && m[3] && m[3] != 0x1001002) { /* the state it is in already */
            say(v, "venus: message 0x%x: error 0x%x\n", m[1], m[3]);
            s->error = m[3];
            if (m[1] != DID_RELEASE_BUFFERS) s->failed = true;
        }
    }
    if (s->waiting == m[1]) s->waiting = 0;
}
/* Bits of what venus_wait() returns: the firmware's (4: a message, 16: it hangs), and ours. */
enum { GONE = 1 << 30, ASTRAY = 1 << 29 };
uint32_t venus_wait(struct venus *v, uint32_t ms) {
    struct malum_venus_wait w = {.ms = ms};
    if (ioctl(v->fd, MALUM_VENUS_WAIT, &w)) return errno == EINTR ? 0 : GONE;
    if (!w.fault) return w.cause;
    fprintf(stderr, "venus: access refused: 0x%x 0x%x at 0x%llx\n", w.fault, w.syndrome, (unsigned long long)w.address);
    return ASTRAY;
}
static bool take(struct venus *v, uint32_t cause) {
    if (v->dead) return false;
    if (cause & GONE) return die(v, "the driver is gone"), false;
    if (cause & ASTRAY) return die(v, "it went astray"), false;
    static uint32_t m[VQ_MOST_WORDS + 1];
    bool ring;
    for (int n; !v->dead && (n = vq_get(v->area, VQ_MESSAGES, m, &ring)) != 0;) {
        if (n < 0) return die(v, "the message queue is broken"), false;
        message(v, m, (uint32_t)n);
        if (ring) (void)ioctl(v->fd, MALUM_VENUS_RING);
    }
    for (int n; (n = vq_get(v->area, VQ_DEBUG, m, &ring)) > 0;) {
        m[n] = 0;
        if (n > 6 && ((const char *)(m + 6))[0]) say(v, "firmware: %s\n", (const char *)(m + 6));
    }
    if (cause & 16) die(v, "the firmware hangs");
    return !v->dead;
}
/* Another thread may be in venus_wait() and take the cause; so never for long. */
static bool look(struct venus *v) { return take(v, venus_wait(v, 2)); }
static bool wait_for(struct venus_session *s, uint32_t what) {
    s->waiting = what;
    for (const uint64_t until = now_ms() + 1500; s->waiting && now_ms() < until;)
        if (!look(s->v)) return false;
    if (!s->waiting) return !s->failed;
    say(s->v, "venus: no message 0x%x\n", what);
    s->waiting = 0;
    s->failed = true;
    return false;
}

/* ---- sessions ---- */
static const struct need *need(const struct venus_session *s, uint32_t kind) {
    static const struct need none;
    for (uint32_t i = 0; i < s->need_count; ++i)
        if (s->needs[i].kind == kind) return &s->needs[i];
    return &none;
}
static bool ask_needs(struct venus_session *s) { return TELL(s, GET, 1, NEEDS) && wait_for(s, IS); }

/* The size of a compressed reference picture with what describes it. */
static uint32_t packed_size(uint32_t width, uint32_t height, bool deep) {
    const uint32_t tile = deep ? 48 : 32, lines = deep ? 4 : 8, stride = deep ? up(up(width, 192) * 4 / 3, 256) : up(width, 128), rows = up(height, deep ? 16 : 32);
    const uint32_t meta = up(up(up(width, tile) / tile, 64) * up(up(height, lines) / lines, 16), 4096), luma = up(stride * rows, 4096);
    const uint32_t meta_chroma = up(up(up(width / 2, tile / 2) / (tile / 2), 64) * up(up(height / 2, lines) / lines, 16), 4096);
    const uint32_t chroma = up(stride * up(height / 2, deep ? 16 : 32), 4096), extra = stride * 48 > 16384 ? stride * 48 : 16384;
    return up(meta + luma + meta_chroma + chroma + extra, 4096);
}
static bool configure(struct venus_session *s) {
    struct venus_layout *l = &s->layout;
    const uint32_t plain = l->deep ? P010 : NV12, packed = l->deep ? TP10_PACKED : NV12_PACKED, mode = up(l->width, 16) * up(l->height, 16) / 256 > 3600 ? 2 : 1;
    /* mode: larger than 720p in two stages, as Linux does; VP9 in one damages pictures now and then */
    l->stride = up(l->width * (l->deep ? 2 : 1), l->deep ? 256 : 128);
    l->lines = up(l->height, 32);
    l->size = up(l->stride * l->lines * 3 / 2, 4096);
    uint32_t reference = packed_size(l->width, l->height, l->deep);
    if (!PROPERTY(s, WORK_MODE, mode) || !PROPERTY(s, FORMAT, PICTURE, plain) ||
        !PROPERTY(s, PLANES, PICTURE, 2, l->stride, l->stride, l->lines, 256, l->stride, l->stride, l->lines / 2, 256) || !PROPERTY(s, STREAMS, REFERENCE, 0, 0, 0) ||
        !PROPERTY(s, STREAMS, PICTURE, 1, 0, 0) || !PROPERTY(s, FORMAT, REFERENCE, packed) || !PROPERTY(s, SIZE, PICTURE, l->width, l->height) || !ask_needs(s))
        return false;
    say(s->v, "venus: %u x %u, pictures %u bytes (firmware: %u), %u references of %u bytes (firmware: %u)\n", l->width, l->height, l->size, need(s, PICTURE)->size,
        need(s, REFERENCE)->least, reference, need(s, REFERENCE)->size);
    if (need(s, REFERENCE)->size > reference) reference = need(s, REFERENCE)->size;
    if (need(s, PICTURE)->size > l->size) l->size = up(need(s, PICTURE)->size, 4096);
    s->reference[0].memory.size = reference; /* for renew_references() */
    return PROPERTY(s, BYTES, PICTURE, l->size) && PROPERTY(s, BYTES, REFERENCE, reference) && PROPERTY(s, COUNT, INPUT, 8, 8) && PROPERTY(s, COUNT, REFERENCE, 32, 32) &&
           PROPERTY(s, COUNT, PICTURE, 32, 32);
}
static void drop_internal(struct venus_session *s, bool all) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < s->internals; ++i) {
        if (!all && s->internal[i].kind < 6) { /* 4 and 5 stay for the whole session */
            s->internal[kept++] = s->internal[i];
            continue;
        }
        if (!s->v->dead && TELL(s, RELEASE_BUFFERS, s->internal[i].kind, s->internal[i].size, 0, 1, 1, s->internal[i].memory.at)) (void)wait_for(s, DID_RELEASE_BUFFERS);
        venus_unmap(s->v, &s->internal[i].memory);
    }
    s->internals = kept;
}
static bool add_internal(struct venus_session *s, bool all) {
    if (!ask_needs(s)) return false;
    for (uint32_t kind = all ? 4 : 6; kind <= 8; ++kind) {
        const struct need n = *need(s, kind);
        if (n.size > 256u << 20 || n.count > 8) return false;
        for (uint32_t i = 0; n.size && i < n.count; ++i) {
            if (s->internals == MOST_INTERNAL) return false;
            struct venus_memory m;
            if (!venus_map(s->v, &m, NULL, n.size, true)) return false;
            s->internal[s->internals].memory = m;
            s->internal[s->internals].kind = kind;
            s->internal[s->internals++].size = n.size;
            if (!TELL(s, SET_BUFFERS, kind, n.size, 0, n.size, 1, m.at)) return false;
        }
    }
    return true;
}
static bool new_references(struct venus_session *s, uint32_t size) {
    uint32_t count = need(s, REFERENCE)->least;
    const uint32_t few = s->codec == VENUS_VP9 ? 11 : 4; /* for VP9 the firmware names too few, and then damages pictures (vdec.c of Linux) */
    if (count < few) count = few;
    if (count > MOST_REFERENCES) return false;
    for (s->references = 0; s->references < count; ++s->references)
        if (!venus_map(s->v, &s->reference[s->references].memory, NULL, size, true)) return false;
    return true;
}
static void drop_references(struct venus_session *s) {
    for (uint32_t i = 0; i < s->references; ++i) {
        venus_unmap(s->v, &s->reference[i].memory);
        s->reference[i].away = false;
    }
    s->references = 0;
}

/* The stream has told what it is, or that it is different from now on. */
static bool change(struct venus_session *s) {
    struct venus_layout l = {0};
    const uint32_t *m = s->change, n = s->change_words;
    uint32_t left = m[5], least = 0;
    for (uint32_t i = 6; left && i < n; --left) {
        const uint32_t *d = m + i + 1, room = n - i - 1;
        uint32_t words;
        switch (m[i]) {
        case SIZE: words = 3; if (room >= 3) l.width = d[1], l.height = d[2]; break;
        case 0x1005: words = 2; break;
        case 0x1003007: words = 2; if (room >= 2) l.deep = d[1] != 0; break;
        case 0x1003009: words = 1; if (room >= 1 && d[0] == 2) say(s->v, "venus: interlaced\n"); break;
        case 0x100300a: words = 1; break;
        case 0x1204004: words = 1; break;
        case NEEDS: words = 8; if (room >= 8) least = d[3]; break;
        case 0x700000e: words = 7; if (room >= 7) l.left = d[3], l.top = d[4], l.shown_width = d[5], l.shown_height = d[6]; break;
        case 0x120300e: words = 5; if (room >= 5) least = d[4]; break;
        default: say(s->v, "venus: unknown property 0x%x of a new sequence\n", m[i]); left = 1; words = 0;
        }
        i += 1 + words;
    }
    if (!l.width || !l.height || l.width > 8192 || l.height > 8192) return false;
    if (!l.shown_width || !l.shown_height || l.left + l.shown_width > l.width || l.top + l.shown_height > l.height)
        l.left = l.top = 0, l.shown_width = l.width, l.shown_height = l.height;
    say(s->v, "venus: sequence of %u x %u, shown %u x %u at %u, %u, %s bits, %u pictures\n", l.width, l.height, l.shown_width, l.shown_height, l.left, l.top,
        l.deep ? "10" : "8", least);
    if (s->references) { /* in the middle of a stream: everything comes back first */
        if (!TELL(s, FLUSH, 0x1000002) || !wait_for(s, DID_FLUSH) || !TELL(s, FLUSH, 0x1000003) || !wait_for(s, DID_FLUSH)) return false;
        drop_references(s);
    }
    s->layout = l;
    if (!configure(s)) return false;
    const uint32_t size = (uint32_t)s->reference[0].memory.size;
    s->reference[0].memory.size = 0;
    drop_internal(s, false);
    if (!add_internal(s, false)) return false;
    s->layout.pictures = need(s, PICTURE)->least > least ? need(s, PICTURE)->least : least;
    if (!new_references(s, size) || !TELL(s, CONTINUE)) return false;
    s->changing = false;
    for (uint32_t i = 0; i < s->references; ++i)
        if (!give_reference(s, i)) return false;
    s->calls.layout(s->context, &s->layout);
    return !s->failed;
}

bool venus_alive(const struct venus *v) { return !v->dead; }
bool venus_pump(struct venus *v, uint32_t cause) {
    if (!take(v, cause)) return false;
    for (int i = 0; i < MOST_SESSIONS; ++i) {
        struct venus_session *s = v->session[i];
        if (s && s->running && s->changing && !s->failed && !change(s)) {
            s->failed = false;
            fail(s, s->error ? s->error : 2);
        }
    }
    return !v->dead;
}

struct venus_session *venus_session_start(struct venus *v, enum venus_codec codec, uint32_t width, uint32_t height, bool at_once, const struct venus_calls *calls,
                                          void *context) {
    int slot = 0;
    while (slot < MOST_SESSIONS && v->session[slot])
        ++slot;
    if (slot == MOST_SESSIONS || width < 96 || height < 96 || width > 8192 || height > 8192) return NULL;
    struct venus_session *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    v->session[slot] = s;
    s->v = v, s->calls = *calls, s->context = context, s->codec = codec, s->id = 0x4d410000u | (++v->next_id & 0xffff);
    s->layout.width = width, s->layout.height = height;
    bool good = TELL(s, SESSION_INIT, 2, codec) && wait_for(s, DID_SESSION_INIT) && PROPERTY(s, SIZE, INPUT, width, height) && (!at_once || PROPERTY(s, ORDER, 0x1000002)) &&
                configure(s) && add_internal(s, true);
    s->reference[0].memory.size = 0;
    good = good && TELL(s, LOAD) && wait_for(s, DID_LOAD) && TELL(s, START) && wait_for(s, DID_START);
    if (good) return s->running = true, s;
    venus_session_end(s);
    return NULL;
}
void venus_session_end(struct venus_session *s) {
    struct venus *v = s->v;
    s->running = false;
    s->changing = true; /* no references are given any more */
    static const struct { uint32_t tell, wait; } steps[] = {{STOP, DID_STOP}, {RELEASE, DID_RELEASE}};
    for (int i = 0; i < 2 && !v->dead; ++i)
        if (TELL(s, steps[i].tell)) {
            s->failed = false;
            (void)wait_for(s, steps[i].wait);
        }
    if (!v->dead) drop_internal(s, true);
    if (!v->dead && TELL(s, SESSION_END)) {
        s->failed = false;
        (void)wait_for(s, DID_SESSION_END);
    }
    /* A dead firmware may still write: its memory goes with venus_close(). */
    if (!v->dead) drop_references(s);
    for (int i = 0; i < MOST_SESSIONS; ++i)
        if (v->session[i] == s) v->session[i] = NULL;
    free(s);
}
bool venus_session_decode(struct venus_session *s, uint32_t tag, uint32_t at, uint32_t room, uint32_t bytes, uint64_t time, bool last) {
    if (s->failed) return false;
    return TELL(s, EMPTY, (uint32_t)(time >> 32), (uint32_t)time, last ? VENUS_LAST : 0, 0, 0, 0, room, bytes, tag, at, 0, 0);
}
bool venus_session_give(struct venus_session *s, uint32_t tag, uint32_t at, uint32_t size) {
    return !s->failed && TELL(s, FILL, 1, 0, size, 0, tag, at, 0, 0);
}
bool venus_session_flush(struct venus_session *s) { return !s->failed && TELL(s, FLUSH, 0x1000004) && wait_for(s, DID_FLUSH); }

/* ---- the decoder ---- */
struct venus *venus_open(uint32_t mhz, bool talkative) {
    struct venus *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->talkative = talkative;
    v->fd = open("/dev/malum-venus", O_RDWR | O_CLOEXEC);
    if (v->fd < 0) return free(v), NULL;
    struct malum_venus_memory area = {.bytes = 16u << 20, .at = AREA, .writable = 1};
    struct malum_venus_start start = {.area = AREA, .mhz = mhz};
    if (ioctl(v->fd, MALUM_VENUS_MAP, &area)) goto failed;
    v->area = (volatile uint32_t *)area.address;
    vq_init(v->area, AREA);
    if (ioctl(v->fd, MALUM_VENUS_START, &start)) goto failed;
    if (start.stage) {
        fprintf(stderr, "venus: does not start: stage %u, reason %u, status 0x%x\n", start.stage, start.reason, start.status);
        errno = EIO;
        goto failed;
    }
    static const uint32_t init[] = {12, SYS_INIT, 1}, idle[] = {20, SYS_SET, 1, 4, 1}, collapse[] = {20, SYS_SET, 1, 5, 0};
    const uint32_t log[] = {24, SYS_SET, 1, 1, talkative ? 0x1c : 0x18, 1};
    if (!put(v, init) || !put(v, log) || !put(v, idle) || !put(v, collapse)) goto failed;
    for (const uint64_t until = now_ms() + 1000; !v->ready && now_ms() < until;)
        if (!look(v)) break;
    if (v->ready) return v;
    errno = ETIMEDOUT;
failed:;
    const int error = errno;
    close(v->fd);
    free(v);
    errno = error;
    return NULL;
}
void venus_stop(struct venus *v) {
    v->dead = true;
    (void)ioctl(v->fd, MALUM_VENUS_STOP);
}
void venus_close(struct venus *v) {
    for (int i = 0; i < MOST_SESSIONS; ++i)
        if (v->session[i]) venus_session_end(v->session[i]);
    venus_stop(v);
    close(v->fd); /* gives back the memory */
    free(v);
}
