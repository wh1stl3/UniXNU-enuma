// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hardware constants and Qualcomm QCA6390 ("Hastings" v2.0) Bluetooth UART6,
// TLV/NVM patching, H4 framing, and QCA IBS state-machine helpers for
// Xiaomi Pad 5 Pro 5G (enuma, SM8250-AC).
//
// Verified against enuma sm8250-xiaomi-enuma.dts (bt_qca6390 & qupv3_se6_4uart):
//   - Bluetooth UART: QUPv3 Wrapper 0 SE6 (0x00998000, wrapper 0x009C0000,
//     SPI 607 / GIC INTID 639, SMMU SID 0x05A3).
//   - TLMM_NORTH (0x0F900000): GPIO 16=CTS, 17=RTS, 18=TX, 19=RX (func 1 = qup6),
//     BT_EN=21 (GPIO output), SW_CTRL=124 (GPIO input).
//   - Never touches WLAN_EN (GPIO 20) or PCIe0 GPIOs/rails.
//   - Shared QCA6390 RPMh VRM rails + BT-specific ldoa16 (3025 mV bt-vdd-asd).
#ifndef ENUMA_BT_BOARD_H
#define ENUMA_BT_BOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SM8250 GCC & QUPv3 Wrapper 0 SE6 (Bluetooth UART6) bases. */
#define ENUMA_BT_GCC_BASE                 0x00100000ULL
#define ENUMA_BT_GCC_SIZE                 0x000A0000u
#define ENUMA_BT_QUP0_BASE                0x009C0000ULL
#define ENUMA_BT_QUP0_SIZE                0x00004000u
#define ENUMA_BT_UART6_BASE               0x00998000ULL
#define ENUMA_BT_UART6_SIZE               0x00004000u
#define ENUMA_BT_UART6_SPI                607u
#define ENUMA_BT_UART6_INTID              639u
#define ENUMA_BT_QUP0_SID                 0x05A3u

/* TLMM_NORTH (0x0F900000): all Bluetooth GPIOs live in the North tile. */
#define ENUMA_BT_TLMM_NORTH_BASE          0x0F900000ULL
#define ENUMA_BT_TLMM_NORTH_SIZE          0x00100000u
#define ENUMA_BT_TLMM_GPIO_STRIDE         0x1000u

#define ENUMA_BT_GPIO_UART_CTS            16u  /* func 1 = qup6 */
#define ENUMA_BT_GPIO_UART_RTS            17u  /* func 1 = qup6 */
#define ENUMA_BT_GPIO_UART_TX             18u  /* func 1 = qup6 */
#define ENUMA_BT_GPIO_UART_RX             19u  /* func 1 = qup6 */
#define ENUMA_BT_GPIO_BT_EN               21u  /* GPIO output (never touch WLAN_EN=20) */
#define ENUMA_BT_GPIO_SW_CTRL             124u /* GPIO input (QCA6390 strap/status) */
#define ENUMA_BT_GPIO_FUNC_QUP6           1u

/* SM8250 GCC QUPv3_WRAP0 & SE6 clock registers (relative to GCC 0x00100000). */
#define ENUMA_BT_GCC_GPLL0_MODE           0x00000000u
#define ENUMA_BT_GCC_QUP0_M_AHB_CBCR      0x00017004u
#define ENUMA_BT_GCC_QUP0_S_AHB_CBCR      0x00017008u
#define ENUMA_BT_GCC_QUP0_CORE_CBCR       0x00023000u
#define ENUMA_BT_GCC_QUP0_CORE_2X_CBCR    0x00023008u
#define ENUMA_BT_GCC_QUP0_S6_CBCR         0x0001772Cu
#define ENUMA_BT_GCC_QUP0_S6_CMD_RCGR     0x00017730u
#define ENUMA_BT_GCC_QUP0_S6_CFG_RCGR     0x00017734u
#define ENUMA_BT_GCC_QUP0_S6_M            0x00017738u
#define ENUMA_BT_GCC_QUP0_S6_N            0x0001773Cu
#define ENUMA_BT_GCC_QUP0_S6_D            0x00017740u
#define ENUMA_BT_GCC_APCS_CLK_ENA_VOTE    0x00052008u
#define ENUMA_BT_GCC_APCS_GPLL_ENA_VOTE   0x00052018u
#define ENUMA_BT_GCC_QUP0_VOTE_MASK       ((1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 16))
#define ENUMA_BT_GCC_CFG_SRC_GPLL0_EVEN   (6u << 8)   /* P_GPLL0_OUT_EVEN = 300 MHz */
#define ENUMA_BT_GCC_CFG_MODE_DUAL_EDGE   (2u << 12)

