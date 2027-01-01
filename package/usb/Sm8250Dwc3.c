// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C SM8250-AC (enuma) DWC3 High-Speed USB 2.0 Device HAL + CDC-ACM engine.
#include "Sm8250Dwc3.h"

#include <string.h>

// Standard USB 2.0 request codes
#define USB_REQ_GET_STATUS          0x00u
#define USB_REQ_CLEAR_FEATURE       0x01u
#define USB_REQ_SET_ADDRESS         0x05u
#define USB_REQ_GET_DESCRIPTOR      0x06u
#define USB_REQ_GET_CONFIGURATION   0x08u
#define USB_REQ_SET_CONFIGURATION   0x09u

#define USB_DT_DEVICE               0x01u
#define USB_DT_CONFIG               0x02u
#define USB_DT_STRING               0x03u
#define USB_DT_DEVICE_QUALIFIER     0x06u

// CDC-ACM class requests
#define CDC_REQ_SET_LINE_CODING     0x20u
#define CDC_REQ_GET_LINE_CODING     0x21u
#define CDC_REQ_SET_CTRL_LINE_STATE 0x22u

// DWC3 DEPCFG parameter helpers
#define DWC3_DEPCFG_EP_TYPE(t)      (((uint32_t)(t) & 3u) << 1)
#define DWC3_DEPCFG_MAX_PKT(m)      (((uint32_t)(m) & 0x7FFu) << 3)
#define DWC3_DEPCFG_FIFO_NUM(n)     (((uint32_t)(n) & 0x1Fu) << 17)
#define DWC3_DEPCFG_ACTION_INIT     (0u << 30)
#define DWC3_DEPCFG_ACTION_MODIFY   (2u << 30)

#define DWC3_DEPCFG_XFER_CMPLT_EN   (1u << 8)
#define DWC3_DEPCFG_XFER_IN_PROG_EN (1u << 9)
#define DWC3_DEPCFG_XFER_NOT_RDY_EN (1u << 10)
#define DWC3_DEPCFG_EP_NUM(n)       (((uint32_t)(n) & 0x1Fu) << 25)

#define DWC3_POLL_LIMIT             10000u

static inline uint32_t rd32(const struct sm8250_dwc3 *d, enum sm8250_dwc3_space sp, uint32_t off)
{
    return d->ops->mmio_read32(d->ops->ctx, sp, off);
}

static inline void wr32(const struct sm8250_dwc3 *d, enum sm8250_dwc3_space sp, uint32_t off, uint32_t val)
{
    d->ops->mmio_write32(d->ops->ctx, sp, off, val);
}

static inline void mb(const struct sm8250_dwc3 *d)
{
    if (d->ops->memory_barrier)
        d->ops->memory_barrier(d->ops->ctx);
}

static inline void delay_us(const struct sm8250_dwc3 *d, unsigned us)
{
    if (d->ops->delay_us)
        d->ops->delay_us(d->ops->ctx, us);
}

static inline void dma_clean(const struct sm8250_dwc3 *d, void *addr, size_t len)
{
    if (d->ops->dma_clean)
        d->ops->dma_clean(d->ops->ctx, addr, len);
    else
        mb(d);
}

static inline void dma_inv(const struct sm8250_dwc3 *d, void *addr, size_t len)
{
    if (d->ops->dma_inv)
        d->ops->dma_inv(d->ops->ctx, addr, len);
    else
        mb(d);
}

// --- Static USB 2.0 CDC-ACM Descriptors ---
static const uint8_t kDeviceDesc[18] = {
    18, USB_DT_DEVICE,
    0x00, 0x02,       // bcdUSB = 2.00
    0x02, 0x00, 0x00, // bDeviceClass = CDC (2), SubClass 0, Proto 0
    64,               // bMaxPacketSize0 = 64
    (uint8_t)(ENUMA_USB_VID & 0xFFu), (uint8_t)(ENUMA_USB_VID >> 8),
    (uint8_t)(ENUMA_USB_PID & 0xFFu), (uint8_t)(ENUMA_USB_PID >> 8),
    0x00, 0x01,       // bcdDevice = 1.00
    1, 2, 3,          // iManufacturer, iProduct, iSerialNumber
    1,                // bNumConfigurations
};

static const uint8_t kDevQualDesc[10] = {
    10, USB_DT_DEVICE_QUALIFIER,
    0x00, 0x02,
    0x02, 0x00, 0x00,
    64, 1, 0,
};

// Config descriptor (67 bytes): I/F 0 CDC Control (EP2 IN 0x82) + I/F 1 CDC Data (EP1 OUT 0x01, EP1 IN 0x81)
static void build_config_desc(uint8_t out[67], uint16_t bulk_mps)
{
    const uint8_t lo = (uint8_t)(bulk_mps & 0xFFu);
    const uint8_t hi = (uint8_t)(bulk_mps >> 8);
    const uint8_t desc[67] = {
        // Configuration Descriptor
        9, USB_DT_CONFIG, 67, 0, 2, 1, 0, 0xC0, 50,
        // Interface 0: CDC Communication Control
        9, 0x04, 0, 0, 1, 0x02, 0x02, 0x00, 0,
        // CDC Header Functional Descriptor
        5, 0x24, 0x00, 0x10, 0x01,
        // CDC Call Management Functional Descriptor
        5, 0x24, 0x01, 0x00, 1,
        // CDC ACM Functional Descriptor (supports line coding & control line state)
        4, 0x24, 0x02, 0x02,
        // CDC Union Functional Descriptor (Control=0, Data=1)
        5, 0x24, 0x06, 0, 1,
        // Endpoint 2 IN (Interrupt, 0x82, 16 bytes)
        7, 0x05, 0x82, 0x03, 16, 0, 10,
        // Interface 1: CDC Data
        9, 0x04, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
        // Endpoint 1 OUT (Bulk, 0x01)
        7, 0x05, 0x01, 0x02, lo, hi, 0,
        // Endpoint 1 IN (Bulk, 0x81)
        7, 0x05, 0x81, 0x02, lo, hi, 0,
    };
    memcpy(out, desc, sizeof(desc));
}

static size_t build_string_desc(uint8_t idx, uint8_t *out, size_t cap)
{
    if (idx == 0u) {
        if (cap < 4u) return 0u;
        out[0] = 4u; out[1] = USB_DT_STRING; out[2] = 0x09u; out[3] = 0x04u; // en-US
        return 4u;
    }
    const char *s = NULL;
    if (idx == 1u) s = "UniXNU";
    else if (idx == 2u) s = "enuma USB Serial";
    else if (idx == 3u) s = "enuma-sm8250";
    else return 0u;

    size_t slen = strlen(s);
    size_t total = 2u + slen * 2u;
    if (total > cap || total > 254u) return 0u;
    out[0] = (uint8_t)total;
    out[1] = USB_DT_STRING;
    for (size_t i = 0; i < slen; ++i) {
        out[2u + i * 2u] = (uint8_t)s[i];
        out[3u + i * 2u] = 0u;
    }
    return total;
}

