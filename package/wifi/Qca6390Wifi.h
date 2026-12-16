// SPDX-License-Identifier: BSD-2-Clause-Patent
// QCA6390 (ath11k PCIe) BHI/BHIe, MHI v1.0, QRTR, QMI WLFW, CE, HTC & WMI protocol layer for enuma.
#ifndef ENUMA_QCA6390_WIFI_H
#define ENUMA_QCA6390_WIFI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QCA6390_PCI_VENDOR_ID           0x17CBu
#define QCA6390_PCI_DEVICE_ID           0x1101u
#define QCA6390_DEFAULT_BDF             0x0100u
#define QCA6390_DEFAULT_MHI_BASE        0x0000u

// MHI v1.0 MMIO register offsets (relative to mhi_base in BAR0).
#define MHI_REGLEN_OFF                  0x0000u
#define MHI_VER_OFF                     0x0008u
#define MHI_CFG_OFF                     0x0010u
#define MHI_CHDBOFF_OFF                 0x0018u
#define MHI_ERDBOFF_OFF                 0x0020u
#define MHI_BHI_OFFSET_REG              0x0028u
#define MHI_BHIE_OFFSET_REG             0x002Cu
#define MHI_CTRL_OFF                    0x0038u
#define MHI_STATUS_OFF                  0x0048u
#define MHI_CCABAP_LOWER_OFF            0x0058u
#define MHI_CCABAP_HIGHER_OFF           0x005Cu
#define MHI_ECABAP_LOWER_OFF            0x0060u
#define MHI_ECABAP_HIGHER_OFF           0x0064u
#define MHI_CRCBAP_LOWER_OFF            0x0068u
#define MHI_CRCBAP_HIGHER_OFF           0x006Cu
#define MHI_CRDB_LOWER_OFF              0x0070u
#define MHI_CRDB_HIGHER_OFF             0x0074u
#define MHI_CTRLBASE_LOWER_OFF          0x0080u
#define MHI_CTRLBASE_HIGHER_OFF         0x0084u
#define MHI_CTRLLIMIT_LOWER_OFF         0x0088u
#define MHI_CTRLLIMIT_HIGHER_OFF        0x008Cu
#define MHI_DATABASE_LOWER_OFF          0x0098u
#define MHI_DATABASE_HIGHER_OFF         0x009Cu
#define MHI_DATALIMIT_LOWER_OFF         0x00A0u
#define MHI_DATALIMIT_HIGHER_OFF        0x00A4u

#define MHI_CTRL_RESET_MASK             (1u << 1)
#define MHI_CTRL_STATE_SHIFT            8u
#define MHI_CTRL_STATE_MASK             (0xFFu << MHI_CTRL_STATE_SHIFT)

#define MHI_STATUS_READY_MASK           (1u << 0)
#define MHI_STATUS_SYSERR_MASK          (1u << 2)
#define MHI_STATUS_STATE_SHIFT          8u
#define MHI_STATUS_STATE_MASK           (0xFFu << MHI_STATUS_STATE_SHIFT)

// BHI register offsets (relative to bhi_base in BAR0).
#define BHI_VERSION_OFF                 0x0000u
#define BHI_IMGADDR_LOW_OFF             0x0008u
#define BHI_IMGADDR_HIGH_OFF            0x000Cu
#define BHI_IMGSIZE_OFF                 0x0010u
#define BHI_IMGTXDB_OFF                 0x0018u
#define BHI_INTVEC_OFF                  0x0020u
#define BHI_EXECENV_OFF                 0x0028u
#define BHI_STATUS_OFF                  0x002Cu
#define BHI_ERRCODE_OFF                 0x0030u

#define BHI_STATUS_MASK                 0xC0000000u
#define BHI_STATUS_SUCCESS              0x80000000u
#define BHI_STATUS_ERROR                0xC0000000u

// BHIe register offsets (relative to bhie_base in BAR0).
#define BHIE_TXVECADDR_LOW_OFF          0x002Cu
#define BHIE_TXVECADDR_HIGH_OFF         0x0030u
#define BHIE_TXVECSIZE_OFF              0x0034u
#define BHIE_TXVECDB_OFF                0x003Cu
#define BHIE_TXVECSTATUS_OFF            0x0044u
#define BHIE_TXVECSTATUS_STATUS_SHIFT   30u
#define BHIE_TXVECSTATUS_COMPLETE       3u
#define BHIE_MAX_SEG_SIZE               0x00080000u  // 512KB per BHIe segment

enum mhi_state {
    MHI_STATE_RESET   = 0,
    MHI_STATE_READY   = 1,
    MHI_STATE_M0      = 2,
    MHI_STATE_M1      = 3,
    MHI_STATE_M2      = 4,
    MHI_STATE_M3      = 5,
    MHI_STATE_SYS_ERR = 0xFF,
};

enum mhi_ee {
    MHI_EE_PBL  = 0,
    MHI_EE_SBL  = 1,
    MHI_EE_AMSS = 2,
    MHI_EE_RDDM = 3,
    MHI_EE_FP   = 4,
};

