// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared layout for the opt-in OPD2515 framebuffer content sampler.
#pragma once
#include <stdint.h>

enum {
    kOpdContentRing = 16,
    kOpdContentFields = 12,
    kOpdContentKind = 0,       // 0 copied surface, 1 blank frame
    kOpdContentTime = 1,       // seconds since boot
    kOpdContentWidth = 2,
    kOpdContentHeight = 3,
    kOpdContentStride = 4,
    kOpdContentFormat = 5,
    kOpdContentSamples = 6,
    kOpdContentNonBlack = 7,
    kOpdContentOpaque = 8,
    kOpdContentTransparent = 9,
    kOpdContentOther = 10,
    kOpdContentValid = 11
};
