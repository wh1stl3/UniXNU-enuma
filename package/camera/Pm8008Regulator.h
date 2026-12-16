// SPDX-License-Identifier: BSD-2-Clause-Patent
// Qualcomm PM8008 Camera PMIC I2C LDO regulator driver for Xiaomi Pad 5 Pro 5G (enuma / SM8250-AC).
// Hardware addresses, GPIOs, and LDO assignments verified against .cache/firmware/fdt-live.dts.
#ifndef ENUMA_PM8008_REGULATOR_H
#define ENUMA_PM8008_REGULATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Verified against .cache/firmware/fdt-live.dts (qupv3_se15_i2c = /soc/i2c@884000).
#define PM8008_I2C_BUS_PHYS             0x00884000ULL
#define PM8008_I2C_BUS_SIZE             0x00004000ULL
#define PM8008_I2C_ADDR_CHIP            0x08u   // qcom,pm8008@8 (chip/revid/gpio)
#define PM8008_I2C_ADDR_REGULATOR       0x09u   // qcom,pm8008@9 (LDO L1..L7)

// TLMM GPIOs for PM8008 (fdt-live.dts: pm8008_active = gpio76, pm8008_interrupt = gpio84).
#define PM8008_GPIO_ENABLE              76u
#define PM8008_GPIO_IRQ                 84u

// PM8008 chip-side peripherals (on slave 0x08).
#define PM8008_REVID_BASE               0x0100u
#define PM8008_REVID_REVISION1          (PM8008_REVID_BASE + 0x00u)
#define PM8008_REVID_REVISION2          (PM8008_REVID_BASE + 0x01u)
#define PM8008_REVID_PERIPH_TYPE        (PM8008_REVID_BASE + 0x04u)
#define PM8008_REVID_PERIPH_SUBTYPE     (PM8008_REVID_BASE + 0x05u)
#define PM8008_REVID_TYPE_EXPECTED      0x51u   // QPNP REVID peripheral type

#define PM8008_CHIP_BASE                0x0900u
#define PM8008_CHIP_ENABLE_REG          (PM8008_CHIP_BASE + 0x46u)
#define PM8008_CHIP_ENABLE_BIT          (1u << 7)

// PM8008 LDO peripheral layout (on slave 0x09).
// fdt-live.dts: L1=0x4000, L2=0x4100, L3=0x4200, L4=0x4300, L5=0x4400, L6=0x4500, L7=0x4600.
#define PM8008_LDO_BASE_ADDR            0x4000u
#define PM8008_LDO_STRIDE               0x0100u
#define PM8008_LDO_COUNT                7u

#define PM8008_LDO_STATUS1_OFF          0x08u
#define PM8008_LDO_STATUS1_VREG_OK      (1u << 7)
#define PM8008_LDO_VSET_LB_OFF          0x40u
#define PM8008_LDO_VSET_UB_OFF          0x41u
#define PM8008_LDO_MODE_CTL_OFF         0x45u
#define PM8008_LDO_MODE_LPM             0x05u
#define PM8008_LDO_MODE_HPM             0x07u
#define PM8008_LDO_ENABLE_OFF           0x46u
#define PM8008_LDO_ENABLE_BIT           (1u << 7)

// PM8008 hardware LDO step and electrical limits (mV).
#define PM8008_LDO_STEP_MV              8u
#define PM8008_NLDO_HW_MIN_MV           528u
#define PM8008_NLDO_HW_MAX_MV           1504u
#define PM8008_PLDO_HW_MIN_MV           1504u
#define PM8008_PLDO_HW_MAX_MV           3400u

// Error codes (negative POSIX-style, freestanding).
#define PM8008_OK                       0
#define PM8008_ERR_INVAL                (-22)
#define PM8008_ERR_IO                   (-5)
#define PM8008_ERR_TIMEOUT              (-110)
#define PM8008_ERR_VERIFY               (-74)
#define PM8008_ERR_NODEV                (-19)

