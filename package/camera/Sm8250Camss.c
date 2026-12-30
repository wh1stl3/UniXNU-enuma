// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250 (kona) Camera Subsystem (CamSS) HAL: CCI I2C, CSIPHY v1.2.1, CSID-lite 480, IFE-lite 480 RDI.
#include "Sm8250Camss.h"

#define CAMSS_DEFAULT_POLL_LIMIT 2000u

// Exact CCI timing tables from .cache/firmware/fdt-live.dts (37.5 MHz source clock).
static const struct sm8250_cci_timing k_cci_timings[3] = {
    // SM8250_CCI_FREQ_100KHZ (qcom,i2c_standard_mode)
    { 0x00C9u, 0x00AEu, 0x00CCu, 0x00E7u, 0x0016u, 0x00A2u, 0x00E3u, 0u, 0x06u, 0x03u },
    // SM8250_CCI_FREQ_400KHZ (qcom,i2c_fast_mode)
    { 0x0026u, 0x0038u, 0x0028u, 0x0028u, 0x0016u, 0x0023u, 0x003Eu, 0u, 0x06u, 0x03u },
    // SM8250_CCI_FREQ_1000KHZ (qcom,i2c_fast_plus_mode)
    { 0x0010u, 0x0016u, 0x0011u, 0x0012u, 0x0010u, 0x000Fu, 0x0018u, 1u, 0x03u, 0x03u },
};

static void mmio_delay(const struct sm8250_mmio_ops *io, unsigned us) {
    if (io != NULL && io->delay_us != NULL) {
        io->delay_us(io->ctx, us);
    }
}

static bool mmio_ops_valid(const struct sm8250_mmio_ops *io) {
    return (io != NULL && io->rd32 != NULL && io->wr32 != NULL);
}

// ============================================================================
// 1. CCI I2C Master
// ============================================================================
const struct sm8250_cci_timing *sm8250_cci_get_timing(enum sm8250_cci_freq freq) {
    if ((unsigned)freq > (unsigned)SM8250_CCI_FREQ_1000KHZ) {
        return NULL;
    }
    return &k_cci_timings[(unsigned)freq];
}

int sm8250_cci_init(struct sm8250_cci *cci, uint8_t bus_id, const struct sm8250_mmio_ops *io) {
    if (cci == NULL || bus_id >= SM8250_CCI_BUS_COUNT || !mmio_ops_valid(io)) {
        return CAMSS_ERR_INVAL;
    }

    cci->io = *io;
    cci->bus_id = bus_id;
    cci->poll_limit = CAMSS_DEFAULT_POLL_LIMIT;
    cci->initialized = false;

    cci->hw_version = cci->io.rd32(cci->io.ctx, CCI_HW_VERSION);

    // Clear & unmask reset/queue/read/error IRQs (SM8250 i2c-qcom-cci v1.7).
    uint32_t irq_mask = 0x07111111u |
                        CCI_IRQ_STATUS_0_I2C_M0_ERROR |
                        CCI_IRQ_STATUS_0_I2C_M1_ERROR;
    cci->io.wr32(cci->io.ctx, CCI_IRQ_MASK_0, irq_mask);
    cci->io.wr32(cci->io.ctx, CCI_IRQ_CLEAR_0, 0xFFFFFFFFu);
    cci->io.wr32(cci->io.ctx, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);

    // Trigger global CCI reset and wait for RST_DONE.
    cci->io.wr32(cci->io.ctx, CCI_RESET_CMD, CCI_RESET_CMD_RMSK);

    bool rst_ok = false;
    for (unsigned i = 0u; i < cci->poll_limit; i++) {
        uint32_t st = cci->io.rd32(cci->io.ctx, CCI_IRQ_STATUS_0);
        if ((st & CCI_IRQ_STATUS_0_RST_DONE) != 0u) {
            cci->io.wr32(cci->io.ctx, CCI_IRQ_CLEAR_0, CCI_IRQ_STATUS_0_RST_DONE);
            cci->io.wr32(cci->io.ctx, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
            rst_ok = true;
            break;
        }
        mmio_delay(&cci->io, 10u);
    }
    if (!rst_ok) {
        return CAMSS_ERR_TIMEOUT;
    }

    cci->initialized = true;

    // Default both masters to 400 kHz fast mode.
    (void)sm8250_cci_configure_master(cci, 0u, SM8250_CCI_FREQ_400KHZ);
    (void)sm8250_cci_configure_master(cci, 1u, SM8250_CCI_FREQ_400KHZ);
    return CAMSS_OK;
}

int sm8250_cci_configure_master(struct sm8250_cci *cci, uint8_t master, enum sm8250_cci_freq freq) {
    if (cci == NULL || !cci->initialized || master >= SM8250_CCI_MASTER_COUNT) {
        return CAMSS_ERR_INVAL;
    }
    const struct sm8250_cci_timing *t = sm8250_cci_get_timing(freq);
    if (t == NULL) {
        return CAMSS_ERR_INVAL;
    }

    uint32_t scl_ctl = ((uint32_t)t->thigh << 16) | (uint32_t)t->tlow;
    uint32_t sda_ctl0 = ((uint32_t)t->tsu_sto << 16) | (uint32_t)t->tsu_sta;
    uint32_t sda_ctl1 = ((uint32_t)t->thd_dat << 16) | (uint32_t)t->thd_sta;
    uint32_t sda_ctl2 = (uint32_t)t->tbuf;
    uint32_t misc_ctl = ((uint32_t)t->scl_stretch_en << 8) |
                        ((uint32_t)t->trdhld << 4) | (uint32_t)t->tsp;

    cci->io.wr32(cci->io.ctx, CCI_I2C_M_SCL_CTL(master), scl_ctl);
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_SDA_CTL_0(master), sda_ctl0);
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_SDA_CTL_1(master), sda_ctl1);
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_SDA_CTL_2(master), sda_ctl2);
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_MISC_CTL(master), misc_ctl);
    return CAMSS_OK;
}