int sm8250_dwc3_halt_uefi(struct sm8250_dwc3 *dev)
{
    if (!dev || !dev->ops || !dev->ops->mmio_read32 || !dev->ops->mmio_write32)
        return SM8250_DWC3_ERR_PARAM;

    uint32_t dctl = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL);
    if (dctl & DWC3_DCTL_RUN_STOP) {
        wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL, dctl & ~DWC3_DCTL_RUN_STOP);
        mb(dev);
    }
    for (unsigned i = 0; i < DWC3_POLL_LIMIT; ++i) {
        uint32_t dsts = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DSTS);
        if (dsts & DWC3_DSTS_DEVCTRLHLT)
            return SM8250_DWC3_OK;
        delay_us(dev, 10u);
    }
    return SM8250_DWC3_ERR_TIMEOUT;
}

int sm8250_dwc3_smmu_attach_sid0(struct sm8250_dwc3 *dev)
{
    if (!dev || !dev->ops || !dev->ops->mmio_read32 || !dev->ops->mmio_write32)
        return SM8250_DWC3_ERR_PARAM;

    const uint32_t scr0 = rd32(dev, SM8250_DWC3_SPACE_SMMU, 0x0000u);
    const uint32_t idr0 = rd32(dev, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR0);
    const uint32_t idr1 = rd32(dev, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR1);
    const int exids = (int)((idr0 >> 8) & 1u);
    uint32_t num_smr = idr0 & 0xFFu;
    if (num_smr == 0u || num_smr > SM8250_SMMU_MAX_SMR)
        num_smr = SM8250_SMMU_MAX_SMR;

    const uint32_t page_size = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    const uint32_t num_pages = 1u << (((idr1 >> 28) & 0x7u) + 1u);
    const uint32_t cb_base = num_pages * page_size;
    const uint32_t id_bits = exids ? 0xFFFFu : SM8250_SMMU_SMR_ID_MASK;

    int existing_slot = -1;
    int free_slot = -1;
    for (uint32_t i = 0; i < num_smr; ++i) {
        const uint32_t smr = rd32(dev, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_SMR(i));
        const uint32_t s2cr = rd32(dev, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_S2CR(i));
        const int valid = exids ? ((s2cr & SM8250_SMMU_S2CR_EXIDVALID) != 0u)
                                : ((smr & SM8250_SMMU_SMR_VALID) != 0u);
        if (valid) {
            const uint32_t id = smr & id_bits;
            const uint32_t mask = (smr >> SM8250_SMMU_SMR_MASK_SHIFT) & id_bits;
            // Match ONLY exact SID 0x0000 with mask 0 — never touch UFS (0xe0/0x4e0) or masked groups!
            if (id == SM8250_USB0_SMMU_SID && mask == 0u) {
                existing_slot = (int)i;
                break;
            }
        } else if ((s2cr & SM8250_SMMU_S2CR_TYPE_MASK) == SM8250_SMMU_S2CR_TYPE_FAULT) {
            // Strictly require FAULT type for free slots; prefer highest index away from low UFS/MDSS slots.
            free_slot = (int)i;
        }
    }

    const uint32_t bypass_s2cr = SM8250_SMMU_S2CR_TYPE_BYPASS |
                                 (exids ? SM8250_SMMU_S2CR_EXIDVALID : 0u);

    if (existing_slot >= 0) {
        const uint32_t s2cr = rd32(dev, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_S2CR((uint32_t)existing_slot));
        const uint32_t type = s2cr & SM8250_SMMU_S2CR_TYPE_MASK;
        if (type == SM8250_SMMU_S2CR_TYPE_BYPASS) {
            dev->smmu_slot = (uint32_t)existing_slot;
            dev->smmu_attached = 1u;
            return SM8250_DWC3_OK;
        }
        if (type == SM8250_SMMU_S2CR_TYPE_TRANS) {
            // If firmware already mapped SID 0 to a Context Bank with translation disabled (SCTLR.M == 0,
            // e.g. SM8250-AC CB5 SCTLR=0xE0), DMA already passes through 1:1 with ZERO GR0 writes!
            const uint32_t cbndx = s2cr & SM8250_SMMU_S2CR_CBNDX_MASK;
            const uint32_t sctlr_off = cb_base + cbndx * page_size + SM8250_SMMU_CB_SCTLR_OFF;
            if (sctlr_off + 4u > SM8250_APPS_SMMU_SIZE)
                return SM8250_DWC3_ERR_SMMU;
            const uint32_t sctlr = rd32(dev, SM8250_DWC3_SPACE_SMMU, sctlr_off);
            if (sctlr & SM8250_SMMU_CB_SCTLR_M)
                return SM8250_DWC3_ERR_SMMU;
            dev->smmu_slot = (uint32_t)existing_slot;
            dev->smmu_attached = 1u;
            return SM8250_DWC3_OK;
        }
        // Never write apps-smmu GR0 (SMR/S2CR) from EL1 on SM8250 (HYP-protected -> SError).
        dev->smmu_slot = ((uint32_t)existing_slot & 0xFFu) | ((type >> 8) & 0xFF00u) | ((scr0 & 0xFFFFu) << 16);
        return SM8250_DWC3_ERR_SMMU;
    }

    // No existing SID 0 SMR:
    // 1) If sCR0.USFCFG (bit 10) == 0, unmatched streams bypass automatically.
    (void)free_slot;
    (void)bypass_s2cr;
    if ((scr0 & (1u << 10)) == 0u) {
        dev->smmu_slot = 0xFFu;
        dev->smmu_attached = 1u;
        return SM8250_DWC3_OK;
    }
    // 2) Never write HYP-locked apps-smmu GR0 from XNU EL1 on SM8250; rely on UEFI preserving SID 0.
    dev->smmu_slot = 0xFEu | ((scr0 & 0xFFFFu) << 16);
    return SM8250_DWC3_ERR_SMMU;
}

