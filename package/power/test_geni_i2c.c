// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for EnumaGeniI2c (SM8250 QUPv3 GENI I2C polled-FIFO helper).
#include "EnumaGeniI2c.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Mirror internal status/IRQ bits for mock controller simulation.
#define MOCK_STATUS_M_ACTIVE       (1u << 0)
#define MOCK_M_CMD_CANCEL          (1u << 2)
#define MOCK_M_CMD_ABORT           (1u << 1)
#define MOCK_M_CMD_DONE            (1u << 0)
#define MOCK_M_CMD_CANCEL_DONE     (1u << 4)
#define MOCK_M_CMD_ABORT_DONE      (1u << 5)
#define MOCK_M_GP_IRQ_1_NACK       (1u << 10)
#define MOCK_M_GP_IRQ_3_PROTO      (1u << 12)
#define MOCK_M_GP_IRQ_4_ARB_LOST   (1u << 13)
#define MOCK_CBCR_CLK_OFF          (1u << 31)

// -------- Mock GCC --------

struct mock_gcc {
    uint32_t vote1;
    int vote_readonly;
    int vote_dead_bus;
    uint32_t m_ahb_off_polls;
    uint32_t se_cbcr_off_polls;
    uint32_t m_ahb_reg;
    uint32_t se_cbcr_reg;
    uint32_t m_ahb_polls_seen;
    uint32_t se_cbcr_polls_seen;
    int cbcr_dead_bus;
    unsigned delay_calls;
};

static uint32_t mock_gcc_rd(void *ctx, uint32_t reg)
{
    struct mock_gcc *g = (struct mock_gcc *)ctx;
    if (reg == ENUMA_GCC_APCS_CLK_ENA_VOTE_1)
        return g->vote_dead_bus ? 0xffffffffu : g->vote1;
    if (g->cbcr_dead_bus)
        return 0xffffffffu;
    if (reg == g->m_ahb_reg) {
        g->m_ahb_polls_seen++;
        if (g->m_ahb_polls_seen <= g->m_ahb_off_polls)
            return MOCK_CBCR_CLK_OFF;
        return 0u;
    }
    if (reg == g->se_cbcr_reg) {
        g->se_cbcr_polls_seen++;
        if (g->se_cbcr_polls_seen <= g->se_cbcr_off_polls)
            return MOCK_CBCR_CLK_OFF;
        return 0u;
    }
    return MOCK_CBCR_CLK_OFF;
}

static void mock_gcc_wr(void *ctx, uint32_t reg, uint32_t val)
{
    struct mock_gcc *g = (struct mock_gcc *)ctx;
    if (reg == ENUMA_GCC_APCS_CLK_ENA_VOTE_1 && !g->vote_readonly)
        g->vote1 = val;
}

static void mock_gcc_delay(void *ctx, unsigned us)
{
    struct mock_gcc *g = (struct mock_gcc *)ctx;
    (void)us;
    g->delay_calls++;
}

// -------- Mock GENI I2C SE --------

struct mock_se {
    uint32_t fw_rev;
    uint32_t status;
    uint32_t ser_m_clk_cfg;
    uint32_t scl_counters;
    uint32_t dma_mode_en;
    uint32_t tx_pack0;
    uint32_t tx_pack1;
    uint32_t rx_pack0;
    uint32_t rx_pack1;
    uint32_t tx_len;
    uint32_t rx_len;
    uint32_t m_cmd0;
    uint32_t m_irq_status;
    uint32_t last_irq_clear;

    uint32_t cmd_count;
    uint32_t cmd_history[8];
    uint32_t tx_words[16];
    size_t tx_word_count;

    uint32_t rx_words[16];
    size_t rx_word_count;
    size_t rx_word_pos;

    // Scripted IRQ/recovery behavior.
    uint32_t next_cmd_irq;
    unsigned irq_delay_polls;
    unsigned irq_polls_seen;
    int leave_active_on_err;
    int cancel_clears_active;
    int abort_clears_active;
    unsigned cancel_count;
    unsigned abort_count;
    unsigned delay_calls;
};

static void mock_se_init(struct mock_se *s)
{
    memset(s, 0, sizeof(*s));
    s->fw_rev = (GENI_I2C_PROTO_I2C << 8) | 0x00020001u;
    s->next_cmd_irq = MOCK_M_CMD_DONE;
    s->cancel_clears_active = 1;
    s->abort_clears_active = 1;
}

