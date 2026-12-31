// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit test suite for enuma Front & Rear Cameras Phase 1:
// Pm8008Regulator + Sm8250Camss (CCI, CSIPHY, CSID-lite0, IFE-lite0 RDI) + EnumaCameraSensor.
#include "EnumaCameraSensor.h"
#include "EnumaCameraAbi.h"
#include "EnumaCameraDemosaic.h"
#include "Pm8008Regulator.h"
#include "Sm8250Camss.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ============================================================================
// Compile-time hardware verification against .cache/firmware/fdt-live.dts
// ============================================================================
_Static_assert(PM8008_I2C_BUS_PHYS == 0x00884000ULL, "PM8008 I2C bus must be 0x884000");
_Static_assert(PM8008_I2C_ADDR_CHIP == 0x08u, "PM8008 chip slave must be 0x08");
_Static_assert(PM8008_I2C_ADDR_REGULATOR == 0x09u, "PM8008 regulator slave must be 0x09");
_Static_assert(PM8008_GPIO_ENABLE == 76u, "PM8008 enable GPIO must be 76");
_Static_assert(PM8008_GPIO_IRQ == 84u, "PM8008 IRQ GPIO must be 84");
_Static_assert(SM8250_CCI0_PHYS == 0x0AC4F000ULL, "CCI0 must be 0xac4f000");
_Static_assert(SM8250_CCI1_PHYS == 0x0AC50000ULL, "CCI1 must be 0xac50000");
_Static_assert(SM8250_CSIPHY0_PHYS == 0x0AC6A000ULL, "CSIPHY0 must be 0xac6a000");
_Static_assert(SM8250_CSIPHY1_PHYS == 0x0AC6C000ULL, "CSIPHY1 must be 0xac6c000");
_Static_assert(SM8250_CSIPHY4_PHYS == 0x0AC72000ULL, "CSIPHY4 must be 0xac72000");
_Static_assert(SM8250_IFE_LITE0_PHYS == 0x0ACD9000ULL, "IFE-lite0 must be 0xacd9000");
_Static_assert(SM8250_CSID_LITE0_PHYS == 0x0ACD9200ULL, "CSID-lite0 must be 0xacd9200");
_Static_assert(ENUMA_CAM_REAR_MAIN_MCLK_GPIO == 94u, "Rear Main MCLK0 must be GPIO 94");
_Static_assert(ENUMA_CAM_REAR_MAIN_RESET_GPIO == 93u, "Rear Main RESET0 must be GPIO 93");
_Static_assert(ENUMA_CAM_REAR_DEPTH_MCLK_GPIO == 95u, "Rear Depth MCLK1 must be GPIO 95");
_Static_assert(CCI_QUEUE_START == 0x0008u, "SM8250 CCI QUEUE_START must be 0x008");
_Static_assert(CCI_I2C_M_SCL_CTL(0u) == 0x0100u, "SM8250 CCI M0 SCL_CTL must be 0x100");
_Static_assert(CCI_I2C_M_Q_LOAD_DATA(0u, 0u) == 0x0310u, "SM8250 CCI M0 Q0 LOAD_DATA must be 0x310");
_Static_assert(CCI_CMD_I2C_WRITE == 9u && CCI_CMD_I2C_READ == 10u, "SM8250 CCI v1.7 WRITE/READ opcodes");
_Static_assert(ENUMA_CAM_REAR_DEPTH_RESET_GPIO == 26u, "Rear Depth RESET2 must be GPIO 26");
_Static_assert(ENUMA_CAM_FRONT_MCLK_GPIO == 97u, "Front MCLK3 must be GPIO 97");
_Static_assert(ENUMA_CAM_FRONT_RESET_GPIO == 109u, "Front RESET3 must be GPIO 109");
_Static_assert(OV8856_CHIP_ID == 0x885Au, "OV8856 chip ID must be 0x885A");
_Static_assert(SM8250_CAMSS_RING_FRAMES == 4u, "RDI ring must be 4 frames");

// ============================================================================
// Mock PM8008 Hardware
// ============================================================================
struct mock_pm8008_hw {
    uint8_t chip_regs[0x1000];
    uint8_t reg_regs[0x5000];
    bool enable_gpio;
    bool inject_vreg_ok_timeout;
    bool inject_readback_corrupt;
    bool inject_enable_fail_on_ldo;
    enum pm8008_ldo_id fail_ldo_id;
    unsigned i2c_writes;
    unsigned i2c_reads;
};

static void mock_pm8008_reset(struct mock_pm8008_hw *hw) {
    memset(hw, 0, sizeof(*hw));
    hw->chip_regs[PM8008_REVID_PERIPH_TYPE] = PM8008_REVID_TYPE_EXPECTED;
    hw->chip_regs[PM8008_REVID_REVISION1] = 0x01u;
    hw->chip_regs[PM8008_REVID_REVISION2] = 0x02u;
}

static int mock_pm8008_write(void *ctx, uint8_t slave, uint16_t reg, uint8_t val) {
    struct mock_pm8008_hw *hw = (struct mock_pm8008_hw *)ctx;
    hw->i2c_writes++;
    if (slave == PM8008_I2C_ADDR_CHIP && reg < sizeof(hw->chip_regs)) {
        hw->chip_regs[reg] = val;
        return 0;
    }
    if (slave == PM8008_I2C_ADDR_REGULATOR && reg < sizeof(hw->reg_regs)) {
        if (hw->inject_enable_fail_on_ldo) {
            const struct pm8008_ldo_spec *spec = pm8008_get_ldo_spec(hw->fail_ldo_id);
            if (spec != NULL && reg == (uint16_t)(spec->base_reg + PM8008_LDO_ENABLE_OFF) &&
                (val & PM8008_LDO_ENABLE_BIT) != 0u) {
                return -5;
            }
        }
        hw->reg_regs[reg] = val;
        // Mirror ENABLE bit to STATUS1.VREG_OK unless timeout is injected.
        if ((reg & 0xFFu) == PM8008_LDO_ENABLE_OFF) {
            uint16_t base = (uint16_t)(reg & 0xFF00u);
            if ((val & PM8008_LDO_ENABLE_BIT) != 0u && !hw->inject_vreg_ok_timeout) {
                hw->reg_regs[base + PM8008_LDO_STATUS1_OFF] |= PM8008_LDO_STATUS1_VREG_OK;
            } else {
                hw->reg_regs[base + PM8008_LDO_STATUS1_OFF] &= (uint8_t)~PM8008_LDO_STATUS1_VREG_OK;
            }
        }
        return 0;
    }
    return -5;
}

static int mock_pm8008_read(void *ctx, uint8_t slave, uint16_t reg, uint8_t *out_val) {
    struct mock_pm8008_hw *hw = (struct mock_pm8008_hw *)ctx;
    hw->i2c_reads++;
    if (slave == PM8008_I2C_ADDR_CHIP && reg < sizeof(hw->chip_regs)) {
        *out_val = hw->chip_regs[reg];
        return 0;
    }
    if (slave == PM8008_I2C_ADDR_REGULATOR && reg < sizeof(hw->reg_regs)) {
        uint8_t v = hw->reg_regs[reg];
        if (hw->inject_readback_corrupt && (reg & 0xFFu) == PM8008_LDO_VSET_LB_OFF) {
            v ^= 0x10u;
        }
        *out_val = v;
        return 0;
    }
    return -5;
}

