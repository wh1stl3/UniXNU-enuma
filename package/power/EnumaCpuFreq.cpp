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
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include "EnumaFrameTrace.h"
#include "EnumaThermal.h"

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
extern "C" volatile uint64_t enuma_last_touch_ns;
extern "C" volatile uint64_t enuma_last_frame_miss_ns __attribute__((weak_import));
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
#define EPSS_RAMPDOWN_TICKS     12u
#define EPSS_RAMPDOWN_MAX_STEP  2u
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
        }
    } else {
        dom->low_ticks = 0u;
    }
}

static void cpufreq_worker(void *, wait_result_t)
{
    uint32_t mode = 0u;
    PE_parse_boot_argn("enuma-cpufreq", &mode, sizeof(mode));
    uint32_t boost_ms = 600u;
    PE_parse_boot_argn("enuma-cpufreq-boost-ms", &boost_ms, sizeof(boost_ms));
    uint32_t idle_drop_ms = 3000u;
    PE_parse_boot_argn("enuma-idle-drop-ms", &idle_drop_ms, sizeof(idle_drop_ms));
    int32_t boot_boost_ms = -1;
    PE_parse_boot_argn("enuma-cpufreq-boot-ms", &boot_boost_ms, sizeof(boot_boost_ms));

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
    const uint64_t frame_miss_boost_ns = 250ULL * 1000000ULL;
    uint32_t pcore_mask = 0u;
    PE_parse_boot_argn("enuma-pcore-mask", &pcore_mask, sizeof(pcore_mask));
    bool pcore_applied = (pcore_mask == 0u);
    uint32_t prev_gpu_calls = __atomic_load_n(&native_adreno_metal_diag.calls, __ATOMIC_RELAXED);
    uint32_t prev_flips = (&native_legacy_swapstat)
        ? __atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) : 0u;
    uint64_t last_frame_ns = 0ULL;
    uint8_t gpu_win[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    uint32_t gpu_win_idx = 0u;
    uint64_t frame_floor_until_ns = 0ULL;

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

    for (;;) {
        uint64_t ticks = 0ULL, now_ns = 0ULL;
        clock_get_uptime(&ticks);
        absolutetime_to_nanoseconds(ticks, &now_ns);

        const uint64_t last_touch_ns = __atomic_load_n(&enuma_last_touch_ns, __ATOMIC_ACQUIRE);
        if (!pcore_applied && __atomic_load_n(&processor_avail_count, __ATOMIC_RELAXED) >= 8u) {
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
        const bool boot_boost_time_ok = (boot_boost_ms < 0) || (boot_boost_ms > 0 && now_ns < boot_boost_ns);
        const bool boot_boost = thermal_boost_ok && !ui_ready && boot_boost_time_ok;
        const bool miss_boost = thermal_boost_ok && ui_ready && (last_miss_ns != 0ULL) &&
                                (now_ns <= last_miss_ns || (now_ns - last_miss_ns) <= frame_miss_boost_ns);
        const bool touch_boost = boot_boost || miss_boost ||
                                 (thermal_boost_ok && ui_ready && (boost_ms > 0u) && (last_touch_ns != 0ULL) &&
                                  (now_ns <= last_touch_ns || (now_ns - last_touch_ns) <= boost_ns));

        const uint32_t cur_gpu_calls = __atomic_load_n(&native_adreno_metal_diag.calls, __ATOMIC_RELAXED);
        const uint32_t cur_flips = (&native_legacy_swapstat)
            ? __atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) : 0u;
        if (cur_gpu_calls != prev_gpu_calls || cur_flips != prev_flips) {
            last_frame_ns = now_ns;
        }
        gpu_win[gpu_win_idx] = (cur_gpu_calls != prev_gpu_calls) ? 1u : 0u;
        prev_gpu_calls = cur_gpu_calls;
        prev_flips = cur_flips;
        gpu_win_idx = (gpu_win_idx + 1u) & 7u;
        uint32_t gpu_active_wins = 0u;
        for (uint32_t w = 0u; w < 8u; ++w)
            gpu_active_wins += gpu_win[w];
        if (gpu_active_wins >= 2u)
            frame_floor_until_ns = now_ns + 250ULL * 1000000ULL;
        const bool frame_floor = (now_ns < frame_floor_until_ns);
        const uint64_t last_activity_ns = (last_touch_ns > last_frame_ns) ? last_touch_ns : last_frame_ns;
        const bool bright_idle_drop = ui_ready && !boot_boost && !touch_boost && !miss_boost &&
                                      !frame_floor && (idle_drop_ms > 0u) &&
                                      (__atomic_load_n(&native_adreno_metal_diag.inflight, __ATOMIC_RELAXED) == 0u) &&
                                      (last_activity_ns == 0ULL || (now_ns > last_activity_ns && (now_ns - last_activity_ns) >= idle_drop_ns));

        // Sample per-CPU busy/idle ticks over max(win64ms, fast16ms) sliding windows.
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

        uint32_t want0 = 0u, want1 = 0u, want2 = 0u;
        if (ring_warm) {
            uint32_t u0 = 0u, u1 = 0u, u2 = cpu_util_pm[7];
            for (uint32_t c = 0u; c < 4u; ++c) if (cpu_util_pm[c] > u0) u0 = cpu_util_pm[c];
            for (uint32_t c = 4u; c < 7u; ++c) if (cpu_util_pm[c] > u1) u1 = cpu_util_pm[c];
            auto cluster_want = [&](const struct epss_domain &dom, uint32_t util_pm, bool do_boost) -> uint32_t {
                if (dom.rows == 0u) return 0u;
                if (do_boost) return dom.rows - 1u;
                const uint32_t max_khz = dom.freq_khz[dom.rows - 1u];
                const uint32_t need_khz = (max_khz * util_pm * 5u) / 4000u; // 1.25x headroom
                return pick_row_for_khz(dom, need_khz);
            };
            want0 = cluster_want(doms[EPSS_DOM_SILVER], u0, boot_boost);
            want1 = cluster_want(doms[EPSS_DOM_GOLD],   u1, touch_boost);
            want2 = cluster_want(doms[EPSS_DOM_PRIME],  u2, touch_boost);
        } else {
            uint32_t ncpus = __atomic_load_n(&processor_avail_count, __ATOMIC_RELAXED);
            if (ncpus == 0u) ncpus = 8u;
            uint32_t load_fast = __atomic_load_n(&sched_load_average, __ATOMIC_RELAXED);
            uint32_t load_1m   = __atomic_load_n(&avenrun[0], __ATOMIC_RELAXED);
            uint32_t load_raw  = (load_fast > load_1m) ? load_fast : load_1m;
            uint32_t load_pct  = (load_raw * 100u) / (ncpus * XNU_LOAD_SCALE);
            if (load_pct > 100u) load_pct = 100u;
            want0 = compute_cluster_target(doms[EPSS_DOM_SILVER].rows, 25u, 60u, load_pct, false);
            want1 = compute_cluster_target(doms[EPSS_DOM_GOLD].rows,   20u, 50u, load_pct, touch_boost);
            want2 = compute_cluster_target(doms[EPSS_DOM_PRIME].rows,  15u, 45u, load_pct, touch_boost);
        }

        if (frame_floor && thermal_boost_ok) {
            want0 = apply_pct_floor(want0, doms[EPSS_DOM_SILVER].rows, 60u);
            want1 = apply_pct_floor(want1, doms[EPSS_DOM_GOLD].rows,   75u);
            want2 = apply_pct_floor(want2, doms[EPSS_DOM_PRIME].rows,  75u);
        }
        if (touch_boost && thermal_boost_ok) {
            // Peer alignment (j716f): boost Silver E-cores (display/touch/fencePass loops) to 100% during touch.
            want0 = apply_pct_floor(want0, doms[EPSS_DOM_SILVER].rows, 100u);
        }

        // Apply closed-loop TSENS thermal ceiling per cluster (if active).
        if (__atomic_load_n(&enuma_thermal_state.active, __ATOMIC_RELAXED) != 0u) {
            auto clamp_khz = [](const struct epss_domain &dom, uint32_t want, uint32_t cap_khz) -> uint32_t {
                if (cap_khz == 0u || dom.rows == 0u)
                    return want;
                uint32_t max_row = 0u;
                for (uint32_t r = 0u; r < dom.rows; ++r) {
                    if (dom.freq_khz[r] <= cap_khz)
                        max_row = r;
                }
                return (want > max_row) ? max_row : want;
            };
            want0 = clamp_khz(doms[EPSS_DOM_SILVER], want0,
                              __atomic_load_n(&enuma_thermal_state.cpu_max_khz[0], __ATOMIC_ACQUIRE));
            want1 = clamp_khz(doms[EPSS_DOM_GOLD],   want1,
                              __atomic_load_n(&enuma_thermal_state.cpu_max_khz[1], __ATOMIC_ACQUIRE));
            want2 = clamp_khz(doms[EPSS_DOM_PRIME],  want2,
                              __atomic_load_n(&enuma_thermal_state.cpu_max_khz[2], __ATOMIC_ACQUIRE));
        }

        // Apply software BCL low-voltage / low-SOC ceiling per cluster (if active).
        if (__atomic_load_n(&enuma_bcl_state.active, __ATOMIC_RELAXED) != 0u) {
            auto clamp_bcl = [](const struct epss_domain &dom, uint32_t want, uint32_t cap_khz) -> uint32_t {
                if (cap_khz == 0u || dom.rows == 0u)
                    return want;
                uint32_t max_row = 0u;
                for (uint32_t r = 0u; r < dom.rows; ++r) {
                    if (dom.freq_khz[r] <= cap_khz)
                        max_row = r;
                }
                return (want > max_row) ? max_row : want;
            };
            want0 = clamp_bcl(doms[EPSS_DOM_SILVER], want0,
                              __atomic_load_n(&enuma_bcl_state.cpu_max_khz[0], __ATOMIC_ACQUIRE));
            want1 = clamp_bcl(doms[EPSS_DOM_GOLD],   want1,
                              __atomic_load_n(&enuma_bcl_state.cpu_max_khz[1], __ATOMIC_ACQUIRE));
            want2 = clamp_bcl(doms[EPSS_DOM_PRIME],  want2,
                              __atomic_load_n(&enuma_bcl_state.cpu_max_khz[2], __ATOMIC_ACQUIRE));
        }

        uint32_t max_util_pm = 0u;
        for (unsigned int c = 0u; c < ncpu; ++c) {
            if (cpu_util_pm[c] > max_util_pm) max_util_pm = cpu_util_pm[c];
        }
        if (bright_idle_drop && max_util_pm < 200u) {
            // Bright-screen idle floor (no touch/frame >3000ms): keep responsive floor instead of min OPP
            // so the very first touch after long idle never stalls on 300/940/1075 MHz + L3 518 MHz.
            uint32_t idle_s = apply_pct_floor(0u, doms[EPSS_DOM_SILVER].rows, 50u);
            uint32_t idle_g = apply_pct_floor(0u, doms[EPSS_DOM_GOLD].rows,   40u);
            uint32_t idle_p = apply_pct_floor(0u, doms[EPSS_DOM_PRIME].rows,  40u);
            epss_apply_damped(&doms[EPSS_DOM_SILVER], EPSS_DOM_SILVER, idle_s);
            epss_apply_damped(&doms[EPSS_DOM_GOLD],   EPSS_DOM_GOLD,   idle_g);
            epss_apply_damped(&doms[EPSS_DOM_PRIME],  EPSS_DOM_PRIME,  idle_p);
            if (doms[EPSS_DOM_L3].base && doms[EPSS_DOM_L3].rows > 0u) {
                uint32_t idle_l3 = apply_pct_floor(0u, doms[EPSS_DOM_L3].rows, 50u);
                epss_apply_damped(&doms[EPSS_DOM_L3], EPSS_DOM_L3, idle_l3);
            }
        } else {
            epss_apply_damped(&doms[EPSS_DOM_SILVER], EPSS_DOM_SILVER, want0);
            epss_apply_damped(&doms[EPSS_DOM_GOLD],   EPSS_DOM_GOLD,   want1);
            epss_apply_damped(&doms[EPSS_DOM_PRIME],  EPSS_DOM_PRIME,  want2);

            if (doms[EPSS_DOM_L3].base && doms[EPSS_DOM_L3].rows > 0u) {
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
                if (frame_floor && thermal_boost_ok)
                    want_l3 = apply_pct_floor(want_l3, doms[EPSS_DOM_L3].rows, 60u);
                if (touch_boost && thermal_boost_ok)
                    want_l3 = apply_pct_floor(want_l3, doms[EPSS_DOM_L3].rows, 100u);
                epss_set_perf_idx(&doms[EPSS_DOM_L3], EPSS_DOM_L3, want_l3);
            }
        }

        const uint32_t poll_ms = bright_idle_drop ? 32u : EPSS_POLL_MS;
        assert_wait_timeout((event_t)&g_cpufreq_wait_evt, THREAD_UNINT, poll_ms, kMillisecondScale);
        thread_block(THREAD_CONTINUE_NULL);
    }
}

extern "C" void enuma_cpufreq_kick(void)
{
    thread_wakeup_one((event_t)&g_cpufreq_wait_evt);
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