static uint32_t mock_se_rd(void *ctx, uint32_t reg)
{
    struct mock_se *s = (struct mock_se *)ctx;
    switch (reg) {
    case GENI_I2C_FW_REVISION_RO:
        return s->fw_rev;
    case GENI_I2C_SE_STATUS:
        return s->status;
    case GENI_I2C_SER_M_CLK_CFG:
        return s->ser_m_clk_cfg;
    case GENI_I2C_SCL_COUNTERS:
        return s->scl_counters;
    case GENI_I2C_SE_M_IRQ_STATUS:
        if (s->irq_polls_seen < s->irq_delay_polls) {
            s->irq_polls_seen++;
            return 0u;
        }
        return s->m_irq_status;
    case GENI_I2C_SE_RX_FIFO_STATUS:
        return (uint32_t)(s->rx_word_count - s->rx_word_pos);
    case GENI_I2C_SE_RX_FIFOn:
        if (s->rx_word_pos < s->rx_word_count)
            return s->rx_words[s->rx_word_pos++];
        return 0u;
    default:
        return 0u;
    }
}

static void mock_se_wr(void *ctx, uint32_t reg, uint32_t val)
{
    struct mock_se *s = (struct mock_se *)ctx;
    switch (reg) {
    case GENI_I2C_SER_M_CLK_CFG:
        s->ser_m_clk_cfg = val;
        break;
    case GENI_I2C_SCL_COUNTERS:
        s->scl_counters = val;
        break;
    case GENI_I2C_SE_DMA_MODE_EN:
        s->dma_mode_en = val;
        break;
    case GENI_I2C_SE_TX_PACKING_CFG0:
        s->tx_pack0 = val;
        break;
    case GENI_I2C_SE_TX_PACKING_CFG1:
        s->tx_pack1 = val;
        break;
    case GENI_I2C_SE_RX_PACKING_CFG0:
        s->rx_pack0 = val;
        break;
    case GENI_I2C_SE_RX_PACKING_CFG1:
        s->rx_pack1 = val;
        break;
    case GENI_I2C_SE_TX_TRANS_LEN:
        s->tx_len = val;
        break;
    case GENI_I2C_SE_RX_TRANS_LEN:
        s->rx_len = val;
        break;
    case GENI_I2C_SE_M_CMD0:
        s->m_cmd0 = val;
        if (s->cmd_count < 8u)
            s->cmd_history[s->cmd_count] = val;
        s->cmd_count++;
        s->irq_polls_seen = 0u;
        s->m_irq_status = s->next_cmd_irq;
        if (s->next_cmd_irq == 0u || (s->leave_active_on_err && s->next_cmd_irq != MOCK_M_CMD_DONE))
            s->status |= MOCK_STATUS_M_ACTIVE;
        else
            s->status &= ~MOCK_STATUS_M_ACTIVE;
        break;
    case GENI_I2C_SE_M_CMD_CTRL_REG:
        if (val & MOCK_M_CMD_CANCEL) {
            s->cancel_count++;
            if (s->cancel_clears_active) {
                s->status &= ~MOCK_STATUS_M_ACTIVE;
                s->m_irq_status |= MOCK_M_CMD_CANCEL_DONE;
            }
        }
        if (val & MOCK_M_CMD_ABORT) {
            s->abort_count++;
            if (s->abort_clears_active) {
                s->status &= ~MOCK_STATUS_M_ACTIVE;
                s->m_irq_status |= MOCK_M_CMD_ABORT_DONE;
            }
        }
        break;
    case GENI_I2C_SE_M_IRQ_CLEAR:
        s->last_irq_clear = val;
        s->m_irq_status &= ~val;
        break;
    case GENI_I2C_SE_TX_FIFOn:
        if (s->tx_word_count < 16u)
            s->tx_words[s->tx_word_count++] = val;
        break;
    default:
        break;
    }
}

static void mock_se_delay(void *ctx, unsigned us)
{
    struct mock_se *s = (struct mock_se *)ctx;
    (void)us;
    s->delay_calls++;
}

static struct enuma_geni_i2c make_bus(struct mock_se *s)
{
    struct enuma_geni_i2c bus;
    memset(&bus, 0, sizeof(bus));
    bus.se.ctx = s;
    bus.se.rd = mock_se_rd;
    bus.se.wr = mock_se_wr;
    bus.se.delay_us = mock_se_delay;
    return bus;
}

