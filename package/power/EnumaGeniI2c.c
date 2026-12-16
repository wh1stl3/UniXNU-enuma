// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal polled-FIFO 8-bit I2C helper over Qualcomm QUPv3 GENI SE for enuma (SM8250-AC).
#include "EnumaGeniI2c.h"

#define GENI_STATUS_M_ACTIVE        (1u << 0)
#define GENI_M_OPCODE_SHIFT         27u
#define GENI_I2C_OP_WRITE           1u
#define GENI_I2C_OP_READ            2u
#define GENI_I2C_SLV_ADDR_SHIFT     9u
#define GENI_I2C_STOP_STRETCH       (1u << 2)

#define GENI_M_CMD_CANCEL           (1u << 2)
#define GENI_M_CMD_ABORT            (1u << 1)

#define GENI_M_CMD_DONE             (1u << 0)
#define GENI_M_CMD_OVERRUN          (1u << 1)
#define GENI_M_ILLEGAL_CMD          (1u << 2)
#define GENI_M_CMD_FAILURE          (1u << 3)
#define GENI_M_CMD_CANCEL_DONE      (1u << 4)
#define GENI_M_CMD_ABORT_DONE       (1u << 5)
#define GENI_M_GP_IRQ_1_NACK        (1u << 10)
#define GENI_M_GP_IRQ_3_PROTO       (1u << 12)
#define GENI_M_GP_IRQ_4_ARB_LOST    (1u << 13)
#define GENI_M_RX_FIFO_RD_ERR       (1u << 24)
#define GENI_M_RX_FIFO_WR_ERR       (1u << 25)
#define GENI_M_TX_FIFO_RD_ERR       (1u << 28)
#define GENI_M_TX_FIFO_WR_ERR       (1u << 29)

#define GENI_I2C_M_ERR_MASK (GENI_M_CMD_OVERRUN | GENI_M_ILLEGAL_CMD | GENI_M_CMD_FAILURE | \
                             GENI_M_GP_IRQ_1_NACK | GENI_M_GP_IRQ_3_PROTO | GENI_M_GP_IRQ_4_ARB_LOST | \
                             GENI_M_RX_FIFO_RD_ERR | GENI_M_RX_FIFO_WR_ERR | \
                             GENI_M_TX_FIFO_RD_ERR | GENI_M_TX_FIFO_WR_ERR)

// 4x 8-bit bytes per 32-bit FIFO word, little-endian byte order.
#define GENI_PACK_8BIT_CFG0         0x0007f8feu
#define GENI_PACK_8BIT_CFG1         0x000ffefeu
#define GENI_RX_FIFO_WC_MASK        0x01ffffffu
#define GENI_DEFAULT_POLL_LIMIT     5000u
#define GENI_MAX_POLL_LIMIT         500000u
#define GENI_CLK_POLL_LIMIT         2000u
#define GENI_RECOVER_POLL_LIMIT     1000u
#define GENI_GCC_CBCR_CLK_OFF       (1u << 31)

#define GENI_SER_CLK_EN             (1u << 0)
#define GENI_SER_CLK_DIV_SHIFT      4u
#define GENI_SER_CLK_DIV_MASK       0xfffu
#define GENI_SCL_HIGH_SHIFT         20u
#define GENI_SCL_LOW_SHIFT          10u
#define GENI_SCL_COUNTER_MASK       0x3ffu

static uint32_t se_rd(struct enuma_geni_i2c *bus, uint32_t reg)
{
    return bus->se.rd(bus->se.ctx, reg);
}

static void se_wr(struct enuma_geni_i2c *bus, uint32_t reg, uint32_t val)
{
    bus->se.wr(bus->se.ctx, reg, val);
}

static void se_delay(struct enuma_geni_i2c *bus, unsigned us)
{
    if (bus->se.delay_us)
        bus->se.delay_us(bus->se.ctx, us);
}

static uint32_t g_gcc_vote_lock = 0u;