static void cci_reset_master(struct sm8250_cci *cci, uint8_t master) {
    cci->io.wr32(cci->io.ctx, CCI_HALT_REQ, (1u << master));
    mmio_delay(&cci->io, 1000u);
    cci->io.wr32(cci->io.ctx, CCI_RESET_CMD,
                 (master == 0u) ? 0x000003F1u : 0x0003F001u);
    for (unsigned r = 0u; r < 2000u; r++) {
        uint32_t rs = cci->io.rd32(cci->io.ctx, CCI_IRQ_STATUS_0);
        if (rs != 0u) {
            cci->io.wr32(cci->io.ctx, CCI_IRQ_CLEAR_0, rs);
            cci->io.wr32(cci->io.ctx, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
        }
        if ((rs & CCI_IRQ_STATUS_0_RST_DONE) != 0u) {
            break;
        }
        mmio_delay(&cci->io, 10u);
    }
}

static int cci_wait_irq(struct sm8250_cci *cci, uint8_t master, uint32_t done_bit) {
    uint32_t err_bit = (master == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_ERROR
                                      : CCI_IRQ_STATUS_0_I2C_M1_ERROR;
    unsigned limit = (cci->poll_limit != 0u) ? cci->poll_limit : CAMSS_DEFAULT_POLL_LIMIT;

    for (unsigned i = 0u; i < limit; i++) {
        uint32_t st = cci->io.rd32(cci->io.ctx, CCI_IRQ_STATUS_0);
        if (st != 0u) {
            cci->io.wr32(cci->io.ctx, CCI_IRQ_CLEAR_0, st);
            cci->io.wr32(cci->io.ctx, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
        }
        if ((st & err_bit) != 0u) {
            cci_reset_master(cci, master);
            return CAMSS_ERR_NACK;
        }
        if ((st & done_bit) != 0u) {
            return CAMSS_OK;
        }
        mmio_delay(&cci->io, 10u);
    }
    cci_reset_master(cci, master);
    return CAMSS_ERR_TIMEOUT;
}

int sm8250_cci_write_reg(struct sm8250_cci *cci, uint8_t master, uint8_t slave_addr7,
                         enum sm8250_cci_addr_width addr_w, uint16_t reg,
                         enum sm8250_cci_data_width data_w, uint16_t val) {
    if (cci == NULL || !cci->initialized || master >= SM8250_CCI_MASTER_COUNT ||
        slave_addr7 == 0u || slave_addr7 > 0x7Fu) {
        return CAMSS_ERR_INVAL;
    }
    if ((addr_w != SM8250_CCI_ADDR_8BIT && addr_w != SM8250_CCI_ADDR_16BIT) ||
        (data_w != SM8250_CCI_DATA_8BIT && data_w != SM8250_CCI_DATA_16BIT)) {
        return CAMSS_ERR_INVAL;
    }

    uint8_t payload[4];
    uint32_t payload_len = 0u;
    if (addr_w == SM8250_CCI_ADDR_16BIT) {
        payload[payload_len++] = (uint8_t)((reg >> 8) & 0xFFu);
    }
    payload[payload_len++] = (uint8_t)(reg & 0xFFu);
    if (data_w == SM8250_CCI_DATA_16BIT) {
        payload[payload_len++] = (uint8_t)((val >> 8) & 0xFFu);
    }
    payload[payload_len++] = (uint8_t)(val & 0xFFu);

    uint32_t done_bit = (master == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_Q0_DONE
                                       : CCI_IRQ_STATUS_0_I2C_M1_Q0_DONE;
    uint32_t err_bit = (master == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_ERROR
                                      : CCI_IRQ_STATUS_0_I2C_M1_ERROR;
    cci->io.wr32(cci->io.ctx, CCI_IRQ_CLEAR_0, done_bit | err_bit);
    cci->io.wr32(cci->io.ctx, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);

    // Word 0: SET_I2C_ADDR (bits [10:4] = 7-bit slave address on SM8250 CCI v1.7).
    uint32_t w0 = CCI_CMD_SET_I2C_ADDR | (((uint32_t)slave_addr7 & 0x7Fu) << 4);
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q0_LOAD_DATA(master), w0);

    // Word 1: I2C_WRITE opcode + payload_len in bits [7:4] + up to 3 bytes in bits [31:8].
    uint32_t w1 = CCI_CMD_I2C_WRITE | ((payload_len & 0xFu) << 4);
    uint32_t word_cnt = 2u;
    for (uint32_t i = 0u; i < payload_len && i < 3u; i++) {
        w1 |= ((uint32_t)payload[i] << (8u + (i * 8u)));
    }
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q0_LOAD_DATA(master), w1);

    if (payload_len > 3u) {
        uint32_t w2 = (uint32_t)payload[3];
        cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q0_LOAD_DATA(master), w2);
        word_cnt = 3u;
    }

    // Final word: REPORT command to fire Q0_DONE IRQ.
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q0_LOAD_DATA(master), CCI_CMD_REPORT | (1u << 8));
    word_cnt++;

    uint32_t exec_cnt = cci->io.rd32(cci->io.ctx, CCI_I2C_M_Q_CUR_WORD_CNT(master, 0u));
    if (exec_cnt == 0u) exec_cnt = word_cnt;
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q0_EXEC_WORD_CNT(master), exec_cnt);
    cci->io.wr32(cci->io.ctx, CCI_QUEUE_START,
                 (master == 0u) ? CCI_QUEUE_START_M0_Q0 : CCI_QUEUE_START_M1_Q0);

    return cci_wait_irq(cci, master, done_bit);
}

