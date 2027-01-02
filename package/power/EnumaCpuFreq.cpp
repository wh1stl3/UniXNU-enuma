// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC (Snapdragon 870, enuma) Qualcomm EPSS 3-cluster + L3 CPU DVFS driver.
// Hardware layout verified from enuma live.dts (qcom,cpufreq-hw-epss):
//   L3     (dom3): 0x18590000 (size 0x1000)
//   Silver (dom0): 0x18591000 (size 0x1000, cpu0-3)
//   Gold   (dom1): 0x18592000 (size 0x1000, cpu4-6)
//   Prime  (dom2): 0x18593000 (size 0x1000, cpu7, up to 3.19 GHz on SM8250-AC)
//
// Boot-arg `enuma-cpufreq`:
//   0 / unset: read-only LUT discovery + log
//   1:         static performance mode (set each domain to max LUT row once)
//   2:         load-driven DVFS governor loop (8ms tick + touch boost + GPU frame floor)
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/kern_types.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include "EnumaFrameTrace.h"
#include "EnumaFreqOptPolicy.h"
#include "EnumaSchedPolicy.h"
#include "EnumaThermal.h"

extern "C" volatile uint32_t enuma_sched_panel_dark = 0u;
extern "C" volatile uint64_t enuma_sched_compute_burst_ns = 0ULL;
extern "C" volatile uint64_t enuma_sched_touch_boost_until_ns = 0ULL;
extern "C" volatile uint64_t enuma_wi_overrun_until_ns = 0ULL;
extern "C" volatile uint32_t enuma_wi_overruns = 0u;
extern "C" volatile uint32_t enuma_bright_idle_blk_mask = 0u;
extern "C" volatile uint32_t enuma_bright_idle_drop_now = 0u;
extern "C" volatile uint32_t enuma_cpufreq_util_diag[4] = {};
extern "C" volatile uint64_t enuma_last_touch_down_ns = 0ULL;
extern "C" volatile uint64_t enuma_last_scroll_ns = 0ULL;
extern "C" volatile uint64_t enuma_last_drag_ns = 0ULL;
extern "C" volatile uint64_t enuma_last_powerkey_ns = 0ULL;
extern "C" volatile uint64_t enuma_launch_boost_until_ns = 0ULL;
extern "C" uint32_t enuma_dfps_get_hz(void) __attribute__((weak_import));
extern "C" volatile uint64_t enuma_cpufreq_rush_diag[2] = {}; /* [0]=triggers [1]=cancels */
extern "C" uint32_t enuma_venus_get_cur_opp(void) __attribute__((weak_import));
extern "C" void enuma_cpufreq_kick(void);
extern "C" void enuma_gpu_dcvs_kick(void) __attribute__((weak_import));
extern "C" int enuma_ddr_bw_set_level(uint32_t high) __attribute__((weak_import));
extern "C" volatile uint64_t enuma_fp_dec_pages __attribute__((weak_import));
extern "C" int enuma_dfps_auto_tick(uint64_t now_ns, bool screen_on, bool touch_active,
                                    bool frame_active, bool video_playing) __attribute__((weak_import));
extern "C" volatile uint64_t cs_native4k_bytes __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_submit_seq __attribute__((weak_import));
extern "C" volatile uint64_t enuma_gpu_last_submit_ns __attribute__((weak_import));
extern "C" volatile uint32_t *enuma_adreno_ring0_fence_ptr __attribute__((weak_import));
extern "C" volatile uint32_t enuma_adreno_ring0_submitted __attribute__((weak_import));

static struct enuma_wi_frame_tracker g_enuma_wi_tracker = {};
static volatile uint32_t g_ui_quantum_expiries = 0u;
static volatile uint32_t g_wi_boost_enabled = 1u;
static volatile uint32_t g_cpufreq_kick_seq = 0u;
static volatile uint32_t g_cpufreq_sleeping = 0u;

