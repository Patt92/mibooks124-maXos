/* A decoder VideoToolbox can use: it asks the session for a picture, fills it and hands it back. The work is done by Apple's software decoder in a
 * session of its own; the decoder of the chip is to take that place. Unlike Apple's decoders this one takes its pictures one by one from the
 * session, as is necessary when the program that shows them is another one: the pool of the session is empty then. */
#include "decoder.h"

#include <CoreVideo/CoreVideo.h>
#include <stdio.h>
#include <string.h>

struct state {
    VTVideoDecoderSession session; /* not retained: it owns the decoder */
    VTDecompressionSessionRef inner;
    CMVideoFormatDescriptionRef format; /* of inner */
};

static struct state *state_of(const void *decoder) { return CMBaseObjectGetDerivedStorage(decoder); }

static OSStatus copy_picture(CVPixelBufferRef from, CVPixelBufferRef to) {
    if (CVPixelBufferGetPixelFormatType(from) != CVPixelBufferGetPixelFormatType(to) || CVPixelBufferGetWidth(from) != CVPixelBufferGetWidth(to) ||
        CVPixelBufferGetHeight(from) != CVPixelBufferGetHeight(to) || CVPixelBufferGetPlaneCount(from) != CVPixelBufferGetPlaneCount(to))
        return kVTPixelTransferNotSupportedErr;
    if (CVPixelBufferLockBaseAddress(from, kCVPixelBufferLock_ReadOnly)) return kVTAllocationFailedErr;
    const CVReturn locked = CVPixelBufferLockBaseAddress(to, 0);
    for (size_t plane = 0; !locked && plane < CVPixelBufferGetPlaneCount(from); ++plane) {
        const uint8_t *in = CVPixelBufferGetBaseAddressOfPlane(from, plane);
        uint8_t *out = CVPixelBufferGetBaseAddressOfPlane(to, plane);
        const size_t have = CVPixelBufferGetBytesPerRowOfPlane(from, plane), room = CVPixelBufferGetBytesPerRowOfPlane(to, plane);
        for (size_t y = 0; y < CVPixelBufferGetHeightOfPlane(from, plane); ++y)
            memcpy(out + y * room, in + y * have, have < room ? have : room);
    }
    if (!locked) CVPixelBufferUnlockBaseAddress(to, 0);
    CVPixelBufferUnlockBaseAddress(from, kCVPixelBufferLock_ReadOnly);
    return locked ? kVTAllocationFailedErr : noErr;
}

static void decoded(void *decoder, void *frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef picture, CMTime time, CMTime duration) {
    (void)time, (void)duration;
    struct state *const s = state_of(decoder);
    CVPixelBufferRef out = NULL;
    if (!status && picture) status = VTDecoderSessionCreatePixelBuffer(s->session, frame, &out);
    if (!status && picture) status = copy_picture(picture, out);
    if (!status && picture) CVBufferPropagateAttachments(picture, out);
    (void)VTDecoderSessionEmitDecodedFrame(s->session, frame, status, flags & ~(VTDecodeInfoFlags)kVTDecodeInfo_ImageBufferModifiable, status ? NULL : out);
    CVPixelBufferRelease(out);
}

static CFDictionaryRef attributes(CMVideoFormatDescriptionRef format, OSType pixels) {
    const CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);
    CFNumberRef type = CFNumberCreate(NULL, kCFNumberSInt32Type, &pixels), width = CFNumberCreate(NULL, kCFNumberSInt32Type, &size.width),
                height = CFNumberCreate(NULL, kCFNumberSInt32Type, &size.height);
    CFDictionaryRef surface = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void *keys[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferIOSurfacePropertiesKey};
    const void *values[] = {type, width, height, surface};
    CFDictionaryRef all = CFDictionaryCreate(NULL, keys, values, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFRelease(type), CFRelease(width), CFRelease(height), CFRelease(surface);
    return all;
}
/* 10 bits a sample if the stream has them: hvcC says so in its 18th byte. */
static OSType pixels_of(CMVideoFormatDescriptionRef format) {
    CFDictionaryRef atoms = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    CFDataRef hvcc = atoms && CFGetTypeID(atoms) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(atoms, CFSTR("hvcC")) : NULL;
    const bool deep = hvcc && CFGetTypeID(hvcc) == CFDataGetTypeID() && CFDataGetLength(hvcc) > 17 && (CFDataGetBytePtr(hvcc)[17] & 7) != 0;
    return deep ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
}

