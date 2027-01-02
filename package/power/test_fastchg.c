// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan unit tests for enuma Item #4 Tier 3:
// Dual TI BQ25970 / SC8551 2:1 charge pump driver + USB-PD 3.0 PPS parser & closed-loop policy engine.
#include "Bq25970Pump.h"
#include "Pm8150bPdPhy.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

// Mock dual-chip I2C register file & write-order recorder
struct mock_i2c_bus {
    uint8_t regs_master[256];
    uint8_t regs_slave[256];
    uint32_t wdt_pet_master;
    uint32_t wdt_pet_slave;
    uint8_t disable_order[8];
    size_t disable_order_len;
    uint8_t fail_addr;
};

static uint8_t *mock_select_chip(struct mock_i2c_bus *bus, uint8_t addr7)
{
    if (addr7 == BQ25970_ADDR_MASTER) {
        return bus->regs_master;
    }
    if (addr7 == BQ25970_ADDR_SLAVE) {
        return bus->regs_slave;
    }
    return NULL;
}

static int mock_i2c_read(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *val)
{
    struct mock_i2c_bus *bus = (struct mock_i2c_bus *)ctx;
    if (bus->fail_addr != 0u && addr7 == bus->fail_addr) {
        return -1;
    }
    uint8_t *regs = mock_select_chip(bus, addr7);
    if (regs == NULL) {
        return -1;
    }
    *val = regs[reg];
    return 0;
}

static int mock_i2c_write(void *ctx, uint8_t addr7, uint8_t reg, uint8_t val)
{
    struct mock_i2c_bus *bus = (struct mock_i2c_bus *)ctx;
    if (bus->fail_addr != 0u && addr7 == bus->fail_addr) {
        return -1;
    }
    uint8_t *regs = mock_select_chip(bus, addr7);
    if (regs == NULL) {
        return -1;
    }
    if (reg == BQ25970_REG_CHG_CTRL2) {
        uint8_t was_en = (uint8_t)(regs[reg] & BQ25970_CHG_CTRL2_CHG_EN);
        uint8_t now_en = (uint8_t)(val & BQ25970_CHG_CTRL2_CHG_EN);
        if (was_en && !now_en && bus->disable_order_len < sizeof(bus->disable_order)) {
            bus->disable_order[bus->disable_order_len++] = addr7;
        }
    }
    if (reg == BQ25970_REG_CHG_CTRL && (val & BQ25970_CHG_CTRL_WDT_DIS) == 0u) {
        if (addr7 == BQ25970_ADDR_MASTER) {
            bus->wdt_pet_master++;
        } else if (addr7 == BQ25970_ADDR_SLAVE) {
            bus->wdt_pet_slave++;
        }
    }
    regs[reg] = val;
    return 0;
}

static void mock_delay_ms(void *ctx, uint32_t ms)
{
    (void)ctx;
    (void)ms;
}

static void mock_set_reg16_be(uint8_t *regs, uint8_t reg_hi, uint16_t val)
{
    regs[reg_hi] = (uint8_t)((val >> 8) & 0xFFu);
    regs[(uint8_t)(reg_hi + 1u)] = (uint8_t)(val & 0xFFu);
}

static void mock_set_adc(uint8_t *regs,
                         uint16_t ibus_ma,
                         uint16_t vbus_mv,
                         uint16_t vac_mv,
                         uint16_t vout_mv,
                         uint16_t vbat_mv,
                         uint16_t ibat_ma,
                         uint16_t tdie_half_c,
                         uint8_t flt_flag)
{
    mock_set_reg16_be(regs, BQ25970_REG_IBUS_ADC_H, ibus_ma);
    mock_set_reg16_be(regs, BQ25970_REG_VBUS_ADC_H, vbus_mv);
    mock_set_reg16_be(regs, BQ25970_REG_VAC_ADC_H, vac_mv);
    mock_set_reg16_be(regs, BQ25970_REG_VOUT_ADC_H, vout_mv);
    mock_set_reg16_be(regs, BQ25970_REG_VBAT_ADC_H, vbat_mv);
    mock_set_reg16_be(regs, BQ25970_REG_IBAT_ADC_H, ibat_ma);
    mock_set_reg16_be(regs, BQ25970_REG_TDIE_ADC_H, tdie_half_c);
    regs[BQ25970_REG_FLT_FLAG] = flt_flag;
}

static uint32_t make_fixed_pdo(uint32_t mv, uint32_t ma)
{
    return (USBPD_PDO_TYPE_FIXED << USBPD_PDO_TYPE_SHIFT) |
           (((mv / 50u) & 0x3FFu) << 10) |
           ((ma / 10u) & 0x3FFu);
}

static uint32_t make_pps_apdo(uint32_t min_mv, uint32_t max_mv, uint32_t max_ma)
{
    return (USBPD_PDO_TYPE_APDO << USBPD_PDO_TYPE_SHIFT) |
           (USBPD_APDO_TYPE_PPS << USBPD_APDO_TYPE_SHIFT) |
           (((max_mv / 100u) & 0xFFu) << USBPD_PPS_MAX_MV_SHIFT) |
           (((min_mv / 100u) & 0xFFu) << USBPD_PPS_MIN_MV_SHIFT) |
           ((max_ma / 50u) & 0x7Fu);
}

static void test_bq25970_init_adc_and_faults(void)
{
    struct mock_i2c_bus bus;
    memset(&bus, 0, sizeof(bus));
    // Master = TI BQ25970 (part_num 0x0), Slave = Southchip SC8551 (part_num 0x3)
    bus.regs_master[BQ25970_REG_PART_INFO] = 0x10u; // rev 1, part 0 (BQ25970)
    bus.regs_slave[BQ25970_REG_PART_INFO]  = 0x03u; // SC8551

    struct bq25970_bus_ops ops = {
        .ctx = &bus,
        .i2c_read_reg = mock_i2c_read,
        .i2c_write_reg = mock_i2c_write,
        .delay_ms = mock_delay_ms
    };

    struct bq25970_dev master;
    struct bq25970_dev slave;

    assert(bq25970_init(&master, &ops, BQ25970_ADDR_MASTER, 1) == BQ25970_OK);
    assert(bq25970_init(&slave, &ops, BQ25970_ADDR_SLAVE, 0) == BQ25970_OK);

    // Verify enuma (qcom,k81) threshold encodings
    assert(bus.regs_master[BQ25970_REG_BAT_OVP] == 42u);   // (4550 - 3500) / 25 = 42 (0x2A)
    assert(bus.regs_master[BQ25970_REG_BUS_OVP] == 120u);  // (12000 - 6000) / 50 = 120 (0x78)
    assert(bus.regs_master[BQ25970_REG_BUS_OCP] == 11u);   // (3800 - 1000) / 250 = 11 (3750 mA)
    assert(bus.regs_slave[BQ25970_REG_BUS_OCP] == 10u);    // (3500 - 1000) / 250 = 10 (3500 mA)
    assert(bus.regs_master[BQ25970_REG_CTRL_REG] == BQ25970_CTRL_MS_MASTER);
    assert(bus.regs_slave[BQ25970_REG_CTRL_REG] == BQ25970_CTRL_MS_SLAVE);

    // ADC & watchdog enabled, CHG_EN = 0 by default!
    assert((bus.regs_master[BQ25970_REG_ADC_CTRL] & BQ25970_ADC_CTRL_EN) != 0u);
    assert((bus.regs_master[BQ25970_REG_CHG_CTRL] & BQ25970_CHG_CTRL_WDT_DIS) == 0u);
    assert((bus.regs_master[BQ25970_REG_CHG_CTRL2] & BQ25970_CHG_CTRL2_CHG_EN) == 0u);
    assert((bus.regs_slave[BQ25970_REG_CHG_CTRL2] & BQ25970_CHG_CTRL2_CHG_EN) == 0u);
    assert(master.enabled == 0u && slave.enabled == 0u);

    // Verify 16-bit big-endian ADC decoding + FLT_FLAG
    mock_set_adc(bus.regs_master, 2850u, 8840u, 8860u, 4410u, 4120u, 5600u, 85u, 0x00u);
    struct bq25970_adc adc;
    assert(bq25970_read_adc(&master, &adc) == BQ25970_OK);
    assert(adc.ibus_ma == 2850u);
    assert(adc.vbus_mv == 8840u);
    assert(adc.vac_mv == 8860u);
    assert(adc.vout_mv == 4410u);
    assert(adc.vbat_mv == 4120u);
    assert(adc.ibat_ma == 5600);
    assert(adc.tdie_dc == 425); // 85 * 0.5 C = 42.5 C = 425 deci-C
    assert(adc.flt_flag == 0x00u);

    // Watchdog pet
    uint32_t before_pet = bus.wdt_pet_master;
    assert(bq25970_pet_watchdog(&master) == BQ25970_OK);
    assert(bus.wdt_pet_master == before_pet + 1u);

    // Fault flag blocks enable, but disable always succeeds
    bus.regs_master[BQ25970_REG_FLT_FLAG] = BQ25970_FLT_BUS_OVP;
    assert(bq25970_set_enable(&master, 1) == BQ25970_ERR_FAULT);
    assert(master.enabled == 0u);
    bus.regs_master[BQ25970_REG_FLT_FLAG] = 0x00u;
    assert(bq25970_set_enable(&master, 1) == BQ25970_OK);
    assert(master.enabled == 1u);
    assert((bus.regs_master[BQ25970_REG_CHG_CTRL2] & BQ25970_CHG_CTRL2_CHG_EN) != 0u);
    assert(bq25970_set_enable(&master, 0) == BQ25970_OK);
    assert(master.enabled == 0u);

    // Floating bus (0xFF) rejected
    struct mock_i2c_bus bad_bus;
    memset(&bad_bus, 0xFF, sizeof(bad_bus));
    struct bq25970_bus_ops bad_ops = ops;
    bad_ops.ctx = &bad_bus;
    struct bq25970_dev bad_dev;
    assert(bq25970_init(&bad_dev, &bad_ops, BQ25970_ADDR_MASTER, 1) == BQ25970_ERR_NODEV);

    // Software fault checker: healthy, HW flag, SW Bus OVP (>11500mV), SW Bus OCP (master >3700mA, slave >3400mA), Die OTP (>=85.0 C)
    struct bq25970_adc sw = adc;
    assert(bq25970_check_sw_faults(&sw, 1) == BQ25970_SW_FLT_NONE);
    assert(bq25970_check_sw_faults(&sw, 0) == BQ25970_SW_FLT_NONE);
    sw.vbus_mv = 11500u; assert(bq25970_check_sw_faults(&sw, 1) == BQ25970_SW_FLT_NONE);
    sw.vbus_mv = 11501u; assert((bq25970_check_sw_faults(&sw, 1) & BQ25970_SW_FLT_BUS_OVP) != 0u);
    sw = adc; sw.ibus_ma = 3700u; assert(bq25970_check_sw_faults(&sw, 1) == BQ25970_SW_FLT_NONE);
    sw.ibus_ma = 3701u; assert((bq25970_check_sw_faults(&sw, 1) & BQ25970_SW_FLT_BUS_OCP) != 0u);
    sw = adc; sw.ibus_ma = 3400u; assert(bq25970_check_sw_faults(&sw, 0) == BQ25970_SW_FLT_NONE);
    sw.ibus_ma = 3401u; assert((bq25970_check_sw_faults(&sw, 0) & BQ25970_SW_FLT_BUS_OCP) != 0u);
    sw = adc; sw.tdie_dc = 849; assert(bq25970_check_sw_faults(&sw, 1) == BQ25970_SW_FLT_NONE);
    sw.tdie_dc = 850; assert((bq25970_check_sw_faults(&sw, 1) & BQ25970_SW_FLT_DIE_OTP) != 0u);
    sw = adc; sw.flt_flag = BQ25970_FLT_BAT_OVP; assert((bq25970_check_sw_faults(&sw, 1) & BQ25970_SW_FLT_HW_FLAG) != 0u);

    printf("PASS: test_bq25970_init_adc_and_faults\n");
}