/* GENI UART registers (relative to SE6 0x00998000). */
#define ENUMA_GENI_FORCE_DEFAULT          0x0020u
#define ENUMA_GENI_OUTPUT_CTRL            0x0024u
#define ENUMA_GENI_CGC_CTRL               0x0028u
#define ENUMA_GENI_STATUS                 0x0040u
#define ENUMA_GENI_M_CLK_CFG              0x0048u
#define ENUMA_GENI_S_CLK_CFG              0x004Cu
#define ENUMA_GENI_IF_DISABLE             0x0064u
#define ENUMA_GENI_FW_REV                 0x0068u
#define ENUMA_GENI_CLK_SEL                0x007Cu
#define ENUMA_GENI_UART_LOOPBACK          0x022Cu
#define ENUMA_GENI_BYTE_GRAN              0x0254u
#define ENUMA_GENI_DMA_MODE_EN            0x0258u
#define ENUMA_GENI_UART_TX_CFG            0x025Cu
#define ENUMA_GENI_TX_PACK0               0x0260u
#define ENUMA_GENI_TX_PACK1               0x0264u
#define ENUMA_GENI_UART_TX_WORD           0x0268u
#define ENUMA_GENI_UART_TX_STOP           0x026Cu
#define ENUMA_GENI_UART_TX_LEN            0x0270u
#define ENUMA_GENI_UART_RX_CFG            0x0280u
#define ENUMA_GENI_RX_PACK0               0x0284u
#define ENUMA_GENI_RX_PACK1               0x0288u
#define ENUMA_GENI_UART_RX_WORD           0x028Cu
#define ENUMA_GENI_UART_RX_STALE          0x0294u
#define ENUMA_GENI_UART_TX_PARITY         0x02A4u
#define ENUMA_GENI_UART_RX_PARITY         0x02A8u
#define ENUMA_GENI_UART_MANUAL_RFR        0x02ACu
#define ENUMA_GENI_M_CMD0                 0x0600u
#define ENUMA_GENI_M_CMD_CTRL             0x0604u
#define ENUMA_GENI_M_IRQ_STATUS           0x0610u
#define ENUMA_GENI_M_IRQ_EN               0x0614u
#define ENUMA_GENI_M_IRQ_CLEAR            0x0618u
#define ENUMA_GENI_S_CMD0                 0x0630u
#define ENUMA_GENI_S_CMD_CTRL             0x0634u
#define ENUMA_GENI_S_IRQ_STATUS           0x0640u
#define ENUMA_GENI_S_IRQ_EN               0x0644u
#define ENUMA_GENI_S_IRQ_CLEAR            0x0648u
#define ENUMA_GENI_TX_FIFO                0x0700u
#define ENUMA_GENI_RX_FIFO                0x0780u
#define ENUMA_GENI_TX_FIFO_STATUS         0x0800u
#define ENUMA_GENI_RX_FIFO_STATUS         0x0804u
#define ENUMA_GENI_RX_WM                  0x0810u
#define ENUMA_GENI_RX_RFR_WM              0x0814u
#define ENUMA_GENI_DMA_TX_IRQ_CLR         0x0C44u
#define ENUMA_GENI_DMA_RX_IRQ_CLR         0x0D44u
#define ENUMA_GENI_GSI_EVENT_EN           0x0E18u
#define ENUMA_GENI_IRQ_EN                 0x0E1Cu
#define ENUMA_GENI_HW_PARAM1              0x0E28u
#define ENUMA_GENI_DMA_CFG                0x0E30u
#define ENUMA_GENI_DMA_IF_EN              0x2004u
#define ENUMA_GENI_RFR_OFF                0x80000002u