// -------- Test Cases --------

static void test_clock_voting_and_enable(void)
{
    struct mock_gcc g;
    struct enuma_geni_io io = { &g, mock_gcc_rd, mock_gcc_wr, mock_gcc_delay };

    // Parameter validation.
    assert(enuma_geni_i2c_enable_clocks(NULL, 0u, 0u) == GENI_I2C_ERR_PARAM);
    struct enuma_geni_io bad_io = { &g, NULL, mock_gcc_wr, NULL };
    assert(enuma_geni_i2c_enable_clocks(&bad_io, 0u, 0u) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_enable_clocks(&io, 3u, 0u) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_enable_clocks(&io, 0u, 8u) == GENI_I2C_ERR_PARAM);

    // Preserve prior vote bits across sequential calls (wrap0 se4 + wrap1 se3).
    memset(&g, 0, sizeof(g));
    g.vote1 = (1u << 1);
    g.m_ahb_reg = ENUMA_GCC_QUPV3_WRAP0_M_AHB;
    g.se_cbcr_reg = ENUMA_GCC_QUPV3_WRAP0_S0_CBCR + 4u * ENUMA_GCC_QUPV3_SE_CBCR_STRIDE;
    g.m_ahb_off_polls = 2u;
    g.se_cbcr_off_polls = 3u;
    assert(enuma_geni_i2c_enable_clocks(&io, 0u, 4u) == 0);
    uint32_t expected_w0s4 = (1u << 1) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 14);
    assert(g.vote1 == expected_w0s4);
    assert(g.m_ahb_polls_seen == 3u);
    assert(g.se_cbcr_polls_seen == 4u);
    assert(g.delay_calls == 5u);

    // Now vote wrap1 se3 (backlight QUP11): must keep wrap0 bits intact.
    g.m_ahb_reg = ENUMA_GCC_QUPV3_WRAP1_M_AHB;
    g.se_cbcr_reg = ENUMA_GCC_QUPV3_WRAP1_S0_CBCR + 3u * ENUMA_GCC_QUPV3_SE_CBCR_STRIDE;
    g.m_ahb_off_polls = 0u;
    g.se_cbcr_off_polls = 0u;
    g.m_ahb_polls_seen = 0u;
    g.se_cbcr_polls_seen = 0u;
    assert(enuma_geni_i2c_enable_clocks(&io, 1u, 3u) == 0);
    uint32_t expected_w1s3 = expected_w0s4 |
        (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 25);
    assert(g.vote1 == expected_w1s3);

    // Unwritable vote register -> immediate IO error (no 2000-iter CBCR burn).
    memset(&g, 0, sizeof(g));
    g.vote_readonly = 1;
    assert(enuma_geni_i2c_enable_clocks(&io, 0u, 0u) == GENI_I2C_ERR_IO);
    assert(g.delay_calls == 0u);

    // Dead GCC bus (0xffffffff readback) -> IO error.
    memset(&g, 0, sizeof(g));
    g.vote_dead_bus = 1;
    assert(enuma_geni_i2c_enable_clocks(&io, 0u, 0u) == GENI_I2C_ERR_IO);

    // CBCR stuck CLK_OFF -> bounded timeout.
    memset(&g, 0, sizeof(g));
    g.m_ahb_reg = ENUMA_GCC_QUPV3_WRAP0_M_AHB;
    g.se_cbcr_reg = ENUMA_GCC_QUPV3_WRAP0_S0_CBCR;
    g.m_ahb_off_polls = 0u;
    g.se_cbcr_off_polls = 99999u;
    assert(enuma_geni_i2c_enable_clocks(&io, 0u, 0u) == GENI_I2C_ERR_TIMEOUT);
    assert(g.se_cbcr_polls_seen == 2000u);

    // CBCR dead bus (0xffffffff) -> bounded timeout.
    memset(&g, 0, sizeof(g));
    g.cbcr_dead_bus = 1;
    assert(enuma_geni_i2c_enable_clocks(&io, 1u, 0u) == GENI_I2C_ERR_TIMEOUT);
}