#define MHI_CHAN_LOOPBACK_OUT           0u
#define MHI_CHAN_LOOPBACK_IN            1u
#define MHI_CHAN_DIAG_OUT               4u
#define MHI_CHAN_DIAG_IN                5u
#define MHI_CHAN_IPCR_OUT               20u
#define MHI_CHAN_IPCR_IN                21u
#define QCA6390_MHI_MAX_CHANNELS        128u
#define QCA6390_MHI_NUM_EVENT_RINGS     2u
#define QCA6390_MHI_RING_ELEMENTS       32u
#define QCA6390_MHI_ER0_ELEMENTS        32u
#define QCA6390_MHI_ER1_ELEMENTS        256u
#define QCA6390_MHI_IPCR_ELEMENTS       64u
#define QCA6390_IPCR_RX_BUF_COUNT       8u
#define QCA6390_IPCR_RX_BUF_SIZE        4096u

// QRTR v1 / v2 constants.
#define QRTR_VERSION_1                  1u
#define QRTR_VERSION_2                  3u
#define QRTR_PORT_CTRL                  0xFFFFFFFEu
#define QRTR_TYPE_DATA                  1u
#define QRTR_TYPE_HELLO                 2u
#define QRTR_TYPE_BYE                   3u
#define QRTR_TYPE_NEW_SERVER            4u
#define QRTR_TYPE_DEL_SERVER            5u
#define QRTR_TYPE_DEL_CLIENT            6u
#define QRTR_TYPE_RESUME_TX             7u
#define QRTR_TYPE_NEW_LOOKUP            10u

// QMI WLFW (Service 0x45) constants.
#define QCA6390_WLFW_SERVICE_ID         0x00000045u
#define QMI_CTL_REQUEST                 0x00u
#define QMI_CTL_RESPONSE                0x02u
#define QMI_CTL_INDICATION              0x04u
#define QMI_HDR_SIZE                    7u
#define QMI_RESULT_SUCCESS              0x0000u
#define QMI_RESULT_FAILURE              0x0001u

#define QMI_WLFW_IND_REG_MSG_ID         0x0020u
#define QMI_WLFW_FW_READY_IND_MSG_ID    0x0021u
#define QMI_WLFW_WLAN_MODE_MSG_ID       0x0022u
#define QMI_WLFW_WLAN_CFG_MSG_ID        0x0023u
#define QMI_WLFW_CAP_MSG_ID             0x0024u
#define QMI_WLFW_BDF_DOWNLOAD_MSG_ID    0x0025u
#define QMI_WLFW_HOST_CAP_MSG_ID        0x0034u
#define QMI_WLFW_REQUEST_MEM_IND_MSG_ID 0x0035u
#define QMI_WLFW_RESPOND_MEM_MSG_ID     0x0036u
#define QMI_WLFW_FW_MEM_READY_IND_MSG_ID 0x0037u
#define QMI_WLFW_FW_INIT_DONE_IND_MSG_ID 0x0038u
#define QMI_WLFW_M3_INFO_MSG_ID         0x003Cu
#define QMI_WLFW_CLIENT_ID              0x4B4E454Cu
#define QCA6390_QMI_MAX_MEM_SEGS        16u
#define QCA6390_QMI_BDF_TYPE_BIN        0u
#define QCA6390_QMI_BDF_TYPE_ELF        1u

enum qca6390_qmi_state {
    QMI_WLFW_STATE_INIT = 0,
    QMI_WLFW_STATE_IND_REG,
    QMI_WLFW_STATE_HOST_CAP,
    QMI_WLFW_STATE_WAIT_MEM_REQ,
    QMI_WLFW_STATE_RESPOND_MEM,
    QMI_WLFW_STATE_WAIT_MEM_RDY,
    QMI_WLFW_STATE_CAP,
    QMI_WLFW_STATE_BDF_DOWNLOAD,
    QMI_WLFW_STATE_M3_INFO,
    QMI_WLFW_STATE_WAIT_INIT,
    QMI_WLFW_STATE_WLAN_CFG,
    QMI_WLFW_STATE_WLAN_MODE,
    QMI_WLFW_STATE_READY,
    QMI_WLFW_STATE_ERROR,
};

// QCA6390 BAR0 sliding 512KB window remap (0x80000..0xFFFFF) for SoC CE registers (0x00A00000).
#define QCA6390_PCIE_REMAP_CTRL_OFF     0x0000310Cu
#define QCA6390_PCIE_REMAP_ENABLE       (1u << 30)
#define QCA6390_PCIE_WINDOW_START       0x00080000u
#define QCA6390_PCIE_WINDOW_MASK        0x0007FFFFu
#define QCA6390_CE_SOC_BASE             0x00A00000u
#define QCA6390_CE_PIPE_STRIDE          0x00001000u
#define QCA6390_CE_SRNG_SRC_HP_OFF      0x00000400u
#define QCA6390_CE_SRNG_DST_HP_OFF      0x00000404u