/* QCA6390 Bluetooth UART baudrate, TLV download, and IBS protocol constants. */
#define ENUMA_QCA_BAUD_115200             0x00u
#define ENUMA_QCA_BAUD_3000000            0x0Eu
#define ENUMA_QCA_BAUD_4000000            0x0Fu
#define ENUMA_QCA_BAUD_3200000            0x11u
#define ENUMA_QCA_TLV_MAX_SEG             243u
#define ENUMA_QCA_TAG_BD_ADDR             2u
#define ENUMA_QCA_TAG_HCI                 17u
#define ENUMA_QCA_TAG_DEEP_SLEEP          27u
#define ENUMA_QCA_IBS_WAKE_ACK            0xFCu
#define ENUMA_QCA_IBS_WAKE_IND            0xFDu
#define ENUMA_QCA_IBS_SLEEP_IND           0xFEu

/* QCA6390 HCI ACL debug log handle filtered out before forwarding to Skywalk. */
#define ENUMA_QCA_ACL_DEBUG_HANDLE        0x2EDCu

/* QCA6390 Bluetooth operational UART baudrate & IBS timing defaults. */
#define ENUMA_BT_OPER_BAUD_HZ             3200000u
#define ENUMA_BT_IBS_WAKE_RETRY_NS        50000000ULL    /* 50 ms */
#define ENUMA_BT_IBS_TX_IDLE_NS           1000000000ULL  /* 1000 ms */
#define ENUMA_BT_IBS_MAX_WAKE_ATTEMPTS    10u

/* RPMh VRM rail specification for QCA6390 Bluetooth (includes bt-vdd-asd ldoa16 @ 3025 mV). */
#define ENUMA_BT_VDD_ASD_MV               3025u

typedef struct EnumaBtRailSpec {
    const char *name;
    uint32_t mv;
    bool optional;
} EnumaBtRailSpec;

typedef struct EnumaBtUartClkSpec {
    uint32_t baud;
    uint32_t freq_hz;
    uint16_t hid_div;
    uint16_t m;
    uint16_t n;
} EnumaBtUartClkSpec;

typedef struct EnumaQcaBtVersion {
    bool valid;
    uint8_t event_code;
    uint32_t product_id;
    uint16_t patch_ver;
    uint16_t rom_ver;
    uint32_t soc_id;
} EnumaQcaBtVersion;

/* SM8250 GPLL0_OUT_EVEN (300 MHz, hid_div=1) MND table for QUPv3_WRAP0_S6 (16x oversampling). */
static inline bool enuma_bt_uart6_clk_spec(uint32_t baud, EnumaBtUartClkSpec *out) {
    static const EnumaBtUartClkSpec kTable[4] = {
        {  115200u,  7372800u, 1u, 384u, 15625u }, /* 300 MHz * 384 / 15625 = 7.3728 MHz (115200 * 16 * 4) */
        { 3000000u, 48000000u, 1u,   4u,    25u }, /* 300 MHz * 4 / 25      = 48.0 MHz   (3000000 * 16 * 1) */
        { 3200000u, 51200000u, 1u,  64u,   375u }, /* 300 MHz * 64 / 375    = 51.2 MHz   (3200000 * 16 * 1) */
        { 4000000u, 64000000u, 1u,  16u,    75u }, /* 300 MHz * 16 / 75     = 64.0 MHz   (4000000 * 16 * 1) */
    };
    if (!out) return false;
    for (size_t i = 0; i < sizeof(kTable) / sizeof(kTable[0]); ++i) {
        if (kTable[i].baud == baud) {
            *out = kTable[i];
            return true;
        }
    }
    return false;
}

static inline void enuma_qca_decode_ver_payload(const uint8_t *p, uint8_t evCode, EnumaQcaBtVersion *out) {
    out->event_code = evCode;
    out->product_id = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                      ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    out->patch_ver  = (uint16_t)p[4] | ((uint16_t)p[5] << 8);
    out->rom_ver    = (uint16_t)p[6] | ((uint16_t)p[7] << 8);
    out->soc_id     = (uint32_t)p[8] | ((uint32_t)p[9] << 8) |
                      ((uint32_t)p[10] << 16) | ((uint32_t)p[11] << 24);
    out->valid = true;
}

/* Parse Qualcomm EDL_GET_APP_VER_REQ / QCA_CMD_GET_TARGET_VERSION (0xFC00 subcmd 0x19)
 * response inside a raw H4 RX buffer.
 * Supports both:
 *   1. Standard QCA6390 HCI_EV_CMD_COMPLETE (21 bytes):
 *      04 0E 12 01 00 FC 00 19 <rtype> <prod_id:u32> <patch_ver:u16> <rom_ver:u16> <soc_id:u32>
 *   2. Legacy HCI_EV_VENDOR (17+ bytes):
 *      04 FF <len>=0x0E 00 02 <prod_id:u32> <patch_ver:u16> <rom_ver:u16> <soc_id:u32> */
