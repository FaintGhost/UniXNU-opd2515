// SPDX-License-Identifier: BSD-2-Clause-Patent
// Channel and intent sizes from GuangYiDing/OPPO-Pad-Mini-macOS-Release 2cae5f8.
#pragma once
#include "Opd2515BatteryPoll.h"
#include "qcom/QcomGlink.h"

namespace opd2515 {
// One worker owns both the SOCCP link and the poll. Never send from an RX callback.
class BatteryLink {
    QcomGlinkChannel *channel = nullptr;
    uint8_t storage[8 * 560] = {};
    BatteryPoll poll;
    BatteryPoll::Result result = BatteryPoll::Result::Ignore;
    uint64_t deadline = 0;
    bool active = false;

    static void state(void *ctx, QcomGlinkChannel *, int up) {
        auto &self = *static_cast<BatteryLink *>(ctx);
        if (!up && self.active) self.result = BatteryPoll::Result::Failed;
    }
    static void receive(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t len) {
        auto &self = *static_cast<BatteryLink *>(ctx);
        if (!self.active || self.result != BatteryPoll::Result::Ignore) return;
        self.result = self.poll.receive(data, len);
    }
public:
    bool attach(QcomGlink &link) {
        const QcomGlinkClient client = {state, receive};
        if (channel) return false;
        channel = qcom_glink_channel(&link, "PMIC_RTR_SOCCP_APPS", 560, 8, storage, &client, this, 1);
        return channel != nullptr;
    }
    bool begin(uint64_t nowMs) {
        if (!channel || !channel->up || active) return false;
        poll = {};
        result = BatteryPoll::Result::Ignore;
        deadline = nowMs + 2000;
        active = true;
        return true;
    }
    // Call after qcom_glink_poll, including on timeout. Only Complete replaces the snapshot.
    BatteryPoll::Result step(QcomGlink &link, uint64_t nowMs, BatteryPoll &snapshot) {
        using Result = BatteryPoll::Result;
        if (!active) return Result::Ignore;
        if (link.broken || !channel->up || nowMs >= deadline) result = Result::Failed;
        if (result == Result::Complete || result == Result::Failed) {
            active = false;
            if (result == Result::Complete) snapshot = poll;
            return result;
        }
        if (poll.pending) return Result::Ignore;
        BatteryPoll::Request req;
        if (!poll.request(req)) { active = false; return Result::Failed; }
        result = Result::Ignore;
        int rc = qcom_glink_send(&link, channel, &req, sizeof(req));
        if (rc == QcomGlinkOk) return Result::Next;
        poll.pending = false;
        if (rc == QcomGlinkAgain) return Result::Ignore;
        active = false;
        return Result::Failed;
    }
};
}
