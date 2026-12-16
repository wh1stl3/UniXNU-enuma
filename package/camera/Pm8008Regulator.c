// SPDX-License-Identifier: BSD-2-Clause-Patent
// Qualcomm PM8008 Camera PMIC I2C LDO regulator driver for enuma (SM8250-AC).
#include "Pm8008Regulator.h"

#define PM8008_DEFAULT_VREG_OK_POLLS 100u

static const struct pm8008_ldo_spec k_pm8008_specs[PM8008_LDO_COUNT] = {
    // L1: Front OV8856 cam_vdig (fdt-live.dts: 1.20 V, dropout 100 mV)
    { PM8008_LDO1, 0x4000u, 1056u, 1344u, 1200u, 100u, true  },
    // L2: Rear Main S5KJN1/OV50C40 cam_vdig (fdt-live.dts: 1.20 V, dropout 100 mV)
    { PM8008_LDO2, 0x4100u, 1056u, 1344u, 1200u, 100u, true  },
    // L3: Rear Depth cam_vana (fdt-live.dts: 2.80 V, dropout 200 mV)
    { PM8008_LDO3, 0x4200u, 2704u, 2904u, 2800u, 200u, false },
    // L4: Rear Main Actuator cam_vaf (fdt-live.dts: 2.80 V, dropout 200 mV)
    { PM8008_LDO4, 0x4300u, 2704u, 2904u, 2800u, 200u, false },
    // L5: Front OV8856 cam_vana (fdt-live.dts: 2.80 V, dropout 300 mV)
    { PM8008_LDO5, 0x4400u, 2704u, 2904u, 2800u, 300u, false },
    // L6: Aux 1.80 V rail (fdt-live.dts: 1.80 V, dropout 300 mV)
    { PM8008_LDO6, 0x4500u, 1704u, 1904u, 1800u, 300u, false },
    // L7: Rear Main S5KJN1/OV50C40 cam_vana (fdt-live.dts: 2.80-2.90 V, dropout 300 mV)
    { PM8008_LDO7, 0x4600u, 2704u, 2904u, 2800u, 300u, false },
};

static void pm8008_delay(const struct pm8008_dev *dev, unsigned us) {
    if (dev != NULL && dev->ops.delay_us != NULL) {
        dev->ops.delay_us(dev->ops.ctx, us);
    }
}

const struct pm8008_ldo_spec *pm8008_get_ldo_spec(enum pm8008_ldo_id id) {
    if (id < PM8008_LDO1 || id > PM8008_LDO7) {
        return NULL;
    }
    return &k_pm8008_specs[(unsigned)id - 1u];
}

int pm8008_ldo_mv_to_code(enum pm8008_ldo_id id, uint32_t req_mv,
                          uint16_t *out_code, uint32_t *out_actual_mv, bool *out_clamped) {
    const struct pm8008_ldo_spec *spec = pm8008_get_ldo_spec(id);
    if (spec == NULL || out_code == NULL) {
        return PM8008_ERR_INVAL;
    }

    uint32_t hw_min = spec->is_nldo ? PM8008_NLDO_HW_MIN_MV : PM8008_PLDO_HW_MIN_MV;
    uint32_t hw_max = spec->is_nldo ? PM8008_NLDO_HW_MAX_MV : PM8008_PLDO_HW_MAX_MV;
    uint32_t eff_min = (spec->safe_min_mv > hw_min) ? spec->safe_min_mv : hw_min;
    uint32_t eff_max = (spec->safe_max_mv < hw_max) ? spec->safe_max_mv : hw_max;

    uint32_t mv = req_mv;
    bool clamped = false;
    if (mv < eff_min) {
        mv = eff_min;
        clamped = true;
    } else if (mv > eff_max) {
        mv = eff_max;
        clamped = true;
    }

    // Quantize to PM8008 8 mV step (round to nearest step within [eff_min, eff_max]).
    uint32_t quantized = ((mv + (PM8008_LDO_STEP_MV / 2u)) / PM8008_LDO_STEP_MV) * PM8008_LDO_STEP_MV;
    if (quantized < eff_min) {
        quantized = ((eff_min + PM8008_LDO_STEP_MV - 1u) / PM8008_LDO_STEP_MV) * PM8008_LDO_STEP_MV;
    }
    if (quantized > eff_max) {
        quantized = (eff_max / PM8008_LDO_STEP_MV) * PM8008_LDO_STEP_MV;
    }
    if (quantized != req_mv) {
        clamped = true;
    }

    *out_code = (uint16_t)quantized;
    if (out_actual_mv != NULL) {
        *out_actual_mv = quantized;
    }
    if (out_clamped != NULL) {
        *out_clamped = clamped;
    }
    return PM8008_OK;
}