void enuma_gcc_vote_bits(const struct enuma_geni_io *gcc, uint32_t reg, uint32_t mask)
{
    if (!gcc || !gcc->rd || !gcc->wr)
        return;
    // Spinlock lives in normal RAM (never exclusive-access Device MMIO) so concurrent
    // touch/backlight/battery/audio clock votes cannot drop each other's bits.
    while (__atomic_exchange_n(&g_gcc_vote_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        if (gcc->delay_us)
            gcc->delay_us(gcc->ctx, 1u);
    }
    uint32_t cur = gcc->rd(gcc->ctx, reg);
    gcc->wr(gcc->ctx, reg, cur | mask);
    __atomic_store_n(&g_gcc_vote_lock, 0u, __ATOMIC_RELEASE);
}

int enuma_geni_i2c_enable_clocks(const struct enuma_geni_io *gcc, unsigned wrap, unsigned se)
{
    if (!gcc || !gcc->rd || !gcc->wr || wrap > 2u || se > 7u || (wrap == 2u && se > 5u))
        return GENI_I2C_ERR_PARAM;

    uint32_t vote_reg = ENUMA_GCC_APCS_CLK_ENA_VOTE_1;
    uint32_t vote_mask;
    uint32_t halt_regs[2];
    if (wrap == 0u) {
        // wrap0: m_ahb(6), s_ahb(7), core(8), core_2x(9), s0..s7(10..17)
        vote_mask = (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << (10u + se));
        halt_regs[0] = ENUMA_GCC_QUPV3_WRAP0_M_AHB;
        halt_regs[1] = ENUMA_GCC_QUPV3_WRAP0_S0_CBCR + se * ENUMA_GCC_QUPV3_SE_CBCR_STRIDE;
    } else if (wrap == 1u) {
        // wrap1: core(18), core_2x(19), m_ahb(20), s_ahb(21), s0..s7(22..29)
        vote_mask = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << (22u + se));
        halt_regs[0] = ENUMA_GCC_QUPV3_WRAP1_M_AHB;
        halt_regs[1] = ENUMA_GCC_QUPV3_WRAP1_S0_CBCR + se * ENUMA_GCC_QUPV3_SE_CBCR_STRIDE;
    } else {
        // wrap2 (VOTE_2 @ 0x52010): core/core_2x(0,3), s_ahb(1), m_ahb(2), s0..s5(4..9)
        vote_reg = ENUMA_GCC_APCS_CLK_ENA_VOTE_2;
        vote_mask = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << (4u + se));
        halt_regs[0] = ENUMA_GCC_QUPV3_WRAP2_M_AHB;
        halt_regs[1] = ENUMA_GCC_QUPV3_WRAP2_S0_CBCR + se * ENUMA_GCC_QUPV3_SE_CBCR_STRIDE;
    }

    enuma_gcc_vote_bits(gcc, vote_reg, vote_mask);
    uint32_t vote_rb = gcc->rd(gcc->ctx, vote_reg);
    if (vote_rb == 0xffffffffu || (vote_rb & vote_mask) != vote_mask)
        return GENI_I2C_ERR_IO;

    // Poll only non-HWCG m_ahb + SE CBCRs (s_ahb is HWCG-gated while idle).
    for (unsigned r = 0; r < 2u; ++r) {
        int ready = 0;
        for (unsigned i = 0; i < GENI_CLK_POLL_LIMIT; ++i) {
            uint32_t cbcr = gcc->rd(gcc->ctx, halt_regs[r]);
            if (cbcr != 0xffffffffu && (cbcr & GENI_GCC_CBCR_CLK_OFF) == 0u) {
                ready = 1;
                break;
            }
            if (gcc->delay_us)
                gcc->delay_us(gcc->ctx, 10u);
        }
        if (!ready)
            return GENI_I2C_ERR_TIMEOUT;
    }
    return 0;
}

