// SPDX-License-Identifier: BSD-2-Clause-Patent
// SPI4, RPMh and GT9966 bring-up adapted from GuangYiDing/OPPO-Pad-Mini-macOS-Release
// 2cae5f8, board/opd2515/package/Opd2515TouchProbe.cpp. See goodix/LICENSE.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSSharedPtr.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include <mach/mach_time.h>
#include "Opd2515Goodix.h"
extern "C" {
#include "GeniSpi.h"
volatile int32_t opd_touch_stats[8];
extern volatile uint32_t native_legacy_retirement_calls;
}

namespace {

constexpr uint64_t kGccPhys       = 0x00100000ULL;
constexpr uint64_t kQupWrap1Phys  = 0x00ac0000ULL;
constexpr uint64_t kQupSe4Phys    = 0x00a90000ULL;
constexpr uint64_t kTlmmPhys      = 0x0f100000ULL;
constexpr uint64_t kAppsSmmuPhys  = 0x15000000ULL;
constexpr uint64_t kAppsSmmuSize  = 0x000d0000ULL;
constexpr uint64_t kAppsRscDrv2   = 0x18920000ULL;
constexpr uint64_t kCmdDbPhys     = 0x81c60000ULL;
constexpr uint64_t kCmdDbSize     = 0x00020000ULL;

constexpr uint32_t kTlmmStride    = 0x1000u;
constexpr uint32_t kCmdDbMagic    = 0x0c0330dbu;
constexpr uint16_t kQup1SmmuSid   = 0x00a3u;
constexpr size_t   kDmaHalfBytes  = 16 * 1024;

// Goodix Berlin-D (GT9966) SPI protocol constants (from Linux goodix_berlin_spi / core)
constexpr uint8_t  kGoodixSpiWriteFlag   = 0xF0;
constexpr uint8_t  kGoodixSpiReadFlag    = 0xF1;
constexpr uint32_t kGoodixBootOptAddr    = 0x10000u;
constexpr uint32_t kGoodixFwVerAddrD     = 0x10014u;
constexpr uint32_t kGoodixIcInfoAddrD    = 0x10070u;
constexpr uint32_t kGoodixFwVerAddrA     = 0x1000Cu;
constexpr uint32_t kGoodixIcInfoAddrA    = 0x10068u;

struct __attribute__((packed)) GoodixFwVersion {
    uint8_t  rom_pid[6];
    uint8_t  rom_vid[3];
    uint8_t  rom_vid_reserved;
    uint8_t  patch_pid[8];
    uint8_t  patch_vid[4];
    uint8_t  patch_vid_reserved;
    uint8_t  sensor_id;
    uint8_t  reserved[2];
    uint16_t checksum;
};

struct __attribute__((packed)) GoodixIcInfoVersion {
    uint8_t  info_customer_id;
    uint8_t  info_version_id;
    uint8_t  ic_die_id;
    uint8_t  ic_version_id;
    uint32_t config_id;
    uint8_t  config_version;
    uint8_t  frame_data_customer_id;
    uint8_t  frame_data_version_id;
    uint8_t  touch_data_customer_id;
    uint8_t  touch_data_version_id;
    uint8_t  reserved[3];
};

struct __attribute__((packed)) GoodixIcInfoFeature {
    uint16_t freqhop_feature;
    uint16_t calibration_feature;
    uint16_t gesture_feature;
    uint16_t side_touch_feature;
    uint16_t stylus_feature;
};

struct __attribute__((packed)) GoodixIcInfoMisc {
    uint32_t cmd_addr;
    uint16_t cmd_max_len;
    uint32_t cmd_reply_addr;
    uint16_t cmd_reply_len;
    uint32_t fw_state_addr;
    uint16_t fw_state_len;
    uint32_t fw_buffer_addr;
    uint16_t fw_buffer_max_len;
    uint32_t frame_data_addr;
    uint16_t frame_data_head_len;
    uint16_t fw_attr_len;
    uint16_t fw_log_len;
    uint8_t  pack_max_num;
    uint8_t  pack_compress_version;
    uint16_t stylus_struct_len;
    uint16_t mutual_struct_len;
    uint16_t self_struct_len;
    uint16_t noise_struct_len;
    uint32_t touch_data_addr;
    uint16_t touch_data_head_len;
    uint16_t point_struct_len;
};

struct Region {
    OSSharedPtr<IOMemoryMap> map;
    uintptr_t va = 0;