int sm8250_cci_read_reg(struct sm8250_cci *cci, uint8_t master, uint8_t slave_addr7,
                        enum sm8250_cci_addr_width addr_w, uint16_t reg,
                        enum sm8250_cci_data_width data_w, uint16_t *out_val) {
    if (cci == NULL || !cci->initialized || master >= SM8250_CCI_MASTER_COUNT ||
        slave_addr7 == 0u || slave_addr7 > 0x7Fu || out_val == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if ((addr_w != SM8250_CCI_ADDR_8BIT && addr_w != SM8250_CCI_ADDR_16BIT) ||
        (data_w != SM8250_CCI_DATA_8BIT && data_w != SM8250_CCI_DATA_16BIT)) {
        return CAMSS_ERR_INVAL;
    }

    // Phase 1 (Queue 0): write register address (1 or 2 bytes, big-endian).
    uint32_t q0_done = (master == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_Q0_DONE
                                      : CCI_IRQ_STATUS_0_I2C_M1_Q0_DONE;
    uint32_t rd_done = (master == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_RD_DONE
                                      : CCI_IRQ_STATUS_0_I2C_M1_RD_DONE;
    uint32_t err_bit = (master == 0u) ? CCI_IRQ_STATUS_0_I2C_M0_ERROR
                                      : CCI_IRQ_STATUS_0_I2C_M1_ERROR;
    cci->io.wr32(cci->io.ctx, CCI_IRQ_CLEAR_0, q0_done | rd_done | err_bit);
    cci->io.wr32(cci->io.ctx, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);

    uint32_t w0 = CCI_CMD_SET_I2C_ADDR | (((uint32_t)slave_addr7 & 0x7Fu) << 4);
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q_LOAD_DATA(master, 0u), w0);

    uint32_t addr_len = (uint32_t)addr_w;
    uint32_t w1 = CCI_CMD_I2C_WRITE | ((addr_len & 0xFu) << 4);
    if (addr_w == SM8250_CCI_ADDR_16BIT) {
        w1 |= ((uint32_t)((reg >> 8) & 0xFFu) << 8);
        w1 |= ((uint32_t)(reg & 0xFFu) << 16);
    } else {
        w1 |= ((uint32_t)(reg & 0xFFu) << 8);
    }
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q_LOAD_DATA(master, 0u), w1);
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q_LOAD_DATA(master, 0u), CCI_CMD_REPORT | (1u << 8));
    uint32_t exec_q0 = cci->io.rd32(cci->io.ctx, CCI_I2C_M_Q_CUR_WORD_CNT(master, 0u));
    if (exec_q0 == 0u) exec_q0 = 3u;
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q_EXEC_WORD_CNT(master, 0u), exec_q0);
    cci->io.wr32(cci->io.ctx, CCI_QUEUE_START,
                 (master == 0u) ? CCI_QUEUE_START_M0_Q0 : CCI_QUEUE_START_M1_Q0);

    int rc = cci_wait_irq(cci, master, q0_done);
    if (rc != CAMSS_OK) {
        return rc;
    }

    // Phase 2 (Queue 1): read data_w bytes.
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q_LOAD_DATA(master, 1u), w0);
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q_LOAD_DATA(master, 1u),
                 CCI_CMD_I2C_READ | (((uint32_t)data_w & 0xFu) << 4));
    uint32_t exec_q1 = cci->io.rd32(cci->io.ctx, CCI_I2C_M_Q_CUR_WORD_CNT(master, 1u));
    if (exec_q1 == 0u) exec_q1 = 2u;
    cci->io.wr32(cci->io.ctx, CCI_I2C_M_Q_EXEC_WORD_CNT(master, 1u), exec_q1);
    cci->io.wr32(cci->io.ctx, CCI_QUEUE_START,
                 (master == 0u) ? CCI_QUEUE_START_M0_Q1 : CCI_QUEUE_START_M1_Q1);

    rc = cci_wait_irq(cci, master, rd_done);
    if (rc != CAMSS_OK) {
        return rc;
    }

    // On SM8250 CCI v1.7, byte 0 of the first READ_DATA word echoes the slave address.
    uint32_t raw = cci->io.rd32(cci->io.ctx, CCI_I2C_M_READ_DATA(master));
    if (data_w == SM8250_CCI_DATA_16BIT) {
        uint8_t hi = (uint8_t)((raw >> 8) & 0xFFu);
        uint8_t lo = (uint8_t)((raw >> 16) & 0xFFu);
        *out_val = (uint16_t)(((uint16_t)hi << 8) | lo);
    } else {
        *out_val = (uint16_t)((raw >> 8) & 0xFFu);
    }
    return CAMSS_OK;
}

int sm8250_cci_write_table(struct sm8250_cci *cci, uint8_t master, uint8_t slave_addr7,
                           enum sm8250_cci_addr_width addr_w,
                           enum sm8250_cci_data_width data_w,
                           const struct sm8250_cci_reg_op *table, size_t count) {
    if (table == NULL && count > 0u) {
        return CAMSS_ERR_INVAL;
    }
    for (size_t i = 0u; i < count; i++) {
        int rc = sm8250_cci_write_reg(cci, master, slave_addr7, addr_w,
                                      table[i].reg, data_w, table[i].val);
        if (rc != CAMSS_OK) {
            return rc;
        }
        if (table[i].delay_us > 0u) {
            mmio_delay(&cci->io, table[i].delay_us);
        }
    }
    return CAMSS_OK;
}

