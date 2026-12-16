// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C11 TSENS v2.4 decoder & 4-level hysteresis thermal governor for SM8250-AC (enuma).
#include "EnumaThermal.h"

int enuma_tsens_decode_status(uint32_t raw, int32_t *out_dc)
{
    if (!out_dc)
        return 0;
    if ((raw & SM8250_TSENS_STATUS_VALID) == 0u)
        return 0;

    int32_t raw10 = (int32_t)(raw & SM8250_TSENS_STATUS_TEMP_MSK);
    // 10-bit two's-complement sign extension (bit 9 = 0x200)
    if (raw10 & 0x200)
        raw10 |= ~0x3FF;

    // Sanity-clamp plausible physical range (-40.0 C .. +150.0 C)
    if (raw10 < -400 || raw10 > 1500)
        return 0;

    *out_dc = raw10;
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

    // Enter thresholds (deci-Celsius):
    //   L1 (Mild):     CPU/GPU/SoC >= 78.0 C or Batt >= 43.0 C
    //   L2 (Moderate): CPU/GPU/SoC >= 85.0 C or Batt >= 45.0 C
    //   L3 (Heavy):    CPU/GPU/SoC >= 92.0 C or Batt >= 47.0 C
    //   L4 (Critical): CPU/GPU/SoC >= 100.0 C or Batt >= 50.0 C
    // Exit hysteresis: -5.0 C for SoC, -2.0 C for battery.
    static const int32_t kSocEnter[5]  = { 0, 780, 850, 920, 1000 };
    static const int32_t kSocExit[5]   = { 0, 730, 800, 870,  950 };
    static const int32_t kBattEnter[5] = { 0, 430, 450, 470,  500 };
    static const int32_t kBattExit[5]  = { 0, 410, 430, 450,  480 };

    // Immediate escalation to highest matching enter threshold
    uint32_t want_up = 0u;
    for (uint32_t lvl = ENUMA_THERMAL_MAX_LEVEL; lvl >= 1u; --lvl) {
        if (hot_dc >= kSocEnter[lvl] || batt_dc >= kBattEnter[lvl]) {
            want_up = lvl;
            break;
        }
    }
    if (want_up > cur_level)
        return want_up;

    // Step-down only once both SoC and battery cool below the current level's exit threshold
    while (cur_level > 0u &&
           hot_dc < kSocExit[cur_level] &&
           batt_dc < kBattExit[cur_level]) {
        --cur_level;
    }
    return cur_level;
}

void enuma_thermal_get_ceilings(uint32_t level, struct enuma_thermal_ceilings *out)
{
    if (!out)
        return;
    if (level > ENUMA_THERMAL_MAX_LEVEL)
        level = ENUMA_THERMAL_MAX_LEVEL;

    // SM8250-AC ceilings:
    //   Silver max 1804 MHz, Gold max 2419 MHz, Prime max 3187 MHz, GPU lvl 1..7 (305..670 MHz)
    static const struct enuma_thermal_ceilings kTable[5] = {
        // L0 Normal: uncapped
        { { 0u,       0u,       0u       }, 7u, 1u, 0u    },
        // L1 Mild: Prime 2.42 GHz, Gold 2.02 GHz, GPU lvl 5 (525 MHz)
        { { 0u,       2016000u, 2419200u }, 5u, 1u, 0u    },
        // L2 Moderate: Silver 1.52 GHz, Gold 1.61 GHz, Prime 1.80 GHz, GPU lvl 3 (441.6 MHz), FCC<=1500mA
        { { 1516800u, 1612800u, 1804800u }, 3u, 1u, 1500u },
        // L3 Heavy: Silver/Gold 1.17 GHz, Prime 1.25 GHz, GPU lvl 1 (305 MHz), no boost, FCC<=1000mA
        { { 1171200u, 1171200u, 1248000u }, 1u, 0u, 1000u },
        // L4 Critical: minimum OPP across all clusters, GPU lvl 1 (305 MHz), no boost, FCC<=500mA
        { { 691200u,  710400u,  844800u  }, 1u, 0u, 500u  },
    };
    *out = kTable[level];
}