static inline bool enuma_qca_parse_ver_evt(const uint8_t *buf, size_t len, EnumaQcaBtVersion *out) {
    if (!buf || !out || len < 17u) return false;
    out->valid = false;
    out->event_code = 0u;
    out->product_id = 0u;
    out->patch_ver = 0u;
    out->rom_ver = 0u;
    out->soc_id = 0u;

    for (size_t i = 0; i + 21u <= len; ++i) {
        if (buf[i] == 0x04u && buf[i + 1u] == 0x0Eu && buf[i + 2u] >= 0x12u &&
            buf[i + 4u] == 0x00u && buf[i + 5u] == 0xFCu &&
            buf[i + 6u] == 0x00u && buf[i + 7u] == 0x19u) {
            enuma_qca_decode_ver_payload(buf + i + 9u, 0x0Eu, out);
            return true;
        }
    }
    for (size_t i = 0; i + 17u <= len; ++i) {
        if (buf[i] == 0x04u && buf[i + 1u] == 0xFFu && buf[i + 2u] >= 0x0Eu &&
            buf[i + 3u] == 0x00u && buf[i + 4u] == 0x02u) {
            enuma_qca_decode_ver_payload(buf + i + 5u, 0xFFu, out);
            return true;
        }
    }
    return false;
}

/* Patch QCA6390 NVM TLV buffer in-place (Linux btqca.c qca_tlv_check_data layout):
 *   header[0..3]: type(0x02) + 24-bit LE payload length
 *   tags[]:       tag_id(u16), tag_len(u16), rsv1(u32), rsv2(u32), data[tag_len]
 * Patches Tag 17 (HCI IBS bit 0x80 + baud code) and Tag 27 (Deep Sleep bit 0x01).
 * Returns number of tags patched (2 on stock QCA6390 htnv20.bin). */
static inline unsigned enuma_qca_patch_nvm(uint8_t *nvm, size_t len, uint8_t baudCode,
                                           bool enableIbs, bool enableDeepSleep) {
    if (!nvm || len < 16u || nvm[0] != 0x02u) return 0u;
    const size_t tlvLen = (size_t)nvm[1] | ((size_t)nvm[2] << 8) | ((size_t)nvm[3] << 16);
    const size_t limit = (tlvLen + 4u <= len) ? (tlvLen + 4u) : len;
    unsigned patched = 0u;
    size_t off = 4u;
    while (off + 12u <= limit) {
        const uint16_t tid = (uint16_t)nvm[off] | ((uint16_t)nvm[off + 1u] << 8);
        const uint16_t tlen = (uint16_t)nvm[off + 2u] | ((uint16_t)nvm[off + 3u] << 8);
        const size_t dataOff = off + 12u;
        if (dataOff + tlen > limit) break;
        if (tid == ENUMA_QCA_TAG_HCI && tlen >= 2u) {
            if (enableIbs) nvm[dataOff] |= 0x80u;
            else nvm[dataOff] &= (uint8_t)~0x80u;
            nvm[dataOff + 1u] = baudCode;
            ++patched;
        } else if (tid == ENUMA_QCA_TAG_DEEP_SLEEP && tlen >= 1u) {
            if (enableDeepSleep) nvm[dataOff] |= 0x01u;
            else nvm[dataOff] &= (uint8_t)~0x01u;
            ++patched;
        }
        off = dataOff + tlen;
    }
    return patched;
}

/* Patch QCA6390 NVM Tag 2 (BD_ADDR, 6 bytes little-endian HCI order) in-place so the
 * deterministic device MAC survives subsequent HCI_Reset (0x0C03) cycles from bluetoothd. */
