// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#import <CoreVideo/CoreVideo.h>

// Main queue only. On success the caller owns one completed output buffer.
// The tightly packed mirror remains available for immediate RFB fallback.
CVPixelBufferRef tv122MetalFrame(CVPixelBufferRef input, int q, size_t w, size_t h, void *mirror, bool full)
    CF_RETURNS_RETAINED;
bool tv122MetalReady(void);
bool tv123MetalDisabled(void);
