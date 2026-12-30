/* develop-test OUT.2vuy RAW...: develops the raw frames one after the other, writes the last picture, and prints how long the GPU took. */
#import "develop.h"
#import <Foundation/Foundation.h>
#include <mach/mach_time.h>
#include <stdio.h>

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 3) return fprintf(stderr, "develop-test OUT.2vuy RAW...\n"), 2;
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        printf("device: %s\n", device.name.UTF8String);
        NSError *error = nil;
        Developer *developer = [[Developer alloc] initWithDevice:device error:&error];
        if (!developer) return printf("no developer: %s\n", error.description.UTF8String), 1;
        id<MTLBuffer> raw = [device newBufferWithLength:kDevelopRawBytes options:MTLResourceStorageModeShared];
        id<MTLBuffer> out = [device newBufferWithLength:kDevelopOutBytes options:MTLResourceStorageModeShared];
        struct develop_settings settings = {1.14f, 1.95f, 4.0f, 8.4f, 1};
        mach_timebase_info_data_t base;
        mach_timebase_info(&base);
        for (int i = 2; i < argc; ++i) {
            FILE *f = fopen(argv[i], "rb");
            if (!f || fread(raw.contents, 1, kDevelopRawBytes, f) != kDevelopRawBytes) return printf("%s: no frame\n", argv[i]), 1;
            fclose(f);
            const uint64_t t = mach_absolute_time();
            if ((error = [developer develop:raw into:out with:settings])) return printf("failed: %s\n", error.description.UTF8String), 1;
            printf("%.2f ms\n", (double)(mach_absolute_time() - t) * base.numer / base.denom / 1e6);
            settings.fresh = 0;
        }
        FILE *f = fopen(argv[1], "wb");
        if (!f || fwrite(out.contents, 1, kDevelopOutBytes, f) != kDevelopOutBytes || fclose(f)) return 1;
    }
    return 0;
}