// ============================================================================
// 2. SM8250 CSIPHY v1.2.1 (D-PHY & C-PHY 3-phase)
// ============================================================================
uint8_t sm8250_csiphy_calc_settle_cnt(uint32_t link_freq_mhz, enum sm8250_csiphy_mode mode) {
    if (link_freq_mhz == 0u) {
        return 0x18u;
    }
    // CSIPHY timer clock on SM8250 is 300 MHz (0x11e1a300 in fdt-live.dts).
    // C-PHY 3-phase uses shorter HS settle window than D-PHY.
    uint32_t settle = 0u;
    if (mode == SM8250_CSIPHY_CPHY_3PHASE) {
        settle = (link_freq_mhz >= 1500u) ? 0x12u : 0x18u;
    } else {
        // T_HS_SETTLE = (85ns + 6*UI) / 3.333ns - 6 at 300 MHz timer.
        uint32_t ui_ticks = (6u * 300u) / link_freq_mhz;
        settle = (25u + ui_ticks > 6u) ? (25u + ui_ticks - 6u) : 0x10u;
        if (settle < 0x10u) {
            settle = 0x10u;
        }
        if (settle > 0x7Fu) {
            settle = 0x7Fu;
        }
    }
    return (uint8_t)settle;
}

int sm8250_csiphy_init(struct sm8250_csiphy *phy, uint8_t phy_id,
                       const struct sm8250_mmio_ops *io,
                       const struct sm8250_csiphy_cfg *cfg) {
    if (phy == NULL || !mmio_ops_valid(io) || cfg == NULL || phy_id > 5u) {
        return CAMSS_ERR_INVAL;
    }
    if (cfg->mode == SM8250_CSIPHY_DPHY) {
        if (cfg->num_lanes < 1u || cfg->num_lanes > 4u) {
            return CAMSS_ERR_INVAL;
        }
    } else if (cfg->mode == SM8250_CSIPHY_CPHY_3PHASE) {
        if (cfg->num_lanes < 1u || cfg->num_lanes > 3u) {
            return CAMSS_ERR_INVAL;
        }
    } else {
        return CAMSS_ERR_INVAL;
    }

    phy->io = *io;
    phy->phy_id = phy_id;
    phy->mode = cfg->mode;
    phy->settle_cnt = sm8250_csiphy_calc_settle_cnt(cfg->link_freq_mhz, cfg->mode);

    uint8_t lane_mask = cfg->lane_mask;
    if (lane_mask == 0u) {
        if (cfg->mode == SM8250_CSIPHY_DPHY) {
            // Data lanes [0..num_lanes-1] plus clock lane (bit 4) on D-PHY.
            lane_mask = (uint8_t)(((1u << cfg->num_lanes) - 1u) | (1u << 4));
        } else {
            // 3-phase C-PHY trios have embedded clock: bits [0..num_lanes-1].
            lane_mask = (uint8_t)((1u << cfg->num_lanes) - 1u);
        }
    }
    phy->active_lane_mask = lane_mask;

    // 1. Assert & release CSIPHY software reset.
    phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CTRL0, CSIPHY_CTRL0_SW_RESET);
    mmio_delay(&phy->io, 6000u);
    phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CTRL0, 0u);

    // 2. Enable active lanes in CTRL5 (0x814), power up CTRL6 (0x818), mode CTRL7 (0x81C).
    //    D-PHY uses clock bit 0x80 + even bits (1 << (2*l));
    //    3-phase C-PHY uses odd bits (1 << (2*l + 1)) with no clock lane (cam_csiphy_core.c).
    uint32_t ctrl5 = 0u;
    if (cfg->mode == SM8250_CSIPHY_CPHY_3PHASE) {
        for (uint8_t l = 0u; l < 3u; l++) {
            if ((lane_mask & (1u << l)) != 0u) {
                ctrl5 |= (1u << ((2u * l) + 1u));
            }
        }
    } else {
        ctrl5 = 0x80u;
        for (uint8_t l = 0u; l < 4u; l++) {
            if ((lane_mask & (1u << l)) != 0u) {
                ctrl5 |= (1u << (2u * l));
            }
        }
    }
    phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_LANE_EN, ctrl5);
    phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_PWRDN_B, 1u);
    phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_MODE_CFG,
                 (cfg->mode == SM8250_CSIPHY_CPHY_3PHASE) ? CSIPHY_MODE_CPHY_3PHASE
                                                          : CSIPHY_MODE_DPHY);
    if (cfg->mode == SM8250_CSIPHY_CPHY_3PHASE) {
        phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CTRL0, 0x03u);
        mmio_delay(&phy->io, 1000u);
        phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CTRL0, CSIPHY_CTRL0_CPHY_ENABLE);

        // Configure SM8250 v1.2.1 3-phase C-PHY trios (cam_csiphy_1_2_1_hwreg.h).
        for (uint8_t t = 0u; t < cfg->num_lanes; t++) {
            uint32_t b = 0x0100u + ((uint32_t)t * CSIPHY_LANE_STRIDE);
            uint32_t aux = 0x0980u + ((uint32_t)t * 0x0100u);
            uint32_t aux14 = (t == 1u) ? 0x00u : 0x08u;
            uint32_t aux18 = (t == 1u) ? 0x1Fu : 0x1Au;
            uint32_t aux0c = (t == 1u) ? 0xBFu : 0xAFu;
            phy->io.wr32(phy->io.ctx, aux + 0x10u, 0x00u);
            phy->io.wr32(phy->io.ctx, aux + 0x14u, 0x00u);
            phy->io.wr32(phy->io.ctx, aux + 0x18u, 0x00u);
            phy->io.wr32(phy->io.ctx, aux + 0x10u, 0x08u);
            phy->io.wr32(phy->io.ctx, aux + 0x14u, aux14);
            phy->io.wr32(phy->io.ctx, aux + 0x18u, aux18);
            phy->io.wr32(phy->io.ctx, aux + 0x0Cu, aux0c);
            phy->io.wr32(phy->io.ctx, b + 0x68u, 0xACu);
            phy->io.wr32(phy->io.ctx, b + 0x04u, 0x06u);
            phy->io.wr32(phy->io.ctx, b + 0x0Cu, phy->settle_cnt);
            phy->io.wr32(phy->io.ctx, b + 0x08u, 0x00u);
            phy->io.wr32(phy->io.ctx, b + 0x14u, 0x20u);
            phy->io.wr32(phy->io.ctx, b + 0x50u, 0x00u);
            phy->io.wr32(phy->io.ctx, b + 0x88u, 0x00u);
            phy->io.wr32(phy->io.ctx, b + 0x8Cu, 0x7Fu);
            phy->io.wr32(phy->io.ctx, b + 0x90u, 0x7Fu);
            phy->io.wr32(phy->io.ctx, b + 0x18u, 0x3Eu);
            phy->io.wr32(phy->io.ctx, b + 0x1Cu, 0x41u);
            phy->io.wr32(phy->io.ctx, b + 0x20u, 0x41u);
            phy->io.wr32(phy->io.ctx, b + 0x24u, 0x7Fu);
            phy->io.wr32(phy->io.ctx, b + 0x28u, 0x00u);
            phy->io.wr32(phy->io.ctx, b + 0x2Cu, 0x00u);
            phy->io.wr32(phy->io.ctx, b + 0x60u, 0x02u);
            phy->io.wr32(phy->io.ctx, b + 0xCCu, 0x41u);
            phy->io.wr32(phy->io.ctx, b + 0x64u, 0x33u);
            phy->io.wr32(phy->io.ctx, b + 0xDCu, 0x50u);
            phy->io.wr32(phy->io.ctx, aux + 0x40u, 0x80u);
            phy->io.wr32(phy->io.ctx, aux + 0x44u, 0x7Du);
            phy->io.wr32(phy->io.ctx, aux + 0x48u, 0x7Fu);
            phy->io.wr32(phy->io.ctx, aux + 0x04u, 0x20u);
            phy->io.wr32(phy->io.ctx, aux + 0x08u, 0x05u);
            phy->io.wr32(phy->io.ctx, aux + 0x00u, 0x60u);
            phy->io.wr32(phy->io.ctx, aux + 0x30u, 0x01u);
            /* Apply data_rate_delta_table_1_2_1 (<= 5.7 Gbps C-PHY). */
            phy->io.wr32(phy->io.ctx, b + 0x5Cu, 0x66u);
            phy->io.wr32(phy->io.ctx, aux + 0x34u, 0x03u);
            phy->io.wr32(phy->io.ctx, b + 0x44u, 0x22u);
            phy->io.wr32(phy->io.ctx, b + 0x6Cu, 0xADu);
            phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CTRL0, CSIPHY_CTRL0_CPHY_ENABLE);
        }

        // 4. Mask PHY IRQs (offsets 0x82C..0x854).
        for (uint32_t n = 11u; n < 22u; n++) {
            phy->io.wr32(phy->io.ctx, 0x800u + 4u * n, 0u);
        }

        phy->streaming = true;
        return CAMSS_OK;
    }
    phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CTRL0, 0u);

    // 3. Configure SM8250 gen2 data lanes (0..3) and clock lane (0x700 + 0xC80).
    for (uint8_t l = 0u; l < 4u; l++) {
        uint32_t b = (uint32_t)l * CSIPHY_LANE_STRIDE;
        uint32_t aux = CSIPHY_LN_AUX_BASE(l);
        phy->io.wr32(phy->io.ctx, b + 0x30u, 0x00u);
        phy->io.wr32(phy->io.ctx, aux + 0x00u, 0x05u);
        phy->io.wr32(phy->io.ctx, aux + 0x08u, 0x10u);
        phy->io.wr32(phy->io.ctx, aux + 0x04u, 0x00u);
        phy->io.wr32(phy->io.ctx, aux + 0x04u, 0x07u);
        phy->io.wr32(phy->io.ctx, b + 0x04u, 0x0Cu);
        phy->io.wr32(phy->io.ctx, b + 0x2Cu, 0x01u);
        phy->io.wr32(phy->io.ctx, b + 0x34u, 0x07u);
        phy->io.wr32(phy->io.ctx, b + 0x10u, 0x02u);
        phy->io.wr32(phy->io.ctx, b + 0x1Cu, 0x08u);
        phy->io.wr32(phy->io.ctx, b + 0x3Cu, 0xB8u);
        phy->io.wr32(phy->io.ctx, b + 0x08u, phy->settle_cnt);
        phy->io.wr32(phy->io.ctx, b + 0x00u, 0x8Du);
        phy->io.wr32(phy->io.ctx, b + 0x38u, 0xFEu);
        phy->io.wr32(phy->io.ctx, b + 0x14u, 0x60u);
        phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CTRL0, CSIPHY_CTRL0_ENABLE);
        phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CFG_DONE, 0x01u);
    }
    if (cfg->mode == SM8250_CSIPHY_DPHY) {
        uint32_t cb = CSIPHY_CLK_LN_BASE;
        uint32_t caux = CSIPHY_CLK_LN_AUX_BASE;
        phy->io.wr32(phy->io.ctx, cb + 0x30u, 0x00u);
        phy->io.wr32(phy->io.ctx, caux + 0x00u, 0x05u);
        phy->io.wr32(phy->io.ctx, caux + 0x08u, 0x10u);
        phy->io.wr32(phy->io.ctx, caux + 0x04u, 0x00u);
        phy->io.wr32(phy->io.ctx, caux + 0x04u, 0x07u);
        phy->io.wr32(phy->io.ctx, cb + 0x04u, 0x0Cu);
        phy->io.wr32(phy->io.ctx, cb + 0x2Cu, 0x01u);
        phy->io.wr32(phy->io.ctx, cb + 0x34u, 0x07u);
        phy->io.wr32(phy->io.ctx, cb + 0x10u, 0x02u);
        phy->io.wr32(phy->io.ctx, cb + 0x1Cu, 0x08u);
        phy->io.wr32(phy->io.ctx, cb + 0x3Cu, 0xB8u);
        phy->io.wr32(phy->io.ctx, cb + 0x08u, phy->settle_cnt);
        phy->io.wr32(phy->io.ctx, cb + 0x00u, 0x80u);
        phy->io.wr32(phy->io.ctx, cb + 0x0Cu, 0xA5u);
        phy->io.wr32(phy->io.ctx, cb + 0x38u, 0x1Fu);
        phy->io.wr32(phy->io.ctx, cb + 0x14u, 0x60u);
        phy->io.wr32(phy->io.ctx, cb + 0x28u, 0x04u);
        phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CTRL0, CSIPHY_CTRL0_ENABLE);
        phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_CFG_DONE, 0x01u);
    }

    // 4. Mask PHY IRQs (offsets 0x82C..0x854).
    for (uint32_t n = 11u; n < 22u; n++) {
        phy->io.wr32(phy->io.ctx, 0x800u + 4u * n, 0u);
    }

    phy->streaming = true;
    return CAMSS_OK;
}

