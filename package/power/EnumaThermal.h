// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC TSENS0/1 thermal monitoring & closed-loop CPU/GPU hysteresis throttling for enuma.
#ifndef ENUMA_THERMAL_H
#define ENUMA_THERMAL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// SM8250 TSENS v2.4 TM register blocks (from enuma fdt-live.dts)
#define SM8250_TSENS0_TM_PHYS        0x0C263000ULL
#define SM8250_TSENS1_TM_PHYS        0x0C265000ULL
#define SM8250_TSENS_TM_SIZE         0x00001000ULL
#define SM8250_TSENS_SN_STATUS_OFF   0x00A0u
#define SM8250_TSENS_STATUS_VALID    (1u << 21)
#define SM8250_TSENS_STATUS_TEMP_MSK 0x03FFu

#define SM8250_TSENS0_NUM_SENSORS    16u
#define SM8250_TSENS1_NUM_SENSORS    9u

// Thermal throttle levels (0 = normal, 1 = mild, 2 = moderate, 3 = heavy, 4 = critical)
#define ENUMA_THERMAL_MAX_LEVEL      4u

struct enuma_thermal_ceilings {
    uint32_t cpu_max_khz[3];   // [0]=Silver, [1]=Gold, [2]=Prime (0 = uncapped)
    uint32_t gpu_max_perf;     // 1..7 (7 = 670 MHz uncapped)
    uint32_t allow_boost;      // 1 = allow touch/boot boost, 0 = suppress boost
    uint32_t chg_max_fcc_ma;   // 0 = no SoC thermal cap, else max FCC mA
};

struct enuma_thermal_state {
    volatile uint32_t active;          // 1 once TSENS0/1 mapped & polling
    volatile uint32_t valid_mask0;     // bitmask of valid TSENS0 channels [0..15]
    volatile uint32_t valid_mask1;     // bitmask of valid TSENS1 channels [0..8]
    volatile int32_t  t_silver_dc;     // max Silver CPU temp (0.1 degC)
    volatile int32_t  t_gold_prime_dc; // max Gold/Prime CPU temp (0.1 degC)
    volatile int32_t  t_gpu_dc;        // max GPU0/GPU1 temp (0.1 degC)
    volatile int32_t  t_ddr_dc;        // DDR temp (0.1 degC)
    volatile int32_t  t_wlan_dc;       // WLAN temp (0.1 degC)
    volatile int32_t  t_soc_max_dc;    // overall SoC max temp (0.1 degC)
    volatile int32_t  t_batt_dc;       // dual-pack max battery temp (0.1 degC)
    volatile uint32_t level;           // active throttle level 0..4
    volatile uint32_t transitions;     // total level transitions
    volatile uint32_t cpu_max_khz[3];  // active kHz ceilings for Silver/Gold/Prime (0 = uncapped)
    volatile uint32_t gpu_max_perf;    // active GPU perf ceiling (1..7)
    volatile uint32_t allow_boost;     // 1 = boost allowed, 0 = suppressed
    volatile uint32_t chg_max_fcc_ma;  // optional SoC-temp charger FCC cap (0 = uncapped)
    volatile int32_t  tsens0_dc[SM8250_TSENS0_NUM_SENSORS];
    volatile int32_t  tsens1_dc[SM8250_TSENS1_NUM_SENSORS];
};

// Decode a raw TSENS v2.4 SN_STATUS register into 0.1 degC (deci-Celsius).
// Returns 1 if VALID bit is set and temp is in plausible range [-400..1500] (-40..150 C), else 0.
int enuma_tsens_decode_status(uint32_t raw, int32_t *out_dc);

// Evaluate hysteresis state machine given current level (0..4), CPU max (0.1 C), GPU max (0.1 C),
// SoC max (0.1 C), and battery max (0.1 C). Returns new level (0..4).
uint32_t enuma_thermal_eval_level(uint32_t cur_level,
                                  int32_t cpu_dc, int32_t gpu_dc,
                                  int32_t soc_max_dc, int32_t batt_dc);

// Return hardware ceilings for a given throttle level (0..4).
void enuma_thermal_get_ceilings(uint32_t level, struct enuma_thermal_ceilings *out);

// Shared live thermal state (weak-referenced by EnumaCpuFreq, EnumaGpuStage1, EnumaUsbCdc).
extern struct enuma_thermal_state enuma_thermal_state;

// Software Battery Current/Voltage Limiter (BCL) state for low-SOC / low-voltage UVLO protection.
struct enuma_bcl_state {
    volatile uint32_t active;         // 1 once battery poller has valid sample (and enuma-bcl != 0)
    volatile uint32_t level;          // 0 = normal, 1 = mild low-volt/SOC, 2 = heavy UVLO guard
    volatile uint32_t transitions;    // total level transitions
    volatile uint32_t min_volt_mv;    // min cell voltage across valid packs (mV)
    volatile uint32_t soc_pct;        // averaged SOC (0..100)
    volatile uint32_t ext_connected;  // 1 if external USB/charger present
    volatile uint32_t cpu_max_khz[3]; // [0]=Silver, [1]=Gold, [2]=Prime (0 = uncapped)
    volatile uint32_t gpu_max_perf;   // 1..7 (7 = uncapped)
    volatile uint32_t allow_boost;    // 1 = allow boot/touch/miss boost, 0 = suppress boost
};

extern struct enuma_bcl_state enuma_bcl_state;
extern volatile uint32_t enuma_bcl_gpu_cap;
extern volatile uint32_t enuma_bcl_allow_boost;

// Start background 500ms TSENS0/1 polling worker (idempotent).
void enuma_thermal_start(void);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_THERMAL_H
