// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C SM8250-AC (enuma) DWC3 High-Speed USB 2.0 Device HAL + CDC-ACM protocol engine.
// Zero XNU/IOKit dependencies so it compiles cleanly on host Linux for ASan/UBSan unit tests.
#ifndef SM8250_DWC3_H
#define SM8250_DWC3_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// --- Verified SM8250-AC (enuma) hardware physical addresses (from fdt-live.dts) ---
#define SM8250_USB0_DWC3_PHYS          0x0A600000ULL
#define SM8250_USB0_DWC3_SIZE          0x00010000ULL  // Global 0xC100, EventBuf 0xC400, Device 0xC700
#define SM8250_USB0_QSCRATCH_PHYS      0x0A6F8800ULL
#define SM8250_USB0_QSCRATCH_SIZE      0x00000400ULL
#define SM8250_USB0_HSPHY_PHYS         0x088E3000ULL  // qcom,usb-hsphy-snps-femto (HS-only)
#define SM8250_USB0_HSPHY_SIZE         0x00001000ULL
#define SM8250_USB0_DWC3_SPI           133u
#define SM8250_USB0_DWC3_INTID         165u
#define SM8250_APPS_SMMU_PHYS          0x15000000ULL
#define SM8250_APPS_SMMU_SIZE          0x00100000ULL
#define SM8250_USB0_SMMU_SID           0x0000u

// --- ARM SMMUv2 GR0 / CB register offsets (shared apps_smmu@15000000) ---
#define SM8250_SMMU_GR0_IDR0           0x0020u
#define SM8250_SMMU_GR0_IDR1           0x0024u
#define SM8250_SMMU_GR0_SMR(n)         (0x0800u + ((n) * 4u))
#define SM8250_SMMU_GR0_S2CR(n)        (0x0C00u + ((n) * 4u))
#define SM8250_SMMU_MAX_SMR            128u
#define SM8250_SMMU_SMR_VALID          (1u << 31)
#define SM8250_SMMU_SMR_ID_MASK        0x7FFFu
#define SM8250_SMMU_SMR_MASK_SHIFT     16u
#define SM8250_SMMU_S2CR_TYPE_SHIFT    16u
#define SM8250_SMMU_S2CR_TYPE_MASK     (3u << 16)
#define SM8250_SMMU_S2CR_TYPE_TRANS    (0u << 16)
#define SM8250_SMMU_S2CR_TYPE_BYPASS   (1u << 16)
#define SM8250_SMMU_S2CR_TYPE_FAULT    (2u << 16)
#define SM8250_SMMU_S2CR_EXIDVALID     (1u << 10)
#define SM8250_SMMU_S2CR_CBNDX_MASK    0xFFu
#define SM8250_SMMU_CB_SCTLR_OFF       0x0000u
#define SM8250_SMMU_CB_SCTLR_M         (1u << 0)

// --- DWC3 Global Registers (offset from SM8250_USB0_DWC3_PHYS) ---
#define DWC3_GSBUSCFG0                 0xC100u
#define DWC3_GSBUSCFG1                 0xC104u
#define DWC3_GCTL                      0xC110u
#define DWC3_GSTS                      0xC118u
#define DWC3_GSNPSID                   0xC120u
#define DWC3_GHWPARAMS0                0xC140u
#define DWC3_GHWPARAMS1                0xC144u
#define DWC3_GUSB2PHYCFG0              0xC200u
#define DWC3_GEVNTADRLO0               0xC400u
#define DWC3_GEVNTADRHI0               0xC404u
#define DWC3_GEVNTSIZ0                 0xC408u
#define DWC3_GEVNTCOUNT0               0xC40Cu

#define DWC3_GCTL_DSBLCLKGTNG          (1u << 0)
#define DWC3_GCTL_SCALEDOWN_MASK       (3u << 4)
#define DWC3_GCTL_PRTCAPDIR_SHIFT      12u
#define DWC3_GCTL_PRTCAPDIR_MASK       (3u << 12)
#define DWC3_GCTL_PRTCAP_DEVICE        (2u << 12)