static inline bool enuma_qca_patch_nvm_bdaddr(uint8_t *nvm, size_t len, const uint8_t bdaddrLe[6]) {
    if (!nvm || !bdaddrLe || len < 16u || nvm[0] != 0x02u) return false;
    const size_t tlvLen = (size_t)nvm[1] | ((size_t)nvm[2] << 8) | ((size_t)nvm[3] << 16);
    const size_t limit = (tlvLen + 4u <= len) ? (tlvLen + 4u) : len;
    size_t off = 4u;
    while (off + 12u <= limit) {
        const uint16_t tid = (uint16_t)nvm[off] | ((uint16_t)nvm[off + 1u] << 8);
        const uint16_t tlen = (uint16_t)nvm[off + 2u] | ((uint16_t)nvm[off + 3u] << 8);
        const size_t dataOff = off + 12u;
        if (dataOff + tlen > limit) break;
        if (tid == ENUMA_QCA_TAG_BD_ADDR && tlen == 6u) {
            for (unsigned i = 0; i < 6u; ++i) nvm[dataOff + i] = bdaddrLe[i];
            return true;
        }
        off = dataOff + tlen;
    }
    return false;
}

/* H4 packet framing helper shared between EnumaBtDriver.cpp and host tests.
 * Validates packet type (0x01 Command, 0x02 ACL, 0x03 SCO, 0x04 Event, 0x05 ISO),
 * header completeness, maxFrame bound, and full payload availability. */
typedef enum EnumaH4FrameStatus {
    ENUMA_H4_INCOMPLETE = 0,
    ENUMA_H4_COMPLETE   = 1,
    ENUMA_H4_INVALID    = -1,
} EnumaH4FrameStatus;

static inline EnumaH4FrameStatus enuma_h4_frame_len(const uint8_t *buf, size_t avail,
                                                    size_t maxFrame, size_t *outLen) {
    if (!buf || !outLen || avail == 0u) return ENUMA_H4_INCOMPLETE;
    *outLen = 0u;
    const uint8_t ty = buf[0];
    size_t total = 0u;
    if (ty == 0x01u) {
        if (avail < 4u) return ENUMA_H4_INCOMPLETE;
        total = 4u + (size_t)buf[3];
    } else if (ty == 0x02u) {
        if (avail < 5u) return ENUMA_H4_INCOMPLETE;
        total = 5u + ((size_t)buf[3] | ((size_t)buf[4] << 8));
    } else if (ty == 0x03u) {
        if (avail < 4u) return ENUMA_H4_INCOMPLETE;
        total = 4u + (size_t)buf[3];
    } else if (ty == 0x04u) {
        if (avail < 3u) return ENUMA_H4_INCOMPLETE;
        total = 3u + (size_t)buf[2];
    } else if (ty == 0x05u) {
        if (avail < 5u) return ENUMA_H4_INCOMPLETE;
        total = 5u + (((size_t)buf[3] | ((size_t)buf[4] << 8)) & 0x3FFFu);
    } else {
        return ENUMA_H4_INVALID;
    }
    if (total > maxFrame) return ENUMA_H4_INVALID;
    *outLen = total;
    return (avail >= total) ? ENUMA_H4_COMPLETE : ENUMA_H4_INCOMPLETE;
}

static inline bool enuma_h4_is_qca_debug_acl(const uint8_t *buf, size_t len) {
    if (!buf || len < 5u || buf[0] != 0x02u) return false;
    const uint16_t handle = (uint16_t)buf[1] | ((uint16_t)buf[2] << 8);
    return handle == ENUMA_QCA_ACL_DEBUG_HANDLE;
}

/* QCA In-Band Sleep (IBS) host TX/RX state machine shared with host tests. */
typedef enum EnumaBtIbsTxState {
    ENUMA_BT_IBS_ASLEEP = 0u,
    ENUMA_BT_IBS_WAKING = 1u,
    ENUMA_BT_IBS_AWAKE  = 2u,
} EnumaBtIbsTxState;

typedef enum EnumaBtIbsAction {
    ENUMA_BT_IBS_ACT_NONE       = 0u,
    ENUMA_BT_IBS_ACT_SEND_WAKE  = 1u, /* send 0xFD (WAKE_IND) */
    ENUMA_BT_IBS_ACT_SEND_ACK   = 2u, /* send 0xFC (WAKE_ACK) */
    ENUMA_BT_IBS_ACT_SEND_SLEEP = 3u, /* send 0xFE (SLEEP_IND) */
} EnumaBtIbsAction;

typedef struct EnumaBtIbsState {
    bool enabled;
    EnumaBtIbsTxState tx_state;
    bool rx_awake;
    uint32_t wake_attempts;
    uint64_t wake_retry_at;
    uint64_t tx_idle_at;
    uint32_t wake_rx_cnt;
    uint32_t sleep_rx_cnt;
    uint32_t ack_rx_cnt;
    uint32_t wake_tx_cnt;
    uint32_t sleep_tx_cnt;
} EnumaBtIbsState;

