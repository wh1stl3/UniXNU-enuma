// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC Bolero TX Macro (0x03220000) + LPI TLMM (0x033C0000) 4-mic DMIC0..3 implementation.
#include "BoleroTxMacro.h"
#include <string.h>

static int sample_rate_to_pcm_code(uint32_t sample_rate, uint32_t *out_code)
{
    if (!out_code) return BOLERO_ERR_PARAM;
    switch (sample_rate) {
    case 8000u:   *out_code = 0u; return BOLERO_OK;
    case 16000u:  *out_code = 1u; return BOLERO_OK;
    case 32000u:  *out_code = 2u; return BOLERO_OK;
    case 44100u:  *out_code = 3u; return BOLERO_OK;
    case 48000u:  *out_code = 4u; return BOLERO_OK;
    case 96000u:  *out_code = 5u; return BOLERO_OK;
    case 192000u: *out_code = 6u; return BOLERO_OK;
    default:      return BOLERO_ERR_PARAM;
    }
}

static uint32_t dmic_clk_to_div_code(uint32_t dmic_clk_hz)
{
    // Bolero TX MCLK is 9.6 MHz; divider encoding matches lpass-tx-macro.c:
    //   0 = /2 (4.8 MHz), 1 = /3 (3.2 MHz), 2 = /4 (2.4 MHz), 3 = /6 (1.6 MHz),
    //   4 = /8 (1.2 MHz), 5 = /16 (600 kHz).
    if (dmic_clk_hz >= 4800000u) return 0u;
    if (dmic_clk_hz >= 3200000u) return 1u;
    if (dmic_clk_hz >= 2400000u) return 2u;
    if (dmic_clk_hz >= 1600000u) return 3u;
    if (dmic_clk_hz >= 1200000u) return 4u;
    return 5u;
}

static void lpi_config_pin(const struct bolero_tx_io *lpi_io, uint32_t gpio,
                           uint32_t func, uint32_t pull, uint32_t drv,
                           int oe, int out_high)
{
    uint32_t base = gpio * SM8250_LPI_TLMM_GPIO_STRIDE;
    if (oe) {
        lpi_io->wr32(lpi_io->ctx, base + SM8250_LPI_TLMM_VALUE_OFF,
                     out_high ? (1u << 1) : 0u);
    }
    uint32_t cfg = (pull & 0x3u) |
                   ((func & 0xFu) << 2) |
                   ((drv & 0x7u) << 6) |
                   (oe ? (1u << 9) : 0u);
    lpi_io->wr32(lpi_io->ctx, base + SM8250_LPI_TLMM_CFG_OFF, cfg);
}

int bolero_lpi_tlmm_config_dmic03(const struct bolero_tx_io *lpi_io, int active)
{
    if (!lpi_io || !lpi_io->wr32) {
        return BOLERO_ERR_PARAM;
    }
    if (active) {
        // From fdt-live.dts:
        //   dmic01_clk_active  (gpio6): func1, 8mA, bias-disable, output-high
        //   dmic01_data_active (gpio7): func1, 8mA, bias-disable, input-enable
        //   dmic23_clk_active  (gpio8): func1, 8mA, bias-disable, output-high
        //   dmic23_data_active (gpio9): func1, 8mA, bias-disable, input-enable
        lpi_config_pin(lpi_io, ENUMA_LPI_GPIO_DMIC01_CLK,  ENUMA_LPI_DMIC_FUNC,
                       LPI_GPIO_PULL_NONE, LPI_GPIO_DRV_8MA, 1, 1);
        lpi_config_pin(lpi_io, ENUMA_LPI_GPIO_DMIC01_DATA, ENUMA_LPI_DMIC_FUNC,
                       LPI_GPIO_PULL_NONE, LPI_GPIO_DRV_8MA, 0, 0);
        lpi_config_pin(lpi_io, ENUMA_LPI_GPIO_DMIC23_CLK,  ENUMA_LPI_DMIC_FUNC,
                       LPI_GPIO_PULL_NONE, LPI_GPIO_DRV_8MA, 1, 1);
        lpi_config_pin(lpi_io, ENUMA_LPI_GPIO_DMIC23_DATA, ENUMA_LPI_DMIC_FUNC,
                       LPI_GPIO_PULL_NONE, LPI_GPIO_DRV_8MA, 0, 0);
    } else {
        // From fdt-live.dts sleep states:
        //   clk  (gpio6,8): func1, 2mA, bias-disable, output-low
        //   data (gpio7,9): func1, 2mA, pull-down, input-enable
        lpi_config_pin(lpi_io, ENUMA_LPI_GPIO_DMIC01_CLK,  ENUMA_LPI_DMIC_FUNC,
                       LPI_GPIO_PULL_NONE, LPI_GPIO_DRV_2MA, 1, 0);
        lpi_config_pin(lpi_io, ENUMA_LPI_GPIO_DMIC01_DATA, ENUMA_LPI_DMIC_FUNC,
                       LPI_GPIO_PULL_DOWN, LPI_GPIO_DRV_2MA, 0, 0);
        lpi_config_pin(lpi_io, ENUMA_LPI_GPIO_DMIC23_CLK,  ENUMA_LPI_DMIC_FUNC,
                       LPI_GPIO_PULL_NONE, LPI_GPIO_DRV_2MA, 1, 0);
        lpi_config_pin(lpi_io, ENUMA_LPI_GPIO_DMIC23_DATA, ENUMA_LPI_DMIC_FUNC,
                       LPI_GPIO_PULL_DOWN, LPI_GPIO_DRV_2MA, 0, 0);
    }
    return BOLERO_OK;
}

