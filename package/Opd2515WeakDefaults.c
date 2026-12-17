// SPDX-License-Identifier: BSD-2-Clause-Patent
// Weak hidden defaults for optional diagnostic/peripheral weak_import hooks referenced
// by BootLog.c, BootDiagExport.c, BootUiTraceProbe.c, NativeRamBlock.cpp, and
// NativeLegacyDisplay.cpp when SM8550/sheng-only peripheral drivers are not linked.
// Any real component compiled into the kernel overrides its weak default automatically.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wmissing-variable-declarations"

#define W __attribute__((weak, visibility("hidden")))

// Optional ArmCpu sleep/idle controls
W int armcpu_psci_idle_control(int set, int value) { return -1; }
W volatile uint32_t armcpu_sleep_deep[8];
W int armcpu_sleep_psci_control(int set, uint32_t value) { return -1; }

// Optional BootLatencyTrace hooks
W void boot_latency_fault_drain(void) {}
W void boot_latency_pmu(int pid, uint64_t tid, uint64_t abs_t, uint32_t cpu, uint32_t switches, uint32_t status, const uint32_t counts[2]) {}
W void boot_latency_record(uint32_t kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {}
W void boot_latency_sb_target(uint64_t tid) {}
W uint32_t boot_latency_snapshot(void *out, uint32_t bytes) { return 0; }
W void boot_latency_start(void) {}
W int boot_latency_enabled(void) { return 0; }
W void boot_latency_waiter(int pid, uint64_t tid, unsigned state, uint64_t wait, unsigned switches, int peer, unsigned peer_code, unsigned error, const uint64_t frames[12], const uint64_t kernel[12]) {}

// Optional 4K code-signing cache telemetry (multi-line weak_import in BootLog.c)
W uint64_t cs_native4k_chunk_ticks;
W uint64_t cs_native4k_digest_bytes[2];
W uint64_t cs_native4k_digest_cpu[2];
W uint64_t cs_native4k_digest_wall[2];
W uint64_t cs_native4k_record_ticks;

// Optional boot-payload-release hook in NativeRamBlock
W bool ml_static_mfree_prepare(uintptr_t addr, size_t size) { return false; }

// Optional Adreno/GPU trace & DCVS telemetry
struct bo_trace;
W void (*native_adreno_bo_hook)(const struct bo_trace *);
W volatile uint64_t (*native_adreno_tl)[8];
W volatile uint32_t native_adreno_tl_cap;
W volatile uint32_t native_gpu_dcvs_extra[8];
W volatile uint32_t native_gpu_ifpc[12];
W volatile uint32_t native_gpu_llcc[16];
W uint64_t native_gpu_role_thread(uint32_t pid, uint32_t role) { return 0; }
W int native_gpu_trace_enabled(void) { return 0; }
W void native_gpu_trace_record(uint32_t event, uint32_t pid, const uint64_t *values, uint32_t count) {}
W uint32_t native_gpu_trace_snapshot(void *out, uint32_t bytes) { return 0; }

// Optional SoftwareAES / FairPlay / VMM-hide counters
W volatile uint32_t native_aes_fairplay_key_uses;
W volatile uint32_t native_aes_last_unsupported_selector;
W volatile uint32_t native_aes_nonce_key_uses;
W volatile uint32_t native_aes_registered;
W volatile uint32_t native_aes_unsupported_key;
W volatile uint32_t native_vmm_hide_hits;

// Optional backlight / panel / display standby hooks
W volatile uint32_t native_backlight_bl_en[6];
W volatile uint32_t native_legacy_panel_off;
W int sheng_display_standby_control(int set, int value) { return -1; }
W int sheng_display_standby_diag_row(unsigned idx, char *buf, size_t cap) { return -1; }
W int sheng_panel_power_control(int set, int value) { return -1; }
W int sheng_panel_power_stats(uint32_t out[8]) { return -1; }

// Optional CPUFreq / idle / PMU hooks
struct cpufreq_rec;
W volatile uint32_t native_cpufreq_count;
W struct cpufreq_rec *native_cpufreq_ring;
W int sheng_cpufreq_bright_save_control(int set, int value) { return -1; }
W size_t sheng_cpufreq_lut_snapshot_copy(void *out, size_t cap) { return 0; }
W int sheng_cpufreq_panel_off_park_control(int set, int value) { return -1; }
W size_t sheng_cpufreq_snapshot_text(char *out, size_t cap) { return 0; }
W volatile uint32_t sheng_idle_disallowed[8];
W volatile uint32_t sheng_idle_enter[8];
W volatile uint32_t sheng_idle_sigp_cleared;
W volatile uint32_t sheng_idle_sigp_refused;
W bool (*sheng_pmu_fixup)(void *);

// Optional touch hooks
struct touch_trace_row;
W volatile int native_touch_error;
W volatile uint32_t native_touch_frames;
W volatile uint32_t native_touch_report_count;
W volatile uint64_t *native_touch_report_ring;
W volatile uint32_t native_touch_stage_done;
W volatile uint32_t native_touch_wake_diag[6];
W const struct touch_trace_row *sheng_touch_trace_freeze(uint32_t *count) { return 0; }

// Optional Wi-Fi / AWDL / power policy / keyboard / LED / battery hooks
W volatile uint32_t native_wifi_aspm[6];
W int nw_awdl_diag_rxcfg(int set, int value) { return -1; }
W int sheng_wifi_aspm_control(int set, int value) { return -1; }
W volatile uint32_t sheng_wifi_sleep_off_enabled;
W volatile uint32_t sheng_wifi_sleep_stats[6];
W void sheng_battery_charge_limit_refresh(void) {}
W volatile uint32_t sheng_charge_limit_pct;
W void sheng_kb_backlight_apply(uint32_t level) {}
W volatile uint32_t sheng_kb_backlight_level;
W volatile uint32_t sheng_led_mode;
W void sheng_led_refresh(void) {}
W volatile uint32_t sheng_pm_settings_mask;
W volatile uint32_t sheng_power_mode;
W void sheng_power_policy_set_mode(uint32_t mode, int from_userspace) {}
W volatile int32_t sheng_power_policy_stats[4];
W volatile uint32_t sheng_system_sleeping;

// Optional VideoToolbox paravirt telemetry (multi-line weak_import in BootLog.c)
W volatile uint32_t vt_host_error_stage;
W volatile uint32_t vt_host_errors;
W volatile uint32_t vt_host_frames_dropped;
W volatile uint32_t vt_host_frames_in;
W volatile uint32_t vt_host_frames_out;
W volatile uint32_t vt_host_sessions;
W volatile uint32_t vt_paravirt_messages;
W volatile uint32_t vt_paravirt_opens;
W volatile uint32_t vt_paravirt_refused;
W volatile uint32_t vt_paravirt_stage;

#undef W
