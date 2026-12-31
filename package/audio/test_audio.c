// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for enuma CS35L41 octa-amp driver and SM8250 SMEM/GLINK/PIL/APR/Q6AFE/Q6ASM layer.
#include "BoleroTxMacro.h"
#include "Cs35l41Amp.h"
#include "EnumaAudioGuard.h"
#include "EnumaAudioLowLat.h"
#include "EnumaAudioSpin.h"
#include "Sm8250LpassAudio.h"
#include <math.h>
#include "hal/EnumaAudioVolume.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOCK_REG_SLOTS 128

struct mock_reg_entry {
    uint32_t reg;
    uint32_t val;
};

struct mock_cs35l41_chip {
    struct mock_reg_entry regs[MOCK_REG_SLOTS];
    unsigned reg_count;
    uint32_t pending_reg;
    int fail_io;
};

struct mock_i2c_world {
    struct mock_cs35l41_chip chips[2][4]; // [bus 0..1][addr 0x40..0x43]
    unsigned delay_calls;
    unsigned gpio_low_count;
    unsigned gpio_high_count;
    int gpio_levels[3][160];
};

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(&p[0], (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(&p[4], (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static uint32_t mock_chip_rd(const struct mock_cs35l41_chip *c, uint32_t reg)
{
    for (unsigned i = 0; i < c->reg_count; ++i) {
        if (c->regs[i].reg == reg) return c->regs[i].val;
    }
    return 0u;
}

static void mock_chip_wr(struct mock_cs35l41_chip *c, uint32_t reg, uint32_t val)
{
    for (unsigned i = 0; i < c->reg_count; ++i) {
        if (c->regs[i].reg == reg) {
            c->regs[i].val = val;
            return;
        }
    }
    assert(c->reg_count < MOCK_REG_SLOTS);
    c->regs[c->reg_count].reg = reg;
    c->regs[c->reg_count].val = val;
    c->reg_count++;
}

static int mock_i2c_write(void *ctx, uint8_t bus_id, uint8_t addr7,
                          const uint8_t *buf, size_t len, int stop_stretch)
{
    struct mock_i2c_world *w = (struct mock_i2c_world *)ctx;
    if (bus_id >= 2u || addr7 < 0x40u || addr7 > 0x43u) return -22;
    struct mock_cs35l41_chip *c = &w->chips[bus_id][addr7 - 0x40u];
    if (c->fail_io) return -6;
    if (len == 4u) {
        assert(stop_stretch == 1);
        c->pending_reg = get_be32(buf);
        return 0;
    }
    if (len == 8u) {
        assert(stop_stretch == 0);
        uint32_t reg = get_be32(&buf[0]);
        uint32_t val = get_be32(&buf[4]);
        if (reg == CS35L41_REG_IRQ1_STATUS1) {
            uint32_t cur = mock_chip_rd(c, reg);
            mock_chip_wr(c, reg, cur & ~val);
            return 0;
        }
        mock_chip_wr(c, reg, val);
        if (reg == CS35L41_REG_SFT_RESET && val == CS35L41_SFT_RESET_VAL) {
            mock_chip_wr(c, CS35L41_REG_IRQ1_STATUS4, CS35L41_OTP_BOOT_DONE_BIT);
            mock_chip_wr(c, CS35L41_REG_IRQ1_MASK1, 0xFFFFFFFFu);
        }
        if (reg == CS35L41_REG_PWR_CTRL1 && (val & CS35L41_GLOBAL_EN_MASK)) {
            uint32_t cur = mock_chip_rd(c, CS35L41_REG_IRQ1_STATUS1);
            mock_chip_wr(c, CS35L41_REG_IRQ1_STATUS1, cur | CS35L41_IRQ1_PUP_DONE);
        }
        return 0;
    }
    return -22;
}

static int mock_gpio_set_output(void *ctx, enum cs35l41_tlmm_tile tile,
                                uint8_t gpio, int level)
{
    struct mock_i2c_world *w = (struct mock_i2c_world *)ctx;
    assert((unsigned)tile < 3u && gpio < 160u);
    w->gpio_levels[tile][gpio] = level;
    if (level) w->gpio_high_count++;
    else w->gpio_low_count++;
    return 0;
}

static int mock_i2c_read(void *ctx, uint8_t bus_id, uint8_t addr7,
                         uint8_t *buf, size_t len)
{
    struct mock_i2c_world *w = (struct mock_i2c_world *)ctx;
    if (bus_id >= 2u || addr7 < 0x40u || addr7 > 0x43u || len != 4u) return -22;
    struct mock_cs35l41_chip *c = &w->chips[bus_id][addr7 - 0x40u];
    if (c->fail_io) return -6;
    put_be32(buf, mock_chip_rd(c, c->pending_reg));
    return 0;
}

static void mock_delay_us(void *ctx, unsigned us)
{
    (void)us;
    struct mock_i2c_world *w = (struct mock_i2c_world *)ctx;
    if (w) w->delay_calls++;
}

static void init_mock_world(struct mock_i2c_world *w)
{
    memset(w, 0, sizeof(*w));
    for (unsigned b = 0; b < 2u; ++b) {
        for (unsigned a = 0; a < 4u; ++a) {
            mock_chip_wr(&w->chips[b][a], CS35L41_REG_DEVID, CS35L41_CHIP_ID);
            mock_chip_wr(&w->chips[b][a], CS35L41_REG_REVID, 0xB2u);
            mock_chip_wr(&w->chips[b][a], CS35L41_REG_OTPID, 0x08u);
            // OTP_MEM2 covers bits 64..95: bit 80..83 = 0xA (FREQ_TRIM), bit 84 = 1 (TRIM_DONE)
            mock_chip_wr(&w->chips[b][a], CS35L41_REG_OTP_MEM0 + 8u, (0x1Au << 16));
        }
    }
}

static void test_cs35l41_octa_probe_and_config(void)
{
    struct mock_i2c_world world;
    init_mock_world(&world);

    struct cs35l41_bus_ops bus = {
        &world, mock_i2c_write, mock_i2c_read, mock_gpio_set_output, mock_delay_us
    };
    struct cs35l41_amp amps[ENUMA_CS35L41_COUNT];
    unsigned probed = 0;

    assert(cs35l41_array_release_resets(&bus) == CS35L41_OK);
    assert(world.gpio_low_count == 8u && world.gpio_high_count == 8u);
    assert(world.gpio_levels[CS35L41_TLMM_NORTH][6] == 1);
    assert(world.gpio_levels[CS35L41_TLMM_WEST][144] == 1);
    assert(world.gpio_levels[CS35L41_TLMM_SOUTH][62] == 1);

    assert(cs35l41_array_init_and_probe(amps, &bus, &probed) == CS35L41_OK);
    assert(probed == ENUMA_CS35L41_COUNT);
    assert(cs35l41_array_configure_all(amps, 48000u, 32u, 16u) == CS35L41_OK);

    for (unsigned i = 0; i < ENUMA_CS35L41_COUNT; ++i) {
        uint8_t b = amps[i].board.bus_id;
        uint8_t a = amps[i].board.i2c_addr - 0x40u;
        const struct mock_cs35l41_chip *c = &world.chips[b][a];
        assert((mock_chip_rd(c, CS35L41_REG_ASP_FRAME_CONTROL5) & 0x3Fu) == i);
        assert((mock_chip_rd(c, CS35L41_REG_ASP_FRAME_CONTROL1) & 0x3Fu) == i);
        assert((mock_chip_rd(c, CS35L41_REG_BSTCVRT_PEAK_CUR) & CS35L41_BST_IPK_MASK) == 0x40u);
        assert(mock_chip_rd(c, CS35L41_REG_BSTCVRT_COEFF) == ((0x24u << 8) | 0x24u));
        assert(mock_chip_rd(c, CS35L41_REG_BSTCVRT_SLOPE_LBST) == (0x75u << 8));
        assert(mock_chip_rd(c, CS35L41_REG_BSTCVRT_VCTRL1) == 0x6Eu);
        assert((mock_chip_rd(c, CS35L41_REG_PWR_CTRL3) & CS35L41_CLASS_H_EN_BIT) == 0u);
        assert((mock_chip_rd(c, CS35L41_REG_GLOBAL_CLK_CTRL) & CS35L41_GLOBAL_FS_MASK) == 0x03u);
        assert(mock_chip_rd(c, CS35L41_REG_TST_FS_MON0) == ((0x24u << 12) | 0x10u));
        uint32_t pll_ctrl = mock_chip_rd(c, CS35L41_REG_PLL_CLK_CTRL);
        assert(((pll_ctrl >> CS35L41_PLL_REFCLK_FREQ_SHIFT) & 0x3Fu) == CS35L41_PLL_REFCLK_12P288MHZ);
        assert((pll_ctrl & CS35L41_PLL_CLK_EN_BIT) != 0u);
        assert((pll_ctrl & CS35L41_PLL_OPENLOOP_BIT) == 0u);
        assert((mock_chip_rd(c, CS35L41_REG_ASP_CONTROL1) & 0x3Fu) == CS35L41_PLL_REFCLK_12P288MHZ);
        uint32_t sp_fmt = mock_chip_rd(c, CS35L41_REG_ASP_CONTROL2);
        assert((sp_fmt & CS35L41_SP_LRCLK_INV_BIT) != 0u);
        assert((sp_fmt & (1u << 13)) == 0u);
        assert((sp_fmt & (CS35L41_SP_SCLK_MSTR_BIT | CS35L41_SP_LRCLK_MSTR_BIT)) == 0u);
        assert((mock_chip_rd(c, CS35L41_REG_ASP_DATA_CONTROL1) & 0x3Fu) == 16u);
        assert((mock_chip_rd(c, CS35L41_REG_ASP_DATA_CONTROL5) & 0x3Fu) == 16u);
        assert(mock_chip_rd(c, CS35L41_REG_AMP_GAIN_CTRL) ==
               ((0x0Cu << 5) | CS35L41_AMP_GAIN_ZC_BIT));
        assert(amps[i].otp_id == 0x08u);
        assert(amps[i].otp_trimmed == 1u);
        assert((mock_chip_rd(c, CS35L41_REG_TRIM_OSC) & (CS35L41_TRIM_OSC_DONE_BIT | 0xFu)) ==
               (CS35L41_TRIM_OSC_DONE_BIT | 0xAu));
        assert((mock_chip_rd(c, CS35L41_REG_DTEMP_WARN_THLD) & 0x7u) == 3u);
        assert((mock_chip_rd(c, CS35L41_REG_GPIO_PAD_CONTROL) & (1u << 1)) != 0u);
        assert((mock_chip_rd(c, CS35L41_REG_GPIO2_CTRL1) & 0x1Fu) == 0x04u);
        assert((mock_chip_rd(c, CS35L41_REG_IRQ1_MASK1) & CS35L41_IRQ1_FAULT_MASK) == 0u);
        assert(mock_chip_rd(c, CS35L41_REG_DSP1_CCM_CORE_CTRL) == 0u);
    }

    // Verify stereo L/R slot binding using right_channel flag (BLH=1, TLL=6)
    for (unsigned i = 0; i < ENUMA_CS35L41_COUNT; ++i) {
        amps[i].stereo_mode = 1u;
        assert(cs35l41_configure_tdm(&amps[i], 48000u, 32u, 16u) == CS35L41_OK);
        uint8_t b = amps[i].board.bus_id;
        uint8_t a = amps[i].board.i2c_addr - 0x40u;
        uint32_t expected_slot = amps[i].board.right_channel ? 1u : 0u;
        assert((mock_chip_rd(&world.chips[b][a], CS35L41_REG_ASP_FRAME_CONTROL5) & 0x3Fu) == expected_slot);
    }

    // Volume + Mute + Power + PUP_PATCH + PUP_DONE W1C + IRQ read/clear
    assert(cs35l41_array_set_volume_db_q8(amps, 0) == CS35L41_OK);
    assert(cs35l41_array_set_mute(amps, 0) == CS35L41_OK);
    assert(cs35l41_array_set_power(amps, 1) == CS35L41_OK);
    assert(mock_chip_rd(&world.chips[0][0], CS35L41_REG_PUP_PATCH) == 0x002F1AA0u);
    uint32_t irq_sts = 0xFFu;
    assert(cs35l41_read_irq_status(&amps[0], &irq_sts) == CS35L41_OK);
    assert((irq_sts & CS35L41_IRQ1_PUP_DONE) == 0u);
    assert(cs35l41_clear_irq_status(&amps[0], CS35L41_IRQ1_TEMP_WARN) == CS35L41_OK);

    printf("PASS: test_cs35l41_octa_probe_and_config\n");
}

static void test_cs35l41_error_paths(void)
{
    struct mock_i2c_world world;
    init_mock_world(&world);
    mock_chip_wr(&world.chips[1][2], CS35L41_REG_DEVID, 0x00123456u);
    world.chips[0][3].fail_io = 1;

    struct cs35l41_bus_ops bus = { &world, mock_i2c_write, mock_i2c_read, NULL, mock_delay_us };
    struct cs35l41_amp amps[ENUMA_CS35L41_COUNT];
    unsigned probed = 0;

    assert(cs35l41_array_init_and_probe(amps, &bus, &probed) != CS35L41_OK);
    assert(probed == 6u);
    assert(cs35l41_configure_clocks(&amps[0], 48000u, 3u, 32u) == CS35L41_ERR_PARAM);
    assert(cs35l41_configure_tdm(&amps[0], 12345u, 32u, 16u) == CS35L41_ERR_PARAM);
    assert(cs35l41_configure_tdm(&amps[0], 48000u, 16u, 32u) == CS35L41_ERR_PARAM);
    printf("PASS: test_cs35l41_error_paths\n");
}

static void test_smem_and_glink_ring(void)
{
    // Build a synthetic 16 KiB SMEM image with TOC at offset 12 KiB
    uint8_t *smem = (uint8_t *)calloc(1, 0x4000u);
    assert(smem != NULL);
    uint8_t *toc = smem + 0x3000u;
    put_le32(&toc[0], SMEM_TOC_MAGIC);
    put_le32(&toc[4], 1u);
    put_le32(&toc[8], 1u);
    // Entry 0: partition at 0x0000, size 0x2000, host0=APPS(0), host1=ADSP(2)
    put_le32(&toc[32 + 0], 0x0000u);
    put_le32(&toc[32 + 4], 0x2000u);
    put_le16(&toc[32 + 12], SMEM_HOST_APPS);
    put_le16(&toc[32 + 14], SMEM_HOST_ADSP);

    // Partition header "$PRT" at 0x0000 + item 479 (TX_FIFO) + item 480 (RX_FIFO)
    put_le32(&smem[0], SMEM_PART_MAGIC);
    put_le16(&smem[4], SMEM_HOST_APPS);
    put_le16(&smem[6], SMEM_HOST_ADSP);
    put_le32(&smem[8], 0x2000u);
    put_le32(&smem[12], 32u + 16u + 4u + 128u + 16u + 128u);
    // Item 479 at offset 32 (canary=0xA5A5, size=128 after pad_hdr=4, pad_data=8 -> data_sz=120, off=52)
    put_le16(&smem[32 + 0], SMEM_ENTRY_CANARY);
    put_le16(&smem[32 + 2], SMEM_ITEM_GLINK_TX_FIFO);
    put_le32(&smem[32 + 4], 128u);
    put_le16(&smem[32 + 8], 8u);
    put_le16(&smem[32 + 10], 4u);
    // Item 480 at offset 32 + 16 + 4 + 128 = 180 (canary=0xA5A5, size 128)
    put_le16(&smem[180 + 0], SMEM_ENTRY_CANARY);
    put_le16(&smem[180 + 2], SMEM_ITEM_GLINK_RX_FIFO);
    put_le32(&smem[180 + 4], 128u);

    uint32_t part_off = 0, part_sz = 0, item_off = 0, item_sz = 0;
    assert(sm8250_smem_find_partition(smem, 0x4000u, SMEM_HOST_APPS, SMEM_HOST_ADSP,
                                      &part_off, &part_sz) == LPASS_OK);
    assert(part_off == 0u && part_sz == 0x2000u);
    assert(sm8250_smem_find_item(smem + part_off, part_sz, SMEM_ITEM_GLINK_TX_FIFO,
                                 &item_off, &item_sz) == LPASS_OK);
    assert(item_off == 52u && item_sz == 120u);
    assert(sm8250_smem_find_item(smem + part_off, part_sz, SMEM_ITEM_GLINK_RX_FIFO,
                                 &item_off, &item_sz) == LPASS_OK);
    assert(item_off == 196u && item_sz == 128u);
    // Allocate new item 478 (GLINK_XPRT_DESC, 16B) at free_uncached=324
    assert(sm8250_smem_alloc_item(smem + part_off, part_sz, SMEM_ITEM_GLINK_XPRT_DESC,
                                  16u, &item_off, &item_sz) == LPASS_OK);
    assert(item_off == 340u && item_sz == 16u);
    assert(sm8250_smem_find_item(smem + part_off, part_sz, SMEM_ITEM_GLINK_XPRT_DESC,
                                 &item_off, &item_sz) == LPASS_OK);
    assert(item_off == 340u && item_sz == 16u);
    assert(sm8250_smem_find_item(smem + part_off, part_sz, 999u,
                                 &item_off, &item_sz) == LPASS_ERR_NOENT);
    // Corrupt TOC magic -> LPASS_ERR_PROTO
    put_le32(&toc[0], 0xDEADBEEFu);
    assert(sm8250_smem_find_partition(smem, 0x4000u, SMEM_HOST_APPS, SMEM_HOST_ADSP,
                                      &part_off, &part_sz) == LPASS_ERR_PROTO);
    free(smem);

    // GLINK SMEM loopback ring test with shared desc[4] & full handshake
    uint8_t shared_fifo[128];
    uint32_t tx_desc[4] = {0, 0, 0, 0}; // [0]=tx_tail, [1]=tx_head, [2]=rx_tail, [3]=rx_head
    uint32_t rx_desc[4] = {0, 0, 0, 0};
    memset(shared_fifo, 0, sizeof(shared_fifo));
    struct glink_smem_ring tx_ring, rx_ring;
    assert(glink_smem_ring_init(&tx_ring, tx_desc, shared_fifo, sizeof(shared_fifo),
                                shared_fifo, sizeof(shared_fifo)) == LPASS_OK);
    assert(glink_smem_ring_init(&rx_ring, rx_desc, shared_fifo, sizeof(shared_fifo),
                                shared_fifo, sizeof(shared_fifo)) == LPASS_OK);

    // Send OPEN -> channel not yet open for TX_DATA; verify shared tx_desc[1] (tx_head) advances
    assert(glink_smem_send_open(&tx_ring, 1u, SM8250_APR_GLINK_CHANNEL) == LPASS_OK);
    assert(tx_desc[1] > 0u);
    uint8_t apr_dummy[24] = {0};
    assert(glink_smem_send_tx_data(&tx_ring, apr_dummy, sizeof(apr_dummy)) == LPASS_ERR_STATE);

    // Simulate remote VERSION_ACK + OPEN_ACK + RX_INTENT into rx_ring via shared rx_desc
    uint8_t hs_buf[GLINK_HDR_SIZE * 2u + 8u];
    memset(hs_buf, 0, sizeof(hs_buf));
    put_le16(&hs_buf[0], GLINK_CMD_VERSION_ACK);
    put_le16(&hs_buf[2], 1u);
    put_le16(&hs_buf[GLINK_HDR_SIZE + 0], GLINK_CMD_OPEN_ACK);
    put_le16(&hs_buf[GLINK_HDR_SIZE + 2], 7u);
    memcpy(shared_fifo, hs_buf, GLINK_HDR_SIZE * 2u);
    rx_desc[3] = GLINK_HDR_SIZE * 2u; // rx_head
    rx_desc[2] = 0u;                   // rx_tail

    uint16_t cmd = 0;
    size_t out_len = 0;
    assert(glink_smem_poll_rx(&rx_ring, apr_dummy, sizeof(apr_dummy), &out_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_VERSION_ACK && rx_ring.version_acked == 1u);
    assert(glink_smem_poll_rx(&rx_ring, apr_dummy, sizeof(apr_dummy), &out_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_OPEN_ACK && rx_ring.channel_open == 1u && rx_ring.remote_cid == 0u);
    assert(rx_desc[2] == GLINK_HDR_SIZE * 2u); // rx_tail updated in shared desc

    // Wrap-around TX_DATA -> RX_DATA loopback
    tx_ring.channel_open = 1u;
    tx_ring.remote_intent_id = 1u;
    tx_ring.remote_intent_ready = 1u;
    rx_ring.remote_cid = 1u;
    tx_desc[1] = 96u; // tx_head
    tx_desc[0] = 96u; // tx_tail
    uint8_t payload[28];
    for (size_t i = 0; i < sizeof(payload); ++i) payload[i] = (uint8_t)(0xA0u + i);
    assert(glink_smem_send_tx_data(&tx_ring, payload, sizeof(payload)) == LPASS_OK);
    assert(tx_desc[1] < 96u); // wrapped around 128-byte FIFO

    rx_desc[3] = tx_desc[1];
    rx_desc[2] = 96u;
    uint8_t rx_out[64];
    assert(glink_smem_poll_rx(&rx_ring, rx_out, sizeof(rx_out), &out_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_TX_DATA && out_len == sizeof(payload));
    assert(memcmp(rx_out, payload, sizeof(payload)) == 0);

    printf("PASS: test_smem_and_glink_ring\n");
}

static void push_raw_rx(uint8_t *fifo, uint32_t size, uint32_t *head,
                        const uint8_t *src, uint32_t len)
{
    for (uint32_t i = 0u; i < len; ++i) {
        fifo[*head] = src[i];
        if (++(*head) == size) *head = 0u;
    }
}

static void push_rx_cmd(uint8_t *fifo, uint32_t size, uint32_t *head,
                        uint16_t cmd, uint16_t p1, uint32_t p2,
                        const uint8_t *extra, uint32_t extra_len)
{
    uint8_t hdr[8];
    put_le16(&hdr[0], cmd);
    put_le16(&hdr[2], p1);
    put_le32(&hdr[4], p2);
    push_raw_rx(fifo, size, head, hdr, 8u);
    if (extra && extra_len > 0u) {
        push_raw_rx(fifo, size, head, extra, extra_len);
    }
    uint32_t total = 8u + extra_len;
    uint32_t pad = ((total + 7u) & ~7u) - total;
    uint8_t zeros[8] = {0};
    if (pad > 0u) push_raw_rx(fifo, size, head, zeros, pad);
}

struct mock_hs_remote {
    uint8_t *tx_fifo;
    uint8_t *rx_fifo;
    uint32_t *desc;
    uint32_t fifo_size;
    uint32_t db_count;
    int stage;
};

static void mock_hs_doorbell(void *ctx)
{
    struct mock_hs_remote *r = (struct mock_hs_remote *)ctx;
    r->db_count++;
    // Consume TX commands and inject remote ADSP replies into RX FIFO
    while (r->desc[0] != r->desc[1]) {
        uint8_t hdr[8];
        for (uint32_t i = 0u; i < 8u; ++i) {
            hdr[i] = r->tx_fifo[r->desc[0]];
            if (++r->desc[0] == r->fifo_size) r->desc[0] = 0u;
        }
        uint16_t cmd = get_le16(&hdr[0]);
        uint16_t p1 = get_le16(&hdr[2]);
        uint32_t p2 = get_le32(&hdr[4]);
        if (cmd == GLINK_CMD_VERSION) {
            push_rx_cmd(r->rx_fifo, r->fifo_size, &r->desc[3], GLINK_CMD_VERSION_ACK, p1, 0u, NULL, 0u);
        } else if (cmd == GLINK_CMD_OPEN) {
            uint32_t skip = (p2 + 7u) & ~7u;
            r->desc[0] = (r->desc[0] + skip) % r->fifo_size;
            // Reply OPEN_ACK(local_cid=p1), then remote OPEN(rcid=42, "apr_audio_svc"), then RX_INTENT(rcid=42, cnt=2)
            push_rx_cmd(r->rx_fifo, r->fifo_size, &r->desc[3], GLINK_CMD_OPEN_ACK, p1, 0u, NULL, 0u);
            const char *ch = SM8250_APR_GLINK_CHANNEL;
            uint32_t nlen = (uint32_t)strlen(ch) + 1u;
            push_rx_cmd(r->rx_fifo, r->fifo_size, &r->desc[3], GLINK_CMD_OPEN, 42u, nlen,
                        (const uint8_t *)ch, nlen);
            uint8_t intents[16];
            put_le32(&intents[0], 1024u); put_le32(&intents[4], 101u);
            put_le32(&intents[8], 2048u); put_le32(&intents[12], 102u);
            push_rx_cmd(r->rx_fifo, r->fifo_size, &r->desc[3], GLINK_CMD_RX_INTENT, 42u, 2u,
                        intents, sizeof(intents));
        } else if (cmd == GLINK_CMD_RX_INTENT) {
            uint32_t skip = p2 * 8u;
            r->desc[0] = (r->desc[0] + skip) % r->fifo_size;
            r->stage++;
        }
    }
}

static void test_glink_smem_fixes(void)
{
    uint8_t tx_fifo[512];
    uint8_t rx_fifo[512];
    uint32_t desc[4] = {0, 0, 0, 0}; // [0]=tx_tail, [1]=tx_head, [2]=rx_tail, [3]=rx_head
    memset(tx_fifo, 0, sizeof(tx_fifo));
    memset(rx_fifo, 0, sizeof(rx_fifo));

    struct glink_smem_ring ring;
    assert(glink_smem_ring_init(&ring, desc, tx_fifo, sizeof(tx_fifo),
                                rx_fifo, sizeof(rx_fifo)) == LPASS_OK);
    memcpy(ring.target_chan, SM8250_APR_GLINK_CHANNEL, strlen(SM8250_APR_GLINK_CHANNEL) + 1u);
    ring.local_cid = 1u;

    uint8_t apr_buf[64];
    size_t apr_len = 0u;
    uint16_t cmd = 0u;

    // 1. OPEN_ACK must NOT set remote_cid; non-matching OPEN must NOT set remote_cid
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_OPEN_ACK, 1u, 0u, NULL, 0u);
    const char *other_ch = "diag";
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_OPEN, 9u, 5u,
                (const uint8_t *)other_ch, 5u);
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_OPEN_ACK && ring.channel_open == 1u && ring.remote_cid == 0u);
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_OPEN && ring.remote_cid == 0u);

    // Matching OPEN sets remote_cid = 17 and emits OPEN_ACK(17)
    const char *apr_ch = SM8250_APR_GLINK_CHANNEL;
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_OPEN, 17u,
                (uint32_t)strlen(apr_ch) + 1u, (const uint8_t *)apr_ch,
                (uint32_t)strlen(apr_ch) + 1u);
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_OPEN && ring.remote_cid == 17u);
    assert(get_le16(&tx_fifo[0]) == GLINK_CMD_OPEN_ACK && get_le16(&tx_fifo[2]) == 17u);
    desc[0] = desc[1]; // drain TX

    // 2. Multi-intent GLINK_CMD_RX_INTENT: non-matching param1 drains cleanly; matching pushes all cnt entries
    uint8_t wrong_intents[16];
    put_le32(&wrong_intents[0], 512u); put_le32(&wrong_intents[4], 99u);
    put_le32(&wrong_intents[8], 512u); put_le32(&wrong_intents[12], 100u);
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_RX_INTENT, 9u, 2u,
                wrong_intents, sizeof(wrong_intents));
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_RX_INTENT && ring.remote_intent_ready == 0u);
    assert(desc[2] == desc[3]); // fully drained

    uint8_t good_intents[24];
    put_le32(&good_intents[0], 16u);  put_le32(&good_intents[4], 10u);
    put_le32(&good_intents[8], 64u);  put_le32(&good_intents[12], 20u);
    put_le32(&good_intents[16], 128u); put_le32(&good_intents[20], 30u);
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_RX_INTENT, 17u, 3u,
                good_intents, sizeof(good_intents));
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(ring.remote_intent_ready == 1u);
    assert(((ring.remote_iid_head - ring.remote_iid_tail) & 31u) == 3u);

    // Send 32B packet -> must skip 16B intent (10) and pop 64B intent (20)
    uint8_t pkt32[32];
    memset(pkt32, 0x55, sizeof(pkt32));
    uint32_t tx_start = desc[1];
    assert(glink_smem_send_tx_data(&ring, pkt32, sizeof(pkt32)) == LPASS_OK);
    assert(get_le32(&tx_fifo[(tx_start + 4u) % sizeof(tx_fifo)]) == 20u);
    assert(((ring.remote_iid_head - ring.remote_iid_tail) & 31u) == 2u);
    desc[0] = desc[1];

    // Send 100B packet -> pops 128B intent (30)
    uint8_t pkt100[100];
    memset(pkt100, 0xAA, sizeof(pkt100));
    tx_start = desc[1];
    assert(glink_smem_send_tx_data(&ring, pkt100, sizeof(pkt100)) == LPASS_OK);
    assert(get_le32(&tx_fifo[(tx_start + 4u) % sizeof(tx_fifo)]) == 30u);
    assert(((ring.remote_iid_head - ring.remote_iid_tail) & 31u) == 1u);
    desc[0] = desc[1];

    // Send 8B packet -> pops remaining 16B intent (10), FIFO now empty & remote_intent_ready == 0
    uint8_t pkt8[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    tx_start = desc[1];
    assert(glink_smem_send_tx_data(&ring, pkt8, sizeof(pkt8)) == LPASS_OK);
    assert(get_le32(&tx_fifo[(tx_start + 4u) % sizeof(tx_fifo)]) == 10u);
    assert(((ring.remote_iid_head - ring.remote_iid_tail) & 31u) == 0u);
    assert(ring.remote_intent_ready == 0u);
    assert(glink_smem_send_tx_data(&ring, pkt8, sizeof(pkt8)) == LPASS_ERR_STATE);
    desc[0] = desc[1];

    // 3. GLINK_CMD_RX_DONE_W_REUSE (14): wrong channel ignored; matching channel recycles param2
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_RX_DONE_W_REUSE, 9u, 99u, NULL, 0u);
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_RX_DONE_W_REUSE && ring.remote_intent_ready == 0u);

    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_RX_DONE_W_REUSE, 17u, 20u, NULL, 0u);
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(ring.remote_intent_ready == 1u && ((ring.remote_iid_head - ring.remote_iid_tail) & 31u) == 1u);
    tx_start = desc[1];
    assert(glink_smem_send_tx_data(&ring, pkt8, sizeof(pkt8)) == LPASS_OK);
    assert(get_le32(&tx_fifo[(tx_start + 4u) % sizeof(tx_fifo)]) == 20u);
    desc[0] = desc[1];

    // 4. Unknown-channel TX_DATA and oversized TX_DATA drain cleanly without wedging RX FIFO
    uint8_t tx_meta_other[8 + 20];
    put_le32(&tx_meta_other[0], 20u);
    put_le32(&tx_meta_other[4], 0u);
    memset(&tx_meta_other[8], 0xEE, 20u);
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_TX_DATA, 9u, 5u,
                tx_meta_other, sizeof(tx_meta_other));

    uint8_t tx_meta_big[8 + 80];
    put_le32(&tx_meta_big[0], 80u);
    put_le32(&tx_meta_big[4], 0u);
    memset(&tx_meta_big[8], 0xDD, 80u);
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_TX_DATA, 17u, 6u,
                tx_meta_big, sizeof(tx_meta_big));

    uint8_t tx_meta_ok[8 + 12];
    put_le32(&tx_meta_ok[0], 12u);
    put_le32(&tx_meta_ok[4], 0u);
    for (uint8_t i = 0u; i < 12u; ++i) tx_meta_ok[8u + i] = (uint8_t)(0x30u + i);
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_TX_DATA, 17u, 3u,
                tx_meta_ok, sizeof(tx_meta_ok));

    // Poll 1: unknown channel drained cleanly, apr_len == 0, no RX_DONE sent
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_TX_DATA && apr_len == 0u && desc[0] == desc[1]);
    assert(ring.rx_tx_data_other_cnt == 1u && ring.rx_done_reuse_cnt == 0u);
    // Poll 2: oversized (80 > cap 64) on our channel drains cleanly AND still recycles local RX intent!
    tx_start = desc[1];
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_TX_DATA && apr_len == 0u);
    assert(get_le16(&tx_fifo[tx_start % sizeof(tx_fifo)]) == GLINK_CMD_RX_DONE_W_REUSE);
    assert(get_le16(&tx_fifo[(tx_start + 2u) % sizeof(tx_fifo)]) == 1u);
    assert(get_le32(&tx_fifo[(tx_start + 4u) % sizeof(tx_fifo)]) == 6u);
    assert(ring.rx_tx_data_cnt == 1u && ring.rx_done_reuse_cnt == 1u);
    desc[0] = desc[1];
    // Poll 3: matching channel copied and replied with GLINK_CMD_RX_DONE_W_REUSE(14) on local_cid=1
    tx_start = desc[1];
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_TX_DATA && apr_len == 12u);
    assert(memcmp(apr_buf, &tx_meta_ok[8], 12u) == 0);
    assert(get_le16(&tx_fifo[tx_start % sizeof(tx_fifo)]) == GLINK_CMD_RX_DONE_W_REUSE);
    assert(get_le16(&tx_fifo[(tx_start + 2u) % sizeof(tx_fifo)]) == 1u);
    assert(get_le32(&tx_fifo[(tx_start + 4u) % sizeof(tx_fifo)]) == 3u);
    assert(ring.rx_tx_data_cnt == 2u && ring.rx_done_reuse_cnt == 2u);
    desc[0] = desc[1];

    // 5. GLINK_CMD_CLOSE -> GLINK_CMD_CLOSE_ACK(param1)
    tx_start = desc[1];
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_CLOSE, 17u, 0u, NULL, 0u);
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_CLOSE);
    assert(get_le16(&tx_fifo[tx_start % sizeof(tx_fifo)]) == GLINK_CMD_CLOSE_ACK);
    assert(get_le16(&tx_fifo[(tx_start + 2u) % sizeof(tx_fifo)]) == 17u);
    desc[0] = desc[1];

    // 6. GLINK_CMD_RX_INTENT_REQ: match sends RX_INTENT first then REQ_ACK(rcid, 1); mismatch sends REQ_ACK(param1, 0)
    tx_start = desc[1];
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_RX_INTENT_REQ, 17u, 512u, NULL, 0u);
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(get_le16(&tx_fifo[tx_start % sizeof(tx_fifo)]) == GLINK_CMD_RX_INTENT);
    assert(get_le16(&tx_fifo[(tx_start + 2u) % sizeof(tx_fifo)]) == 1u);
    assert(get_le16(&tx_fifo[(tx_start + 16u) % sizeof(tx_fifo)]) == GLINK_CMD_RX_INTENT_REQ_ACK);
    assert(get_le16(&tx_fifo[(tx_start + 18u) % sizeof(tx_fifo)]) == 17u);
    assert(get_le32(&tx_fifo[(tx_start + 20u) % sizeof(tx_fifo)]) == 1u);
    desc[0] = desc[1];

    tx_start = desc[1];
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_RX_INTENT_REQ, 9u, 512u, NULL, 0u);
    assert(glink_smem_poll_rx(&ring, apr_buf, sizeof(apr_buf), &apr_len, &cmd) == LPASS_OK);
    assert(get_le16(&tx_fifo[tx_start % sizeof(tx_fifo)]) == GLINK_CMD_RX_INTENT_REQ_ACK);
    assert(get_le16(&tx_fifo[(tx_start + 2u) % sizeof(tx_fifo)]) == 9u);
    assert(get_le32(&tx_fifo[(tx_start + 4u) % sizeof(tx_fifo)]) == 0u);
    desc[0] = desc[1];

    // 7. Full glink_smem_handshake: queues 8 local RX intents after OPEN_ACK + remote OPEN
    memset(tx_fifo, 0, sizeof(tx_fifo));
    memset(rx_fifo, 0, sizeof(rx_fifo));
    memset(desc, 0, sizeof(desc));
    assert(glink_smem_ring_init(&ring, desc, tx_fifo, sizeof(tx_fifo),
                                rx_fifo, sizeof(rx_fifo)) == LPASS_OK);
    struct mock_hs_remote rem = { tx_fifo, rx_fifo, desc, sizeof(tx_fifo), 0u, 0 };
    assert(glink_smem_handshake(&ring, 1u, SM8250_APR_GLINK_CHANNEL,
                                mock_hs_doorbell, &rem, 32u) == LPASS_OK);
    assert(ring.version_acked == 1u && ring.channel_open == 1u);
    assert(ring.remote_cid == 42u && ring.remote_intent_ready == 1u);
    assert(ring.local_intent_id == 8u && rem.stage == 8);
    assert(((ring.remote_iid_head - ring.remote_iid_tail) & 31u) == 2u);

    printf("PASS: test_glink_smem_fixes\n");
}

