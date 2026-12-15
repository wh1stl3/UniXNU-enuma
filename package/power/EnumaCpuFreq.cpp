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
//   2:         load-driven DVFS governor loop (100ms tick)
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

// XNU scheduler load metrics (osfmk/kern/sched_average.c, scaled by LOAD_SCALE = 1000).
extern "C" uint32_t avenrun[3];
extern "C" uint32_t mach_factor[3];
extern "C" uint32_t sched_load_average;
extern "C" uint32_t sched_mach_factor;
extern "C" uint32_t processor_avail_count;

extern "C" volatile uint32_t enuma_cpufreq_mhz[4] = {0u, 0u, 0u, 0u};

#define EPSS_L3_PHYS            0x18590000ULL
#define EPSS_DOM0_PHYS          0x18591000ULL
#define EPSS_DOM1_PHYS          0x18592000ULL
#define EPSS_DOM2_PHYS          0x18593000ULL
#define EPSS_DOMAIN_SIZE        0x00001000ULL

#define EPSS_REG_ENABLE         0x000u
#define EPSS_REG_DOMAIN_STATE   0x020u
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

#define EPSS_GOV_TICK_MS        100u
#define EPSS_RAMPDOWN_TICKS     5u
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
    dom->cur_idx = target;
    if (idx < EPSS_NUM_DOMAINS)
        enuma_cpufreq_mhz[idx] = dom->freq_khz[dom->cur_idx] / 1000u;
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

    printf("enuma cpufreq: mode=%u active=%u/%u\n", mode, active, EPSS_NUM_DOMAINS);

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

    // Mode 2: load-driven DVFS governor loop (100ms interval).
    for (;;) {
        uint32_t ncpus = __atomic_load_n(&processor_avail_count, __ATOMIC_RELAXED);
        if (ncpus == 0u)
            ncpus = 8u;

        uint32_t load_fast = __atomic_load_n(&sched_load_average, __ATOMIC_RELAXED);
        uint32_t load_1m   = __atomic_load_n(&avenrun[0], __ATOMIC_RELAXED);
        uint32_t load_raw  = (load_fast > load_1m) ? load_fast : load_1m;
        uint32_t load_pct  = (load_raw * 100u) / (ncpus * XNU_LOAD_SCALE);
        if (load_pct > 100u)
            load_pct = 100u;

        uint32_t mf_fast = __atomic_load_n(&sched_mach_factor, __ATOMIC_RELAXED);
        uint32_t mf_1m   = __atomic_load_n(&mach_factor[0], __ATOMIC_RELAXED);
        bool mf_valid = (load_raw > 0u) || (mf_fast > 0u) || (mf_1m > 0u);
        bool burst = mf_valid && (mf_fast < (ncpus * (XNU_LOAD_SCALE / 2u)));

        uint32_t want0 = compute_cluster_target(doms[EPSS_DOM_SILVER].rows, 25u, 60u, load_pct, false);
        uint32_t want1 = compute_cluster_target(doms[EPSS_DOM_GOLD].rows,   20u, 50u, load_pct, false);
        uint32_t want2 = compute_cluster_target(doms[EPSS_DOM_PRIME].rows,  15u, 45u, load_pct, burst);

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
            epss_set_perf_idx(&doms[EPSS_DOM_L3], EPSS_DOM_L3, want_l3);
        }

        IOSleep(EPSS_GOV_TICK_MS);
    }
}

extern "C" void enuma_cpufreq_start(void)
{
    static bool started = false;
    if (started)
        return;
    started = true;

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(cpufreq_worker, nullptr, &thread) == KERN_SUCCESS && thread)
        thread_deallocate(thread);
}
