// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C11 TSENS v2.4 decoder & 6-tier smooth hysteresis thermal governor for SM8250-AC (enuma).
#include "EnumaThermal.h"

int enuma_tsens_decode_status(uint32_t raw, int32_t *out_dc)
{
    if (!out_dc)
        return 0;
    if ((raw & SM8250_TSENS_STATUS_VALID) == 0u)
        return 0;

    int32_t raw12 = (int32_t)(raw & SM8250_TSENS_STATUS_TEMP_MSK);
    // 12-bit two's-complement sign extension (bit 11 = 0x800)
    if (raw12 & 0x800)
        raw12 |= ~0xFFF;

    // Sanity-clamp plausible physical range (-40.0 C .. +150.0 C)
    if (raw12 < -400 || raw12 > 1500)
        return 0;

    *out_dc = raw12;
    return 1;
}

uint32_t enuma_thermal_eval_level(uint32_t cur_level,
                                  int32_t cpu_dc, int32_t gpu_dc,
                                  int32_t soc_max_dc, int32_t batt_dc)
{
    if (cur_level > ENUMA_THERMAL_MAX_LEVEL)
        cur_level = ENUMA_THERMAL_MAX_LEVEL;

    int32_t hot_dc = (cpu_dc > gpu_dc) ? cpu_dc : gpu_dc;
    if (soc_max_dc > hot_dc)
        hot_dc = soc_max_dc;

    // 6-tier enter thresholds (deci-Celsius):
    //   L1 (Shed CPU):  SoC >= 78.0 C or Batt >= 42.0 C (protects burst launch while preserving safety)
    //   L2 (Mild):      SoC >= 82.0 C or Batt >= 43.0 C
    //   L3 (Moderate):  SoC >= 85.0 C or Batt >= 45.0 C
    //   L4 (Heavy):     SoC >= 92.0 C or Batt >= 47.0 C
    //   L5 (Critical):  SoC >= 98.0 C or Batt >= 50.0 C (instant bypass glide)
    // Exit hysteresis: -5.0 C for SoC, -2.0 C for battery.
    static const int32_t kSocEnter[6]  = { 0, 780, 820, 850, 920, 980 };
    static const int32_t kSocExit[6]   = { 0, 730, 770, 800, 870, 930 };
    static const int32_t kBattEnter[6] = { 0, 420, 430, 450, 470, 500 };
    static const int32_t kBattExit[6]  = { 0, 400, 410, 430, 450, 480 };

    uint32_t want_up = 0u;
    for (uint32_t lvl = ENUMA_THERMAL_MAX_LEVEL; lvl >= 1u; --lvl) {
        if (hot_dc >= kSocEnter[lvl] || batt_dc >= kBattEnter[lvl]) {
            want_up = lvl;
            break;
        }
    }
    if (want_up > cur_level)
        return want_up;

    while (cur_level > 0u &&
           hot_dc < kSocExit[cur_level] &&
           batt_dc < kBattExit[cur_level]) {
        --cur_level;
    }
    return cur_level;
}

uint32_t enuma_thermal_eval_gpu_level(uint32_t cur_gpu_level,
                                      int32_t gpu_dc, int32_t soc_max_dc,
                                      int32_t batt_dc)
{
    if (cur_gpu_level > ENUMA_THERMAL_MAX_LEVEL)
        cur_gpu_level = ENUMA_THERMAL_MAX_LEVEL;

    // Decoupled GPU domain (#72 D7): transient 74-85 C CPU hotspots must not
    // downclock a cool Adreno 650. Only escalate on GPU die, battery, or critical SoC (>= 92 C).
    static const int32_t kGpuEnter[6]  = { 0, 740, 790, 850, 920, 980 };
    static const int32_t kGpuExit[6]   = { 0, 690, 740, 800, 870, 930 };
    static const int32_t kBattEnter[6] = { 0, 420, 430, 450, 470, 500 };
    static const int32_t kBattExit[6]  = { 0, 400, 410, 430, 450, 480 };

    int32_t effective_dc = gpu_dc;
    if (soc_max_dc >= kGpuEnter[4] && soc_max_dc > effective_dc) {
        effective_dc = soc_max_dc;
    }

    uint32_t want_up = 0u;
    for (uint32_t lvl = ENUMA_THERMAL_MAX_LEVEL; lvl >= 1u; --lvl) {
        if (effective_dc >= kGpuEnter[lvl] || batt_dc >= kBattEnter[lvl]) {
            want_up = lvl;
            break;
        }
    }
    if (want_up > cur_gpu_level)
        return want_up;

    while (cur_gpu_level > 0u &&
           effective_dc < kGpuExit[cur_gpu_level] &&
           batt_dc < kBattExit[cur_gpu_level]) {
        --cur_gpu_level;
    }
    return cur_gpu_level;
}