// Copy Engine (CE) SRNG constants for QCA6390 (ath11k/hw.c + hal.h).
#define QCA6390_CE_COUNT                12u
#define QCA6390_CE_SRC_RING_NELEM       32u
#define QCA6390_CE_DST_RING_NELEM       32u
#define QCA6390_CE_HTC_TX_PIPE          0u
#define QCA6390_CE_HTT_RX_PIPE          1u
#define QCA6390_CE_WMI_RX_PIPE          2u
#define QCA6390_CE_WMI_TX_PIPE          3u
#define QCA6390_CE_SRC_STRIDE           0x00002000u
#define QCA6390_CE_DST_OFFSET           0x00001000u
#define QCA6390_CE_DST_STATUS_R0_OFF    0x00000058u
#define QCA6390_CE_SRNG_R2_OFF          0x00000400u
#define QCA6390_CE_DST_STATUS_R2_OFF    0x00000408u

// HAL SRNG R0 register group offsets (relative to ring R0 base, ath11k qca6390_regs).
#define HAL_SRNG_REG_BASE_LSB           0x00000000u
#define HAL_SRNG_REG_BASE_MSB           0x00000004u
#define HAL_SRNG_REG_ID                 0x00000008u
#define HAL_SRNG_REG_STATUS             0x0000000Cu
#define HAL_SRNG_REG_MISC               0x00000010u
#define HAL_SRNG_REG_HP_ADDR_LSB        0x00000014u
#define HAL_SRNG_REG_HP_ADDR_MSB        0x00000018u
#define HAL_SRNG_REG_TP_ADDR_LSB        0x0000001Cu
#define HAL_SRNG_REG_TP_ADDR_MSB        0x00000020u
#define HAL_CE_DST_RING_CTRL_OFF        0x000000B0u
#define HAL_SRNG_MISC_SRNG_ENABLE       (1u << 6)
#define HAL_SRNG_MISC_LOOPCNT_DISABLE   (1u << 1)

#define QCA6390_CE_RX_BUF_COUNT         16u
#define QCA6390_CE_RX_BUF_SIZE          2048u
#define QCA6390_CE_TX_SLOT_SIZE         512u

// MHI control segment layout (32 KiB total; every ring is 4 KiB-aligned >= rlen).
#define QCA6390_CTRL_SEG_CHAN_OFF       0x0000u   // 128 x 44B = 0x1600 (4 KiB aligned)
#define QCA6390_CTRL_SEG_EVT_OFF        0x2000u   // 2 x 44B   = 0x0058 (4 KiB aligned)
#define QCA6390_CTRL_SEG_CMD_CTXT_OFF   0x2100u   // 1 x 44B   = 0x002C (64B aligned)
#define QCA6390_CTRL_SEG_CMD_RING_OFF   0x3000u   // 32 x 16B  = 0x0200 (4 KiB aligned)
#define QCA6390_CTRL_SEG_EVT0_RING_OFF  0x4000u   // 32 x 16B  = 0x0200 (4 KiB aligned)
#define QCA6390_CTRL_SEG_EVT1_RING_OFF  0x5000u   // 256 x 16B = 0x1000 (4 KiB aligned)
#define QCA6390_CTRL_SEG_IPCR_TX_OFF    0x6000u   // 64 x 16B  = 0x0400 (4 KiB aligned)
#define QCA6390_CTRL_SEG_IPCR_RX_OFF    0x7000u   // 64 x 16B  = 0x0400 (4 KiB aligned)
#define QCA6390_CTRL_SEG_TOTAL_SIZE     0x8000u   // 32 KiB total

// MHI Channel Context CHCFG bitfields (MHI v1.0).
#define MHI_CH_STATE_DISABLED           0u
#define MHI_CH_STATE_ENABLED            1u
#define MHI_DB_BRST_DISABLE             2u
#define MHI_DB_BRST_ENABLE              3u
#define MHI_CHCFG_DISABLED_NO_BRST      (((uint32_t)MHI_DB_BRST_DISABLE << 8) | MHI_CH_STATE_DISABLED)
#define MHI_CHCFG_ENABLED_NO_BRST       (((uint32_t)MHI_DB_BRST_DISABLE << 8) | MHI_CH_STATE_ENABLED)