static void test_pil_elf_planner(void)
{
    // Build a valid ELF64 .mdt with 2 PT_LOAD segments inside [0x8BB00000, 0x8E000000)
    uint8_t mdt[64 + 2 * 56];
    memset(mdt, 0, sizeof(mdt));
    mdt[0] = 0x7Fu; mdt[1] = 'E'; mdt[2] = 'L'; mdt[3] = 'F';
    mdt[4] = 2u; // ELF64
    put_le64(&mdt[24], 0x8BB00000ULL);
    put_le64(&mdt[32], 64u);
    put_le16(&mdt[54], 56u);
    put_le16(&mdt[56], 2u);

    // Seg 0
    uint8_t *p0 = &mdt[64];
    put_le32(&p0[0], 1u);
    put_le32(&p0[4], 5u);
    put_le64(&p0[8], 0x1000ULL);
    put_le64(&p0[24], 0x8BB00000ULL);
    put_le64(&p0[32], 0x4000ULL);
    put_le64(&p0[40], 0x8000ULL);

    // Seg 1
    uint8_t *p1 = &mdt[64 + 56];
    put_le32(&p1[0], 1u);
    put_le32(&p1[4], 6u);
    put_le64(&p1[8], 0x5000ULL);
    put_le64(&p1[24], 0x8BC00000ULL);
    put_le64(&p1[32], 0x10000ULL);
    put_le64(&p1[40], 0x20000ULL);

    struct pil_elf_plan plan;
    assert(pil_elf_plan_segments(mdt, sizeof(mdt), SM8250_PIL_ADSP_PHYS,
                                 SM8250_PIL_ADSP_SIZE, &plan) == LPASS_OK);
    assert(plan.elf_class == 2u && plan.seg_count == 2u);
    assert(plan.min_paddr == 0x8BB00000ULL && plan.max_paddr == 0x8BC20000ULL);

    // Out-of-bounds non-relocatable paddr -> LPASS_ERR_PROTO
    put_le64(&p1[24], 0x8F000000ULL);
    assert(pil_elf_plan_segments(mdt, sizeof(mdt), SM8250_PIL_ADSP_PHYS,
                                 SM8250_PIL_ADSP_SIZE, &plan) == LPASS_ERR_PROTO);

    // Real on-disk relocatable ELF32 adsp.mdt check (if present in .cache)
    FILE *adsp_f = fopen("../../.cache/firmware/adsp/adsp.mdt", "rb");
    if (adsp_f) {
        fseek(adsp_f, 0, SEEK_END);
        long sz = ftell(adsp_f);
        fseek(adsp_f, 0, SEEK_SET);
        assert(sz > 52);
        uint8_t *adsp_buf = (uint8_t *)malloc((size_t)sz);
        assert(adsp_buf != NULL);
        assert(fread(adsp_buf, 1, (size_t)sz, adsp_f) == (size_t)sz);
        fclose(adsp_f);
        assert(pil_elf_plan_segments(adsp_buf, (size_t)sz, SM8250_PIL_ADSP_PHYS,
                                     SM8250_PIL_ADSP_SIZE, &plan) == LPASS_OK);
        assert(plan.elf_class == 1u && plan.relocate == 1u && plan.has_hash == 1u);
        assert(plan.span_size <= SM8250_PIL_ADSP_SIZE);
        free(adsp_buf);
    }

    printf("PASS: test_pil_elf_planner\n");
}

struct mock_lpass_bus {
    unsigned pil_calls;
    unsigned glink_calls;
    unsigned ipcc_calls;
    uint32_t last_opcodes[32];
    uint16_t routed_copp_id;
    uint16_t mock_copp_rsp_id;
    uint32_t pending_rsp_opcode;
    uint32_t pending_rsp_cmd;
    uint8_t pending_rsp_svc;
    int pil_rc;
    size_t tx_count;
};

static int mock_pil_boot(void *ctx)
{
    struct mock_lpass_bus *b = (struct mock_lpass_bus *)ctx;
    b->pil_calls++;
    return b->pil_rc;
}
static int mock_glink_open(void *ctx, const char *edge, const char *chan)
{
    assert(strcmp(edge, SM8250_GLINK_LABEL_LPASS) == 0);
    assert(strcmp(chan, SM8250_APR_GLINK_CHANNEL) == 0);
    ((struct mock_lpass_bus *)ctx)->glink_calls++;
    return 0;
}
static int mock_send_apr(void *ctx, const uint8_t *pkt, size_t len)
{
    struct mock_lpass_bus *b = (struct mock_lpass_bus *)ctx;
    struct apr_pkt_hdr hdr;
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    assert(b->tx_count < 32u);
    b->last_opcodes[b->tx_count++] = hdr.opcode;
    if (hdr.opcode == AVCS_CMD_GET_FWK_VERSION) {
        b->pending_rsp_opcode = AVCS_CMDRSP_GET_FWK_VERSION;
        b->pending_rsp_cmd = hdr.opcode;
        b->pending_rsp_svc = APR_SVC_ADSP_CORE;
    } else if (hdr.opcode == ASM_CMD_SHARED_MEM_MAP_REGIONS) {
        b->pending_rsp_opcode = ASM_CMDRSP_SHARED_MEM_MAP_REGIONS;
        b->pending_rsp_cmd = hdr.opcode;
        b->pending_rsp_svc = APR_SVC_ADSP_ASM;
    } else if (hdr.opcode == ADM_CMD_DEVICE_OPEN_V5 && b->mock_copp_rsp_id != 0u) {
        b->pending_rsp_opcode = ADM_CMDRSP_DEVICE_OPEN_V5;
        b->pending_rsp_cmd = hdr.opcode;
        b->pending_rsp_svc = APR_SVC_ADSP_ADM;
    } else if (hdr.opcode == AFE_SVC_CMD_SET_PARAM ||
               hdr.opcode == AFE_PORT_CMD_SET_PARAM_V2 ||
               hdr.opcode == AFE_PORT_CMD_DEVICE_START ||
               hdr.opcode == ASM_STREAM_CMD_OPEN_WRITE_V3 ||
               hdr.opcode == ADM_CMD_MATRIX_MAP_ROUTINGS_V5 ||
               hdr.opcode == ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2 ||
               hdr.opcode == ASM_SESSION_CMD_RUN_V2) {
        b->pending_rsp_opcode = APR_BASIC_RSP_RESULT;
        b->pending_rsp_cmd = hdr.opcode;
        b->pending_rsp_svc = hdr.dest_svc;
    }
    if (hdr.opcode == ADM_CMD_MATRIX_MAP_ROUTINGS_V5 && len >= APR_HDR_SIZE + 14u) {
        b->routed_copp_id = get_le16(&pkt[APR_HDR_SIZE + 12u]);
    }
    return 0;
}
static int mock_recv_apr(void *ctx, uint8_t *buf, size_t cap, size_t *out_len)
{
    struct mock_lpass_bus *b = (struct mock_lpass_bus *)ctx;
    if (b->pending_rsp_opcode == 0u) {
        return LPASS_ERR_NOENT;
    }
    uint32_t op = b->pending_rsp_opcode;
    uint32_t cmd = b->pending_rsp_cmd;
    uint8_t svc = b->pending_rsp_svc;
    b->pending_rsp_opcode = 0u;
    uint8_t payload[8];
    memset(payload, 0, sizeof(payload));
    size_t plen = 8u;
    if (op == ASM_CMDRSP_SHARED_MEM_MAP_REGIONS) {
        put_le32(&payload[0], 0xCAFE0001u);
        plen = 4u;
    } else if (op == ADM_CMDRSP_DEVICE_OPEN_V5) {
        put_le32(&payload[0], 0u); // status = OK
        put_le16(&payload[4], b->mock_copp_rsp_id);
    } else if (op == APR_BASIC_RSP_RESULT) {
        put_le32(&payload[0], cmd);
        put_le32(&payload[4], 0u); // status = OK
    }
    struct apr_pkt_hdr rsp_hdr = {
        apr_make_hdr_field(APR_MSG_TYPE_CMD_RSP, APR_HDR_SIZE), 0,
        svc, APR_DOMAIN_ADSP, 0, svc, APR_DOMAIN_APPS, 0,
        1u, op
    };
    return apr_encode_packet(buf, cap, &rsp_hdr, payload, plen, out_len);
}
static void mock_ring_ipcc(void *ctx, uint32_t client_id, uint32_t signal_id)
{
    assert(client_id == SM8250_IPCC_CLIENT_LPASS && signal_id == SM8250_IPCC_SIGNAL_GLINK);
    ((struct mock_lpass_bus *)ctx)->ipcc_calls++;
}