static void test_usbpd_cuktech10_and_rdo(void)
{
    // Realistic Cuktech 10 Source_Capabilities:
    // PDO1: 5V/3A, PDO2: 9V/3A, PDO3: 12V/3A, PDO4: 15V/3A, PDO5: 20V/5A, PDO6: PPS 3.3-11V/5A
    uint32_t cuktech10_pdos[6] = {
        make_fixed_pdo(5000u, 3000u),
        make_fixed_pdo(9000u, 3000u),
        make_fixed_pdo(12000u, 3000u),
        make_fixed_pdo(15000u, 3000u),
        make_fixed_pdo(20000u, 5000u),
        make_pps_apdo(3300u, 11000u, 5000u)
    };

    struct usbpd_pps_cap pps;
    assert(usbpd_parse_source_caps(cuktech10_pdos, 6u, &pps) == USBPD_OK);
    assert(pps.valid == 1u);
    assert(pps.obj_pos == 6u);
    assert(pps.min_mv == 3300u);
    assert(pps.max_mv == 11000u);
    assert(pps.max_ma == 5000u);
    assert(pps.max_power_mw == 55000u);
    assert(pps.max_fixed_mv == 20000u);
    assert(pps.max_fixed_ma == 5000u);

    // Multi-PPS selection: must pick highest power covering 8.0V..10.5V
    uint32_t multi_pps[4] = {
        make_fixed_pdo(5000u, 3000u),
        make_pps_apdo(3300u, 11000u, 3000u), // 33W
        make_pps_apdo(5000u, 11000u, 6000u), // 66W -> winner!
        make_pps_apdo(3300u, 5900u, 5000u)   // does not cover 8.0V..10.5V
    };
    assert(usbpd_parse_source_caps(multi_pps, 4u, &pps) == USBPD_OK);
    assert(pps.obj_pos == 3u && pps.max_ma == 6000u && pps.max_power_mw == 66000u);

    // Fixed-only adapter -> USBPD_ERR_NO_PPS
    uint32_t fixed_only[2] = {
        make_fixed_pdo(5000u, 3000u),
        make_fixed_pdo(9000u, 2000u)
    };
    assert(usbpd_parse_source_caps(fixed_only, 2u, &pps) == USBPD_ERR_NO_PPS);
    assert(pps.valid == 0u);

    // PPS RDO encoding: obj_pos=6, 8640 mV (432 * 20mV), 5000 mA (100 * 50mA)
    uint32_t rdo = usbpd_build_pps_rdo(6u, 8640u, 5000u);
    assert(((rdo >> USBPD_RDO_OBJ_POS_SHIFT) & USBPD_RDO_OBJ_POS_MASK) == 6u);
    assert((rdo & USBPD_RDO_USB_COMM_CAPABLE) != 0u);
    assert((rdo & USBPD_RDO_NO_USB_SUSPEND) != 0u);
    assert((((rdo >> USBPD_RDO_PPS_VOLT_SHIFT) & USBPD_RDO_PPS_VOLT_MASK) * 20u) == 8640u);
    assert(((rdo & USBPD_RDO_PPS_CURR_MASK) * 50u) == 5000u);

    // Fixed RDO encoding for clean 5V/3A fallback on Taper/fault exit
    uint32_t fixed_rdo = usbpd_build_fixed_rdo(1u, 3000u, 3000u);
    assert(((fixed_rdo >> USBPD_RDO_OBJ_POS_SHIFT) & USBPD_RDO_OBJ_POS_MASK) == 1u);
    assert((fixed_rdo & USBPD_RDO_USB_COMM_CAPABLE) != 0u);
    assert((fixed_rdo & USBPD_RDO_NO_USB_SUSPEND) != 0u);
    assert((((fixed_rdo >> USBPD_RDO_FIXED_OP_SHIFT) & USBPD_RDO_FIXED_CURR_MASK) * 10u) == 3000u);
    assert(((fixed_rdo & USBPD_RDO_FIXED_CURR_MASK) * 10u) == 3000u);
    assert(usbpd_build_fixed_rdo(0u, 3000u, 3000u) == 0u);

    // Aligned k81 fdt-live.dts step-charge curve
    assert(enuma_pps_calc_target_ibat_ma(3300u, 0u, NULL) == 1000u);
    assert(enuma_pps_calc_target_ibat_ma(4199u, 0u, NULL) == 12400u);
    assert(enuma_pps_calc_target_ibat_ma(4200u, 0u, NULL) == 10800u);
    assert(enuma_pps_calc_target_ibat_ma(4349u, 0u, NULL) == 10800u);
    assert(enuma_pps_calc_target_ibat_ma(4350u, 0u, NULL) == 6720u);
    assert(enuma_pps_calc_target_ibat_ma(4399u, 0u, NULL) == 6720u);
    assert(enuma_pps_calc_target_ibat_ma(4400u, 0u, NULL) == 3000u);
    assert(enuma_pps_calc_target_ibat_ma(4450u, 0u, NULL) == 0u);

    printf("PASS: test_usbpd_cuktech10_and_rdo\n");
}

static void setup_dual_pump_env(struct mock_i2c_bus *bus,
                                struct bq25970_bus_ops *ops,
                                struct bq25970_dev *master,
                                struct bq25970_dev *slave,
                                struct enuma_pps_pm *pm,
                                struct enuma_pps_pm_input *in)
{
    memset(bus, 0, sizeof(*bus));
    bus->regs_master[BQ25970_REG_PART_INFO] = 0x10u;
    bus->regs_slave[BQ25970_REG_PART_INFO]  = 0x03u;

    ops->ctx = bus;
    ops->i2c_read_reg = mock_i2c_read;
    ops->i2c_write_reg = mock_i2c_write;
    ops->delay_ms = mock_delay_ms;

    assert(bq25970_init(master, ops, BQ25970_ADDR_MASTER, 1) == BQ25970_OK);
    assert(bq25970_init(slave, ops, BQ25970_ADDR_SLAVE, 0) == BQ25970_OK);
    assert(enuma_pps_pm_init(pm, master, slave) == USBPD_OK);

    // 66W PPS adapter (5-11V @ 6A) to exercise full 33W -> 60W+ dual-pump ramp
    uint32_t pdos[2] = {
        make_fixed_pdo(5000u, 3000u),
        make_pps_apdo(5000u, 11000u, 6000u)
    };
    memset(in, 0, sizeof(*in));
    assert(usbpd_parse_source_caps(pdos, 2u, &in->pps_cap) == USBPD_OK);
    in->pd_connected = 1u;
    in->vbat_mv = 3900u;
    in->vbatt_diff_mv = 20u;
    in->batt_temp_dc = 300; // 30.0 C
    in->soc_thermal_level = 0u;
}

static void drive_to_dual_pump(struct mock_i2c_bus *bus,
                               struct enuma_pps_pm *pm,
                               struct enuma_pps_pm_input *in,
                               struct enuma_pps_pm_output *out)
{
    // IDLE -> ENTRY (initial VBUS = 2*3900 + 200 = 8000 mV)
    mock_set_adc(bus->regs_master, 0u, 5000u, 5000u, 3900u, 3900u, 0u, 60u, 0u);
    mock_set_adc(bus->regs_slave,  0u, 5000u, 5000u, 3900u, 3900u, 0u, 60u, 0u);
    assert(enuma_pps_pm_step(pm, in, out) == USBPD_OK);
    assert(out->state == PPS_PM_ENTRY);
    assert(out->req_vbus_mv == 8000u);
    assert(out->master_en == 0u && out->slave_en == 0u);

    // ENTRY -> SINGLE_PUMP (adapter settles at 8000 mV)
    mock_set_adc(bus->regs_master, 200u, 8000u, 8000u, 3950u, 3900u, 400u, 64u, 0u);
    assert(enuma_pps_pm_step(pm, in, out) == USBPD_OK);
    assert(out->state == PPS_PM_SINGLE_PUMP);
    assert(out->master_en == 1u && out->slave_en == 0u);

    // SINGLE_PUMP ramps adaptively (+60 mV on large IBAT error) while IBUS < 2500 mA
    mock_set_adc(bus->regs_master, 2000u, 8000u, 8000u, 3950u, 3900u, 4000u, 70u, 0u);
    assert(enuma_pps_pm_step(pm, in, out) == USBPD_OK);
    assert(out->state == PPS_PM_SINGLE_PUMP);
    assert(out->req_vbus_mv == 8060u);

    // SINGLE_PUMP -> DUAL_PUMP once master IBUS >= 2500 mA
    mock_set_adc(bus->regs_master, 2800u, 8060u, 8060u, 3980u, 3900u, 5600u, 76u, 0u);
    assert(enuma_pps_pm_step(pm, in, out) == USBPD_OK);
    assert(out->state == PPS_PM_DUAL_PUMP);
    assert(out->master_en == 1u && out->slave_en == 1u);
}

static void test_pps_pm_full_lifecycle(void)
{
    struct mock_i2c_bus bus;
    struct bq25970_bus_ops ops;
    struct bq25970_dev master, slave;
    struct enuma_pps_pm pm;
    struct enuma_pps_pm_input in;
    struct enuma_pps_pm_output out;

    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);

    // Dual-pump 60W regulation: adaptive +40 mV when 500 < err <= 1500 mA
    mock_set_adc(bus.regs_master, 2800u, 8060u, 8060u, 4000u, 3950u, 5500u, 90u, 0u);
    mock_set_adc(bus.regs_slave,  2700u, 8060u, 8060u, 4000u, 3950u, 5300u, 88u, 0u);
    in.vbat_mv = 3950u;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert(out.state == PPS_PM_DUAL_PUMP);
    assert(out.req_vbus_mv == 8100u); // 10800 < 12000 (err=1200) -> +40 mV
    assert(out.rdo != 0u);

    // Reach taper voltage (4410 mV) -> slave turns off, enters PPS_PM_TAPER
    in.vbat_mv = 4410u;
    mock_set_adc(bus.regs_master, 1200u, 8960u, 8960u, 4410u, 4410u, 2400u, 80u, 0u);
    mock_set_adc(bus.regs_slave,  0u,    8960u, 8960u, 4410u, 4410u, 0u,    75u, 0u);
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert(out.state == PPS_PM_TAPER);
    assert(out.slave_en == 0u && out.master_en == 1u);

    // Taper tick with IBUS >= 300 mA -> stays in TAPER, steps VBUS down
    mock_set_adc(bus.regs_master, 600u, 8900u, 8900u, 4420u, 4420u, 1200u, 76u, 0u);
    in.vbat_mv = 4420u;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert(out.state == PPS_PM_TAPER);

    // Taper exit when IBUS < 300 mA -> master disables, returns cleanly to IDLE (PM8150B Buck)
    mock_set_adc(bus.regs_master, 250u, 8860u, 8860u, 4430u, 4430u, 500u, 72u, 0u);
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert(out.state == PPS_PM_IDLE);
    assert(out.master_en == 0u && out.slave_en == 0u);
    assert(out.req_vbus_mv == ENUMA_PPS_SAFE_VBUS_MV);

    printf("PASS: test_pps_pm_full_lifecycle\n");
}

static void assert_immediate_dual_shutdown(struct mock_i2c_bus *bus,
                                           const struct enuma_pps_pm_output *out,
                                           enum enuma_pps_pm_state expected_state,
                                           uint32_t expected_fault)
{
    assert(out->state == expected_state);
    assert(out->master_en == 0u);
    assert(out->slave_en == 0u);
    assert((out->fault_reason & expected_fault) != 0u);
    // Verify slave was disabled BEFORE master
    assert(bus->disable_order_len == 2u);
    assert(bus->disable_order[0] == BQ25970_ADDR_SLAVE);
    assert(bus->disable_order[1] == BQ25970_ADDR_MASTER);
}

static void test_pps_pm_safety_fault_exits(void)
{
    struct mock_i2c_bus bus;
    struct bq25970_bus_ops ops;
    struct bq25970_dev master, slave;
    struct enuma_pps_pm pm;
    struct enuma_pps_pm_input in;
    struct enuma_pps_pm_output out;

    // 1. Battery over-temp (46.0 C >= 45.0 C)
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    in.batt_temp_dc = 460;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_BATT_TEMP);

    // 2. Battery under-temp (9.0 C < 10.0 C)
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    in.batt_temp_dc = 90;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_BATT_TEMP);

    // 3. SoC thermal throttle (level = 2)
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    in.soc_thermal_level = 2u;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_SOC_THERMAL);

    // 4. Dual-cell voltage imbalance (> 150 mV)
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    in.vbatt_diff_mv = 155u;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_CELL_IMBALANCE);

    // 5. VBAT >= 4450 mV hard cutoff
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    in.vbat_mv = 4450u;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_TAPER, PPS_FAULT_VBAT_FULL);

    // 6. Die over-temperature (tdie >= 85.0 C -> raw 170)
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    mock_set_adc(bus.regs_slave, 2500u, 8020u, 8020u, 3980u, 3900u, 5000u, 170u, 0u);
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_DIE_TEMP);

    // 7. BQ25970 hardware FLT_FLAG (master or slave)
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    bus.regs_master[BQ25970_REG_FLT_FLAG] = BQ25970_FLT_BUS_OCP;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_HW_FLAG);

    // 8. Software Bus OVP (>11500 mV) & Software Bus OCP (slave >3400 mA)
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    mock_set_adc(bus.regs_master, 2800u, 11520u, 11520u, 3980u, 3900u, 5600u, 76u, 0u);
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_SW_OVP_OCP);

    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    mock_set_adc(bus.regs_slave, 3450u, 8020u, 8020u, 3980u, 3900u, 6900u, 76u, 0u);
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_SW_OVP_OCP);

    printf("PASS: test_pps_pm_safety_fault_exits\n");
}

