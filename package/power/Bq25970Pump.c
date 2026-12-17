// SPDX-License-Identifier: BSD-2-Clause-Patent
// TI BQ25970 / Southchip SC8551 2:1 charge pump driver implementation for enuma (SM8250-AC, qcom,k81).
#include "Bq25970Pump.h"

#include <string.h>

static uint8_t clamp_encode(uint32_t val, uint32_t base, uint32_t lsb, uint8_t max_code)
{
    if (val <= base) {
        return 0u;
    }
    uint32_t code = (val - base) / lsb;
    if (code > max_code) {
        return max_code;
    }
    return (uint8_t)code;
}

uint8_t bq25970_encode_bat_ovp(uint32_t mv)
{
    return clamp_encode(mv, BQ25970_BAT_OVP_BASE_MV, BQ25970_BAT_OVP_LSB_MV, BQ25970_BAT_OVP_MASK);
}

uint8_t bq25970_encode_bat_ocp(uint32_t ma)
{
    return clamp_encode(ma, BQ25970_BAT_OCP_BASE_MA, BQ25970_BAT_OCP_LSB_MA, BQ25970_BAT_OCP_MASK);
}

uint8_t bq25970_encode_bus_ovp(uint32_t mv)
{
    return clamp_encode(mv, BQ25970_BUS_OVP_BASE_MV, BQ25970_BUS_OVP_LSB_MV, BQ25970_BUS_OVP_MASK);
}

uint8_t bq25970_encode_bus_ocp(uint32_t ma)
{
    return clamp_encode(ma, BQ25970_BUS_OCP_BASE_MA, BQ25970_BUS_OCP_LSB_MA, BQ25970_BUS_OCP_MASK);
}

static int bq25970_rd8(const struct bq25970_dev *dev, uint8_t reg, uint8_t *val)
{
    if (dev == NULL || dev->ops.i2c_read_reg == NULL || val == NULL) {
        return BQ25970_ERR_PARAM;
    }
    int rc = dev->ops.i2c_read_reg(dev->ops.ctx, dev->addr7, reg, val);
    return (rc == 0) ? BQ25970_OK : BQ25970_ERR_IO;
}

static int bq25970_wr8(const struct bq25970_dev *dev, uint8_t reg, uint8_t val)
{
    if (dev == NULL || dev->ops.i2c_write_reg == NULL) {
        return BQ25970_ERR_PARAM;
    }
    int rc = dev->ops.i2c_write_reg(dev->ops.ctx, dev->addr7, reg, val);
    return (rc == 0) ? BQ25970_OK : BQ25970_ERR_IO;
}