int sm8250_dwc3_ep_cmd(struct sm8250_dwc3 *dev, uint8_t dep, uint32_t cmd,
                       uint32_t par0, uint32_t par1, uint32_t par2, uint32_t *out_cmd_reg)
{
    if (!dev || !dev->ops || dep >= 32u)
        return SM8250_DWC3_ERR_PARAM;

    // Wait for any previous command on this endpoint to finish (bounded)
    for (unsigned i = 0; i < DWC3_POLL_LIMIT; ++i) {
        if (!(rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DEPCMD(dep)) & DWC3_DEPCMD_CMDACT))
            break;
        if (i + 1u == DWC3_POLL_LIMIT)
            return SM8250_DWC3_ERR_TIMEOUT;
        delay_us(dev, 1u);
    }

    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DEPCMDPAR2(dep), par2);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DEPCMDPAR1(dep), par1);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DEPCMDPAR0(dep), par0);
    mb(dev);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DEPCMD(dep), cmd | DWC3_DEPCMD_CMDACT);
    mb(dev);

    for (unsigned i = 0; i < DWC3_POLL_LIMIT; ++i) {
        uint32_t reg = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DEPCMD(dep));
        if (!(reg & DWC3_DEPCMD_CMDACT)) {
            if (out_cmd_reg)
                *out_cmd_reg = reg;
            return ((reg & DWC3_DEPCMD_STATUS_MASK) == 0u) ? SM8250_DWC3_OK : SM8250_DWC3_ERR_IO;
        }
        delay_us(dev, 1u);
    }
    return SM8250_DWC3_ERR_TIMEOUT;
}

static int dwc3_ep_start_trb(struct sm8250_dwc3 *dev, uint8_t dep,
                             struct sm8250_dwc3_trb *trb, uint64_t trb_dma,
                             uint64_t buf_dma, uint32_t len, uint32_t trbctl,
                             uint8_t *out_rsc_idx)
{
    trb->bpl = (uint32_t)(buf_dma & 0xFFFFFFFFULL);
    trb->bph = (uint32_t)(buf_dma >> 32);
    trb->size = len & DWC3_TRB_SIZE_MASK;
    trb->ctrl = trbctl | DWC3_TRB_CTRL_HWO | DWC3_TRB_CTRL_LST | DWC3_TRB_CTRL_IOC;
    dma_clean(dev, trb, sizeof(*trb));

    uint32_t cmd_reg = 0u;
    int rc = sm8250_dwc3_ep_cmd(dev, dep, DWC3_DEPCMD_STARTTRANSFER,
                                (uint32_t)(trb_dma >> 32),
                                (uint32_t)(trb_dma & 0xFFFFFFFFULL),
                                0u, &cmd_reg);
    if (rc == SM8250_DWC3_OK && out_rsc_idx)
        *out_rsc_idx = (uint8_t)((cmd_reg & DWC3_DEPCMD_PARAM_MASK) >> DWC3_DEPCMD_PARAM_SHIFT);
    return rc;
}

static int dwc3_ep_end_transfer(struct sm8250_dwc3 *dev, uint8_t dep, uint8_t rsc_idx)
{
    if (!rsc_idx) return SM8250_DWC3_OK;
    uint32_t cmd = DWC3_DEPCMD_ENDTRANSFER | DWC3_DEPCMD_HIPRI_FORCERM |
                   (((uint32_t)rsc_idx << DWC3_DEPCMD_PARAM_SHIFT) & DWC3_DEPCMD_PARAM_MASK);
    return sm8250_dwc3_ep_cmd(dev, dep, cmd, 0u, 0u, 0u, NULL);
}

static int dwc3_ep0_start_setup(struct sm8250_dwc3 *dev)
{
    if (dev->ep0_out_armed)
        return SM8250_DWC3_OK;
    struct sm8250_dwc3_trb *trbs = (struct sm8250_dwc3_trb *)dev->ep0_trb_buf.cpu;
    dma_inv(dev, dev->ep0_setup_buf.cpu, 64u);
    dev->ep0_state = SM8250_EP0_SETUP;
    dev->ep0_three_stage = 0u;
    dev->ep0_pending_req = 0u;
    dev->ep0_expected_out_len = 0u;
    int rc = dwc3_ep_start_trb(dev, DWC3_DEP_EP0_OUT,
                               &trbs[0], dev->ep0_trb_buf.dma,
                               dev->ep0_setup_buf.dma, 8u,
                               DWC3_TRBCTL_CONTROL_SETUP, &dev->ep0_out_rsc_idx);
    if (rc == SM8250_DWC3_OK)
        dev->ep0_out_armed = 1u;
    return rc;
}

static int dwc3_ep0_stall_and_restart(struct sm8250_dwc3 *dev)
{
    (void)sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_OUT, DWC3_DEPCMD_SETSTALL, 0u, 0u, 0u, NULL);
    dev->ep0_out_armed = 0u;
    return dwc3_ep0_start_setup(dev);
}

static int dwc3_configure_ep0(struct sm8250_dwc3 *dev, uint32_t mps)
{
    int rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_OUT, DWC3_DEPCMD_STARTCFG, 0u, 0u, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;

    const uint32_t par0 = DWC3_DEPCFG_EP_TYPE(0u) | DWC3_DEPCFG_MAX_PKT(mps) | DWC3_DEPCFG_ACTION_INIT;
    const uint32_t par1_out = DWC3_DEPCFG_XFER_CMPLT_EN | DWC3_DEPCFG_XFER_IN_PROG_EN |
                              DWC3_DEPCFG_XFER_NOT_RDY_EN | DWC3_DEPCFG_EP_NUM(0u);
    const uint32_t par1_in  = DWC3_DEPCFG_XFER_CMPLT_EN | DWC3_DEPCFG_XFER_IN_PROG_EN |
                              DWC3_DEPCFG_XFER_NOT_RDY_EN | DWC3_DEPCFG_EP_NUM(1u);

    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_OUT, DWC3_DEPCMD_SETEPCONFIG, par0, par1_out, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;
    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_IN, DWC3_DEPCMD_SETEPCONFIG, par0, par1_in, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;

    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_OUT, DWC3_DEPCMD_SETTRANSFRESOURCE, 1u, 0u, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;
    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_IN, DWC3_DEPCMD_SETTRANSFRESOURCE, 1u, 0u, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;

    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DALEPENA, (1u << DWC3_DEP_EP0_OUT) | (1u << DWC3_DEP_EP0_IN));
    mb(dev);
    return SM8250_DWC3_OK;
}

static int dwc3_arm_bulk_rx(struct sm8250_dwc3 *dev)
{
    if (!dev->configuration || dev->bulk_out_active)
        return SM8250_DWC3_OK;
    struct sm8250_dwc3_trb *trbs = (struct sm8250_dwc3_trb *)dev->bulk_trb_buf.cpu;
    dma_inv(dev, dev->bulk_rx_buf.cpu, dev->bulk_mps);
    int rc = dwc3_ep_start_trb(dev, DWC3_DEP_BULK_OUT,
                               &trbs[0], dev->bulk_trb_buf.dma,
                               dev->bulk_rx_buf.dma, dev->bulk_mps,
                               DWC3_TRBCTL_NORMAL, &dev->bulk_out_rsc_idx);
    if (rc == SM8250_DWC3_OK)
        dev->bulk_out_active = 1u;
    return rc;
}