static void test_lpass_apr_q6afe_q6asm_and_tone(void)
{
    struct apr_pkt_hdr bad_hdr;
    uint8_t tiny[8] = {0};
    assert(apr_decode_header(tiny, sizeof(tiny), &bad_hdr) == LPASS_ERR_PROTO);

    struct mock_lpass_bus mb;
    memset(&mb, 0, sizeof(mb));
    mb.mock_copp_rsp_id = 0x002Au;
    struct sm8250_lpass_transport_ops ops = {
        &mb, mock_pil_boot, mock_glink_open, mock_send_apr, mock_recv_apr, mock_ring_ipcc, NULL
    };

    struct sm8250_lpass_audio audio;
    sm8250_lpass_audio_init(&audio, &ops);
    assert(sm8250_lpass_audio_start_tdm(&audio, &audio.tdm) == LPASS_ERR_STATE);

    // Verify bringup propagates specific negative PIL error codes (e.g. LPASS_ERR_NOENT).
    mb.pil_rc = LPASS_ERR_NOENT;
    assert(sm8250_lpass_audio_bringup(&audio) == LPASS_ERR_NOENT);
    mb.pil_rc = 0;

    assert(sm8250_lpass_audio_bringup(&audio) == LPASS_OK);
    assert(sm8250_lpass_audio_start_tdm(&audio, &audio.tdm) == LPASS_OK);

    // Map PCM buffer synchronously captures ASM_CMDRSP_SHARED_MEM_MAP_REGIONS before OPEN_WRITE_V3
    assert(sm8250_lpass_audio_map_pcm_buffer(&audio, 0x90000000ULL, 32768u) == LPASS_OK);
    assert(audio.mem_map_handle == 0xCAFE0001u);
    assert(audio.last_rx_opcode == ASM_CMDRSP_SHARED_MEM_MAP_REGIONS);
    uint8_t rsp_pkt[64];
    size_t rsp_len = 0;
    struct apr_pkt_hdr rsp_hdr = {
        apr_make_hdr_field(APR_MSG_TYPE_CMD_RSP, APR_HDR_SIZE), 0,
        APR_SVC_ADSP_ASM, APR_DOMAIN_ADSP, 0, APR_SVC_ADSP_ASM, APR_DOMAIN_APPS, 0,
        1u, ASM_CMDRSP_SHARED_MEM_MAP_REGIONS
    };

    // Verify q6afe_build_clock_set Linux 6.18.54 layout (AFE_SVC_CMD_SET_PARAM, 48B payload, no port_id)
    uint8_t chk_pkt[128];
    size_t chk_len = 0;
    assert(q6afe_build_clock_set(chk_pkt, sizeof(chk_pkt), 7u, AFE_PORT_ID_TERTIARY_TDM_RX_0,
                                 Q6AFE_LPASS_CLK_ID_TER_TDM_IBIT, 12288000u, 1u, &chk_len) == LPASS_OK);
    assert(chk_len == APR_HDR_SIZE + 48u);
    struct apr_pkt_hdr clk_hdr;
    assert(apr_decode_header(chk_pkt, chk_len, &clk_hdr) == LPASS_OK);
    assert(clk_hdr.opcode == AFE_SVC_CMD_SET_PARAM && clk_hdr.dest_svc == APR_SVC_ADSP_AFE);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 0]) == 32u); // 12 + 20
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 4]) == 0u);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 16]) == AFE_MODULE_CLOCK_SET);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 20]) == AFE_PARAM_ID_CLOCK_SET);
    assert(get_le16(&chk_pkt[APR_HDR_SIZE + 24]) == 20u);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 32]) == Q6AFE_LPASS_CLK_ID_TER_TDM_IBIT);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 36]) == 12288000u);
    assert(get_le16(&chk_pkt[APR_HDR_SIZE + 40]) == Q6AFE_LPASS_CLK_ATTR_COUPLE_NO);
    assert(get_le16(&chk_pkt[APR_HDR_SIZE + 42]) == 0u);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 44]) == 1u);

    // Verify Q6AFE TDM payload byte offsets & AFE_MODULE_AUDIO_DEV_INTERFACE (0x0001020C)
    assert(q6afe_build_tdm_set_param(chk_pkt, sizeof(chk_pkt), 1u, &audio.tdm, &chk_len) == LPASS_OK);
    assert(chk_len == APR_HDR_SIZE + 64u);
    assert(chk_pkt[APR_HDR_SIZE + 2] == 48u); // payload_size u16 at [2..3]
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 16]) == 0x0001020Cu);
    assert(chk_pkt[APR_HDR_SIZE + 54] == 1u); // invert_sync = 1
    assert(chk_pkt[APR_HDR_SIZE + 56] == 1u); // data_delay = 1

    // Verify Q6AFE TDM slot mapping (AFE_MODULE_TDM 0x0001028A, param 0x00010297, 28B body)
    assert(q6afe_build_tdm_slot_mapping(chk_pkt, sizeof(chk_pkt), 1u, &audio.tdm, &chk_len) == LPASS_OK);
    assert(chk_len == APR_HDR_SIZE + 56u);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 16]) == AFE_MODULE_TDM);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 20]) == AFE_PARAM_ID_PORT_SLOT_MAPPING_CONFIG);
    assert(get_le16(&chk_pkt[APR_HDR_SIZE + 24]) == 28u);
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 28]) == 1u);  // minor_ver
    assert(get_le16(&chk_pkt[APR_HDR_SIZE + 32]) == 8u);  // num_ch
    assert(get_le16(&chk_pkt[APR_HDR_SIZE + 34]) == 16u); // bitwidth
    assert(get_le32(&chk_pkt[APR_HDR_SIZE + 36]) == 0u);  // align
    for (uint16_t s = 0u; s < 8u; ++s) {
        assert(get_le16(&chk_pkt[APR_HDR_SIZE + 40u + s * 2u]) == (uint16_t)(s * 4u));
    }

    // Verify Q6ADM MATRIX_MAP dest_port == 0 and 8ch channel maps [1,2,6,3,4,5,8,9]
    assert(q6adm_build_matrix_map_routings_v5(chk_pkt, sizeof(chk_pkt), 4u, 1u, 0x2Au, &chk_len) == LPASS_OK);
    assert(apr_decode_header(chk_pkt, chk_len, &clk_hdr) == LPASS_OK);
    assert(clk_hdr.dest_port == 0u);
    static const uint8_t kExpected8Ch[8] = {1, 2, 6, 3, 4, 5, 8, 9};
    assert(q6adm_build_device_open_v5(chk_pkt, sizeof(chk_pkt), 5u, AFE_PORT_ID_TERTIARY_TDM_RX_0, 8u, 48000u, 16u, &chk_len) == LPASS_OK);
    assert(memcmp(&chk_pkt[APR_HDR_SIZE + 20], kExpected8Ch, 8u) == 0);
    assert(q6asm_build_media_fmt_update_v2(chk_pkt, sizeof(chk_pkt), 6u, 1u, 1u, 48000u, 8u, 16u, &chk_len) == LPASS_OK);
    assert(memcmp(&chk_pkt[APR_HDR_SIZE + 16], kExpected8Ch, 8u) == 0);

    // Verify Q6ASM MEM_MAP pool_id=3 (20B payload, service port 0) and WRITE_V2 flags at offset 28
    assert(q6asm_build_mem_map_regions(chk_pkt, sizeof(chk_pkt), 2u, 1u, 0x90000000ULL, 32768u, &chk_len) == LPASS_OK);
    assert(chk_len == APR_HDR_SIZE + 20u);
    assert(chk_pkt[APR_HDR_SIZE + 0] == ADSP_MEMORY_MAP_SHMEM8_4K_POOL);
    assert(q6asm_build_write_v2(chk_pkt, sizeof(chk_pkt), 3u, 1u, 1u, 0xCAFE0001u, 0x90000000ULL, 15360u, 0x5Au, &chk_len) == LPASS_OK);
    assert(chk_pkt[APR_HDR_SIZE + 28] == 0x5Au);

    // Verify open_and_run_pcm ordering: OPEN_WRITE_V3 -> ADM_OPEN -> MATRIX_MAP -> MEDIA_FMT -> RUN_V2
    size_t tx_before_open = mb.tx_count;
    assert(sm8250_lpass_audio_open_and_run_pcm(&audio, 48000u, 8u, 16u) == LPASS_OK);
    assert(audio.adm_copp_id == 0x002Au);
    assert(audio.active_channels == 8u);
    assert(mb.routed_copp_id == 0x002Au);
    assert(mb.tx_count == tx_before_open + 5u);
    assert(mb.last_opcodes[tx_before_open + 0u] == ASM_STREAM_CMD_OPEN_WRITE_V3);
    assert(mb.last_opcodes[tx_before_open + 1u] == ADM_CMD_DEVICE_OPEN_V5);
    assert(mb.last_opcodes[tx_before_open + 2u] == ADM_CMD_MATRIX_MAP_ROUTINGS_V5);
    assert(mb.last_opcodes[tx_before_open + 3u] == ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2);
    assert(mb.last_opcodes[tx_before_open + 4u] == ASM_SESSION_CMD_RUN_V2);

    // Also verify direct ADM_CMDRSP_DEVICE_OPEN_V5 copp_id update via handle_apr_rx
    uint8_t adm_rsp_payload[8];
    memset(adm_rsp_payload, 0, sizeof(adm_rsp_payload));
    put_le32(&adm_rsp_payload[0], 0u);
    put_le16(&adm_rsp_payload[4], 0x0077u);
    rsp_hdr.src_svc = APR_SVC_ADSP_ADM;
    rsp_hdr.dest_svc = APR_SVC_ADSP_ADM;
    rsp_hdr.opcode = ADM_CMDRSP_DEVICE_OPEN_V5;
    assert(apr_encode_packet(rsp_pkt, sizeof(rsp_pkt), &rsp_hdr,
                             adm_rsp_payload, sizeof(adm_rsp_payload), &rsp_len) == LPASS_OK);
    assert(sm8250_lpass_audio_handle_apr_rx(&audio, rsp_pkt, rsp_len) == LPASS_OK);
    assert(audio.adm_copp_id == 0x0077u);
    // Error status in ADM_CMDRSP_DEVICE_OPEN_V5 must NOT clobber adm_copp_id
    put_le32(&adm_rsp_payload[0], 1u);
    put_le16(&adm_rsp_payload[4], 0x0099u);
    assert(apr_encode_packet(rsp_pkt, sizeof(rsp_pkt), &rsp_hdr,
                             adm_rsp_payload, sizeof(adm_rsp_payload), &rsp_len) == LPASS_OK);
    assert(sm8250_lpass_audio_handle_apr_rx(&audio, rsp_pkt, rsp_len) == LPASS_ERR_IO);
    assert(audio.adm_copp_id == 0x0077u);

    assert(sm8250_lpass_audio_submit_pcm(&audio, 0x90000000ULL, 15360u) == LPASS_OK);

    // Simulate ASM_DATA_EVENT_WRITE_DONE_V2
    uint8_t done_payload[16] = {0};
    rsp_hdr.opcode = ASM_DATA_EVENT_WRITE_DONE_V2;
    assert(apr_encode_packet(rsp_pkt, sizeof(rsp_pkt), &rsp_hdr,
                             done_payload, sizeof(done_payload), &rsp_len) == LPASS_OK);
    assert(sm8250_lpass_audio_handle_apr_rx(&audio, rsp_pkt, rsp_len) == LPASS_OK);
    assert(audio.frames_completed == 1u);

    assert(sm8250_lpass_audio_unmap_pcm_buffer(&audio) == LPASS_OK);
    assert(sm8250_lpass_audio_stop(&audio) == LPASS_OK);

    // Test 48kHz 8-channel test tone generator
    int16_t pcm[960 * 8];
    assert(enuma_audio_generate_test_tone_s16(pcm, 960u, 8u, 48000u, 440u, 8192) == LPASS_OK);
    assert(pcm[0] == 0);
    for (unsigned ch = 1; ch < 8u; ++ch) {
        assert(pcm[100 * 8 + ch] == pcm[100 * 8 + 0]);
    }
    assert(enuma_audio_generate_test_tone_s16(pcm, 960u, 0u, 48000u, 440u, 8192) == LPASS_ERR_PARAM);

    printf("PASS: test_lpass_apr_q6afe_q6asm_and_tone\n");
}

struct mock_pas_ctx {
    uint32_t funcs[4];
    uint32_t arginfos[4];
    unsigned calls;
};

static int mock_smc_call(void *ctx, uint32_t func_id, uint32_t arginfo,
                         uint64_t a0, uint64_t a1, uint64_t a2,
                         int64_t *out_r0, uint64_t *out_r1)
{
    (void)a1; (void)a2;
    struct mock_pas_ctx *p = (struct mock_pas_ctx *)ctx;
    assert(a0 == SM8250_LPASS_PAS_ID);
    assert(p->calls < 4u);
    p->funcs[p->calls] = func_id;
    p->arginfos[p->calls] = arginfo;
    p->calls++;
    if (out_r0) *out_r0 = 0;
    if (out_r1) *out_r1 = 0;
    return 0;
}