static int geni_i2c_recover(struct enuma_geni_i2c *bus)
{
    se_wr(bus, GENI_I2C_SE_M_CMD_CTRL_REG, GENI_M_CMD_CANCEL);
    for (unsigned i = 0; i < GENI_RECOVER_POLL_LIMIT; ++i) {
        if (se_rd(bus, GENI_I2C_SE_M_IRQ_STATUS) & GENI_M_CMD_CANCEL_DONE)
            break;
        se_delay(bus, 10u);
    }
    if (se_rd(bus, GENI_I2C_SE_STATUS) & GENI_STATUS_M_ACTIVE) {
        se_wr(bus, GENI_I2C_SE_M_CMD_CTRL_REG, GENI_M_CMD_ABORT);
        for (unsigned i = 0; i < GENI_RECOVER_POLL_LIMIT; ++i) {
            if (se_rd(bus, GENI_I2C_SE_M_IRQ_STATUS) & GENI_M_CMD_ABORT_DONE)
                break;
            se_delay(bus, 10u);
        }
    }
    se_wr(bus, GENI_I2C_SE_M_IRQ_CLEAR, 0xffffffffu);
    return (se_rd(bus, GENI_I2C_SE_STATUS) & GENI_STATUS_M_ACTIVE) ? GENI_I2C_ERR_TIMEOUT : 0;
}

int enuma_geni_i2c_init(struct enuma_geni_i2c *bus)
{
    if (!bus || !bus->se.rd || !bus->se.wr)
        return GENI_I2C_ERR_PARAM;
    if (!bus->poll_limit)
        bus->poll_limit = GENI_DEFAULT_POLL_LIMIT;
    else if (bus->poll_limit > GENI_MAX_POLL_LIMIT)
        bus->poll_limit = GENI_MAX_POLL_LIMIT;

    uint32_t fw = se_rd(bus, GENI_I2C_FW_REVISION_RO);
    uint32_t proto = (fw >> 8) & 0xffu;
    if (proto != GENI_I2C_PROTO_I2C)
        return GENI_I2C_ERR_PROTO;

    if (se_rd(bus, GENI_I2C_SE_STATUS) & GENI_STATUS_M_ACTIVE) {
        int rec_rc = geni_i2c_recover(bus);
        if (rec_rc != 0)
            return rec_rc;
    }

    se_wr(bus, GENI_I2C_SE_DMA_MODE_EN, 0u);
    se_wr(bus, GENI_I2C_SE_TX_PACKING_CFG0, GENI_PACK_8BIT_CFG0);
    se_wr(bus, GENI_I2C_SE_TX_PACKING_CFG1, GENI_PACK_8BIT_CFG1);
    se_wr(bus, GENI_I2C_SE_RX_PACKING_CFG0, GENI_PACK_8BIT_CFG0);
    se_wr(bus, GENI_I2C_SE_RX_PACKING_CFG1, GENI_PACK_8BIT_CFG1);
    se_wr(bus, GENI_I2C_SE_TX_WATERMARK_REG, 0u);
    se_wr(bus, GENI_I2C_SE_RX_WATERMARK_REG, 0u);
    se_wr(bus, GENI_I2C_SE_M_IRQ_EN, 0u);
    se_wr(bus, GENI_I2C_SE_IRQ_EN, 0u);
    se_wr(bus, GENI_I2C_SE_M_IRQ_CLEAR, 0xffffffffu);
    bus->last_irq = 0u;
    return 0;
}

