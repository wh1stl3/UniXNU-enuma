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

    // SINGLE_PUMP ramps +20 mV while IBUS < 2500 mA
    mock_set_adc(bus->regs_master, 2000u, 8000u, 8000u, 3950u, 3900u, 4000u, 70u, 0u);
    assert(enuma_pps_pm_step(pm, in, out) == USBPD_OK);
    assert(out->state == PPS_PM_SINGLE_PUMP);
    assert(out->req_vbus_mv == 8020u);

    // SINGLE_PUMP -> DUAL_PUMP once master IBUS >= 2500 mA
    mock_set_adc(bus->regs_master, 2800u, 8020u, 8020u, 3980u, 3900u, 5600u, 76u, 0u);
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

    // Dual-pump 60W regulation: step +20 mV when below target, -20 mV when above
    mock_set_adc(bus.regs_master, 2800u, 8020u, 8020u, 4000u, 3950u, 5500u, 90u, 0u);
    mock_set_adc(bus.regs_slave,  2700u, 8020u, 8020u, 4000u, 3950u, 5300u, 88u, 0u);
    in.vbat_mv = 3950u;
    assert(enuma_pps_pm_step(&pm, &in, &out) == USBPD_OK);
    assert(out.state == PPS_PM_DUAL_PUMP);
    assert(out.req_vbus_mv == 8040u); // 10800 < 12000 -> +20 mV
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

    // SoC < 80%
    g = base; g.soc_pct = 79u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.soc_pct = 80u; assert(enuma_pps_check_safety_gate(&g) == 0);

    // Temperature window [10..42] C
    g = base; g.min_temp_c = 10; g.max_temp_c = 42; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.min_temp_c = 9;  g.max_temp_c = 25; assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.min_temp_c = 9;  g.max_temp_c = 9;  assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.max_temp_c = 43; assert(enuma_pps_check_safety_gate(&g) == 0);

    // Voltage < 4350 mV and dual-cell imbalance < 150 mV
    g = base; g.max_volt_mv = 4349u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.max_volt_mv = 4350u; assert(enuma_pps_check_safety_gate(&g) == 0);
    g = base; g.volt_diff_mv = 149u; assert(enuma_pps_check_safety_gate(&g) == 1);
    g = base; g.volt_diff_mv = 150u; assert(enuma_pps_check_safety_gate(&g) == 0);

    printf("PASS: test_pps_tier3_safety_gate\n");
}

int main(void)
{
    test_bq25970_init_adc_and_faults();
    test_usbpd_cuktech10_and_rdo();
    test_pps_pm_full_lifecycle();
    test_pps_pm_safety_fault_exits();
    test_pps_tier3_safety_gate();
    printf("ALL FASTCHG TIER3 UNIT TESTS PASSED\n");
    return 0;
}
