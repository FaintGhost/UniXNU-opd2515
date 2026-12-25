// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPPO Pad Mini (OPD2515 / SM8845P Alor): Adreno 829 (gen80900) Stage 4.1/4.2 GPU & GMU Bring-up.
//
// Boot-arg `gpuprobe=N`:
//   0 (or unset): disabled (zero MMIO touches).
//   1: Stage 4.1 pure read-only survey (GCC, GPUCC, gated GMU/RSCC/CX_MISC/SMMU, cmd-db, pinned FW check).
//   2: Stage 4.2 GMU power-up -> SMMU stream 5 -> TZ gpu_init_regs -> gen80900_gmu.bin load ->
//      CM3 boot -> HFI perf/bw/start/vote -> OOB GPU set -> read real chip_id/slices/RBBM ->
//      OOB clear -> 3s heartbeat -> gmu_force_off -> gx_check -> SMMU restore -> power_back -> diff.
//   3: Same as 2, using clean Linux a6xx_gmu_shutdown (PREPARE_SLUMBER) with fallback to gmu_force_off.
//
// Hardware constants verified against OPD2515 capture/live.dts, Boot #21 RO log,
// OPD2515 ColorOS msm_kgsl.ko, and Mesa freedreno a6xx_gmu.xml / a6xx.xml.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/vm_types.h>
#include <pexpert/pexpert.h>

#include "Opd2515Gen8Regs.h"
#include "Opd2515PowerProto.h"
#include "Opd2515GpuTelemetry.h"

using namespace opd2515_gen8;

extern "C" {
vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
void ml_io_unmap(vm_offset_t addr, vm_size_t sz);
boolean_t ml_set_interrupts_enabled(boolean_t enable);
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                           uint32_t *readback, uint64_t *router);
IOReturn armcpu_spi_mask(uint32_t intid, bool masked);
void opd2515_gpu_probe(void);
bool opd2515_agx_publish(const char *why);
void opd2515_agx_withdraw(const char *why);
int  opd2515_dump_ws_crash(int force);
void sm8845_usbcon_register_cmd(int (*fn)(const char *line));
void sm8845_usbcon_printf(const char *fmt, ...) __printflike(1, 2);
int  opd2515_qmp_send(const char *msg);
uint8_t opd2515_thermal_get_pressure(void);
void    opd2515_thermal_get_gpu_policy(uint8_t *outPressure, int32_t *outPassiveDeciC,
                                       int32_t *outCoolDeciC, const uint32_t **outCapTable);
uint32_t opd2515_thermal_get_profile_gen(void);
int32_t opd2515_thermal_get_gpu_deci(void);
extern "C" int opd2515_buttons_is_screen_off(void);
extern volatile uint64_t opd2515_ui_swap_abs;
extern volatile uint64_t opd2515_ui_fast_swap_abs;
extern volatile uint32_t opd2515_ui_swap_boost;
extern volatile uint64_t opd2515_ui_touch_abs;
extern volatile uint64_t opd2515_ui_hid_abs;

bool     opd2515_gpu_agx_up(void);
int      opd2515_gpu_space_create(uint32_t *space);
void     opd2515_gpu_space_destroy(uint32_t space);
int      opd2515_gpu_agx_map(uint32_t id, uint64_t va, const uint64_t *pa, uint32_t pages, bool read_only);
int      opd2515_gpu_agx_map_cc(uint32_t id, uint64_t va, const uint64_t *pa, uint32_t pages, bool read_only, bool cached);
uint32_t opd2515_gpu_agx_cc(void);
int      opd2515_gpu_unmap(uint32_t space, uint64_t gpuva, uint64_t size);
int      opd2515_gpu_agx_submit(uint32_t id, const uint64_t *ib, const uint32_t *dwords, uint32_t n, uint32_t *fence);
bool     opd2515_gpu_agx_done(uint32_t fence);
int      opd2515_gpu_wait(uint32_t fence, uint32_t ms);
uint64_t opd2515_gpu_agx_ticks(void);
void     opd2515_gpu_agx_facts(uint32_t *chip, uint32_t *gmem_bytes, uint64_t *gmem_base,
                               uint64_t *trap, uint64_t *va_start, uint64_t *va_size);
void     opd2515_gpu_agx_status(uint32_t *lost, uint32_t *back, uint32_t *issued, uint32_t *retired);
void     opd2515_gpu_agx_stat(void *line);
void     opd2515_gpu_register_display_wake(void (*cb)(void *ctx), void *ctx);
void     opd2515_gpu_arm_display_watch(uint32_t r0Target, uint32_t r1Target, uint32_t globalTarget, bool useSurface);
void     opd2515_gpu_disarm_display_watch(void);
void     opd2515_agx_usbcon_dump(void);
void     opd2515_agx_set_rt_nc(uint32_t on);
uint32_t opd2515_agx_get_rt_nc(void);
int      gpuAgxMapAttr(uint32_t id, uint64_t va, const uint64_t *pa, uint32_t pages, bool read_only, uint64_t pteAttr);

// Fixed-size placeholders come from Opd2515GpuFw.S and are packed locally from
// inputs/gpu-firmware by tools/inject_gpu_firmware.py. Keeping the definitions in
// assembly prevents the compiler from constant-folding the placeholder bytes.
extern const uint8_t opd2515_gmu_fw_image[111686];
extern const uint8_t opd2515_sqe_fw_image[122452];
extern const uint8_t opd2515_zap_fw_image[12088];
}
static constexpr uint64_t kGmuFwSize = 111686;
static constexpr uint64_t kSqeFwSize = 122452;
static constexpr uint64_t kZapFwSize = 12088;

extern "C" {
volatile uint32_t opd2515_gpu_telemetry[kOpdGpuTelemetryCount];
}
static_assert(kOpdGpuTelemetryCount == 64, "opd2515 GPU telemetry layout");

#ifndef VM_WIMG_IO
#define VM_WIMG_IO 0x2
#endif
#ifndef VM_WIMG_WCOMB
#define VM_WIMG_WCOMB 0x6
#endif

namespace {

void setGpuTelemetry(unsigned index, uint32_t value);

// ---- Physical blocks (verified from capture/live.dts) ----
constexpr uint64_t kGccPhys    = 0x00100000ULL;
constexpr size_t   kGccSize    = 0x80000UL;
constexpr uint64_t kGpuPhys    = 0x03d00000ULL;
constexpr size_t   kGpuSize    = 0xa0000UL;
constexpr uint64_t kRsccOff    = 0x50000UL;
constexpr uint64_t kGxGdscrOff = 0x68024UL;
constexpr uint64_t kGpuccOff   = 0x90000UL;
constexpr uint64_t kCxMiscOff  = 0x9e000UL;
constexpr uint64_t kSmmuPhys   = 0x03da0000ULL;
constexpr size_t   kSmmuSize   = 0x40000UL;
constexpr uint64_t kCmdDbPhys  = 0x81c60000ULL;
constexpr size_t   kCmdDbSize  = 0x20000UL;
// Alor (SM8845P) LLCC v6 MMIO (verified from capture/live.dts:7207-7233 & llcc-qcom.ko)
constexpr uint64_t kLlcc0Phys        = 0x31800000ULL;
constexpr uint64_t kLlccBcastOrPhys  = 0x34800000ULL;
constexpr uint64_t kLlccBcastAndPhys = 0x34c00000ULL;
constexpr size_t   kLlccMapSize      = 0x70000UL;

// GCC offsets (SM8850/SM8845 Canoe/Alor)
constexpr uint32_t kGccGpll0Vote        = 0x52000;
constexpr uint32_t kGccVoteGpll0Div     = 1u << 16;
constexpr uint32_t kGccGpuCfgAhbCbcr    = 0x71004;
constexpr uint32_t kGccGpuGemnocGfxCbcr = 0x71010;

// GPUCC offsets (qcom,alor-gpucc / gpucc_canoe, Taycan EKO_T PLL0)
constexpr uint32_t kPll0           = 0x0000;
constexpr uint32_t kPllMode        = 0x00;
constexpr uint32_t kPllOpmode      = 0x04;
constexpr uint32_t kPllState       = 0x08;
constexpr uint32_t kPllStatus      = 0x0c;
constexpr uint32_t kPllL           = 0x10;
constexpr uint32_t kPllAlpha       = 0x14;
constexpr uint32_t kPllUserCtl     = 0x18;
constexpr uint32_t kPllUserCtlU    = 0x1c;
constexpr uint32_t kPllConfigCtl   = 0x20;
constexpr uint32_t kPllConfigCtlU  = 0x24;
constexpr uint32_t kPllConfigCtlU1 = 0x28;
constexpr uint32_t kPllTestCtl     = 0x2c;
constexpr uint32_t kPllTestCtlU    = 0x30;
constexpr uint32_t kPllOutCtrl     = 1u << 0;
constexpr uint32_t kPllResetN      = 1u << 2;
constexpr uint32_t kPllLockDet     = 1u << 31;
constexpr uint32_t kPllRun         = 1u;
constexpr uint32_t kPllStandby     = 0u;
constexpr uint32_t kPllOutMask     = 7u;
constexpr uint32_t kPllVoteRun     = 1u << 25;

constexpr uint32_t kGmuRcgr        = 0x9318;
constexpr uint32_t kHubRcgr        = 0x93f0;
constexpr uint32_t kHubDiv         = 0x9430;
constexpr uint32_t kRcgUpdate      = 1u << 0;
constexpr uint32_t kRcgRootEn      = 1u << 1;
constexpr uint32_t kRcgCfgMask     = 0x71fu | (3u << 12) | (1u << 20);
constexpr uint32_t kRcgCfgGmu475   = (2u << 8) | 1u | (1u << 20);  // PLL0 even (475 MHz), div 1, hw_clk_ctrl
constexpr uint32_t kRcgCfgHub150   = (6u << 8) | 3u | (1u << 20);  // GPLL0_DIV (300 MHz), div 2 = 150 MHz, hw_clk_ctrl

constexpr uint32_t kCbcrSmmuVote   = 0x7000;
constexpr uint32_t kCbcrRsccXoAon  = 0x9004;
constexpr uint32_t kCbcrCxoAon     = 0x9008;
constexpr uint32_t kCbcrGxGmu      = 0x9060;
constexpr uint32_t kCxGdscr        = 0x9080;
constexpr uint32_t kCxGdsHwCtrl    = 0x9094;
constexpr uint32_t kCbcrAhb        = 0x90bc;
constexpr uint32_t kCbcrCxGmu      = 0x90d4;
constexpr uint32_t kCbcrCxo        = 0x90e4;
constexpr uint32_t kCbcrHubCxInt   = 0x90e8;
constexpr uint32_t kCbcrMemnocGfx  = 0x90ec;
constexpr uint32_t kCbcrRsccHubAon = 0x93e8;
constexpr uint32_t kCbcrHubAon     = 0x93ec;

constexpr uint32_t kCbcrEnable       = 1u << 0;
constexpr uint32_t kCbcrOff          = 1u << 31;
constexpr uint32_t kGdscSwCollapse   = 1u << 0;
constexpr uint32_t kGdscRetainFf     = 1u << 11;
constexpr uint32_t kGdscWaitMask     = (0xfu << 20) | (0xfu << 16) | (0xfu << 12);
constexpr uint32_t kGdscWaitCx       = (2u << 20) | (2u << 16) | (8u << 12);
constexpr uint32_t kGdscPowerOn      = 1u << 31;
constexpr uint32_t kGdscDownComplete = 1u << 15;

// Adreno 829 (gen80900, SM8845P Alor) constants verified from msm_kgsl.ko & Mesa freedreno_devices.py
constexpr uint32_t kGmuChipId        = 0x08090000u;  // adreno_gpu_core_gen8_9_0.core_rev (0x80900) << 8
constexpr uint32_t kDtChipId         = 0x44030a00u;  // Adreno 829 base chip_id (2 slices -> 0x44030a20)
constexpr uint32_t kGmuStream        = 5u;
constexpr uint32_t kOobGpuSet        = 1u << 30;
constexpr uint32_t kOobGpuAck        = 1u << 31;
constexpr uint32_t kOobGpuClear      = 1u << 31;
constexpr uint32_t kRsccAsleepA8xx   = 1u << 30;
constexpr uint32_t kCxBusyGpu        = 1u << 23;
constexpr uint32_t kCxBusyCxGxCpu    = 1u << 30;

// GMU memory layout (a8xx)
constexpr uint32_t kItcmBase         = 0x00000000u;
constexpr uint32_t kDtcmBase         = 0x10004000u;
constexpr uint32_t kTcmSize          = 0x4000u;
constexpr uint32_t kFwBlockTypeData  = 0xefbeaddeu;

constexpr uint32_t kIcacheIova       = 0x00004000u;
constexpr uint32_t kIcacheSize       = 0x01000000u - 0x00004000u;  // 16 MiB - 16 KiB
constexpr uint32_t kDummyIova        = 0x60000000u;
constexpr uint32_t kDummySize        = 0x4000u;
constexpr uint32_t kLogIova          = 0x60004000u;
constexpr uint32_t kLogSize          = 0x4000u;
constexpr uint32_t kHfiIova          = 0x60008000u;
constexpr uint32_t kHfiSize          = 0x4000u;
constexpr uint32_t kDebugIova        = 0x60400000u;
constexpr uint32_t kDebugSize        = 0x7000u;

// GPU SMMU (MMU-500 @ 0x03da0000) registers
constexpr uint32_t kSmmuScr0        = 0x000;
constexpr uint32_t kSmmuIdr0        = 0x020;
constexpr uint32_t kSmmuIdr1        = 0x024;
constexpr uint32_t kSmmuIdr2        = 0x028;
constexpr uint32_t kSmmuSgfsr       = 0x048;
constexpr uint32_t kSmmuTlbiAllNsnh = 0x068;
constexpr uint32_t kSmmuTlbiAllH    = 0x06c;
constexpr uint32_t kSmmuStlbgsync   = 0x070;
constexpr uint32_t kSmmuStlbgstatus = 0x074;
constexpr uint32_t kSmmuScr0ClientPd = 1u << 0;
constexpr uint32_t kSmrValid        = 1u << 31;
constexpr uint32_t kS2crFault       = 2u << 16;

constexpr uint32_t kCbSctlr         = 0x00;
constexpr uint32_t kCbActlr         = 0x04;
constexpr uint32_t kActlrAdrenoGmu  = 0x303u;  // PREFETCH_DEEP | CPRE | CMTLB
constexpr uint32_t kActlrAdrenoStock = 0x32bu; // capture/live.dts:872 GFX +15 deep PF (bits 3 & 5)
constexpr unsigned kGpuProbeFlagAcd   = 0x10u; // boot-arg gpuprobe bit 4: enable HFI_FEATURE_ACD + AOP QMP
constexpr unsigned kGpuProbeFlagActlr = 0x20u; // boot-arg gpuprobe bit 5: program CB_ACTLR = 0x32b
constexpr unsigned kGpuProbeFlagLlcc    = 0x40u; // boot-arg gpuprobe bit 6: enable Alor GPU (SCID 9) + HTW (SCID 11) LLCC
constexpr unsigned kGpuProbeFlagCpuLlcc = 0x80u; // boot-arg gpuprobe bit 7: enable Alor CPUSS (SCID 1, 4.5 MiB) LLCC (Wave 4 T4.1)
static volatile uint32_t gGpuActlrTarget = kActlrAdrenoGmu; // T-4.1b: 0x303 default; 0x32b when gpuprobe bit 0x20 set
static volatile uint32_t gGpuLlccReq     = 0u;              // Wave 3B T2.2: gpuprobe bit 0x40 requested
static volatile uint32_t gGpuLlccOn      = 0u;              // SCID 9 (4.5 MiB GPU LLCC) active + GBIF_SCACHE programmed
static volatile uint32_t gGpuHtwLlccOn   = 0u;              // SCID 11 (256 KiB HTW LLCC) active
static volatile uint32_t gCpuLlccReq     = 0u;              // Wave 4 T4.1: gpuprobe bit 0x80 requested
static volatile uint32_t gCpuLlccOn      = 0u;              // SCID 1 (4.5 MiB CPUSS LLCC) active (one-way, never deactivated live)
static volatile uint32_t gLlccActBusy    = 0u;              // serialize concurrent LLCC config/activate calls
constexpr uint32_t kCbTcr2          = 0x10;
constexpr uint32_t kCbTtbr0         = 0x20;
constexpr uint32_t kCbTtbr1         = 0x28;
constexpr uint32_t kCbTcr           = 0x30;
constexpr uint32_t kCbMair0         = 0x38;
constexpr uint32_t kCbMair1         = 0x3c;
constexpr uint32_t kCbFsr           = 0x58;
constexpr uint32_t kCbFar           = 0x60;
constexpr uint32_t kCbFsynr0        = 0x68;
constexpr uint32_t kCbTlbiasid      = 0x610;
constexpr uint32_t kCbTlbsync       = 0x7f0;
constexpr uint32_t kCbTlbstatus     = 0x7f4;

constexpr uint32_t kCbarS1          = (1u << 16) | (3u << 8) | (0xfu << 12);
constexpr uint32_t kTcr39           = 25u | (1u << 8) | (1u << 10) | (3u << 12) | (1u << 23);
constexpr uint32_t kTcr2_36         = 1u | (1u << 4) | (7u << 15);
constexpr uint32_t kMair0Nc         = 0xf404ff44u;
constexpr uint32_t kSctlrOn         = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 12);
constexpr uint32_t kFsrAll          = 0xc00001feu;

constexpr uint64_t kPteValid        = 3ULL;
constexpr uint64_t kPteUnprivileged = 1ULL << 6;
constexpr uint64_t kPteReadOnly     = 1ULL << 7;
constexpr uint64_t kPteShared       = 2ULL << 8;
constexpr uint64_t kPteAccessed     = 1ULL << 10;
constexpr uint64_t kPteNotGlobal    = 1ULL << 11;
constexpr uint64_t kPteGmu          = kPteShared | kPteAccessed | kPteNotGlobal;
constexpr uint64_t kPteCore         = kPteGmu | kPteUnprivileged;
constexpr uint64_t kPteCoreWb       = (1ULL << 2) | (3ULL << 8) | kPteAccessed | kPteNotGlobal | kPteUnprivileged;
constexpr uint64_t kPteAddrMask     = 0x0000fffffffff000ULL;
constexpr uint64_t kPhysMask36      = 0x0000000ffffff000ULL;  // 36-bit IPA, 4 KiB aligned
constexpr uint64_t kWindowBase      = 0x100000000ULL;         // 4 GiB .. 8 GiB per-process GPU VA window
constexpr uint64_t kWindowSize      = 0x100000000ULL;
constexpr uint32_t kGmemBytesA829   = 2432u * 1024u;          // Adreno 829 (gen80900): 2,432 KiB GMEM

constexpr uint32_t kRingIova        = 0x02000000u;
constexpr uint32_t kRingSize        = 0x8000u;    // 32 KiB: CP_RB_CNTL BUFSZ=12, BLKSZ=2
constexpr uint32_t kRingWords       = kRingSize / 4u;
constexpr uint32_t kSqeIova         = 0x02100000u;
constexpr uint32_t kSqeSize         = 0x20000u;   // gen80900_sqe.fw = 122,452 B
constexpr uint32_t kScratchIova     = 0x02200000u;
constexpr uint32_t kScratchSize     = 0x4000u;
constexpr uint32_t kPwrupIova       = 0x02300000u;
constexpr uint32_t kPwrupSize       = 0x4000u;
constexpr uint32_t kIbIova          = 0x02400000u;
constexpr uint32_t kIbSize          = 0x4000u;

