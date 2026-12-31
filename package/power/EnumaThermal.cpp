// SPDX-License-Identifier: BSD-2-Clause-Patent
// EnumaThermal: 500ms TSENS0/1 + dual-pack battery thermal poller for SM8250-AC (enuma).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "EnumaThermal.h"

extern "C" {
extern volatile uint32_t enuma_batt_diag[8] __attribute__((weak));
extern void enuma_cpufreq_kick(void) __attribute__((weak));

volatile uint32_t enuma_thermal_gpu_cap = 7u;
volatile uint32_t enuma_thermal_allow_boost = 1u;

struct enuma_thermal_state enuma_thermal_state = {
    0u, 0u, 0u,
    0, 0, 0, 0, 0, 0, 0,
    0u, 0u,
    { 0u, 0u, 0u },
    7u, 1u, 0u,
    { 0 }, { 0 }
};
}

namespace {

static constexpr uint32_t kThermalPollMs = 250u;

struct TsensWin {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint32_t *base = nullptr;

    bool init(uint64_t phys, uint64_t size)
    {
        desc = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);
        map = desc ? desc->map(kIOMapInhibitCache) : nullptr;
        if (!map) {
            OSSafeReleaseNULL(desc);
            return false;
        }
        base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        return base != nullptr;
    }

    void release()
    {
        base = nullptr;
        OSSafeReleaseNULL(map);
        OSSafeReleaseNULL(desc);
    }

    uint32_t read32(uint32_t off) const
    {
        return base ? base[off / 4u] : 0u;
    }
};