int bolero_tx_macro_init(struct bolero_tx_macro *ctx,
                         const struct bolero_tx_io *tx_io,
                         const struct bolero_tx_io *lpi_io)
{
    if (!ctx || !tx_io || !tx_io->rd32 || !tx_io->wr32) {
        return BOLERO_ERR_PARAM;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->tx_io = *tx_io;
    if (lpi_io) {
        ctx->lpi_io = *lpi_io;
    }
    ctx->sample_rate = 48000u;
    ctx->dmic_clk_hz = BOLERO_TX_DMIC_CLK_DEFAULT_HZ;
    ctx->mic_mask = 0x0Fu;
    for (uint8_t i = 0u; i < BOLERO_TX_MAX_DECIMATORS; ++i) {
        ctx->gain_db[i] = 0;
        ctx->muted[i] = 1u;
    }
    return BOLERO_OK;
}

int bolero_tx_macro_configure_dmic4(struct bolero_tx_macro *ctx,
                                    uint32_t sample_rate,
                                    uint32_t dmic_clk_hz,
                                    uint8_t mic_mask)
{
    if (!ctx || !ctx->tx_io.rd32 || !ctx->tx_io.wr32) {
        return BOLERO_ERR_PARAM;
    }
    if ((mic_mask & 0x0Fu) == 0u || (mic_mask & ~0x0Fu) != 0u) {
        return BOLERO_ERR_PARAM;
    }
    uint32_t pcm_code = 0u;
    int rc = sample_rate_to_pcm_code(sample_rate, &pcm_code);
    if (rc != BOLERO_OK) {
        return rc;
    }
    if (dmic_clk_hz == 0u) {
        dmic_clk_hz = BOLERO_TX_DMIC_CLK_DEFAULT_HZ;
    }

    ctx->sample_rate = sample_rate;
    ctx->dmic_clk_hz = dmic_clk_hz;
    ctx->mic_mask = mic_mask;

    // 1. Enable Bolero TX macro core MCLK and FS counter.
    uint32_t mclk = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_CLK_RST_CTRL_MCLK_CONTROL);
    ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_CLK_RST_CTRL_MCLK_CONTROL,
                    mclk | CDC_TX_MCLK_EN | CDC_TX_MCLK2_EN);
    uint32_t fs_cnt = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_CLK_RST_CTRL_FS_CNT_CONTROL);
    ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_CLK_RST_CTRL_FS_CNT_CONTROL,
                    fs_cnt | CDC_TX_FS_CNT_EN);

    // 2. Program DMIC clock divider for DMIC0/1 and DMIC2/3 (clock enabled on start).
    uint32_t div_bits = (dmic_clk_to_div_code(dmic_clk_hz) << CDC_TX_DMIC_CTL_CLK_DIV_SHIFT) &
                        CDC_TX_DMIC_CTL_CLK_DIV_MASK;
    if ((mic_mask & 0x03u) != 0u) {
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC0_CTL, div_bits);
    }
    if ((mic_mask & 0x0Cu) != 0u) {
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC1_CTL, div_bits);
    }

    // 3. Route DEC0..3 -> DMIC0..3 (DMIC mode, CFG1=0) and configure decimators.
    for (uint8_t d = 0u; d < BOLERO_TX_MAX_DECIMATORS; ++d) {
        if ((mic_mask & (uint8_t)(1u << d)) == 0u) {
            continue;
        }
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_INP_MUX_ADC_MUX_CFG0(d), (uint32_t)d);
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_INP_MUX_ADC_MUX_CFG1(d), 0u); // 0 = DMIC
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_PATH_CFG0(d),
                        CDC_TX_PATH_CFG0_ADC_DMIC_SEL | CDC_TX_PATH_CFG0_HPF_CUT_DEFAULT);
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_VOL_CTL(d),
                        (uint32_t)(uint8_t)ctx->gain_db[d]);
        // Program PCM rate with PGA muted until start().
        ctx->muted[d] = 1u;
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_PATH_CTL(d),
                        (pcm_code & CDC_TX_PATH_CTL_PCM_RATE_MASK) |
                        CDC_TX_PATH_CTL_PGA_MUTE);
    }

    ctx->configured = 1u;
    return BOLERO_OK;
}