constexpr unsigned kTableBytes      = 4096u;
constexpr unsigned kTablesPerGroup  = 4u;
constexpr unsigned kTablesMax       = 32u;

// ---- Global driver state (single probe thread) ----
vm_offset_t gGcc = 0, gGpu = 0, gSmmu = 0, gCmdDbVa = 0;
vm_offset_t gLlcc0 = 0, gLlccOr = 0, gLlccAnd = 0;
const volatile uint8_t *gCmdDb = nullptr;
uint32_t gWriteCount = 0;
bool gWlogQuiet = false;
uint32_t gSmmuPgSize = 0x1000, gSmmuNumPage = 32;
IOLock *gScmLock = nullptr;

inline vm_offset_t gpuccVa(uint32_t off) { return gGpu + kGpuccOff + off; }
inline uint32_t smmuSmr(uint32_t n)   { return 0x800u + 4u * n; }
inline uint32_t smmuS2cr(uint32_t n)  { return 0xc00u + 4u * n; }
inline uint32_t smmuCbar(uint32_t n)  { return gSmmuPgSize + 4u * n; }
inline uint32_t smmuCba2r(uint32_t n) { return gSmmuPgSize + 0x800u + 4u * n; }
inline uint32_t smmuCb(uint32_t n)    { return (gSmmuNumPage + n) * gSmmuPgSize; }

__attribute__((noinline)) uint32_t rd32(vm_offset_t addr) {
    uint32_t v;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
    return v;
}

__attribute__((noinline)) void wr32(vm_offset_t addr, uint32_t v) {
    __asm__ volatile("str %w0, [%1]" : : "r"(v), "r"(addr) : "memory");
}

inline void settle() {
    __asm__ volatile("dsb sy" ::: "memory");
}

void toMemory(vm_offset_t start, vm_size_t size) {
    for (vm_offset_t line = start & ~static_cast<vm_offset_t>(63); line < start + size; line += 64) {
        __asm__ volatile("dc civac, %0" : : "r"(line) : "memory");
    }
    settle();
}

void wlog(vm_offset_t va, uint64_t pa, const char *name, uint32_t v) {
    const uint32_t was = rd32(va);
    wr32(va, v);
    ++gWriteCount;
    if (!gWlogQuiet) {
        IOLog("OPD2515-GPU: w %s @0x%llx: 0x%x -> 0x%x\n", name, (unsigned long long)pa, was, v);
    }
}

inline void wlogG64(uint32_t reg, const char *name, uint64_t v) {
    wlog(gGpu + 4UL * reg, kGpuPhys + 4UL * reg, name, static_cast<uint32_t>(v));
    wlog(gGpu + 4UL * (reg + 1u), kGpuPhys + 4UL * (reg + 1u), name, static_cast<uint32_t>(v >> 32));
}

inline uint32_t rdCc(uint32_t off)   { return rd32(gpuccVa(off)); }
inline uint32_t rdG(uint32_t reg)    { return rd32(gGpu + 4UL * reg); }
inline uint32_t rdRscc(uint32_t reg) { return rd32(gGpu + kRsccOff + 4UL * reg); }
inline uint32_t rdCxm(uint32_t reg)  { return rd32(gGpu + kCxMiscOff + 4UL * reg); }

#define W_GCC(off, name, v)  wlog(gGcc + (off), kGccPhys + (off), name, (v))
#define W_CC(off, name, v)   wlog(gpuccVa(off), kGpuPhys + kGpuccOff + (off), name, (v))
#define W_G(reg, v)          wlog(gGpu + 4UL * (reg), kGpuPhys + 4UL * (reg), #reg, (v))
#define W_SMMU(off, name, v) wlog(gSmmu + (off), kSmmuPhys + (off), name, (v))

bool waitBits(vm_offset_t addr, uint32_t mask, uint32_t want, uint32_t us) {
    uint32_t elapsed = 0;
    while (elapsed < us) {
        if ((rd32(addr) & mask) == want) return true;
        if (elapsed < 200) {
            IODelay(10);
            elapsed += 10;
        } else {
            IOSleep(1);
            elapsed += 1000;
        }
    }
    return (rd32(addr) & mask) == want;
}

inline bool cxOn() { return (rdCc(kCxGdsHwCtrl) & kGdscPowerOn) != 0; }
inline bool clkRuns(uint32_t cbcr) { return (rdCc(cbcr) & kCbcrOff) == 0; }
inline bool gmuReadable() { return cxOn() && clkRuns(kCbcrAhb) && clkRuns(kCbcrCxGmu) && clkRuns(kCbcrHubCxInt); }
inline bool smmuReadable() { return cxOn() && clkRuns(kCbcrSmmuVote); }

// ---- Snapshot & Register Diff ----
struct SurveyReg {
    const char *name;
    uint8_t where;   // 0=GCC, 1=GPUCC, 2=GPU dword, 3=RSCC dword, 4=CX_MISC dword
    uint32_t off;
};

constexpr SurveyReg kSurveyRegs[] = {
    {"GCC_GPLL0_VOTE", 0, kGccGpll0Vote},
    {"GCC_GPU_CFG_AHB", 0, kGccGpuCfgAhbCbcr},
    {"GCC_GPU_GEMNOC_GFX", 0, kGccGpuGemnocGfxCbcr},
    {"PLL0_MODE", 1, kPll0 + kPllMode},
    {"PLL0_OPMODE", 1, kPll0 + kPllOpmode},
    {"PLL0_STATE", 1, kPll0 + kPllState},
    {"PLL0_STATUS", 1, kPll0 + kPllStatus},
    {"PLL0_L", 1, kPll0 + kPllL},
    {"PLL0_ALPHA", 1, kPll0 + kPllAlpha},
    {"PLL0_USER_CTL", 1, kPll0 + kPllUserCtl},
    {"PLL0_USER_CTL_U", 1, kPll0 + kPllUserCtlU},
    {"PLL0_CONFIG_CTL", 1, kPll0 + kPllConfigCtl},
    {"PLL0_CONFIG_CTL_U", 1, kPll0 + kPllConfigCtlU},
    {"PLL0_CONFIG_CTL_U1", 1, kPll0 + kPllConfigCtlU1},
    {"PLL0_TEST_CTL", 1, kPll0 + kPllTestCtl},
    {"PLL0_TEST_CTL_U", 1, kPll0 + kPllTestCtlU},
    {"GMU_RCGR_CMD", 1, kGmuRcgr},
    {"GMU_RCGR_CFG", 1, kGmuRcgr + 4},
    {"HUB_RCGR_CMD", 1, kHubRcgr},
    {"HUB_RCGR_CFG", 1, kHubRcgr + 4},
    {"HUB_DIV", 1, kHubDiv},
    {"CBCR_AHB", 1, kCbcrAhb},
    {"CBCR_CX_GMU", 1, kCbcrCxGmu},
    {"CBCR_CXO", 1, kCbcrCxo},
    {"CBCR_HUB_CX_INT", 1, kCbcrHubCxInt},
    {"CBCR_MEMNOC_GFX", 1, kCbcrMemnocGfx},
    {"CBCR_GX_GMU", 1, kCbcrGxGmu},
    {"CBCR_SMMU_VOTE", 1, kCbcrSmmuVote},
    {"CBCR_HUB_AON", 1, kCbcrHubAon},
    {"CBCR_RSCC_HUB_AON", 1, kCbcrRsccHubAon},
    {"CBCR_RSCC_XO_AON", 1, kCbcrRsccXoAon},
    {"CBCR_CXO_AON", 1, kCbcrCxoAon},
    {"CX_GDSCR", 1, kCxGdscr},
    {"CX_GDS_HW_CTRL", 1, kCxGdsHwCtrl},
    {"GMU_CM3_SYSRESET", 2, GMU_CM3_SYSRESET},
    {"GMU_CM3_FW_INIT_RESULT", 2, GMU_CM3_FW_INIT_RESULT},
    {"GMU_CORE_FW_VERSION", 2, GMU_CORE_FW_VERSION},
    {"GMU_HFI_CTRL_STATUS", 2, GMU_HFI_CTRL_STATUS},
    {"GMU_PWR_CLK_STATUS", 2, GMU_PWR_CLK_STATUS},
    {"GMU_RPMH_POWER_STATE", 2, GPU_GMU_CX_GMU_RPMH_POWER_STATE},
    {"GMU_AO_CX_BUSY", 2, GPU_GMU_AO_GPU_CX_BUSY_STATUS},
    {"GMU_GENERAL_8", 2, GMU_GENERAL_8},
    {"GMU_GENERAL_9", 2, GMU_GENERAL_9},
    {"GMU_GENERAL_10", 2, GMU_GENERAL_10},
    {"RSCC_STATUS0_DRV0", 3, GPU_RSCC_RSC_STATUS0_DRV0},
    {"RSCC_SEQ_BUSY_DRV0", 3, RSCC_SEQ_BUSY_DRV0},
    {"CX_MISC_SW_FUSE", 4, CX_MISC_SW_FUSE_VALUE},
    {"CX_MISC_SLICE_ENABLE", 4, CX_MISC_SLICE_ENABLE_FINAL},
    {"CX_MISC_TCM_RET_CNTL", 4, CX_MISC_TCM_RET_CNTL},
    {"CX_MISC_GFX_PWR_CLK", 4, CX_MISC_GFX_PWR_CLK_STATUS},
    {"GX_GDSCR", 2, static_cast<uint32_t>(kGxGdscrOff / 4)},
    {"GX_GDSCR_CFG", 2, static_cast<uint32_t>((kGxGdscrOff + 4) / 4)},
};
constexpr unsigned kSurveyRegCount = sizeof(kSurveyRegs) / sizeof(kSurveyRegs[0]);
constexpr unsigned kSmmuMaxSmrs = 128;
constexpr unsigned kSmmuMaxCbs  = 128;

struct Snapshot {
    bool valid[kSurveyRegCount];
    uint32_t value[kSurveyRegCount];
    bool cx, gmu, smmu;
    uint32_t scr0, idr0, idr1, idr2, gfsr, nsmr, ncb;
    uint32_t smr[kSmmuMaxSmrs], s2cr[kSmmuMaxSmrs], cbSctlr[kSmmuMaxCbs], cbar[kSmmuMaxCbs];
};

Snapshot gFound = {}, gAfter = {};

vm_offset_t surveyRegVa(const SurveyReg &r) {
    switch (r.where) {
    case 0: return gGcc + r.off;
    case 1: return gpuccVa(r.off);
    case 2: return gGpu + 4UL * r.off;
    case 3: return gGpu + kRsccOff + 4UL * r.off;
    default: return gGpu + kCxMiscOff + 4UL * r.off;
    }
}

void smmuGeometry(uint32_t idr1) {
    gSmmuPgSize = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    gSmmuNumPage = 1u << (((idr1 >> 28) & 7u) + 1u);
}

void takeSnapshot(Snapshot &s, bool quiet) {
    bzero(&s, sizeof(s));
    const uint32_t cfgAhb = rd32(gGcc + kGccGpuCfgAhbCbcr);
    const bool gpuccOk = (cfgAhb & kCbcrOff) == 0;
    s.cx = gpuccOk && cxOn();
    s.gmu = gpuccOk && gmuReadable();
    s.smmu = gpuccOk && smmuReadable();

    for (unsigned i = 0; i < kSurveyRegCount; ++i) {
        const SurveyReg &r = kSurveyRegs[i];
        if (r.where >= 1 && !gpuccOk) continue;
        if (r.where >= 2 && !s.gmu) continue;
        s.value[i] = rd32(surveyRegVa(r));
        s.valid[i] = true;
    }

    if (!quiet) {
        IOLog("OPD2515-GPU: survey GCC gpll0=0x%08x cfg_ahb=0x%08x gemnoc=0x%08x | cx=%u gmu=%u smmu=%u\n",
              s.value[0], s.value[1], s.value[2], s.cx ? 1u : 0u, s.gmu ? 1u : 0u, s.smmu ? 1u : 0u);
        if (gpuccOk) {
            IOLog("OPD2515-GPU: survey GPUCC PLL0 mode=0x%x op=0x%x st=0x%x L=0x%x alpha=0x%x uctl=0x%x/%x\n",
                  rdCc(kPllMode), rdCc(kPllOpmode), rdCc(kPllState), rdCc(kPllL), rdCc(kPllAlpha),
                  rdCc(kPllUserCtl), rdCc(kPllUserCtlU));
            IOLog("OPD2515-GPU: survey GPUCC CX gdscr=0x%08x hw_ctrl=0x%08x smmu_vote=0x%08x ahb=0x%08x cx_gmu=0x%08x hub=0x%08x\n",
                  rdCc(kCxGdscr), rdCc(kCxGdsHwCtrl), rdCc(kCbcrSmmuVote),
                  rdCc(kCbcrAhb), rdCc(kCbcrCxGmu), rdCc(kCbcrHubCxInt));
        }
    }

    if (!s.smmu) return;
    s.scr0 = rd32(gSmmu + kSmmuScr0);
    s.idr0 = rd32(gSmmu + kSmmuIdr0);
    s.idr1 = rd32(gSmmu + kSmmuIdr1);
    s.idr2 = rd32(gSmmu + kSmmuIdr2);
    s.gfsr = rd32(gSmmu + kSmmuSgfsr);
    smmuGeometry(s.idr1);
    s.nsmr = s.idr0 & 0xffu;
    s.ncb = s.idr1 & 0xffu;
    if (s.nsmr > kSmmuMaxSmrs || s.ncb > kSmmuMaxCbs || gSmmuNumPage * gSmmuPgSize * 2u > kSmmuSize) {
        IOLog("OPD2515-GPU: SMMU geometry out of range (idr0=0x%x idr1=0x%x)\n", s.idr0, s.idr1);
        s.smmu = false;
        return;
    }
    for (uint32_t i = 0; i < s.nsmr; ++i) {
        s.smr[i] = rd32(gSmmu + smmuSmr(i));
        s.s2cr[i] = rd32(gSmmu + smmuS2cr(i));
    }
    for (uint32_t i = 0; i < s.ncb; ++i) {
        s.cbSctlr[i] = rd32(gSmmu + smmuCb(i) + kCbSctlr);
        s.cbar[i] = rd32(gSmmu + smmuCbar(i));
    }
    if (!quiet) {
        IOLog("OPD2515-GPU: SMMU sCR0=0x%08x idr0=0x%08x(smrs=%u) idr1=0x%08x(cbs=%u pg=%u np=%u) idr2=0x%08x gfsr=0x%08x\n",
              s.scr0, s.idr0, s.nsmr, s.idr1, s.ncb, gSmmuPgSize, gSmmuNumPage, s.idr2, s.gfsr);
    }
}

uint32_t compareSnapshots(const Snapshot &a, const Snapshot &b) {
    uint32_t diffs = 0;
    for (unsigned i = 0; i < kSurveyRegCount; ++i) {
        if (a.valid[i] && b.valid[i] && a.value[i] != b.value[i]) {
            ++diffs;
            IOLog("OPD2515-GPU: diff %s: found=0x%x now=0x%x\n", kSurveyRegs[i].name, a.value[i], b.value[i]);
        } else if (a.valid[i] != b.valid[i]) {
            ++diffs;
            IOLog("OPD2515-GPU: diff %s: readable %u -> %u\n", kSurveyRegs[i].name, a.valid[i] ? 1u : 0u, b.valid[i] ? 1u : 0u);
        }
    }
    if (a.smmu && b.smmu) {
        if (a.scr0 != b.scr0) {
            ++diffs;
            IOLog("OPD2515-GPU: diff SMMU sCR0: 0x%x -> 0x%x\n", a.scr0, b.scr0);
        }
        for (uint32_t i = 0; i < a.nsmr && i < b.nsmr; ++i) {
            if (a.smr[i] != b.smr[i] || a.s2cr[i] != b.s2cr[i]) {
                ++diffs;
                IOLog("OPD2515-GPU: diff SMMU SMR/S2CR[%u]: 0x%x/0x%x -> 0x%x/0x%x\n",
                      i, a.smr[i], a.s2cr[i], b.smr[i], b.s2cr[i]);
            }
        }
        for (uint32_t i = 0; i < a.ncb && i < b.ncb; ++i) {
            if (a.cbSctlr[i] != b.cbSctlr[i]) {
                ++diffs;
                IOLog("OPD2515-GPU: diff SMMU CB[%u] SCTLR: 0x%x -> 0x%x\n", i, a.cbSctlr[i], b.cbSctlr[i]);
            }
        }
    }
    return diffs;
}

// ---- cmd-db (read-only byte-wise access) ----
struct CmdDbSlave {
    uint16_t id, header_offset, data_offset, count, version, reserved[3];
};

struct CmdDbEntry {
    char id[8];
    uint32_t priority[2];
    uint32_t address;
    uint16_t length, offset;
};

void cmdDbCopy(void *dst, const volatile uint8_t *src, size_t n) {
    uint8_t *d = static_cast<uint8_t *>(dst);
    for (size_t i = 0; i < n; ++i) d[i] = src[i];
}

uint32_t cmdDbFind(const char *name, const volatile uint8_t **aux, unsigned *auxLen) {
    char id[8] = {};
    *aux = nullptr;
    *auxLen = 0;
    if (!gCmdDb || !(gCmdDb[4] == 0xdb && gCmdDb[5] == 0x30 && gCmdDb[6] == 0x03 && gCmdDb[7] == 0x0c)) {
        return 0;
    }
    const size_t nlen = strlen(name);
    memcpy(id, name, nlen < sizeof(id) ? nlen : sizeof(id));
    const volatile uint8_t *data = gCmdDb + 8 + 8 * sizeof(CmdDbSlave) + 8;
    for (unsigned s = 0; s < 8; ++s) {
        CmdDbSlave slave = {};
        cmdDbCopy(&slave, gCmdDb + 8 + s * sizeof(slave), sizeof(slave));
        if (slave.id == 0 || slave.count > 512) continue;
        for (unsigned i = 0; i < slave.count; ++i) {
            CmdDbEntry e = {};
            cmdDbCopy(&e, data + slave.header_offset + i * sizeof(e), sizeof(e));
            if (memcmp(e.id, id, sizeof(id)) != 0) continue;
            if ((uint32_t)slave.data_offset + e.offset + e.length <= kCmdDbSize) {
                *aux = data + slave.data_offset + e.offset;
                *auxLen = e.length;
            }
            return e.address;
        }
    }
    return 0;
}

struct ArcRail {
    const char *name;
    uint32_t address;
    uint16_t level[32];
    unsigned count;
};

bool arcRead(ArcRail &a, bool quiet) {
    const volatile uint8_t *aux = nullptr;
    unsigned len = 0;
    a.count = 0;
    a.address = cmdDbFind(a.name, &aux, &len);
    for (unsigned i = 0; a.address && aux && i < len / 2 && i < 32; ++i) {
        a.level[i] = static_cast<uint16_t>(aux[2 * i] | (aux[2 * i + 1] << 8));
        a.count = i + 1;
    }
    while (a.count > 0 && a.level[a.count - 1] == 0) --a.count;
    if (!quiet) {
        char buf[220] = {};
        int at = 0;
        for (unsigned i = 0; i < a.count && at < (int)sizeof(buf) - 8; ++i) {
            at += snprintf(buf + at, sizeof(buf) - (size_t)at, " %u", a.level[i]);
        }
        IOLog("OPD2515-GPU: cmd-db %-8s @0x%05x (%u lvls):%s\n", a.name, a.address, a.count,
              a.address ? buf : " (not found)");
    }
    return a.address != 0 && a.count != 0;
}

