/* malum-videod: the host VideoToolbox has in a virtual Mac. The driver (malum-kext/mibooks/video_bridge.cpp) hands over the messages of all
 * programs that play video, through /dev/malum-video; VideoToolbox' own host functions, which are exported but in no header, answer them with the
 * decoders registered in this process (decoder.m, docs/VIDEO-DECODER-PLAN.md).
 *
 * usage: malum-videod [-v]    -v names every message */
#include "decoder.h"

#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { SURFACES = 5, HEAD = 48, MOST = 10 << 20 };
struct record { /* malum-kext/video_message.hpp */
    uint32_t bytes, surfaces, id[SURFACES], port[SURFACES];
};

static bool verbose;
static int device;

static const char *code(const uint8_t *m, char text[5]) {
    memcpy(text, m + 8, 4);
    return text;
}
static void to_guest(CMBlockBufferRef message) {
    const size_t bytes = CMBlockBufferGetDataLength(message);
    uint8_t *m = malloc(bytes);
    char text[5] = "";
    if (!m || bytes < 8 || CMBlockBufferCopyDataBytes(message, 0, bytes, m)) {
        fprintf(stderr, "a message of %zu bytes for a guest cannot be copied\n", bytes);
    } else if (memcmp(m + 4, "vtpv", 4)) {
        /* For Apple's driver, which counts the surfaces the host holds ('rels', '-srf'); ours has nothing to do for it. */
    } else {
        const bool sent = write(device, m, bytes) == (ssize_t)bytes;
        if (verbose || !sent) fprintf(stderr, "  <- %s %zu bytes%s%s\n", code(m, text), bytes, sent ? "" : ": ", sent ? "" : strerror(errno));
    }
    free(m);
}