static void test_pps_tier3_safety_gate(void)
{
    struct enuma_pps_gate_input base;
    memset(&base, 0, sizeof(base));
    base.ext_connected = 1u;
    base.pc_usb_host = 0u;
    base.pps_cap_valid = 1u;
    base.both_packs_ok = 1u;
    base.fg_fail_streak = 0u;
    base.soc_pct = 55u;
    base.min_temp_c = 24;
    base.max_temp_c = 30;
    base.max_volt_mv = 4050u;
    base.volt_diff_mv = 25u;
    base.thermal_active = 1u;
    base.thermal_level = 0u;
    base.thermal_chg_max_fcc_ma = 0u; // 0 = uncapped in EnumaThermalCore

    // Baseline all-clear passes
    assert(enuma_pps_check_safety_gate(&base) == 1);
    assert(enuma_pps_check_safety_gate(NULL) == 0);

    // Explicit >= 3000 mA thermal allowance passes; < 3000 mA fails
    struct enuma_pps_gate_input g = base;
    g.thermal_chg_max_fcc_ma = 3000u;
    assert(enuma_pps_check_safety_gate(&g) == 1);
    g.thermal_chg_max_fcc_ma = 2950u;
    assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base;
    g.thermal_level = 2u;
    assert(enuma_pps_check_safety_gate(&g) == 0);

    // NEVER activate on PC USB host (SDP/CDP) or unplugged or non-PPS adapter
    g = base; g.pc_usb_host = 1u;   assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.ext_connected = 0u; assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.pps_cap_valid = 0u; assert(enuma_pps_check_safety_gate(&g) == 0);

    // Both bq27z561 packs must be readable with fg_fail_streak == 0
    g = base; g.both_packs_ok = 0u; assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.fg_fail_streak = 1u; assert(enuma_pps_check_safety_gate(&g) == 0);

    // Entry SoC < 85%, active taper allowed up to charge_limit_pct (default 100%)
    g = base; g.soc_pct = 84u; g.pps_active = 0u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.soc_pct = 85u; g.pps_active = 0u; assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.soc_pct = 90u; g.pps_active = 1u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.soc_pct = 99u; g.pps_active = 1u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.soc_pct = 100u; g.pps_active = 1u; assert(enuma_pps_check_safety_gate(&g) == 0);

    // Optional charge_limit_pct = 80
    g = base; g.charge_limit_pct = 80u; g.soc_pct = 79u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.charge_limit_pct = 80u; g.soc_pct = 80u; assert(enuma_pps_check_safety_gate(&g) == 0);

    // Temperature window [10..42] C
    g = base; g.min_temp_c = 10; g.max_temp_c = 42; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.min_temp_c = 9;  g.max_temp_c = 25; assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.min_temp_c = 9;  g.max_temp_c = 9;  assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.max_temp_c = 43; assert(enuma_pps_check_safety_gate(&g) == 0);

    // Entry Voltage < 4400 mV; active taper allowed through 4450 mV; dual-cell imbalance < 150 mV
    g = base; g.max_volt_mv = 4399u; g.pps_active = 0u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.max_volt_mv = 4400u; g.pps_active = 0u; assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.max_volt_mv = 4450u; g.pps_active = 1u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.max_volt_mv = 4451u; g.pps_active = 1u; assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.volt_diff_mv = 149u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.volt_diff_mv = 150u; assert(enuma_pps_check_safety_gate(&g) == 0);

    printf("PASS: test_pps_tier3_safety_gate\n");
}

// Mock ms-level USB-PD 3.0 PHY for Gate 1 & Gate 2 tests
struct mock_pd_event {
    uint64_t deliver_at_ms;
    struct usbpd_rx_msg msg;
};

struct mock_pd_phy {
    uint64_t now_ms;
    uint32_t tx_get_src_cap_count;
    uint32_t tx_request_count;
    uint32_t last_tx_rdo;
    uint8_t  last_tx_msg_type;
    uint8_t  fail_next_tx;
    uint8_t  drop_first_n_get_src_cap;
    uint8_t  drop_next_accept;
    uint8_t  reject_next_rdo;
    uint8_t  hard_reset_on_next_rx;
    uint32_t src_cap_latency_ms;
    uint32_t accept_latency_ms;
    uint32_t ps_rdy_latency_ms;
    struct mock_pd_event queue[16];
    size_t q_head;
    size_t q_tail;
};

static void mock_pd_enqueue(struct mock_pd_phy *phy, uint64_t deliver_ms, const struct usbpd_rx_msg *msg)
{
    assert(phy->q_tail < 16u);
    phy->queue[phy->q_tail].deliver_at_ms = deliver_ms;
    phy->queue[phy->q_tail].msg = *msg;
    phy->q_tail++;
}

static int mock_pd_tx(void *ctx, uint8_t msg_type, const uint32_t *objs, uint8_t num_objs, uint8_t msg_id)
{
    (void)msg_id;
    struct mock_pd_phy *phy = (struct mock_pd_phy *)ctx;
    phy->last_tx_msg_type = msg_type;
    if (phy->fail_next_tx) {
        phy->fail_next_tx = 0u;
        return USBPD_ERR_IO;
    }

    if (num_objs == 0u && msg_type == USBPD_CTRL_GET_SRC_CAP) {
        phy->tx_get_src_cap_count++;
        if (phy->drop_first_n_get_src_cap > 0u) {
            phy->drop_first_n_get_src_cap--;
            return USBPD_OK;
        }
        struct usbpd_rx_msg caps;
        memset(&caps, 0, sizeof(caps));
        caps.msg_type = USBPD_DATA_SRC_CAPS;
        caps.num_objs = 2u;
        caps.objs[0] = make_fixed_pdo(5000u, 3000u);
        caps.objs[1] = make_pps_apdo(3300u, 11000u, 5000u);
        mock_pd_enqueue(phy, phy->now_ms + phy->src_cap_latency_ms, &caps);
        return USBPD_OK;
    }

    if (num_objs == 1u && msg_type == USBPD_DATA_REQUEST && objs != NULL) {
        phy->tx_request_count++;
        phy->last_tx_rdo = objs[0];
        if (phy->drop_next_accept) {
            phy->drop_next_accept = 0u;
            return USBPD_OK;
        }
        struct usbpd_rx_msg acc;
        memset(&acc, 0, sizeof(acc));
        acc.msg_type = phy->reject_next_rdo ? USBPD_CTRL_REJECT : USBPD_CTRL_ACCEPT;
        acc.num_objs = 0u;
        mock_pd_enqueue(phy, phy->now_ms + phy->accept_latency_ms, &acc);
        if (!phy->reject_next_rdo) {
            struct usbpd_rx_msg rdy;
            memset(&rdy, 0, sizeof(rdy));
            rdy.msg_type = USBPD_CTRL_PS_RDY;
            rdy.num_objs = 0u;
            mock_pd_enqueue(phy, phy->now_ms + phy->accept_latency_ms + phy->ps_rdy_latency_ms, &rdy);
        }
        phy->reject_next_rdo = 0u;
        return USBPD_OK;
    }
    return USBPD_OK;
}

static int mock_pd_rx_poll(void *ctx, struct usbpd_rx_msg *out)
{
    struct mock_pd_phy *phy = (struct mock_pd_phy *)ctx;
    if (phy->hard_reset_on_next_rx) {
        phy->hard_reset_on_next_rx = 0u;
        memset(out, 0, sizeof(*out));
        out->hard_reset = 1u;
        return 1;
    }
    if (phy->q_head < phy->q_tail && phy->now_ms >= phy->queue[phy->q_head].deliver_at_ms) {
        *out = phy->queue[phy->q_head++].msg;
        return 1;
    }
    return 0;
}

static uint64_t mock_pd_get_time_ms(void *ctx)
{
    return ((struct mock_pd_phy *)ctx)->now_ms;
}

static void mock_pd_sleep_ms(void *ctx, uint32_t ms)
{
    ((struct mock_pd_phy *)ctx)->now_ms += ms;
}

static void test_pdphy_pe_handshake_within_26ms(void)
{
    struct mock_pd_phy phy;
    memset(&phy, 0, sizeof(phy));
    phy.now_ms = 1000u;
    phy.src_cap_latency_ms = 8u;
    phy.accept_latency_ms = 6u;
    phy.ps_rdy_latency_ms = 45u;
    phy.drop_first_n_get_src_cap = 1u; // Force 1 retry within 26ms budget

    struct usbpd_phy_ops ops = {
        .ctx = &phy,
        .tx_msg = mock_pd_tx,
        .rx_poll = mock_pd_rx_poll,
        .get_time_ms = mock_pd_get_time_ms,
        .sleep_ms = mock_pd_sleep_ms
    };
    struct usbpd_pe pe;
    assert(usbpd_pe_init(&pe, &ops) == USBPD_OK);
    assert(pe.state == PD_PE_DISABLED);

    // 1. Discover Source_Capabilities (1 retry -> succeeds on attempt 2 in 8ms < 26ms)
    assert(usbpd_pe_discover_caps(&pe) == USBPD_OK);
    assert(phy.tx_get_src_cap_count == 2u);
    assert(pe.has_src_caps == 1u);
    assert(pe.pps_cap.valid == 1u && pe.pps_cap.obj_pos == 2u);

    // 2. Request PPS RDO -> Accept (6ms <= 26ms) -> PS_RDY (45ms <= 550ms) -> PD_PE_READY
    uint32_t pps_rdo = usbpd_build_pps_rdo(2u, 8200u, 3000u);
    uint64_t t0 = phy.now_ms;
    assert(usbpd_pe_request_rdo(&pe, pps_rdo) == USBPD_OK);
    assert((phy.now_ms - t0) == 51u);
    assert(pe.state == PD_PE_READY);
    assert(pe.in_pps_contract == 1u);
    assert(pe.active_rdo == pps_rdo);

    // 3. Reject handling -> USBPD_ERR_REJECT and clears in_pps_contract
    phy.reject_next_rdo = 1u;
    assert(usbpd_pe_request_rdo(&pe, pps_rdo) == USBPD_ERR_REJECT);
    assert(pe.in_pps_contract == 0u);
    assert(pe.state == PD_PE_DISABLED);

    // 4. Timeout (>26ms without Accept) -> USBPD_ERR_TIMEOUT
    phy.drop_next_accept = 1u;
    t0 = phy.now_ms;
    assert(usbpd_pe_request_rdo(&pe, pps_rdo) == USBPD_ERR_TIMEOUT);
    assert((phy.now_ms - t0) == USBPD_T_ACCEPT_WAIT_MS);

    // 5. Hard Reset received -> PD_PE_HARD_RESET_RCVD
    phy.hard_reset_on_next_rx = 1u;
    assert(usbpd_pe_request_rdo(&pe, pps_rdo) == USBPD_ERR_HARD_RESET);
    assert(pe.state == PD_PE_HARD_RESET_RCVD);

    printf("PASS: test_pdphy_pe_handshake_within_26ms\n");
}

static void test_pdphy_pe_pps_keepalive_8s(void)
{
    struct mock_pd_phy phy;
    memset(&phy, 0, sizeof(phy));
    phy.now_ms = 5000u;
    phy.src_cap_latency_ms = 5u;
    phy.accept_latency_ms = 5u;
    phy.ps_rdy_latency_ms = 20u;

    struct usbpd_phy_ops ops = {
        .ctx = &phy,
        .tx_msg = mock_pd_tx,
        .rx_poll = mock_pd_rx_poll,
        .get_time_ms = mock_pd_get_time_ms,
        .sleep_ms = mock_pd_sleep_ms
    };
    struct usbpd_pe pe;
    assert(usbpd_pe_init(&pe, &ops) == USBPD_OK);
    assert(usbpd_pe_discover_caps(&pe) == USBPD_OK);

    uint32_t pps_rdo = usbpd_build_pps_rdo(2u, 8600u, 4500u);
    assert(usbpd_pe_request_rdo(&pe, pps_rdo) == USBPD_OK);
    assert(pe.in_pps_contract == 1u);
    uint32_t tx_before = phy.tx_request_count;

    // At +7999 ms: no keepalive yet
    phy.now_ms = pe.last_rdo_tx_ms + 7999u;
    assert(usbpd_pe_service_keepalive(&pe, phy.now_ms) == USBPD_OK);
    assert(phy.tx_request_count == tx_before);
    assert(pe.keepalive_count == 0u);

    // At +8000 ms: MUST re-send identical active_rdo through full Request->Accept->PS_RDY
    phy.now_ms = pe.last_rdo_tx_ms + 8000u;
    assert(usbpd_pe_service_keepalive(&pe, phy.now_ms) == USBPD_OK);
    assert(phy.tx_request_count == tx_before + 1u);
    assert(phy.last_tx_rdo == pps_rdo);
    assert(pe.keepalive_count == 1u);
    assert(pe.state == PD_PE_READY);

    // Failed keepalive at next +8000 ms -> returns error & drops contract for immediate fault exit
    phy.now_ms = pe.last_rdo_tx_ms + 8000u;
    phy.drop_next_accept = 1u;
    assert(usbpd_pe_service_keepalive(&pe, phy.now_ms) == USBPD_ERR_TIMEOUT);
    assert(pe.in_pps_contract == 0u);

    printf("PASS: test_pdphy_pe_pps_keepalive_8s\n");
}

static void test_wdt_cadence_and_instant_buck_fallback(void)
{
    struct mock_i2c_bus bus;
    struct bq25970_bus_ops ops;
    struct bq25970_dev master, slave;
    struct enuma_pps_pm pm;
    struct enuma_pps_pm_input in;
    struct enuma_pps_pm_output out;

    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);

    // Simulate 250ms monitor thread running for 2 seconds (8 ticks):
    // both 5s WDTs must be petted at least once every <= 1000ms (8 pets in 2s).
    uint32_t m_pets_start = bus.wdt_pet_master;
    uint32_t s_pets_start = bus.wdt_pet_slave;
    mock_set_adc(bus.regs_master, 2800u, 8020u, 8020u, 3980u, 3900u, 5600u, 76u, 0u);
    mock_set_adc(bus.regs_slave,  2700u, 8020u, 8020u, 3980u, 3900u, 5400u, 74u, 0u);
    for (int tick = 0; tick < 8; ++tick) {
        assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
        assert(out.state == PPS_PM_DUAL_PUMP);
    }
    assert((bus.wdt_pet_master - m_pets_start) == 8u);
    assert((bus.wdt_pet_slave - s_pets_start) == 8u);

    // Inject SW Bus OVP (11600 mV) on master -> immediate slave-then-master disable + 5V Fixed PDO1 fallback
    bus.disable_order_len = 0u;
    mock_set_adc(bus.regs_master, 2800u, 11600u, 11600u, 3980u, 3900u, 5600u, 76u, 0u);
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert_immediate_dual_shutdown(&bus, &out, PPS_PM_FAULT_EXIT, PPS_FAULT_SW_OVP_OCP);
    assert(out.req_vbus_mv == ENUMA_PPS_SAFE_VBUS_MV);
    assert(out.req_ibus_ma == ENUMA_PPS_SAFE_IBUS_MA);

    // Verify 5V/3A Fixed PDO1 fallback handshake completes cleanly
    struct mock_pd_phy phy;
    memset(&phy, 0, sizeof(phy));
    phy.now_ms = 100u;
    phy.accept_latency_ms = 4u;
    phy.ps_rdy_latency_ms = 10u;
    struct usbpd_phy_ops pd_ops = {
        .ctx = &phy,
        .tx_msg = mock_pd_tx,
        .rx_poll = mock_pd_rx_poll,
        .get_time_ms = mock_pd_get_time_ms,
        .sleep_ms = mock_pd_sleep_ms
    };
    struct usbpd_pe pe;
    assert(usbpd_pe_init(&pe, &pd_ops) == USBPD_OK);
    uint32_t fixed_5v_rdo = usbpd_build_fixed_rdo(1u, 3000u, 3000u);
    assert(usbpd_pe_request_rdo(&pe, fixed_5v_rdo) == USBPD_OK);
    assert(pe.state == PD_PE_READY && pe.in_pps_contract == 0u);

    printf("PASS: test_wdt_cadence_and_instant_buck_fallback\n");
}