int arcIndex(const ArcRail &a, uint32_t lvl, bool clamp) {
    for (unsigned j = 0; j < a.count; ++j) {
        if (a.level[j] >= lvl) return static_cast<int>(j);
    }
    return (clamp && a.count) ? static_cast<int>(a.count - 1) : -1;
}

// ---- Alor (SM8845P / Adreno 829) OPP & BW tables (verified from capture/live.dts:15993-16153) ----
struct GpuOpp { uint32_t mhz, level, kbps, acd; };
constexpr GpuOpp kAlorGpuOpps[] = {
    { 195,  52,  2136718, 0xc82f5ffdu },
    { 301,  56,  5285156, 0xc82f5ffdu },
    { 403,  64,  5285156, 0xc8295ffdu },
    { 500,  80,  5285156, 0xc8295ffdu },
    { 589, 128,  6074218, 0xc02b5ffdu },
    { 646, 144,  6074218, 0x882f5ffdu },
    { 714, 192,  6074218, 0x882f5ffdu },
    { 732, 224,  8171875, 0x882e5ffdu },
    { 795, 256, 12449218, 0x882d5ffdu },
    { 826, 288, 12449218, 0x882c5ffdu },
    { 891, 320, 12449218, 0xa82b5ffdu },
    { 925, 336, 12449218, 0xa82b5ffdu },
    { 975, 384, 14398437, 0x882b5ffdu },
    {1025, 400, 14398437, 0xa82a5ffdu },
    {1075, 416, 14398437, 0x882a5ffdu },
    {1150, 432, 18671875, 0xa8295ffdu },
    {1225, 448, 18671875, 0x88295ffdu },
};

struct GmuOpp { uint32_t mhz, level; };
constexpr GmuOpp kAlorGmuOpps[] = {
    {475,  56},
    {575,  64},
    {700, 128},
    {725, 192},
    {750, 256},
};

constexpr unsigned kGxMax = 32;
constexpr unsigned kCxMax = 6;
constexpr unsigned kBwMax = 16;
constexpr unsigned kBwWords = 160;

uint32_t gGpuMhz[kGxMax], gGpuLevel[kGxMax], gGpuKbps[kGxMax];
uint32_t gGxVotes[kGxMax], gDepVotes[kGxMax], gCxVotes[kCxMax], gBwKbps[kBwMax];
unsigned gNumGpu = 0, gNumGmu = 0, gNumBw = 0;
volatile uint32_t gCurGpuOpp = 0, gCurGpuMhz = 0, gCurGpuBwKbps = 0;
volatile bool gApiUp = false;
volatile uint32_t gLastFence = 0;
uint32_t gFixedGpuOpp = 5u;
IOLock *gHfiLock = nullptr;
bool gHfiQuiet = false;
volatile uint32_t gGpuDcvsWant = 0u;
volatile uint32_t gGpuDcvsOn   = 0u;
int gGpuDcvsEvt = 0;
volatile uint32_t gGpuBusyPct  = 0u;
opd2515_power::GpuDcvsState gDcvs = {};
uint32_t gDcvsSaved[3] = {};
uint64_t gDcvsLastBusyTicks = 0ULL;
uint64_t gDcvsLastAbs       = 0ULL;
uint32_t gDcvsLastFence     = 0u;
uint32_t gDcvsThermCnt      = 0u;
uint32_t gDcvsProfileGen    = 0u;
// Wave 3B T1.3: CX-domain GBIF/GBIF_PWR counters & decoupled BW-DCVS (E3-verified -768.9 mW mean / -731.0 mW med on gpu_bw_30s)
volatile uint32_t gGpuBwDcvsOn       = 1u;
volatile uint32_t gGpuBwGxFloorOpp   = 10u; // 826 MHz (stock Android gpu_bw_30s freq)
volatile uint32_t gCurGpuBwIdx       = 0u;
volatile uint32_t gLastGpuVotedAb    = 0u;
opd2515_power::GpuBwDcvsState gBwDcvs = {};
uint32_t gGbifSaved[3]               = {};
uint32_t gGbifLast[6]                = {};
uint32_t gPerfMsg[5 + 3 * kGxMax + 2 + 2 * kCxMax];
unsigned gPerfWords = 0;
uint32_t gBwMsg[kBwWords];

inline uint32_t bcmCmd(bool commit, bool valid, uint32_t x, uint32_t y) {
    return (static_cast<uint32_t>(commit) << 30) | (static_cast<uint32_t>(valid) << 29) |
           ((x & 0x3fffu) << 14) | (y & 0x3fffu);
}

__attribute__((noinline))
bool buildHfiTables() {
    ArcRail gfx = {"gfx.lvl", 0, {}, 0};
    ArcRail mx  = {"mx.lvl", 0, {}, 0};
    ArcRail cx  = {"cx.lvl", 0, {}, 0};
    ArcRail gmxc = {"gmxc.lvl", 0, {}, 0};
    ArcRail gbx  = {"gbx.lvl", 0, {}, 0};

    if (!arcRead(gfx, false) || !arcRead(mx, false) || !arcRead(cx, false)) {
        IOLog("OPD2515-GPU: cmd-db missing gfx/mx/cx; cannot build HFI tables\n");
        return false;
    }
    const ArcRail *sec = arcRead(gmxc, false) ? &gmxc : &mx;
    (void)arcRead(gbx, false);

    gNumGpu = 1;
    gNumBw = 1;
    gGpuMhz[0] = gGpuLevel[0] = gGpuKbps[0] = 0;
    gBwKbps[0] = 0;
    for (unsigned i = 0; i < sizeof(kAlorGpuOpps) / sizeof(kAlorGpuOpps[0]) && gNumGpu < kGxMax; ++i) {
        gGpuMhz[gNumGpu] = kAlorGpuOpps[i].mhz;
        gGpuLevel[gNumGpu] = kAlorGpuOpps[i].level;
        gGpuKbps[gNumGpu] = kAlorGpuOpps[i].kbps;
        ++gNumGpu;
    }
    // Exact 11-level Alor DT qcom,bus-table-ddr (live.dts:15959, verified in msm_kgsl.ko)
    gNumBw = 0;
    for (unsigned i = 0; i < opd2515_power::kAlorBusTableDdrCount && gNumBw < kBwMax; ++i) {
        gBwKbps[gNumBw++] = opd2515_power::kAlorBusTableDdr[i];
    }

    gGxVotes[0] = (static_cast<uint32_t>(gfx.level[0]) << 16) |
                  (static_cast<uint32_t>(arcIndex(*sec, gfx.level[0], true)) << 8);
    gDepVotes[0] = 0xffffffffu;
    for (unsigned i = 1; i < gNumGpu; ++i) {
        const int p = arcIndex(gfx, gGpuLevel[i], false);
        if (p < 0) {
            IOLog("OPD2515-GPU: gfx.lvl missing level %u (%u MHz)\n", gGpuLevel[i], gGpuMhz[i]);
            return false;
        }
        const int s = arcIndex(*sec, gfx.level[p], true);
        gGxVotes[i] = (static_cast<uint32_t>(gfx.level[p]) << 16) |
                      (static_cast<uint32_t>(s) << 8) | static_cast<uint32_t>(p);
        const int m = arcIndex(mx, gGpuLevel[i], true);
        gDepVotes[i] = (0x3fffu << 14) | (static_cast<uint32_t>(m) << 8) | 0xffu;
        if (gbx.count) {
            const int bx = arcIndex(gbx, gfx.level[p], true);
            gDepVotes[i] = (gDepVotes[i] & ~(0x3fu << 20)) | ((static_cast<uint32_t>(bx) & 0x3fu) << 20);
        }
    }

    gNumGmu = 1;
    gCxVotes[0] = (static_cast<uint32_t>(cx.level[0]) << 16) |
                  (static_cast<uint32_t>(arcIndex(mx, cx.level[0], true)) << 8);
    for (unsigned i = 0; i < sizeof(kAlorGmuOpps) / sizeof(kAlorGmuOpps[0]) && gNumGmu < kCxMax; ++i, ++gNumGmu) {
        const int p = arcIndex(cx, kAlorGmuOpps[i].level, false);
        if (p < 0) {
            IOLog("OPD2515-GPU: cx.lvl missing level %u (GMU %u MHz)\n", kAlorGmuOpps[i].level, kAlorGmuOpps[i].mhz);
            return false;
        }
        const int s = arcIndex(mx, cx.level[p], true);
        gCxVotes[gNumGmu] = (static_cast<uint32_t>(cx.level[p]) << 16) |
                            (static_cast<uint32_t>(s) << 8) | static_cast<uint32_t>(p);
    }

    unsigned at = 0;
    gPerfMsg[at++] = 0;
    gPerfMsg[at++] = 0;
    gPerfMsg[at++] = 1;  // HFI_TABLE_GPU_PERF
    gPerfMsg[at++] = gNumGpu;
    gPerfMsg[at++] = 3;
    for (unsigned i = 0; i < gNumGpu; ++i) {
        gPerfMsg[at++] = gGxVotes[i];
        gPerfMsg[at++] = gDepVotes[i];
        gPerfMsg[at++] = gGpuMhz[i] * 1000u;
    }
    gPerfMsg[at++] = gNumGmu;
    gPerfMsg[at++] = 2;
    gPerfMsg[at++] = gCxVotes[0];
    gPerfMsg[at++] = 0;
    for (unsigned i = 1; i < gNumGmu; ++i) {
        gPerfMsg[at++] = gCxVotes[i];
        gPerfMsg[at++] = kAlorGmuOpps[i - 1].mhz * 1000u;
    }
    gPerfWords = at;

    // BW table (SH0/16, MC0/4, ACV perfmode bit 2 >= 10687500 kB/s, CN0)
    struct BcmDef { const char *name; uint32_t buswidth; bool fixed; uint32_t perfmode; uint32_t perfmodeKbps; };
    static constexpr BcmDef kBcms[3] = {
        {"SH0", 16, false, 0, 0},
        {"MC0",  4, false, 0, 0},
        {"ACV",  0, true,  1u << 2, 10687500u},
    };
    bzero(gBwMsg, sizeof(gBwMsg));
    const volatile uint8_t *aux[3] = {};
    unsigned auxLen[3] = {};
    uint32_t unit[3] = {}, width[3] = {}, vcd[3] = {};
    for (unsigned j = 0; j < 3; ++j) {
        gBwMsg[24 + j] = cmdDbFind(kBcms[j].name, &aux[j], &auxLen[j]);
        if (!gBwMsg[24 + j] || !aux[j] || auxLen[j] < 8) {
            IOLog("OPD2515-GPU: cmd-db missing BCM %s\n", kBcms[j].name);
            return false;
        }
        uint8_t raw[8] = {};
        cmdDbCopy(raw, aux[j], 8);
        unit[j] = raw[0] | (static_cast<uint32_t>(raw[1]) << 8) |
                  (static_cast<uint32_t>(raw[2]) << 16) | (static_cast<uint32_t>(raw[3]) << 24);
        width[j] = raw[4] | (static_cast<uint32_t>(raw[5]) << 8);
        vcd[j] = raw[6];
        if (!kBcms[j].fixed && unit[j] == 0) return false;
    }
    const volatile uint8_t *cn0Aux = nullptr;
    unsigned cn0Len = 0;
    gBwMsg[6] = cmdDbFind("CN0", &cn0Aux, &cn0Len);
    if (!gBwMsg[6]) {
        IOLog("OPD2515-GPU: cmd-db missing BCM CN0\n");
        return false;
    }
    gBwMsg[1] = gNumBw;
    gBwMsg[2] = 1;
    gBwMsg[3] = 3;
    for (unsigned i = 0; i < gNumBw; ++i) {
        uint32_t *d = &gBwMsg[32 + 8 * i];
        for (unsigned j = 0; j < 3; ++j) {
            const bool commit = (j == 2) || (vcd[j] != vcd[j + 1]);
            if (gBwKbps[i] == 0) {
                d[j] = bcmCmd(commit, false, 0, 0);
            } else if (kBcms[j].fixed) {
                d[j] = bcmCmd(commit, true, 0, gBwKbps[i] >= kBcms[j].perfmodeKbps ? kBcms[j].perfmode : 0);
            } else {
                const uint64_t peak = static_cast<uint64_t>(gBwKbps[i]) * width[j] / kBcms[j].buswidth * 1000ULL / unit[j];
                const uint32_t vote = static_cast<uint32_t>(peak < 1 ? 1 : (peak > 0x3fff ? 0x3fff : peak));
                d[j] = bcmCmd(commit, true, vote, vote);
            }
        }
    }
    for (unsigned j = 0; j < 3; ++j) {
        if (gBwMsg[32 + j] & bcmCmd(true, false, 0, 0)) gBwMsg[5] |= (1u << j);
    }
    gBwMsg[12] = bcmCmd(true, false, 0, 0);  // cnoc off
    gBwMsg[18] = bcmCmd(true, true, 0, 1);   // cnoc on
    gBwMsg[4] = 1;

    IOLog("OPD2515-GPU: HFI tables ready: %u GPU OPPs (%u..%u MHz), %u GMU OPPs, %u BW lvls | SH0@0x%x MC0@0x%x ACV@0x%x CN0@0x%x\n",
          gNumGpu, gGpuMhz[1], gGpuMhz[gNumGpu - 1], gNumGmu, gNumBw,
          gBwMsg[24], gBwMsg[25], gBwMsg[26], gBwMsg[6]);
    return true;
}

// ---- Firmware parsing ----
struct FwBlock { uint32_t addr, size, type, value; };
uint32_t gFwVersion = 0;

bool fwCheck() {
    if (opd2515_gmu_fw_image[0] == 0x47 && opd2515_gmu_fw_image[1] == 0 && opd2515_gmu_fw_image[111685] == 0) {
        setGpuTelemetry(kOpdGpuTelemetryTzResult, 0x11111111u);
        IOLog("OPD2515-GPU: gen80900_gmu.bin placeholder (not injected); GPU stays off\n");
        return false;
    }
    IOLog("OPD2515-GPU: pinned FW sizes: gmu=%llu sqe=%llu zap=%llu\n",
          (unsigned long long)kGmuFwSize,
          (unsigned long long)kSqeFwSize,
          (unsigned long long)kZapFwSize);
    if (kGmuFwSize < sizeof(FwBlock)) {
        IOLog("OPD2515-GPU: gen80900_gmu.bin not linked; GPU stays off\n");
        return false;
    }
    uint32_t blocks = 0, dataBlocks = 0, itcm = 0, dtcm = 0, mem = 0;
    gFwVersion = 0;
    for (uint64_t at = 0; at + sizeof(FwBlock) <= kGmuFwSize;) {
        FwBlock b = {};
        memcpy(&b, opd2515_gmu_fw_image + at, sizeof(b));
        if (at + sizeof(b) + b.size > kGmuFwSize) {
            setGpuTelemetry(kOpdGpuTelemetryTzResult, 0x22220000u | (blocks & 0xffffu));
            IOLog("OPD2515-GPU: gen80900_gmu.bin truncated at block %u\n", blocks);
            return false;
        }
        if (b.size >= 4 && b.type == kFwBlockTypeData) {
            ++dataBlocks;
            if (b.addr - kItcmBase < kTcmSize) {
                itcm += b.size;
            } else if (b.addr - kDtcmBase < kTcmSize) {
                dtcm += b.size;
                if (kDtcmBase + 0x3fe0u >= b.addr && kDtcmBase + 0x3fe4u <= b.addr + b.size) {
                    memcpy(&gFwVersion, opd2515_gmu_fw_image + at + sizeof(b) + (kDtcmBase + 0x3fe0u - b.addr), 4);
                }
            } else {
                mem += b.size;
            }
        }
        ++blocks;
        at += sizeof(b) + b.size;
    }
    setGpuTelemetry(kOpdGpuTelemetryTzResult, (itcm << 16) | (dataBlocks << 8) | (blocks & 0xffu));
    IOLog("OPD2515-GPU: gen80900_gmu.bin OK: %u blocks (%u data: ITCM=%u DTCM=%u MEM=%u), ver=0x%08x (%u.%u.%u)\n",
          blocks, dataBlocks, itcm, dtcm, mem, gFwVersion,
          gFwVersion >> 28, (gFwVersion >> 16) & 0xfffu, gFwVersion & 0xffffu);
    return dataBlocks != 0 && itcm != 0;
}

// ---- GMU & 3D Core Memory + 4 KiB SMMU Page Tables (39-bit VA -> 36-bit PA) ----
struct GmuBlock {
    const char *name;
    uint32_t iova, size;
    bool contiguous;
    uint64_t attr;
    IOBufferMemoryDescriptor *desc;
    vm_offset_t va;
    uint64_t pa0;
};

GmuBlock gIcache      = {"icache",  kIcacheIova,  kIcacheSize,  false, kPteGmu,                       nullptr, 0, 0};
GmuBlock gDummy       = {"dummy",   kDummyIova,   kDummySize,   false, kPteGmu,                       nullptr, 0, 0};
GmuBlock gGmuLog      = {"log",     kLogIova,     kLogSize,     false, kPteGmu,                       nullptr, 0, 0};
GmuBlock gHfiMem      = {"hfi",     kHfiIova,     kHfiSize,     true,  kPteGmu,                       nullptr, 0, 0};
GmuBlock gGmuDebug    = {"debug",   kDebugIova,   kDebugSize,   false, kPteGmu,                       nullptr, 0, 0};
GmuBlock gCoreRing    = {"ring",    kRingIova,    kRingSize,    true,  kPteCore,                      nullptr, 0, 0};
GmuBlock gCoreSqe     = {"sqe",     kSqeIova,     kSqeSize,     false, kPteCore | kPteReadOnly,       nullptr, 0, 0};
GmuBlock gCoreScratch = {"scratch", kScratchIova, kScratchSize, true,  kPteCore,                      nullptr, 0, 0};
GmuBlock gCorePwrup   = {"pwrup",   kPwrupIova,   kPwrupSize,   false, kPteCore,                      nullptr, 0, 0};
GmuBlock gCoreIb      = {"ib",      kIbIova,      kIbSize,      false, kPteCore,                      nullptr, 0, 0};
GmuBlock *const gGmuBlocks[] = {
    &gIcache, &gDummy, &gGmuLog, &gHfiMem, &gGmuDebug,
    &gCoreRing, &gCoreSqe, &gCoreScratch, &gCorePwrup, &gCoreIb,
};
constexpr unsigned kNumGmuBlocks = sizeof(gGmuBlocks) / sizeof(gGmuBlocks[0]);

IOBufferMemoryDescriptor *gTableGroups[(kTablesMax + kTablesPerGroup - 1) / kTablesPerGroup] = {};
uint64_t *gTables[kTablesMax] = {};
uint64_t gTablePa[kTablesMax] = {};
unsigned gNumTables = 0;

int tableNew() {
    if (gNumTables >= kTablesMax) return -1;
    const unsigned grp = gNumTables / kTablesPerGroup;
    const unsigned slot = gNumTables % kTablesPerGroup;
    if (slot == 0) {
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
            kTablesPerGroup * kTableBytes, kPhysMask36);
        if (!d) return -1;
        if (d->prepare(kIODirectionInOut) != kIOReturnSuccess) {
            d->release();
            return -1;
        }
        IOByteCount segLen = 0;
        const addr64_t pa = d->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        if (!pa || segLen < kTablesPerGroup * kTableBytes || (pa >> 36) != 0) {
            d->complete(kIODirectionInOut);
            d->release();
            return -1;
        }
        bzero(d->getBytesNoCopy(), kTablesPerGroup * kTableBytes);
        gTableGroups[grp] = d;
    }
    IOBufferMemoryDescriptor *d = gTableGroups[grp];
    IOByteCount segLen = 0;
    const vm_offset_t baseVa = reinterpret_cast<vm_offset_t>(d->getBytesNoCopy());
    const uint64_t basePa = d->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
    gTables[gNumTables] = reinterpret_cast<uint64_t *>(baseVa + kTableBytes * slot);
    gTablePa[gNumTables] = basePa + kTableBytes * slot;
    return static_cast<int>(gNumTables++);
}

