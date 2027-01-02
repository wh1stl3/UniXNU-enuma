// SPDX-License-Identifier: BSD-2-Clause-Patent
// XNU IOKit / kernel-thread wrapper for SM8250-AC DWC3 CDC-ACM USB Serial Debug Console.
// Boot-arg `enuma-usb-cdc=1` enables the console (default OFF).
// Supports live diagnostic streaming + host commands (`status`, `fastboot`, `reboot`).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/dirent.h>
#include <sys/fcntl.h>
#include <sys/msgbuf.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "Sm8250Dwc3.h"
#include "EnumaDwc3RecoveryCore.h"
static struct enuma_dwc3_recovery_state g_dwc3_rec_state = {};
#include "EnumaThermal.h"
#include "EnumaRtcCore.h"
#include "EnumaFrameTrace.h"
#include "EnumaAutotestCore.h"
#include "EnumaUbwcDecode.h"
#include "EnumaLastHangCore.h"
#include "EnumaCpuTraceCore.h"
#include "../EnumaBootTiming.h"
}
#include "EnumaSpmiLock.h"
#include "AppsSmmuLock.h"

// Live diagnostic globals from sibling drivers (weak so standalone builds never break)
extern "C" volatile uint32_t enuma_gpu_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_diag2[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_diag3[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_llcc_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_ifpc_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_smmu_fault[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cpufreq_mhz[4] __attribute__((weak_import));
extern "C" volatile uint32_t native_gpu_dcvs[15] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_batt_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_batt_wake_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_readv_ops __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_readv_batches __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_zc_ops __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_slots __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_peak_batch __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_irq_count __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_sleep_count __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_peak_busy __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_write_zc_ops __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_bounce_ops __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_irq_mode __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_async_enabled __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_async_reads __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_async_writes __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_async_errors __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_async_peak __attribute__((weak_import));
extern "C" volatile uint32_t enuma_rb_async_enabled __attribute__((weak_import));
extern "C" volatile uint32_t enuma_ufs_link_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_ufs_ext_diag[8] __attribute__((weak_import));
extern "C" uint64_t cs_native4k_read_ticks __attribute__((weak_import));
extern "C" uint64_t cs_native4k_hash_ticks __attribute__((weak_import));
extern "C" uint64_t cs_native4k_wall_ticks __attribute__((weak_import));
extern "C" uint64_t cs_native4k_bytes __attribute__((weak_import));
extern "C" unsigned long cs_native4k_ready_blobs __attribute__((weak_import));
extern "C" unsigned long cs_native4k_parallel_blobs __attribute__((weak_import));
extern "C" unsigned long cs_native4k_cache_hits __attribute__((weak_import));
extern "C" unsigned long cs_native4k_cache_misses __attribute__((weak_import));
extern "C" unsigned long cs_native4k_cache_writes __attribute__((weak_import));
extern "C" volatile uint64_t enuma_fp_req_count __attribute__((weak_import));
extern "C" volatile uint64_t enuma_fp_req_pages __attribute__((weak_import));
extern "C" volatile uint64_t enuma_fp_cluster_pages __attribute__((weak_import));
extern "C" volatile uint64_t enuma_fp_fault_us __attribute__((weak_import));
extern "C" volatile uint64_t enuma_fp_cs_us __attribute__((weak_import));
extern "C" volatile uint64_t enuma_fp_dec_pages __attribute__((weak_import));
extern "C" volatile uint64_t enuma_fp_dec_us __attribute__((weak_import));
extern "C" int enuma_dump_proc_threads(const char *match, char *out, size_t cap) __attribute__((weak_import));
extern "C" int enuma_dump_top_procs(char *out, size_t cap) __attribute__((weak_import));
extern "C" volatile uint64_t enuma_venus_civac_calls __attribute__((weak_import));
extern "C" volatile uint64_t enuma_venus_civac_bytes __attribute__((weak_import));
extern "C" volatile uint64_t enuma_venus_civac_us __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_scan_throttled __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_scan_air __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_rx_frames __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_tx_frames __attribute__((weak_import));
extern "C" volatile uint32_t enuma_ddr_boost_votes __attribute__((weak_import));
extern "C" volatile uint32_t enuma_ddr_boost_active __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bright_idle_blk_mask __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bright_idle_drop_now __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cpufreq_util_diag[4] __attribute__((weak_import));
extern "C" uint64_t native_ufs_read_ticks __attribute__((weak_import));
extern "C" uint64_t native_ufs_verify_ticks __attribute__((weak_import));
extern "C" uint64_t native_ufs_verified_blocks __attribute__((weak_import));
extern "C" int enuma_ufs_bench_run(void *out) __attribute__((weak_import));
static struct enuma_boot_timing_state g_boot_timing;
static bool g_boot_timing_inited = false;
static uint64_t read_cntpct_el0(void) {
    uint64_t v = 0ULL;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v));
    return v;
}
extern "C" void enuma_boot_timing_mark_now(unsigned id) {
    if (!g_boot_timing_inited) {
        enuma_boot_timing_reset(&g_boot_timing);
        g_boot_timing_inited = true;
    }
    uint64_t t = 0ULL, ns = 0ULL;
    clock_get_uptime(&t);
    absolutetime_to_nanoseconds(t, &ns);
    enuma_boot_timing_mark(&g_boot_timing, id, ns);
}
extern "C" volatile uint32_t enuma_bl_wake_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_disp_rej_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_disp_last_diag[16] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bl_hist[8][4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bl_hist_cnt __attribute__((weak_import));
extern "C" volatile uint32_t enuma_btn_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_touch_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t native_touch_hid_reports __attribute__((weak_import));
extern "C" volatile uint32_t native_touch_edge_stats[4] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_direct[14] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_surfaces[14] __attribute__((weak_import));
extern "C" volatile uint64_t native_gop_gpu_offers __attribute__((weak_import));
extern "C" volatile uint64_t native_gop_gpu_completions __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_dpu_state __attribute__((weak_import));
extern "C" volatile uint32_t enuma_ufs_gate_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_dpu_smmu_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_dpu_vblank_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_vsync_idle_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_bar0_dump[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_wmi_hist[16] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_scan_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_net_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_assoc_diag[8] __attribute__((weak_import));
extern "C" int enuma_wifi_net_format_bss_list(char *buf, size_t cap) __attribute__((weak_import));
extern "C" void enuma_wifi_trigger_scan(void) __attribute__((weak_import));
extern "C" int enuma_wifi_ath11k_active(void) __attribute__((weak_import));
extern "C" void enuma_wifi_stack_snapshot(char *out, size_t cap) __attribute__((weak_import));
extern "C" int enuma_wifi_stack_scan_now(void) __attribute__((weak_import));
extern "C" volatile uint32_t enuma_baseband_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_baseband_bhi_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_baseband_mhi_diag[8] __attribute__((weak_import));
extern "C" int enuma_baseband_get_probe_line(char *out, size_t cap) __attribute__((weak_import));
extern "C" int enuma_baseband_get_data_line(char *out, size_t cap) __attribute__((weak_import));
extern "C" int enuma_baseband_get_snap_lines(char *out, size_t cap) __attribute__((weak_import));
extern "C" int enuma_cc_get_diag_line(char *out, size_t cap) __attribute__((weak_import));
extern "C" int enuma_cc_get_wms_wds_diag(char *out, size_t cap) __attribute__((weak_import));
#include "../video/EnumaVtDirectCore.h"
extern "C" volatile uint64_t enuma_vt_direct_diag[ENUMA_VT_DIR_COUNT] __attribute__((weak_import));
extern "C" int enuma_dfps_apply_hz(uint32_t target_hz) __attribute__((weak_import));
extern "C" void enuma_dfps_get_diag(uint32_t out[8]) __attribute__((weak_import));
extern "C" void enuma_gpu_get_purge_stats(uint64_t out[5]) __attribute__((weak_import));
extern "C" void enuma_gpu_bo_reclaim_get_diag(uint64_t out[7]) __attribute__((weak_import));
extern "C" int enuma_baseband_set_online(void) __attribute__((weak_import));
extern "C" int enuma_baseband_reboot_modem(void) __attribute__((weak_import));
extern "C" int enuma_baseband_dun_at(int idx) __attribute__((weak_import));
extern "C" int enuma_baseband_request_op_mode(uint8_t mode) __attribute__((weak_import));
extern "C" int enuma_baseband_pdc_activate(uint8_t which) __attribute__((weak_import));
extern "C" int enuma_baseband_uim_activate(void) __attribute__((weak_import));
extern "C" int enuma_baseband_refresh_probe(void) __attribute__((weak_import));
extern "C" int enuma_baseband_run_nettest(void) __attribute__((weak_import));
extern "C" void enuma_faceid_get_diag(uint32_t out[4]) __attribute__((weak_import));
extern "C" int enuma_gnss_get_diag_line(char *out, size_t cap) __attribute__((weak_import));
extern "C" int enuma_gnss_self_test(int acquire) __attribute__((weak_import));
extern "C" void enuma_aks_get_diag(uint32_t out[6]) __attribute__((weak_import));
extern "C" void enuma_aks_get_call_diag(uint64_t out_masks[2], uint32_t out_u32[7]) __attribute__((weak_import));
extern "C" void enuma_aks_get_ext_diag(uint64_t *acm_mask, uint32_t out_u32[8]) __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cam_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cam_cap_diag[12] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cam_rear_cap_diag[12] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cam_c5_diag[16] __attribute__((weak_import));
extern "C" uint64_t compressor_pool_size __attribute__((weak_import));
extern "C" uint32_t compressor_thrashing_threshold_per_10msecs __attribute__((weak_import));
extern "C" uint32_t compressor_thrashing_min_per_10msecs __attribute__((weak_import));
extern "C" unsigned int vm_page_free_target __attribute__((weak_import));
extern "C" unsigned int memorystatus_available_pages __attribute__((weak_import));
extern "C" unsigned int memorystatus_available_pages_critical __attribute__((weak_import));
extern "C" unsigned int vm_page_free_count __attribute__((weak_import));
extern "C" unsigned int vm_page_wire_count __attribute__((weak_import));
extern "C" unsigned int vm_page_active_count __attribute__((weak_import));
extern "C" unsigned int vm_page_inactive_count __attribute__((weak_import));
extern "C" unsigned int vm_page_internal_count __attribute__((weak_import));
extern "C" unsigned int vm_page_pageable_external_count __attribute__((weak_import));
extern "C" volatile uint32_t enuma_venus_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_venus_clk_diag[2] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_venus_media_diag[14] __attribute__((weak_import));
extern "C" char enuma_venus_fw_ver[64] __attribute__((weak_import));
extern "C" char enuma_venus_last_fault_str[160] __attribute__((weak_import));
extern "C" int enuma_venus_run_self_test(char *out_buf, int out_cap) __attribute__((weak_import));
extern "C" volatile uint32_t vt_paravirt_stage __attribute__((weak_import));
extern "C" volatile uint32_t vt_paravirt_opens __attribute__((weak_import));
extern "C" volatile uint32_t vt_paravirt_messages __attribute__((weak_import));
extern "C" volatile uint32_t vt_paravirt_sent __attribute__((weak_import));
extern "C" volatile uint32_t vt_paravirt_dropped __attribute__((weak_import));
extern "C" volatile uint32_t vt_paravirt_selectors[8] __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_sessions __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_frames_in __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_frames_out __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_errors __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_error_stage __attribute__((weak_import));
extern "C" volatile int32_t vt_host_error_value __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_direct __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_copies __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_zero_frames __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_frames_dropped __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_last_msg __attribute__((weak_import));
extern "C" volatile int32_t vt_host_last_dfrm_err __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_idle_closes __attribute__((weak_import));
extern "C" char vt_host_trace[8][112] __attribute__((weak_import));
extern "C" volatile uint32_t vt_host_trace_count __attribute__((weak_import));
extern "C" void enuma_sensors_get_telemetry(void *out) __attribute__((weak_import));
extern "C" const char *enuma_sensors_get_frpc_trace(void) __attribute__((weak_import));
extern "C" volatile uint32_t enuma_audio_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_audio_uc_diag[6] __attribute__((weak_import));
extern "C" uint32_t enuma_appsync_count __attribute__((weak_import));
extern "C" volatile uint32_t enuma_audio_otp_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_audio_halo_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_audio_hal_diag[6] __attribute__((weak_import));
extern "C" int enuma_audio_retry_lpass(void) __attribute__((weak_import));
extern "C" int enuma_audio_play_test_tone(uint32_t freq_hz, uint32_t duration_ms) __attribute__((weak_import));
extern "C" int enuma_audio_test_amp_power(int enable) __attribute__((weak_import));
extern "C" int enuma_audio_test_pcm_only(uint32_t freq_hz, uint32_t duration_ms, uint32_t *out_done) __attribute__((weak_import));
extern "C" int enuma_audio_mic_test(uint32_t dmic_idx, uint32_t duration_ms) __attribute__((weak_import));
extern volatile uint32_t enuma_audio_mic_diag[16] __attribute__((weak_import));
extern "C" void enuma_audio_get_pil_diag(uint32_t out_pil[4]) __attribute__((weak_import));
extern "C" void enuma_audio_get_spin_diag(uint32_t out_spin[6]) __attribute__((weak_import));
extern "C" void enuma_audio_get_apr_diag(uint32_t out_apr[6]) __attribute__((weak_import));
extern "C" void enuma_audio_get_glink_diag(uint32_t out_glink[11]) __attribute__((weak_import));
extern "C" char enuma_audio_adsp_crash[128] __attribute__((weak_import));
extern "C" void enuma_rtc_get_diag(struct enuma_rtc_diag_snap *out) __attribute__((weak_import));
extern "C" int enuma_rtc_set_utc(long new_secs) __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_coherent_diag __attribute__((weak_import));
extern "C" volatile uint8_t *enuma_gpu_mmio_base __attribute__((weak_import));
extern "C" size_t enuma_gpu_mmio_bytes __attribute__((weak_import));
extern "C" volatile uint32_t native_adreno_fence_wait[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_frame_dt_ring[256] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_frame_dt_idx __attribute__((weak_import));
extern "C" volatile uint32_t enuma_frame_dt_idle_gaps __attribute__((weak_import));
extern "C" volatile uint64_t enuma_frame_last_ns __attribute__((weak_import));
extern "C" volatile int native_staged_apps_stage __attribute__((weak_import));
extern "C" volatile int native_staged_apps_files __attribute__((weak_import));
extern "C" volatile int native_staged_apps_failed __attribute__((weak_import));
extern "C" volatile int native_staged_apps_error __attribute__((weak_import));
extern "C" int enuma_touch_inject_point(int x_px, int y_px, int down) __attribute__((weak_import));
extern "C" int enuma_buttons_inject_key(int key, int down) __attribute__((weak_import));
extern "C" int enuma_slpi_inject_orient(uint32_t orient) __attribute__((weak_import));
extern "C" int enuma_dpu_snapshot_get_pages(uint64_t *out_pas, uint32_t max_pages,
                                            uint32_t *out_count, uint32_t *out_w,
                                            uint32_t *out_h, uint32_t *out_stride) __attribute__((weak_import));
extern "C" int enuma_dpu_snapshot_get_ubwc_info(uint32_t *out_active,
                                                uint32_t *out_pixel_offset,
                                                uint32_t *out_pixel_pitch,
                                                uint32_t *out_flag_pitch,
                                                uint32_t *out_total_bytes) __attribute__((weak_import));
extern "C" unsigned armcpu_stats_row(unsigned index, char *row, unsigned size) __attribute__((weak_import));
extern "C" int armcpu_psci_idle_control(int set, int value) __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern "C" volatile uint32_t enuma_pwrctl_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_standby_diag[8] __attribute__((weak_import));
extern "C" int enuma_torch_set(int level) __attribute__((weak_import));
extern "C" int enuma_torch_probe_only(void) __attribute__((weak_import));
extern "C" volatile int32_t enuma_torch_stats[10] __attribute__((weak_import));
extern "C" volatile int32_t enuma_bt_diag[10] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bt_irq_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_audio_ipcc_diag[4] __attribute__((weak_import));
extern "C" volatile uint64_t enuma_bt_ext_diag[10] __attribute__((weak_import));
extern "C" IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *),
                                      void *context, uint32_t *out_rb, uint64_t *out_router) __attribute__((weak_import));
extern "C" volatile uint32_t enuma_usb_irq_diag[4] = {0u, 0u, 0u, 0u};
extern "C" volatile uint32_t native_vmm_hide_hits __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_mem_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cpumon_diag[2] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_prox_diag[5] __attribute__((weak_import));
extern "C" volatile uint32_t native_prox_hid_reports[4] __attribute__((weak_import));
extern "C" void sheng_display_standby_notify(bool standby) __attribute__((weak_import));
extern "C" uint64_t arm_vm_outside_base __attribute__((weak_import));
extern "C" uint64_t arm_vm_outside_end __attribute__((weak_import));
extern "C" struct msgbuf *msgbufp __attribute__((weak_import));
extern "C" errno_t VNOP_READDIR(vnode_t, struct uio *, int, int *, int *, vfs_context_t);

// Lock-free zero-allocation PM8150 PON SPMI pre-mapping handoff (defined in pe_init.c).
extern "C" {
struct enuma_panic_spmi_premap {
    volatile uint32_t *obs_page;   // single 4 KiB page containing OBSRVR[apid]
    volatile uint32_t *chnl_page;  // single 4 KiB page containing CHNLS[apid]
    uint32_t obs_off;              // byte offset of OBSRVR[apid] within obs_page (0..0xF80)
    uint16_t apid;                 // matched SPMI APID for PM8150 PON (PPID 0x008)
    uint8_t  reg_off;              // PON_SOFT_RB_SPARE (0x8F)
    uint8_t  magic_val;            // PON_REASON_BOOTLOADER (0x04 = 2 << 1)
    volatile uint32_t ready;       // published with __ATOMIC_RELEASE last
};
extern struct enuma_panic_spmi_premap enuma_panic_spmi_premap __attribute__((weak_import));

// Cold-path process crash/exit ring buffer (defined in bsd/kern/kern_exit.c).
struct enuma_crash_entry {
    uint64_t code;
    uint64_t pc;
    uint64_t lr;
    uint64_t bt[16];
    int32_t  pid;
    uint32_t rv;
    uint32_t sig;
    uint32_t ns;
    uint32_t uptime_s;
    uint32_t bt_count;
    uint32_t flags;
    uint32_t seq;
    char     comm[20];
    uint32_t _pad;
    char     msg[384];
};
static_assert(sizeof(struct enuma_crash_entry) == 592, "enuma_crash_entry size mismatch");
extern struct enuma_crash_entry enuma_crash_ring[8] __attribute__((weak_import));
extern volatile uint32_t enuma_crash_count __attribute__((weak_import));
extern volatile uint32_t enuma_gpu_diag2[6] __attribute__((weak_import));
extern volatile uint32_t enuma_gpu_diag3[6] __attribute__((weak_import));
extern volatile uint32_t native_adreno_table_switches[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_cp_aperture[4] __attribute__((weak_import));
extern volatile uint32_t native_adreno_recovery[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_recovery_fault[5] __attribute__((weak_import));
extern volatile uint32_t native_adreno_pool_state[12] __attribute__((weak_import));
extern volatile uint32_t native_adreno_pool_fallbacks[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_pool_views[5] __attribute__((weak_import));
extern volatile uint32_t enuma_adreno_lf_diag[3] __attribute__((weak_import));
extern volatile uint32_t native_adreno_method_stats[20][4] __attribute__((weak_import));
extern volatile uint64_t native_adreno_cache_stats[5] __attribute__((weak_import));
extern volatile uint64_t native_adreno_retire_unlocked[4] __attribute__((weak_import));
extern volatile uint64_t native_adreno_submit_us[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_job_time[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_bo_memory[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_bo_owners[24][4] __attribute__((weak_import));
extern volatile uint32_t native_adreno_bo_sizes[6][2] __attribute__((weak_import));
extern volatile uint32_t native_adreno_import_memory[4] __attribute__((weak_import));
extern volatile uint32_t native_adreno_import_owners[24][4] __attribute__((weak_import));
extern volatile uint64_t native_adreno_import_live[3 + 8 * 4] __attribute__((weak_import));
}

// Exported USB diagnostic counters: [0]=stage, [1]=gsnpsid, [2]=dsts, [3]=events, [4]=tx_bytes, [5]=rx_bytes
extern "C" volatile uint32_t enuma_usb_diag[6] = {0u, 0u, 0u, 0u, 0u, 0u};
extern "C" kern_return_t kernel_thread_start_priority(
    thread_continue_t continuation,
    void *parameter,
    integer_t priority,
    thread_t *new_thread) __attribute__((weak_import));
// Heartbeat bumped every main loop iteration (2ms) so EnumaPowerControl's APCS WDT can detect wedges.
extern "C" volatile uint32_t enuma_usb_cdc_hb = 0u;
extern "C" void enuma_wdog_disarm_for_reboot(void) __attribute__((weak_import));

// Cross-driver battery diagnostic snapshot for `COM4 batt`
struct enuma_batt_full_diag {
    uint32_t ext_connected;
    uint32_t raw_usbin;
    uint32_t pc_usb_host;
    uint32_t hotplug_unplug_cnt;
    uint32_t hotplug_plug_cnt;
    uint32_t apsd_rerun_cnt;
    uint32_t m_ok;
    uint32_t m_volt_mv;
    int32_t  m_curr_ma;
    uint32_t m_soc_pct;
    int32_t  m_temp_c;
    uint32_t s_ok;
    uint32_t s_volt_mv;
    int32_t  s_curr_ma;
    uint32_t s_soc_pct;
    int32_t  s_temp_c;
    uint32_t fg_fail_streak;
    uint32_t usbin_rt;
    uint32_t snk;
    uint32_t misc;
    uint32_t apsd_sts;
    uint32_t apsd_res;
    uint32_t chgr_sts;
    uint32_t icl_tgt_ma;
    uint32_t icl_rb_ma;
    uint32_t icl_ovrd_reg;
    uint32_t fcc_ma;
    uint32_t fv_mv;
    uint32_t pump_master_ready;
    uint32_t pump_slave_ready;
    uint32_t pdphy_enabled;
    uint32_t pps_valid;
    uint32_t aicl_cfg;
    uint32_t pc_icl_override_ma;
    int32_t  pd_apid;
    uint32_t pd_chnl_ok;
    int32_t  pd_disc_rc;
    uint32_t pd_tx_cnt;
    uint32_t pd_rx_cnt;
    uint32_t pd_irq_sts;
    uint32_t adapter_allow;
    uint32_t usbin_cmd_il;
    uint32_t usbin_opt1;
    uint32_t icl_settled_ma;
    int32_t  pd_last_rdo_rc;
    uint32_t pd_last_fail_stage;
    uint32_t pd_pe_state;
    uint32_t pd_rdo_fail_streak;
    uint32_t pd_9v_fail_streak;
    uint32_t pd_active_rdo;
    uint32_t pd_tx_err_sts;
    uint32_t pd_en_ctrl_rb;
    uint32_t usbin_irq_cnt;
    uint32_t pdphy_irq_cnt;
    int32_t  pump_bus_rc;
    int32_t  pump_master_rc;
    int32_t  pump_slave_rc;
    uint32_t pump_master_part;
    uint32_t pump_slave_part;
    uint32_t pump_master_en;
    uint32_t pump_slave_en;
    uint32_t pump_m_vbus_mv;
    uint32_t pump_m_ibus_ma;
    uint32_t pump_m_vbat_mv;
    int32_t  pump_m_ibat_ma;
    int32_t  pump_m_tdie_dc;
    uint32_t pump_m_flt_stat;
    uint32_t pump_m_flt_flag;
    uint32_t pump_s_vbus_mv;
    uint32_t pump_s_ibus_ma;
    uint32_t pump_s_vbat_mv;
    int32_t  pump_s_ibat_ma;
    int32_t  pump_s_tdie_dc;
    uint32_t pump_s_flt_stat;
    uint32_t pump_s_flt_flag;
    uint32_t uvdm_state;
    uint32_t uvdm_adapter_id;
    uint32_t uvdm_verified;
    uint32_t uvdm_attempts;
    int32_t  uvdm_last_rc;
    uint32_t pps_pump_mode;
};

extern "C" {
void enuma_battery_get_full_diag(struct enuma_batt_full_diag *out) __attribute__((weak_import));
extern volatile uint32_t enuma_pps_diag[4] __attribute__((weak_import));
extern volatile uint64_t enuma_last_touch_ns __attribute__((weak_import));
void enuma_cpufreq_kick(void) __attribute__((weak_import));
void enuma_gpu_dcvs_kick(void) __attribute__((weak_import));
}

static volatile uint32_t g_vbus_target = 1u;
static uint32_t g_vbus_applied = 1u;

#define ENUMA_IMEM_PHYS                0x146BF000ULL
#define ENUMA_IMEM_SIZE                0x00001000ULL
#define ENUMA_IMEM_RESTART_REASON_OFF  0x65Cu
#define ENUMA_IMEM_BOOTLOADER_MAGIC    0x77665500u
#define ENUMA_MPM_PSHOLD_PHYS          0x0C264000ULL
#define PSCI_0_2_FN_SYSTEM_RESET       0x84000009ULL

// SM8250 SPMI Arbiter v5 minimal-page discovery & PM8150 Gen2 PON (qcom,power-on@800, PPID 0x008).
#define ENUMA_SPMI_CORE_PHYS           0x0C440000ULL
#define ENUMA_SPMI_CORE_MAP_SIZE       0x00002000ULL  // 8 KiB
#define ENUMA_SPMI_CNFG_PHYS           0x0C40A000ULL
#define ENUMA_SPMI_CNFG_MAP_SIZE       0x00001000ULL  // 4 KiB
#define ENUMA_SPMI_OBSRVR_PHYS         0x0E600000ULL
#define ENUMA_SPMI_CHNLS_PHYS          0x0C600000ULL
#define ENUMA_SPMI_VERSION_V5          0x50000000u
#define ENUMA_SPMI_VERSION_V7          0x70000000u
#define ENUMA_SPMI_FEATURES_OFF        0x004u
#define ENUMA_SPMI_APID_MAP_OFF        0x900u
#define ENUMA_SPMI_CNFG_OWNER_OFF      0x700u
#define ENUMA_SPMI_APID_MAX            512u
#define ENUMA_SPMI_OBSRVR_STRIDE       0x80ULL
#define ENUMA_SPMI_CHNL_STRIDE         0x10000ULL
#define ENUMA_SPMI_OP_EXT_WRITEL       0u
#define ENUMA_SPMI_OP_EXT_READL        1u
#define ENUMA_PON_PPID                 0x008u         // pm8150@0 qcom,power-on@800 (SID=0, PID=0x08)
#define ENUMA_PON_TYPE_REG             0x04u
#define ENUMA_PON_SUBTYPE_REG          0x05u
#define ENUMA_PON_PERIPH_TYPE          0x01u
#define ENUMA_PON_GEN2_PRIMARY         0x04u
#define ENUMA_PON_GEN2_SECONDARY       0x05u
#define ENUMA_PON_SOFT_RB_SPARE        0x8Fu
#define ENUMA_PON_REASON_MASK          0xFEu
#define ENUMA_PON_REASON_BOOTLOADER    0x04u          // (2 << 1)

namespace {

struct UsbMmio {
    IOMemoryDescriptor *desc;
    IOMemoryMap *map;
    volatile uint8_t *base;
    size_t bytes;

    bool init(uint64_t phys, size_t size) {
        desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(phys), size, kIODirectionInOut);
        if (!desc) return false;
        map = desc->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        if (!map) {
            desc->release();
            desc = nullptr;
            return false;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        bytes = size;
        return base != nullptr;
    }

    void release() {
        if (map) { map->release(); map = nullptr; }
        if (desc) { desc->release(); desc = nullptr; }
        base = nullptr;
        bytes = 0u;
    }
};

struct UsbCdcContext {
    UsbMmio dwc3;
    UsbMmio qscratch;
    UsbMmio hsphy;
    UsbMmio smmu;
    struct sm8250_dwc3 dev;
    char cmd_buf[512];
    size_t cmd_len;
    char tx_ring[4096];
    size_t tx_head;
    size_t tx_tail;
    volatile uint32_t reboot_action; // 0=none, 1=reboot, 2=fastboot
    vnode_t fw_vp;
    off_t fw_off;
};

static UsbCdcContext g_ctx;

static uint32_t usb_mmio_rd32(void *ctx, enum sm8250_dwc3_space sp, uint32_t off)
{
    auto *c = static_cast<UsbCdcContext *>(ctx);
    const UsbMmio *m = (sp == SM8250_DWC3_SPACE_DWC3) ? &c->dwc3 :
                       (sp == SM8250_DWC3_SPACE_QSCRATCH) ? &c->qscratch :
                       (sp == SM8250_DWC3_SPACE_HSPHY) ? &c->hsphy : &c->smmu;
    if (!m->base || off + 4u > m->bytes)
        return 0u;
    return *reinterpret_cast<volatile uint32_t *>(m->base + off);
}

static void usb_mmio_wr32(void *ctx, enum sm8250_dwc3_space sp, uint32_t off, uint32_t val)
{
    auto *c = static_cast<UsbCdcContext *>(ctx);
    const UsbMmio *m = (sp == SM8250_DWC3_SPACE_DWC3) ? &c->dwc3 :
                       (sp == SM8250_DWC3_SPACE_QSCRATCH) ? &c->qscratch :
                       (sp == SM8250_DWC3_SPACE_HSPHY) ? &c->hsphy : &c->smmu;
    if (!m->base || off + 4u > m->bytes)
        return;
    *reinterpret_cast<volatile uint32_t *>(m->base + off) = val;
}

static void usb_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static void usb_mb(void *)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static void usb_dma_clean(void *, void *addr, size_t len)
{
    if (!addr || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + len + 63u) & ~static_cast<uintptr_t>(63u);
    for (uintptr_t p = start; p < end; p += 64u)
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static void usb_dma_inv(void *, void *addr, size_t len)
{
    if (!addr || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + len + 63u) & ~static_cast<uintptr_t>(63u);
    for (uintptr_t p = start; p < end; p += 64u)
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static int usb_dma_alloc(void *, size_t size, struct sm8250_dwc3_dma_buf *out)
{
    size_t alloc_sz = (size < 4096u) ? 4096u : ((size + 4095u) & ~static_cast<size_t>(4095u));
    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        alloc_sz,
        0xFFFFFFFFULL);
    if (!desc) return -1;
    if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        desc->release();
        return -1;
    }
    IOByteCount seg_len = 0;
    uint64_t pa = static_cast<uint64_t>(desc->getPhysicalSegment(0, &seg_len, kIOMemoryMapperNone));
    void *va = desc->getBytesNoCopy();
    if (!va || !pa || seg_len < size) {
        desc->complete();
        desc->release();
        return -1;
    }
    memset(va, 0, alloc_sz);
    usb_dma_inv(nullptr, va, alloc_sz);
    out->cpu = va;
    out->dma = pa;
    out->size = alloc_sz;
    out->handle = desc;
    out->map_handle = nullptr;
    return 0;
}

static void usb_dma_free(void *, struct sm8250_dwc3_dma_buf *buf)
{
    if (buf->map_handle)
        static_cast<IOMemoryMap *>(buf->map_handle)->release();
    if (buf->handle) {
        auto *desc = static_cast<IOBufferMemoryDescriptor *>(buf->handle);
        desc->complete();
        desc->release();
    }
}

static void tx_enqueue(UsbCdcContext *c, const char *s, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        size_t next = (c->tx_head + 1u) % sizeof(c->tx_ring);
        if (next == c->tx_tail)
            break;
        c->tx_ring[c->tx_head] = s[i];
        c->tx_head = next;
    }
}

static void tx_enqueue_str(UsbCdcContext *c, const char *s)
{
    tx_enqueue(c, s, strlen(s));
}

static void tx_flush_step(UsbCdcContext *c)
{
    if (!c->dev.configuration || c->dev.bulk_in_active)
        return;
    if (c->tx_tail == c->tx_head)
        return;
    uint8_t pkt[SM8250_DWC3_BULK_BUF_SIZE];
    size_t n = 0u;
    while (n < sizeof(pkt) && c->tx_tail != c->tx_head) {
        pkt[n++] = static_cast<uint8_t>(c->tx_ring[c->tx_tail]);
        c->tx_tail = (c->tx_tail + 1u) % sizeof(c->tx_ring);
    }
    if (n > 0u)
        (void)sm8250_dwc3_bulk_tx(&c->dev, pkt, n);
}

static inline uint64_t usb_now_ns(void)
{
    uint64_t ticks = 0ULL, ns = 0ULL;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    return ns;
}

static int tx_wait_bulk_in_idle(UsbCdcContext *c, uint32_t timeout_ms)
{
    const uint64_t deadline = usb_now_ns() + static_cast<uint64_t>(timeout_ms) * 1000000ULL;
    uint32_t spins = 0u;
    while (c->dev.configuration && c->dev.bulk_in_active) {
        (void)sm8250_dwc3_poll(&c->dev);
        if (!c->dev.configuration)
            return -1;
        if (!c->dev.bulk_in_active)
            return 0;
        if (usb_now_ns() >= deadline)
            return -1;
        if (spins < 200u) {
            ++spins;
            IODelay(50u);
        } else {
            IOSleep(1u);
        }
    }
    return c->dev.configuration ? 0 : -1;
}

// Reliable blocking bulk-IN writer: flushes tx_ring first, then streams buf in
// SM8250_DWC3_BULK_BUF_SIZE chunks with a bounded ~3s per-chunk timeout.
static int tx_write_all(UsbCdcContext *c, const uint8_t *buf, size_t len)
{
    if (!c || !c->dev.configuration)
        return -1;
    // Drain any buffered tx_ring bytes first.
    while (c->tx_tail != c->tx_head) {
        if (tx_wait_bulk_in_idle(c, 3000u) != 0)
            return -1;
        tx_flush_step(c);
        __atomic_fetch_add(&enuma_usb_cdc_hb, 1u, __ATOMIC_RELAXED);
    }
    if (tx_wait_bulk_in_idle(c, 3000u) != 0)
        return -1;

    size_t off = 0u;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > SM8250_DWC3_BULK_BUF_SIZE)
            chunk = SM8250_DWC3_BULK_BUF_SIZE;
        if (sm8250_dwc3_bulk_tx(&c->dev, buf + off, chunk) != SM8250_DWC3_OK)
            return -1;
        if (tx_wait_bulk_in_idle(c, 3000u) != 0)
            return -1;
        off += chunk;
        if (len > 4096u && off < len && (off % 8192u) == 0u)
            IOSleep(1u);
        __atomic_fetch_add(&enuma_usb_cdc_hb, 1u, __ATOMIC_RELAXED);
    }
    return 0;
}

static int tx_write_str(UsbCdcContext *c, const char *s)
{
    return tx_write_all(c, reinterpret_cast<const uint8_t *>(s), strlen(s));
}

static IOMemoryDescriptor *g_panic_spmi_obs_desc = nullptr;
static IOMemoryMap        *g_panic_spmi_obs_map = nullptr;
static IOMemoryDescriptor *g_panic_spmi_chnl_desc = nullptr;
static IOMemoryMap        *g_panic_spmi_chnl_map = nullptr;

static bool spmi_obs_read8(volatile uint32_t *obs_page, uint32_t obs_off, uint8_t reg, uint8_t *out)
{
    if (!obs_page || !out || obs_off > 0xF80u || (obs_off & 0x3u) != 0u)
        return false;
    volatile uint32_t *ob = obs_page + (obs_off / 4u);
    ob[0] = (ENUMA_SPMI_OP_EXT_READL << 27) | (static_cast<uint32_t>(reg) << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0u; i < 200u; ++i) {
        const uint32_t st = ob[2];
        if (st & 1u) {
            if (st & 0x0Eu)
                return false;
            *out = static_cast<uint8_t>(ob[6] & 0xFFu);
            return true;
        }
        IODelay(5u);
    }
    return false;
}

static bool spmi_chnl_write8(volatile uint32_t *chnl_page, uint8_t reg, uint8_t val)
{
    if (!chnl_page)
        return false;
    chnl_page[4] = static_cast<uint32_t>(val);
    __asm__ volatile("dsb sy" ::: "memory");
    chnl_page[0] = (ENUMA_SPMI_OP_EXT_WRITEL << 27) | (static_cast<uint32_t>(reg) << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0u; i < 200u; ++i) {
        const uint32_t st = chnl_page[2];
        if (st & 1u)
            return (st & 0x0Eu) == 0u;
        IODelay(5u);
    }
    return false;
}

static void init_panic_spmi_premap()
{
    if (!(&enuma_panic_spmi_premap))
        return;
    if (__atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE) == 1u)
        return;

    // Minimal discovery: map CORE (8 KiB) + CNFG (4 KiB), find PM8150 PON (PPID 0x008, EE0), then unmap both.
    IOMemoryDescriptor *coreDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CORE_PHYS, ENUMA_SPMI_CORE_MAP_SIZE, kIODirectionInOut);
    IOMemoryMap *coreMap = coreDesc ? coreDesc->map(kIOMapInhibitCache) : nullptr;
    IOMemoryDescriptor *cnfgDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CNFG_PHYS, ENUMA_SPMI_CNFG_MAP_SIZE, kIODirectionInOut);
    IOMemoryMap *cnfgMap = cnfgDesc ? cnfgDesc->map(kIOMapInhibitCache) : nullptr;

    int found = -1;
    bool found_ee0 = false;
    if (coreMap && cnfgMap) {
        auto *core = reinterpret_cast<volatile uint32_t *>(coreMap->getVirtualAddress());
        auto *cnfg = reinterpret_cast<volatile uint32_t *>(cnfgMap->getVirtualAddress());
        const uint32_t ver = core[0];
        uint32_t max_apids = core[ENUMA_SPMI_FEATURES_OFF / 4u] & 0x7FFu;
        if (max_apids > ENUMA_SPMI_APID_MAX)
            max_apids = ENUMA_SPMI_APID_MAX;
        if (ver >= ENUMA_SPMI_VERSION_V5 && ver < ENUMA_SPMI_VERSION_V7) {
            for (uint32_t apid = 0u; apid < max_apids; ++apid) {
                const uint32_t map = core[(ENUMA_SPMI_APID_MAP_OFF / 4u) + apid];
                if (map == 0u || ((map >> 8) & 0xFFFu) != ENUMA_PON_PPID)
                    continue;
                const bool ee0 = (cnfg[(ENUMA_SPMI_CNFG_OWNER_OFF / 4u) + apid] & 0x7u) == 0u;
                if (found < 0 || ee0) {
                    found = static_cast<int>(apid);
                    found_ee0 = ee0;
                }
            }
        }
    }

    if (cnfgMap) cnfgMap->release();
    if (cnfgDesc) cnfgDesc->release();
    if (coreMap) coreMap->release();
    if (coreDesc) coreDesc->release();

    if (found < 0 || !found_ee0)
        return;

    // Persistent mapping: ONLY 1 observer 4 KiB page + 1 channel 4 KiB page (total 8 KiB).
    const uint64_t obs_phys = ENUMA_SPMI_OBSRVR_PHYS + static_cast<uint64_t>(found) * ENUMA_SPMI_OBSRVR_STRIDE;
    const uint64_t obs_page_phys = obs_phys & ~0xFFFULL;
    const uint32_t obs_off = static_cast<uint32_t>(obs_phys & 0xFFFULL);
    const uint64_t chnl_phys = ENUMA_SPMI_CHNLS_PHYS + static_cast<uint64_t>(found) * ENUMA_SPMI_CHNL_STRIDE;

    IOMemoryDescriptor *obsDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(obs_page_phys), 0x1000u, kIODirectionInOut);
    IOMemoryMap *obsMap = obsDesc ? obsDesc->map(kIOMapInhibitCache) : nullptr;
    IOMemoryDescriptor *chnlDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(chnl_phys), 0x1000u, kIODirectionInOut);
    IOMemoryMap *chnlMap = chnlDesc ? chnlDesc->map(kIOMapInhibitCache) : nullptr;

    if (!obsMap || !chnlMap) {
        if (chnlMap) chnlMap->release();
        if (chnlDesc) chnlDesc->release();
        if (obsMap) obsMap->release();
        if (obsDesc) obsDesc->release();
        return;
    }

    auto *obs_va = reinterpret_cast<volatile uint32_t *>(obsMap->getVirtualAddress());
    auto *chnl_va = reinterpret_cast<volatile uint32_t *>(chnlMap->getVirtualAddress());

    // Verify Gen2 PON peripheral identity before publishing.
    uint8_t ptype = 0u, psub = 0u;
    bool pon_id_ok = false;
    {
        EnumaSpmiLock bus_lk;
        pon_id_ok = spmi_obs_read8(obs_va, obs_off, ENUMA_PON_TYPE_REG, &ptype) &&
                    spmi_obs_read8(obs_va, obs_off, ENUMA_PON_SUBTYPE_REG, &psub) &&
                    ptype == ENUMA_PON_PERIPH_TYPE &&
                    (psub == ENUMA_PON_GEN2_PRIMARY || psub == ENUMA_PON_GEN2_SECONDARY);
    }
    if (!pon_id_ok) {
        chnlMap->release();
        chnlDesc->release();
        obsMap->release();
        obsDesc->release();
        return;
    }

    g_panic_spmi_obs_desc = obsDesc;
    g_panic_spmi_obs_map = obsMap;
    g_panic_spmi_chnl_desc = chnlDesc;
    g_panic_spmi_chnl_map = chnlMap;

    enuma_panic_spmi_premap.obs_page = obs_va;
    enuma_panic_spmi_premap.chnl_page = chnl_va;
    enuma_panic_spmi_premap.obs_off = obs_off;
    enuma_panic_spmi_premap.apid = static_cast<uint16_t>(found);
    enuma_panic_spmi_premap.reg_off = ENUMA_PON_SOFT_RB_SPARE;
    enuma_panic_spmi_premap.magic_val = ENUMA_PON_REASON_BOOTLOADER;
    __atomic_store_n(&enuma_panic_spmi_premap.ready, 1u, __ATOMIC_RELEASE);

    // Clear any stale BOOTLOADER reboot reason left in PM8150 PON_SOFT_RB_SPARE or QCOM IMEM
    // by a prior !!!FB / reboot-fastboot so subsequent normal reboots never bounce back to fastboot.
    // Clear stale PON_SOFT_RB_SPARE reason under shared SPMI bus lock.
    uint8_t pon_cur = 0u;
    {
        EnumaSpmiLock bus_lk;
        if (spmi_obs_read8(obs_va, obs_off, ENUMA_PON_SOFT_RB_SPARE, &pon_cur) &&
            (pon_cur & ENUMA_PON_REASON_MASK) != 0u) {
            const uint8_t pon_clr = static_cast<uint8_t>(pon_cur & static_cast<uint8_t>(~ENUMA_PON_REASON_MASK));
            (void)spmi_chnl_write8(chnl_va, ENUMA_PON_SOFT_RB_SPARE, pon_clr);
            printf("enuma usb: cleared stale PON_SOFT_RB_SPARE 0x%02x -> 0x%02x\n", pon_cur, pon_clr);
        }
    }
    UsbMmio imem = {};
    if (imem.init(ENUMA_IMEM_PHYS, ENUMA_IMEM_SIZE)) {
        auto *rr = reinterpret_cast<volatile uint32_t *>(imem.base + ENUMA_IMEM_RESTART_REASON_OFF);
        const uint32_t prev_rr = *rr;
        if (prev_rr == ENUMA_IMEM_BOOTLOADER_MAGIC) {
            *rr = 0u;
            __asm__ volatile("dsb sy" ::: "memory");
            printf("enuma usb: cleared stale IMEM restart_reason 0x%08x -> 0x0\n", prev_rr);
        }
        imem.release();
    }
}

static UsbMmio g_lasthang_mmio = {};
static struct enuma_lasthang_record g_prev_hang = {};
static bool g_prev_hang_valid = false;
static struct enuma_lasthang_record g_cap_hang = {};
static struct enuma_cpu_trace_slot g_prev_cpu_trace[ENUMA_CPU_TRACE_SLOTS] = {};
static uint32_t g_prev_cpu_trace_valid = 0u;

// Disjoint 64 KiB UEFI previous-boot console tail snapshot (0xB03F0000, written by RamoopsLogLib RamLogReset()).
#define ENUMA_PREV_UEFI_PHYS   UINT64_C(0xB03F0000)
#define ENUMA_PREV_UEFI_SIZE   0x10000u
#define ENUMA_PREV_UEFI_HDR_V1 16u
#define ENUMA_PREV_UEFI_HDR_V2 24u
#define ENUMA_PREV_UEFI_CAP    (ENUMA_PREV_UEFI_SIZE - ENUMA_PREV_UEFI_HDR_V1)
#define ENUMA_PREV_UEFI_MAGIC  UINT32_C(0x474F4C55) /* "ULOG" */
#define ENUMA_PREV_UEFI_VER_V1 1u
#define ENUMA_PREV_UEFI_VER_V2 2u
static uint8_t g_prev_uefi_buf[ENUMA_PREV_UEFI_CAP];
static uint32_t g_prev_uefi_ver = 0u;
static uint32_t g_prev_uefi_len = 0u;
static uint32_t g_prev_uefi_crc = 0u;
static uint32_t g_prev_uefi_gen = 0u;
static uint32_t g_prev_uefi_cause = 0u;
static bool g_prev_uefi_valid = false;

static void init_prev_uefi_log(void)
{
    UsbMmio m = {};
    if (!m.init(ENUMA_PREV_UEFI_PHYS, ENUMA_PREV_UEFI_SIZE))
        return;
    const uint32_t magic = *reinterpret_cast<const volatile uint32_t *>(m.base + 0);
    const uint32_t ver   = *reinterpret_cast<const volatile uint32_t *>(m.base + 4);
    const uint32_t len   = *reinterpret_cast<const volatile uint32_t *>(m.base + 8);
    const uint32_t crc   = *reinterpret_cast<const volatile uint32_t *>(m.base + 12);
    if (magic == ENUMA_PREV_UEFI_MAGIC &&
        (ver == ENUMA_PREV_UEFI_VER_V1 || ver == ENUMA_PREV_UEFI_VER_V2)) {
        const uint32_t hdr = (ver == ENUMA_PREV_UEFI_VER_V2) ? ENUMA_PREV_UEFI_HDR_V2 : ENUMA_PREV_UEFI_HDR_V1;
        const uint32_t cap = ENUMA_PREV_UEFI_SIZE - hdr;
        if (len > 0u && len <= cap) {
            const volatile uint8_t *src = m.base + hdr;
            for (uint32_t i = 0u; i < len; ++i)
                g_prev_uefi_buf[i] = src[i];
            const uint32_t got = enuma_lasthang_crc32_bytes(g_prev_uefi_buf, len);
            if (got == crc) {
                g_prev_uefi_ver = ver;
                g_prev_uefi_len = len;
                g_prev_uefi_crc = crc;
                if (ver == ENUMA_PREV_UEFI_VER_V2) {
                    g_prev_uefi_gen   = *reinterpret_cast<const volatile uint32_t *>(m.base + 16);
                    g_prev_uefi_cause = *reinterpret_cast<const volatile uint32_t *>(m.base + 20);
                } else {
                    g_prev_uefi_gen = 0u;
                    g_prev_uefi_cause = 0u;
                }
                g_prev_uefi_valid = true;
            }
        }
    }
    m.release();
}

extern "C" uint8_t armcpu_prev_cpu_trace[1024];
extern "C" volatile uint32_t armcpu_prev_cpu_trace_ready;
extern "C" char enuma_panic_str[512];
extern "C" uint32_t enuma_panic_cpu;
extern "C" uint64_t enuma_panic_caller;
extern "C" uint32_t enuma_panic_str_valid;
extern "C" int64_t enuma_cntvoff_delta[8];

static void init_lasthang_ramoops(void)
{
    if (!g_lasthang_mmio.init(ENUMA_LASTHANG_PHYS, ENUMA_LASTHANG_SIZE))
        return;
    // Copy directly into static g_prev_hang (NEVER put 16 KiB struct on 16 KiB XNU kernel stack!).
    const volatile uint8_t *src = g_lasthang_mmio.base;
    uint8_t *dst = reinterpret_cast<uint8_t *>(&g_prev_hang);
    for (size_t i = 0; i < sizeof(g_prev_hang); ++i)
        dst[i] = src[i];
    if (enuma_lasthang_verify(&g_prev_hang)) {
        g_prev_hang_valid = true;
        // Clear DRAM magic and flush to PoC so subsequent clean boots do not replay stale snapshots.
        *reinterpret_cast<volatile uint32_t *>(g_lasthang_mmio.base) = 0u;
        enuma_lasthang_flush_poc(g_lasthang_mmio.base, 64u);
    } else {
        memset(&g_prev_hang, 0, sizeof(g_prev_hang));
        g_prev_hang_valid = false;
    }
    // Preserve previous boot's lockless per-CPU PC/LR trace snapshotted by ArmCpu::mapGic()
    // before it zeroed 0xB03EF000 (no cache-attribute alias with 0xB03E0000..0xB03EEFFF).
    g_prev_cpu_trace_valid = 0u;
    if (__atomic_load_n(&armcpu_prev_cpu_trace_ready, __ATOMIC_ACQUIRE) == 1u) {
        memcpy(g_prev_cpu_trace, armcpu_prev_cpu_trace, sizeof(g_prev_cpu_trace));
        for (unsigned c = 0u; c < ENUMA_CPU_TRACE_SLOTS; ++c) {
            if (g_prev_cpu_trace[c].magic == ENUMA_CPU_TRACE_MAGIC) {
                g_prev_cpu_trace_valid |= (1u << c);
            }
        }
    }
}

extern "C" void enuma_lasthang_capture_lockless(uint32_t reason)
{
    if (!g_lasthang_mmio.base || g_lasthang_mmio.bytes < sizeof(struct enuma_lasthang_record))
        return;
    struct enuma_lasthang_record *r = &g_cap_hang;
    memset(r, 0, sizeof(*r));
    uint64_t ticks = 0ULL, ns = 0ULL;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    r->uptime_ns = ns;
#if defined(__aarch64__)
    uint64_t mpidr = 0ULL, pc = 0ULL, lr = 0ULL, sp = 0ULL;
    __asm__ volatile(
        "mrs %0, mpidr_el1\n"
        "adr %1, .\n"
        "mov %2, x30\n"
        "mov %3, sp\n"
        : "=r"(mpidr), "=r"(pc), "=r"(lr), "=r"(sp));
    r->cpu_id = mpidr & 0xFFFFFFULL;
    r->pc = pc;
    r->lr = lr;
    r->sp = sp;
#endif
    // Lockless direct GPU MMIO snapshot only for non-panic/non-WDT paths (avoids SError if GX is IFPC/sleep-collapsed).
    const bool allow_gpu_mmio =
        (reason != ENUMA_LH_REASON_REBOOT &&
         reason != ENUMA_LH_REASON_REBOOT_FASTBOOT &&
         reason != ENUMA_LH_REASON_WDT_HANG &&
         reason != ENUMA_LH_REASON_PANIC);
    volatile uint8_t *gm = (&enuma_gpu_mmio_base)
        ? __atomic_load_n(&enuma_gpu_mmio_base, __ATOMIC_ACQUIRE) : nullptr;
    const size_t gm_sz = (&enuma_gpu_mmio_bytes)
        ? __atomic_load_n(&enuma_gpu_mmio_bytes, __ATOMIC_RELAXED) : 0u;
    if (allow_gpu_mmio && gm && gm_sz >= (0x0945u * 4u)) {
        auto rd = [gm](uint32_t reg) -> uint32_t {
            return *reinterpret_cast<volatile uint32_t *>(gm + reg * 4u);
        };
        r->hw_valid   = 1u;
        r->hw_rbbm    = rd(0x0210u);
        r->hw_rptr    = rd(0x0806u);
        r->hw_wptr    = rd(0x0807u);
        r->hw_ib1_lo  = rd(0x0928u);
        r->hw_ib1_hi  = rd(0x0929u);
        r->hw_ib1_init= rd(0x0943u);
        r->hw_ib1_rem = rd(0x092au);
        r->hw_ib2_lo  = rd(0x092bu);
        r->hw_ib2_hi  = rd(0x092cu);
        r->hw_ib2_init= rd(0x0944u);
        r->hw_ib2_rem = rd(0x092du);
        r->hw_cp_flt  = rd(0x0821u);
        r->hw_cp_ist  = rd(0x0823u);
        r->hw_cp_prot = rd(0x0824u);
        *reinterpret_cast<volatile uint32_t *>(gm + 0x0908u * 4u) = 1u;
        __asm__ volatile("dsb sy" ::: "memory");
        r->hw_sqe_op  = rd(0x0909u);
    }
    if (&enuma_gpu_diag2) {
        for (unsigned i = 0; i < 6u; ++i) r->gpu_diag2[i] = enuma_gpu_diag2[i];
    }
    if (&enuma_gpu_diag3) {
        for (unsigned i = 0; i < 6u; ++i) r->gpu_diag3[i] = enuma_gpu_diag3[i];
    }
    if (&native_adreno_recovery) {
        for (unsigned i = 0; i < 4u; ++i) r->gpu_rec[i] = native_adreno_recovery[i];
    }
    if (&native_adreno_recovery_fault) {
        for (unsigned i = 0; i < 5u; ++i) r->gpu_fault[i] = native_adreno_recovery_fault[i];
    }
    if (&native_adreno_method_stats) {
        r->gpu_meth[0] = native_adreno_method_stats[5][0];
        r->gpu_meth[1] = native_adreno_method_stats[19][0];
        r->gpu_meth[2] = native_adreno_method_stats[6][0];
        r->gpu_meth[3] = native_adreno_method_stats[8][0];
        r->gpu_meth[4] = native_adreno_method_stats[4][0];
    }
    if (&native_adreno_fence_wait) {
        for (unsigned i = 0; i < 8u; ++i) r->gpu_fence[i] = native_adreno_fence_wait[i];
    }
    if (&native_legacy_direct) r->fps_flips = native_legacy_direct[0];
    if (&native_legacy_swapstat) r->fps_dir9 = native_legacy_swapstat[9];
    if (&native_gpu_dcvs) {
        r->gpu_lvl = native_gpu_dcvs[1];
        r->gpu_busy = native_gpu_dcvs[2];
    }
    if (&enuma_gpu_coherent_diag) r->coh_diag = enuma_gpu_coherent_diag;
    if (&enuma_cpufreq_mhz) {
        for (unsigned i = 0; i < 4u; ++i) r->cpu_freq[i] = enuma_cpufreq_mhz[i];
    }
    // Formatted panic message captured directly in panic_trap_to_debugger (works even with gPanicBase==0).
    if (__atomic_load_n(&enuma_panic_str_valid, __ATOMIC_ACQUIRE) != 0u) {
        r->panic_str_valid = 1u;
        r->panic_cpu = enuma_panic_cpu;
        r->panic_caller = enuma_panic_caller;
        for (size_t i = 0; i < sizeof(r->panic_str) - 1u; ++i) {
            r->panic_str[i] = enuma_panic_str[i];
            if (r->panic_str[i] == '\0') break;
        }
        r->panic_str[sizeof(r->panic_str) - 1u] = '\0';
    }
    // Lockless last 16 KiB klog tail from msgbufp ring (never acquires bsd_log_lock).
    struct msgbuf *mb = (&msgbufp) ? msgbufp : nullptr;
    if (mb && mb->msg_magic == MSG_MAGIC && mb->msg_size > 0 && mb->msg_bufc) {
        r->klog_len = enuma_lasthang_copy_klog_tail(
            mb->msg_bufc, static_cast<uint32_t>(mb->msg_size),
            static_cast<uint32_t>(mb->msg_bufx), r->klog, ENUMA_LASTHANG_KLOG_CAP);
    }
    enuma_lasthang_seal(r, reason);
    volatile uint8_t *dst = g_lasthang_mmio.base;
    const uint8_t *src = reinterpret_cast<const uint8_t *>(r);
    for (size_t i = 0; i < sizeof(*r); ++i)
        dst[i] = src[i];
    enuma_lasthang_flush_poc(dst, sizeof(*r));
}

static void handle_lasthang_cpu_trace(UsbCdcContext *c)
{
    char line[256];
    if (g_prev_cpu_trace_valid == 0u) {
        (void)tx_write_str(c, "LH_CPU none\r\n");
        return;
    }
    for (unsigned i = 0u; i < ENUMA_CPU_TRACE_SLOTS; ++i) {
        if ((g_prev_cpu_trace_valid & (1u << i)) == 0u) continue;
        const struct enuma_cpu_trace_slot *s = &g_prev_cpu_trace[i];
        snprintf(line, sizeof(line),
                 "LH_CPU[%u] seq=%u stg=%u irq=%u tgt=%u pc=0x%llx lr=0x%llx sp=0x%llx thr=0x%llx sgi=%u tmr=%u sent=%u mpidr=0x%x cnt=0x%llx\r\n",
                 s->cpu, s->seq, s->stage, s->irq_id, s->target,
                 static_cast<unsigned long long>(s->pc),
                 static_cast<unsigned long long>(s->lr),
                 static_cast<unsigned long long>(s->sp),
                 static_cast<unsigned long long>(s->thread),
                 s->sgi_cnt, s->timer_cnt, s->sent_cnt, s->mpidr,
                 static_cast<unsigned long long>(s->cntvct));
        (void)tx_write_str(c, line);
    }
}

static void handle_uefi_log_cmd(UsbCdcContext *c)
{
    if (!g_prev_uefi_valid || g_prev_uefi_len == 0u) {
        (void)tx_write_str(c, "UEFI_LOG none\r\n");
        (void)tx_write_str(c, "=== END UEFI_LOG ===\r\n");
        return;
    }
    char hdr[128];
    snprintf(hdr, sizeof(hdr), "UEFI_LOG magic=ULOG ver=%u gen=%u cause=%u len=%u crc=0x%08x\r\n",
             g_prev_uefi_ver, g_prev_uefi_gen, g_prev_uefi_cause, g_prev_uefi_len, g_prev_uefi_crc);
    (void)tx_write_str(c, hdr);
    const uint32_t chunk = 512u;
    for (uint32_t off = 0u; off < g_prev_uefi_len; off += chunk) {
        const uint32_t n = (g_prev_uefi_len - off < chunk) ? (g_prev_uefi_len - off) : chunk;
        char seg[513];
        memcpy(seg, g_prev_uefi_buf + off, n);
        seg[n] = '\0';
        (void)tx_write_str(c, seg);
    }
    (void)tx_write_str(c, "\r\n=== END UEFI_LOG ===\r\n");
}

static void handle_lasthang_cmd(UsbCdcContext *c, bool with_klog)
{
    if (!g_prev_hang_valid) {
        (void)tx_write_str(c, "LAST_HANG none\r\n");
        handle_lasthang_cpu_trace(c);
        (void)tx_write_str(c, "=== END LAST_HANG ===\r\n");
        return;
    }
    const struct enuma_lasthang_record *r = &g_prev_hang;
    char line[600];
    snprintf(line, sizeof(line),
             "LAST_HANG reason=%s up=%llu.%03llus cpu=0x%llx pc=0x%llx lr=0x%llx sp=0x%llx klog=%uB\r\n",
             enuma_lasthang_reason_str(r->reason),
             static_cast<unsigned long long>(r->uptime_ns / 1000000000ULL),
             static_cast<unsigned long long>((r->uptime_ns / 1000000ULL) % 1000ULL),
             static_cast<unsigned long long>(r->cpu_id),
             static_cast<unsigned long long>(r->pc),
             static_cast<unsigned long long>(r->lr),
             static_cast<unsigned long long>(r->sp),
             r->klog_len);
    (void)tx_write_str(c, line);
    if (r->hw_valid) {
        const uint64_t ib1 = (static_cast<uint64_t>(r->hw_ib1_hi) << 32) | r->hw_ib1_lo;
        const uint64_t ib2 = (static_cast<uint64_t>(r->hw_ib2_hi) << 32) | r->hw_ib2_lo;
        const uint32_t p1 = (r->hw_ib1_init >= r->hw_ib1_rem) ? (r->hw_ib1_init - r->hw_ib1_rem) : 0u;
        const uint32_t p2 = (r->hw_ib2_init >= r->hw_ib2_rem) ? (r->hw_ib2_init - r->hw_ib2_rem) : 0u;
        snprintf(line, sizeof(line),
                 "LH_GPU_HW rbbm=0x%x rptr=0x%x wptr=0x%x ib1=0x%llx(%u/%u rem=%u) ib2=0x%llx(%u/%u rem=%u) flt=0x%x ist=0x%x prot=0x%x sqe=0x%x\r\n",
                 r->hw_rbbm, r->hw_rptr, r->hw_wptr,
                 static_cast<unsigned long long>(ib1), p1, r->hw_ib1_init, r->hw_ib1_rem,
                 static_cast<unsigned long long>(ib2), p2, r->hw_ib2_init, r->hw_ib2_rem,
                 r->hw_cp_flt, r->hw_cp_ist, r->hw_cp_prot, r->hw_sqe_op);
        (void)tx_write_str(c, line);
    }
    snprintf(line, sizeof(line),
             "LH_GPU_REC n=%u ok=%u fail=%u last=%u | fault=0x%x,0x%x,0x%x,0x%x,0x%x | sub19=%u wait6=%u stat8=%u gen20=%u\r\n",
             r->gpu_rec[0], r->gpu_rec[1], r->gpu_rec[2], r->gpu_rec[3],
             r->gpu_fault[0], r->gpu_fault[1], r->gpu_fault[2], r->gpu_fault[3], r->gpu_fault[4],
             r->gpu_meth[1], r->gpu_meth[2], r->gpu_meth[3], r->gpu_meth[4]);
    (void)tx_write_str(c, line);
    snprintf(line, sizeof(line),
             "LH_STATE flips=%u dir9=%u lvl=%u busy=%u%% coh=0x%x | CPU=%u/%u/%u L3=%u | FENCE=%u,%u,%u,%u,%u,%u,%u,%u\r\n",
             r->fps_flips, r->fps_dir9, r->gpu_lvl, r->gpu_busy, r->coh_diag,
             r->cpu_freq[0], r->cpu_freq[1], r->cpu_freq[2], r->cpu_freq[3],
             r->gpu_fence[0], r->gpu_fence[1], r->gpu_fence[2], r->gpu_fence[3],
             r->gpu_fence[4], r->gpu_fence[5], r->gpu_fence[6], r->gpu_fence[7]);
    (void)tx_write_str(c, line);
    if (r->panic_str_valid) {
        snprintf(line, sizeof(line),
                 "LH_PANIC cpu=%u caller=0x%llx msg=%s\r\n",
                 r->panic_cpu,
                 static_cast<unsigned long long>(r->panic_caller),
                 r->panic_str);
        (void)tx_write_str(c, line);
    }
    handle_lasthang_cpu_trace(c);
    if (with_klog && r->klog_len > 0u) {
        (void)tx_write_str(c, "--- LH_KLOG ---\r\n");
        const uint32_t chunk = 512u;
        for (uint32_t off = 0u; off < r->klog_len; off += chunk) {
            const uint32_t n = (r->klog_len - off < chunk) ? (r->klog_len - off) : chunk;
            char seg[513];
            memcpy(seg, r->klog + off, n);
            seg[n] = '\0';
            (void)tx_write_str(c, seg);
        }
        (void)tx_write_str(c, "\r\n--- END LH_KLOG ---\r\n");
    }
    (void)tx_write_str(c, "=== END LAST_HANG ===\r\n");
}

static void clear_reboot_bootloader_flags(uint8_t *out_pon_before, uint8_t *out_pon_after, bool *out_pon_ok,
                                          uint32_t *out_imem_before, uint32_t *out_imem_after, bool *out_imem_ok)
{
    uint8_t pon_before = 0u, pon_after = 0u;
    bool pon_ok = false;
    if (&enuma_panic_spmi_premap &&
        __atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE) == 1u) {
        EnumaSpmiLock bus_lk;
        if (spmi_obs_read8(enuma_panic_spmi_premap.obs_page,
                           enuma_panic_spmi_premap.obs_off,
                           enuma_panic_spmi_premap.reg_off, &pon_before)) {
            const uint8_t next = static_cast<uint8_t>(
                pon_before & static_cast<uint8_t>(~ENUMA_PON_REASON_MASK));
            (void)spmi_chnl_write8(enuma_panic_spmi_premap.chnl_page,
                                   enuma_panic_spmi_premap.reg_off, next);
            (void)spmi_obs_read8(enuma_panic_spmi_premap.obs_page,
                                 enuma_panic_spmi_premap.obs_off,
                                 enuma_panic_spmi_premap.reg_off, &pon_after);
            pon_ok = true;
        }
    }
    uint32_t imem_before = 0u, imem_after = 0u;
    bool imem_ok = false;
    UsbMmio imem = {};
    if (imem.init(ENUMA_IMEM_PHYS, ENUMA_IMEM_SIZE)) {
        auto *rr = reinterpret_cast<volatile uint32_t *>(imem.base + ENUMA_IMEM_RESTART_REASON_OFF);
        imem_before = *rr;
        *rr = 0u;
        __asm__ volatile("dsb sy" ::: "memory");
        imem_after = *rr;
        imem_ok = true;
        imem.release();
    }
    if (out_pon_before) *out_pon_before = pon_before;
    if (out_pon_after) *out_pon_after = pon_after;
    if (out_pon_ok) *out_pon_ok = pon_ok;
    if (out_imem_before) *out_imem_before = imem_before;
    if (out_imem_after) *out_imem_after = imem_after;
    if (out_imem_ok) *out_imem_ok = imem_ok;
}