static void test_tlmm_and_pas_smc(void)
{
    uint32_t *tlmm_west = (uint32_t *)calloc(140u * 0x1000u / 4u, sizeof(uint32_t));
    uint32_t *tlmm_south = (uint32_t *)calloc(140u * 0x1000u / 4u, sizeof(uint32_t));
    assert(tlmm_west != NULL && tlmm_south != NULL);
    // Mark GPIO 133 as owned by south via GPIO_ID_STATUS BIT(0)
    tlmm_south[(ENUMA_TERT_TDM_GPIO_SCK * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    assert(sm8250_tlmm_find_tile(tlmm_west, tlmm_south, NULL, ENUMA_TERT_TDM_GPIO_SCK) == tlmm_south);
    assert(sm8250_tlmm_config_tert_tdm_tiles(tlmm_west, tlmm_south, NULL, 1) == LPASS_OK);
    uint32_t sck_cfg = tlmm_south[(ENUMA_TERT_TDM_GPIO_SCK * SM8250_TLMM_GPIO_STRIDE) / 4u];
    uint32_t dout_cfg = tlmm_west[(ENUMA_TERT_TDM_GPIO_DOUT * SM8250_TLMM_GPIO_STRIDE) / 4u];
    assert(((sck_cfg >> 2) & 0xFu) == 1u);
    assert(((sck_cfg >> 6) & 0x7u) == 3u);
    assert((sck_cfg & (1u << 9)) != 0u);
    // GPIO 137 (mi2s2_data1 DOUT) must use func=3 per Linux pinctrl-sm8250.c:1271
    assert(((dout_cfg >> 2) & 0xFu) == 3u);
    assert(sm8250_tlmm_config_tert_tdm_tiles(tlmm_west, tlmm_south, NULL, 0) == LPASS_OK);

    // Also verify single-tile sm8250_tlmm_config_tert_tdm() sets GPIO 137 func=3
    assert(sm8250_tlmm_config_tert_tdm(tlmm_west, 1) == LPASS_OK);
    assert(((tlmm_west[(ENUMA_TERT_TDM_GPIO_SCK  * SM8250_TLMM_GPIO_STRIDE) / 4u] >> 2) & 0xFu) == 1u);
    assert(((tlmm_west[(ENUMA_TERT_TDM_GPIO_DIN  * SM8250_TLMM_GPIO_STRIDE) / 4u] >> 2) & 0xFu) == 1u);
    assert(((tlmm_west[(ENUMA_TERT_TDM_GPIO_WS   * SM8250_TLMM_GPIO_STRIDE) / 4u] >> 2) & 0xFu) == 1u);
    assert(((tlmm_west[(ENUMA_TERT_TDM_GPIO_DOUT * SM8250_TLMM_GPIO_STRIDE) / 4u] >> 2) & 0xFu) == 3u);
    assert(sm8250_tlmm_config_tert_tdm(tlmm_west, 0) == LPASS_OK);
    free(tlmm_south);
    free(tlmm_west);

    struct mock_pas_ctx mp = {{0}, {0}, 0};
    struct sm8250_pas_ops pas = { &mp, mock_smc_call, NULL };
    assert(sm8250_pas_init_image(&pas, SM8250_LPASS_PAS_ID, 0x8BA00000ULL) == LPASS_OK);
    assert(sm8250_pas_mem_setup(&pas, SM8250_LPASS_PAS_ID, SM8250_PIL_ADSP_PHYS, SM8250_PIL_ADSP_SIZE) == LPASS_OK);
    assert(sm8250_pas_auth_and_reset(&pas, SM8250_LPASS_PAS_ID) == LPASS_OK);
    assert(sm8250_pas_shutdown(&pas, SM8250_LPASS_PAS_ID) == LPASS_OK);
    assert(mp.calls == 4u);
    assert(mp.funcs[0] == TZ_PIL_INIT_ID && mp.arginfos[0] == TZ_PIL_INIT_ARGINFO);
    assert(mp.funcs[1] == TZ_PIL_MEM_ID && mp.arginfos[1] == TZ_PIL_MEM_ARGINFO);
    assert(mp.funcs[2] == TZ_PIL_AUTH_RESET_ID && mp.arginfos[2] == TZ_PIL_AUTH_ARGINFO);
    assert(mp.funcs[3] == TZ_PIL_SHUTDOWN_ID && mp.arginfos[3] == TZ_PIL_SHUTDOWN_ARGINFO);
    printf("PASS: test_tlmm_and_pas_smc\n");
}

struct mock_qmp_aop_ctx {
    uint32_t *msgram;
    uint32_t mbox_off;
    uint32_t captured_len;
    int unresponsive;
    char captured_msg[QMP_MSG_MAX_LEN];
};

static void mock_qmp_aop_delay(void *ctx, unsigned us)
{
    (void)us;
    struct mock_qmp_aop_ctx *q = (struct mock_qmp_aop_ctx *)ctx;
    if (q->unresponsive) return;
    // Exact Linux qcom_aoss.c AOP responder behavior:
    //   - Responds to UCORE_LINK_ACK (0x10) + MCORE_LINK_STATE (0x24) by setting MCORE_LINK_ACK (0x28)
    //   - Responds to MCORE_CH_STATE (0x2C) by setting UCORE_CH_STATE (0x14) + MCORE_CH_ACK (0x30)
    if (q->msgram[QMP_DESC_UCORE_LINK_ACK_OFF / 4u] == QMP_STATE_UP &&
        q->msgram[QMP_DESC_MCORE_LINK_STATE_OFF / 4u] == QMP_STATE_UP &&
        q->msgram[QMP_DESC_MCORE_LINK_ACK_OFF / 4u] != QMP_STATE_UP) {
        q->msgram[QMP_DESC_UCORE_LINK_STATE_OFF / 4u] = QMP_STATE_UP;
        q->msgram[QMP_DESC_MCORE_LINK_ACK_OFF / 4u] = QMP_STATE_UP;
    }
    if (q->msgram[QMP_DESC_MCORE_CH_STATE_OFF / 4u] == QMP_STATE_UP &&
        (q->msgram[QMP_DESC_UCORE_CH_STATE_OFF / 4u] != QMP_STATE_UP ||
         q->msgram[QMP_DESC_MCORE_CH_ACK_OFF / 4u] != QMP_STATE_UP)) {
        q->msgram[QMP_DESC_UCORE_CH_STATE_OFF / 4u] = QMP_STATE_UP;
        q->msgram[QMP_DESC_MCORE_CH_ACK_OFF / 4u] = QMP_STATE_UP;
    }
    uint32_t len = q->msgram[q->mbox_off / 4u];
    if (len > 0u && len <= QMP_MSG_MAX_LEN) {
        q->captured_len = len;
        memset(q->captured_msg, 0, sizeof(q->captured_msg));
        for (uint32_t off = 0u; off < len; off += 4u) {
            uint32_t w = q->msgram[(q->mbox_off + 4u + off) / 4u];
            put_le32((uint8_t *)&q->captured_msg[off], w);
        }
        q->msgram[q->mbox_off / 4u] = 0u; // AOP consumes message
    }
}

static void test_hwlock_qmp_and_smp2p(void)
{
    // 1. TCSR hwlock try_lock / unlock
    assert(sm8250_tcsr_hwlock_try_lock(NULL, 4u) == LPASS_ERR_PARAM);
    volatile uint32_t hwlock_reg = 0u;
    assert(sm8250_tcsr_hwlock_try_lock(&hwlock_reg, 4u) == LPASS_OK);
    assert(hwlock_reg == 1u);
    sm8250_tcsr_hwlock_unlock(&hwlock_reg);
    assert(hwlock_reg == 0u);

    // 2. AOSS QMP mailbox handshake + ADSP load_state on/off
    uint32_t msgram[SM8250_AOSS_QMP_SIZE / 4u];
    uint32_t ipcc[SM8250_IPCC_SIZE / 4u];
    memset(msgram, 0, sizeof(msgram));
    memset(ipcc, 0, sizeof(ipcc));
    ipcc[SM8250_IPCC_REG_SEND_ID / 4u] = 0xDEADBEEFu;

    struct mock_qmp_aop_ctx qctx;
    memset(&qctx, 0, sizeof(qctx));
    qctx.msgram = msgram;
    qctx.mbox_off = 0x40u;

    // Bad magic -> LPASS_ERR_PROTO
    assert(sm8250_qmp_send_adsp_load_state(msgram, ipcc, 1, mock_qmp_aop_delay, &qctx, 8u) == LPASS_ERR_PROTO);

    // Verify Linux qcom_aoss.c grouped ucore (0x0C..0x20) / mcore (0x24..0x38) offsets
    assert(QMP_DESC_UCORE_LINK_STATE_OFF == 0x0Cu);
    assert(QMP_DESC_UCORE_MBOX_SIZE_OFF == 0x1Cu);
    assert(QMP_DESC_MCORE_LINK_STATE_OFF == 0x24u);
    assert(QMP_DESC_MCORE_CH_STATE_OFF == 0x2Cu);
    assert(QMP_DESC_MCORE_MBOX_OFF == 0x38u);

    msgram[QMP_DESC_MAGIC_OFF / 4u] = QMP_DESC_MAGIC;
    msgram[QMP_DESC_VERSION_OFF / 4u] = QMP_DESC_VERSION;
    msgram[QMP_DESC_MCORE_MBOX_SIZE_OFF / 4u] = 0x60u;
    msgram[QMP_DESC_MCORE_MBOX_OFF / 4u] = 0x40u;

    // Cold start (m_link=0, m_ch=0): APPS writes UCORE_*_ACK (0x10/0x18) + MCORE_*_STATE (0x24/0x2C),
    // AOP writes MCORE_*_ACK (0x28/0x30) + UCORE_*_STATE (0x0C/0x14).
    msgram[QMP_DESC_UCORE_LINK_STATE_OFF / 4u] = QMP_STATE_UP;
    assert(sm8250_qmp_send_adsp_load_state(msgram, ipcc, 1, mock_qmp_aop_delay, &qctx, 8u) == LPASS_OK);
    assert(msgram[QMP_DESC_UCORE_LINK_STATE_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_UCORE_LINK_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_LINK_STATE_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_LINK_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_CH_STATE_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_UCORE_CH_STATE_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_CH_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_UCORE_CH_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(qctx.captured_len == 56u);
    assert(strcmp(qctx.captured_msg, "{class: image, res: load_state, name: adsp, val: on}") == 0);
    assert(ipcc[SM8250_IPCC_REG_SEND_ID / 4u] == ((SM8250_IPCC_CLIENT_AOP << 16) | SM8250_IPCC_SIGNAL_QMP));

    // Already fully open (all 8 words UP): sends directly without re-handshaking
    assert(sm8250_qmp_send_adsp_load_state(msgram, ipcc, 0, mock_qmp_aop_delay, &qctx, 8u) == LPASS_OK);
    assert(strcmp(qctx.captured_msg, "{class: image, res: load_state, name: adsp, val: off}") == 0);

    // UEFI closed channel (QMP_STATE_DOWN = 0xFFFF0000): must NOT skip handshake; must re-open cleanly
    msgram[QMP_DESC_MCORE_LINK_STATE_OFF / 4u] = QMP_STATE_DOWN;
    msgram[QMP_DESC_MCORE_LINK_ACK_OFF / 4u] = QMP_STATE_DOWN;
    msgram[QMP_DESC_MCORE_CH_STATE_OFF / 4u] = QMP_STATE_DOWN;
    msgram[QMP_DESC_MCORE_CH_ACK_OFF / 4u] = QMP_STATE_DOWN;
    msgram[QMP_DESC_UCORE_LINK_ACK_OFF / 4u] = QMP_STATE_DOWN;
    msgram[QMP_DESC_UCORE_CH_STATE_OFF / 4u] = QMP_STATE_DOWN;
    msgram[QMP_DESC_UCORE_CH_ACK_OFF / 4u] = QMP_STATE_DOWN;
    qctx.captured_len = 0u;
    assert(sm8250_qmp_send_adsp_load_state(msgram, ipcc, 1, mock_qmp_aop_delay, &qctx, 8u) == LPASS_OK);
    assert(msgram[QMP_DESC_UCORE_LINK_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_LINK_STATE_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_LINK_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_CH_STATE_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_UCORE_CH_STATE_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_CH_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_UCORE_CH_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(qctx.captured_len == 56u);

    // Unresponsive AOP with QMP_STATE_DOWN: must fail LPASS_ERR_STATE without touching AOP-owned ACKs or mbox_off
    msgram[QMP_DESC_MCORE_LINK_STATE_OFF / 4u] = QMP_STATE_DOWN;
    msgram[QMP_DESC_UCORE_LINK_STATE_OFF / 4u] = QMP_STATE_DOWN;
    msgram[QMP_DESC_MCORE_LINK_ACK_OFF / 4u] = 0x12345678u;
    msgram[0x40u / 4u] = 0u;
    qctx.unresponsive = 1;
    assert(sm8250_qmp_send_adsp_load_state(msgram, ipcc, 1, mock_qmp_aop_delay, &qctx, 4u) == LPASS_ERR_STATE);
    assert(msgram[QMP_DESC_UCORE_LINK_ACK_OFF / 4u] == QMP_STATE_UP);
    assert(msgram[QMP_DESC_MCORE_LINK_ACK_OFF / 4u] == 0x12345678u);
    assert(msgram[QMP_DESC_UCORE_LINK_STATE_OFF / 4u] == QMP_STATE_DOWN);
    assert(msgram[0x40u / 4u] == 0u);
    qctx.unresponsive = 0;

    // Out-of-bounds mbox_off (>= 0x400) -> LPASS_ERR_PROTO
    msgram[QMP_DESC_MCORE_MBOX_OFF / 4u] = 0x500u;
    assert(sm8250_qmp_send_adsp_load_state(msgram, ipcc, 1, mock_qmp_aop_delay, &qctx, 4u) == LPASS_ERR_PROTO);

    // 3. SMP2P SMEM item 443 reader
    uint8_t part[512];
    memset(part, 0, sizeof(part));
    put_le32(&part[0], SMEM_PART_MAGIC);
    put_le16(&part[4], SMEM_HOST_APPS);
    put_le16(&part[6], SMEM_HOST_ADSP);
    put_le32(&part[8], sizeof(part));
    put_le32(&part[12], 32u); // free_uncached

    uint32_t bits = 0xFFFFFFFFu;
    assert(sm8250_smp2p_read_bits(part, sizeof(part), SMEM_ITEM_SMP2P_ADSP_IN, &bits) == LPASS_ERR_NOENT);

    uint32_t smp_off = 0u, smp_sz = 0u;
    assert(sm8250_smem_alloc_item(part, sizeof(part), SMEM_ITEM_SMP2P_ADSP_IN, 60u, &smp_off, &smp_sz) == LPASS_OK);
    uint8_t *smp = part + smp_off;
    // Bad magic -> LPASS_ERR_PROTO
    assert(sm8250_smp2p_read_bits(part, sizeof(part), SMEM_ITEM_SMP2P_ADSP_IN, &bits) == LPASS_ERR_PROTO);

    put_le32(&smp[0], SM8250_SMP2P_MAGIC);
    smp[4] = 1u; // version
    put_le16(&smp[8], SMEM_HOST_ADSP);
    put_le16(&smp[10], SMEM_HOST_APPS);
    put_le16(&smp[12], 2u); // total_entries
    put_le16(&smp[14], 0u); // valid_entries = 0
    assert(sm8250_smp2p_read_bits(part, sizeof(part), SMEM_ITEM_SMP2P_ADSP_IN, &bits) == LPASS_OK);
    assert(bits == 0u);

    put_le16(&smp[14], 1u); // valid_entries = 1
    memcpy(&smp[20], "slave-kernel", 12u);
    put_le32(&smp[20 + 16], SM8250_SMP2P_BIT_READY | SM8250_SMP2P_BIT_HANDOVER);
    assert(sm8250_smp2p_read_bits(part, sizeof(part), SMEM_ITEM_SMP2P_ADSP_IN, &bits) == LPASS_OK);
    assert(bits == (SM8250_SMP2P_BIT_READY | SM8250_SMP2P_BIT_HANDOVER));

    // 4. Outbound SMP2P item 443 (SMEM_ITEM_SMP2P_ADSP_OUT, 340B) layout verification
    uint8_t part_out[1024];
    memset(part_out, 0, sizeof(part_out));
    put_le32(&part_out[0], SMEM_PART_MAGIC);
    put_le16(&part_out[4], SMEM_HOST_APPS);
    put_le16(&part_out[6], SMEM_HOST_ADSP);
    put_le32(&part_out[8], sizeof(part_out));
    put_le32(&part_out[12], 32u); // free_uncached

    uint32_t out_off = 0u, out_sz = 0u;
    assert(sm8250_smp2p_init_outbound(part_out, sizeof(part_out), SMEM_ITEM_SMP2P_ADSP_OUT,
                                      SMEM_HOST_APPS, SMEM_HOST_ADSP, &out_off, &out_sz) == LPASS_OK);
    assert(out_sz == SM8250_SMP2P_ITEM_SIZE && out_sz == 340u);

    uint32_t find_off = 0u, find_sz = 0u;
    assert(sm8250_smem_find_item(part_out, sizeof(part_out), SMEM_ITEM_SMP2P_ADSP_OUT,
                                 &find_off, &find_sz) == LPASS_OK);
    assert(find_off == out_off && find_sz == 340u);

    const uint8_t *smp_out = part_out + out_off;
    assert(get_le32(&smp_out[0]) == SM8250_SMP2P_MAGIC);
    assert(smp_out[4] == 1u); // version = 1
    assert(smp_out[5] == 0u && smp_out[6] == 0u && smp_out[7] == 0u); // features = 0
    assert(get_le16(&smp_out[8]) == SMEM_HOST_APPS);
    assert(get_le16(&smp_out[10]) == SMEM_HOST_ADSP);
    assert(get_le16(&smp_out[12]) == 16u); // total_entries = 16
    assert(get_le16(&smp_out[14]) == 1u);  // valid_entries = 1
    assert(get_le32(&smp_out[16]) == 0u);  // flags = 0
    assert(strcmp((const char *)&smp_out[20], "master-kernel") == 0);
    assert(get_le32(&smp_out[20 + 16]) == 0u); // entry[0].value = 0

    // Idempotency: re-calling must not clobber existing entry[0].value
    put_le32(&part_out[out_off + 20 + 16], 0x5Au);
    uint32_t out_off2 = 0u, out_sz2 = 0u;
    assert(sm8250_smp2p_init_outbound(part_out, sizeof(part_out), SMEM_ITEM_SMP2P_ADSP_OUT,
                                      SMEM_HOST_APPS, SMEM_HOST_ADSP, &out_off2, &out_sz2) == LPASS_OK);
    assert(out_off2 == out_off && out_sz2 == 340u);
    assert(get_le32(&part_out[out_off + 20 + 16]) == 0x5Au);

    // 5. RPMh ARC rail voting (lcx.lvl, lmx.lvl) + best-effort "xo.lvl" VRM enable (addr+0x4, data=1)
    uint8_t cmd_db[512];
    memset(cmd_db, 0, sizeof(cmd_db));
    put_le32(&cmd_db[4], 0x0C0330DBu); // cmd-db magic
    // Section 0 (ARC, slv_id=3): hdr_off=0, data_off=96, cnt=2
    put_le16(&cmd_db[8 + 0], 3u);
    put_le16(&cmd_db[8 + 2], 0u);
    put_le16(&cmd_db[8 + 4], 96u);
    put_le16(&cmd_db[8 + 6], 2u);
    // Entry 0: "lcx.lvl" @ addr=0x30000, aux_len=8, aux_off=0
    memcpy(&cmd_db[144 + 0], "lcx.lvl", 7u);
    put_le32(&cmd_db[144 + 16], 0x30000u);
    put_le16(&cmd_db[144 + 20], 8u);
    put_le16(&cmd_db[144 + 22], 0u);
    // Entry 1: "lmx.lvl" @ addr=0x30040, aux_len=8, aux_off=0
    memcpy(&cmd_db[144 + 24], "lmx.lvl", 7u);
    put_le32(&cmd_db[144 + 24 + 16], 0x30040u);
    put_le16(&cmd_db[144 + 24 + 20], 8u);
    put_le16(&cmd_db[144 + 24 + 22], 0u);
    // Aux table at 144 + 96 = 240: {0x40, 0x80, 0x100, 0x180} -> target 0x180 selects index 3
    put_le16(&cmd_db[240 + 0], 0x0040u);
    put_le16(&cmd_db[240 + 2], 0x0080u);
    put_le16(&cmd_db[240 + 4], 0x0100u);
    put_le16(&cmd_db[240 + 6], 0x0180u);

    uint32_t rsc[0x1000u / 4u];
    memset(rsc, 0, sizeof(rsc));
    rsc[(0x0D00u + 0x18u) / 4u] = 1u; // TCS0 idle
    rsc[(0x0D00u + 0x04u) / 4u] = 1u; // TCS0 IRQ done

    // Without "xo.lvl": succeeds and last AMC write is lmx.lvl (0x30040, level 3)
    assert(sm8250_lpass_vote_arc_rails(cmd_db, sizeof(cmd_db), rsc,
                                       SM8250_LPASS_ARC_CORNER_TURBO, NULL, NULL) == LPASS_OK);
    assert(rsc[(0x0D00u + 0x34u) / 4u] == 0x30040u);
    assert(rsc[(0x0D00u + 0x38u) / 4u] == 3u);

    // Add Section 1 (VRM, slv_id=4) with "xo.lvl" @ addr=0x40000 -> votes addr+0x4 (0x40004), data=1
    put_le16(&cmd_db[8 + 16 + 0], 4u);
    put_le16(&cmd_db[8 + 16 + 2], 48u);
    put_le16(&cmd_db[8 + 16 + 4], 96u);
    put_le16(&cmd_db[8 + 16 + 6], 1u);
    memcpy(&cmd_db[144 + 48], "xo.lvl", 6u);
    put_le32(&cmd_db[144 + 48 + 16], 0x40000u);
    assert(sm8250_lpass_vote_arc_rails(cmd_db, sizeof(cmd_db), rsc,
                                       SM8250_LPASS_ARC_CORNER_TURBO, NULL, NULL) == LPASS_OK);
    assert(rsc[(0x0D00u + 0x34u) / 4u] == 0x40004u);
    assert(rsc[(0x0D00u + 0x38u) / 4u] == 1u);

    printf("PASS: test_hwlock_qmp_and_smp2p\n");
}

struct mock_stream_apr_ctx {
    unsigned tx_count;
    unsigned ipcc_count;
    uint32_t last_opcode;
    uint64_t last_phys;
    uint32_t last_handle;
    uint32_t last_size;
};

static int mock_stream_send_apr(void *ctx, const uint8_t *pkt, size_t len)
{
    struct mock_stream_apr_ctx *m = (struct mock_stream_apr_ctx *)ctx;
    struct apr_pkt_hdr hdr;
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    m->tx_count++;
    m->last_opcode = hdr.opcode;
    if (hdr.opcode == ASM_DATA_CMD_WRITE_V2 && len >= APR_HDR_SIZE + 32u) {
        const uint8_t *pl = pkt + APR_HDR_SIZE;
        m->last_phys = (uint64_t)get_le32(&pl[0]) | ((uint64_t)get_le32(&pl[4]) << 32);
        m->last_handle = get_le32(&pl[8]);
        m->last_size = get_le32(&pl[12]);
    }
    return 0;
}

static void mock_stream_ring_ipcc(void *ctx, uint32_t client_id, uint32_t signal_id)
{
    assert(client_id == SM8250_IPCC_CLIENT_LPASS && signal_id == SM8250_IPCC_SIGNAL_GLINK);
    ((struct mock_stream_apr_ctx *)ctx)->ipcc_count++;
}

static void test_stereo_to_tdm8_and_pcm_stream(void)
{
    // 1. Stereo [L, R] -> 8ch TDM [L, L, L, L, R, R, R, R]
    const int16_t stereo_a[4 * 2] = {
        1000, -2000,
        32767, -32768,
        0, 1234,
        -5678, 9012
    };
    int16_t tdm8_a[4 * 8];
    memset(tdm8_a, 0x5A, sizeof(tdm8_a));
    sm8250_audio_stereo_to_tdm8(stereo_a, tdm8_a, 4u, 0);
    for (uint32_t f = 0u; f < 4u; ++f) {
        int16_t l = stereo_a[f * 2u + 0u];
        int16_t r = stereo_a[f * 2u + 1u];
        for (uint32_t c = 0u; c < 4u; ++c) {
            assert(tdm8_a[f * 8u + c] == l);
            assert(tdm8_a[f * 8u + 4u + c] == r);
        }
    }

    // 2. Mute zeroing, NULL stereo input zeroing, and NULL output / 0-frame no-ops
    int16_t tdm8_zero[4 * 8];
    memset(tdm8_zero, 0x7F, sizeof(tdm8_zero));
    sm8250_audio_stereo_to_tdm8(stereo_a, tdm8_zero, 4u, 1);
    for (size_t i = 0u; i < 4u * 8u; ++i) {
        assert(tdm8_zero[i] == 0);
    }
    memset(tdm8_zero, 0x7F, sizeof(tdm8_zero));
    sm8250_audio_stereo_to_tdm8(NULL, tdm8_zero, 4u, 0);
    for (size_t i = 0u; i < 4u * 8u; ++i) {
        assert(tdm8_zero[i] == 0);
    }
    sm8250_audio_stereo_to_tdm8(stereo_a, NULL, 4u, 0);
    sm8250_audio_stereo_to_tdm8(stereo_a, tdm8_zero, 0u, 0);

    // 3. Stream write state/param/bounds checks & ping-pong DMA + WRITE_V2 emission
    struct mock_stream_apr_ctx mctx;
    memset(&mctx, 0, sizeof(mctx));
    struct sm8250_lpass_transport_ops ops = {
        &mctx, NULL, NULL, mock_stream_send_apr, NULL, mock_stream_ring_ipcc, NULL
    };
    struct sm8250_lpass_audio lpass;
    sm8250_lpass_audio_init(&lpass, &ops);

    assert(sm8250_lpass_stream_write_tdm8(NULL, tdm8_a, 4u, 0u) == LPASS_ERR_PARAM);
    assert(sm8250_lpass_stream_write_tdm8(&lpass, NULL, 4u, 0u) == LPASS_ERR_PARAM);
    assert(sm8250_lpass_stream_write_tdm8(&lpass, tdm8_a, 0u, 0u) == LPASS_ERR_PARAM);
    // Not running -> LPASS_ERR_STATE
    assert(sm8250_lpass_stream_write_tdm8(&lpass, tdm8_a, 4u, 0u) == LPASS_ERR_STATE);

    lpass.state = LPASS_STATE_ASM_RUNNING;
    lpass.mem_map_handle = 0u;
    // Unmapped mem_map_handle == 0 -> LPASS_ERR_STATE
    assert(sm8250_lpass_stream_write_tdm8(&lpass, tdm8_a, 4u, 0u) == LPASS_ERR_STATE);
    lpass.mem_map_handle = 0x12345678u;
    // NULL pcm_dma_va -> LPASS_ERR_STATE
    assert(sm8250_lpass_stream_write_tdm8(&lpass, tdm8_a, 4u, 0u) == LPASS_ERR_STATE);

    // Configure 256-byte ping-pong DMA buffer (two 128-byte halves = 8 frames per half)
    uint8_t dma_buf[256];
    memset(dma_buf, 0xCC, sizeof(dma_buf));
    lpass.pcm_dma_va = dma_buf;
    lpass.pcm_dma_phys = 0x91000000ULL;
    lpass.pcm_dma_size = sizeof(dma_buf);

    // Bounds check: 9 frames = 144 bytes > 128-byte half -> LPASS_ERR_NOMEM
    int16_t tdm8_big[9 * 8];
    memset(tdm8_big, 0, sizeof(tdm8_big));
    assert(sm8250_lpass_stream_write_tdm8(&lpass, tdm8_big, 9u, 0u) == LPASS_ERR_NOMEM);
    assert(mctx.tx_count == 0u && lpass.pcm_periods_sent == 0u);

    // Period 0 -> offset 0 (64 bytes)
    assert(sm8250_lpass_stream_write_tdm8(&lpass, tdm8_a, 4u, 0u) == LPASS_OK);
    assert(lpass.pcm_periods_sent == 1u);
    assert(lpass.frames_submitted == 1u);
    assert(mctx.tx_count == 1u && mctx.ipcc_count == 1u);
    assert(mctx.last_opcode == ASM_DATA_CMD_WRITE_V2);
    assert(mctx.last_phys == (0x91000000ULL | SM8250_ADSP_AUDIO_SMMU_SID_HI));
    assert(mctx.last_handle == 0x12345678u);
    assert(mctx.last_size == 64u);
    assert(memcmp(dma_buf, tdm8_a, 64u) == 0);
    assert(dma_buf[128] == 0xCCu);

    // Period 1 -> offset 128 (second ping-pong half, 64 bytes)
    const int16_t stereo_b[4 * 2] = { 11, 22, 33, 44, -55, -66, 77, -88 };
    int16_t tdm8_b[4 * 8];
    sm8250_audio_stereo_to_tdm8(stereo_b, tdm8_b, 4u, 0);
    assert(sm8250_lpass_stream_write_tdm8(&lpass, tdm8_b, 4u, 1u) == LPASS_OK);
    assert(lpass.pcm_periods_sent == 2u);
    assert(lpass.frames_submitted == 2u);
    assert(mctx.tx_count == 2u && mctx.ipcc_count == 2u);
    assert(mctx.last_opcode == ASM_DATA_CMD_WRITE_V2);
    assert(mctx.last_phys == ((0x91000000ULL + 128ULL) | SM8250_ADSP_AUDIO_SMMU_SID_HI));
    assert(mctx.last_handle == 0x12345678u);
    assert(mctx.last_size == 64u);
    assert(memcmp(dma_buf, tdm8_a, 64u) == 0);
    assert(memcmp(dma_buf + 128u, tdm8_b, 64u) == 0);

    printf("PASS: test_stereo_to_tdm8_and_pcm_stream\n");
}

static int mock_pas_err_smc(void *ctx, uint32_t func_id, uint32_t arginfo,
                            uint64_t a0, uint64_t a1, uint64_t a2,
                            int64_t *out_r0, uint64_t *out_r1)
{
    (void)ctx; (void)func_id; (void)arginfo; (void)a0; (void)a1; (void)a2;
    if (out_r0) *out_r0 = -2;
    if (out_r1) *out_r1 = 0xDEADBEEFULL;
    return 0;
}

static void test_pil_elf_bss_past_eof_fix(void)
{
    // Reproduces stock SM8250 adsp.mbn layout:
    //   ELF32, phnum=4:
    //     [0] PT_NULL ehdr/phdr
    //     [1] PT_NULL hash segment (pbt=2) at off=0x1000, filesz=0x200
    //     [2] PT_LOAD code/data at off=0x2000, paddr=0x89500000, filesz=0xAC, memsz=0x1000 (ends at 0x20AC == file_len)
    //     [3] PT_LOAD BSS-only at off=0x3000 (> file_len 0x20AC!), paddr=0x8b5dc000, filesz=0x0, memsz=0x424000
    const size_t file_len = 0x20ACu;
    uint8_t *mbn = (uint8_t *)calloc(1u, file_len);
    assert(mbn != NULL);

    mbn[0] = 0x7Fu; mbn[1] = 'E'; mbn[2] = 'L'; mbn[3] = 'F';
    mbn[4] = 1u; // ELF32
    put_le32(&mbn[24], 0x89500000u); // e_entry
    put_le32(&mbn[28], 52u);         // e_phoff
    put_le16(&mbn[42], 32u);         // e_phentsize
    put_le16(&mbn[44], 4u);          // e_phnum

    // ph[0]: PT_NULL metadata
    uint8_t *ph0 = mbn + 52u;
    put_le32(&ph0[0], 0u);
    put_le32(&ph0[16], 52u + 4u * 32u);
    put_le32(&ph0[24], 0x07000000u);

    // ph[1]: PT_NULL hash segment (pbt=2)
    uint8_t *ph1 = mbn + 52u + 32u;
    put_le32(&ph1[0], 0u);
    put_le32(&ph1[4], 0x1000u);
    put_le32(&ph1[12], 0x8BA00000u);
    put_le32(&ph1[16], 0x200u);
    put_le32(&ph1[20], 0x2000u);
    put_le32(&ph1[24], 0x02200000u);

    // ph[2]: PT_LOAD data ending exactly at EOF (0x2000 + 0xAC == 0x20AC)
    uint8_t *ph2 = mbn + 52u + 64u;
    put_le32(&ph2[0], 1u);
    put_le32(&ph2[4], 0x2000u);
    put_le32(&ph2[12], 0x89500000u);
    put_le32(&ph2[16], 0xACu);
    put_le32(&ph2[20], 0x1000u);
    put_le32(&ph2[24], 0x08000005u); // relocatable

    // ph[3]: PT_LOAD BSS-only with p_offset (0x3000) > file_len (0x20AC) and p_filesz == 0
    uint8_t *ph3 = mbn + 52u + 96u;
    put_le32(&ph3[0], 1u);
    put_le32(&ph3[4], 0x3000u);
    put_le32(&ph3[12], 0x8B5DC000u);
    put_le32(&ph3[16], 0u);
    put_le32(&ph3[20], 0x424000u);
    put_le32(&ph3[24], 0x08000004u); // relocatable

    struct pil_elf_plan plan;
    assert(pil_elf_plan_segments(mbn, file_len, SM8250_PIL_ADSP_PHYS,
                                 SM8250_PIL_ADSP_SIZE, &plan) == LPASS_OK);
    assert(plan.has_hash == 1u);
    assert(plan.seg_count == 2u);
    assert(plan.span_size == SM8250_PIL_ADSP_SIZE);
    assert(plan.segs[1].filesz == 0u);
    assert(plan.segs[1].file_offset == 0x3000u);
    assert(plan.segs[1].file_offset > file_len);

    // Fix verification: BSS-only segment past EOF MUST pass validation (previously returned -71!).
    assert(pil_elf_validate_file_bounds(&plan, file_len) == LPASS_OK);

    // Non-empty segment (filesz > 0) extending past EOF MUST still fail with LPASS_ERR_PROTO (-71).
    assert(pil_elf_validate_file_bounds(&plan, file_len - 1u) == LPASS_ERR_PROTO);

    // Missing hash segment MUST fail with LPASS_ERR_PROTO (-71).
    plan.has_hash = 0u;
    assert(pil_elf_validate_file_bounds(&plan, file_len) == LPASS_ERR_PROTO);
    assert(pil_elf_validate_file_bounds(NULL, file_len) == LPASS_ERR_PROTO);

    // Verify sm8250_pas_call_ex captures exact SMC r0/r1 on failure.
    struct sm8250_pas_ops pas = { NULL, mock_pas_err_smc, NULL };
    int64_t r0 = 0;
    uint64_t r1 = 0;
    assert(sm8250_pas_call_ex(&pas, TZ_PIL_INIT_ID, TZ_PIL_INIT_ARGINFO,
                              SM8250_LPASS_PAS_ID, 0x90000000ULL, 0ULL,
                              &r0, &r1) == LPASS_ERR_IO);
    assert(r0 == -2 && r1 == 0xDEADBEEFULL);

    free(mbn);
    printf("PASS: test_pil_elf_bss_past_eof_fix\n");
}

struct mock_bolero_mmio {
    uint32_t regs[0x4000u]; // up to 0x10000 bytes (covers LPI TLMM GPIO 0..13 and TX macro 0x0..0xFFF)
    unsigned wr_count;
    unsigned delay_calls;
};

static uint32_t mock_bolero_rd32(void *ctx, uint32_t off)
{
    struct mock_bolero_mmio *m = (struct mock_bolero_mmio *)ctx;
    assert((off & 3u) == 0u && (off / 4u) < 0x4000u);
    return m->regs[off / 4u];
}

static void mock_bolero_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct mock_bolero_mmio *m = (struct mock_bolero_mmio *)ctx;
    assert((off & 3u) == 0u && (off / 4u) < 0x4000u);
    m->regs[off / 4u] = val;
    m->wr_count++;
}

static void mock_bolero_delay(void *ctx, unsigned us)
{
    struct mock_bolero_mmio *m = (struct mock_bolero_mmio *)ctx;
    (void)us;
    m->delay_calls++;
}

static void test_bolero_tx_macro_dmic4(void)
{
    struct mock_bolero_mmio tx_mmio;
    struct mock_bolero_mmio lpi_mmio;
    memset(&tx_mmio, 0, sizeof(tx_mmio));
    memset(&lpi_mmio, 0, sizeof(lpi_mmio));

    struct bolero_tx_io tx_io = { &tx_mmio, mock_bolero_rd32, mock_bolero_wr32, mock_bolero_delay };
    struct bolero_tx_io lpi_io = { &lpi_mmio, mock_bolero_rd32, mock_bolero_wr32, NULL };

    struct bolero_tx_macro tx;
    assert(bolero_tx_macro_init(NULL, &tx_io, &lpi_io) == BOLERO_ERR_PARAM);
    assert(bolero_tx_macro_init(&tx, NULL, &lpi_io) == BOLERO_ERR_PARAM);
    assert(bolero_tx_macro_init(&tx, &tx_io, &lpi_io) == BOLERO_OK);

    // Start before configure -> BOLERO_ERR_STATE
    assert(bolero_tx_macro_start(&tx) == BOLERO_ERR_STATE);
    // Invalid sample rate / mic mask -> BOLERO_ERR_PARAM
    assert(bolero_tx_macro_configure_dmic4(&tx, 12345u, 2400000u, 0x0Fu) == BOLERO_ERR_PARAM);
    assert(bolero_tx_macro_configure_dmic4(&tx, 48000u, 2400000u, 0x00u) == BOLERO_ERR_PARAM);
    assert(bolero_tx_macro_configure_dmic4(&tx, 48000u, 2400000u, 0x10u) == BOLERO_ERR_PARAM);

    // Configure 4-mic DMIC0..3 @ 48 kHz, 2.4 MHz DMIC clock (div code 2)
    assert(bolero_tx_macro_configure_dmic4(&tx, 48000u, BOLERO_TX_DMIC_CLK_DEFAULT_HZ, 0x0Fu) == BOLERO_OK);
    assert((tx_mmio.regs[CDC_TX_CLK_RST_CTRL_MCLK_CONTROL / 4u] & (CDC_TX_MCLK_EN | CDC_TX_MCLK2_EN)) ==
           (CDC_TX_MCLK_EN | CDC_TX_MCLK2_EN));
    assert((tx_mmio.regs[CDC_TX_CLK_RST_CTRL_FS_CNT_CONTROL / 4u] & CDC_TX_FS_CNT_EN) != 0u);
    assert(tx_mmio.regs[CDC_TX_TOP_CSR_DMIC0_CTL / 4u] == (2u << CDC_TX_DMIC_CTL_CLK_DIV_SHIFT));
    assert(tx_mmio.regs[CDC_TX_TOP_CSR_DMIC1_CTL / 4u] == (2u << CDC_TX_DMIC_CTL_CLK_DIV_SHIFT));

    for (uint8_t d = 0u; d < 4u; ++d) {
        assert(tx_mmio.regs[CDC_TX_INP_MUX_ADC_MUX_CFG0(d) / 4u] == ((uint32_t)(d + 1u) << 4));
        assert(tx_mmio.regs[CDC_TX_INP_MUX_ADC_MUX_CFG1(d) / 4u] == 0u); // MSM_DMIC mode
        assert((tx_mmio.regs[CDC_TX_PATH_CFG0(d) / 4u] & CDC_TX_PATH_CFG0_ADC_DMIC_SEL) != 0u);
        assert((tx_mmio.regs[CDC_TX_PATH_SEC7(d) / 4u] & CDC_TX_PATH_SEC7_MASK) == CDC_TX_PATH_SEC7_DFL_VAL);
        assert(tx_mmio.regs[CDC_TX_PATH_CTL(d) / 4u] == (4u | CDC_TX_PATH_CTL_PGA_MUTE)); // 48kHz, muted
    }

    // Gain clamping [-84, +40] dB & per-decimator mute
    assert(bolero_tx_macro_set_gain_db(&tx, 4u, 0) == BOLERO_ERR_PARAM);
    assert(bolero_tx_macro_set_gain_db(&tx, 0u, 12) == BOLERO_OK);
    assert(tx.gain_db[0] == 12 && tx_mmio.regs[CDC_TX_VOL_CTL(0) / 4u] == 12u);
    assert(bolero_tx_macro_set_gain_db(&tx, 1u, 100) == BOLERO_OK);
    assert(tx.gain_db[1] == 40);
    assert(bolero_tx_macro_set_gain_db(&tx, 2u, -120) == BOLERO_OK);
    assert(tx.gain_db[2] == -84);

    // Start: configures LPI TLMM GPIO 6..9 active, enables DMIC clocks, toggles SEC2 HPF zero-gate, unmutes DEC0..3
    assert(bolero_tx_macro_start(&tx) == BOLERO_OK);
    assert(tx.active == 1u && tx_mmio.delay_calls >= 5u);
    assert((tx_mmio.regs[CDC_TX_TOP_CSR_DMIC_CFG / 4u] & CDC_TX_DMIC_CFG_CLK_EN) != 0u);
    assert((tx_mmio.regs[CDC_TX_TOP_CSR_DMIC0_CTL / 4u] & CDC_TX_DMIC_CTL_CLK_EN) != 0u);
    assert((tx_mmio.regs[CDC_TX_TOP_CSR_DMIC1_CTL / 4u] & CDC_TX_DMIC_CTL_CLK_EN) != 0u);
    for (uint8_t d = 0u; d < 4u; ++d) {
        uint32_t ctl = tx_mmio.regs[CDC_TX_PATH_CTL(d) / 4u];
        assert((ctl & CDC_TX_PATH_CTL_CLK_EN) != 0u);
        assert((ctl & CDC_TX_PATH_CTL_PGA_MUTE) == 0u);
        assert(tx.muted[d] == 0u);
    }

    // Verify LPI TLMM GPIO 6..9 active pinmux (func1, 8mA=3, clk OE=1 out-high, data OE=0)
    uint32_t exp_clk_active  = (LPI_GPIO_PULL_NONE) | (1u << 2) | (LPI_GPIO_DRV_8MA << 6) | (1u << 9);
    uint32_t exp_data_active = (LPI_GPIO_PULL_NONE) | (1u << 2) | (LPI_GPIO_DRV_8MA << 6);
    assert(lpi_mmio.regs[(6u * SM8250_LPI_TLMM_GPIO_STRIDE) / 4u] == exp_clk_active);
    assert(lpi_mmio.regs[(6u * SM8250_LPI_TLMM_GPIO_STRIDE + 4u) / 4u] == (1u << 1));
    assert(lpi_mmio.regs[(7u * SM8250_LPI_TLMM_GPIO_STRIDE) / 4u] == exp_data_active);
    assert(lpi_mmio.regs[(8u * SM8250_LPI_TLMM_GPIO_STRIDE) / 4u] == exp_clk_active);
    assert(lpi_mmio.regs[(9u * SM8250_LPI_TLMM_GPIO_STRIDE) / 4u] == exp_data_active);

    // Runtime mute toggle on DEC3
    assert(bolero_tx_macro_set_mute(&tx, 3u, 1) == BOLERO_OK);
    assert(tx.muted[3] == 1u && (tx_mmio.regs[CDC_TX_PATH_CTL(3) / 4u] & CDC_TX_PATH_CTL_PGA_MUTE) != 0u);
    assert(bolero_tx_macro_set_mute(&tx, 3u, 0) == BOLERO_OK);
    assert(tx.muted[3] == 0u && (tx_mmio.regs[CDC_TX_PATH_CTL(3) / 4u] & CDC_TX_PATH_CTL_PGA_MUTE) == 0u);

    // Stop: mutes & disables clocks, sets LPI TLMM GPIO 6..9 to sleep state
    assert(bolero_tx_macro_stop(&tx) == BOLERO_OK);
    assert(tx.active == 0u);
    assert((tx_mmio.regs[CDC_TX_TOP_CSR_DMIC_CFG / 4u] & CDC_TX_DMIC_CFG_CLK_EN) == 0u);
    uint32_t exp_data_sleep = (LPI_GPIO_PULL_DOWN) | (1u << 2) | (LPI_GPIO_DRV_2MA << 6);
    assert(lpi_mmio.regs[(7u * SM8250_LPI_TLMM_GPIO_STRIDE) / 4u] == exp_data_sleep);
    assert(lpi_mmio.regs[(9u * SM8250_LPI_TLMM_GPIO_STRIDE) / 4u] == exp_data_sleep);

    printf("PASS: test_bolero_tx_macro_dmic4\n");
}

struct mock_tx_apr_ctx {
    uint32_t opcodes[32];
    uint32_t tx_count;
    uint32_t last_read_size;
    uint64_t last_read_phys;
    uint32_t pending_rsp_opcode;
    uint32_t pending_rsp_cmd;
    uint32_t pending_rsp_token;
    uint8_t pending_rsp_svc;
};

static int mock_tx_send_apr(void *ctx, const uint8_t *pkt, size_t len)
{
    struct mock_tx_apr_ctx *m = (struct mock_tx_apr_ctx *)ctx;
    struct apr_pkt_hdr hdr;
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    if (m->tx_count < 32u) {
        m->opcodes[m->tx_count] = hdr.opcode;
    }
    m->tx_count++;
    m->pending_rsp_svc = hdr.dest_svc;
    m->pending_rsp_cmd = hdr.opcode;
    m->pending_rsp_token = hdr.token;
    if (hdr.opcode == AFE_SVC_CMD_HW_VOTE) {
        m->pending_rsp_opcode = AFE_SVC_CMDRSP_HW_VOTE;
    } else if (hdr.opcode == ADM_CMD_DEVICE_OPEN_V5) {
        // Verify TX mode (2), port TX_CDC_DMA_TX_3 (0xB037), and ep2 = 0xFFFF
        assert(get_le16(&pkt[APR_HDR_SIZE + 2u]) == ADM_CMD_DEVICE_OPEN_MODE_TX);
        assert(get_le16(&pkt[APR_HDR_SIZE + 4u]) == AFE_PORT_ID_TX_CODEC_DMA_TX_3);
        assert(get_le16(&pkt[APR_HDR_SIZE + 6u]) == 0xFFFFu);
        m->pending_rsp_opcode = ADM_CMDRSP_DEVICE_OPEN_V5;
    } else if (hdr.opcode == ASM_CMD_SHARED_MEM_MAP_REGIONS) {
        m->pending_rsp_opcode = ASM_CMDRSP_SHARED_MEM_MAP_REGIONS;
    } else if (hdr.opcode == ADM_CMD_MATRIX_MAP_ROUTINGS_V5) {
        assert(get_le32(&pkt[APR_HDR_SIZE + 0u]) == ADM_MATRIX_ID_AUDIO_TX);
        assert(get_le16(&pkt[APR_HDR_SIZE + 12u]) == 0x0042u); // copp_id from ADM response
        m->pending_rsp_opcode = APR_BASIC_RSP_RESULT;
    } else if (hdr.opcode == ASM_DATA_CMD_READ_V2) {
        m->last_read_phys = (uint64_t)get_le32(&pkt[APR_HDR_SIZE + 0u]) |
                            ((uint64_t)get_le32(&pkt[APR_HDR_SIZE + 4u]) << 32);
        m->last_read_size = get_le32(&pkt[APR_HDR_SIZE + 12u]);
        m->pending_rsp_opcode = 0u;
    } else if (hdr.opcode == ASM_STREAM_CMD_PAUSE ||
               hdr.opcode == ASM_STREAM_CMD_CLOSE ||
               hdr.opcode == ADM_CMD_DEVICE_CLOSE_V5 ||
               hdr.opcode == AFE_PORT_CMD_DEVICE_STOP) {
        m->pending_rsp_opcode = APR_BASIC_RSP_RESULT;
    } else {
        m->pending_rsp_opcode = APR_BASIC_RSP_RESULT;
    }
    return 0;
}

static int mock_tx_recv_apr(void *ctx, uint8_t *buf, size_t cap, size_t *out_len)
{
    struct mock_tx_apr_ctx *m = (struct mock_tx_apr_ctx *)ctx;
    if (m->pending_rsp_opcode == 0u) {
        *out_len = 0u;
        return LPASS_ERR_NOENT;
    }
    uint32_t op = m->pending_rsp_opcode;
    uint32_t cmd = m->pending_rsp_cmd;
    uint32_t tok = m->pending_rsp_token;
    uint8_t svc = m->pending_rsp_svc;
    m->pending_rsp_opcode = 0u;
    struct apr_pkt_hdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.hdr_field = apr_make_hdr_field(APR_MSG_TYPE_CMD_RSP, APR_HDR_SIZE);
    hdr.src_svc = svc;
    hdr.src_domain = APR_DOMAIN_ADSP;
    hdr.dest_svc = svc;
    hdr.dest_domain = APR_DOMAIN_APPS;
    hdr.token = tok;
    hdr.opcode = op;
    uint8_t pl[8];
    memset(pl, 0, sizeof(pl));
    size_t plen = 8u;
    if (op == ADM_CMDRSP_DEVICE_OPEN_V5) {
        put_le32(&pl[0], 0u);      // status OK
        put_le16(&pl[4], 0x0042u); // tx_adm_copp_id
    } else if (op == ASM_CMDRSP_SHARED_MEM_MAP_REGIONS) {
        put_le32(&pl[0], 0xBEEF1234u);
        plen = 4u;
    } else if (op == AFE_SVC_CMDRSP_HW_VOTE) {
        put_le32(&pl[0], 0u);
    } else {
        put_le32(&pl[0], cmd);
        put_le32(&pl[4], 0u);
    }
    return apr_encode_packet(buf, cap, &hdr, pl, plen, out_len);
}

static void test_lpass_tx_capture_open_read_v3(void)
{
    // 1. Standalone builder checks
    uint8_t pkt[128];
    size_t len = 0u;
    struct apr_pkt_hdr hdr;

    assert(q6afe_build_cdc_dma_set_param(pkt, sizeof(pkt), 1u,
                                         AFE_PORT_ID_TX_CODEC_DMA_TX_3,
                                         48000u, 4u, 16u, 0x0Fu, &len) == LPASS_OK);
    assert(len == APR_HDR_SIZE + 44u);
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    assert(hdr.opcode == AFE_PORT_CMD_SET_PARAM_V2);
    assert(get_le16(&pkt[APR_HDR_SIZE + 0u]) == AFE_PORT_ID_TX_CODEC_DMA_TX_3);
    assert(get_le32(&pkt[APR_HDR_SIZE + 16u]) == AFE_MODULE_AUDIO_DEV_INTERFACE);
    assert(get_le32(&pkt[APR_HDR_SIZE + 20u]) == 0x000102B8u); // AFE_PARAM_ID_CDC_DMA_CONFIG
    assert(get_le32(&pkt[APR_HDR_SIZE + 28u]) == AFE_API_VERSION_CDC_DMA_CONFIG);
    assert(get_le32(&pkt[APR_HDR_SIZE + 32u]) == 48000u);
    assert(get_le16(&pkt[APR_HDR_SIZE + 36u]) == 16u); // bit_width
    assert(get_le16(&pkt[APR_HDR_SIZE + 38u]) == AFE_TDM_DATA_FORMAT_LINEAR);
    assert(get_le16(&pkt[APR_HDR_SIZE + 40u]) == 4u);  // num_channels
    assert(get_le16(&pkt[APR_HDR_SIZE + 42u]) == 0x0Fu); // active_channels_mask
    assert(ASM_DATA_EVENT_READ_DONE_V2 == 0x00010D9Au);

    assert(q6asm_build_open_read_v3(pkt, sizeof(pkt), 2u, 2u, 1u,
                                    48000u, 4u, 16u, &len) == LPASS_OK);
    assert(len == APR_HDR_SIZE + 20u);
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    assert(hdr.opcode == ASM_STREAM_CMD_OPEN_READ_V3);
    assert(get_le32(&pkt[APR_HDR_SIZE + 12u]) == ASM_MEDIA_FMT_MULTI_CHANNEL_PCM_V2);
    assert(get_le16(&pkt[APR_HDR_SIZE + 16u]) == 16u);

    assert(q6asm_build_read_v2(pkt, sizeof(pkt), 3u, 2u, 1u, 0xCAFEu,
                               0x92000000ULL, 4096u, 7u, &len) == LPASS_OK);
    assert(len == APR_HDR_SIZE + 20u);
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    assert(hdr.opcode == ASM_DATA_CMD_READ_V2);
    assert(get_le32(&pkt[APR_HDR_SIZE + 8u]) == 0xCAFEu);
    assert(get_le32(&pkt[APR_HDR_SIZE + 12u]) == 4096u);
    assert(get_le32(&pkt[APR_HDR_SIZE + 16u]) == 7u);

    // 2. Full TX capture lifecycle
    struct mock_tx_apr_ctx mctx;
    memset(&mctx, 0, sizeof(mctx));
    struct sm8250_lpass_transport_ops ops = {
        &mctx, NULL, NULL, mock_tx_send_apr, mock_tx_recv_apr, NULL, NULL
    };
    struct sm8250_lpass_audio lpass;
    sm8250_lpass_audio_init(&lpass, &ops);

    // Before APR ready -> LPASS_ERR_STATE
    assert(sm8250_lpass_audio_start_tx_capture(&lpass, AFE_PORT_ID_TX_CODEC_DMA_TX_3,
                                               48000u, 4u, 16u, 0x0Fu) == LPASS_ERR_STATE);
    lpass.state = LPASS_STATE_APR_READY;
    lpass.mem_map_handle = 0xAAAA0001u;
    lpass.adm_copp_id = 0x0011u;

    assert(sm8250_lpass_audio_map_tx_buffer(&lpass, 0x92000000ULL, 65536u) == LPASS_OK);
    assert(lpass.tx_mem_map_handle == 0xBEEF1234u);
    assert(lpass.mem_map_handle == 0xAAAA0001u); // RX handle untouched!

    mctx.tx_count = 0u;
    assert(sm8250_lpass_audio_start_tx_capture(&lpass, AFE_PORT_ID_TX_CODEC_DMA_TX_3,
                                               48000u, 4u, 16u, 0x0Fu) == LPASS_OK);
    assert(lpass.tx_active == 1u);
    assert(lpass.tx_adm_copp_id == 0x0042u);
    assert(lpass.adm_copp_id == 0x0011u); // RX COPP untouched!
    assert(mctx.tx_count == 13u); // 2 HW votes + 4 Bolero clocks + CDC_DMA + START + OPEN_READ + ENC_CFG + ADM_OPEN + MATRIX_MAP + RUN_V2
    assert(mctx.opcodes[6] == AFE_PORT_CMD_SET_PARAM_V2);
    assert(mctx.opcodes[7] == AFE_PORT_CMD_DEVICE_START);
    assert(mctx.opcodes[8] == ASM_STREAM_CMD_OPEN_READ_V3);
    assert(mctx.opcodes[9] == ASM_STREAM_CMD_SET_ENCDEC_PARAM);
    assert(mctx.opcodes[10] == ADM_CMD_DEVICE_OPEN_V5);
    assert(mctx.opcodes[11] == ADM_CMD_MATRIX_MAP_ROUTINGS_V5);
    assert(mctx.opcodes[12] == ASM_SESSION_CMD_RUN_V2);

    // Submit capture buffer & handle ASM_DATA_EVENT_READ_DONE_V2
    assert(sm8250_lpass_audio_submit_capture_buf(&lpass, 0x92001000ULL, 3840u) == LPASS_OK);
    assert(lpass.tx_frames_submitted == 1u);
    assert(mctx.last_read_phys == (0x92001000ULL | SM8250_ADSP_AUDIO_SMMU_SID_HI) && mctx.last_read_size == 3840u);

    struct apr_pkt_hdr ev_hdr;
    memset(&ev_hdr, 0, sizeof(ev_hdr));
    ev_hdr.hdr_field = apr_make_hdr_field(APR_MSG_TYPE_EVENT, APR_HDR_SIZE);
    ev_hdr.opcode = ASM_DATA_EVENT_READ_DONE_V2;
    uint8_t ev_pl[44];
    memset(ev_pl, 0, sizeof(ev_pl));
    put_le32(&ev_pl[0], 0u);     // status OK
    put_le32(&ev_pl[16], 3840u); // enc_frames_total_size
    assert(apr_encode_packet(pkt, sizeof(pkt), &ev_hdr, ev_pl, sizeof(ev_pl), &len) == LPASS_OK);
    assert(sm8250_lpass_audio_handle_apr_rx(&lpass, pkt, len) == LPASS_OK);
    assert(lpass.tx_frames_completed == 1u && lpass.tx_last_read_bytes == 3840u);

    // Stop TX capture
    assert(sm8250_lpass_audio_stop_tx_capture(&lpass) == LPASS_OK);
    assert(lpass.tx_active == 0u);
    assert(sm8250_lpass_audio_submit_capture_buf(&lpass, 0x92001000ULL, 3840u) == LPASS_ERR_STATE);

    printf("PASS: test_lpass_tx_capture_open_read_v3\n");
}

struct mock_hs_gate_remote {
    uint8_t *tx_fifo;
    uint8_t *rx_fifo;
    uint32_t *desc;
    uint32_t fifo_size;
    int allow_remote_open;
    int saw_open_ack_for_remote;
    int rx_intent_before_open_ack;
    unsigned rx_intent_count;
};

static void mock_hs_gate_doorbell(void *ctx)
{
    struct mock_hs_gate_remote *r = (struct mock_hs_gate_remote *)ctx;
    while (r->desc[0] != r->desc[1]) {
        uint8_t hdr[8];
        for (uint32_t i = 0u; i < 8u; ++i) {
            hdr[i] = r->tx_fifo[r->desc[0]];
            if (++r->desc[0] == r->fifo_size) r->desc[0] = 0u;
        }
        uint16_t cmd = get_le16(&hdr[0]);
        uint16_t p1 = get_le16(&hdr[2]);
        uint32_t p2 = get_le32(&hdr[4]);
        if (cmd == GLINK_CMD_VERSION) {
            push_rx_cmd(r->rx_fifo, r->fifo_size, &r->desc[3], GLINK_CMD_VERSION_ACK, p1, 0u, NULL, 0u);
        } else if (cmd == GLINK_CMD_OPEN) {
            uint32_t skip = (p2 + 7u) & ~7u;
            r->desc[0] = (r->desc[0] + skip) % r->fifo_size;
            push_rx_cmd(r->rx_fifo, r->fifo_size, &r->desc[3], GLINK_CMD_OPEN_ACK, p1, 0u, NULL, 0u);
            if (r->allow_remote_open) {
                const char *ch = SM8250_APR_GLINK_CHANNEL;
                uint32_t nlen = (uint32_t)strlen(ch) + 1u;
                push_rx_cmd(r->rx_fifo, r->fifo_size, &r->desc[3], GLINK_CMD_OPEN, 42u, nlen,
                            (const uint8_t *)ch, nlen);
                uint8_t intent[8];
                put_le32(&intent[0], 1024u);
                put_le32(&intent[4], 77u);
                push_rx_cmd(r->rx_fifo, r->fifo_size, &r->desc[3], GLINK_CMD_RX_INTENT, 42u, 1u,
                            intent, sizeof(intent));
            }
        } else if (cmd == GLINK_CMD_OPEN_ACK) {
            if (p1 == 42u) {
                r->saw_open_ack_for_remote = 1;
            }
        } else if (cmd == GLINK_CMD_RX_INTENT) {
            uint32_t skip = p2 * 8u;
            r->desc[0] = (r->desc[0] + skip) % r->fifo_size;
            if (!r->saw_open_ack_for_remote) {
                r->rx_intent_before_open_ack = 1;
            }
            r->rx_intent_count += p2;
        }
    }
}

struct mock_drain_bus {
    unsigned ctrl_frames_left;
    unsigned delay_calls;
    int pending_core_rsp;
    int pending_adm_rsp;
    uint32_t pending_basic_cmd;
    uint8_t pending_basic_svc;
    uint32_t last_tx_opcode;
};

static int mock_drain_send_apr(void *ctx, const uint8_t *pkt, size_t len)
{
    struct mock_drain_bus *b = (struct mock_drain_bus *)ctx;
    struct apr_pkt_hdr hdr;
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    b->last_tx_opcode = hdr.opcode;
    if (hdr.opcode == AVCS_CMD_GET_FWK_VERSION) {
        b->pending_core_rsp = 1;
    } else if (hdr.opcode == ADM_CMD_DEVICE_OPEN_V5) {
        b->pending_adm_rsp = 1;
    } else {
        b->pending_basic_cmd = hdr.opcode;
        b->pending_basic_svc = hdr.dest_svc;
    }
    return 0;
}

static int mock_drain_recv_apr(void *ctx, uint8_t *buf, size_t cap, size_t *out_len)
{
    struct mock_drain_bus *b = (struct mock_drain_bus *)ctx;
    if (b->ctrl_frames_left > 0u) {
        b->ctrl_frames_left--;
        *out_len = 0u;
        return LPASS_OK; // GLINK control frame (rx_len == 0)
    }
    if (b->pending_core_rsp) {
        b->pending_core_rsp = 0;
        uint8_t pl[8] = {0};
        struct apr_pkt_hdr hdr = {
            apr_make_hdr_field(APR_MSG_TYPE_CMD_RSP, APR_HDR_SIZE), 0,
            APR_SVC_ADSP_CORE, APR_DOMAIN_ADSP, 0, APR_SVC_ADSP_CORE, APR_DOMAIN_APPS, 0,
            1u, AVCS_CMDRSP_GET_FWK_VERSION
        };
        return apr_encode_packet(buf, cap, &hdr, pl, sizeof(pl), out_len);
    }
    if (b->pending_adm_rsp) {
        b->pending_adm_rsp = 0;
        uint8_t pl[8] = {0};
        put_le32(&pl[0], 0u);
        put_le16(&pl[4], 0x0055u);
        struct apr_pkt_hdr hdr = {
            apr_make_hdr_field(APR_MSG_TYPE_CMD_RSP, APR_HDR_SIZE), 0,
            APR_SVC_ADSP_ADM, APR_DOMAIN_ADSP, 0, APR_SVC_ADSP_ADM, APR_DOMAIN_APPS, 0,
            2u, ADM_CMDRSP_DEVICE_OPEN_V5
        };
        return apr_encode_packet(buf, cap, &hdr, pl, sizeof(pl), out_len);
    }
    if (b->pending_basic_cmd != 0u) {
        uint32_t cmd = b->pending_basic_cmd;
        uint8_t svc = b->pending_basic_svc;
        b->pending_basic_cmd = 0u;
        uint8_t pl[8] = {0};
        put_le32(&pl[0], cmd);
        put_le32(&pl[4], 0u);
        struct apr_pkt_hdr hdr = {
            apr_make_hdr_field(APR_MSG_TYPE_CMD_RSP, APR_HDR_SIZE), 0,
            svc, APR_DOMAIN_ADSP, 0, svc, APR_DOMAIN_APPS, 0,
            3u, APR_BASIC_RSP_RESULT
        };
        return apr_encode_packet(buf, cap, &hdr, pl, sizeof(pl), out_len);
    }
    *out_len = 0u;
    return LPASS_ERR_NOENT;
}

static void mock_drain_delay_us(void *ctx, unsigned us)
{
    (void)us;
    ((struct mock_drain_bus *)ctx)->delay_calls++;
}

static void test_wave19_adsp_audio_fixes(void)
{
    // (a) Local RX intents must be strictly gated on channel_open && remote_cid != 0
    uint8_t tx_fifo[512];
    uint8_t rx_fifo[512];
    uint32_t desc[4] = {0, 0, 0, 0};
    memset(tx_fifo, 0, sizeof(tx_fifo));
    memset(rx_fifo, 0, sizeof(rx_fifo));

    struct glink_smem_ring ring;
    assert(glink_smem_ring_init(&ring, desc, tx_fifo, sizeof(tx_fifo),
                                rx_fifo, sizeof(rx_fifo)) == LPASS_OK);
    struct mock_hs_gate_remote gate = { tx_fifo, rx_fifo, desc, sizeof(tx_fifo), 0, 0, 0, 0u };
    // Without remote OPEN, handshake must time out AND must NOT have queued any local RX intents
    assert(glink_smem_handshake(&ring, 1u, SM8250_APR_GLINK_CHANNEL,
                                mock_hs_gate_doorbell, &gate, 8u) == LPASS_ERR_STATE);
    assert(ring.channel_open == 1u && ring.remote_cid == 0u);
    assert(ring.local_intent_id == 0u && gate.rx_intent_count == 0u);

    // With remote OPEN enabled, OPEN_ACK(42) must arrive BEFORE any RX_INTENT, and 8 intents queued
    memset(tx_fifo, 0, sizeof(tx_fifo));
    memset(rx_fifo, 0, sizeof(rx_fifo));
    memset(desc, 0, sizeof(desc));
    assert(glink_smem_ring_init(&ring, desc, tx_fifo, sizeof(tx_fifo),
                                rx_fifo, sizeof(rx_fifo)) == LPASS_OK);
    struct mock_hs_gate_remote gate2 = { tx_fifo, rx_fifo, desc, sizeof(tx_fifo), 1, 0, 0, 0u };
    assert(glink_smem_handshake(&ring, 1u, SM8250_APR_GLINK_CHANNEL,
                                mock_hs_gate_doorbell, &gate2, 32u) == LPASS_OK);
    assert(gate2.saw_open_ack_for_remote == 1);
    assert(gate2.rx_intent_before_open_ack == 0);
    assert(gate2.rx_intent_count == 8u && ring.local_intent_id == 8u);

    // (b) q6core_build_get_fwk_version 20B packet wire format
    uint8_t core_pkt[64];
    size_t core_len = 0u;
    assert(q6core_build_get_fwk_version(core_pkt, sizeof(core_pkt), 0x12345678u, &core_len) == LPASS_OK);
    assert(core_len == APR_HDR_SIZE);
    struct apr_pkt_hdr chdr;
    assert(apr_decode_header(core_pkt, core_len, &chdr) == LPASS_OK);
    assert(chdr.hdr_field == apr_make_hdr_field(APR_MSG_TYPE_SEQ_CMD, APR_HDR_SIZE));
    assert(chdr.pkt_size == 20u);
    assert(chdr.src_svc == APR_SVC_ADSP_CORE && chdr.src_domain == APR_DOMAIN_APPS && chdr.src_port == 0u);
    assert(chdr.dest_svc == APR_SVC_ADSP_CORE && chdr.dest_domain == APR_DOMAIN_ADSP && chdr.dest_port == 0u);
    assert(chdr.token == 0x12345678u && chdr.opcode == AVCS_CMD_GET_FWK_VERSION);

    // (c) Oversized GLINK_CMD_TX_DATA_CONT also recycles local RX intent & tracks counters
    uint8_t tx_big_cont[8 + 96];
    put_le32(&tx_big_cont[0], 96u);
    put_le32(&tx_big_cont[4], 0u); // left_size == 0 -> must send RX_DONE_W_REUSE
    memset(&tx_big_cont[8], 0xCC, 96u);
    push_rx_cmd(rx_fifo, sizeof(rx_fifo), &desc[3], GLINK_CMD_TX_DATA_CONT, 42u, 5u,
                tx_big_cont, sizeof(tx_big_cont));
    uint8_t small_buf[32];
    size_t small_len = 0u;
    uint16_t cmd = 0u;
    uint32_t tx_start = desc[1];
    assert(glink_smem_poll_rx(&ring, small_buf, sizeof(small_buf), &small_len, &cmd) == LPASS_OK);
    assert(cmd == GLINK_CMD_TX_DATA_CONT && small_len == 0u);
    assert(get_le16(&tx_fifo[tx_start % sizeof(tx_fifo)]) == GLINK_CMD_RX_DONE_W_REUSE);
    assert(get_le16(&tx_fifo[(tx_start + 2u) % sizeof(tx_fifo)]) == 1u);
    assert(get_le32(&tx_fifo[(tx_start + 4u) % sizeof(tx_fifo)]) == 5u);
    assert(ring.rx_done_reuse_cnt == 1u && ring.rx_tx_data_cnt == 1u);

    // (d) Control-frame draining without burning timeout budget in probe_q6core & open_and_run_pcm
    struct mock_drain_bus db;
    memset(&db, 0, sizeof(db));
    struct sm8250_lpass_transport_ops dops = {
        &db, NULL, NULL, mock_drain_send_apr, mock_drain_recv_apr, NULL, mock_drain_delay_us
    };
    struct sm8250_lpass_audio lpass;
    sm8250_lpass_audio_init(&lpass, &dops);
    lpass.state = LPASS_STATE_APR_READY;

    // 50 control frames before AVCS_CMDRSP_GET_FWK_VERSION -> 0 delay_us calls, q6core_ready == 1
    db.ctrl_frames_left = 50u;
    db.delay_calls = 0u;
    assert(sm8250_lpass_audio_probe_q6core(&lpass) == LPASS_OK);
    assert(lpass.q6core_ready == 1u);
    assert(db.delay_calls == 0u);

    // 50 control frames before ADM_CMDRSP_DEVICE_OPEN_V5 -> 0 delay_us calls, adm_copp_id == 0x0055
    lpass.state = LPASS_STATE_AFE_STARTED;
    db.ctrl_frames_left = 50u;
    db.delay_calls = 0u;
    assert(sm8250_lpass_audio_open_and_run_pcm(&lpass, 48000u, 8u, 16u) == LPASS_OK);
    assert(lpass.adm_copp_id == 0x0055u);
    assert(db.delay_calls == 0u);

    // Invalid APR packet increments apr_decode_err_cnt
    uint8_t bad_apr[4] = {0, 0, 0, 0};
    assert(sm8250_lpass_audio_handle_apr_rx(&lpass, bad_apr, sizeof(bad_apr)) == LPASS_ERR_PROTO);
    assert(lpass.apr_decode_err_cnt == 1u);

    printf("PASS: test_wave19_adsp_audio_fixes\n");
}

struct mock_eq_lpass {
    uint32_t opcodes[16];
    uint32_t param_ids[16];
    size_t tx_count;
    int fail_afe_status;
    int reject_8ch_adm;
    uint32_t pending_rsp_opcode;
    uint32_t pending_rsp_cmd;
    uint32_t pending_rsp_status;
    uint8_t pending_rsp_svc;
    uint16_t last_media_fmt_ch;
    uint8_t last_media_fmt_map[8];
};

static int mock_eq_send_apr(void *ctx, const uint8_t *pkt, size_t len)
{
    struct mock_eq_lpass *m = (struct mock_eq_lpass *)ctx;
    struct apr_pkt_hdr hdr;
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    assert(m->tx_count < 16u);
    m->opcodes[m->tx_count] = hdr.opcode;
    m->param_ids[m->tx_count] = (len >= APR_HDR_SIZE + 24u) ? get_le32(&pkt[APR_HDR_SIZE + 20u]) : 0u;
    m->tx_count++;

    if (hdr.opcode == ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2 && len >= APR_HDR_SIZE + 24u) {
        m->last_media_fmt_ch = get_le16(&pkt[APR_HDR_SIZE + 4u]);
        memcpy(m->last_media_fmt_map, &pkt[APR_HDR_SIZE + 16u], 8u);
    }

    if (hdr.opcode == ADM_CMD_DEVICE_OPEN_V5 && len >= APR_HDR_SIZE + 14u) {
        uint16_t ch = get_le16(&pkt[APR_HDR_SIZE + 12u]);
        m->pending_rsp_opcode = ADM_CMDRSP_DEVICE_OPEN_V5;
        m->pending_rsp_cmd = hdr.opcode;
        m->pending_rsp_svc = APR_SVC_ADSP_ADM;
        m->pending_rsp_status = (m->reject_8ch_adm && ch > 2u) ? 1u : 0u;
    } else if (hdr.opcode == ASM_CMD_SHARED_MEM_MAP_REGIONS) {
        m->pending_rsp_opcode = ASM_CMDRSP_SHARED_MEM_MAP_REGIONS;
        m->pending_rsp_cmd = hdr.opcode;
        m->pending_rsp_svc = APR_SVC_ADSP_ASM;
        m->pending_rsp_status = 0u;
    } else {
        m->pending_rsp_opcode = APR_BASIC_RSP_RESULT;
        m->pending_rsp_cmd = hdr.opcode;
        m->pending_rsp_svc = hdr.dest_svc;
        m->pending_rsp_status = (m->fail_afe_status && hdr.opcode == AFE_PORT_CMD_SET_PARAM_V2) ? 0x10u : 0u;
    }
    return 0;
}

static int mock_eq_recv_apr(void *ctx, uint8_t *buf, size_t cap, size_t *out_len)
{
    struct mock_eq_lpass *m = (struct mock_eq_lpass *)ctx;
    if (m->pending_rsp_opcode == 0u) return LPASS_ERR_NOENT;
    uint32_t op = m->pending_rsp_opcode;
    m->pending_rsp_opcode = 0u;
    uint8_t pl[8] = {0};
    size_t plen = 8u;
    if (op == ASM_CMDRSP_SHARED_MEM_MAP_REGIONS) {
        put_le32(&pl[0], 0x12340001u);
        plen = 4u;
    } else if (op == ADM_CMDRSP_DEVICE_OPEN_V5) {
        put_le32(&pl[0], m->pending_rsp_status);
        put_le16(&pl[4], 0x0033u);
    } else {
        put_le32(&pl[0], m->pending_rsp_cmd);
        put_le32(&pl[4], m->pending_rsp_status);
    }
    struct apr_pkt_hdr hdr = {
        apr_make_hdr_field(APR_MSG_TYPE_CMD_RSP, APR_HDR_SIZE), 0,
        m->pending_rsp_svc, APR_DOMAIN_ADSP, 0, m->pending_rsp_svc, APR_DOMAIN_APPS, 0,
        1u, op
    };
    return apr_encode_packet(buf, cap, &hdr, pl, plen, out_len);
}

static void test_linux618_audio_equivalence(void)
{
    // 1. CS35L41 BCLK LUT (1.536M/3.072M/6.144M/12.288M), GLOBAL_FS (44.1k/48k/96k), TST_FS_MON0
    struct mock_i2c_world w;
    init_mock_world(&w);
    struct cs35l41_bus_ops bus = { &w, mock_i2c_write, mock_i2c_read, NULL, mock_delay_us };
    struct cs35l41_amp amp;
    cs35l41_init_defaults(&amp, &enuma_cs35l41_board_table[0], &bus);
    assert(cs35l41_probe(&amp) == CS35L41_OK);

    // 48kHz * 2 * 16 = 1.536 MHz -> refclk 0x1B, FS 0x03, TST_FS_MON0 NOT written
    assert(cs35l41_configure_clocks(&amp, 48000u, 2u, 16u) == CS35L41_OK);
    assert(((mock_chip_rd(&w.chips[0][0], CS35L41_REG_PLL_CLK_CTRL) >> 5) & 0x3Fu) == 0x1Bu);
    assert((mock_chip_rd(&w.chips[0][0], CS35L41_REG_GLOBAL_CLK_CTRL) & 0x1Fu) == 0x03u);
    assert(mock_chip_rd(&w.chips[0][0], CS35L41_REG_TST_FS_MON0) == 0u);

    // 48kHz * 2 * 32 = 3.072 MHz -> refclk 0x21
    assert(cs35l41_configure_clocks(&amp, 48000u, 2u, 32u) == CS35L41_OK);
    assert(((mock_chip_rd(&w.chips[0][0], CS35L41_REG_PLL_CLK_CTRL) >> 5) & 0x3Fu) == 0x21u);

    // 96kHz * 2 * 32 = 6.144 MHz -> refclk 0x28, FS 0x04, TST_FS_MON0 still NOT written (<= 6.144M)
    assert(cs35l41_configure_clocks(&amp, 96000u, 2u, 32u) == CS35L41_OK);
    assert(((mock_chip_rd(&w.chips[0][0], CS35L41_REG_PLL_CLK_CTRL) >> 5) & 0x3Fu) == 0x28u);
    assert((mock_chip_rd(&w.chips[0][0], CS35L41_REG_GLOBAL_CLK_CTRL) & 0x1Fu) == 0x04u);
    assert(mock_chip_rd(&w.chips[0][0], CS35L41_REG_TST_FS_MON0) == 0u);

    // 48kHz * 8 * 32 = 12.288 MHz -> refclk 0x33, TST_FS_MON0 = (0x24<<12)|0x10
    assert(cs35l41_configure_clocks(&amp, 48000u, 8u, 32u) == CS35L41_OK);
    assert(((mock_chip_rd(&w.chips[0][0], CS35L41_REG_PLL_CLK_CTRL) >> 5) & 0x3Fu) == 0x33u);
    assert(mock_chip_rd(&w.chips[0][0], CS35L41_REG_TST_FS_MON0) == ((0x24u << 12) | 0x10u));

    // Register address equivalence checks (#18)
    assert(CS35L41_REG_DTEMP_WARN_THLD == 0x00004220u);
    assert(CS35L41_REG_GPIO_PAD_CONTROL == 0x0000242Cu);
    assert(CS35L41_REG_GPIO2_CTRL1 == 0x0001100Cu);
    assert(CS35L41_AMP_GAIN_ZC_BIT == (1u << 10));

    // 2. Q6AFE start_tdm exact 4-step order & error abort on non-zero APR_BASIC_RSP_RESULT
    struct mock_eq_lpass eq;
    memset(&eq, 0, sizeof(eq));
    struct sm8250_lpass_transport_ops eq_ops = {
        &eq, NULL, NULL, mock_eq_send_apr, mock_eq_recv_apr, NULL, NULL
    };
    struct sm8250_lpass_audio lpass;
    sm8250_lpass_audio_init(&lpass, &eq_ops);
    lpass.state = LPASS_STATE_APR_READY;

    eq.fail_afe_status = 1;
    assert(sm8250_lpass_audio_start_tdm(&lpass, &lpass.tdm) == LPASS_ERR_IO);
    assert(lpass.state == LPASS_STATE_APR_READY);
    assert(eq.tx_count == 2u); // aborted right after TDM_CONFIG NACK

    memset(&eq, 0, sizeof(eq));
    assert(sm8250_lpass_audio_start_tdm(&lpass, &lpass.tdm) == LPASS_OK);
    assert(eq.tx_count == 4u);
    assert(eq.opcodes[0] == AFE_SVC_CMD_SET_PARAM);
    assert(eq.opcodes[1] == AFE_PORT_CMD_SET_PARAM_V2 && eq.param_ids[1] == AFE_PARAM_ID_TDM_CONFIG);
    assert(eq.opcodes[2] == AFE_PORT_CMD_SET_PARAM_V2 && eq.param_ids[2] == AFE_PARAM_ID_PORT_SLOT_MAPPING_CONFIG);
    assert(eq.opcodes[3] == AFE_PORT_CMD_DEVICE_START);

    // 3. Q6ADM 8ch -> 2ch fallback updates active_channels=2 and sends [1, 2] channel map
    eq.reject_8ch_adm = 1;
    assert(sm8250_lpass_audio_map_pcm_buffer(&lpass, 0x90000000ULL, 32768u) == LPASS_OK);
    assert(lpass.mem_map_handle == 0x12340001u);
    assert(sm8250_lpass_audio_open_and_run_pcm(&lpass, 48000u, 8u, 16u) == LPASS_OK);
    assert(lpass.active_channels == 2u);
    assert(lpass.adm_copp_id == 0x0033u);
    assert(eq.last_media_fmt_ch == 2u);
    assert(eq.last_media_fmt_map[0] == 1u && eq.last_media_fmt_map[1] == 2u && eq.last_media_fmt_map[2] == 0u);

    printf("PASS: test_linux618_audio_equivalence\n");
}

static uint64_t test_encode_hz_ieee754(uint64_t hz)
{
    unsigned top = 63u - (unsigned)__builtin_clzll(hz);
    return ((uint64_t)(1023u + top) << 52) | ((hz << (52u - top)) & ((1ULL << 52) - 1ULL));
}

static uint64_t test_scan_host_clock_const(const uint32_t *code, unsigned max_insns, unsigned depth)
{
    if (!code) return 0;
    for (unsigned i = 0; i + 1u < max_insns; ++i) {
        const uint32_t insn = code[i];
        if (insn == 0xD65F03C0u) break;
        if ((insn & 0x9F000000u) == 0x90000000u) {
            const uint32_t rd = insn & 31u;
            int64_t page = (int64_t)(((insn >> 5) & 0x7FFFFu) << 2 | ((insn >> 29) & 3u));
            if (page & (1 << 20)) page -= (1 << 21);
            const uint64_t page_base = (((uintptr_t)&code[i]) & ~(uintptr_t)0xFFF) + (uint64_t)(page << 12);
            for (unsigned j = i + 1u; j < i + 6u && j < max_insns; ++j) {
                const uint32_t nxt = code[j];
                if ((nxt & 0xFFC00000u) == 0xFD400000u && ((nxt >> 5) & 31u) == rd) {
                    return page_base + ((nxt >> 10) & 0xFFFu) * 8u;
                }
                if ((nxt & 0xFFC00000u) == 0x91000000u && ((nxt >> 5) & 31u) == rd && j + 1u < max_insns) {
                    const uint32_t imm12 = (nxt >> 10) & 0xFFFu;
                    const uint32_t add_rd = nxt & 31u;
                    const uint32_t ldr = code[j + 1u];
                    if ((ldr & 0xFFC00000u) == 0xFD400000u && ((ldr >> 5) & 31u) == add_rd) {
                        return page_base + imm12 + ((ldr >> 10) & 0xFFFu) * 8u;
                    }
                }
            }
        }
        if (depth < 1u && ((insn & 0xFC000000u) == 0x94000000u || (insn & 0xFC000000u) == 0x14000000u)) {
            int32_t imm26 = (int32_t)(insn & 0x03FFFFFFu);
            if (imm26 & 0x02000000) imm26 |= (int32_t)0xFC000000u;
            uint64_t sub = test_scan_host_clock_const(code + i + imm26, 24u, depth + 1u);
            if (sub) return sub;
        }
    }
    return 0;
}

static int test_va_feature_gate(const char *domain, const char *feature, int real_val)
{
    if (domain && feature &&
        strcmp(domain, "VirtualAudio") == 0 &&
        strcmp(feature, "siri_ducking_for_speaker") == 0) {
        return 0;
    }
    return real_val;
}

static void test_target3_audio_hal_and_uc_regression(void)
{
    // 1. IEEE-754 double bit encoding for 24 MHz Apple default vs 19.2 MHz SM8250 timer
    assert(test_encode_hz_ieee754(24000000ULL) == 0x4176E36000000000ULL);
    assert(test_encode_hz_ieee754(19200000ULL) == 0x41724F8000000000ULL);

    // 2. ARM64 ADRP + LDR D0 and ADRP + ADD + LDR D0 scanner for AudioGetHostClockFrequency
    uint32_t seq_direct[4] = {
        0x90000028u, // adrp x8, #0x4000 (immlo=0, immhi=1 -> page=+4 -> +0x4000)
        0xFD400D00u, // ldr  d0, [x8, #0x18] (imm12=3 -> 3*8=24)
        0xD65F03C0u, // ret
        0xD503201Fu, // nop
    };
    uint64_t expected_direct = (((uintptr_t)&seq_direct[0]) & ~(uintptr_t)0xFFF) + 0x4000ULL + 24ULL;
    assert(test_scan_host_clock_const(seq_direct, 4u, 0u) == expected_direct);

    uint32_t seq_add[4] = {
        0xB0000008u, // adrp x8, #0x1000 (immlo=1, immhi=0 -> page=+1 -> +0x1000)
        0x91004109u, // add  x9, x8, #0x10
        0xFD400920u, // ldr  d0, [x9, #0x10] (imm12=2 -> 2*8=16)
        0xD65F03C0u, // ret
    };
    uint64_t expected_add = (((uintptr_t)&seq_add[0]) & ~(uintptr_t)0xFFF) + 0x1000ULL + 0x10ULL + 0x10ULL;
    assert(test_scan_host_clock_const(seq_add, 4u, 0u) == expected_add);

    uint32_t seq_ret_stop[3] = {
        0xD65F03C0u, // ret before adrp
        0x90000028u,
        0xFD400D00u,
    };
    assert(test_scan_host_clock_const(seq_ret_stop, 3u, 0u) == 0ULL);

    // 3. VirtualAudio siri_ducking_for_speaker feature gate bypass
    assert(test_va_feature_gate("VirtualAudio", "siri_ducking_for_speaker", 1) == 0);
    assert(test_va_feature_gate("VirtualAudio", "other_feature", 1) == 1);
    assert(test_va_feature_gate("OtherDomain", "siri_ducking_for_speaker", 1) == 1);
    assert(test_va_feature_gate(NULL, "siri_ducking_for_speaker", 1) == 1);

    // 4. EnumaAudioUserClient atomic counter array model (open, sio, stop, wr, fr, clk)
    uint32_t uc_diag[6] = {0u, 0u, 0u, 0u, 0u, 0u};
    __atomic_fetch_add(&uc_diag[0], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&uc_diag[5], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&uc_diag[1], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&uc_diag[3], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&uc_diag[4], 512u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&uc_diag[2], 1u, __ATOMIC_RELAXED);
    assert(uc_diag[0] == 1u && uc_diag[1] == 1u && uc_diag[2] == 1u);
    assert(uc_diag[3] == 1u && uc_diag[4] == 512u && uc_diag[5] == 1u);

    printf("PASS: test_target3_audio_hal_and_uc_regression\n");
}

static float test_bits_to_f32(uint32_t bits)
{
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static void test_stage_a_volume_limiter_and_cs35l41_headroom(void)
{
    // 1. Perceptual 17-point volume curve: endpoints, monotonicity, round-trip, NaN/clamp safety
    assert(enuma_volume_to_db(0.0f) == -72.0f);
    assert(enuma_volume_to_db(0.5f) == -36.0f);
    assert(enuma_volume_to_db(1.0f) == 0.0f);
    assert(enuma_volume_to_scalar(-72.0f) == 0.0f);
    assert(enuma_volume_to_scalar(-36.0f) == 0.5f);
    assert(enuma_volume_to_scalar(0.0f) == 1.0f);
    assert(enuma_volume_to_hw_db(0.0f) == -72.0f);
    assert(enuma_volume_to_hw_db(0.5f) == -5.0f);
    assert(enuma_volume_to_hw_db(1.0f) == 0.0f);

    const float nan_f = test_bits_to_f32(0x7FC00000u);
    const float pinf_f = test_bits_to_f32(0x7F800000u);
    const float ninf_f = test_bits_to_f32(0xFF800000u);
    assert(enuma_volume_to_db(-0.5f) == -72.0f);
    assert(enuma_volume_to_db(1.5f) == 0.0f);
    assert(enuma_volume_to_db(nan_f) == -72.0f);
    assert(enuma_volume_to_db(pinf_f) == -72.0f);
    assert(enuma_volume_to_db(ninf_f) == -72.0f);
    const float near_one_db = enuma_volume_to_db(test_bits_to_f32(0x3F7FFFFFu));
    assert(near_one_db <= 0.0f && near_one_db > -1e-5f); // 1.0f - 1 ULP

    assert(enuma_volume_to_scalar(-100.0f) == 0.0f);
    assert(enuma_volume_to_scalar(6.0f) == 1.0f);
    assert(enuma_volume_to_scalar(nan_f) == 0.0f);
    assert(enuma_volume_to_scalar(pinf_f) == 0.0f);
    assert(enuma_volume_to_scalar(ninf_f) == 0.0f);

    float prev_db = -100.0f;
    for (unsigned i = 0u; i <= 1000u; ++i) {
        float s = (float)i / 1000.0f;
        float db = enuma_volume_to_db(s);
        float rt = enuma_volume_to_scalar(db);
        float diff = s - rt;
        if (diff < 0.0f) diff = -diff;
        assert(diff < 1e-4f);
        assert(db > prev_db);
        prev_db = db;
    }

    // 2. Soft limiter: silence, -12 dBFS pass-through, +6 dBFS ceiling, recovery, NaN/Inf safety
    EnumaSoftLimiterState lim;
    enuma_soft_limiter_reset(&lim);
    assert(lim.limiter_q16 == ENUMA_LIMITER_Q16_UNITY);

    float silence_in[64 * 2];
    int16_t pcm_out[480 * 2];
    memset(silence_in, 0, sizeof(silence_in));
    enuma_soft_limit_s16(&lim, silence_in, pcm_out, 64u);
    for (unsigned i = 0u; i < 64u * 2u; ++i) {
        assert(pcm_out[i] == 0);
    }
    assert(lim.limiter_q16 == ENUMA_LIMITER_Q16_UNITY);

    // -12 dBFS 1 kHz sine @ 48 kHz (amp = 10^(-12/20) = 0.25118864f)
    float sine_in[480 * 2];
    float osc_s = 0.0f;
    float osc_c = 0.25118864f;
    const float cos_w = 0.9914448613738104f;
    const float sin_w = 0.1305261922200516f;
    for (unsigned i = 0u; i < 480u; ++i) {
        sine_in[2u * i] = osc_s;
        sine_in[2u * i + 1u] = osc_c;
        float ns = osc_s * cos_w + osc_c * sin_w;
        float nc = osc_c * cos_w - osc_s * sin_w;
        osc_s = ns;
        osc_c = nc;
    }
    enuma_soft_limit_s16(&lim, sine_in, pcm_out, 480u);
    assert(lim.limiter_q16 == ENUMA_LIMITER_Q16_UNITY);
    for (unsigned i = 0u; i < 480u * 2u; ++i) {
        float scaled = sine_in[i] * 32767.0f;
        int16_t expected = (int16_t)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
        assert(pcm_out[i] == expected);
    }

    // +6 dBFS (2.0f) burst + stereo linking (L=2.0f, R=0.5f)
    float hot_in[256 * 2];
    for (unsigned i = 0u; i < 256u; ++i) {
        hot_in[2u * i] = (i & 1u) ? -2.0f : 2.0f;
        hot_in[2u * i + 1u] = (i & 1u) ? -0.5f : 0.5f;
    }
    enuma_soft_limit_s16(&lim, hot_in, pcm_out, 256u);
    assert(lim.limiter_q16 < 30000u);
    for (unsigned i = 0u; i < 256u; ++i) {
        int16_t l = pcm_out[2u * i];
        int16_t r = pcm_out[2u * i + 1u];
        int32_t al = (l < 0) ? -(int32_t)l : (int32_t)l;
        int32_t ar = (r < 0) ? -(int32_t)r : (int32_t)r;
        assert(al <= ENUMA_LIMITER_CEILING_S16 && ar <= ENUMA_LIMITER_CEILING_S16);
        assert(al > 28000 && ar > 7000 && ar < 7600); // stereo-linked 4:1 ratio preserved at -1.0 dBFS ceiling
        if (i & 1u) {
            assert(l < 0 && r < 0);
        } else {
            assert(l > 0 && r > 0);
        }
    }

    // Envelope recovery toward 65536 after burst
    uint32_t q_after_burst = lim.limiter_q16;
    enuma_soft_limit_s16(&lim, silence_in, pcm_out, 64u);
    assert(lim.limiter_q16 > q_after_burst);
    for (unsigned k = 0u; k < 400u; ++k) {
        enuma_soft_limit_s16(&lim, silence_in, pcm_out, 64u);
    }
    assert(lim.limiter_q16 == ENUMA_LIMITER_Q16_UNITY);

    // Non-finite and extreme overload safety (no UB, clamped output)
    float weird_in[4 * 2] = { nan_f, pinf_f, ninf_f, 1000.0f, -1000.0f, 0.0f, 0.0f, 0.0f };
    int16_t weird_out[4 * 2];
    enuma_soft_limiter_reset(&lim);
    enuma_soft_limit_s16(&lim, weird_in, weird_out, 4u);
    assert(weird_out[0] == 0 && weird_out[1] == 0 && weird_out[2] == 0);
    assert(weird_out[3] >= 0 && weird_out[3] <= ENUMA_LIMITER_CEILING_S16);
    assert(weird_out[4] <= 0 && weird_out[4] >= -ENUMA_LIMITER_CEILING_S16);

    // 3. CS35L41 analog gain 3.5 dB (0x03 << 5) & digital volume positive dB cap at 0 dB
    struct mock_i2c_world world;
    init_mock_world(&world);
    struct cs35l41_bus_ops bus = {
        &world, mock_i2c_write, mock_i2c_read, mock_gpio_set_output, mock_delay_us
    };
    struct cs35l41_amp amps[ENUMA_CS35L41_COUNT];
    unsigned probed = 0u;
    assert(cs35l41_array_init_and_probe(amps, &bus, &probed) == CS35L41_OK);
    assert(cs35l41_array_configure_all(amps, 48000u, 32u, 16u) == CS35L41_OK);
    assert(cs35l41_array_set_mute(amps, 0) == CS35L41_OK);

    for (unsigned i = 0u; i < ENUMA_CS35L41_COUNT; ++i) {
        const struct mock_cs35l41_chip *c =
            &world.chips[amps[i].board.bus_id][amps[i].board.i2c_addr - 0x40u];
        assert(mock_chip_rd(c, CS35L41_REG_AMP_GAIN_CTRL) ==
               ((0x0Cu << 5) | CS35L41_AMP_GAIN_ZC_BIT));
    }

    assert(cs35l41_set_volume_db_q8(&amps[0], (int16_t)(1 * 256)) == CS35L41_OK);
    assert((mock_chip_rd(&world.chips[0][0], CS35L41_REG_AMP_DIG_VOL_CTRL) & (0x7FFu << 3)) == 0u);
    assert(cs35l41_set_volume_db_q8(&amps[0], (int16_t)(12 * 256)) == CS35L41_OK);
    assert((mock_chip_rd(&world.chips[0][0], CS35L41_REG_AMP_DIG_VOL_CTRL) & (0x7FFu << 3)) == 0u);
    assert(cs35l41_set_volume_db_q8(&amps[0], INT16_MAX) == CS35L41_OK);
    assert((mock_chip_rd(&world.chips[0][0], CS35L41_REG_AMP_DIG_VOL_CTRL) & (0x7FFu << 3)) == 0u);

    assert(cs35l41_set_volume_db_q8(&amps[0], (int16_t)(-12 * 256)) == CS35L41_OK);
    assert((mock_chip_rd(&world.chips[0][0], CS35L41_REG_AMP_DIG_VOL_CTRL) & (0x7FFu << 3)) ==
           (((uint32_t)(-96) & 0x7FFu) << 3));
    assert(cs35l41_set_volume_db_q8(&amps[0], (int16_t)(-72 * 256)) == CS35L41_OK);
    assert((mock_chip_rd(&world.chips[0][0], CS35L41_REG_AMP_DIG_VOL_CTRL) & (0x7FFu << 3)) ==
           (((uint32_t)(-576) & 0x7FFu) << 3));

    printf("PASS: test_stage_a_volume_limiter_and_cs35l41_headroom\n");
}

static double measure_sine_rms_q30(uint32_t hpf_hz, double freq_hz, double amp, double *out_thdn_db)
{
    struct enuma_audio_guard g;
    enuma_audio_guard_init(&g, hpf_hz);
    const double fs = 48000.0;
    const double w = 2.0 * 3.14159265358979323846 * freq_hz / fs;
    /* Settle for 24000 samples (0.5 s), then measure 4800 samples (0.1 s). */
    for (int n = 0; n < 24000; ++n) {
        int32_t x = (int32_t)llround(amp * sin(w * n));
        int64_t gl = 0, gr = 0;
        enuma_audio_guard_step_q12(&g, x, x, -12 * 256, &gl, &gr);
    }
    double sum_sq = 0.0;
    double sum_cos = 0.0, sum_sin = 0.0;
    const int N = 4800;
    double ys[4800];
    for (int n = 0; n < N; ++n) {
        int idx = 24000 + n;
        int32_t x = (int32_t)llround(amp * sin(w * idx));
        int64_t gl = 0, gr = 0;
        enuma_audio_guard_step_q12(&g, x, x, -12 * 256, &gl, &gr);
        double y = (double)enuma_guard_q12_to_s16(gl);
        ys[n] = y;
        sum_sq += y * y;
        sum_cos += y * cos(w * idx);
        sum_sin += y * sin(w * idx);
    }
    if (out_thdn_db) {
        double c = 2.0 * sum_cos / N;
        double s = 2.0 * sum_sin / N;
        double fund_sq = 0.5 * (c * c + s * s) * N;
        double err_sq = 0.0;
        for (int n = 0; n < N; ++n) {
            int idx = 24000 + n;
            double fit = c * cos(w * idx) + s * sin(w * idx);
            double e = ys[n] - fit;
            err_sq += e * e;
        }
        *out_thdn_db = 10.0 * log10((err_sq + 1e-12) / (fund_sq + 1e-12));
    }
    return sqrt(sum_sq / N);
}

static void test_wave2a_audio_guard_and_q30_crossover(void)
{
    const double amp_m6 = 16384.0;
    const double amp_m30 = 1034.0;

    /* 1. HPF frequency response (120 Hz & 200 Hz & bypass=0). */
    double r120_40 = measure_sine_rms_q30(120u, 40.0, amp_m6, NULL);
    double r120_120 = measure_sine_rms_q30(120u, 120.0, amp_m6, NULL);
    double r120_1k = measure_sine_rms_q30(120u, 1000.0, amp_m6, NULL);
    double ref_m6 = amp_m6 / sqrt(2.0);
    assert(20.0 * log10(r120_40 / ref_m6) <= -18.5);
    assert(fabs(20.0 * log10(r120_120 / ref_m6) - (-3.0)) <= 0.3);
    assert(fabs(20.0 * log10(r120_1k / ref_m6)) <= 0.1);

    double r200_100 = measure_sine_rms_q30(200u, 100.0, amp_m6, NULL);
    double r200_200 = measure_sine_rms_q30(200u, 200.0, amp_m6, NULL);
    double r200_1k = measure_sine_rms_q30(200u, 1000.0, amp_m6, NULL);
    assert(20.0 * log10(r200_100 / ref_m6) <= -12.0);
    assert(fabs(20.0 * log10(r200_200 / ref_m6) - (-3.0)) <= 0.3);
    assert(fabs(20.0 * log10(r200_1k / ref_m6)) <= 0.1);

    /* Bypass=0 is bit-exact pass-through for signals <= -6 dBFS. */
    struct enuma_audio_guard gb;
    enuma_audio_guard_init(&gb, 0u);
    for (int i = -1000; i <= 1000; i += 137) {
        int64_t gl = 0, gr = 0;
        enuma_audio_guard_step_q12(&gb, i, -i, -12 * 256, &gl, &gr);
        assert(enuma_guard_q12_to_s16(gl) == i);
        assert(enuma_guard_q12_to_s16(gr) == -i);
    }

    /* 2. Zero limit-cycle DC offset after impulse + 1s silence (old Q14 locked at -1316 LSB). */
    for (int m = 0; m < 2; ++m) {
        struct enuma_audio_guard gi;
        enuma_audio_guard_init(&gi, m == 0 ? 120u : 200u);
        int64_t gl = 0, gr = 0;
        for (int n = 0; n < 10; ++n) {
            enuma_audio_guard_step_q12(&gi, 16384, -16384, -12 * 256, &gl, &gr);
        }
        for (int n = 0; n < 48000; ++n) {
            enuma_audio_guard_step_q12(&gi, 0, 0, -12 * 256, &gl, &gr);
        }
        assert(enuma_guard_q12_to_s16(gl) == 0);
        assert(enuma_guard_q12_to_s16(gr) == 0);
    }

    /* 3. THD+N < -60 dB at -6 dBFS and -30 dBFS (old Q14 was -21.5 dB / +5.7 dB). */
    double thd = 0.0;
    (void)measure_sine_rms_q30(120u, 200.0, amp_m6, &thd);
    assert(thd < -60.0);
    (void)measure_sine_rms_q30(120u, 1000.0, amp_m6, &thd);
    assert(thd < -60.0);
    (void)measure_sine_rms_q30(120u, 200.0, amp_m30, &thd);
    assert(thd < -60.0);
    (void)measure_sine_rms_q30(200u, 1000.0, amp_m30, &thd);
    assert(thd < -60.0);

    /* 4. Low-volume transparency: DRC & limiter stay locked at 65536 (0 dB attenuation). */
    const int32_t vols[3] = {-25 * 256, -12 * 256, 0};
    const double test_amps[2] = {4118.0, 8216.0};
    for (int vi = 0; vi < 3; ++vi) {
        for (int ai = 0; ai < 2; ++ai) {
            struct enuma_audio_guard gt;
            enuma_audio_guard_init(&gt, 120u);
            double sum = 0.0;
            const double w = 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
            for (int n = 0; n < 4800; ++n) {
                int32_t x = (int32_t)llround(test_amps[ai] * sin(w * n));
                int64_t gl = 0, gr = 0;
                enuma_audio_guard_step_q12(&gt, x, x, vols[vi], &gl, &gr);
                assert(gt.drc_gain_q16 == ENUMA_GUARD_GAIN_ONE_Q16);
                assert(gt.lim_gain_q16 == ENUMA_GUARD_GAIN_ONE_Q16);
                if (n >= 2400) {
                    double y = (double)enuma_guard_q12_to_s16(gl);
                    sum += y * y;
                }
            }
            double rms_db = 20.0 * log10(sqrt(sum / 2400.0) / (test_amps[ai] / sqrt(2.0)));
            assert(fabs(rms_db) <= 0.1);
        }
    }

    /* 5. -6 dBFS soft limiter ceiling & stereo-link balance preservation. */
    struct enuma_audio_guard glim;
    enuma_audio_guard_init(&glim, 0u);
    for (int n = 0; n < 200; ++n) {
        int64_t gl = 0, gr = 0;
        enuma_audio_guard_step_q12(&glim, 32767, 8192, 0, &gl, &gr);
        int32_t sl = enuma_guard_q12_to_s16(gl);
        int32_t sr = enuma_guard_q12_to_s16(gr);
        assert(abs(sl) <= 29204 && abs(sr) <= 29204);
        assert(fabs(((double)sl / (double)(sr ? sr : 1)) - 4.0) <= 0.05);
    }
    uint32_t prev_g = glim.lim_gain_q16;
    for (int n = 0; n < 3000; ++n) {
        int64_t gl = 0, gr = 0;
        enuma_audio_guard_step_q12(&glim, 0, 0, 0, &gl, &gr);
        assert(glim.lim_gain_q16 >= prev_g);
        prev_g = glim.lim_gain_q16;
    }
    assert(glim.lim_gain_q16 == ENUMA_GUARD_GAIN_ONE_Q16);

    /* 6. Q30/Q12 2-way crossover isolation + extreme boundary safety (no UB). */
    struct enuma_audio_guard gx;
    enuma_audio_guard_init(&gx, 120u);
    int16_t max_tw_low = 0;
    const double w100 = 2.0 * 3.14159265358979323846 * 100.0 / 48000.0;
    for (int n = 0; n < 9600; ++n) {
        int32_t x = (int32_t)llround(16384.0 * sin(w100 * n));
        int16_t wl = 0, wr = 0, yl = 0, yr = 0;
        enuma_audio_guard_process_frame(&gx, x, x, -12 * 256, &wl, &wr, &yl, &yr);
        if (n >= 4800 && abs(yl) > max_tw_low) max_tw_low = (int16_t)abs(yl);
    }
    assert(max_tw_low < 82); /* < 0.5% (-46 dB) leakage into tweeter @ 100 Hz */

    enuma_audio_guard_set_hpf(&gx, 200u);
    for (int n = 0; n < 512; ++n) {
        int16_t wl = 0, wr = 0, yl = 0, yr = 0;
        int32_t x = (n & 1) ? 32767 : -32768;
        enuma_audio_guard_process_frame(&gx, x, -32768, 0, &wl, &wr, &yl, &yr);
    }
    enuma_audio_guard_init(NULL, 120u);
    enuma_audio_guard_reset(NULL);
    enuma_audio_guard_set_hpf(NULL, 200u);

    printf("PASS: test_wave2a_audio_guard_and_q30_crossover\n");
}

static void test_audio_spin_octa_rotation(void)
{
    static const uint32_t kOr[4] = {1u, 2u, 3u, 4u};
    static const uint32_t kMask[4] = {0x95u, 0x6Au, 0x0Fu, 0xF0u};

    /* 1. 4-way masks & 2-tweeter / 2-woofer balance. */
    for (int i = 0; i < 4; ++i) {
        uint32_t m = enuma_audio_spin_right_mask(kOr[i], 1u);
        assert(m == kMask[i]);
        assert(__builtin_popcount(m) == 4);
        assert(__builtin_popcount(m & ENUMA_AUDIO_SPIN_TWEETER_MASK) == 2);
        assert(__builtin_popcount(m & ENUMA_AUDIO_SPIN_WOOFER_MASK) == 2);
    }
    assert((enuma_audio_spin_right_mask(1u, 1u) ^ enuma_audio_spin_right_mask(2u, 1u)) == 0xFFu);
    assert((enuma_audio_spin_right_mask(3u, 1u) ^ enuma_audio_spin_right_mask(4u, 1u)) == 0xFFu);

    /* 2. Latch on ambiguous / face-up / face-down / invalid. */
    struct enuma_audio_spin_state st;
    enuma_audio_spin_init(&st, 1u);
    enuma_audio_spin_update_orient(&st, 3u);
    assert(st.eff_orient == 3u && st.right_mask == 0x0Fu);
    uint32_t sw_before = st.switches;
    enuma_audio_spin_update_orient(&st, 5u);
    enuma_audio_spin_update_orient(&st, 6u);
    enuma_audio_spin_update_orient(&st, 0u);
    enuma_audio_spin_update_orient(&st, 99u);
    assert(st.eff_orient == 3u && st.right_mask == 0x0Fu && st.switches == sw_before);

    /* 3. Tweeter/woofer isolation + exact bit mapping across all 4 orientations. */
    for (int i = 0; i < 4; ++i) {
        enuma_audio_spin_init(&st, 1u);
        enuma_audio_spin_update_orient(&st, kOr[i]);
        st.xfade_rem = 0u;
        int16_t out8[8] = {0};
        enuma_audio_spin_pack_tdm8(&st, 1000, -2000, 3000, -4000, out8);
        for (uint32_t s = 0u; s < 8u; ++s) {
            int is_tw = ((ENUMA_AUDIO_SPIN_TWEETER_MASK >> s) & 1u) != 0u;
            int is_r = ((kMask[i] >> s) & 1u) != 0u;
            int16_t expect = is_tw ? (is_r ? -4000 : 3000) : (is_r ? -2000 : 1000);
            assert(out8[s] == expect);
        }
    }

    /* 4. Mode 0 (legacy locked 0xF0) and Mode 2 (swap 1<->2 only). */
    assert(enuma_audio_spin_right_mask(1u, 0u) == 0xF0u);
    assert(enuma_audio_spin_right_mask(3u, 0u) == 0xF0u);
    assert(enuma_audio_spin_right_mask(1u, 2u) == 0x6Au);
    assert(enuma_audio_spin_right_mask(2u, 2u) == 0x95u);
    assert(enuma_audio_spin_right_mask(3u, 2u) == 0x0Fu);
    assert(enuma_audio_spin_right_mask(4u, 2u) == 0xF0u);

    /* 5. 480-frame crossfade convergence at INT16_MIN/MAX + mid-fade re-switch. */
    enuma_audio_spin_init(&st, 1u);
    enuma_audio_spin_update_orient(&st, 4u);
    st.xfade_rem = 0u;
    enuma_audio_spin_update_orient(&st, 3u); /* 0xF0 -> 0x0F */
    assert(st.xfade_rem == ENUMA_AUDIO_SPIN_XFADE_FRAMES);
    int16_t out8[8] = {0};
    for (uint32_t f = 0u; f < 100u; ++f) {
        enuma_audio_spin_pack_tdm8(&st, INT16_MAX, INT16_MIN, INT16_MIN, INT16_MAX, out8);
    }
    enuma_audio_spin_update_orient(&st, 1u); /* Mid-fade re-switch to 0x95 */
    for (uint32_t f = 0u; f < ENUMA_AUDIO_SPIN_XFADE_FRAMES; ++f) {
        enuma_audio_spin_pack_tdm8(&st, INT16_MAX, INT16_MIN, INT16_MIN, INT16_MAX, out8);
    }
    assert(st.xfade_rem == 0u && st.right_mask == 0x95u);
    enuma_audio_spin_pack_tdm8(&st, 1000, -2000, 3000, -4000, out8);
    assert(out8[0] == -4000 && out8[1] == 3000 && out8[2] == -2000 && out8[3] == 1000);
    assert(out8[4] == -4000 && out8[5] == 3000 && out8[6] == 1000 && out8[7] == -2000);

    printf("PASS: test_audio_spin_octa_rotation\n");
}

struct unmap_mock_ctx {
    uint32_t last_token;
    uint32_t last_opcode;
    int emit_wrong_token_first;
    int emitted;
    int fail_unmap;
    uint8_t pending_rsp[64];
    size_t pending_len;
};

static int unmap_mock_send(void *vctx, const uint8_t *pkt, size_t len)
{
    struct unmap_mock_ctx *m = (struct unmap_mock_ctx *)vctx;
    struct apr_pkt_hdr hdr;
    assert(apr_decode_header(pkt, len, &hdr) == LPASS_OK);
    m->last_token = hdr.token;
    m->last_opcode = hdr.opcode;
    m->emitted = 0;
    if (m->fail_unmap) {
        m->pending_len = 0u;
        return LPASS_OK;
    }
    /* Build APR_BASIC_RSP_RESULT with status=0 and cmd=hdr.opcode */
    uint32_t rsp_tok = hdr.token;
    memset(m->pending_rsp, 0, sizeof(m->pending_rsp));
    put_le16(&m->pending_rsp[0], 0x0150u); /* ver=0, hdr_words=5, msg_type=1 */
    put_le16(&m->pending_rsp[2], 28u);
    put_le32(&m->pending_rsp[12], rsp_tok);
    put_le32(&m->pending_rsp[16], APR_BASIC_RSP_RESULT);
    put_le32(&m->pending_rsp[20], hdr.opcode);
    put_le32(&m->pending_rsp[24], 0u); /* status OK */
    m->pending_len = 28u;
    return LPASS_OK;
}

static int unmap_mock_recv(void *vctx, uint8_t *buf, size_t cap, size_t *out_len)
{
    struct unmap_mock_ctx *m = (struct unmap_mock_ctx *)vctx;
    if (m->pending_len == 0u || m->emitted || cap < m->pending_len) {
        return LPASS_ERR_NOENT;
    }
    if (m->emit_wrong_token_first) {
        m->emit_wrong_token_first = 0;
        memcpy(buf, m->pending_rsp, m->pending_len);
        put_le32(&buf[12], m->last_token + 99u); /* wrong token */
        *out_len = m->pending_len;
        return LPASS_OK;
    }
    memcpy(buf, m->pending_rsp, m->pending_len);
    *out_len = m->pending_len;
    m->emitted = 1;
    return LPASS_OK;
}

static void unmap_mock_delay(void *vctx, unsigned us)
{
    (void)vctx;
    (void)us;
}

static void test_tx_unmap_ack_and_token(void)
{
    struct unmap_mock_ctx m;
    memset(&m, 0, sizeof(m));
    struct sm8250_lpass_transport_ops ops = {
        .ctx = &m,
        .pil_boot_adsp = 0,
        .glink_open = 0,
        .send_apr = unmap_mock_send,
        .recv_apr = unmap_mock_recv,
        .ring_ipcc = 0,
        .delay_us = unmap_mock_delay,
    };
    struct sm8250_lpass_audio lpass;
    memset(&lpass, 0, sizeof(lpass));
    lpass.ops = &ops;
    lpass.state = LPASS_STATE_APR_READY;
    lpass.next_token = 10u;
    lpass.tx_asm_session_id = 2u;
    lpass.tx_mem_map_handle = 0xDEADBEEFu;

    /* 1. Timeout/missing ACK must fail and preserve tx_mem_map_handle */
    m.fail_unmap = 1;
    assert(sm8250_lpass_audio_unmap_tx_buffer(&lpass) != LPASS_OK);
    assert(lpass.tx_mem_map_handle == 0xDEADBEEFu);

    /* 2. Wrong token ignored; matching token clears tx_mem_map_handle */
    m.fail_unmap = 0;
    m.emit_wrong_token_first = 1;
    assert(sm8250_lpass_audio_unmap_tx_buffer(&lpass) == LPASS_OK);
    assert(lpass.tx_mem_map_handle == 0u);
    assert(m.last_opcode == ASM_CMD_SHARED_MEM_UNMAP_REGIONS);

    printf("PASS: test_tx_unmap_ack_and_token\n");
}

struct fault_amp_bus_ctx {
    uint32_t regs[ENUMA_CS35L41_COUNT][16];
    uint32_t last_reg[ENUMA_CS35L41_COUNT];
    uint8_t fail_pup_idx;
    uint8_t fail_mute_idx;
    uint8_t fail_pdn_read_idx;
    unsigned pdn_writes[ENUMA_CS35L41_COUNT];
    unsigned mute_writes[ENUMA_CS35L41_COUNT];
};

static int fault_amp_slot(uint32_t reg)
{
    switch (reg) {
        case CS35L41_REG_PWR_CTRL1: return 0;
        case CS35L41_REG_PWR_CTRL2: return 1;
        case CS35L41_REG_IRQ1_STATUS1: return 2;
        case CS35L41_REG_TEST_KEY_CTL: return 3;
        case CS35L41_REG_PUP_PATCH: return 4;
        case CS35L41_REG_AMP_DIG_VOL_CTRL: return 5;
        default: return 6;
    }
}

static unsigned fault_amp_index(uint8_t bus_id, uint8_t addr7)
{
    for (unsigned i = 0; i < ENUMA_CS35L41_COUNT; ++i) {
        if (enuma_cs35l41_board_table[i].bus_id == bus_id &&
            enuma_cs35l41_board_table[i].i2c_addr == addr7) {
            return i;
        }
    }
    return 0;
}

static int fault_amp_i2c_write(void *ctx, uint8_t bus_id, uint8_t addr7,
                               const uint8_t *buf, size_t len, int stop_stretch)
{
    (void)stop_stretch;
    struct fault_amp_bus_ctx *c = (struct fault_amp_bus_ctx *)ctx;
    if (len < 4u) return -1;
    unsigned idx = fault_amp_index(bus_id, addr7);
    uint32_t reg = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
                   ((uint32_t)buf[2] << 8) | buf[3];
    c->last_reg[idx] = reg;
    if (len == 4u) return 0; /* register address phase before i2c_read */
    if (len < 8u) return -1;
    uint32_t val = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) |
                   ((uint32_t)buf[6] << 8) | buf[7];
    if (reg == CS35L41_REG_PWR_CTRL1 && (val & CS35L41_GLOBAL_EN_MASK) == 0u) {
        c->pdn_writes[idx]++;
    }
    if (reg == CS35L41_REG_AMP_DIG_VOL_CTRL && idx == c->fail_mute_idx) {
        return -1;
    }
    if (reg == CS35L41_REG_AMP_DIG_VOL_CTRL) {
        c->mute_writes[idx]++;
    }
    c->regs[idx][fault_amp_slot(reg)] = val;
    return 0;
}

static int fault_amp_i2c_read(void *ctx, uint8_t bus_id, uint8_t addr7,
                              uint8_t *rx, size_t rx_len)
{
    struct fault_amp_bus_ctx *c = (struct fault_amp_bus_ctx *)ctx;
    if (rx_len < 4u) return -1;
    unsigned idx = fault_amp_index(bus_id, addr7);
    uint32_t reg = c->last_reg[idx];
    if (reg == CS35L41_REG_PWR_CTRL1 && idx == c->fail_pdn_read_idx) {
        return -1;
    }
    uint32_t v = c->regs[idx][fault_amp_slot(reg)];
    if (reg == CS35L41_REG_IRQ1_STATUS1) {
        if (idx == c->fail_pup_idx) {
            v = 0u; /* force PUP_DONE timeout */
        } else {
            v = CS35L41_IRQ1_PUP_DONE | CS35L41_IRQ1_PDN_DONE;
        }
    }
    rx[0] = (uint8_t)(v >> 24);
    rx[1] = (uint8_t)(v >> 16);
    rx[2] = (uint8_t)(v >> 8);
    rx[3] = (uint8_t)v;
    return 0;
}

static void test_cs35l41_rollback_and_continue_on_error(void)
{
    struct fault_amp_bus_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.fail_pup_idx = 3u;
    ctx.fail_mute_idx = 0xFFu;
    ctx.fail_pdn_read_idx = 0xFFu;

    struct cs35l41_bus_ops ops = {
        .ctx = &ctx,
        .i2c_write = fault_amp_i2c_write,
        .i2c_read = fault_amp_i2c_read,
        .gpio_set_output = 0,
        .delay_us = 0,
    };
    struct cs35l41_amp amps[ENUMA_CS35L41_COUNT];
    for (unsigned i = 0; i < ENUMA_CS35L41_COUNT; ++i) {
        cs35l41_init_defaults(&amps[i], &enuma_cs35l41_board_table[i], &ops);
        amps[i].probed = 1u;
    }

    /* 1. PUP_DONE timeout on amp 3 rolls back amp 3 and reverse-powers down amps 0..2 */
    assert(cs35l41_array_set_power(amps, 1) == CS35L41_ERR_TIMEOUT);
    for (unsigned i = 0; i < ENUMA_CS35L41_COUNT; ++i) {
        assert(amps[i].powered == 0u);
        assert((ctx.regs[i][0] & CS35L41_GLOBAL_EN_MASK) == 0u);
        assert((ctx.regs[i][1] & CS35L41_AMP_EN_MASK) == 0u);
    }

    /* 2. Power up all 8 cleanly, then inject PWR_CTRL1 read error on amp 2 during shutdown */
    ctx.fail_pup_idx = 0xFFu;
    assert(cs35l41_array_set_power(amps, 1) == CS35L41_OK);
    memset(ctx.pdn_writes, 0, sizeof(ctx.pdn_writes));
    ctx.fail_pdn_read_idx = 2u;
    assert(cs35l41_array_set_power(amps, 0) != CS35L41_OK);
    for (unsigned i = 0; i < ENUMA_CS35L41_COUNT; ++i) {
        assert(amps[i].powered == 0u);
        if (i != 2u) {
            assert(ctx.pdn_writes[i] >= 1u);
        }
    }

    /* 3. Mute continue-on-error: amp 1 fails, amps 0 & 2..7 still get muted */
    memset(ctx.mute_writes, 0, sizeof(ctx.mute_writes));
    ctx.fail_mute_idx = 1u;
    assert(cs35l41_array_set_mute(amps, 1) != CS35L41_OK);
    for (unsigned i = 0; i < ENUMA_CS35L41_COUNT; ++i) {
        if (i == 1u) continue;
        assert(ctx.mute_writes[i] == 1u);
    }

    printf("PASS: test_cs35l41_rollback_and_continue_on_error\n");
}

static void test_audio_lowlat_fsm(void)
{
    struct enuma_audio_lowlat_state st;
    enuma_audio_lowlat_init(&st);
    assert(st.target_periods == ENUMA_AUDIO_LL_TARGET_NORMAL);

    /* Sustained GPU busy < holdoff stays at 4 periods. */
    for (uint32_t i = 0u; i < ENUMA_AUDIO_LL_HOLDOFF_PERIODS - 1u; ++i) {
        assert(enuma_audio_lowlat_step(&st, 300u, 0) == ENUMA_AUDIO_LL_TARGET_NORMAL);
    }
    /* Reaching holdoff enters low-latency (2 periods). */
    assert(enuma_audio_lowlat_step(&st, 300u, 0) == ENUMA_AUDIO_LL_TARGET_LOWLAT);

    /* Two underruns inside jitter window back off to 3 periods. */
    assert(enuma_audio_lowlat_step(&st, 300u, 1) == ENUMA_AUDIO_LL_TARGET_LOWLAT);
    assert(enuma_audio_lowlat_step(&st, 300u, 1) == ENUMA_AUDIO_LL_TARGET_BACKOFF);

    /* 15s clean periods recover back to 2 periods. */
    for (uint32_t i = 0u; i < ENUMA_AUDIO_LL_JITTER_RECOVER; ++i) {
        (void)enuma_audio_lowlat_step(&st, 300u, 0);
    }
    assert(st.target_periods == ENUMA_AUDIO_LL_TARGET_LOWLAT);

    /* Idle GPU for holdoff returns to normal 4 periods. */
    for (uint32_t i = 0u; i < ENUMA_AUDIO_LL_HOLDOFF_PERIODS; ++i) {
        (void)enuma_audio_lowlat_step(&st, 0u, 0);
    }
    assert(st.target_periods == ENUMA_AUDIO_LL_TARGET_NORMAL);
    printf("PASS: test_audio_lowlat_fsm\n");
}

int main(void)
{
    test_cs35l41_octa_probe_and_config();
    test_cs35l41_error_paths();
    test_cs35l41_rollback_and_continue_on_error();
    test_smem_and_glink_ring();
    test_glink_smem_fixes();
    test_pil_elf_planner();
    test_pil_elf_bss_past_eof_fix();
    test_lpass_apr_q6afe_q6asm_and_tone();
    test_tlmm_and_pas_smc();
    test_hwlock_qmp_and_smp2p();
    test_stereo_to_tdm8_and_pcm_stream();
    test_bolero_tx_macro_dmic4();
    test_lpass_tx_capture_open_read_v3();
    test_wave19_adsp_audio_fixes();
    test_linux618_audio_equivalence();
    test_target3_audio_hal_and_uc_regression();
    test_stage_a_volume_limiter_and_cs35l41_headroom();
    test_wave2a_audio_guard_and_q30_crossover();
    test_audio_spin_octa_rotation();
    test_tx_unmap_ack_and_token();
    test_audio_lowlat_fsm();
    printf("ALL ENUMA AUDIO HOST TESTS PASSED\n");
    return 0;
}