int tableOf(uint64_t entry) {
    const uint64_t pa = entry & kPteAddrMask;
    for (unsigned i = 0; i < gNumTables; ++i) {
        if (gTablePa[i] == pa) return static_cast<int>(i);
    }
    return -1;
}

bool mapPage(uint64_t iova, uint64_t pa, uint64_t attr) {
    if ((gNumTables == 0 && tableNew() != 0) || (iova >> 39) != 0 || (pa >> 36) != 0) return false;
    int t = 0;
    for (unsigned level = 0; level < 2; ++level) {
        uint64_t *e = &gTables[t][(iova >> (30 - 9 * level)) & 0x1ffu];
        if (!(*e & 1ULL)) {
            const int n = tableNew();
            if (n < 0) return false;
            *e = gTablePa[n] | kPteValid;
        }
        t = tableOf(*e);
        if (t < 0) return false;
    }
    gTables[t][(iova >> 12) & 0x1ffu] = (pa & kPteAddrMask) | (attr ? attr : kPteGmu) | kPteValid;
    return true;
}

void gmuMemoryFree() {
    for (unsigned i = 0; i < kNumGmuBlocks; ++i) {
        if (gGmuBlocks[i]->desc) {
            gGmuBlocks[i]->desc->complete(kIODirectionInOut);
            gGmuBlocks[i]->desc->release();
            gGmuBlocks[i]->desc = nullptr;
            gGmuBlocks[i]->va = 0;
            gGmuBlocks[i]->pa0 = 0;
        }
    }
    const unsigned groups = (gNumTables + kTablesPerGroup - 1) / kTablesPerGroup;
    for (unsigned i = 0; i < groups; ++i) {
        if (gTableGroups[i]) {
            gTableGroups[i]->complete(kIODirectionInOut);
            gTableGroups[i]->release();
            gTableGroups[i] = nullptr;
        }
    }
    gNumTables = 0;
}

__attribute__((noinline))
bool gmuMemoryMake() {
    for (unsigned i = 0; i < kNumGmuBlocks; ++i) {
        GmuBlock *b = gGmuBlocks[i];
        b->desc = b->contiguous
            ? IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                  kernel_task,
                  static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
                  b->size, kPhysMask36)
            : IOBufferMemoryDescriptor::withOptions(kIODirectionInOut, b->size, 4096u);
        if (!b->desc || b->desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
            IOLog("OPD2515-GPU: alloc %s (%u B) failed\n", b->name, b->size);
            if (b->desc) { b->desc->release(); b->desc = nullptr; }
            return false;
        }
        b->va = reinterpret_cast<vm_offset_t>(b->desc->getBytesNoCopy());
        bzero(reinterpret_cast<void *>(b->va), b->size);

        IOByteCount segLen = 0;
        b->pa0 = b->desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        if (b->contiguous && (!b->pa0 || segLen < b->size)) {
            IOLog("OPD2515-GPU: %s not physically contiguous (seg=%llu < %u)\n",
                  b->name, (unsigned long long)segLen, b->size);
            return false;
        }
        for (uint32_t off = 0; off < b->size; off += 4096u) {
            IOByteCount len = 0;
            const uint64_t pa = b->desc->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
            if (!pa || len < 4096u || !mapPage(b->iova + off, pa, b->attr)) {
                IOLog("OPD2515-GPU: mapPage failed for %s +0x%x (pa=0x%llx)\n",
                      b->name, off, (unsigned long long)pa);
                return false;
            }
        }
        toMemory(b->va, b->size);
    }
    for (unsigned i = 0; i < gNumTables; ++i) {
        toMemory(reinterpret_cast<vm_offset_t>(gTables[i]), kTableBytes);
    }
    IOLog("OPD2515-GPU: GMU mem ready: icache=0x%x(%u KB) log=0x%x hfi=0x%x(pa=0x%llx) | %u pts root=0x%llx\n",
          kIcacheIova, kIcacheSize / 1024u, kLogIova, kHfiIova,
          (unsigned long long)gHfiMem.pa0, gNumTables, (unsigned long long)gTablePa[0]);
    return true;
}

// ---- GPU SMMU context bank for GMU Stream 5 ----
int gCtxCb = -1, gCtxSmr = -1;
uint32_t gOldSmr = 0, gOldS2cr = 0, gOldCbar = 0, gOldCba2r = 0, gOldSctlr = 0, gOldActlr = 0, gOldScr0 = 0;
bool gScr0Changed = false;

bool smmuTlbSyncGlobal() {
    W_SMMU(kSmmuStlbgsync, "sTLBGSYNC", 0);
    return waitBits(gSmmu + kSmmuStlbgstatus, 1u, 0u, 100000);
}

__attribute__((noinline))
bool smmuContextOn() {
    Snapshot &s = gAfter;
    takeSnapshot(s, true);
    if (!s.smmu) {
        IOLog("OPD2515-GPU: SMMU not readable with CX on\n");
        return false;
    }
    IOLog("OPD2515-GPU: live SMMU sCR0=0x%08x smrs=%u cbs=%u pg=%u np=%u gfsr=0x%08x\n",
          s.scr0, s.nsmr, s.ncb, gSmmuPgSize, gSmmuNumPage, s.gfsr);
    for (uint32_t i = 0; i < s.nsmr; ++i) {
        if ((s.smr[i] & kSmrValid) && (((s.smr[i] ^ kGmuStream) & ~(s.smr[i] >> 16) & 0x7fffu) == 0)) {
            IOLog("OPD2515-GPU: SMR %u (0x%x) already matches stream %u (S2CR 0x%x); refusing takeover\n",
                  i, s.smr[i], kGmuStream, s.s2cr[i]);
            return false;
        }
    }
    gCtxSmr = -1;
    gCtxCb = -1;
    for (uint32_t i = 0; i < s.nsmr && gCtxSmr < 0; ++i) {
        if (!(s.smr[i] & kSmrValid)) gCtxSmr = static_cast<int>(i);
    }
    // Keep CB 0 reserved for the 3D core; pick first free CB >= 1 for GMU.
    for (uint32_t i = 1; i < s.ncb && gCtxCb < 0; ++i) {
        bool used = (s.cbSctlr[i] & 1u) != 0;
        for (uint32_t j = 0; j < s.nsmr; ++j) {
            used |= (s.smr[j] & kSmrValid) && (((s.s2cr[j] >> 16) & 3u) == 0) && ((s.s2cr[j] & 0xffu) == i);
        }
        if (!used) gCtxCb = static_cast<int>(i);
    }
    if (gCtxSmr < 0 || gCtxCb < 0) {
        IOLog("OPD2515-GPU: no free SMMU SMR (%d) or CB (%d)\n", gCtxSmr, gCtxCb);
        gCtxSmr = gCtxCb = -1;
        return false;
    }

    const uint32_t cb = static_cast<uint32_t>(gCtxCb);
    const uint32_t smrVal = kSmrValid | kGmuStream;
    const uint64_t root = gTablePa[0] | (1ULL << 48);  // ASID 1

    gOldScr0 = s.scr0;
    gOldSmr = s.smr[gCtxSmr];
    gOldS2cr = s.s2cr[gCtxSmr];
    gOldCbar = s.cbar[cb];
    gOldCba2r = rd32(gSmmu + smmuCba2r(cb));
    gOldSctlr = s.cbSctlr[cb];
    gOldActlr = rd32(gSmmu + smmuCb(cb) + kCbActlr);
    IOLog("OPD2515-GPU: SMMU assigning SMR %d + CB %u for GMU stream %u (TTBR0=0x%llx)\n",
          gCtxSmr, cb, kGmuStream, (unsigned long long)root);

    W_SMMU(smmuCb(cb) + kCbSctlr, "CB_SCTLR", 0);
    W_SMMU(smmuCb(cb) + kCbActlr, "CB_ACTLR", __atomic_load_n(&gGpuActlrTarget, __ATOMIC_ACQUIRE));
    W_SMMU(smmuCba2r(cb), "CBA2R", 1);
    W_SMMU(smmuCbar(cb), "CBAR", kCbarS1);
    W_SMMU(smmuCb(cb) + kCbTcr2, "CB_TCR2", kTcr2_36);
    W_SMMU(smmuCb(cb) + kCbTcr, "CB_TCR", kTcr39);
    W_SMMU(smmuCb(cb) + kCbTtbr0, "CB_TTBR0_LO", static_cast<uint32_t>(root));
    W_SMMU(smmuCb(cb) + kCbTtbr0 + 4, "CB_TTBR0_HI", static_cast<uint32_t>(root >> 32));
    W_SMMU(smmuCb(cb) + kCbTtbr1, "CB_TTBR1_LO", 0);
    W_SMMU(smmuCb(cb) + kCbTtbr1 + 4, "CB_TTBR1_HI", 0);
    W_SMMU(smmuCb(cb) + kCbMair0, "CB_MAIR0", kMair0Nc);
    W_SMMU(smmuCb(cb) + kCbMair1, "CB_MAIR1", 0);
    W_SMMU(smmuCb(cb) + kCbFsr, "CB_FSR", kFsrAll);
    W_SMMU(smmuCb(cb) + kCbTlbiasid, "CB_TLBIASID", 1);
    W_SMMU(smmuCb(cb) + kCbTlbsync, "CB_TLBSYNC", 0);
    if (!waitBits(gSmmu + smmuCb(cb) + kCbTlbstatus, 1u, 0u, 100000)) {
        IOLog("OPD2515-GPU: SMMU CB %u TLB sync timeout\n", cb);
        return false;
    }
    W_SMMU(smmuCb(cb) + kCbSctlr, "CB_SCTLR", kSctlrOn);
    W_SMMU(smmuS2cr(static_cast<uint32_t>(gCtxSmr)), "S2CR", cb);
    W_SMMU(smmuSmr(static_cast<uint32_t>(gCtxSmr)), "SMR", smrVal);
    if (s.scr0 & kSmmuScr0ClientPd) {
        W_SMMU(kSmmuTlbiAllNsnh, "TLBIALLNSNH", 0);
        W_SMMU(kSmmuTlbiAllH, "TLBIALLH", 0);
        if (!smmuTlbSyncGlobal()) {
            IOLog("OPD2515-GPU: SMMU global TLB sync timeout\n");
            return false;
        }
        W_SMMU(kSmmuScr0, "sCR0", s.scr0 & ~kSmmuScr0ClientPd);
        gScr0Changed = true;
    }
    if (rd32(gSmmu + smmuSmr(static_cast<uint32_t>(gCtxSmr))) != smrVal ||
        (rd32(gSmmu + smmuS2cr(static_cast<uint32_t>(gCtxSmr))) & 0x300ffu) != cb ||
        !(rd32(gSmmu + smmuCb(cb) + kCbSctlr) & 1u) ||
        (rd32(gSmmu + kSmmuScr0) & kSmmuScr0ClientPd)) {
        IOLog("OPD2515-GPU: SMMU verify failed (smr=0x%x s2cr=0x%x sctlr=0x%x sCR0=0x%x)\n",
              rd32(gSmmu + smmuSmr(static_cast<uint32_t>(gCtxSmr))),
              rd32(gSmmu + smmuS2cr(static_cast<uint32_t>(gCtxSmr))),
              rd32(gSmmu + smmuCb(cb) + kCbSctlr), rd32(gSmmu + kSmmuScr0));
        return false;
    }
    return true;
}

bool smmuFaulted(const char *when) {
    if (gCtxCb < 0) return false;
    const uint32_t cb = static_cast<uint32_t>(gCtxCb);
    const uint32_t fsr = rd32(gSmmu + smmuCb(cb) + kCbFsr);
    if (!(fsr & kFsrAll)) return false;
    IOLog("OPD2515-GPU: SMMU FAULT (%s): fsr=0x%x far=0x%x%08x fsynr0=0x%x\n",
          when, fsr,
          rd32(gSmmu + smmuCb(cb) + kCbFar + 4),
          rd32(gSmmu + smmuCb(cb) + kCbFar),
          rd32(gSmmu + smmuCb(cb) + kCbFsynr0));
    return true;
}

void smmuContextOff() {
    if (gCtxCb < 0) return;
    const uint32_t cb = static_cast<uint32_t>(gCtxCb);
    if (!smmuReadable()) {
        gCtxCb = gCtxSmr = -1;
        return;
    }
    // Never write back reset garbage if CX was collapsed at initial survey.
    W_SMMU(smmuSmr(static_cast<uint32_t>(gCtxSmr)), "SMR", gFound.smmu ? gOldSmr : 0u);
    W_SMMU(smmuS2cr(static_cast<uint32_t>(gCtxSmr)), "S2CR", gFound.smmu ? gOldS2cr : kS2crFault);
    W_SMMU(smmuCb(cb) + kCbTlbiasid, "CB_TLBIASID", 1);
    W_SMMU(smmuCb(cb) + kCbTlbsync, "CB_TLBSYNC", 0);
    (void)waitBits(gSmmu + smmuCb(cb) + kCbTlbstatus, 1u, 0u, 100000);
    W_SMMU(smmuCb(cb) + kCbSctlr, "CB_SCTLR", gFound.smmu ? (gOldSctlr & ~1u) : 0u);
    if (gFound.smmu) {
        W_SMMU(smmuCbar(cb), "CBAR", gOldCbar);
        W_SMMU(smmuCba2r(cb), "CBA2R", gOldCba2r);
        W_SMMU(smmuCb(cb) + kCbActlr, "CB_ACTLR", gOldActlr);
    }
    if (gScr0Changed) {
        W_SMMU(kSmmuScr0, "sCR0", gOldScr0);
        gScr0Changed = false;
    }
    gCtxCb = gCtxSmr = -1;
}

