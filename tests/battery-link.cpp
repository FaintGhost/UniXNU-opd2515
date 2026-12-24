// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include "../package/Opd2515SoccpBattery.h"

using Poll = opd2515::BatteryPoll;
using Result = Poll::Result;

struct Gauge {
    unsigned requests = 0;
    Poll::Reply reply = {};
    static void receive(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
        auto &g = *static_cast<Gauge *>(ctx);
        const unsigned props[] = {0, 2, 4, 7, 9, 12, 0};
        const int values[] = {1, 1, 6248, 4053000, -512000, 2950, 1};
        unsigned i = g.requests++ % 7;
        Poll::Request req;
        assert(length == sizeof(req));
        memcpy(&req, data, length);
        assert(req.owner == 0x800a && req.type == 1 && !req.battery && !req.value);
        assert(req.op == (i == 6 ? 0x32u : 0x30u) && req.property == props[i]);
        g.reply = {req.owner, req.type, req.op, req.property, values[i], 0};
    }
};

int main() {
    // Synthetic SMEM v12 table with a single APPS/SOCCP partition.
    alignas(8) uint8_t bytes[0xc000] = {}, storage[560 * 8] = {};
    QcomSmem mem = {bytes, sizeof(bytes)};
    auto *toc = reinterpret_cast<uint32_t *>(bytes + 0xb000);
    auto *part = reinterpret_cast<uint32_t *>(bytes + 0x1000);
    toc[0] = 0x434f5424; toc[1] = toc[2] = 1;
    toc[8] = 0x1000; toc[9] = 0xa000; toc[11] = 19u << 16; toc[12] = 64;
    part[0] = 0x54525024; part[1] = toc[11]; part[2] = part[4] = toc[9]; part[3] = 32;
    opd2515::SoccpBattery edge;
    QcomSmemPartition region;
    assert(qcom_smem_partition(&mem, 0, 19, &region) == QcomSmemOk);
    assert(!edge.attachLocked(mem, nullptr, nullptr) && part[3] == 32);
    assert(qcom_smem_alloc(&mem, &region, 617, QCOM_SMP2P_ITEM_BYTES) == QcomSmemOk);
    QcomSmp2p peer = {};
    qcom_smp2p_init_out(&peer, part+12, 19, 0);
    assert(edge.attachLocked(mem, nullptr, nullptr) && !edge.attachLocked(mem, nullptr, nullptr));
    assert(!edge.bindRxLocked(mem));
    assert(qcom_smem_alloc(&mem, &region, 480, 16384) == QcomSmemOk);
    assert(edge.bindRxLocked(mem));
    QcomGlink soccp = {};
    auto &apps = edge.link;
    auto &battery = edge.battery;
    qcom_glink_init(&soccp, apps.rx, apps.tx, nullptr, nullptr);
    Gauge gauge;
    QcomGlinkClient client = {nullptr, Gauge::receive};
    auto *remote = qcom_glink_channel(&soccp, "PMIC_RTR_SOCCP_APPS", 560, 8, storage, &client, &gauge, 0);
    assert(remote && !battery.attach(apps) && !battery.begin(0));
    for (unsigned n = 0; n < 12; ++n) {
        assert(qcom_glink_poll(&apps) >= 0 && qcom_glink_poll(&soccp) >= 0);
    }
    assert(remote->up && battery.begin(100) && !battery.begin(101));
    Poll snapshot;
    for (unsigned i = 0; i < 7; ++i) {
        assert(battery.step(apps, 110+i, snapshot) == Result::Next);
        assert(battery.step(apps, 110+i, snapshot) == Result::Ignore && snapshot.cursor == 0);
        assert(qcom_glink_poll(&soccp) > 0 && gauge.requests == i+1);
        assert(qcom_glink_send(&soccp, remote, &gauge.reply, sizeof(gauge.reply)) == QcomGlinkOk);
        assert(qcom_glink_poll(&apps) > 0);
    }
    assert(battery.step(apps, 120, snapshot) == Result::Complete);
    assert(snapshot.percent() == 62 && snapshot.millivolts() == 4053 && snapshot.milliamps() == 512);
    assert(battery.begin(200) && battery.step(apps, 201, snapshot) == Result::Next);
    assert(qcom_glink_poll(&soccp) > 0 && gauge.requests == 8);
    assert(battery.step(apps, 2200, snapshot) == Result::Failed);
    assert(qcom_glink_send(&soccp, remote, &gauge.reply, sizeof(gauge.reply)) == QcomGlinkOk);
    assert(qcom_glink_poll(&apps) > 0 && battery.step(apps, 2201, snapshot) == Result::Ignore);
    assert(battery.begin(3000));
    apps.broken = 1;
    assert(battery.step(apps, 3001, snapshot) == Result::Failed && snapshot.percent() == 62);
}
