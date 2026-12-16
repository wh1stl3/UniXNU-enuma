// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC Bolero TX Macro (0x03220000) + LPI TLMM (0x033C0000) 4-mic DMIC0..3 driver for enuma.
// Hardware evidence from enuma fdt-live.dts:
//   - tx-macro@3220000 (qcom,tx-dmic-sample-rate = 0x249f00 = 2.4 MHz)
//   - va-macro@3370000 (qcom,va-dmic-sample-rate = 0x927c0 = 600 kHz, island muxsel = 0x33a0000)
//   - lpi_pinctrl@33c0000 (num-gpios = 14, stride = 0x1000, slew-reg = 0x355a000)
//   - cdc_dmic01_pinctrl (enabled): GPIO 6 (DMIC01_CLK, func1), GPIO 7 (DMIC01_DATA, func1)
//   - cdc_dmic23_pinctrl (enabled): GPIO 8 (DMIC23_CLK, func1), GPIO 9 (DMIC23_DATA, func1)
//   - cdc_dmic45_pinctrl (status = "disabled") -> enuma uses 4 DMICs (DMIC0..3)
//   - Q6AFE TX CDC DMA port: TX_CDC_DMA_TX_3 = 0xB037
#ifndef ENUMA_BOLERO_TX_MACRO_H
#define ENUMA_BOLERO_TX_MACRO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Physical bases & sizes from enuma fdt-live.dts
#define BOLERO_TX_MACRO_PHYS            0x03220000ULL
#define BOLERO_TX_MACRO_SIZE            0x00001000ULL
#define BOLERO_VA_MACRO_PHYS            0x03370000ULL
#define BOLERO_VA_MACRO_SIZE            0x00001000ULL
#define SM8250_LPI_TLMM_PHYS            0x033C0000ULL
#define SM8250_LPI_TLMM_SIZE            0x0000E000ULL
#define SM8250_LPI_TLMM_NUM_GPIOS       14u
#define SM8250_LPI_TLMM_GPIO_STRIDE     0x00001000u
#define SM8250_LPI_TLMM_CFG_OFF         0x0000u
#define SM8250_LPI_TLMM_VALUE_OFF       0x0004u

// Enuma 4-mic DMIC LPI TLMM GPIO assignments (from fdt-live.dts cdc_dmic01/23_pinctrl)
#define ENUMA_LPI_GPIO_DMIC01_CLK       6u
#define ENUMA_LPI_GPIO_DMIC01_DATA      7u
#define ENUMA_LPI_GPIO_DMIC23_CLK       8u
#define ENUMA_LPI_GPIO_DMIC23_DATA      9u
#define ENUMA_LPI_DMIC_FUNC             1u  // "func1"

// LPI TLMM pull / drive encodings (matching pinctrl-lpass-lpi.c)
#define LPI_GPIO_PULL_NONE              0u
#define LPI_GPIO_PULL_DOWN              1u
#define LPI_GPIO_PULL_KEEPER            2u
#define LPI_GPIO_PULL_UP                3u
#define LPI_GPIO_DRV_2MA                0u  // (2 / 2 - 1)
#define LPI_GPIO_DRV_8MA                3u  // (8 / 2 - 1)

// Q6AFE Bolero TX CDC DMA port ID
#define BOLERO_TX_CDC_DMA_TX_3_PORT     0xB037u

// Bolero TX Macro default DMIC clock & channel limits
#define BOLERO_TX_DMIC_CLK_DEFAULT_HZ   2400000u  // 0x249f00 from fdt-live.dts
#define BOLERO_TX_MAX_DECIMATORS        4u        // 4-mic DMIC0..3 on enuma
#define BOLERO_TX_GAIN_MIN_DB           (-84)
#define BOLERO_TX_GAIN_MAX_DB           40

// Bolero TX Macro register offsets (relative to 0x03220000, SM8250 Bolero v2.0)
#define CDC_TX_CLK_RST_CTRL_MCLK_CONTROL    0x0000u
#define CDC_TX_CLK_RST_CTRL_FS_CNT_CONTROL  0x0004u
#define CDC_TX_CLK_RST_CTRL_SWR_CONTROL     0x0008u
#define CDC_TX_TOP_CSR_TOP_CFG0             0x0080u
#define CDC_TX_TOP_CSR_DMIC_CFG             0x0084u
#define CDC_TX_TOP_CSR_DMIC0_CTL            0x0088u
#define CDC_TX_TOP_CSR_DMIC1_CTL            0x008Cu
#define CDC_TX_TOP_CSR_DMIC2_CTL            0x0090u
#define CDC_TX_TOP_CSR_DMIC3_CTL            0x0094u

