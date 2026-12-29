/* What VideoToolbox and CoreMedia of 26C91 export without a header. The classes of a decoder are as in Apple's AppleH264SW.bundle, whose tables
 * were read in memory; WebKit's VP9 decoder uses the same ones. */
#pragma once
#include <CoreMedia/CoreMedia.h>
#include <IOSurface/IOSurfaceRef.h>
#include <VideoToolbox/VideoToolbox.h>

typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef struct OpaqueCMBaseClass *CMBaseClassID;
typedef struct OpaqueVTVideoDecoder *VTVideoDecoderRef;
typedef struct OpaqueVTVideoDecoderSession *VTVideoDecoderSession;
typedef struct OpaqueVTVideoDecoderFrame *VTVideoDecoderFrame;

struct base_class {
    uintptr_t version; /* 1 */
    size_t storage;    /* bytes behind the object */
    Boolean (*equal)(CMBaseObjectRef, CMBaseObjectRef);
    OSStatus (*invalidate)(CMBaseObjectRef);
    void (*finalize)(CMBaseObjectRef);
    CFStringRef (*describe)(CMBaseObjectRef);
    OSStatus (*copy_property)(CMBaseObjectRef, CFStringRef key, CFAllocatorRef, void *value);
    OSStatus (*set_property)(CMBaseObjectRef, CFStringRef key, CFTypeRef value);
    OSStatus (*notification_barrier)(CMBaseObjectRef);
    const void *protocols;
};
struct decoder_class {
    uintptr_t version; /* 3 */
    OSStatus (*start)(VTVideoDecoderRef, VTVideoDecoderSession, CMVideoFormatDescriptionRef);
    OSStatus (*decode)(VTVideoDecoderRef, VTVideoDecoderFrame, CMSampleBufferRef, VTDecodeFrameFlags, VTDecodeInfoFlags *);
    OSStatus (*copy_supported_properties)(VTVideoDecoderRef, CFDictionaryRef *);
    OSStatus (*set_properties)(VTVideoDecoderRef, CFDictionaryRef);
    OSStatus (*copy_serializable_properties)(VTVideoDecoderRef, CFDictionaryRef *);
    Boolean (*accepts)(VTVideoDecoderRef, CMVideoFormatDescriptionRef);
    OSStatus (*finish)(VTVideoDecoderRef);
    void *tiles[3];
    void *reserved[4];
};
struct decoder_table {
    const void *reserved;
    const struct base_class *base;
    const struct decoder_class *decoder;
};

extern CMBaseClassID VTVideoDecoderGetClassID(void);
extern OSStatus CMDerivedObjectCreate(CFAllocatorRef, const struct decoder_table *, CMBaseClassID, VTVideoDecoderRef *out);
extern void *CMBaseObjectGetDerivedStorage(const void *object);
extern OSStatus VTDecoderSessionSetPixelBufferAttributes(VTVideoDecoderSession, CFDictionaryRef);
extern OSStatus VTDecoderSessionCreatePixelBuffer(VTVideoDecoderSession, VTVideoDecoderFrame, CVPixelBufferRef *out);
extern OSStatus VTDecoderSessionEmitDecodedFrame(VTVideoDecoderSession, VTVideoDecoderFrame, OSStatus, VTDecodeInfoFlags, CVImageBufferRef);

typedef OSStatus (*CreateDecoder)(FourCharCode codec, CFAllocatorRef allocator, VTVideoDecoderRef *out);
extern OSStatus VTRegisterVideoDecoderWithInfo(CMVideoCodecType codec, CFDictionaryRef info, CreateDecoder create);

typedef struct OpaqueHostSession *HostSession;
extern OSStatus VTParavirtualizationHostSessionCreate(void (^to_guest)(CMBlockBufferRef message), HostSession *out);
extern OSStatus VTParavirtualizationHostSessionDeliverMessageFromGuest(HostSession session, CMBlockBufferRef message, void *unused,
                                                                       const IOSurfaceRef *surfaces, const uint64_t *ids, CFIndex count);