    bool open(uint64_t phys, uint64_t len) {
        IODeviceMemory *mem = IODeviceMemory::withRange(phys, len);
        if (!mem) return false;
        map = OSSharedPtr<IOMemoryMap>(mem->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
        mem->release();
        va = map ? static_cast<uintptr_t>(map->getVirtualAddress()) : 0;
        return va && map->getLength() >= len && map->getPhysicalAddress() == phys;
    }

    uint32_t rd32(uint32_t off) const {
        uint32_t v;
        uintptr_t addr = va + off;
        // Explicit non-writeback ldr guarantees ESR_EL2.ISV=1 for Gunyah-trapped MMIO (apps-smmu).
        __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
        return v;
    }

    void wr32(uint32_t off, uint32_t v) const {
        uintptr_t addr = va + off;
        __asm__ volatile("str %w0, [%1]\n\tdsb sy" : : "r"(v), "r"(addr) : "memory");
    }
};

uint16_t le16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t le32(const uint8_t *p) {
    return static_cast<uint32_t>(le16(p)) | (static_cast<uint32_t>(le16(p + 2)) << 16);
}

void cmdDbCopy(void *dst, const volatile uint8_t *src, size_t n) {
    uint8_t *d = static_cast<uint8_t *>(dst);
    for (size_t i = 0; i < n; ++i) d[i] = src[i];
}

void cacheRange(void *p, size_t len, int op) {
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = 4u << ((ctr >> 16) & 15u);
    uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1u);
    uintptr_t end = reinterpret_cast<uintptr_t>(p) + len;
    for (; a < end; a += line) {
        if (op == 0) __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
        else if (op == 1) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
        else __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void dmaClean(void *, void *p, size_t len)      { cacheRange(p, len, 0); }
void dmaCleanInval(void *, void *p, size_t len) { cacheRange(p, len, 1); }
void dmaInval(void *, void *p, size_t len)      { cacheRange(p, len, 2); }

uint32_t geniIoRd(void *ctx, uint32_t reg) {
    uint32_t v;
    uintptr_t addr = reinterpret_cast<uintptr_t>(ctx) + reg;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
    return v;
}

void geniIoWr(void *ctx, uint32_t reg, uint32_t v) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(ctx) + reg;
    __asm__ volatile("str %w0, [%1]\n\tdsb sy" : : "r"(v), "r"(addr) : "memory");
}

void geniDelayUs(void *, unsigned us) { IODelay(us); }

// Only the single scan worker reads matrices. A 3100-byte transfer at 4.8 MHz
// takes at least 5.16 ms. Yield on the first incomplete poll, then poll normally.
bool firstMatrixPoll;
void matrixDelayUs(void *, unsigned us) {
    if (firstMatrixPoll) {
        firstMatrixPoll = false;
        IOSleep(4);
    } else {
        IODelay(us);
    }
}

uint32_t findCmdDbAddr(const char *target) {
    Region db;
    if (!db.open(kCmdDbPhys, kCmdDbSize)) return 0;
    const volatile uint8_t *p = reinterpret_cast<const volatile uint8_t *>(db.va);
    uint8_t hdr[8] = {};
    cmdDbCopy(hdr, p, 8);
    if (le32(hdr + 4) != kCmdDbMagic) return 0;
    for (unsigned s = 0; s < 8; ++s) {
        uint8_t sl[16] = {};
        cmdDbCopy(sl, p + 8 + 16 * s, 16);
        uint16_t sid = le16(sl + 0);
        if (!sid) break;
        size_t heads = 144u + le16(sl + 2);
        size_t cnt   = le16(sl + 6);
        if (cnt > 512 || heads + cnt * 24u > kCmdDbSize) continue;
        for (size_t e = 0; e < cnt; ++e) {
            uint8_t ent[24] = {};
            cmdDbCopy(ent, p + heads + 24u * e, 24);
            char id[9];
            memcpy(id, ent, 8);
            id[8] = 0;
            if (strcmp(id, target) == 0) return le32(ent + 16);
        }
    }
    return 0;
}

bool rpmhSendActiveTcs2(const Region &rsc, uint32_t addr, uint32_t val, uint32_t *outCmdStat) {
    // apps_rsc drv-2 v4.3 uses RSC v3 register layout (verified from rpmh-rsc.c + Boot #34):
    //   tcs_base = 0xd00, tcs_stride = 672 (0x2a0), tcs = 2 (active TCS #2)
    constexpr uint32_t kTcsBase   = 0xd00u;
    constexpr uint32_t kTcsId     = 2u;
    constexpr uint32_t kTcsStride = 672u;
    constexpr uint32_t kBase      = kTcsBase + kTcsStride * kTcsId;
    constexpr uint32_t kIrqStat   = kTcsBase + 0x04u;
    constexpr uint32_t kIrqClr    = kTcsBase + 0x08u;
    constexpr uint32_t kWaitCmpl  = kBase + 0x20u;
    constexpr uint32_t kControl   = kBase + 0x24u;
    constexpr uint32_t kStatus    = kBase + 0x28u;
    constexpr uint32_t kCmdEn     = kBase + 0x2cu;
    constexpr uint32_t kMsgId     = kBase + 0x34u;
    constexpr uint32_t kCmdAddr   = kBase + 0x38u;
    constexpr uint32_t kCmdData   = kBase + 0x3cu;
    constexpr uint32_t kCmdStat   = kBase + 0x40u;
    constexpr uint32_t kMsgWriteResp = 8u | (1u << 8) | (1u << 16);

    if (!(rsc.rd32(kStatus) & 1u)) return false;
    rsc.wr32(kControl, 0);
    rsc.wr32(kIrqClr, 1u << kTcsId);
    rsc.wr32(kMsgId, kMsgWriteResp);
    rsc.wr32(kCmdAddr, addr);
    rsc.wr32(kCmdData, val);
    rsc.wr32(kWaitCmpl, 1u);
    rsc.wr32(kCmdEn, 1u);
    rsc.wr32(kControl, 1u << 16);                  // ACTIVE_MODE
    rsc.wr32(kControl, (1u << 16) | (1u << 24));   // ACTIVE_MODE | TRIGGER

    bool done = false;
    for (unsigned i = 0; i < 200; ++i) {
        if ((rsc.rd32(kIrqStat) & (1u << kTcsId)) != 0 || (rsc.rd32(kStatus) & 1u) != 0) {
            done = true;
            break;
        }
        IODelay(50);
    }
    if (outCmdStat) *outCmdStat = rsc.rd32(kCmdStat);
    rsc.wr32(kIrqClr, 1u << kTcsId);
    rsc.wr32(kControl, 0);
    rsc.wr32(kCmdEn, 0);
    return done;
}

bool enableTouchRails(uint32_t vddiAddr, uint32_t avddAddr) {
    Region rsc;
    if (!rsc.open(kAppsRscDrv2, 0x2000)) {
        IOLog("OPD2515-TOUCH: RPMh apps_rsc map failed\n");
        return false;
    }
    uint32_t st = 0;
    auto setRail = [&](const char *name, uint32_t base, uint32_t mv) -> bool {
        bool ok1 = rpmhSendActiveTcs2(rsc, base + 8u, 7u, &st); // HPM mode
        bool ok2 = ok1 && rpmhSendActiveTcs2(rsc, base + 0u, mv, &st); // voltage in mV
        bool ok3 = ok2 && rpmhSendActiveTcs2(rsc, base + 4u, 1u, &st); // enable
        IOLog("OPD2515-TOUCH: RPMh %s (0x%05x) %umV HPM+EN -> ok=%u/%u/%u cmd_stat=0x%x\n",
              name, base, mv, ok1 ? 1u : 0u, ok2 ? 1u : 0u, ok3 ? 1u : 0u, st);
        return ok1 && ok2 && ok3;
    };
    // Goodix Berlin power-on sequence: VDDIO (1.8V) first -> 5ms -> AVDD (2.96V) -> 15ms
    if (!setRail("L4B_E0(vddi)", vddiAddr, 1800)) return false;
    IOSleep(5);
    if (!setRail("L9B_E0(avdd)", avddAddr, 2960)) return false;
    // Also enable bb_clk4 if present in cmd-db (live.dts goodix_gt9966@0: clocks = <&rpmhcc 0x11> "bb_clk4")
    const char *clkNames[] = { "lnbbclka4", "clka9", "bbclka4", "lnbbclk4" };
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t caddr = findCmdDbAddr(clkNames[i]);
        if (caddr && caddr <= 0xfffff) {
            bool cok = rpmhSendActiveTcs2(rsc, caddr + 4u, 1u, &st);
            IOLog("OPD2515-TOUCH: RPMh %s (0x%05x) clk EN -> ok=%u cmd_stat=0x%x\n",
                  clkNames[i], caddr, cok ? 1u : 0u, st);
            break;
        }
    }
    IOSleep(15);
    return true;
}

bool configureSmmuBypassForQup1(uint64_t dmaPhys, size_t dmaBytes) {
    Region smmu;
    if (!smmu.open(kAppsSmmuPhys, kAppsSmmuSize)) {
        IOLog("OPD2515-TOUCH: SMMU map failed\n");
        return false;
    }
    uint32_t idr0 = smmu.rd32(0x020);
    uint32_t idr1 = smmu.rd32(0x024);
    uint32_t idr2 = smmu.rd32(0x028);
    unsigned numSmrg = idr0 & 0xffu;
    unsigned numCb   = idr1 & 0xffu;
    unsigned numPg   = 1u << (((idr1 >> 28) & 7u) + 1u);
    IOLog("OPD2515-TOUCH: SMMU IDR0=%08x IDR1=%08x IDR2=%08x\n", idr0, idr1, idr2);
    if (!numSmrg || numSmrg > 128 || numCb != 80) return false;
    if ((idr1 >> 31) || numCb < 2 || (numPg + numCb) * 4096u > kAppsSmmuSize) {
        IOLog("OPD2515-TOUCH: SMMU unexpected geometry IDR1=0x%08x\n", idr1);
        return false;
    }
    // Check 36-bit DMA address bound (IDR2 IAS/OAS = 1 -> 36 bits = 64 GiB)
    if (dmaPhys >= (1ULL << 36) || dmaBytes > (1ULL << 36) - dmaPhys) {
        IOLog("OPD2515-TOUCH: DMA phys 0x%llx exceeds 36-bit SMMU width\n", static_cast<unsigned long long>(dmaPhys));
        return false;
    }

    // Use last context bank (CB79) as shared bypass bank (SCTLR=0, CBA2R=1, CBAR=0x10000).
    // NEVER write S2CR TYPE=BYPASS (0x10000); always use TYPE=TRANSLATE (0) -> CB79!
    unsigned bank = numCb - 1u;
    unsigned cbOff = (numPg + bank) * 4096u;
    int slot = -1;
    bool reuse = false, occupied = false;
    for (unsigned i = 0; i < numSmrg; ++i) {
        uint32_t smr = smmu.rd32(0x800u + 4u * i);
        if ((smr & 0x80000000u) == 0) {
            if (slot < 0) slot = static_cast<int>(i);
            continue;
        }
        uint32_t s2cr = smmu.rd32(0xc00u + 4u * i);
        uint32_t id   = smr & 0x7fffu;
        uint32_t mask = (smr >> 16) & 0x7fffu;
        if (((s2cr >> 16) & 3u) == 0 && (s2cr & 0xffu) == bank) occupied = true;
        if (((kQup1SmmuSid ^ id) & ~mask) == 0) {
            if (!reuse && mask == 0 && s2cr == bank) {
                slot = static_cast<int>(i);
                reuse = true;
                continue;
            }
            IOLog("OPD2515-TOUCH: SMMU conflicting mapping slot=%u SMR=0x%08x S2CR=0x%08x\n", i, smr, s2cr);
            return false;
        }
    }
    if (slot < 0) {
        IOLog("OPD2515-TOUCH: SMMU no free SMR slot\n");
        return false;
    }

    opd_touch_stats[0] = 21;
    uint32_t sctlr = smmu.rd32(cbOff);
    uint32_t cbar  = smmu.rd32(0x1000u + 4u * bank);
    uint32_t cba2r = smmu.rd32(0x1800u + 4u * bank);
    IOLog("OPD2515-TOUCH: CB%u SCTLR=%08x CBAR=%08x CBA2R=%08x occupied=%u reuse=%u\n",
          bank, sctlr, cbar, cba2r, occupied ? 1u : 0u, reuse ? 1u : 0u);
    if ((sctlr & 1u) != 0) {
        IOLog("OPD2515-TOUCH: SMMU CB%u already enabled (SCTLR=0x%08x)\n", bank, sctlr);
        return false;
    }
    if (!(sctlr == 0 && cbar == 0x10000u && cba2r == 1u)) {
        // Firmware can leave fault controls set with SCTLR.M clear on an unused bank.
        if (occupied) return false;
        opd_touch_stats[0] = 22;
        smmu.wr32(cbOff, 0);
        smmu.wr32(0x1800u + 4u * bank, 1u);
        smmu.wr32(0x1000u + 4u * bank, 0x10000u);
    }
    if (smmu.rd32(cbOff) != 0 || smmu.rd32(0x1800u + 4u * bank) != 1u || smmu.rd32(0x1000u + 4u * bank) != 0x10000u) {
        IOLog("OPD2515-TOUCH: SMMU CB%u readback mismatch\n", bank);
        return false;
    }
    opd_touch_stats[0] = 23;
    if (!reuse) {
        if (smmu.rd32(0x800u + 4u * static_cast<unsigned>(slot)) & 0x80000000u) return false;
        smmu.wr32(0xc00u + 4u * static_cast<unsigned>(slot), bank);
        if (smmu.rd32(0xc00u + 4u * static_cast<unsigned>(slot)) != bank) {
            IOLog("OPD2515-TOUCH: SMMU S2CR[%d] readback mismatch\n", slot);
            return false;
        }
        smmu.wr32(0x800u + 4u * static_cast<unsigned>(slot), 0x80000000u | kQup1SmmuSid);
    }
    uint32_t smrRb = smmu.rd32(0x800u + 4u * static_cast<unsigned>(slot));
    uint32_t s2crRb = smmu.rd32(0xc00u + 4u * static_cast<unsigned>(slot));
    IOLog("OPD2515-TOUCH: apps-smmu SID 0xa3 -> slot=%d CB%u (SMR=0x%08x S2CR=0x%08x IDR2=0x%08x)\n",
          slot, bank, smrRb, s2crRb, idr2);
    return smrRb == (0x80000000u | kQup1SmmuSid) && s2crRb == bank;
}

struct GoodixSession {
    Region tlmmSpi, tlmmIrq, tlmmRst, gccS4, gccVote, wrap, se;
    IOBufferMemoryDescriptor *dmaMem = nullptr;
    uint8_t *dmaVirt = nullptr;
    uint64_t dmaPhys = 0;
    struct geni_spi spi = {};
    unsigned dummyLen = 3;
    uint32_t frameDataAddr = 0;
    opd2515::GoodixFrames frames;
    opd2515::Digitizer digitizer;
    uint8_t tx[opd2515::GoodixFrames::bytes + 9] = {};
    uint8_t rx[sizeof(tx)] = {};
    uint8_t matrix[opd2515::GoodixFrames::bytes] = {};
};

bool goodixSpiRead(GoodixSession &s, uint32_t addr, void *out, size_t len, unsigned dummyLen) {
    size_t prefix = 1u + 4u + dummyLen;
    if (dummyLen > 4 || len > sizeof(s.tx) - prefix) return false;
    uint8_t *tx = s.tx, *rx = s.rx;
    memset(tx, 0, prefix + len);
    tx[0] = kGoodixSpiReadFlag;
    tx[1] = static_cast<uint8_t>(addr >> 24);
    tx[2] = static_cast<uint8_t>(addr >> 16);
    tx[3] = static_cast<uint8_t>(addr >> 8);
    tx[4] = static_cast<uint8_t>(addr);
    for (unsigned i = 0; i < dummyLen; ++i) tx[5 + i] = 0xFF;
    if (len == sizeof(s.matrix)) {
        firstMatrixPoll = true;
        s.spi.se.delay_us = matrixDelayUs;
    }
    int rc = geni_spi_transfer(&s.spi, tx, rx, prefix + len, 0);
    s.spi.se.delay_us = geniDelayUs;
    if (rc != 0) {
        IOLog("OPD2515-TOUCH: SPI read 0x%x len=%u failed rc=%d (dma_tx=0x%x dma_rx=0x%x irq=0x%x)\n",
              addr, static_cast<unsigned>(len), rc, s.spi.snap_dma_tx, s.spi.snap_dma_rx, s.spi.snap_irq);
        return false;
    }
    memcpy(out, rx + prefix, len);
    return true;
}

bool goodixSpiWrite(GoodixSession &s, uint32_t addr, const void *data, size_t len) {
    size_t prefix = 1u + 4u;
    if (len > 256u - prefix) return false;
    uint8_t tx[256];
    tx[0] = kGoodixSpiWriteFlag;
    tx[1] = static_cast<uint8_t>(addr >> 24);
    tx[2] = static_cast<uint8_t>(addr >> 16);
    tx[3] = static_cast<uint8_t>(addr >> 8);
    tx[4] = static_cast<uint8_t>(addr);
    memcpy(tx + prefix, data, len);
    int rc = geni_spi_transfer(&s.spi, tx, nullptr, prefix + len, 0);
    if (rc != 0) {
        IOLog("OPD2515-TOUCH: SPI write 0x%x len=%u failed rc=%d\n", addr, static_cast<unsigned>(len), rc);
        return false;
    }
    return true;
}

bool goodixChecksumValid(const uint8_t *buf, size_t len) {
    if (len < 2) return false;
    uint32_t sum = 0;
    for (size_t i = 0; i + 2 < len; ++i) sum += buf[i];
    return static_cast<uint16_t>(sum) == le16(buf + len - 2);
}

bool isAllSame(const uint8_t *buf, size_t len, uint8_t val) {
    for (size_t i = 0; i < len; ++i) if (buf[i] != val) return false;
    return true;
}

bool parseIcInfo(const uint8_t *buf, size_t maxLen, uint32_t *outTouchAddr, uint32_t *outFrameAddr, uint32_t *outCmdAddr, uint32_t *outCfgId, uint16_t *outHeadLen, uint16_t *outPointLen, uint8_t *outDrvSen = nullptr) {
    uint16_t length = le16(buf);
    if (length < 64 || length > maxLen) {
        IOLog("OPD2515-TOUCH: ic_info invalid length=%u\n", length);
        return false;
    }
    if (!goodixChecksumValid(buf, length)) {
        IOLog("OPD2515-TOUCH: ic_info checksum mismatch (len=%u)\n", length);
        return false;
    }
    size_t off = 2u;
    GoodixIcInfoVersion ver = {};
    memcpy(&ver, buf + off, sizeof(ver));
    if (outCfgId) *outCfgId = ver.config_id;
    off += sizeof(GoodixIcInfoVersion);
    off += sizeof(GoodixIcInfoFeature);
    if (outDrvSen) memcpy(outDrvSen, buf + off, 4);
    off += 4u; // drv_num, sen_num, button_num, force_num
    for (int k = 0; k < 5; ++k) {
        if (off >= length) return false;
        uint8_t cnt = buf[off++];
        off += static_cast<size_t>(cnt) * 2u;
    }
    if (off + sizeof(GoodixIcInfoMisc) > length) {
        IOLog("OPD2515-TOUCH: ic_info misc past end (off=%u len=%u)\n",
              static_cast<unsigned>(off), length);
        return false;
    }
    GoodixIcInfoMisc misc = {};
    memcpy(&misc, buf + off, sizeof(misc));
    if (outTouchAddr) *outTouchAddr = misc.touch_data_addr;
    if (outFrameAddr) *outFrameAddr = misc.frame_data_addr;
    if (outCmdAddr)   *outCmdAddr   = misc.cmd_addr;
    if (outHeadLen)   *outHeadLen   = misc.touch_data_head_len;
    if (outPointLen)  *outPointLen  = misc.point_struct_len;
    return misc.touch_data_addr != 0;
}

bool prepare(GoodixSession *s) {
    uint32_t vddiAddr = findCmdDbAddr("L4B_E0");
    uint32_t avddAddr = findCmdDbAddr("L9B_E0");
    if (vddiAddr != 0x40700u || avddAddr != 0x41400u) {
        IOLog("OPD2515-TOUCH: unexpected cmd-db L4B_E0(0x%x) or L9B_E0(0x%x)\n", vddiAddr, avddAddr);
        return false;
    }

    // 1. Map TLMM, GCC, QUP1 wrap & SE4
    if (!s->tlmmSpi.open(kTlmmPhys + 48ULL * kTlmmStride, 4ULL * kTlmmStride) ||
        !s->tlmmIrq.open(kTlmmPhys + 55ULL * kTlmmStride, 0x1000) ||
        !s->tlmmRst.open(kTlmmPhys + 161ULL * kTlmmStride, 0x1000) ||
        !s->gccS4.open(kGccPhys + 0x18000, 0x1000) ||
        !s->gccVote.open(kGccPhys + 0x52000, 0x1000) ||
        !s->wrap.open(kQupWrap1Phys, 0x2000) ||
        !s->se.open(kQupSe4Phys, 0x4000)) {
        IOLog("OPD2515-TOUCH: MMIO map failed\n");
        return false;
    }

    opd_touch_stats[0] = 2;
    // 2. Hold GT9966 in reset (gpio161 output LOW), configure IRQ pull-up & SPI4 pins (func=1).
    //    CRITICAL (pinctrl-msm.c + Boot #34/#36): gpio48..51 have EGPIO_PRESENT (bit 11 = 1);
    //    we MUST set EGPIO_ENABLE (bit 12 = 1) to claim pin ownership for APPS TLMM / QUP1 SE4!
    auto setTlmmPin = [](const Region &r, uint32_t off, uint32_t cfg) {
        uint32_t cur = r.rd32(off);
        if (cur & (1u << 11)) cfg |= (1u << 12); // claim ownership from eGPIO when EGPIO_PRESENT=1
        r.wr32(off, cfg);
    };
    s->tlmmRst.wr32(0x04, 0u);                              // out = 0
    setTlmmPin(s->tlmmRst, 0x00, (1u << 9) | (3u << 6));    // OE=1, 8mA, no pull
    setTlmmPin(s->tlmmIrq, 0x00, (3u << 6) | 3u);           // input, 8mA, pull-up
    setTlmmPin(s->tlmmSpi, 0u * kTlmmStride, (1u << 2) | (1u << 6)); // gpio48 MISO: func=1, 4mA
    setTlmmPin(s->tlmmSpi, 1u * kTlmmStride, (1u << 2) | (1u << 6)); // gpio49 MOSI: func=1, 4mA
    setTlmmPin(s->tlmmSpi, 2u * kTlmmStride, (1u << 2) | (2u << 6)); // gpio50 CLK:  func=1, 6mA
    setTlmmPin(s->tlmmSpi, 3u * kTlmmStride, (1u << 2) | (1u << 6)); // gpio51 CS:   func=1, 4mA
    IOLog("OPD2515-TOUCH: TLMM SPI4 claimed: g48=0x%08x g49=0x%08x g50=0x%08x g51=0x%08x\n",
          s->tlmmSpi.rd32(0u * kTlmmStride), s->tlmmSpi.rd32(1u * kTlmmStride),
          s->tlmmSpi.rd32(2u * kTlmmStride), s->tlmmSpi.rd32(3u * kTlmmStride));

    // 3. Power on VDDIO (1.80V) & AVDD (2.96V) via RPMh active TCS 2
    if (!enableTouchRails(vddiAddr, avddAddr)) {
        IOLog("OPD2515-TOUCH: rail enable failed\n");
        return false;
    }

    // 4. Vote GCC QUP1 wrap + S4 clock ON and verify CLK_OFF clears
    constexpr uint32_t kVoteBits = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 26);
    s->gccVote.wr32(0x008, s->gccVote.rd32(0x008) | kVoteBits);
    bool s4On = false;
    for (unsigned i = 0; i < 2000; ++i) {
        if ((s->gccS4.rd32(0x3cc) & (1u << 31)) == 0) { s4On = true; break; }
        IODelay(10);
    }
    IOLog("OPD2515-TOUCH: GCC S4 vote -> cbcr=0x%08x (on=%u)\n", s->gccS4.rd32(0x3cc), s4On ? 1u : 0u);
    if (!s4On) return false;

