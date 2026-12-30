/* malum-camerad: the front camera for macOS's programs. It sleeps until one of them wants pictures; then the kernel gives it raw frames, the GPU makes
 * pictures of them right in the memory macOS's camera service shows, and exposure and colours follow the scene. Root only, by the device it opens. */
#import "develop.h"
#include "../malum-kext/mibooks/camera_device.h"
#include "light.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static void say(const char *what, int error) {
    char when[32];
    const time_t now = time(NULL);
    strftime(when, sizeof(when), "%F %T", localtime(&now));
    if (error) fprintf(stderr, "%s %s: %s\n", when, what, strerror(error));
    else fprintf(stderr, "%s %s\n", when, what);
}
static id<MTLBuffer> wrap(id<MTLDevice> device, uint64_t address, uint32_t bytes) {
    return [device newBufferWithBytesNoCopy:(void *)address length:bytes options:MTLResourceStorageModeShared deallocator:nil];
}

/* From the first wish for pictures to the last. False: give up, launchd starts the program anew. */
static bool serve(int camera, Developer *developer, NSArray<id<MTLBuffer>> *raw, NSArray<id<MTLBuffer>> *pictures) {
    struct light light = light_begin();
    struct malum_camera_capture start = {.source = MALUM_CAMERA_PICTURE, .exposure = light.lines, .gain = light.gain};
    if (ioctl(camera, MALUM_CAMERA_START, &start)) return say("start", errno), false;
    if (start.stage) {
        fprintf(stderr, "the camera does not start: step %u, reason %u\n", start.stage, start.reason);
        return false;
    }
    say("on", 0);
    unsigned pictures_sent = 0, skipped = 0, empty = 0;
    bool good = true, fresh = true;
    for (;;) @autoreleasepool {
        struct malum_camera_demand demand = {.ms = 0};
        if (ioctl(camera, MALUM_CAMERA_DEMAND, &demand)) { say("demand", errno); good = false; break; }
        if (!demand.wanted) break;
        struct malum_camera_frame frame = {.ms = 500};
        if (ioctl(camera, MALUM_CAMERA_WAIT, &frame)) { say("wait", errno); good = false; break; }
        if (!frame.sequence) {
            if (++empty == 6) { say("no frames any more", 0); good = false; break; }
            continue;
        }
        empty = 0;
        struct malum_camera_picture picture = {0};
        if (ioctl(camera, MALUM_CAMERA_LEND, &picture)) {
            if (errno != EAGAIN) { say("lend", errno); good = false; break; }
            ++skipped; /* macOS still has all buffers */
            continue;
        }
        const float gain = kLightGains[light.gain] / 256.0f;
        const struct develop_settings settings = {light.red, light.blue, light.brightness, 0.6f + 0.12f * gain, fresh};
        NSError *error = [developer develop:raw[frame.slot] into:pictures[picture.buffer] with:settings];
        picture.time_us = frame.time_us;
        picture.keep = error != nil;
        if (ioctl(camera, MALUM_CAMERA_SEND, &picture)) { say("send", errno); good = false; break; }
        if (error) { say(error.description.UTF8String, 0); good = false; break; }
        fresh = false;
        if (++pictures_sent % 4 == 0 && light_follow(&light, light_look(developer.steady, kDevelopWidth, kDevelopHeight))) {
            struct malum_camera_light set = {light.lines, light.gain};
            if (ioctl(camera, MALUM_CAMERA_LIGHT, &set)) say("exposure", errno);
        }
        if (pictures_sent == 90)
            fprintf(stderr, "exposure %u lines, gain step %u, brightness %.2f, red %.2f, blue %.2f\n", light.lines, light.gain, light.brightness, light.red, light.blue);
    }
    if (ioctl(camera, MALUM_CAMERA_STOP)) say("stop", errno);
    fprintf(stderr, "%u pictures, %u skipped\n", pictures_sent, skipped);
    say("off", 0);
    return good;
}

int main(void) {
    @autoreleasepool {
        const int camera = open("/dev/malum-camera", O_RDWR | O_CLOEXEC);
        if (camera < 0) {
            if (errno == ENOENT) return 0; /* malum_camera=0 */
            return say("/dev/malum-camera", errno), 1;
        }
        struct malum_camera_map map = {0};
        if (ioctl(camera, MALUM_CAMERA_MAP, &map)) {
            const int error = errno;
            say("map", error);
            return error != ENOTTY; /* ENOTTY: an older kernel, trying again is no use */
        }
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        NSError *error = nil;
        Developer *developer = device ? [[Developer alloc] initWithDevice:device error:&error] : nil;
        if (!developer) return say(error ? error.description.UTF8String : "no GPU", 0), 1;
        NSMutableArray *raw = [NSMutableArray new], *pictures = [NSMutableArray new];
        for (int i = 0; i < MALUM_CAMERA_SLOTS; ++i) {
            id<MTLBuffer> b = wrap(device, map.raw + (uint64_t)i * map.raw_bytes, map.raw_bytes);
            if (!b) return say("raw memory", 0), 1;
            [raw addObject:b];
        }
        for (int i = 0; i < MALUM_CAMERA_PICTURES; ++i) {
            id<MTLBuffer> b = wrap(device, map.picture[i], map.picture_bytes);
            if (!b) return say("picture memory", 0), 1;
            [pictures addObject:b];
        }
        say("ready", 0);
        for (;;) {
            struct malum_camera_demand demand = {.ms = 60000};
            if (ioctl(camera, MALUM_CAMERA_DEMAND, &demand)) {
                if (errno == EINTR) continue;
                return say("demand", errno), 1;
            }
            if (demand.wanted && !serve(camera, developer, raw, pictures)) return 1;
        }
    }
}
