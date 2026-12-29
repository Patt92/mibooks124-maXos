/* A decoder VideoToolbox can use, on the chip's video decoder (venus.h). The chip writes straight into the pictures the session hands out. Every
 * frame comes back in the order of decoding; what shows them puts them in order, as with Apple's decoders.
 *
 * One lock guards the chip. A thread of ours takes what the chip has finished and tells the sessions, without the lock. It also switches the chip off
 * after a while without sessions. */
#include "decoder.h"
#include "bitstream.h"
#include "venus.h"

#include <CoreVideo/CoreVideo.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { INPUTS = 6, FRAMES = 32, SURFACES = 40, SURFACE_BYTES = 200 << 20, IDLE_MS = 5000, MHZ = 338 };

struct state;
struct frame { /* one the session waits for */
    VTVideoDecoderFrame frame;
    uint32_t number; /* 0: free */
    bool silent;     /* not to be shown */
};
struct picture { /* one the chip may write to, or has written */
    CVPixelBufferRef buffer;
    uint32_t surface;
};
struct surface { /* one the chip can reach; stays so, as the same ones come again */
    struct venus_memory memory;
    IOSurfaceRef io; /* retained, or its number and address would go to another one */
    uint64_t used;
};
struct state {
    VTVideoDecoderSession session; /* not retained: it owns the decoder */
    FourCharCode codec;
    CMVideoFormatDescriptionRef format; /* whose parameter sets the chip has */
    struct venus_session *chip;
    struct venus_layout layout;
    struct venus_memory in[INPUTS];
    bool taken[INPUTS], failed, ending, wrong_layout;
    struct frame frame[FRAMES];
    struct picture picture[FRAMES];
    struct surface surface[SURFACES];
    uint32_t last, emitting; /* number of the last frame; how many are being told */
    uint64_t clock;
};
struct finished {
    struct finished *next;
    struct state *state;
    VTVideoDecoderFrame frame;
    CVPixelBufferRef buffer;
    OSStatus status;
    VTDecodeInfoFlags flags;
};
static struct {
    pthread_mutex_t lock;
    pthread_cond_t moved; /* an input is free, a frame is done, or there is a session */
    struct venus *venus;
    uint32_t sessions;
    bool thread;
    struct finished *first, **last;
} s_chip = {.lock = PTHREAD_MUTEX_INITIALIZER, .moved = PTHREAD_COND_INITIALIZER, .last = &s_chip.first};

static struct state *state_of(const void *decoder) { return CMBaseObjectGetDerivedStorage(decoder); }
static uint64_t now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000; }
/* With the lock. False: time is up. */
static bool wait_until(uint64_t until) {
    const uint64_t now = now_ms();
    if (now >= until) return false;
    const struct timespec t = {(time_t)((until - now) / 1000), (long)((until - now) % 1000 * 1000000)};
    (void)pthread_cond_timedwait_relative_np(&s_chip.moved, &s_chip.lock, &t);
    return true;
}