static void test_full_stop_100pct_and_optional_80pct(void)
{
    // 1. Default 100% full stop: stops at 100%, stays full at 99%, recharges at <= 98%
    uint8_t latched = 0u;
    assert(enuma_chg_update_full_latch(99u, 100u, &latched) == 0 && latched == 0u);
    assert(enuma_chg_update_full_latch(100u, 100u, &latched) == 1 && latched == 1u);
    assert(enuma_chg_update_full_latch(99u, 100u, &latched) == 1 && latched == 1u);
    assert(enuma_chg_update_full_latch(98u, 100u, &latched) == 0 && latched == 0u);

    // 2. Optional enuma-chg-limit=80: stops at 80%, stays full at 76%, recharges at <= 75%
    latched = 0u;
    assert(enuma_chg_update_full_latch(79u, 80u, &latched) == 0 && latched == 0u);
    assert(enuma_chg_update_full_latch(80u, 80u, &latched) == 1 && latched == 1u);
    assert(enuma_chg_update_full_latch(76u, 80u, &latched) == 1 && latched == 1u);
    assert(enuma_chg_update_full_latch(75u, 80u, &latched) == 0 && latched == 0u);

    printf("PASS: test_full_stop_100pct_and_optional_80pct\n");
}

static void test_pc_usb_zero_regression_guard(void)
{
    // USB CDC-ACM enumerated (state 4 or 5) ALWAYS detected as PC USB even if port advertises Rp 3.0A
    assert(enuma_is_pc_usb_host(4u, 1u, 0x01u, 1u) == 1);
    assert(enuma_is_pc_usb_host(5u, 0u, 0x00u, 1u) == 1);
    assert(enuma_is_pc_usb_host(4u, 1u, 0x08u, 1u) == 1);

    // BC1.2 SDP without Rp 3.0A -> PC USB
    assert(enuma_is_pc_usb_host(0u, 1u, 0x01u, 0u) == 1);

    // Pure charger / power bank (e.g. Cuktech 10) advertising Rp 3.0A with usb_st < 4 -> NOT PC USB
    assert(enuma_is_pc_usb_host(0u, 1u, 0x01u, 1u) == 0);
    assert(enuma_is_pc_usb_host(2u, 1u, 0x08u, 1u) == 0);

    // Safety gate strictly blocks PPS whenever pc_usb_host == 1
    struct enuma_pps_gate_input g;
    memset(&g, 0, sizeof(g));
    g.ext_connected = 1u;
    g.pc_usb_host = (uint8_t)enuma_is_pc_usb_host(4u, 1u, 0x01u, 1u);
    g.pps_cap_valid = 1u;
    g.both_packs_ok = 1u;
    g.soc_pct = 50u;
    g.min_temp_c = 25;
    g.max_temp_c = 28;
    g.max_volt_mv = 3950u;
    g.volt_diff_mv = 10u;
    assert(enuma_pps_check_safety_gate(&g) == 0);

    // Mid-session PC USB attach: reset PM disables slave-then-master cleanly and resets PE without Hard Reset
    struct mock_i2c_bus bus;
    struct bq25970_bus_ops ops;
    struct bq25970_dev master, slave;
    struct enuma_pps_pm pm;
    struct enuma_pps_pm_input in;
    struct enuma_pps_pm_output out;
    setup_dual_pump_env(&bus, &ops, &master, &slave, &pm, &in);
    drive_to_dual_pump(&bus, &pm, &in, &out);
    bus.disable_order_len = 0u;
    enuma_pps_pm_reset(&pm);
    assert(master.enabled == 0u && slave.enabled == 0u);
    assert(bus.disable_order_len == 2u);
    assert(bus.disable_order[0] == BQ25970_ADDR_SLAVE);
    assert(bus.disable_order[1] == BQ25970_ADDR_MASTER);

    printf("PASS: test_pc_usb_zero_regression_guard\n");
}

static void test_hotplug_pc_usb_to_cuktech10_transition(void)
{
    // Stage 1: Connected to PC USB (usb_st=5, SDP 0x01, Rp default) -> strictly PC USB (500mA, PPS blocked)
    uint32_t usb_st = 5u;
    assert(enuma_is_pc_usb_host(usb_st, 1u, 0x01u, 0u) == 1);

    struct enuma_pps_gate_input g;
    memset(&g, 0, sizeof(g));
    g.ext_connected = 1u;
    g.pc_usb_host = (uint8_t)enuma_is_pc_usb_host(usb_st, 1u, 0x01u, 0u);
    g.pps_cap_valid = 1u;
    g.both_packs_ok = 1u;
    g.soc_pct = 55u;
    g.min_temp_c = 26;
    g.max_temp_c = 30;
    g.max_volt_mv = 3950u;
    g.volt_diff_mv = 15u;
    assert(enuma_pps_check_safety_gate(&g) == 0);

    // Stage 2: Physical cable unplug -> DWC3 VBUS drop clears usb_st 5 -> 3 immediately
    usb_st = 3u;
    g.ext_connected = 0u;
    g.pc_usb_host = (uint8_t)enuma_is_pc_usb_host(usb_st, 0u, 0x00u, 0u);
    assert(g.pc_usb_host == 0u);
    assert(enuma_pps_check_safety_gate(&g) == 0);

    // Stage 3: Plug Cuktech 10 (no USB host enumeration -> usb_st stays 3; Type-C Rp 3.0A or DCP 0x08)
    // Even if APSD initially reports SDP (0x01) on Rp 3.0A, pc_usb_host MUST be 0 and PPS gate opens!
    g.ext_connected = 1u;
    g.pc_usb_host = (uint8_t)enuma_is_pc_usb_host(usb_st, 1u, 0x01u, 1u);
    assert(g.pc_usb_host == 0u);
    assert(enuma_pps_check_safety_gate(&g) == 1);

    // Stage 4: APSD_RERUN finishes with DCP (0x08) -> still NOT PC USB, PPS gate stays open
    g.pc_usb_host = (uint8_t)enuma_is_pc_usb_host(usb_st, 1u, 0x08u, 1u);
    assert(g.pc_usb_host == 0u);
    assert(enuma_pps_check_safety_gate(&g) == 1);

    // Stage 5: Unplug Cuktech 10 & replug PC USB -> DWC3 re-enumerates (usb_st=5) -> immediately locked back to PC USB
    usb_st = 5u;
    g.pc_usb_host = (uint8_t)enuma_is_pc_usb_host(usb_st, 1u, 0x01u, 1u);
    assert(g.pc_usb_host == 1u);
    assert(enuma_pps_check_safety_gate(&g) == 0);

    printf("PASS: test_hotplug_pc_usb_to_cuktech10_transition\n");
}

static void test_pc_usb_buck_icl_decoupling(void)
{
    uint32_t icl = 0u, fcc = 0u;

    // 1. PC USB (usb_st=5) + BC1.2 CDP (0x04) -> PPS strictly blocked, Buck ICL = 1500 mA / FCC = 2000 mA
    assert(enuma_is_pc_usb_host(5u, 1u, 0x04u, 0u) == 1);
    enuma_compute_pc_usb_buck_limits(1u, 0x04u, 0u, 0u, 0u, 0u, &icl, &fcc);
    assert(icl == 1500u && fcc == 2000u);

    // 2. PC USB (usb_st=5) + Type-C Rp 1.5A or Rp 3.0A -> PPS strictly blocked, Buck ICL = 1500 mA / FCC = 2000 mA
    assert(enuma_is_pc_usb_host(5u, 1u, 0x01u, 1u) == 1);
    enuma_compute_pc_usb_buck_limits(1u, 0x01u, 1u, 0u, 0u, 0u, &icl, &fcc);
    assert(icl == 1500u && fcc == 2000u);
    enuma_compute_pc_usb_buck_limits(1u, 0x01u, 0u, 1u, 0u, 0u, &icl, &fcc);
    assert(icl == 1500u && fcc == 2000u);

    // 3. PC USB (usb_st=5) + pure SDP (0x01) without boot-arg override -> default 500 mA / 1500 mA
    enuma_compute_pc_usb_buck_limits(1u, 0x01u, 0u, 0u, 0u, 0u, &icl, &fcc);
    assert(icl == 500u && fcc == 1500u);

    // 4. PC USB + pure SDP with explicit enuma-usb-pc-icl-ma=1500 (or >1500 clamped to 1500 mA)
    enuma_compute_pc_usb_buck_limits(1u, 0x01u, 0u, 0u, 1u, 1500u, &icl, &fcc);
    assert(icl == 1500u && fcc == 2000u);
    enuma_compute_pc_usb_buck_limits(1u, 0x01u, 0u, 0u, 1u, 3000u, &icl, &fcc);
    assert(icl == 1500u && fcc == 2000u);

    // 5. Verify PPS safety gate STILL strictly refuses PC USB + CDP
    struct enuma_pps_gate_input g;
    memset(&g, 0, sizeof(g));
    g.ext_connected = 1u;
    g.pc_usb_host = (uint8_t)enuma_is_pc_usb_host(5u, 1u, 0x04u, 1u);
    g.pps_cap_valid = 1u;
    g.both_packs_ok = 1u;
    g.soc_pct = 50u;
    g.min_temp_c = 25;
    g.max_temp_c = 28;
    g.max_volt_mv = 3950u;
    g.volt_diff_mv = 10u;
    assert(g.pc_usb_host == 1u);
    assert(enuma_pps_check_safety_gate(&g) == 0);

    printf("PASS: test_pc_usb_buck_icl_decoupling\n");
}