int sm8250_csiphy_deinit(struct sm8250_csiphy *phy) {
    if (phy == NULL || !mmio_ops_valid(&phy->io)) {
        return CAMSS_ERR_INVAL;
    }
    phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_LANE_EN, 0u);
    phy->io.wr32(phy->io.ctx, CSIPHY_COMMON_PWRDN_B, 0u);
    phy->active_lane_mask = 0u;
    phy->streaming = false;
    return CAMSS_OK;
}

// ============================================================================
// 3. SM8250 CSID-lite 480 + IFE-lite 480 RDI RAW10 4-Frame Ring Buffer
// ============================================================================
uint32_t sm8250_raw10_stride_bytes(uint32_t width) {
    if (width == 0u) {
        return 0u;
    }
    // MIPI RAW10 packs 4 pixels into 5 bytes.
    uint32_t packed = ((width * 10u) + 7u) / 8u;
    return (packed + (SM8250_CAMSS_DMA_ALIGN - 1u)) & ~(SM8250_CAMSS_DMA_ALIGN - 1u);
}

uint32_t sm8250_raw10_frame_bytes(uint32_t width, uint32_t height) {
    if (width == 0u || height == 0u) {
        return 0u;
    }
    uint32_t stride = sm8250_raw10_stride_bytes(width);
    if (stride > (UINT32_MAX / height)) {
        return 0u;
    }
    return stride * height;
}