static int mock_pm8008_gpio(void *ctx, bool high) {
    struct mock_pm8008_hw *hw = (struct mock_pm8008_hw *)ctx;
    hw->enable_gpio = high;
    return 0;
}

static void mock_delay_noop(void *ctx, unsigned us) {
    (void)ctx;
    (void)us;
}

// ============================================================================
// Mock CCI + Attached Sensor Register Bank
// ============================================================================
struct mock_i2c_sensor {
    bool present;
    uint8_t addr7;
    uint8_t mem[65536];
    unsigned write_count;
};

struct mock_cci_hw {
    uint32_t regs[SM8250_CCI_SIZE / 4u];
    uint32_t fifo[2][2][16];
    unsigned fifo_len[2][2];
    uint16_t last_reg[2];
    unsigned last_addr_len[2];
    struct mock_i2c_sensor sensors[2]; // One active sensor per master (0 or 1)
    bool inject_nack;
    bool inject_timeout;
    unsigned fail_after_writes;        // 0 = never fail; >0 = NACK after N writes
    unsigned total_writes;
};

static void mock_cci_exec_queue(struct mock_cci_hw *hw, uint8_t m, uint8_t q) {
    uint32_t done_bit = (m == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_Q0_DONE : CCI_IRQ_STATUS_0_I2C_M1_Q0_DONE;
    uint32_t rd_bit = (m == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_RD_DONE : CCI_IRQ_STATUS_0_I2C_M1_RD_DONE;
    uint32_t err_bit = (m == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_ERROR : CCI_IRQ_STATUS_0_I2C_M1_ERROR;

    if (hw->inject_timeout) {
        hw->fifo_len[m][q] = 0u;
        return;
    }
    if (hw->inject_nack) {
        hw->regs[CCI_IRQ_STATUS_0 / 4u] |= err_bit;
        hw->fifo_len[m][q] = 0u;
        return;
    }

    uint8_t addr7 = 0u;
    uint8_t write_buf[8];
    unsigned write_len = 0u;
    bool did_read = false;
    unsigned read_len = 0u;

    for (unsigned i = 0u; i < hw->fifo_len[m][q]; i++) {
        uint32_t w = hw->fifo[m][q][i];
        uint32_t op = w & 0xFu;
        if (op == CCI_CMD_SET_I2C_ADDR) {
            addr7 = (uint8_t)((w >> 4) & 0x7Fu);
        } else if (op == CCI_CMD_I2C_WRITE) {
            write_len = (w >> 4) & 0xFu;
            for (unsigned b = 0u; b < write_len && b < 3u; b++) {
                write_buf[b] = (uint8_t)((w >> (8u + b * 8u)) & 0xFFu);
            }
            if (write_len > 3u && (i + 1u) < hw->fifo_len[m][q]) {
                i++;
                uint32_t wnext = hw->fifo[m][q][i];
                write_buf[3] = (uint8_t)(wnext & 0xFFu);
            }
        } else if (op == CCI_CMD_I2C_READ) {
            did_read = true;
            read_len = (w >> 4) & 0xFu;
        }
    }
    hw->fifo_len[m][q] = 0u;

    struct mock_i2c_sensor *s = &hw->sensors[m];
    if (!s->present || s->addr7 != addr7) {
        hw->regs[CCI_IRQ_STATUS_0 / 4u] |= err_bit;
        return;
    }

    if (did_read) {
        uint16_t reg = hw->last_reg[m];
        /* SM8250 CCI v1.7 echoes slave address in byte 0 of READ_DATA! */
        uint32_t out = (uint32_t)((addr7 << 1) | 1u);
        out |= ((uint32_t)s->mem[reg] << 8);
        if (read_len == 2u) {
            out |= ((uint32_t)s->mem[(uint16_t)(reg + 1u)] << 16);
        }
        hw->regs[CCI_I2C_M_READ_DATA(m) / 4u] = out;
        hw->regs[CCI_IRQ_STATUS_0 / 4u] |= rd_bit;
    } else if (q == 0u && write_len == 1u) {
        hw->last_reg[m] = (uint16_t)write_buf[0];
        hw->last_addr_len[m] = 1u;
        hw->regs[CCI_IRQ_STATUS_0 / 4u] |= done_bit;
    } else if (write_len >= 2u) {
        if (q == 0u && write_len == 2u) {
            hw->last_reg[m] = (uint16_t)(((uint16_t)write_buf[0] << 8) | write_buf[1]);
            hw->last_addr_len[m] = 2u;
            if (write_buf[0] == 0u && write_buf[1] == 0u) {
                hw->regs[CCI_IRQ_STATUS_0 / 4u] |= done_bit;
                return;
            }
        }
        hw->total_writes++;
        if (hw->fail_after_writes > 0u && hw->total_writes >= hw->fail_after_writes) {
            hw->regs[CCI_IRQ_STATUS_0 / 4u] |= err_bit;
            return;
        }
        if (write_len == 2u) {
            // 8-bit reg, 8-bit data
            s->mem[write_buf[0]] = write_buf[1];
        } else if (write_len == 3u) {
            // 16-bit reg, 8-bit data
            uint16_t reg = (uint16_t)(((uint16_t)write_buf[0] << 8) | write_buf[1]);
            s->mem[reg] = write_buf[2];
        } else if (write_len == 4u) {
            // 16-bit reg, 16-bit big-endian data
            uint16_t reg = (uint16_t)(((uint16_t)write_buf[0] << 8) | write_buf[1]);
            s->mem[reg] = write_buf[2];
            s->mem[(uint16_t)(reg + 1u)] = write_buf[3];
        }
        s->write_count++;
        hw->regs[CCI_IRQ_STATUS_0 / 4u] |= done_bit;
    }
}

static uint32_t mock_cci_rd32(void *ctx, uint32_t off) {
    struct mock_cci_hw *hw = (struct mock_cci_hw *)ctx;
    assert(off < SM8250_CCI_SIZE && (off & 3u) == 0u);
    return hw->regs[off / 4u];
}

static void mock_cci_wr32(void *ctx, uint32_t off, uint32_t val) {
    struct mock_cci_hw *hw = (struct mock_cci_hw *)ctx;
    assert(off < SM8250_CCI_SIZE && (off & 3u) == 0u);
    hw->regs[off / 4u] = val;

    if (off == CCI_RESET_CMD && val != 0u) {
        hw->regs[CCI_IRQ_STATUS_0 / 4u] |= CCI_IRQ_STATUS_0_RST_DONE;
    } else if (off == CCI_IRQ_CLEAR_0) {
        hw->regs[CCI_IRQ_STATUS_0 / 4u] &= ~val;
    } else if (off == CCI_I2C_M_Q_LOAD_DATA(0u, 0u)) {
        assert(hw->fifo_len[0][0] < 16u);
        hw->fifo[0][0][hw->fifo_len[0][0]++] = val;
    } else if (off == CCI_I2C_M_Q_LOAD_DATA(0u, 1u)) {
        assert(hw->fifo_len[0][1] < 16u);
        hw->fifo[0][1][hw->fifo_len[0][1]++] = val;
    } else if (off == CCI_I2C_M_Q_LOAD_DATA(1u, 0u)) {
        assert(hw->fifo_len[1][0] < 16u);
        hw->fifo[1][0][hw->fifo_len[1][0]++] = val;
    } else if (off == CCI_I2C_M_Q_LOAD_DATA(1u, 1u)) {
        assert(hw->fifo_len[1][1] < 16u);
        hw->fifo[1][1][hw->fifo_len[1][1]++] = val;
    } else if (off == CCI_QUEUE_START) {
        if ((val & CCI_QUEUE_START_M0_Q0) != 0u) mock_cci_exec_queue(hw, 0u, 0u);
        if ((val & CCI_QUEUE_START_M0_Q1) != 0u) mock_cci_exec_queue(hw, 0u, 1u);
        if ((val & CCI_QUEUE_START_M1_Q0) != 0u) mock_cci_exec_queue(hw, 1u, 0u);
        if ((val & CCI_QUEUE_START_M1_Q1) != 0u) mock_cci_exec_queue(hw, 1u, 1u);
    }
}

// ============================================================================
// Mock CSIPHY, CSID-lite0, IFE-lite0 MMIO
// ============================================================================
struct mock_mmio_block {
    uint32_t regs[0x2400u / 4u];
    uint32_t size;
    bool is_csid;
    bool is_ife;
    unsigned reg_update_count;
};

static uint32_t mock_block_rd32(void *ctx, uint32_t off) {
    struct mock_mmio_block *b = (struct mock_mmio_block *)ctx;
    assert(off < b->size && (off & 3u) == 0u);
    return b->regs[off / 4u];
}

static void mock_block_wr32(void *ctx, uint32_t off, uint32_t val) {
    struct mock_mmio_block *b = (struct mock_mmio_block *)ctx;
    assert(off < b->size && (off & 3u) == 0u);
    b->regs[off / 4u] = val;

    if (b->is_csid) {
        if (off == CSID_RST_STROBES && (val & CSID_RST_STROBES_SW_RST) != 0u) {
            b->regs[CSID_TOP_IRQ_STATUS / 4u] |= CSID_TOP_IRQ_RST_DONE;
        } else if (off == CSID_TOP_IRQ_CLEAR) {
            b->regs[CSID_TOP_IRQ_STATUS / 4u] &= ~val;
        }
    }
    if (b->is_ife) {
        if (off == IFE_LITE_GLOBAL_RESET_CMD && (val & (1u << 1)) != 0u) {
            b->regs[IFE_LITE_TOP_IRQ_STATUS / 4u] |= IFE_LITE_TOP_IRQ_RST_ACK;
        } else if (off == IFE_LITE_TOP_IRQ_CLEAR) {
            b->regs[IFE_LITE_TOP_IRQ_STATUS / 4u] &= ~val;
        } else if (off == IFE_LITE_BUS_WR_IRQ_CLEAR0) {
            b->regs[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u] &= ~val;
        } else if (off == IFE_LITE_WM0_REG_UPDATE && val != 0u) {
            b->reg_update_count++;
        }
    }
}

// ============================================================================
// Mock Platform Power/Clock/GPIO Sequencing Tracker
// ============================================================================
struct mock_plat_state {
    bool vio_on;
    bool ext_dvdd_on;
    uint32_t mclk_hz;
    uint8_t last_mclk_gpio;
    bool reset_high;
    uint8_t last_reset_gpio;
    char seq_log[256];
    size_t seq_len;
};

static void plat_log(struct mock_plat_state *p, const char *tag) {
    size_t n = strlen(tag);
    if (p->seq_len + n + 2u < sizeof(p->seq_log)) {
        if (p->seq_len > 0u) {
            p->seq_log[p->seq_len++] = ',';
        }
        memcpy(&p->seq_log[p->seq_len], tag, n);
        p->seq_len += n;
        p->seq_log[p->seq_len] = '\0';
    }
}

static int mock_set_vio(void *ctx, bool en) {
    struct mock_plat_state *p = (struct mock_plat_state *)ctx;
    p->vio_on = en;
    plat_log(p, en ? "VIO1" : "VIO0");
    return 0;
}

static int mock_set_ext_dvdd(void *ctx, bool en) {
    struct mock_plat_state *p = (struct mock_plat_state *)ctx;
    p->ext_dvdd_on = en;
    plat_log(p, en ? "DVDD1" : "DVDD0");
    return 0;
}

static int mock_set_mclk(void *ctx, uint8_t gpio, uint32_t freq_hz) {
    struct mock_plat_state *p = (struct mock_plat_state *)ctx;
    p->last_mclk_gpio = gpio;
    p->mclk_hz = freq_hz;
    plat_log(p, (freq_hz > 0u) ? "MCLK1" : "MCLK0");
    return 0;
}

static int mock_set_reset(void *ctx, uint8_t gpio, bool high) {
    struct mock_plat_state *p = (struct mock_plat_state *)ctx;
    p->last_reset_gpio = gpio;
    p->reset_high = high;
    plat_log(p, high ? "RST1" : "RST0");
    return 0;
}

// ============================================================================
// Test 1: PM8008 LDO Voltage Clamping, Quantization, Enable/Disable & Errors
// ============================================================================
static void test_pm8008_regulator(void) {
    struct mock_pm8008_hw hw;
    mock_pm8008_reset(&hw);

    struct pm8008_i2c_ops ops = {
        .ctx = &hw,
        .write_reg16 = mock_pm8008_write,
        .read_reg16 = mock_pm8008_read,
        .set_enable_gpio = mock_pm8008_gpio,
        .delay_us = mock_delay_noop,
    };

    struct pm8008_dev pm;
    assert(pm8008_init(&pm, &ops) == PM8008_OK);
    assert(hw.enable_gpio == true);
    assert(pm.initialized == true);
    assert((hw.chip_regs[PM8008_CHIP_ENABLE_REG] & PM8008_CHIP_ENABLE_BIT) != 0u);

    // Voltage clamping & 8 mV step quantization on L1 (N-LDO, safe 1056..1344 mV).
    uint16_t code = 0u;
    uint32_t actual = 0u;
    bool clamped = false;
    assert(pm8008_ldo_mv_to_code(PM8008_LDO1, 1200u, &code, &actual, &clamped) == PM8008_OK);
    assert(actual == 1200u && code == 1200u && !clamped);

    // Over-voltage request (3300 mV on 1.2V DVDD rail) must clamp safely to 1344 mV!
    assert(pm8008_ldo_mv_to_code(PM8008_LDO1, 3300u, &code, &actual, &clamped) == PM8008_OK);
    assert(actual == 1344u && clamped == true);

    // Under-voltage request (400 mV on L5 AVDD rail) must clamp to 2704 mV!
    assert(pm8008_ldo_mv_to_code(PM8008_LDO5, 400u, &code, &actual, &clamped) == PM8008_OK);
    assert(actual == 2704u && clamped == true);

    // Non-8mV-aligned request (2805 mV -> rounds to 2808 mV).
    assert(pm8008_ldo_mv_to_code(PM8008_LDO7, 2805u, &code, &actual, &clamped) == PM8008_OK);
    assert(actual == 2808u && clamped == true);

    // Program L5 = 2800 mV, read back, enable, verify enabled, disable.
    uint32_t programmed = 0u;
    assert(pm8008_ldo_set_voltage_mv(&pm, PM8008_LDO5, 2800u, &programmed) == PM8008_OK);
    assert(programmed == 2800u);
    uint32_t rb = 0u;
    assert(pm8008_ldo_get_voltage_mv(&pm, PM8008_LDO5, &rb) == PM8008_OK);
    assert(rb == 2800u);

    assert(pm8008_ldo_enable(&pm, PM8008_LDO5) == PM8008_OK);
    bool en = false;
    assert(pm8008_ldo_is_enabled(&pm, PM8008_LDO5, &en) == PM8008_OK && en == true);
    assert((pm.enabled_mask & (1u << 4)) != 0u);

    assert(pm8008_ldo_disable(&pm, PM8008_LDO5) == PM8008_OK);
    assert(pm8008_ldo_is_enabled(&pm, PM8008_LDO5, &en) == PM8008_OK && en == false);

    // Error path: readback verification mismatch.
    hw.inject_readback_corrupt = true;
    assert(pm8008_ldo_set_voltage_mv(&pm, PM8008_LDO2, 1200u, NULL) == PM8008_ERR_VERIFY);
    hw.inject_readback_corrupt = false;

    // Error path: VREG_OK timeout must roll back ENABLE bit.
    hw.inject_vreg_ok_timeout = true;
    pm.vreg_ok_poll_limit = 5u;
    assert(pm8008_ldo_enable(&pm, PM8008_LDO7) == PM8008_ERR_TIMEOUT);
    assert(pm8008_ldo_is_enabled(&pm, PM8008_LDO7, &en) == PM8008_OK && en == false);
    hw.inject_vreg_ok_timeout = false;

    // Enable L1 & L7 then disable_all.
    assert(pm8008_ldo_enable(&pm, PM8008_LDO1) == PM8008_OK);
    assert(pm8008_ldo_enable(&pm, PM8008_LDO7) == PM8008_OK);
    assert(pm8008_disable_all(&pm) == PM8008_OK);
    assert(pm.enabled_mask == 0u);

    printf("[PASS] test_pm8008_regulator\n");
}

// ============================================================================
// Test 2: SM8250 CCI 8/16-bit I2C Read/Write & Error Paths
// ============================================================================
static void test_sm8250_cci(void) {
    struct mock_cci_hw hw;
    memset(&hw, 0, sizeof(hw));
    hw.regs[CCI_HW_VERSION / 4u] = 0x01040000u;
    hw.sensors[0].present = true;
    hw.sensors[0].addr7 = S5KJN1_I2C_ADDR7;
    hw.sensors[0].mem[0x0000u] = 0x38u;
    hw.sensors[0].mem[0x0001u] = 0xE1u;

    struct sm8250_mmio_ops io = {
        .ctx = &hw,
        .rd32 = mock_cci_rd32,
        .wr32 = mock_cci_wr32,
        .delay_us = mock_delay_noop,
    };

    struct sm8250_cci cci0;
    assert(sm8250_cci_init(&cci0, 0u, &io) == CAMSS_OK);
    assert(cci0.hw_version == 0x01040000u);

    // 16-bit reg, 16-bit data read (S5KJN1 chip ID 0x38E1).
    uint16_t id = 0u;
    assert(sm8250_cci_read_reg(&cci0, 0u, S5KJN1_I2C_ADDR7,
                               SM8250_CCI_ADDR_16BIT, S5KJN1_REG_CHIP_ID,
                               SM8250_CCI_DATA_16BIT, &id) == CAMSS_OK);
    assert(id == S5KJN1_CHIP_ID);

    // 16-bit reg, 16-bit data write & readback.
    assert(sm8250_cci_write_reg(&cci0, 0u, S5KJN1_I2C_ADDR7,
                                SM8250_CCI_ADDR_16BIT, 0x0202u,
                                SM8250_CCI_DATA_16BIT, 0x0456u) == CAMSS_OK);
    uint16_t val16 = 0u;
    assert(sm8250_cci_read_reg(&cci0, 0u, S5KJN1_I2C_ADDR7,
                               SM8250_CCI_ADDR_16BIT, 0x0202u,
                               SM8250_CCI_DATA_16BIT, &val16) == CAMSS_OK);
    assert(val16 == 0x0456u);

    // 8-bit reg, 8-bit data write & readback.
    assert(sm8250_cci_write_reg(&cci0, 0u, S5KJN1_I2C_ADDR7,
                                SM8250_CCI_ADDR_8BIT, 0x42u,
                                SM8250_CCI_DATA_8BIT, 0xA5u) == CAMSS_OK);
    uint16_t val8 = 0u;
    assert(sm8250_cci_read_reg(&cci0, 0u, S5KJN1_I2C_ADDR7,
                               SM8250_CCI_ADDR_8BIT, 0x42u,
                               SM8250_CCI_DATA_8BIT, &val8) == CAMSS_OK);
    assert(val8 == 0xA5u);

    // Wrong slave address -> NACK.
    assert(sm8250_cci_read_reg(&cci0, 0u, 0x12u,
                               SM8250_CCI_ADDR_16BIT, 0x0000u,
                               SM8250_CCI_DATA_8BIT, &val8) == CAMSS_ERR_NACK);

    // Injected timeout.
    hw.inject_timeout = true;
    cci0.poll_limit = 4u;
    assert(sm8250_cci_read_reg(&cci0, 0u, S5KJN1_I2C_ADDR7,
                               SM8250_CCI_ADDR_16BIT, 0x0000u,
                               SM8250_CCI_DATA_16BIT, &val16) == CAMSS_ERR_TIMEOUT);
    hw.inject_timeout = false;

    printf("[PASS] test_sm8250_cci\n");
}

// ============================================================================
// Test 3: CSIPHY D-PHY/C-PHY + CSID-lite0 + IFE-lite0 4-Frame RDI Ring
// ============================================================================
static void test_camss_csiphy_and_rdi_ring(void) {
    struct mock_mmio_block phy_hw = { .size = SM8250_CSIPHY_SIZE };
    struct mock_mmio_block csid_hw = { .size = SM8250_CSID_LITE0_SIZE, .is_csid = true };
    struct mock_mmio_block ife_hw = { .size = SM8250_IFE_LITE0_SIZE, .is_ife = true };

    struct sm8250_mmio_ops phy_io = { &phy_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };
    struct sm8250_mmio_ops csid_io = { &csid_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };
    struct sm8250_mmio_ops ife_io = { &ife_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };

    // CSIPHY C-PHY 3-phase (3 trios) init & invalid 4-trio rejection.
    struct sm8250_csiphy phy;
    struct sm8250_csiphy_cfg bad_cphy = { SM8250_CSIPHY_CPHY_3PHASE, 4u, 1500u, 0u };
    assert(sm8250_csiphy_init(&phy, 1u, &phy_io, &bad_cphy) == CAMSS_ERR_INVAL);

    struct sm8250_csiphy_cfg cphy_cfg = { SM8250_CSIPHY_CPHY_3PHASE, 3u, 1500u, 0u };
    assert(sm8250_csiphy_init(&phy, 1u, &phy_io, &cphy_cfg) == CAMSS_OK);
    assert(phy_hw.regs[CSIPHY_COMMON_MODE_CFG / 4u] == CSIPHY_MODE_CPHY_3PHASE);
    assert(phy_hw.regs[CSIPHY_COMMON_LANE_EN / 4u] == 0x2Au);

    // RDI 4-frame ring setup & unaligned IOVA rejection.
    struct sm8250_camss_rdi_pipe pipe;
    assert(sm8250_rdi_pipe_init(&pipe, &csid_io, &ife_io) == CAMSS_OK);

    struct sm8250_rdi_format fmt = {
        .width = 1632u,
        .height = 1224u,
        .mipi_dt = MIPI_CSI2_DT_RAW10,
        .vc = 0u,
        .phy_sel = 4u,
        .num_lanes = 4u,
        .phy_mode = SM8250_CSIPHY_DPHY,
    };
    uint32_t fbytes = sm8250_raw10_frame_bytes(fmt.width, fmt.height);
    assert(fbytes == sm8250_raw10_stride_bytes(1632u) * 1224u);

    uint64_t bad_iovas[4] = { 0x80000004ULL, 0x80400000ULL, 0x80800000ULL, 0x80C00000ULL };
    assert(sm8250_rdi_ring_bind(&pipe, &fmt, bad_iovas, fbytes) == CAMSS_ERR_INVAL);

    uint64_t iovas[4] = { 0x80000000ULL, 0x80400000ULL, 0x80800000ULL, 0x80C00000ULL };
    assert(sm8250_rdi_ring_bind(&pipe, &fmt, iovas, fbytes) == CAMSS_OK);
    assert(sm8250_rdi_pipe_start(&pipe) == CAMSS_OK);
    assert(ife_hw.regs[IFE_LITE_WM0_IMAGE_ADDR / 4u] == 0x80000000u);
    assert(ife_hw.regs[IFE_LITE_WM0_PACKER_CFG / 4u] == IFE_LITE_WM0_PACKER_RAW10);

    // Simulate 8 consecutive frames with immediate dequeue + requeue (2 full ring wraps).
    for (uint32_t seq = 1u; seq <= 8u; seq++) {
        ife_hw.regs[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u] = IFE_LITE_IRQ_WM0_FRAME_DONE;
        assert(sm8250_rdi_pipe_handle_irq(&pipe, (uint64_t)seq * 33333333ULL) == 1);

        struct sm8250_rdi_frame fr;
        assert(sm8250_rdi_ring_dequeue(&pipe, &fr) == CAMSS_OK);
        assert(fr.sequence == seq);
        assert(fr.slot_index == (uint8_t)((seq - 1u) % 4u));
        assert(fr.iova == iovas[fr.slot_index]);
        assert(sm8250_rdi_ring_requeue(&pipe, fr.slot_index) == CAMSS_OK);
    }
    assert(pipe.dropped_frames == 0u);

    // Exhaust all 4 buffers without dequeuing: 3 READY + 1 active, next IRQ must drop!
    for (int i = 0; i < 3; i++) {
        ife_hw.regs[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u] = IFE_LITE_IRQ_WM0_FRAME_DONE;
        assert(sm8250_rdi_pipe_handle_irq(&pipe, 900000000ULL + (uint64_t)i) == 1);
    }
    ife_hw.regs[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u] = IFE_LITE_IRQ_WM0_FRAME_DONE | IFE_LITE_IRQ_WM0_OVERFLOW;
    assert(sm8250_rdi_pipe_handle_irq(&pipe, 999999999ULL) == 0);
    assert(pipe.dropped_frames == 1u);
    assert(pipe.overflow_count == 1u);

    assert(sm8250_rdi_pipe_stop(&pipe) == CAMSS_OK);
    assert(sm8250_csiphy_deinit(&phy) == CAMSS_OK);

    printf("[PASS] test_camss_csiphy_and_rdi_ring\n");
}

// ============================================================================
// Test 4: Front Camera (OV8856) + Rear Main (S5KJN1 / OV50C40) + H6ISP Bridge
// ============================================================================
static void test_front_and_rear_cameras_h6isp(void) {
    struct mock_pm8008_hw pm_hw;
    mock_pm8008_reset(&pm_hw);
    struct pm8008_i2c_ops pm_ops = { &pm_hw, mock_pm8008_write, mock_pm8008_read, mock_pm8008_gpio, mock_delay_noop };
    struct pm8008_dev pm;
    assert(pm8008_init(&pm, &pm_ops) == PM8008_OK);

    // --- Front Camera: OV8856 on cci1 m1, csiphy4 ---
    struct mock_cci_hw cci1_hw;
    memset(&cci1_hw, 0, sizeof(cci1_hw));
    cci1_hw.sensors[1].present = true;
    cci1_hw.sensors[1].addr7 = OV8856_I2C_ADDR7;
    cci1_hw.sensors[1].mem[OV8856_REG_CHIP_ID_HI] = 0x88u;
    cci1_hw.sensors[1].mem[OV8856_REG_CHIP_ID_LO] = 0x5Au;

    struct sm8250_mmio_ops cci1_io = { &cci1_hw, mock_cci_rd32, mock_cci_wr32, mock_delay_noop };
    struct sm8250_cci cci1;
    assert(sm8250_cci_init(&cci1, 1u, &cci1_io) == CAMSS_OK);

    struct mock_mmio_block phy4_hw = { .size = SM8250_CSIPHY_SIZE };
    struct mock_mmio_block csid_hw = { .size = SM8250_CSID_LITE0_SIZE, .is_csid = true };
    struct mock_mmio_block ife_hw = { .size = SM8250_IFE_LITE0_SIZE, .is_ife = true };
    struct sm8250_mmio_ops phy4_io = { &phy4_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };
    struct sm8250_mmio_ops csid_io = { &csid_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };
    struct sm8250_mmio_ops ife_io = { &ife_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };

    struct sm8250_csiphy csiphy4;
    struct sm8250_camss_rdi_pipe pipe;
    assert(sm8250_rdi_pipe_init(&pipe, &csid_io, &ife_io) == CAMSS_OK);

    struct mock_plat_state plat;
    memset(&plat, 0, sizeof(plat));
    struct enuma_cam_platform_ops plat_ops = {
        &plat, mock_set_vio, mock_set_ext_dvdd, mock_set_mclk, mock_set_reset, mock_delay_noop
    };

    struct enuma_camera_dev front;
    assert(enuma_cam_bind(&front, ENUMA_CAM_FRONT, &pm, &cci1, &csiphy4, &phy4_io, &pipe, &plat_ops) == ENUMA_CAM_OK);
    assert(enuma_cam_open(&front) == ENUMA_CAM_OK);
    assert(front.model == ENUMA_SENSOR_OV8856);
    assert(front.probed_chip_id == OV8856_CHIP_ID);
    assert(plat.last_mclk_gpio == ENUMA_CAM_FRONT_MCLK_GPIO);
    assert(plat.last_reset_gpio == ENUMA_CAM_FRONT_RESET_GPIO);
    assert(strcmp(plat.seq_log, "RST0,VIO1,MCLK1,RST1") == 0);

    // Start stream & verify H6ISPCaptureDevice 4-frame dequeue/requeue.
    uint64_t iovas[4] = { 0x90000000ULL, 0x90800000ULL, 0x91000000ULL, 0x91800000ULL };
    uint32_t fbytes = sm8250_raw10_frame_bytes(front.width, front.height);
    assert(enuma_cam_start_stream(&front, SM8250_CSIPHY_DPHY, iovas, fbytes) == ENUMA_CAM_OK);
    assert(cci1_hw.sensors[1].mem[OV8856_REG_STREAM_CTRL] == 0x01u);

    ife_hw.regs[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u] = IFE_LITE_IRQ_WM0_FRAME_DONE;
    assert(enuma_cam_handle_ife_irq(&front, 123456789ULL) == 1);

    struct enuma_h6isp_frame_desc desc;
    assert(enuma_cam_h6isp_dequeue_frame(&front, &desc) == ENUMA_CAM_OK);
    assert(desc.camera_id == ENUMA_CAM_FRONT);
    assert(desc.sensor_model == ENUMA_SENSOR_OV8856);
    assert(desc.pixel_format == ENUMA_H6ISP_PIXFMT_RAW10);
    assert(desc.width == 1632u && desc.height == 1224u);
    assert(desc.iova == iovas[0] && desc.timestamp_ns == 123456789ULL);
    assert(enuma_cam_h6isp_requeue_frame(&front, desc.slot_index) == ENUMA_CAM_OK);

    assert(enuma_cam_close(&front) == ENUMA_CAM_OK);
    assert(cci1_hw.sensors[1].mem[OV8856_REG_STREAM_CTRL] == 0x00u);
    assert(plat.vio_on == false && plat.mclk_hz == 0u && plat.reset_high == false);
    assert(pm.enabled_mask == 0u);

    // --- Rear Main Camera: S5KJN1 (C-PHY 3-phase) on cci0 m0, csiphy1 ---
    struct mock_cci_hw cci0_hw;
    memset(&cci0_hw, 0, sizeof(cci0_hw));
    cci0_hw.sensors[0].present = true;
    cci0_hw.sensors[0].addr7 = S5KJN1_I2C_ADDR7;
    cci0_hw.sensors[0].mem[0x0000u] = 0x38u;
    cci0_hw.sensors[0].mem[0x0001u] = 0xE1u;

    struct sm8250_mmio_ops cci0_io = { &cci0_hw, mock_cci_rd32, mock_cci_wr32, mock_delay_noop };
    struct sm8250_cci cci0;
    assert(sm8250_cci_init(&cci0, 0u, &cci0_io) == CAMSS_OK);

    struct mock_mmio_block phy1_hw = { .size = SM8250_CSIPHY_SIZE };
    struct sm8250_mmio_ops phy1_io = { &phy1_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };
    struct sm8250_csiphy csiphy1;

    struct enuma_camera_dev rear;
    memset(&plat, 0, sizeof(plat));
    assert(enuma_cam_bind(&rear, ENUMA_CAM_REAR_MAIN, &pm, &cci0, &csiphy1, &phy1_io, &pipe, &plat_ops) == ENUMA_CAM_OK);
    assert(enuma_cam_open(&rear) == ENUMA_CAM_OK);
    assert(rear.model == ENUMA_SENSOR_S5KJN1);
    assert(rear.probed_chip_id == S5KJN1_CHIP_ID);

    fbytes = sm8250_raw10_frame_bytes(rear.width, rear.height);
    assert(enuma_cam_start_stream(&rear, SM8250_CSIPHY_CPHY_3PHASE, iovas, fbytes) == ENUMA_CAM_OK);
    assert(rear.phy_mode == SM8250_CSIPHY_CPHY_3PHASE);
    assert(phy1_hw.regs[CSIPHY_COMMON_MODE_CFG / 4u] == CSIPHY_MODE_CPHY_3PHASE);
    assert(cci0_hw.sensors[0].mem[0x0100u] == 0x01u);
    assert(enuma_cam_close(&rear) == ENUMA_CAM_OK);

    // --- Rear Main alternate sensor auto-probe: OV50C40 ---
    memset(&cci0_hw.sensors[0], 0, sizeof(cci0_hw.sensors[0]));
    cci0_hw.sensors[0].present = true;
    cci0_hw.sensors[0].addr7 = OV50C40_I2C_ADDR7;
    cci0_hw.sensors[0].mem[OV50C40_REG_CHIP_ID_HI] = 0x50u;
    cci0_hw.sensors[0].mem[OV50C40_REG_CHIP_ID_LO] = 0x43u;
    assert(enuma_cam_open(&rear) == ENUMA_CAM_OK);
    assert(rear.model == ENUMA_SENSOR_OV50C40);
    assert(rear.probed_chip_id == OV50C40_CHIP_ID);
    assert(enuma_cam_close(&rear) == ENUMA_CAM_OK);

    printf("[PASS] test_front_and_rear_cameras_h6isp\n");
}

// ============================================================================
// Test 5: Error & Rollback Paths (Chip-ID Mismatch, LDO Fail, Stream CCI Fail)
// ============================================================================
static void test_error_and_rollback_paths(void) {
    struct mock_pm8008_hw pm_hw;
    mock_pm8008_reset(&pm_hw);
    struct pm8008_i2c_ops pm_ops = { &pm_hw, mock_pm8008_write, mock_pm8008_read, mock_pm8008_gpio, mock_delay_noop };
    struct pm8008_dev pm;
    assert(pm8008_init(&pm, &pm_ops) == PM8008_OK);

    struct mock_cci_hw cci1_hw;
    memset(&cci1_hw, 0, sizeof(cci1_hw));
    cci1_hw.sensors[1].present = true;
    cci1_hw.sensors[1].addr7 = OV8856_I2C_ADDR7;
    cci1_hw.sensors[1].mem[OV8856_REG_CHIP_ID_HI] = 0xDEu; // Wrong chip ID!
    cci1_hw.sensors[1].mem[OV8856_REG_CHIP_ID_LO] = 0xADu;

    struct sm8250_mmio_ops cci1_io = { &cci1_hw, mock_cci_rd32, mock_cci_wr32, mock_delay_noop };
    struct sm8250_cci cci1;
    assert(sm8250_cci_init(&cci1, 1u, &cci1_io) == CAMSS_OK);

    struct mock_mmio_block phy4_hw = { .size = SM8250_CSIPHY_SIZE };
    struct mock_mmio_block csid_hw = { .size = SM8250_CSID_LITE0_SIZE, .is_csid = true };
    struct mock_mmio_block ife_hw = { .size = SM8250_IFE_LITE0_SIZE, .is_ife = true };
    struct sm8250_mmio_ops phy4_io = { &phy4_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };
    struct sm8250_mmio_ops csid_io = { &csid_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };
    struct sm8250_mmio_ops ife_io = { &ife_hw, mock_block_rd32, mock_block_wr32, mock_delay_noop };

    struct sm8250_csiphy csiphy4;
    struct sm8250_camss_rdi_pipe pipe;
    assert(sm8250_rdi_pipe_init(&pipe, &csid_io, &ife_io) == CAMSS_OK);

    struct mock_plat_state plat;
    memset(&plat, 0, sizeof(plat));
    struct enuma_cam_platform_ops plat_ops = {
        &plat, mock_set_vio, mock_set_ext_dvdd, mock_set_mclk, mock_set_reset, mock_delay_noop
    };

    struct enuma_camera_dev front;
    assert(enuma_cam_bind(&front, ENUMA_CAM_FRONT, &pm, &cci1, &csiphy4, &phy4_io, &pipe, &plat_ops) == ENUMA_CAM_OK);

    // 1. Chip-ID mismatch must roll back reset, MCLK, PM8008 L1/L5, and VIO.
    assert(enuma_cam_open(&front) == ENUMA_CAM_ERR_NODEV);
    assert(front.powered == false);
    assert(plat.reset_high == false && plat.mclk_hz == 0u && plat.vio_on == false);
    assert(pm.enabled_mask == 0u);

    // 2. PM8008 DVDD (L1) enable failure must roll back AVDD (L5) and VIO.
    cci1_hw.sensors[1].mem[OV8856_REG_CHIP_ID_HI] = 0x88u;
    cci1_hw.sensors[1].mem[OV8856_REG_CHIP_ID_LO] = 0x5Au;
    pm_hw.inject_enable_fail_on_ldo = true;
    pm_hw.fail_ldo_id = PM8008_LDO1;
    assert(enuma_cam_open(&front) == ENUMA_CAM_ERR_IO);
    assert(pm.enabled_mask == 0u && plat.vio_on == false);
    pm_hw.inject_enable_fail_on_ldo = false;

    // 3. CCI write failure mid-stream-start must roll back IFE-lite0, CSID-lite0, and CSIPHY4.
    assert(enuma_cam_open(&front) == ENUMA_CAM_OK);
    cci1_hw.fail_after_writes = 3u;
    uint64_t iovas[4] = { 0xA0000000ULL, 0xA0800000ULL, 0xA1000000ULL, 0xA1800000ULL };
    uint32_t fbytes = sm8250_raw10_frame_bytes(front.width, front.height);
    assert(enuma_cam_start_stream(&front, SM8250_CSIPHY_DPHY, iovas, fbytes) == ENUMA_CAM_ERR_IO);
    assert(front.streaming == false);
    assert(pipe.streaming == false && csiphy4.streaming == false);
    assert(ife_hw.regs[IFE_LITE_WM0_CFG / 4u] == 0u);
    assert(phy4_hw.regs[CSIPHY_COMMON_LANE_EN / 4u] == 0u);

    assert(enuma_cam_close(&front) == ENUMA_CAM_OK);
    printf("[PASS] test_error_and_rollback_paths\n");
}

static void test_phase3_ring_and_demosaic(void) {
    // 1. Ring slot picker guarantees never overwriting `reading` or `latest` (for >= 3 buffers)
    assert(enuma_cam_ring_pick_next_slot(0u, 0u, ENUMA_CAM_SLOT_NONE) == ENUMA_CAM_SLOT_NONE);
    assert(enuma_cam_ring_pick_next_slot(1u, 0u, 0u) == ENUMA_CAM_SLOT_NONE);
    assert(enuma_cam_ring_pick_next_slot(1u, 0u, ENUMA_CAM_SLOT_NONE) == 0u);
    assert(enuma_cam_ring_pick_next_slot(4u, 0u, 1u) == 2u);
    assert(enuma_cam_ring_pick_next_slot(4u, 3u, 0u) == 1u);
    assert(enuma_cam_ring_pick_next_slot(4u, 2u, 3u) == 0u);
    assert(enuma_cam_ring_pick_next_slot(2u, 0u, 1u) == 0u);
    assert(enuma_cam_ring_pick_next_slot(2u, 1u, 0u) == 1u);

    // 2. RAW10 -> NV12 bounds checks and all 4 Bayer orders
    static uint8_t raw[16u * 32u];
    static uint8_t y_buf[16u * 16u];
    static uint8_t uv_buf[16u * 8u];
    memset(raw, 0x80u, sizeof(raw));
    EnumaCamTone tone = {0};

    assert(enuma_cam_raw10_to_nv12(NULL, 32u, 16u, 16u, 1u, y_buf, 16u, uv_buf, 16u, 8u, 8u, &tone) < 0);
    assert(enuma_cam_raw10_to_nv12(raw, 8u, 16u, 16u, 1u, y_buf, 16u, uv_buf, 16u, 8u, 8u, &tone) < 0);
    assert(enuma_cam_raw10_to_nv12(raw, 32u, 16u, 16u, 9u, y_buf, 16u, uv_buf, 16u, 8u, 8u, &tone) < 0);
    assert(enuma_cam_raw10_to_nv12(raw, 32u, 16u, 16u, 1u, y_buf, 4u, uv_buf, 16u, 8u, 8u, &tone) < 0);
    assert(enuma_cam_raw10_to_nv12(raw, 32u, 16u, 16u, 1u, y_buf, 16u, uv_buf, 16u, 7u, 8u, &tone) < 0);

    for (uint32_t order = 0u; order < 4u; ++order) {
        memset(&tone, 0, sizeof(tone));
        int rc = enuma_cam_raw10_to_nv12(raw, 32u, 16u, 16u, order,
                                         y_buf, 16u, uv_buf, 16u, 8u, 8u, &tone);
        assert(rc == 0);
        assert(tone.lut_ready == 1u);
        /* Full-range '420f' neutral gray: Cb == 128, Cr == 128 */
        assert(uv_buf[0] == 128u && uv_buf[1] == 128u);
        assert(tone.site_means_packed == 0x80808080u);
    }

    // 3. Saturated highlight & black pedestal clamping (Full-range '420f')
    memset(raw, 0xFFu, sizeof(raw));
    memset(&tone, 0, sizeof(tone));
    assert(enuma_cam_raw10_to_nv12(raw, 32u, 16u, 16u, ENUMA_CAM_BAYER_GRBG,
                                   y_buf, 16u, uv_buf, 16u, 8u, 8u, &tone) == 0);
    assert(y_buf[0] >= 220u);
    assert(uv_buf[0] == 128u && uv_buf[1] == 128u);

    memset(raw, 0x00u, sizeof(raw));
    memset(&tone, 0, sizeof(tone));
    assert(enuma_cam_raw10_to_nv12(raw, 32u, 16u, 16u, ENUMA_CAM_BAYER_GRBG,
                                   y_buf, 16u, uv_buf, 16u, 8u, 8u, &tone) == 0);
    assert(y_buf[0] == 0u);
    assert(uv_buf[0] == 128u && uv_buf[1] == 128u);

    // 3b. Pure green primary chroma check (RGGB: c[0]=R, c[1]=G, c[2]=G, c[3]=B)
    memset(raw, 0x10u, sizeof(raw));
    for (uint32_t ry = 0u; ry < 16u; ++ry) {
        for (uint32_t rx = 0u; rx < 16u; ++rx) {
            uint32_t byte_off = (rx / 4u) * 5u + (rx % 4u);
            uint8_t is_g = ((ry & 1u) != (rx & 1u)) ? 1u : 0u;
            raw[ry * 32u + byte_off] = is_g ? 0xF0u : 0x10u;
        }
    }
    memset(&tone, 0, sizeof(tone));
    assert(enuma_cam_raw10_to_nv12(raw, 32u, 16u, 16u, ENUMA_CAM_BAYER_RGGB,
                                   y_buf, 16u, uv_buf, 16u, 8u, 8u, &tone) == 0);
    assert(uv_buf[0] < 96u && uv_buf[1] < 96u); // Green has low Cb and low Cr

    // 4. Regression (#22): real OV8856 1640x1232 RAW10 stride must equal sm8250_raw10_stride_bytes(1640)=2064
    const uint32_t hw_stride = sm8250_raw10_stride_bytes(ENUMA_CAMERA_FRONT_WIDTH);
    assert(hw_stride == ENUMA_CAMERA_FRONT_STRIDE);
    assert(hw_stride == 2064u);
    uint8_t *full_raw = (uint8_t *)calloc((size_t)ENUMA_CAMERA_FRONT_HEIGHT, hw_stride);
    uint8_t *out_y = (uint8_t *)calloc(1280u * 720u, 1u);
    uint8_t *out_uv = (uint8_t *)calloc(1280u * 360u, 1u);
    assert(full_raw && out_y && out_uv);
    memset(full_raw, 0x90u, (size_t)ENUMA_CAMERA_FRONT_HEIGHT * hw_stride);
    memset(&tone, 0, sizeof(tone));
    // Old 2048 stride (< 2050 min_raw_row) must be rejected with -4
    assert(enuma_cam_raw10_to_nv12(full_raw, 2048u,
                                   ENUMA_CAMERA_FRONT_WIDTH, ENUMA_CAMERA_FRONT_HEIGHT,
                                   ENUMA_CAM_BAYER_GRBG,
                                   out_y, 1280u, out_uv, 1280u, 1280u, 720u, &tone) == -4);
    // Fixed 2064 stride must succeed and produce valid full-range neutral luma/chroma
    assert(enuma_cam_raw10_to_nv12(full_raw, hw_stride,
                                   ENUMA_CAMERA_FRONT_WIDTH, ENUMA_CAMERA_FRONT_HEIGHT,
                                   ENUMA_CAM_BAYER_GRBG,
                                   out_y, 1280u, out_uv, 1280u, 1280u, 720u, &tone) == 0);
    assert(out_y[0] > 0u && out_y[0] < 255u);
    assert(out_y[1280u * 720u - 1u] == out_y[0]);
    assert(out_uv[0] == 128u && out_uv[1] == 128u);
    free(out_uv);
    free(out_y);
    free(full_raw);
    printf("[PASS] test_phase3_ring_and_demosaic\n");
}

static void test_ov50c40_rear_cphy_and_demosaic(void) {
    // 1. SM8250 CSIPHY v1.2.1 3-phase C-PHY (CSIPHY1, 3 trios) register verification
    struct mock_mmio_block mmio = { .size = SM8250_CSIPHY_SIZE };
    struct sm8250_mmio_ops ops = { &mmio, mock_block_rd32, mock_block_wr32, mock_delay_noop };
    struct sm8250_csiphy phy;
    struct sm8250_csiphy_cfg cfg = { SM8250_CSIPHY_CPHY_3PHASE, 3u, 1010u, 0u };
    assert(sm8250_csiphy_init(&phy, 1u, &ops, &cfg) == CAMSS_OK);
    assert(phy.streaming);
    assert(mmio.regs[CSIPHY_COMMON_LANE_EN / 4u] == 0x2Au);
    assert(mmio.regs[CSIPHY_COMMON_MODE_CFG / 4u] == 0x52u);
    assert(mmio.regs[CSIPHY_COMMON_CTRL0 / 4u] == 0x0Eu);
    assert(mmio.regs[0x015Cu / 4u] == 0x66u);
    assert(mmio.regs[0x0A8Cu / 4u] == 0xBFu);
    assert(mmio.regs[0x010Cu / 4u] == phy.settle_cnt);
    assert(mmio.regs[0x030Cu / 4u] == phy.settle_cnt);
    assert(mmio.regs[0x050Cu / 4u] == phy.settle_cnt);
    assert(sm8250_csiphy_deinit(&phy) == CAMSS_OK);

    // 2. OV50C40 4096x3072 RAW10 stride, pool fit, and 1-slot tear-free ring selector
    const uint32_t stride = sm8250_raw10_stride_bytes(ENUMA_CAMERA_REAR_WIDTH);
    assert(stride == ENUMA_CAMERA_REAR_STRIDE);
    assert(stride == 5120u);
    const uint32_t fbytes = sm8250_raw10_frame_bytes(ENUMA_CAMERA_REAR_WIDTH, ENUMA_CAMERA_REAR_HEIGHT);
    assert(fbytes == 15728640u);
    assert(fbytes <= ENUMA_CAMERA_FRAME_POOL_BYTES);
    assert(enuma_cam_ring_pick_next_slot(ENUMA_CAMERA_REAR_BUFFERS, ENUMA_CAM_SLOT_NONE, ENUMA_CAM_SLOT_NONE) == 0u);
    assert(enuma_cam_ring_pick_next_slot(ENUMA_CAMERA_REAR_BUFFERS, 0u, 0u) == ENUMA_CAM_SLOT_NONE);
    assert(enuma_cam_ring_pick_next_slot(ENUMA_CAMERA_REAR_BUFFERS, 0u, ENUMA_CAM_SLOT_NONE) == 0u);

    // 3. Full-size 4096x3072 RAW10 -> 1280x720 NV12 ASan+UBSan bounds & neutral color test
    uint8_t *raw = (uint8_t *)calloc((size_t)ENUMA_CAMERA_REAR_HEIGHT, stride);
    uint8_t *out_y = (uint8_t *)calloc(1280u * 720u, 1u);
    uint8_t *out_uv = (uint8_t *)calloc(1280u * 360u, 1u);
    assert(raw && out_y && out_uv);
    memset(raw, 0x80u, (size_t)ENUMA_CAMERA_REAR_HEIGHT * stride);
    EnumaCamTone tone;
    memset(&tone, 0, sizeof(tone));
    assert(enuma_cam_raw10_to_nv12(raw, stride,
                                   ENUMA_CAMERA_REAR_WIDTH, ENUMA_CAMERA_REAR_HEIGHT,
                                   ENUMA_CAM_BAYER_BGGR,
                                   out_y, 1280u, out_uv, 1280u, 1280u, 720u, &tone) == 0);
    assert(out_y[0] > 0u && out_y[0] < 255u);
    assert(out_uv[0] == 128u && out_uv[1] == 128u);
    free(out_uv);
    free(out_y);
    free(raw);
    printf("[PASS] test_ov50c40_rear_cphy_and_demosaic\n");
}

static void test_ae_exposure_and_gain_loop(void) {
    // Rear OV50C40: starts near VTS (0x0C50), dark frame (mean=21) ramps gain up to max 0x0900 (9.0x).
    uint32_t exp = 0x0C16u, gain = 0x0100u;
    for (int i = 0; i < 20; ++i) {
        (void)enuma_cam_ae_step(21u, 0x0040u, 0x0C50u, 0x0100u, 0x0900u, &exp, &gain);
    }
    assert(exp == 0x0C50u);
    assert(gain > 0x0400u && gain <= 0x0900u);

    // Bright frame (mean=120 > 92) lowers gain FIRST before lowering exposure.
    uint32_t prev_exp = exp, prev_gain = gain;
    assert(enuma_cam_ae_step(120u, 0x0040u, 0x0C50u, 0x0100u, 0x0900u, &exp, &gain));
    assert(gain < prev_gain && exp == prev_exp);

    // Front OV8856: exposure clamped below VTS (0x05EA -> 0x05E0), dark frame ramps gain up to 0x0480 (9.0x).
    uint32_t f_exp = 0x0400u, f_gain = 0x0100u;
    for (int i = 0; i < 16; ++i) {
        (void)enuma_cam_ae_step(24u, 0x0040u, 0x05E0u, 0x0080u, 0x0480u, &f_exp, &f_gain);
    }
    assert(f_exp == 0x05E0u);
    assert(f_gain > 0x0200u && f_gain <= 0x0480u);

    // Deadband [62, 92]: no change (balanced brightness without blowout).
    uint32_t d_exp = 0x0400u, d_gain = 0x0200u;
    assert(!enuma_cam_ae_step(77u, 0x0040u, 0x05E0u, 0x0080u, 0x0480u, &d_exp, &d_gain));
    assert(d_exp == 0x0400u && d_gain == 0x0200u);
    printf("[PASS] test_ae_exposure_and_gain_loop\n");
}

int main(void) {
    test_pm8008_regulator();
    test_sm8250_cci();
    test_camss_csiphy_and_rdi_ring();
    test_front_and_rear_cameras_h6isp();
    test_error_and_rollback_paths();
    test_phase3_ring_and_demosaic();
    test_ov50c40_rear_cphy_and_demosaic();
    test_ae_exposure_and_gain_loop();
    printf("ALL 8 CAMERA TEST SUITES PASSED!\n");
    return 0;
}