int enuma_geni_i2c_set_bus_freq(struct enuma_geni_i2c *bus, uint32_t bus_hz)
{
    if (!bus || !bus->se.rd || !bus->se.wr)
        return GENI_I2C_ERR_PARAM;

    // Qualcomm SM8250 GENI I2C SCL timing table for 19.2 MHz SE clock
    // (matching Linux drivers/i2c/busses/i2c-qcom-geni.c geni_i2c_clk_map).
    static const struct {
        uint32_t bus_hz;
        uint32_t clk_div;
        uint32_t t_high;
        uint32_t t_low;
        uint32_t t_cycle;
    } clk_map[] = {
        { GENI_I2C_FREQ_STANDARD_HZ,  7u, 10u, 11u, 26u },
        { GENI_I2C_FREQ_FAST_HZ,      2u,  5u, 12u, 24u },
        { GENI_I2C_FREQ_FAST_PLUS_HZ, 1u,  3u,  9u, 18u },
    };

    size_t idx = sizeof(clk_map) / sizeof(clk_map[0]);
    for (size_t i = 0; i < sizeof(clk_map) / sizeof(clk_map[0]); ++i) {
        if (clk_map[i].bus_hz == bus_hz) {
            idx = i;
            break;
        }
    }
    if (idx == sizeof(clk_map) / sizeof(clk_map[0]))
        return GENI_I2C_ERR_PARAM;

    if (se_rd(bus, GENI_I2C_SE_STATUS) & GENI_STATUS_M_ACTIVE)
        return GENI_I2C_ERR_IO;

    uint32_t clk_cfg = ((clk_map[idx].clk_div & GENI_SER_CLK_DIV_MASK) << GENI_SER_CLK_DIV_SHIFT) |
                       GENI_SER_CLK_EN;
    uint32_t scl_cnt = ((clk_map[idx].t_high & GENI_SCL_COUNTER_MASK) << GENI_SCL_HIGH_SHIFT) |
                       ((clk_map[idx].t_low & GENI_SCL_COUNTER_MASK) << GENI_SCL_LOW_SHIFT) |
                       (clk_map[idx].t_cycle & GENI_SCL_COUNTER_MASK);

    se_wr(bus, GENI_I2C_SER_M_CLK_CFG, clk_cfg);
    se_wr(bus, GENI_I2C_SCL_COUNTERS, scl_cnt);
    return 0;
}

static int wait_cmd_done(struct enuma_geni_i2c *bus)
{
    unsigned limit = bus->poll_limit ? bus->poll_limit : GENI_DEFAULT_POLL_LIMIT;
    if (limit > GENI_MAX_POLL_LIMIT)
        limit = GENI_MAX_POLL_LIMIT;

    uint32_t irq = 0u;
    for (unsigned i = 0; i < limit; ++i) {
        irq = se_rd(bus, GENI_I2C_SE_M_IRQ_STATUS);
        if (irq & (GENI_M_CMD_DONE | GENI_I2C_M_ERR_MASK))
            break;
        se_delay(bus, 10u);
    }
    bus->last_irq = irq;
    se_wr(bus, GENI_I2C_SE_M_IRQ_CLEAR, irq ? irq : 0xffffffffu);

    if (!(irq & (GENI_M_CMD_DONE | GENI_I2C_M_ERR_MASK))) {
        (void)geni_i2c_recover(bus);
        return GENI_I2C_ERR_TIMEOUT;
    }
    if (irq & GENI_M_GP_IRQ_1_NACK) {
        if (se_rd(bus, GENI_I2C_SE_STATUS) & GENI_STATUS_M_ACTIVE)
            (void)geni_i2c_recover(bus);
        return GENI_I2C_ERR_NACK;
    }
    if (irq & GENI_I2C_M_ERR_MASK) {
        if (se_rd(bus, GENI_I2C_SE_STATUS) & GENI_STATUS_M_ACTIVE)
            (void)geni_i2c_recover(bus);
        return GENI_I2C_ERR_IO;
    }
    return 0;
}

