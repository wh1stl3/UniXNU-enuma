// SPDX-License-Identifier: BSD-2-Clause-Patent
// SDX55M MHI v1.0, BHI/Sahara, IPCR/QRTR (DMS/NAS/WDS/UIM) & IP_HW0 QMAP/raw-IP protocol layer for enuma.
// Pure-data modem support only (no AUDIO_VOICE_0 / voice path).
#ifndef ENUMA_SDX55_MHI_H
#define ENUMA_SDX55_MHI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Verified against .cache/firmware/fdt-live.dts (qcom,mdm-link-info = "0306_02.01.00").
#define SDX55_PCI_VENDOR_ID             0x17CBu
#define SDX55_PCI_DEVICE_ID             0x0306u
#define SDX55_DEFAULT_BDF               0x0100u
// Matches Linux mhi/host/pci_generic.c for SDX55 (17CB:0306) BAR0 = 4 KiB:
// MHIREGLEN at +0x0000, MHIVER at +0x0008, CHDBOFF/ERDBOFF/BHIOFF/BHIEOFF relative to BAR0.
#define SDX55_DEFAULT_MHI_BASE          0x0000u

// MHI MMIO register offsets (relative to mhi_base in BAR0, aligned with Linux mhi/host/internal.h).
#define SDX55_MHI_REGLEN_OFF            0x0000u
#define SDX55_MHI_VER_OFF               0x0008u
#define SDX55_MHI_CFG_OFF               0x0010u
#define SDX55_MHI_CHDBOFF_OFF           0x0018u
#define SDX55_MHI_ERDBOFF_OFF           0x0020u
#define SDX55_MHI_BHI_OFFSET_REG        0x0028u
#define SDX55_MHI_BHIE_OFFSET_REG       0x002Cu
#define SDX55_MHI_CTRL_OFF              0x0038u
#define SDX55_MHI_STATUS_OFF            0x0048u
#define SDX55_MHI_CCABAP_LOWER_OFF      0x0058u
#define SDX55_MHI_CCABAP_HIGHER_OFF     0x005Cu
#define SDX55_MHI_ECABAP_LOWER_OFF      0x0060u
#define SDX55_MHI_ECABAP_HIGHER_OFF     0x0064u
#define SDX55_MHI_CRCBAP_LOWER_OFF      0x0068u
#define SDX55_MHI_CRCBAP_HIGHER_OFF     0x006Cu
#define SDX55_MHI_CRDB_LOWER_OFF        0x0070u
#define SDX55_MHI_CRDB_HIGHER_OFF       0x0074u
#define SDX55_MHI_CTRLBASE_LOWER_OFF    0x0080u
#define SDX55_MHI_CTRLBASE_HIGHER_OFF   0x0084u
#define SDX55_MHI_CTRLLIMIT_LOWER_OFF   0x0088u
#define SDX55_MHI_CTRLLIMIT_HIGHER_OFF  0x008Cu
#define SDX55_MHI_DATABASE_LOWER_OFF    0x0098u
#define SDX55_MHI_DATABASE_HIGHER_OFF   0x009Cu
#define SDX55_MHI_DATALIMIT_LOWER_OFF   0x00A0u
#define SDX55_MHI_DATALIMIT_HIGHER_OFF  0x00A4u

#define SDX55_MHI_CTRL_RESET_MASK       (1u << 1)
#define SDX55_MHI_CTRL_STATE_SHIFT      8u
#define SDX55_MHI_CTRL_STATE_MASK       (0xFFu << SDX55_MHI_CTRL_STATE_SHIFT)

#define SDX55_MHI_STATUS_READY_MASK     (1u << 0)
#define SDX55_MHI_STATUS_SYSERR_MASK    (1u << 2)
#define SDX55_MHI_STATUS_STATE_SHIFT    8u
#define SDX55_MHI_STATUS_STATE_MASK     (0xFFu << SDX55_MHI_STATUS_STATE_SHIFT)

// BHI register offsets (relative to bhi_base in BAR0).
#define SDX55_BHI_VERSION_OFF           0x0000u
#define SDX55_BHI_IMGADDR_LOW_OFF       0x0008u
#define SDX55_BHI_IMGADDR_HIGH_OFF      0x000Cu
#define SDX55_BHI_IMGSIZE_OFF           0x0010u
#define SDX55_BHI_IMGTXDB_OFF           0x0018u
#define SDX55_BHI_INTVEC_OFF            0x0020u
#define SDX55_BHI_EXECENV_OFF           0x0028u
#define SDX55_BHI_STATUS_OFF            0x002Cu
#define SDX55_BHI_ERRCODE_OFF           0x0030u

