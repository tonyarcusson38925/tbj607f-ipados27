// SPDX-License-Identifier: BSD-2-Clause-Patent
// iPadOS 27 stage 1: names the source storage archive (from UniXNU-sheng) uses and this board does not build yet.
// All of them are diagnostics, tracing or the storage benchmark; none takes part in root authentication or in I/O.
// Weak and hidden, so a later component's own definition wins and the static link never binds them at run time.
#include <stdint.h>
#include "BootLatencyTrace.h"
#define STUB __attribute__((weak, visibility("hidden")))
extern int printf(const char *, ...);

/* Startup and process stages: route directly to arm64/bootlog.c (ramoops + live framebuffer),
 * falling back to console printf only when bootlog symbols are absent in standalone host tests. */
extern void bootlog_stage(const char *stage);
extern void bootlog_process(int pid, const char *name, const char *stage);
extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_len);
static int tbj_is_exec_spam(const char *s) {
    /* Suppress repetitive "exec load_machfile enter/returned" lines unless tbj-exec-log=1. */
    static const char p[] = "exec load_machfile";
    if (!s) return 0;
    for (unsigned i = 0; p[i]; ++i) {
        if (s[i] != p[i]) return 0;
    }
    return 1;
}
STUB void boot_log_checkpoint(const char *stage);
STUB void boot_log_checkpoint(const char *stage) { printf("[startup checkpoint] %s\n", stage); bootlog_stage(stage); }
STUB void boot_progress_stage(const char *stage);
STUB void boot_progress_stage(const char *stage) { bootlog_stage(stage); }
STUB void boot_progress_process_stage(int pid, const char *name, const char *text);
STUB void boot_progress_process_stage(int pid, const char *name, const char *text) {
    static int show_exec = -1;
    if (show_exec < 0) {
        unsigned v = 0;
        show_exec = (PE_parse_boot_argn("tbj-exec-log", &v, sizeof v) && v) ? 1 : 0;
    }
    if (!show_exec && tbj_is_exec_spam(text)) return;
    bootlog_process(pid, name, text);
}
/* This board's BootLog.c does not export its refusal text. */
STUB const char *volatile boot_log_open_refusal = "reason not exported on this board";