static void trigger_psci_reboot(bool to_fastboot, uint32_t lh_reason = 0u)
{
    if (to_fastboot) {
        if (&enuma_panic_spmi_premap &&
            __atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE) == 1u) {
            uint8_t cur = 0u;
            (void)spmi_obs_read8(enuma_panic_spmi_premap.obs_page,
                                 enuma_panic_spmi_premap.obs_off,
                                 enuma_panic_spmi_premap.reg_off, &cur);
            const uint8_t next = static_cast<uint8_t>(
                (cur & static_cast<uint8_t>(~ENUMA_PON_REASON_MASK)) |
                (enuma_panic_spmi_premap.magic_val & ENUMA_PON_REASON_MASK));
            (void)spmi_chnl_write8(enuma_panic_spmi_premap.chnl_page,
                                   enuma_panic_spmi_premap.reg_off, next);
        }
        UsbMmio imem = {};
        if (imem.init(ENUMA_IMEM_PHYS, ENUMA_IMEM_SIZE)) {
            *reinterpret_cast<volatile uint32_t *>(imem.base + ENUMA_IMEM_RESTART_REASON_OFF) =
                ENUMA_IMEM_BOOTLOADER_MAGIC;
            __asm__ volatile("dsb sy" ::: "memory");
            imem.release();
        }
    } else {
        // Explicit normal reboot: clear any residual BOOTLOADER reason in PM8150
        // PON_SOFT_RB_SPARE (set by uefi-enuma RamLogReset()) and QCOM IMEM so
        // rebooting from COM4 does not unintentionally re-enter fastboot.
        uint8_t pon_before = 0u, pon_after = 0u;
        bool pon_ok = false;
        uint32_t imem_before = 0u, imem_after = 0u;
        bool imem_ok = false;
        clear_reboot_bootloader_flags(&pon_before, &pon_after, &pon_ok,
                                      &imem_before, &imem_after, &imem_ok);
        printf("enuma usb: normal reboot pon_ok=%u 0x%02x->0x%02x imem_ok=%u 0x%08x->0x%08x\n",
               pon_ok ? 1u : 0u, pon_before, pon_after,
               imem_ok ? 1u : 0u, imem_before, imem_after);
        if (&enuma_wdog_disarm_for_reboot) {
            enuma_wdog_disarm_for_reboot();
        }
    }
    enuma_lasthang_capture_lockless(
        lh_reason ? lh_reason
                  : (to_fastboot ? ENUMA_LH_REASON_REBOOT_FASTBOOT : ENUMA_LH_REASON_REBOOT));
    // Halt PMIC arbiter via QCOM SCM (matching uefi-enuma RamoopsLogLib.c) before deasserting MPM_PS_HOLD.
    {
        register uint64_t x0 __asm__("x0") = 0xC2000901ULL; // SCM_HALT_PMIC_ARB (SIP_SVC_CALL_ID)
        register uint64_t x1 __asm__("x1") = 1ULL;          // ArgInfo = 1 arg
        register uint64_t x2 __asm__("x2") = 0ULL;          // Arg0 = 0
        __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2) :: "x3", "memory");
    }
    // Deassert MPM_PS_HOLD (0x0C264000 = 0), with PSCI SYSTEM_RESET fallback.
    {
        UsbMmio pshold = {};
        if (pshold.init(ENUMA_MPM_PSHOLD_PHYS, 0x1000u)) {
            *reinterpret_cast<volatile uint32_t *>(pshold.base) = 0u;
            __asm__ volatile("dsb sy" ::: "memory");
            IODelay(100000u);
            pshold.release();
        }
    }
    register uint64_t x0 __asm__("x0") = PSCI_0_2_FN_SYSTEM_RESET;
    __asm__ volatile("smc #0" : "+r"(x0) :: "x1", "x2", "x3", "memory");
    for (;;)
        __asm__ volatile("wfe");
}