#define SDX55_BHI_STATUS_MASK           0xC0000000u
#define SDX55_BHI_STATUS_SUCCESS        0x80000000u
#define SDX55_BHI_STATUS_ERROR          0xC0000000u

enum sdx55_mhi_state {
    SDX55_MHI_STATE_RESET   = 0,
    SDX55_MHI_STATE_READY   = 1,
    SDX55_MHI_STATE_M0      = 2,
    SDX55_MHI_STATE_M1      = 3,
    SDX55_MHI_STATE_M2      = 4,
    SDX55_MHI_STATE_M3      = 5,
    SDX55_MHI_STATE_SYS_ERR = 0xFF,
};

enum sdx55_mhi_ee {
    SDX55_MHI_EE_PBL  = 0,
    SDX55_MHI_EE_SBL  = 1,
    SDX55_MHI_EE_AMSS = 2,
    SDX55_MHI_EE_RDDM = 3,
    SDX55_MHI_EE_FP   = 4,
};

// MHI channels verified from fdt-live.dts (qcom,mhi@0/mhi_channels).
// Data-only channels: Sahara (2/3), EFS (10/11), IPCR/QRTR (20/21), software IP_HW0 (100/101).
#define SDX55_MHI_CHAN_SAHARA_OUT       2u
#define SDX55_MHI_CHAN_SAHARA_IN        3u
#define SDX55_MHI_CHAN_DIAG_OUT         4u
#define SDX55_MHI_CHAN_DIAG_IN          5u
#define SDX55_MHI_CHAN_EFS_OUT          10u
#define SDX55_MHI_CHAN_EFS_IN           11u
#define SDX55_MHI_CHAN_IPCR_OUT         20u
#define SDX55_MHI_CHAN_IPCR_IN          21u
#define SDX55_MHI_CHAN_DUN_OUT          32u
#define SDX55_MHI_CHAN_DUN_IN           33u
#define SDX55_MHI_CHAN_IP_HW0_OUT       100u
#define SDX55_MHI_CHAN_IP_HW0_IN        101u
#define SDX55_MHI_DEV_WAKE_DB_INDEX     127u
#define SDX55_MHI_MAX_CHANNELS          112u
#define SDX55_MHI_NUM_EVENT_RINGS       9u
#define SDX55_MHI_CTRL_RING_ELEMENTS    32u
#define SDX55_MHI_DATA_RING_ELEMENTS    64u
#define SDX55_MHI_EV_CC_SUCCESS         1u
#define SDX55_MHI_EV_CC_EOT             2u
#define SDX55_MHI_EV_CC_OVERFLOW        3u
#define SDX55_MHI_EV_CC_EOB             4u
#define SDX55_MHI_EV_CC_OOB             5u
#define SDX55_MHI_EV_CC_DB_MODE         6u
#define SDX55_MHI_EV_CC_UNDEFINED_ERR   0x10u
#define SDX55_MHI_EV_CC_BAD_TRE         0x11u

// MHI ring types & commands.
#define SDX55_MHI_TRE_TYPE_SHIFT        16u
#define SDX55_MHI_TRE_TYPE_NOOP         1u
#define SDX55_MHI_TRE_TYPE_TRANSFER     2u
#define SDX55_MHI_TRE_TYPE_RESET_CHAN   16u
#define SDX55_MHI_TRE_TYPE_STOP_CHAN    17u
#define SDX55_MHI_TRE_TYPE_START_CHAN   18u
#define SDX55_MHI_TRE_TYPE_STATE_CHG    32u
#define SDX55_MHI_TRE_TYPE_CMD_COMP     33u
#define SDX55_MHI_TRE_TYPE_TX_COMP      34u
#define SDX55_MHI_TRE_TYPE_EE_CHG       64u

#define SDX55_MHI_TRE_CHAIN             (1u << 0)
#define SDX55_MHI_TRE_IEOB              (1u << 8)
#define SDX55_MHI_TRE_IEOT              (1u << 9)
#define SDX55_MHI_TRE_BEI               (1u << 10)

#define SDX55_MHI_CH_TYPE_OUTBOUND      1u
#define SDX55_MHI_CH_TYPE_INBOUND       2u
#define SDX55_MHI_CH_STATE_DISABLED     0u
#define SDX55_MHI_CH_STATE_ENABLED      1u
#define SDX55_MHI_CH_STATE_RUNNING      2u