static CFNumberRef number(int32_t v) { return CFNumberCreate(NULL, kCFNumberSInt32Type, &v); }
static CFDictionaryRef dictionary(const void **keys, const void **values, CFIndex count) {
    CFDictionaryRef d = CFDictionaryCreate(NULL, keys, values, count, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    for (CFIndex i = 0; i < count; ++i)
        CFRelease(values[i]);
    return d;
}
/* What programs hear when they ask how far the decoder goes (VTCopy...DecoderCapabilitiesDictionary); Safari tells websites. The level is the one of
 * the codec's own numbering. */
static CFDictionaryRef capabilities(const int32_t *profiles, CFIndex count, int32_t level) {
    const void *numbers[4], *names[4], *details[4];
    for (CFIndex i = 0; i < count; ++i) {
        const void *keys[] = {CFSTR("VTMaxDecodeLevel"), CFSTR("VTMaxPlaybackLevel")}, *values[] = {number(level), number(level)};
        numbers[i] = number(profiles[i]);
        names[i] = CFStringCreateWithFormat(NULL, NULL, CFSTR("%d"), profiles[i]);
        details[i] = dictionary(keys, values, 2);
    }
    const void *keys[] = {CFSTR("VTSupportedProfileArray"), CFSTR("VTPerProfileDetails"), CFSTR("VTMaxDecodeLevel"), CFSTR("VTMaxPlaybackLevel")};
    const void *values[] = {CFArrayCreate(NULL, numbers, count, &kCFTypeArrayCallBacks), dictionary(names, details, count), number(level), number(level)};
    for (CFIndex i = 0; i < count; ++i)
        CFRelease(numbers[i]), CFRelease(names[i]);
    return dictionary(keys, values, 4);
}
/* can: retained, taken over. */
static bool offer(CMVideoCodecType codec, CFStringRef name, CFStringRef identifier, CFDictionaryRef can) {
    const void *keys[] = {CFSTR("CMClassImplementationID"), CFSTR("CMClassImplementationName"), CFSTR("VTRating"), CFSTR("VTIsHardwareAccelerated"),
                          CFSTR("VTIsParavirtualizationAware"), CFSTR("VTDecoderCapabilities")};
    const void *values[] = {CFRetain(identifier), CFRetain(name), number(500), CFRetain(kCFBooleanTrue), CFRetain(kCFBooleanTrue), can};
    CFDictionaryRef info = dictionary(keys, values, can ? 6 : 5);
    const OSStatus status = VTRegisterVideoDecoderWithInfo(codec, info, decoder_create);
    CFRelease(info);
    if (status) fprintf(stderr, "decoder not registered: %d\n", (int)status);
    return !status;
}

static void deliver(HostSession session, const struct record *r, const uint8_t *m) {
    IOSurfaceRef surfaces[SURFACES] = {0};
    uint64_t ids[SURFACES] = {0};
    CFIndex count = 0;
    char text[5] = "";
    bool whole = true;
    for (uint32_t i = 0; i < r->surfaces && i < SURFACES; ++i) {
        surfaces[count] = r->port[i] ? IOSurfaceLookupFromMachPort(r->port[i]) : NULL;
        if (r->port[i]) mach_port_deallocate(mach_task_self(), r->port[i]);
        if (surfaces[count]) ids[count++] = r->id[i];
        else whole = false;
    }
    if (verbose) fprintf(stderr, "-> %s %u bytes, %u surfaces\n", code(m, text), r->bytes, r->surfaces);
    CMBlockBufferRef block = NULL;
    OSStatus status = whole ? CMBlockBufferCreateWithMemoryBlock(NULL, NULL, r->bytes, NULL, NULL, 0, r->bytes, kCMBlockBufferAssureMemoryNowFlag, &block) : -1;
    if (!status) status = CMBlockBufferReplaceDataBytes(m, block, 0, r->bytes);
    if (!status) status = VTParavirtualizationHostSessionDeliverMessageFromGuest(session, block, NULL, count ? surfaces : NULL, count ? ids : NULL, count);
    if (status) fprintf(stderr, "-> %s: %d%s\n", code(m, text), (int)status, whole ? "" : ", a surface is gone");
    if (block) CFRelease(block);
    for (CFIndex i = 0; i < count; ++i)
        CFRelease(surfaces[i]);
}

int main(int argc, char **argv) {
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    setvbuf(stderr, NULL, _IOLBF, 0);
    /* Before anything of VideoToolbox runs: it would ask the driver for a host, and that is this process. The driver refuses once it knows us. */
    device = open("/dev/malum-video", O_RDWR | O_CLOEXEC);
    if (device < 0) {
        if (errno == ENOENT) return 0; /* a kernel without the driver, or started with malum_video=0; launchd leaves it at that */
        perror("/dev/malum-video");
        return 1;
    }
    static const int32_t hevc[] = {1, 2, 3}, vp9[] = {0, 2}; /* Main, Main 10, still pictures; 8 and 10 bits */
    if (!offer(kCMVideoCodecType_H264, CFSTR("Malum H.264"), CFSTR("local.malum.videodecoder.avc"), NULL) ||
        !offer(kCMVideoCodecType_HEVC, CFSTR("Malum HEVC"), CFSTR("local.malum.videodecoder.hevc"), capabilities(hevc, 3, 153)) ||
        !offer(kCMVideoCodecType_VP9, CFSTR("Malum VP9"), CFSTR("local.malum.videodecoder.vp9"), capabilities(vp9, 2, 51)))
        return 1;
    HostSession session = NULL;
    const OSStatus status = VTParavirtualizationHostSessionCreate(^(CMBlockBufferRef message) { to_guest(message); }, &session);
    if (status) {
        fprintf(stderr, "no host session: %d\n", (int)status);
        return 1;
    }
    struct record *const r = malloc(sizeof(*r) + MOST);
    if (!r) return 1;
    fprintf(stderr, "ready\n");
    for (;;) {
        const ssize_t n = read(device, r, sizeof(*r) + MOST);
        if (n < 0 && errno == EINTR) continue;
        if (n < (ssize_t)(sizeof(*r) + HEAD) || (size_t)n != sizeof(*r) + r->bytes) {
            perror("read");
            return 1;
        }
        @autoreleasepool {
            deliver(session, r, (const uint8_t *)(r + 1));
        }
    }
}
