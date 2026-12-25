// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2515 DPU/DSI bridge for iPadOS 27. The default GOP path does not call
// this code. Register writes require the explicit opd-dpu=2 boot argument.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>
#include "Opd2515DisplayProto.h"
#include "Opd2515DpuTelemetry.h"

namespace {
constexpr uint64_t kMdssPhys = 0x09800000ULL;
constexpr uint64_t kMdssSize = 0x001c9000ULL;
constexpr uint64_t kDsiPhys = 0x09ac0000ULL;
constexpr uint64_t kDsiSize = 0x00002000ULL;
constexpr uint64_t kSmmuPhys = 0x15000000ULL;
constexpr uint64_t kSmmuSize = 0x000d0000ULL;
constexpr uint64_t kPktPhys = 0xff2ff000ULL;

constexpr uint32_t kDsiCtrl = 0x004;
constexpr uint32_t kDsiStatus = 0x008;
constexpr uint32_t kDsiCmdDmaCtl = 0x03c;
constexpr uint32_t kDsiDmaBase = 0x048;
constexpr uint32_t kDsiDmaLen = 0x04c;
constexpr uint32_t kDsiTrigDma = 0x090;
constexpr uint32_t kDsiIntrCtl = 0x110;
constexpr uint32_t kDsiIrqDmaDone = 1u << 0;
constexpr uint32_t kDsiIrqStatus = 0x01110101u;
constexpr uint32_t kVigRec0[2] = { 0x2d000u, 0x36000u };
constexpr uint32_t kIntf1Frame = 0x18f0acu;

volatile uint32_t gFps = 120;
volatile uint32_t gProbeState;
volatile uint32_t gLastMdss;
volatile uint32_t gLastDsi;
volatile uint32_t gLastSmmu;
}

extern "C" { volatile uint32_t opd2515_dpu_telemetry[kOpdDpuTelemetryCount]; }
static_assert(kOpdDpuTelemetryCount == 22, "opd2515 DPU telemetry layout");