#define SDX55_MHI_ER_INTMOD_MASK        0xFFFF0000u
#define SDX55_MHI_ER_TYPE_VALID         1u

// Sahara protocol constants (chan 2/3, EE=SBL).
#define SDX55_SAHARA_VERSION            2u
#define SDX55_SAHARA_VERSION_COMPAT     1u
#define SDX55_SAHARA_MODE_IMAGE_TX_PEND 0u
#define SDX55_SAHARA_MODE_MEMORY_DEBUG  2u
#define SDX55_SAHARA_MODE_COMMAND       3u
#define SDX55_SAHARA_STATUS_SUCCESS     0u

#define SDX55_SAHARA_CMD_HELLO          0x01u
#define SDX55_SAHARA_CMD_HELLO_RESP     0x02u
#define SDX55_SAHARA_CMD_READ_DATA      0x03u
#define SDX55_SAHARA_CMD_END_IMAGE_TX   0x04u
#define SDX55_SAHARA_CMD_DONE           0x05u
#define SDX55_SAHARA_CMD_DONE_RESP      0x06u
#define SDX55_SAHARA_CMD_RESET          0x07u
#define SDX55_SAHARA_CMD_RESET_RESP     0x08u
#define SDX55_SAHARA_CMD_MEMORY_DEBUG   0x09u
#define SDX55_SAHARA_CMD_MEMORY_READ    0x0Au
#define SDX55_SAHARA_CMD_CMD_READY      0x0Bu
#define SDX55_SAHARA_CMD_SWITCH_MODE    0x0Cu
#define SDX55_SAHARA_CMD_CMD_EXEC       0x0Du
#define SDX55_SAHARA_CMD_CMD_EXEC_RESP  0x0Eu
#define SDX55_SAHARA_CMD_MEMORY_DEBUG64 0x10u
#define SDX55_SAHARA_CMD_MEMORY_READ64  0x11u
#define SDX55_SAHARA_CMD_READ_DATA_64   0x12u

// QRTR v1 constants (aligned with Linux include/uapi/linux/qrtr.h).
#define SDX55_QRTR_VERSION_1            1u
#define SDX55_QRTR_VERSION_2            3u
#define SDX55_QRTR_HDR_V2_SIZE          16u
#define SDX55_QRTR_PORT_CTRL            0xFFFFFFFEu
#define SDX55_QRTR_TYPE_DATA            1u
#define SDX55_QRTR_TYPE_HELLO           2u
#define SDX55_QRTR_TYPE_BYE             3u
#define SDX55_QRTR_TYPE_NEW_SERVER      4u
#define SDX55_QRTR_TYPE_DEL_SERVER      5u
#define SDX55_QRTR_TYPE_DEL_CLIENT      6u
#define SDX55_QRTR_TYPE_RESUME_TX       7u
#define SDX55_QRTR_TYPE_PING            9u
#define SDX55_QRTR_TYPE_NEW_LOOKUP      10u
#define SDX55_QRTR_HDR_SIZE             32u
#define SDX55_QRTR_CTRL_PKT_SIZE        20u

// QMI services required for SDX55M data + SIM + SMS (WMS) + RAM-backed RMTFS.
#define SDX55_QMI_SVC_WDS               0x01u
#define SDX55_QMI_SVC_DMS               0x02u
#define SDX55_QMI_SVC_NAS               0x03u
#define SDX55_QMI_SVC_QOS               0x04u
#define SDX55_QMI_SVC_WMS               0x05u
#define SDX55_QMI_SVC_UIM               0x0Bu
#define SDX55_QMI_SVC_RMTFS             0x0Eu
#define SDX55_QMI_SVC_LOC               0x10u
#define SDX55_QMI_SVC_WDA               0x1Au
#define SDX55_QMI_SVC_DPM               0x2Fu

#define SDX55_SVC_BIT_WDS               (1u << 0)
#define SDX55_SVC_BIT_DMS               (1u << 1)
#define SDX55_SVC_BIT_NAS               (1u << 2)
#define SDX55_SVC_BIT_UIM               (1u << 3)
#define SDX55_SVC_BIT_WDA               (1u << 4)
#define SDX55_SVC_BIT_DPM               (1u << 5)
#define SDX55_SVC_BIT_WMS               (1u << 6)
#define SDX55_SVC_BIT_RMTFS             (1u << 7)
#define SDX55_SVC_BIT_LOC               (1u << 8)
#define SDX55_SVC_CORE_MASK             (SDX55_SVC_BIT_WDS | SDX55_SVC_BIT_DMS | SDX55_SVC_BIT_NAS | SDX55_SVC_BIT_UIM)
#define SDX55_SVC_SMS_READY_MASK        (SDX55_SVC_CORE_MASK | SDX55_SVC_BIT_WMS)