static void test_init_and_poll_limit(void)
{
    struct mock_se s;
    mock_se_init(&s);
    struct enuma_geni_i2c bus = make_bus(&s);

    // Bad params.
    assert(enuma_geni_i2c_init(NULL) == GENI_I2C_ERR_PARAM);
    struct enuma_geni_i2c bad_bus = bus;
    bad_bus.se.wr = NULL;
    assert(enuma_geni_i2c_init(&bad_bus) == GENI_I2C_ERR_PARAM);

    // Wrong protocol (SPI = 1).
    s.fw_rev = (1u << 8);
    assert(enuma_geni_i2c_init(&bus) == GENI_I2C_ERR_PROTO);

    // Normal init sets default poll_limit and 8-bit packing.
    s.fw_rev = (GENI_I2C_PROTO_I2C << 8);
    bus.poll_limit = 0u;
    assert(enuma_geni_i2c_init(&bus) == 0);
    assert(bus.poll_limit == 5000u);
    assert(s.dma_mode_en == 0u);
    assert(s.tx_pack0 == 0x0007f8feu);
    assert(s.tx_pack1 == 0x000ffefeu);
    assert(s.rx_pack0 == 0x0007f8feu);
    assert(s.rx_pack1 == 0x000ffefeu);

    // Oversized poll_limit is clamped to avoid dead-wait hangs.
    bus.poll_limit = 0xffffffffu;
    assert(enuma_geni_i2c_init(&bus) == 0);
    assert(bus.poll_limit == 500000u);

    // Active SE on init recovers via CANCEL -> ABORT fallback.
    mock_se_init(&s);
    s.status = MOCK_STATUS_M_ACTIVE;
    s.cancel_clears_active = 0;
    s.abort_clears_active = 1;
    bus = make_bus(&s);
    assert(enuma_geni_i2c_init(&bus) == 0);
    assert(s.cancel_count == 1u);
    assert(s.abort_count == 1u);

    // Permanently wedged SE fails init with TIMEOUT.
    mock_se_init(&s);
    s.status = MOCK_STATUS_M_ACTIVE;
    s.cancel_clears_active = 0;
    s.abort_clears_active = 0;
    bus = make_bus(&s);
    assert(enuma_geni_i2c_init(&bus) == GENI_I2C_ERR_TIMEOUT);
    assert(s.cancel_count == 1u);
    assert(s.abort_count == 1u);
}

static void test_set_bus_freq_scl_counters(void)
{
    struct mock_se s;
    mock_se_init(&s);
    struct enuma_geni_i2c bus = make_bus(&s);
    assert(enuma_geni_i2c_init(&bus) == 0);

    // 100 kHz Standard Mode: clk_div=7, t_high=10, t_low=11, t_cycle=26
    assert(enuma_geni_i2c_set_bus_freq(&bus, GENI_I2C_FREQ_STANDARD_HZ) == 0);
    assert(s.ser_m_clk_cfg == ((7u << 4) | 1u));
    assert(s.scl_counters == ((10u << 20) | (11u << 10) | 26u));
    assert(((s.scl_counters >> 20) & 0x3ffu) + ((s.scl_counters >> 10) & 0x3ffu) <= (s.scl_counters & 0x3ffu));

    // 400 kHz Fast Mode: clk_div=2, t_high=5, t_low=12, t_cycle=24
    assert(enuma_geni_i2c_set_bus_freq(&bus, GENI_I2C_FREQ_FAST_HZ) == 0);
    assert(s.ser_m_clk_cfg == ((2u << 4) | 1u));
    assert(s.scl_counters == ((5u << 20) | (12u << 10) | 24u));
    assert(GENI_I2C_SE_CLK_HZ / (2u * 24u) == 400000u);

    // 1 MHz Fast-Mode Plus: clk_div=1, t_high=3, t_low=9, t_cycle=18
    assert(enuma_geni_i2c_set_bus_freq(&bus, GENI_I2C_FREQ_FAST_PLUS_HZ) == 0);
    assert(s.ser_m_clk_cfg == ((1u << 4) | 1u));
    assert(s.scl_counters == ((3u << 20) | (9u << 10) | 18u));

    // Invalid frequencies must fail and leave registers untouched.
    uint32_t saved_clk = s.ser_m_clk_cfg;
    uint32_t saved_scl = s.scl_counters;
    assert(enuma_geni_i2c_set_bus_freq(&bus, 0u) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_set_bus_freq(&bus, 50000u) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_set_bus_freq(&bus, 2000000u) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_set_bus_freq(NULL, 400000u) == GENI_I2C_ERR_PARAM);
    assert(s.ser_m_clk_cfg == saved_clk);
    assert(s.scl_counters == saved_scl);

    // Active bus refuses clock/counter reprogramming.
    s.status = MOCK_STATUS_M_ACTIVE;
    assert(enuma_geni_i2c_set_bus_freq(&bus, GENI_I2C_FREQ_STANDARD_HZ) == GENI_I2C_ERR_IO);
    assert(s.ser_m_clk_cfg == saved_clk);
    assert(s.scl_counters == saved_scl);
}

