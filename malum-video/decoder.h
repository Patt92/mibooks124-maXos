#pragma once
#include "vt_private.h"

/* For VTRegisterVideoDecoderWithInfo: a decoder for H.264 or HEVC. */
OSStatus decoder_create(FourCharCode codec, CFAllocatorRef allocator, VTVideoDecoderRef *out);