// QMAP / QMAPv4 framing constants.
#define SDX55_QMAP_HDR_SIZE             4u
#define SDX55_QMAP_CSUM_TRAILER_LEN     8u
#define SDX55_QMAP_CMD_FLAG             0x80u
#define SDX55_QMAP_NEXT_HDR_FLAG        0x40u
#define SDX55_QMAP_PAD_MASK             0x3Fu
#define SDX55_QMAP_MAX_PKT_SIZE         32768u

// Error codes.
#define SDX55_OK                        0
#define SDX55_ERR_PARAM                 (-1)
#define SDX55_ERR_TIMEOUT               (-2)
#define SDX55_ERR_STATE                 (-3)
#define SDX55_ERR_IO                    (-4)
#define SDX55_ERR_NOMEM                 (-5)
#define SDX55_ERR_PROTO                 (-6)

struct sdx55_dma_buf {
    void *cpu;
    uint64_t iova;
    size_t size;
    void *handle;
    void *map_handle;
};

struct sdx55_bus_ops {
    void *ctx;
    uint32_t (*bar0_read32)(void *ctx, uint32_t off);
    void (*bar0_write32)(void *ctx, uint32_t off, uint32_t val);
    int (*dma_alloc)(void *ctx, size_t size, struct sdx55_dma_buf *out);
    void (*dma_free)(void *ctx, struct sdx55_dma_buf *buf);
    void (*delay_ms)(void *ctx, unsigned ms);
    void (*dma_sync)(void *ctx, void *addr, size_t len);
};

// MHI v1.0 hardware context layouts (16-byte TREs, exact 44-byte / 0x2C contexts matching
// Linux drivers/bus/mhi/common.h; rbase/rlen/rp/wp start at +0x0C, packed, NO trailing padding).
struct sdx55_mhi_tre {
    uint64_t ptr;
    uint32_t dword0;
    uint32_t dword1;
};

struct __attribute__((packed, aligned(4))) sdx55_mhi_chan_ctxt {
    uint32_t chcfg;
    uint32_t chtype;
    uint32_t erindex;
    uint64_t rbase;
    uint64_t rlen;
    uint64_t rp;
    uint64_t wp;
};

struct __attribute__((packed, aligned(4))) sdx55_mhi_ev_ctxt {
    uint32_t intmod;
    uint32_t ertype;
    uint32_t msivec;
    uint64_t rbase;
    uint64_t rlen;
    uint64_t rp;
    uint64_t wp;
};

struct __attribute__((packed, aligned(4))) sdx55_mhi_cmd_ctxt {
    uint32_t rsvd[3];
    uint64_t rbase;
    uint64_t rlen;
    uint64_t rp;
    uint64_t wp;
};

#ifdef __cplusplus
static_assert(sizeof(struct sdx55_mhi_chan_ctxt) == 44, "sdx55_mhi_chan_ctxt must be 44 bytes");
static_assert(sizeof(struct sdx55_mhi_ev_ctxt) == 44, "sdx55_mhi_ev_ctxt must be 44 bytes");
static_assert(sizeof(struct sdx55_mhi_cmd_ctxt) == 44, "sdx55_mhi_cmd_ctxt must be 44 bytes");
#else
_Static_assert(sizeof(struct sdx55_mhi_chan_ctxt) == 44, "sdx55_mhi_chan_ctxt must be 44 bytes");
_Static_assert(offsetof(struct sdx55_mhi_chan_ctxt, rbase) == 0x0Cu, "chan_ctxt.rbase offset");
_Static_assert(offsetof(struct sdx55_mhi_chan_ctxt, rlen) == 0x14u, "chan_ctxt.rlen offset");
_Static_assert(offsetof(struct sdx55_mhi_chan_ctxt, rp) == 0x1Cu, "chan_ctxt.rp offset");
_Static_assert(offsetof(struct sdx55_mhi_chan_ctxt, wp) == 0x24u, "chan_ctxt.wp offset");
_Static_assert(sizeof(struct sdx55_mhi_ev_ctxt) == 44, "sdx55_mhi_ev_ctxt must be 44 bytes");
_Static_assert(sizeof(struct sdx55_mhi_cmd_ctxt) == 44, "sdx55_mhi_cmd_ctxt must be 44 bytes");
#endif

