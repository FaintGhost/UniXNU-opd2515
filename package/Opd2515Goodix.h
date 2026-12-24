// SPDX-License-Identifier: BSD-2-Clause-Patent
// Calibration and matrix layout from OPPO-Pad-Mini-macOS-Release 2cae5f8,
// Opd2515TouchProbe.cpp. See goodix/LICENSE for attribution.
#pragma once
#include "goodix/Opd2515TouchHbp.h"

// Touch Screen report 3 from UniXNU/ShengHidInput 1140614 (BSD-2-Clause-Patent).
#define FINGER_DESC \
    0x09,0x22,0xa1,0x02, 0x09,0x42,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x01,0x81,0x02, 0x09,0x47,0x81,0x02, 0x75,0x06,0x95,0x01,0x81,0x03, \
    0x09,0x51,0x75,0x08,0x95,0x01,0x15,0x00,0x26,0xff,0x00,0x81,0x02, \
    0x05,0x01,0x09,0x30,0x15,0x00,0x26,0xff,0x7f,0x75,0x10,0x95,0x01,0x81,0x02, 0x09,0x31,0x81,0x02, 0x05,0x0d, 0xc0,
static const unsigned char touchDescriptor[]={
    0x05,0x0d,0x09,0x04,0xa1,0x01,0x85,0x03,
    FINGER_DESC FINGER_DESC FINGER_DESC FINGER_DESC FINGER_DESC
    FINGER_DESC FINGER_DESC FINGER_DESC FINGER_DESC FINGER_DESC
    0x09,0x54,0x75,0x08,0x95,0x01,0x15,0x00,0x26,0xff,0x00,0x81,0x02,0xc0
};
#undef FINGER_DESC

namespace opd2515 {
// Allocate once on the heap. Matrix processing must not use the kernel stack for state.
struct GoodixFrames {
    static constexpr unsigned cells = 32 * 48;
    static constexpr unsigned bytes = 20 + cells * 2;
    opd2515_touch::HbpEngineState engine;
    int32_t baseline[cells] = {};
    int32_t delta[cells];
    unsigned calibrated = 0;
    uint16_t last = 0;

    GoodixFrames() { opd2515_touch::initHbpEngine(engine); }
    static uint16_t le16(const uint8_t *p) { return p[0] | (uint16_t(p[1]) << 8); }

    bool decode(const uint8_t *frame, unsigned size, uint32_t nowMs, opd2515_touch::HbpFrameOutput &out) {
        if (!frame || size < bytes || frame[0] != 0x80 || frame[1] == 5 || le16(frame + 6) < bytes) return false;
        const uint16_t seq = le16(frame + 12);
        if (calibrated && seq == last) return false;
        last = seq;
        const uint8_t *matrix = frame + 20;
        if (calibrated < 56) {
            // Discard 40 settling frames, then sum 16 frames to form the Q4 baseline.
            if (calibrated >= 40)
                for (unsigned i = 0; i < cells; ++i) baseline[i] += le16(matrix + i * 2);
            ++calibrated;
            return false;
        }
        for (unsigned i = 0; i < cells; ++i) delta[i] = le16(matrix + i * 2) - (baseline[i] >> 4);
        opd2515_touch::hbpApplyMaskedCmr(engine, delta, 32, 48);
        bool quiet = true;
        for (unsigned i = 0; i < cells; ++i) {
            delta[i] = -delta[i]; // Touch reduces mutual capacitance on the BOE panel.
            if (delta[i] >= engine.cfg.thresh / 2 || delta[i] <= -engine.cfg.thresh / 2) quiet = false;
        }
        if (quiet) {
            for (unsigned i = 0; i < cells; ++i)
                baseline[i] += ((le16(matrix + i * 2) << 4) - baseline[i]) >> 6;
        }
        opd2515_touch::processHbpFrame(engine, delta, 32, 48, nowMs, out);
        return true;
    }
};

// iPadOS report 3 layout from UniXNU/ShengHidInput 1140614. Match releases by
// contact ID, keeping Touch Valid set through the final tip-up sample.
struct Digitizer {
    struct Contact { uint8_t flags, id, xLo, xHi, yLo, yHi; };
    struct Report { uint8_t id; Contact fingers[10]; uint8_t count; };
    static_assert(sizeof(Report) == 62, "24A446 touch report");
    Contact previous[5] = {};

    static unsigned axis(int value, int max) {
        return (unsigned(value) * 32767 + unsigned(max / 2)) / unsigned(max);
    }
    bool encode(const opd2515_touch::HbpFrameOutput &frame, Report &out) {
        if (frame.count > 5) return false;
        Contact next[5] = {};
        out = {};
        out.id = 3;
        for (unsigned i = 0; i < frame.count; ++i) {
            const unsigned id = frame.ids[i];
            if (id >= 5 || next[id].flags || unsigned(frame.xs[i]) > 1679 || unsigned(frame.ys[i]) > 2519) return false;
            if (frame.cancelMask & (1u << id)) continue;
            const unsigned x = axis(frame.xs[i], 1679), y = axis(frame.ys[i], 2519);
            next[id] = {3, uint8_t(id + 1), uint8_t(x), uint8_t(x >> 8), uint8_t(y), uint8_t(y >> 8)};
            out.fingers[out.count++] = next[id];
        }
        for (unsigned id = 0; id < 5; ++id) {
            if (previous[id].flags && !next[id].flags) {
                Contact up = previous[id];
                up.flags = 2;
                out.fingers[out.count++] = up;
            }
            previous[id] = next[id];
        }
        return out.count != 0;
    }
};
}