int bolero_tx_macro_set_gain_db(struct bolero_tx_macro *ctx,
                                uint8_t decimator, int8_t gain_db)
{
    if (!ctx || !ctx->tx_io.wr32 || decimator >= BOLERO_TX_MAX_DECIMATORS) {
        return BOLERO_ERR_PARAM;
    }
    if (gain_db < BOLERO_TX_GAIN_MIN_DB) gain_db = BOLERO_TX_GAIN_MIN_DB;
    if (gain_db > BOLERO_TX_GAIN_MAX_DB) gain_db = BOLERO_TX_GAIN_MAX_DB;
    ctx->gain_db[decimator] = gain_db;
    ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_VOL_CTL(decimator), (uint32_t)(uint8_t)gain_db);
    return BOLERO_OK;
}

int bolero_tx_macro_set_mute(struct bolero_tx_macro *ctx,
                             uint8_t decimator, int mute)
{
    if (!ctx || !ctx->tx_io.rd32 || !ctx->tx_io.wr32 ||
        decimator >= BOLERO_TX_MAX_DECIMATORS) {
        return BOLERO_ERR_PARAM;
    }
    uint32_t ctl = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_PATH_CTL(decimator));
    if (mute) {
        ctl |= CDC_TX_PATH_CTL_PGA_MUTE;
        ctx->muted[decimator] = 1u;
    } else {
        ctl &= ~CDC_TX_PATH_CTL_PGA_MUTE;
        ctx->muted[decimator] = 0u;
    }
    ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_PATH_CTL(decimator), ctl);
    return BOLERO_OK;
}

int bolero_tx_macro_start(struct bolero_tx_macro *ctx)
{
    if (!ctx || !ctx->tx_io.rd32 || !ctx->tx_io.wr32) {
        return BOLERO_ERR_PARAM;
    }
    if (!ctx->configured) {
        return BOLERO_ERR_STATE;
    }
    if (ctx->lpi_io.wr32) {
        int rc = bolero_lpi_tlmm_config_dmic03(&ctx->lpi_io, 1);
        if (rc != BOLERO_OK) return rc;
    }

    // Enable global DMIC clock and active DMIC pair clocks.
    uint32_t dmic_cfg = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC_CFG);
    ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC_CFG,
                    dmic_cfg | CDC_TX_DMIC_CFG_CLK_EN);

    if ((ctx->mic_mask & 0x03u) != 0u) {
        uint32_t v = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC0_CTL);
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC0_CTL, v | CDC_TX_DMIC_CTL_CLK_EN);
    }
    if ((ctx->mic_mask & 0x0Cu) != 0u) {
        uint32_t v = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC1_CTL);
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC1_CTL, v | CDC_TX_DMIC_CTL_CLK_EN);
    }

    // Enable decimator clocks and unmute active channels.
    for (uint8_t d = 0u; d < BOLERO_TX_MAX_DECIMATORS; ++d) {
        if ((ctx->mic_mask & (uint8_t)(1u << d)) == 0u) {
            continue;
        }
        uint32_t ctl = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_PATH_CTL(d));
        ctl |= CDC_TX_PATH_CTL_CLK_EN;
        ctl &= ~CDC_TX_PATH_CTL_PGA_MUTE;
        ctx->muted[d] = 0u;
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_PATH_CTL(d), ctl);
    }
    if (ctx->tx_io.delay_us) {
        ctx->tx_io.delay_us(ctx->tx_io.ctx, 1000u);
    }
    ctx->active = 1u;
    return BOLERO_OK;
}

int bolero_tx_macro_stop(struct bolero_tx_macro *ctx)
{
    if (!ctx || !ctx->tx_io.rd32 || !ctx->tx_io.wr32) {
        return BOLERO_ERR_PARAM;
    }
    for (uint8_t d = 0u; d < BOLERO_TX_MAX_DECIMATORS; ++d) {
        uint32_t ctl = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_PATH_CTL(d));
        ctl |= CDC_TX_PATH_CTL_PGA_MUTE;
        ctl &= ~CDC_TX_PATH_CTL_CLK_EN;
        ctx->muted[d] = 1u;
        ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_PATH_CTL(d), ctl);
    }

    uint32_t d0 = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC0_CTL);
    ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC0_CTL, d0 & ~CDC_TX_DMIC_CTL_CLK_EN);
    uint32_t d1 = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC1_CTL);
    ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC1_CTL, d1 & ~CDC_TX_DMIC_CTL_CLK_EN);
    uint32_t dmic_cfg = ctx->tx_io.rd32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC_CFG);
    ctx->tx_io.wr32(ctx->tx_io.ctx, CDC_TX_TOP_CSR_DMIC_CFG, dmic_cfg & ~CDC_TX_DMIC_CFG_CLK_EN);

    if (ctx->lpi_io.wr32) {
        (void)bolero_lpi_tlmm_config_dmic03(&ctx->lpi_io, 0);
    }
    ctx->active = 0u;
    return BOLERO_OK;
}
