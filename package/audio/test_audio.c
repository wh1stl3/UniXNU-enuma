// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for enuma CS35L41 octa-amp driver and SM8250 SMEM/GLINK/PIL/APR/Q6AFE/Q6ASM layer.
#include "Cs35l41Amp.h"
#include "Sm8250LpassAudio.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOCK_REG_SLOTS 40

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
        mock_chip_wr(c, reg, val);
        if (reg == CS35L41_REG_SFT_RESET && val == CS35L41_SFT_RESET_VAL) {
            mock_chip_wr(c, CS35L41_REG_IRQ1_STATUS4, CS35L41_OTP_BOOT_DONE_BIT);
            mock_chip_wr(c, CS35L41_REG_IRQ1_MASK1, 0xFFFFFFFFu);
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
        assert((mock_chip_rd(c, CS35L41_REG_BSTCVRT_PEAK_CUR) & 0x3Fu) == 0x30u);
        assert((mock_chip_rd(c, CS35L41_REG_GLOBAL_CLK_CTRL) & CS35L41_GLOBAL_FS_MASK) == 0x0Cu);
        assert(((mock_chip_rd(c, CS35L41_REG_PLL_CLK_CTRL) >> 3) & 0x3Fu) == CS35L41_PLL_REFCLK_12P288MHZ);
        assert((mock_chip_rd(c, CS35L41_REG_DTEMP_WARN_THLD) & 0x7u) == 3u);
        assert((mock_chip_rd(c, CS35L41_REG_IRQ1_MASK1) & CS35L41_IRQ1_FAULT_MASK) == 0u);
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

    // Volume + Mute + Power + IRQ read/clear
    assert(cs35l41_array_set_volume_db_q8(amps, 0) == CS35L41_OK);
    assert(cs35l41_array_set_mute(amps, 0) == CS35L41_OK);
    assert(cs35l41_array_set_power(amps, 1) == CS35L41_OK);
    uint32_t irq_sts = 0xFFu;
    assert(cs35l41_read_irq_status(&amps[0], &irq_sts) == CS35L41_OK);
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
    put_le32(&smem[12], 32u + 16u + 128u + 16u + 128u);
    // Item 479 at offset 32 (canary=0xA5A5, total_sz=128, pad_data=8, pad_hdr=4 -> data_sz=116, off=52)
    put_le16(&smem[32 + 0], SMEM_ENTRY_CANARY);
    put_le16(&smem[32 + 2], SMEM_ITEM_GLINK_TX_FIFO);
    put_le32(&smem[32 + 4], 128u);
    put_le16(&smem[32 + 8], 8u);
    put_le16(&smem[32 + 10], 4u);
    // Item 480 at offset 32 + 144 = 176 (canary=0xA5A5, size 128)
    put_le16(&smem[176 + 0], SMEM_ENTRY_CANARY);
    put_le16(&smem[176 + 2], SMEM_ITEM_GLINK_RX_FIFO);
    put_le32(&smem[176 + 4], 128u);

    uint32_t part_off = 0, part_sz = 0, item_off = 0, item_sz = 0;
    assert(sm8250_smem_find_partition(smem, 0x4000u, SMEM_HOST_APPS, SMEM_HOST_ADSP,
                                      &part_off, &part_sz) == LPASS_OK);
    assert(part_off == 0u && part_sz == 0x2000u);
    assert(sm8250_smem_find_item(smem + part_off, part_sz, SMEM_ITEM_GLINK_TX_FIFO,
                                 &item_off, &item_sz) == LPASS_OK);
    assert(item_off == 52u && item_sz == 116u);
    assert(sm8250_smem_find_item(smem + part_off, part_sz, SMEM_ITEM_GLINK_RX_FIFO,
                                 &item_off, &item_sz) == LPASS_OK);
    assert(item_off == 192u && item_sz == 128u);
    // Allocate new item 478 (GLINK_XPRT_DESC, 16B) at free_uncached=320
    assert(sm8250_smem_alloc_item(smem + part_off, part_sz, SMEM_ITEM_GLINK_XPRT_DESC,
                                  16u, &item_off, &item_sz) == LPASS_OK);
    assert(item_off == 336u && item_sz == 16u);
    assert(sm8250_smem_find_item(smem + part_off, part_sz, SMEM_ITEM_GLINK_XPRT_DESC,
                                 &item_off, &item_sz) == LPASS_OK);
    assert(item_off == 336u && item_sz == 16u);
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
    assert(cmd == GLINK_CMD_OPEN_ACK && rx_ring.channel_open == 1u && rx_ring.remote_cid == 7u);
    assert(rx_desc[2] == GLINK_HDR_SIZE * 2u); // rx_tail updated in shared desc

    // Wrap-around TX_DATA -> RX_DATA loopback
    tx_ring.channel_open = 1u;
    tx_ring.remote_intent_id = 1u;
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
    uint32_t last_opcodes[16];
    size_t tx_count;
};