#define DWC3_GEVNTSIZ_INTMASK          (1u << 31)
#define DWC3_GEVNTCOUNT_MASK           0xFFFCu

// --- DWC3 Device Registers ---
#define DWC3_DCFG                      0xC700u
#define DWC3_DCTL                      0xC704u
#define DWC3_DEVTEN                    0xC708u
#define DWC3_DSTS                      0xC70Cu
#define DWC3_DALEPENA                  0xC720u

#define DWC3_DCFG_DEVSPD_MASK          0x7u
#define DWC3_DCFG_DEVSPD_HS            0x0u
#define DWC3_DCFG_DEVSPD_FS            0x1u
#define DWC3_DCFG_DEVADDR_SHIFT        3u
#define DWC3_DCFG_DEVADDR_MASK         (0x7Fu << 3)
#define DWC3_DCFG_NUMP_SHIFT           17u
#define DWC3_DCFG_NUMP_MASK            (0x1Fu << 17)

#define DWC3_DCTL_CSFTRST              (1u << 30)
#define DWC3_DCTL_RUN_STOP             (1u << 31)

#define DWC3_DEVTEN_DISCONNEVTEN       (1u << 0)
#define DWC3_DEVTEN_USBRSTEN           (1u << 1)
#define DWC3_DEVTEN_CONNECTDONEEN      (1u << 2)
#define DWC3_DEVTEN_ULSTCNGEN          (1u << 3)
#define DWC3_DEVTEN_DEFAULT_MASK       (DWC3_DEVTEN_DISCONNEVTEN | DWC3_DEVTEN_USBRSTEN | \
                                        DWC3_DEVTEN_CONNECTDONEEN)

#define DWC3_DSTS_CONNECTSPD_MASK      0x7u
#define DWC3_DSTS_DEVCTRLHLT           (1u << 22)

// --- DWC3 Physical Endpoint Command Registers ---
#define DWC3_DEPCMDPAR2(n)             (0xC800u + ((n) * 0x10u))
#define DWC3_DEPCMDPAR1(n)             (0xC804u + ((n) * 0x10u))
#define DWC3_DEPCMDPAR0(n)             (0xC808u + ((n) * 0x10u))
#define DWC3_DEPCMD(n)                 (0xC80Cu + ((n) * 0x10u))

#define DWC3_DEPCMD_SETEPCONFIG        1u
#define DWC3_DEPCMD_SETTRANSFRESOURCE  2u
#define DWC3_DEPCMD_GETEPSTATE         3u
#define DWC3_DEPCMD_SETSTALL           4u
#define DWC3_DEPCMD_CLEARSTALL         5u
#define DWC3_DEPCMD_STARTTRANSFER      6u
#define DWC3_DEPCMD_UPDATETRANSFER     7u
#define DWC3_DEPCMD_ENDTRANSFER        8u
#define DWC3_DEPCMD_STARTCFG           9u

#define DWC3_DEPCMD_CMDIOC             (1u << 8)
#define DWC3_DEPCMD_CMDACT             (1u << 10)
#define DWC3_DEPCMD_HIPRI_FORCERM      (1u << 11)
#define DWC3_DEPCMD_STATUS_SHIFT       12u
#define DWC3_DEPCMD_STATUS_MASK        (0xFu << 12)
#define DWC3_DEPCMD_PARAM_SHIFT        16u
#define DWC3_DEPCMD_PARAM_MASK         (0x7Fu << 16)

// Physical endpoint indices
#define DWC3_DEP_EP0_OUT               0u
#define DWC3_DEP_EP0_IN                1u
#define DWC3_DEP_BULK_OUT              2u  // USB EP1 OUT (0x01)
#define DWC3_DEP_BULK_IN               3u  // USB EP1 IN  (0x81)
#define DWC3_DEP_INT_IN                5u  // USB EP2 IN  (0x82)

// --- DWC3 Event Bitfields ---
#define DWC3_EVT_IS_DEVT(e)            (((e) & 1u) != 0u)
#define DWC3_DEVT_SUBTYPE(e)           (((e) >> 1) & 0x7Fu)
#define DWC3_DEVT_TYPE(e)              (((e) >> 8) & 0xFu)
#define DWC3_DEVT_DISCONN              0u
#define DWC3_DEVT_USBRST               1u
#define DWC3_DEVT_CONNECTDONE          2u
#define DWC3_DEVT_ULSTCNGEN            3u

