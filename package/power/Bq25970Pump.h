// SPDX-License-Identifier: BSD-2-Clause-Patent
// TI BQ25970 / Southchip SC8551 2:1 switched-capacitor charge pump driver core for enuma (SM8250-AC, qcom,k81).
// Pure C11, host-testable and XNU-compatible via struct bq25970_bus_ops.
#ifndef ENUMA_BQ25970_PUMP_H
#define ENUMA_BQ25970_PUMP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// enuma (qcom,k81) I2C bus & 7-bit addresses on i2c@0x884000 (QUPv3 SE1)
#define BQ25970_I2C_BUS_PHYS        0x00884000ULL
#define BQ25970_ADDR_MASTER         0x65u
#define BQ25970_ADDR_SLAVE          0x66u

// TI BQ25970 / SC8551 register map (matching Xiaomi elish-r-oss bq25970_reg.h)
#define BQ25970_REG_BAT_OVP         0x00u
#define BQ25970_REG_BAT_OVP_ALM     0x01u
#define BQ25970_REG_BAT_OCP         0x02u
#define BQ25970_REG_AC_OVP          0x05u
#define BQ25970_REG_BUS_OVP         0x06u
#define BQ25970_REG_BUS_OCP         0x08u
#define BQ25970_REG_CHG_CTRL        0x0Bu
#define BQ25970_REG_CHG_CTRL2       0x0Cu
#define BQ25970_REG_CTRL_REG        0x0Eu
#define BQ25970_REG_FLT_FLAG        0x11u
#define BQ25970_REG_ADC_CTRL        0x14u

// 16-bit big-endian ADC registers (MSB at even reg, LSB at odd reg)
#define BQ25970_REG_IBUS_ADC_H      0x16u
#define BQ25970_REG_IBUS_ADC_L      0x17u
#define BQ25970_REG_VBUS_ADC_H      0x18u
#define BQ25970_REG_VBUS_ADC_L      0x19u
#define BQ25970_REG_VAC_ADC_H       0x1Au
#define BQ25970_REG_VAC_ADC_L       0x1Bu
#define BQ25970_REG_VOUT_ADC_H      0x1Cu
#define BQ25970_REG_VOUT_ADC_L      0x1Du
#define BQ25970_REG_VBAT_ADC_H      0x1Eu
#define BQ25970_REG_VBAT_ADC_L      0x1Fu
#define BQ25970_REG_IBAT_ADC_H      0x20u
#define BQ25970_REG_IBAT_ADC_L      0x21u
#define BQ25970_REG_TDIE_ADC_H      0x22u
#define BQ25970_REG_TDIE_ADC_L      0x23u
#define BQ25970_REG_PART_INFO       0x24u

// Field masks & encodings
#define BQ25970_BAT_OVP_DIS         (1u << 7)
#define BQ25970_BAT_OVP_MASK        0x3Fu
#define BQ25970_BAT_OVP_BASE_MV     3500u
#define BQ25970_BAT_OVP_LSB_MV      25u

#define BQ25970_BAT_OCP_DIS         (1u << 7)
#define BQ25970_BAT_OCP_MASK        0x7Fu
#define BQ25970_BAT_OCP_BASE_MA     2000u
#define BQ25970_BAT_OCP_LSB_MA      100u

#define BQ25970_AC_OVP_MASK         0x07u
#define BQ25970_AC_OVP_14V          0x03u

#define BQ25970_BUS_OVP_MASK        0x7Fu
#define BQ25970_BUS_OVP_BASE_MV     6000u
#define BQ25970_BUS_OVP_LSB_MV      50u

#define BQ25970_BUS_OCP_DIS         (1u << 7)
#define BQ25970_BUS_OCP_MASK        0x0Fu
#define BQ25970_BUS_OCP_BASE_MA     1000u
#define BQ25970_BUS_OCP_LSB_MA      250u

// 0x0B CHG_CTRL: REG_RST[7], SS_TIMEOUT[6:4], WDT_DIS[2], WATCHDOG[1:0]
#define BQ25970_CHG_CTRL_REG_RST    (1u << 7)
#define BQ25970_CHG_CTRL_WDT_DIS    (1u << 2)
#define BQ25970_WDT_0_5S            0x00u
#define BQ25970_WDT_1S              0x01u
#define BQ25970_WDT_5S              0x02u
#define BQ25970_WDT_30S             0x03u

// 0x0C CHG_CTRL2: CHG_EN[7], FSW_SET[6:4]
#define BQ25970_CHG_CTRL2_CHG_EN    (1u << 7)
#define BQ25970_FSW_500KHZ          (0x03u << 4)

// 0x0E CTRL_REG: MS[7:6] (00=standalone, 01=master, 10=slave)
#define BQ25970_CTRL_MS_SHIFT       6u
#define BQ25970_CTRL_MS_STANDALONE  (0x00u << 6)
#define BQ25970_CTRL_MS_MASTER      (0x01u << 6)
#define BQ25970_CTRL_MS_SLAVE       (0x02u << 6)

