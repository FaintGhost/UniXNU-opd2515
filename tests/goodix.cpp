// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include "../package/Opd2515Goodix.h"

int main() {
    // Parse the report size and count globals just as the HID parser does.
    unsigned bits = 0, width = 0, count = 0, id = 0;
    for (size_t i = 0; i < sizeof(touchDescriptor);) {
        unsigned tag = touchDescriptor[i++];
        unsigned length = (tag & 3) == 3 ? 4 : tag & 3;
        assert(i + length <= sizeof(touchDescriptor));
        if (tag == 0x85) id = touchDescriptor[i];
        if (tag == 0x75) width = touchDescriptor[i];
        if (tag == 0x95) count = touchDescriptor[i];
        if (tag == 0x81) bits += width * count;
        i += length;
    }
    assert(id == 3 && bits == (sizeof(opd2515::Digitizer::Report) - 1) * 8);
    using namespace opd2515;
    static GoodixFrames frames;
    static uint8_t raw[GoodixFrames::bytes] = {0x80};
    raw[6] = sizeof(raw) & 255;
    raw[7] = sizeof(raw) >> 8;
    for (unsigned i = 0; i < GoodixFrames::cells; ++i) raw[21 + 2*i] = 16;
    opd2515_touch::HbpFrameOutput points = {};
    assert(!frames.decode(raw, sizeof(raw) - 1, 0, points));
    raw[6]--;
    assert(!frames.decode(raw, sizeof(raw), 0, points));
    raw[6]++;
    raw[1] = 5;
    assert(!frames.decode(raw, sizeof(raw), 0, points));
    raw[1] = 0;
    for (unsigned i = 0; i < 56; ++i) {
        raw[12] = i;
        assert(!frames.decode(raw, sizeof(raw), i * 8, points));
    }
    assert(frames.calibrated == 56 && !frames.decode(raw, sizeof(raw), 448, points));
    raw[12]++;
    assert(frames.decode(raw, sizeof(raw), 456, points) && !points.count);
    raw[12] = raw[13] = 0xff;
    assert(frames.decode(raw, sizeof(raw), 458, points));
    raw[12] = raw[13] = 0;
    assert(frames.decode(raw, sizeof(raw), 460, points));
    assert(!frames.decode(raw, sizeof(raw), 461, points));
    for (int r = 15; r <= 16; ++r)
        for (int c = 23; c <= 24; ++c) raw[21 + 2*(r*48+c)] = 15;
    for (unsigned i = 0; i < 4; ++i) {
        raw[12]++;
        assert(frames.decode(raw, sizeof(raw), 464 + i * 8, points));
    }
    assert(points.count == 1 && points.xs[0] > 760 && points.xs[0] < 920);
    assert(points.ys[0] > 1180 && points.ys[0] < 1340);
    Digitizer device;
    Digitizer::Report report;
    assert(device.encode(points, report) && report.id == 3 && report.count == 1 && report.fingers[0].flags == 3);
    assert(device.encode({}, report) && report.count == 1 && report.fingers[0].flags == 2);
    assert(!device.encode({}, report));
    points = {};
    points.count = 2;
    points.ids[1] = 4;
    points.xs[1] = 1679;
    points.ys[1] = 2519;
    assert(device.encode(points, report) && report.count == 2 && report.fingers[1].xHi == 127 && report.fingers[1].yLo == 255);
    points.ids[0] = 4;
    points.ids[1] = 0;
    points.xs[0] = 1610;
    points.ys[0] = 2410;
    points.xs[1] = 38;
    points.ys[1] = 70;
    assert(device.encode(points, report) && report.count == 2);
    assert(report.fingers[0].id == 5 && report.fingers[1].id == 1);
    points.xs[0] = 1680;
    assert(!device.encode(points, report));
    points.xs[0] = 1610;
    points.ids[1] = 4;
    assert(!device.encode(points, report));
    points.count = 1;
    assert(device.encode(points, report) && report.count == 2);
    assert(report.fingers[0].id == 5 && report.fingers[1].id == 1 && report.fingers[1].flags == 2);
    points.cancelMask = 1 << 4;
    assert(device.encode(points, report) && report.count == 1 && report.fingers[0].flags == 2);
}