static inline void enuma_bt_ibs_reset(EnumaBtIbsState *s, bool enabled) {
    if (!s) return;
    s->enabled = enabled;
    s->tx_state = enabled ? ENUMA_BT_IBS_ASLEEP : ENUMA_BT_IBS_AWAKE;
    s->rx_awake = false;
    s->wake_attempts = 0u;
    s->wake_retry_at = 0ULL;
    s->tx_idle_at = 0ULL;
}

/* Inspect an incoming UART byte; returns true if consumed as an IBS control byte. */
static inline bool enuma_bt_ibs_on_rx_byte(EnumaBtIbsState *s, uint8_t byte, uint64_t nowNs,
                                           EnumaBtIbsAction *outAction) {
    if (outAction) *outAction = ENUMA_BT_IBS_ACT_NONE;
    if (!s) return false;
    if (byte == ENUMA_QCA_IBS_WAKE_IND) {
        s->rx_awake = true;
        s->wake_rx_cnt++;
        if (outAction) *outAction = ENUMA_BT_IBS_ACT_SEND_ACK;
        return true;
    }
    if (byte == ENUMA_QCA_IBS_SLEEP_IND) {
        s->rx_awake = false;
        s->sleep_rx_cnt++;
        return true;
    }
    if (byte == ENUMA_QCA_IBS_WAKE_ACK) {
        s->ack_rx_cnt++;
        if (s->tx_state == ENUMA_BT_IBS_WAKING) {
            s->tx_state = ENUMA_BT_IBS_AWAKE;
            s->wake_attempts = 0u;
            s->wake_retry_at = 0ULL;
            s->tx_idle_at = nowNs + ENUMA_BT_IBS_TX_IDLE_NS;
        }
        return true;
    }
    return false;
}

/* Request host TX wake before sending H4 frames. Returns true if host may transmit now. */
static inline bool enuma_bt_ibs_prepare_tx(EnumaBtIbsState *s, uint64_t nowNs,
                                           EnumaBtIbsAction *outAction) {
    if (outAction) *outAction = ENUMA_BT_IBS_ACT_NONE;
    if (!s || !s->enabled) return true;
    if (s->tx_state == ENUMA_BT_IBS_AWAKE) return true;
    if (s->tx_state == ENUMA_BT_IBS_ASLEEP) {
        s->tx_state = ENUMA_BT_IBS_WAKING;
        s->wake_attempts = 1u;
        s->wake_retry_at = nowNs + ENUMA_BT_IBS_WAKE_RETRY_NS;
        s->wake_tx_cnt++;
        if (outAction) *outAction = ENUMA_BT_IBS_ACT_SEND_WAKE;
        return false;
    }
    if (s->tx_state == ENUMA_BT_IBS_WAKING && nowNs >= s->wake_retry_at) {
        if (s->wake_attempts < ENUMA_BT_IBS_MAX_WAKE_ATTEMPTS) {
            s->wake_attempts++;
            s->wake_retry_at = nowNs + ENUMA_BT_IBS_WAKE_RETRY_NS;
            s->wake_tx_cnt++;
            if (outAction) *outAction = ENUMA_BT_IBS_ACT_SEND_WAKE;
            return false;
        }
        /* Fallback to AWAKE after max wake retries without peer WAKE_ACK. */
        s->tx_state = ENUMA_BT_IBS_AWAKE;
        s->wake_attempts = 0u;
        s->wake_retry_at = 0ULL;
        s->tx_idle_at = nowNs + ENUMA_BT_IBS_TX_IDLE_NS;
        return true;
    }
    return false;
}

static inline void enuma_bt_ibs_on_tx_frame(EnumaBtIbsState *s, uint64_t nowNs) {
    if (s && s->enabled) {
        s->tx_idle_at = nowNs + ENUMA_BT_IBS_TX_IDLE_NS;
    }
}

/* Release host TX wake after idle timeout when no TX bytes remain.
 * Caller commits ASLEEP via enuma_bt_ibs_commit_sleep() only after UART TX succeeds. */