static void enuma_perfctl_wi_notify(perfcontrol_state_t /*unused*/,
                                    perfcontrol_work_interval_t wi)
{
    if (!wi || __atomic_load_n(&g_wi_boost_enabled, __ATOMIC_RELAXED) == 0u)
        return;
    if (__atomic_load_n(&enuma_sched_panel_dark, __ATOMIC_ACQUIRE) != 0u)
        return;
    const int slot = enuma_wi_classify_interactive(wi->create_flags);
    if (slot < 0)
        return;
    uint64_t now_ticks = 0ULL, now_ns = 0ULL;
    clock_get_uptime(&now_ticks);
    absolutetime_to_nanoseconds(now_ticks, &now_ns);

    uint64_t start_ns = 0ULL, finish_ns = 0ULL, deadline_ns = 0ULL;
    if (wi->start != 0ULL)
        absolutetime_to_nanoseconds(wi->start, &start_ns);
    if (wi->finish != 0ULL)
        absolutetime_to_nanoseconds(wi->finish, &finish_ns);
    if (wi->deadline != 0ULL)
        absolutetime_to_nanoseconds(wi->deadline, &deadline_ns);

    const uint64_t frame_ts = (finish_ns != 0ULL) ? finish_ns : now_ns;
    const bool cont_run = enuma_wi_frame_run_update(&g_enuma_wi_tracker, slot, frame_ts);
    const bool overrun = enuma_wi_is_overrun(start_ns, (finish_ns != 0ULL) ? finish_ns : now_ns, deadline_ns);
    if (overrun && (cont_run || slot == 0 || slot == 3)) {
        const uint64_t until = now_ns + 200ULL * 1000000ULL;
        uint64_t cur_ovr = __atomic_load_n(&enuma_wi_overrun_until_ns, __ATOMIC_RELAXED);
        while (until > cur_ovr &&
               !__atomic_compare_exchange_n(&enuma_wi_overrun_until_ns, &cur_ovr, until,
                                            true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
        uint64_t cur_tb = __atomic_load_n(&enuma_sched_touch_boost_until_ns, __ATOMIC_RELAXED);
        while (until > cur_tb &&
               !__atomic_compare_exchange_n(&enuma_sched_touch_boost_until_ns, &cur_tb, until,
                                            true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
        __atomic_fetch_add(&enuma_wi_overruns, 1u, __ATOMIC_RELAXED);
        enuma_cpufreq_kick();
        if (&enuma_gpu_dcvs_kick)
            enuma_gpu_dcvs_kick();
    }
}

static void enuma_perfctl_state_update(perfcontrol_event event,
                                       uint32_t /*cpu_id*/,
                                       uint64_t /*timestamp*/,
                                       uint32_t /*flags*/,
                                       struct perfcontrol_thread_data *thr_data,
                                       void * /*unused*/)
{
    if (event == QUANTUM_EXPIRY && thr_data != nullptr &&
        thr_data->perfctl_class >= PERFCONTROL_CLASS_USER_INITIATED) {
        __atomic_fetch_add(&g_ui_quantum_expiries, 1u, __ATOMIC_RELAXED);
    }
}

static struct sched_perfcontrol_callbacks g_enuma_perfctl_cbs = {
    .version = SCHED_PERFCONTROL_CALLBACKS_VERSION_7,
    .work_interval_notify = enuma_perfctl_wi_notify,
    .state_update = enuma_perfctl_state_update,
};

static int g_cpufreq_wait_evt = 0;

// XNU scheduler load metrics (osfmk/kern/sched_average.c, scaled by LOAD_SCALE = 1000).
extern "C" {
typedef struct processor *processor_t;
extern processor_t processor_array[64];
extern unsigned int processor_count;
extern void processor_cpu_load_info(processor_t processor, uint32_t ticks[4]);
}
extern "C" uint32_t avenrun[3];
extern "C" uint32_t mach_factor[3];
extern "C" uint32_t sched_load_average;
extern "C" void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores);
extern "C" uint32_t sched_mach_factor;
extern "C" uint32_t processor_avail_count;
extern "C" volatile uint32_t armcpu_cpu_init_completed __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_touch_ns;
extern "C" volatile uint64_t enuma_last_frame_miss_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_wifi_last_io_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_wifi_data_io_ns __attribute__((weak_import));
extern "C" volatile uint32_t enuma_ufs_gate_diag[6] __attribute__((weak_import));
extern "C" volatile uint64_t native_data_io_reads __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_async_reads __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_venus_media_diag[14] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));
extern "C" struct NativeAdrenoMetalDiag {
    uint32_t opens, busy, bad, closes, reports, property_reads, foreign_opens, foreign_type;
    uint32_t name_reads, calls, last_selector, last_status, ext_entries, ext_selector, ext_status;
    uint32_t ext_in, ext_out, tunnel_calls, probes, sel_bits[8], mb_maps, mb_calls;
    uint32_t marks_total, marks[16], chk_macf, chk_res, chk_type, type_pass_lo, type_pass_hi;
    uint32_t attach_status, inflight, inflight_since_calls, forced_unmaps;
} native_adreno_metal_diag;

extern "C" volatile uint32_t enuma_cpufreq_mhz[4] = {0u, 0u, 0u, 0u};

#define EPSS_L3_PHYS            0x18590000ULL
#define EPSS_DOM0_PHYS          0x18591000ULL
#define EPSS_DOM1_PHYS          0x18592000ULL
#define EPSS_DOM2_PHYS          0x18593000ULL
#define EPSS_DOMAIN_SIZE        0x00001000ULL

#define EPSS_REG_ENABLE         0x000u
#define EPSS_REG_DOMAIN_STATE   0x020u
#define EPSS_REG_DCVS_CTRL      0x0B0u
#define EPSS_REG_FREQ_LUT       0x100u
#define EPSS_REG_PERF_STATE     0x320u

#define EPSS_LUT_MAX_ROWS       40u
#define EPSS_LUT_ROW_SIZE       4u
#define EPSS_XO_KHZ             19200u
#define EPSS_GPLL0_FALLBACK_KHZ 300000u

#define EPSS_NUM_DOMAINS        4u
#define EPSS_DOM_SILVER         0u
#define EPSS_DOM_GOLD           1u
#define EPSS_DOM_PRIME          2u
#define EPSS_DOM_L3             3u

#define EPSS_POLL_MS            8u
#define EPSS_RAMPDOWN_TICKS     20u
#define EPSS_RAMPDOWN_MAX_STEP  1u
#define XNU_LOAD_SCALE          1000u

static inline uint32_t epss_rd32(void *base, uint32_t off)
{
    return static_cast<volatile uint32_t *>(base)[off / 4u];
}

static inline void epss_wr32(void *base, uint32_t off, uint32_t val)
{
    static_cast<volatile uint32_t *>(base)[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

struct epss_domain {
    uint64_t phys;
    IOMemoryDescriptor *desc;
    IOMemoryMap *map;
    void *base;
    uint32_t rows;
    uint32_t freq_khz[EPSS_LUT_MAX_ROWS];
    uint32_t cur_idx;
    uint32_t low_ticks;
};

static bool epss_map_domain(struct epss_domain *dom)
{
    dom->desc = IOMemoryDescriptor::withPhysicalAddress(
        dom->phys, EPSS_DOMAIN_SIZE, kIODirectionInOut);
    dom->map = dom->desc ? dom->desc->map(kIOMapInhibitCache) : nullptr;
    if (!dom->map) {
        OSSafeReleaseNULL(dom->desc);
        return false;
    }
    dom->base = reinterpret_cast<void *>(dom->map->getVirtualAddress());
    return true;
}

static void epss_unmap_domain(struct epss_domain *dom)
{
    dom->base = nullptr;
    OSSafeReleaseNULL(dom->map);
    OSSafeReleaseNULL(dom->desc);
}

static void epss_discover_lut(struct epss_domain *dom, uint32_t idx)
{
    dom->rows = 0u;
    if (!dom->base)
        return;

    uint32_t prev_src = 0u;
    uint32_t prev_lval = 0u;
    for (uint32_t row = 0u; row < EPSS_LUT_MAX_ROWS; ++row) {
        uint32_t val = epss_rd32(dom->base, EPSS_REG_FREQ_LUT + row * EPSS_LUT_ROW_SIZE);
        if (val == 0u)
            break;
        uint32_t src = (val >> 30) & 3u;
        uint32_t l_val = val & 0xffu;
        if (row > 0u && src == prev_src && l_val == prev_lval)
            break;
        // Peer alignment (j716f/pdx203): skip single-core-only turbo rows on multi-core domains.
        if (idx < EPSS_DOM_PRIME && dom->rows > 0u && ((val >> 16) & 7u) == 1u)
            break;
        dom->freq_khz[row] = src ? (EPSS_XO_KHZ * l_val) : EPSS_GPLL0_FALLBACK_KHZ;
        dom->rows = row + 1u;
        prev_src = src;
        prev_lval = l_val;
    }

    uint32_t en = epss_rd32(dom->base, EPSS_REG_ENABLE) & 1u;
    uint32_t cur = epss_rd32(dom->base, EPSS_REG_PERF_STATE);
    uint32_t lval = epss_rd32(dom->base, EPSS_REG_DOMAIN_STATE) & 0xffu;
    uint32_t min_khz = dom->rows ? dom->freq_khz[0] : 0u;
    uint32_t max_khz = dom->rows ? dom->freq_khz[dom->rows - 1u] : 0u;

    if (dom->rows > 0u) {
        dom->cur_idx = (cur < dom->rows) ? cur : (dom->rows - 1u);
        if (idx < EPSS_NUM_DOMAINS)
            enuma_cpufreq_mhz[idx] = dom->freq_khz[dom->cur_idx] / 1000u;
    } else {
        dom->cur_idx = 0u;
        if (idx < EPSS_NUM_DOMAINS)
            enuma_cpufreq_mhz[idx] = 0u;
    }

    printf("enuma cpufreq: dom%u rows=%u min=%u max=%u kHz cur=%u (lval=%u en=%u)\n",
           idx, dom->rows, min_khz, max_khz, cur, lval, en);
}

static void epss_set_perf_idx(struct epss_domain *dom, uint32_t idx, uint32_t target)
{
    if (!dom->base || dom->rows == 0u)
        return;
    if (target >= dom->rows)
        target = dom->rows - 1u;
    if (target == dom->cur_idx)
        return;
    epss_wr32(dom->base, EPSS_REG_PERF_STATE, target);
    // Peer alignment (j716f/gts7xlwifi): when per-core DCVS_CTRL bit 0 is set, write all cores in cluster.
    if (idx < EPSS_DOM_L3 && (epss_rd32(dom->base, EPSS_REG_DCVS_CTRL) & 1u)) {
        const uint32_t ncores = (idx == EPSS_DOM_SILVER) ? 4u : ((idx == EPSS_DOM_GOLD) ? 3u : 1u);
        for (uint32_t c = 1u; c < ncores; ++c) {
            epss_wr32(dom->base, EPSS_REG_PERF_STATE + c * 4u, target);
        }
    }
    dom->cur_idx = target;
    if (idx < EPSS_NUM_DOMAINS) {
        enuma_cpufreq_mhz[idx] = dom->freq_khz[dom->cur_idx] / 1000u;
        if (enuma_trace_is_enabled()) {
            const uint8_t ev = static_cast<uint8_t>(ENUMA_TRACE_EV_CPU_FREQ_C0 + idx);
            enuma_trace_record(ENUMA_TRACE_CAT_CPU, ev, ENUMA_TRACE_PHASE_COUNTER,
                               mach_absolute_time(), dom->freq_khz[dom->cur_idx], dom->cur_idx);
        }
    }
}

static uint32_t compute_cluster_target(uint32_t rows, uint32_t floor_pct,
                                       uint32_t ceil_load_pct, uint32_t load_pct,
                                       bool force_max)
{
    if (rows <= 1u)
        return 0u;
    uint32_t max_idx = rows - 1u;
    if (force_max || load_pct >= ceil_load_pct)
        return max_idx;
    uint32_t floor_idx = (max_idx * floor_pct) / 100u;
    uint32_t span = max_idx - floor_idx;
    uint32_t target = floor_idx + (span * load_pct) / ceil_load_pct;
    return (target > max_idx) ? max_idx : target;
}

static void epss_apply_damped(struct epss_domain *dom, uint32_t idx, uint32_t want_idx)
{
    if (!dom->base || dom->rows == 0u)
        return;
    if (want_idx >= dom->rows)
        want_idx = dom->rows - 1u;

    if (want_idx > dom->cur_idx) {
        dom->low_ticks = 0u;
        epss_set_perf_idx(dom, idx, want_idx);
    } else if (want_idx < dom->cur_idx) {
        if (dom->low_ticks < EPSS_RAMPDOWN_TICKS)
            ++dom->low_ticks;
        if (dom->low_ticks >= EPSS_RAMPDOWN_TICKS) {
            uint32_t diff = dom->cur_idx - want_idx;
            uint32_t step = (diff > EPSS_RAMPDOWN_MAX_STEP) ? EPSS_RAMPDOWN_MAX_STEP : diff;
            epss_set_perf_idx(dom, idx, dom->cur_idx - step);
            // Pace subsequent drops to 1 step per 24ms (3 ticks) to prevent 8ms stair-step drops mid-transition.
            dom->low_ticks = (EPSS_RAMPDOWN_TICKS > 3u) ? (EPSS_RAMPDOWN_TICKS - 3u) : 0u;
        }
    } else {
        dom->low_ticks = 0u;
    }
}

static void cpufreq_worker(void *, wait_result_t)
{
    uint32_t mode = 0u;
    PE_parse_boot_argn("enuma-cpufreq", &mode, sizeof(mode));
    uint32_t boost_ms = ENUMA_CPU_TOUCH_BOOST_MS_DEFAULT;
    PE_parse_boot_argn("enuma-cpufreq-boost-ms", &boost_ms, sizeof(boost_ms));
    uint32_t idle_drop_ms = 2500u;
    PE_parse_boot_argn("enuma-idle-drop-ms", &idle_drop_ms, sizeof(idle_drop_ms));
    int32_t boot_boost_ms = -1;
    PE_parse_boot_argn("enuma-cpufreq-boot-ms", &boot_boost_ms, sizeof(boot_boost_ms));
    uint32_t wi_boost_arg = 1u;
    PE_parse_boot_argn("enuma-wi-boost", &wi_boost_arg, sizeof(wi_boost_arg));
    __atomic_store_n(&g_wi_boost_enabled, (wi_boost_arg != 0u) ? 1u : 0u, __ATOMIC_RELEASE);
    if (wi_boost_arg != 0u) {
        sched_perfcontrol_register_callbacks(&g_enuma_perfctl_cbs, 0);
        printf("enuma cpufreq: registered perfcontrol WI/quantum callbacks (v7)\n");
    }

    struct epss_domain doms[EPSS_NUM_DOMAINS] = {
        { EPSS_DOM0_PHYS, nullptr, nullptr, nullptr, 0u, {}, 0u, 0u },
        { EPSS_DOM1_PHYS, nullptr, nullptr, nullptr, 0u, {}, 0u, 0u },
        { EPSS_DOM2_PHYS, nullptr, nullptr, nullptr, 0u, {}, 0u, 0u },
        { EPSS_L3_PHYS,   nullptr, nullptr, nullptr, 0u, {}, 0u, 0u },
    };

    uint32_t active = 0u;
    for (uint32_t i = 0u; i < EPSS_NUM_DOMAINS; ++i) {
        if (!epss_map_domain(&doms[i])) {
            printf("enuma cpufreq: dom%u map failed (phys=0x%llx)\n", i,
                   static_cast<unsigned long long>(doms[i].phys));
            continue;
        }
        epss_discover_lut(&doms[i], i);
        if (doms[i].rows > 0u)
            ++active;
    }

    printf("enuma cpufreq: mode=%u active=%u/%u boost_ms=%u\n",
           mode, active, EPSS_NUM_DOMAINS, boost_ms);

    if (active == 0u || mode == 0u) {
        for (uint32_t i = 0u; i < EPSS_NUM_DOMAINS; ++i)
            epss_unmap_domain(&doms[i]);
        return;
    }

    if (mode == 1u) {
        for (uint32_t i = 0u; i < EPSS_NUM_DOMAINS; ++i) {
            if (doms[i].rows > 0u) {
                uint32_t max_idx = doms[i].rows - 1u;
                epss_wr32(doms[i].base, EPSS_REG_PERF_STATE, max_idx);
                doms[i].cur_idx = max_idx;
                enuma_cpufreq_mhz[i] = doms[i].freq_khz[max_idx] / 1000u;
            }
            epss_unmap_domain(&doms[i]);
        }
        printf("enuma cpufreq: static performance mode applied\n");
        return;
    }

    if (mode != 2u) {
        for (uint32_t i = 0u; i < EPSS_NUM_DOMAINS; ++i)
            epss_unmap_domain(&doms[i]);
        return;
    }

    // Mode 2: per-CPU cluster load DVFS governor loop (8ms 120Hz-aligned interval + boot/touch/frame-miss boost + >250ms idle min-OPP drop).
    const uint64_t boost_ns = static_cast<uint64_t>(boost_ms) * 1000000ULL;
    const uint64_t idle_drop_ns = static_cast<uint64_t>(idle_drop_ms) * 1000000ULL;
    const uint64_t boot_boost_ns = (boot_boost_ms > 0) ? (static_cast<uint64_t>(boot_boost_ms) * 1000000ULL) : 0ULL;
    const uint64_t frame_miss_boost_ns = 500ULL * 1000000ULL;
    uint32_t pcore_mask = 0u;
    PE_parse_boot_argn("enuma-pcore-mask", &pcore_mask, sizeof(pcore_mask));
    bool pcore_applied = (pcore_mask == 0u);
    uint32_t prev_gpu_submits = (&enuma_gpu_submit_seq)
        ? __atomic_load_n(&enuma_gpu_submit_seq, __ATOMIC_ACQUIRE) : 0u;
    uint32_t prev_flips = (&native_legacy_swapstat)
        ? __atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) : 0u;
    uint64_t prev_ufs_reads = ((&native_data_io_reads)
        ? __atomic_load_n(&native_data_io_reads, __ATOMIC_RELAXED) : 0ULL) +
        ((&native_ufs_async_reads)
        ? __atomic_load_n(&native_ufs_async_reads, __ATOMIC_RELAXED) : 0ULL);
    uint64_t launch_boost_until_ns = 0ULL;
    uint64_t last_frame_ns = 0ULL;
    struct enuma_frame_ts_win s_frame_win = {};
    struct enuma_kick_coalesce s_cpu_rekick = { 0u, ENUMA_KICK_REKICK_MAX_DEFAULT };
    uint64_t frame_floor_until_ns = 0ULL;

    // Optional screen-off / backlight & Venus active playback awareness.
    uint32_t prev_venus_etb = 0u, prev_venus_ftb = 0u;
    uint64_t venus_active_until_ns = 0ULL;
    uint64_t prev_fp_dec = 0ULL, prev_cs4k_bytes = 0ULL;
    // 8-sample (~64ms) + 2-sample (~16ms) per-CPU busy/idle ring for fast per-cluster ramp-up (WALT-lite).
    static constexpr uint32_t kCpuRingLen = 8u;
    static constexpr uint32_t kCpuFastWin = 2u;
    uint32_t hist_busy[kCpuRingLen][8] = {};
    uint32_t hist_tot[kCpuRingLen][8] = {};
    uint32_t ring_idx = 0u;
    bool ring_warm = false;

    auto apply_pct_floor = [](uint32_t want, uint32_t rows, uint32_t pct) -> uint32_t {
        if (rows <= 1u)
            return want;
        uint32_t floor_idx = ((rows - 1u) * pct) / 100u;
        return (want < floor_idx) ? floor_idx : want;
    };

    auto pick_row_for_khz = [](const struct epss_domain &dom, uint32_t need_khz) -> uint32_t {
        if (dom.rows == 0u) return 0u;
        for (uint32_t r = 0u; r < dom.rows; ++r) {
            if (dom.freq_khz[r] >= need_khz)
                return r;
        }
        return dom.rows - 1u;
    };

    uint64_t start_ticks = 0ULL, worker_start_ns = 0ULL;
    clock_get_uptime(&start_ticks);
    absolutetime_to_nanoseconds(start_ticks, &worker_start_ns);

    for (;;) {
        const uint32_t pre_kick = __atomic_load_n(&g_cpufreq_kick_seq, __ATOMIC_ACQUIRE);
        uint64_t ticks = 0ULL, now_ns = 0ULL;
        clock_get_uptime(&ticks);
        absolutetime_to_nanoseconds(ticks, &now_ns);

        const uint64_t last_touch_ns = __atomic_load_n(&enuma_last_touch_ns, __ATOMIC_ACQUIRE);
        if (!pcore_applied &&
            __atomic_load_n(&processor_avail_count, __ATOMIC_RELAXED) >= 8u &&
            (!(&armcpu_cpu_init_completed) ||
             __atomic_load_n(&armcpu_cpu_init_completed, __ATOMIC_ACQUIRE) != 0u)) {
            pcore_applied = true;
            sched_perfcontrol_update_recommended_cores(pcore_mask);
            printf("enuma cpufreq: recommended_cores=0x%x (A77 P-core placement)\n", pcore_mask);
        }
        const uint64_t last_miss_ns = (&enuma_last_frame_miss_ns)
            ? __atomic_load_n(&enuma_last_frame_miss_ns, __ATOMIC_ACQUIRE) : 0ULL;
        const bool ui_ready = (&native_legacy_swapstat) &&
                              (__atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) >= 48u);
        const bool bcl_boost_ok =
            (__atomic_load_n(&enuma_bcl_state.active, __ATOMIC_RELAXED) == 0u) ||
            (__atomic_load_n(&enuma_bcl_state.allow_boost, __ATOMIC_ACQUIRE) != 0u);
        const bool thermal_boost_ok =
            ((__atomic_load_n(&enuma_thermal_state.active, __ATOMIC_RELAXED) == 0u) ||
             (__atomic_load_n(&enuma_thermal_state.allow_boost, __ATOMIC_ACQUIRE) != 0u)) &&
            bcl_boost_ok;
        const uint64_t elapsed_ns = (now_ns >= worker_start_ns) ? (now_ns - worker_start_ns) : 0ULL;
        const bool boot_boost_time_ok = (boot_boost_ms < 0)
            ? (elapsed_ns < 75000000000ULL)
            : (boot_boost_ms > 0 && elapsed_ns < boot_boost_ns);
        const bool boot_boost = thermal_boost_ok && !ui_ready && boot_boost_time_ok;
        const uint32_t qexp = __atomic_exchange_n(&g_ui_quantum_expiries, 0u, __ATOMIC_RELAXED);
        static uint64_t s_qexp_boost_until_ns = 0ULL;
        static uint32_t s_qexp_win[4] = {};
        static uint32_t s_qexp_win_idx = 0u;
        const bool qexp_win_hit = enuma_cpufreq_qexp_window_boost(s_qexp_win, &s_qexp_win_idx, qexp);
        const uint64_t wi_ovr_until = __atomic_load_n(&enuma_wi_overrun_until_ns, __ATOMIC_ACQUIRE);
        const bool wi_boost = thermal_boost_ok && ui_ready &&
                              ((wi_ovr_until != 0ULL && now_ns < wi_ovr_until) ||
                               (s_qexp_boost_until_ns != 0ULL && now_ns < s_qexp_boost_until_ns));
        const bool miss_boost = wi_boost ||
                                (thermal_boost_ok && ui_ready && (last_miss_ns != 0ULL) &&
                                (now_ns <= last_miss_ns || (now_ns - last_miss_ns) <= frame_miss_boost_ns));
        const uint64_t cur_data_reads = (&native_data_io_reads)
            ? __atomic_load_n(&native_data_io_reads, __ATOMIC_RELAXED) : 0ULL;
        const uint32_t cur_async_reads = (&native_ufs_async_reads)
            ? __atomic_load_n(&native_ufs_async_reads, __ATOMIC_RELAXED) : 0u;
        const uint64_t cur_ufs_reads = cur_data_reads + (uint64_t)cur_async_reads;
        const uint64_t ufs_read_delta = cur_ufs_reads - prev_ufs_reads;
        prev_ufs_reads = cur_ufs_reads;
        const uint64_t cur_fp_dec = (&enuma_fp_dec_pages)
            ? __atomic_load_n(&enuma_fp_dec_pages, __ATOMIC_RELAXED) : 0ULL;
        const uint64_t fp_dec_delta = cur_fp_dec - prev_fp_dec;
        prev_fp_dec = cur_fp_dec;
        const uint64_t cur_cs4k_bytes = (&cs_native4k_bytes)
            ? __atomic_load_n(&cs_native4k_bytes, __ATOMIC_RELAXED) : 0ULL;
        const uint64_t cs4k_delta = cur_cs4k_bytes - prev_cs4k_bytes;
        prev_cs4k_bytes = cur_cs4k_bytes;
        const uint32_t cur_venus_etb = (&enuma_venus_media_diag)
            ? __atomic_load_n(&enuma_venus_media_diag[10], __ATOMIC_RELAXED) : 0u;
        const uint32_t cur_venus_ftb = (&enuma_venus_media_diag)
            ? __atomic_load_n(&enuma_venus_media_diag[11], __ATOMIC_RELAXED) : 0u;
        if (cur_venus_etb != prev_venus_etb || cur_venus_ftb != prev_venus_ftb) {
            prev_venus_etb = cur_venus_etb;
            prev_venus_ftb = cur_venus_ftb;
            venus_active_until_ns = now_ns + 350ULL * 1000000ULL;
        }
        const bool venus_active_now = (now_ns < venus_active_until_ns);
        const bool recent_touch_3s = (last_touch_ns != 0ULL) &&
                                     (now_ns <= last_touch_ns || (now_ns - last_touch_ns) <= 3000ULL * 1000000ULL);
        const uint32_t prev_u2_pm = __atomic_load_n(&enuma_cpufreq_util_diag[2], __ATOMIC_RELAXED);
        const bool launch_was_active = (now_ns < launch_boost_until_ns);
        /* #77: Video streaming UFS I/O must NOT trigger/renew launch_boost when untouched. */
        const bool heavy_cold_load = !(venus_active_now && !recent_touch_3s) &&
            enuma_cpufreq_should_renew_launch(
                recent_touch_3s, ufs_read_delta, fp_dec_delta, cs4k_delta, prev_u2_pm, launch_was_active);
        if (thermal_boost_ok && ui_ready && heavy_cold_load) {
            launch_boost_until_ns = now_ns + static_cast<uint64_t>(ENUMA_CPU_LAUNCH_BOOST_MS_DEFAULT) * 1000000ULL;
            __atomic_store_n(&enuma_launch_boost_until_ns, launch_boost_until_ns, __ATOMIC_RELEASE);
        }
        const bool launch_boost = thermal_boost_ok && ui_ready && (now_ns < launch_boost_until_ns);
        const uint64_t last_touch_down_ns = __atomic_load_n(&enuma_last_touch_down_ns, __ATOMIC_ACQUIRE);
        const uint64_t last_scroll_ns = __atomic_load_n(&enuma_last_scroll_ns, __ATOMIC_ACQUIRE);
        const uint64_t last_drag_ns = __atomic_load_n(&enuma_last_drag_ns, __ATOMIC_ACQUIRE);
        const uint64_t last_powerkey_ns = __atomic_load_n(&enuma_last_powerkey_ns, __ATOMIC_ACQUIRE);
        const uint32_t cur_dfps_hz = (&enuma_dfps_get_hz != nullptr)
            ? enuma_dfps_get_hz() : 120u;
        const bool dfps_high = (cur_dfps_hz >= 90u);
        const bool tap_active = thermal_boost_ok && ui_ready && (last_touch_down_ns != 0ULL) &&
                                (now_ns <= last_touch_down_ns ||
                                 (now_ns - last_touch_down_ns) <= static_cast<uint64_t>(ENUMA_HYPEROS_TAP_MS) * 1000000ULL);
        const bool scroll_active = thermal_boost_ok && ui_ready && (boost_ms > 0u) && (last_scroll_ns != 0ULL) &&
                                   (now_ns <= last_scroll_ns || (now_ns - last_scroll_ns) <= boost_ns);
        const bool drag_boost = thermal_boost_ok && ui_ready && (last_drag_ns != 0ULL) &&
                                (now_ns <= last_drag_ns ||
                                 (now_ns - last_drag_ns) <= static_cast<uint64_t>(ENUMA_HYPEROS_DRAG_MS) * 1000000ULL);
        const bool powerkey_boost = thermal_boost_ok && (last_powerkey_ns != 0ULL) &&
                                    (now_ns <= last_powerkey_ns ||
                                     (now_ns - last_powerkey_ns) <= static_cast<uint64_t>(ENUMA_HYPEROS_POWERKEY_MS) * 1000000ULL);
        /* HyperOS OS1.0.3.0: short tap ONLY lifts Little 1344 MHz; Scroll/Drag/Powerkey/Launch touch Big/Prime. */
        const bool burst_touch = false;
        const bool touch_only = scroll_active || drag_boost;
        const bool venus_playing = venus_active_now && !touch_only && !launch_boost && !powerkey_boost;
        const bool video_steady = venus_playing && !recent_touch_3s;
        /* #77/Wave9: Keep 3s scroll inertia/danmaku responsive; only gate untouched steady video. */
        const bool full_boost = boot_boost || launch_boost || powerkey_boost || (miss_boost && !video_steady);
        const bool touch_boost = full_boost || touch_only;

        /* Wave 10 #3: Use real Submit/SubmitManifest seq + ring0 inflight + DPU flips;
         * generic native_adreno_metal_diag.calls is diag-only (BO alloc/WaitFence must not boost). */
        const uint32_t cur_gpu_submits = (&enuma_gpu_submit_seq)
            ? __atomic_load_n(&enuma_gpu_submit_seq, __ATOMIC_ACQUIRE) : 0u;
        const uint64_t last_gpu_sub_ns = (&enuma_gpu_last_submit_ns)
            ? __atomic_load_n(&enuma_gpu_last_submit_ns, __ATOMIC_RELAXED) : 0ULL;
        const volatile uint32_t *fp_cpu = (&enuma_adreno_ring0_fence_ptr)
            ? __atomic_load_n(&enuma_adreno_ring0_fence_ptr, __ATOMIC_ACQUIRE) : nullptr;
        const uint32_t ring_sub_cpu = (&enuma_adreno_ring0_submitted)
            ? __atomic_load_n(&enuma_adreno_ring0_submitted, __ATOMIC_ACQUIRE) : 0u;
        const bool ring_inflight_cpu = (fp_cpu != nullptr) &&
            (ring_sub_cpu != __atomic_load_n(fp_cpu + 1, __ATOMIC_ACQUIRE));
        const uint32_t cur_flips = (&native_legacy_swapstat)
            ? __atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) : 0u;
        const bool gpu_submitted = (cur_gpu_submits != prev_gpu_submits);
        const bool flip_completed = (cur_flips != prev_flips);
        const bool frame_activity = gpu_submitted || flip_completed || ring_inflight_cpu;
        if (frame_activity) {
            last_frame_ns = now_ns;
        }
        const bool pre_screen_off = ui_ready && (&enuma_bl_diag) &&
                                    (__atomic_load_n(&enuma_bl_diag[3], __ATOMIC_RELAXED) == 0u) &&
                                    (__atomic_load_n(&enuma_bl_diag[5], __ATOMIC_RELAXED) == 0u);
        /* Wave 10 #2: Arm 4.17 ms Half-Frame Rush from true GPU submit timestamp, auto-expire at 16.67 ms. */
        static struct enuma_half_frame_rush_state s_rush = {};
        if (flip_completed || video_steady || !thermal_boost_ok || pre_screen_off) {
            enuma_half_frame_rush_cancel(&s_rush);
        } else if (gpu_submitted && !s_rush.armed && !video_steady) {
            const uint64_t sub_ts = (last_gpu_sub_ns != 0ULL && last_gpu_sub_ns <= now_ns) ? last_gpu_sub_ns : now_ns;
            enuma_half_frame_rush_arm_at(&s_rush, sub_ts, cur_gpu_submits);
        }
        const bool rush_boost = thermal_boost_ok && ui_ready && dfps_high && !video_steady && !pre_screen_off &&
                                enuma_half_frame_rush_eval(&s_rush, now_ns);
        __atomic_store_n(&enuma_cpufreq_rush_diag[0], s_rush.triggers, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_cpufreq_rush_diag[1], s_rush.cancels, __ATOMIC_RELAXED);
        prev_gpu_submits = cur_gpu_submits;
        prev_flips = cur_flips;
        const uint32_t gpu_active_wins = enuma_frame_ts_win_record_and_count(
            &s_frame_win, now_ns, gpu_submitted || flip_completed, ENUMA_FRAME_TS_WIN_NS);
        if (gpu_active_wins >= 1u || ring_inflight_cpu)
            frame_floor_until_ns = now_ns + 350ULL * 1000000ULL;
        const bool frame_floor = (now_ns < frame_floor_until_ns);
        const bool screen_off = pre_screen_off;
        if (&enuma_dfps_auto_tick) {
            const bool dfps_screen_on = ui_ready && !screen_off;
            const bool dfps_touch_active = (last_touch_ns != 0ULL) &&
                                           (now_ns <= last_touch_ns ||
                                            (now_ns - last_touch_ns) <= 250ULL * 1000000ULL);
            /* Ignore SpringBoard 10 Hz clock heartbeats; require >=3 active slots in 128 ms window. */
            const bool dfps_frame_active = (gpu_active_wins >= 3u);
            const bool dfps_video_playing = (now_ns < venus_active_until_ns);
            (void)enuma_dfps_auto_tick(now_ns, dfps_screen_on, dfps_touch_active,
                                       dfps_frame_active, dfps_video_playing);
        }
        __atomic_store_n(&enuma_sched_panel_dark, screen_off ? 1u : 0u, __ATOMIC_RELEASE);
        if (screen_off) {
            __atomic_store_n(&enuma_sched_compute_burst_ns, 0ULL, __ATOMIC_RELEASE);
            __atomic_store_n(&enuma_sched_touch_boost_until_ns, 0ULL, __ATOMIC_RELEASE);
            __atomic_store_n(&enuma_wi_overrun_until_ns, 0ULL, __ATOMIC_RELEASE);
            s_qexp_win[0] = s_qexp_win[1] = s_qexp_win[2] = s_qexp_win[3] = 0u;
            s_qexp_boost_until_ns = 0ULL;
        } else if (touch_boost) {
            const uint64_t cur_tb = __atomic_load_n(&enuma_sched_touch_boost_until_ns, __ATOMIC_RELAXED);
            const uint64_t want_tb = now_ns + 300ULL * 1000000ULL;
            if (want_tb > cur_tb)
                __atomic_store_n(&enuma_sched_touch_boost_until_ns, want_tb, __ATOMIC_RELEASE);
        }

        // Sample per-CPU busy/idle ticks over max(win64ms, fast16ms) sliding windows
        // BEFORE bright_idle_drop / DDR bandwidth gating so single-threaded CPU-bound
        // work (e.g. dyld4 PrebuiltLoaderSet build during cold launch) is never throttled.
        uint32_t cpu_util_pm[8] = {};
        const unsigned int ncpu = (processor_count < 8u) ? processor_count : 8u;
        const uint32_t fast_idx = (ring_idx + kCpuRingLen - kCpuFastWin) % kCpuRingLen;
        for (unsigned int c = 0u; c < ncpu; ++c) {
            processor_t pr = processor_array[c];
            uint32_t ct[4] = {};
            if (pr)
                processor_cpu_load_info(pr, ct);
            const uint32_t busy = ct[0] + ct[1] + ct[3];
            const uint32_t tot  = busy + ct[2];
            if (ring_warm) {
                uint32_t u64 = 0u;
                const uint32_t db64 = busy - hist_busy[ring_idx][c];
                const uint32_t dt64 = tot  - hist_tot[ring_idx][c];
                if (dt64 > 0u) {
                    u64 = (db64 * 1000u) / dt64;
                    if (u64 > 1000u) u64 = 1000u;
                }
                uint32_t u16 = 0u;
                const uint32_t db16 = busy - hist_busy[fast_idx][c];
                const uint32_t dt16 = tot  - hist_tot[fast_idx][c];
                if (dt16 > 0u) {
                    u16 = (db16 * 1000u) / dt16;
                    if (u16 > 1000u) u16 = 1000u;
                }
                cpu_util_pm[c] = (u16 > u64) ? u16 : u64;
            }
            hist_busy[ring_idx][c] = busy;
            hist_tot[ring_idx][c]  = tot;
        }
        ring_idx = (ring_idx + 1u) % kCpuRingLen;
        if (ring_idx == 0u) ring_warm = true;

        uint32_t u0_pm = 0u, u1_pm = 0u, u2_pm = 0u, max_util_pm = 0u, sum_util_pm = 0u;
        if (ring_warm) {
            u0_pm = enuma_cpufreq_cluster_util_pm(cpu_util_pm, 0u, 4u);
            u1_pm = enuma_cpufreq_cluster_util_pm(cpu_util_pm, 4u, 7u);
            u2_pm = cpu_util_pm[7];
            for (unsigned int c = 0u; c < ncpu; ++c) {
                if (cpu_util_pm[c] > max_util_pm) max_util_pm = cpu_util_pm[c];
                sum_util_pm += cpu_util_pm[c];
            }
        }

        const uint64_t last_activity_ns = (last_touch_ns > last_frame_ns) ? last_touch_ns : last_frame_ns;
        const uint64_t last_wifi_io_ns = (&enuma_wifi_data_io_ns)
            ? __atomic_load_n(&enuma_wifi_data_io_ns, __ATOMIC_ACQUIRE)
            : ((&enuma_wifi_last_io_ns) ? __atomic_load_n(&enuma_wifi_last_io_ns, __ATOMIC_ACQUIRE) : 0ULL);
        const bool wifi_active = (last_wifi_io_ns != 0ULL) &&
                                 (now_ns <= last_wifi_io_ns || (now_ns - last_wifi_io_ns) <= 500ULL * 1000000ULL);
        const bool qexp_heavy = (max_util_pm >= 700u || u1_pm >= 800u || u2_pm >= 800u);
        if (qexp_win_hit && qexp_heavy && thermal_boost_ok && ui_ready &&
            __atomic_load_n(&enuma_sched_panel_dark, __ATOMIC_ACQUIRE) == 0u) {
            s_qexp_boost_until_ns = now_ns + 250ULL * 1000000ULL;
        }
        const bool qexp_boost_now = (s_qexp_boost_until_ns != 0ULL && now_ns < s_qexp_boost_until_ns);
        const uint32_t gpu_inflight_now = ring_inflight_cpu ? 1u : 0u;
        const bool activity_idle_ok = (last_activity_ns == 0ULL ||
                                       (now_ns > last_activity_ns && (now_ns - last_activity_ns) >= idle_drop_ns));
        const uint32_t idle_blk_mask = enuma_bright_idle_block_mask(
            ui_ready, boot_boost, touch_boost, miss_boost, frame_floor, wifi_active,
            (idle_drop_ms > 0u), max_util_pm, u1_pm, u2_pm, gpu_inflight_now,
            activity_idle_ok, qexp_boost_now, launch_boost);
        const bool bright_idle_drop = ((idle_blk_mask & ENUMA_IDLE_BLK_GATE_MASK) == 0u);
        __atomic_store_n(&enuma_bright_idle_blk_mask, idle_blk_mask, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_bright_idle_drop_now, bright_idle_drop ? 1u : 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_cpufreq_util_diag[0], u0_pm, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_cpufreq_util_diag[1], u1_pm, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_cpufreq_util_diag[2], u2_pm, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_cpufreq_util_diag[3], max_util_pm, __ATOMIC_RELAXED);
        const bool heavy_frame = enuma_cpufreq_heavy_framing(u1_pm, u2_pm, sum_util_pm, touch_boost);
        struct enuma_hyperos_floors ho_floors = {};
        enuma_hyperos_cpu_floors_khz(thermal_boost_ok, powerkey_boost, drag_boost,
                                     scroll_active, tap_active, cur_dfps_hz,
                                     heavy_frame || frame_floor, &ho_floors);
        /* #75/HyperOS: Compute desired LPDDR5/LLCC tier now; issue the RPMh vote AFTER
         * EPSS Silver/Gold/Prime + L3 frequency writes so CPU boost never waits on RPMh. */
        static uint64_t s_ddr_hold_until_ns = 0ULL;
        static uint32_t s_ddr_last_want = 0xFFFFFFFFu;
        bool ddr_need_vote = false;
        uint32_t ddr_want = ENUMA_DDR_TIER_IDLE;
        if (&enuma_ddr_bw_set_level != nullptr) {
            const bool venus_high_bw = venus_playing && (&enuma_venus_get_cur_opp != nullptr) &&
                                       (enuma_venus_get_cur_opp() >= 2u);
            const bool ddr_burst = !ui_ready || (!screen_off && !bright_idle_drop &&
                (boot_boost || full_boost || rush_boost || ho_floors.want_ddr_high ||
                 venus_high_bw || u1_pm >= 800u || u2_pm >= 800u));
            const bool ddr_high = enuma_ddr_bw_should_boost(
                screen_off, bright_idle_drop, ddr_burst, now_ns, &s_ddr_hold_until_ns);
            ddr_want = enuma_cpufreq_ddr_tier(
                screen_off, bright_idle_drop, max_util_pm, ddr_high);
            ddr_need_vote = (ddr_want != s_ddr_last_want);
        }

        uint32_t want0 = 0u, want1 = 0u, want2 = 0u;
        if (!ui_ready && boot_boost) {
            uint64_t cb_abs = 0ULL, cb_ns = 0ULL;
            clock_get_uptime(&cb_abs);
            absolutetime_to_nanoseconds(cb_abs, &cb_ns);
            __atomic_store_n(&enuma_sched_compute_burst_ns, cb_ns + 200000000ULL, __ATOMIC_RELAXED);
        }
        if (ring_warm) {
            auto cluster_want = [&](const struct epss_domain &dom, uint32_t util_pm, bool do_boost) -> uint32_t {
                if (dom.rows == 0u) return 0u;
                if (do_boost || util_pm >= 800u) return dom.rows - 1u;
                const uint32_t cur_khz = (dom.cur_idx < dom.rows && dom.freq_khz[dom.cur_idx] > 0u)
                    ? dom.freq_khz[dom.cur_idx]
                    : dom.freq_khz[dom.rows - 1u];
                const uint32_t need_khz = (cur_khz * util_pm * 5u) / 4000u; // 1.25x headroom on current OPP
                return pick_row_for_khz(dom, need_khz);
            };
            want0 = cluster_want(doms[EPSS_DOM_SILVER], u0_pm, boot_boost);
            want1 = cluster_want(doms[EPSS_DOM_GOLD],   u1_pm, full_boost);
            want2 = cluster_want(doms[EPSS_DOM_PRIME],  u2_pm, full_boost);
        } else {
            uint32_t ncpus = __atomic_load_n(&processor_avail_count, __ATOMIC_RELAXED);
            if (ncpus == 0u) ncpus = 8u;
            uint32_t load_fast = __atomic_load_n(&sched_load_average, __ATOMIC_RELAXED);
            uint32_t load_1m   = __atomic_load_n(&avenrun[0], __ATOMIC_RELAXED);
            uint32_t load_raw  = (load_fast > load_1m) ? load_fast : load_1m;
            uint32_t load_pct  = (load_raw * 100u) / (ncpus * XNU_LOAD_SCALE);
            if (load_pct > 100u) load_pct = 100u;
            want0 = compute_cluster_target(doms[EPSS_DOM_SILVER].rows, 25u, 60u, load_pct, false);
            want1 = compute_cluster_target(doms[EPSS_DOM_GOLD].rows,   20u, 50u, load_pct, full_boost);
            want2 = compute_cluster_target(doms[EPSS_DOM_PRIME].rows,  15u, 45u, load_pct, full_boost);
        }

        if (ring_warm) {
            static uint32_t s_compute_sat_ticks = 0u;
            if (!screen_off && launch_boost) {
                __atomic_store_n(&enuma_sched_compute_burst_ns,
                                 now_ns + ENUMA_SCHED_COMPUTE_LEASE_NS, __ATOMIC_RELEASE);
                s_compute_sat_ticks = 0u;
            } else if (!screen_off && (u1_pm >= 800u || u2_pm >= 800u)) {
                if (++s_compute_sat_ticks >= ENUMA_SCHED_COMPUTE_TICKS) {
                    __atomic_store_n(&enuma_sched_compute_burst_ns,
                                     now_ns + ENUMA_SCHED_COMPUTE_LEASE_NS, __ATOMIC_RELEASE);
                }
            } else {
                s_compute_sat_ticks = 0u;
            }
        }
        if (dfps_high && frame_floor && heavy_frame && thermal_boost_ok) {
            want0 = apply_pct_floor(want0, doms[EPSS_DOM_SILVER].rows, 80u);
            want1 = apply_pct_floor(want1, doms[EPSS_DOM_GOLD].rows,   92u);
            want2 = apply_pct_floor(want2, doms[EPSS_DOM_PRIME].rows,  92u);
        }
        if (full_boost && thermal_boost_ok) {
            want0 = apply_pct_floor(want0, doms[EPSS_DOM_SILVER].rows, 100u);
        } else if (rush_boost && thermal_boost_ok) {
            // #75: 4.17 ms half-frame overrun Rush boosts Gold/Prime to recover 120 Hz budget.
            want0 = apply_pct_floor(want0, doms[EPSS_DOM_SILVER].rows, 80u);
            want1 = apply_pct_floor(want1, doms[EPSS_DOM_GOLD].rows,   92u);
            want2 = apply_pct_floor(want2, doms[EPSS_DOM_PRIME].rows,  92u);
        }
        /* Apply HyperOS OS1.0.3.0 exact kHz floors (Tap: L=1344 only; Light scroll: 1000; 120Hz/Drag: 1516/1900/1862; Powerkey: 1804/2419/3187). */
        if (ho_floors.l_khz > 0u) {
            const uint32_t r = pick_row_for_khz(doms[EPSS_DOM_SILVER], ho_floors.l_khz);
            if (r > want0) want0 = r;
        }
        if (ho_floors.b_khz > 0u) {
            const uint32_t r = pick_row_for_khz(doms[EPSS_DOM_GOLD], ho_floors.b_khz);
            if (r > want1) want1 = r;
        }
        if (ho_floors.p_khz > 0u) {
            const uint32_t r = pick_row_for_khz(doms[EPSS_DOM_PRIME], ho_floors.p_khz);
            if (r > want2) want2 = r;
        }

        uint32_t out_s = want0, out_g = want1, out_p = want2;
        uint32_t out_l3 = 0u;
        bool use_direct_l3 = false;
        if (screen_off && max_util_pm < 300u) {
            // Screen-off deep standby: drop all clusters + L3 immediately to OPP 0 and slow poll.
            out_s = 0u;
            out_g = 0u;
            out_p = 0u;
            out_l3 = 0u;
            use_direct_l3 = true;
        } else if (bright_idle_drop && max_util_pm < 200u) {
            // #74: Bright-screen idle drop allows full drop to OPP 0 while PSCI idle gates clusters.
            out_s = 0u;
            out_g = 0u;
            out_p = 0u;
            out_l3 = 0u;
            use_direct_l3 = true;
        } else if (venus_playing) {
            // During steady hardware video playback (no touch/launch boost), relax OPP caps.
            uint32_t cap_s = apply_pct_floor(0u, doms[EPSS_DOM_SILVER].rows, 50u);
            uint32_t cap_g = apply_pct_floor(0u, doms[EPSS_DOM_GOLD].rows,   35u);
            uint32_t cap_p = apply_pct_floor(0u, doms[EPSS_DOM_PRIME].rows,  15u);
            if (out_s > cap_s) out_s = cap_s;
            if (out_g > cap_g) out_g = cap_g;
            if (out_p > cap_p) out_p = cap_p;
        }

        // #74/#75: Dynamic Prime parking with 200 ms hysteresis during bright-idle / light scroll.
        static struct enuma_prime_park_state s_prime_park = {};
        if (enuma_prime_park_update(&s_prime_park, now_ns, bright_idle_drop, screen_off,
                                    burst_touch, touch_boost,
                                    dfps_high && frame_floor && !venus_playing,
                                    launch_boost || ho_floors.wake_prime,
                                    miss_boost || rush_boost, u1_pm, u2_pm)) {
            out_p = 0u;
        }

        // Single exit clamp: ALWAYS enforce TSENS thermal & BCL ceilings across ALL branches!
        auto clamp_khz_exit = [](const struct epss_domain &dom, uint32_t want, uint32_t cap_khz) -> uint32_t {
            if (cap_khz == 0u || dom.rows == 0u)
                return want;
            uint32_t max_row = 0u;
            for (uint32_t r = 0u; r < dom.rows; ++r) {
                if (dom.freq_khz[r] <= cap_khz)
                    max_row = r;
            }
            return (want > max_row) ? max_row : want;
        };
        auto apply_with_ceiling = [](struct epss_domain &dom, uint32_t dom_id,
                                     uint32_t want, uint32_t ceil_idx, bool has_ceil) {
            bool direct_drop = false;
            want = enuma_cpufreq_ceiling_step(dom.cur_idx, want, ceil_idx, has_ceil, &direct_drop);
            if (direct_drop) {
                /* Bypass EPSS_RAMPDOWN_TICKS damping immediately on thermal/BCL ceiling drop. */
                dom.low_ticks = 0u;
                epss_set_perf_idx(&dom, dom_id, want);
                return;
            }
            epss_apply_damped(&dom, dom_id, want);
        };
        uint32_t ceil_s = (doms[EPSS_DOM_SILVER].rows > 0u) ? (doms[EPSS_DOM_SILVER].rows - 1u) : 0u;
        uint32_t ceil_g = (doms[EPSS_DOM_GOLD].rows > 0u)   ? (doms[EPSS_DOM_GOLD].rows - 1u)   : 0u;
        uint32_t ceil_p = (doms[EPSS_DOM_PRIME].rows > 0u)  ? (doms[EPSS_DOM_PRIME].rows - 1u)  : 0u;
        bool has_ceil = false;
        if (__atomic_load_n(&enuma_thermal_state.active, __ATOMIC_RELAXED) != 0u) {
            ceil_s = clamp_khz_exit(doms[EPSS_DOM_SILVER], ceil_s,
                                    __atomic_load_n(&enuma_thermal_state.cpu_max_khz[0], __ATOMIC_ACQUIRE));
            ceil_g = clamp_khz_exit(doms[EPSS_DOM_GOLD],   ceil_g,
                                    __atomic_load_n(&enuma_thermal_state.cpu_max_khz[1], __ATOMIC_ACQUIRE));
            ceil_p = clamp_khz_exit(doms[EPSS_DOM_PRIME],  ceil_p,
                                    __atomic_load_n(&enuma_thermal_state.cpu_max_khz[2], __ATOMIC_ACQUIRE));
            has_ceil = true;
        }
        if (__atomic_load_n(&enuma_bcl_state.active, __ATOMIC_RELAXED) != 0u) {
            ceil_s = clamp_khz_exit(doms[EPSS_DOM_SILVER], ceil_s,
                                    __atomic_load_n(&enuma_bcl_state.cpu_max_khz[0], __ATOMIC_ACQUIRE));
            ceil_g = clamp_khz_exit(doms[EPSS_DOM_GOLD],   ceil_g,
                                    __atomic_load_n(&enuma_bcl_state.cpu_max_khz[1], __ATOMIC_ACQUIRE));
            ceil_p = clamp_khz_exit(doms[EPSS_DOM_PRIME],  ceil_p,
                                    __atomic_load_n(&enuma_bcl_state.cpu_max_khz[2], __ATOMIC_ACQUIRE));
            has_ceil = true;
        }

        apply_with_ceiling(doms[EPSS_DOM_SILVER], EPSS_DOM_SILVER, out_s, ceil_s, has_ceil);
        apply_with_ceiling(doms[EPSS_DOM_GOLD],   EPSS_DOM_GOLD,   out_g, ceil_g, has_ceil);
        apply_with_ceiling(doms[EPSS_DOM_PRIME],  EPSS_DOM_PRIME,  out_p, ceil_p, has_ceil);

        if (doms[EPSS_DOM_L3].base && doms[EPSS_DOM_L3].rows > 0u) {
            if (use_direct_l3) {
                epss_set_perf_idx(&doms[EPSS_DOM_L3], EPSS_DOM_L3, out_l3);
            } else if (bright_idle_drop && max_util_pm < 200u) {
                epss_apply_damped(&doms[EPSS_DOM_L3], EPSS_DOM_L3, out_l3);
            } else {
                uint32_t max_norm = 0u;
                for (uint32_t c = EPSS_DOM_SILVER; c <= EPSS_DOM_PRIME; ++c) {
                    if (doms[c].rows > 1u) {
                        uint32_t norm = (doms[c].cur_idx * 1000u) / (doms[c].rows - 1u);
                        if (norm > max_norm)
                            max_norm = norm;
                    }
                }
                uint32_t want_l3 = (doms[EPSS_DOM_L3].rows > 1u)
                    ? (((doms[EPSS_DOM_L3].rows - 1u) * max_norm + 500u) / 1000u)
                    : 0u;
                if (!venus_playing && dfps_high && frame_floor && heavy_frame && thermal_boost_ok)
                    want_l3 = apply_pct_floor(want_l3, doms[EPSS_DOM_L3].rows, 92u);
                if (ho_floors.l3_pct > 0u && thermal_boost_ok)
                    want_l3 = apply_pct_floor(want_l3, doms[EPSS_DOM_L3].rows, ho_floors.l3_pct);
                if ((launch_boost || powerkey_boost) && thermal_boost_ok)
                    want_l3 = apply_pct_floor(want_l3, doms[EPSS_DOM_L3].rows, 100u);
                if (venus_playing && !touch_only && !launch_boost) {
                    const uint32_t l3_cap = apply_pct_floor(0u, doms[EPSS_DOM_L3].rows, 50u);
                    if (want_l3 > l3_cap) want_l3 = l3_cap;
                }
                epss_set_perf_idx(&doms[EPSS_DOM_L3], EPSS_DOM_L3, want_l3);
            }
        }

        if (ddr_need_vote && &enuma_ddr_bw_set_level != nullptr) {
            if (enuma_ddr_bw_set_level(ddr_want) == 0) {
                s_ddr_last_want = ddr_want;
            }
        }

        const uint32_t poll_ms = screen_off ? 5000u : (bright_idle_drop ? 32u : EPSS_POLL_MS);
        const uint32_t sleep_us = screen_off
            ? (poll_ms * 1000u)
            : enuma_half_frame_rush_sleep_us(&s_rush, now_ns, poll_ms * 1000u);
        const uint32_t post_kick = __atomic_load_n(&g_cpufreq_kick_seq, __ATOMIC_SEQ_CST);
        if (enuma_governor_should_rekick(pre_kick, post_kick, &s_cpu_rekick)) {
            continue;
        }
        __atomic_store_n(&g_cpufreq_sleeping, 1u, __ATOMIC_SEQ_CST);
        assert_wait_timeout((event_t)&g_cpufreq_wait_evt, THREAD_UNINT, sleep_us, kMicrosecondScale);
        if (__atomic_load_n(&g_cpufreq_kick_seq, __ATOMIC_SEQ_CST) != post_kick) {
            clear_wait(current_thread(), THREAD_AWAKENED);
        } else {
            thread_block(THREAD_CONTINUE_NULL);
        }
        __atomic_store_n(&g_cpufreq_sleeping, 0u, __ATOMIC_RELEASE);
    }
}

extern "C" void enuma_cpufreq_kick(void)
{
    __atomic_fetch_add(&g_cpufreq_kick_seq, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_cpufreq_sleeping, __ATOMIC_SEQ_CST) != 0u) {
        thread_wakeup_one((event_t)&g_cpufreq_wait_evt);
    }
}

extern "C" void enuma_power_control_start(void) __attribute__((weak_import));

extern "C" void enuma_cpufreq_start(void)
{
    static bool started = false;
    if (started)
        return;
    started = true;
    enuma_thermal_start();
    if (&enuma_power_control_start)
        enuma_power_control_start();

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(cpufreq_worker, nullptr, &thread) == KERN_SUCCESS && thread)
        thread_deallocate(thread);
}