struct sdx55_mhi_ring {
    struct sdx55_dma_buf ring_buf;
    struct sdx55_dma_buf *pkt_bufs;
    size_t nelem;
    size_t wp_idx;
    size_t rp_idx;
    uint32_t db_off;
    uint32_t er_index;
    int configured;
    int started;
};

struct sdx55_qrtr_pkt {
    uint8_t type;
    uint32_t src_node;
    uint32_t src_port;
    uint32_t confirm_rx;
    uint32_t dst_node;
    uint32_t dst_port;
    const uint8_t *payload;
    uint32_t payload_len;
};

#define SDX55_QRTR_MAX_SERVERS 128u
struct sdx55_qrtr_server {
    uint32_t service;
    uint32_t version_instance;
    uint32_t node;
    uint32_t port;
    uint8_t active;
};

#define SDX55_SAHARA_MAX_LOGGED_IMAGES 16u
#define SDX55_SAHARA_MAX_RETRIES       2u

struct sdx55_sahara_retry_state {
    uint32_t attempts;
    uint32_t retries;
    int last_rc;
};

struct sdx55_sahara_state {
    uint32_t mode;
    uint32_t active_image;
    uint64_t bytes_sent;
    uint32_t req_image_ids[SDX55_SAHARA_MAX_LOGGED_IMAGES];
    uint32_t req_image_count;
    uint32_t images_completed;
    int hello_done;
    int image_done;
    int cmd_ready;
    int reset_done;
};

typedef int (*sdx55_sahara_image_fn)(void *ctx, uint32_t image_id, const uint8_t **out_data, size_t *out_size);
typedef int (*sdx55_sahara_read_fn)(void *ctx, uint32_t image_id, uint64_t offset, void *buf, size_t len);
typedef int (*sdx55_sahara_send_fn)(void *ctx, const void *buf, size_t len);
typedef int (*sdx55_qmap_ip_fn)(void *ctx, uint32_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len, uint32_t ip_version);

#define SDX55_MHI_CTRL_RING_POOL_BYTES  65536u

struct sdx55_mhi_modem {
    const struct sdx55_bus_ops *ops;
    uint32_t mhi_base;
    uint32_t bhi_base;
    uint32_t bhie_base;
    uint32_t chdb_base;
    uint32_t erdb_base;
    uint32_t mhi_ver;
    enum sdx55_mhi_ee exec_env;
    enum sdx55_mhi_state mhi_state;
    int initialized;

    struct sdx55_dma_buf chan_ctxt_buf;
    struct sdx55_dma_buf ev_ctxt_buf;
    struct sdx55_dma_buf cmd_ctxt_buf;
    struct sdx55_dma_buf ctrl_ring_pool;
    size_t ctrl_ring_pool_off;
    struct sdx55_mhi_ring cmd_ring;
    struct sdx55_mhi_ring ev_rings[SDX55_MHI_NUM_EVENT_RINGS];
    struct sdx55_mhi_ring chan_rings[SDX55_MHI_MAX_CHANNELS];

    struct sdx55_sahara_state sahara;
    struct sdx55_qrtr_server servers[SDX55_QRTR_MAX_SERVERS];
    uint32_t discovered_svc_mask;
    uint32_t pre_cmd_mhi_st;
    uint32_t last_er0_dw0;
    uint32_t last_er0_dw1;
    uint32_t last_cmd_chan;
    uint32_t last_cmd_cc;
    uint32_t last_bhi_status;
    uint32_t last_bhi_errcode;
    uint32_t rx_packets;
    uint32_t tx_packets;
    uint32_t last_rx_cc;
    uint32_t rx_nomem_cnt;
    uint32_t qmap_rx_packets;
    uint32_t qmap_tx_packets;
    uint32_t bar0_inaccessible;
    uint32_t last_mhi_status;
    uint32_t m1_ev_cnt;
    uint32_t m2_wr_cnt;
    uint32_t m0_timeout_cnt;
};