// ---- TrustZone SCM (serialized via IOLock, handles INTERRUPTED / WAITQ_RESUME / WAITQ_ACK) ----
int32_t scmCall(uint64_t fn, uint64_t arginfo, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t *answer) {
    if (gScmLock) IOLockLock(gScmLock);
    uint64_t session = 0, f = fn, ai = arginfo, xa = a, xb = b, xc = c, xd = d;
    int waits = 0;
    int32_t ret = -1;

    for (int i = 0; i < 100; ++i) {
        register uint64_t x0 __asm__("x0") = (i == 0 || f != fn) ? f : 1ULL;
        register uint64_t x1 __asm__("x1") = ai;
        register uint64_t x2 __asm__("x2") = xa;
        register uint64_t x3 __asm__("x3") = xb;
        register uint64_t x4 __asm__("x4") = xc;
        register uint64_t x5 __asm__("x5") = xd;
        register uint64_t x6 __asm__("x6") = session;
        register uint64_t x7 __asm__("x7") = 0;

        __asm__ volatile("smc #0"
                         : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                         :
                         : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
        session = x6;
        if (x0 == 1ULL) {
            f = fn;
            continue;
        }
        if (x0 == 2ULL && waits < 300) {
            if (waits++ == 0) {
                IOLog("OPD2515-GPU: TZ call 0x%llx waitq resume (wq=0x%llx ctx=0x%llx)\n",
                      (unsigned long long)fn, (unsigned long long)x1, (unsigned long long)x2);
            }
            IOSleep(10);
            f = (1ULL << 30) | (2ULL << 24) | (0x24ULL << 8) | 2ULL;  // WAITQ_RESUME
            ai = 1;
            xa = x2;
            xb = xc = xd = 0;
            session = 0;
            i = 0;
            continue;
        }
        if (x0 == 3ULL && waits < 300) {
            if (waits++ == 0) {
                IOLog("OPD2515-GPU: TZ call 0x%llx waitq ack (ctx=0x%llx)\n",
                      (unsigned long long)fn, (unsigned long long)x2);
            }
            f = (1ULL << 30) | (2ULL << 24) | (0x24ULL << 8) | 1ULL;  // WAITQ_ACK
            ai = 1;
            xa = x2 & 0xffffffffULL;
            xb = xc = xd = 0;
            session = 0;
            i = 0;
            continue;
        }
        if (answer) *answer = x1;
        ret = static_cast<int32_t>(x0);
        break;
    }

    if (gScmLock) IOLockUnlock(gScmLock);
    return ret;
}

// ---- GPUCC / CX GDSC / PLL0 power-up & reverse teardown ----
struct PowerTook {
    bool gdscWaits, cx, gpll0Div, gemnoc, pllConfigured, pllEnabled, gmuRcg, hubRcg;
    bool ahb, cxGmu, cxo, hubCxInt, smmuVote;
    uint32_t gdscr, gmuCfg, hubCfg;
    uint32_t pll[13];
};
PowerTook gTook = {};
constexpr uint32_t kPllRegs[13] = {
    kPllMode, kPllOpmode, kPllState, kPllStatus, kPllL, kPllAlpha,
    kPllUserCtl, kPllUserCtlU, kPllConfigCtl, kPllConfigCtlU, kPllConfigCtlU1,
    kPllTestCtl, kPllTestCtlU
};

bool branchOn(uint32_t cbcr, const char *name, bool &tookIt, bool poll) {
    if (rdCc(cbcr) & kCbcrEnable) return true;
    W_CC(cbcr, name, rdCc(cbcr) | kCbcrEnable);
    tookIt = true;
    if (!poll) {
        IODelay(10);
        return true;
    }
    if (!waitBits(gpuccVa(cbcr), kCbcrOff, 0u, 2000)) {
        IOLog("OPD2515-GPU: %s stayed off (0x%x)\n", name, rdCc(cbcr));
        return false;
    }
    return true;
}

void branchBack(uint32_t cbcr, const char *name, bool &tookIt) {
    if (tookIt) {
        W_CC(cbcr, name, rdCc(cbcr) & ~kCbcrEnable);
        tookIt = false;
    }
}

bool rcgSet(uint32_t rcgr, uint32_t cfg, const char *name) {
    char nCmd[24], nCfg[24];
    snprintf(nCmd, sizeof(nCmd), "%s_CMD", name);
    snprintf(nCfg, sizeof(nCfg), "%s_CFG", name);
    W_CC(rcgr, nCmd, rdCc(rcgr) | kRcgRootEn);
    W_CC(rcgr + 4, nCfg, (rdCc(rcgr + 4) & ~kRcgCfgMask) | cfg);
    W_CC(rcgr, nCmd, rdCc(rcgr) | kRcgUpdate);
    if (!waitBits(gpuccVa(rcgr), kRcgUpdate, 0u, 5000)) {
        IOLog("OPD2515-GPU: %s update timeout (cmd=0x%x cfg=0x%x)\n", name, rdCc(rcgr), rdCc(rcgr + 4));
        W_CC(rcgr, nCmd, rdCc(rcgr) & ~kRcgRootEn);
        return false;
    }
    W_CC(rcgr, nCmd, rdCc(rcgr) & ~kRcgRootEn);
    return true;
}

bool pll0On() {
    const vm_offset_t p = gpuccVa(kPll0);
    for (unsigned i = 0; i < 13; ++i) gTook.pll[i] = rd32(p + kPllRegs[i]);
    if (rd32(p + kPllUserCtl) & kPllVoteRun) {
        IOLog("OPD2515-GPU: PLL0 in FSM vote mode (0x%x); aborting\n", rd32(p + kPllUserCtl));
        return false;
    }
    if ((rd32(p + kPllOpmode) & kPllRun) && (rd32(p + kPllMode) & kPllOutCtrl)) {
        IOLog("OPD2515-GPU: PLL0 already running (mode=0x%x L=0x%x)\n", rd32(p + kPllMode), rd32(p + kPllL));
        return true;
    }
    gTook.pllConfigured = true;
    W_CC(kPll0 + kPllL,           "PLL0_L",           0x31u | (0x48u << 16));
    W_CC(kPll0 + kPllAlpha,       "PLL0_ALPHA",       0x7aaau);
    W_CC(kPll0 + kPllConfigCtl,   "PLL0_CONFIG_CTL",  0x25c400e7u);
    W_CC(kPll0 + kPllConfigCtlU,  "PLL0_CONFIG_CTLU", 0x0a8062e0u);
    W_CC(kPll0 + kPllConfigCtlU1, "PLL0_CONFIG_CTLU1",0xf51dea20u);
    W_CC(kPll0 + kPllUserCtl,     "PLL0_USER_CTL",    0x00000408u);
    W_CC(kPll0 + kPllUserCtlU,    "PLL0_USER_CTL_U",  0x00000002u);
    W_CC(kPll0 + kPllMode,        "PLL0_MODE",        rd32(p + kPllMode) & ~kPllOutCtrl);
    W_CC(kPll0 + kPllOpmode,      "PLL0_OPMODE",      kPllStandby);
    W_CC(kPll0 + kPllMode,        "PLL0_MODE",        rd32(p + kPllMode) | kPllResetN);
    gTook.pllEnabled = true;
    W_CC(kPll0 + kPllOpmode,      "PLL0_OPMODE",      kPllRun);
    if (!waitBits(p + kPllMode, kPllLockDet, kPllLockDet, 2000)) {
        IOLog("OPD2515-GPU: PLL0 lock timeout (mode=0x%x state=0x%x)\n", rd32(p + kPllMode), rd32(p + kPllState));
        return false;
    }
    W_CC(kPll0 + kPllUserCtl,     "PLL0_USER_CTL",    rd32(p + kPllUserCtl) | kPllOutMask);
    W_CC(kPll0 + kPllMode,        "PLL0_MODE",        rd32(p + kPllMode) | kPllOutCtrl);
    IOLog("OPD2515-GPU: PLL0 locked: mode=0x%x L=0x%x alpha=0x%x uctl=0x%x\n",
          rd32(p + kPllMode), rd32(p + kPllL), rd32(p + kPllAlpha), rd32(p + kPllUserCtl));
    return true;
}

void pll0Back() {
    if (gTook.pllEnabled) {
        W_CC(kPll0 + kPllMode,    "PLL0_MODE",     rdCc(kPll0 + kPllMode) & ~kPllOutCtrl);
        W_CC(kPll0 + kPllUserCtl, "PLL0_USER_CTL", rdCc(kPll0 + kPllUserCtl) & ~kPllOutMask);
        W_CC(kPll0 + kPllOpmode,  "PLL0_OPMODE",   kPllStandby);
        gTook.pllEnabled = false;
    }
    if (gTook.pllConfigured) {
        for (unsigned i = 4; i < 13; ++i) {
            if (rdCc(kPll0 + kPllRegs[i]) != gTook.pll[i]) {
                W_CC(kPll0 + kPllRegs[i], "PLL0_RESTORE", gTook.pll[i]);
            }
        }
        W_CC(kPll0 + kPllOpmode, "PLL0_OPMODE_RESTORE", gTook.pll[1]);
        W_CC(kPll0 + kPllMode,   "PLL0_MODE_RESTORE",   gTook.pll[0]);
        gTook.pllConfigured = false;
    }
}

__attribute__((noinline))
bool powerUp() {
    bzero(&gTook, sizeof(gTook));
    gTook.gdscr = rdCc(kCxGdscr);
    if ((gTook.gdscr & kGdscWaitMask) != kGdscWaitCx) {
        W_CC(kCxGdscr, "CX_GDSCR_WAITS", (rdCc(kCxGdscr) & ~kGdscWaitMask) | kGdscWaitCx);
        gTook.gdscWaits = true;
    }
    if (!cxOn()) {
        W_CC(kCxGdscr, "CX_GDSCR", rdCc(kCxGdscr) & ~kGdscSwCollapse);
        gTook.cx = true;
        IODelay(1);
        if (!waitBits(gpuccVa(kCxGdsHwCtrl), kGdscPowerOn, kGdscPowerOn, 2000)) {
            IOLog("OPD2515-GPU: CX GDSC did not power on (gdscr=0x%x hw=0x%x)\n",
                  rdCc(kCxGdscr), rdCc(kCxGdsHwCtrl));
            return false;
        }
        IODelay(1);
    }
    if (!(rdCc(kCxGdscr) & kGdscRetainFf)) {
        W_CC(kCxGdscr, "CX_GDSCR_RETAIN", rdCc(kCxGdscr) | kGdscRetainFf);
    }

    if (!(rd32(gGcc + kGccGpll0Vote) & kGccVoteGpll0Div)) {
        W_GCC(kGccGpll0Vote, "GCC_GPLL0_VOTE", rd32(gGcc + kGccGpll0Vote) | kGccVoteGpll0Div);
        gTook.gpll0Div = true;
        IODelay(10);
    }

    gTook.gmuCfg = rdCc(kGmuRcgr + 4);
    gTook.hubCfg = rdCc(kHubRcgr + 4);
    if (!pll0On()) return false;
    gTook.gmuRcg = true;
    if (!rcgSet(kGmuRcgr, kRcgCfgGmu475, "GMU_RCGR")) return false;
    gTook.hubRcg = true;
    if (!rcgSet(kHubRcgr, kRcgCfgHub150, "HUB_RCGR")) return false;

    if (!branchOn(kCbcrAhb, "CBCR_AHB", gTook.ahb, false) ||
        !branchOn(kCbcrCxGmu, "CBCR_CX_GMU", gTook.cxGmu, true) ||
        !branchOn(kCbcrCxo, "CBCR_CXO", gTook.cxo, true)) {
        return false;
    }
    if (!(rd32(gGcc + kGccGpuGemnocGfxCbcr) & kCbcrEnable)) {
        W_GCC(kGccGpuGemnocGfxCbcr, "GCC_GPU_GEMNOC_GFX", rd32(gGcc + kGccGpuGemnocGfxCbcr) | kCbcrEnable);
        gTook.gemnoc = true;
        (void)waitBits(gGcc + kGccGpuGemnocGfxCbcr, kCbcrOff, 0u, 2000);
    }
    if (!branchOn(kCbcrHubCxInt, "CBCR_HUB_CX_INT", gTook.hubCxInt, true) ||
        !branchOn(kCbcrSmmuVote, "CBCR_SMMU_VOTE", gTook.smmuVote, true)) {
        return false;
    }
    if (!gmuReadable()) {
        IOLog("OPD2515-GPU: GMU clocks not all running after powerUp\n");
        return false;
    }

    const uint64_t t0 = mach_absolute_time();
    const uint32_t c0 = rdG(GMU_ALWAYS_ON_COUNTER_L);
    IOSleep(10);
    const uint32_t c1 = rdG(GMU_ALWAYS_ON_COUNTER_L);
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    const uint32_t aoHz = ns ? static_cast<uint32_t>(static_cast<uint64_t>(c1 - c0) * 1000000000ULL / ns) : 0;
    IOLog("OPD2515-GPU: power UP! GMU AON=%u Hz (expect ~19.2MHz) sysreset=0x%x fwver=0x%x rscc0=0x%x\n",
          aoHz, rdG(GMU_CM3_SYSRESET), rdG(GMU_CORE_FW_VERSION), rdRscc(GPU_RSCC_RSC_STATUS0_DRV0));
    return true;
}

void powerBack() {
    branchBack(kCbcrSmmuVote, "CBCR_SMMU_VOTE", gTook.smmuVote);
    branchBack(kCbcrHubCxInt, "CBCR_HUB_CX_INT", gTook.hubCxInt);
    if (gTook.gemnoc) {
        W_GCC(kGccGpuGemnocGfxCbcr, "GCC_GPU_GEMNOC_GFX", rd32(gGcc + kGccGpuGemnocGfxCbcr) & ~kCbcrEnable);
        gTook.gemnoc = false;
    }
    branchBack(kCbcrCxo, "CBCR_CXO", gTook.cxo);
    branchBack(kCbcrCxGmu, "CBCR_CX_GMU", gTook.cxGmu);
    branchBack(kCbcrAhb, "CBCR_AHB", gTook.ahb);
    if (gTook.hubRcg) {
        if ((rdCc(kHubRcgr + 4) & kRcgCfgMask) != (gTook.hubCfg & kRcgCfgMask)) {
            (void)rcgSet(kHubRcgr, gTook.hubCfg & kRcgCfgMask, "HUB_RCGR");
        }
        gTook.hubRcg = false;
    }
    if (gTook.gmuRcg) {
        if ((rdCc(kGmuRcgr + 4) & kRcgCfgMask) != (gTook.gmuCfg & kRcgCfgMask)) {
            (void)rcgSet(kGmuRcgr, gTook.gmuCfg & kRcgCfgMask, "GMU_RCGR");
        }
        gTook.gmuRcg = false;
    }
    pll0Back();
    if (gTook.gpll0Div) {
        W_GCC(kGccGpll0Vote, "GCC_GPLL0_VOTE", rd32(gGcc + kGccGpll0Vote) & ~kGccVoteGpll0Div);
        gTook.gpll0Div = false;
    }
    if (gTook.cx) {
        W_CC(kCxGdscr, "CX_GDSCR", rdCc(kCxGdscr) | kGdscSwCollapse);
        gTook.cx = false;
        IOSleep(1);
        IOLog("OPD2515-GPU: CX collapse requested: hw_ctrl=0x%08x (%s)\n",
              rdCc(kCxGdsHwCtrl), cxOn() ? "still on" : "off");
    }
    if (gTook.gdscWaits || (rdCc(kCxGdscr) & kGdscRetainFf) != (gTook.gdscr & kGdscRetainFf)) {
        const uint32_t mask = kGdscWaitMask | kGdscRetainFf;
        W_CC(kCxGdscr, "CX_GDSCR_RESTORE", (rdCc(kCxGdscr) & ~mask) | (gTook.gdscr & mask));
        gTook.gdscWaits = false;
    }
}

// ---- HFI & GMU lifecycle ----
struct HfiQueueHeader {
    uint32_t status, iova, type, size, msg_size, dropped, rx_watermark, tx_watermark,
             rx_request, tx_request, read_index, write_index;
};

struct HfiTableHeader {
    uint32_t version, size, qhdr0_offset, qhdr_size, num_queues, active_queues;
};

constexpr unsigned kHfiQueues     = 3;
constexpr unsigned kHfiQueueWords = 1024;

volatile uint8_t *gHfi = nullptr;
bool gGmuStarted = false, gOobSet = false;
uint32_t gHfiSeq = 0;
uint32_t gChipId = 0;

volatile HfiQueueHeader *hfiQ(unsigned n) {
    return reinterpret_cast<volatile HfiQueueHeader *>(gHfi + sizeof(HfiTableHeader)) + n;
}

volatile uint32_t *hfiData(unsigned n) {
    return reinterpret_cast<volatile uint32_t *>(gHfi + 4096u * (n + 1u));
}

bool hfiInit() {
    gHfi = reinterpret_cast<volatile uint8_t *>(ml_io_map_unmappable(gHfiMem.pa0, kHfiSize, VM_WIMG_WCOMB));
    if (!gHfi) {
        IOLog("OPD2515-GPU: ml_io_map_unmappable(HFI) failed\n");
        return false;
    }
    toMemory(gHfiMem.va, kHfiSize);
    volatile HfiTableHeader *t = reinterpret_cast<volatile HfiTableHeader *>(gHfi);
    t->version = 0;
    t->size = sizeof(HfiTableHeader) + kHfiQueues * sizeof(HfiQueueHeader);
    t->qhdr0_offset = sizeof(HfiTableHeader) / 4;
    t->qhdr_size = sizeof(HfiQueueHeader) / 4;
    t->num_queues = kHfiQueues;
    t->active_queues = kHfiQueues;
    for (unsigned i = 0; i < kHfiQueues; ++i) {
        volatile HfiQueueHeader *h = hfiQ(i);
        h->iova = kHfiIova + 4096u * (i + 1u);
        h->type = (10u << 8) | i;
        h->status = 1;
        h->size = kHfiQueueWords;
        h->msg_size = 0;
        h->dropped = 0;
        h->rx_watermark = 1;
        h->tx_watermark = 1;
        h->rx_request = 1;
        h->tx_request = 0;
        h->read_index = 0;
        h->write_index = 0;
    }
    settle();
    return true;
}

void hfiStop() {
    for (unsigned i = 0; gHfi && i < kHfiQueues; ++i) {
        if (hfiQ(i)->read_index != hfiQ(i)->write_index) {
            IOLog("OPD2515-GPU: HFI q%u non-empty on stop\n", i);
        }
        hfiQ(i)->read_index = 0;
        hfiQ(i)->write_index = 0;
    }
}

void gmuLogTail() {
    const volatile uint32_t *log = reinterpret_cast<const volatile uint32_t *>(gGmuLog.va);
    const uint32_t next = rdG(GMU_GENERAL_9) & 0xffffu;
    toMemory(gGmuLog.va, kLogSize);
    IOLog("OPD2515-GPU: GMU diag: init=0x%x hfi=0x%x g2h=0x%x ao=0x%x pwr=0x%x rpmh=0x%x busy=0x%x rscc=0x%x log_at=%u\n",
          rdG(GMU_CM3_FW_INIT_RESULT), rdG(GMU_HFI_CTRL_STATUS), rdG(GMU_GMU2HOST_INTR_INFO),
          rdG(GMU_AO_HOST_INTERRUPT_STATUS), rdG(GMU_PWR_CLK_STATUS), rdG(GPU_GMU_CX_GMU_RPMH_POWER_STATE),
          rdG(GPU_GMU_AO_GPU_CX_BUSY_STATUS), rdRscc(GPU_RSCC_RSC_STATUS0_DRV0), next);
    for (uint32_t i = next > 12 ? next - 12 : 0; i < next && i + 2 <= kLogSize / 16u; i += 2) {
        IOLog("OPD2515-GPU:   gmulog %x %x %x %x | %x %x %x %x\n",
              log[4 * i], log[4 * i + 1], log[4 * i + 2], log[4 * i + 3],
              log[4 * i + 4], log[4 * i + 5], log[4 * i + 6], log[4 * i + 7]);
    }
    (void)smmuFaulted("GMU diag");
}

bool hfiReceive(unsigned q, uint32_t seq, uint32_t *error, uint32_t *outM2 = nullptr, uint32_t *outM3 = nullptr) {
    volatile HfiQueueHeader *h = hfiQ(q);
    volatile uint32_t *data = hfiData(q);
    bool answered = false;
    while (h->read_index != h->write_index) {
        uint32_t m[8] = {};
        uint32_t at = h->read_index % kHfiQueueWords;
        const uint32_t words = (data[at] >> 8) & 0xffu;
        for (uint32_t i = 0; i < words; ++i) {
            if (i < 8) m[i] = data[at];
            at = (at + 1u) % kHfiQueueWords;
        }
        h->read_index = ((at + 3u) / 4u * 4u) % kHfiQueueWords;
        if (((m[0] >> 16) & 0xfu) == 1u && (m[0] & 0xffu) != 100u && ((m[1] >> 20) & 0xfffu) == seq) {
            *error = opd2515_power::hfiAckErrorCode(words, m[2], m[3]);
            if (outM2) *outM2 = m[2];
            if (outM3) *outM3 = m[3];
            answered = true;
        } else if ((m[0] & 0xffu) == 100u) {
            IOLog("OPD2515-GPU: HFI GMU ERROR: 0x%x 0x%x 0x%x 0x%x\n", m[1], m[2], m[3], m[4]);
        } else {
            IOLog("OPD2515-GPU: HFI q%u msg(%u w): 0x%x 0x%x 0x%x 0x%x\n", q, words, m[0], m[1], m[2], m[3]);
        }
        if (words == 0) break;
    }
    return answered;
}

bool hfiSend(const char *what, uint32_t id, uint32_t *msg, uint32_t words, uint32_t *outM2 = nullptr, uint32_t *outM3 = nullptr) {
    volatile HfiQueueHeader *h = hfiQ(0);
    volatile uint32_t *data = hfiData(0);
    uint32_t at = h->write_index % kHfiQueueWords;
    const uint32_t seq = (++gHfiSeq) % 0xfffu;
    uint32_t error = 0;
    bool answered = false;

    msg[0] = (seq << 20) | (words << 8) | id;
    if (!gHfiQuiet) {
        IOLog("OPD2515-GPU: HFI > %s (id=%u words=%u seq=%u)\n", what, id, words, seq);
    }
    const uint32_t padded = (words + 3u) / 4u * 4u;
    for (uint32_t i = 0; i < padded; ++i) {
        data[at] = (i < words) ? msg[i] : 0xfafafafau;
        at = (at + 1u) % kHfiQueueWords;
    }
    settle();
    h->write_index = at;
    settle();
    const bool prevQuiet = gWlogQuiet;
    if (gHfiQuiet) gWlogQuiet = true;
    W_G(GMU_HOST2GMU_INTR_SET, 1);

    for (int i = 0; i < 1050 && !answered; ++i) {
        if (i < 50 && gHfiQuiet) IODelay(20);
        else IOSleep(1);
        const bool irq = (rdG(GMU_GMU2HOST_INTR_INFO) & 1u) != 0u;
        if (irq) W_G(GMU_GMU2HOST_INTR_CLR, 1);
        if (irq || hfiQ(1)->read_index != hfiQ(1)->write_index) {
            answered = hfiReceive(1, seq, &error, outM2, outM3);
            if (answered) break;
        }
    }
    if (gHfiQuiet) gWlogQuiet = prevQuiet;
    (void)hfiReceive(2, ~0u, &error);
    if (!answered || error != 0) {
        IOLog("OPD2515-GPU: HFI < %s: %s (err=0x%x)\n", what, answered ? "REFUSED" : "TIMEOUT 1s", error);
        sm8845_usbcon_printf("\r\n[gpu] HFI FAIL %s: %s err=0x%x\r\n", what, answered ? "REFUSED" : "TIMEOUT", error);
        gmuLogTail();
        return false;
    }
    if (!gHfiQuiet) {
        IOLog("OPD2515-GPU: HFI < %s: OK\n", what);
    }
    return true;
}

// Stage 7D.2 GMU IFPC & MINBW runtime state (strictly DEFAULT OFF at boot!)
bool              gIfpcArmed       = false;
volatile uint32_t gGpuMinbwWant    = 0u;
volatile uint32_t gGpuMinbwActive  = 0u;
volatile uint32_t gGpuIfpcWant     = 0u;
volatile uint32_t gGpuIfpcOn       = 0u;
volatile uint32_t gGpuIfpcFast     = 1u; // 1=stock-KGSL per-frame autonomous IFPC (OOB_GPU_CLEAR always released), 0=legacy 120ms hold
volatile uint32_t gIfpcCollapses   = 0u;
volatile uint32_t gIfpcWakeups     = 0u;
volatile uint32_t gIfpcFastWakeups = 0u;
volatile uint32_t gIfpcFenceRetries = 0u;
volatile uint32_t gIfpcFenceFallback = 0u;
volatile uint64_t gIfpcSamples     = 0ULL;
volatile uint64_t gIfpcOffSamples  = 0ULL;
volatile uint32_t gIfpcPct         = 0u; // ~1s sliding-window (64 x 16ms) instantaneous IFPC%
volatile uint32_t gIfpcCumPct      = 0u; // cumulative IFPC% since enable
uint64_t          gIfpcWinBits     = 0ULL;
uint32_t          gIfpcWinCount    = 0u;
uint32_t          gIfpcWinIdx      = 0u;
volatile uint32_t gIfpcSavedOpp    = 1u;
uint64_t          gIfpcIdleSinceNs = 0ULL;
uint32_t          gIfpcLastFence   = 0u;

static volatile uint32_t gGpuIdleUtilPct = 85u; // non-touch GPU DCVS target utilization (50..90%, E3 ABBA default 85 avoids ACV perfmode trap)
static volatile uint32_t gGpuDcvsWakeLow = 0u;  // 0=normal 16ms DCVS tick (no sub-OPP-5 submit wakeup storm), 1=legacy wakeup
static volatile uint32_t gGpuAbqOn       = 0u;  // T-4.1c: GMU Quantized AB (`gpu abq on|off|status`), default OFF for E3 A/B
static volatile uint32_t gGpuAcdReq      = 0u;  // T-4.1a: gpuprobe bit 0x10 requested
static volatile uint32_t gGpuAcdQmpOk    = 0u;  // AOP QMP "{class: gpu, res: acd, val: 1}" succeeded before CX GDSC
static volatile uint32_t gGpuAcdArmed    = 0u;  // HFI FEATURE_CTRL(0x0c) + HFI_H2F_MSG_ACD(7) succeeded
static volatile uint32_t gGpuAcdSetValOk = 0u;  // HFI_H2F_MSG_SET_VALUE(13, 0x70, 0x2c, 0) succeeded
static volatile uint32_t gGpuAcdAck2     = 0u;
static volatile uint32_t gGpuAcdAck3     = 0u;
static uint32_t          gAcdMsg[opd2515_power::kHfiMsgAcdWords] = {};

__attribute__((noinline))
static bool sendAopAcdQmp(bool enable) {
    const char *msg = enable ? "{class: gpu, res: acd, val: 1}" : "{class: gpu, res: acd, val: 0}";
    int rc = -1;
    for (unsigned attempt = 0; attempt < 3u; ++attempt) {
        rc = opd2515_qmp_send(msg);
        if (rc == 0) break;
        IOSleep(500);
    }
    IOLog("OPD2515-GPU: AOP QMP %s -> rc=%d\n", msg, rc);
    return rc == 0;
}

__attribute__((noinline))
static bool sendHfiAcdInit() {
    uint32_t acdLvls[17] = {};
    constexpr unsigned kCount = sizeof(kAlorGpuOpps) / sizeof(kAlorGpuOpps[0]);
    for (unsigned i = 0; i < kCount && i < 17u; ++i) acdLvls[i] = kAlorGpuOpps[i].acd;
    const uint32_t n = opd2515_power::buildAdrenoAcdTableMsg(gAcdMsg, acdLvls, kCount);
    if (n == 0u) return false;

    // Strict Gen8 order (msm_kgsl.ko gen8_hfi_send_acd_feature_ctrl 0x5bfa4, reversed vs A6xx):
    //   1) HFI_H2F_MSG_FEATURE_CTRL (id=11, feature=0x0c, enable=1, data=0)
    //   2) HFI_H2F_MSG_ACD (id=7, 69 dwords = 276 B)
    //   3) HFI_H2F_MSG_SET_VALUE (id=13, type=0x70, subtype=0x2c, data=0; non-fatal)
    uint32_t fctrl[4] = { 0u, opd2515_power::kHfiFeatureAcd, 1u, 0u };
    uint32_t m2 = 0u, m3 = 0u;
    if (!hfiSend("FEATURE_CTRL(ACD)", opd2515_power::kHfiMsgIdFeatureCtrl, fctrl, 4u, &m2, &m3)) {
        IOLog("OPD2515-GPU: HFI FEATURE_CTRL(ACD) FAILED (m2=0x%x m3=0x%x)\n", m2, m3);
        return false;
    }
    if (!hfiSend("ACD_TABLE", opd2515_power::kHfiMsgIdAcd, gAcdMsg, opd2515_power::kHfiMsgAcdWords, &m2, &m3)) {
        IOLog("OPD2515-GPU: HFI ACD_TABLE FAILED (m2=0x%x m3=0x%x)\n", m2, m3);
        return false;
    }
    __atomic_store_n(&gGpuAcdArmed, 1u, __ATOMIC_RELEASE);

    uint32_t setv[4] = { 0u, opd2515_power::kHfiAcdSetValType, opd2515_power::kHfiAcdSetValSubtype, 0u };
    m2 = 0u; m3 = 0u;
    const bool svOk = hfiSend("SET_VALUE(ACD)", opd2515_power::kHfiMsgIdSetValue, setv, 4u, &m2, &m3);
    __atomic_store_n(&gGpuAcdSetValOk, svOk ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gGpuAcdAck2, m2, __ATOMIC_RELEASE);
    __atomic_store_n(&gGpuAcdAck3, m3, __ATOMIC_RELEASE);
    IOLog("OPD2515-GPU: HFI ACD ARMED (levels=%u mask=0x%x set_val=%u m2=0x%x m3=0x%x)\n",
          n, gAcdMsg[2], svOk ? 1u : 0u, m2, m3);
    return true;
}

static bool gpuIsUiActive(uint64_t nowAbs) {
    if (opd2515_buttons_is_screen_off()) return false;
    const uint64_t fastSwapAbs = __atomic_load_n(&opd2515_ui_fast_swap_abs, __ATOMIC_ACQUIRE);
    const uint64_t touchAbs    = __atomic_load_n(&opd2515_ui_touch_abs, __ATOMIC_ACQUIRE);
    const uint64_t hidAbs      = __atomic_load_n(&opd2515_ui_hid_abs, __ATOMIC_ACQUIRE);
    uint64_t uiNs = 0ULL;
    if (fastSwapAbs != 0ULL && nowAbs > fastSwapAbs) {
        absolutetime_to_nanoseconds(nowAbs - fastSwapAbs, &uiNs);
        if (uiNs < 50ULL * NSEC_PER_MSEC &&
            __atomic_load_n(&opd2515_ui_swap_boost, __ATOMIC_ACQUIRE) != 0u) return true;
    }
    if (touchAbs != 0ULL && nowAbs > touchAbs) {
        absolutetime_to_nanoseconds(nowAbs - touchAbs, &uiNs);
        if (uiNs < 200ULL * NSEC_PER_MSEC) return true;
    }
    if (hidAbs != 0ULL && nowAbs > hidAbs) {
        absolutetime_to_nanoseconds(nowAbs - hidAbs, &uiNs);
        if (uiNs < 200ULL * NSEC_PER_MSEC) return true;
    }
    return false;
}

static uint32_t gpuDefaultBwIdxForOpp(uint32_t opp) {
    uint32_t bwIdx = 0u;
    if (opp < gNumGpu) {
        for (unsigned i = 1u; i < gNumBw; ++i) {
            if (gBwKbps[i] == gGpuKbps[opp]) { bwIdx = i; break; }
            if (gBwKbps[i] > gGpuKbps[opp]) { bwIdx = i; break; }
        }
    }
    return bwIdx;
}

__attribute__((noinline))
bool gpuVoteOppBw(uint32_t opp, uint32_t bwIdx, uint32_t measuredAbMbps, bool quiet, bool minBw = false) {
    if (!__atomic_load_n(&gApiUp, __ATOMIC_ACQUIRE) || !gHfi || opp < 1u || opp >= gNumGpu) return false;
    if (gHfiLock) IOLockLock(gHfiLock);
    const uint32_t effBwIdx = minBw ? 0u : ((bwIdx < gNumBw) ? bwIdx : (gNumBw > 0u ? gNumBw - 1u : 0u));
    const bool abq = (__atomic_load_n(&gGpuAbqOn, __ATOMIC_ACQUIRE) != 0u);
    const uint32_t maxIb = (gNumBw > 1u) ? gBwKbps[gNumBw - 1u] : opd2515_power::kAdrenoGen8MaxDdrIbKbps;
    const uint32_t bwWord = opd2515_power::adrenoGmuBwVoteWord(
        effBwIdx, gBwKbps[effBwIdx], minBw, abq, maxIb, minBw ? 0u : measuredAbMbps);
    uint32_t vote[4] = { 0u, 1u, opp, bwWord };
    gHfiQuiet = quiet;
    const bool ok = hfiSend("GX_BW_PERF_VOTE", 30, vote, 4);
    gHfiQuiet = false;
    if (ok) {
        __atomic_store_n(&gCurGpuOpp, opp, __ATOMIC_RELEASE);
        __atomic_store_n(&gCurGpuMhz, gGpuMhz[opp], __ATOMIC_RELEASE);
        __atomic_store_n(&gCurGpuBwIdx, effBwIdx, __ATOMIC_RELEASE);
        __atomic_store_n(&gCurGpuBwKbps, gBwKbps[effBwIdx], __ATOMIC_RELEASE);
        __atomic_store_n(&gLastGpuVotedAb, minBw ? 0u : measuredAbMbps, __ATOMIC_RELEASE);
        __atomic_store_n(&gGpuMinbwActive, minBw ? 1u : 0u, __ATOMIC_RELEASE);
    }
    if (gHfiLock) IOLockUnlock(gHfiLock);
    return ok;
}

__attribute__((noinline))
bool gpuVoteOpp(uint32_t opp, bool quiet, bool minBw = false) {
    return gpuVoteOppBw(opp, minBw ? 0u : gpuDefaultBwIdxForOpp(opp), 0u, quiet, minBw);
}

static void gpuGbifReadCounters(uint32_t out[6]) {
    out[0] = rdG(GBIF_PERF_CNT_L0);
    out[1] = rdG(GBIF_PERF_CNT_L1);
    out[2] = rdG(GBIF_PERF_CNT_L2);
    out[3] = rdG(GBIF_PERF_CNT_L3);
    out[4] = rdG(GBIF_PWR_CNT_L0);
    out[5] = rdG(GBIF_PWR_CNT_L1);
}

static uint64_t gpuReadBusyTicks() {
    uint32_t hi = rdG(GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H);
    uint32_t lo = rdG(GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L);
    uint32_t hi2 = rdG(GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H);
    if (hi2 != hi) lo = rdG(GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L);
    return (static_cast<uint64_t>(hi2) << 32) | lo;
}

__attribute__((noinline))
void gpuDcvsEnable() {
    if (__atomic_load_n(&gGpuDcvsOn, __ATOMIC_ACQUIRE) != 0u) return;
    if (!gGpu || !gmuReadable() || gNumGpu <= 1u) return;
    gDcvsSaved[0] = rdG(GPU_GMU_AO_GPU_CX_BUSY_MASK);
    gDcvsSaved[1] = rdG(GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_0);
    gDcvsSaved[2] = rdG(GMU_CX_GMU_POWER_COUNTER_ENABLE);
    // Wave 3B T1.3: CX-domain GBIF & GBIF_PWR bus counters (IFPC-safe, verified in msm_kgsl.ko)
    gGbifSaved[0] = rdG(GBIF_PERF_PWR_CNT_EN);
    gGbifSaved[1] = rdG(GBIF_PERF_CNT_SEL);
    gGbifSaved[2] = rdG(GBIF_PWR_CNT_SEL);
    const bool prevQ = gWlogQuiet;
    gWlogQuiet = true;
    W_G(GPU_GMU_AO_GPU_CX_BUSY_MASK, 0xff000000u);
    W_G(GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_0, (gDcvsSaved[1] & ~0xffu) | 0x20u);
    W_G(GMU_CX_GMU_POWER_COUNTER_ENABLE, 1u);
    const uint32_t gbifClr = rdG(GBIF_PERF_PWR_CNT_CLR);
    W_G(GBIF_PERF_PWR_CNT_CLR, gbifClr | 0x0003000fu);
    W_G(GBIF_PERF_PWR_CNT_CLR, gbifClr & ~0x0003000fu);
    W_G(GBIF_PERF_CNT_SEL, 0x2f2e2322u); // AXI0/1 RD+WR data beats
    W_G(GBIF_PWR_CNT_SEL, (gGbifSaved[2] & ~0x0000ffffu) | 0x00000100u); // AXI0/1 RD stall/wait
    W_G(GBIF_PERF_PWR_CNT_EN, gGbifSaved[0] | 0x0003000fu);
    gWlogQuiet = prevQ;
    uint32_t cur = __atomic_load_n(&gCurGpuOpp, __ATOMIC_ACQUIRE);
    if (cur < 1u || cur >= gNumGpu) cur = gFixedGpuOpp;
    gDcvs.init(cur, gNumGpu - 1u, gFixedGpuOpp);
    gBwDcvs.init();
    gpuGbifReadCounters(gGbifLast);
    gDcvsLastBusyTicks = gpuReadBusyTicks();
    gDcvsLastAbs       = mach_absolute_time();
    gDcvsLastFence     = __atomic_load_n(&gLastFence, __ATOMIC_ACQUIRE);
    gDcvsThermCnt      = 0u;
    gDcvsProfileGen    = opd2515_thermal_get_profile_gen();
    __atomic_store_n(&gGpuDcvsOn, 1u, __ATOMIC_RELEASE);
    sm8845_usbcon_printf("\r\n[gpu] dcvs ON: opps=1..%u (%u..%u MHz) cur=%u(%uMHz) saved=0x%x/0x%x/0x%x\r\n",
                         gNumGpu - 1u, gGpuMhz[1], gGpuMhz[gNumGpu - 1u], cur, gGpuMhz[cur],
                         gDcvsSaved[0], gDcvsSaved[1], gDcvsSaved[2]);
}

__attribute__((noinline))
void gpuDcvsDisable(const char *why) {
    if (__atomic_load_n(&gGpuDcvsOn, __ATOMIC_ACQUIRE) == 0u) return;
    __atomic_store_n(&gGpuDcvsOn, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gGpuBusyPct, 0u, __ATOMIC_RELEASE);
    if (gGpu && gmuReadable()) {
        const bool prevQ = gWlogQuiet;
        gWlogQuiet = true;
        W_G(GBIF_PERF_PWR_CNT_EN, gGbifSaved[0]);
        W_G(GBIF_PERF_CNT_SEL, gGbifSaved[1]);
        W_G(GBIF_PWR_CNT_SEL, gGbifSaved[2]);
        W_G(GMU_CX_GMU_POWER_COUNTER_ENABLE, gDcvsSaved[2]);
        W_G(GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_0, gDcvsSaved[1]);
        W_G(GPU_GMU_AO_GPU_CX_BUSY_MASK, gDcvsSaved[0]);
        gWlogQuiet = prevQ;
    }
    const bool ok = gpuVoteOpp(gFixedGpuOpp, true);
    sm8845_usbcon_printf("\r\n[gpu] dcvs OFF (%s): restored opp=%u(%uMHz) ok=%u changes=%u\r\n",
                         why ? why : "cmd", gFixedGpuOpp, gGpuMhz[gFixedGpuOpp], ok ? 1u : 0u, gDcvs.changes);
}

__attribute__((noinline))
void gpuDcvsTick() {
    if (!gGpu || !gmuReadable()) return;
    const uint64_t nowAbs  = mach_absolute_time();
    const uint64_t busyNow = gpuReadBusyTicks();
    uint64_t spanNs = 0ULL;
    if (nowAbs > gDcvsLastAbs) absolutetime_to_nanoseconds(nowAbs - gDcvsLastAbs, &spanNs);
    const uint64_t deltaTicks = (busyNow >= gDcvsLastBusyTicks) ? (busyNow - gDcvsLastBusyTicks) : 0ULL;
    const uint64_t busyNs = (deltaTicks * 625ULL) / 12ULL; // 19.2 MHz XO clock = 52.083 ns/tick
    gDcvsLastBusyTicks = busyNow;
    gDcvsLastAbs       = nowAbs;
    if (spanNs == 0ULL) return;

    const uint32_t curFence = __atomic_load_n(&gLastFence, __ATOMIC_ACQUIRE);
    const bool fenceMoved = (curFence != gDcvsLastFence);
    gDcvsLastFence = curFence;

    uint64_t nowNs = 0ULL;
    absolutetime_to_nanoseconds(nowAbs, &nowNs);
    const bool uiActive = gpuIsUiActive(nowAbs);

    const uint32_t profGen = opd2515_thermal_get_profile_gen();
    uint8_t press = 0u;
    int32_t passiveDeci = 1050, coolDeci = 1000;
    const uint32_t *capTable = nullptr;
    opd2515_thermal_get_gpu_policy(&press, &passiveDeci, &coolDeci, &capTable);
    const bool profSwitched = opd2515_power::gpuDcvsSyncProfileGen(gDcvs, gDcvsProfileGen, profGen);

    const bool checkTherm = profSwitched || (++gDcvsThermCnt >= 6u);
    if (checkTherm) gDcvsThermCnt = 0u;
    const int32_t gpuDeci = checkTherm ? opd2515_thermal_get_gpu_deci() : opd2515_power::kTsensInvalidDeciC;

    const uint32_t prevOpp = gDcvs.curOpp;
    const uint32_t prevBwIdx = __atomic_load_n(&gCurGpuBwIdx, __ATOMIC_ACQUIRE);
    const bool prevMinBw = (__atomic_load_n(&gGpuMinbwActive, __ATOMIC_ACQUIRE) != 0u);

    // Wave 3B T1.3: CX-domain GBIF beat/stall sampling (always collected RO; voting gated by gGpuBwDcvsOn)
    uint32_t gbifNow[6] = {};
    gpuGbifReadCounters(gbifNow);
    const uint64_t ramBeats =
        static_cast<uint64_t>(gbifNow[0] - gGbifLast[0]) +
        static_cast<uint64_t>(gbifNow[1] - gGbifLast[1]) +
        static_cast<uint64_t>(gbifNow[2] - gGbifLast[2]) +
        static_cast<uint64_t>(gbifNow[3] - gGbifLast[3]);
    const uint64_t ramWait =
        static_cast<uint64_t>(gbifNow[4] - gGbifLast[4]) +
        static_cast<uint64_t>(gbifNow[5] - gGbifLast[5]);
    for (unsigned i = 0u; i < 6u; ++i) gGbifLast[i] = gbifNow[i];

    const uint32_t bwMbps  = opd2515_power::adrenoGbifBwMbps(ramBeats, spanNs);
    const uint32_t curAb   = opd2515_power::adrenoGbifCurAbMbps(ramBeats, spanNs);
    const uint32_t waitPct = (ramBeats > 0ULL)
        ? static_cast<uint32_t>((ramWait * 100ULL) / ramBeats)
        : 0u;
    const uint32_t preBusyPct = static_cast<uint32_t>(
        ((busyNs > spanNs ? spanNs : busyNs) * 100ULL) / spanNs);
    const bool bwDcvsOn = (__atomic_load_n(&gGpuBwDcvsOn, __ATOMIC_ACQUIRE) != 0u);
    const uint32_t bwFloor = __atomic_load_n(&gGpuBwGxFloorOpp, __ATOMIC_ACQUIRE);
    const uint32_t maxBwIdx = (gNumBw > 0u) ? (gNumBw - 1u) : 0u;

    uint32_t bwGxCapOpp = gDcvs.maxOpp, bwIdx = gpuDefaultBwIdxForOpp(prevOpp), bwAbMbps = 0u;
    opd2515_power::gpuBwDcvsStep(
        gBwDcvs, gpuDefaultBwIdxForOpp(prevOpp), maxBwIdx, gDcvs.maxOpp,
        preBusyPct, bwMbps, waitPct, curAb, uiActive, false, bwDcvsOn, bwFloor,
        bwGxCapOpp, bwIdx, bwAbMbps);

    const uint32_t utilPct = uiActive ? 50u : __atomic_load_n(&gGpuIdleUtilPct, __ATOMIC_ACQUIRE);
    const uint32_t nextOpp = opd2515_power::gpuDcvsStep(
        gGpuMhz, gDcvs, busyNs, spanNs, fenceMoved, uiActive, gpuDeci, checkTherm, press,
        nowNs / 1000000ULL, utilPct, passiveDeci, coolDeci, capTable, bwGxCapOpp);
    __atomic_store_n(&gGpuBusyPct, gDcvs.lastBusyPct, __ATOMIC_RELEASE);

    const bool wantMinBw = (nextOpp == prevOpp) &&
        (__atomic_load_n(&gGpuMinbwWant, __ATOMIC_ACQUIRE) != 0u) &&
        gDcvs.idleMs >= 80ULL && !fenceMoved && !uiActive;
    const bool leaveMinBw = prevMinBw && (nextOpp != prevOpp || fenceMoved || uiActive || !wantMinBw);
    const bool effMinBw = wantMinBw ? true : (prevMinBw && !leaveMinBw);

    const uint32_t nextBaseBw = gpuDefaultBwIdxForOpp(nextOpp);
    const bool abqOn = (__atomic_load_n(&gGpuAbqOn, __ATOMIC_ACQUIRE) != 0u);
    uint32_t effBwIdx = bwDcvsOn ? ((bwIdx >= nextBaseBw) ? bwIdx : nextBaseBw) : nextBaseBw;
    uint32_t effAb    = (bwDcvsOn && abqOn) ? bwAbMbps : 0u;
    if (effMinBw) {
        effBwIdx = 0u;
        effAb    = 0u;
    }

    const uint32_t lastAb = __atomic_load_n(&gLastGpuVotedAb, __ATOMIC_ACQUIRE);
    const uint32_t abDiff = (effAb >= lastAb) ? (effAb - lastAb) : (lastAb - effAb);
    const bool bwChanged = bwDcvsOn && !effMinBw && ((effBwIdx != prevBwIdx) || (abqOn && abDiff >= 2000u));

    if (nextOpp != prevOpp || (effMinBw != prevMinBw) || bwChanged) {
        if (!gpuVoteOppBw(nextOpp, effBwIdx, effAb, true, effMinBw) && nextOpp != prevOpp) {
            __atomic_store_n(&gGpuDcvsWant, 0u, __ATOMIC_RELEASE);
            gpuDcvsDisable("HFI vote failed");
        }
    }
}

__attribute__((noinline))
bool gmuUp(uint32_t speed) {
    if (!hfiInit()) return false;

    // 1. TrustZone gpu_init_regs (ALWAYS_EN | TSENSE_EN)
    uint64_t answer = ~0ULL;
    const int32_t r = scmCall((1ULL << 30) | (2ULL << 24) | (0x28ULL << 8) | 1ULL,
                              1ULL, (1ULL << 0) | (1ULL << 3), 0, 0, 0, &answer);
    IOLog("OPD2515-GPU: TZ gpu_init_regs ret=%d ans=0x%llx sw_fuse=0x%x\n",
          r, (unsigned long long)answer, rdCxm(CX_MISC_SW_FUSE_VALUE));
    if (r != 0) return false;

    // 2. Read real slice mask & construct Adreno 829 chip_id
    const uint32_t slices = rdCxm(CX_MISC_SLICE_ENABLE_FINAL) & 7u;
    const uint32_t nSlices = static_cast<uint32_t>(__builtin_popcount(slices));
    gChipId = kDtChipId | (nSlices << 4);
    IOLog("OPD2515-GPU: CHIP ID 0x%08x (DT=0x%08x slice_mask=0x%x -> %u slices, expect 0x44030a20/2)\n",
          gChipId, kDtChipId, slices, nSlices);

    W_G(GMU_AO_HOST_INTERRUPT_CLR, 0xffffffffu);
    W_G(GMU_AO_HOST_INTERRUPT_MASK, 0xffffffffu);
    IOLog("OPD2515-GPU: GMU boot mode: TCM_RET_CNTL=0x%x\n", rdCxm(CX_MISC_TCM_RET_CNTL));

    // 3. Wake RSCC if asleep
    W_G(GPU_GMU_CX_GMU_CX_FALNEXT_INTF, 1);
    W_G(GPU_GMU_CX_GMU_CX_FAL_INTF, 1);
    if (rdRscc(GPU_RSCC_RSC_STATUS0_DRV0) & kRsccAsleepA8xx) {
        IOLog("OPD2515-GPU: RSCC asleep (0x%x); waking\n", rdRscc(GPU_RSCC_RSC_STATUS0_DRV0));
        W_G(GMU_RSCC_CONTROL_REQ, 1u << 1);
        if (!waitBits(gGpu + 4UL * GMU_RSCC_CONTROL_ACK, 1u << 1, 1u << 1, 10000) ||
            !waitBits(gGpu + kRsccOff + 4UL * RSCC_SEQ_BUSY_DRV0, ~0u, 0u, 10000)) {
            IOLog("OPD2515-GPU: RSCC wake timeout (ack=0x%x busy=0x%x)\n",
                  rdG(GMU_RSCC_CONTROL_ACK), rdRscc(RSCC_SEQ_BUSY_DRV0));
            W_G(GMU_RSCC_CONTROL_REQ, 0);
            return false;
        }
        W_G(GMU_RSCC_CONTROL_REQ, 0);
    }

    // 4. Load gen80900_gmu.bin into ITCM/DTCM (with readback verify) + ICACHE/DUMMY RAM
    W_G(GMU_CM3_SYSRESET, 1);
    uint32_t tcmWords = 0, wrong = 0, inMem = 0, unmatched = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint64_t at = 0; at + sizeof(FwBlock) <= kGmuFwSize;) {
            FwBlock b = {};
            memcpy(&b, opd2515_gmu_fw_image + at, sizeof(b));
            const uint8_t *d = opd2515_gmu_fw_image + at + sizeof(b);
            at += sizeof(b) + b.size;
            if (b.size < 4 || b.type != kFwBlockTypeData) continue;

            if (b.addr - kItcmBase < kTcmSize || b.addr - kDtcmBase < kTcmSize) {
                const uint32_t reg = (b.addr < kDtcmBase)
                    ? (GMU_CM3_ITCM_START + (b.addr - kItcmBase) / 4u)
                    : (GMU_CM3_DTCM_START + (b.addr - kDtcmBase) / 4u);
                for (uint32_t o = 0; o + 4 <= b.size; o += 4) {
                    uint32_t w = 0;
                    memcpy(&w, d + o, 4);
                    if (pass == 0) {
                        wr32(gGpu + 4UL * (reg + o / 4u), w);
                        ++tcmWords;
                    } else if (rdG(reg + o / 4u) != w) {
                        ++wrong;
                    }
                }
                continue;
            }
            if (pass == 1) continue;
            if (b.addr >= kIcacheIova && b.addr + b.size <= kIcacheIova + kIcacheSize) {
                memcpy(reinterpret_cast<void *>(gIcache.va + (b.addr - kIcacheIova)), d, b.size);
                inMem += b.size;
            } else if (b.addr >= kDummyIova && b.addr + b.size <= kDummyIova + kDummySize) {
                memcpy(reinterpret_cast<void *>(gDummy.va + (b.addr - kDummyIova)), d, b.size);
                inMem += b.size;
            } else {
                ++unmatched;
                IOLog("OPD2515-GPU: unmatched FW block 0x%x (%u B)\n", b.addr, b.size);
            }
        }
    }
    gWriteCount += tcmWords;
    toMemory(gIcache.va, gIcache.size);
    toMemory(gDummy.va, gDummy.size);
    toMemory(gGmuDebug.va, gGmuDebug.size);
    toMemory(gGmuLog.va, gGmuLog.size);
    IOLog("OPD2515-GPU: FW loaded: %u TCM words (%u mismatch), %u B mem, %u unmatched, GMU_CORE_FW_VERSION=0x%08x\n",
          tcmWords, wrong, inMem, unmatched, rdG(GMU_CORE_FW_VERSION));
    if (wrong != 0) return false;

    // 5. Configure GMU & GBIF registers (verified from OPD2515 msm_kgsl.ko gen8_gmu_register_config)
    W_G(GMU_CM3_FW_INIT_RESULT, 0);
    W_G(GMU_CM3_BOOT_CONFIG, 2);
    W_G(GMU_HFI_QTBL_ADDR, kHfiIova);
    W_G(GMU_HFI_QTBL_INFO, 1);
    W_G(GMU_AHB_FENCE_RANGE_0, (1u << 31) | (0x32u << 18) | 0x8c0u);
    W_G(GMU_CM3_CFG, 0x4052u);
    W_G(GMU_GENERAL_10, kGmuChipId);  // 0x08090000 for Adreno 829!
    W_G(GMU_GENERAL_8, (kLogIova & 0xfffff000u) | (kLogSize / 4096u - 1u));
    for (unsigned i = 0; i < 4; ++i) {
        wlog(gGpu + 4UL * (GBIF_QSB_SIDE0 + i), kGpuPhys + 4UL * (GBIF_QSB_SIDE0 + i), "GBIF_QSB_SIDE", 0x00071e20u);
    }
    W_G(GBIF_CX_CONFIG, 0x20023000u);
    W_G(GBIF_CX_CONFIG, 0x20023000u);
    W_G(GMU_MRC_GBIF_QOS_CTRL, 0x33u);
    W_G(GMU_SYS_BUS_CONFIG, 1);
    W_G(GMU_ICACHE_CONFIG, 1);
    W_G(GMU_DCACHE_CONFIG, 1);

    // 6. Release CM3 from reset & wait for firmware init
    const uint32_t initMask = (rdG(GMU_CORE_FW_VERSION) <= 0x20010004u) ? 0xffffffffu : 0x1ffu;
    const uint32_t initWant = (rdG(GMU_CORE_FW_VERSION) <= 0x20010004u) ? 0xbabefaceu : 0x100u;
    W_G(GMU_GMU2HOST_INTR_MASK, 0xffffffffu);
    W_G(GMU_CM3_SYSRESET, 1);
    W_G(GMU_GENERAL_9, 0);
    gGmuStarted = true;
    W_G(GMU_CM3_SYSRESET, 0);

    uint32_t result = 0;
    for (int i = 0; i < 1000 && (result & initMask) != initWant; ++i) {
        if (i < 20) IODelay(100);
        else IOSleep(1);
        result = rdG(GMU_CM3_FW_INIT_RESULT);
    }
    if ((result & initMask) != initWant) {
        IOLog("OPD2515-GPU: CM3 FW init FAILED (result=0x%x expect mask=0x%x val=0x%x)\n", result, initMask, initWant);
        sm8845_usbcon_printf("\r\n[gpu] CM3 FW init FAILED (res=0x%x)\r\n", result);
        gmuLogTail();
        return false;
    }
    IOLog("OPD2515-GPU: CM3 FIRMWARE RUNNING! (init_result=0x%x)\n", result);
    if (smmuFaulted("GMU start")) return false;

    // 7. Start HFI
    W_G(GMU_HFI_CTRL_INIT, 1);
    if (!waitBits(gGpu + 4UL * GMU_HFI_CTRL_STATUS, 1u, 1u, 100000)) {
        IOLog("OPD2515-GPU: HFI init timeout (status=0x%x)\n", rdG(GMU_HFI_CTRL_STATUS));
        gmuLogTail();
        return false;
    }
    IOLog("OPD2515-GPU: HFI QUEUES UP! (status=0x%x)\n", rdG(GMU_HFI_CTRL_STATUS));
    W_G(GMU_GMU2HOST_INTR_CLR, 0xffffffffu);
    W_G(GMU_GMU2HOST_INTR_MASK, ~(1u << 23));

    // 8. Send perf table, bw table, optional ACD (MUST precede IFPC!), optional IFPC FEATURE_CTRL, core fw start, start
    uint32_t empty[2] = {0, 0};
    if (!hfiSend("perf_table", 15, gPerfMsg, gPerfWords) ||
        !hfiSend("bw_table", 3, gBwMsg, kBwWords)) {
        return false;
    }
    if (__atomic_load_n(&gGpuAcdReq, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&gGpuAcdQmpOk, __ATOMIC_ACQUIRE) != 0u) {
        (void)sendHfiAcdInit();
    }
    {
        uint32_t feature[4] = { 0u, 9u, 1u, 0x1680u }; // HFI_FEATURE_IFPC=9, enable=1, hysteresis=0x1680
        gIfpcArmed = hfiSend("FEATURE_CTRL(IFPC)", 11, feature, 4);
        IOLog("OPD2515-GPU: HFI FEATURE_CTRL(IFPC) %s (runtime default OFF until `gpu ifpc on`)\n",
              gIfpcArmed ? "ARMED" : "REFUSED");
    }
    if (!hfiSend("core_fw_start", 14, empty, 2) ||
        !hfiSend("start", 10, empty, 1)) {
        return false;
    }

    uint32_t bwIdx = 0u;
    for (unsigned i = 1; i < gNumBw; ++i) {
        if (gBwKbps[i] == gGpuKbps[speed]) bwIdx = i;
    }
    const bool abq = (__atomic_load_n(&gGpuAbqOn, __ATOMIC_ACQUIRE) != 0u);
    const uint32_t maxIb = (gNumBw > 1u) ? gBwKbps[gNumBw - 1u] : opd2515_power::kAdrenoGen8MaxDdrIbKbps;
    uint32_t vote[4] = {0, 1, speed, opd2515_power::adrenoGmuBwVoteWord(bwIdx, gBwKbps[bwIdx], false, abq, maxIb)};
    IOLog("OPD2515-GPU: voting perf=%u (%u MHz) bus=%u (%u kB/s) bwWord=0x%08x\n",
          speed, gGpuMhz[speed], bwIdx, gBwKbps[bwIdx], vote[3]);
    if (!hfiSend("GX_BW_PERF_VOTE", 30, vote, 4)) return false;
    __atomic_store_n(&gCurGpuOpp, speed, __ATOMIC_RELEASE);
    __atomic_store_n(&gCurGpuMhz, gGpuMhz[speed], __ATOMIC_RELEASE);
    __atomic_store_n(&gCurGpuBwIdx, bwIdx, __ATOMIC_RELEASE);
    __atomic_store_n(&gCurGpuBwKbps, gBwKbps[bwIdx], __ATOMIC_RELEASE);

    // 9. OOB GPU SET -> power on GX and read real 3D core registers!
    IOLog("OPD2515-GPU: OOB_GPU_SET requesting GX power...\n");
    gOobSet = true;
    W_G(GMU_HOST2GMU_INTR_SET, kOobGpuSet);
    uint32_t granted = 0;
    for (int i = 0; i < 1000 && !(granted & kOobGpuAck); ++i) {
        IOSleep(1);
        granted = rdG(GMU_GMU2HOST_INTR_INFO);
    }
    W_G(GMU_GMU2HOST_INTR_CLR, kOobGpuAck);
    (void)waitBits(gGpu + 4UL * GMU_PWR_CLK_STATUS, 3u, 0u, 100000);
    IOLog("OPD2515-GPU: OOB_GPU ack g2h=0x%x pwr_clk=0x%x cxm_gfx=0x%x gx_gdscr=0x%x rpmh=0x%x\n",
          granted, rdG(GMU_PWR_CLK_STATUS), rdCxm(CX_MISC_GFX_PWR_CLK_STATUS),
          rd32(gGpu + kGxGdscrOff), rdG(GPU_GMU_CX_GMU_RPMH_POWER_STATE));
    if (!(granted & kOobGpuAck)) {
        IOLog("OPD2515-GPU: OOB_GPU_SET timeout!\n");
        gmuLogTail();
        return false;
    }
    if (rdG(GMU_PWR_CLK_STATUS) & 3u) {
        IOLog("OPD2515-GPU: GX still reads off after OOB ack (pwr_clk=0x%x); skipping 3D core reads\n",
              rdG(GMU_PWR_CLK_STATUS));
    } else {
        IOLog("OPD2515-GPU: >>> 3D CORE POWERED ON <<< rbbm_st=0x%x st1=0x%x int0=0x%x sqe_cntl=0x%x rb_base=0x%x slices=0x%x chip_id=0x%08x\n",
              rdG(RBBM_STATUS), rdG(RBBM_STATUS1), rdG(RBBM_INT_0_STATUS),
              rdG(CP_SQE_CNTL), rdG(CP_RB_BASE), rdCxm(CX_MISC_SLICE_ENABLE_FINAL), gChipId);
    }

    W_G(GMU_HOST2GMU_INTR_SET, kOobGpuClear);
    gOobSet = false;
    return !smmuFaulted("OOB GPU");
}

