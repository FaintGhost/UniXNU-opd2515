// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2515 BATTMGR IDs and units from GuangYiDing/OPPO-Pad-Mini-macOS-Release
// 2cae5f8, board/opd2515/package/Opd2515Battery.cpp. See goodix/LICENSE.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace opd2515 {
// PMIC_RTR_SOCCP_APPS uses little-endian 32-bit words. Only issue GETs.
struct BatteryPoll {
    struct Query { uint32_t op, property; };
    static constexpr Query queries[] = {{0x30, 0}, {0x30, 2}, {0x30, 4}, {0x30, 7},
                                        {0x30, 9}, {0x30, 12}, {0x32, 0}};
    static constexpr unsigned count = sizeof(queries) / sizeof(queries[0]);
    struct Request { uint32_t owner, type, op, battery, property, value; };
    struct Reply { uint32_t owner, type, op, property; int32_t value, result; };
    static_assert(sizeof(Request) == 24 && sizeof(Reply) == 24);
    enum class Result { Ignore, Next, Complete, Failed };
    unsigned cursor = 0;
    bool pending = false;
    int32_t raw[count] = {};

    bool request(Request &out) {
        if (pending || cursor >= count) return false;
        out = {0x800a, 1, queries[cursor].op, 0, queries[cursor].property, 0};
        pending = true;
        return true;
    }
    Result receive(const void *data, size_t length) {
        if (!pending || !data || length != sizeof(Reply)) return Result::Ignore;
        Reply r;
        memcpy(&r, data, sizeof(r));
        if (r.owner != 0x800a || r.type != 1 || r.op != queries[cursor].op ||
            r.property != queries[cursor].property) return Result::Ignore;
        pending = false;
        if (r.result) { cursor = count + 1; return Result::Failed; }
        raw[cursor++] = r.value;
        if (cursor < count) return Result::Next;
        if (raw[0] < 1 || raw[0] > 4 || raw[1] != 1 || raw[2] < 0 || raw[2] > 10000 ||
            raw[3] <= 0 || raw[5] < -2000 || raw[5] > 8000 || (raw[6] != 0 && raw[6] != 1)) {
            cursor = count + 1;
            return Result::Failed;
        }
        return Result::Complete;
    }
    // Read only after Complete. Discard the poll on transport timeout or error.
    int percent() const { return (raw[2] + 50) / 100; }
    int millivolts() const { return raw[3] / 1000; }
    int milliamps() const { return -(raw[4] / 1000); }
};
}