#define CDC_TX_INP_MUX_ADC_MUX_CFG0(n)      (0x0100u + 0x08u * (uint32_t)(n))
#define CDC_TX_INP_MUX_ADC_MUX_CFG1(n)      (0x0104u + 0x08u * (uint32_t)(n))

#define CDC_TX_PATH_CTL(n)                  (0x0400u + 0x80u * (uint32_t)(n))
#define CDC_TX_PATH_CFG0(n)                 (0x0404u + 0x80u * (uint32_t)(n))
#define CDC_TX_VOL_CTL(n)                   (0x0408u + 0x80u * (uint32_t)(n))
#define CDC_TX_PATH_SEC7(n)                 (0x043Cu + 0x80u * (uint32_t)(n))

// Register bit definitions
#define CDC_TX_MCLK_EN                      (1u << 0)
#define CDC_TX_MCLK2_EN                     (1u << 1)
#define CDC_TX_FS_CNT_EN                    (1u << 0)
#define CDC_TX_DMIC_CFG_CLK_EN              (1u << 7)
#define CDC_TX_DMIC_CTL_CLK_EN              (1u << 0)
#define CDC_TX_DMIC_CTL_CLK_DIV_SHIFT       1u
#define CDC_TX_DMIC_CTL_CLK_DIV_MASK        0x0Eu

#define CDC_TX_PATH_CTL_PCM_RATE_MASK       0x0Fu
#define CDC_TX_PATH_CTL_CLK_EN              (1u << 4)
#define CDC_TX_PATH_CTL_PGA_MUTE            (1u << 5)
#define CDC_TX_PATH_CFG0_ADC_DMIC_SEL       (1u << 7)
#define CDC_TX_PATH_CFG0_HPF_CUT_SHIFT      4u
#define CDC_TX_PATH_CFG0_HPF_CUT_DEFAULT    (1u << 4) // 4 Hz HPF

// Error codes (aligned with Sm8250LpassAudio.h)
#define BOLERO_OK                           0
#define BOLERO_ERR_PARAM                    (-22)
#define BOLERO_ERR_STATE                    (-16)

struct bolero_tx_io {
    void *ctx;
    uint32_t (*rd32)(void *ctx, uint32_t offset);
    void (*wr32)(void *ctx, uint32_t offset, uint32_t val);
    void (*delay_us)(void *ctx, unsigned us);
};

struct bolero_tx_macro {
    struct bolero_tx_io tx_io;
    struct bolero_tx_io lpi_io;
    uint32_t sample_rate;
    uint32_t dmic_clk_hz;
    uint8_t mic_mask;                           // bit 0..3 = DMIC0..3
    int8_t gain_db[BOLERO_TX_MAX_DECIMATORS];   // -84..+40 dB
    uint8_t muted[BOLERO_TX_MAX_DECIMATORS];    // 0 or 1
    uint8_t configured;
    uint8_t active;
};

// LPI TLMM pinmux helper for enuma DMIC0..3 (GPIO 6..9)
int bolero_lpi_tlmm_config_dmic03(const struct bolero_tx_io *lpi_io, int active);

// Bolero TX macro lifecycle & controls
int bolero_tx_macro_init(struct bolero_tx_macro *ctx,
                         const struct bolero_tx_io *tx_io,
                         const struct bolero_tx_io *lpi_io);
int bolero_tx_macro_configure_dmic4(struct bolero_tx_macro *ctx,
                                    uint32_t sample_rate,
                                    uint32_t dmic_clk_hz,
                                    uint8_t mic_mask);
int bolero_tx_macro_set_gain_db(struct bolero_tx_macro *ctx,
                                uint8_t decimator, int8_t gain_db);
int bolero_tx_macro_set_mute(struct bolero_tx_macro *ctx,
                             uint8_t decimator, int mute);
int bolero_tx_macro_start(struct bolero_tx_macro *ctx);
int bolero_tx_macro_stop(struct bolero_tx_macro *ctx);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_BOLERO_TX_MACRO_H