static void test_buck_4500mv_and_terminate_status(void)
{
    uint32_t fcc = 0u, fv = 0u;
    uint8_t en = 0u;

    // 1. Normal temperature (16..48 C): stock k81 DTS 4500 mV (PMIC_CHGR_FV_CFG = 90)
    fcc = 2500u;
    enuma_buck_apply_safety_guards(0u, 28, 25, 4450u, 20u, 0u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4500u && fcc == 2500u);
    assert(((fv - 3600u) / 10u) == 90u);

    // 1b. Boundary at 16 C and 48 C still gets 4500 mV; Buck FCC capped at 3000 mA
    fcc = 4000u;
    enuma_buck_apply_safety_guards(0u, 48, 16, 4200u, 10u, 0u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4500u && fcc == 3000u);

    // 2. Cold JEITA FV & FCC ranges (-10..0 C -> 4450 mV / 810 mA; 1..5 C -> 4450 mV / 1680 mA; 6..15 C -> 4450 mV)
    fcc = 3000u;
    enuma_buck_apply_safety_guards(0u, 0, -10, 4100u, 10u, 0u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4450u && fcc == 810u);
    fcc = 3000u;
    enuma_buck_apply_safety_guards(0u, 5, 1, 4100u, 10u, 0u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4450u && fcc == 1680u);
    fcc = 3000u;
    enuma_buck_apply_safety_guards(0u, 15, 6, 4100u, 10u, 0u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4450u && fcc == 3000u);

    // 3. Hot JEITA FV range (49..58 C -> 4100 mV) + thermal zone FCC cap
    fcc = 3000u;
    enuma_buck_apply_safety_guards(0u, 49, 30, 4000u, 10u, 1500u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4100u && fcc == 1500u);
    fcc = 3000u;
    enuma_buck_apply_safety_guards(0u, 58, 30, 4000u, 10u, 0u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4100u && fcc == 3000u);

    // 4. Tail taper threshold at >= 4480 mV & dual-cell imbalance > 150 mV -> FCC <= 1000 mA
    fcc = 2500u;
    enuma_buck_apply_safety_guards(0u, 28, 25, 4480u, 20u, 0u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4500u && fcc == 1000u);
    fcc = 2500u;
    enuma_buck_apply_safety_guards(0u, 28, 25, 4200u, 151u, 0u, &fcc, &fv, &en);
    assert(en == 1u && fv == 4500u && fcc == 1000u);

    // 5. Hard JEITA stop (> 58 C or < -10 C) or latched_full -> chg_en = 0, fcc = 0
    fcc = 2000u;
    enuma_buck_apply_safety_guards(0u, 59, 30, 4200u, 10u, 0u, &fcc, &fv, &en);
    assert(en == 0u && fcc == 0u);
    fcc = 2000u;
    enuma_buck_apply_safety_guards(0u, 10, -11, 4200u, 10u, 0u, &fcc, &fv, &en);
    assert(en == 0u && fcc == 0u);
    fcc = 2000u;
    enuma_buck_apply_safety_guards(1u, 25, 25, 4490u, 10u, 0u, &fcc, &fv, &en);
    assert(en == 0u && fcc == 0u);

    // 6. BQ25970 PPS cutoff invariant strictly unchanged at 4450 mV
    assert(ENUMA_PPS_VBAT_CUTOFF_MV == 4450u);

    // 7. TERMINATE (stage=5) at >= 98% and >= 4430 mV (or full_in=1 / 100%) -> FullyCharged=1, raw_charging=0.
    //    Below 4430 mV at 98-99% with full_in=0, report topping-off (full=0, raw_charging=1).
    uint8_t full = 0u, raw_chg = 0u;
    enuma_chg_resolve_status(1u, 0u, 1u, 0x05u, 1u, 0u, 4420u, 15, 98u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 1u);
    enuma_chg_resolve_status(1u, 0u, 1u, 0x05u, 1u, 0u, 4495u, 15, 98u, &full, &raw_chg);
    assert(full == 1u && raw_chg == 0u);
    enuma_chg_resolve_status(1u, 0u, 1u, 0x15u, 1u, 0u, 4500u, 0, 99u, &full, &raw_chg);
    assert(full == 1u && raw_chg == 0u);
    enuma_chg_resolve_status(1u, 1u, 1u, 0x15u, 1u, 0u, 4500u, 0, 99u, &full, &raw_chg);
    assert(full == 1u && raw_chg == 0u);
    enuma_chg_resolve_status(1u, 0u, 1u, 0x15u, 1u, 0u, 4500u, 0, 100u, &full, &raw_chg);
    assert(full == 1u && raw_chg == 0u);

    // 8. TERMINATE below 98% (e.g. thermal/abnormal stop at 85%) must NOT falsely report FullyCharged
    enuma_chg_resolve_status(1u, 0u, 1u, 0x05u, 1u, 0u, 4200u, 0, 85u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 0u);

    // 9. Active TAPER (stage=4) at 98% reports full=0, raw_charging=1
    enuma_chg_resolve_status(1u, 0u, 1u, 0x04u, 1u, 0u, 4460u, 120, 98u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 1u);

    // 10. Unplugged (ext=0) with stale TERMINATE bits never falsely sets full=1 from HW terminate
    enuma_chg_resolve_status(0u, 0u, 1u, 0x05u, 1u, 0u, 4480u, -300, 99u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 0u);

    printf("PASS: test_buck_4500mv_and_terminate_status\n");
}

static void test_terminate_auto_kick_recharge(void)
{
    // Stuck in TERMINATE (0x45) at 98%, vmax=4445mV < 4500-40=4460mV -> kick!
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x45u, 1u,
                                            98u, 4445u, 4500u, 10000u, 0u) == 1);

    // Cooldown: < 60s since last kick -> suppress; >= 60s -> allow again
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x45u, 1u,
                                            98u, 4445u, 4500u, 69999u, 10000u) == 0);
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x45u, 1u,
                                            98u, 4445u, 4500u, 70000u, 10000u) == 1);

    // Already near target FV (4460..4500mV) or 100% or latched_full -> never kick
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x45u, 1u,
                                            98u, 4460u, 4500u, 100000u, 0u) == 0);
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x45u, 1u,
                                            100u, 4400u, 4500u, 100000u, 0u) == 0);
    assert(enuma_buck_should_kick_terminate(1u, 1u, 1u, 1u, 0x45u, 1u,
                                            98u, 4400u, 4500u, 100000u, 0u) == 0);
    // At 99% SOC below 4430mV allow kick to finish charging to 100%; at >= 4430mV suppress to avoid flapping
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x45u, 1u,
                                            99u, 4400u, 4500u, 100000u, 0u) == 1);
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x45u, 1u,
                                            99u, 4430u, 4500u, 100000u, 0u) == 0);

    // Non-TERMINATE stage (TAPER=4), unplugged, unhealthy USBIN, or target_chg_en=0 -> never kick
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x44u, 1u,
                                            98u, 4400u, 4500u, 100000u, 0u) == 0);
    assert(enuma_buck_should_kick_terminate(0u, 1u, 0u, 1u, 0x45u, 1u,
                                            98u, 4400u, 4500u, 100000u, 0u) == 0);
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, 0x45u, 0u,
                                            98u, 4400u, 4500u, 100000u, 0u) == 0);
    assert(enuma_buck_should_kick_terminate(1u, 0u, 0u, 1u, 0x45u, 1u,
                                            98u, 4400u, 4500u, 100000u, 0u) == 0);

    printf("PASS: test_terminate_auto_kick_recharge\n");
}

static void test_99pct_terminate_stability_and_unplug(void)
{
    uint8_t full = 0u, raw_chg = 0u;
    uint8_t latched_full = 0u;
    /* 99% SOC, PM8150B in TERMINATE (0x45) >= 4430mV, healthy USBIN, 10 consecutive ticks: cleanly full=1, zero flapping */
    for (int t = 0; t < 10; ++t) {
        int fl = enuma_chg_update_full_latch(99u, 100u, &latched_full);
        assert(fl == 0 && latched_full == 0u);
        enuma_chg_resolve_status(1u, (uint8_t)fl, 1u, 0x45u, 1u, 0u,
                                 4450u, -69, 99u, &full, &raw_chg);
        assert(full == 1u && raw_chg == 0u);
        assert(enuma_buck_should_kick_terminate(1u, 1u, latched_full, 1u, 0x45u, 1u,
                                                99u, 4450u, 4500u,
                                                (uint64_t)(t + 1) * 10000u, 0u) == 0);
    }
    /* Immediate unplug (ext=0): drops cleanly to not-charging with latched_full=0 */
    enuma_chg_resolve_status(0u, latched_full, 1u, 0x45u, 0u, 0u,
                             4450u, -69, 99u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 0u);
    printf("PASS: test_99pct_terminate_stability_and_unplug\n");
}

static void test_99pct_inhibit_stage6_charging_status(void)
{
    uint8_t full = 0u, raw_chg = 0u;
    enuma_chg_resolve_status(1u, 0u, 1u, ENUMA_PMIC_CHGR_STAGE_INHIBIT, 1u, 0u,
                             4446u, 0, 99u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 1u);
    enuma_chg_resolve_status(1u, 0u, 1u, ENUMA_PMIC_CHGR_STAGE_INHIBIT, 1u, 0u,
                             4450u, 0, 100u, &full, &raw_chg);
    assert(full == 1u && raw_chg == 0u);
    printf("PASS: test_99pct_inhibit_stage6_charging_status\n");
}

static void test_trickle_stage0_all_voltages(void)
{
    uint8_t full = 0u, raw_chg = 0u;
    enuma_chg_resolve_status(1u, 0u, 1u, ENUMA_PMIC_CHGR_STAGE_TRICKLE, 1u, 0u,
                             4200u, 0, 80u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 1u);
    printf("PASS: test_trickle_stage0_all_voltages\n");
}

static void test_unplug_clears_full_latch_and_replug_at_99pct(void)
{
    uint8_t latched_full = 1u;
    uint8_t full = 0u, raw_chg = 0u;
    /* Unplugged (!ext) never reports FullyCharged=true even if caller passed full_in=1. */
    enuma_chg_resolve_status(0u, latched_full, 1u, ENUMA_PMIC_CHGR_STAGE_DISABLE, 0u, 0u,
                             4440u, -100, 99u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 0u);

    /* Simulate unplug clearing m_latchedFull then replug at 99% in INHIBIT=6. */
    latched_full = 0u;
    assert(enuma_chg_update_full_latch(99u, 100u, &latched_full) == 0);
    enuma_chg_resolve_status(1u, latched_full, 1u, ENUMA_PMIC_CHGR_STAGE_INHIBIT, 1u, 0u,
                             4440u, -50, 99u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 1u);
    printf("PASS: test_unplug_clears_full_latch_and_replug_at_99pct\n");
}

static void test_inhibit_auto_kick_below_99pct_and_suppressed_at_99pct(void)
{
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, ENUMA_PMIC_CHGR_STAGE_INHIBIT, 1u,
                                            98u, 4400u, 4500u, 100000u, 0u) == 1);
    /* Below 4430mV at 99%, kick is allowed so the pack can finish reaching 100%. */
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, ENUMA_PMIC_CHGR_STAGE_INHIBIT, 1u,
                                            99u, 4400u, 4500u, 100000u, 0u) == 1);
    /* At or above 4430mV at 99%, kick is suppressed to prevent oscillation. */
    assert(enuma_buck_should_kick_terminate(1u, 1u, 0u, 1u, ENUMA_PMIC_CHGR_STAGE_INHIBIT, 1u,
                                            99u, 4430u, 4500u, 100000u, 0u) == 0);
    printf("PASS: test_inhibit_auto_kick_below_99pct_and_suppressed_at_99pct\n");
}

static void test_continuous_ac_100_to_99_hysteresis_no_oscillation(void)
{
    uint8_t latched_full = 0u;
    uint8_t full = 0u, raw_chg = 0u;
    assert(enuma_chg_update_full_latch(100u, 100u, &latched_full) == 1);
    assert(latched_full == 1u);
    for (int t = 0; t < 5; ++t) {
        assert(enuma_chg_update_full_latch(99u, 100u, &latched_full) == 1);
        enuma_chg_resolve_status(1u, latched_full, 1u, ENUMA_PMIC_CHGR_STAGE_TERMINATE, 1u, 0u,
                                 4448u, 0, 99u, &full, &raw_chg);
        assert(full == 1u && raw_chg == 0u);
    }
    /* Dropping to 98% releases full latch and resumes charging cleanly. */
    assert(enuma_chg_update_full_latch(98u, 100u, &latched_full) == 0);
    enuma_chg_resolve_status(1u, latched_full, 1u, ENUMA_PMIC_CHGR_STAGE_FASTCHG, 1u, 0u,
                             4410u, 500, 98u, &full, &raw_chg);
    assert(full == 0u && raw_chg == 1u);
    printf("PASS: test_continuous_ac_100_to_99_hysteresis_no_oscillation\n");
}

static void test_bq25970_flt_stat_and_new_sw_limits(void)
{
    struct bq25970_adc adc;
    memset(&adc, 0, sizeof(adc));
    adc.vbus_mv = 9000u;
    adc.vac_mv = 9200u;
    adc.vbat_mv = 4100u;
    adc.ibat_ma = 4000;
    adc.ibus_ma = 2000u;
    adc.tdie_dc = 400;
    assert(bq25970_check_sw_faults(&adc, 1) == BQ25970_SW_FLT_NONE);

    adc.flt_stat = 0x04u;
    assert((bq25970_check_sw_faults(&adc, 1) & BQ25970_SW_FLT_HW_FLAG) != 0u);
    adc.flt_stat = 0u;

    adc.ac_ovp_stat = 1u;
    assert((bq25970_check_sw_faults(&adc, 1) & BQ25970_SW_FLT_AC_OVP) != 0u);
    adc.ac_ovp_stat = 0u;
    adc.vac_mv = 12001u;
    assert((bq25970_check_sw_faults(&adc, 1) & BQ25970_SW_FLT_AC_OVP) != 0u);
    adc.vac_mv = 9200u;

    adc.vbat_mv = 4501u;
    assert((bq25970_check_sw_faults(&adc, 1) & BQ25970_SW_FLT_VBAT_OVP) != 0u);
    adc.vbat_mv = 4100u;

    adc.ibat_ma = 7501;
    assert((bq25970_check_sw_faults(&adc, 1) & BQ25970_SW_FLT_IBAT_OCP) != 0u);
    printf("PASS: test_bq25970_flt_stat_and_new_sw_limits\n");
}

static void test_pps_apdo_9600mv_floor_and_9v_fixed(void)
{
    uint32_t pdos[3];
    /* PDO1: Fixed 5V/3A */
    pdos[0] = (0u << 30) | ((5000u / 50u) << 10) | (3000u / 10u);
    /* PDO2: Fixed 9V/3A */
    pdos[1] = (0u << 30) | ((9000u / 50u) << 10) | (3000u / 10u);
    /* PDO3: PPS APDO 3.3V-9.8V / 3.0A */
    pdos[2] = (3u << 30) | (0u << 28) | ((9800u / 100u) << 17) | ((3300u / 100u) << 8) | (3000u / 50u);

    struct usbpd_pps_cap cap;
    assert(usbpd_parse_source_caps(pdos, 3u, &cap) == USBPD_OK);
    assert(cap.valid == 1u && cap.obj_pos == 3u && cap.max_mv == 9800u);
    assert(cap.fixed_9v_obj_pos == 2u && cap.fixed_9v_ma == 3000u);

    uint32_t rdo5 = usbpd_pe_select_initial_rdo(&cap, 0);
    assert(((rdo5 >> USBPD_RDO_OBJ_POS_SHIFT) & 0x07u) == 1u);
    uint32_t rdo9 = usbpd_pe_select_initial_rdo(&cap, 1);
    assert(((rdo9 >> USBPD_RDO_OBJ_POS_SHIFT) & 0x07u) == 2u);
    printf("PASS: test_pps_apdo_9600mv_floor_and_9v_fixed\n");
}