static int dwc3_configure_data_eps(struct sm8250_dwc3 *dev)
{
    // STARTCFG with XferRscIdx = 2 for non-EP0 endpoints
    int rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_OUT,
                                DWC3_DEPCMD_STARTCFG | (2u << DWC3_DEPCMD_PARAM_SHIFT),
                                0u, 0u, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;

    const uint32_t mps = dev->bulk_mps ? dev->bulk_mps : 512u;
    // Bulk OUT: DEP2 (USB EP1 OUT)
    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_BULK_OUT, DWC3_DEPCMD_SETEPCONFIG,
                            DWC3_DEPCFG_EP_TYPE(2u) | DWC3_DEPCFG_MAX_PKT(mps) | DWC3_DEPCFG_ACTION_INIT,
                            DWC3_DEPCFG_XFER_CMPLT_EN | DWC3_DEPCFG_XFER_IN_PROG_EN | DWC3_DEPCFG_EP_NUM(DWC3_DEP_BULK_OUT), 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;
    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_BULK_OUT, DWC3_DEPCMD_SETTRANSFRESOURCE, 1u, 0u, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;

    // Bulk IN: DEP3 (USB EP1 IN, TX FIFO 1)
    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_BULK_IN, DWC3_DEPCMD_SETEPCONFIG,
                            DWC3_DEPCFG_EP_TYPE(2u) | DWC3_DEPCFG_MAX_PKT(mps) |
                            DWC3_DEPCFG_FIFO_NUM(1u) | DWC3_DEPCFG_ACTION_INIT,
                            DWC3_DEPCFG_XFER_CMPLT_EN | DWC3_DEPCFG_XFER_IN_PROG_EN | DWC3_DEPCFG_EP_NUM(DWC3_DEP_BULK_IN), 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;
    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_BULK_IN, DWC3_DEPCMD_SETTRANSFRESOURCE, 1u, 0u, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;

    // Interrupt IN: DEP5 (USB EP2 IN, TX FIFO 2)
    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_INT_IN, DWC3_DEPCMD_SETEPCONFIG,
                            DWC3_DEPCFG_EP_TYPE(3u) | DWC3_DEPCFG_MAX_PKT(16u) |
                            DWC3_DEPCFG_FIFO_NUM(2u) | DWC3_DEPCFG_ACTION_INIT,
                            DWC3_DEPCFG_XFER_CMPLT_EN | DWC3_DEPCFG_XFER_IN_PROG_EN | DWC3_DEPCFG_EP_NUM(DWC3_DEP_INT_IN), 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;
    rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_INT_IN, DWC3_DEPCMD_SETTRANSFRESOURCE, 1u, 0u, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;

    uint32_t ena = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DALEPENA);
    ena |= (1u << DWC3_DEP_BULK_OUT) | (1u << DWC3_DEP_BULK_IN) | (1u << DWC3_DEP_INT_IN);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DALEPENA, ena);
    mb(dev);

    dev->bulk_out_active = 0u;
    dev->bulk_in_active = 0u;
    return dwc3_arm_bulk_rx(dev);
}