void rpmhStop() {
    W_G(GMU_RSCC_CONTROL_REQ, 1);
    if (!waitBits(gGpu + kRsccOff + 4UL * GPU_RSCC_RSC_STATUS0_DRV0, kRsccAsleepA8xx, kRsccAsleepA8xx, 10000)) {
        IOLog("OPD2515-GPU: RSCC sleep timeout (status0=0x%x)\n", rdRscc(GPU_RSCC_RSC_STATUS0_DRV0));
    }
    W_G(GMU_RSCC_CONTROL_REQ, 0);
}

void gmuForceOff() {
    IOLog("OPD2515-GPU: shutdown (force_off)\n");
    if (gOobSet) {
        W_G(GMU_HOST2GMU_INTR_SET, kOobGpuClear);
        gOobSet = false;
    }
    W_G(GMU_GMU_PWR_COL_KEEPALIVE, 0);
    hfiStop();
    W_G(GMU_AO_HOST_INTERRUPT_MASK, 0xffffffffu);
    W_G(GMU_GMU2HOST_INTR_MASK, 0xffffffffu);
    W_G(GPU_GMU_CX_GMU_CX_FALNEXT_INTF, 1);
    W_G(GMU_AHB_FENCE_STATUS_CLR, 7);
    W_G(GMU_AO_AHB_FENCE_CTRL, 0);
    settle();
    W_G(GMU_CM3_SYSRESET, 1);
    if (gGmuStarted) rpmhStop();
    gGmuStarted = false;
}