    // 5. Allocate physically contiguous 32 KiB DMA buffer below 36-bit and configure apps-smmu CB79
    s->dmaMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
        2 * kDmaHalfBytes,
        0xffffff000ULL);
    if (!s->dmaMem || s->dmaMem->prepare() != kIOReturnSuccess) {
        IOLog("OPD2515-TOUCH: DMA buffer allocation failed\n");
        return false;
    }
    addr64_t segLen = 0;
    s->dmaPhys = s->dmaMem->getPhysicalSegment(0, &segLen);
    s->dmaVirt = static_cast<uint8_t *>(s->dmaMem->getBytesNoCopy());
    if (!s->dmaVirt || !s->dmaPhys || segLen < 2 * kDmaHalfBytes) {
        IOLog("OPD2515-TOUCH: DMA physical segment invalid (phys=0x%llx len=%llu)\n",
              static_cast<unsigned long long>(s->dmaPhys), static_cast<unsigned long long>(segLen));
        return false;
    }
    memset(s->dmaVirt, 0, 2 * kDmaHalfBytes);
    cacheRange(s->dmaVirt, 2 * kDmaHalfBytes, 1);
    IOLog("OPD2515-TOUCH: DMA buffer phys=0x%llx len=%llu\n",
          static_cast<unsigned long long>(s->dmaPhys), static_cast<unsigned long long>(segLen));

    opd_touch_stats[0] = 20;
    if (!configureSmmuBypassForQup1(s->dmaPhys, 2 * kDmaHalfBytes)) {
        return false;
    }

    // 6. Initialize QcomGeniSpi in SE-DMA polled mode @ 2.4 MHz (DFS[0] = 19.2 MHz / 8)
    s->spi.se = (struct geni_io){ reinterpret_cast<void *>(s->se.va), geniIoRd, geniIoWr, geniDelayUs };
    s->spi.wrapper = (struct geni_io){ reinterpret_cast<void *>(s->wrap.va), geniIoRd, geniIoWr, geniDelayUs };
    s->spi.use_dma = 1;
    s->spi.poll_only = 2;
    s->spi.poll_limit = 20000;
    s->spi.dma.ctx = nullptr;
    s->spi.dma.clean = dmaClean;
    s->spi.dma.clean_inval = dmaCleanInval;
    s->spi.dma.inval = dmaInval;
    s->spi.dma.tx_virt = s->dmaVirt;
    s->spi.dma.rx_virt = s->dmaVirt + kDmaHalfBytes;
    s->spi.dma.tx_phys = s->dmaPhys;
    s->spi.dma.rx_phys = s->dmaPhys + kDmaHalfBytes;
    s->spi.dma.size = kDmaHalfBytes;

    opd_touch_stats[0] = 24;
    int rc = geni_spi_init(&s->spi);
    if (rc != 0) {
        IOLog("OPD2515-TOUCH: geni_spi_init failed rc=%d\n", rc);
        return false;
    }
    // Try 4.8 MHz SPI (19.2 MHz / 4) for ~5 ms full 32x48 frame reads; fall back to 2.4 MHz if loopback fails.
    bool spiFast = (geni_spi_set_clock(&s->spi, 4800000u, 19200000u, 0u) == 0 && geni_spi_setup(&s->spi, 0u, 0u) == 0);
    if (!spiFast) {
        rc = geni_spi_set_clock(&s->spi, 2400000u, 19200000u, 0u);
        if (rc == 0) rc = geni_spi_setup(&s->spi, 0u, 0u);
        if (rc != 0) {
            IOLog("OPD2515-TOUCH: geni_spi clock/setup failed rc=%d\n", rc);
            return false;
        }
    }

    opd_touch_stats[0] = 3;
    // 7. Internal GENI SPI SE-DMA loopback self-test (verifies SMMU + SE-DMA end-to-end!)
    {
        uint8_t ltx[16] = { 0xA5, 0x5A, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
        uint8_t lrx[16] = {};
        s->se.wr32(SE_SPI_LOOPBACK, GENI_LOOPBACK_ENABLE);
        int lrc = geni_spi_transfer(&s->spi, ltx, lrx, sizeof(ltx), 0);
        s->se.wr32(SE_SPI_LOOPBACK, 0);
        bool match = (lrc == 0 && memcmp(ltx, lrx, sizeof(ltx)) == 0);
        if (!match && spiFast) {
            geni_spi_set_clock(&s->spi, 2400000u, 19200000u, 0u);
            geni_spi_setup(&s->spi, 0u, 0u);
            s->se.wr32(SE_SPI_LOOPBACK, GENI_LOOPBACK_ENABLE);
            lrc = geni_spi_transfer(&s->spi, ltx, lrx, sizeof(ltx), 0);
            s->se.wr32(SE_SPI_LOOPBACK, 0);
            match = (lrc == 0 && memcmp(ltx, lrx, sizeof(ltx)) == 0);
            spiFast = false;
        }
        IOLog("OPD2515-TOUCH: GENI SE-DMA loopback (%s): rc=%d match=%u rx=%02x%02x%02x%02x\n",
              spiFast ? "4.8MHz" : "2.4MHz", lrc, match ? 1u : 0u, lrx[0], lrx[1], lrx[2], lrx[3]);
        if (!match) return false;
    }

    opd_touch_stats[0] = 31;
    // 8. Release GT9966 reset HIGH, wait 5 ms -> dev_confirm (0xAA @ 0x10000) -> wait 120 ms
    s->tlmmRst.wr32(0x04, 2u); // out = 1 (HIGH)
    IOSleep(5);
    {
        uint8_t wbuf[4] = { 0xAA, 0xAA, 0xAA, 0xAA };
        uint8_t rbuf[4] = {};
        bool confirmed = false;
        for (unsigned tries = 0; tries < 5; ++tries) {
            goodixSpiWrite(*s, kGoodixBootOptAddr, wbuf, 4);
            IOSleep(1);
            if (goodixSpiRead(*s, kGoodixBootOptAddr, rbuf, 4, 3) && memcmp(wbuf, rbuf, 4) == 0) {
                confirmed = true;
                break;
            }
            IOSleep(2);
        }
        if (!confirmed) return false;
        IOLog("OPD2515-TOUCH: GT9966 dev_confirm(0x10000): ok=%u rx=%02x%02x%02x%02x rst_io=0x%x irq_io=0x%x\n",
              confirmed ? 1u : 0u, rbuf[0], rbuf[1], rbuf[2], rbuf[3],
              s->tlmmRst.rd32(0x04), s->tlmmIrq.rd32(0x04));
    }
    IOSleep(120);

    opd_touch_stats[0] = 32;
    // 9. Read Goodix GT9966 firmware version (try Berlin-D dummy=3 @0x10014, then dummy=4 / Berlin-A)
    GoodixFwVersion fw = {};
    bool fwOk = false;
    uint32_t icInfoAddr = kGoodixIcInfoAddrD;
    const struct { uint32_t fwAddr; uint32_t icAddr; unsigned dummy; const char *tag; } probes[] = {
        { kGoodixFwVerAddrD, kGoodixIcInfoAddrD, 3, "Berlin-D(d3)" },
        { kGoodixFwVerAddrD, kGoodixIcInfoAddrD, 4, "Berlin-D(d4)" },
        { kGoodixFwVerAddrA, kGoodixIcInfoAddrA, 4, "Berlin-A(d4)" },
    };
    for (unsigned p = 0; p < 3; ++p) {
        memset(&fw, 0, sizeof(fw));
        if (!goodixSpiRead(*s, probes[p].fwAddr, &fw, sizeof(fw), probes[p].dummy)) continue;
        bool csum = goodixChecksumValid(reinterpret_cast<const uint8_t *>(&fw), sizeof(fw));
        char romPid[7] = {}, patchPid[9] = {};
        memcpy(romPid, fw.rom_pid, 6);
        memcpy(patchPid, fw.patch_pid, 8);
        for (int i = 0; i < 6; ++i) if (romPid[i] < 0x20 || romPid[i] > 0x7e) romPid[i] = '.';
        for (int i = 0; i < 8; ++i) if (patchPid[i] < 0x20 || patchPid[i] > 0x7e) patchPid[i] = '.';
        IOLog("OPD2515-TOUCH: FW probe %s @0x%x: csum=%u rom='%s'(%02x%02x%02x) patch='%s'(%02x%02x%02x%02x) sensor=%u\n",
              probes[p].tag, probes[p].fwAddr, csum ? 1u : 0u,
              romPid, fw.rom_vid[0], fw.rom_vid[1], fw.rom_vid[2],
              patchPid, fw.patch_vid[0], fw.patch_vid[1], fw.patch_vid[2], fw.patch_vid[3],
              fw.sensor_id);
        if (csum && !isAllSame(reinterpret_cast<const uint8_t *>(&fw), sizeof(fw), 0x00) &&
            !isAllSame(reinterpret_cast<const uint8_t *>(&fw), sizeof(fw), 0xFF)) {
            s->dummyLen = probes[p].dummy;
            icInfoAddr = probes[p].icAddr;
            fwOk = true;
            break;
        }
    }
    if (!fwOk) {
        IOLog("OPD2515-TOUCH: GT9966 FW version read did not match checksum; stopping probe\n");
        return false;
    }

    opd_touch_stats[0] = 33;
    // 10. Read ic_info & extract runtime touch_data_addr
    uint8_t icBuf[512] = {};
    if (!goodixSpiRead(*s, icInfoAddr, icBuf, 2, s->dummyLen)) return false;
    uint16_t icLen = le16(icBuf);
    IOLog("OPD2515-TOUCH: ic_info @0x%x len=%u\n", icInfoAddr, icLen);
    if (icLen < 64 || icLen > sizeof(icBuf)) return false;
    if (!goodixSpiRead(*s, icInfoAddr, icBuf, icLen, s->dummyLen)) return false;

    uint32_t touchAddr = 0, frameAddr = 0, cmdAddr = 0, cfgId = 0;
    uint16_t headLen = 8, pointLen = 8;
    uint8_t drvSen[4] = {};
    if (!parseIcInfo(icBuf, icLen, &touchAddr, &frameAddr, &cmdAddr, &cfgId, &headLen, &pointLen, drvSen)) {
        return false;
    }

    opd_touch_stats[0] = 34;
    IOLog("OPD2515-TOUCH: GT9966 frame=%x drv=%u sen=%u\n", frameAddr, drvSen[0], drvSen[1]);
    // The acknowledgement is a write. Only accept the known GT9966 frame register.
    if (frameAddr != 0x1036cu ||
        !((drvSen[0] == 32 && drvSen[1] == 48) || (drvSen[0] == 48 && drvSen[1] == 32))) return false;
    s->frameDataAddr = frameAddr;
    return true;
}