static void dwc3_handle_setup(struct sm8250_dwc3 *dev)
{
    dma_inv(dev, dev->ep0_setup_buf.cpu, 64u);
    const uint8_t *s = (const uint8_t *)dev->ep0_setup_buf.cpu;
    const uint8_t bmRequestType = s[0];
    const uint8_t bRequest = s[1];
    const uint16_t wValue = (uint16_t)s[2] | ((uint16_t)s[3] << 8);
    const uint16_t wIndex = (uint16_t)s[4] | ((uint16_t)s[5] << 8);
    const uint16_t wLength = (uint16_t)s[6] | ((uint16_t)s[7] << 8);

    uint8_t *ep0_buf = (uint8_t *)dev->ep0_data_buf.cpu;
    struct sm8250_dwc3_trb *trbs = (struct sm8250_dwc3_trb *)dev->ep0_trb_buf.cpu;
    size_t send_len = 0u;
    int handled = 0;

    if ((bmRequestType & 0x60u) == 0x00u) {
        // Standard USB requests
        switch (bRequest) {
        case USB_REQ_GET_DESCRIPTOR: {
            const uint8_t dtype = (uint8_t)(wValue >> 8);
            const uint8_t didx = (uint8_t)(wValue & 0xFFu);
            if (dtype == USB_DT_DEVICE) {
                memcpy(ep0_buf, kDeviceDesc, sizeof(kDeviceDesc));
                send_len = sizeof(kDeviceDesc);
                handled = 1;
            } else if (dtype == USB_DT_CONFIG) {
                build_config_desc(ep0_buf, dev->bulk_mps ? dev->bulk_mps : 512u);
                send_len = 67u;
                handled = 1;
            } else if (dtype == USB_DT_STRING) {
                send_len = build_string_desc(didx, ep0_buf, SM8250_DWC3_EP0_BUF_SIZE);
                handled = (send_len > 0u);
            } else if (dtype == USB_DT_DEVICE_QUALIFIER) {
                memcpy(ep0_buf, kDevQualDesc, sizeof(kDevQualDesc));
                send_len = sizeof(kDevQualDesc);
                handled = 1;
            }
            break;
        }
        case USB_REQ_SET_ADDRESS: {
            dev->dev_addr = (uint8_t)(wValue & 0x7Fu);
            uint32_t dcfg = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCFG);
            dcfg = (dcfg & ~DWC3_DCFG_DEVADDR_MASK) |
                   (((uint32_t)dev->dev_addr << DWC3_DCFG_DEVADDR_SHIFT) & DWC3_DCFG_DEVADDR_MASK);
            wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCFG, dcfg);
            mb(dev);
            handled = 1;
            break;
        }
        case USB_REQ_SET_CONFIGURATION: {
            dev->configuration = (uint8_t)(wValue & 0xFFu);
            if (dev->configuration)
                (void)dwc3_configure_data_eps(dev);
            handled = 1;
            break;
        }
        case USB_REQ_GET_CONFIGURATION:
            ep0_buf[0] = dev->configuration;
            send_len = 1u;
            handled = 1;
            break;
        case USB_REQ_GET_STATUS:
            ep0_buf[0] = 0x01u; ep0_buf[1] = 0x00u; // self-powered
            send_len = 2u;
            handled = 1;
            break;
        case USB_REQ_CLEAR_FEATURE:
            handled = 1;
            break;
        default:
            break;
        }
    } else if ((bmRequestType & 0x60u) == 0x20u) {
        // CDC-ACM Class requests
        switch (bRequest) {
        case CDC_REQ_GET_LINE_CODING:
            ep0_buf[0] = (uint8_t)(dev->line_coding.dw_dte_rate & 0xFFu);
            ep0_buf[1] = (uint8_t)((dev->line_coding.dw_dte_rate >> 8) & 0xFFu);
            ep0_buf[2] = (uint8_t)((dev->line_coding.dw_dte_rate >> 16) & 0xFFu);
            ep0_buf[3] = (uint8_t)((dev->line_coding.dw_dte_rate >> 24) & 0xFFu);
            ep0_buf[4] = dev->line_coding.b_char_format;
            ep0_buf[5] = dev->line_coding.b_parity_type;
            ep0_buf[6] = dev->line_coding.b_data_bits;
            send_len = 7u;
            handled = 1;
            break;
        case CDC_REQ_SET_LINE_CODING:
            if (wLength == 7u) {
                dev->ep0_pending_req = CDC_REQ_SET_LINE_CODING;
                dev->ep0_expected_out_len = 7u;
                dev->ep0_three_stage = 1u;
                dev->ep0_state = SM8250_EP0_DATA_OUT;
                // DWC3 requires EP0 OUT DATA TRB length to be a non-zero multiple of MaxPacketSize0 (64 B).
                dma_inv(dev, dev->ep0_data_buf.cpu, 64u);
                (void)dwc3_ep_start_trb(dev, DWC3_DEP_EP0_OUT,
                                        &trbs[0], dev->ep0_trb_buf.dma,
                                        dev->ep0_data_buf.dma, 64u,
                                        DWC3_TRBCTL_CONTROL_DATA, &dev->ep0_out_rsc_idx);
                return;
            }
            break;
        case CDC_REQ_SET_CTRL_LINE_STATE:
            dev->dtr = (uint8_t)(wValue & 1u);
            dev->rts = (uint8_t)((wValue >> 1) & 1u);
            handled = 1;
            break;
        default:
            // ACK unknown 2-stage CDC class requests (e.g. SEND_BREAK 0x23) instead of stalling
            if (wLength == 0u)
                handled = 1;
            break;
        }
    } else if (bmRequestType == 0x40u && bRequest == 0xFBu && wLength == 0u) {
        // Vendor Control OUT fallback (e.g. fastboot/reboot even if Bulk EPs or usbser.sys stall)
        if (dev->ops->vendor_cb)
            dev->ops->vendor_cb(dev->ops->ctx, bRequest, wValue, wIndex);
        handled = 1;
    }

    if (!handled) {
        (void)dwc3_ep0_stall_and_restart(dev);
        return;
    }

    if (wLength == 0u) {
        // 2-stage control transfer: wait for XferNotReady(Control Status)
        dev->ep0_three_stage = 0u;
        dev->ep0_state = SM8250_EP0_STATUS_IN_WAIT;
    } else if (bmRequestType & 0x80u) {
        // 3-stage Control IN: start DATA IN TRB immediately (matching Linux dwc3 & NuwaUsbDebug)
        if (send_len > wLength) send_len = wLength;
        dev->ep0_three_stage = 1u;
        dev->ep0_expected_out_len = 0u;
        dev->ep0_state = SM8250_EP0_DATA_IN;
        dma_clean(dev, dev->ep0_data_buf.cpu, send_len);
        (void)dwc3_ep_start_trb(dev, DWC3_DEP_EP0_IN,
                                &trbs[1], dev->ep0_trb_buf.dma + sizeof(struct sm8250_dwc3_trb),
                                dev->ep0_data_buf.dma, (uint32_t)send_len,
                                DWC3_TRBCTL_CONTROL_DATA, &dev->ep0_in_rsc_idx);
    } else {
        (void)dwc3_ep0_stall_and_restart(dev);
    }
}

static void dwc3_handle_ep0_event(struct sm8250_dwc3 *dev, uint8_t dep, uint32_t type, uint32_t status)
{
    struct sm8250_dwc3_trb *trbs = (struct sm8250_dwc3_trb *)dev->ep0_trb_buf.cpu;
    const uint32_t ctrl_phase = status & 3u;

    if (type == DWC3_DEPEVT_XFERCOMPLETE) {
        if (dev->ep0_state == SM8250_EP0_SETUP && dep == DWC3_DEP_EP0_OUT) {
            dev->ep0_out_armed = 0u;
            dwc3_handle_setup(dev);
        } else if (dev->ep0_state == SM8250_EP0_DATA_IN && dep == DWC3_DEP_EP0_IN) {
            dev->ep0_state = SM8250_EP0_STATUS_OUT_WAIT;
        } else if (dev->ep0_state == SM8250_EP0_DATA_OUT && dep == DWC3_DEP_EP0_OUT) {
            if (dev->ep0_pending_req == CDC_REQ_SET_LINE_CODING) {
                dma_inv(dev, dev->ep0_data_buf.cpu, 64u);
                const uint8_t *b = (const uint8_t *)dev->ep0_data_buf.cpu;
                dev->line_coding.dw_dte_rate = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                                               ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
                dev->line_coding.b_char_format = b[4];
                dev->line_coding.b_parity_type = b[5];
                dev->line_coding.b_data_bits = b[6];
            }
            dev->ep0_state = SM8250_EP0_STATUS_IN_WAIT;
        } else if (dev->ep0_state == SM8250_EP0_STATUS_IN || dev->ep0_state == SM8250_EP0_STATUS_OUT) {
            (void)dwc3_ep0_start_setup(dev);
        }
    } else if (type == DWC3_DEPEVT_XFERNOTREADY && ctrl_phase == DWC3_DEPEVT_STATUS_CTRL_STATUS) {
        // Dispatch purely by ep0_state regardless of whether DEPEVT came on DEP0 or DEP1.
        if (dev->ep0_state == SM8250_EP0_STATUS_IN_WAIT) {
            const uint32_t ctl = dev->ep0_three_stage ? DWC3_TRBCTL_CONTROL_STATUS3
                                                      : DWC3_TRBCTL_CONTROL_STATUS2;
            dev->ep0_state = SM8250_EP0_STATUS_IN;
            (void)dwc3_ep_start_trb(dev, DWC3_DEP_EP0_IN,
                                    &trbs[1], dev->ep0_trb_buf.dma + sizeof(struct sm8250_dwc3_trb),
                                    0ULL, 0u, ctl, &dev->ep0_in_rsc_idx);
        } else if (dev->ep0_state == SM8250_EP0_STATUS_OUT_WAIT) {
            dev->ep0_state = SM8250_EP0_STATUS_OUT;
            (void)dwc3_ep_start_trb(dev, DWC3_DEP_EP0_OUT,
                                    &trbs[0], dev->ep0_trb_buf.dma,
                                    0ULL, 0u,
                                    DWC3_TRBCTL_CONTROL_STATUS3, &dev->ep0_out_rsc_idx);
        }
    }
}