static void test_write_read_and_reg_helpers(void)
{
    struct mock_se s;
    mock_se_init(&s);
    struct enuma_geni_i2c bus = make_bus(&s);
    assert(enuma_geni_i2c_init(&bus) == 0);

    // 5-byte write -> 2 LE FIFO words, stop_stretch=1.
    const uint8_t tx[5] = { 0x11u, 0x22u, 0x33u, 0x44u, 0x55u };
    assert(enuma_geni_i2c_write(&bus, 0x55u, tx, sizeof(tx), 1) == 0);
    assert(s.tx_len == 5u);
    assert(s.tx_word_count == 2u);
    assert(s.tx_words[0] == 0x44332211u);
    assert(s.tx_words[1] == 0x00000055u);
    assert(s.m_cmd0 == ((1u << 27) | (0x55u << 9) | (1u << 2)));

    // 6-byte read -> 2 LE FIFO words unpacked.
    s.rx_words[0] = 0xddccbbaau;
    s.rx_words[1] = 0x0000ffeeu;
    s.rx_word_count = 2u;
    s.rx_word_pos = 0u;
    uint8_t rx[6] = { 0 };
    assert(enuma_geni_i2c_read(&bus, 0x55u, rx, sizeof(rx)) == 0);
    assert(s.rx_len == 6u);
    assert(rx[0] == 0xaau && rx[1] == 0xbbu && rx[2] == 0xccu &&
           rx[3] == 0xddu && rx[4] == 0xeeu && rx[5] == 0xffu);

    // Short RX FIFO -> IO error.
    s.rx_word_count = 1u;
    s.rx_word_pos = 0u;
    assert(enuma_geni_i2c_read(&bus, 0x55u, rx, 6u) == GENI_I2C_ERR_IO);

    // reg_write8 + reg_read16_le.
    s.cmd_count = 0u;
    s.tx_word_count = 0u;
    assert(enuma_geni_i2c_reg_write8(&bus, 0x11u, 0x04u, 0x7fu) == 0);
    assert(s.tx_word_count == 1u);
    assert(s.tx_words[0] == 0x00007f04u);

    s.cmd_count = 0u;
    s.tx_word_count = 0u;
    s.rx_words[0] = 0x00001234u;
    s.rx_word_count = 1u;
    s.rx_word_pos = 0u;
    uint16_t val16 = 0u;
    assert(enuma_geni_i2c_reg_read16_le(&bus, 0x55u, 0x08u, &val16) == 0);
    assert(val16 == 0x1234u);
    assert(s.cmd_count == 2u);
    assert((s.cmd_history[0] & (1u << 2)) != 0u); // write had stop_stretch=1
    assert((s.cmd_history[1] >> 27) == 2u);       // followed by read

    // Parameter validation (must not touch hardware).
    s.cmd_count = 0u;
    assert(enuma_geni_i2c_write(&bus, 0x80u, tx, 1u, 0) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_write(&bus, 0x55u, tx, 0u, 0) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_write(&bus, 0x55u, tx, 33u, 0) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_read(&bus, 0x80u, rx, 1u) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_reg_read(&bus, 0x55u, 0x08u, NULL, 2u) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_reg_read(&bus, 0x55u, 0x08u, rx, 33u) == GENI_I2C_ERR_PARAM);
    assert(enuma_geni_i2c_reg_read16_le(&bus, 0x55u, 0x08u, NULL) == GENI_I2C_ERR_PARAM);
    assert(s.cmd_count == 0u);

    // Calling write with poll_limit==0 still uses default limit (does not skip polling).
    bus.poll_limit = 0u;
    s.irq_delay_polls = 3u;
    assert(enuma_geni_i2c_write(&bus, 0x55u, tx, 1u, 0) == 0);
}