// MHI initialization, BHI & Sahara.
int sdx55_mhi_init(struct sdx55_mhi_modem *dev, const struct sdx55_bus_ops *ops, uint32_t mhi_base);
void sdx55_mhi_deinit(struct sdx55_mhi_modem *dev);
int sdx55_mhi_reset_and_ready(struct sdx55_mhi_modem *dev);
int sdx55_mhi_power_up(struct sdx55_mhi_modem *dev);
int sdx55_mhi_wait_exec_env(struct sdx55_mhi_modem *dev, enum sdx55_mhi_ee target_ee,
                            unsigned timeout_polls);
int sdx55_mhi_reenter_amss(struct sdx55_mhi_modem *dev, unsigned timeout_polls);
int sdx55_mhi_is_syserr(const struct sdx55_mhi_modem *dev);
void sdx55_mhi_poll_state(struct sdx55_mhi_modem *dev);
uint32_t sdx55_mhi_read_status(const struct sdx55_mhi_modem *dev);
int sdx55_bhi_load_image(struct sdx55_mhi_modem *dev, const void *image, size_t size);
void sdx55_sahara_retry_init(struct sdx55_sahara_retry_state *st);
int sdx55_sahara_retry_on_fail(struct sdx55_sahara_retry_state *st, int rc);
int sdx55_sahara_handle_rx_stream(struct sdx55_mhi_modem *dev, const uint8_t *rx_buf, size_t rx_len,
                                  sdx55_sahara_read_fn read_image, void *read_ctx,
                                  sdx55_sahara_send_fn send_chunk, void *send_ctx,
                                  uint8_t *tx_scratch, size_t tx_cap);
int sdx55_sahara_handle_rx(struct sdx55_mhi_modem *dev, const uint8_t *rx_buf, size_t rx_len,
                           sdx55_sahara_image_fn get_image, void *image_ctx,
                           uint8_t *tx_out, size_t tx_cap, size_t *tx_len);

// RAM-only Sahara MEMORY_DEBUG (mode=2) EFS sync state machine (MHI chan 10/11).
// HARD SAFETY INVARIANT: drains received bytes in volatile RAM only; ZERO UFS writes.
#define SDX55_EFS_SYNC_MAX_ENTRIES      16u
#define SDX55_EFS_SYNC_TBL_BUF_SIZE     1024u
#define SDX55_EFS_SYNC_MAX_CHUNK        16384u
#define SDX55_EFS_SYNC_MAX_ENTRY_LEN    (8u * 1024u * 1024u)

enum sdx55_efs_sync_phase {
    SDX55_EFS_SYNC_IDLE            = 0,
    SDX55_EFS_SYNC_WAIT_MEM_DBG    = 1,
    SDX55_EFS_SYNC_READ_TBL        = 2,
    SDX55_EFS_SYNC_READ_REGION     = 3,
    SDX55_EFS_SYNC_WAIT_RESET_RESP = 4,
};

typedef void (*sdx55_efs_sink_fn)(void *ctx, const char *filename, uint64_t offset,
                                  const uint8_t *data, size_t len);

struct sdx55_efs_sync_state {
    uint32_t state;
    uint8_t  is64;
    uint64_t tbl_addr;
    uint64_t tbl_len;
    uint64_t tbl_got;
    uint32_t entry_count;
    uint32_t entry_idx;
    uint64_t entries_addr[SDX55_EFS_SYNC_MAX_ENTRIES];
    uint64_t entries_len[SDX55_EFS_SYNC_MAX_ENTRIES];
    uint64_t cur_off;
    uint64_t cur_req_rem;
    uint32_t hello_cnt;
    uint32_t sync_ok_cnt;
    uint32_t err_cnt;
    uint32_t total_bytes;
    char     last_filename[24];
    sdx55_efs_sink_fn sink_fn;
    void    *sink_ctx;
    uint8_t  tbl_buf[SDX55_EFS_SYNC_TBL_BUF_SIZE];
};

void sdx55_efs_sync_init(struct sdx55_efs_sync_state *st);
int sdx55_efs_sync_handle_rx(struct sdx55_efs_sync_state *st,
                             const uint8_t *rx_buf, size_t rx_len,
                             sdx55_sahara_send_fn send_fn, void *send_ctx);