static void dwc3_handle_bulk_event(struct sm8250_dwc3 *dev, uint8_t dep, uint32_t type)
{
    if (type != DWC3_DEPEVT_XFERCOMPLETE)
        return;

    struct sm8250_dwc3_trb *trbs = (struct sm8250_dwc3_trb *)dev->bulk_trb_buf.cpu;
    if (dep == DWC3_DEP_BULK_IN) {
        dev->bulk_in_active = 0u;
        dev->tx_bytes += dev->bulk_tx_pending_len;
        dev->bulk_tx_pending_len = 0u;
    } else if (dep == DWC3_DEP_BULK_OUT) {
        dev->bulk_out_active = 0u;
        dma_inv(dev, &trbs[0], sizeof(trbs[0]));
        const uint32_t rem = trbs[0].size & DWC3_TRB_SIZE_MASK;
        const uint32_t req = dev->bulk_mps ? dev->bulk_mps : 512u;
        const uint32_t got = (rem <= req) ? (req - rem) : 0u;
        if (got > 0u) {
            dma_inv(dev, dev->bulk_rx_buf.cpu, got);
            const uint8_t *rx = (const uint8_t *)dev->bulk_rx_buf.cpu;
            dev->rx_bytes += got;
            for (uint32_t i = 0; i < got; ++i) {
                uint32_t next = (dev->rx_head + 1u) % SM8250_DWC3_RX_RING_SIZE;
                if (next != dev->rx_tail) {
                    dev->rx_ring[dev->rx_head] = rx[i];
                    dev->rx_head = next;
                }
            }
            if (dev->ops->rx_cb)
                dev->ops->rx_cb(dev->ops->ctx, rx, got);
        }
        (void)dwc3_arm_bulk_rx(dev);
    }
}

static int dwc3_update_ep0_mps(struct sm8250_dwc3 *dev, uint32_t mps)
{
    const uint32_t par0 = DWC3_DEPCFG_EP_TYPE(0u) | DWC3_DEPCFG_MAX_PKT(mps) | DWC3_DEPCFG_ACTION_MODIFY;
    const uint32_t par1_out = DWC3_DEPCFG_XFER_CMPLT_EN | DWC3_DEPCFG_XFER_IN_PROG_EN |
                              DWC3_DEPCFG_XFER_NOT_RDY_EN | DWC3_DEPCFG_EP_NUM(0u);
    const uint32_t par1_in  = DWC3_DEPCFG_XFER_CMPLT_EN | DWC3_DEPCFG_XFER_IN_PROG_EN |
                              DWC3_DEPCFG_XFER_NOT_RDY_EN | DWC3_DEPCFG_EP_NUM(1u);
    int rc = sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_OUT, DWC3_DEPCMD_SETEPCONFIG, par0, par1_out, 0u, NULL);
    if (rc != SM8250_DWC3_OK) return rc;
    return sm8250_dwc3_ep_cmd(dev, DWC3_DEP_EP0_IN, DWC3_DEPCMD_SETEPCONFIG, par0, par1_in, 0u, NULL);
}

static void dwc3_handle_devt(struct sm8250_dwc3 *dev, uint32_t evt)
{
    const uint32_t type = DWC3_DEVT_TYPE(evt);
    if (type == DWC3_DEVT_USBRST) {
        ++dev->bus_resets;
        if (dev->bulk_out_active) {
            if (dwc3_ep_end_transfer(dev, DWC3_DEP_BULK_OUT, dev->bulk_out_rsc_idx) != SM8250_DWC3_OK) {
                ++dev->end_xfer_errors;
            }
            dev->bulk_out_rsc_idx = 0u;
            dev->bulk_out_active = 0u;
        }
        if (dev->bulk_in_active) {
            if (dwc3_ep_end_transfer(dev, DWC3_DEP_BULK_IN, dev->bulk_in_rsc_idx) != SM8250_DWC3_OK) {
                ++dev->end_xfer_errors;
            }
            dev->bulk_in_rsc_idx = 0u;
            dev->bulk_in_active = 0u;
        }
        dev->dev_addr = 0u;
        dev->configuration = 0u;
        dev->dtr = 0u;
        dev->rts = 0u;
        uint32_t dcfg = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCFG);
        wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCFG, dcfg & ~DWC3_DCFG_DEVADDR_MASK);
        // Disable non-EP0 endpoints and preserve already-armed EP0 SETUP TRB (never ENDTRANSFER on DEP0).
        wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DALEPENA, (1u << DWC3_DEP_EP0_OUT) | (1u << DWC3_DEP_EP0_IN));
        mb(dev);
    } else if (type == DWC3_DEVT_CONNECTDONE) {
        const uint32_t dsts = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DSTS);
        dev->speed = (uint8_t)(dsts & DWC3_DSTS_CONNECTSPD_MASK);
        dev->bulk_mps = (dev->speed == DWC3_DCFG_DEVSPD_HS) ? 512u : 64u;
        dev->connected = 1u;
        (void)dwc3_update_ep0_mps(dev, 64u);
        (void)dwc3_ep0_start_setup(dev);
    } else if (type == DWC3_DEVT_DISCONN) {
        ++dev->disconnects;
        dev->connected = 0u;
        dev->configuration = 0u;
        dev->dtr = 0u;
        dev->rts = 0u;
    }
}