bool gmuShutdownClean() {
    uint32_t prep[3] = {0, 0, 0};
    IOLog("OPD2515-GPU: shutdown (clean PREPARE_SLUMBER)\n");
    if (!waitBits(gGpu + 4UL * GPU_GMU_AO_GPU_CX_BUSY_STATUS, kCxBusyGpu, 0u, 100000)) {
        IOLog("OPD2515-GPU: GMU did not go idle (busy=0x%x); falling back to force_off\n",
              rdG(GPU_GMU_AO_GPU_CX_BUSY_STATUS));
        gmuForceOff();
        return false;
    }
    W_G(GMU_CX_GMU_POWER_COUNTER_ENABLE, 0);
    if (!hfiSend("PREPARE_SLUMBER", 33, prep, 3)) {
        W_G(GMU_AO_AHB_FENCE_CTRL, 0);
        W_G(GPU_GMU_CX_GMU_CX_FALNEXT_INTF, 1);
        gmuForceOff();
        return false;
    }
    W_G(GMU_AO_AHB_FENCE_CTRL, 0);
    W_G(GPU_GMU_CX_GMU_CX_FALNEXT_INTF, 1);
    if (!waitBits(gGpu + 4UL * GPU_GMU_AO_GPU_CX_BUSY_STATUS, kCxBusyCxGxCpu, 0u, 100000)) {
        IOLog("OPD2515-GPU: slumber busy wait note: busy=0x%x busy2=0x%x\n",
              rdG(GPU_GMU_AO_GPU_CX_BUSY_STATUS), rdG(GPU_GMU_AO_GPU_CX_BUSY_STATUS2));
    }
    hfiStop();
    W_G(GMU_AO_HOST_INTERRUPT_MASK, 0xffffffffu);
    W_G(GMU_GMU2HOST_INTR_MASK, 0xffffffffu);
    W_G(GMU_CM3_SYSRESET, 1);
    rpmhStop();
    gGmuStarted = false;
    return true;
}