static void test_error_and_recovery_paths(void)
{
    struct mock_se s;
    const uint8_t byte = 0xaau;

    // Timeout triggers CANCEL + ABORT fallback.
    mock_se_init(&s);
    s.next_cmd_irq = 0u;
    s.cancel_clears_active = 0;
    s.abort_clears_active = 1;
    struct enuma_geni_i2c bus = make_bus(&s);
    bus.poll_limit = 5u;
    assert(enuma_geni_i2c_init(&bus) == 0);
    assert(enuma_geni_i2c_write(&bus, 0x40u, &byte, 1u, 0) == GENI_I2C_ERR_TIMEOUT);
    assert(s.cancel_count == 1u);
    assert(s.abort_count == 1u);
    assert(bus.last_irq == 0u);

    // NACK with active bus recovers via CANCEL and returns GENI_I2C_ERR_NACK.
    mock_se_init(&s);
    s.next_cmd_irq = MOCK_M_GP_IRQ_1_NACK;
    s.leave_active_on_err = 1;
    bus = make_bus(&s);
    assert(enuma_geni_i2c_init(&bus) == 0);
    assert(enuma_geni_i2c_write(&bus, 0x40u, &byte, 1u, 0) == GENI_I2C_ERR_NACK);
    assert((bus.last_irq & MOCK_M_GP_IRQ_1_NACK) != 0u);
    assert(s.cancel_count == 1u);
    assert(s.abort_count == 0u);

    // Arbitration lost / protocol error returns GENI_I2C_ERR_IO and recovers.
    mock_se_init(&s);
    s.next_cmd_irq = MOCK_M_GP_IRQ_4_ARB_LOST | MOCK_M_GP_IRQ_3_PROTO;
    s.leave_active_on_err = 1;
    bus = make_bus(&s);
    assert(enuma_geni_i2c_init(&bus) == 0);
    assert(enuma_geni_i2c_write(&bus, 0x40u, &byte, 1u, 0) == GENI_I2C_ERR_IO);
    assert((bus.last_irq & MOCK_M_GP_IRQ_4_ARB_LOST) != 0u);
    assert(s.cancel_count == 1u);
}

static void test_i2c884_wrap2_se1_shared_bus(void)
{
    struct mock_se s;
    mock_se_init(&s);
    struct enuma_geni_i2c bus = make_bus(&s);
    assert(enuma_geni_i2c_init(&bus) == 0);
    assert(enuma_geni_i2c_set_bus_freq(&bus, GENI_I2C_FREQ_FAST_HZ) == 0);
    assert(s.ser_m_clk_cfg == ((2u << 4) | 1u));

    /* Interleaved reads on charge pump master (0x65), slave (0x66), and camera PM8008 (0x08). */
    uint8_t val = 0u;
    s.rx_words[0] = 0x03u; /* SC8551 */
    s.rx_word_count = 1u;
    s.rx_word_pos = 0u;
    assert(enuma_geni_i2c_reg_read(&bus, 0x65u, 0x24u, &val, 1u) == 0);
    assert(val == 0x03u);

    /* Simulate transient NACK on 0x66 with active bus; must recover cleanly. */
    s.next_cmd_irq = MOCK_M_GP_IRQ_1_NACK;
    s.leave_active_on_err = 1;
    assert(enuma_geni_i2c_reg_read(&bus, 0x66u, 0x24u, &val, 1u) == GENI_I2C_ERR_NACK);
    assert(s.cancel_count >= 1u);

    /* Subsequent PM8008 (0x08) transaction on the same bus succeeds cleanly. */
    s.next_cmd_irq = MOCK_M_CMD_DONE;
    s.leave_active_on_err = 0;
    s.rx_words[0] = 0x2du;
    s.rx_word_count = 1u;
    s.rx_word_pos = 0u;
    uint8_t pm_addr[2] = { 0x01u, 0x05u };
    assert(enuma_geni_i2c_write(&bus, 0x08u, pm_addr, 2u, 1) == 0);
    assert(enuma_geni_i2c_read(&bus, 0x08u, &val, 1u) == 0);
    assert(val == 0x2du);
}

int main(void)
{
    test_clock_voting_and_enable();
    test_init_and_poll_limit();
    test_set_bus_freq_scl_counters();
    test_write_read_and_reg_helpers();
    test_error_and_recovery_paths();
    test_i2c884_wrap2_se1_shared_bus();
    printf("test_geni_i2c: all tests passed\n");
    return 0;
}