namespace {
static void setTelemetry(unsigned index, uint32_t value) {
    if (index < kOpdDpuTelemetryCount) opd2515_dpu_telemetry[index] = value;
}

static uint32_t read32(volatile uint8_t *base, uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(base + off);
}
static void write32(volatile uint8_t *base, uint32_t off, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + off) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
static IOMemoryMap *mapMmio(uint64_t phys, uint64_t size, volatile uint8_t **va) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, size);
    if (!memory) return nullptr;
    IOMemoryMap *map = memory->map(kIOMapInhibitCache);
    memory->release();
    if (!map || !map->getVirtualAddress()) {
        if (map) map->release();
        return nullptr;
    }
    *va = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    return map;
}
static void cleanPacket(volatile uint8_t *address, size_t bytes) {
    uintptr_t first = reinterpret_cast<uintptr_t>(address) & ~uintptr_t(63);
    uintptr_t end = reinterpret_cast<uintptr_t>(address) + bytes;
    for (uintptr_t at = first; at < end; at += 64)
        __asm__ volatile("dc cvac, %0" : : "r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static bool sendFps(volatile uint8_t *dsi, uint32_t hz) {
    opd2515_disp::DsiCmdBatch batch = {};
    if (!opd2515_disp::buildFpsSwitchBatch(hz, &batch)) { setTelemetry(kOpdDpuTelemetryErrorStage, 1u); return false; }
    if ((read32(dsi, kDsiCtrl) & 0x05u) != 0x05u) { setTelemetry(kOpdDpuTelemetryErrorStage, 2u); return false; }
    volatile uint8_t *packet = nullptr;
    IOMemoryMap *packetMap = mapMmio(kPktPhys, 0x1000, &packet);
    if (!packetMap) { setTelemetry(kOpdDpuTelemetryErrorStage, 3u); return false; }
    bool ok = true;
    for (uint32_t i = 0; i < batch.count && ok; ++i) {
        for (uint32_t word = 0; word < batch.cmds[i].nWords; ++word)
            *reinterpret_cast<volatile uint32_t *>(packet + word * 4u) = batch.cmds[i].words[word];
        *reinterpret_cast<volatile uint32_t *>(packet + batch.cmds[i].nWords * 4u) = 0xffffffffu;
        cleanPacket(packet, (batch.cmds[i].nWords + 1u) * sizeof(uint32_t));
        for (unsigned wait = 0; wait < 200; ++wait) {
            if (!(read32(dsi, kDsiStatus) & (1u << 3))) break;
            IODelay(50);
        }
        if (read32(dsi, kDsiStatus) & (1u << 3)) { setTelemetry(kOpdDpuTelemetryErrorStage, 4u); ok = false; break; }
        const uint32_t saved = read32(dsi, kDsiCmdDmaCtl);
        write32(dsi, kDsiCmdDmaCtl, saved | (1u << 28) | (1u << 26));
        const uint32_t intr = read32(dsi, kDsiIntrCtl);
        write32(dsi, kDsiIntrCtl, (intr & ~kDsiIrqStatus) | kDsiIrqDmaDone);
        write32(dsi, kDsiDmaBase, static_cast<uint32_t>(kPktPhys));
        write32(dsi, kDsiDmaLen, batch.cmds[i].byteLen);
        write32(dsi, kDsiTrigDma, 1u);
        ok = false;
        for (unsigned wait = 0; wait < 5000; ++wait) {
            const uint32_t status = read32(dsi, kDsiIntrCtl);
            if (status & kDsiIrqDmaDone) {
                write32(dsi, kDsiIntrCtl, (status & ~kDsiIrqStatus) | kDsiIrqDmaDone);
                ok = true;
                break;
            }
            IODelay(20);
        }
        write32(dsi, kDsiCmdDmaCtl, saved);
        if (ok) {
            const uint32_t done = opd2515_dpu_telemetry[kOpdDpuTelemetryPacketsOk] + 1u;
            setTelemetry(kOpdDpuTelemetryPacketsOk, done);
        } else {
            const uint32_t failed = opd2515_dpu_telemetry[kOpdDpuTelemetryPacketsFailed] + 1u;
            setTelemetry(kOpdDpuTelemetryPacketsFailed, failed);
            setTelemetry(kOpdDpuTelemetryErrorStage, 5u);
        }
    }
    packetMap->release();
    if (ok) __atomic_store_n(&gFps, hz, __ATOMIC_RELEASE);
    return ok;
}

static void survey(void) {
    volatile uint8_t *mdss = nullptr, *dsi = nullptr, *smmu = nullptr;
    IOMemoryMap *mdssMap = mapMmio(kMdssPhys, kMdssSize, &mdss);
    IOMemoryMap *dsiMap = mapMmio(kDsiPhys, kDsiSize, &dsi);
    IOMemoryMap *smmuMap = mapMmio(kSmmuPhys, kSmmuSize, &smmu);
    gLastMdss = mdss ? read32(mdss, 0x000) : 0xffffffffu;
    gLastDsi = dsi ? read32(dsi, kDsiCtrl) : 0xffffffffu;
    gLastSmmu = smmu ? read32(smmu, 0x020) : 0xffffffffu;
    gProbeState = (mdssMap ? 1u : 0u) | (dsiMap ? 2u : 0u) | (smmuMap ? 4u : 0u);
    setTelemetry(kOpdDpuTelemetryProbe, gProbeState);
    setTelemetry(kOpdDpuTelemetryMdssHwRev, gLastMdss);
    setTelemetry(kOpdDpuTelemetryDsiCtrl, gLastDsi);
    setTelemetry(kOpdDpuTelemetrySmmuIdr0, gLastSmmu);
    if (mdss) {
        setTelemetry(kOpdDpuTelemetryMdpVer, read32(mdss, 0x01000u));
        setTelemetry(kOpdDpuTelemetryIntfSel, read32(mdss, 0x01004u));
        setTelemetry(kOpdDpuTelemetryCtl0Flush, read32(mdss, 0x20018u));
        setTelemetry(kOpdDpuTelemetryVig0Addr, read32(mdss, kVigRec0[0] + 0x4cu));
        setTelemetry(kOpdDpuTelemetryVig0Stride, read32(mdss, kVigRec0[0] + 0x5cu));
        setTelemetry(kOpdDpuTelemetryVig1Addr, read32(mdss, kVigRec0[1] + 0x4cu));
        setTelemetry(kOpdDpuTelemetryVig1Stride, read32(mdss, kVigRec0[1] + 0x5cu));
        setTelemetry(kOpdDpuTelemetryIntf1Frames, read32(mdss, kIntf1Frame));
    }
    if (dsi) {
        setTelemetry(kOpdDpuTelemetryDsiStatus, read32(dsi, kDsiStatus));
        setTelemetry(kOpdDpuTelemetryDsiCmdDma, read32(dsi, kDsiCmdDmaCtl));
    }
    IOLog("OPD2515 DPU: MDSS=0x%08x DSI_CTRL=0x%08x SMMU_IDR0=0x%08x maps=%u\n",
          gLastMdss, gLastDsi, gLastSmmu, gProbeState);
    if (dsiMap) dsiMap->release();
    if (smmuMap) smmuMap->release();
    if (mdssMap) mdssMap->release();
}

static uint32_t measureIntf1Hz(void) {
    volatile uint8_t *mdss = nullptr;
    IOMemoryMap *mdssMap = mapMmio(kMdssPhys, kMdssSize, &mdss);
    if (!mdssMap) { setTelemetry(kOpdDpuTelemetryErrorStage, 6u); return 0u; }
    IOSleep(30);
    const uint32_t f0 = read32(mdss, kIntf1Frame);
    IOSleep(200);
    const uint32_t f1 = read32(mdss, kIntf1Frame);
    const uint32_t delta = f1 - f0;
    setTelemetry(kOpdDpuTelemetryIntf1Frames, f1);
    setTelemetry(kOpdDpuTelemetryFrameDelta, delta);
    setTelemetry(kOpdDpuTelemetryMeasuredHz, delta * 5u);
    mdssMap->release();
    return delta * 5u;
}
}

