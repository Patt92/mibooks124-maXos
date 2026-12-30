#pragma once
/* The front camera's raw frames into pictures, on the GPU: 10-bit Bayer (BGGR, upside down) in, 2vuy (BT.709, video range) out, upright. */

#include <Metal/Metal.h>
#include <stdint.h>

enum { kDevelopWidth = 1280, kDevelopHeight = 720, kDevelopRawBytes = 1280 * 5 / 4 * 720, kDevelopOutBytes = 1280 * 720 * 2 };

/* As the shader sees it. */
struct develop_settings {
    float red, blue;  /* against green */
    float brightness; /* 1: the sensor's full scale is white */
    float noise;      /* standard deviation of a dark pixel, in the sensor's steps */
    uint32_t fresh;   /* 1: the picture before this one tells nothing */
};

@interface Developer : NSObject
- (instancetype)initWithDevice:(id<MTLDevice>)device error:(NSError **)error;
/* Both of whole pages. Waits until the GPU has finished; nil: it has. */
- (NSError *)develop:(id<MTLBuffer>)raw into:(id<MTLBuffer>)out with:(struct develop_settings)settings;
/* The steadied frame: one 16-bit value per pixel, 64 to a step of the sensor, upright (red first). For the exposure control. */
@property(readonly) const uint16_t *steady;
@end