static void end_inner(struct state *s) {
    if (s->inner) {
        VTDecompressionSessionInvalidate(s->inner);
        CFRelease(s->inner);
    }
    if (s->format) CFRelease(s->format);
    s->inner = NULL;
    s->format = NULL;
}
static OSStatus start(VTVideoDecoderRef decoder, VTVideoDecoderSession session, CMVideoFormatDescriptionRef format) {
    state_of(decoder)->session = session;
    CFDictionaryRef picture = attributes(format, pixels_of(format));
    const OSStatus status = VTDecoderSessionSetPixelBufferAttributes(session, picture);
    const CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);
    fprintf(stderr, "decoder started: %d x %d, %d\n", size.width, size.height, (int)status);
    CFRelease(picture);
    return status;
}
/* Apple's decoder takes only samples whose description equals the one it was started with, and that of the samples is packed differently from the
 * one start() gets. So the first sample starts it, and one with other parameters starts it again: such a sample is one others do not refer across. */
static OSStatus start_inner(VTVideoDecoderRef decoder, CMVideoFormatDescriptionRef format) {
    struct state *const s = state_of(decoder);
    if (s->inner && s->format && CFEqual(s->format, format)) return noErr;
    if (s->inner) (void)VTDecompressionSessionWaitForAsynchronousFrames(s->inner);
    end_inner(s);
    CFDictionaryRef picture = attributes(format, pixels_of(format));
    const void *key = kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder, *no = kCFBooleanFalse;
    CFDictionaryRef software = CFDictionaryCreate(NULL, &key, &no, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const VTDecompressionOutputCallbackRecord record = {decoded, decoder};
    const OSStatus status = VTDecompressionSessionCreate(NULL, format, software, picture, &record, &s->inner);
    if (!status) s->format = (CMVideoFormatDescriptionRef)CFRetain(format);
    else fprintf(stderr, "no software decoder: %d\n", (int)status);
    CFRelease(software);
    CFRelease(picture);
    return status;
}
static OSStatus decode(VTVideoDecoderRef decoder, VTVideoDecoderFrame frame, CMSampleBufferRef sample, VTDecodeFrameFlags flags, VTDecodeInfoFlags *info) {
    if (info) *info = 0;
    CMVideoFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
    if (!format) return kVTVideoDecoderBadDataErr;
    OSStatus status = start_inner(decoder, format);
    /* Returns when the frame is decoded; decoded() above tells the session. */
    if (!status) status = VTDecompressionSessionDecodeFrame(state_of(decoder)->inner, sample, flags & kVTDecodeFrame_DoNotOutputFrame, frame, NULL);
    return status;
}
static OSStatus finish(VTVideoDecoderRef decoder) {
    struct state *const s = state_of(decoder);
    return s->inner ? VTDecompressionSessionWaitForAsynchronousFrames(s->inner) : noErr;
}
static Boolean accepts(VTVideoDecoderRef decoder, CMVideoFormatDescriptionRef format) {
    (void)decoder, (void)format;
    return true; /* see start_inner */
}
static OSStatus copy_supported(VTVideoDecoderRef decoder, CFDictionaryRef *out) {
    (void)decoder;
    *out = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    return *out ? noErr : kVTAllocationFailedErr;
}
static OSStatus invalidate(CMBaseObjectRef object) {
    end_inner(state_of(object));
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
    (void)codec;
    static const struct base_class base = {.version = 1, .storage = sizeof(struct state), .invalidate = invalidate, .finalize = finalize, .describe = describe,
                                           .copy_property = copy_property, .set_property = set_property};
    static const struct decoder_class class = {.version = 3, .start = start, .decode = decode, .copy_supported_properties = copy_supported, .accepts = accepts,
                                               .finish = finish};
    static const struct decoder_table table = {.base = &base, .decoder = &class};
    const OSStatus status = CMDerivedObjectCreate(allocator, &table, VTVideoDecoderGetClassID(), out);
    if (!status) memset(state_of(*out), 0, sizeof(struct state));
    return status;
}