#define DWC3_DEPEVT_EPNUM(e)           (((e) >> 1) & 0x1Fu)
#define DWC3_DEPEVT_TYPE(e)            (((e) >> 6) & 0xFu)
#define DWC3_DEPEVT_STATUS(e)          (((e) >> 12) & 0xFu)
#define DWC3_DEPEVT_XFERCOMPLETE       1u
#define DWC3_DEPEVT_XFERINPROGRESS     2u
#define DWC3_DEPEVT_XFERNOTREADY       3u
#define DWC3_DEPEVT_EPCMDCMPLT         7u
#define DWC3_DEPEVT_STATUS_CTRL_DATA   1u
#define DWC3_DEPEVT_STATUS_CTRL_STATUS 2u

// --- DWC3 TRB (16 bytes, 16-byte aligned) ---
struct sm8250_dwc3_trb {
    uint32_t bpl;
    uint32_t bph;
    uint32_t size;
    uint32_t ctrl;
};

#define DWC3_TRB_SIZE_MASK             0x00FFFFFFu
#define DWC3_TRB_CTRL_HWO              (1u << 0)
#define DWC3_TRB_CTRL_LST              (1u << 1)
#define DWC3_TRB_CTRL_CHN              (1u << 2)
#define DWC3_TRB_CTRL_CSP              (1u << 3)
#define DWC3_TRB_CTRL_TRBCTL_SHIFT     4u
#define DWC3_TRB_CTRL_ISP_IMI          (1u << 10)
#define DWC3_TRB_CTRL_IOC              (1u << 11)

#define DWC3_TRBCTL_NORMAL             (1u << 4)
#define DWC3_TRBCTL_CONTROL_SETUP      (2u << 4)
#define DWC3_TRBCTL_CONTROL_STATUS2    (3u << 4)
#define DWC3_TRBCTL_CONTROL_STATUS3    (4u << 4)
#define DWC3_TRBCTL_CONTROL_DATA       (5u << 4)

// --- CDC-ACM USB Identity & Constants ---
#define ENUMA_USB_VID                  0x1209u
#define ENUMA_USB_PID                  0x316Du
#define SM8250_DWC3_EVTBUF_SIZE        4096u
#define SM8250_DWC3_EP0_BUF_SIZE       256u
#define SM8250_DWC3_BULK_BUF_SIZE      512u
#define SM8250_DWC3_RX_RING_SIZE       2048u

// --- Error Codes ---
#define SM8250_DWC3_OK                 0
#define SM8250_DWC3_ERR_PARAM          (-1)
#define SM8250_DWC3_ERR_TIMEOUT        (-2)
#define SM8250_DWC3_ERR_SMMU           (-3)
#define SM8250_DWC3_ERR_NOMEM          (-4)
#define SM8250_DWC3_ERR_BUSY           (-5)
#define SM8250_DWC3_ERR_STATE          (-6)
#define SM8250_DWC3_ERR_IO             (-7)

enum sm8250_dwc3_space {
    SM8250_DWC3_SPACE_DWC3     = 0,
    SM8250_DWC3_SPACE_QSCRATCH = 1,
    SM8250_DWC3_SPACE_HSPHY    = 2,
    SM8250_DWC3_SPACE_SMMU     = 3,
};

enum sm8250_dwc3_ep0_state {
    SM8250_EP0_IDLE            = 0,
    SM8250_EP0_SETUP           = 1,
    SM8250_EP0_DATA_IN         = 2,
    SM8250_EP0_DATA_OUT        = 3,
    SM8250_EP0_STATUS_IN_WAIT  = 4,
    SM8250_EP0_STATUS_IN       = 5,
    SM8250_EP0_STATUS_OUT_WAIT = 6,
    SM8250_EP0_STATUS_OUT      = 7,
};

struct sm8250_dwc3_dma_buf {
    void *cpu;
    uint64_t dma;
    size_t size;
    void *handle;
    void *map_handle;
};