static void test_qc3_slope_classification(void)
{
    assert(enuma_qc3_classify_slope(160) == ENUMA_QC_CLASS_QC3_PLUS);
    assert(enuma_qc3_classify_slope(-160) == ENUMA_QC_CLASS_QC3_PLUS);
    assert(enuma_qc3_classify_slope(1600) == ENUMA_QC_CLASS_QC3_0);
    assert(enuma_qc3_classify_slope(500) == ENUMA_QC_CLASS_UNKNOWN);
    printf("PASS: test_qc3_slope_classification\n");
}

static void test_pps_adaptive_step_sizes(void)
{
    assert(enuma_pps_adaptive_step_mv(2000u) == 60u);
    assert(enuma_pps_adaptive_step_mv(800u) == 40u);
    assert(enuma_pps_adaptive_step_mv(300u) == 20u);
    printf("PASS: test_pps_adaptive_step_sizes\n");
}

struct mock_rx_seq {
    struct usbpd_rx_msg msgs[4];
    int count;
    int idx;
    uint8_t last_tx_type;
    int tx_calls;
};

static int mock_rx_seq_tx(void *ctx, uint8_t msg_type, const uint32_t *objs, uint8_t num_objs, uint8_t msg_id)
{
    (void)objs;
    (void)num_objs;
    (void)msg_id;
    struct mock_rx_seq *s = (struct mock_rx_seq *)ctx;
    s->last_tx_type = msg_type;
    s->tx_calls++;
    return USBPD_OK;
}

static int mock_rx_seq_poll(void *ctx, struct usbpd_rx_msg *out)
{
    struct mock_rx_seq *s = (struct mock_rx_seq *)ctx;
    if (s->idx >= s->count) {
        return 0;
    }
    *out = s->msgs[s->idx++];
    return 1;
}

static uint64_t mock_rx_seq_time(void *ctx) { (void)ctx; return 100u; }
static void mock_rx_seq_sleep(void *ctx, uint32_t ms) { (void)ctx; (void)ms; }

static void test_pe_service_rx_xiaomi_uvdm_and_otp(void)
{
    struct mock_rx_seq seq;
    memset(&seq, 0, sizeof(seq));
    seq.count = 3;
    /* Get_Sink_Cap */
    seq.msgs[0].msg_type = USBPD_CTRL_GET_SINK_CAP;
    seq.msgs[0].num_objs = 0u;
    /* Xiaomi UVDM VERSION */
    seq.msgs[1].msg_type = USBPD_DATA_VENDOR_DEFINED;
    seq.msgs[1].num_objs = 2u;
    seq.msgs[1].objs[0] = (XIAOMI_USBPD_VID << 16) | XIAOMI_UVDM_CMD_VERSION;
    seq.msgs[1].objs[1] = 0x0001u;
    /* Xiaomi UVDM TEMP = 85 C (>= 80 C OTP) */
    seq.msgs[2].msg_type = USBPD_DATA_VENDOR_DEFINED;
    seq.msgs[2].num_objs = 2u;
    seq.msgs[2].objs[0] = (XIAOMI_USBPD_VID << 16) | XIAOMI_UVDM_CMD_TEMP;
    seq.msgs[2].objs[1] = 85u;

    struct usbpd_phy_ops ops = { &seq, mock_rx_seq_tx, mock_rx_seq_poll, mock_rx_seq_time, mock_rx_seq_sleep };
    struct usbpd_pe pe;
    assert(usbpd_pe_init(&pe, &ops) == USBPD_OK);
    pe.state = PD_PE_READY;

    assert(usbpd_pe_service_rx(&pe) == USBPD_OK);
    assert(seq.tx_calls == 1 && seq.last_tx_type == USBPD_DATA_SINK_CAPS);
    assert(pe.xiaomi_uvdm_ok == 1u);
    assert(pe.adapter_temp_c == 85 && pe.adapter_otp == 1u);
    printf("PASS: test_pe_service_rx_xiaomi_uvdm_and_otp\n");
}

static void test_pe_service_rx_soft_reset(void)
{
    struct mock_rx_seq seq;
    memset(&seq, 0, sizeof(seq));
    seq.count = 1;
    seq.msgs[0].msg_type = USBPD_CTRL_SOFT_RESET;
    seq.msgs[0].num_objs = 0u;
    seq.msgs[0].header = (1u << 6); /* PD 2.0 */

    struct usbpd_phy_ops ops = { &seq, mock_rx_seq_tx, mock_rx_seq_poll, mock_rx_seq_time, mock_rx_seq_sleep };
    struct usbpd_pe pe;
    assert(usbpd_pe_init(&pe, &ops) == USBPD_OK);
    pe.state = PD_PE_READY;
    pe.in_pps_contract = 1u;

    assert(usbpd_pe_service_rx(&pe) == USBPD_OK);
    assert(seq.last_tx_type == USBPD_CTRL_ACCEPT);
    assert(pe.state == PD_PE_DISABLED && pe.in_pps_contract == 0u && pe.spec_rev == 1u);
    printf("PASS: test_pe_service_rx_soft_reset\n");
}

static void test_pps_entry_timeout_and_low_vbat(void)
{
    struct mock_i2c_bus bus;
    memset(&bus, 0, sizeof(bus));
    struct bq25970_bus_ops ops = { &bus, mock_i2c_read, mock_i2c_write, mock_delay_ms };
    struct bq25970_dev master;
    assert(bq25970_init(&master, &ops, BQ25970_ADDR_MASTER, 1) == BQ25970_OK);

    struct enuma_pps_pm pm;
    assert(enuma_pps_pm_init(&pm, &master, NULL) == USBPD_OK);
    struct enuma_pps_pm_input in;
    memset(&in, 0, sizeof(in));
    in.pd_connected = 1u;
    in.vbat_mv = 3400u; /* below 3550 mV entry floor */
    in.batt_temp_dc = 280;
    in.pps_cap.valid = 1u;
    in.pps_cap.obj_pos = 5u;
    in.pps_cap.min_mv = 3300u;
    in.pps_cap.max_mv = 11000u;
    in.pps_cap.max_ma = 5000u;

    mock_set_adc(bus.regs_master, 0u, 5000u, 5000u, 3400u, 3400u, 0u, 60u, 0u);
    struct enuma_pps_pm_output out;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert(out.state == PPS_PM_IDLE);

    /* Now valid VBAT (3900mV) but stuck VBUS=5000mV -> timeout after 16 ticks */
    in.vbat_mv = 3900u;
    mock_set_adc(bus.regs_master, 0u, 5000u, 5000u, 3900u, 3900u, 0u, 60u, 0u);
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert(out.state == PPS_PM_ENTRY);
    for (int t = 0; t < 16; ++t) {
        assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    }
    assert(out.state == PPS_PM_FAULT_EXIT && (out.fault_reason & PPS_FAULT_ENTRY_TIMEOUT) != 0u);
    printf("PASS: test_pps_entry_timeout_and_low_vbat\n");
}

static void test_dual_pump_imbalance_and_light_load(void)
{
    struct mock_i2c_bus bus;
    memset(&bus, 0, sizeof(bus));
    struct bq25970_bus_ops ops = { &bus, mock_i2c_read, mock_i2c_write, mock_delay_ms };
    struct bq25970_dev master, slave;
    assert(bq25970_init(&master, &ops, BQ25970_ADDR_MASTER, 1) == BQ25970_OK);
    assert(bq25970_init(&slave, &ops, BQ25970_ADDR_SLAVE, 0) == BQ25970_OK);

    struct enuma_pps_pm pm;
    assert(enuma_pps_pm_init(&pm, &master, &slave) == USBPD_OK);
    struct enuma_pps_pm_input in;
    memset(&in, 0, sizeof(in));
    in.pd_connected = 1u;
    in.vbat_mv = 3900u;
    in.batt_temp_dc = 280;
    in.pps_cap.valid = 1u;
    in.pps_cap.obj_pos = 5u;
    in.pps_cap.min_mv = 3300u;
    in.pps_cap.max_mv = 11000u;
    in.pps_cap.max_ma = 5000u;

    /* Force dual-pump active state and test 3-tick >1000mA imbalance fault */
    pm.state = PPS_PM_DUAL_PUMP;
    master.enabled = 1u;
    slave.enabled = 1u;
    mock_set_adc(bus.regs_master, 3200u, 8100u, 8100u, 3900u, 3900u, 6400u, 70u, 0u);
    mock_set_adc(bus.regs_slave, 1500u, 8100u, 8100u, 3900u, 3900u, 3000u, 70u, 0u);
    struct enuma_pps_pm_output out;
    for (int t = 0; t < 3; ++t) {
        assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    }
    assert(out.state == PPS_PM_FAULT_EXIT && (out.fault_reason & PPS_FAULT_PUMP_IMBALANCE) != 0u);
    assert(out.master_en == 0u && out.slave_en == 0u);

    /* Light load < 1800 mA for 4 ticks -> graceful fallback to SINGLE_PUMP */
    enuma_pps_pm_reset(&pm);
    pm.state = PPS_PM_DUAL_PUMP;
    master.enabled = 1u;
    slave.enabled = 1u;
    mock_set_adc(bus.regs_master, 800u, 8100u, 8100u, 3900u, 3900u, 1600u, 70u, 0u);
    mock_set_adc(bus.regs_slave, 800u, 8100u, 8100u, 3900u, 3900u, 1600u, 70u, 0u);
    for (int t = 0; t < 4; ++t) {
        assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    }
    assert(out.state == PPS_PM_SINGLE_PUMP && out.master_en == 1u && out.slave_en == 0u);
    printf("PASS: test_dual_pump_imbalance_and_light_load\n");
}

static void test_pps_disable_pumps_checked_retry(void)
{
    struct mock_i2c_bus bus;
    memset(&bus, 0, sizeof(bus));
    struct bq25970_bus_ops ops = {
        .ctx = &bus,
        .i2c_read_reg = mock_i2c_read,
        .i2c_write_reg = mock_i2c_write,
        .delay_ms = NULL,
    };
    struct bq25970_dev master, slave;
    assert(bq25970_init(&master, &ops, BQ25970_ADDR_MASTER, 1) == BQ25970_OK);
    assert(bq25970_init(&slave, &ops, BQ25970_ADDR_SLAVE, 0) == BQ25970_OK);
    master.enabled = 1u;
    slave.enabled = 1u;

    /* 1. Transient I2C failure on slave: checked helper returns error and does not silently clear slave.enabled */
    bus.fail_addr = BQ25970_ADDR_SLAVE;
    assert(enuma_pps_disable_pumps_checked(&slave, 1, &master, 1, 2u) != BQ25970_OK);
    assert(master.enabled == 0u);

    /* 2. Recovery once I2C clears: both pumps disable cleanly */
    bus.fail_addr = 0u;
    bus.disable_order_len = 0u;
    master.enabled = 1u;
    slave.enabled = 1u;
    bus.regs_master[BQ25970_REG_CHG_CTRL2] = BQ25970_CHG_CTRL2_CHG_EN;
    bus.regs_slave[BQ25970_REG_CHG_CTRL2] = BQ25970_CHG_CTRL2_CHG_EN;
    assert(enuma_pps_disable_pumps_checked(&slave, 1, &master, 1, 2u) == BQ25970_OK);
    assert(slave.enabled == 0u && master.enabled == 0u);
    assert(bus.disable_order_len == 2u);
    assert(bus.disable_order[0] == BQ25970_ADDR_SLAVE);
    assert(bus.disable_order[1] == BQ25970_ADDR_MASTER);
    printf("PASS: test_pps_disable_pumps_checked_retry\n");
}

static uint64_t s_pd20_now_ms = 0u;
static int s_pd20_tx_calls = 0;
static int s_pd20_rx_stage = 0;

static uint64_t pd20_time_ms(void *ctx) { (void)ctx; return s_pd20_now_ms; }
static void pd20_sleep_ms(void *ctx, uint32_t ms) { (void)ctx; s_pd20_now_ms += ms; }

static int pd20_tx_discard_on_collision(void *ctx, uint8_t msg_type, const uint32_t *objs, uint8_t num_objs, uint8_t msg_id)
{
    (void)ctx; (void)msg_type; (void)objs; (void)num_objs; (void)msg_id;
    s_pd20_tx_calls++;
    /* Simulate msg-tx-discarded because charger sent unsolicited Source_Capabilities simultaneously. */
    s_pd20_rx_stage = 1;
    return USBPD_ERR_IO;
}

static int pd20_rx_poll(void *ctx, struct usbpd_rx_msg *out)
{
    (void)ctx;
    if (s_pd20_rx_stage == 1) {
        s_pd20_rx_stage = 2;
        out->hard_reset = 0u;
        out->msg_type = USBPD_DATA_SRC_CAPS;
        out->num_objs = 2u;
        out->header = (uint16_t)((2u << 12) | (2u << 6) | USBPD_DATA_SRC_CAPS);
        /* Fixed 5V / 3A PDO + PPS APDO 3.3-11V / 3A */
        out->objs[0] = (0u << 30) | ((5000u / 50u) << 10) | (3000u / 10u);
        out->objs[1] = (3u << 30) | (0u << 28) | ((11000u / 100u) << 17) |
                       ((3300u / 100u) << 8) | (3000u / 50u);
        return 1;
    }
    return 0;
}