void enuma_thermal_get_ceilings(uint32_t level, struct enuma_thermal_ceilings *out)
{
    if (!out)
        return;
    if (level > ENUMA_THERMAL_MAX_LEVEL)
        level = ENUMA_THERMAL_MAX_LEVEL;

    // SM8250-AC 6-tier smooth ceilings:
    //   L1 sheds Silver/Prime turbo first while preserving GPU lvl 6 (587 MHz) for steady fps.
    static const struct enuma_thermal_ceilings kTable[6] = {
        // L0 Normal: uncapped
        { { 0u,       0u,       0u       }, 7u, 1u, 0u    },
        // L1 Shed CPU turbo: Silver 1.61 GHz, Prime 2.65 GHz, GPU lvl 6 (587 MHz)
        { { 1612800u, 2227200u, 2649600u }, 6u, 1u, 0u    },
        // L2 Mild: Prime 2.42 GHz, Gold 2.02 GHz, GPU lvl 5 (525 MHz)
        { { 1516800u, 2016000u, 2419200u }, 5u, 1u, 0u    },
        // L3 Moderate: Silver 1.52 GHz, Gold 1.61 GHz, Prime 1.80 GHz, GPU lvl 3 (441.6 MHz), FCC<=1500mA
        { { 1516800u, 1612800u, 1804800u }, 3u, 1u, 1500u },
        // L4 Heavy: Silver/Gold 1.17 GHz, Prime 1.25 GHz, GPU lvl 2 (379 MHz), no boost, FCC<=1000mA
        { { 1171200u, 1171200u, 1248000u }, 2u, 0u, 1000u },
        // L5 Critical: minimum OPP across all clusters, GPU lvl 1 (305 MHz), no boost, FCC<=500mA
        { { 691200u,  710400u,  844800u  }, 1u, 0u, 500u  },
    };
    *out = kTable[level];
}

uint32_t enuma_thermal_glide_gpu_perf(struct enuma_thermal_glide *g,
                                      uint32_t target_perf,
                                      uint32_t level,
                                      uint64_t now_ms)
{
    if (target_perf < 1u) target_perf = 1u;
    if (target_perf > 7u) target_perf = 7u;
    if (!g) return target_perf;

    if (g->cur_gpu_perf < 1u || g->cur_gpu_perf > 7u) {
        g->cur_gpu_perf = 7u;
        g->last_step_ms = now_ms;
    }

    // Critical level (L5) bypasses glide immediately for thermal safety.
    if (level >= ENUMA_THERMAL_MAX_LEVEL) {
        g->cur_gpu_perf = target_perf;
        g->last_step_ms = now_ms;
        return g->cur_gpu_perf;
    }

    if (g->cur_gpu_perf == target_perf) {
        return g->cur_gpu_perf;
    }

    // Guard against non-monotonic clock jump.
    if (now_ms < g->last_step_ms) {
        g->last_step_ms = now_ms;
        return g->cur_gpu_perf;
    }

    if (now_ms - g->last_step_ms < ENUMA_THERMAL_GLIDE_MS) {
        return g->cur_gpu_perf;
    }

    g->last_step_ms = now_ms;
    if (target_perf < g->cur_gpu_perf) {
        --g->cur_gpu_perf;
    } else {
        ++g->cur_gpu_perf;
    }
    return g->cur_gpu_perf;
}

uint32_t enuma_thermal_apply_failsafe(struct enuma_tsens_failsafe *fs,
                                      uint32_t mask0, uint32_t mask1,
                                      uint32_t level)
{
    if (level > ENUMA_THERMAL_MAX_LEVEL) {
        level = ENUMA_THERMAL_MAX_LEVEL;
    }
    if (!fs) {
        return level;
    }
    if (mask0 == 0u && mask1 == 0u) {
        if (fs->invalid_ticks < UINT32_MAX) {
            ++fs->invalid_ticks;
        }
        if (fs->invalid_ticks >= ENUMA_THERMAL_FAILSAFE_TICKS) {
            fs->active = 1u;
            if (level < ENUMA_THERMAL_FAILSAFE_LEVEL) {
                return ENUMA_THERMAL_FAILSAFE_LEVEL;
            }
        }
    } else {
        fs->invalid_ticks = 0u;
        fs->active = 0u;
    }
    return level;
}

static uint32_t enuma_thermal_step_domain_fs(struct enuma_tsens_failsafe *fs, int valid)
{
    if (!valid) {
        if (fs->invalid_ticks < UINT32_MAX) {
            ++fs->invalid_ticks;
        }
        if (fs->invalid_ticks >= ENUMA_THERMAL_FAILSAFE_TICKS) {
            fs->active = 1u;
        }
    } else {
        fs->invalid_ticks = 0u;
        fs->active = 0u;
    }
    return fs->active;
}

void enuma_thermal_apply_domain_failsafe(struct enuma_tsens_domain_failsafe *dfs,
                                         int has_silver, int has_gp, int has_gpu,
                                         uint32_t *io_cpu_level,
                                         uint32_t *io_gpu_level)
{
    if (!dfs) return;
    const uint32_t s_fs = enuma_thermal_step_domain_fs(&dfs->silver, has_silver);
    const uint32_t gp_fs = enuma_thermal_step_domain_fs(&dfs->gold_prime, has_gp);
    const uint32_t g_fs = enuma_thermal_step_domain_fs(&dfs->gpu, has_gpu);
    dfs->active_domains = (s_fs ? 1u : 0u) | (gp_fs ? 2u : 0u) | (g_fs ? 4u : 0u);
    if (io_cpu_level && (s_fs || gp_fs) && *io_cpu_level < ENUMA_THERMAL_FAILSAFE_LEVEL) {
        *io_cpu_level = ENUMA_THERMAL_FAILSAFE_LEVEL;
    }
    if (io_gpu_level && g_fs && *io_gpu_level < ENUMA_THERMAL_FAILSAFE_LEVEL) {
        *io_gpu_level = ENUMA_THERMAL_FAILSAFE_LEVEL;
    }
}