uint32_t pm8008_ldo_code_to_mv(uint16_t code) {
    return (uint32_t)code;
}

int pm8008_init(struct pm8008_dev *dev, const struct pm8008_i2c_ops *ops) {
    if (dev == NULL || ops == NULL || ops->write_reg16 == NULL || ops->read_reg16 == NULL) {
        return PM8008_ERR_INVAL;
    }

    dev->ops = *ops;
    dev->chip_rev1 = 0u;
    dev->chip_rev2 = 0u;
    dev->enabled_mask = 0u;
    dev->vreg_ok_poll_limit = PM8008_DEFAULT_VREG_OK_POLLS;
    dev->initialized = false;

    if (dev->ops.set_enable_gpio != NULL) {
        int rc = dev->ops.set_enable_gpio(dev->ops.ctx, true);
        if (rc != 0) {
            return rc;
        }
        pm8008_delay(dev, 1000u);
    }

    uint8_t periph_type = 0u;
    int rc = dev->ops.read_reg16(dev->ops.ctx, PM8008_I2C_ADDR_CHIP,
                                 PM8008_REVID_PERIPH_TYPE, &periph_type);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }
    if (periph_type != PM8008_REVID_TYPE_EXPECTED) {
        return PM8008_ERR_NODEV;
    }

    rc = dev->ops.read_reg16(dev->ops.ctx, PM8008_I2C_ADDR_CHIP,
                             PM8008_REVID_REVISION1, &dev->chip_rev1);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }
    rc = dev->ops.read_reg16(dev->ops.ctx, PM8008_I2C_ADDR_CHIP,
                             PM8008_REVID_REVISION2, &dev->chip_rev2);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }

    // Enable PM8008 chip-level regulator master enable.
    rc = dev->ops.write_reg16(dev->ops.ctx, PM8008_I2C_ADDR_CHIP,
                              PM8008_CHIP_ENABLE_REG, PM8008_CHIP_ENABLE_BIT);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }

    dev->initialized = true;
    return PM8008_OK;
}

int pm8008_ldo_set_voltage_mv(struct pm8008_dev *dev, enum pm8008_ldo_id id,
                              uint32_t req_mv, uint32_t *out_actual_mv) {
    if (dev == NULL || !dev->initialized) {
        return PM8008_ERR_INVAL;
    }
    const struct pm8008_ldo_spec *spec = pm8008_get_ldo_spec(id);
    if (spec == NULL) {
        return PM8008_ERR_INVAL;
    }

    uint16_t code = 0u;
    uint32_t actual_mv = 0u;
    int rc = pm8008_ldo_mv_to_code(id, req_mv, &code, &actual_mv, NULL);
    if (rc != PM8008_OK) {
        return rc;
    }

    uint8_t lb = (uint8_t)(code & 0xFFu);
    uint8_t ub = (uint8_t)((code >> 8) & 0xFFu);

    rc = dev->ops.write_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                              (uint16_t)(spec->base_reg + PM8008_LDO_VSET_LB_OFF), lb);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }
    rc = dev->ops.write_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                              (uint16_t)(spec->base_reg + PM8008_LDO_VSET_UB_OFF), ub);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }

    // Readback verify.
    uint32_t rb_mv = 0u;
    rc = pm8008_ldo_get_voltage_mv(dev, id, &rb_mv);
    if (rc != PM8008_OK) {
        return rc;
    }
    if (rb_mv != actual_mv) {
        return PM8008_ERR_VERIFY;
    }

    if (out_actual_mv != NULL) {
        *out_actual_mv = actual_mv;
    }
    return PM8008_OK;
}

int pm8008_ldo_get_voltage_mv(struct pm8008_dev *dev, enum pm8008_ldo_id id,
                              uint32_t *out_mv) {
    if (dev == NULL || !dev->initialized || out_mv == NULL) {
        return PM8008_ERR_INVAL;
    }
    const struct pm8008_ldo_spec *spec = pm8008_get_ldo_spec(id);
    if (spec == NULL) {
        return PM8008_ERR_INVAL;
    }

    uint8_t lb = 0u;
    uint8_t ub = 0u;
    int rc = dev->ops.read_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                                 (uint16_t)(spec->base_reg + PM8008_LDO_VSET_LB_OFF), &lb);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }
    rc = dev->ops.read_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                             (uint16_t)(spec->base_reg + PM8008_LDO_VSET_UB_OFF), &ub);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }

    uint16_t code = (uint16_t)(((uint16_t)ub << 8) | lb);
    *out_mv = pm8008_ldo_code_to_mv(code);
    return PM8008_OK;
}