enum pm8008_ldo_id {
    PM8008_LDO1 = 1,    // 0x4000: Front cam_vdig (1200 mV)
    PM8008_LDO2 = 2,    // 0x4100: Rear Main cam_vdig (1200 mV)
    PM8008_LDO3 = 3,    // 0x4200: Rear Depth cam_vana (2800 mV)
    PM8008_LDO4 = 4,    // 0x4300: Rear Main actuator cam_vaf (2800 mV)
    PM8008_LDO5 = 5,    // 0x4400: Front cam_vana (2800 mV)
    PM8008_LDO6 = 6,    // 0x4500: Aux rail (1800 mV)
    PM8008_LDO7 = 7,    // 0x4600: Rear Main cam_vana (2800-2900 mV)
};

struct pm8008_ldo_spec {
    enum pm8008_ldo_id id;
    uint16_t base_reg;
    uint16_t safe_min_mv;
    uint16_t safe_max_mv;
    uint16_t nominal_mv;
    uint16_t min_dropout_mv;
    bool is_nldo;
};

struct pm8008_i2c_ops {
    void *ctx;
    int (*write_reg16)(void *ctx, uint8_t slave_addr, uint16_t reg, uint8_t val);
    int (*read_reg16)(void *ctx, uint8_t slave_addr, uint16_t reg, uint8_t *out_val);
    int (*set_enable_gpio)(void *ctx, bool high);
    void (*delay_us)(void *ctx, unsigned us);
};

struct pm8008_dev {
    struct pm8008_i2c_ops ops;
    uint8_t chip_rev1;
    uint8_t chip_rev2;
    uint8_t enabled_mask;
    unsigned vreg_ok_poll_limit;
    bool initialized;
};

// Returns board-verified LDO specification, or NULL for invalid ID.
const struct pm8008_ldo_spec *pm8008_get_ldo_spec(enum pm8008_ldo_id id);

// Converts requested millivolts into PM8008 16-bit VSET code (8 mV quantized, clamped to board-safe bounds).
// Returns PM8008_OK on success; sets *out_clamped = true if clamping or rounding adjusted the request.
int pm8008_ldo_mv_to_code(enum pm8008_ldo_id id, uint32_t req_mv,
                          uint16_t *out_code, uint32_t *out_actual_mv, bool *out_clamped);

// Converts a PM8008 16-bit VSET code back to millivolts.
uint32_t pm8008_ldo_code_to_mv(uint16_t code);

// Initializes PM8008 (asserts enable GPIO 76, verifies REVID on 0x08, enables chip peripheral).
int pm8008_init(struct pm8008_dev *dev, const struct pm8008_i2c_ops *ops);

// Programs an LDO output voltage with board-safe clamping and I2C readback verification.
int pm8008_ldo_set_voltage_mv(struct pm8008_dev *dev, enum pm8008_ldo_id id,
                              uint32_t req_mv, uint32_t *out_actual_mv);

// Reads back the currently programmed LDO voltage in millivolts.
int pm8008_ldo_get_voltage_mv(struct pm8008_dev *dev, enum pm8008_ldo_id id,
                              uint32_t *out_mv);

// Enables an LDO in HPM mode and polls STATUS1.VREG_OK.
int pm8008_ldo_enable(struct pm8008_dev *dev, enum pm8008_ldo_id id);

// Disables an LDO and verifies ENABLE bit cleared.
int pm8008_ldo_disable(struct pm8008_dev *dev, enum pm8008_ldo_id id);

// Queries hardware ENABLE state of an LDO.
int pm8008_ldo_is_enabled(struct pm8008_dev *dev, enum pm8008_ldo_id id,
                          bool *out_enabled);

// Safely disables all 7 LDOs (best-effort; returns first error if any).
int pm8008_disable_all(struct pm8008_dev *dev);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_PM8008_REGULATOR_H