/* The chip does not look into the caches: no line may be written back over its picture, or hide it. */
static void forget_cached(IOSurfaceRef io) {
    for (uintptr_t p = (uintptr_t)IOSurfaceGetBaseAddress(io), end = p + IOSurfaceGetAllocSize(io); p < end; p += 64)
        __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

/* ---- frames; with the lock ---- */
static void tell(struct state *s, VTVideoDecoderFrame frame, CVPixelBufferRef buffer, OSStatus status) {
    struct finished *done = calloc(1, sizeof(*done));
    if (!done) abort(); /* a frame that never comes back would hang the program that plays */
    *done = (struct finished){.state = s, .frame = frame, .buffer = CVPixelBufferRetain(buffer), .status = status,
                              .flags = buffer || status ? 0 : kVTDecodeInfo_FrameDropped};
    ++s->emitting;
    *s_chip.last = done;
    s_chip.last = &done->next;
}
static void finish_frame(struct state *s, struct frame *f, CVPixelBufferRef buffer, OSStatus status) {
    tell(s, f->frame, f->silent || status ? NULL : buffer, status);
    f->number = 0;
}
static void finish_all(struct state *s, OSStatus status) {
    for (;;) {
        struct frame *oldest = NULL;
        for (int i = 0; i < FRAMES; ++i)
            if (s->frame[i].number && (!oldest || s->frame[i].number < oldest->number)) oldest = &s->frame[i];
        if (!oldest) return;
        finish_frame(s, oldest, NULL, status);
    }
}
static uint32_t frames_waiting(const struct state *s) {
    uint32_t n = 0;
    for (int i = 0; i < FRAMES; ++i)
        n += s->frame[i].number != 0;
    return n;
}
static void drop_picture(struct picture *p) {
    CVPixelBufferRelease(p->buffer);
    p->buffer = NULL;
}
static bool fits(const struct state *s, CVPixelBufferRef b) {
    const struct venus_layout *l = &s->layout;
    IOSurfaceRef surface = CVPixelBufferGetIOSurface(b);
    if (!surface || CVPixelBufferGetPlaneCount(b) != 2) return false;
    const size_t luma = IOSurfaceGetBytesPerRowOfPlane(surface, 0), chroma = IOSurfaceGetBytesPerRowOfPlane(surface, 1);
    const uint8_t *base = IOSurfaceGetBaseAddress(surface), *first = IOSurfaceGetBaseAddressOfPlane(surface, 0), *second = IOSurfaceGetBaseAddressOfPlane(surface, 1);
    return luma == l->stride && chroma == l->stride && (first - base) % 256 == 0 && second == first + (size_t)l->stride * l->lines &&
           (IOSurfaceGetAllocSize(surface) + 16383) / 16384 * 16384 >= (size_t)(first - base) + l->size; /* it has whole pages */
}
static void let_go(struct surface *m) {
    venus_unmap(s_chip.venus, &m->memory);
    if (m->io) CFRelease(m->io);
    m->io = NULL;
}
/* The chip's view of a picture, or NULL. */
static struct surface *reach(struct state *s, CVPixelBufferRef buffer) {
    IOSurfaceRef io = CVPixelBufferGetIOSurface(buffer);
    const IOSurfaceID id = IOSurfaceGetID(io);
    const size_t most = SURFACE_BYTES / s->layout.size, count = most > SURFACES ? SURFACES : most < FRAMES / 2 ? FRAMES / 2 : most;
    struct surface *oldest = &s->surface[0];
    for (size_t i = 0; i < count; ++i) {
        struct surface *m = &s->surface[i];
        if (m->io && IOSurfaceGetID(m->io) == id) return m->used = ++s->clock, m;
        bool busy = false;
        for (int k = 0; k < FRAMES; ++k)
            busy |= s->picture[k].buffer && s->picture[k].surface == (uint32_t)i;
        if (busy) {
            if (oldest == m) oldest = i + 1 < count ? m + 1 : NULL;
        } else if (oldest && m->used < oldest->used) {
            oldest = m;
        }
    }
    if (!oldest) return NULL;
    let_go(oldest);
    if (!venus_map(s_chip.venus, &oldest->memory, IOSurfaceGetBaseAddress(io), IOSurfaceGetAllocSize(io), true)) return NULL;
    oldest->io = (IOSurfaceRef)CFRetain(io);
    oldest->used = ++s->clock;
    return oldest;
}
static bool give(struct state *s, uint32_t slot) {
    struct picture *p = &s->picture[slot];
    if (!fits(s, p->buffer)) {
        IOSurfaceRef io = CVPixelBufferGetIOSurface(p->buffer);
        if (!s->wrong_layout)
            fprintf(stderr, "picture of %zu x %zu, rows of %zu bytes, second plane at %td, %zu bytes; the decoder needs %u, %u, %u\n", CVPixelBufferGetWidth(p->buffer),
                    CVPixelBufferGetHeight(p->buffer), CVPixelBufferGetBytesPerRowOfPlane(p->buffer, 0),
                    io ? (uint8_t *)IOSurfaceGetBaseAddressOfPlane(io, 1) - (uint8_t *)IOSurfaceGetBaseAddress(io) : 0, io ? IOSurfaceGetAllocSize(io) : 0, s->layout.stride,
                    s->layout.stride * s->layout.lines, s->layout.size);
        s->wrong_layout = true;
        return false;
    }
    struct surface *m = reach(s, p->buffer);
    if (!m) return false;
    p->surface = (uint32_t)(m - s->surface);
    IOSurfaceRef io = CVPixelBufferGetIOSurface(p->buffer);
    forget_cached(io);
    const uint32_t first = (uint32_t)((uint8_t *)IOSurfaceGetBaseAddressOfPlane(io, 0) - (uint8_t *)IOSurfaceGetBaseAddress(io));
    return venus_session_give(s->chip, slot, m->memory.at + first, s->layout.size);
}

/* ---- what the chip says; with the lock ---- */
static void on_layout(void *context, const struct venus_layout *l) {
    struct state *s = context;
    s->layout = *l;
    for (uint32_t i = 0; i < FRAMES; ++i)
        if (s->picture[i].buffer && !give(s, i)) s->failed = true;
}
static void on_consumed(void *context, uint32_t tag) {
    struct state *s = context;
    if (tag < INPUTS) s->taken[tag] = false;
}
static void on_picture(void *context, uint32_t tag, uint64_t time, uint32_t bytes, uint32_t flags) {
    struct state *s = context;
    if (tag >= FRAMES || !s->picture[tag].buffer) return;
    struct picture *p = &s->picture[tag];
    const uint32_t number = (uint32_t)time;
    struct frame *f = NULL;
    for (int i = 0; bytes && i < FRAMES; ++i)
        if (s->frame[i].number == number) f = &s->frame[i];
    if (!f) { /* a hidden one, or given back by a flush */
        if (!s->ending && !give(s, tag)) drop_picture(p);
        return;
    }
    for (;;) { /* frames before this one that gave no picture */
        struct frame *skipped = NULL;
        for (int i = 0; i < FRAMES; ++i)
            if (s->frame[i].number && s->frame[i].number < number && (!skipped || s->frame[i].number < skipped->number)) skipped = &s->frame[i];
        if (!skipped) break;
        finish_frame(s, skipped, NULL, noErr);
    }
    forget_cached(CVPixelBufferGetIOSurface(p->buffer));
    finish_frame(s, f, p->buffer, flags & VENUS_CORRUPT ? kVTVideoDecoderBadDataErr : noErr);
    drop_picture(p);
}
static void on_failed(void *context, uint32_t error) {
    struct state *s = context;
    fprintf(stderr, "decoder %p failed: 0x%x\n", (void *)s, error);
    s->failed = true;
}
static const struct venus_calls s_calls = {on_layout, on_consumed, on_picture, on_failed};

/* ---- the thread ---- */
static void attach_colors(CVPixelBufferRef buffer, CMVideoFormatDescriptionRef format) {
    CFStringRef const keys[] = {kCVImageBufferColorPrimariesKey, kCVImageBufferTransferFunctionKey, kCVImageBufferYCbCrMatrixKey, kCVImageBufferGammaLevelKey,
                                kCVImageBufferChromaLocationTopFieldKey, kCVImageBufferChromaLocationBottomFieldKey, kCVImageBufferPixelAspectRatioKey,
                                kCVImageBufferCleanApertureKey, kCVImageBufferMasteringDisplayColorVolumeKey, kCVImageBufferContentLightLevelInfoKey};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        CFTypeRef value = CMFormatDescriptionGetExtension(format, keys[i]); /* the names are the same */
        if (value) CVBufferSetAttachment(buffer, keys[i], value, kCVAttachmentMode_ShouldPropagate);
        else CVBufferRemoveAttachment(buffer, keys[i]);
    }
}
static void *run(void *unused) {
    (void)unused;
    pthread_setname_np("video decoder");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    uint64_t idle = now_ms();
    pthread_mutex_lock(&s_chip.lock);
    for (;;) {
        while (s_chip.first) {
            struct finished *f = s_chip.first;
            if (!(s_chip.first = f->next)) s_chip.last = &s_chip.first;
            CMVideoFormatDescriptionRef format = f->state->format ? (CMVideoFormatDescriptionRef)CFRetain(f->state->format) : NULL;
            pthread_mutex_unlock(&s_chip.lock);
            if (f->buffer && format) attach_colors(f->buffer, format);
            (void)VTDecoderSessionEmitDecodedFrame(f->state->session, f->frame, f->status, f->flags, f->buffer);
            CVPixelBufferRelease(f->buffer);
            if (format) CFRelease(format);
            pthread_mutex_lock(&s_chip.lock);
            --f->state->emitting;
            pthread_cond_broadcast(&s_chip.moved);
            free(f);
        }
        if (s_chip.sessions) idle = now_ms();
        if (s_chip.venus && !s_chip.sessions && now_ms() - idle > IDLE_MS) {
            venus_close(s_chip.venus);
            s_chip.venus = NULL;
        }
        if (!s_chip.venus || !s_chip.sessions) {
            (void)wait_until(now_ms() + (s_chip.venus ? 500 : 60000));
            continue;
        }
        struct venus *v = s_chip.venus; /* stays: only this thread closes it, or the last session of a dead one */
        pthread_mutex_unlock(&s_chip.lock);
        const uint32_t cause = venus_wait(v, 50);
        pthread_mutex_lock(&s_chip.lock);
        if (s_chip.venus == v) (void)venus_pump(v, cause);
        pthread_cond_broadcast(&s_chip.moved);
    }
    return NULL;
}
/* With the lock: the chip, running. */
static struct venus *chip(void) {
    if (!s_chip.thread) {
        pthread_t t;
        if (pthread_create(&t, NULL, run, NULL)) return NULL;
        pthread_detach(t);
        s_chip.thread = true;
    }
    if (s_chip.venus && !venus_alive(s_chip.venus)) return NULL; /* until its last session is gone */
    if (!s_chip.venus && !(s_chip.venus = venus_open(MHZ, false))) perror("video decoder");
    return s_chip.venus;
}