struct sm8250_dwc3_cdc_line_coding {
    uint32_t dw_dte_rate;
    uint8_t b_char_format;
    uint8_t b_parity_type;
    uint8_t b_data_bits;
};

typedef uint32_t (*sm8250_dwc3_rd32_fn)(void *ctx, enum sm8250_dwc3_space space, uint32_t off);
typedef void (*sm8250_dwc3_wr32_fn)(void *ctx, enum sm8250_dwc3_space space, uint32_t off, uint32_t val);
typedef void (*sm8250_dwc3_delay_us_fn)(void *ctx, unsigned us);
typedef void (*sm8250_dwc3_mb_fn)(void *ctx);
typedef int (*sm8250_dwc3_dma_alloc_fn)(void *ctx, size_t size, struct sm8250_dwc3_dma_buf *out);
typedef void (*sm8250_dwc3_dma_free_fn)(void *ctx, struct sm8250_dwc3_dma_buf *buf);
typedef void (*sm8250_dwc3_rx_cb_fn)(void *ctx, const uint8_t *data, size_t len);
typedef void (*sm8250_dwc3_dma_sync_fn)(void *ctx, void *addr, size_t len);
typedef void (*sm8250_dwc3_vendor_cb_fn)(void *ctx, uint8_t req, uint16_t val, uint16_t idx);

struct sm8250_dwc3_ops {
    void *ctx;
    sm8250_dwc3_rd32_fn mmio_read32;
    sm8250_dwc3_wr32_fn mmio_write32;
    sm8250_dwc3_delay_us_fn delay_us;
    sm8250_dwc3_mb_fn memory_barrier;
    sm8250_dwc3_dma_alloc_fn dma_alloc;
    sm8250_dwc3_dma_free_fn dma_free;
    sm8250_dwc3_rx_cb_fn rx_cb;
    sm8250_dwc3_dma_sync_fn dma_clean;
    sm8250_dwc3_dma_sync_fn dma_inv;
    sm8250_dwc3_vendor_cb_fn vendor_cb;
};

struct sm8250_dwc3 {
    const struct sm8250_dwc3_ops *ops;

    // DMA buffers (coherent, 32-bit PA safe)
    struct sm8250_dwc3_dma_buf evt_buf;
    struct sm8250_dwc3_dma_buf ep0_trb_buf;   // [0]=DEP0 TRB, [1]=DEP1 TRB
    struct sm8250_dwc3_dma_buf ep0_setup_buf; // 64 bytes (8-byte USB setup packet)
    struct sm8250_dwc3_dma_buf ep0_data_buf;  // SM8250_DWC3_EP0_BUF_SIZE
    struct sm8250_dwc3_dma_buf bulk_trb_buf;  // [0]=DEP2 RX TRB, [1]=DEP3 TX TRB, [2]=DEP5 INT TRB
    struct sm8250_dwc3_dma_buf bulk_rx_buf;   // SM8250_DWC3_BULK_BUF_SIZE
    struct sm8250_dwc3_dma_buf bulk_tx_buf;   // SM8250_DWC3_BULK_BUF_SIZE

    // Event ring cursor (byte offset in evt_buf)
    uint32_t evt_lpos;

    // Controller / SMMU state
    uint32_t gsnpsid;
    uint32_t smmu_slot;
    uint8_t smmu_attached;
    uint8_t initialized;
    uint8_t connected;
    uint8_t speed;           // DWC3_DCFG_DEVSPD_HS (0) or FS (1)
    uint8_t dev_addr;
    uint8_t configuration;
    uint8_t dtr;
    uint8_t rts;

    // EP0 state machine
    enum sm8250_dwc3_ep0_state ep0_state;
    uint8_t ep0_out_armed;
    uint8_t ep0_out_rsc_idx;
    uint8_t ep0_in_rsc_idx;
    uint8_t ep0_pending_req;
    uint8_t ep0_three_stage;
    uint16_t ep0_expected_out_len;

    // Bulk/Int endpoint transfer resource indices & state
    uint16_t bulk_mps;
    uint8_t bulk_out_rsc_idx;
    uint8_t bulk_in_rsc_idx;
    uint8_t int_in_rsc_idx;
    uint8_t bulk_out_active;
    uint8_t bulk_in_active;
    uint32_t bulk_tx_pending_len;