using Deliver = bool (*)(void *, const opd2515::Digitizer::Report &);
struct Worker {
    GoodixSession session;
    void *context;
    Deliver deliver;
};

void scan(void *arg, wait_result_t) {
    auto *worker = static_cast<Worker *>(arg);
    auto &s = worker->session;
    // Avoid calibrating against the firmware menu before the first iPadOS swap.
    for (unsigned i = 0; !native_legacy_retirement_calls && i < 3000; ++i) IOSleep(100);
    IOSleep(300);
    // A failed or timed-out DMA can still own its buffer. Keep this single boot
    // allocation pinned until reboot, and never retry controller setup in place.
    if (native_legacy_retirement_calls && prepare(&s)) {
        opd_touch_stats[0] = 4;
        unsigned failures = 0, idle = 0;
        for (;;) {
            uint8_t header[20] = {};
            if (!goodixSpiRead(s, s.frameDataAddr, header, sizeof(header), s.dummyLen)) {
                opd_touch_stats[2] = opd_touch_stats[2] + 1;
                if (++failures >= 3) break;
                IOSleep(8);
                continue;
            }
            if (header[0] != 0x80 || (s.frames.calibrated && le16(header + 12) == s.frames.last)) {
                if (++idle >= 500) break;
                IOSleep(2);
                continue;
            }
            const uint8_t zero = 0;
            if (header[1] == 5 || le16(header + 6) < sizeof(s.matrix)) {
                if (!goodixSpiWrite(s, s.frameDataAddr, &zero, 1)) break;
                opd_touch_stats[3] = opd_touch_stats[3] + 1;
                if (++idle >= 500) break;
                IOSleep(8);
                continue;
            }
            if (!goodixSpiRead(s, s.frameDataAddr, s.matrix, sizeof(s.matrix), s.dummyLen)) break;
            if (s.matrix[0] != 0x80 || le16(s.matrix + 12) != le16(header + 12)) {
                if (++failures >= 3) break;
                continue;
            }
            if (!goodixSpiWrite(s, s.frameDataAddr, &zero, 1)) break;
            failures = idle = 0;
            opd_touch_stats[1] = opd_touch_stats[1] + 1;
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
            opd2515_touch::HbpFrameOutput points = {};
            if (s.frames.decode(s.matrix, sizeof(s.matrix), (uint32_t)(ns / 1000000), points)) {
                opd_touch_stats[0] = 5;
                opd_touch_stats[4] = points.count;
                opd2515::Digitizer::Report report;
                if (s.digitizer.encode(points, report)) {
                    if (!worker->deliver(worker->context, report)) break;
                    opd_touch_stats[5] = opd_touch_stats[5] + 1;
                }
            }
            IOSleep(3);
        }
        opd2515::Digitizer::Report up;
        if (s.digitizer.encode({}, up)) worker->deliver(worker->context, up);
    }
    opd_touch_stats[0] = native_legacy_retirement_calls ? -opd_touch_stats[0] : -10;
    thread_terminate(current_thread());
}
} // namespace

// Only called for the opt-in built-in display digitizer, which lives until reboot.
void opd_start_goodix(void *context, Deliver deliver) {
    if (!context || !deliver || opd_touch_stats[0]) return;
    opd_touch_stats[0] = -1;
    Worker *worker = new Worker();
    if (!worker) return;
    worker->context = context;
    worker->deliver = deliver;
    thread_t thread = nullptr;
    opd_touch_stats[0] = 1;
    if (kernel_thread_start(scan, worker, &thread) != KERN_SUCCESS) {
        opd_touch_stats[0] = -1;
        delete worker;
        return;
    }
    thread_deallocate(thread);
}