/* package/BootLatencyTrace.c of UniXNU-sheng is not built here. */
STUB void boot_latency_fault_drain(void) {}
STUB void boot_latency_pmu(int pid, uint64_t tid, uint64_t abs, uint32_t cpu, uint32_t switches, uint32_t status, const uint32_t counts[2]) {}
STUB void boot_latency_record(uint32_t kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {}
STUB void boot_latency_sb_target(uint64_t tid) {}
STUB void boot_latency_waiter(int pid,uint64_t tid,unsigned state,uint64_t wait,unsigned switches,int peer,unsigned peer_code,unsigned error,const uint64_t frames[12],const uint64_t kernel[12]) {}

/* GPU, HID and display counters: zero while those components are out. */
STUB uint64_t native_gpu_role_thread(uint32_t slot, uint32_t role);
STUB uint64_t native_gpu_role_thread(uint32_t slot, uint32_t role) { return 0; }
STUB volatile uint32_t native_gpu_step;
STUB volatile uintptr_t native_hid_props_driver;
STUB volatile uint32_t native_legacy_swap_drops;

/* Storage benchmark (SourceStorage.cpp ufsbench): part_find reports "not found", which ends it before any other call. */
STUB volatile uint64_t native_ufs_irqs, native_ufs_irq_sleeps;
STUB volatile uint32_t native_ufs_irq_mode, native_ufs_list_mode;
STUB int native_ufs_part_find(const char *n, uint32_t *l, uint64_t *f, uint64_t *b);
STUB int native_ufs_part_find(const char *n, uint32_t *l, uint64_t *f, uint64_t *b) { return 0; }
STUB int native_ufs_part_read(uint32_t l, uint64_t a, uint32_t b, void *d);
STUB int native_ufs_part_read(uint32_t l, uint64_t a, uint32_t b, void *d) { return 0; }
STUB int native_ufs_dme_get(uint32_t a, uint32_t s, uint32_t *v);
STUB int native_ufs_dme_get(uint32_t a, uint32_t s, uint32_t *v) { return 0; }
STUB void native_ufs_set_spin(uint32_t us);
STUB void native_ufs_set_spin(uint32_t us) {}
STUB void native_ufs_set_zero_copy(int on);
STUB void native_ufs_set_zero_copy(int on) {}
STUB void native_ufs_slot_stats(uint32_t *s, uint32_t *p, uint64_t *w);
STUB void native_ufs_slot_stats(uint32_t *s, uint32_t *p, uint64_t *w) { *s = *p = 0; *w = 0; }

/* The board pieces of BootProgressStubs.c this stage still names (that file's 420 KiB of placeholders stay out). */
STUB volatile int32_t t970_muic[8];
STUB void t970_shutdown_failsafe(int howto);
STUB void t970_shutdown_failsafe(int howto) {}
STUB int t970_rpmh_write(const char *name, uint32_t word, uint32_t value);
STUB int t970_rpmh_write(const char *name, uint32_t word, uint32_t value) { return -100; }   /* "no writer" on this board */
STUB int boot_progress_persist(const char *text, uint32_t color);
STUB int boot_progress_persist(const char *text, uint32_t color) { (void)color; if (text) bootlog_stage(text); return 0; }
/* Counters BootLog.c prints and build-sheng-source-storage.py's defaults do not cover (declared on shared lines). */
STUB volatile uint64_t native_gop_gpu_offers, native_gop_gpu_completions, native_gop_gpu_failures, native_gop_gpu_abandoned;
STUB volatile uint64_t native_gop_virtual;
STUB volatile int32_t native_hid_input_results[8];
STUB volatile uint32_t native_legacy_swap_validation_calls, native_legacy_swap_accepted_count, native_legacy_swap_rejected_count,
    native_legacy_rej_reason, native_legacy_retirement_calls;
STUB volatile uint32_t nw_wifi_wr_n, t970_wifi_stack[16];

/* The Wi-Fi stack (libT970Wifi.a) is not built yet; T970WifiProbe.cpp names these. */
STUB void t970_board_start27(void);
STUB void t970_board_start27(void) {}
STUB unsigned t970_wake_rows(char rows[][120], unsigned cap);
STUB unsigned t970_wake_rows(char rows[][120], unsigned cap) { (void)rows; (void)cap; return 0; }
STUB struct { uint32_t stage, scans, frames, beacons, bss_seen; int last_err; } nw_wifi_stats;
STUB volatile uint32_t native_touch_frames, native_touch_valid, native_touch_seq, native_touch_fail_step;
STUB volatile int native_touch_stage_result;
STUB volatile unsigned native_touch_stage_value, native_touch_stage_total, native_touch_ready, native_touch_ready_ms, native_touch_irq_low;
STUB volatile int native_touch_last_x, native_touch_last_y;
STUB char native_touch_stage_name[32];
STUB volatile uint32_t native_touch_hid_reports, native_hid_stage, native_hid_class_sizes[5], native_hid_touch_status;
STUB char native_gpu_rows[31][120];
STUB uint64_t (*volatile nw_wifi_wr_clock)(void);
STUB void nw_wifi_wr_note(uint32_t off, uint32_t v);
STUB void nw_wifi_wr_note(uint32_t off, uint32_t v) {}
STUB void t970_wifi_stack_run(uint64_t bar);
STUB void t970_wifi_stack_run(uint64_t bar) {}

/* Named by package/display27/T970Display27.cpp: the CPU statistics rows of the phone's ArmCpu, and the GPU service until it is built. */
STUB unsigned armcpu_stats_row(unsigned row, char *to, unsigned bytes);
STUB unsigned armcpu_stats_row(unsigned row, char *to, unsigned bytes) { return 0; }
STUB void native_adreno_publish_metal(void);
STUB void native_adreno_publish_metal(void) {}
STUB void native_gpu_probe(void);
STUB void native_gpu_probe(void) {}

/* t970-memory-outside.patch is not in the 27 series: no RAM outside the kernel's window (drivers/Adreno650/NativeAdrenoCpu.cpp). */
STUB uint64_t vm_outside_first_phys;
STUB uint64_t vm_outside_last_phys;
STUB uint64_t *vm_outside_valid;

/* Remaining optional diagnostic/hook symbols referenced by BootLog.c, BootUiTraceProbe.c,
 * NativeRamBlock.cpp, NativeKeyStoreEvents.cpp, and T970Display27.cpp when full board extras are off. */
STUB volatile uint32_t armcpu_core_entries[8], armcpu_core_last_id[8], armcpu_core_phase[8];
STUB volatile uint32_t qcom_usb_diag_failed, qcom_usb_diag_phase;
STUB void (*sheng_pmu_fixup)(void);
STUB void (*sheng_sb_wait_hook)(unsigned, uint64_t, unsigned, int, uint32_t);
STUB void (*sheng_user_exit_hook)(int, int, uint32_t, uint64_t, const char *, const char *);
STUB void (*sheng_user_fault_hook)(int, const int64_t *, unsigned);
STUB long ml_static_mfree_prepare(void);
STUB long ml_static_mfree_prepare(void) { return 0; }
STUB int native_ufs_store_readv(void);
STUB int native_ufs_store_readv(void) { return 0; }
STUB void native_aks_call_detail(void);
STUB void native_aks_call_detail(void) {}
STUB int native_aks_per_user_not_found(void);
STUB int native_aks_per_user_not_found(void) { return 0; }
STUB int native_aks_soft_screen_lock(void);
STUB int native_aks_soft_screen_lock(void) { return 0; }