extern "C" uint32_t opd2515_dpu_get_fps(void) {
    return __atomic_load_n(&gFps, __ATOMIC_ACQUIRE);
}

extern "C" bool opd2515_dpu_set_fps(uint32_t hz) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("opd-dpu", &mode, sizeof(mode)) || mode < 2u ||
        !opd2515_disp::findModeByHz(hz)) return false;
    volatile uint8_t *dsi = nullptr;
    IOMemoryMap *map = mapMmio(kDsiPhys, kDsiSize, &dsi);
    if (!map) { setTelemetry(kOpdDpuTelemetryErrorStage, 7u); return false; }
    setTelemetry(kOpdDpuTelemetryRequestedHz, hz);
    setTelemetry(kOpdDpuTelemetryErrorStage, 0u);
    const bool ok = sendFps(dsi, hz);
    map->release();
    return ok;
}

extern "C" void opd2515_dpu_probe_init(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("opd-dpu", &mode, sizeof(mode)) || mode == 0u) return;
    setTelemetry(kOpdDpuTelemetryMode, mode);
    survey();
    setTelemetry(kOpdDpuTelemetryProbe, gProbeState | (mode << 8));
    if (mode < 2u) return;
    unsigned hz = 120u;
    PE_parse_boot_argn("opd-dpu-fps", &hz, sizeof(hz));
    if (!opd2515_dpu_set_fps(hz)) {
        IOLog("OPD2515 DPU: DSI refresh switch refused for %u Hz\n", hz);
    } else {
        const uint32_t measured = measureIntf1Hz();
        setTelemetry(kOpdDpuTelemetryFpsCurrent, gFps);
        IOLog("OPD2515 DPU: DSI refresh set to %u Hz, INTF1 measured %u Hz\n", hz, measured);
    }
}

extern "C" uint32_t opd2515_dpu_probe_state(void) {
    return gProbeState;
}
extern "C" uint32_t opd2515_dpu_last_mdss(void) { return gLastMdss; }
extern "C" uint32_t opd2515_dpu_last_dsi(void) { return gLastDsi; }
extern "C" uint32_t opd2515_dpu_last_smmu(void) { return gLastSmmu; }