static int bq25970_rd16_be(const struct bq25970_dev *dev, uint8_t reg_hi, uint16_t *out)
{
    uint8_t hi = 0u;
    uint8_t lo = 0u;
    int rc = bq25970_rd8(dev, reg_hi, &hi);
    if (rc != BQ25970_OK) {
        return rc;
    }
    rc = bq25970_rd8(dev, (uint8_t)(reg_hi + 1u), &lo);
    if (rc != BQ25970_OK) {
        return rc;
    }
    *out = (uint16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
    return BQ25970_OK;
}

int bq25970_init(struct bq25970_dev *dev,
                 const struct bq25970_bus_ops *ops,
                 uint8_t addr,
                 int is_master)
{
    if (dev == NULL || ops == NULL ||
        ops->i2c_read_reg == NULL || ops->i2c_write_reg == NULL) {
        return BQ25970_ERR_PARAM;
    }
    if (addr != BQ25970_ADDR_MASTER && addr != BQ25970_ADDR_SLAVE) {
        return BQ25970_ERR_PARAM;
    }

    memset(dev, 0, sizeof(*dev));
    dev->ops = *ops;
    dev->addr7 = addr;
    dev->is_master = is_master ? 1u : 0u;

    // 1. Verify chip identity via PART_INFO (0x24).
    // Reject bus-float 0xFF and unrecognized part numbers; accept TI BQ25970 (0x0) & SC8551 (0x3).
    uint8_t part_info = 0xFFu;
    int rc = bq25970_rd8(dev, BQ25970_REG_PART_INFO, &part_info);
    if (rc != BQ25970_OK) {
        return rc;
    }
    if (part_info == 0xFFu) {
        return BQ25970_ERR_NODEV;
    }
    uint8_t part_num = (uint8_t)(part_info & BQ25970_PART_NUM_MASK);
    if (part_num != BQ25970_PART_NUM_BQ25970 && part_num != BQ25970_PART_NUM_SC8551) {
        return BQ25970_ERR_NODEV;
    }
    dev->part_info = part_info;

    // 2. Ensure switching is OFF before modifying any protection thresholds.
    uint8_t chg_ctrl2 = BQ25970_FSW_500KHZ; // CHG_EN = 0
    rc = bq25970_wr8(dev, BQ25970_REG_CHG_CTRL2, chg_ctrl2);
    if (rc != BQ25970_OK) {
        return rc;
    }

    // 3. Configure enuma (qcom,k81) hardware protection thresholds.
    uint8_t bat_ovp = bq25970_encode_bat_ovp(ENUMA_K81_BAT_OVP_MV);
    uint8_t bat_ovp_alm = bq25970_encode_bat_ovp(ENUMA_K81_BAT_OVP_ALM_MV);
    uint8_t bat_ocp = bq25970_encode_bat_ocp(ENUMA_K81_BAT_OCP_MA);
    uint8_t bus_ovp = bq25970_encode_bus_ovp(ENUMA_K81_BUS_OVP_MV);
    uint32_t bus_ocp_ma = dev->is_master ? ENUMA_K81_BUS_OCP_MASTER_MA
                                         : ENUMA_K81_BUS_OCP_SLAVE_MA;
    uint8_t bus_ocp = bq25970_encode_bus_ocp(bus_ocp_ma);

    if ((rc = bq25970_wr8(dev, BQ25970_REG_BAT_OVP, bat_ovp)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_wr8(dev, BQ25970_REG_BAT_OVP_ALM, bat_ovp_alm)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_wr8(dev, BQ25970_REG_BAT_OCP, bat_ocp)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_wr8(dev, BQ25970_REG_AC_OVP, BQ25970_AC_OVP_14V)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_wr8(dev, BQ25970_REG_BUS_OVP, bus_ovp)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_wr8(dev, BQ25970_REG_BUS_OCP, bus_ocp)) != BQ25970_OK) {
        return rc;
    }

    // 4. Configure Master vs Slave role in CTRL_REG (0x0E).
    uint8_t ctrl_reg = dev->is_master ? BQ25970_CTRL_MS_MASTER : BQ25970_CTRL_MS_SLAVE;
    if ((rc = bq25970_wr8(dev, BQ25970_REG_CTRL_REG, ctrl_reg)) != BQ25970_OK) {
        return rc;
    }

    // 5. Enable hardware watchdog (5s timeout, WDT_DIS = 0) in CHG_CTRL (0x0B).
    uint8_t chg_ctrl = BQ25970_WDT_5S;
    if ((rc = bq25970_wr8(dev, BQ25970_REG_CHG_CTRL, chg_ctrl)) != BQ25970_OK) {
        return rc;
    }

    // 6. Enable continuous ADC sampling in ADC_CTRL (0x14).
    if ((rc = bq25970_wr8(dev, BQ25970_REG_ADC_CTRL, BQ25970_ADC_CTRL_EN)) != BQ25970_OK) {
        return rc;
    }

    // 7. Re-assert CHG_EN = 0 as safe default.
    if ((rc = bq25970_wr8(dev, BQ25970_REG_CHG_CTRL2, chg_ctrl2)) != BQ25970_OK) {
        return rc;
    }

    dev->cached_chg_ctrl = chg_ctrl;
    dev->cached_chg_ctrl2 = chg_ctrl2;
    dev->enabled = 0u;
    dev->initialized = 1u;
    return BQ25970_OK;
}

int bq25970_set_enable(struct bq25970_dev *dev, int enable)
{
    if (dev == NULL || !dev->initialized) {
        return BQ25970_ERR_PARAM;
    }

    if (enable) {
        // Never enable switching if a hardware fault flag is latched.
        uint8_t flt = 0u;
        int rc = bq25970_rd8(dev, BQ25970_REG_FLT_FLAG, &flt);
        if (rc != BQ25970_OK) {
            return rc;
        }
        if (flt != 0u) {
            return BQ25970_ERR_FAULT;
        }
        uint8_t val = (uint8_t)(dev->cached_chg_ctrl2 | BQ25970_CHG_CTRL2_CHG_EN);
        rc = bq25970_wr8(dev, BQ25970_REG_CHG_CTRL2, val);
        if (rc != BQ25970_OK) {
            return rc;
        }
        dev->cached_chg_ctrl2 = val;
        dev->enabled = 1u;
        return BQ25970_OK;
    } else {
        uint8_t val = (uint8_t)(dev->cached_chg_ctrl2 & (uint8_t)(~BQ25970_CHG_CTRL2_CHG_EN));
        int rc = bq25970_wr8(dev, BQ25970_REG_CHG_CTRL2, val);
        if (rc != BQ25970_OK) {
            return rc;
        }
        dev->cached_chg_ctrl2 = val;
        dev->enabled = 0u;
        return BQ25970_OK;
    }
}

int bq25970_read_adc(struct bq25970_dev *dev, struct bq25970_adc *out)
{
    if (dev == NULL || !dev->initialized || out == NULL) {
        return BQ25970_ERR_PARAM;
    }

    uint16_t raw_ibus = 0u;
    uint16_t raw_vbus = 0u;
    uint16_t raw_vac = 0u;
    uint16_t raw_vout = 0u;
    uint16_t raw_vbat = 0u;
    uint16_t raw_ibat = 0u;
    uint16_t raw_tdie = 0u;
    uint8_t flt = 0u;
    int rc;

    if ((rc = bq25970_rd16_be(dev, BQ25970_REG_IBUS_ADC_H, &raw_ibus)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_rd16_be(dev, BQ25970_REG_VBUS_ADC_H, &raw_vbus)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_rd16_be(dev, BQ25970_REG_VAC_ADC_H, &raw_vac)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_rd16_be(dev, BQ25970_REG_VOUT_ADC_H, &raw_vout)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_rd16_be(dev, BQ25970_REG_VBAT_ADC_H, &raw_vbat)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_rd16_be(dev, BQ25970_REG_IBAT_ADC_H, &raw_ibat)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_rd16_be(dev, BQ25970_REG_TDIE_ADC_H, &raw_tdie)) != BQ25970_OK) {
        return rc;
    }
    if ((rc = bq25970_rd8(dev, BQ25970_REG_FLT_FLAG, &flt)) != BQ25970_OK) {
        return rc;
    }

    out->ibus_ma = (uint32_t)raw_ibus;
    out->vbus_mv = (uint32_t)raw_vbus;
    out->vac_mv  = (uint32_t)raw_vac;
    out->vout_mv = (uint32_t)raw_vout;
    out->vbat_mv = (uint32_t)raw_vbat;
    out->ibat_ma = (int32_t)(int16_t)raw_ibat;
    // TDIE ADC is 0.5 degC/LSB -> multiply by 5 for 0.1 degC (deci-Celsius).
    out->tdie_dc = (int32_t)(int16_t)raw_tdie * 5;
    out->flt_flag = flt;
    return BQ25970_OK;
}

int bq25970_pet_watchdog(struct bq25970_dev *dev)
{
    if (dev == NULL || !dev->initialized) {
        return BQ25970_ERR_PARAM;
    }
    // Re-write CHG_CTRL (0x0B) with WDT_DIS=0 to reset the hardware watchdog timer.
    uint8_t val = (uint8_t)(dev->cached_chg_ctrl & (uint8_t)(~(BQ25970_CHG_CTRL_REG_RST | BQ25970_CHG_CTRL_WDT_DIS)));
    return bq25970_wr8(dev, BQ25970_REG_CHG_CTRL, val);
}

uint32_t bq25970_check_sw_faults(const struct bq25970_adc *adc, int is_master)
{
    if (adc == NULL) {
        return BQ25970_SW_FLT_HW_FLAG;
    }
    uint32_t faults = BQ25970_SW_FLT_NONE;
    if (adc->flt_flag != 0u) {
        faults |= BQ25970_SW_FLT_HW_FLAG;
    }
    if (adc->vbus_mv > ENUMA_K81_SW_BUS_OVP_MV) {
        faults |= BQ25970_SW_FLT_BUS_OVP;
    }
    uint32_t ocp_limit_ma = is_master ? ENUMA_K81_SW_BUS_OCP_MASTER_MA
                                      : ENUMA_K81_SW_BUS_OCP_SLAVE_MA;
    if (adc->ibus_ma > ocp_limit_ma) {
        faults |= BQ25970_SW_FLT_BUS_OCP;
    }
    if (adc->tdie_dc >= ENUMA_K81_SW_TDIE_OTP_DC) {
        faults |= BQ25970_SW_FLT_DIE_OTP;
    }
    return faults;
}
