// SPDX-License-Identifier: BSD-2-Clause-Patent
// SOCCP SMEM items from GuangYiDing/OPPO-Pad-Mini-macOS-Release 2cae5f8, Opd2515Rproc.cpp.
#pragma once
#include "Opd2515BatteryLink.h"
#include "qcom/QcomSmem.h"
#include "qcom/QcomSmp2p.h"

namespace opd2515 {
// A single owner binds only the APPS/19 edge of the prebooted SOCCP.
struct SoccpBattery {
    QcomGlink link = {};
    BatteryLink battery;
    QcomSmp2p signals = {};
    static constexpr unsigned fifoBytes = 0x4000;

    // Caller owns TCSR mutex 3 while resolving or allocating SMEM items.
    bool attachLocked(const QcomSmem &mem, void (*kickGlink)(void *), void *ctx) {
        QcomSmemPartition part = {};
        if (link.tx.data || qcom_smem_partition(&mem, 0, 19, &part) != QcomSmemOk) return false;
        auto item = [&](uint16_t id, uint32_t bytes, bool allocate) -> volatile uint8_t * {
            uint32_t offset = 0, size = 0;
            int rc = qcom_smem_find(&mem, &part, id, &offset, &size);
            if (allocate && rc == QcomSmemMissing) {
                if (qcom_smem_alloc(&mem, &part, id, bytes) != QcomSmemOk) return nullptr;
                rc = qcom_smem_find(&mem, &part, id, &offset, &size);
            }
            if (rc != QcomSmemOk || (offset & 3) || size != bytes || offset < part.offset + 32 ||
                uint64_t(offset) + size > uint64_t(part.offset) + part.size) return nullptr;
            return mem.base + offset;
        };
        auto *in = reinterpret_cast<volatile uint32_t *>(item(617, QCOM_SMP2P_ITEM_BYTES, false));
        if (qcom_smp2p_check_in(in, 0, 19) != 0) return false;
        auto *out = reinterpret_cast<volatile uint32_t *>(item(616, QCOM_SMP2P_ITEM_BYTES, true));
        if (!out || out[0]) return false; // An existing APPS owner must not be reset.
        auto *desc = reinterpret_cast<volatile uint32_t *>(item(478, 32, true));
        auto *tx = item(479, fifoBytes, true);
        if (!desc || !tx || desc[0] || desc[1] || desc[2] || desc[3] >= fifoBytes || (desc[3] & 7)) return false;
        qcom_smp2p_init_out(&signals, out, 0, 19);
        if (qcom_smp2p_add_entry(&signals, "master-kernel") < 0) return false;
        signals.in = in;
        qcom_glink_init(&link, {desc+1, desc, tx, fifoBytes}, {desc+3, desc+2, nullptr, 0}, kickGlink, ctx);
        return battery.attach(link);
    }

    // SOCCP may create its RX FIFO after the APPS handshake starts.
    bool bindRxLocked(const QcomSmem &mem) {
        QcomSmemPartition part = {};
        uint32_t offset = 0, size = 0;
        if (!link.tx.data || link.rx.data || qcom_smem_partition(&mem, 0, 19, &part) != QcomSmemOk ||
            qcom_smem_find(&mem, &part, 480, &offset, &size) != QcomSmemOk || (offset & 3) ||
            size != fifoBytes || offset < part.offset + 32 || uint64_t(offset) + size > uint64_t(part.offset) + part.size) return false;
        qcom_glink_set_rx(&link, mem.base + offset, size);
        return true;
    }
};
}