// MHI Command, TRE & Doorbell constants (MHI v1.0).
#define MHI_TRE_TYPE_SHIFT              16u
#define MHI_TRE_TYPE_NOOP               1u
#define MHI_TRE_TYPE_TRANSFER           2u
#define MHI_CMD_RESET_CHAN              16u
#define MHI_CMD_STOP_CHAN               17u
#define MHI_CMD_START_CHAN              18u
#define MHI_TRE_CHAIN                   (1u << 0)
#define MHI_TRE_IEOB                    (1u << 8)
#define MHI_TRE_IEOT                    (1u << 9)
#define MHI_TRE_BEI                     (1u << 10)
#define MHI_DEV_WAKE_DB_INDEX           127u
#define MHI_EV_TYPE_MHI_STATE           0x20u
#define MHI_EV_TYPE_CMD                 0x21u
#define MHI_EV_TYPE_TX                  0x22u
#define MHI_EV_TYPE_EE                  0x40u
#define MHI_EV_CC_SUCCESS               1u
#define MHI_EV_CC_EOT                   2u
#define MHI_EV_CC_OVERFLOW              3u
#define MHI_EV_CC_EOB                   4u
#define MHI_EV_CC_OOB                   5u
#define MHI_EV_CC_DB_MODE               6u
#define MHI_EV_CC_UNDEFINED_ERR         0x10u
#define MHI_EV_CC_BAD_TRE               0x11u

// HTC & WMI constants (ath11k).
#define HTC_MSG_READY_ID                0x0001u
#define HTC_MSG_CONNECT_SERVICE_ID      0x0002u
#define HTC_MSG_CONNECT_SERVICE_RESP_ID 0x0003u
#define HTC_MSG_SETUP_COMPLETE_EX_ID    0x0005u
#define HTC_MSG_READY_EXT_ID            0x0006u
#define HTC_SVC_WMI_CONTROL             0x0100u
#define HTC_SVC_HTT_DATA_MSG            0x0300u

#define WMI_GRP_SCAN                    0x0003u
#define WMI_GRP_MGMT                    0x0004u
#define WMI_GRP_VDEV                    0x0005u
#define WMI_GRP_PEER                    0x0006u

#define WMI_INIT_CMDID                  0x0001u
#define WMI_TLV_INIT_CMDID              0x1001u
#define WMI_SERVICE_READY_EVENTID       0x1001u
#define WMI_READY_EVENTID               0x1002u
#define WMI_SERVICE_READY_EXT_EVENTID   0x1003u
#define WMI_START_SCAN_CMDID            0x3000u
#define WMI_TLV_START_SCAN_CMDID        0x3001u
#define WMI_SCAN_EVENTID                0x3001u
#define WMI_MGMT_RX_EVENTID             0x4001u
#define WMI_TLV_MGMT_RX_EVENTID         0x7001u
#define WMI_VDEV_CREATE_CMDID           0x5001u
#define WMI_VDEV_START_REQUEST_CMDID    0x5003u
#define WMI_VDEV_UP_CMDID               0x5005u
#define WMI_VDEV_DOWN_CMDID             0x5007u
#define WMI_VDEV_INSTALL_KEY_CMDID      0x5008u
#define WMI_PEER_CREATE_CMDID           0x6001u
#define WMI_PEER_DELETE_CMDID           0x6002u
#define WMI_PEER_ASSOC_CMDID            0x600Cu

// ath11k WMI-TLV tags (drivers/net/wireless/ath/ath11k/wmi.h, enum wmi_tlv_tag).
#define WMITLV_TAG_ARRAY_UINT32           0x0010u
#define WMITLV_TAG_ARRAY_BYTE             0x0011u
#define WMITLV_TAG_ARRAY_STRUC            0x0012u
#define WMITLV_TAG_STRUCT_MGMT_RX_HDR     0x002Cu
#define WMITLV_TAG_STRUCT_READY_EVENT     0x0031u
#define WMITLV_TAG_STRUCT_SCAN_EVENT      0x0032u
#define WMITLV_TAG_STRUCT_INIT_CMD        0x004Cu
#define WMITLV_TAG_STRUCT_RESOURCE_CONFIG 0x004Du
#define WMITLV_TAG_STRUCT_START_SCAN_CMD  0x004Fu
#define WMITLV_TAG_STRUCT_VDEV_CREATE_CMD 0x0058u

#define QCA6390_WMI_CIPHER_NONE         0u
#define QCA6390_WMI_CIPHER_CCMP_128     4u

#define QCA6390_WMI_MGMT_RX_HDR_SIZE    16u
#define QCA6390_SCAN_CACHE_MAX          32u
#define QCA6390_BSS_RSN_IE_MAX          64u
#define QCA6390_BSS_RAW_IES_MAX         192u

// QCA6390 Data Path (TCL TX / REO RX SRNG) constants.
#define QCA6390_DP_TX_RING_SIZE         64u
#define QCA6390_DP_RX_RING_SIZE         64u
#define QCA6390_DP_BUF_SIZE             2048u
#define QCA6390_DP_FRAME_MIN            14u
#define QCA6390_DP_FRAME_MAX            1518u
#define QCA6390_DP_ENCAP_ETHERNET       1u
#define QCA6390_ETH_P_EAPOL             0x888Eu
#define QCA6390_DP_TCL1_DATA_RING_HP_OFF 0x00A44400u
#define QCA6390_DP_TCL1_DATA_RING_TP_OFF 0x00A44404u
#define QCA6390_DP_RXDMA_REFILL_HP_OFF  0x00A50400u
#define QCA6390_DP_REO1_DST_RING_TP_OFF 0x00A38404u
#define QCA6390_WLFW_TX_STAGING_SIZE    (32u + 2304u)