// Read-only HDLC DIAG_NV_READ_F (0x26), EFS2_STAT (0x4B/0x13/0x000F), and CM_STATE_INFO (0x4B/0x04/0x0000).
#define SDX55_DIAG_CMD_NV_READ_F        0x26u
#define SDX55_DIAG_CMD_SUBSYS_F         0x4Bu
#define SDX55_DIAG_SUBSYS_CM            0x0Fu
#define SDX55_DIAG_CM_STATE_INFO        0x0000u
#define SDX55_DIAG_SUBSYS_FS            0x13u
#define SDX55_DIAG_CMD_EXT_MSG_F        0x79u
#define SDX55_DIAG_CMD_EXT_MSG_CFG_F    0x7Du
#define SDX55_DIAG_CMD_EXT_MSG_TERSE_F  0x92u
#define SDX55_DIAG_CMD_QSR_EXT_MSG_F    0x98u
#define SDX55_DIAG_CMD_QSR4_EXT_MSG_F   0x99u
int sdx55_diag_encode_msg_set_all_masks(uint8_t *out, size_t cap, size_t *out_len, uint32_t rt_mask);
int sdx55_diag_encode_msg_set_rt_mask(uint8_t *out, size_t cap, size_t *out_len,
                                      uint16_t ssid_first, uint16_t ssid_last, uint32_t rt_mask);
int sdx55_diag_decode_ext_msg(const uint8_t *frame, size_t len,
                              uint16_t *out_ssid, uint16_t *out_line,
                              char *out_text, size_t text_cap);
int sdx55_diag_decode_qsr_hdr(const uint8_t *frame, size_t len,
                              uint8_t *out_op, uint16_t *out_ssid,
                              uint16_t *out_line, uint32_t *out_hash);
int sdx55_diag_is_ext_msg_terse(const uint8_t *frame, size_t len);
#define SDX55_DIAG_EFS2_OPEN            0x0002u
#define SDX55_DIAG_EFS2_READ            0x0003u
#define SDX55_DIAG_EFS2_CLOSE           0x0004u
#define SDX55_DIAG_EFS2_OPENDIR         0x000Bu
#define SDX55_DIAG_EFS2_READDIR         0x000Cu
#define SDX55_DIAG_EFS2_CLOSEDIR        0x000Du
#define SDX55_DIAG_EFS2_STAT            0x000Fu
#define SDX55_DIAG_EFS2_GET             0x0028u
int sdx55_diag_encode_nv_read(uint8_t *out, size_t cap, size_t *out_len, uint16_t nv_item);
int sdx55_diag_decode_nv_read(const uint8_t *frame, size_t len,
                              uint16_t *out_item, uint16_t *out_status, uint64_t *out_u64);
int sdx55_diag_encode_efs2_stat(uint8_t *out, size_t cap, size_t *out_len, const char *path);
int sdx55_diag_decode_efs2_stat(const uint8_t *frame, size_t len,
                              int32_t *out_errno, uint32_t *out_mode, uint32_t *out_size);
int sdx55_diag_encode_efs2_open_ro(uint8_t *out, size_t cap, size_t *out_len, const char *path);
int sdx55_diag_decode_efs2_open(const uint8_t *frame, size_t len,
                              int32_t *out_fd, int32_t *out_errno);
int sdx55_diag_encode_efs2_read(uint8_t *out, size_t cap, size_t *out_len,
                              int32_t fd, uint32_t nbytes, uint32_t offset);
int sdx55_diag_decode_efs2_read(const uint8_t *frame, size_t len,
                              int32_t *out_fd, uint32_t *out_nbytes, int32_t *out_errno,
                              uint8_t *out_buf, size_t buf_cap);
int sdx55_diag_encode_efs2_close(uint8_t *out, size_t cap, size_t *out_len, int32_t fd);
int sdx55_diag_encode_efs2_opendir(uint8_t *out, size_t cap, size_t *out_len, const char *path);
int sdx55_diag_decode_efs2_opendir(const uint8_t *frame, size_t len,
                                 uint32_t *out_dirp, int32_t *out_errno);
int sdx55_diag_encode_efs2_readdir(uint8_t *out, size_t cap, size_t *out_len,
                                 uint32_t dirp, uint32_t seqno);
int sdx55_diag_decode_efs2_readdir(const uint8_t *frame, size_t len,
                                 uint32_t *out_seqno, int32_t *out_errno,
                                 uint32_t *out_type, char *out_name, size_t name_cap);
int sdx55_diag_encode_efs2_closedir(uint8_t *out, size_t cap, size_t *out_len, uint32_t dirp);
int sdx55_diag_encode_efs2_get(uint8_t *out, size_t cap, size_t *out_len,
                             uint16_t seq, uint32_t max_bytes, const char *path);