int sm8250_rdi_pipe_init(struct sm8250_camss_rdi_pipe *pipe,
                         const struct sm8250_mmio_ops *csid_io,
                         const struct sm8250_mmio_ops *ife_io) {
    if (pipe == NULL || !mmio_ops_valid(csid_io) || !mmio_ops_valid(ife_io)) {
        return CAMSS_ERR_INVAL;
    }

    for (size_t i = 0u; i < sizeof(*pipe); i++) {
        ((uint8_t *)pipe)[i] = 0u;
    }
    pipe->csid_io = *csid_io;
    pipe->ife_io = *ife_io;
    pipe->poll_limit = CAMSS_DEFAULT_POLL_LIMIT;
    return CAMSS_OK;
}

int sm8250_rdi_ring_bind(struct sm8250_camss_rdi_pipe *pipe,
                         const struct sm8250_rdi_format *fmt,
                         const uint64_t iovas[SM8250_CAMSS_RING_FRAMES],
                         uint32_t buf_size_bytes) {
    if (pipe == NULL || fmt == NULL || iovas == NULL || pipe->streaming) {
        return CAMSS_ERR_INVAL;
    }
    if (fmt->width == 0u || fmt->height == 0u || fmt->width > 16384u || fmt->height > 16384u ||
        fmt->vc > 3u || fmt->phy_sel > 5u || fmt->num_lanes == 0u || fmt->num_lanes > 4u) {
        return CAMSS_ERR_INVAL;
    }

    uint32_t stride = sm8250_raw10_stride_bytes(fmt->width);
    uint32_t required = sm8250_raw10_frame_bytes(fmt->width, fmt->height);
    if (required == 0u || buf_size_bytes < required) {
        return CAMSS_ERR_INVAL;
    }

    for (uint8_t i = 0u; i < SM8250_CAMSS_RING_FRAMES; i++) {
        if (iovas[i] == 0ULL || (iovas[i] & (SM8250_CAMSS_DMA_ALIGN - 1u)) != 0ULL) {
            return CAMSS_ERR_INVAL;
        }
        // Check for duplicate buffer addresses.
        for (uint8_t j = 0u; j < i; j++) {
            if (iovas[j] == iovas[i]) {
                return CAMSS_ERR_INVAL;
            }
        }
    }

    pipe->fmt = *fmt;
    pipe->active_slot = 0u;
    pipe->ready_head = 0u;
    pipe->ready_count = 0u;
    pipe->frame_seq = 0u;
    pipe->dropped_frames = 0u;
    pipe->overflow_count = 0u;

    for (uint8_t i = 0u; i < SM8250_CAMSS_RING_FRAMES; i++) {
        pipe->ring[i].iova = iovas[i];
        pipe->ring[i].size_bytes = required;
        pipe->ring[i].width = fmt->width;
        pipe->ring[i].height = fmt->height;
        pipe->ring[i].stride_bytes = stride;
        pipe->ring[i].sequence = 0u;
        pipe->ring[i].timestamp_ns = 0ULL;
        pipe->ring[i].slot_index = i;
        pipe->ring[i].state = SM8250_RDI_BUF_QUEUED;
    }

    pipe->ring_bound = true;
    return CAMSS_OK;
}