// Error codes.
#define QCA6390_OK                      0
#define QCA6390_ERR_IO                  (-5)
#define QCA6390_ERR_NOMEM               (-12)
#define QCA6390_ERR_NODEV               (-19)
#define QCA6390_ERR_PARAM               (-22)
#define QCA6390_ERR_PROTO               (-71)
#define QCA6390_ERR_TIMEOUT             (-110)

// MHI v1.0 hardware context layouts (exact 44-byte stride matching Linux drivers/bus/mhi/common.h;
// rbase/rlen/rp/wp start at +0x0C, packed, NO trailing padding!).
struct __attribute__((packed, aligned(4))) mhi_chan_ctxt {
    uint32_t chcfg;
    uint32_t chtype;
    uint32_t erindex;
    uint64_t rbase;
    uint64_t rlen;
    uint64_t rp;
    uint64_t wp;
};

struct __attribute__((packed, aligned(4))) mhi_event_ctxt {
    uint32_t intmod;
    uint32_t ertype;
    uint32_t msivec;
    uint64_t rbase;
    uint64_t rlen;
    uint64_t rp;
    uint64_t wp;
};

struct __attribute__((packed, aligned(4))) mhi_cmd_ctxt {
    uint32_t rsvd0[3];
    uint64_t rbase;
    uint64_t rlen;
    uint64_t rp;
    uint64_t wp;
};

struct mhi_ring_elem {
    uint64_t ptr;
    uint32_t dword[2];
};

struct bhie_vec_entry {
    uint64_t addr;
    uint64_t size;
};

struct ath11k_ce_srng_src_desc {
    uint32_t buffer_addr_low;
    uint32_t buffer_addr_high;
    uint32_t info0;
    uint32_t info1;
};

struct ath11k_ce_srng_dst_desc {
    uint32_t buffer_addr_low;
    uint32_t buffer_addr_high;
    uint32_t info0;
    uint32_t info1;
};

struct hal_ce_srng_dest_desc {
    uint32_t buffer_addr_low;
    uint32_t buffer_addr_high;
};

struct hal_ce_srng_dst_status_desc {
    uint32_t info0;
    uint32_t info1;
    uint32_t info2;
    uint32_t info3;
};

struct qca6390_dp_tcl_desc {
    uint32_t buf_addr_lo;
    uint32_t buf_addr_hi;
    uint32_t info0;
    uint32_t info1;
};

struct qca6390_dp_reo_desc {
    uint32_t buf_addr_lo;
    uint32_t buf_addr_hi;
    uint32_t info0;
    uint32_t info1;
};

struct qca6390_dma_buf {
    void *cpu;
    uint64_t iova;
    size_t size;
    void *handle;
    void *map_handle;
};

struct qca6390_bus_ops {
    void *ctx;
    uint32_t (*bar0_read32)(void *ctx, uint32_t offset);
    void (*bar0_write32)(void *ctx, uint32_t offset, uint32_t val);
    int (*dma_alloc)(void *ctx, size_t size, struct qca6390_dma_buf *out);
    void (*dma_free)(void *ctx, struct qca6390_dma_buf *buf);
    void (*delay_ms)(void *ctx, unsigned ms);
};

struct qca6390_qrtr_msg {
    uint8_t version;
    uint8_t type;
    uint8_t flags;
    uint32_t src_node;
    uint32_t src_port;
    uint32_t dst_node;
    uint32_t dst_port;
    uint32_t size;
    uint32_t ctrl_service;
    uint32_t ctrl_instance;
    uint32_t ctrl_node;
    uint32_t ctrl_port;
    const uint8_t *payload;
};

struct qca6390_qmi_mem_seg {
    uint64_t addr;
    uint32_t size;
    uint32_t type;
};

struct qca6390_qmi_wlfw {
    enum qca6390_qmi_state state;
    uint16_t txn_id;
    uint32_t wlfw_node;
    uint32_t wlfw_port;
    uint64_t msa_addr;
    uint32_t msa_size;
    uint32_t board_id;
    uint32_t bdf_offset;
    uint32_t bdf_total;
    uint32_t bdf_seg_id;
    uint64_t m3_addr;
    uint32_t m3_size;
    uint8_t mem_seg_count;
    uint8_t mem_delayed;
    struct qca6390_qmi_mem_seg mem_segs[QCA6390_QMI_MAX_MEM_SEGS];
    int last_result;
    uint16_t last_qmi_err;
    uint16_t last_rx_msg_id;
    uint8_t fail_state;
    uint8_t wlfw_discovered;
    uint16_t last_ind_msg_id;
    uint32_t ind_count;
};