void gxCheck() {
    const uint32_t st = rdG(GMU_PWR_CLK_STATUS);
    if ((st & 3u) == 3u) {
        IOLog("OPD2515-GPU: GX is cleanly OFF (pwr_clk=0x%x gx_gdscr=0x%x)\n", st, rd32(gGpu + kGxGdscrOff));
        return;
    }
    IOLog("OPD2515-GPU: GX stuck on (pwr_clk=0x%x); collapsing gxclkctl GDSC\n", st);
    wlog(gGpu + kGxGdscrOff, kGpuPhys + kGxGdscrOff, "GX_GDSCR", rd32(gGpu + kGxGdscrOff) | kGdscSwCollapse);
    (void)waitBits(gGpu + kGxGdscrOff + 4, kGdscDownComplete, kGdscDownComplete, 2000);
}


}  // namespace


namespace {

void setGpuTelemetry(unsigned index, uint32_t value) {
    if (index < kOpdGpuTelemetryCount) opd2515_gpu_telemetry[index] = value;
}

bool mapGpuGlobals(bool withCmdDb) {
    gGcc = ml_io_map_unmappable(kGccPhys, kGccSize, VM_WIMG_IO);
    gGpu = ml_io_map_unmappable(kGpuPhys, kGpuSize, VM_WIMG_IO);
    gSmmu = ml_io_map_unmappable(kSmmuPhys, kSmmuSize, VM_WIMG_IO);
    if (withCmdDb) {
        gCmdDbVa = ml_io_map_unmappable(kCmdDbPhys, kCmdDbSize, VM_WIMG_WCOMB);
        gCmdDb = reinterpret_cast<const volatile uint8_t *>(gCmdDbVa);
    }
    return gGcc && gGpu && gSmmu && (!withCmdDb || gCmdDbVa);
}

void unmapGpuGlobals() {
    if (gCmdDbVa) { ml_io_unmap(gCmdDbVa, kCmdDbSize); gCmdDbVa = 0; gCmdDb = nullptr; }
    if (gSmmu) { ml_io_unmap(gSmmu, kSmmuSize); gSmmu = 0; }
    if (gGpu) { ml_io_unmap(gGpu, kGpuSize); gGpu = 0; }
    if (gGcc) { ml_io_unmap(gGcc, kGccSize); gGcc = 0; }
    if (gScmLock) { IOLockFree(gScmLock); gScmLock = nullptr; }
}

void fillGpuSurveyTelemetry() {
    setGpuTelemetry(kOpdGpuTelemetryGccGpll0, rd32(gGcc + kGccGpll0Vote));
    setGpuTelemetry(kOpdGpuTelemetryGccCfgAhb, rd32(gGcc + kGccGpuCfgAhbCbcr));
    setGpuTelemetry(kOpdGpuTelemetryGccGemnoc, rd32(gGcc + kGccGpuGemnocGfxCbcr));
    const uint32_t cfgAhb = rd32(gGcc + kGccGpuCfgAhbCbcr);
    const bool gpuccOk = (cfgAhb & kCbcrOff) == 0u;
    uint32_t readable = 0u;
    if (gpuccOk) {
        setGpuTelemetry(kOpdGpuTelemetryPll0Mode, rdCc(kPll0 + kPllMode));
        setGpuTelemetry(kOpdGpuTelemetryPll0State, rdCc(kPll0 + kPllState));
        setGpuTelemetry(kOpdGpuTelemetryPll0L, rdCc(kPll0 + kPllL));
        setGpuTelemetry(kOpdGpuTelemetryPll0Alpha, rdCc(kPll0 + kPllAlpha));
        setGpuTelemetry(kOpdGpuTelemetryPll0UserCtl, rdCc(kPll0 + kPllUserCtl));
        const uint32_t hwCtrl = rdCc(kCxGdsHwCtrl);
        setGpuTelemetry(kOpdGpuTelemetryCxGdscr, rdCc(kCxGdscr));
        setGpuTelemetry(kOpdGpuTelemetryCxHwCtrl, hwCtrl);
        setGpuTelemetry(kOpdGpuTelemetryCbcrAhb, rdCc(kCbcrAhb));
        setGpuTelemetry(kOpdGpuTelemetryCbcrCxGmu, rdCc(kCbcrCxGmu));
        setGpuTelemetry(kOpdGpuTelemetryCbcrHubCx, rdCc(kCbcrHubCxInt));
        setGpuTelemetry(kOpdGpuTelemetryCbcrMemnoc, rdCc(kCbcrMemnocGfx));
        setGpuTelemetry(kOpdGpuTelemetryCbcrSmmu, rdCc(kCbcrSmmuVote));
        setGpuTelemetry(kOpdGpuTelemetryCbcrGxGmu, rdCc(kCbcrGxGmu));
        setGpuTelemetry(kOpdGpuTelemetryCbcrCxo, rdCc(kCbcrCxo));
        setGpuTelemetry(kOpdGpuTelemetryCbcrHubAon, rdCc(kCbcrHubAon));
        setGpuTelemetry(kOpdGpuTelemetryCbcrRsccHubAon, rdCc(kCbcrRsccHubAon));
        setGpuTelemetry(kOpdGpuTelemetryCbcrRsccXoAon, rdCc(kCbcrRsccXoAon));
        setGpuTelemetry(kOpdGpuTelemetryCbcrCxoAon, rdCc(kCbcrCxoAon));
        const bool cxOnNow = (hwCtrl & kGdscPowerOn) != 0u;
        const bool gmuOn = cxOnNow && clkRuns(kCbcrAhb) && clkRuns(kCbcrCxGmu) && clkRuns(kCbcrHubCxInt);
        const bool smmuOn = cxOnNow && clkRuns(kCbcrSmmuVote);
        if (cxOnNow) readable |= 1u;
        if (gmuOn) {
            readable |= 2u;
            setGpuTelemetry(kOpdGpuTelemetryGmuReset, rdG(GMU_CM3_SYSRESET));
            setGpuTelemetry(kOpdGpuTelemetryGmuFwVersion, rdG(GMU_CORE_FW_VERSION));
            setGpuTelemetry(kOpdGpuTelemetryGmuInitResult, rdG(GMU_CM3_FW_INIT_RESULT));
            setGpuTelemetry(kOpdGpuTelemetryGmuHfiStatus, rdG(GMU_HFI_CTRL_STATUS));
            setGpuTelemetry(kOpdGpuTelemetryGmuPwrStatus, rdG(GMU_PWR_CLK_STATUS));
            setGpuTelemetry(kOpdGpuTelemetryGmuRpmhPower, rdG(GPU_GMU_CX_GMU_RPMH_POWER_STATE));
            setGpuTelemetry(kOpdGpuTelemetryGmuCxBusy, rdG(GPU_GMU_AO_GPU_CX_BUSY_STATUS));
            setGpuTelemetry(kOpdGpuTelemetryGmuGeneral8, rdG(GMU_GENERAL_8));
            setGpuTelemetry(kOpdGpuTelemetryGmuGeneral9, rdG(GMU_GENERAL_9));
            setGpuTelemetry(kOpdGpuTelemetryGmuGeneral10, rdG(GMU_GENERAL_10));
            setGpuTelemetry(kOpdGpuTelemetryRsccStatus0, rdRscc(GPU_RSCC_RSC_STATUS0_DRV0));
            setGpuTelemetry(kOpdGpuTelemetryRsccSeqBusy, rdRscc(RSCC_SEQ_BUSY_DRV0));
            setGpuTelemetry(kOpdGpuTelemetryCxSwFuse, rdCxm(CX_MISC_SW_FUSE_VALUE));
            setGpuTelemetry(kOpdGpuTelemetryCxSliceEnable, rdCxm(CX_MISC_SLICE_ENABLE_FINAL));
            setGpuTelemetry(kOpdGpuTelemetryCxTcmRet, rdCxm(CX_MISC_TCM_RET_CNTL));
            setGpuTelemetry(kOpdGpuTelemetryCxGfxPwrClk, rdCxm(CX_MISC_GFX_PWR_CLK_STATUS));
            setGpuTelemetry(kOpdGpuTelemetryGxGdscr, rd32(gGpu + kGxGdscrOff));
            setGpuTelemetry(kOpdGpuTelemetryGxGdscrCfg, rd32(gGpu + kGxGdscrOff + 4u));
        }
        if (smmuOn) readable |= 4u;
    }
    setGpuTelemetry(kOpdGpuTelemetryReadable, readable);
    if (gSmmu && (readable & 4u)) {
        const uint32_t idr0 = rd32(gSmmu + kSmmuIdr0);
        const uint32_t idr1 = rd32(gSmmu + kSmmuIdr1);
        setGpuTelemetry(kOpdGpuTelemetrySmmuScr0, rd32(gSmmu + kSmmuScr0));
        setGpuTelemetry(kOpdGpuTelemetrySmmuIdr0, idr0);
        setGpuTelemetry(kOpdGpuTelemetrySmmuIdr1, idr1);
        setGpuTelemetry(kOpdGpuTelemetrySmmuIdr2, rd32(gSmmu + kSmmuIdr2));
        setGpuTelemetry(kOpdGpuTelemetrySmmuGfsr, rd32(gSmmu + kSmmuSgfsr));
        const uint32_t smrs = idr0 & 0xffu;
        const uint32_t cbs = idr1 & 0xffu;
        if (smrs > 5u) {
            setGpuTelemetry(kOpdGpuTelemetrySmmuSmr5, rd32(gSmmu + smmuSmr(5u)));
            setGpuTelemetry(kOpdGpuTelemetrySmmuS2cr5, rd32(gSmmu + smmuS2cr(5u)));
        }
        if (cbs > 0u && gSmmuNumPage * gSmmuPgSize < kSmmuSize) {
            const uint32_t cb = gSmmuNumPage * gSmmuPgSize;
            setGpuTelemetry(kOpdGpuTelemetrySmmuCb0Sctlr, rd32(gSmmu + cb + kCbSctlr));
            setGpuTelemetry(kOpdGpuTelemetrySmmuCb0Fsr, rd32(gSmmu + cb + kCbFsr));
            setGpuTelemetry(kOpdGpuTelemetrySmmuCb0Far, rd32(gSmmu + cb + kCbFar));
        }
    }
}

void runSurveyOnly(unsigned mode) {
    setGpuTelemetry(kOpdGpuTelemetryStage, 1u);
    const bool mapped = mapGpuGlobals(false);
    const uint32_t mask = (gGcc ? 1u : 0u) | (gGpu ? 2u : 0u) | (gSmmu ? 4u : 0u);
    setGpuTelemetry(kOpdGpuTelemetryProbe, mask | (mode << 8));
    if (mapped) {
        takeSnapshot(gFound, false);
        fillGpuSurveyTelemetry();
    } else {
        setGpuTelemetry(kOpdGpuTelemetryErrorStage, 1u);
        setGpuTelemetry(kOpdGpuTelemetryStage, 4u);
    }
    unmapGpuGlobals();
}

bool runBringUp(unsigned mode) {
    bool ok = false;
    bool powerAttempted = false;
    bool gmuOk = false;
    uint32_t mapMask = 0u;
    uint32_t postDiffs = 0u;
    setGpuTelemetry(kOpdGpuTelemetryStage, 2u);
    setGpuTelemetry(kOpdGpuTelemetryWrites, 0u);
    setGpuTelemetry(kOpdGpuTelemetryErrorStage, 0u);
    setGpuTelemetry(kOpdGpuTelemetryPostDiffs, 0u);
    gScmLock = IOLockAlloc();
    if (!mapGpuGlobals(true)) {
        setGpuTelemetry(kOpdGpuTelemetryErrorStage, 1u);
        goto done;
    }
    mapMask = (gGcc ? 1u : 0u) | (gGpu ? 2u : 0u) | (gSmmu ? 4u : 0u);
    setGpuTelemetry(kOpdGpuTelemetryProbe, mapMask | (mode << 8));
    takeSnapshot(gFound, false);
    fillGpuSurveyTelemetry();
    setGpuTelemetry(kOpdGpuTelemetryProbe, mapMask | (mode << 8));
    if (!fwCheck()) { setGpuTelemetry(kOpdGpuTelemetryErrorStage, 2u); goto done; }
    if (!buildHfiTables()) { setGpuTelemetry(kOpdGpuTelemetryErrorStage, 3u); goto done; }
    if (!gmuMemoryMake()) { setGpuTelemetry(kOpdGpuTelemetryErrorStage, 4u); goto done; }
    powerAttempted = true;
    if (!powerUp()) { setGpuTelemetry(kOpdGpuTelemetryErrorStage, 5u); goto done; }
    if (!smmuContextOn()) { setGpuTelemetry(kOpdGpuTelemetryErrorStage, 6u); goto done; }
    gmuOk = gmuUp(1u);
    if (!gmuOk) { setGpuTelemetry(kOpdGpuTelemetryErrorStage, 7u); goto done; }
    setGpuTelemetry(kOpdGpuTelemetryChipId, gChipId);
    setGpuTelemetry(kOpdGpuTelemetryFwVersion, gFwVersion);
    setGpuTelemetry(kOpdGpuTelemetrySlices, rdCxm(CX_MISC_SLICE_ENABLE_FINAL) & 7u);
    setGpuTelemetry(kOpdGpuTelemetryGmuPwrStatus, rdG(GMU_PWR_CLK_STATUS));
    setGpuTelemetry(kOpdGpuTelemetryGmuInitResult, rdG(GMU_CM3_FW_INIT_RESULT));
    setGpuTelemetry(kOpdGpuTelemetryGmuHfiStatus, rdG(GMU_HFI_CTRL_STATUS));
    setGpuTelemetry(kOpdGpuTelemetryGxGdscr, rd32(gGpu + kGxGdscrOff));
    if ((rdG(GMU_PWR_CLK_STATUS) & 3u) == 0u) {
        setGpuTelemetry(kOpdGpuTelemetryRbbmStatus, rdG(RBBM_STATUS));
        setGpuTelemetry(kOpdGpuTelemetryRbbmStatus1, rdG(RBBM_STATUS1));
        setGpuTelemetry(kOpdGpuTelemetryGxInt0, rdG(RBBM_INT_0_STATUS));
        setGpuTelemetry(kOpdGpuTelemetrySqeCntl, rdG(CP_SQE_CNTL));
        setGpuTelemetry(kOpdGpuTelemetryRbBase, rdG(CP_RB_BASE));
    }
    ok = true;

done:
    if (gmuOk) {
        if (!gmuShutdownClean()) gmuForceOff();
    } else if (gGmuStarted || gOobSet) {
        gmuForceOff();
    }
    if (gGpu && gmuReadable()) gxCheck();
    if (gHfi) { ml_io_unmap(reinterpret_cast<vm_offset_t>(gHfi), kHfiSize); gHfi = nullptr; }
    if (gSmmu && gCtxCb >= 0) smmuContextOff();
    if (gGpu && powerAttempted) powerBack();
    gmuMemoryFree();
    if (gGcc && gGpu && gSmmu) {
        takeSnapshot(gAfter, true);
        postDiffs = compareSnapshots(gFound, gAfter);
    }
    setGpuTelemetry(kOpdGpuTelemetryWrites, gWriteCount);
    setGpuTelemetry(kOpdGpuTelemetryChipId, gChipId);
    setGpuTelemetry(kOpdGpuTelemetryFwVersion, gFwVersion);
    setGpuTelemetry(kOpdGpuTelemetryPostDiffs, postDiffs);
    setGpuTelemetry(kOpdGpuTelemetryCxSliceEnable, gGpu ? rdCxm(CX_MISC_SLICE_ENABLE_FINAL) : 0u);
    setGpuTelemetry(kOpdGpuTelemetrySmmuGfsr, (gSmmu && gCtxCb >= 0) ? rd32(gSmmu + smmuCb(static_cast<uint32_t>(gCtxCb)) + kCbFsr) : 0u);
    setGpuTelemetry(kOpdGpuTelemetryStage, ok ? 3u : 4u);
    unmapGpuGlobals();
    IOLog("OPD2515-GPU: bringup stage=%s writes=%u chip=0x%08x fw=0x%08x post_diffs=%u err=%u\n",
          ok ? "PASSED" : "FAILED", gWriteCount, gChipId, gFwVersion, postDiffs,
          opd2515_gpu_telemetry[kOpdGpuTelemetryErrorStage]);
    return ok;
}

void gpuStage2Thread(void *arg, wait_result_t) {
    const unsigned mode = static_cast<unsigned>(reinterpret_cast<uintptr_t>(arg));
    IOSleep(5000);
    (void)runBringUp(mode);
    thread_terminate(current_thread());
}

}  // namespace

extern "C" {
__attribute__((weak, visibility("hidden"))) void sm8845_usbcon_printf(const char *, ...) {}
__attribute__((weak, visibility("hidden"))) void sm8845_usbcon_register_cmd(int (*)(const char *)) {}
__attribute__((weak, visibility("hidden"))) int opd2515_qmp_send(const char *) { return -1; }
__attribute__((weak, visibility("hidden"))) uint8_t opd2515_thermal_get_pressure(void) { return 0u; }
__attribute__((weak, visibility("hidden"))) void opd2515_thermal_get_gpu_policy(uint8_t *outPressure, int32_t *outPassiveDeciC,
                                                                              int32_t *outCoolDeciC, const uint32_t **outCapTable) {
    if (outPressure) *outPressure = 0u;
    if (outPassiveDeciC) *outPassiveDeciC = 1050;
    if (outCoolDeciC) *outCoolDeciC = 1000;
    if (outCapTable) *outCapTable = nullptr;
}
__attribute__((weak, visibility("hidden"))) uint32_t opd2515_thermal_get_profile_gen(void) { return 0u; }
__attribute__((weak, visibility("hidden"))) int32_t opd2515_thermal_get_gpu_deci(void) { return -1000; }
__attribute__((weak, visibility("hidden"))) int opd2515_buttons_is_screen_off(void) { return 1; }
__attribute__((weak, visibility("hidden"))) volatile uint64_t opd2515_ui_swap_abs = 0;
__attribute__((weak, visibility("hidden"))) volatile uint64_t opd2515_ui_fast_swap_abs = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t opd2515_ui_swap_boost = 0;
__attribute__((weak, visibility("hidden"))) volatile uint64_t opd2515_ui_touch_abs = 0;
__attribute__((weak, visibility("hidden"))) volatile uint64_t opd2515_ui_hid_abs = 0;

void opd2515_gpu_survey_init(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("opd-gpu", &mode, sizeof(mode)) || mode == 0u) return;
    if (mode == 1u) {
        runSurveyOnly(mode);
        return;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(gpuStage2Thread, reinterpret_cast<void *>(static_cast<uintptr_t>(mode)), &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        setGpuTelemetry(kOpdGpuTelemetryStage, 4u);
        setGpuTelemetry(kOpdGpuTelemetryErrorStage, 0xfeu);
    }
}
}  // extern "C"