int pm8008_ldo_enable(struct pm8008_dev *dev, enum pm8008_ldo_id id) {
    if (dev == NULL || !dev->initialized) {
        return PM8008_ERR_INVAL;
    }
    const struct pm8008_ldo_spec *spec = pm8008_get_ldo_spec(id);
    if (spec == NULL) {
        return PM8008_ERR_INVAL;
    }

    int rc = dev->ops.write_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                                  (uint16_t)(spec->base_reg + PM8008_LDO_MODE_CTL_OFF),
                                  PM8008_LDO_MODE_HPM);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }

    rc = dev->ops.write_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                              (uint16_t)(spec->base_reg + PM8008_LDO_ENABLE_OFF),
                              PM8008_LDO_ENABLE_BIT);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }

    unsigned limit = (dev->vreg_ok_poll_limit != 0u) ? dev->vreg_ok_poll_limit : PM8008_DEFAULT_VREG_OK_POLLS;
    for (unsigned i = 0u; i < limit; i++) {
        uint8_t status1 = 0u;
        rc = dev->ops.read_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                                 (uint16_t)(spec->base_reg + PM8008_LDO_STATUS1_OFF),
                                 &status1);
        if (rc != 0) {
            return PM8008_ERR_IO;
        }
        if ((status1 & PM8008_LDO_STATUS1_VREG_OK) != 0u) {
            dev->enabled_mask |= (uint8_t)(1u << ((unsigned)id - 1u));
            return PM8008_OK;
        }
        pm8008_delay(dev, 50u);
    }

    // Roll back enable bit on VREG_OK timeout.
    (void)dev->ops.write_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                               (uint16_t)(spec->base_reg + PM8008_LDO_ENABLE_OFF), 0u);
    return PM8008_ERR_TIMEOUT;
}

int pm8008_ldo_disable(struct pm8008_dev *dev, enum pm8008_ldo_id id) {
    if (dev == NULL || !dev->initialized) {
        return PM8008_ERR_INVAL;
    }
    const struct pm8008_ldo_spec *spec = pm8008_get_ldo_spec(id);
    if (spec == NULL) {
        return PM8008_ERR_INVAL;
    }

    int rc = dev->ops.write_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                                  (uint16_t)(spec->base_reg + PM8008_LDO_ENABLE_OFF), 0u);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }

    uint8_t rb = 0xFFu;
    rc = dev->ops.read_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                             (uint16_t)(spec->base_reg + PM8008_LDO_ENABLE_OFF), &rb);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }
    if ((rb & PM8008_LDO_ENABLE_BIT) != 0u) {
        return PM8008_ERR_VERIFY;
    }

    dev->enabled_mask &= (uint8_t)~(1u << ((unsigned)id - 1u));
    return PM8008_OK;
}

int pm8008_ldo_is_enabled(struct pm8008_dev *dev, enum pm8008_ldo_id id,
                          bool *out_enabled) {
    if (dev == NULL || !dev->initialized || out_enabled == NULL) {
        return PM8008_ERR_INVAL;
    }
    const struct pm8008_ldo_spec *spec = pm8008_get_ldo_spec(id);
    if (spec == NULL) {
        return PM8008_ERR_INVAL;
    }

    uint8_t val = 0u;
    int rc = dev->ops.read_reg16(dev->ops.ctx, PM8008_I2C_ADDR_REGULATOR,
                                 (uint16_t)(spec->base_reg + PM8008_LDO_ENABLE_OFF), &val);
    if (rc != 0) {
        return PM8008_ERR_IO;
    }
    *out_enabled = ((val & PM8008_LDO_ENABLE_BIT) != 0u);
    return PM8008_OK;
}

int pm8008_disable_all(struct pm8008_dev *dev) {
    if (dev == NULL || !dev->initialized) {
        return PM8008_ERR_INVAL;
    }
    int first_err = PM8008_OK;
    for (unsigned i = 1u; i <= PM8008_LDO_COUNT; i++) {
        int rc = pm8008_ldo_disable(dev, (enum pm8008_ldo_id)i);
        if (rc != PM8008_OK && first_err == PM8008_OK) {
            first_err = rc;
        }
    }
    return first_err;
}