static volatile uint32_t g_dwc3_wake = 0u;
static bool g_dwc3_irq_attached = false;

static void dwc3_irq_isr(void *)
{
    if (g_ctx.dwc3.base) {
        *reinterpret_cast<volatile uint32_t *>(g_ctx.dwc3.base + DWC3_GEVNTSIZ0) =
            SM8250_DWC3_EVTBUF_SIZE | DWC3_GEVNTSIZ_INTMASK;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    __atomic_fetch_add(&enuma_usb_irq_diag[1], 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_dwc3_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_dwc3_wake)));
}

static void dwc3_try_attach_irq(bool poll_only)
{
    if (g_dwc3_irq_attached || poll_only || !&armcpu_spi_attach) return;
    uint32_t rb = 0u;
    uint64_t router = ~0ULL;
    const IOReturn irc = armcpu_spi_attach(SM8250_USB0_DWC3_INTID, false, dwc3_irq_isr,
                                           nullptr, &rb, &router);
    if (irc == kIOReturnSuccess) {
        g_dwc3_irq_attached = true;
        __atomic_store_n(&enuma_usb_irq_diag[0], 1u, __ATOMIC_RELEASE);
        printf("enuma usb: dwc3 irq attached intid=%u rb=0x%x router=0x%llx\n",
               SM8250_USB0_DWC3_INTID, rb, static_cast<unsigned long long>(router));
    } else {
        printf("enuma usb: dwc3 irq attach failed rc=0x%x (polling)\n", static_cast<unsigned>(irc));
    }
}

static void dwc3_wait_ms(uint32_t timeout_ms)
{
    assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_dwc3_wake)),
                        THREAD_UNINT, timeout_ms, NSEC_PER_MSEC);
    if (__atomic_exchange_n(&g_dwc3_wake, 0u, __ATOMIC_ACQ_REL) != 0u) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        __atomic_fetch_add(&enuma_usb_irq_diag[2], 1u, __ATOMIC_RELAXED);
    } else {
        const wait_result_t wr = thread_block(THREAD_CONTINUE_NULL);
        __atomic_store_n(&g_dwc3_wake, 0u, __ATOMIC_RELEASE);
        if (wr == THREAD_TIMED_OUT) {
            __atomic_fetch_add(&enuma_usb_irq_diag[3], 1u, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&enuma_usb_irq_diag[2], 1u, __ATOMIC_RELAXED);
        }
    }
}

static void emit_status_line(UsbCdcContext *c)
{
    uint64_t ticks = 0ULL, ns = 0ULL;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    const uint32_t up_s = static_cast<uint32_t>(ns / 1000000000ULL);
    const uint32_t up_ms = static_cast<uint32_t>((ns / 1000000ULL) % 1000ULL);

    const uint32_t c0 = (&enuma_cpufreq_mhz) ? enuma_cpufreq_mhz[0] : 0u;
    const uint32_t c1 = (&enuma_cpufreq_mhz) ? enuma_cpufreq_mhz[1] : 0u;
    const uint32_t c2 = (&enuma_cpufreq_mhz) ? enuma_cpufreq_mhz[2] : 0u;
    const uint32_t c3 = (&enuma_cpufreq_mhz) ? enuma_cpufreq_mhz[3] : 0u;
    const uint32_t g_lvl = (&native_gpu_dcvs) ? native_gpu_dcvs[1] : 0u;
    const uint32_t g_busy = (&native_gpu_dcvs) ? native_gpu_dcvs[2] : 0u;
    const uint32_t g_ok = (&native_gpu_dcvs) ? native_gpu_dcvs[3] : 0u;
    const uint32_t g_err = (&native_gpu_dcvs) ? native_gpu_dcvs[4] : 0u;
    const uint32_t g_rc = (&native_gpu_dcvs) ? native_gpu_dcvs[5] : 0u;
    const uint32_t g_vs = (&native_gpu_dcvs) ? native_gpu_dcvs[6] : 0u;
    const uint32_t g_ve = (&native_gpu_dcvs) ? native_gpu_dcvs[7] : 0u;
    const uint32_t g_q0 = (&native_gpu_dcvs) ? native_gpu_dcvs[8] : 0u;
    const uint32_t g_q1 = (&native_gpu_dcvs) ? native_gpu_dcvs[9] : 0u;
    const uint32_t g_pw = (&native_gpu_dcvs) ? native_gpu_dcvs[10] : 0u;
    const uint32_t g_in = (&native_gpu_dcvs) ? native_gpu_dcvs[11] : 0u;
    const uint32_t g_st = (&enuma_gpu_diag) ? enuma_gpu_diag[0] : 0u;
    const uint32_t g_pub = (&enuma_gpu_diag) ? enuma_gpu_diag[5] : 0u;

    const uint32_t b_icl = (&enuma_batt_diag) ? enuma_batt_diag[1] : 0u;
    const uint32_t b_rb  = (&enuma_batt_diag) ? enuma_batt_diag[5] : 0u;
    const uint32_t b_aps = (&enuma_batt_diag) ? enuma_batt_diag[3] : 0u;
    const uint32_t b_ch  = (&enuma_batt_diag) ? enuma_batt_diag[4] : 0u;

    const int32_t t_cpu = enuma_thermal_state.t_gold_prime_dc / 10;
    const int32_t t_gpu = enuma_thermal_state.t_gpu_dc / 10;
    const int32_t t_bat = enuma_thermal_state.t_batt_dc / 10;
    const uint32_t th_lvl = enuma_thermal_state.level;

    const uint32_t spmi_rdy = (&enuma_panic_spmi_premap)
        ? __atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE) : 0u;
    const uint32_t spmi_apid = (spmi_rdy == 1u) ? enuma_panic_spmi_premap.apid : 0u;

    const int sa_st = (&native_staged_apps_stage != nullptr)
        ? __atomic_load_n(&native_staged_apps_stage, __ATOMIC_RELAXED) : 0;
    const int sa_files = (&native_staged_apps_files != nullptr)
        ? __atomic_load_n(&native_staged_apps_files, __ATOMIC_RELAXED) : 0;
    const int sa_fail = (&native_staged_apps_failed != nullptr)
        ? __atomic_load_n(&native_staged_apps_failed, __ATOMIC_RELAXED) : 0;
    const int sa_err = (&native_staged_apps_error != nullptr)
        ? __atomic_load_n(&native_staged_apps_error, __ATOMIC_RELAXED) : 0;
    const uint32_t appsync_cnt = (&enuma_appsync_count != nullptr)
        ? __atomic_load_n(&enuma_appsync_count, __ATOMIC_RELAXED) : 0u;

    char line[384];
    snprintf(line, sizeof(line),
             "[%u.%03us] CPU=%u/%u/%u L3=%u | GPU st=%u pub=%u lvl=%u busy=%u ok=%u err=%u rc=%u | T=%d/%d/%d th=%u | BATT icl=%u rb=%u aps=0x%x ch=0x%x | USB ev=%u tx=%u rx=%u rst=%u disc=%u vd=%u rec=%u/%u | SPMI=%u/%u | sa=%d/%d/%d/%d | appsync=%u\r\n",
             up_s, up_ms, c0, c1, c2, c3, g_st, g_pub, g_lvl, g_busy, g_ok, g_err, g_rc,
             t_cpu, t_gpu, t_bat, th_lvl, b_icl, b_rb, b_aps, b_ch,
             c->dev.events_total, c->dev.tx_bytes, c->dev.rx_bytes,
             c->dev.bus_resets, c->dev.disconnects, c->dev.vbus_drops,
             g_dwc3_rec_state.l1_total, g_dwc3_rec_state.l2_total, spmi_rdy, spmi_apid,
             sa_st, sa_files, sa_fail, sa_err, appsync_cnt);
    (void)g_vs; (void)g_ve; (void)g_q0; (void)g_q1; (void)g_pw; (void)g_in;
    tx_enqueue_str(c, line);
    if (&enuma_ufs_gate_diag) {
        snprintf(line, sizeof(line),
                 "UFS hci=0x%x hw=0x%x fua=%u s35=%u/%u sense=0x%x rv=%u/%u zc=%u/%u pk=%u irq=%u/%u slp=%u pkb=%u wzc=%u bnc=%u\r\n",
                 enuma_ufs_gate_diag[0], enuma_ufs_gate_diag[1],
                 enuma_ufs_gate_diag[2], enuma_ufs_gate_diag[3],
                 enuma_ufs_gate_diag[4], enuma_ufs_gate_diag[5],
                 (&native_ufs_readv_ops) ? native_ufs_readv_ops : 0u,
                 (&native_ufs_readv_batches) ? native_ufs_readv_batches : 0u,
                 (&native_ufs_zc_ops) ? native_ufs_zc_ops : 0u,
                 (&native_ufs_slots) ? native_ufs_slots : 0u,
                 (&native_ufs_peak_batch) ? native_ufs_peak_batch : 0u,
                 (&native_ufs_irq_mode) ? native_ufs_irq_mode : 0u,
                 (&native_ufs_irq_count) ? native_ufs_irq_count : 0u,
                 (&native_ufs_sleep_count) ? native_ufs_sleep_count : 0u,
                 (&native_ufs_peak_busy) ? native_ufs_peak_busy : 0u,
                 (&native_ufs_write_zc_ops) ? native_ufs_write_zc_ops : 0u,
                 (&native_ufs_bounce_ops) ? native_ufs_bounce_ops : 0u);
        tx_enqueue_str(c, line);
    }
    {
        const uint32_t ai0 = (&enuma_audio_ipcc_diag) ? enuma_audio_ipcc_diag[0] : 0u;
        const uint32_t ai1 = (&enuma_audio_ipcc_diag) ? enuma_audio_ipcc_diag[1] : 0u;
        const uint32_t ai2 = (&enuma_audio_ipcc_diag) ? enuma_audio_ipcc_diag[2] : 0u;
        const uint32_t ai3 = (&enuma_audio_ipcc_diag) ? enuma_audio_ipcc_diag[3] : 0u;
        const uint32_t bi0 = (&enuma_bt_irq_diag) ? enuma_bt_irq_diag[0] : 0u;
        const uint32_t bi1 = (&enuma_bt_irq_diag) ? enuma_bt_irq_diag[1] : 0u;
        const uint32_t bi2 = (&enuma_bt_irq_diag) ? enuma_bt_irq_diag[2] : 0u;
        const uint32_t bi3 = (&enuma_bt_irq_diag) ? enuma_bt_irq_diag[3] : 0u;
        snprintf(line, sizeof(line),
                 "IRQ usb=%u/%u/%u/%u aud=%u/%u/%u/%u bt=%u/%u/%u/%u\r\n",
                 enuma_usb_irq_diag[0], enuma_usb_irq_diag[1],
                 enuma_usb_irq_diag[2], enuma_usb_irq_diag[3],
                 ai0, ai1, ai2, ai3, bi0, bi1, bi2, bi3);
        tx_enqueue_str(c, line);
    }
}

static void emit_dpu_probe(UsbCdcContext *c)
{
    // Phase 0 read-only SM8250 DPU 6.0 + apps-smmu MDSS probe (ZERO MMIO writes).
    UsbMmio mdss = {};
    if (!mdss.init(0x0AE00000ULL, 0x30000u)) {
        tx_enqueue_str(c, "dpu: mdss map failed\r\n");
        return;
    }
    auto rd_mdss = [&](uint32_t off) -> uint32_t {
        return *reinterpret_cast<volatile uint32_t *>(mdss.base + off);
    };
    char line[256];
    snprintf(line, sizeof(line),
             "DPU CTL0: top=0x%x flush=0x%x intf=0x%x fetch=0x%x\r\n",
             rd_mdss(0x2014u), rd_mdss(0x2018u), rd_mdss(0x20F4u), rd_mdss(0x20FCu));
    tx_enqueue_str(c, line);

    static const struct { const char *name; uint32_t off; } kPipes[8] = {
        {"VIG0", 0x05000u}, {"VIG1", 0x07000u}, {"VIG2", 0x09000u}, {"VIG3", 0x0B000u},
        {"DMA0", 0x25000u}, {"DMA1", 0x27000u}, {"DMA2", 0x29000u}, {"DMA3", 0x2B000u},
    };
    for (unsigned i = 0; i < 8u; ++i) {
        const uint32_t addr = rd_mdss(kPipes[i].off + 0x14u);
        const uint32_t stride = rd_mdss(kPipes[i].off + 0x24u);
        const uint32_t xy = rd_mdss(kPipes[i].off + 0x08u);
        const uint32_t out_sz = rd_mdss(kPipes[i].off + 0x0Cu);
        if (addr != 0u || stride != 0u) {
            snprintf(line, sizeof(line),
                     "DPU %s: addr=0x%08x stride=0x%x xy=0x%x out=0x%x\r\n",
                     kPipes[i].name, addr, stride, xy, out_sz);
            tx_enqueue_str(c, line);
        }
    }
    mdss.release();

    // Read-only apps-smmu MDSS SID (0x820/0x822/0xC20/0xC22) scan
    const uint32_t idr0 = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR0);
    const uint32_t idr1 = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR1);
    const bool exids = ((idr0 >> 8) & 1u) != 0u;
    uint32_t num_smr = idr0 & 0xFFu;
    if (num_smr == 0u || num_smr > SM8250_SMMU_MAX_SMR) num_smr = SM8250_SMMU_MAX_SMR;
    const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    const uint32_t cb_base = (1u << (((idr1 >> 28) & 0x7u) + 1u)) * pg;
    const uint32_t id_bits = exids ? 0xFFFFu : SM8250_SMMU_SMR_ID_MASK;
    for (uint32_t i = 0; i < num_smr; ++i) {
        const uint32_t smr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_SMR(i));
        const uint32_t s2cr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_S2CR(i));
        const bool valid = exids ? ((s2cr & SM8250_SMMU_S2CR_EXIDVALID) != 0u)
                                 : ((smr & SM8250_SMMU_SMR_VALID) != 0u);
        if (!valid) continue;
        const uint32_t id = smr & id_bits;
        const uint32_t mask = (smr >> 16) & id_bits;
        if ((id & ~mask) == (0x820u & ~mask) || id == 0x820u || id == 0x822u || id == 0xC20u || id == 0xC22u) {
            const uint32_t cb = s2cr & 0xFFu;
            const uint32_t sctlr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, cb_base + cb * pg);
            snprintf(line, sizeof(line),
                     "SMMU MDSS smr[%u]=0x%08x s2cr=0x%08x cb=%u sctlr=0x%x\r\n",
                     i, smr, s2cr, cb, sctlr);
            tx_enqueue_str(c, line);
        }
    }
    if (&native_ufs_dpu_state && &enuma_dpu_smmu_diag) {
        snprintf(line, sizeof(line),
                 "DPU_SMMU state=0x%x cb=%u cbar=0x%x cba2r=0x%x sctlr0=0x%x sctlr1=0x%x fsr=0x%x\r\n",
                 native_ufs_dpu_state, enuma_dpu_smmu_diag[0], enuma_dpu_smmu_diag[1],
                 enuma_dpu_smmu_diag[2], enuma_dpu_smmu_diag[3], enuma_dpu_smmu_diag[4],
                 enuma_dpu_smmu_diag[5]);
        tx_enqueue_str(c, line);
    }
    if (&native_legacy_direct) {
        snprintf(line, sizeof(line),
                 "DPU_DIRECT flips=%u map=%u mfail=%u slow=%u maxus=%u fb=%u boot=%u fw=%u sd=0x%x\r\n",
                 native_legacy_direct[0], native_legacy_direct[1], native_legacy_direct[2],
                 native_legacy_direct[3], native_legacy_direct[4], native_legacy_direct[7],
                 native_legacy_direct[8], native_legacy_direct[9], native_legacy_direct[13]);
        tx_enqueue_str(c, line);
    }
    if (&native_legacy_swapstat && &native_legacy_surfaces) {
        const uint64_t goff = (&native_gop_gpu_offers) ? native_gop_gpu_offers : 0ULL;
        const uint64_t gcmp = (&native_gop_gpu_completions) ? native_gop_gpu_completions : 0ULL;
        snprintf(line, sizeof(line),
                 "DISP_SWAP kick=%u dir9=%u gop=%llu/%llu surf_n=%u sw=%u fmt0=0x%x fmt1=0x%x\r\n",
                 native_legacy_swapstat[7], native_legacy_swapstat[9],
                 static_cast<unsigned long long>(goff), static_cast<unsigned long long>(gcmp),
                 native_legacy_surfaces[0], native_legacy_surfaces[1],
                 native_legacy_surfaces[2], native_legacy_surfaces[5]);
        tx_enqueue_str(c, line);
        if (&enuma_dpu_vblank_diag) {
            snprintf(line, sizeof(line),
                     "DPU_VB reg=%u arm=%u irqs=%u stray=%u en0=0x%x st0=0x%x en=0x%x rc=0x%x\r\n",
                     enuma_dpu_vblank_diag[0], enuma_dpu_vblank_diag[1],
                     enuma_dpu_vblank_diag[2], enuma_dpu_vblank_diag[3],
                     enuma_dpu_vblank_diag[4], enuma_dpu_vblank_diag[5],
                     enuma_dpu_vblank_diag[6], enuma_dpu_vblank_diag[7]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_vsync_idle_diag) {
            snprintf(line, sizeof(line),
                     "DPU_IDLE hz=%u ramp_us=%u drops=%u sw120=%u\r\n",
                     enuma_vsync_idle_diag[0], enuma_vsync_idle_diag[1],
                     enuma_vsync_idle_diag[2], enuma_vsync_idle_diag[3]);
            tx_enqueue_str(c, line);
        }
    }
    if (&enuma_bl_diag) {
        snprintf(line, sizeof(line),
                 "KTZ8866 cfg1=0x%02x cfg2=0x%02x full=0x%02x lvl=%u sp=%u goal=%u ms=%u ctrl=%u\r\n",
                 enuma_bl_diag[0], enuma_bl_diag[1], enuma_bl_diag[2], enuma_bl_diag[3],
                 enuma_bl_diag[4], enuma_bl_diag[5], enuma_bl_diag[6], enuma_bl_diag[7]);
        tx_enqueue_str(c, line);
    }
    if (&enuma_disp_rej_diag) {
        snprintf(line, sizeof(line),
                 "DISP_REJ n=%u r=%u opt=0x%x surf=%ux%u src=%ux%u dstW=%u\r\n",
                 enuma_disp_rej_diag[0], enuma_disp_rej_diag[1],
                 enuma_disp_rej_diag[2], enuma_disp_rej_diag[3],
                 enuma_disp_rej_diag[4], enuma_disp_rej_diag[5],
                 enuma_disp_rej_diag[6], enuma_disp_rej_diag[7]);
        tx_enqueue_str(c, line);
    }
    if (&enuma_disp_last_diag) {
        snprintf(line, sizeof(line),
                 "DISP_LAST h=%08x,%08x,%08x,%08x mk=%x,%x,%x src=%u,%u,%u,%u dst=%u,%u,%u,%u s=%ux%u\r\n",
                 enuma_disp_last_diag[0], enuma_disp_last_diag[1],
                 enuma_disp_last_diag[2], enuma_disp_last_diag[3],
                 enuma_disp_last_diag[4], enuma_disp_last_diag[5], enuma_disp_last_diag[6],
                 enuma_disp_last_diag[7], enuma_disp_last_diag[8], enuma_disp_last_diag[9], enuma_disp_last_diag[10],
                 enuma_disp_last_diag[11], enuma_disp_last_diag[12], enuma_disp_last_diag[13], enuma_disp_last_diag[14],
                 enuma_disp_last_diag[15] >> 16, enuma_disp_last_diag[15] & 0xffffu);
        tx_enqueue_str(c, line);
    }
    if (&enuma_bl_wake_diag) {
        snprintf(line, sizeof(line),
                 "BL_WAKE n=%u t=%ums goal=%u ms=%u\r\n",
                 enuma_bl_wake_diag[0], enuma_bl_wake_diag[1],
                 enuma_bl_wake_diag[2], enuma_bl_wake_diag[3]);
        tx_enqueue_str(c, line);
    }
    if (&enuma_bl_hist && &enuma_bl_hist_cnt) {
        const uint32_t cnt = enuma_bl_hist_cnt;
        const uint32_t start = (cnt > 8u) ? (cnt - 8u) : 0u;
        snprintf(line, sizeof(line), "BL_HIST n=%u\r\n", cnt);
        tx_enqueue_str(c, line);
        for (uint32_t k = start; k < cnt; ++k) {
            const uint32_t i = k & 7u;
            snprintf(line, sizeof(line), "  [%u] t=%ums k=%u raw=%u goal=%u\r\n",
                     k, enuma_bl_hist[i][0], enuma_bl_hist[i][1],
                     enuma_bl_hist[i][2], enuma_bl_hist[i][3]);
            tx_enqueue_str(c, line);
        }
    }
    if (&enuma_btn_diag) {
        snprintf(line, sizeof(line),
                 "BTN ev=%u mask=0x%x t=%ums err=%u\r\n",
                 enuma_btn_diag[0], enuma_btn_diag[1],
                 enuma_btn_diag[2], enuma_btn_diag[3]);
        tx_enqueue_str(c, line);
    }
    if (&enuma_touch_diag) {
        const uint32_t hr = (&native_touch_hid_reports) ? native_touch_hid_reports : 0u;
        const uint32_t e0 = (&native_touch_edge_stats) ? native_touch_edge_stats[0] : 0u;
        const uint32_t e1 = (&native_touch_edge_stats) ? native_touch_edge_stats[1] : 0u;
        snprintf(line, sizeof(line),
                 "TOUCH st=%u rc=%d d2=0x%x d3=0x%x ev=%u last=0x%x hr=%u edge=%u/%u\r\n",
                 enuma_touch_diag[0], static_cast<int>(enuma_touch_diag[1]),
                 enuma_touch_diag[2], enuma_touch_diag[3],
                 enuma_touch_diag[4], enuma_touch_diag[5],
                 hr, e0, e1);
        tx_enqueue_str(c, line);
    }
    if (&enuma_batt_wake_diag) {
        snprintf(line, sizeof(line),
                 "BATT_WAKE ext=%u chg=%u adp=%u t=%ums\r\n",
                 enuma_batt_wake_diag[0], enuma_batt_wake_diag[1],
                 enuma_batt_wake_diag[2], enuma_batt_wake_diag[3]);
        tx_enqueue_str(c, line);
    }
    {
        const uint32_t ai0 = (&enuma_audio_ipcc_diag) ? enuma_audio_ipcc_diag[0] : 0u;
        const uint32_t ai1 = (&enuma_audio_ipcc_diag) ? enuma_audio_ipcc_diag[1] : 0u;
        const uint32_t ai2 = (&enuma_audio_ipcc_diag) ? enuma_audio_ipcc_diag[2] : 0u;
        const uint32_t ai3 = (&enuma_audio_ipcc_diag) ? enuma_audio_ipcc_diag[3] : 0u;
        const uint32_t bi0 = (&enuma_bt_irq_diag) ? enuma_bt_irq_diag[0] : 0u;
        const uint32_t bi1 = (&enuma_bt_irq_diag) ? enuma_bt_irq_diag[1] : 0u;
        const uint32_t bi2 = (&enuma_bt_irq_diag) ? enuma_bt_irq_diag[2] : 0u;
        const uint32_t bi3 = (&enuma_bt_irq_diag) ? enuma_bt_irq_diag[3] : 0u;
        snprintf(line, sizeof(line),
                 "IRQ usb=%u/%u/%u/%u aud=%u/%u/%u/%u bt=%u/%u/%u/%u\r\n",
                 enuma_usb_irq_diag[0], enuma_usb_irq_diag[1],
                 enuma_usb_irq_diag[2], enuma_usb_irq_diag[3],
                 ai0, ai1, ai2, ai3, bi0, bi1, bi2, bi3);
        tx_enqueue_str(c, line);
    }
}

static void emit_crash_ring(UsbCdcContext *c)
{
    if (!(&enuma_crash_ring) || !(&enuma_crash_count)) {
        tx_enqueue_str(c, "CRASH not linked\r\n");
        return;
    }
    const uint32_t total = __atomic_load_n(&enuma_crash_count, __ATOMIC_ACQUIRE);
    static struct enuma_crash_entry snap[8];
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < 8u; ++i) {
        const uint32_t seq1 = __atomic_load_n(&enuma_crash_ring[i].seq, __ATOMIC_ACQUIRE);
        if (seq1 == 0u)
            continue;
        struct enuma_crash_entry tmp = enuma_crash_ring[i];
        const uint32_t seq2 = __atomic_load_n(&enuma_crash_ring[i].seq, __ATOMIC_ACQUIRE);
        if (seq1 == seq2 && tmp.seq == seq1) {
            tmp.comm[sizeof(tmp.comm) - 1u] = '\0';
            tmp.msg[sizeof(tmp.msg) - 1u] = '\0';
            snap[n++] = tmp;
        }
    }
    for (uint32_t i = 1u; i < n; ++i) {
        struct enuma_crash_entry key = snap[i];
        uint32_t j = i;
        while (j > 0u && snap[j - 1u].seq > key.seq) {
            snap[j] = snap[j - 1u];
            --j;
        }
        snap[j] = key;
    }
    char line[448];
    snprintf(line, sizeof(line), "CRASH total=%u captured=%u\r\n", total, n);
    tx_enqueue_str(c, line);
    for (uint32_t i = 0u; i < n; ++i) {
        const struct enuma_crash_entry &e = snap[i];
        snprintf(line, sizeof(line),
                 "[#%u +%us] %s pid=%d rv=0x%x sig=%u ns=%u code=0x%llx pc=0x%llx lr=0x%llx\r\n",
                 e.seq, e.uptime_s, e.comm[0] ? e.comm : "-", e.pid, e.rv, e.sig, e.ns,
                 static_cast<unsigned long long>(e.code),
                 static_cast<unsigned long long>(e.pc),
                 static_cast<unsigned long long>(e.lr));
        tx_enqueue_str(c, line);
        uint32_t btc = e.bt_count;
        if (btc > 16u) btc = 16u;
        if (btc > 0u) {
            const uint32_t first = (btc > 8u) ? 8u : btc;
            int pos = snprintf(line, sizeof(line), "  bt(%u):", btc);
            for (uint32_t f = 0u; f < first && pos > 0 && static_cast<size_t>(pos) + 24u < sizeof(line); ++f) {
                pos += snprintf(line + pos, sizeof(line) - static_cast<size_t>(pos),
                                " 0x%llx", static_cast<unsigned long long>(e.bt[f]));
            }
            if (pos > 0 && static_cast<size_t>(pos) + 3u <= sizeof(line))
                snprintf(line + pos, sizeof(line) - static_cast<size_t>(pos), "\r\n");
            tx_enqueue_str(c, line);
            if (btc > 8u) {
                pos = snprintf(line, sizeof(line), "  bt+8:");
                for (uint32_t f = 8u; f < btc && pos > 0 && static_cast<size_t>(pos) + 24u < sizeof(line); ++f) {
                    pos += snprintf(line + pos, sizeof(line) - static_cast<size_t>(pos),
                                    " 0x%llx", static_cast<unsigned long long>(e.bt[f]));
                }
                if (pos > 0 && static_cast<size_t>(pos) + 3u <= sizeof(line))
                    snprintf(line + pos, sizeof(line) - static_cast<size_t>(pos), "\r\n");
                tx_enqueue_str(c, line);
            }
        }
        if ((e.flags & 4u) != 0u && e.msg[0] != '\0') {
            char clean[sizeof(e.msg)];
            size_t j = 0u;
            for (; j + 1u < sizeof(clean) && e.msg[j] != '\0'; ++j) {
                const char ch = e.msg[j];
                clean[j] = (ch == '\r' || ch == '\n') ? ' ' : ch;
            }
            clean[j] = '\0';
            snprintf(line, sizeof(line), "  msg: %s\r\n", clean);
            tx_enqueue_str(c, line);
        }
    }
}