static int pd20_rx_unsolicited(void *ctx, struct usbpd_rx_msg *out)
{
    (void)ctx;
    if (s_pd20_now_ms >= 80u && s_pd20_rx_stage == 0) {
        s_pd20_rx_stage = 1;
        out->hard_reset = 0u;
        out->msg_type = USBPD_DATA_SRC_CAPS;
        out->num_objs = 1u;
        out->header = (uint16_t)((1u << 12) | (1u << 6) | USBPD_DATA_SRC_CAPS);
        out->objs[0] = (0u << 30) | ((5000u / 50u) << 10) | (3000u / 10u);
        return 1;
    }
    return 0;
}

static void test_pm8150b_irq_bits_and_passive_discovery(void)
{
    /* #20: Exact PM8150B qcom,usb-pdphy@1700 hardware IRQ bit layout (fdt-live.dts:4733-4734). */
    assert(PMIC_PDPHY_INT_SIG_TX_BIT == 0x01u);
    assert(PMIC_PDPHY_INT_SIG_RX_BIT == 0x02u);
    assert(PMIC_PDPHY_INT_MSG_TX_BIT == 0x04u);
    assert(PMIC_PDPHY_INT_MSG_RX_BIT == 0x08u);
    assert(PMIC_PDPHY_INT_MSG_TX_FAIL == 0x10u);
    assert(PMIC_PDPHY_INT_MSG_TX_DISCARD == 0x20u);
    assert(PMIC_PDPHY_INT_MSG_RX_DISCARD == 0x40u);
    assert(PMIC_PDPHY_INT_MASK_ALL == 0x7Fu);

    /* PD 2.0 MSG_CONFIG must be 0x01 (NOT 0x00 from broken '& 0x02' mask). */
    assert(pm8150b_pdphy_msg_config(1u) == 0x01u);
    assert(pm8150b_pdphy_msg_config(2u) == 0x02u);
    assert(pm8150b_pdphy_msg_config(0xFFu) == 0x03u);

    /* Passive wait captures unsolicited Fixed-only PD 2.0 Source_Capabilities with ZERO TX packets. */
    s_pd20_now_ms = 0u;
    s_pd20_tx_calls = 0;
    s_pd20_rx_stage = 0;
    struct usbpd_phy_ops ops_passive = {
        .ctx = NULL,
        .tx_msg = pd20_tx_discard_on_collision,
        .rx_poll = pd20_rx_unsolicited,
        .get_time_ms = pd20_time_ms,
        .sleep_ms = pd20_sleep_ms,
    };
    struct usbpd_pe pe;
    assert(usbpd_pe_init(&pe, &ops_passive) == USBPD_OK);
    assert(usbpd_pe_discover_caps(&pe) == USBPD_ERR_NO_PPS);
    assert(s_pd20_tx_calls == 0);
    assert(pe.has_src_caps == 1u);
    assert(pe.state == PD_PE_READY);
    assert(pe.spec_rev == 1u); /* Synced from PD 2.0 Source_Capabilities header */

    /* TX-discarded (collision) recovers by polling incoming Source_Capabilities in RX FIFO. */
    s_pd20_now_ms = 0u;
    s_pd20_tx_calls = 0;
    s_pd20_rx_stage = 0;
    struct usbpd_phy_ops ops_collision = {
        .ctx = NULL,
        .tx_msg = pd20_tx_discard_on_collision,
        .rx_poll = pd20_rx_poll,
        .get_time_ms = pd20_time_ms,
        .sleep_ms = pd20_sleep_ms,
    };
    assert(usbpd_pe_init(&pe, &ops_collision) == USBPD_OK);
    assert(usbpd_pe_discover_caps(&pe) == USBPD_OK);
    assert(s_pd20_tx_calls == 1);
    assert(pe.has_src_caps == 1u);
    assert(pe.state == PD_PE_READY);

    printf("PASS: test_pm8150b_irq_bits_and_passive_discovery\n");
}

static void test_pd_9v_requires_adapter_allow_else_5v_fallback(void)
{
    struct usbpd_pps_cap cap;
    memset(&cap, 0, sizeof(cap));
    cap.fixed_9v_obj_pos = 2u;
    cap.fixed_9v_ma = 2000u;

    /* When SMB5 USBIN_ADAPTER_ALLOW=5V_TO_9V write+readback succeeded, 9V Fixed RDO is allowed. */
    uint32_t rdo_9v = usbpd_pe_select_initial_rdo_checked(&cap, 1, 1);
    assert(((rdo_9v >> USBPD_RDO_OBJ_POS_SHIFT) & USBPD_RDO_OBJ_POS_MASK) == 2u);

    /* When SMB5 USBIN_ADAPTER_ALLOW failed readback, MUST safely fall back to 5V PDO1 Fixed RDO. */
    uint32_t rdo_fb = usbpd_pe_select_initial_rdo_checked(&cap, 1, 0);
    assert(((rdo_fb >> USBPD_RDO_OBJ_POS_SHIFT) & USBPD_RDO_OBJ_POS_MASK) == 1u);

    /* When 9V is disallowed by SOC/latch policy, MUST select 5V PDO1 even if HW allow succeeded. */
    uint32_t rdo_5v = usbpd_pe_select_initial_rdo_checked(&cap, 0, 1);
    assert(((rdo_5v >> USBPD_RDO_OBJ_POS_SHIFT) & USBPD_RDO_OBJ_POS_MASK) == 1u);
    printf("PASS: test_pd_9v_requires_adapter_allow_else_5v_fallback\n");
}

static void test_smb5_adapter_allow_decoupled_from_hvdcp_auto(void)
{
    /* Adapter allow is ALWAYS configured on external attach, never gated by PD discovery. */
    assert(enuma_smb5_should_config_adapter_allow(0u) == 0);
    assert(enuma_smb5_should_config_adapter_allow(1u) == 1);

    /* HVDCP_AUTO is strictly deferred/disabled during PC USB, PD discovery, pending discovery, and PD contract. */
    assert(enuma_smb5_should_enable_hvdcp(1u, 0u, 0u, 0u) == 0);
    assert(enuma_smb5_should_enable_hvdcp(0u, 1u, 0u, 0u) == 0);
    assert(enuma_smb5_should_enable_hvdcp(0u, 1u, 1u, 0u) == 0);
    assert(enuma_smb5_should_enable_hvdcp(0u, 0u, 1u, 0u) == 0);
    assert(enuma_smb5_should_enable_hvdcp(0u, 0u, 0u, 1u) == 0);
    assert(enuma_smb5_should_enable_hvdcp(0u, 0u, 0u, 0u) == 1);
    printf("PASS: test_smb5_adapter_allow_decoupled_from_hvdcp_auto\n");
}

static void test_pd_9v_safe_icl_prevents_ocp(void)
{
    assert(enuma_pd_9v_safe_icl_ma(0u) == 1500u);
    assert(enuma_pd_9v_safe_icl_ma(2000u) == 1900u);
    assert(enuma_pd_9v_safe_icl_ma(2220u) == 2000u);
    assert(enuma_pd_9v_safe_icl_ma(3000u) == 2000u);
    assert(enuma_pd_9v_safe_icl_ma(1000u) == 1000u);
    printf("PASS: test_pd_9v_safe_icl_prevents_ocp\n");
}

static void test_fast_replug_resets_pd_and_protects_pc_usb(void)
{
    struct enuma_pd_replug_fsm fsm;
    enuma_pd_replug_init(&fsm);

    /* Initial attach on wall charger. */
    assert(enuma_pd_replug_step(&fsm, 1u, 1u, 0u, 1u) == ENUMA_REPLUG_ACT_PLUG);
    assert(enuma_pd_replug_step(&fsm, 1u, 1u, 0u, 1u) == ENUMA_REPLUG_ACT_NONE);

    /* Wall charger <3s quick unplug: 1 clean detached tick immediately emits UNPLUG. */
    assert(enuma_pd_replug_step(&fsm, 0u, 0u, 0u, 1u) == ENUMA_REPLUG_ACT_UNPLUG);
    /* Immediate replug emits PLUG so discover_done & HVDCP reset cleanly. */
    assert(enuma_pd_replug_step(&fsm, 1u, 1u, 0u, 1u) == ENUMA_REPLUG_ACT_PLUG);

    /* SPMI read glitch must NOT trigger false unplug. */
    assert(enuma_pd_replug_step(&fsm, 0u, 0u, 0u, 0u) == ENUMA_REPLUG_ACT_NONE);

    /* PC USB keeps 2-tick debounce to protect COM4 from single-tick brownouts. */
    assert(enuma_pd_replug_step(&fsm, 0u, 0u, 1u, 1u) == ENUMA_REPLUG_ACT_NONE);
    assert(enuma_pd_replug_step(&fsm, 0u, 0u, 1u, 1u) == ENUMA_REPLUG_ACT_UNPLUG);
    printf("PASS: test_fast_replug_resets_pd_and_protects_pc_usb\n");
}

static void test_pd_9v_hard_reset_loop_backoff(void)
{
    /* Verify continuous 5V_TO_9V register value (0x08, never 12V) per Qualcomm smb5-reg.h. */
    assert(ENUMA_SMB5_ALLOW_5V_TO_9V == 0x08u);
    assert(USBPD_T_ACCEPT_WAIT_MS == 60u);

    /* First attempt allows 9V when not full, SOC < 90%, and 9V PDO exists. */
    assert(enuma_pd_should_allow_9v(0u, 74u, 2u, 0u) == 1);
    /* After 1 Hard Reset / brownout / failure, immediately fall back to 5V/3A (15W) steady charge. */
    assert(enuma_pd_should_allow_9v(0u, 74u, 2u, 1u) == 0);
    assert(enuma_pd_should_allow_9v(0u, 74u, 2u, 3u) == 0);
    /* Also disallowed when latched full, SOC >= 90%, or no 9V PDO. */
    assert(enuma_pd_should_allow_9v(1u, 74u, 2u, 0u) == 0);
    assert(enuma_pd_should_allow_9v(0u, 90u, 2u, 0u) == 0);
    assert(enuma_pd_should_allow_9v(0u, 74u, 0u, 0u) == 0);
    /* Circuit-breaker guard blocks ErrorRecovery drop/replug from re-opening PDPHY after RDO failure. */
    assert(enuma_pd_should_restart_on_plug(0u) == 1);
    assert(enuma_pd_should_restart_on_plug(1u) == 0);
    /* Only unplug within <= 1500 ms of a 9V request counts as brownout; normal unplug after 1.5s does not. */
    assert(enuma_pd_is_9v_brownout_unplug(0u, 500u) == 0);
    assert(enuma_pd_is_9v_brownout_unplug(1000u, 1000u) == 1);
    assert(enuma_pd_is_9v_brownout_unplug(1000u, 1500u) == 1);
    assert(enuma_pd_is_9v_brownout_unplug(1000u, 2500u) == 1);
    assert(enuma_pd_is_9v_brownout_unplug(1000u, 2501u) == 0);
    assert(enuma_pd_is_9v_brownout_unplug(1000u, 4000u) == 0);
    assert(enuma_pd_is_9v_brownout_unplug(2000u, 1000u) == 0);
    /* Never rerun D+/D- APSD while PDPHY is enabled or PD discovery is pending. */
    assert(enuma_smb5_should_rerun_apsd(0u, 0u, 0u, 0u, 0u) == 1);
    assert(enuma_smb5_should_rerun_apsd(4u, 0u, 0u, 0u, 0u) == 0);
    assert(enuma_smb5_should_rerun_apsd(0u, 1u, 0u, 0u, 0u) == 0);
    assert(enuma_smb5_should_rerun_apsd(0u, 0u, 1u, 0u, 0u) == 0);
    assert(enuma_smb5_should_rerun_apsd(0u, 0u, 0u, 1u, 0u) == 0);
    assert(enuma_smb5_should_rerun_apsd(0u, 0u, 0u, 0u, 1u) == 0);
    /* Upstream alignment #1/#2: RX_BUFFER_TOKEN busy & SOP frame type checks. */
    assert(pm8150b_pdphy_rx_token_busy(0x00u) == 0);
    assert(pm8150b_pdphy_rx_token_busy(0x02u) == 0);
    assert(pm8150b_pdphy_rx_token_busy(0x01u) == 1);
    assert(pm8150b_pdphy_rx_token_busy(0xFFu) == 1);
    assert(pm8150b_pdphy_rx_is_sop(0x00u) == 1);
    assert(pm8150b_pdphy_rx_is_sop(0xF8u) == 1);
    assert(pm8150b_pdphy_rx_is_sop(0x01u) == 0);
    assert(pm8150b_pdphy_rx_is_sop(0x02u) == 0);
    assert(pm8150b_pdphy_rx_is_sop(0x05u) == 0);
    printf("PASS: test_pd_9v_hard_reset_loop_backoff\n");
}

static void hex_to_bytes(uint8_t *out, const char *hex, size_t nbytes)
{
    for (size_t i = 0u; i < nbytes; ++i) {
        unsigned hi = (hex[2u * i] <= '9') ? (unsigned)(hex[2u * i] - '0')
                                           : (unsigned)(hex[2u * i] - 'a' + 10);
        unsigned lo = (hex[2u * i + 1u] <= '9') ? (unsigned)(hex[2u * i + 1u] - '0')
                                                : (unsigned)(hex[2u * i + 1u] - 'a' + 10);
        out[i] = (uint8_t)((hi << 4) | lo);
    }
}

