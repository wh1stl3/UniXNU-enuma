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
#define SM8250_TSENS_STATUS_TEMP_MSK 0x0FFFu

#define SM8250_TSENS0_NUM_SENSORS    16u
#define SM8250_TSENS1_NUM_SENSORS    9u

// Thermal throttle levels (0 = normal .. 5 = critical)
#define ENUMA_THERMAL_MAX_LEVEL      5u
#define ENUMA_THERMAL_GLIDE_MS       500u

struct enuma_thermal_ceilings {
    uint32_t cpu_max_khz[3];   // [0]=Silver, [1]=Gold, [2]=Prime (0 = uncapped)
    uint32_t gpu_max_perf;     // 1..7 (7 = 670 MHz uncapped)
    uint32_t allow_boost;      // 1 = allow touch/boot boost, 0 = suppress boost
    uint32_t chg_max_fcc_ma;   // 0 = no SoC thermal cap, else max FCC mA
};

struct enuma_thermal_glide {
    uint32_t cur_gpu_perf;
    uint64_t last_step_ms;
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
    volatile uint32_t level;           // active throttle level 0..5
    volatile uint32_t transitions;     // total level transitions
    volatile uint32_t cpu_max_khz[3];  // active kHz ceilings for Silver/Gold/Prime (0 = uncapped)
    volatile uint32_t gpu_max_perf;    // active GPU perf ceiling (1..7)
    volatile uint32_t allow_boost;     // 1 = boost allowed, 0 = suppressed
    volatile uint32_t chg_max_fcc_ma;  // optional SoC-temp charger FCC cap (0 = uncapped)
    volatile int32_t  tsens0_dc[SM8250_TSENS0_NUM_SENSORS];
    volatile int32_t  tsens1_dc[SM8250_TSENS1_NUM_SENSORS];
};

// TSENS sensor-loss fail-safe state (forces >= L3 after 2 consecutive invalid ticks).
struct enuma_tsens_failsafe {
    uint32_t invalid_ticks;
    uint32_t active;
};

// Per-domain TSENS failsafe state (#76 Wave C): losing one domain (e.g. GPU sensors)
// must never be masked by valid readings in another domain (e.g. CPU).
struct enuma_tsens_domain_failsafe {
    struct enuma_tsens_failsafe silver;
    struct enuma_tsens_failsafe gold_prime;
    struct enuma_tsens_failsafe gpu;
    uint32_t active_domains; /* bit 0=silver, 1=gold_prime, 2=gpu */
};

#define ENUMA_THERMAL_FAILSAFE_TICKS 2u
#define ENUMA_THERMAL_FAILSAFE_LEVEL 3u

// Decode a raw TSENS v2.4 SN_STATUS register into 0.1 degC (deci-Celsius).
// Returns 1 if VALID bit is set and temp is in plausible range [-400..1500] (-40..150 C), else 0.
int enuma_tsens_decode_status(uint32_t raw, int32_t *out_dc);

// Evaluate hysteresis state machine given current level (0..5), CPU max (0.1 C), GPU max (0.1 C),
// SoC max (0.1 C), and battery max (0.1 C). Returns new level (0..5).
uint32_t enuma_thermal_eval_level(uint32_t cur_level,
                                  int32_t cpu_dc, int32_t gpu_dc,
                                  int32_t soc_max_dc, int32_t batt_dc);

// Evaluate decoupled GPU thermal domain level (0..5) using GPU die + battery temps
// (and critical SoC >= L4 safety clamp) so transient CPU hotspots never throttle a cool GPU.
uint32_t enuma_thermal_eval_gpu_level(uint32_t cur_gpu_level,
                                      int32_t gpu_dc, int32_t soc_max_dc,
                                      int32_t batt_dc);

// Apply sensor-loss fail-safe: if all TSENS channels invalid for >= 2 ticks, clamp level >= L3.
uint32_t enuma_thermal_apply_failsafe(struct enuma_tsens_failsafe *fs,
                                      uint32_t mask0, uint32_t mask1,
                                      uint32_t level);

// Per-domain sensor-loss fail-safe (#76 Wave C): independently tracks Silver, Gold/Prime,
// and GPU validity. Updates *io_cpu_level and *io_gpu_level to >= ENUMA_THERMAL_FAILSAFE_LEVEL
// for any domain whose sensors stay invalid for >= ENUMA_THERMAL_FAILSAFE_TICKS.
void enuma_thermal_apply_domain_failsafe(struct enuma_tsens_domain_failsafe *dfs,
                                         int has_silver, int has_gp, int has_gpu,
                                         uint32_t *io_cpu_level,
                                         uint32_t *io_gpu_level);

// Return hardware ceilings for a given throttle level (0..5).
void enuma_thermal_get_ceilings(uint32_t level, struct enuma_thermal_ceilings *out);

// Smooth +/-1 OPP GPU cap glider (500ms cadence). Critical level (L5) bypasses glide immediately.
uint32_t enuma_thermal_glide_gpu_perf(struct enuma_thermal_glide *g,
                                      uint32_t target_perf,
                                      uint32_t level,
                                      uint64_t now_ms);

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