static int hex_nibble(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

static void handle_fw_open(UsbCdcContext *c, const char *path)
{
    static const char kFwPrefix[] = "/private/var/ngpu/firmware/";
    static constexpr size_t kFwPrefixLen = sizeof(kFwPrefix) - 1u;
    static const char kApnsPrimary[] = "/private/var/hakios_sapd/apns_identity.p12";
    static const char kApnsFallback[] = "/private/var/mobile/Library/ApplePushService/apns_identity.p12";
    static const char kFpCred[] = "/private/var/hakios/fairplay/credential.bin";
    static const char kSapdNac[] = "/private/var/hakios_sapd/nac_signer.conf";
    const size_t len = strlen(path);
    bool has_dotdot = false;
    for (size_t i = 0; i + 1u < len; ++i) {
        if (path[i] == '.' && path[i + 1u] == '.') {
            has_dotdot = true;
            break;
        }
    }
    const bool is_fw = (len > kFwPrefixLen && strncmp(path, kFwPrefix, kFwPrefixLen) == 0 &&
                        !has_dotdot && path[len - 1u] != '/');
    const bool is_apns = (strcmp(path, kApnsPrimary) == 0 || strcmp(path, kApnsFallback) == 0);
    const bool is_fpcred = (strcmp(path, kFpCred) == 0);
    const bool is_sapd_nac = (strcmp(path, kSapdNac) == 0);
    if (!is_fw && !is_apns && !is_fpcred && !is_sapd_nac) {
        tx_enqueue_str(c, "ERR fw-open bad-path\r\n");
        return;
    }
    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        tx_enqueue_str(c, "ERR fw-open no-ctx\r\n");
        return;
    }
    if (c->fw_vp != NULLVP) {
        (void)vnode_close(c->fw_vp, FWRITE, ctx);
        c->fw_vp = NULLVP;
        c->fw_off = 0;
    }
    vnode_t vp = NULLVP;
    const int cmode = (is_apns || is_fpcred) ? (S_IRUSR | S_IWUSR) : (S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
    const errno_t err = vnode_open(path, FWRITE | O_CREAT | O_TRUNC | O_NOFOLLOW,
                                   cmode, 0, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        char line[96];
        snprintf(line, sizeof(line), "ERR fw-open rc=%d\r\n", err);
        tx_enqueue_str(c, line);
        return;
    }
    if (vnode_vtype(vp) != VREG) {
        (void)vnode_close(vp, FWRITE, ctx);
        tx_enqueue_str(c, "ERR fw-open not-reg\r\n");
        return;
    }
    if (is_apns || is_fpcred || is_sapd_nac) {
        struct vnode_attr va;
        VATTR_INIT(&va);
        VATTR_SET(&va, va_uid, is_apns ? 501 : 0);
        VATTR_SET(&va, va_gid, is_apns ? 501 : 0);
        VATTR_SET(&va, va_mode, (is_apns || is_fpcred) ? (S_IRUSR | S_IWUSR) : (S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH));
        (void)vnode_setattr(vp, &va, ctx);
    }
    c->fw_vp = vp;
    c->fw_off = 0;
    tx_enqueue_str(c, "OK fw-open\r\n");
}

static void handle_fw_hex(UsbCdcContext *c, const char *hex)
{
    if (c->fw_vp == NULLVP) {
        tx_enqueue_str(c, "ERR fw-hex not-open\r\n");
        return;
    }
    const size_t hlen = strlen(hex);
    if (hlen == 0u || (hlen & 1u) != 0u || hlen > 512u) {
        tx_enqueue_str(c, "ERR fw-hex bad-len\r\n");
        return;
    }
    uint8_t raw[256];
    const size_t nbytes = hlen / 2u;
    for (size_t i = 0u; i < nbytes; ++i) {
        const int hi = hex_nibble(hex[i * 2u]);
        const int lo = hex_nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            tx_enqueue_str(c, "ERR fw-hex bad-hex\r\n");
            return;
        }
        raw[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        tx_enqueue_str(c, "ERR fw-hex no-ctx\r\n");
        return;
    }
    int resid = 0;
    const int err = vn_rdwr(UIO_WRITE, c->fw_vp, reinterpret_cast<caddr_t>(raw),
                            static_cast<int>(nbytes), c->fw_off, UIO_SYSSPACE,
                            IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
    char line[96];
    if (err != 0 || resid != 0) {
        snprintf(line, sizeof(line), "ERR fw-hex rc=%d resid=%d\r\n", err, resid);
        tx_enqueue_str(c, line);
        return;
    }
    c->fw_off += static_cast<off_t>(nbytes);
    snprintf(line, sizeof(line), "OK fw-hex %llu\r\n", static_cast<unsigned long long>(c->fw_off));
    tx_enqueue_str(c, line);
}

static void handle_fw_close(UsbCdcContext *c)
{
    if (c->fw_vp == NULLVP) {
        tx_enqueue_str(c, "ERR fw-close not-open\r\n");
        return;
    }
    vfs_context_t ctx = vfs_context_current();
    const off_t total_written = c->fw_off;
    const errno_t err = ctx ? vnode_close(c->fw_vp, FWRITE, ctx) : -1;
    c->fw_vp = NULLVP;
    c->fw_off = 0;
    char line[96];
    snprintf(line, sizeof(line), "OK fw-close bytes=%llu rc=%d\r\n",
             static_cast<unsigned long long>(total_written), err);
    tx_enqueue_str(c, line);
}

static uint32_t g_fps_reset_idx = 0u;
static uint32_t g_fps_reset_idle = 0u;

// Static BSS scratch buffers for COM4 autotest (zero kernel stack bloat).
static uint64_t g_snap_pas[8192];
static uint8_t  g_snap_row_bgra[10240];
static uint16_t g_snap_preview_buf[512u * 768u];
static uint8_t  g_vfs_buf[4096];

static const char *skip_spaces(const char *p)
{
    while (*p == ' ' || *p == '\t')
        ++p;
    return p;
}

static bool parse_i64_token(const char **pp, int64_t *out)
{
    const char *p = skip_spaces(*pp);
    bool neg = false;
    if (*p == '-') {
        neg = true;
        ++p;
    } else if (*p == '+') {
        ++p;
    }
    if (*p < '0' || *p > '9')
        return false;
    uint64_t acc = 0ULL;
    while (*p >= '0' && *p <= '9') {
        const uint64_t d = static_cast<uint64_t>(*p - '0');
        if (acc > (0x7FFFFFFFFFFFFFFFULL - d) / 10ULL)
            return false;
        acc = acc * 10ULL + d;
        ++p;
    }
    if (*p != '\0' && *p != ' ' && *p != '\t')
        return false;
    *out = neg ? -static_cast<int64_t>(acc) : static_cast<int64_t>(acc);
    *pp = p;
    return true;
}

static bool parse_word_token(const char **pp, char *dst, size_t dst_cap)
{
    const char *p = skip_spaces(*pp);
    if (*p == '\0')
        return false;
    size_t n = 0u;
    while (*p != '\0' && *p != ' ' && *p != '\t') {
        if (n + 1u >= dst_cap)
            return false;
        dst[n++] = *p++;
    }
    dst[n] = '\0';
    *pp = p;
    return n > 0u;
}

struct SnapPageReader {
    const uint64_t *pas;
    uint32_t page_count;
    uint32_t run_start;
    uint32_t run_pages;
    IOMemoryDescriptor *desc;
    IOMemoryMap *map;
    const uint8_t *va;

    void init(const uint64_t *p, uint32_t cnt) {
        pas = p;
        page_count = cnt;
        run_start = 0u;
        run_pages = 0u;
        desc = nullptr;
        map = nullptr;
        va = nullptr;
    }

    void release() {
        if (map) { map->release(); map = nullptr; }
        if (desc) { desc->release(); desc = nullptr; }
        va = nullptr;
        run_start = 0u;
        run_pages = 0u;
    }

    bool ensure_page(uint32_t idx) {
        if (idx >= page_count)
            return false;
        if (va && idx >= run_start && idx < run_start + run_pages)
            return true;
        release();
        const uint64_t base_pa = pas[idx];
        if (base_pa == 0ULL)
            return false;
        uint32_t n = 1u;
        while (idx + n < page_count && n < 256u &&
               pas[idx + n] == base_pa + static_cast<uint64_t>(n) * 4096ULL) {
            ++n;
        }
        desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(base_pa),
            static_cast<IOByteCount>(n) * 4096u,
            kIODirectionIn);
        if (!desc)
            return false;
        map = desc->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapDefaultCache);
        if (!map) {
            desc->release();
            desc = nullptr;
            return false;
        }
        va = reinterpret_cast<const uint8_t *>(map->getVirtualAddress());
        if (!va) {
            release();
            return false;
        }
        run_start = idx;
        run_pages = n;
        return true;
    }

    bool read_range(uint64_t byte_off, uint8_t *dst, size_t len) {
        size_t done = 0u;
        while (done < len) {
            const uint64_t cur = byte_off + done;
            const uint32_t pidx = static_cast<uint32_t>(cur >> 12);
            const uint32_t poff = static_cast<uint32_t>(cur & 0xFFFULL);
            if (!ensure_page(pidx))
                return false;
            size_t avail = static_cast<size_t>(run_start + run_pages - pidx) * 4096u - poff;
            size_t take = len - done;
            if (take > avail)
                take = avail;
            const size_t va_off = static_cast<size_t>(pidx - run_start) * 4096u + poff;
            memcpy(dst + done, va + va_off, take);
            done += take;
        }
        return true;
    }
};

static void handle_tap_cmd(UsbCdcContext *c, const char *args)
{
    int64_t x = 0, y = 0, ms = 50;
    const char *p = args;
    if (!parse_i64_token(&p, &x) || !parse_i64_token(&p, &y)) {
        tx_enqueue_str(c, "ERR_TAP_USAGE\r\n");
        return;
    }
    if (*skip_spaces(p) != '\0') {
        if (!parse_i64_token(&p, &ms)) {
            tx_enqueue_str(c, "ERR_TAP_USAGE\r\n");
            return;
        }
    }
    struct enuma_autotest_tap tap;
    if (!enuma_autotest_validate_tap(static_cast<int>(x), static_cast<int>(y),
                                     ms < 0 ? 0u : static_cast<uint32_t>(ms), &tap)) {
        tx_enqueue_str(c, "ERR_TAP_BOUNDS\r\n");
        return;
    }
    if (!&enuma_touch_inject_point) {
        tx_enqueue_str(c, "ERR_TOUCH_NOT_LINKED\r\n");
        return;
    }
    if (&enuma_cpufreq_kick) enuma_cpufreq_kick();
    if (&enuma_gpu_dcvs_kick) enuma_gpu_dcvs_kick();
    (void)enuma_touch_inject_point(static_cast<int>(tap.x), static_cast<int>(tap.y), 1);
    IOSleep(tap.duration_ms);
    (void)enuma_touch_inject_point(static_cast<int>(tap.x), static_cast<int>(tap.y), 0);
    char line[96];
    snprintf(line, sizeof(line), "TAP_OK x=%u y=%u ms=%u\n", tap.x, tap.y, tap.duration_ms);
    (void)tx_write_str(c, line);
}

static void handle_swipe_cmd(UsbCdcContext *c, const char *args)
{
    int64_t x1 = 0, y1 = 0, x2 = 0, y2 = 0, ms = 300;
    const char *p = args;
    if (!parse_i64_token(&p, &x1) || !parse_i64_token(&p, &y1) ||
        !parse_i64_token(&p, &x2) || !parse_i64_token(&p, &y2)) {
        tx_enqueue_str(c, "ERR_SWIPE_USAGE\r\n");
        return;
    }
    if (*skip_spaces(p) != '\0') {
        if (!parse_i64_token(&p, &ms)) {
            tx_enqueue_str(c, "ERR_SWIPE_USAGE\r\n");
            return;
        }
    }
    struct enuma_autotest_swipe sw;
    if (!enuma_autotest_validate_swipe(static_cast<int>(x1), static_cast<int>(y1),
                                       static_cast<int>(x2), static_cast<int>(y2),
                                       ms < 0 ? 0u : static_cast<uint32_t>(ms), &sw)) {
        tx_enqueue_str(c, "ERR_SWIPE_BOUNDS\r\n");
        return;
    }
    if (!&enuma_touch_inject_point) {
        tx_enqueue_str(c, "ERR_TOUCH_NOT_LINKED\r\n");
        return;
    }
    uint32_t steps = sw.duration_ms / 16u;
    if (steps < 1u) steps = 1u;
    uint32_t step_ms = sw.duration_ms / steps;
    if (step_ms < 1u) step_ms = 1u;
    if (&enuma_cpufreq_kick) enuma_cpufreq_kick();
    if (&enuma_gpu_dcvs_kick) enuma_gpu_dcvs_kick();
    for (uint32_t s = 0u; s <= steps; ++s) {
        uint16_t cx = 0u, cy = 0u;
        (void)enuma_autotest_swipe_step(&sw, s, steps, &cx, &cy);
        (void)enuma_touch_inject_point(static_cast<int>(cx), static_cast<int>(cy), 1);
        if (s < steps)
            IOSleep(step_ms);
    }
    (void)enuma_touch_inject_point(static_cast<int>(sw.x2), static_cast<int>(sw.y2), 0);
    char line[128];
    snprintf(line, sizeof(line), "SWIPE_OK x1=%u y1=%u x2=%u y2=%u ms=%u steps=%u\n",
             sw.x1, sw.y1, sw.x2, sw.y2, sw.duration_ms, steps);
    (void)tx_write_str(c, line);
}

static void handle_key_cmd(UsbCdcContext *c, const char *args)
{
    char kname[32];
    int64_t ms = 100;
    const char *p = args;
    if (!parse_word_token(&p, kname, sizeof(kname))) {
        tx_enqueue_str(c, "ERR_KEY_USAGE\r\n");
        return;
    }
    if (*skip_spaces(p) != '\0') {
        if (!parse_i64_token(&p, &ms)) {
            tx_enqueue_str(c, "ERR_KEY_USAGE\r\n");
            return;
        }
    }
    const int k = enuma_autotest_parse_key(kname);
    if (k == ENUMA_KEY_NONE) {
        tx_enqueue_str(c, "ERR_KEY_INVALID\r\n");
        return;
    }
    if (!&enuma_buttons_inject_key) {
        tx_enqueue_str(c, "ERR_KEY_NOT_LINKED\r\n");
        return;
    }
    uint32_t dur = (ms < static_cast<int64_t>(ENUMA_AUTOTEST_MIN_DURATION_MS))
        ? ENUMA_AUTOTEST_MIN_DURATION_MS
        : (ms > static_cast<int64_t>(ENUMA_AUTOTEST_MAX_DURATION_MS)
               ? ENUMA_AUTOTEST_MAX_DURATION_MS
               : static_cast<uint32_t>(ms));
    if (&enuma_last_touch_ns) {
        uint64_t ticks = 0ULL, now_ns = 0ULL;
        clock_get_uptime(&ticks);
        absolutetime_to_nanoseconds(ticks, &now_ns);
        __atomic_store_n(&enuma_last_touch_ns, now_ns, __ATOMIC_RELEASE);
    }
    if (&enuma_cpufreq_kick) enuma_cpufreq_kick();
    if (&enuma_gpu_dcvs_kick) enuma_gpu_dcvs_kick();
    (void)enuma_buttons_inject_key(k, 1);
    IOSleep(dur);
    (void)enuma_buttons_inject_key(k, 0);
    char line[96];
    snprintf(line, sizeof(line), "KEY_OK key=%s ms=%u\n", kname, dur);
    (void)tx_write_str(c, line);
}

static char g_last_snap_dbg[160] = "SNAP_DBG none";

static int snap_ubwc_read_adapter(void *ctx, uint64_t off, void *dst, size_t len)
{
    SnapPageReader *rdr = static_cast<SnapPageReader *>(ctx);
    return (rdr && rdr->read_range(off, static_cast<uint8_t *>(dst), len)) ? 0 : -1;
}

static void handle_snap_cmd(UsbCdcContext *c, const char *args)
{
    bool full = false;
    char mode[16] = {};
    const char *p = args;
    if (parse_word_token(&p, mode, sizeof(mode))) {
        if (strcmp(mode, "full") == 0) {
            full = true;
        } else if (strcmp(mode, "preview") != 0) {
            (void)tx_write_str(c, "ERR_SNAP_MODE\n");
            return;
        }
    }
    if (!&enuma_dpu_snapshot_get_pages) {
        (void)tx_write_str(c, "ERR_SNAP_NOT_LINKED\n");
        return;
    }
    uint32_t page_count = 0u, w = 0u, h = 0u, stride = 0u;
    if (enuma_dpu_snapshot_get_pages(g_snap_pas, 8192u, &page_count, &w, &h, &stride) != 0 ||
        page_count == 0u || w == 0u || h == 0u ||
        stride < w * 4u || stride > sizeof(g_snap_row_bgra)) {
        (void)tx_write_str(c, "ERR_SNAP_NO_FB\n");
        return;
    }

    uint32_t ubwc_active = 0u, ubwc_poff = 0u, ubwc_ppitch = 0u, ubwc_fpitch = 0u, ubwc_total = 0u;
    if (&enuma_dpu_snapshot_get_ubwc_info != nullptr) {
        (void)enuma_dpu_snapshot_get_ubwc_info(&ubwc_active, &ubwc_poff, &ubwc_ppitch, &ubwc_fpitch, &ubwc_total);
    }

    // Pure read-only capture: NEVER alters native_adreno_dpu_ubwc_ready(), NEVER injects touch,
    // and NEVER disturbs WindowServer's 3-slot UBWC swapchain.
    SnapPageReader rdr;
    rdr.init(g_snap_pas, page_count);
    const uint64_t avail_bytes = static_cast<uint64_t>(page_count) * 4096ULL;
    struct enuma_ubwc_geom ug = {};
    ug.width = w;
    ug.height = h;
    ug.pixel_offset = ubwc_poff;
    ug.pixel_pitch = ubwc_ppitch;
    ug.flag_pitch = ubwc_fpitch;
    ug.total_bytes = (ubwc_total != 0u && static_cast<uint64_t>(ubwc_total) <= avail_bytes)
        ? ubwc_total
        : static_cast<uint32_t>(avail_bytes > 0xFFFFFFFFULL ? 0xFFFFFFFFULL : avail_bytes);
    ug.bank_mask = 0u;
    ug.bank_shift = 0u;
    const bool use_ubwc_ro = (ubwc_active != 0u) && (enuma_ubwc4_geom_valid(&ug) != 0);
    struct enuma_ubwc_stats ust = {};

    auto read_row_ro = [&](uint32_t y) -> bool {
        if (use_ubwc_ro) {
            return enuma_ubwc4_decode_row(&ug, y, snap_ubwc_read_adapter, &rdr,
                                          g_snap_row_bgra, sizeof(g_snap_row_bgra), &ust) == 0;
        }
        const uint64_t row_off = static_cast<uint64_t>(y) * static_cast<uint64_t>(stride);
        return rdr.read_range(row_off, g_snap_row_bgra, stride);
    };

    if (!full) {
        const uint32_t out_w = w / 4u;
        const uint32_t out_h = h / 4u;
        const uint32_t out_stride = out_w * 2u;
        const uint32_t payload_bytes = out_stride * out_h;
        if (out_w == 0u || out_h == 0u || out_w > 640u || (out_w * out_h) > (512u * 768u)) {
            rdr.release();
            (void)tx_write_str(c, "ERR_SNAP_GEOM\n");
            return;
        }
        // Single-pass capture into static BSS preview buffer so live clock/animation
        // redraws can never cause a mid-frame CRC32 mismatch.
        for (uint32_t ry = 0u; ry < out_h; ++ry) {
            if (!read_row_ro(ry * 4u)) {
                rdr.release();
                (void)tx_write_str(c, "ERR_SNAP_READ\n");
                return;
            }
            const size_t px = enuma_autotest_downsample_bgra_to_rgb565_row(
                g_snap_row_bgra, w, use_ubwc_ro ? (w * 4u) : stride,
                &g_snap_preview_buf[ry * out_w], out_w);
            if (px != out_w) {
                rdr.release();
                (void)tx_write_str(c, "ERR_SNAP_DS\n");
                return;
            }
        }
        const uint8_t *payload_ptr = reinterpret_cast<const uint8_t *>(g_snap_preview_buf);
        const uint32_t crc = enuma_autotest_crc32(payload_ptr, payload_bytes);
        snprintf(g_last_snap_dbg, sizeof(g_last_snap_dbg),
                 "SNAP_DBG ubwc=%u ro=1 dec=%u w=%u h=%u poff=0x%x pp=%u fp=%u z=%u c=%u u=%u x=%u crc=0x%08x",
                 ubwc_active, use_ubwc_ro ? 1u : 0u, w, h, ubwc_poff, ubwc_ppitch, ubwc_fpitch,
                 ust.flags_zero + ust.flags_one, ust.flags_const, ust.flags_uncomp, ust.flags_comp, crc);
        struct enuma_snap_hdr hdr;
        uint8_t wire_hdr[32];
        enuma_autotest_snap_hdr_init(&hdr, out_w, out_h, out_stride,
                                     ENUMA_SNAP_FMT_RGB565, payload_bytes, crc);
        enuma_autotest_snap_hdr_encode(&hdr, wire_hdr);
        if (tx_write_all(c, wire_hdr, sizeof(wire_hdr)) == 0) {
            if (tx_write_all(c, payload_ptr, payload_bytes) == 0 &&
                (payload_bytes % 512u) == 0u) {
                const uint8_t flush_nl = '\n';
                (void)tx_write_all(c, &flush_nl, 1u);
            }
        }
    } else {
        const uint32_t row_bytes = use_ubwc_ro ? (w * 4u) : stride;
        const uint32_t payload_bytes = row_bytes * h;
        uint32_t crc = 0u;
        for (uint32_t y = 0u; y < h; ++y) {
            if (!read_row_ro(y)) {
                rdr.release();
                (void)tx_write_str(c, "ERR_SNAP_READ\n");
                return;
            }
            crc = enuma_autotest_crc32_update(crc, g_snap_row_bgra, row_bytes);
        }
        snprintf(g_last_snap_dbg, sizeof(g_last_snap_dbg),
                 "SNAP_DBG ubwc=%u ro=1 dec=%u w=%u h=%u poff=0x%x pp=%u fp=%u z=%u c=%u u=%u x=%u crc=0x%08x",
                 ubwc_active, use_ubwc_ro ? 1u : 0u, w, h, ubwc_poff, ubwc_ppitch, ubwc_fpitch,
                 ust.flags_zero + ust.flags_one, ust.flags_const, ust.flags_uncomp, ust.flags_comp, crc);
        struct enuma_snap_hdr hdr;
        uint8_t wire_hdr[32];
        enuma_autotest_snap_hdr_init(&hdr, w, h, row_bytes,
                                     ENUMA_SNAP_FMT_BGRA8888, payload_bytes, crc);
        enuma_autotest_snap_hdr_encode(&hdr, wire_hdr);
        if (tx_write_all(c, wire_hdr, sizeof(wire_hdr)) != 0) {
            rdr.release();
            return;
        }
        bool full_ok = true;
        for (uint32_t y = 0u; y < h; ++y) {
            if (!read_row_ro(y)) {
                full_ok = false;
                break;
            }
            if (tx_write_all(c, g_snap_row_bgra, row_bytes) != 0) {
                full_ok = false;
                break;
            }
        }
        if (full_ok && (payload_bytes % 512u) == 0u) {
            const uint8_t flush_nl = '\n';
            (void)tx_write_all(c, &flush_nl, 1u);
        }
    }
    rdr.release();
}

static void handle_ls_cmd(UsbCdcContext *c, const char *args)
{
    char path[512];
    const char *p = args;
    if (!parse_word_token(&p, path, sizeof(path))) {
        (void)tx_write_str(c, "ERR_LS_USAGE\n");
        return;
    }
    if (!enuma_autotest_ls_path_allowed(path)) {
        (void)tx_write_str(c, "ERR_PATH_DENIED\n");
        return;
    }
    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        (void)tx_write_str(c, "ERR_LS_NO_CTX\n");
        return;
    }
    vnode_t vp = NULLVP;
    const errno_t err = vnode_lookup(path, 0, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        char line[96];
        snprintf(line, sizeof(line), "ERR_LS_LOOKUP rc=%d\n", err);
        (void)tx_write_str(c, line);
        return;
    }
    if (vnode_vtype(vp) != VDIR) {
        (void)vnode_put(vp);
        (void)tx_write_str(c, "ERR_LS_NOT_DIR\n");
        return;
    }

    uio_t uio = uio_create(1, 0, UIO_SYSSPACE, UIO_READ);
    if (!uio) {
        (void)vnode_put(vp);
        (void)tx_write_str(c, "ERR_LS_UIO\n");
        return;
    }

    off_t dir_off = 0;
    int eofflag = 0;
    for (unsigned iter = 0u; iter < 256u && !eofflag; ++iter) {
        uio_reset(uio, dir_off, UIO_SYSSPACE, UIO_READ);
        (void)uio_addiov(uio, CAST_USER_ADDR_T(g_vfs_buf), sizeof(g_vfs_buf));
        int numdirent = 0;
        const errno_t rerr = VNOP_READDIR(vp, uio, 0, &eofflag, &numdirent, ctx);
        if (rerr != 0)
            break;
        const size_t got = sizeof(g_vfs_buf) - static_cast<size_t>(uio_resid(uio));
        dir_off = uio_offset(uio);
        if (got == 0u)
            break;
        size_t pos = 0u;
        while (pos + 8u <= got) {
            const struct dirent *de = reinterpret_cast<const struct dirent *>(g_vfs_buf + pos);
            if (de->d_reclen < 8u || pos + de->d_reclen > got)
                break;
            if (de->d_ino != 0u && de->d_namlen > 0u) {
                char name[260];
                size_t nlen = de->d_namlen;
                if (nlen > 255u) nlen = 255u;
                memcpy(name, de->d_name, nlen);
                name[nlen] = '\n';
                name[nlen + 1u] = '\0';
                if (tx_write_all(c, reinterpret_cast<const uint8_t *>(name), nlen + 1u) != 0) {
                    eofflag = 1;
                    break;
                }
            }
            pos += de->d_reclen;
        }
    }
    uio_free(uio);
    (void)vnode_put(vp);
    (void)tx_write_str(c, "LS_END\n");
}

static void handle_stat_cmd(UsbCdcContext *c, const char *args)
{
    char path[512];
    const char *p = args;
    if (!parse_word_token(&p, path, sizeof(path))) {
        (void)tx_write_str(c, "ERR_STAT_USAGE\n");
        return;
    }
    if (!enuma_autotest_ls_path_allowed(path)) {
        (void)tx_write_str(c, "ERR_PATH_DENIED\n");
        return;
    }
    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        (void)tx_write_str(c, "ERR_STAT_NO_CTX\n");
        return;
    }
    vnode_t vp = NULLVP;
    const errno_t err = vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        char line[96];
        snprintf(line, sizeof(line), "ERR_STAT_LOOKUP rc=%d\n", err);
        (void)tx_write_str(c, line);
        return;
    }
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_type);
    VATTR_WANTED(&va, va_mode);
    VATTR_WANTED(&va, va_uid);
    VATTR_WANTED(&va, va_gid);
    VATTR_WANTED(&va, va_fsid);
    VATTR_WANTED(&va, va_fileid);
    VATTR_WANTED(&va, va_data_size);
    VATTR_WANTED(&va, va_nlink);
    VATTR_WANTED(&va, va_modify_time);
    const errno_t gerr = vnode_getattr(vp, &va, ctx);
    (void)vnode_put(vp);
    if (gerr != 0) {
        char line[96];
        snprintf(line, sizeof(line), "ERR_STAT_GETATTR rc=%d\n", gerr);
        (void)tx_write_str(c, line);
        return;
    }
    char line[256];
    snprintf(line, sizeof(line),
             "STAT_OK type=%u mode=0%o uid=%u gid=%u dev=0x%x ino=%llu size=%llu nlink=%u mtime=%lld\n",
             static_cast<unsigned>(va.va_type),
             static_cast<unsigned>(va.va_mode & 07777u),
             static_cast<unsigned>(va.va_uid),
             static_cast<unsigned>(va.va_gid),
             static_cast<unsigned>(va.va_fsid),
             static_cast<unsigned long long>(va.va_fileid),
             static_cast<unsigned long long>(va.va_data_size),
             static_cast<unsigned>(va.va_nlink),
             static_cast<long long>(va.va_modify_time.tv_sec));
    (void)tx_write_str(c, line);
}

static void handle_macho_cmd(UsbCdcContext *c, const char *args)
{
    char path[512];
    const char *p = args;
    if (!parse_word_token(&p, path, sizeof(path))) {
        (void)tx_write_str(c, "ERR_MACHO_USAGE\n");
        return;
    }
    if (!enuma_autotest_bundle_bin_path_allowed(path)) {
        (void)tx_write_str(c, "ERR_PATH_DENIED\n");
        return;
    }
    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        (void)tx_write_str(c, "ERR_MACHO_NO_CTX\n");
        return;
    }
    vnode_t vp = NULLVP;
    const errno_t err = vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        char line[96];
        snprintf(line, sizeof(line), "ERR_MACHO_LOOKUP rc=%d\n", err);
        (void)tx_write_str(c, line);
        return;
    }
    if (vnode_vtype(vp) != VREG) {
        const unsigned vt = static_cast<unsigned>(vnode_vtype(vp));
        (void)vnode_put(vp);
        char line[96];
        snprintf(line, sizeof(line), "ERR_MACHO_NOT_REG type=%u\n", vt);
        (void)tx_write_str(c, line);
        return;
    }
    int resid = static_cast<int>(sizeof(g_vfs_buf));
    const errno_t rerr = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(g_vfs_buf),
                                 static_cast<int>(sizeof(g_vfs_buf)), 0, UIO_SYSSPACE,
                                 IO_NODELOCKED, vfs_context_ucred(ctx), &resid,
                                 vfs_context_proc(ctx));
    (void)vnode_put(vp);
    if (rerr != 0) {
        char line[96];
        snprintf(line, sizeof(line), "ERR_MACHO_READ rc=%d\n", rerr);
        (void)tx_write_str(c, line);
        return;
    }
    const size_t got = (resid >= 0 && static_cast<size_t>(resid) <= sizeof(g_vfs_buf))
                           ? (sizeof(g_vfs_buf) - static_cast<size_t>(resid))
                           : 0u;
    struct enuma_macho_hdr_info info;
    const int ok = enuma_autotest_parse_macho_hdr(g_vfs_buf, got, &info);
    char hex[33];
    static const char kHex[] = "0123456789abcdef";
    const size_t hn = (got < 16u) ? got : 16u;
    for (size_t i = 0u; i < hn; ++i) {
        hex[i * 2u] = kHex[(info.head16[i] >> 4) & 0xFu];
        hex[i * 2u + 1u] = kHex[info.head16[i] & 0xFu];
    }
    hex[hn * 2u] = '\0';
    char line[320];
    snprintf(line, sizeof(line),
             "MACHO_OK ok=%d got=%zu magic=0x%08x fat=%u cpu=0x%x sub=0x%x ft=%u ncmds=%u enc=%u cryptoff=0x%x cryptsize=0x%x cryptid=%u crc32=0x%08x head=%s\n",
             ok, got, info.magic, info.is_fat, info.cputype, info.cpusubtype,
             info.filetype, info.ncmds, info.has_enc_info, info.cryptoff,
             info.cryptsize, info.cryptid, info.page0_crc32, hex);
    (void)tx_write_str(c, line);
}

