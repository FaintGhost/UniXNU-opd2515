// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace opd2515 {
// PMK8550 PON_HLOS INT_RT_STS. Consumer report order is Power, Volume Up.
struct Buttons {
    uint8_t candidate = 0;
    uint8_t held = 0;
    bool armed = false;

    bool sample(uint8_t status) {
        const uint8_t mask = ((status >> 7) & 1) | ((status >> 5) & 2);
        // Ignore the boot key until a release. Confirm both edges twice.
        if (!armed) {
            armed = mask == 0;
            return false;
        }
        if (mask != candidate) {
            candidate = mask;
            return false;
        }
        if (mask == held) return false;
        held = mask;
        return true;
    }
};

inline bool isPon(uint32_t mapping, uint32_t owner) {
    return (mapping & 0xfff) == 0x013 && (owner & 7) == 0;
}
}