int enuma_geni_i2c_write(struct enuma_geni_i2c *bus, uint8_t addr7,
                         const uint8_t *buf, size_t len, int stop_stretch)
{
    if (!bus || !bus->se.rd || !bus->se.wr || !buf || len == 0u || len > 32u || addr7 > 0x7fu)
        return GENI_I2C_ERR_PARAM;

    se_wr(bus, GENI_I2C_SE_M_IRQ_CLEAR, 0xffffffffu);
    se_wr(bus, GENI_I2C_SE_TX_TRANS_LEN, (uint32_t)len);

    uint32_t params = ((uint32_t)(addr7 & 0x7fu) << GENI_I2C_SLV_ADDR_SHIFT);
    if (stop_stretch)
        params |= GENI_I2C_STOP_STRETCH;
    se_wr(bus, GENI_I2C_SE_M_CMD0, (GENI_I2C_OP_WRITE << GENI_M_OPCODE_SHIFT) | params);

    for (size_t i = 0; i < len; i += 4u) {
        uint32_t word = 0u;
        for (size_t b = 0; b < 4u && (i + b) < len; ++b)
            word |= ((uint32_t)buf[i + b]) << (b * 8u);
        se_wr(bus, GENI_I2C_SE_TX_FIFOn, word);
    }

    return wait_cmd_done(bus);
}

int enuma_geni_i2c_read(struct enuma_geni_i2c *bus, uint8_t addr7,
                        uint8_t *buf, size_t len)
{
    if (!bus || !bus->se.rd || !bus->se.wr || !buf || len == 0u || len > 32u || addr7 > 0x7fu)
        return GENI_I2C_ERR_PARAM;

    se_wr(bus, GENI_I2C_SE_M_IRQ_CLEAR, 0xffffffffu);
    se_wr(bus, GENI_I2C_SE_RX_TRANS_LEN, (uint32_t)len);

    uint32_t params = ((uint32_t)(addr7 & 0x7fu) << GENI_I2C_SLV_ADDR_SHIFT);
    se_wr(bus, GENI_I2C_SE_M_CMD0, (GENI_I2C_OP_READ << GENI_M_OPCODE_SHIFT) | params);

    int rc = wait_cmd_done(bus);
    if (rc != 0)
        return rc;

    size_t got = 0u;
    size_t words_needed = (len + 3u) / 4u;
    for (size_t w = 0; w < words_needed; ++w) {
        uint32_t rxfs = se_rd(bus, GENI_I2C_SE_RX_FIFO_STATUS);
        if ((rxfs & GENI_RX_FIFO_WC_MASK) == 0u)
            break;
        uint32_t word = se_rd(bus, GENI_I2C_SE_RX_FIFOn);
        for (size_t b = 0; b < 4u && got < len; ++b)
            buf[got++] = (uint8_t)((word >> (b * 8u)) & 0xffu);
    }
    return (got == len) ? 0 : GENI_I2C_ERR_IO;
}

int enuma_geni_i2c_reg_write8(struct enuma_geni_i2c *bus, uint8_t addr7,
                              uint8_t reg, uint8_t val)
{
    uint8_t pkt[2] = { reg, val };
    return enuma_geni_i2c_write(bus, addr7, pkt, sizeof(pkt), 0);
}

int enuma_geni_i2c_reg_read(struct enuma_geni_i2c *bus, uint8_t addr7,
                            uint8_t reg, uint8_t *buf, size_t len)
{
    if (!bus || !bus->se.rd || !bus->se.wr || !buf || len == 0u || len > 32u || addr7 > 0x7fu)
        return GENI_I2C_ERR_PARAM;
    int rc = enuma_geni_i2c_write(bus, addr7, &reg, 1u, 1);
    if (rc != 0)
        return rc;
    return enuma_geni_i2c_read(bus, addr7, buf, len);
}

int enuma_geni_i2c_reg_read16_le(struct enuma_geni_i2c *bus, uint8_t addr7,
                                 uint8_t reg, uint16_t *out)
{
    if (!out)
        return GENI_I2C_ERR_PARAM;
    uint8_t raw[2] = { 0u, 0u };
    int rc = enuma_geni_i2c_reg_read(bus, addr7, reg, raw, sizeof(raw));
    if (rc != 0)
        return rc;
    *out = (uint16_t)((uint16_t)raw[0] | ((uint16_t)raw[1] << 8));
    return 0;
}