static int tx_write_base64_lines(UsbCdcContext *c, const uint8_t *data, size_t len)
{
    static const char kB64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char line[80];
    size_t col = 0u;
    size_t i = 0u;
    while (i < len) {
        const uint32_t b0 = data[i++];
        const bool has1 = (i < len);
        const uint32_t b1 = has1 ? data[i++] : 0u;
        const bool has2 = (i < len);
        const uint32_t b2 = has2 ? data[i++] : 0u;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        line[col++] = kB64[(triple >> 18) & 0x3Fu];
        line[col++] = kB64[(triple >> 12) & 0x3Fu];
        line[col++] = has1 ? kB64[(triple >> 6) & 0x3Fu] : '=';
        line[col++] = has2 ? kB64[triple & 0x3Fu] : '=';
        if (col >= 76u) {
            line[col++] = '\n';
            if (tx_write_all(c, reinterpret_cast<const uint8_t *>(line), col) != 0)
                return -1;
            col = 0u;
        }
    }
    if (col > 0u) {
        line[col++] = '\n';
        if (tx_write_all(c, reinterpret_cast<const uint8_t *>(line), col) != 0)
            return -1;
    }
    return 0;
}

static void handle_cat_cmd(UsbCdcContext *c, const char *args)
{
    char path[512];
    int64_t offset = 0;
    int64_t req_len = 4096;
    const char *p = args;
    if (!parse_word_token(&p, path, sizeof(path))) {
        (void)tx_write_str(c, "CAT_ERR usage\n");
        return;
    }
    if (*skip_spaces(p) != '\0') {
        if (!parse_i64_token(&p, &offset) || offset < 0) {
            (void)tx_write_str(c, "CAT_ERR bad_offset\n");
            return;
        }
        if (*skip_spaces(p) != '\0') {
            if (!parse_i64_token(&p, &req_len)) {
                (void)tx_write_str(c, "CAT_ERR bad_len\n");
                return;
            }
        }
    }
    if (!enuma_autotest_path_allowed(path)) {
        (void)tx_write_str(c, "ERR_PATH_DENIED\n");
        return;
    }
    if (req_len < 1) req_len = 1;
    if (req_len > 4096) req_len = 4096;

    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        (void)tx_write_str(c, "CAT_ERR no_ctx\n");
        return;
    }
    vnode_t vp = NULLVP;
    const errno_t err = vnode_lookup(path, 0, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        char line[96];
        snprintf(line, sizeof(line), "CAT_ERR lookup=%d\n", err);
        (void)tx_write_str(c, line);
        return;
    }
    if (vnode_vtype(vp) != VREG) {
        (void)vnode_put(vp);
        (void)tx_write_str(c, "CAT_ERR not_reg\n");
        return;
    }
    int resid = static_cast<int>(req_len);
    const int rerr = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(g_vfs_buf),
                             static_cast<int>(req_len), static_cast<off_t>(offset),
                             UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx),
                             &resid, vfs_context_proc(ctx));
    (void)vnode_put(vp);
    if (rerr != 0) {
        char line[96];
        snprintf(line, sizeof(line), "CAT_ERR read=%d\n", rerr);
        (void)tx_write_str(c, line);
        return;
    }
    const size_t got = (resid >= 0 && resid <= req_len)
        ? static_cast<size_t>(req_len - resid) : 0u;
    const uint32_t eof = (got < static_cast<size_t>(req_len)) ? 1u : 0u;
    const uint32_t crc = enuma_autotest_crc32(g_vfs_buf, got);
    char hdr[128];
    snprintf(hdr, sizeof(hdr), "CAT_OK off=%llu len=%u eof=%u crc=%08x\n",
             static_cast<unsigned long long>(offset), static_cast<unsigned>(got), eof, crc);
    if (tx_write_str(c, hdr) != 0)
        return;
    if (got > 0u && tx_write_base64_lines(c, g_vfs_buf, got) != 0)
        return;
    (void)tx_write_str(c, "CAT_END\n");
}

static void handle_klog_cmd(UsbCdcContext *c, const char *args)
{
    int64_t want = 16384;
    const char *p = args;
    if (*skip_spaces(p) != '\0') {
        if (!parse_i64_token(&p, &want)) {
            (void)tx_write_str(c, "ERR_KLOG_USAGE\n");
            return;
        }
    }
    if (want < 256) want = 256;
    if (want > 32768) want = 32768;

    struct msgbuf *mb = (&msgbufp) ? msgbufp : nullptr;
    if (!mb || mb->msg_magic != MSG_MAGIC || mb->msg_size <= 0 || !mb->msg_bufc) {
        (void)tx_write_str(c, "KLOG_OK len=0\n\nKLOG_END\n");
        return;
    }
    const uint32_t sz = static_cast<uint32_t>(mb->msg_size);
    uint32_t bufx = static_cast<uint32_t>(mb->msg_bufx);
    if (bufx >= sz) bufx %= sz;
    uint32_t span = static_cast<uint32_t>(want);
    if (span > sz) span = sz;
    const uint32_t start = (bufx + sz - span) % sz;
    const char *ring = mb->msg_bufc;

    // Pass 1: count non-NUL bytes in snapshot window.
    uint32_t out_len = 0u;
    for (uint32_t i = 0u; i < span; ++i) {
        if (ring[(start + i) % sz] != '\0')
            ++out_len;
    }
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "KLOG_OK len=%u\n", out_len);
    if (tx_write_str(c, hdr) != 0)
        return;

    // Pass 2: stream non-NUL bytes in 512-byte chunks without modifying msgbufp.
    uint8_t chunk[512];
    size_t clen = 0u;
    for (uint32_t i = 0u; i < span; ++i) {
        const char ch = ring[(start + i) % sz];
        if (ch == '\0')
            continue;
        chunk[clen++] = static_cast<uint8_t>(ch);
        if (clen == sizeof(chunk)) {
            if (tx_write_all(c, chunk, clen) != 0)
                return;
            clen = 0u;
        }
    }
    if (clen > 0u && tx_write_all(c, chunk, clen) != 0)
        return;
    (void)tx_write_str(c, "\nKLOG_END\n");
}

static void handle_trace_dump_cmd(UsbCdcContext *c)
{
    struct enuma_trace_header hdr;
    enuma_trace_get_header(&hdr);
    char line[160];
    snprintf(line, sizeof(line), "TRACE_HDR numer=%llu denom=%llu count=%u dropped=%llu\n",
             static_cast<unsigned long long>(hdr.timebase_numer),
             static_cast<unsigned long long>(hdr.timebase_denom),
             hdr.available,
             static_cast<unsigned long long>(hdr.dropped));
    if (tx_write_str(c, line) != 0)
        return;
    struct enuma_trace_event batch[64];
    uint32_t off = 0u;
    while (off < hdr.available) {
        const uint32_t got = enuma_trace_read_chunk(off, batch, 64u, nullptr);
        if (got == 0u)
            break;
        for (uint32_t i = 0u; i < got; ++i) {
            const char ph = (batch[i].flags >= 32u && batch[i].flags < 127u)
                ? static_cast<char>(batch[i].flags) : 'i';
            snprintf(line, sizeof(line), "E %llu %u %u %c %u %u\n",
                     static_cast<unsigned long long>(batch[i].ts),
                     static_cast<unsigned>(batch[i].cat),
                     static_cast<unsigned>(batch[i].ev),
                     ph,
                     batch[i].arg0,
                     batch[i].arg1);
            if (tx_write_str(c, line) != 0)
                return;
        }
        off += got;
    }
    (void)tx_write_str(c, "TRACE_END\n");
}

