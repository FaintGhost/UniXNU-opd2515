// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared layout of opd2515_dpu_telemetry[], read by the board BootLog rows.
#pragma once
#include <stdint.h>

enum {
    kOpdDpuTelemetryProbe = 0,       // map mask | (mode << 8)
    kOpdDpuTelemetryMode,
    kOpdDpuTelemetryMdssHwRev,
    kOpdDpuTelemetryMdpVer,
    kOpdDpuTelemetryIntfSel,
    kOpdDpuTelemetryCtl0Flush,
    kOpdDpuTelemetryVig0Addr,
    kOpdDpuTelemetryVig0Stride,
    kOpdDpuTelemetryVig1Addr,
    kOpdDpuTelemetryVig1Stride,
    kOpdDpuTelemetryIntf1Frames,
    kOpdDpuTelemetryDsiCtrl,
    kOpdDpuTelemetryDsiStatus,
    kOpdDpuTelemetryDsiCmdDma,
    kOpdDpuTelemetrySmmuIdr0,
    kOpdDpuTelemetryRequestedHz,
    kOpdDpuTelemetryMeasuredHz,
    kOpdDpuTelemetryFrameDelta,
    kOpdDpuTelemetryPacketsOk,
    kOpdDpuTelemetryPacketsFailed,
    kOpdDpuTelemetryErrorStage,
    kOpdDpuTelemetryFpsCurrent,
    kOpdDpuTelemetryCount
};