struct qca6390_ce_pipe {
    uint32_t pipe_id;
    uint32_t nentries;
    uint32_t hp;
    uint32_t tp;
    uint32_t hp_reg_off;
    uint32_t tp_reg_off;
    struct qca6390_dma_buf ring;
    uint32_t r0_base;
    uint32_t entry_words;
    volatile uint32_t *tp_shadow_cpu;
    uint64_t tp_shadow_iova;
    struct qca6390_dma_buf status_ring;
    uint32_t status_r0_base;
    uint32_t status_hp_reg_off;
    uint32_t status_tp_reg_off;
    uint32_t status_tp;
    uint32_t status_entry_words;
    volatile uint32_t *status_hp_shadow_cpu;
    uint64_t status_hp_shadow_iova;
    struct qca6390_dma_buf rx_pool;
    uint32_t rx_buf_count;
    uint32_t rx_buf_size;
    uint32_t rx_rp;
    uint32_t rx_wp;
};

struct qca6390_htc_state {
    uint8_t wmi_eid;
    uint8_t htt_eid;
    uint16_t max_msg_size;
    int ready;
    uint16_t target_credits;
    uint16_t credit_size;
    uint8_t ready_rx;
    uint8_t stage;
};

struct qca6390_bss_entry {
    uint8_t bssid[6];
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t channel;
    uint16_t freq_mhz;
    uint16_t beacon_interval;
    uint16_t cap_info;
    int16_t rssi_dbm;
    uint8_t is_wpa2;
    uint8_t rsn_ie_len;
    uint8_t rsn_ie[64];
    uint8_t ie_len;
    uint8_t raw_ies[192];
};

struct qca6390_scan_cache {
    struct qca6390_bss_entry entries[32];
    uint32_t count;
    uint32_t scan_gen;
};

struct qca6390_wpa2_ctx {
    uint8_t pmk[32];
    uint8_t ptk[48];
    uint8_t aa[6];
    uint8_t spa[6];
    uint8_t anonce[32];
    uint8_t snonce[32];
    uint8_t rsn_ie[64];
    uint8_t rsn_ie_len;
    uint8_t ptk_derived;
    uint8_t ptk_installed;
};

struct qca6390_dp_ring {
    uint32_t nentries;
    uint32_t hp;
    uint32_t tp;
    uint32_t hp_reg_off;
    uint32_t tp_reg_off;
    struct qca6390_dma_buf ring;
};

struct qca6390_dp_state {
    int initialized;
    struct qca6390_dp_ring tx_ring;
    struct qca6390_dp_ring rx_ring;
    struct qca6390_dma_buf tx_pool;
    struct qca6390_dma_buf rx_pool;
    struct qca6390_dma_buf tx_bufs[QCA6390_DP_TX_RING_SIZE];
    struct qca6390_dma_buf rx_bufs[QCA6390_DP_RX_RING_SIZE];
    uint32_t tx_packets;
    uint32_t rx_packets;
    uint32_t tx_drops;
    uint32_t rx_drops;
};

struct qca6390_wifi {
    const struct qca6390_bus_ops *ops;
    uint32_t mhi_base;
    uint32_t bhi_base;
    uint32_t bhie_base;
    uint32_t chdb_base;
    uint32_t erdb_base;
    uint32_t mhi_ver;
    enum mhi_ee exec_env;
    enum mhi_state mhi_state;
    int initialized;
    int ipcr_ready;
    struct qca6390_dma_buf ctrl_seg;
    struct qca6390_dma_buf ipcr_tx_ring;
    struct qca6390_dma_buf ipcr_rx_ring;
    struct qca6390_dma_buf fw_buf;
    struct qca6390_dma_buf bhie_vec_buf;
    struct qca6390_dma_buf ipcr_tx_pkt;
    struct qca6390_dma_buf ipcr_rx_bufs[QCA6390_IPCR_RX_BUF_COUNT];
    struct qca6390_dma_buf qmi_mem_bufs[QCA6390_QMI_MAX_MEM_SEGS];
    uint32_t cmd_ring_wp;
    uint32_t ipcr_tx_wp;
    uint32_t ipcr_rx_wp;
    uint32_t ipcr_rx_rp;
    uint32_t ipcr_rx_posted;
    uint32_t qrtr_rx_count;
    uint32_t qrtr_remote_node;
    uint8_t qrtr_hello_rx;
    uint32_t er_rp_idx[QCA6390_MHI_NUM_EVENT_RINGS];
    uint32_t er_wp_idx[QCA6390_MHI_NUM_EVENT_RINGS];
    uint32_t last_cmd_chan;
    uint32_t last_cmd_cc;
    uint32_t last_cmd_ev_dw0;
    uint32_t last_cmd_ev_dw1;
    uint32_t pre_cmd_mhi_st;
    uint32_t last_er0_dw0;
    uint32_t last_er0_dw1;
    uint8_t m0_ev_seen;
    uint8_t ee_ev_seen;
    uint32_t remap_window_base;
    struct qca6390_qmi_wlfw qmi;
    struct qca6390_dma_buf ce_shadow_mem;
    struct qca6390_ce_pipe ce_htc_tx;
    struct qca6390_ce_pipe ce_htc_rx;
    struct qca6390_ce_pipe ce_wmi_tx;
    struct qca6390_ce_pipe ce_wmi_rx;
    struct qca6390_dma_buf htc_tx_buf;
    struct qca6390_dma_buf wmi_tx_buf;
    struct qca6390_htc_state htc;
    uint8_t ce_hw_ready;
    uint8_t wmi_ready;
    uint32_t wmi_evt_count;
    uint32_t last_wmi_evt_id;
    uint32_t wmi_scan_evt_count;
    struct qca6390_dp_state dp;
    uint8_t wlfw_tx_staging[QCA6390_WLFW_TX_STAGING_SIZE];
};