static void thermal_worker(void *, wait_result_t)
{
    uint32_t enable = 1u;
    PE_parse_boot_argn("enuma-thermal", &enable, sizeof(enable));
    if (enable == 0u)
        return;

    IOSleep(3000u);

    TsensWin t0, t1;
    const bool ok0 = t0.init(SM8250_TSENS0_TM_PHYS, 0x200ULL);
    const bool ok1 = t1.init(SM8250_TSENS1_TM_PHYS, 0x200ULL);
    if (!ok0 && !ok1) {
        // Never leave thermal inactive and allow full boost when both TSENS blocks fail to map.
        struct enuma_thermal_ceilings ceil = {};
        enuma_thermal_get_ceilings(ENUMA_THERMAL_FAILSAFE_LEVEL, &ceil);
        __atomic_store_n(&enuma_thermal_state.cpu_max_khz[0], ceil.cpu_max_khz[0], __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.cpu_max_khz[1], ceil.cpu_max_khz[1], __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.cpu_max_khz[2], ceil.cpu_max_khz[2], __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.gpu_max_perf, ceil.gpu_max_perf, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.allow_boost, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.chg_max_fcc_ma, ceil.chg_max_fcc_ma, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_gpu_cap, ceil.gpu_max_perf, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_allow_boost, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.level, ENUMA_THERMAL_FAILSAFE_LEVEL, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.active, 1u, __ATOMIC_RELEASE);
        return;
    }

    __atomic_store_n(&enuma_thermal_state.active, 1u, __ATOMIC_RELEASE);

    uint32_t cur_level = 0u;
    uint32_t cur_gpu_level = 0u;
    for (;;) {
        uint32_t mask0 = 0u, mask1 = 0u;
        int32_t t_silver = 0, t_gold_prime = 0, t_gpu = 0, t_ddr = 0, t_wlan = 0, t_soc_max = 0;
        bool has_silver = false, has_gp = false, has_gpu = false, has_soc = false;

        if (ok0) {
            for (uint32_t ch = 0u; ch < SM8250_TSENS0_NUM_SENSORS; ++ch) {
                int32_t dc = 0;
                const uint32_t raw = t0.read32(SM8250_TSENS_SN_STATUS_OFF + ch * 4u);
                if (enuma_tsens_decode_status(raw, &dc)) {
                    mask0 |= (1u << ch);
                    enuma_thermal_state.tsens0_dc[ch] = dc;
                    if (!has_soc || dc > t_soc_max) { t_soc_max = dc; has_soc = true; }
                    if (ch >= 1u && ch <= 4u) {
                        if (!has_silver || dc > t_silver) { t_silver = dc; has_silver = true; }
                    } else if (ch >= 7u && ch <= 14u) {
                        if (!has_gp || dc > t_gold_prime) { t_gold_prime = dc; has_gp = true; }
                    } else if (ch == 15u) {
                        if (!has_gpu || dc > t_gpu) { t_gpu = dc; has_gpu = true; }
                    }
                }
            }
        }

        if (ok1) {
            for (uint32_t ch = 0u; ch < SM8250_TSENS1_NUM_SENSORS; ++ch) {
                int32_t dc = 0;
                const uint32_t raw = t1.read32(SM8250_TSENS_SN_STATUS_OFF + ch * 4u);
                if (enuma_tsens_decode_status(raw, &dc)) {
                    mask1 |= (1u << ch);
                    enuma_thermal_state.tsens1_dc[ch] = dc;
                    if (!has_soc || dc > t_soc_max) { t_soc_max = dc; has_soc = true; }
                    if (ch == 1u) {
                        t_wlan = dc;
                    } else if (ch == 3u) {
                        t_ddr = dc;
                    } else if (ch == 8u) {
                        if (!has_gpu || dc > t_gpu) { t_gpu = dc; has_gpu = true; }
                    }
                }
            }
        }

        int32_t t_batt_dc = 0;
        if (&enuma_batt_diag) {
            const uint32_t b0 = __atomic_load_n(&enuma_batt_diag[0], __ATOMIC_RELAXED);
            const int32_t batt_c = static_cast<int32_t>((b0 >> 16) & 0xFFFFu);
            if (batt_c > 0 && batt_c < 120)
                t_batt_dc = batt_c * 10;
        }

        const int32_t cpu_max = (t_gold_prime > t_silver) ? t_gold_prime : t_silver;
        static struct enuma_tsens_failsafe g_tsens_fs = { 0u, 0u };
        static struct enuma_tsens_domain_failsafe g_tsens_dom_fs = {};
        uint32_t next_level = (mask0 == 0u && mask1 == 0u)
            ? cur_level
            : enuma_thermal_eval_level(cur_level, cpu_max, t_gpu, t_soc_max, t_batt_dc);
        next_level = enuma_thermal_apply_failsafe(&g_tsens_fs, mask0, mask1, next_level);
        if ((mask0 == 0u && mask1 == 0u) && next_level < cur_level) {
            next_level = cur_level;
        }
        uint32_t next_gpu_level = (mask0 == 0u && mask1 == 0u)
            ? cur_gpu_level
            : enuma_thermal_eval_gpu_level(cur_gpu_level, t_gpu, t_soc_max, t_batt_dc);
        if (g_tsens_fs.active && next_gpu_level < ENUMA_THERMAL_FAILSAFE_LEVEL) {
            next_gpu_level = ENUMA_THERMAL_FAILSAFE_LEVEL;
        }
        /* Per-domain failsafe (#76 Wave C): partial sensor loss still enters conservative clamp. */
        enuma_thermal_apply_domain_failsafe(&g_tsens_dom_fs,
                                            has_silver ? 1 : 0,
                                            has_gp ? 1 : 0,
                                            has_gpu ? 1 : 0,
                                            &next_level,
                                            &next_gpu_level);
        cur_gpu_level = next_gpu_level;
        struct enuma_thermal_ceilings ceil = {};
        struct enuma_thermal_ceilings gpu_ceil = {};
        enuma_thermal_get_ceilings(next_level, &ceil);
        enuma_thermal_get_ceilings(next_gpu_level, &gpu_ceil);
        static struct enuma_thermal_glide g_glide = { 7u, 0u };
        uint64_t now_ns = 0u;
        absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
        const uint64_t now_ms = now_ns / 1000000ULL;
        const uint32_t eff_gpu_perf = enuma_thermal_glide_gpu_perf(&g_glide, gpu_ceil.gpu_max_perf, next_gpu_level, now_ms);

        __atomic_store_n(&enuma_thermal_state.valid_mask0, mask0, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.valid_mask1, mask1, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.t_silver_dc, t_silver, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.t_gold_prime_dc, t_gold_prime, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.t_gpu_dc, t_gpu, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.t_ddr_dc, t_ddr, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.t_wlan_dc, t_wlan, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.t_soc_max_dc, t_soc_max, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.t_batt_dc, t_batt_dc, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_thermal_state.cpu_max_khz[0], ceil.cpu_max_khz[0], __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.cpu_max_khz[1], ceil.cpu_max_khz[1], __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.cpu_max_khz[2], ceil.cpu_max_khz[2], __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.gpu_max_perf, eff_gpu_perf, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.allow_boost, ceil.allow_boost, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_state.chg_max_fcc_ma, ceil.chg_max_fcc_ma, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_gpu_cap, eff_gpu_perf, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_thermal_allow_boost, ceil.allow_boost, __ATOMIC_RELEASE);

        if (next_level != cur_level) {
            const uint32_t prev_level = cur_level;
            cur_level = next_level;
            __atomic_store_n(&enuma_thermal_state.level, cur_level, __ATOMIC_RELEASE);
            __atomic_add_fetch(&enuma_thermal_state.transitions, 1u, __ATOMIC_RELAXED);
            if (next_level > prev_level && &enuma_cpufreq_kick) {
                enuma_cpufreq_kick();
            }
        }

        IOSleep(kThermalPollMs);
    }
}

}  // namespace

extern "C" void enuma_thermal_start(void)
{
    static bool started = false;
    if (started)
        return;
    started = true;

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(thermal_worker, nullptr, &thread) == KERN_SUCCESS && thread)
        thread_deallocate(thread);
}
