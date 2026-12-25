// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2515 Adreno 829 (gen80900) read-only GPU/GMU/SMMU survey for iPadOS 27.
// Default boot never maps or touches GPU registers; opd-gpu=1 enables reads only.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include "Opd2515GpuTelemetry.h"
#include "Opd2515Gen8Regs.h"

using namespace opd2515_gen8;

namespace {
constexpr uint64_t kGccPhys = 0x00100000ULL;
constexpr uint64_t kGccSize = 0x00080000ULL;
constexpr uint64_t kGpuPhys = 0x03d00000ULL;
constexpr uint64_t kGpuSize = 0x000a0000ULL;
constexpr uint64_t kSmmuPhys = 0x03da0000ULL;
constexpr uint64_t kSmmuSize = 0x00040000ULL;

constexpr uint32_t kGpuccOff = 0x90000u;
constexpr uint32_t kRsccOff = 0x50000u;
constexpr uint32_t kCxMiscOff = 0x9e000u;
constexpr uint32_t kGxGdscrOff = 0x68024u;

constexpr uint32_t kGccGpll0Vote = 0x52000u;
constexpr uint32_t kGccGpuCfgAhbCbcr = 0x71004u;
constexpr uint32_t kGccGpuGemnocGfxCbcr = 0x71010u;

constexpr uint32_t kPll0 = 0x0000u;
constexpr uint32_t kPllMode = 0x00u;
constexpr uint32_t kPllState = 0x08u;
constexpr uint32_t kPllL = 0x10u;
constexpr uint32_t kPllAlpha = 0x14u;
constexpr uint32_t kPllUserCtl = 0x18u;

constexpr uint32_t kCbcrSmmuVote = 0x7000u;
constexpr uint32_t kCbcrRsccXoAon = 0x9004u;
constexpr uint32_t kCbcrCxoAon = 0x9008u;
constexpr uint32_t kCbcrGxGmu = 0x9060u;
constexpr uint32_t kCxGdscr = 0x9080u;
constexpr uint32_t kCxGdsHwCtrl = 0x9094u;
constexpr uint32_t kCbcrAhb = 0x90bc;
constexpr uint32_t kCbcrCxGmu = 0x90d4u;
constexpr uint32_t kCbcrCxo = 0x90e4u;
constexpr uint32_t kCbcrHubCxInt = 0x90e8u;
constexpr uint32_t kCbcrMemnocGfx = 0x90ecu;
constexpr uint32_t kCbcrRsccHubAon = 0x93e8u;
constexpr uint32_t kCbcrHubAon = 0x93ecu;

constexpr uint32_t kCbcrOff = 1u << 31;
constexpr uint32_t kGdscPowerOn = 1u << 31;

constexpr uint32_t kSmmuScr0 = 0x000u;
constexpr uint32_t kSmmuIdr0 = 0x020u;
constexpr uint32_t kSmmuIdr1 = 0x024u;
constexpr uint32_t kSmmuIdr2 = 0x028u;
constexpr uint32_t kSmmuSgfsr = 0x048u;
constexpr uint32_t kCbSctlr = 0x00u;
constexpr uint32_t kCbFsr = 0x58u;
constexpr uint32_t kCbFar = 0x60u;

extern "C" { volatile uint32_t opd2515_gpu_telemetry[kOpdGpuTelemetryCount]; }
static_assert(kOpdGpuTelemetryCount == 51, "opd2515 GPU telemetry layout");

void setTelemetry(unsigned index, uint32_t value) {
    if (index < kOpdGpuTelemetryCount) opd2515_gpu_telemetry[index] = value;
}

uint32_t read32(volatile uint8_t *base, uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(base + off);
}

IOMemoryMap *mapMmio(uint64_t phys, uint64_t size, volatile uint8_t **va) {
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

void survey(unsigned mode) {
    volatile uint8_t *gcc = nullptr, *gpu = nullptr, *smmu = nullptr;
    IOMemoryMap *gccMap = mapMmio(kGccPhys, kGccSize, &gcc);
    IOMemoryMap *gpuMap = mapMmio(kGpuPhys, kGpuSize, &gpu);
    IOMemoryMap *smmuMap = mapMmio(kSmmuPhys, kSmmuSize, &smmu);
    setTelemetry(kOpdGpuTelemetryProbe,
                 (gccMap ? 1u : 0u) | (gpuMap ? 2u : 0u) | (smmuMap ? 4u : 0u) | (mode << 8));

    if (gcc) {
        setTelemetry(kOpdGpuTelemetryGccGpll0, read32(gcc, kGccGpll0Vote));
        setTelemetry(kOpdGpuTelemetryGccCfgAhb, read32(gcc, kGccGpuCfgAhbCbcr));
        setTelemetry(kOpdGpuTelemetryGccGemnoc, read32(gcc, kGccGpuGemnocGfxCbcr));
    }
    if (!gpu) {
        if (smmuMap) smmuMap->release();
        if (gpuMap) gpuMap->release();
        if (gccMap) gccMap->release();
        return;
    }
    auto rdCc = [&](uint32_t off) -> uint32_t { return read32(gpu, kGpuccOff + off); };
    auto rdG = [&](uint32_t reg) -> uint32_t { return read32(gpu, reg * 4u); };
    auto rdRscc = [&](uint32_t reg) -> uint32_t { return read32(gpu, kRsccOff + reg * 4u); };
    auto rdCxm = [&](uint32_t reg) -> uint32_t { return read32(gpu, kCxMiscOff + reg * 4u); };

    const uint32_t cfgAhb = gcc ? read32(gcc, kGccGpuCfgAhbCbcr) : 0u;
    const bool gpuccOk = gcc && ((cfgAhb & kCbcrOff) == 0u);
    uint32_t readable = 0u;
    if (gpuccOk) {
        setTelemetry(kOpdGpuTelemetryPll0Mode, rdCc(kPll0 + kPllMode));
        setTelemetry(kOpdGpuTelemetryPll0State, rdCc(kPll0 + kPllState));
        setTelemetry(kOpdGpuTelemetryPll0L, rdCc(kPll0 + kPllL));
        setTelemetry(kOpdGpuTelemetryPll0Alpha, rdCc(kPll0 + kPllAlpha));
        setTelemetry(kOpdGpuTelemetryPll0UserCtl, rdCc(kPll0 + kPllUserCtl));
        const uint32_t hwCtrl = rdCc(kCxGdsHwCtrl);
        setTelemetry(kOpdGpuTelemetryCxGdscr, rdCc(kCxGdscr));
        setTelemetry(kOpdGpuTelemetryCxHwCtrl, hwCtrl);
        const bool cxOn = (hwCtrl & kGdscPowerOn) != 0u;
        setTelemetry(kOpdGpuTelemetryCbcrAhb, rdCc(kCbcrAhb));
        setTelemetry(kOpdGpuTelemetryCbcrCxGmu, rdCc(kCbcrCxGmu));
        setTelemetry(kOpdGpuTelemetryCbcrHubCx, rdCc(kCbcrHubCxInt));
        setTelemetry(kOpdGpuTelemetryCbcrMemnoc, rdCc(kCbcrMemnocGfx));
        setTelemetry(kOpdGpuTelemetryCbcrSmmu, rdCc(kCbcrSmmuVote));
        setTelemetry(kOpdGpuTelemetryCbcrGxGmu, rdCc(kCbcrGxGmu));
        setTelemetry(kOpdGpuTelemetryCbcrCxo, rdCc(kCbcrCxo));
        setTelemetry(kOpdGpuTelemetryCbcrHubAon, rdCc(kCbcrHubAon));
        setTelemetry(kOpdGpuTelemetryCbcrRsccHubAon, rdCc(kCbcrRsccHubAon));
        setTelemetry(kOpdGpuTelemetryCbcrRsccXoAon, rdCc(kCbcrRsccXoAon));
        setTelemetry(kOpdGpuTelemetryCbcrCxoAon, rdCc(kCbcrCxoAon));
        const bool gmuOn = cxOn &&
            (rdCc(kCbcrAhb) & kCbcrOff) == 0u &&
            (rdCc(kCbcrCxGmu) & kCbcrOff) == 0u &&
            (rdCc(kCbcrHubCxInt) & kCbcrOff) == 0u;
        const bool smmuOn = cxOn && (rdCc(kCbcrSmmuVote) & kCbcrOff) == 0u;
        if (cxOn) readable |= 1u;
        if (gmuOn) {
            readable |= 2u;
            setTelemetry(kOpdGpuTelemetryGmuReset, rdG(GMU_CM3_SYSRESET));
            setTelemetry(kOpdGpuTelemetryGmuFwVersion, rdG(GMU_CORE_FW_VERSION));
            setTelemetry(kOpdGpuTelemetryGmuInitResult, rdG(GMU_CM3_FW_INIT_RESULT));
            setTelemetry(kOpdGpuTelemetryGmuHfiStatus, rdG(GMU_HFI_CTRL_STATUS));
            setTelemetry(kOpdGpuTelemetryGmuPwrStatus, rdG(GMU_PWR_CLK_STATUS));
            setTelemetry(kOpdGpuTelemetryGmuRpmhPower, rdG(GPU_GMU_CX_GMU_RPMH_POWER_STATE));
            setTelemetry(kOpdGpuTelemetryGmuCxBusy, rdG(GPU_GMU_AO_GPU_CX_BUSY_STATUS));
            setTelemetry(kOpdGpuTelemetryGmuGeneral8, rdG(GMU_GENERAL_8));
            setTelemetry(kOpdGpuTelemetryGmuGeneral9, rdG(GMU_GENERAL_9));
            setTelemetry(kOpdGpuTelemetryGmuGeneral10, rdG(GMU_GENERAL_10));
        }
        if (smmuOn) readable |= 4u;
        setTelemetry(kOpdGpuTelemetryRsccStatus0, rdRscc(GPU_RSCC_RSC_STATUS0_DRV0));
        setTelemetry(kOpdGpuTelemetryRsccSeqBusy, rdRscc(RSCC_SEQ_BUSY_DRV0));
        setTelemetry(kOpdGpuTelemetryCxSwFuse, rdCxm(CX_MISC_SW_FUSE_VALUE));
        setTelemetry(kOpdGpuTelemetryCxSliceEnable, rdCxm(CX_MISC_SLICE_ENABLE_FINAL));
        setTelemetry(kOpdGpuTelemetryCxTcmRet, rdCxm(CX_MISC_TCM_RET_CNTL));
        setTelemetry(kOpdGpuTelemetryCxGfxPwrClk, rdCxm(CX_MISC_GFX_PWR_CLK_STATUS));
        setTelemetry(kOpdGpuTelemetryGxGdscr, rdG(kGxGdscrOff / 4u));
        setTelemetry(kOpdGpuTelemetryGxGdscrCfg, rdG((kGxGdscrOff + 4u) / 4u));
    }
    setTelemetry(kOpdGpuTelemetryReadable, readable);

    if (smmu && (readable & 4u)) {
        const uint32_t idr0 = read32(smmu, kSmmuIdr0);
        const uint32_t idr1 = read32(smmu, kSmmuIdr1);
        setTelemetry(kOpdGpuTelemetrySmmuScr0, read32(smmu, kSmmuScr0));
        setTelemetry(kOpdGpuTelemetrySmmuIdr0, idr0);
        setTelemetry(kOpdGpuTelemetrySmmuIdr1, idr1);
        setTelemetry(kOpdGpuTelemetrySmmuIdr2, read32(smmu, kSmmuIdr2));
        setTelemetry(kOpdGpuTelemetrySmmuGfsr, read32(smmu, kSmmuSgfsr));
        const uint32_t pgSize = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
        const uint32_t pages = 1u << (((idr1 >> 28) & 7u) + 1u);
        const uint32_t smrs = idr0 & 0xffu;
        const uint32_t cbs = idr1 & 0xffu;
        if (smrs > 5u) {
            setTelemetry(kOpdGpuTelemetrySmmuSmr5, read32(smmu, 0x800u + 4u * 5u));
            setTelemetry(kOpdGpuTelemetrySmmuS2cr5, read32(smmu, 0xc00u + 4u * 5u));
        }
        if (cbs > 0u && pages * pgSize < kSmmuSize) {
            const uint32_t cb = pages * pgSize;
            setTelemetry(kOpdGpuTelemetrySmmuCb0Sctlr, read32(smmu, cb + kCbSctlr));
            setTelemetry(kOpdGpuTelemetrySmmuCb0Fsr, read32(smmu, cb + kCbFsr));
            setTelemetry(kOpdGpuTelemetrySmmuCb0Far, read32(smmu, cb + kCbFar));
        }
    }
    IOLog("OPD2515 GPU: survey probe=0x%x readable=0x%x writes=0\n",
          opd2515_gpu_telemetry[kOpdGpuTelemetryProbe], readable);
    if (smmuMap) smmuMap->release();
    if (gpuMap) gpuMap->release();
    if (gccMap) gccMap->release();
}
}

extern "C" void opd2515_gpu_survey_init(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("opd-gpu", &mode, sizeof(mode)) || mode == 0u) return;
    survey(mode);
}