int qca6390_wifi_init(struct qca6390_wifi *dev, const struct qca6390_bus_ops *ops, uint32_t mhi_base);
void qca6390_wifi_deinit(struct qca6390_wifi *dev);

int qca6390_bhi_load_firmware(struct qca6390_wifi *dev, const void *fw_data, size_t fw_size);
int qca6390_bhie_load_segments(struct qca6390_wifi *dev, const void *fw_data, size_t fw_size);
int qca6390_mhi_power_up(struct qca6390_wifi *dev);
int qca6390_mhi_wait_ee(struct qca6390_wifi *dev, enum mhi_ee target_ee, unsigned max_polls);
int qca6390_mhi_setup_ipcr_rings(struct qca6390_wifi *dev);
int qca6390_mhi_start_channel(struct qca6390_wifi *dev, uint32_t chan_id);
int qca6390_mhi_reset_channel(struct qca6390_wifi *dev, uint32_t chan_id);
int qca6390_mhi_poll_event(struct qca6390_wifi *dev, uint32_t er_idx, struct mhi_ring_elem *out_elem);
int qca6390_mhi_send_ipcr(struct qca6390_wifi *dev, const void *data, size_t len);
int qca6390_mhi_post_ipcr_rx_bufs(struct qca6390_wifi *dev);
int qca6390_mhi_poll_ipcr_rx(struct qca6390_wifi *dev, uint8_t *out_buf, size_t cap, size_t *out_len);

uint32_t qca6390_bar0_remap_read32(struct qca6390_wifi *dev, uint32_t soc_addr);
void qca6390_bar0_remap_write32(struct qca6390_wifi *dev, uint32_t soc_addr, uint32_t val);

int qca6390_qrtr_encode_hello(uint8_t *buf, size_t cap, size_t *out_len, uint32_t node_id);
int qca6390_qrtr_encode_data(uint8_t *buf, size_t cap, size_t *out_len,
                             uint32_t src_node, uint32_t src_port,
                             uint32_t dst_node, uint32_t dst_port,
                             const uint8_t *payload, size_t payload_len);
int qca6390_qrtr_parse_packet(const uint8_t *buf, size_t len, struct qca6390_qrtr_msg *out);

void qca6390_qmi_wlfw_init(struct qca6390_qmi_wlfw *qmi, uint32_t wlfw_node, uint32_t wlfw_port,
                           uint64_t msa_addr, uint32_t msa_size);
int qca6390_qmi_wlfw_build_next_req(struct qca6390_qmi_wlfw *qmi, const uint8_t *bdf_data, size_t bdf_size,
                                    uint8_t *out_buf, size_t cap, size_t *out_len);
int qca6390_qmi_wlfw_handle_resp(struct qca6390_qmi_wlfw *qmi, const uint8_t *resp_buf, size_t resp_len);
int qca6390_qmi_wlfw_handle_rx(struct qca6390_qmi_wlfw *qmi, const uint8_t *rx_buf, size_t rx_len);
int qca6390_wlfw_step_rx(struct qca6390_wifi *dev, const uint8_t *pkt, size_t pkt_len,
                         const uint8_t *bdf_data, size_t bdf_size);

int qca6390_ce_init_pipe(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                         uint32_t pipe_id, uint32_t nentries,
                         uint32_t hp_reg_off, uint32_t tp_reg_off);
int qca6390_ce_setup_pipes(struct qca6390_wifi *dev);
int qca6390_ce_send(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                    uint64_t buf_iova, uint16_t len, uint16_t meta_data);
int qca6390_ce_recv_submit(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                           uint64_t buf_iova, uint16_t cap);
int qca6390_ce_poll_rx(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                       uint8_t *out_buf, size_t cap, size_t *out_len);

int qca6390_htc_parse_ready(struct qca6390_htc_state *htc, const uint8_t *buf, size_t len);
int qca6390_htc_encode_connect_svc(uint16_t service_id, uint8_t *buf, size_t cap, size_t *out_len);
int qca6390_htc_parse_connect_resp(struct qca6390_htc_state *htc, uint16_t service_id,
                                   const uint8_t *buf, size_t len);