static int mock_pil_boot(void *ctx) { ((struct mock_lpass_bus *)ctx)->pil_calls++; return 0; }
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
    assert(b->tx_count < 16u);
    b->last_opcodes[b->tx_count++] = hdr.opcode;
    return 0;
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
    struct sm8250_lpass_transport_ops ops = {
        &mb, mock_pil_boot, mock_glink_open, mock_send_apr, NULL, mock_ring_ipcc, NULL
    };

    struct sm8250_lpass_audio audio;
    sm8250_lpass_audio_init(&audio, &ops);
    assert(sm8250_lpass_audio_start_tdm(&audio, &audio.tdm) == LPASS_ERR_STATE);
    assert(sm8250_lpass_audio_bringup(&audio) == LPASS_OK);
    assert(sm8250_lpass_audio_start_tdm(&audio, &audio.tdm) == LPASS_OK);

    // Map PCM buffer & simulate ASM_CMDRSP_SHARED_MEM_MAP_REGIONS
    assert(sm8250_lpass_audio_map_pcm_buffer(&audio, 0x90000000ULL, 15360u) == LPASS_OK);
    uint8_t rsp_pkt[64];
    size_t rsp_len = 0;
    uint8_t map_handle_payload[4];
    put_le32(map_handle_payload, 0xCAFE0001u);
    struct apr_pkt_hdr rsp_hdr = {
        apr_make_hdr_field(APR_MSG_TYPE_CMD_RSP, APR_HDR_SIZE), 0,
        APR_SVC_ADSP_ASM, APR_DOMAIN_ADSP, 0, APR_SVC_ADSP_ASM, APR_DOMAIN_APPS, 0,
        1u, ASM_CMDRSP_SHARED_MEM_MAP_REGIONS
    };
    assert(apr_encode_packet(rsp_pkt, sizeof(rsp_pkt), &rsp_hdr,
                             map_handle_payload, 4u, &rsp_len) == LPASS_OK);
    assert(sm8250_lpass_audio_handle_apr_rx(&audio, rsp_pkt, rsp_len) == LPASS_OK);
    assert(audio.mem_map_handle == 0xCAFE0001u);

    // Verify Q6AFE TDM payload byte offsets (invert_sync=1 at +54, data_delay=1 at +56)
    uint8_t chk_pkt[128];
    size_t chk_len = 0;
    assert(q6afe_build_tdm_set_param(chk_pkt, sizeof(chk_pkt), 1u, &audio.tdm, &chk_len) == LPASS_OK);
    assert(chk_len == APR_HDR_SIZE + 64u);
    assert(chk_pkt[APR_HDR_SIZE + 2] == 48u); // payload_size u16 at [2..3]
    assert(chk_pkt[APR_HDR_SIZE + 54] == 1u); // invert_sync = 1
    assert(chk_pkt[APR_HDR_SIZE + 56] == 1u); // data_delay = 1

    // Verify Q6ASM MEM_MAP pool_id=3 and WRITE_V2 flags at offset 28
    assert(q6asm_build_mem_map_regions(chk_pkt, sizeof(chk_pkt), 2u, 1u, 0x90000000ULL, 16384u, &chk_len) == LPASS_OK);
    assert(chk_len == APR_HDR_SIZE + 24u);
    assert(chk_pkt[APR_HDR_SIZE + 0] == ADSP_MEMORY_MAP_SHMEM8_4K_POOL);
    assert(q6asm_build_write_v2(chk_pkt, sizeof(chk_pkt), 3u, 1u, 1u, 0xCAFE0001u, 0x90000000ULL, 15360u, 0x5Au, &chk_len) == LPASS_OK);
    assert(chk_pkt[APR_HDR_SIZE + 28] == 0x5Au);

    assert(sm8250_lpass_audio_open_and_run_pcm(&audio, 48000u, 8u, 16u) == LPASS_OK);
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
    assert(((sck_cfg >> 2) & 0xFu) == 1u);
    assert(((sck_cfg >> 6) & 0x7u) == 3u);
    assert((sck_cfg & (1u << 9)) != 0u);
    assert(sm8250_tlmm_config_tert_tdm_tiles(tlmm_west, tlmm_south, NULL, 0) == LPASS_OK);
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

int main(void)
{
    test_cs35l41_octa_probe_and_config();
    test_cs35l41_error_paths();
    test_smem_and_glink_ring();
    test_pil_elf_planner();
    test_lpass_apr_q6afe_q6asm_and_tone();
    test_tlmm_and_pas_smc();
    printf("ALL ENUMA AUDIO HOST TESTS PASSED\n");
    return 0;
}