static void handle_command(UsbCdcContext *c, const char *cmd)
{
    if (strcmp(cmd, "ping") == 0) {
        tx_enqueue_str(c, "pong enuma-usb-cdc\r\n");
    } else if (strcmp(cmd, "status") == 0 || strcmp(cmd, "s") == 0) {
        emit_status_line(c);
        tx_enqueue_str(c, "=== END STATUS ===\r\n");
    } else if (strcmp(cmd, "ufs") == 0) {
        char line[192];
        if (&enuma_ufs_gate_diag) {
            snprintf(line, sizeof(line),
                     "UFS hci=0x%x hw=0x%x fua=%u s35=%u/%u sense=0x%x\r\n",
                     enuma_ufs_gate_diag[0], enuma_ufs_gate_diag[1],
                     enuma_ufs_gate_diag[2], enuma_ufs_gate_diag[3],
                     enuma_ufs_gate_diag[4], enuma_ufs_gate_diag[5]);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "UFS gate_diag unavailable\r\n");
        }
        if (&enuma_ufs_link_diag) {
            snprintf(line, sizeof(line),
                     "UFS_LINK mask=0x%x txG=%u rxG=%u lanes=%u hs=%u wb=%u ia=0x%x ia_rst=%u\r\n",
                     enuma_ufs_link_diag[7], enuma_ufs_link_diag[0], enuma_ufs_link_diag[1],
                     enuma_ufs_link_diag[2], enuma_ufs_link_diag[3], enuma_ufs_link_diag[4],
                     enuma_ufs_link_diag[5], enuma_ufs_link_diag[6]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_ufs_ext_diag) {
            snprintf(line, sizeof(line),
                     "UFS_EXT maxG=%u/%u wb_t=%u wb_a=%u wb_l=%u wb_p=%u g4_rc=%d\r\n",
                     enuma_ufs_ext_diag[0], enuma_ufs_ext_diag[1],
                     enuma_ufs_ext_diag[2], enuma_ufs_ext_diag[3],
                     enuma_ufs_ext_diag[4], enuma_ufs_ext_diag[5],
                     static_cast<int32_t>(enuma_ufs_ext_diag[6]));
            tx_enqueue_str(c, line);
        }
        if (&native_ufs_readv_ops) {
            snprintf(line, sizeof(line),
                     "UFS_Q slots=%u zc=%u wzc=%u bounce=%u readv=%u batches=%u pkB=%u pkBusy=%u irqMode=%u irq=%u sleep=%u\r\n",
                     (&native_ufs_slots) ? native_ufs_slots : 0u,
                     (&native_ufs_zc_ops) ? native_ufs_zc_ops : 0u,
                     (&native_ufs_write_zc_ops) ? native_ufs_write_zc_ops : 0u,
                     (&native_ufs_bounce_ops) ? native_ufs_bounce_ops : 0u,
                     native_ufs_readv_ops,
                     (&native_ufs_readv_batches) ? native_ufs_readv_batches : 0u,
                     (&native_ufs_peak_batch) ? native_ufs_peak_batch : 0u,
                     (&native_ufs_peak_busy) ? native_ufs_peak_busy : 0u,
                     (&native_ufs_irq_mode) ? native_ufs_irq_mode : 0u,
                     (&native_ufs_irq_count) ? native_ufs_irq_count : 0u,
                     (&native_ufs_sleep_count) ? native_ufs_sleep_count : 0u);
            tx_enqueue_str(c, line);
        }
        if (&native_ufs_async_enabled) {
            snprintf(line, sizeof(line),
                     "UFS_ASYNC en=%u rb_async=%u r=%u w=%u err=%u pk=%u\r\n",
                     native_ufs_async_enabled,
                     (&enuma_rb_async_enabled) ? enuma_rb_async_enabled : 2u,
                     (&native_ufs_async_reads) ? native_ufs_async_reads : 0u,
                     (&native_ufs_async_writes) ? native_ufs_async_writes : 0u,
                     (&native_ufs_async_errors) ? native_ufs_async_errors : 0u,
                     (&native_ufs_async_peak) ? native_ufs_async_peak : 0u);
            tx_enqueue_str(c, line);
        }
        tx_enqueue_str(c, "=== END UFS ===\r\n");
    } else if (strcmp(cmd, "ufs-bench") == 0) {
        char line[192];
        if (!&enuma_ufs_bench_run) {
            tx_enqueue_str(c, "UFS_BENCH unavailable\r\n=== END UFS_BENCH ===\r\n");
        } else {
            uint32_t res[8] = {};
            const int rc = enuma_ufs_bench_run(res);
            snprintf(line, sizeof(line),
                     "UFS_BENCH ok=%u seq1=%u.%uMB/s seq8=%u.%uMB/s r4k1=%uIOPS(%uus) r4k16=%uIOPS(%u.%uMB/s) ms=%u rc=%d\r\n",
                     res[0], res[1] / 10u, res[1] % 10u, res[2] / 10u, res[2] % 10u,
                     res[3], res[4], res[5], res[6] / 10u, res[6] % 10u, res[7], rc);
            tx_enqueue_str(c, line);
            tx_enqueue_str(c, "=== END UFS_BENCH ===\r\n");
        }
    } else if (strcmp(cmd, "boot-timing") == 0) {
        char line[192];
        uint64_t t = 0ULL, up_ns = 0ULL;
        clock_get_uptime(&t);
        absolutetime_to_nanoseconds(t, &up_ns);
        const uint64_t cnt_ns = enuma_boot_timing_cntpct_to_ns(read_cntpct_el0());
        const uint64_t pre_xnu_ns = (cnt_ns > up_ns) ? (cnt_ns - up_ns) : 0ULL;
        const uint32_t pre_t = enuma_boot_timing_tenths(pre_xnu_ns);
        const uint32_t up_t = enuma_boot_timing_tenths(up_ns);
        const uint32_t tot_t = enuma_boot_timing_tenths(cnt_ns);
        snprintf(line, sizeof(line),
                 "BOOT_TIMING pre_xnu=%u.%us xnu_up=%u.%us cntpct=%u.%us\r\n",
                 pre_t / 10u, pre_t % 10u, up_t / 10u, up_t % 10u, tot_t / 10u, tot_t % 10u);
        tx_enqueue_str(c, line);
        if (g_boot_timing_inited) {
            const uint64_t pe_ns = g_boot_timing.marks_ns[ENUMA_BM_PE_INIT];
            for (unsigned i = 0u; i < ENUMA_BM_COUNT; ++i) {
                if (!g_boot_timing.marks_ns[i]) continue;
                const uint32_t mt = enuma_boot_timing_tenths(g_boot_timing.marks_ns[i]);
                if (pe_ns && g_boot_timing.marks_ns[i] >= pe_ns) {
                    const uint32_t rt = enuma_boot_timing_tenths(g_boot_timing.marks_ns[i] - pe_ns);
                    snprintf(line, sizeof(line), "BM %s=%u.%us (+%u.%us)\r\n",
                             enuma_boot_mark_name(i), mt / 10u, mt % 10u, rt / 10u, rt % 10u);
                } else {
                    snprintf(line, sizeof(line), "BM %s=%u.%us\r\n",
                             enuma_boot_mark_name(i), mt / 10u, mt % 10u);
                }
                tx_enqueue_str(c, line);
            }
        }
        if (&cs_native4k_bytes) {
            uint64_t r_ns = 0ULL, h_ns = 0ULL, w_ns = 0ULL;
            if (&cs_native4k_read_ticks) absolutetime_to_nanoseconds(cs_native4k_read_ticks, &r_ns);
            if (&cs_native4k_hash_ticks) absolutetime_to_nanoseconds(cs_native4k_hash_ticks, &h_ns);
            if (&cs_native4k_wall_ticks) absolutetime_to_nanoseconds(cs_native4k_wall_ticks, &w_ns);
            snprintf(line, sizeof(line),
                     "CS4K read_ms=%llu hash_ms=%llu wall_ms=%llu mb=%llu blobs=%lu par=%lu\r\n",
                     static_cast<unsigned long long>(r_ns / 1000000ULL),
                     static_cast<unsigned long long>(h_ns / 1000000ULL),
                     static_cast<unsigned long long>(w_ns / 1000000ULL),
                     static_cast<unsigned long long>(cs_native4k_bytes >> 20),
                     (&cs_native4k_ready_blobs) ? cs_native4k_ready_blobs : 0UL,
                     (&cs_native4k_parallel_blobs) ? cs_native4k_parallel_blobs : 0UL);
            tx_enqueue_str(c, line);
        }
        if (&native_ufs_verified_blocks) {
            const uint64_t vr_r_ms = (&native_ufs_read_ticks) ? (native_ufs_read_ticks / 19200ULL) : 0ULL;
            const uint64_t vr_v_ms = (&native_ufs_verify_ticks) ? (native_ufs_verify_ticks / 19200ULL) : 0ULL;
            snprintf(line, sizeof(line),
                     "UFS_VR read_ms=%llu verify_ms=%llu blks=%llu\r\n",
                     static_cast<unsigned long long>(vr_r_ms),
                     static_cast<unsigned long long>(vr_v_ms),
                     static_cast<unsigned long long>(native_ufs_verified_blocks));
            tx_enqueue_str(c, line);
        }
        tx_enqueue_str(c, "=== END BOOT_TIMING ===\r\n");
    } else if (strcmp(cmd, "dpu") == 0) {
        emit_dpu_probe(c);
        tx_enqueue_str(c, g_last_snap_dbg);
        tx_enqueue_str(c, "\r\n");
        tx_enqueue_str(c, "=== END DPU ===\r\n");
    } else if (strcmp(cmd, "fps") == 0) {
        char line[224];
        uint64_t ticks = 0ULL, ns = 0ULL;
        clock_get_uptime(&ticks);
        absolutetime_to_nanoseconds(ticks, &ns);
        const uint32_t up_s = static_cast<uint32_t>(ns / 1000000000ULL);
        const uint32_t up_ms = static_cast<uint32_t>((ns / 1000000ULL) % 1000ULL);
        const uint32_t flips = (&native_legacy_direct) ? native_legacy_direct[0] : 0u;
        const uint32_t slow = (&native_legacy_direct) ? native_legacy_direct[3] : 0u;
        const uint32_t maxus = (&native_legacy_direct) ? native_legacy_direct[4] : 0u;
        const uint32_t fb = (&native_legacy_direct) ? native_legacy_direct[7] : 0u;
        const uint32_t fw = (&native_legacy_direct) ? native_legacy_direct[9] : 0u;
        const uint32_t kick = (&native_legacy_swapstat) ? native_legacy_swapstat[7] : 0u;
        const uint32_t dir9 = (&native_legacy_swapstat) ? native_legacy_swapstat[9] : 0u;
        const uint32_t glvl = (&native_gpu_dcvs) ? native_gpu_dcvs[1] : 0u;
        const uint32_t gbusy = (&native_gpu_dcvs) ? native_gpu_dcvs[2] : 0u;
        const uint32_t coh = (&enuma_gpu_coherent_diag) ? enuma_gpu_coherent_diag : 0u;
        snprintf(line, sizeof(line),
                 "FPS up=%u.%03us flips=%u slow=%u maxus=%u fb=%u fw=%u kick=%u dir9=%u gpu_lvl=%u busy=%u%% coh=0x%x\r\n",
                 up_s, up_ms, flips, slow, maxus, fb, fw, kick, dir9, glvl, gbusy, coh);
        tx_enqueue_str(c, line);
        if (&native_adreno_fence_wait) {
            snprintf(line, sizeof(line),
                     "FENCE b=%u,%u,%u,%u,%u,%u,%u,%u\r\n",
                     native_adreno_fence_wait[0], native_adreno_fence_wait[1],
                     native_adreno_fence_wait[2], native_adreno_fence_wait[3],
                     native_adreno_fence_wait[4], native_adreno_fence_wait[5],
                     native_adreno_fence_wait[6], native_adreno_fence_wait[7]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_frame_dt_ring && &enuma_frame_dt_idx) {
            const uint32_t total = __atomic_load_n(&enuma_frame_dt_idx, __ATOMIC_ACQUIRE);
            const uint32_t since = total - g_fps_reset_idx;
            const uint32_t n = (since > 256u) ? 256u : since;
            const uint32_t idle = (&enuma_frame_dt_idle_gaps)
                ? (__atomic_load_n(&enuma_frame_dt_idle_gaps, __ATOMIC_RELAXED) - g_fps_reset_idle) : 0u;
            if (n > 0u) {
                uint32_t tmp[256];
                uint64_t sum_us = 0ULL;
                uint32_t j8 = 0u, j16 = 0u, j33 = 0u;
                const uint32_t start = total - n;
                for (uint32_t i = 0u; i < n; ++i) {
                    const uint32_t dt = enuma_frame_dt_ring[(start + i) & 255u];
                    tmp[i] = dt;
                    sum_us += dt;
                    if (dt > 8333u) j8++;
                    if (dt > 16667u) j16++;
                    if (dt > 33333u) j33++;
                }
                for (uint32_t i = 1u; i < n; ++i) {
                    const uint32_t key = tmp[i];
                    uint32_t j = i;
                    while (j > 0u && tmp[j - 1u] > key) {
                        tmp[j] = tmp[j - 1u];
                        --j;
                    }
                    tmp[j] = key;
                }
                const uint32_t avg_us = static_cast<uint32_t>(sum_us / n);
                const uint32_t avg_fps10 = (avg_us > 0u) ? (10000000u / avg_us) : 0u;
                uint32_t low1_cnt = n / 100u;
                if (low1_cnt < 1u) low1_cnt = 1u;
                uint64_t low1_sum = 0ULL;
                for (uint32_t i = n - low1_cnt; i < n; ++i) low1_sum += tmp[i];
                const uint32_t low1_us = static_cast<uint32_t>(low1_sum / low1_cnt);
                const uint32_t low1_fps10 = (low1_us > 0u) ? (10000000u / low1_us) : 0u;
                const uint32_t max_us = tmp[n - 1u];
                const uint32_t low01_fps10 = (max_us > 0u) ? (10000000u / max_us) : 0u;
                const uint32_t p50 = tmp[(n - 1u) * 50u / 100u];
                const uint32_t p95 = tmp[(n - 1u) * 95u / 100u];
                const uint32_t p99 = tmp[(n - 1u) * 99u / 100u];
                snprintf(line, sizeof(line),
                         "FRAMETIME n=%u avg=%u.%ufps(%u.%02ums) low1=%u.%ufps(%u.%02ums) low01=%u.%ufps(%u.%02ums)\r\n",
                         n,
                         avg_fps10 / 10u, avg_fps10 % 10u, avg_us / 1000u, (avg_us % 1000u) / 10u,
                         low1_fps10 / 10u, low1_fps10 % 10u, low1_us / 1000u, (low1_us % 1000u) / 10u,
                         low01_fps10 / 10u, low01_fps10 % 10u, max_us / 1000u, (max_us % 1000u) / 10u);
                tx_enqueue_str(c, line);
                snprintf(line, sizeof(line),
                         "FRAMETIME_P p50=%u.%02ums p95=%u.%02ums p99=%u.%02ums jank8/16/33=%u/%u/%u idle=%u\r\n",
                         p50 / 1000u, (p50 % 1000u) / 10u,
                         p95 / 1000u, (p95 % 1000u) / 10u,
                         p99 / 1000u, (p99 % 1000u) / 10u,
                         j8, j16, j33, idle);
                tx_enqueue_str(c, line);
            } else {
                snprintf(line, sizeof(line), "FRAMETIME n=0 idle=%u\r\n", idle);
                tx_enqueue_str(c, line);
            }
        }
        tx_enqueue_str(c, "=== END FPS ===\r\n");
    } else if (strcmp(cmd, "fps-reset") == 0) {
        if (&enuma_frame_dt_idx) g_fps_reset_idx = __atomic_load_n(&enuma_frame_dt_idx, __ATOMIC_ACQUIRE);
        if (&enuma_frame_dt_idle_gaps) g_fps_reset_idle = __atomic_load_n(&enuma_frame_dt_idle_gaps, __ATOMIC_RELAXED);
        tx_enqueue_str(c, "OK fps-reset\r\n");
    } else if (strncmp(cmd, "dfps", 4) == 0) {
        char line[192];
        int rc = 0;
        if (strcmp(cmd, "dfps 60") == 0 && &enuma_dfps_apply_hz) {
            rc = enuma_dfps_apply_hz(60u);
        } else if (strcmp(cmd, "dfps 120") == 0 && &enuma_dfps_apply_hz) {
            rc = enuma_dfps_apply_hz(120u);
        } else if (strcmp(cmd, "dfps stress") == 0 && &enuma_dfps_apply_hz) {
            for (unsigned i = 0u; i < 50u; ++i) {
                rc = enuma_dfps_apply_hz((i & 1u) ? 120u : 60u);
                if (rc != 0) break;
                IOSleep(16u);
            }
            if (rc == 0) (void)enuma_dfps_apply_hz(120u);
        }
        uint32_t dd[8] = {};
        if (&enuma_dfps_get_diag) enuma_dfps_get_diag(dd);
        snprintf(line, sizeof(line),
                 "DFPS rc=%d hz=%u vb_us=%u to60=%u to120=%u vt=%u/%u rb=%u en=%u\r\n",
                 rc, dd[0], dd[1], dd[2], dd[3], dd[4], dd[5], dd[6], dd[7]);
        tx_enqueue_str(c, line);
    } else if (strcmp(cmd, "audio") == 0) {
        char line[192];
        if (&enuma_audio_diag) {
            snprintf(line, sizeof(line),
                     "AUDIO st=%u amps=%u/8 amp_rc=%d lpass=%u lpass_rc=%d mute=%u vol_q8=%d apr_tx=%u\r\n",
                     enuma_audio_diag[0], enuma_audio_diag[1], static_cast<int32_t>(enuma_audio_diag[2]),
                     enuma_audio_diag[3], static_cast<int32_t>(enuma_audio_diag[4]),
                     enuma_audio_diag[5], static_cast<int32_t>(enuma_audio_diag[6]), enuma_audio_diag[7]);
            tx_enqueue_str(c, line);
            if (&enuma_audio_hal_diag) {
                snprintf(line, sizeof(line),
                         "AUDIO_HAL pub=0x%x run=%u vol=%u mute=%u sio=%u ctrl=%u\r\n",
                         enuma_audio_hal_diag[0], enuma_audio_hal_diag[1], enuma_audio_hal_diag[2],
                         enuma_audio_hal_diag[3], enuma_audio_hal_diag[4], enuma_audio_hal_diag[5]);
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_uc_diag) {
                snprintf(line, sizeof(line),
                         "AUDIO_UC open=%u sio=%u stop=%u wr=%u fr=%u clk=%u\r\n",
                         __atomic_load_n(&enuma_audio_uc_diag[0], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_uc_diag[1], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_uc_diag[2], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_uc_diag[3], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_uc_diag[4], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_uc_diag[5], __ATOMIC_RELAXED));
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_otp_diag) {
                snprintf(line, sizeof(line),
                         "AUDIO_OTP ok=%u/8 id=0x%02x amps_pwr=%u io_act=%u\r\n",
                         __atomic_load_n(&enuma_audio_otp_diag[0], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_otp_diag[1], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_otp_diag[2], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_otp_diag[3], __ATOMIC_RELAXED));
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_halo_diag) {
                snprintf(line, sizeof(line),
                         "AUDIO_HALO ok=%u/8 fail=0x%x rc=%d en=%u\r\n",
                         __atomic_load_n(&enuma_audio_halo_diag[0], __ATOMIC_RELAXED),
                         __atomic_load_n(&enuma_audio_halo_diag[1], __ATOMIC_RELAXED),
                         static_cast<int>(__atomic_load_n(&enuma_audio_halo_diag[2], __ATOMIC_RELAXED)),
                         __atomic_load_n(&enuma_audio_halo_diag[3], __ATOMIC_RELAXED));
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_get_spin_diag) {
                uint32_t sp[6] = {0u, 0u, 0u, 0u, 0u, 0u};
                enuma_audio_get_spin_diag(sp);
                const uint32_t rm = sp[2];
                snprintf(line, sizeof(line),
                         "AUDIO_SPIN mode=%u ovr=%u orient=%u rmask=0x%02x sw=%u xfade=%u map=BRH:%c,BLH:%c,BRL:%c,BLL:%c,TRH:%c,TLH:%c,TLL:%c,TRL:%c\r\n",
                         sp[0], sp[4], sp[1], rm, sp[3], sp[5],
                         (rm & (1u << 0)) ? 'R' : 'L',
                         (rm & (1u << 1)) ? 'R' : 'L',
                         (rm & (1u << 2)) ? 'R' : 'L',
                         (rm & (1u << 3)) ? 'R' : 'L',
                         (rm & (1u << 4)) ? 'R' : 'L',
                         (rm & (1u << 5)) ? 'R' : 'L',
                         (rm & (1u << 6)) ? 'R' : 'L',
                         (rm & (1u << 7)) ? 'R' : 'L');
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_get_pil_diag) {
                uint32_t pil[4] = {0u, 0u, 0u, 0u};
                enuma_audio_get_pil_diag(pil);
                snprintf(line, sizeof(line),
                         "AUDIO_PIL sub=%u r0=0x%x r1=0x%x smp2p=0x%x\r\n",
                         pil[0], pil[1], pil[2], pil[3]);
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_get_apr_diag) {
                uint32_t apr[6] = {0u, 0u, 0u, 0u, 0u, 0u};
                enuma_audio_get_apr_diag(apr);
                snprintf(line, sizeof(line),
                         "AUDIO_APR rx=%u op=0x%x st=0x%x map=0x%x copp=%u rcid=%u riids=%u\r\n",
                         apr[0], apr[1], apr[2], apr[3], (apr[4] >> 16) & 0xFFFFu, apr[4] & 0xFFFFu, apr[5]);
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_get_glink_diag) {
                uint32_t gl[11] = {};
                enuma_audio_get_glink_diag(gl);
                snprintf(line, sizeof(line),
                         "AUDIO_GLINK ring=[%u,%u,%u,%u] reuse=%u txd=%u txo=%u perr=%u derr=%u core=%u smp2p=0x%x fatal=%u\r\n",
                         gl[0], gl[1], gl[2], gl[3], gl[4], gl[5], gl[6], gl[7], gl[8], gl[9],
                         gl[10], (gl[10] & 1u) ? 1u : 0u);
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_adsp_crash && enuma_audio_adsp_crash[0] != '\0') {
                snprintf(line, sizeof(line), "AUDIO_CRASH %.127s\r\n", enuma_audio_adsp_crash);
                tx_enqueue_str(c, line);
            }
        } else {
            tx_enqueue_str(c, "AUDIO not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO ===\r\n");
    } else if (strcmp(cmd, "audio-retry") == 0) {
        char line[96];
        if (&enuma_audio_retry_lpass) {
            const int rc = enuma_audio_retry_lpass();
            snprintf(line, sizeof(line), "AUDIO_RETRY rc=%d\r\n", rc);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "AUDIO_RETRY not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO-RETRY ===\r\n");
    } else if (strcmp(cmd, "audio-tone") == 0) {
        char line[96];
        if (&enuma_audio_play_test_tone) {
            const int rc = enuma_audio_play_test_tone(440u, 200u);
            snprintf(line, sizeof(line), "AUDIO_TONE rc=%d\r\n", rc);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "AUDIO_TONE not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO-TONE ===\r\n");
    } else if (strcmp(cmd, "audio-pcm-only") == 0) {
        char line[96];
        if (&enuma_audio_test_pcm_only) {
            uint32_t done = 0u;
            const int rc = enuma_audio_test_pcm_only(440u, 200u, &done);
            snprintf(line, sizeof(line), "AUDIO_PCM_ONLY rc=%d done=%u\r\n", rc, done);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "AUDIO_PCM_ONLY not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO-PCM-ONLY ===\r\n");
    } else if (strcmp(cmd, "audio-amp-on") == 0) {
        char line[96];
        if (&enuma_audio_test_amp_power) {
            const int rc = enuma_audio_test_amp_power(1);
            snprintf(line, sizeof(line), "AUDIO_AMP_ON rc=%d\r\n", rc);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "AUDIO_AMP_ON not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO-AMP-ON ===\r\n");
    } else if (strncmp(cmd, "audio-mic", 9u) == 0 && (cmd[9] == '\0' || cmd[9] == ' ')) {
        char line[192];
        if (&enuma_audio_mic_test && enuma_audio_mic_diag) {
            uint32_t dmic = 0u, ms = 400u;
            const char *p = cmd + 9;
            while (*p == ' ') p++;
            if (*p >= '0' && *p <= '3') {
                dmic = static_cast<uint32_t>(*p - '0');
                while (*p && *p != ' ') p++;
                while (*p == ' ') p++;
            }
            if (*p >= '0' && *p <= '9') {
                uint32_t v = 0u;
                while (*p >= '0' && *p <= '9') { v = v * 10u + static_cast<uint32_t>(*p - '0'); p++; }
                if (v >= 50u && v <= 2000u) ms = v;
            }
            const int rc = enuma_audio_mic_test(dmic, ms);
            snprintf(line, sizeof(line),
                     "AUDIO_MIC rc=%d st=%u tsub=%u dmic=%u sub=%u done=%u bytes=%u fr=%u peak=%u nz=%u mean=%u map=0x%x copp=%u s01=0x%08x op=0x%x ast=0x%x\r\n",
                     rc, enuma_audio_mic_diag[1], enuma_audio_mic_diag[15], enuma_audio_mic_diag[2],
                     enuma_audio_mic_diag[3], enuma_audio_mic_diag[4],
                     enuma_audio_mic_diag[5], enuma_audio_mic_diag[6],
                     enuma_audio_mic_diag[7], enuma_audio_mic_diag[8],
                     enuma_audio_mic_diag[9], enuma_audio_mic_diag[10],
                     enuma_audio_mic_diag[11], enuma_audio_mic_diag[12],
                     enuma_audio_mic_diag[13], enuma_audio_mic_diag[14]);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "AUDIO_MIC not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO-MIC ===\r\n");
    } else if (strncmp(cmd, "fw-open ", 8u) == 0) {
        handle_fw_open(c, cmd + 8);
    } else if (strncmp(cmd, "fw-hex ", 7u) == 0) {
        handle_fw_hex(c, cmd + 7);
    } else if (strcmp(cmd, "fw-close") == 0) {
        handle_fw_close(c);
    } else if (strcmp(cmd, "temp") == 0) {
        char line[256];
        snprintf(line, sizeof(line),
                 "TEMP active=%u th=%u tr=%u v0=0x%04x v1=0x%03x | silver=%d.%dC gp=%d.%dC gpu=%d.%dC ddr=%d.%dC wlan=%d.%dC soc_max=%d.%dC batt=%d.%dC | cap cpu=%u/%u/%uM gpu=%u boost=%u fcc=%u\r\n",
                 enuma_thermal_state.active, enuma_thermal_state.level, enuma_thermal_state.transitions,
                 enuma_thermal_state.valid_mask0, enuma_thermal_state.valid_mask1,
                 enuma_thermal_state.t_silver_dc / 10, (enuma_thermal_state.t_silver_dc >= 0 ? enuma_thermal_state.t_silver_dc : -enuma_thermal_state.t_silver_dc) % 10,
                 enuma_thermal_state.t_gold_prime_dc / 10, (enuma_thermal_state.t_gold_prime_dc >= 0 ? enuma_thermal_state.t_gold_prime_dc : -enuma_thermal_state.t_gold_prime_dc) % 10,
                 enuma_thermal_state.t_gpu_dc / 10, (enuma_thermal_state.t_gpu_dc >= 0 ? enuma_thermal_state.t_gpu_dc : -enuma_thermal_state.t_gpu_dc) % 10,
                 enuma_thermal_state.t_ddr_dc / 10, (enuma_thermal_state.t_ddr_dc >= 0 ? enuma_thermal_state.t_ddr_dc : -enuma_thermal_state.t_ddr_dc) % 10,
                 enuma_thermal_state.t_wlan_dc / 10, (enuma_thermal_state.t_wlan_dc >= 0 ? enuma_thermal_state.t_wlan_dc : -enuma_thermal_state.t_wlan_dc) % 10,
                 enuma_thermal_state.t_soc_max_dc / 10, (enuma_thermal_state.t_soc_max_dc >= 0 ? enuma_thermal_state.t_soc_max_dc : -enuma_thermal_state.t_soc_max_dc) % 10,
                 enuma_thermal_state.t_batt_dc / 10, (enuma_thermal_state.t_batt_dc >= 0 ? enuma_thermal_state.t_batt_dc : -enuma_thermal_state.t_batt_dc) % 10,
                 enuma_thermal_state.cpu_max_khz[0] / 1000u, enuma_thermal_state.cpu_max_khz[1] / 1000u,
                 enuma_thermal_state.cpu_max_khz[2] / 1000u, enuma_thermal_state.gpu_max_perf,
                 enuma_thermal_state.allow_boost, enuma_thermal_state.chg_max_fcc_ma);
        tx_enqueue_str(c, line);
        tx_enqueue_str(c, "=== END TEMP ===\r\n");
    } else if (strcmp(cmd, "wifi") == 0) {
        char line[192];
        if (&enuma_wifi_ath11k_active && enuma_wifi_ath11k_active() && &enuma_wifi_stack_snapshot) {
            static char ath_snap[4096];
            enuma_wifi_stack_snapshot(ath_snap, sizeof(ath_snap));
            tx_enqueue_str(c, ath_snap);
        }
        if (&enuma_wifi_diag) {
            snprintf(line, sizeof(line),
                     "WIFI st=%u rc=%d vid=0x%08x bar0=0x%x mhi=0x%08x ee=%u mst=%u rdy=%u\r\n",
                     enuma_wifi_diag[0], static_cast<int32_t>(enuma_wifi_diag[1]),
                     enuma_wifi_diag[2], enuma_wifi_diag[3], enuma_wifi_diag[4],
                     enuma_wifi_diag[5], enuma_wifi_diag[6], enuma_wifi_diag[7]);
            tx_enqueue_str(c, line);
            if (&enuma_wifi_bar0_dump) {
                snprintf(line, sizeof(line),
                         "WIFI BAR0 [0]=0x%08x [8]=0x%08x [28]=0x%08x [48]=0x%08x [100]=0x%08x [108]=0x%08x iatu0=0x%08x rc_cmd=0x%08x\r\n",
                         enuma_wifi_bar0_dump[0], enuma_wifi_bar0_dump[1],
                         enuma_wifi_bar0_dump[2], enuma_wifi_bar0_dump[3],
                         enuma_wifi_bar0_dump[4], enuma_wifi_bar0_dump[5],
                         enuma_wifi_bar0_dump[6], enuma_wifi_bar0_dump[7]);
                tx_enqueue_str(c, line);
                if (enuma_wifi_diag[0] >= 8u) {
                    snprintf(line, sizeof(line),
                             "WIFI QMI qrtr_rx=%u wlfw_port=%u qmi_st=%u\r\n",
                             (enuma_wifi_bar0_dump[4] >> 16) & 0xFFFFu,
                             enuma_wifi_bar0_dump[4] & 0xFFFFu,
                             enuma_wifi_bar0_dump[5]);
                    tx_enqueue_str(c, line);
                    if (enuma_wifi_bar0_dump[5] == 12u) {
                        snprintf(line, sizeof(line),
                                 "WIFI WMI rx=%u last=0x%04x ce3_hp=%u ce3_tp=%u ce2_tp=%u eid=%u\r\n",
                                 (enuma_wifi_bar0_dump[0] >> 16) & 0xFFFFu,
                                 enuma_wifi_bar0_dump[0] & 0xFFFFu,
                                 (enuma_wifi_bar0_dump[1] >> 24) & 0xFFu,
                                 (enuma_wifi_bar0_dump[1] >> 16) & 0xFFu,
                                 (enuma_wifi_bar0_dump[1] >> 8) & 0xFFu,
                                 enuma_wifi_bar0_dump[1] & 0xFFu);
                        tx_enqueue_str(c, line);
                        if (&enuma_wifi_scan_diag && &enuma_wifi_wmi_hist) {
                            snprintf(line, sizeof(line),
                                     "WIFI_SCAN sevt=%u type=0x%x rsn=0x%x mgmt=%u hist=%x,%x,%x,%x,%x,%x,%x,%x\r\n",
                                     enuma_wifi_scan_diag[0], enuma_wifi_scan_diag[1],
                                     enuma_wifi_scan_diag[2], enuma_wifi_scan_diag[3],
                                     enuma_wifi_wmi_hist[8], enuma_wifi_wmi_hist[9],
                                     enuma_wifi_wmi_hist[10], enuma_wifi_wmi_hist[11],
                                     enuma_wifi_wmi_hist[12], enuma_wifi_wmi_hist[13],
                                     enuma_wifi_wmi_hist[14], enuma_wifi_wmi_hist[15]);
                            tx_enqueue_str(c, line);
                        }
                    }
                }
            }
        } else {
            tx_enqueue_str(c, "WIFI not linked\r\n");
        }
        if (&enuma_wifi_net_diag) {
            snprintf(line, sizeof(line),
                     "WIFI_NET att=%u pwr=%u st=%u ioctl=%u last=%u scan=%u rx=%u tx=%u\r\n",
                     enuma_wifi_net_diag[0], enuma_wifi_net_diag[1],
                     enuma_wifi_net_diag[2], enuma_wifi_net_diag[3],
                     enuma_wifi_net_diag[4], enuma_wifi_net_diag[5],
                     enuma_wifi_net_diag[6], enuma_wifi_net_diag[7]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_wifi_assoc_diag) {
            snprintf(line, sizeof(line),
                     "WIFI_ASSOC st=%u wt=%u freq=%u flg=0x%x sts=0x%x wpa=0x%x cred=%u/%u fail=%u\r\n",
                     enuma_wifi_assoc_diag[0], enuma_wifi_assoc_diag[1],
                     enuma_wifi_assoc_diag[2], enuma_wifi_assoc_diag[3],
                     enuma_wifi_assoc_diag[4], enuma_wifi_assoc_diag[5],
                     (enuma_wifi_assoc_diag[6] >> 16) & 0xFFFFu,
                     enuma_wifi_assoc_diag[6] & 0xFFFFu,
                     enuma_wifi_assoc_diag[7]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_wifi_net_format_bss_list) {
            char bss_line[384];
            if (enuma_wifi_net_format_bss_list(bss_line, sizeof(bss_line)) > 0) {
                tx_enqueue_str(c, bss_line);
            }
        }
        // Dump valid apps-smmu SMRs (read-only, capped so tx_ring never truncates === END WIFI ===).
        const uint32_t idr0 = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR0);
        const uint32_t idr1 = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR1);
        const bool exids = ((idr0 >> 8) & 1u) != 0u;
        uint32_t nsmr = idr0 & 0xFFu;
        if (nsmr == 0u || nsmr > 128u) nsmr = 128u;
        const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
        const uint32_t cbb = (1u << (((idr1 >> 28) & 0x7u) + 1u)) * pg;
        snprintf(line, sizeof(line), "SMMU idr0=0x%08x idr1=0x%08x nsmr=%u cb6_sctlr=0x%x\r\n",
                 idr0, idr1, nsmr, usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, cbb + 6u * pg));
        tx_enqueue_str(c, line);
        uint32_t printed_smrs = 0u;
        for (uint32_t i = 0; i < nsmr && printed_smrs < 24u; ++i) {
            const uint32_t smr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_SMR(i));
            const uint32_t s2cr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_S2CR(i));
            const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & SM8250_SMMU_SMR_VALID) != 0u);
            if (!valid) continue;
            const uint32_t cb = s2cr & 0xFFu;
            const uint32_t sctlr = (cb < 16u) ? usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, cbb + cb * pg) : 0xDEADu;
            snprintf(line, sizeof(line), "SMMU[%u] smr=0x%08x s2cr=0x%08x cb=%u sctlr=0x%x\r\n",
                     i, smr, s2cr, cb, sctlr);
            tx_enqueue_str(c, line);
            ++printed_smrs;
        }
        tx_enqueue_str(c, "=== END WIFI ===\r\n");
    } else if (strcmp(cmd, "wifi-scan") == 0) {
        if (&enuma_wifi_ath11k_active && enuma_wifi_ath11k_active() && &enuma_wifi_stack_scan_now) {
            int n = enuma_wifi_stack_scan_now();
            char sb[64];
            snprintf(sb, sizeof(sb), "WIFI_SCAN_NOW bss=%d\r\n", n);
            tx_enqueue_str(c, sb);
        } else if (&enuma_wifi_trigger_scan) {
            enuma_wifi_trigger_scan();
            tx_enqueue_str(c, "OK wifi-scan\r\n");
        } else {
            tx_enqueue_str(c, "WIFI_SCAN not linked\r\n");
        }
        tx_enqueue_str(c, "=== END WIFI-SCAN ===\r\n");
    } else if (strcmp(cmd, "aks") == 0) {
        if (&enuma_aks_get_diag) {
            uint32_t ad[6] = {};
            enuma_aks_get_diag(ad);
            char line[192];
            snprintf(line, sizeof(line),
                     "AKS init=%u has_pw=%u locked=%u sls=%u bypass=%u gen=%u\r\n",
                     ad[0], ad[1], ad[2], ad[3], ad[4], ad[5]);
            tx_enqueue_str(c, line);
            if (&enuma_aks_get_call_diag) {
                uint64_t masks[2] = {};
                uint32_t u[7] = {};
                enuma_aks_get_call_diag(masks, u);
                snprintf(line, sizeof(line),
                         "AKS_IO calls=%u errs=%u open=%u last=0x%x/0x%x err=0x%x/0x%x mask=0x%llx:%llx\r\n",
                         u[0], u[1], u[6], u[2], u[3], u[4], u[5],
                         (unsigned long long)masks[1], (unsigned long long)masks[0]);
                tx_enqueue_str(c, line);
            }
            if (&enuma_aks_get_ext_diag) {
                uint64_t acm_mask = 0ULL;
                uint32_t au[8] = {};
                enuma_aks_get_ext_diag(&acm_mask, au);
                snprintf(line, sizeof(line),
                         "ACM_IO cmds=%u miss=%u(r=%u) sys=%u last=c%u/dt%u/ct%u/rc%d mask=0x%llx\r\n",
                         au[0], au[1], au[2], au[7], au[3], au[5], au[6],
                         static_cast<int32_t>(au[4]), (unsigned long long)acm_mask);
                tx_enqueue_str(c, line);
            }
        } else {
            tx_enqueue_str(c, "AKS unavail\r\n");
        }
        if (&enuma_faceid_get_diag) {
            uint32_t fd[4] = {};
            enuma_faceid_get_diag(fd);
            char fline[96];
            snprintf(fline, sizeof(fline), "FACEID en=%u state=%u tpl=%u fail=%u\r\n",
                     fd[0], fd[1], fd[2], fd[3]);
            tx_enqueue_str(c, fline);
        }
        tx_enqueue_str(c, "=== END AKS ===\r\n");
    } else if (strcmp(cmd, "bb") == 0 || strcmp(cmd, "bb online") == 0 ||
               strcmp(cmd, "bb lpm") == 0 || strncmp(cmd, "bb op ", 6) == 0 ||
               strcmp(cmd, "bb pdc-act") == 0 || strcmp(cmd, "bb pdc-act hw") == 0 ||
               strcmp(cmd, "bb pdc-act sw") == 0 || strcmp(cmd, "bb uim-act") == 0 ||
               strcmp(cmd, "bb probe") == 0 || strcmp(cmd, "bb reboot-mdm") == 0 ||
               strcmp(cmd, "bb nettest") == 0 ||
               strncmp(cmd, "bb at ", 6) == 0) {
        char line[256];
        if (strncmp(cmd, "bb at ", 6) == 0) {
            const char *arg = cmd + 6;
            if (*arg >= '0' && *arg <= '9' && arg[1] == '\0' && &enuma_baseband_dun_at) {
                int idx = static_cast<int>(*arg - '0');
                int rc = enuma_baseband_dun_at(idx);
                snprintf(line, sizeof(line), "BB_CMD at=%d rc=%d\r\n", idx, rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_CMD at invalid\r\n");
            }
        } else if (strcmp(cmd, "bb uim-act") == 0) {
            if (&enuma_baseband_uim_activate) {
                int rc = enuma_baseband_uim_activate();
                snprintf(line, sizeof(line), "BB_CMD uim-act rc=%d\r\n", rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_CMD uim-act unavail\r\n");
            }
        } else if (strcmp(cmd, "bb probe") == 0) {
            if (&enuma_baseband_refresh_probe) {
                int rc = enuma_baseband_refresh_probe();
                snprintf(line, sizeof(line), "BB_CMD probe rc=%d\r\n", rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_CMD probe unavail\r\n");
            }
        } else if (strcmp(cmd, "bb nettest") == 0) {
            if (&enuma_baseband_run_nettest) {
                int rc = enuma_baseband_run_nettest();
                snprintf(line, sizeof(line), "BB_NETTEST started rc=%d\r\n", rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_NETTEST unavail\r\n");
            }
        } else if (strcmp(cmd, "bb pdc-act") == 0 || strcmp(cmd, "bb pdc-act hw") == 0 ||
            strcmp(cmd, "bb pdc-act sw") == 0) {
            uint8_t which = (strcmp(cmd, "bb pdc-act hw") == 0) ? 0u :
                            ((strcmp(cmd, "bb pdc-act sw") == 0) ? 1u : 2u);
            if (&enuma_baseband_pdc_activate) {
                int rc = enuma_baseband_pdc_activate(which);
                snprintf(line, sizeof(line), "BB_CMD pdc-act which=%u rc=%d\r\n", (unsigned)which, rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_CMD pdc-act unavail\r\n");
            }
        } else if (strcmp(cmd, "bb reboot-mdm") == 0) {
            if (&enuma_baseband_reboot_modem) {
                int rc = enuma_baseband_reboot_modem();
                snprintf(line, sizeof(line), "BB_CMD reboot-mdm rc=%d\r\n", rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_CMD reboot-mdm unavail\r\n");
            }
        } else if (strcmp(cmd, "bb online") == 0) {
            if (&enuma_baseband_set_online) {
                int rc = enuma_baseband_set_online();
                snprintf(line, sizeof(line), "BB_CMD online rc=%d\r\n", rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_CMD online unavail\r\n");
            }
        } else if (strcmp(cmd, "bb lpm") == 0) {
            if (&enuma_baseband_request_op_mode) {
                int rc = enuma_baseband_request_op_mode(1u);
                snprintf(line, sizeof(line), "BB_CMD lpm rc=%d\r\n", rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_CMD lpm unavail\r\n");
            }
        } else if (strncmp(cmd, "bb op ", 6) == 0) {
            const char *arg = cmd + 6;
            if (*arg >= '0' && *arg <= '9' && arg[1] == '\0' && &enuma_baseband_request_op_mode) {
                uint8_t mode = static_cast<uint8_t>(*arg - '0');
                int rc = enuma_baseband_request_op_mode(mode);
                snprintf(line, sizeof(line), "BB_CMD op=%u rc=%d\r\n", (unsigned)mode, rc);
                tx_enqueue_str(c, line);
            } else {
                tx_enqueue_str(c, "BB_CMD op invalid\r\n");
            }
        }
        if (&enuma_baseband_diag) {
            snprintf(line, sizeof(line),
                     "BB st=%u rc=%d vid=0x%08x bar0=0x%x mhi=0x%08x ee=%u mst=%u rdy=%u\r\n",
                     enuma_baseband_diag[0], static_cast<int32_t>(enuma_baseband_diag[1]),
                     enuma_baseband_diag[2], enuma_baseband_diag[3], enuma_baseband_diag[4],
                     enuma_baseband_diag[5], enuma_baseband_diag[6], enuma_baseband_diag[7]);
            tx_enqueue_str(c, line);
            if (&enuma_baseband_bhi_diag) {
                snprintf(line, sizeof(line),
                         "BB_BHI off=0x%x vfs=%d fat=%d st=0x%08x err=0x%08x fsr=0x%x simg=%u rid=%u\r\n",
                         enuma_baseband_bhi_diag[0], static_cast<int32_t>(enuma_baseband_bhi_diag[1]),
                         static_cast<int32_t>(enuma_baseband_bhi_diag[2]), enuma_baseband_bhi_diag[3],
                         enuma_baseband_bhi_diag[4], enuma_baseband_bhi_diag[5],
                         enuma_baseband_bhi_diag[6], enuma_baseband_bhi_diag[7]);
                tx_enqueue_str(c, line);
            }
            if (&enuma_baseband_mhi_diag) {
                snprintf(line, sizeof(line),
                         "BB_MHI pbl_st=0x%08x cfg0=0x%08x dbase=0x%08x rst=0x%x ch=0x%08x cc=0x%08x h=%u rx=%u tx=%u\r\n",
                         enuma_baseband_mhi_diag[0], enuma_baseband_mhi_diag[1],
                         enuma_baseband_mhi_diag[2], enuma_baseband_mhi_diag[3],
                         enuma_baseband_mhi_diag[4], enuma_baseband_mhi_diag[5],
                         enuma_baseband_mhi_diag[6],
                         (enuma_baseband_mhi_diag[7] >> 16) & 0xFFFFu,
                         enuma_baseband_mhi_diag[7] & 0xFFFFu);
                tx_enqueue_str(c, line);
            }
            if (&enuma_baseband_get_data_line) {
                char data_line[512];
                if (enuma_baseband_get_data_line(data_line, sizeof(data_line)) > 0) {
                    tx_enqueue_str(c, data_line);
                    tx_enqueue_str(c, "\r\n");
                }
            }
            if (&enuma_baseband_get_snap_lines) {
                char snap_buf[3072];
                if (enuma_baseband_get_snap_lines(snap_buf, sizeof(snap_buf)) > 0) {
                    tx_enqueue_str(c, snap_buf);
                }
            }
            if (&enuma_cc_get_diag_line) {
                char cc_buf[1280];
                if (enuma_cc_get_diag_line(cc_buf, sizeof(cc_buf)) > 0) {
                    tx_enqueue_str(c, cc_buf);
                    tx_enqueue_str(c, "\r\n");
                }
            }
            if (&enuma_baseband_get_probe_line) {
                char probe_line[512];
                if (enuma_baseband_get_probe_line(probe_line, sizeof(probe_line)) > 0) {
                    tx_enqueue_str(c, probe_line);
                    tx_enqueue_str(c, "\r\n");
                }
            }
            if (&enuma_gnss_get_diag_line && enuma_gnss_get_diag_line(line, sizeof(line)) > 0) {
                tx_enqueue_str(c, line);
                tx_enqueue_str(c, "\r\n");
            }
        } else {
            tx_enqueue_str(c, "BB not linked\r\n");
        }
        tx_enqueue_str(c, "=== END BB ===\r\n");
    } else if (strcmp(cmd, "gnss") == 0 || strncmp(cmd, "gnss ", 5) == 0) {
        char line[192];
        if (strcmp(cmd, "gnss start") == 0 && &enuma_gnss_self_test) {
            int rc = enuma_gnss_self_test(1);
            snprintf(line, sizeof(line), "GNSS_CMD start rc=%d\r\n", rc);
            tx_enqueue_str(c, line);
        } else if (strcmp(cmd, "gnss stop") == 0 && &enuma_gnss_self_test) {
            int rc = enuma_gnss_self_test(0);
            snprintf(line, sizeof(line), "GNSS_CMD stop rc=%d\r\n", rc);
            tx_enqueue_str(c, line);
        }
        if (&enuma_gnss_get_diag_line && enuma_gnss_get_diag_line(line, sizeof(line)) > 0) {
            tx_enqueue_str(c, line);
            tx_enqueue_str(c, "\r\n");
        } else {
            tx_enqueue_str(c, "GNSS not linked\r\n");
        }
        tx_enqueue_str(c, "=== END GNSS ===\r\n");
    } else if (strcmp(cmd, "sensor") == 0) {
        struct {
            int32_t state; uint8_t slpi_ready, fastrpc_open, qrtr_open, reserved;
            uint32_t fastrpc_reqs, qrtr_rx;
            int32_t accel_mg[3], gyro_mdps[3], als_mlux;
            uint32_t orient, hid_accel_cnt, hid_orient_cnt, hid_als_cnt;
            int32_t err, frpc_last_err, attach_rc, attach_dsp_ret;
            uint32_t smmu_gfsr, smmu_gfsynr0, smmu_gfsynr1;
            int8_t persist_mounted; uint8_t pad_tail[3];
        } st = {};
        if (&enuma_sensors_get_telemetry) {
            enuma_sensors_get_telemetry(&st);
            char line[320];
            snprintf(line, sizeof(line),
                     "SENSOR st=%d err=%d rdy=%u frpc=%u(%u) qrtr=%u(%u) "
                     "accel=%d,%d,%d gyro=%d,%d,%d als_mlux=%d orient=%u "
                     "hid=%u/%u/%u frpc_err=%d att=%d/%d smmu=0x%x/0x%x/0x%x persist=%d\r\n",
                     st.state, st.err, st.slpi_ready, st.fastrpc_open, st.fastrpc_reqs,
                     st.qrtr_open, st.qrtr_rx,
                     st.accel_mg[0], st.accel_mg[1], st.accel_mg[2],
                     st.gyro_mdps[0], st.gyro_mdps[1], st.gyro_mdps[2],
                     st.als_mlux, st.orient,
                     st.hid_accel_cnt, st.hid_orient_cnt, st.hid_als_cnt,
                     st.frpc_last_err, st.attach_rc, st.attach_dsp_ret,
                     st.smmu_gfsr, st.smmu_gfsynr0, st.smmu_gfsynr1,
                     (int)st.persist_mounted);
            tx_enqueue_str(c, line);
            if (&enuma_sensors_get_frpc_trace) {
                const char *tr = enuma_sensors_get_frpc_trace();
                if (tr && tr[0]) {
                    tx_enqueue_str(c, "FRPC_TRACE:\r\n");
                    tx_enqueue_str(c, tr);
                }
            }
        } else {
            tx_enqueue_str(c, "SENSOR not linked\r\n");
        }
        if (&enuma_prox_diag != nullptr) {
            char line[128];
            snprintf(line, sizeof(line),
                     "PROX near=%u adc=%u dem=%u ev=%u sub=%u hid=%u/%u mode=%u\r\n",
                     enuma_prox_diag[0], enuma_prox_diag[1], enuma_prox_diag[2],
                     enuma_prox_diag[3], enuma_prox_diag[4],
                     (&native_prox_hid_reports != nullptr) ? native_prox_hid_reports[0] : 0u,
                     (&native_prox_hid_reports != nullptr) ? native_prox_hid_reports[1] : 0u,
                     (&native_prox_hid_reports != nullptr) ? native_prox_hid_reports[2] : 0u);
            tx_enqueue_str(c, line);
        }
        tx_enqueue_str(c, "=== END SENSOR ===\r\n");
    } else if (strncmp(cmd, "orient ", 7) == 0) {
        const char *p = cmd + 7;
        while (*p == ' ' || *p == '\t') ++p;
        if (!&enuma_slpi_inject_orient) {
            tx_enqueue_str(c, "ERR_ORIENT_NOT_LINKED\r\n");
        } else if (strncmp(p, "auto", 4) == 0 && (p[4] == '\0' || p[4] == ' ' || p[4] == '\t')) {
            const int rc = enuma_slpi_inject_orient(0u);
            char line[64];
            snprintf(line, sizeof(line), "ORIENT_OK o=auto rc=%d\r\n", rc);
            tx_enqueue_str(c, line);
        } else if (p[0] < '1' || p[0] > '4' || (p[1] != '\0' && p[1] != ' ' && p[1] != '\t')) {
            tx_enqueue_str(c, "ERR_ORIENT usage: orient <1..4|auto>\r\n");
        } else {
            const uint32_t o = static_cast<uint32_t>(p[0] - '0');
            const int rc = enuma_slpi_inject_orient(o);
            char line[64];
            snprintf(line, sizeof(line), "ORIENT_OK o=%u rc=%d\r\n", o, rc);
            tx_enqueue_str(c, line);
        }
    } else if (strcmp(cmd, "vm") == 0) {
        char line[320];
        snprintf(line, sizeof(line),
                 "VM_4K pg=%lu comp_pool=%llu thr=%u/%u free_tgt=%u avail=%u crit=%u free=%u wire=%u act=%u inact=%u int=%u ext=%u\r\n",
                 static_cast<unsigned long>(page_size),
                 &compressor_pool_size ? static_cast<unsigned long long>(compressor_pool_size) : 0ULL,
                 &compressor_thrashing_threshold_per_10msecs ? compressor_thrashing_threshold_per_10msecs : 0u,
                 &compressor_thrashing_min_per_10msecs ? compressor_thrashing_min_per_10msecs : 0u,
                 &vm_page_free_target ? vm_page_free_target : 0u,
                 &memorystatus_available_pages ? memorystatus_available_pages : 0u,
                 &memorystatus_available_pages_critical ? memorystatus_available_pages_critical : 0u,
                 &vm_page_free_count ? vm_page_free_count : 0u,
                 &vm_page_wire_count ? vm_page_wire_count : 0u,
                 &vm_page_active_count ? vm_page_active_count : 0u,
                 &vm_page_inactive_count ? vm_page_inactive_count : 0u,
                 &vm_page_internal_count ? vm_page_internal_count : 0u,
                 &vm_page_pageable_external_count ? vm_page_pageable_external_count : 0u);
        tx_enqueue_str(c, line);
    } else if (strcmp(cmd, "cam") == 0) {
        char line[192];
        if (&enuma_cam_diag) {
            snprintf(line, sizeof(line),
                     "CAM st=%u rc=%d pm8008=0x%08x front=0x%04x rear=0x%04x camss=0x%08x ldo=0x%x rdy=%u\r\n",
                     enuma_cam_diag[0], static_cast<int32_t>(enuma_cam_diag[1]),
                     enuma_cam_diag[2], enuma_cam_diag[3], enuma_cam_diag[4],
                     enuma_cam_diag[5], enuma_cam_diag[6], enuma_cam_diag[7]);
            tx_enqueue_str(c, line);
            if (&enuma_cam_cap_diag) {
                snprintf(line, sizeof(line),
                         "CAM_CAP st=%d pll0=0x%08x refgen=0x%08x csid=0x%08x rxirq=0x%08x pkts=%u ecc=0x%x crc=%u hdr=0x%08x ife=0x%08x irq=0x%08x bytes=%u mmm=0x%06x fsr=0x%x\r\n",
                         static_cast<int32_t>(enuma_cam_cap_diag[0]),
                         enuma_cam_cap_diag[1], enuma_cam_cap_diag[2],
                         enuma_cam_cap_diag[3], enuma_cam_cap_diag[4],
                         enuma_cam_cap_diag[5], enuma_cam_cap_diag[6] & 0xFFFFu,
                         (enuma_cam_cap_diag[6] >> 16) & 0xFFFFu,
                         enuma_cam_cap_diag[7], enuma_cam_cap_diag[8],
                         enuma_cam_cap_diag[9], enuma_cam_cap_diag[10],
                         enuma_cam_cap_diag[11] & 0xFFFFFFu,
                         (enuma_cam_cap_diag[11] >> 24) & 0xFFu);
                tx_enqueue_str(c, line);
            }
            if (&enuma_cam_rear_cap_diag) {
                snprintf(line, sizeof(line),
                         "CAM_REAR_CAP st=%d pll0=0x%08x refgen=0x%08x csid=0x%08x rxirq=0x%08x pkts=%u ecc=0x%x crc=%u hdr=0x%08x ife=0x%08x irq=0x%08x nz=%u mmm=0x%06x fsr=0x%x\r\n",
                         static_cast<int32_t>(enuma_cam_rear_cap_diag[0]),
                         enuma_cam_rear_cap_diag[1], enuma_cam_rear_cap_diag[2],
                         enuma_cam_rear_cap_diag[3], enuma_cam_rear_cap_diag[4],
                         enuma_cam_rear_cap_diag[5], enuma_cam_rear_cap_diag[6] & 0xFFFFu,
                         (enuma_cam_rear_cap_diag[6] >> 16) & 0xFFFFu,
                         enuma_cam_rear_cap_diag[7], enuma_cam_rear_cap_diag[8],
                         enuma_cam_rear_cap_diag[9], enuma_cam_rear_cap_diag[10],
                         enuma_cam_rear_cap_diag[11] & 0xFFFFFFu,
                         (enuma_cam_rear_cap_diag[11] >> 24) & 0xFFu);
                tx_enqueue_str(c, line);
            }
            if (&enuma_cam_c5_diag) {
                snprintf(line, sizeof(line),
                         "CAM_C5 svc=%d ops=0x%08x st=%u seq=%u r0..3=0x%x,0x%x,0x%x,0x%x r4..7=0x%x,0x%x,0x%x,0x%x p0..3=0x%x,0x%x,0x%x,0x%x\r\n",
                         static_cast<int32_t>(enuma_cam_c5_diag[0]),
                         enuma_cam_c5_diag[1], enuma_cam_c5_diag[2], enuma_cam_c5_diag[3],
                         enuma_cam_c5_diag[4], enuma_cam_c5_diag[5],
                         enuma_cam_c5_diag[6], enuma_cam_c5_diag[7],
                         enuma_cam_c5_diag[8], enuma_cam_c5_diag[9],
                         enuma_cam_c5_diag[10], enuma_cam_c5_diag[11],
                         enuma_cam_c5_diag[12], enuma_cam_c5_diag[13],
                         enuma_cam_c5_diag[14], enuma_cam_c5_diag[15]);
                tx_enqueue_str(c, line);
            }
        } else {
            tx_enqueue_str(c, "CAM not linked\r\n");
        }
        tx_enqueue_str(c, "=== END CAM ===\r\n");
    } else if (strcmp(cmd, "venus") == 0) {
        char line[256];
        if (&enuma_venus_diag) {
            const uint32_t st = enuma_venus_diag[0];
            const char *ver = (&enuma_venus_fw_ver && enuma_venus_fw_ver[0]) ? enuma_venus_fw_ver : "(none)";
            snprintf(line, sizeof(line),
                     "VENUS st=%d err=%d fw=%d irq=%u hfi=%s smmu=%u ctrl=0x%08x pas=%d ver=%s\r\n",
                     static_cast<int32_t>(st), static_cast<int32_t>(enuma_venus_diag[1]),
                     static_cast<int32_t>(enuma_venus_diag[2]), enuma_venus_diag[3],
                     enuma_venus_diag[4] ? "ok" : "err", enuma_venus_diag[5],
                     enuma_venus_diag[6], static_cast<int32_t>(enuma_venus_diag[7]), ver);
            tx_enqueue_str(c, line);
            if (&enuma_venus_media_diag) {
                snprintf(line, sizeof(line),
                         "VMEDIA seq=%u ebd=%u fbd0=%u fbd1=%u(nz=%u) dpb=%u/%u opb=%u/%u err=0x%x\r\n",
                         enuma_venus_media_diag[0], enuma_venus_media_diag[1],
                         enuma_venus_media_diag[2], enuma_venus_media_diag[3],
                         enuma_venus_media_diag[4], enuma_venus_media_diag[5],
                         enuma_venus_media_diag[6], enuma_venus_media_diag[7],
                         enuma_venus_media_diag[8], enuma_venus_media_diag[9]);
                tx_enqueue_str(c, line);
                snprintf(line, sizeof(line),
                         "VMEDIA2 etb_tx=%u ftb_tx=%u sfail=0x%x/0x%x pll=0x%x rcg=0x%x\r\n",
                         enuma_venus_media_diag[10], enuma_venus_media_diag[11],
                         enuma_venus_media_diag[12], enuma_venus_media_diag[13],
                         &enuma_venus_clk_diag ? enuma_venus_clk_diag[0] : 0u,
                         &enuma_venus_clk_diag ? enuma_venus_clk_diag[1] : 0u);
                tx_enqueue_str(c, line);
                if (&enuma_vt_direct_diag) {
                    const uint64_t att = __atomic_load_n(&enuma_vt_direct_diag[ENUMA_VT_DIR_ATTEMPT], __ATOMIC_RELAXED);
                    const uint64_t ok  = __atomic_load_n(&enuma_vt_direct_diag[ENUMA_VT_DIR_OK], __ATOMIC_RELAXED);
                    const uint64_t fb  = __atomic_load_n(&enuma_vt_direct_diag[ENUMA_VT_DIR_FALLBACK], __ATOMIC_RELAXED);
                    const uint64_t rpc = __atomic_load_n(&enuma_vt_direct_diag[ENUMA_VT_DIR_FB_RPC], __ATOMIC_RELAXED);
                    const uint64_t fmt = __atomic_load_n(&enuma_vt_direct_diag[ENUMA_VT_DIR_FB_FMT], __ATOMIC_RELAXED);
                    const uint64_t lay = __atomic_load_n(&enuma_vt_direct_diag[ENUMA_VT_DIR_FB_LAY], __ATOMIC_RELAXED);
                    const uint64_t mp  = __atomic_load_n(&enuma_vt_direct_diag[ENUMA_VT_DIR_FB_MAP], __ATOMIC_RELAXED);
                    const uint64_t dis = __atomic_load_n(&enuma_vt_direct_diag[ENUMA_VT_DIR_FB_DIS], __ATOMIC_RELAXED);
                    snprintf(line, sizeof(line),
                             "VT_DIRECT att=%llu ok=%llu fb=%llu (rpc=%llu fmt=%llu lay=%llu map=%llu dis=%llu) hit=%u%%\r\n",
                             static_cast<unsigned long long>(att),
                             static_cast<unsigned long long>(ok),
                             static_cast<unsigned long long>(fb),
                             static_cast<unsigned long long>(rpc),
                             static_cast<unsigned long long>(fmt),
                             static_cast<unsigned long long>(lay),
                             static_cast<unsigned long long>(mp),
                             static_cast<unsigned long long>(dis),
                             enuma_vt_direct_hit_pct(att, ok));
                    tx_enqueue_str(c, line);
                }
                if (&enuma_venus_last_fault_str && enuma_venus_last_fault_str[0] != '\0') {
                    char fline[192];
                    snprintf(fline, sizeof(fline), "VFAULT %s\r\n", enuma_venus_last_fault_str);
                    tx_enqueue_str(c, fline);
                }
            }
        } else {
            tx_enqueue_str(c, "VENUS not linked\r\n");
        }
        tx_enqueue_str(c, "=== END VENUS ===\r\n");
    } else if (strcmp(cmd, "venus-test") == 0) {
        char line[384];
        if (&enuma_venus_run_self_test) {
            (void)enuma_venus_run_self_test(line, static_cast<int>(sizeof(line)));
            tx_enqueue_str(c, line);
            tx_enqueue_str(c, "\r\n");
        } else {
            tx_enqueue_str(c, "VENUS_TEST not linked\r\n");
        }
        tx_enqueue_str(c, "=== END VENUS_TEST ===\r\n");
    } else if (strcmp(cmd, "vtpv") == 0) {
        char line[256];
        if (&vt_paravirt_stage) {
            snprintf(line, sizeof(line),
                     "VTPV stage=%u opens=%u msgs=%u sent=%u drop=%u sel0=%u sel3=%u sess=%u in=%u out=%u dir=%u cp=%u drp=%u zfrm=%u err=%u(%u:%d) lm=0x%x de=%d ic=%u\r\n",
                     vt_paravirt_stage, vt_paravirt_opens, vt_paravirt_messages,
                     vt_paravirt_sent, vt_paravirt_dropped,
                     vt_paravirt_selectors[0], vt_paravirt_selectors[3],
                     &vt_host_sessions ? vt_host_sessions : 0u,
                     &vt_host_frames_in ? vt_host_frames_in : 0u,
                     &vt_host_frames_out ? vt_host_frames_out : 0u,
                     &vt_host_direct ? vt_host_direct : 0u,
                     &vt_host_copies ? vt_host_copies : 0u,
                     &vt_host_frames_dropped ? vt_host_frames_dropped : 0u,
                     &vt_host_zero_frames ? vt_host_zero_frames : 0u,
                     &vt_host_errors ? vt_host_errors : 0u,
                     &vt_host_error_stage ? vt_host_error_stage : 0u,
                     &vt_host_error_value ? vt_host_error_value : 0,
                     &vt_host_last_msg ? vt_host_last_msg : 0u,
                     &vt_host_last_dfrm_err ? vt_host_last_dfrm_err : 0,
                     &vt_host_idle_closes ? vt_host_idle_closes : 0u);
            tx_enqueue_str(c, line);
            if (&vt_host_trace_count && &vt_host_trace) {
                uint32_t tc = vt_host_trace_count;
                uint32_t start = (tc > 4u) ? (tc - 4u) : 0u;
                for (uint32_t ti = start; ti < tc; ++ti) {
                    snprintf(line, sizeof(line), "  VT[%u] %s\r\n", ti, vt_host_trace[ti % 8u]);
                    tx_enqueue_str(c, line);
                }
            }
        } else {
            tx_enqueue_str(c, "VTPV not linked\r\n");
        }
        tx_enqueue_str(c, "=== END VTPV ===\r\n");
    } else if (strcmp(cmd, "crash") == 0) {
        emit_crash_ring(c);
        tx_enqueue_str(c, "=== END CRASH ===\r\n");
    } else if (strcmp(cmd, "gpu") == 0) {
        char line[256];
        if (&enuma_gpu_diag) {
            snprintf(line, sizeof(line),
                     "GPU_DIAG d=0x%x,0x%x,0x%x,0x%x,0x%x,0x%x\r\n",
                     enuma_gpu_diag[0], enuma_gpu_diag[1], enuma_gpu_diag[2],
                     enuma_gpu_diag[3], enuma_gpu_diag[4], enuma_gpu_diag[5]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_gpu_diag2 && &enuma_gpu_diag3) {
            snprintf(line, sizeof(line),
                     "GPU_HW diag2=0x%x,0x%x,0x%x,0x%x,0x%x,0x%x | fsr=0x%x rbbm=0x%x rptr=0x%x wptr=0x%x\r\n",
                     enuma_gpu_diag2[0], enuma_gpu_diag2[1], enuma_gpu_diag2[2],
                     enuma_gpu_diag2[3], enuma_gpu_diag2[4], enuma_gpu_diag2[5],
                     enuma_gpu_diag3[1], enuma_gpu_diag3[4],
                     (enuma_gpu_diag3[5] >> 16) & 0xFFFFu, enuma_gpu_diag3[5] & 0xFFFFu);
            tx_enqueue_str(c, line);
        }
        if (&enuma_gpu_smmu_fault) {
            const uint64_t far64 = (static_cast<uint64_t>(enuma_gpu_smmu_fault[1]) << 32) | enuma_gpu_smmu_fault[0];
            snprintf(line, sizeof(line), "GPU_SMMU far=0x%llx syn0=0x%x syn1=0x%x\r\n",
                     static_cast<unsigned long long>(far64), enuma_gpu_smmu_fault[2], enuma_gpu_smmu_fault[3]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_llcc_diag) {
            snprintf(line, sizeof(line),
                     "GPU_LLCC mode=%u hw=0x%x st0=0x%x cpuss=0x%x gpu=0x%x htw=0x%x gbif=0x%x wrsc=0x%x\r\n",
                     enuma_llcc_diag[0], enuma_llcc_diag[1], enuma_llcc_diag[2],
                     enuma_llcc_diag[3], enuma_llcc_diag[4], enuma_llcc_diag[5],
                     enuma_llcc_diag[6], enuma_llcc_diag[7]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_gpu_ifpc_diag) {
            snprintf(line, sizeof(line),
                     "GPU_IFPC en=%u ctrl=0x%x pwr_st=0x%x fto=%u\r\n",
                     enuma_gpu_ifpc_diag[0], enuma_gpu_ifpc_diag[1],
                     enuma_gpu_ifpc_diag[2], enuma_gpu_ifpc_diag[3]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_table_switches) {
            snprintf(line, sizeof(line),
                     "GPU_TBL cp=%u cpu=%u mk=%u rm=%u live=%u peak=%u err=%u step=%u\r\n",
                     native_adreno_table_switches[0], native_adreno_table_switches[1],
                     native_adreno_table_switches[2], native_adreno_table_switches[3],
                     native_adreno_table_switches[4], native_adreno_table_switches[5],
                     native_adreno_table_switches[6], native_adreno_table_switches[7]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_cp_aperture) {
            snprintf(line, sizeof(line),
                     "GPU_AP avail=0x%x set=0x%x chk=0x%x mode=%u\r\n",
                     native_adreno_cp_aperture[0], native_adreno_cp_aperture[1],
                     native_adreno_cp_aperture[2], native_adreno_cp_aperture[3]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_recovery && &native_adreno_recovery_fault) {
            snprintf(line, sizeof(line),
                     "GPU_REC n=%u ok=%u fail=%u last=%u | fault=0x%x,0x%x,0x%x,0x%x,0x%x\r\n",
                     native_adreno_recovery[0], native_adreno_recovery[1],
                     native_adreno_recovery[2], native_adreno_recovery[3],
                     native_adreno_recovery_fault[0], native_adreno_recovery_fault[1],
                     native_adreno_recovery_fault[2], native_adreno_recovery_fault[3],
                     native_adreno_recovery_fault[4]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_gpu_get_purge_stats) {
            uint64_t ps[5] = {};
            enuma_gpu_get_purge_stats(ps);
            snprintf(line, sizeof(line),
                     "GPU_PURGE calls=%llu objs=%llu kb=%llu busy=%llu thr=%llu\r\n",
                     static_cast<unsigned long long>(ps[0]),
                     static_cast<unsigned long long>(ps[1]),
                     static_cast<unsigned long long>(ps[2] >> 10),
                     static_cast<unsigned long long>(ps[3]),
                     static_cast<unsigned long long>(ps[4]));
            tx_enqueue_str(c, line);
        }
        if (&enuma_gpu_bo_reclaim_get_diag) {
            uint64_t br[7] = {};
            enuma_gpu_bo_reclaim_get_diag(br);
            snprintf(line, sizeof(line),
                     "BO_RECLAIM enq=%llu drn=%llu sync=%llu cur=%llu maxd=%llu maxkib=%llu inflightkib=%llu\r\n",
                     static_cast<unsigned long long>(br[0]),
                     static_cast<unsigned long long>(br[1]),
                     static_cast<unsigned long long>(br[2]),
                     static_cast<unsigned long long>(br[3]),
                     static_cast<unsigned long long>(br[4]),
                     static_cast<unsigned long long>(br[5]),
                     static_cast<unsigned long long>(br[6]));
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_pool_state && &native_adreno_pool_views && &native_adreno_pool_fallbacks) {
            snprintf(line, sizeof(line),
                     "GPU_POOL mode=%u rng=%u tot=%uK free=%uK low=%uK alive=%u(%uK) ret=%u(%uK) | views=%u/%u/%u/%u/h%u | fb=%u,%u,%u\r\n",
                     native_adreno_pool_state[10], native_adreno_pool_state[0],
                     native_adreno_pool_state[1], native_adreno_pool_state[2],
                     native_adreno_pool_state[3], native_adreno_pool_state[4],
                     native_adreno_pool_state[5], native_adreno_pool_state[8],
                     native_adreno_pool_state[9],
                     native_adreno_pool_views[0], native_adreno_pool_views[1],
                     native_adreno_pool_views[2], native_adreno_pool_views[3],
                     native_adreno_pool_views[4],
                     native_adreno_pool_fallbacks[0], native_adreno_pool_fallbacks[2],
                     native_adreno_pool_fallbacks[3]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_adreno_lf_diag) {
            snprintf(line, sizeof(line),
                     "GPU_LF calls=%u hits=%u ep_retry=%u\r\n",
                     enuma_adreno_lf_diag[0], enuma_adreno_lf_diag[1], enuma_adreno_lf_diag[2]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_method_stats) {
            snprintf(line, sizeof(line),
                     "GPU_METH sub5=%u sub19=%u wait6=%u stat8=%u free4=%u\r\n",
                     native_adreno_method_stats[5][0], native_adreno_method_stats[19][0],
                     native_adreno_method_stats[6][0], native_adreno_method_stats[8][0],
                     native_adreno_method_stats[4][0]);
            tx_enqueue_str(c, line);
            snprintf(line, sizeof(line),
                     "BO_METH alloc=%u/%u(0x%x) free=%u/%u(0x%x) map=%u/%u(0x%x) unmap=%u/%u(0x%x)\r\n",
                     native_adreno_method_stats[2][0], native_adreno_method_stats[2][1], native_adreno_method_stats[2][2],
                     native_adreno_method_stats[4][0], native_adreno_method_stats[4][1], native_adreno_method_stats[4][2],
                     native_adreno_method_stats[13][0], native_adreno_method_stats[13][1], native_adreno_method_stats[13][2],
                     native_adreno_method_stats[14][0], native_adreno_method_stats[14][1], native_adreno_method_stats[14][2]);
            tx_enqueue_str(c, line);
            snprintf(line, sizeof(line),
                     "GPU_METH_US alloc=%u free=%u map=%u unmap=%u sub5=%u sub19=%u wait6=%u\r\n",
                     native_adreno_method_stats[2][3], native_adreno_method_stats[4][3],
                     native_adreno_method_stats[13][3], native_adreno_method_stats[14][3],
                     native_adreno_method_stats[5][3], native_adreno_method_stats[19][3],
                     native_adreno_method_stats[6][3]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_cache_stats) {
            snprintf(line, sizeof(line),
                     "GPU_CACHE n=%llu bytes=%llu max_us=%llu tot_us=%llu fl=%llu\r\n",
                     (unsigned long long)native_adreno_cache_stats[0],
                     (unsigned long long)native_adreno_cache_stats[1],
                     (unsigned long long)native_adreno_cache_stats[2],
                     (unsigned long long)native_adreno_cache_stats[3],
                     (unsigned long long)native_adreno_cache_stats[4]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_retire_unlocked) {
            snprintf(line, sizeof(line),
                     "GPU_RETIRE n=%llu us=%llu max_us=%llu r3=%llu\r\n",
                     (unsigned long long)native_adreno_retire_unlocked[0],
                     (unsigned long long)native_adreno_retire_unlocked[1],
                     (unsigned long long)native_adreno_retire_unlocked[2],
                     (unsigned long long)native_adreno_retire_unlocked[3]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_submit_us) {
            snprintf(line, sizeof(line),
                     "GPU_SUB_US %llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\r\n",
                     (unsigned long long)native_adreno_submit_us[0], (unsigned long long)native_adreno_submit_us[1],
                     (unsigned long long)native_adreno_submit_us[2], (unsigned long long)native_adreno_submit_us[3],
                     (unsigned long long)native_adreno_submit_us[4], (unsigned long long)native_adreno_submit_us[5],
                     (unsigned long long)native_adreno_submit_us[6], (unsigned long long)native_adreno_submit_us[7]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_job_time) {
            snprintf(line, sizeof(line),
                     "GPU_JOB n=%u tot=%u b1=%u b2=%u b3=%u b4=%u max=%u long=%u\r\n",
                     native_adreno_job_time[0], native_adreno_job_time[1],
                     native_adreno_job_time[2], native_adreno_job_time[3],
                     native_adreno_job_time[4], native_adreno_job_time[5],
                     native_adreno_job_time[6], native_adreno_job_time[7]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_bo_memory) {
            snprintf(line, sizeof(line),
                     "BO_MEM alloc=%u ref=%u(0x%x) live=%uM peak=%uM spans=%u/%u\r\n",
                     native_adreno_bo_memory[0], native_adreno_bo_memory[2],
                     native_adreno_bo_memory[3], native_adreno_bo_memory[4],
                     native_adreno_bo_memory[5], native_adreno_bo_memory[1],
                     native_adreno_bo_memory[7]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_bo_sizes) {
            snprintf(line, sizeof(line),
                     "BO_SZ <=64K:%u(%uK) <=1M:%u(%uK) <=4M:%u(%uK) <=16M:%u(%uK) <=64M:%u(%uK) >64M:%u(%uK)\r\n",
                     native_adreno_bo_sizes[0][0], native_adreno_bo_sizes[0][1],
                     native_adreno_bo_sizes[1][0], native_adreno_bo_sizes[1][1],
                     native_adreno_bo_sizes[2][0], native_adreno_bo_sizes[2][1],
                     native_adreno_bo_sizes[3][0], native_adreno_bo_sizes[3][1],
                     native_adreno_bo_sizes[4][0], native_adreno_bo_sizes[4][1],
                     native_adreno_bo_sizes[5][0], native_adreno_bo_sizes[5][1]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_bo_owners) {
            for (unsigned i = 0; i < 24u; ++i) {
                if (native_adreno_bo_owners[i][2] != 0u || native_adreno_bo_owners[i][3] != 0u) {
                    snprintf(line, sizeof(line),
                             "BO_OWN pid=%u live=%uK cnt=%u peak=%uK\r\n",
                             native_adreno_bo_owners[i][0], native_adreno_bo_owners[i][1],
                             native_adreno_bo_owners[i][2], native_adreno_bo_owners[i][3]);
                    tx_enqueue_str(c, line);
                }
            }
        }
        if (&native_adreno_import_memory) {
            snprintf(line, sizeof(line),
                     "IMP_MEM live=%u(%uK) peak=%uK tot=%u fref=%llu(0x%llx)\r\n",
                     native_adreno_import_memory[0], native_adreno_import_memory[1],
                     native_adreno_import_memory[2], native_adreno_import_memory[3],
                     (&native_adreno_import_live) ? static_cast<unsigned long long>(native_adreno_import_live[1]) : 0ULL,
                     (&native_adreno_import_live) ? static_cast<unsigned long long>(native_adreno_import_live[2]) : 0ULL);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_import_owners) {
            for (unsigned i = 0; i < 24u; ++i) {
                if (native_adreno_import_owners[i][2] != 0u || native_adreno_import_owners[i][3] != 0u) {
                    snprintf(line, sizeof(line),
                             "IMP_OWN pid=%u live=%uK cnt=%u peak=%uK\r\n",
                             native_adreno_import_owners[i][0], native_adreno_import_owners[i][1],
                             native_adreno_import_owners[i][2], native_adreno_import_owners[i][3]);
                    tx_enqueue_str(c, line);
                }
            }
        }
        if (&enuma_gpu_mem_diag != nullptr) {
            snprintf(line, sizeof(line),
                     "GPU_MEM credit_ok=%u err=%u guard_deny=%u last_err=0x%x cpumon=%u/%u\r\n",
                     enuma_gpu_mem_diag[0], enuma_gpu_mem_diag[1],
                     enuma_gpu_mem_diag[2], enuma_gpu_mem_diag[3],
                     (&enuma_cpumon_diag != nullptr) ? enuma_cpumon_diag[0] : 0u,
                     (&enuma_cpumon_diag != nullptr) ? enuma_cpumon_diag[1] : 0u);
            tx_enqueue_str(c, line);
        }
        tx_enqueue_str(c, "=== END GPU ===\r\n");
    } else if (strcmp(cmd, "rtc") == 0) {
        char line[192];
        if (&enuma_rtc_get_diag) {
            struct enuma_rtc_diag_snap snap = {};
            enuma_rtc_get_diag(&snap);
            snprintf(line, sizeof(line),
                     "RTC apid=%d ee=%d ctrl=0x%02x raw=%u off=%lld wall=%lld restored=%u saves=%u errs=%u\r\n",
                     snap.apid, snap.ee, snap.ctrl, snap.raw,
                     static_cast<long long>(snap.offset), static_cast<long long>(snap.wall),
                     snap.restored, snap.saves, snap.errs);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "RTC not linked\r\n");
        }
        tx_enqueue_str(c, "=== END RTC ===\r\n");
    } else if (strncmp(cmd, "rtc-set ", 8u) == 0) {
        char line[192];
        const char *arg = cmd + 8;
        while (*arg == ' ')
            ++arg;
        uint64_t epoch = 0ULL;
        bool valid = (*arg >= '0' && *arg <= '9');
        while (*arg >= '0' && *arg <= '9') {
            const uint64_t d = static_cast<uint64_t>(*arg - '0');
            if (epoch > (0x7FFFFFFFFFFFFFFFULL - d) / 10ULL) {
                valid = false;
                break;
            }
            epoch = epoch * 10ULL + d;
            ++arg;
        }
        while (*arg == ' ')
            ++arg;
        if (!valid || *arg != '\0' || epoch == 0ULL) {
            tx_enqueue_str(c, "ERR rtc-set invalid epoch\r\n");
        } else if (!&enuma_rtc_set_utc) {
            tx_enqueue_str(c, "RTC not linked\r\n");
        } else if (enuma_rtc_set_utc(static_cast<long>(epoch)) == 1) {
            clock_set_calendar_microtime(static_cast<clock_sec_t>(epoch), 0);
            snprintf(line, sizeof(line), "OK rtc-set epoch=%llu\r\n",
                     static_cast<unsigned long long>(epoch));
            tx_enqueue_str(c, line);
            if (&enuma_rtc_get_diag) {
                struct enuma_rtc_diag_snap snap = {};
                enuma_rtc_get_diag(&snap);
                snprintf(line, sizeof(line),
                         "RTC apid=%d ee=%d ctrl=0x%02x raw=%u off=%lld wall=%lld restored=%u saves=%u errs=%u\r\n",
                         snap.apid, snap.ee, snap.ctrl, snap.raw,
                         static_cast<long long>(snap.offset), static_cast<long long>(snap.wall),
                         snap.restored, snap.saves, snap.errs);
                tx_enqueue_str(c, line);
            }
        } else {
            tx_enqueue_str(c, "ERR rtc-set failed\r\n");
        }
        tx_enqueue_str(c, "=== END RTC-SET ===\r\n");
    } else if (strncmp(cmd, "tap ", 4u) == 0) {
        handle_tap_cmd(c, cmd + 4);
    } else if (strncmp(cmd, "swipe ", 6u) == 0) {
        handle_swipe_cmd(c, cmd + 6);
    } else if (strncmp(cmd, "key ", 4u) == 0) {
        handle_key_cmd(c, cmd + 4);
    } else if (strcmp(cmd, "snap") == 0) {
        handle_snap_cmd(c, "");
    } else if (strncmp(cmd, "snap ", 5u) == 0) {
        handle_snap_cmd(c, cmd + 5);
    } else if (strncmp(cmd, "ls ", 3u) == 0) {
        handle_ls_cmd(c, cmd + 3);
    } else if (strncmp(cmd, "stat ", 5u) == 0) {
        handle_stat_cmd(c, cmd + 5);
    } else if (strncmp(cmd, "macho ", 6u) == 0) {
        handle_macho_cmd(c, cmd + 6);
    } else if (strncmp(cmd, "cat ", 4u) == 0) {
        handle_cat_cmd(c, cmd + 4);
    } else if (strcmp(cmd, "klog") == 0) {
        handle_klog_cmd(c, "");
    } else if (strncmp(cmd, "klog ", 5u) == 0) {
        handle_klog_cmd(c, cmd + 5);
    } else if (strcmp(cmd, "last-hang") == 0) {
        handle_lasthang_cmd(c, false);
    } else if (strcmp(cmd, "last-hang klog") == 0) {
        handle_lasthang_cmd(c, true);
    } else if (strcmp(cmd, "uefi-log") == 0) {
        handle_uefi_log_cmd(c);
    } else if (strcmp(cmd, "trace-start") == 0) {
        mach_timebase_info_data_t tb = {1u, 1u};
        clock_timebase_info(&tb);
        enuma_trace_start(tb.numer, tb.denom);
        char line[96];
        snprintf(line, sizeof(line), "TRACE_STARTED numer=%u denom=%u\n", tb.numer, tb.denom);
        (void)tx_write_str(c, line);
    } else if (strcmp(cmd, "trace-stop") == 0) {
        enuma_trace_stop();
        (void)tx_write_str(c, "TRACE_STOPPED\n");
    } else if (strcmp(cmd, "trace-dump") == 0) {
        handle_trace_dump_cmd(c);
    } else if (strcmp(cmd, "fastboot") == 0 || strcmp(cmd, "reboot-fastboot") == 0 ||
               strcmp(cmd, "reboot bootloader") == 0) {
        tx_enqueue_str(c, "OK reboot-fastboot\r\n");
        c->reboot_action = 2u;
    } else if (strcmp(cmd, "reboot") == 0) {
        uint8_t pon_b = 0u, pon_a = 0u;
        bool pon_ok = false;
        uint32_t imem_b = 0u, imem_a = 0u;
        bool imem_ok = false;
        clear_reboot_bootloader_flags(&pon_b, &pon_a, &pon_ok, &imem_b, &imem_a, &imem_ok);
        char rbuf[128];
        snprintf(rbuf, sizeof(rbuf),
                 "OK reboot pon_ok=%u pon=0x%02x->0x%02x imem_ok=%u imem=0x%08x->0x%08x\r\n",
                 pon_ok ? 1u : 0u, pon_b, pon_a, imem_ok ? 1u : 0u, imem_b, imem_a);
        tx_enqueue_str(c, rbuf);
        c->reboot_action = 1u;
    } else if (strcmp(cmd, "batt") == 0) {
        char line[256];
        const uint32_t usb_st = __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_RELAXED);
        if (&enuma_battery_get_full_diag) {
            struct enuma_batt_full_diag d = {};
            enuma_battery_get_full_diag(&d);
            snprintf(line, sizeof(line),
                     "BATT_HW ext=%u raw_usbin=%u pc_usb=%u usb_st=%u unplug=%u plug=%u apsd_rerun=%u\r\n",
                     d.ext_connected, d.raw_usbin, d.pc_usb_host, usb_st,
                     d.hotplug_unplug_cnt, d.hotplug_plug_cnt, d.apsd_rerun_cnt);
            tx_enqueue_str(c, line);
            snprintf(line, sizeof(line),
                     "BATT_FG m_ok=%u m_mv=%u m_ma=%d m_soc=%u m_t=%d | s_ok=%u s_mv=%u s_ma=%d s_soc=%u s_t=%d | fail=%u\r\n",
                     d.m_ok, d.m_volt_mv, d.m_curr_ma, d.m_soc_pct, d.m_temp_c,
                     d.s_ok, d.s_volt_mv, d.s_curr_ma, d.s_soc_pct, d.s_temp_c,
                     d.fg_fail_streak);
            tx_enqueue_str(c, line);
            snprintf(line, sizeof(line),
                     "BATT_SMB5 usbin_rt=0x%02x snk=0x%02x misc=0x%02x apsd_sts=0x%02x apsd_res=0x%02x chgr=0x%02x icl=%u rb=%u ovrd=0x%02x aicl=0x%02x pc_ovr=%u fcc=%u fv=%u allow=0x%02x il=0x%02x opt1=0x%02x settled=%u ov=%u uv=%u susp=%u\r\n",
                     d.usbin_rt, d.snk, d.misc, d.apsd_sts, d.apsd_res, d.chgr_sts,
                     d.icl_tgt_ma, d.icl_rb_ma, d.icl_ovrd_reg, d.aicl_cfg, d.pc_icl_override_ma, d.fcc_ma, d.fv_mv,
                     d.adapter_allow, d.usbin_cmd_il, d.usbin_opt1, d.icl_settled_ma,
                     (d.usbin_rt >> 3) & 1u, (d.usbin_rt >> 2) & 1u, d.usbin_cmd_il & 1u);
            tx_enqueue_str(c, line);
            uint32_t p0 = 0u, p1 = 0u, p2 = 0u, p3 = 0u;
            if (&enuma_pps_diag != nullptr) {
                p0 = enuma_pps_diag[0];
                p1 = enuma_pps_diag[1];
                p2 = enuma_pps_diag[2];
                p3 = enuma_pps_diag[3];
            }
            snprintf(line, sizeof(line),
                     "BATT_PPS st=%u vbus=%u ibus=%u m_en=%u s_en=%u pps_valid=%u pm_ready=%u fault=0x%x pdphy=%u pump=%u/%u\r\n",
                     p0, p1, p2,
                     (p3 >> 16) & 1u, (p3 >> 17) & 1u,
                     d.pps_valid, (p3 >> 19) & 1u, p3 & 0xFFFFu,
                     d.pdphy_enabled, d.pump_master_ready, d.pump_slave_ready);
            tx_enqueue_str(c, line);
            snprintf(line, sizeof(line),
                     "BATT_PD apid=%d chnl=%u disc_rc=%d rdo_rc=%d fstg=%u st=%u rfail=%u f9v=%u rdo=0x%08x tx=%u rx=%u irq=0x%02x tx_err=0x%02x en=0x%02x irqs=%u/%u\r\n",
                     d.pd_apid, d.pd_chnl_ok, d.pd_disc_rc,
                     d.pd_last_rdo_rc, d.pd_last_fail_stage, d.pd_pe_state,
                     d.pd_rdo_fail_streak, d.pd_9v_fail_streak, d.pd_active_rdo,
                     d.pd_tx_cnt, d.pd_rx_cnt, d.pd_irq_sts,
                     d.pd_tx_err_sts, d.pd_en_ctrl_rb,
                     d.usbin_irq_cnt, d.pdphy_irq_cnt);
            tx_enqueue_str(c, line);
            snprintf(line, sizeof(line),
                     "BATT_PUMP_M part=0x%x bus_rc=%d rc=%d en=%u vbus=%u ibus=%u vbat=%u ibat=%d tdie=%d flt=0x%02x/0x%02x\r\n",
                     d.pump_master_part, d.pump_bus_rc, d.pump_master_rc, d.pump_master_en,
                     d.pump_m_vbus_mv, d.pump_m_ibus_ma, d.pump_m_vbat_mv, d.pump_m_ibat_ma,
                     d.pump_m_tdie_dc, d.pump_m_flt_stat, d.pump_m_flt_flag);
            tx_enqueue_str(c, line);
            snprintf(line, sizeof(line),
                     "BATT_PUMP_S part=0x%x rc=%d en=%u vbus=%u ibus=%u vbat=%u ibat=%d tdie=%d flt=0x%02x/0x%02x\r\n",
                     d.pump_slave_part, d.pump_slave_rc, d.pump_slave_en,
                     d.pump_s_vbus_mv, d.pump_s_ibus_ma, d.pump_s_vbat_mv, d.pump_s_ibat_ma,
                     d.pump_s_tdie_dc, d.pump_s_flt_stat, d.pump_s_flt_flag);
            tx_enqueue_str(c, line);
            snprintf(line, sizeof(line),
                     "BATT_UVDM st=%u ver=0x%08x ok=%u att=%u rc=%d pump_mode=%u\r\n",
                     d.uvdm_state, d.uvdm_adapter_id, d.uvdm_verified, d.uvdm_attempts,
                     d.uvdm_last_rc, d.pps_pump_mode);
            tx_enqueue_str(c, line);
        } else {
            snprintf(line, sizeof(line), "BATT not linked usb_st=%u\r\n", usb_st);
            tx_enqueue_str(c, line);
        }
        tx_enqueue_str(c, "=== END BATT ===\r\n");
    } else if (strcmp(cmd, "psci") == 0 || strncmp(cmd, "psci ", 5) == 0) {
        char line[320];
        snprintf(line, sizeof(line),
                 "CNTVOFF_DELTA ticks=%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld\r\n",
                 (long long)enuma_cntvoff_delta[0], (long long)enuma_cntvoff_delta[1],
                 (long long)enuma_cntvoff_delta[2], (long long)enuma_cntvoff_delta[3],
                 (long long)enuma_cntvoff_delta[4], (long long)enuma_cntvoff_delta[5],
                 (long long)enuma_cntvoff_delta[6], (long long)enuma_cntvoff_delta[7]);
        (void)tx_write_str(c, line);
        if (strncmp(cmd, "psci ", 5) == 0 && &armcpu_psci_idle_control != nullptr) {
            int req = 0;
            const char *p = cmd + 5;
            while (*p == ' ') p++;
            if (*p >= '0' && *p <= '4') {
                req = *p - '0';
                int rc = armcpu_psci_idle_control(1, req);
                snprintf(line, sizeof(line), "PSCI set mode=%d rc=%d\r\n", req, rc);
                tx_enqueue_str(c, line);
            }
        }
        int cur_mode = (&armcpu_psci_idle_control != nullptr) ? armcpu_psci_idle_control(0, 0) : -99;
        uint32_t po = (&native_legacy_panel_off != nullptr) ? __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) : 0xFFu;
        snprintf(line, sizeof(line), "PSCI cur_mode=%d panel_off=%u\r\n", cur_mode, po);
        tx_enqueue_str(c, line);
        if (&armcpu_stats_row != nullptr) {
            for (unsigned r = 0; r < 2; r++) {
                line[0] = '\0';
                unsigned n = armcpu_stats_row(r, line, sizeof(line) - 3);
                if (n > 0) {
                    line[n] = '\r'; line[n + 1] = '\n'; line[n + 2] = '\0';
                    tx_enqueue_str(c, line);
                }
            }
        }
        tx_enqueue_str(c, "=== END PSCI ===\r\n");
    } else if (strcmp(cmd, "pwr") == 0) {
        char line[256];
        if (&enuma_pwrctl_diag) {
            snprintf(line, sizeof(line),
                     "PWRCTL ready=%u pon_apid=%u psci_off=%u psci_rst=%u sleep_reg=%u pdc=0x%x pe_hook=%u wake=%u\r\n",
                     enuma_pwrctl_diag[0], enuma_pwrctl_diag[1], enuma_pwrctl_diag[2],
                     enuma_pwrctl_diag[3], enuma_pwrctl_diag[4], enuma_pwrctl_diag[5],
                     enuma_pwrctl_diag[6], enuma_pwrctl_diag[7]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_standby_diag) {
            snprintf(line, sizeof(line),
                     "STANDBY act=%u enter=%u exit=%u dsi0_ver=0x%x dsi0_ctrl=0x%x dsi1_ctrl=0x%x dsi_rc=%u en=%u\r\n",
                     enuma_standby_diag[0], enuma_standby_diag[1], enuma_standby_diag[2],
                     enuma_standby_diag[3], enuma_standby_diag[4], enuma_standby_diag[5],
                     enuma_standby_diag[6], enuma_standby_diag[7]);
            tx_enqueue_str(c, line);
        }
        tx_enqueue_str(c, "=== END PWR ===\r\n");
    } else if (strncmp(cmd, "standby ", 8) == 0) {
        char line[128];
        int on = (cmd[8] == '1') ? 1 : 0;
        if (&sheng_display_standby_notify) {
            sheng_display_standby_notify(on != 0);
            snprintf(line, sizeof(line), "STANDBY set=%d act=%u dsi_rc=%u\r\n",
                     on,
                     (&enuma_standby_diag) ? enuma_standby_diag[0] : 0u,
                     (&enuma_standby_diag) ? enuma_standby_diag[6] : 99u);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "STANDBY unavailable\r\n");
        }
        tx_enqueue_str(c, "=== END STANDBY ===\r\n");
    } else if (strcmp(cmd, "mem") == 0) {
        char line[256];
        uint64_t mm = static_cast<uint64_t>(max_mem);
        uint64_t ss = static_cast<uint64_t>(sane_size);
        uint64_t ob = (&arm_vm_outside_base) ? arm_vm_outside_base : 0ULL;
        uint64_t oe = (&arm_vm_outside_end) ? arm_vm_outside_end : 0ULL;
        snprintf(line, sizeof(line),
                 "MEM max_mem=%llu MiB sane_size=%llu MiB outside=[0x%llx..0x%llx) (%llu MiB)\r\n",
                 static_cast<unsigned long long>(mm >> 20),
                 static_cast<unsigned long long>(ss >> 20),
                 static_cast<unsigned long long>(ob),
                 static_cast<unsigned long long>(oe),
                 static_cast<unsigned long long>((oe > ob) ? ((oe - ob) >> 20) : 0ULL));
        tx_enqueue_str(c, line);
        tx_enqueue_str(c, "=== END MEM ===\r\n");
    } else if (strcmp(cmd, "torch") == 0 || strncmp(cmd, "torch ", 6u) == 0) {
        if (&enuma_torch_stats == nullptr || !&enuma_torch_set || !&enuma_torch_probe_only) {
            tx_enqueue_str(c, "TORCH not linked\r\n");
        } else {
            bool do_probe = true;
            bool bad_arg = false;
            int level = 0;
            if (strncmp(cmd, "torch ", 6u) == 0) {
                const char *arg = cmd + 6;
                while (*arg == ' ')
                    ++arg;
                if (*arg != '\0') {
                    do_probe = false;
                    bool valid = (*arg >= '0' && *arg <= '9');
                    while (*arg >= '0' && *arg <= '9') {
                        const int d = *arg - '0';
                        if (level > 1000)
                            level = 1001;
                        else
                            level = level * 10 + d;
                        ++arg;
                    }
                    while (*arg == ' ')
                        ++arg;
                    if (!valid || *arg != '\0')
                        bad_arg = true;
                    else if (level > 1000)
                        level = 1000;
                }
            }
            if (bad_arg) {
                tx_enqueue_str(c, "ERR torch usage: torch [0..1000]\r\n");
            } else {
                if (do_probe)
                    (void)enuma_torch_probe_only();
                else
                    (void)enuma_torch_set(level);
                char line[256];
                snprintf(line, sizeof(line),
                         "TORCH st=%d lvl=%d ma=%d sets=%d fail=%d rc=%d type=0x%02x sub=0x%02x sts=0x%x apid=%d\r\n",
                         static_cast<int>(enuma_torch_stats[0]),
                         static_cast<int>(enuma_torch_stats[1]),
                         static_cast<int>(enuma_torch_stats[2]),
                         static_cast<int>(enuma_torch_stats[3]),
                         static_cast<int>(enuma_torch_stats[4]),
                         static_cast<int>(enuma_torch_stats[5]),
                         static_cast<unsigned>(enuma_torch_stats[6]) & 0xFFu,
                         static_cast<unsigned>(enuma_torch_stats[7]) & 0xFFu,
                         static_cast<unsigned>(enuma_torch_stats[8]),
                         static_cast<int>(enuma_torch_stats[9]));
                tx_enqueue_str(c, line);
            }
        }
        tx_enqueue_str(c, "=== END TORCH ===\r\n");
    } else if (strcmp(cmd, "bt") == 0) {
        if (&enuma_bt_diag == nullptr) {
            tx_enqueue_str(c, "ERR bt driver not linked\r\n");
        } else {
            char line[256];
            const uint32_t d4 = static_cast<uint32_t>(enuma_bt_diag[4]);
            const uint32_t d7 = static_cast<uint32_t>(enuma_bt_diag[7]);
            const uint32_t d8 = static_cast<uint32_t>(enuma_bt_diag[8]);
            snprintf(line, sizeof(line),
                     "BT st=%d stg=%d err=%d soc=0x%08x rom=0x%04x patch=0x%04x tx=%d rx=%d ibs=%u/%u/%u/%u act=0x%08x\r\n",
                     static_cast<int>(enuma_bt_diag[0]),
                     static_cast<int>(enuma_bt_diag[1]),
                     static_cast<int>(enuma_bt_diag[2]),
                     static_cast<unsigned>(enuma_bt_diag[3]),
                     d4 & 0xFFFFu, (d4 >> 16) & 0xFFFFu,
                     static_cast<int>(enuma_bt_diag[5]),
                     static_cast<int>(enuma_bt_diag[6]),
                     d7 & 0xFFFFu, (d7 >> 16) & 0xFFFFu,
                     d8 & 0xFFFFu, (d8 >> 16) & 0xFFFFu,
                     static_cast<unsigned>(enuma_bt_diag[9]));
            tx_enqueue_str(c, line);
        }
        if (&enuma_bt_ext_diag != nullptr) {
            char line[192];
            snprintf(line, sizeof(line),
                     "BT_EXT inq=%llu le=%llu lext=%llu acl=%llu/%lluB acl_rx=%llu sco=%llu/%llu drop=%llu slp=%llu vmm_hide=%u\r\n",
                     static_cast<unsigned long long>(enuma_bt_ext_diag[0]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[1]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[2]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[3]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[4]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[5]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[6]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[7]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[8]),
                     static_cast<unsigned long long>(enuma_bt_ext_diag[9]),
                     (&native_vmm_hide_hits != nullptr) ? native_vmm_hide_hits : 0u);
            tx_enqueue_str(c, line);
        }
        tx_enqueue_str(c, "=== END BT ===\r\n");
    } else if (strcmp(cmd, "prof") == 0) {
        char pline[256];
        snprintf(pline, sizeof(pline),
                 "PROF_VENUS civac_calls=%llu civac_bytes=%llu civac_us=%llu vt_copies=%u\r\n",
                 static_cast<unsigned long long>((&enuma_venus_civac_calls != nullptr) ? __atomic_load_n(&enuma_venus_civac_calls, __ATOMIC_RELAXED) : 0ULL),
                 static_cast<unsigned long long>((&enuma_venus_civac_bytes != nullptr) ? __atomic_load_n(&enuma_venus_civac_bytes, __ATOMIC_RELAXED) : 0ULL),
                 static_cast<unsigned long long>((&enuma_venus_civac_us != nullptr) ? __atomic_load_n(&enuma_venus_civac_us, __ATOMIC_RELAXED) : 0ULL),
                 (&vt_host_copies != nullptr) ? __atomic_load_n(&vt_host_copies, __ATOMIC_RELAXED) : 0u);
        tx_enqueue_str(c, pline);
        snprintf(pline, sizeof(pline),
                 "PROF_CS4K bytes=%llu read_ticks=%llu hash_ticks=%llu cache_hits=%lu cache_misses=%lu cache_writes=%lu\r\n",
                 static_cast<unsigned long long>((&cs_native4k_bytes != nullptr) ? cs_native4k_bytes : 0ULL),
                 static_cast<unsigned long long>((&cs_native4k_read_ticks != nullptr) ? cs_native4k_read_ticks : 0ULL),
                 static_cast<unsigned long long>((&cs_native4k_hash_ticks != nullptr) ? cs_native4k_hash_ticks : 0ULL),
                 (&cs_native4k_cache_hits != nullptr) ? cs_native4k_cache_hits : 0UL,
                 (&cs_native4k_cache_misses != nullptr) ? cs_native4k_cache_misses : 0UL,
                 (&cs_native4k_cache_writes != nullptr) ? cs_native4k_cache_writes : 0UL);
        tx_enqueue_str(c, pline);
        snprintf(pline, sizeof(pline),
                 "PROF_WIFI scan_throttled=%u scan_air=%u rx=%u tx=%u\r\n",
                 (&enuma_wifi_scan_throttled != nullptr) ? __atomic_load_n(&enuma_wifi_scan_throttled, __ATOMIC_RELAXED) : 0u,
                 (&enuma_wifi_scan_air != nullptr) ? __atomic_load_n(&enuma_wifi_scan_air, __ATOMIC_RELAXED) : 0u,
                 (&enuma_wifi_rx_frames != nullptr) ? __atomic_load_n(&enuma_wifi_rx_frames, __ATOMIC_RELAXED) : 0u,
                 (&enuma_wifi_tx_frames != nullptr) ? __atomic_load_n(&enuma_wifi_tx_frames, __ATOMIC_RELAXED) : 0u);
        tx_enqueue_str(c, pline);
        snprintf(pline, sizeof(pline),
                 "PROF_DDR boost_votes=%u active=%u\r\nPROF_IDLE drop=%u blk=0x%x u=%u/%u/%u max=%u\r\nPROF_UFS async_r=%u async_w=%u async_pk=%u bounce=%u\r\n",
                 (&enuma_ddr_boost_votes != nullptr) ? __atomic_load_n(&enuma_ddr_boost_votes, __ATOMIC_RELAXED) : 0u,
                 (&enuma_ddr_boost_active != nullptr) ? __atomic_load_n(&enuma_ddr_boost_active, __ATOMIC_RELAXED) : 0u,
                 (&enuma_bright_idle_drop_now != nullptr) ? __atomic_load_n(&enuma_bright_idle_drop_now, __ATOMIC_RELAXED) : 0u,
                 (&enuma_bright_idle_blk_mask != nullptr) ? __atomic_load_n(&enuma_bright_idle_blk_mask, __ATOMIC_RELAXED) : 0u,
                 (&enuma_cpufreq_util_diag != nullptr) ? __atomic_load_n(&enuma_cpufreq_util_diag[0], __ATOMIC_RELAXED) : 0u,
                 (&enuma_cpufreq_util_diag != nullptr) ? __atomic_load_n(&enuma_cpufreq_util_diag[1], __ATOMIC_RELAXED) : 0u,
                 (&enuma_cpufreq_util_diag != nullptr) ? __atomic_load_n(&enuma_cpufreq_util_diag[2], __ATOMIC_RELAXED) : 0u,
                 (&enuma_cpufreq_util_diag != nullptr) ? __atomic_load_n(&enuma_cpufreq_util_diag[3], __ATOMIC_RELAXED) : 0u,
                 (&native_ufs_async_reads != nullptr) ? __atomic_load_n(&native_ufs_async_reads, __ATOMIC_RELAXED) : 0u,
                 (&native_ufs_async_writes != nullptr) ? __atomic_load_n(&native_ufs_async_writes, __ATOMIC_RELAXED) : 0u,
                 (&native_ufs_async_peak != nullptr) ? __atomic_load_n(&native_ufs_async_peak, __ATOMIC_RELAXED) : 0u,
                 (&native_ufs_bounce_ops != nullptr) ? __atomic_load_n(&native_ufs_bounce_ops, __ATOMIC_RELAXED) : 0u);
        tx_enqueue_str(c, pline);
        snprintf(pline, sizeof(pline),
                 "PROF_FP req=%llu req_pg=%llu cl_pg=%llu fault_us=%llu cs_us=%llu dec_pg=%llu dec_us=%llu\r\n=== END PROF ===\r\n",
                 static_cast<unsigned long long>((&enuma_fp_req_count != nullptr) ? __atomic_load_n(&enuma_fp_req_count, __ATOMIC_RELAXED) : 0ULL),
                 static_cast<unsigned long long>((&enuma_fp_req_pages != nullptr) ? __atomic_load_n(&enuma_fp_req_pages, __ATOMIC_RELAXED) : 0ULL),
                 static_cast<unsigned long long>((&enuma_fp_cluster_pages != nullptr) ? __atomic_load_n(&enuma_fp_cluster_pages, __ATOMIC_RELAXED) : 0ULL),
                 static_cast<unsigned long long>((&enuma_fp_fault_us != nullptr) ? __atomic_load_n(&enuma_fp_fault_us, __ATOMIC_RELAXED) : 0ULL),
                 static_cast<unsigned long long>((&enuma_fp_cs_us != nullptr) ? __atomic_load_n(&enuma_fp_cs_us, __ATOMIC_RELAXED) : 0ULL),
                 static_cast<unsigned long long>((&enuma_fp_dec_pages != nullptr) ? __atomic_load_n(&enuma_fp_dec_pages, __ATOMIC_RELAXED) : 0ULL),
                 static_cast<unsigned long long>((&enuma_fp_dec_us != nullptr) ? __atomic_load_n(&enuma_fp_dec_us, __ATOMIC_RELAXED) : 0ULL));
        tx_enqueue_str(c, pline);
    } else if (strncmp(cmd, "stall ", 6) == 0) {
        const char *match = skip_spaces(cmd + 6);
        if (!&enuma_dump_proc_threads) {
            tx_enqueue_str(c, "ERR_STALL_NOT_LINKED\r\n");
        } else if (match[0] == '\0') {
            tx_enqueue_str(c, "ERR_STALL_USAGE\r\n");
        } else {
            static char s_stall_buf[3072];
            const int found = enuma_dump_proc_threads(match, s_stall_buf, sizeof(s_stall_buf));
            char hdr[64];
            snprintf(hdr, sizeof(hdr), "STALL_OK found=%d\r\n", found);
            tx_enqueue_str(c, hdr);
            if (found > 0) {
                tx_enqueue_str(c, s_stall_buf);
            }
            tx_enqueue_str(c, "=== END STALL ===\r\n");
        }
    } else if (strcmp(cmd, "top") == 0) {
        if (!&enuma_dump_top_procs) {
            tx_enqueue_str(c, "ERR_TOP_NOT_LINKED\r\n");
        } else {
            static char s_top_buf[2048];
            const int n = enuma_dump_top_procs(s_top_buf, sizeof(s_top_buf));
            if (n > 0) {
                tx_enqueue_str(c, s_top_buf);
            }
            tx_enqueue_str(c, "=== END TOP ===\r\n");
        }
    } else if (strcmp(cmd, "wms") == 0) {
        if (&enuma_cc_get_wms_wds_diag) {
            char wbuf[512];
            if (enuma_cc_get_wms_wds_diag(wbuf, sizeof(wbuf)) > 0) {
                tx_enqueue_str(c, wbuf);
            }
        } else {
            tx_enqueue_str(c, "BB_CC_WMS unavailable\r\n");
        }
    } else if (strcmp(cmd, "help") == 0) {
        tx_enqueue_str(c, "commands: ping | status | batt | top | torch [0..1000] | bt | psci [0..4] | dpu | fps | fps-reset | gpu | wifi | bb | wms | audio | audio-retry | audio-tone | orient <1..4|auto> | rtc | rtc-set <epoch> | tap | swipe | key | snap [preview|full] | ls | cat | klog | trace-start | trace-stop | trace-dump | fw-open | fw-hex | fw-close | temp | crash | fastboot | reboot-fastboot | reboot | help\r\n");
    } else if (cmd[0] != '\0') {
        tx_enqueue_str(c, "unknown command (try: ping, status, dpu, fastboot, reboot, help)\r\n");
    }
}

static void usb_vendor_cb(void *ctx, uint8_t req, uint16_t val, uint16_t)
{
    auto *c = static_cast<UsbCdcContext *>(ctx);
    if (req == 0xFBu && (val == 1u || val == 2u))
        c->reboot_action = static_cast<uint32_t>(val);
}

static void process_rx_bytes(UsbCdcContext *c, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        const char ch = static_cast<char>(data[i]);
        if (ch == '\r' || ch == '\n') {
            c->cmd_buf[c->cmd_len] = '\0';
            if (strcmp(c->cmd_buf, "!!!FB") == 0) {
                trigger_psci_reboot(true, ENUMA_LH_REASON_OOB_FASTBOOT);
            }
            if (c->cmd_len > 0u)
                handle_command(c, c->cmd_buf);
            c->cmd_len = 0u;
        } else if (c->cmd_len + 1u < sizeof(c->cmd_buf)) {
            c->cmd_buf[c->cmd_len++] = ch;
        }
    }
}

static void usb_cdc_worker(void *, wait_result_t)
{
    memset(&g_ctx, 0, sizeof(g_ctx));
    // Pre-map PM8150 PON SPMI 8 KiB pages immediately for zero-allocation panic-to-fastboot.
    init_panic_spmi_premap();
    // Early-boot capture of previous DRAM ramoops last-hang snapshot (0xB03E0000) before any new logs.
    init_lasthang_ramoops();
    init_prev_uefi_log();
    // Brief yield before checking USB30_PRIM GDSC / clocks (no longer 5s dead sleep).
    IOSleep(5u);
    enuma_usb_diag[0] = 1u;

    // Guard against SError if UEFI/boot left USB30_PRIM GDSC or master clock off.
    {
        UsbMmio gcc = {};
        if (!gcc.init(0x0010F000ULL, 0x1000u)) {
            enuma_usb_diag[0] = 0xE0u;
            return;
        }
        const uint32_t gdscr = *reinterpret_cast<volatile uint32_t *>(gcc.base + 0x04u);
        const uint32_t mcbcr = *reinterpret_cast<volatile uint32_t *>(gcc.base + 0x10u);
        gcc.release();
        if (((gdscr & (1u << 31)) == 0u) || ((mcbcr & (1u << 31)) != 0u)) {
            enuma_usb_diag[0] = 0xE3u;
            enuma_usb_diag[1] = gdscr;
            enuma_usb_diag[2] = mcbcr;
            printf("enuma usb: usb30_prim unpowered gdscr=0x%x mcbcr=0x%x\n", gdscr, mcbcr);
            return;
        }
    }

    if (!g_ctx.dwc3.init(SM8250_USB0_DWC3_PHYS, SM8250_USB0_DWC3_SIZE) ||
        !g_ctx.smmu.init(SM8250_APPS_SMMU_PHYS, SM8250_APPS_SMMU_SIZE)) {
        enuma_usb_diag[0] = 0xE1u;
        printf("enuma usb: mmio map failed\n");
        g_ctx.dwc3.release();
        g_ctx.smmu.release();
        return;
    }
    (void)g_ctx.qscratch.init(SM8250_USB0_QSCRATCH_PHYS, SM8250_USB0_QSCRATCH_SIZE);
    (void)g_ctx.hsphy.init(SM8250_USB0_HSPHY_PHYS, SM8250_USB0_HSPHY_SIZE);

    static const struct sm8250_dwc3_ops kOps = {
        .ctx = &g_ctx,
        .mmio_read32 = usb_mmio_rd32,
        .mmio_write32 = usb_mmio_wr32,
        .delay_us = usb_delay_us,
        .memory_barrier = usb_mb,
        .dma_alloc = usb_dma_alloc,
        .dma_free = usb_dma_free,
        .rx_cb = nullptr,
        .dma_clean = usb_dma_clean,
        .dma_inv = usb_dma_inv,
        .vendor_cb = usb_vendor_cb,
    };

    enuma_usb_diag[0] = 2u;
    int rc;
    {
        AppsSmmuLock smmu_lk;
        rc = sm8250_dwc3_init(&g_ctx.dev, &kOps);
    }
    enuma_usb_diag[1] = g_ctx.dev.gsnpsid;
    if (rc != SM8250_DWC3_OK) {
        enuma_usb_diag[0] = 0xE2u;
        enuma_usb_diag[2] = (rc == SM8250_DWC3_ERR_SMMU) ? g_ctx.dev.smmu_slot : static_cast<uint32_t>(-rc);
        printf("enuma usb: dwc3 init failed rc=%d gsnpsid=0x%x smmu_info=0x%x\n",
               rc, g_ctx.dev.gsnpsid, g_ctx.dev.smmu_slot);
        return;
    }

    enuma_usb_diag[0] = 3u;
    printf("enuma usb: cdc-acm ready gsnpsid=0x%x smmu_slot=%u\n",
           g_ctx.dev.gsnpsid, g_ctx.dev.smmu_slot);

    uint32_t usb_force_poll = 0u;
    const bool usb_poll_only =
        PE_parse_boot_argn("enuma-usb-poll", &usb_force_poll, sizeof(usb_force_poll)) && usb_force_poll != 0u;
    dwc3_try_attach_irq(usb_poll_only);
    uint32_t irq_attach_retries = 0u;
    uint64_t next_irq_retry_ns = usb_now_ns() + 1000000000ULL;

    uint64_t last_status_ns = 0ULL;
    bool greeted = false;
    for (;;) {
        if (!g_dwc3_irq_attached && !usb_poll_only && irq_attach_retries < 10u) {
            const uint64_t now_retry_ns = usb_now_ns();
            if (now_retry_ns >= next_irq_retry_ns) {
                ++irq_attach_retries;
                next_irq_retry_ns = now_retry_ns + 1000000000ULL;
                dwc3_try_attach_irq(false);
            }
        }
        const uint32_t vbus_want = __atomic_load_n(&g_vbus_target, __ATOMIC_ACQUIRE);
        if (vbus_want != g_vbus_applied) {
            g_vbus_applied = vbus_want;
            sm8250_dwc3_set_vbus_valid(&g_ctx.dev, vbus_want);
            if (vbus_want == 0u) {
                greeted = false;
                last_status_ns = 0ULL;
            }
        }
        (void)sm8250_dwc3_poll(&g_ctx.dev);
        {
            static bool s_rec_init = false;
            uint64_t rec_ns = 0ULL;
            absolutetime_to_nanoseconds(mach_absolute_time(), &rec_ns);
            if (!s_rec_init) {
                enuma_dwc3_recovery_init(&g_dwc3_rec_state, rec_ns);
                s_rec_init = true;
            }
            const enum enuma_dwc3_rec_action ract = enuma_dwc3_recovery_eval(
                &g_dwc3_rec_state, rec_ns, (g_vbus_applied != 0u), (g_ctx.dev.configuration != 0u),
                false, static_cast<uint32_t>(g_ctx.dev.ep0_state),
                g_ctx.dev.events_total, g_ctx.dev.bus_resets);
            if (ract == ENUMA_DWC3_REC_L1_SOFT_RECONN) {
                (void)sm8250_dwc3_soft_reconnect(&g_ctx.dev);
            } else if (ract == ENUMA_DWC3_REC_L2_REINIT_CTRL) {
                (void)sm8250_dwc3_reinit_controller(&g_ctx.dev);
            }
        }
        {
            uint8_t rx_chunk[128];
            size_t got = 0u;
            while ((got = sm8250_dwc3_bulk_rx_read(&g_ctx.dev, rx_chunk, sizeof(rx_chunk))) > 0u)
                process_rx_bytes(&g_ctx, rx_chunk, got);
        }
        if (g_ctx.dev.configuration && g_ctx.dev.dtr) {
            const uint64_t now_ns = usb_now_ns();
            if (!greeted) {
                greeted = true;
                last_status_ns = now_ns;
                tx_enqueue_str(&g_ctx, "UniXNU enuma USB CDC-ACM ready (commands: status, fastboot, reboot, help)\r\n");
                emit_status_line(&g_ctx);
            } else if ((now_ns - last_status_ns) >= 1000000000ULL) { // ~1s periodic status
                last_status_ns = now_ns;
                emit_status_line(&g_ctx);
            }
        } else {
            greeted = false;
            last_status_ns = 0ULL;
        }
        tx_flush_step(&g_ctx);

        if (g_ctx.reboot_action != 0u) {
            if (g_ctx.fw_vp != NULLVP) {
                vfs_context_t ctx = vfs_context_current();
                if (ctx)
                    (void)vnode_close(g_ctx.fw_vp, FWRITE, ctx);
                g_ctx.fw_vp = NULLVP;
                g_ctx.fw_off = 0;
            }
            const bool to_fastboot = (g_ctx.reboot_action == 2u);
            // Drain pending reply bytes safely from the outer loop (never recursively inside poll).
            for (unsigned i = 0; i < 30u; ++i) {
                tx_flush_step(&g_ctx);
                (void)sm8250_dwc3_poll(&g_ctx.dev);
                IOSleep(2u);
            }
            // Quiesce DWC3 (drop RUN_STOP) so host cleanly detaches the COM port before reset.
            uint32_t dctl = usb_mmio_rd32(&g_ctx, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL);
            usb_mmio_wr32(&g_ctx, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL, dctl & ~DWC3_DCTL_RUN_STOP);
            usb_mb(&g_ctx);
            IOSleep(5u);
            trigger_psci_reboot(to_fastboot);
        }

        enuma_usb_diag[0] = g_ctx.dev.configuration ? 5u : (g_ctx.dev.connected ? 4u : 3u);
        enuma_usb_diag[2] = ((g_ctx.dev.events_total & 0xFFFFu) << 16) |
                            ((static_cast<uint32_t>(g_ctx.dev.dev_addr) & 0x7Fu) << 8) |
                            ((static_cast<uint32_t>(g_ctx.dev.configuration) & 0xFu) << 4) |
                            (static_cast<uint32_t>(g_ctx.dev.ep0_state) & 0xFu);
        enuma_usb_diag[3] = g_ctx.dev.events_total;
        enuma_usb_diag[4] = g_ctx.dev.tx_bytes;
        enuma_usb_diag[5] = g_ctx.dev.rx_bytes;

        __atomic_fetch_add(&enuma_usb_cdc_hb, 1u, __ATOMIC_RELAXED);
        const bool tx_pending = (g_ctx.tx_head != g_ctx.tx_tail) && (g_ctx.dev.configuration != 0u);
        if (g_dwc3_irq_attached) {
            if (tx_pending) {
                dwc3_wait_ms(2u);
            } else {
                sm8250_dwc3_set_irq_mask(&g_ctx.dev, 0);
                if (sm8250_dwc3_pending_events(&g_ctx.dev) == 0u &&
                    __atomic_load_n(&g_dwc3_wake, __ATOMIC_ACQUIRE) == 0u) {
                    const uint32_t wait_ms = (g_vbus_applied == 0u) ? 500u
                        : ((g_ctx.dev.configuration && g_ctx.dev.dtr) ? 500u : 250u);
                    dwc3_wait_ms(wait_ms);
                } else {
                    __atomic_store_n(&g_dwc3_wake, 0u, __ATOMIC_RELEASE);
                }
            }
        } else {
            const uint32_t poll_ms = (g_vbus_applied == 0u) ? 50u
                : ((g_ctx.dev.configuration && g_ctx.dev.dtr) ? 2u : 20u);
            IOSleep(poll_ms);
        }
    }
}

} // namespace

extern "C" void enuma_usb_cdc_set_vbus(uint32_t present)
{
    const uint32_t v = present ? 1u : 0u;
    __atomic_store_n(&g_vbus_target, v, __ATOMIC_RELEASE);
    if (v == 0u) {
        const uint32_t cur = __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_RELAXED);
        if (cur == 4u || cur == 5u) {
            __atomic_store_n(&enuma_usb_diag[0], 3u, __ATOMIC_RELEASE);
        }
    }
    __atomic_store_n(&g_dwc3_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_dwc3_wake)));
}

extern "C" void enuma_usb_cdc_start(void)
{
    static bool started = false;
    if (started) return;
    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("enuma-usb-cdc", &mode, sizeof(mode)) || mode < 1u)
        return;
    started = true;
    enuma_boot_timing_mark_now(ENUMA_BM_USB_CDC_READY);
    g_boot_timing.cntpct_at_pe = read_cntpct_el0();
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(usb_cdc_worker, nullptr, &th) == KERN_SUCCESS && th)
        thread_deallocate(th);
}