    // CDC-ACM line coding (default 115200 8N1)
    struct sm8250_dwc3_cdc_line_coding line_coding;

    // Software Bulk OUT RX ring buffer (for polling consumers)
    uint8_t rx_ring[SM8250_DWC3_RX_RING_SIZE];
    uint32_t rx_head;
    uint32_t rx_tail;

    // Counters / diagnostics
    uint32_t events_total;
    uint32_t tx_bytes;
    uint32_t rx_bytes;
    uint32_t bus_resets;
    uint32_t disconnects;
    uint32_t vbus_drops;
    uint32_t end_xfer_errors;
};

// Safely halt any active UEFI DWC3 controller (DCTL.RUN_STOP=0, poll DSTS.DEVCTRLHLT=1).
int sm8250_dwc3_halt_uefi(struct sm8250_dwc3 *dev);

// Safely attach USB0 SID 0x0000 to Bypass in shared apps_smmu@15000000 without touching UFS or other SIDs.
// Caller MUST call sm8250_dwc3_halt_uefi() first.
int sm8250_dwc3_smmu_attach_sid0(struct sm8250_dwc3 *dev);

// Full Phase 1A init: halt UEFI -> SMMU SID-0 attach -> allocate DMA -> CSFTRST -> GCTL/DCFG/EventBuf -> EP0 -> RUN.
int sm8250_dwc3_init(struct sm8250_dwc3 *dev, const struct sm8250_dwc3_ops *ops);

// Stop controller and release DMA allocations.
void sm8250_dwc3_deinit(struct sm8250_dwc3 *dev);

// Issue a DWC3 physical endpoint command with bounded CMDACT polling.
int sm8250_dwc3_ep_cmd(struct sm8250_dwc3 *dev, uint8_t dep, uint32_t cmd,
                       uint32_t par0, uint32_t par1, uint32_t par2, uint32_t *out_cmd_reg);

// Drain all pending DWC3 events from Event Buffer 0 and advance EP0 / Bulk state machines.
// Returns number of 32-bit events processed, or negative error code.
int sm8250_dwc3_poll(struct sm8250_dwc3 *dev);

// Mask or unmask DWC3 Event Buffer 0 interrupt (DWC3_GEVNTSIZ_INTMASK).
void sm8250_dwc3_set_irq_mask(struct sm8250_dwc3 *dev, int masked);

// Return pending Event Buffer 0 byte count (DWC3_GEVNTCOUNT0 & mask).
uint32_t sm8250_dwc3_pending_events(struct sm8250_dwc3 *dev);

// Queue a Bulk IN (EP1 IN) transfer. Returns SM8250_DWC3_OK, SM8250_DWC3_ERR_BUSY, or SM8250_DWC3_ERR_STATE.
int sm8250_dwc3_bulk_tx(struct sm8250_dwc3 *dev, const uint8_t *data, size_t len);

// Read received Bulk OUT bytes from internal RX ring buffer. Returns bytes read.
size_t sm8250_dwc3_bulk_rx_read(struct sm8250_dwc3 *dev, uint8_t *out, size_t max_len);

// Update QSCRATCH software VBUS valid bit on physical cable unplug/replug.
// On VBUS drop (present == 0), clears connected/configuration/dtr/dev_addr so host-only
// guards (e.g. PC USB 500 mA ICL cap) release immediately when switching to a wall charger.
void sm8250_dwc3_set_vbus_valid(struct sm8250_dwc3 *dev, uint32_t present);

// Level 1 recovery (#34): soft-disconnect (RUN_STOP=0), reset EP0/bulk state, re-arm SETUP, reconnect.
int sm8250_dwc3_soft_reconnect(struct sm8250_dwc3 *dev);

// Level 2 recovery (#34): stop DMA/controller and run full controller re-initialization.
int sm8250_dwc3_reinit_controller(struct sm8250_dwc3 *dev);

#ifdef __cplusplus
}
#endif

#endif // SM8250_DWC3_H