static void ife_program_wm0_slot(struct sm8250_camss_rdi_pipe *pipe, uint8_t slot) {
    const struct sm8250_rdi_frame *f = &pipe->ring[slot];
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_FRAME_INCR, f->size_bytes);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_IMAGE_ADDR, (uint32_t)(f->iova & 0xFFFFFFFFULL));
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_REG_UPDATE, 1u);
}

int sm8250_rdi_pipe_start(struct sm8250_camss_rdi_pipe *pipe) {
    if (pipe == NULL || !pipe->ring_bound || pipe->streaming) {
        return CAMSS_ERR_INVAL;
    }

    // 1. Reset CSID-lite0 and wait for TOP_IRQ_RST_DONE.
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_TOP_IRQ_CLEAR, CSID_TOP_IRQ_RST_DONE);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_IRQ_CMD, 1u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_TOP_IRQ_MASK, CSID_TOP_IRQ_RST_DONE);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RST_STROBES, CSID_RST_STROBES_SW_RST);

    unsigned limit = (pipe->poll_limit != 0u) ? pipe->poll_limit : CAMSS_DEFAULT_POLL_LIMIT;
    bool rst_done = false;
    for (unsigned i = 0u; i < limit; i++) {
        if ((pipe->csid_io.rd32(pipe->csid_io.ctx, CSID_TOP_IRQ_STATUS) & CSID_TOP_IRQ_RST_DONE) != 0u) {
            pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_TOP_IRQ_CLEAR, CSID_TOP_IRQ_RST_DONE);
            pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_IRQ_CMD, 1u);
            rst_done = true;
            break;
        }
        mmio_delay(&pipe->csid_io, 10u);
    }
    if (!rst_done) {
        return CAMSS_ERR_TIMEOUT;
    }

    // 2. Configure CSID-lite0 CSI2 RX (phy_sel, lane count, D-PHY/C-PHY mode, DL0..3 map 0x3210).
    uint32_t rx_cfg0 = ((uint32_t)(pipe->fmt.num_lanes - 1u) & 0x3u) |
                       (0x3210u << 4) |
                       (((uint32_t)pipe->fmt.phy_sel & 0x7u) << 20) |
                       ((pipe->fmt.phy_mode == SM8250_CSIPHY_CPHY_3PHASE) ? (1u << 24) : 0u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_CSI2_RX_IRQ_MASK, 0x0FFFFFFFu);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_CSI2_RX_CFG0, rx_cfg0);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_CSI2_RX_CFG1, (1u << 0) | (1u << 6));
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_CSI2_RX_CAPTURE_CTRL,
                       0x03u | (((uint32_t)pipe->fmt.mipi_dt & 0x3Fu) << 4));
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_CSI2_RX_IRQ_CLEAR, 0x0FFFFFFFu);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_IRQ_CMD, 1u);

    // 3. Configure CSID-lite0 RDI0 path for MIPI RAW10 (DT=0x2B, VC).
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_IRQ_MASK, 0x00007FFFu);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_RPP_VCROP, 0u);
    uint32_t rdi_cfg0 = (1u << 0) | (1u << 1) | (1u << 2) | (0xFu << 12) |
                        ((uint32_t)pipe->fmt.mipi_dt << 16) |
                        ((uint32_t)pipe->fmt.vc << 22);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_CFG0, rdi_cfg0);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_CFG1, 2u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_FRM_DROP_PERIOD, 1u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_FRM_DROP_PATTERN, 0u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_IRQ_SUBSPL_PERIOD, 1u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_IRQ_SUBSPL_PATTERN, 0u);

    // 4. Reset & configure IFE-lite0 WM0 for RAW10 packed DMA and program slot 0.
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_TOP_IRQ_MASK, IFE_LITE_TOP_IRQ_RST_ACK);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_GLOBAL_RESET_CMD, (1u << 1));
    bool ife_rst = false;
    for (unsigned i = 0u; i < limit; i++) {
        if ((pipe->ife_io.rd32(pipe->ife_io.ctx, IFE_LITE_TOP_IRQ_STATUS) & IFE_LITE_TOP_IRQ_RST_ACK) != 0u) {
            ife_rst = true;
            break;
        }
        mmio_delay(&pipe->ife_io, 10u);
    }
    if (!ife_rst) {
        return CAMSS_ERR_TIMEOUT;
    }
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_TOP_IRQ_CLEAR, IFE_LITE_TOP_IRQ_RST_ACK);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_TOP_IRQ_CMD, 1u);

    uint32_t stride = pipe->ring[0].stride_bytes;
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_BUS_CGC_OVRD, 0x03FFFFFFu);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_BURST_LIMIT, 0xFu);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_IMAGE_CFG_0, 0xFFFFu);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_IMAGE_CFG_2, stride);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_PACKER_CFG, IFE_LITE_WM0_PACKER_RAW10);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_FRMDROP_PERIOD, 0u);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_FRMDROP_PATTERN, 1u);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_IRQ_SUBSPL_PERIOD, 0u);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_IRQ_SUBSPL_PATTERN, 1u);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_CFG, IFE_LITE_WM0_CFG_EN);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_TOP_IRQ_MASK,
                      IFE_LITE_TOP_IRQ_RST_ACK | IFE_LITE_TOP_IRQ_BUS);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_BUS_WR_IRQ_CLEAR0, 0xFFFFFFFFu);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_BUS_WR_IRQ_CMD, 1u);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_BUS_WR_IRQ_MASK0,
                      IFE_LITE_IRQ_RUP_DONE | IFE_LITE_IRQ_WM0_FRAME_DONE | IFE_LITE_IRQ_WM0_OVERFLOW);

    pipe->active_slot = 0u;
    ife_program_wm0_slot(pipe, pipe->active_slot);

    // 5. Resume CSID-lite0 RDI0 at next frame boundary, then enable path bit 31.
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_CTRL, 0u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_CTRL, CSID_RDI0_CTRL_RESUME_AT_FRAME);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_CFG0, rdi_cfg0 | (1u << 31));

    pipe->streaming = true;
    return CAMSS_OK;
}