// 0x11 FLT_FLAG bits
#define BQ25970_FLT_BAT_OVP         (1u << 7)
#define BQ25970_FLT_BAT_OCP         (1u << 6)
#define BQ25970_FLT_BUS_OVP         (1u << 5)
#define BQ25970_FLT_BUS_OCP         (1u << 4)
#define BQ25970_FLT_TSBAT           (1u << 3)
#define BQ25970_FLT_TSBUS           (1u << 2)
#define BQ25970_FLT_TDIE_ALM        (1u << 1)
#define BQ25970_FLT_TSHUT           (1u << 0)

// 0x14 ADC_CTRL bits
#define BQ25970_ADC_CTRL_EN         (1u << 7)
#define BQ25970_ADC_CTRL_ONESHOT    (1u << 6)

// 0x24 PART_INFO part number nibble [3:0]
#define BQ25970_PART_NUM_MASK       0x0Fu
#define BQ25970_PART_NUM_BQ25970    0x00u
#define BQ25970_PART_NUM_SC8551     0x03u

// enuma (qcom,k81) default protection thresholds
#define ENUMA_K81_BAT_OVP_MV        4550u
#define ENUMA_K81_BAT_OVP_ALM_MV    4500u
#define ENUMA_K81_BAT_OCP_MA        8000u
#define ENUMA_K81_BUS_OVP_MV        12000u
#define ENUMA_K81_BUS_OCP_MASTER_MA 3800u
#define ENUMA_K81_BUS_OCP_SLAVE_MA  3500u

// Software safety monitor thresholds (tighter than HW latches for early clean shutdown)
#define ENUMA_K81_SW_BUS_OVP_MV         11500u
#define ENUMA_K81_SW_BUS_OCP_MASTER_MA  3700u
#define ENUMA_K81_SW_BUS_OCP_SLAVE_MA   3400u
#define ENUMA_K81_SW_TDIE_OTP_DC        850     // 85.0 degC

// Software fault bitmask returned by bq25970_check_sw_faults()
#define BQ25970_SW_FLT_NONE         0u
#define BQ25970_SW_FLT_HW_FLAG      (1u << 0)
#define BQ25970_SW_FLT_BUS_OVP      (1u << 1)
#define BQ25970_SW_FLT_BUS_OCP      (1u << 2)
#define BQ25970_SW_FLT_DIE_OTP      (1u << 3)

// Error codes
#define BQ25970_OK                  0
#define BQ25970_ERR_PARAM           (-22)
#define BQ25970_ERR_IO              (-5)
#define BQ25970_ERR_NODEV           (-19)
#define BQ25970_ERR_FAULT           (-1)

struct bq25970_bus_ops {
    void *ctx;
    int (*i2c_read_reg)(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *val);
    int (*i2c_write_reg)(void *ctx, uint8_t addr7, uint8_t reg, uint8_t val);
    void (*delay_ms)(void *ctx, uint32_t ms);
};

struct bq25970_adc {
    uint32_t vbus_mv;
    uint32_t ibus_ma;
    uint32_t vac_mv;
    uint32_t vout_mv;
    uint32_t vbat_mv;
    int32_t  ibat_ma;
    int32_t  tdie_dc;   // 0.1 degC (deci-Celsius; hardware is 0.5 degC/LSB)
    uint8_t  flt_flag;
};

struct bq25970_dev {
    struct bq25970_bus_ops ops;
    uint8_t addr7;
    uint8_t is_master;
    uint8_t part_info;
    uint8_t enabled;
    uint8_t initialized;
    uint8_t cached_chg_ctrl;
    uint8_t cached_chg_ctrl2;
};

// Pure threshold encoders (useful for unit tests and diagnostics)
uint8_t bq25970_encode_bat_ovp(uint32_t mv);
uint8_t bq25970_encode_bat_ocp(uint32_t ma);
uint8_t bq25970_encode_bus_ovp(uint32_t mv);
uint8_t bq25970_encode_bus_ocp(uint32_t ma);

// Core driver API
int bq25970_init(struct bq25970_dev *dev,
                 const struct bq25970_bus_ops *ops,
                 uint8_t addr,
                 int is_master);
int bq25970_set_enable(struct bq25970_dev *dev, int enable);
int bq25970_read_adc(struct bq25970_dev *dev, struct bq25970_adc *out);
int bq25970_pet_watchdog(struct bq25970_dev *dev);

// Evaluate HW FLT_FLAG + SW Bus OVP (>11500 mV), SW Bus OCP (master >3700 mA, slave >3400 mA),
// and Die OTP (>=85.0 C). Returns BQ25970_SW_FLT_NONE (0) when healthy.
uint32_t bq25970_check_sw_faults(const struct bq25970_adc *adc, int is_master);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_BQ25970_PUMP_H