static inline EnumaBtIbsAction enuma_bt_ibs_check_idle(EnumaBtIbsState *s, bool hasPendingTx,
                                                       uint64_t nowNs) {
    if (!s || !s->enabled || hasPendingTx) return ENUMA_BT_IBS_ACT_NONE;
    if (s->tx_state == ENUMA_BT_IBS_AWAKE && s->tx_idle_at != 0ULL && nowNs >= s->tx_idle_at) {
        return ENUMA_BT_IBS_ACT_SEND_SLEEP;
    }
    return ENUMA_BT_IBS_ACT_NONE;
}

static inline void enuma_bt_ibs_commit_sleep(EnumaBtIbsState *s, bool txOk) {
    if (!s || !s->enabled) return;
    if (txOk) {
        s->tx_state = ENUMA_BT_IBS_ASLEEP;
        s->tx_idle_at = 0ULL;
        s->sleep_tx_cnt++;
    }
}

/* Wave 3 (#15): H4 Inquiry / LE / LE Ext Adv / ACL / SCO telemetry & #11 sleep backoff. */
typedef struct {
    uint64_t inq_events;
    uint64_t le_adv_events;
    uint64_t le_ext_adv_events;
    uint64_t acl_tx_pkts;
    uint64_t acl_tx_bytes;
    uint64_t acl_rx_pkts;
    uint64_t sco_tx_pkts;
    uint64_t sco_rx_pkts;
    uint64_t h4_invalid_drops;
} EnumaBtTelemetry;

static inline void enuma_bt_telemetry_on_tx(EnumaBtTelemetry *t, const uint8_t *pkt, size_t len) {
    if (!t || !pkt || len == 0u) return;
    if (pkt[0] == 0x02u) { /* H4 ACL */
        t->acl_tx_pkts++;
        t->acl_tx_bytes += (uint64_t)(len > 5u ? (len - 5u) : 0u);
    } else if (pkt[0] == 0x03u) { /* H4 SCO */
        t->sco_tx_pkts++;
    }
}

static inline void enuma_bt_telemetry_on_rx(EnumaBtTelemetry *t, const uint8_t *pkt, size_t len) {
    if (!t || !pkt || len == 0u) return;
    if (pkt[0] == 0x02u) {
        t->acl_rx_pkts++;
    } else if (pkt[0] == 0x03u) {
        t->sco_rx_pkts++;
    } else if (pkt[0] == 0x04u && len >= 3u) { /* H4 Event */
        uint8_t ev = pkt[1];
        if (ev == 0x02u || ev == 0x22u || ev == 0x2Fu) {
            t->inq_events++;
        } else if (ev == 0x3Eu && len >= 4u) { /* LE Meta Event */
            uint8_t sub = pkt[3];
            if (sub == 0x02u) t->le_adv_events++;
            else if (sub == 0x0Du) t->le_ext_adv_events++;
        }
    }
}

static inline uint32_t enuma_bt_idle_sleep_ms(
    bool active,
    bool screen_off,
    bool tx_pending,
    bool ibs_awake_or_waking,
    bool rx_awake,
    uint64_t now_ns,
    uint64_t last_activity_ns)
{
    if (tx_pending || ibs_awake_or_waking || rx_awake) return 1u;
    if (last_activity_ns != 0ULL && now_ns >= last_activity_ns &&
        (now_ns - last_activity_ns) < 250000000ULL) {
        return 1u;
    }
    if (screen_off) return 50u; /* #11 deep sleep backoff (50x fewer wakeups than 1 kHz) */
    return active ? 1u : 10u;
}

#define ENUMA_BT_TX_MAX_RETRIES 5u

/* Handle UART TX result without silently dropping HCI frames on transient FIFO failure.
 * Returns: 1 = frame consumed (sent), 0 = retain frame and retry next pass, -1 = max retries exceeded (drop+recover). */
static inline int enuma_bt_tx_handle_result(bool send_ok,
                                            uint32_t *retry_streak,
                                            uint32_t *tx_err_count,
                                            uint32_t *tx_drop_count)
{
    if (send_ok) {
        if (retry_streak) *retry_streak = 0u;
        return 1;
    }
    if (tx_err_count) ++(*tx_err_count);
    if (retry_streak) {
        ++(*retry_streak);
        if (*retry_streak >= ENUMA_BT_TX_MAX_RETRIES) {
            *retry_streak = 0u;
            if (tx_drop_count) ++(*tx_drop_count);
            return -1;
        }
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_BT_BOARD_H */