int sm8250_rdi_pipe_stop(struct sm8250_camss_rdi_pipe *pipe) {
    if (pipe == NULL || !mmio_ops_valid(&pipe->csid_io) || !mmio_ops_valid(&pipe->ife_io)) {
        return CAMSS_ERR_INVAL;
    }

    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_CTRL, CSID_RDI0_CTRL_HALT_IMMEDIATE);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_CFG0, 0u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_RDI0_IRQ_MASK, 0u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_CSI2_RX_CAPTURE_CTRL, 0u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_CSI2_RX_CFG0, 0u);
    pipe->csid_io.wr32(pipe->csid_io.ctx, CSID_CSI2_RX_IRQ_MASK, 0u);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_WM0_CFG, 0u);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_BUS_WR_IRQ_MASK0, 0u);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_TOP_IRQ_MASK, 0u);
    pipe->streaming = false;
    return CAMSS_OK;
}

int sm8250_rdi_pipe_handle_irq(struct sm8250_camss_rdi_pipe *pipe, uint64_t now_ns) {
    if (pipe == NULL || !pipe->streaming) {
        return CAMSS_ERR_STATE;
    }

    uint32_t st = pipe->ife_io.rd32(pipe->ife_io.ctx, IFE_LITE_BUS_WR_IRQ_STATUS0);
    if (st == 0u) {
        return 0;
    }
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_BUS_WR_IRQ_CLEAR0, st);
    pipe->ife_io.wr32(pipe->ife_io.ctx, IFE_LITE_BUS_WR_IRQ_CMD, 1u);

    if ((st & IFE_LITE_IRQ_WM0_OVERFLOW) != 0u) {
        pipe->overflow_count++;
    }

    if ((st & IFE_LITE_IRQ_WM0_FRAME_DONE) == 0u) {
        return 0;
    }

    uint8_t cur = pipe->active_slot;
    // Find next distinct QUEUED slot in round-robin order (never reuse cur while completing it).
    uint8_t next = cur;
    bool found_next = false;
    for (uint8_t step = 1u; step < SM8250_CAMSS_RING_FRAMES; step++) {
        uint8_t cand = (uint8_t)((cur + step) % SM8250_CAMSS_RING_FRAMES);
        if (pipe->ring[cand].state == SM8250_RDI_BUF_QUEUED) {
            next = cand;
            found_next = true;
            break;
        }
    }

    if (!found_next) {
        // No free QUEUED buffer available: drop frame and keep writing into cur slot.
        pipe->dropped_frames++;
        ife_program_wm0_slot(pipe, cur);
        return 0;
    }

    // Complete current slot as READY.
    pipe->frame_seq++;
    pipe->ring[cur].sequence = pipe->frame_seq;
    pipe->ring[cur].timestamp_ns = now_ns;
    pipe->ring[cur].state = SM8250_RDI_BUF_READY;
    if (pipe->ready_count == 0u) {
        pipe->ready_head = cur;
    }
    pipe->ready_count++;

    // Advance DMA to next QUEUED slot.
    pipe->active_slot = next;
    ife_program_wm0_slot(pipe, pipe->active_slot);
    return 1;
}

int sm8250_rdi_ring_dequeue(struct sm8250_camss_rdi_pipe *pipe, struct sm8250_rdi_frame *out_frame) {
    if (pipe == NULL || out_frame == NULL || !pipe->ring_bound) {
        return CAMSS_ERR_INVAL;
    }
    if (pipe->ready_count == 0u) {
        return CAMSS_ERR_AGAIN;
    }

    // Locate oldest READY frame (minimum sequence number among READY slots).
    uint8_t best = SM8250_CAMSS_RING_FRAMES;
    uint32_t best_seq = UINT32_MAX;
    for (uint8_t i = 0u; i < SM8250_CAMSS_RING_FRAMES; i++) {
        if (pipe->ring[i].state == SM8250_RDI_BUF_READY && pipe->ring[i].sequence <= best_seq) {
            best_seq = pipe->ring[i].sequence;
            best = i;
        }
    }
    if (best >= SM8250_CAMSS_RING_FRAMES) {
        return CAMSS_ERR_AGAIN;
    }

    pipe->ring[best].state = SM8250_RDI_BUF_IN_USE;
    pipe->ready_count--;
    *out_frame = pipe->ring[best];
    return CAMSS_OK;
}

int sm8250_rdi_ring_requeue(struct sm8250_camss_rdi_pipe *pipe, uint8_t slot_index) {
    if (pipe == NULL || !pipe->ring_bound || slot_index >= SM8250_CAMSS_RING_FRAMES) {
        return CAMSS_ERR_INVAL;
    }
    if (pipe->ring[slot_index].state != SM8250_RDI_BUF_IN_USE) {
        return CAMSS_ERR_STATE;
    }
    pipe->ring[slot_index].state = SM8250_RDI_BUF_QUEUED;
    return CAMSS_OK;
}