int sm8250_dwc3_init(struct sm8250_dwc3 *dev, const struct sm8250_dwc3_ops *ops)
{
    if (!dev || !ops || !ops->mmio_read32 || !ops->mmio_write32 || !ops->dma_alloc || !ops->dma_free)
        return SM8250_DWC3_ERR_PARAM;

    memset(dev, 0, sizeof(*dev));
    dev->ops = ops;
    dev->bulk_mps = 512u;
    dev->line_coding.dw_dte_rate = 115200u;
    dev->line_coding.b_char_format = 0u;
    dev->line_coding.b_parity_type = 0u;
    dev->line_coding.b_data_bits = 8u;

    dev->gsnpsid = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GSNPSID);

    // 1. Halt any active UEFI DWC3 instance BEFORE modifying SMMU or event buffers.
    int rc = sm8250_dwc3_halt_uefi(dev);
    if (rc != SM8250_DWC3_OK)
        return rc;

    // 2. Safely attach USB0 SID 0x0000 in shared apps_smmu (never touching UFS slots).
    rc = sm8250_dwc3_smmu_attach_sid0(dev);
    if (rc != SM8250_DWC3_OK)
        return rc;

    // 3. Allocate 32-bit DMA-coherent buffers.
    if (ops->dma_alloc(ops->ctx, SM8250_DWC3_EVTBUF_SIZE, &dev->evt_buf) != 0 ||
        ops->dma_alloc(ops->ctx, 2u * sizeof(struct sm8250_dwc3_trb), &dev->ep0_trb_buf) != 0 ||
        ops->dma_alloc(ops->ctx, 64u, &dev->ep0_setup_buf) != 0 ||
        ops->dma_alloc(ops->ctx, SM8250_DWC3_EP0_BUF_SIZE, &dev->ep0_data_buf) != 0 ||
        ops->dma_alloc(ops->ctx, 3u * sizeof(struct sm8250_dwc3_trb), &dev->bulk_trb_buf) != 0 ||
        ops->dma_alloc(ops->ctx, SM8250_DWC3_BULK_BUF_SIZE, &dev->bulk_rx_buf) != 0 ||
        ops->dma_alloc(ops->ctx, SM8250_DWC3_BULK_BUF_SIZE, &dev->bulk_tx_buf) != 0) {
        sm8250_dwc3_deinit(dev);
        return SM8250_DWC3_ERR_NOMEM;
    }

    // 4. Keep HS-PHY awake BEFORE soft reset (per SM8250 dis_u2_susphy/dis_enblslpm quirks) so CSFTRST cannot stall.
    {
        uint32_t gusb2 = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GUSB2PHYCFG0);
        wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GUSB2PHYCFG0, gusb2 & ~((1u << 6) | (1u << 8)));
        mb(dev);
    }
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL, DWC3_DCTL_CSFTRST);
    mb(dev);
    for (unsigned i = 0; i < DWC3_POLL_LIMIT; ++i) {
        if (!(rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL) & DWC3_DCTL_CSFTRST))
            break;
        if (i + 1u == DWC3_POLL_LIMIT) {
            sm8250_dwc3_deinit(dev);
            return SM8250_DWC3_ERR_TIMEOUT;
        }
        delay_us(dev, 10u);
    }

    // 5. Assert QSCRATCH software VBUS valid (BIT20 | BIT28) + keep HS-PHY awake, then GCTL Device mode.
    {
        uint32_t hs_ctrl = rd32(dev, SM8250_DWC3_SPACE_QSCRATCH, 0x10u);
        hs_ctrl |= (1u << 20) | (1u << 28); // UTMI_OTG_VBUS_VALID | SW_SESSVLD_SEL
        wr32(dev, SM8250_DWC3_SPACE_QSCRATCH, 0x10u, hs_ctrl);
        uint32_t gusb2 = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GUSB2PHYCFG0);
        wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GUSB2PHYCFG0, gusb2 & ~((1u << 6) | (1u << 8))); // clear SUSPHY & ENBLSLPM
        mb(dev);
    }
    uint32_t gctl = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GCTL);
    gctl &= ~(DWC3_GCTL_PRTCAPDIR_MASK | DWC3_GCTL_SCALEDOWN_MASK);
    gctl |= DWC3_GCTL_PRTCAP_DEVICE | DWC3_GCTL_DSBLCLKGTNG;
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GCTL, gctl);

    // 6. DCFG: High-Speed 480 Mbps, addr 0, NUMP=4.
    uint32_t dcfg = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCFG);
    dcfg &= ~(DWC3_DCFG_DEVSPD_MASK | DWC3_DCFG_DEVADDR_MASK | DWC3_DCFG_NUMP_MASK);
    dcfg |= DWC3_DCFG_DEVSPD_HS | (4u << DWC3_DCFG_NUMP_SHIFT);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCFG, dcfg);

    // 7. Program Event Buffer 0 (4 KiB, polling mode with INTMASK set).
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GEVNTADRLO0, (uint32_t)(dev->evt_buf.dma & 0xFFFFFFFFULL));
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GEVNTADRHI0, (uint32_t)(dev->evt_buf.dma >> 32));
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GEVNTSIZ0, SM8250_DWC3_EVTBUF_SIZE | DWC3_GEVNTSIZ_INTMASK);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GEVNTCOUNT0, 0u);
    dev->evt_lpos = 0u;

    // 8. Configure EP0 and arm initial SETUP TRB.
    rc = dwc3_configure_ep0(dev, 64u);
    if (rc != SM8250_DWC3_OK) {
        sm8250_dwc3_deinit(dev);
        return rc;
    }
    rc = dwc3_ep0_start_setup(dev);
    if (rc != SM8250_DWC3_OK) {
        sm8250_dwc3_deinit(dev);
        return rc;
    }

    // 9. Enable device events and assert RUN_STOP.
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DEVTEN, DWC3_DEVTEN_DEFAULT_MASK);
    mb(dev);
    uint32_t dctl = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL, dctl | DWC3_DCTL_RUN_STOP);
    mb(dev);

    dev->initialized = 1u;
    return SM8250_DWC3_OK;
}

void sm8250_dwc3_deinit(struct sm8250_dwc3 *dev)
{
    if (!dev || !dev->ops) return;
    if (dev->initialized) {
        (void)sm8250_dwc3_halt_uefi(dev);
        wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DEVTEN, 0u);
        dev->initialized = 0u;
    }
    if (dev->ops->dma_free) {
        struct sm8250_dwc3_dma_buf *bufs[7] = {
            &dev->evt_buf, &dev->ep0_trb_buf, &dev->ep0_setup_buf,
            &dev->ep0_data_buf, &dev->bulk_trb_buf, &dev->bulk_rx_buf, &dev->bulk_tx_buf
        };
        for (unsigned i = 0; i < 7u; ++i) {
            if (bufs[i]->cpu) {
                dev->ops->dma_free(dev->ops->ctx, bufs[i]);
                memset(bufs[i], 0, sizeof(*bufs[i]));
            }
        }
    }
}