int qca6390_htc_encode_setup_complete(uint8_t *buf, size_t cap, size_t *out_len);
int qca6390_htc_step_rx(struct qca6390_wifi *dev, const uint8_t *buf, size_t len);
int qca6390_htc_handshake(struct qca6390_wifi *dev, unsigned max_polls);

int qca6390_wmi_encode_init(uint8_t *buf, size_t cap, size_t *out_len, uint32_t abi_ver);
int qca6390_wmi_tlv_encode_init(uint8_t *buf, size_t cap, size_t *out_len, uint32_t abi_ver);
int qca6390_wmi_encode_start_scan(uint8_t *buf, size_t cap, size_t *out_len,
                                  uint32_t scan_id, uint32_t vdev_id, uint32_t freq_mhz);
int qca6390_wmi_tlv_encode_start_scan(uint8_t *buf, size_t cap, size_t *out_len,
                                      uint32_t scan_id, uint32_t vdev_id, uint32_t freq_mhz);
int qca6390_wmi_encode_vdev_create(uint8_t *buf, size_t cap, size_t *out_len,
                                   uint32_t vdev_id, const uint8_t mac[6]);
int qca6390_wmi_tlv_encode_vdev_create(uint8_t *buf, size_t cap, size_t *out_len,
                                       uint32_t vdev_id, const uint8_t mac[6]);
int qca6390_wmi_encode_peer_create(uint8_t *buf, size_t cap, size_t *out_len,
                                   uint32_t vdev_id, const uint8_t peer_mac[6]);
int qca6390_wmi_encode_vdev_start(uint8_t *buf, size_t cap, size_t *out_len,
                                  uint32_t vdev_id, uint32_t freq_mhz,
                                  const uint8_t *ssid, size_t ssid_len);
int qca6390_wmi_encode_peer_assoc(uint8_t *buf, size_t cap, size_t *out_len,
                                  uint32_t vdev_id, const uint8_t peer_mac[6],
                                  uint32_t assoc_id, uint32_t freq_mhz, int is_wpa2);
int qca6390_wmi_encode_vdev_up(uint8_t *buf, size_t cap, size_t *out_len,
                               uint32_t vdev_id, uint32_t assoc_id,
                               const uint8_t bssid[6]);
int qca6390_wmi_encode_vdev_down(uint8_t *buf, size_t cap, size_t *out_len,
                                 uint32_t vdev_id);
int qca6390_wmi_encode_install_key(uint8_t *buf, size_t cap, size_t *out_len,
                                   uint32_t vdev_id, const uint8_t peer_mac[6],
                                   uint32_t key_idx, uint32_t cipher,
                                   const uint8_t *key, size_t key_len);
int qca6390_wmi_trigger_scan(struct qca6390_wifi *dev, uint32_t scan_id, uint32_t vdev_id);

void qca6390_wpa2_derive_pmk(const char *passphrase, size_t pass_len,
                             const uint8_t *ssid, size_t ssid_len,
                             uint8_t out_pmk[32]);
void qca6390_wpa2_derive_ptk(const uint8_t pmk[32],
                             const uint8_t aa[6], const uint8_t spa[6],
                             const uint8_t anonce[32], const uint8_t snonce[32],
                             uint8_t out_ptk[48]);
void qca6390_wpa2_compute_mic(const uint8_t kck[16], const uint8_t *eapol,
                              size_t len, uint8_t out_mic[16]);
int qca6390_wpa2_handle_eapol_rx(struct qca6390_wpa2_ctx *ctx,
                                 const uint8_t *eapol, size_t len,
                                 uint8_t *out_reply, size_t reply_cap,
                                 size_t *out_reply_len);

uint8_t qca6390_freq_to_chan(uint16_t freq_mhz);
int qca6390_parse_mgmt_beacon(const uint8_t *frame, size_t len,
                              uint16_t freq_mhz, int16_t rssi_dbm,
                              struct qca6390_bss_entry *out);
int qca6390_scan_cache_upsert(struct qca6390_scan_cache *cache,
                              const struct qca6390_bss_entry *bss);
int qca6390_wmi_parse_mgmt_rx(const uint8_t *wmi_payload, size_t len,
                              struct qca6390_scan_cache *cache);
int qca6390_wmi_handle_event(struct qca6390_wifi *dev, const uint8_t *wmi_buf, size_t wmi_len,
                             struct qca6390_scan_cache *cache, int *scan_updated);

int qca6390_dp_init(struct qca6390_wifi *dev);
int qca6390_dp_tx_submit(struct qca6390_wifi *dev, const uint8_t *eth_frame, size_t len, uint8_t vdev_id);
int qca6390_dp_rx_poll(struct qca6390_wifi *dev, uint8_t *out_frame, size_t cap, size_t *out_len);
int qca6390_dp_dispatch_rx(struct qca6390_wifi *dev, const uint8_t *eth_frame, size_t len,
                           struct qca6390_wpa2_ctx *wpa2);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_QCA6390_WIFI_H