static void test_sha256_and_hmac_rfc4231(void)
{
    uint8_t digest[32];
    uint8_t exp[32];

    /* SHA-256("") */
    enuma_sha256((const uint8_t *)"", 0u, digest);
    hex_to_bytes(exp, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", 32u);
    assert(memcmp(digest, exp, 32u) == 0);

    /* SHA-256("abc") */
    enuma_sha256((const uint8_t *)"abc", 3u, digest);
    hex_to_bytes(exp, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 32u);
    assert(memcmp(digest, exp, 32u) == 0);

    /* RFC 4231 Test Case 1 */
    uint8_t key1[20];
    memset(key1, 0x0bu, sizeof(key1));
    enuma_hmac_sha256(key1, sizeof(key1), (const uint8_t *)"Hi There", 8u, digest);
    hex_to_bytes(exp, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", 32u);
    assert(memcmp(digest, exp, 32u) == 0);

    /* RFC 4231 Test Case 2 (key = "Jefe") */
    enuma_hmac_sha256((const uint8_t *)"Jefe", 4u,
                      (const uint8_t *)"what do ya want for nothing?", 28u, digest);
    hex_to_bytes(exp, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", 32u);
    assert(memcmp(digest, exp, 32u) == 0);

    printf("PASS: test_sha256_and_hmac_rfc4231\n");
}

struct mock_uvdm_phy {
    uint64_t now_ms;
    uint32_t adapter_id;
    uint8_t  seed_idx;
    uint8_t  bad_digest;
    uint8_t  drop_all;
    uint8_t  send_hard_reset;
    uint8_t  reverse_ok;
    uint8_t  challenge[16];
    struct usbpd_rx_msg pending;
    uint8_t  has_pending;
};

static int mock_uvdm_tx(void *ctx, uint8_t msg_type, const uint32_t *objs, uint8_t num_objs, uint8_t msg_id)
{
    (void)msg_id;
    struct mock_uvdm_phy *m = (struct mock_uvdm_phy *)ctx;
    if (m->send_hard_reset) {
        return USBPD_ERR_HARD_RESET;
    }
    if (m->drop_all || msg_type != USBPD_DATA_VENDOR_DEFINED || num_objs < 1u) {
        return USBPD_OK;
    }
    uint32_t hdr = objs[0];
    uint8_t cmd = (uint8_t)(hdr & 0xFFu);
    memset(&m->pending, 0, sizeof(m->pending));
    m->pending.msg_type = USBPD_DATA_VENDOR_DEFINED;
    m->pending.objs[0] = ((uint32_t)XIAOMI_USBPD_VID << 16) | cmd;

    if (cmd == XIAOMI_UVDM_CMD_VERSION) {
        m->pending.num_objs = 2u;
        m->pending.objs[1] = m->adapter_id;
        m->has_pending = 1u;
    } else if (cmd == XIAOMI_UVDM_CMD_SESSION_SEED) {
        m->pending.num_objs = 1u;
        m->has_pending = 1u;
    } else if (cmd == XIAOMI_UVDM_CMD_AUTH && num_objs >= 5u) {
        uint8_t wire[16], chal[16];
        for (unsigned i = 0u; i < 4u; ++i) {
            uint32_t w = objs[1u + i];
            wire[i * 4u + 0u] = (uint8_t)(w & 0xFFu);
            wire[i * 4u + 1u] = (uint8_t)((w >> 8) & 0xFFu);
            wire[i * 4u + 2u] = (uint8_t)((w >> 16) & 0xFFu);
            wire[i * 4u + 3u] = (uint8_t)((w >> 24) & 0xFFu);
        }
        enuma_xiaomi_vdm_words(chal, wire);
        memcpy(m->challenge, chal, 16u);

        static const char *const k0_hex =
            "5c4d4179da1501ed11747492e26083d96b8fbc73c82e7bdf5d3255c2a036a1dc";
        uint8_t key[32], msg[20], hmac[32], resp_wire[16];
        hex_to_bytes(key, k0_hex, 32u);
        memcpy(msg, chal, 16u);
        msg[16] = (uint8_t)(m->adapter_id >> 24);
        msg[17] = (uint8_t)(m->adapter_id >> 16);
        msg[18] = (uint8_t)(m->adapter_id >> 8);
        msg[19] = (uint8_t)(m->adapter_id);
        enuma_hmac_sha256(key, 32u, msg, 20u, hmac);
        if (m->bad_digest) {
            hmac[0] ^= 0x55u;
        }
        enuma_xiaomi_vdm_words(resp_wire, hmac);
        m->pending.num_objs = 5u;
        for (unsigned i = 0u; i < 4u; ++i) {
            m->pending.objs[1u + i] =
                (uint32_t)resp_wire[i * 4u + 0u] |
                ((uint32_t)resp_wire[i * 4u + 1u] << 8) |
                ((uint32_t)resp_wire[i * 4u + 2u] << 16) |
                ((uint32_t)resp_wire[i * 4u + 3u] << 24);
        }
        m->has_pending = 1u;
    } else if (cmd == XIAOMI_UVDM_CMD_REVERSE_AUTH && num_objs >= 5u) {
        m->reverse_ok = 1u;
        m->pending.num_objs = 1u;
        m->has_pending = 1u;
    }
    return USBPD_OK;
}

static int mock_uvdm_rx(void *ctx, struct usbpd_rx_msg *out)
{
    struct mock_uvdm_phy *m = (struct mock_uvdm_phy *)ctx;
    if (!m->has_pending) {
        return 0;
    }
    *out = m->pending;
    m->has_pending = 0u;
    return 1;
}

static uint64_t mock_uvdm_time(void *ctx)
{
    return ((struct mock_uvdm_phy *)ctx)->now_ms;
}

static void mock_uvdm_sleep(void *ctx, uint32_t ms)
{
    ((struct mock_uvdm_phy *)ctx)->now_ms += ms;
}

static void test_xiaomi_uvdm_auth_lifecycle(void)
{
    struct mock_uvdm_phy phy;
    memset(&phy, 0, sizeof(phy));
    phy.adapter_id = 0x27170067u;
    struct usbpd_phy_ops ops = {
        &phy, mock_uvdm_tx, mock_uvdm_rx, mock_uvdm_time, mock_uvdm_sleep
    };
    struct usbpd_pe pe;
    assert(usbpd_pe_init(&pe, &ops) == USBPD_OK);
    pe.state = PD_PE_READY;

    uint8_t chal[16] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15 };
    /* 1. Happy path with seed_idx=0 */
    assert(usbpd_pe_run_xiaomi_uvdm_auth(&pe, 0u, chal) == USBPD_OK);
    assert(pe.uvdm_state == MI_UVDM_VERIFIED);
    assert(pe.uvdm_verified == 1u);
    assert(pe.xiaomi_uvdm_ok == 1u);
    assert(pe.uvdm_adapter_id == 0x27170067u);
    assert(phy.reverse_ok == 1u);

    /* 2. Bad HMAC digest rejected cleanly */
    phy.bad_digest = 1u;
    phy.reverse_ok = 0u;
    assert(usbpd_pe_run_xiaomi_uvdm_auth(&pe, 0u, chal) == USBPD_ERR_REJECT);
    assert(pe.uvdm_state == MI_UVDM_FAILED);
    assert(pe.uvdm_verified == 0u);
    assert(phy.reverse_ok == 0u);

    /* 3. Timeout exhausts XIAOMI_UVDM_MAX_RETRIES and falls back to standard PD */
    phy.bad_digest = 0u;
    phy.drop_all = 1u;
    assert(usbpd_pe_run_xiaomi_uvdm_auth(&pe, 0u, chal) == USBPD_ERR_TIMEOUT);
    assert(pe.uvdm_attempts == XIAOMI_UVDM_MAX_RETRIES);
    assert(pe.uvdm_state == MI_UVDM_FALLBACK_STD);

    /* 4. Hard Reset aborts immediately without retrying */
    phy.drop_all = 0u;
    phy.send_hard_reset = 1u;
    assert(usbpd_pe_run_xiaomi_uvdm_auth(&pe, 0u, chal) == USBPD_ERR_HARD_RESET);
    assert(pe.uvdm_attempts == 1u);
    assert(pe.uvdm_state == MI_UVDM_FALLBACK_STD);

    /* 5. 67 W MiPPS APDO (11V / 6.1A) coexists with PD 3.0 9V Fixed PDO */
    uint32_t mi67w_pdos[4] = {
        (0u << 30) | ((5000u / 50u) << 10) | (3000u / 10u),   /* PDO1: 5V/3A */
        (0u << 30) | ((9000u / 50u) << 10) | (3000u / 10u),   /* PDO2: 9V/3A */
        (0u << 30) | ((15000u / 50u) << 10) | (3000u / 10u),  /* PDO3: 15V/3A */
        (3u << 30) | (0u << 28) | ((11000u / 100u) << 17) | ((5000u / 100u) << 8) | (6100u / 50u), /* APDO: 5-11V/6.1A */
    };
    struct usbpd_pps_cap cap;
    assert(usbpd_parse_source_caps(mi67w_pdos, 4u, &cap) == USBPD_OK);
    assert(cap.valid == 1u);
    assert(cap.obj_pos == 4u);
    assert(cap.max_mv == 11000u);
    assert(cap.max_ma == 6100u);
    assert(cap.fixed_9v_obj_pos == 2u);
    assert(cap.fixed_9v_ma == 3000u);

    printf("PASS: test_xiaomi_uvdm_auth_lifecycle\n");
}

static void test_pps_force_single_pump_cap(void)
{
    struct mock_i2c_bus bus;
    memset(&bus, 0, sizeof(bus));
    bus.regs_master[BQ25970_REG_PART_INFO] = BQ25970_PART_NUM_BQ25970;
    bus.regs_slave[BQ25970_REG_PART_INFO] = BQ25970_PART_NUM_SC8551;

    struct bq25970_bus_ops ops = { &bus, mock_i2c_read, mock_i2c_write, mock_delay_ms };
    struct bq25970_dev master, slave;
    assert(bq25970_init(&master, &ops, BQ25970_ADDR_MASTER, 1) == BQ25970_OK);
    assert(bq25970_init(&slave, &ops, BQ25970_ADDR_SLAVE, 0) == BQ25970_OK);

    struct enuma_pps_pm pm;
    assert(enuma_pps_pm_init(&pm, &master, &slave) == USBPD_OK);
    pm.state = PPS_PM_SINGLE_PUMP;
    pm.req_vbus_mv = 8400u;
    assert(bq25970_set_enable(&master, 1) == BQ25970_OK);

    mock_set_adc(bus.regs_master, 3000u, 8400u, 8400u, 4200u, 4100u, 6000u, 60u, 0u);
    mock_set_adc(bus.regs_slave, 0u, 8400u, 8400u, 4200u, 4100u, 0u, 60u, 0u);

    struct enuma_pps_pm_input in;
    memset(&in, 0, sizeof(in));
    in.pd_connected = 1u;
    in.force_single_pump = 1u;
    in.vbat_mv = 4100u;
    in.vbatt_diff_mv = 10u;
    in.batt_temp_dc = 300;
    in.soc_thermal_level = 0u;
    in.pps_cap.valid = 1u;
    in.pps_cap.obj_pos = 4u;
    in.pps_cap.min_mv = 5000u;
    in.pps_cap.max_mv = 11000u;
    in.pps_cap.max_ma = 6100u;

    struct enuma_pps_pm_output out;
    memset(&out, 0, sizeof(out));
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert(out.state == PPS_PM_SINGLE_PUMP);
    assert(out.master_en == 1u);
    assert(out.slave_en == 0u);

    printf("PASS: test_pps_force_single_pump_cap\n");
}

int main(void)
{
    test_bq25970_init_adc_and_faults();
    test_usbpd_cuktech10_and_rdo();
    test_pps_pm_full_lifecycle();
    test_pps_pm_safety_fault_exits();
    test_pps_tier3_safety_gate();
    test_pdphy_pe_handshake_within_26ms();
    test_pdphy_pe_pps_keepalive_8s();
    test_wdt_cadence_and_instant_buck_fallback();
    test_full_stop_100pct_and_optional_80pct();
    test_pc_usb_zero_regression_guard();
    test_hotplug_pc_usb_to_cuktech10_transition();
    test_pc_usb_buck_icl_decoupling();
    test_buck_4500mv_and_terminate_status();
    test_terminate_auto_kick_recharge();
    test_99pct_terminate_stability_and_unplug();
    test_99pct_inhibit_stage6_charging_status();
    test_trickle_stage0_all_voltages();
    test_unplug_clears_full_latch_and_replug_at_99pct();
    test_inhibit_auto_kick_below_99pct_and_suppressed_at_99pct();
    test_continuous_ac_100_to_99_hysteresis_no_oscillation();
    test_bq25970_flt_stat_and_new_sw_limits();
    test_pps_apdo_9600mv_floor_and_9v_fixed();
    test_qc3_slope_classification();
    test_pps_adaptive_step_sizes();
    test_pe_service_rx_xiaomi_uvdm_and_otp();
    test_pe_service_rx_soft_reset();
    test_pps_entry_timeout_and_low_vbat();
    test_dual_pump_imbalance_and_light_load();
    test_pps_disable_pumps_checked_retry();
    test_pm8150b_irq_bits_and_passive_discovery();
    test_pd_9v_requires_adapter_allow_else_5v_fallback();
    test_smb5_adapter_allow_decoupled_from_hvdcp_auto();
    test_pd_9v_safe_icl_prevents_ocp();
    test_pd_9v_hard_reset_loop_backoff();
    test_fast_replug_resets_pd_and_protects_pc_usb();
    test_sha256_and_hmac_rfc4231();
    test_xiaomi_uvdm_auth_lifecycle();
    test_pps_force_single_pump_cap();
    printf("ALL 38 FASTCHG TIER3 UNIT TESTS PASSED\n");
    return 0;
}