/* ---- VideoToolbox' side ---- */
static CFDictionaryRef attributes(int32_t width, int32_t height, OSType pixels) {
    const bool deep = pixels == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || pixels == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
    const int32_t sample = deep ? 2 : 1, row = deep ? 256 : 128;
    const int32_t numbers[] = {(int32_t)pixels, width, height, (row - width * sample % row) % row / sample, (32 - height % 32) % 32, row, 256};
    const void *keys[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferExtendedPixelsRightKey,
                          kCVPixelBufferExtendedPixelsBottomKey, kCVPixelBufferBytesPerRowAlignmentKey, kCVPixelBufferPlaneAlignmentKey, kCVPixelBufferIOSurfacePropertiesKey};
    const void *values[8];
    for (int i = 0; i < 7; ++i)
        values[i] = CFNumberCreate(NULL, kCFNumberSInt32Type, &numbers[i]);
    values[7] = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionaryRef all = CFDictionaryCreate(NULL, keys, values, 8, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    for (int i = 0; i < 8; ++i)
        CFRelease(values[i]);
    return all;
}
static CFDataRef atom(CMVideoFormatDescriptionRef format, CFStringRef name) {
    CFDictionaryRef atoms = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    CFTypeRef data = atoms && CFGetTypeID(atoms) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(atoms, name) : NULL;
    return data && CFGetTypeID(data) == CFDataGetTypeID() ? data : NULL;
}
static bool parameters(FourCharCode codec, CMVideoFormatDescriptionRef format, struct bitstream *out) {
    if (codec == kCMVideoCodecType_VP9) {
        CFDataRef vpcc = atom(format, CFSTR("vpcC"));
        return bitstream_vp9(vpcc ? CFDataGetBytePtr(vpcc) : NULL, vpcc ? (size_t)CFDataGetLength(vpcc) : 0, out);
    }
    const bool hevc = codec != kCMVideoCodecType_H264;
    CFDataRef data = atom(format, hevc ? CFSTR("hvcC") : CFSTR("avcC"));
    return data && (hevc ? bitstream_hevc : bitstream_avc)(CFDataGetBytePtr(data), (size_t)CFDataGetLength(data), out);
}
static OSStatus start(VTVideoDecoderRef decoder, VTVideoDecoderSession session, CMVideoFormatDescriptionRef format) {
    struct state *const s = state_of(decoder);
    const CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);
    struct bitstream b;
    if (!parameters(s->codec, format, &b) || size.width < 96 || size.height < 96 || size.width > 4096 || size.height > 4096 || size.width * size.height > 4096 * 2304)
        return kVTVideoDecoderUnsupportedDataFormatErr;
    CFTypeRef full = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_FullRangeVideo);
    const bool wide = full && CFGetTypeID(full) == CFBooleanGetTypeID() && CFBooleanGetValue(full);
    const OSType pixels = b.deep ? (wide ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
                                 : (wide ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    CFDictionaryRef picture = attributes(size.width, size.height, pixels);
    OSStatus status = VTDecoderSessionSetPixelBufferAttributes(session, picture);
    CFRelease(picture);
    if (status) return status;
    s->session = session;
    pthread_mutex_lock(&s_chip.lock);
    struct venus *v = chip();
    const enum venus_codec codec = s->codec == kCMVideoCodecType_H264 ? VENUS_H264 : s->codec == kCMVideoCodecType_VP9 ? VENUS_VP9 : VENUS_HEVC;
    if (v) s->chip = venus_session_start(v, codec, (uint32_t)size.width, (uint32_t)size.height, true, &s_calls, s);
    const uint32_t room = (uint32_t)size.width * (uint32_t)size.height * 3 / 4 + (512u << 10); /* half of a picture as it comes out, and more for small ones */
    bool good = s->chip != NULL;
    if (good) ++s_chip.sessions;
    for (int i = 0; good && i < INPUTS; ++i)
        good = venus_map(v, &s->in[i], NULL, room, false);
    pthread_cond_broadcast(&s_chip.moved);
    pthread_mutex_unlock(&s_chip.lock);
    fprintf(stderr, "decoder %p: %d x %d%s: %s\n", (void *)s, size.width, size.height, b.deep ? ", 10 bits" : "", good ? "started" : "not started");
    return good ? noErr : kVTVideoDecoderNotAvailableNowErr;
}

/* The access unit with start codes, and with the parameter sets where the format is new. 0: it does not fit or is damaged. */
static size_t unpack(struct state *s, CMSampleBufferRef sample, CMVideoFormatDescriptionRef format, uint8_t *out, size_t room) {
    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
    struct bitstream b;
    if (!block || !parameters(s->codec, format, &b)) return 0;
    const size_t bytes = CMBlockBufferGetDataLength(block);
    char *data = NULL;
    size_t there = 0;
    uint8_t *copy = NULL;
    if (CMBlockBufferGetDataPointer(block, 0, &there, NULL, &data) || there < bytes) {
        copy = malloc(bytes);
        if (!copy || CMBlockBufferCopyDataBytes(block, 0, bytes, copy)) return free(copy), 0;
        data = (char *)copy;
    }
    const bool fresh = !s->format || !CFEqual(s->format, format);
    const size_t used = bitstream_unpack(&b, fresh, (const uint8_t *)data, bytes, out, room);
    free(copy);
    if (used && fresh) {
        if (s->format) CFRelease(s->format);
        s->format = (CMVideoFormatDescriptionRef)CFRetain(format);
    }
    return used;
}
static OSStatus decode(VTVideoDecoderRef decoder, VTVideoDecoderFrame frame, CMSampleBufferRef sample, VTDecodeFrameFlags flags, VTDecodeInfoFlags *info) {
    struct state *const s = state_of(decoder);
    CMVideoFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
    if (info) *info = 0;
    if (!format || !s->chip) return kVTVideoDecoderBadDataErr;
    CVPixelBufferRef buffer = NULL;
    OSStatus status = VTDecoderSessionCreatePixelBuffer(s->session, frame, &buffer);
    if (status) return status;
    pthread_mutex_lock(&s_chip.lock);
    int in = -1, slot = -1, place = -1;
    for (const uint64_t until = now_ms() + 2000; !s->failed;) {
        in = slot = place = -1;
        for (int i = 0; i < INPUTS; ++i)
            if (!s->taken[i]) in = i;
        for (int i = 0; i < FRAMES; ++i) {
            if (!s->frame[i].number) slot = i;
            if (!s->picture[i].buffer) place = i;
        }
        if ((in >= 0 && slot >= 0 && place >= 0) || !wait_until(until)) break;
    }
    size_t bytes = 0;
    if (s->failed) status = kVTVideoDecoderMalfunctionErr;
    else if (in < 0 || slot < 0 || place < 0) status = kVTVideoDecoderNotAvailableNowErr;
    else if (!(bytes = unpack(s, sample, format, s->in[in].bytes, s->in[in].size))) status = kVTVideoDecoderBadDataErr;
    if (status) { /* the session waits for every frame, also for one that cannot be decoded */
        if (s->failed) finish_all(s, status);
        tell(s, frame, NULL, status);
        pthread_cond_broadcast(&s_chip.moved);
        pthread_mutex_unlock(&s_chip.lock);
        CVPixelBufferRelease(buffer);
        return noErr;
    }
    const uint32_t number = ++s->last;
    s->frame[slot] = (struct frame){frame, number, (flags & kVTDecodeFrame_DoNotOutputFrame) != 0};
    s->picture[place].buffer = buffer;
    s->picture[place].surface = SURFACES;
    s->taken[in] = true;
    if ((s->layout.stride && !give(s, (uint32_t)place)) ||
        !venus_session_decode(s->chip, (uint32_t)in, s->in[in].at, (uint32_t)s->in[in].size, (uint32_t)bytes, number, false))
        s->failed = true;
    if (!(flags & kVTDecodeFrame_EnableAsynchronousDecompression)) {
        for (const uint64_t until = now_ms() + 1000; !s->failed && s->frame[slot].number == number && wait_until(until);) {}
        /* Frames before the first key frame give nothing. */
        if (s->frame[slot].number == number && !s->failed) finish_frame(s, &s->frame[slot], NULL, noErr);
    } else if (info) {
        *info = kVTDecodeInfo_Asynchronous;
    }
    if (s->failed) finish_all(s, kVTVideoDecoderMalfunctionErr);
    pthread_cond_broadcast(&s_chip.moved);
    if (!(flags & kVTDecodeFrame_EnableAsynchronousDecompression))
        for (const uint64_t until = now_ms() + 1000; s->emitting && wait_until(until);) {}
    pthread_mutex_unlock(&s_chip.lock);
    return noErr; /* what became of the frame, the session hears with it */
}
static OSStatus finish(VTVideoDecoderRef decoder) {
    struct state *const s = state_of(decoder);
    pthread_mutex_lock(&s_chip.lock);
    for (const uint64_t until = now_ms() + 1000; frames_waiting(s) && !s->failed && wait_until(until);) {}
    finish_all(s, s->failed ? kVTVideoDecoderMalfunctionErr : noErr);
    pthread_cond_broadcast(&s_chip.moved);
    while (s->emitting)
        (void)wait_until(now_ms() + 100);
    pthread_mutex_unlock(&s_chip.lock);
    return noErr;
}
static Boolean accepts(VTVideoDecoderRef decoder, CMVideoFormatDescriptionRef format) {
    /* Never equal to the one start() got, as they are packed differently; the size must be the same, because the pictures have it. */
    struct state *const s = state_of(decoder);
    if (!s->format) return true;
    const CMVideoDimensions a = CMVideoFormatDescriptionGetDimensions(s->format), b = CMVideoFormatDescriptionGetDimensions(format);
    return a.width == b.width && a.height == b.height;
}
static OSStatus copy_supported(VTVideoDecoderRef decoder, CFDictionaryRef *out) {
    (void)decoder;
    *out = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    return *out ? noErr : kVTAllocationFailedErr;
}
static OSStatus invalidate(CMBaseObjectRef object) {
    struct state *const s = state_of(object);
    pthread_mutex_lock(&s_chip.lock);
    s->ending = true;
    finish_all(s, noErr);
    pthread_cond_broadcast(&s_chip.moved);
    while (s->emitting)
        (void)wait_until(now_ms() + 100);
    if (s->chip) {
        venus_session_end(s->chip);
        s->chip = NULL;
        const bool dead = !venus_alive(s_chip.venus);
        if (dead) venus_stop(s_chip.venus); /* before memory it may still write to goes away */
        for (int i = 0; i < INPUTS; ++i)
            venus_unmap(s_chip.venus, &s->in[i]);
        for (int i = 0; i < SURFACES; ++i)
            let_go(&s->surface[i]);
        if (--s_chip.sessions == 0 && dead) {
            venus_close(s_chip.venus);
            s_chip.venus = NULL;
        }
    }
    for (int i = 0; i < FRAMES; ++i)
        drop_picture(&s->picture[i]);
    if (s->format) CFRelease(s->format);
    s->format = NULL;
    pthread_cond_broadcast(&s_chip.moved);
    pthread_mutex_unlock(&s_chip.lock);
    return noErr;
}
static void finalize(CMBaseObjectRef object) { (void)invalidate(object); }
static CFStringRef describe(CMBaseObjectRef object) { return CFStringCreateWithFormat(NULL, NULL, CFSTR("<malum-videod %p>"), (void *)object); }
static OSStatus copy_property(CMBaseObjectRef object, CFStringRef key, CFAllocatorRef allocator, void *value) {
    (void)object, (void)key, (void)allocator, (void)value;
    return kVTPropertyNotSupportedErr;
}
static OSStatus set_property(CMBaseObjectRef object, CFStringRef key, CFTypeRef value) {
    (void)object, (void)key, (void)value;
    return kVTPropertyNotSupportedErr;
}

OSStatus decoder_create(FourCharCode codec, CFAllocatorRef allocator, VTVideoDecoderRef *out) {
    static const struct base_class base = {.version = 1, .storage = sizeof(struct state), .invalidate = invalidate, .finalize = finalize, .describe = describe,
                                           .copy_property = copy_property, .set_property = set_property};
    static const struct decoder_class class = {.version = 3, .start = start, .decode = decode, .copy_supported_properties = copy_supported, .accepts = accepts,
                                               .finish = finish};
    static const struct decoder_table table = {.base = &base, .decoder = &class};
    const OSStatus status = CMDerivedObjectCreate(allocator, &table, VTVideoDecoderGetClassID(), out);
    if (!status) {
        memset(state_of(*out), 0, sizeof(struct state));
        state_of(*out)->codec = codec;
    }
    return status;
}