int sdx55_diag_decode_efs2_get(const uint8_t *frame, size_t len,
                             uint16_t *out_seq, int32_t *out_errno,
                             uint32_t *out_nbytes, uint32_t *out_first_u32);
int sdx55_diag_encode_cm_state(uint8_t *out, size_t cap, size_t *out_len);
int sdx55_diag_decode_cm_state(const uint8_t *frame, size_t len,
                             uint32_t *out_oprt_mode, uint32_t *out_sys_mode, uint32_t *out_srv_status);

// MHI channels (Sahara, EFS, IPCR, IP_HW0).
int sdx55_mhi_setup_channel_pair_ex(struct sdx55_mhi_modem *dev, uint32_t out_chan, uint32_t in_chan,
                                    uint32_t out_er, uint32_t in_er, size_t nelem,
                                    size_t tx_buf_size, size_t rx_buf_size);
int sdx55_mhi_setup_channel_pair(struct sdx55_mhi_modem *dev, uint32_t out_chan, uint32_t in_chan,
                                 uint32_t out_er, uint32_t in_er, size_t nelem, size_t rx_buf_size);
int sdx55_mhi_setup_sahara_rings(struct sdx55_mhi_modem *dev);
int sdx55_mhi_setup_efs_rings(struct sdx55_mhi_modem *dev);
int sdx55_mhi_setup_dun_rings(struct sdx55_mhi_modem *dev);
int sdx55_mhi_setup_diag_rings(struct sdx55_mhi_modem *dev);
int sdx55_mhi_setup_ipcr_rings(struct sdx55_mhi_modem *dev);
int sdx55_mhi_setup_ip_hw0_rings(struct sdx55_mhi_modem *dev);
int sdx55_mhi_start_channel(struct sdx55_mhi_modem *dev, uint32_t chan);
int sdx55_mhi_send_chan(struct sdx55_mhi_modem *dev, uint32_t chan, const void *buf, size_t len);
int sdx55_mhi_poll_chan_rx(struct sdx55_mhi_modem *dev, uint32_t chan, uint32_t er_idx,
                           uint8_t *out, size_t cap, size_t *out_len);

// QRTR v1 & service discovery (DMS/NAS/WDS/UIM).
int sdx55_qrtr_encode(uint8_t *out, size_t cap, size_t *out_len,
                      uint8_t type, uint32_t src_node, uint32_t src_port,
                      uint32_t dst_node, uint32_t dst_port,
                      const void *payload, uint32_t payload_len);
int sdx55_qrtr_encode_v2(uint8_t *out, size_t cap, size_t *out_len,
                         uint8_t type, uint32_t src_node, uint32_t src_port,
                         uint32_t dst_node, uint32_t dst_port,
                         const void *payload, uint32_t payload_len);
int sdx55_qrtr_encode_hello(uint8_t *out, size_t cap, size_t *out_len, uint32_t local_node);
int sdx55_qrtr_encode_del_client(uint8_t *out, size_t cap, size_t *out_len,
                                 uint32_t local_node, uint32_t local_port);
int sdx55_qrtr_encode_new_lookup(uint8_t *out, size_t cap, size_t *out_len,
                                 uint32_t local_node, uint32_t service, uint32_t version_instance);
int sdx55_qrtr_encode_resume_tx(uint8_t *out, size_t cap, size_t *out_len,
                                uint32_t local_node, uint32_t remote_node,
                                uint32_t dst_node, uint32_t dst_port);
int sdx55_qrtr_decode(const uint8_t *pkt, size_t len, struct sdx55_qrtr_pkt *out);
int sdx55_qrtr_ctrl_process(struct sdx55_mhi_modem *dev, const struct sdx55_qrtr_pkt *pkt,
                            uint32_t *out_event_type, struct sdx55_qrtr_server *out_srv);
int sdx55_qrtr_core_services_ready(const struct sdx55_mhi_modem *dev);

// QMAP / QMAPv4 / raw-IP framing for IP_HW0 (chan 100/101).
int sdx55_qmap_encode(uint8_t *out, size_t cap, size_t *out_len,
                      uint32_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len);
int sdx55_qmap_decode_iter_ex(const uint8_t *buf, size_t len, int has_dl_csum,
                              sdx55_qmap_ip_fn on_ip, void *ctx);
int sdx55_qmap_decode_iter(const uint8_t *buf, size_t len, sdx55_qmap_ip_fn on_ip, void *ctx);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_SDX55_MHI_H