int sm8250_dwc3_poll(struct sm8250_dwc3 *dev)
{
    if (!dev || !dev->initialized)
        return SM8250_DWC3_ERR_STATE;

    const uint32_t count_bytes = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GEVNTCOUNT0) & DWC3_GEVNTCOUNT_MASK;
    if (count_bytes == 0u)
        return 0;

    const uint32_t n_evts = count_bytes / 4u;
    dma_inv(dev, dev->evt_buf.cpu, SM8250_DWC3_EVTBUF_SIZE);
    const uint32_t *ring = (const uint32_t *)dev->evt_buf.cpu;

    for (uint32_t i = 0; i < n_evts; ++i) {
        const uint32_t evt = ring[dev->evt_lpos / 4u];
        dev->evt_lpos = (dev->evt_lpos + 4u) % SM8250_DWC3_EVTBUF_SIZE;
        ++dev->events_total;

        if (DWC3_EVT_IS_DEVT(evt)) {
            if (DWC3_DEVT_SUBTYPE(evt) == 0u)
                dwc3_handle_devt(dev, evt);
        } else {
            const uint8_t dep = (uint8_t)DWC3_DEPEVT_EPNUM(evt);
            const uint32_t type = DWC3_DEPEVT_TYPE(evt);
            const uint32_t status = DWC3_DEPEVT_STATUS(evt);
            if (dep <= DWC3_DEP_EP0_IN)
                dwc3_handle_ep0_event(dev, dep, type, status);
            else if (dep == DWC3_DEP_BULK_OUT || dep == DWC3_DEP_BULK_IN)
                dwc3_handle_bulk_event(dev, dep, type);
        }
    }

    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GEVNTCOUNT0, count_bytes);
    mb(dev);
    return (int)n_evts;
}

void sm8250_dwc3_set_irq_mask(struct sm8250_dwc3 *dev, int masked)
{
    if (!dev || !dev->initialized)
        return;
    const uint32_t val = SM8250_DWC3_EVTBUF_SIZE | (masked ? DWC3_GEVNTSIZ_INTMASK : 0u);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GEVNTSIZ0, val);
    mb(dev);
}

uint32_t sm8250_dwc3_pending_events(struct sm8250_dwc3 *dev)
{
    if (!dev || !dev->initialized)
        return 0u;
    return rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_GEVNTCOUNT0) & DWC3_GEVNTCOUNT_MASK;
}

int sm8250_dwc3_bulk_tx(struct sm8250_dwc3 *dev, const uint8_t *data, size_t len)
{
    if (!dev || !data || len == 0u)
        return SM8250_DWC3_ERR_PARAM;
    if (!dev->initialized || !dev->configuration)
        return SM8250_DWC3_ERR_STATE;
    if (dev->bulk_in_active)
        return SM8250_DWC3_ERR_BUSY;

    if (len > SM8250_DWC3_BULK_BUF_SIZE)
        len = SM8250_DWC3_BULK_BUF_SIZE;

    memcpy(dev->bulk_tx_buf.cpu, data, len);
    dma_clean(dev, dev->bulk_tx_buf.cpu, len);
    struct sm8250_dwc3_trb *trbs = (struct sm8250_dwc3_trb *)dev->bulk_trb_buf.cpu;
    int rc = dwc3_ep_start_trb(dev, DWC3_DEP_BULK_IN,
                               &trbs[1], dev->bulk_trb_buf.dma + sizeof(struct sm8250_dwc3_trb),
                               dev->bulk_tx_buf.dma, (uint32_t)len,
                               DWC3_TRBCTL_NORMAL, &dev->bulk_in_rsc_idx);
    if (rc == SM8250_DWC3_OK) {
        dev->bulk_in_active = 1u;
        dev->bulk_tx_pending_len = (uint32_t)len;
    }
    return rc;
}

size_t sm8250_dwc3_bulk_rx_read(struct sm8250_dwc3 *dev, uint8_t *out, size_t max_len)
{
    if (!dev || !out || max_len == 0u)
        return 0u;
    size_t n = 0u;
    while (n < max_len && dev->rx_tail != dev->rx_head) {
        out[n++] = dev->rx_ring[dev->rx_tail];
        dev->rx_tail = (dev->rx_tail + 1u) % SM8250_DWC3_RX_RING_SIZE;
    }
    return n;
}

void sm8250_dwc3_set_vbus_valid(struct sm8250_dwc3 *dev, uint32_t present)
{
    if (!dev || !dev->ops || !dev->initialized) {
        return;
    }
    uint32_t hs_ctrl = rd32(dev, SM8250_DWC3_SPACE_QSCRATCH, 0x10u);
    if (present == 0u) {
        ++dev->vbus_drops;
        // Drop UTMI_OTG_VBUS_VALID (BIT20) while keeping SW_SESSVLD_SEL (BIT28)
        // so DWC3 sees genuine VBUS removal and stops holding stale PC USB host state.
        hs_ctrl &= ~(1u << 20);
        hs_ctrl |= (1u << 28);
        wr32(dev, SM8250_DWC3_SPACE_QSCRATCH, 0x10u, hs_ctrl);
        mb(dev);

        dev->connected = 0u;
        dev->configuration = 0u;
        dev->dtr = 0u;
        dev->rts = 0u;
        dev->dev_addr = 0u;
        dev->bulk_out_active = 0u;
        dev->bulk_in_active = 0u;
        dev->bulk_tx_pending_len = 0u;
        dev->ep0_state = SM8250_EP0_IDLE;
        dev->ep0_out_armed = 0u;
    } else {
        hs_ctrl |= (1u << 20) | (1u << 28);
        wr32(dev, SM8250_DWC3_SPACE_QSCRATCH, 0x10u, hs_ctrl);
        mb(dev);

        if (dev->ep0_state == SM8250_EP0_IDLE && !dev->ep0_out_armed) {
            (void)dwc3_ep0_start_setup(dev);
        }
    }
}

int sm8250_dwc3_soft_reconnect(struct sm8250_dwc3 *dev)
{
    if (!dev || !dev->ops || !dev->initialized) {
        return SM8250_DWC3_ERR_PARAM;
    }
    uint32_t dctl = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL, dctl & ~DWC3_DCTL_RUN_STOP);
    mb(dev);
    for (unsigned i = 0u; i < DWC3_POLL_LIMIT; ++i) {
        if (rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DSTS) & DWC3_DSTS_DEVCTRLHLT) {
            break;
        }
        delay_us(dev, 10u);
    }

    dev->connected = 0u;
    dev->configuration = 0u;
    dev->dtr = 0u;
    dev->rts = 0u;
    dev->dev_addr = 0u;
    dev->bulk_out_active = 0u;
    dev->bulk_in_active = 0u;
    dev->bulk_tx_pending_len = 0u;
    dev->ep0_state = SM8250_EP0_IDLE;
    dev->ep0_out_armed = 0u;

    delay_us(dev, 20000u);
    int rc = dwc3_ep0_start_setup(dev);
    dctl = rd32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL);
    wr32(dev, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL, dctl | DWC3_DCTL_RUN_STOP);
    mb(dev);
    return rc;
}

int sm8250_dwc3_reinit_controller(struct sm8250_dwc3 *dev)
{
    if (!dev || !dev->ops) {
        return SM8250_DWC3_ERR_PARAM;
    }
    const struct sm8250_dwc3_ops *ops = dev->ops;
    sm8250_dwc3_deinit(dev);
    return sm8250_dwc3_init(dev, ops);
}
