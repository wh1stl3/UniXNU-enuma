// SPDX-License-Identifier: BSD-2-Clause-Patent
// QCA6390 (ath11k PCIe) BHI/BHIe, MHI v1.0, QRTR, QMI WLFW, CE, HTC & WMI implementation.
#include "Qca6390Wifi.h"
#include <string.h>

#define MHI_POLL_LIMIT          500u
#define BHI_POLL_LIMIT          500u
#define QRTR_HDR_V1_SIZE        32u
#define QRTR_HDR_V2_SIZE        16u
#define QRTR_CTRL_PKT_SIZE      20u

#define CTRL_SEG_CHAN_OFF       QCA6390_CTRL_SEG_CHAN_OFF
#define CTRL_SEG_EVT_OFF        QCA6390_CTRL_SEG_EVT_OFF
#define CTRL_SEG_CMD_CTXT_OFF   QCA6390_CTRL_SEG_CMD_CTXT_OFF
#define CTRL_SEG_CMD_RING_OFF   QCA6390_CTRL_SEG_CMD_RING_OFF
#define CTRL_SEG_EVT0_RING_OFF  QCA6390_CTRL_SEG_EVT0_RING_OFF
#define CTRL_SEG_EVT1_RING_OFF  QCA6390_CTRL_SEG_EVT1_RING_OFF
#define CTRL_SEG_IPCR_TX_OFF    QCA6390_CTRL_SEG_IPCR_TX_OFF
#define CTRL_SEG_IPCR_RX_OFF    QCA6390_CTRL_SEG_IPCR_RX_OFF
#define CTRL_SEG_TOTAL_SIZE     QCA6390_CTRL_SEG_TOTAL_SIZE

static void dma_wmb(void) {
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#elif defined(__GNUC__) || defined(__clang__)
    __sync_synchronize();
#endif
}

static void dma_clean_inval(const void *addr, size_t n) {
#if defined(__aarch64__)
    if (addr && n > 0u) {
        uint64_t ctr = 0u;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        size_t line = (size_t)4u << ((ctr >> 16) & 15u);
        uintptr_t p = (uintptr_t)addr & ~(uintptr_t)(line - 1u);
        uintptr_t end = (uintptr_t)addr + n;
        while (p < end) {
            __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
            p += line;
        }
        __asm__ volatile("dsb sy" ::: "memory");
    }
#else
    (void)addr;
    (void)n;
#endif
}

static void dma_zero(void *dst, size_t n) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (size_t i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
    dma_clean_inval(dst, n);
}

static void dma_copy_to(void *dst, const void *src, size_t n) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
    dma_clean_inval(dst, n);
}

static void dma_copy_from(void *dst, const void *src, size_t n) {
    dma_clean_inval(src, n);
    uint8_t *d = (uint8_t *)dst;
    const volatile uint8_t *s = (const volatile uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

static uint32_t bar0_rd32(const struct qca6390_wifi *dev, uint32_t off) {
    return dev->ops->bar0_read32(dev->ops->ctx, off);
}

static void bar0_wr32(const struct qca6390_wifi *dev, uint32_t off, uint32_t val) {
    dev->ops->bar0_write32(dev->ops->ctx, off, val);
}

// MHI doorbell write order: barrier, high 32-bit first, then low 32-bit triggers the device.
// Callers clean only the specific host-written descriptor/context cache lines so we never
// clobber device-owned ectxt[].rp / event ring lines with a blanket 32 KiB dc civac.
static void ring_doorbell(const struct qca6390_wifi *dev, uint32_t db_off, uint64_t val) {
    dma_wmb();
    bar0_wr32(dev, db_off + 4u, (uint32_t)(val >> 32));
    bar0_wr32(dev, db_off, (uint32_t)(val & 0xFFFFFFFFu));
}

static uint32_t mhi_er_num_elements(uint32_t er_idx) {
    return (er_idx == 0u) ? QCA6390_MHI_ER0_ELEMENTS : QCA6390_MHI_ER1_ELEMENTS;
}

static void mhi_assert_dev_wake(const struct qca6390_wifi *dev) {
    uint32_t wake_db = dev->chdb_base + MHI_DEV_WAKE_DB_INDEX * 8u;
    bar0_wr32(dev, wake_db + 4u, 0u);
    bar0_wr32(dev, wake_db, 1u);
}

static void delay_ms(const struct qca6390_wifi *dev, unsigned ms) {
    if (dev->ops->delay_ms) {
        dev->ops->delay_ms(dev->ops->ctx, ms);
    }
}

static uint16_t get_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(p + 4u, (uint32_t)(v >> 32));
}

static int validate_dev(const struct qca6390_wifi *dev) {
    if (!dev || !dev->ops || !dev->ops->bar0_read32 || !dev->ops->bar0_write32) {
        return QCA6390_ERR_PARAM;
    }
    return QCA6390_OK;
}

int qca6390_wifi_init(struct qca6390_wifi *dev, const struct qca6390_bus_ops *ops, uint32_t mhi_base) {
    if (!dev || !ops || !ops->bar0_read32 || !ops->bar0_write32) {
        return QCA6390_ERR_PARAM;
    }
    memset(dev, 0, sizeof(*dev));
    dev->ops = ops;
    dev->mhi_base = (mhi_base != 0u) ? mhi_base : QCA6390_DEFAULT_MHI_BASE;

    uint32_t reglen = bar0_rd32(dev, dev->mhi_base + MHI_REGLEN_OFF);
    if (reglen == 0u || reglen == 0xFFFFFFFFu) {
        return QCA6390_ERR_NODEV;
    }

    dev->mhi_ver = bar0_rd32(dev, dev->mhi_base + MHI_VER_OFF);
    uint32_t bhi_off = bar0_rd32(dev, dev->mhi_base + MHI_BHI_OFFSET_REG);
    dev->bhi_base = (bhi_off != 0u && bhi_off != 0xFFFFFFFFu)
        ? (dev->mhi_base + bhi_off) : (dev->mhi_base + 0x0200u);
    uint32_t bhie_off = bar0_rd32(dev, dev->mhi_base + MHI_BHIE_OFFSET_REG);
    dev->bhie_base = (bhie_off != 0u && bhie_off != 0xFFFFFFFFu)
        ? (dev->mhi_base + bhie_off) : (dev->bhi_base + 0x0100u);

    uint32_t chdboff = bar0_rd32(dev, dev->mhi_base + MHI_CHDBOFF_OFF);
    dev->chdb_base = (chdboff != 0u && chdboff != 0xFFFFFFFFu)
        ? (dev->mhi_base + chdboff) : (dev->mhi_base + 0x0800u);
    uint32_t erdboff = bar0_rd32(dev, dev->mhi_base + MHI_ERDBOFF_OFF);
    dev->erdb_base = (erdboff != 0u && erdboff != 0xFFFFFFFFu)
        ? (dev->mhi_base + erdboff) : (dev->mhi_base + 0x0C00u);

    uint32_t ee = bar0_rd32(dev, dev->bhi_base + BHI_EXECENV_OFF);
    dev->exec_env = (enum mhi_ee)ee;

    uint32_t st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
    dev->mhi_state = (enum mhi_state)((st & MHI_STATUS_STATE_MASK) >> MHI_STATUS_STATE_SHIFT);
    dev->initialized = 1;
    return QCA6390_OK;
}

static void ce_free_pipe(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe) {
    if (!dev || !dev->ops || !dev->ops->dma_free || !pipe) return;
    if (pipe->rx_pool.cpu) dev->ops->dma_free(dev->ops->ctx, &pipe->rx_pool);
    if (pipe->status_ring.cpu) dev->ops->dma_free(dev->ops->ctx, &pipe->status_ring);
    if (pipe->ring.cpu) dev->ops->dma_free(dev->ops->ctx, &pipe->ring);
    memset(pipe, 0, sizeof(*pipe));
}

void qca6390_wifi_deinit(struct qca6390_wifi *dev) {
    if (!dev) return;
    if (dev->ops && dev->ops->dma_free) {
        if (dev->dp.rx_pool.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.rx_pool);
        if (dev->dp.tx_pool.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.tx_pool);
        if (dev->dp.wbm_link_pool.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.wbm_link_pool);
        if (dev->dp.reo_status_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.reo_status_ring.ring);
        if (dev->dp.reo_cmd_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.reo_cmd_ring.ring);
        if (dev->dp.sw2wbm_rel_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.sw2wbm_rel_ring.ring);
        if (dev->dp.wbm_idle_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.wbm_idle_ring.ring);
        if (dev->dp.rxdma_refill_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.rxdma_refill_ring.ring);
        if (dev->dp.rx_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.rx_ring.ring);
        if (dev->dp.tx_comp_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.tx_comp_ring.ring);
        if (dev->dp.tx_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.tx_ring.ring);
        if (dev->dp.shadow_mem.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.shadow_mem);
        for (uint32_t i = 0u; i < QCA6390_IPCR_RX_BUF_COUNT; ++i) {
            if (dev->ipcr_rx_bufs[i].cpu) dev->ops->dma_free(dev->ops->ctx, &dev->ipcr_rx_bufs[i]);
        }
        for (uint32_t i = 0u; i < QCA6390_QMI_MAX_MEM_SEGS; ++i) {
            if (dev->qmi_mem_bufs[i].cpu) dev->ops->dma_free(dev->ops->ctx, &dev->qmi_mem_bufs[i]);
        }
        if (dev->ipcr_tx_pkt.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->ipcr_tx_pkt);
        if (dev->mgmt_tx_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->mgmt_tx_buf);
        if (dev->htt_tx_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->htt_tx_buf);
        if (dev->htc_tx_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->htc_tx_buf);
        if (dev->wmi_tx_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->wmi_tx_buf);
        ce_free_pipe(dev, &dev->ce_htt_tx);
        ce_free_pipe(dev, &dev->ce_wmi_rx);
        ce_free_pipe(dev, &dev->ce_wmi_tx);
        ce_free_pipe(dev, &dev->ce_htc_rx);
        ce_free_pipe(dev, &dev->ce_htc_tx);
        if (dev->ce_shadow_mem.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->ce_shadow_mem);
        if (dev->bhie_vec_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->bhie_vec_buf);
        if (dev->fw_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->fw_buf);
        if (dev->ipcr_rx_ring.cpu &&
            (!dev->ctrl_seg.cpu ||
             (uint8_t *)dev->ipcr_rx_ring.cpu < (uint8_t *)dev->ctrl_seg.cpu ||
             (uint8_t *)dev->ipcr_rx_ring.cpu >= (uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_TOTAL_SIZE)) {
            dev->ops->dma_free(dev->ops->ctx, &dev->ipcr_rx_ring);
        }
        if (dev->ipcr_tx_ring.cpu &&
            (!dev->ctrl_seg.cpu ||
             (uint8_t *)dev->ipcr_tx_ring.cpu < (uint8_t *)dev->ctrl_seg.cpu ||
             (uint8_t *)dev->ipcr_tx_ring.cpu >= (uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_TOTAL_SIZE)) {
            dev->ops->dma_free(dev->ops->ctx, &dev->ipcr_tx_ring);
        }
        if (dev->ctrl_seg.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->ctrl_seg);
    }
    memset(&dev->dp, 0, sizeof(dev->dp));
    memset(dev->ipcr_rx_bufs, 0, sizeof(dev->ipcr_rx_bufs));
    memset(dev->qmi_mem_bufs, 0, sizeof(dev->qmi_mem_bufs));
    memset(&dev->ipcr_tx_pkt, 0, sizeof(dev->ipcr_tx_pkt));
    memset(&dev->htc_tx_buf, 0, sizeof(dev->htc_tx_buf));
    memset(&dev->wmi_tx_buf, 0, sizeof(dev->wmi_tx_buf));
    memset(&dev->htt_tx_buf, 0, sizeof(dev->htt_tx_buf));
    memset(&dev->mgmt_tx_buf, 0, sizeof(dev->mgmt_tx_buf));
    memset(&dev->ce_htc_tx, 0, sizeof(dev->ce_htc_tx));
    memset(&dev->ce_htc_rx, 0, sizeof(dev->ce_htc_rx));
    memset(&dev->ce_wmi_rx, 0, sizeof(dev->ce_wmi_rx));
    memset(&dev->ce_wmi_tx, 0, sizeof(dev->ce_wmi_tx));
    memset(&dev->ce_htt_tx, 0, sizeof(dev->ce_htt_tx));
    memset(&dev->ce_shadow_mem, 0, sizeof(dev->ce_shadow_mem));
    memset(&dev->htc, 0, sizeof(dev->htc));
    memset(dev->wmi_tx_q, 0, sizeof(dev->wmi_tx_q));
    dev->wmi_tx_q_head = 0u;
    dev->wmi_tx_q_tail = 0u;
    dev->wmi_tx_q_count = 0u;
    memset(&dev->mlme, 0, sizeof(dev->mlme));
    memset(&dev->bhie_vec_buf, 0, sizeof(dev->bhie_vec_buf));
    memset(&dev->fw_buf, 0, sizeof(dev->fw_buf));
    memset(&dev->ipcr_rx_ring, 0, sizeof(dev->ipcr_rx_ring));
    memset(&dev->ipcr_tx_ring, 0, sizeof(dev->ipcr_tx_ring));
    memset(&dev->ctrl_seg, 0, sizeof(dev->ctrl_seg));
    dev->ipcr_rx_wp = 0u;
    dev->ipcr_rx_rp = 0u;
    dev->ipcr_rx_posted = 0u;
    dev->ce_hw_ready = 0u;
    dev->wmi_ready = 0u;
    dev->wmi_svc_ext_rx = 0u;
    dev->htc_tx_seq = 0u;
    dev->wmi_evt_count = 0u;
    dev->last_wmi_evt_id = 0u;
    dev->wmi_scan_evt_count = 0u;
    dev->initialized = 0;
    dev->ipcr_ready = 0;
}

int qca6390_bhi_load_firmware(struct qca6390_wifi *dev, const void *fw_data, size_t fw_size) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->initialized) return QCA6390_ERR_PARAM;
    if (!fw_data || fw_size == 0u || fw_size > 0x01000000u) return QCA6390_ERR_PARAM;
    if (!dev->ops->dma_alloc || !dev->ops->dma_free) return QCA6390_ERR_PARAM;

    if (dev->fw_buf.cpu) {
        dev->ops->dma_free(dev->ops->ctx, &dev->fw_buf);
        memset(&dev->fw_buf, 0, sizeof(dev->fw_buf));
    }

    rc = dev->ops->dma_alloc(dev->ops->ctx, fw_size, &dev->fw_buf);
    if (rc != 0 || !dev->fw_buf.cpu) {
        return QCA6390_ERR_NOMEM;
    }
    dma_copy_to(dev->fw_buf.cpu, fw_data, fw_size);
    dma_wmb();

    bar0_wr32(dev, dev->bhi_base + BHI_INTVEC_OFF, 0u);
    bar0_wr32(dev, dev->bhi_base + BHI_IMGADDR_LOW_OFF, (uint32_t)(dev->fw_buf.iova & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->bhi_base + BHI_IMGADDR_HIGH_OFF, (uint32_t)(dev->fw_buf.iova >> 32));
    bar0_wr32(dev, dev->bhi_base + BHI_IMGSIZE_OFF, (uint32_t)fw_size);
    dma_wmb();
    bar0_wr32(dev, dev->bhi_base + BHI_IMGTXDB_OFF, 1u);

    for (unsigned i = 0; i < BHI_POLL_LIMIT; ++i) {
        uint32_t st = bar0_rd32(dev, dev->bhi_base + BHI_STATUS_OFF);
        uint32_t masked = st & BHI_STATUS_MASK;
        if (masked == BHI_STATUS_SUCCESS) {
            dev->exec_env = (enum mhi_ee)bar0_rd32(dev, dev->bhi_base + BHI_EXECENV_OFF);
            return QCA6390_OK;
        }
        if (masked == BHI_STATUS_ERROR) {
            return QCA6390_ERR_IO;
        }
        delay_ms(dev, 5u);
    }
    return QCA6390_ERR_TIMEOUT;
}

int qca6390_bhie_load_segments(struct qca6390_wifi *dev, const void *fw_data, size_t fw_size) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->initialized) return QCA6390_ERR_PARAM;
    if (!fw_data || fw_size == 0u || fw_size > 0x02000000u) return QCA6390_ERR_PARAM;
    if (!dev->ops->dma_alloc || !dev->ops->dma_free) return QCA6390_ERR_PARAM;

    if (dev->fw_buf.cpu) {
        dev->ops->dma_free(dev->ops->ctx, &dev->fw_buf);
        memset(&dev->fw_buf, 0, sizeof(dev->fw_buf));
    }
    if (dev->bhie_vec_buf.cpu) {
        dev->ops->dma_free(dev->ops->ctx, &dev->bhie_vec_buf);
        memset(&dev->bhie_vec_buf, 0, sizeof(dev->bhie_vec_buf));
    }

    rc = dev->ops->dma_alloc(dev->ops->ctx, fw_size, &dev->fw_buf);
    if (rc != 0 || !dev->fw_buf.cpu) return QCA6390_ERR_NOMEM;
    dma_copy_to(dev->fw_buf.cpu, fw_data, fw_size);

    size_t nseg = (fw_size + BHIE_MAX_SEG_SIZE - 1u) / BHIE_MAX_SEG_SIZE;
    size_t vec_bytes = nseg * sizeof(struct bhie_vec_entry);
    rc = dev->ops->dma_alloc(dev->ops->ctx, vec_bytes, &dev->bhie_vec_buf);
    if (rc != 0 || !dev->bhie_vec_buf.cpu) return QCA6390_ERR_NOMEM;

    volatile struct bhie_vec_entry *vecs = (volatile struct bhie_vec_entry *)dev->bhie_vec_buf.cpu;
    size_t rem = fw_size;
    size_t off = 0u;
    for (size_t i = 0; i < nseg; ++i) {
        size_t chunk = (rem > BHIE_MAX_SEG_SIZE) ? BHIE_MAX_SEG_SIZE : rem;
        vecs[i].addr = dev->fw_buf.iova + off;
        vecs[i].size = (uint64_t)chunk;
        off += chunk;
        rem -= chunk;
    }

    dma_clean_inval(dev->bhie_vec_buf.cpu, vec_bytes);
    dma_wmb();
    bar0_wr32(dev, dev->bhie_base + BHIE_TXVECADDR_LOW_OFF,
              (uint32_t)(dev->bhie_vec_buf.iova & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->bhie_base + BHIE_TXVECADDR_HIGH_OFF,
              (uint32_t)(dev->bhie_vec_buf.iova >> 32));
    bar0_wr32(dev, dev->bhie_base + BHIE_TXVECSIZE_OFF, (uint32_t)vec_bytes);
    dma_wmb();
    bar0_wr32(dev, dev->bhie_base + BHIE_TXVECDB_OFF, 1u);

    for (unsigned i = 0; i < BHI_POLL_LIMIT; ++i) {
        uint32_t st = bar0_rd32(dev, dev->bhie_base + BHIE_TXVECSTATUS_OFF);
        uint32_t code = st >> BHIE_TXVECSTATUS_STATUS_SHIFT;
        if (code == BHIE_TXVECSTATUS_COMPLETE) {
            dev->exec_env = (enum mhi_ee)bar0_rd32(dev, dev->bhi_base + BHI_EXECENV_OFF);
            return QCA6390_OK;
        }
        if (code == 2u) { // ERROR
            return QCA6390_ERR_IO;
        }
        delay_ms(dev, 5u);
    }
    return QCA6390_ERR_TIMEOUT;
}

int qca6390_mhi_power_up(struct qca6390_wifi *dev) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->initialized) return QCA6390_ERR_PARAM;
    if (!dev->ops->dma_alloc) return QCA6390_ERR_PARAM;

    if (!dev->ctrl_seg.cpu) {
        rc = dev->ops->dma_alloc(dev->ops->ctx, CTRL_SEG_TOTAL_SIZE, &dev->ctrl_seg);
        if (rc != 0 || !dev->ctrl_seg.cpu) return QCA6390_ERR_NOMEM;
    }
    dma_zero(dev->ctrl_seg.cpu, CTRL_SEG_TOTAL_SIZE);

    uint32_t st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
    if (st & MHI_STATUS_SYSERR_MASK) {
        dev->mhi_state = MHI_STATE_SYS_ERR;
        return QCA6390_ERR_IO;
    }

    int ready = ((st & MHI_STATUS_READY_MASK) != 0u &&
                 (bar0_rd32(dev, dev->mhi_base + MHI_CTRL_OFF) & MHI_CTRL_RESET_MASK) == 0u) ? 1 : 0;
    if (!ready) {
        bar0_wr32(dev, dev->mhi_base + MHI_CTRL_OFF, MHI_CTRL_RESET_MASK);
        for (unsigned i = 0; i < MHI_POLL_LIMIT; ++i) {
            st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
            uint32_t ctrl = bar0_rd32(dev, dev->mhi_base + MHI_CTRL_OFF);
            if (st & MHI_STATUS_SYSERR_MASK) {
                dev->mhi_state = MHI_STATE_SYS_ERR;
                return QCA6390_ERR_IO;
            }
            if ((ctrl & MHI_CTRL_RESET_MASK) == 0u && (st & MHI_STATUS_READY_MASK) != 0u) {
                ready = 1;
                break;
            }
            delay_ms(dev, 5u);
        }
    }
    if (!ready) return QCA6390_ERR_TIMEOUT;

    // Re-read CHDBOFF/ERDBOFF after MHI_STATUS_READY so doorbell bases reflect post-AMSS BAR0 offsets.
    uint32_t chdboff = bar0_rd32(dev, dev->mhi_base + MHI_CHDBOFF_OFF);
    if (chdboff != 0u && chdboff != 0xFFFFFFFFu && chdboff != 0xDEADBEEFu && chdboff < 0x100000u) {
        dev->chdb_base = dev->mhi_base + chdboff;
    }
    uint32_t erdboff = bar0_rd32(dev, dev->mhi_base + MHI_ERDBOFF_OFF);
    if (erdboff != 0u && erdboff != 0xFFFFFFFFu && erdboff != 0xDEADBEEFu && erdboff < 0x100000u) {
        dev->erdb_base = dev->mhi_base + erdboff;
    }

    // RMW MHICFG (0x10): clear NHWER [31:24] to 0 (all SW event rings, matching Linux mhi_init_mmio()),
    // set NER [23:16] = QCA6390_MHI_NUM_EVENT_RINGS, and preserve device-reported NHWCH [15:8] & NCH [7:0].
    uint32_t mhicfg = bar0_rd32(dev, dev->mhi_base + MHI_CFG_OFF);
    mhicfg = (mhicfg & 0x0000FFFFu) |
             (((uint32_t)QCA6390_MHI_NUM_EVENT_RINGS & 0xFFu) << 16);
    bar0_wr32(dev, dev->mhi_base + MHI_CFG_OFF, mhicfg);

    uint64_t cca = dev->ctrl_seg.iova + CTRL_SEG_CHAN_OFF;
    uint64_t eca = dev->ctrl_seg.iova + CTRL_SEG_EVT_OFF;
    uint64_t crc = dev->ctrl_seg.iova + CTRL_SEG_CMD_CTXT_OFF;
    uint64_t cmd_rbase = dev->ctrl_seg.iova + CTRL_SEG_CMD_RING_OFF;

    volatile struct mhi_cmd_ctxt *cmd_c =
        (volatile struct mhi_cmd_ctxt *)((uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_CMD_CTXT_OFF);
    cmd_c->rbase = cmd_rbase;
    cmd_c->rlen = (uint64_t)QCA6390_MHI_RING_ELEMENTS * sizeof(struct mhi_ring_elem);
    cmd_c->rp = cmd_rbase;
    cmd_c->wp = cmd_rbase;
    dev->cmd_ring_wp = 0u;

    volatile struct mhi_event_ctxt *ectxt =
        (volatile struct mhi_event_ctxt *)((uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_EVT_OFF);
    for (uint32_t er = 0; er < QCA6390_MHI_NUM_EVENT_RINGS; ++er) {
        uint32_t nelem = mhi_er_num_elements(er);
        uint64_t rbase = dev->ctrl_seg.iova + (er == 0u ? CTRL_SEG_EVT0_RING_OFF : CTRL_SEG_EVT1_RING_OFF);
        uint64_t init_wp = rbase + (uint64_t)(nelem - 1u) * sizeof(struct mhi_ring_elem);
        // Match Linux ath11k_mhi_events_qca6390: ER0 intmod=0 (32 elem), ER1 intmod=1ms (256 elem).
        ectxt[er].intmod = (er == 0u) ? 0u : (1u << 16);
        ectxt[er].ertype = 1u;
        ectxt[er].msivec = er + 1u;
        ectxt[er].rbase = rbase;
        ectxt[er].rlen = (uint64_t)nelem * sizeof(struct mhi_ring_elem);
        // Must expose free slots (wp = init_wp) before M0 so QCA6390 can post M0/EE events without ER0 overflow SYSERR (0xff05).
        ectxt[er].rp = rbase;
        ectxt[er].wp = init_wp;
        dev->er_rp_idx[er] = 0u;
        dev->er_wp_idx[er] = nelem - 1u;
    }

    // Pre-populate IPCR channel contexts (20=OUT, 21=IN) in CCA BEFORE MHI_CTRL=M0
    // (matches Linux mhi_init_dev_ctxt(): CHSTATE=DISABLED, BRSTMODE=DISABLE, chtype, erindex, rbase/rlen/rp/wp=0).
    volatile struct mhi_chan_ctxt *chans =
        (volatile struct mhi_chan_ctxt *)((uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_CHAN_OFF);

    chans[MHI_CHAN_IPCR_OUT].chcfg = MHI_CHCFG_DISABLED_NO_BRST;
    chans[MHI_CHAN_IPCR_OUT].chtype = 1u;
    chans[MHI_CHAN_IPCR_OUT].erindex = 1u;
    chans[MHI_CHAN_IPCR_OUT].rbase = 0u;
    chans[MHI_CHAN_IPCR_OUT].rlen = 0u;
    chans[MHI_CHAN_IPCR_OUT].rp = 0u;
    chans[MHI_CHAN_IPCR_OUT].wp = 0u;

    chans[MHI_CHAN_IPCR_IN].chcfg = MHI_CHCFG_DISABLED_NO_BRST;
    chans[MHI_CHAN_IPCR_IN].chtype = 2u;
    chans[MHI_CHAN_IPCR_IN].erindex = 1u;
    chans[MHI_CHAN_IPCR_IN].rbase = 0u;
    chans[MHI_CHAN_IPCR_IN].rlen = 0u;
    chans[MHI_CHAN_IPCR_IN].rp = 0u;
    chans[MHI_CHAN_IPCR_IN].wp = 0u;

    uint64_t ctrl_base = dev->ctrl_seg.iova;
    uint64_t ctrl_limit = dev->ctrl_seg.iova + CTRL_SEG_TOTAL_SIZE - 1u;
    // Choose MHIDATABASE/LIMIT strictly disjoint from [ctrl_base, ctrl_limit] AND covering
    // all subsequent bump-allocated DMA buffers above ctrl_seg (e.g. 0xA0404000..0xFFFFFFFF).
    uint64_t data_base = 0ULL;
    uint64_t data_limit = 0xFFFFFFFFULL;
    if (ctrl_limit < 0xFFFFFFFFULL) {
        data_base = ctrl_limit + 1ULL;
        data_limit = 0xFFFFFFFFULL;
    } else if (ctrl_limit < 0xFFFFFFFFFFFFFFFFULL) {
        data_base = ctrl_limit + 1ULL;
        data_limit = 0xFFFFFFFFFFFFFFFFULL;
    } else {
        data_base = 0ULL;
        data_limit = (ctrl_base > 0ULL) ? (ctrl_base - 1ULL) : 0ULL;
    }

    dma_clean_inval(dev->ctrl_seg.cpu, CTRL_SEG_TOTAL_SIZE);
    dma_wmb();
    bar0_wr32(dev, dev->mhi_base + MHI_CCABAP_LOWER_OFF, (uint32_t)(cca & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->mhi_base + MHI_CCABAP_HIGHER_OFF, (uint32_t)(cca >> 32));
    bar0_wr32(dev, dev->mhi_base + MHI_ECABAP_LOWER_OFF, (uint32_t)(eca & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->mhi_base + MHI_ECABAP_HIGHER_OFF, (uint32_t)(eca >> 32));
    bar0_wr32(dev, dev->mhi_base + MHI_CRCBAP_LOWER_OFF, (uint32_t)(crc & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->mhi_base + MHI_CRCBAP_HIGHER_OFF, (uint32_t)(crc >> 32));
    bar0_wr32(dev, dev->mhi_base + MHI_CTRLBASE_LOWER_OFF, (uint32_t)(ctrl_base & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->mhi_base + MHI_CTRLBASE_HIGHER_OFF, (uint32_t)(ctrl_base >> 32));
    bar0_wr32(dev, dev->mhi_base + MHI_CTRLLIMIT_LOWER_OFF, (uint32_t)(ctrl_limit & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->mhi_base + MHI_CTRLLIMIT_HIGHER_OFF, (uint32_t)(ctrl_limit >> 32));
    bar0_wr32(dev, dev->mhi_base + MHI_DATABASE_LOWER_OFF, (uint32_t)(data_base & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->mhi_base + MHI_DATABASE_HIGHER_OFF, (uint32_t)(data_base >> 32));
    bar0_wr32(dev, dev->mhi_base + MHI_DATALIMIT_LOWER_OFF, (uint32_t)(data_limit & 0xFFFFFFFFu));
    bar0_wr32(dev, dev->mhi_base + MHI_DATALIMIT_HIGHER_OFF, (uint32_t)(data_limit >> 32));

    bar0_wr32(dev, dev->mhi_base + MHI_CTRL_OFF,
              ((uint32_t)MHI_STATE_M0 << MHI_CTRL_STATE_SHIFT));

    for (unsigned i = 0; i < MHI_POLL_LIMIT; ++i) {
        st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
        if (st & MHI_STATUS_SYSERR_MASK) {
            dev->mhi_state = MHI_STATE_SYS_ERR;
            return QCA6390_ERR_IO;
        }
        enum mhi_state cur = (enum mhi_state)((st & MHI_STATUS_STATE_MASK) >> MHI_STATUS_STATE_SHIFT);
        if (cur == MHI_STATE_M0) {
            dev->mhi_state = MHI_STATE_M0;
            // Hold DEV_WAKE (CHDB[127] = 1) during M0 bring-up so QCA6390 does not drop to M1.
            mhi_assert_dev_wake(dev);
            // ER WP was already initialized to (N-1) before M0; compute init_wp from ctrl_seg.iova
            // without touching ectxt[er] (which shares a 64B cache line with device-owned ectxt[er].rp).
            for (uint32_t er = 0; er < QCA6390_MHI_NUM_EVENT_RINGS; ++er) {
                uint32_t nelem = mhi_er_num_elements(er);
                uint64_t ring_base = dev->ctrl_seg.iova +
                                     (er == 0u ? CTRL_SEG_EVT0_RING_OFF : CTRL_SEG_EVT1_RING_OFF);
                uint64_t init_wp = ring_base +
                                   (uint64_t)(nelem - 1u) * sizeof(struct mhi_ring_elem);
                ring_doorbell(dev, dev->erdb_base + er * 8u, init_wp);
            }
            return QCA6390_OK;
        }
        delay_ms(dev, 5u);
    }
    return QCA6390_ERR_TIMEOUT;
}

int qca6390_mhi_wait_ee(struct qca6390_wifi *dev, enum mhi_ee target_ee, unsigned max_polls) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ctrl_seg.cpu) return QCA6390_ERR_PARAM;
    if (dev->mhi_state != MHI_STATE_M0 && dev->mhi_state != MHI_STATE_M1) return QCA6390_ERR_IO;
    if (max_polls == 0u) max_polls = 1u;

    struct mhi_ring_elem ev;
    for (unsigned i = 0u; i < max_polls; ++i) {
        while (qca6390_mhi_poll_event(dev, 0u, &ev) == QCA6390_OK) {
            uint32_t ev_type = (ev.dword[1] >> 16) & 0xFFu;
            uint32_t code = (ev.dword[0] >> 24) & 0xFFu;
            if (ev_type == MHI_EV_TYPE_MHI_STATE) {
                dev->mhi_state = (enum mhi_state)code;
                if (code == (uint32_t)MHI_STATE_M0) {
                    dev->m0_ev_seen = 1u;
                } else if (code == (uint32_t)MHI_STATE_SYS_ERR) {
                    return QCA6390_ERR_IO;
                }
            } else if (ev_type == MHI_EV_TYPE_EE) {
                dev->exec_env = (enum mhi_ee)code;
                dev->ee_ev_seen = 1u;
                if (code == (uint32_t)target_ee) {
                    return QCA6390_OK;
                }
            }
        }
        delay_ms(dev, 5u);
    }
    return QCA6390_ERR_TIMEOUT;
}

int qca6390_mhi_setup_ipcr_rings(struct qca6390_wifi *dev) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->initialized || !dev->ctrl_seg.cpu) {
        return QCA6390_ERR_PARAM;
    }
    if (dev->mhi_state != MHI_STATE_M0 && dev->mhi_state != MHI_STATE_M1) {
        return QCA6390_ERR_IO;
    }

    const size_t ring_bytes = (size_t)QCA6390_MHI_IPCR_ELEMENTS * sizeof(struct mhi_ring_elem);
    // Place IPCR transfer rings inside ctrl_seg so they lie strictly within [MHICTRLBASE, MHICTRLLIMIT].
    dev->ipcr_tx_ring.cpu = (uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_IPCR_TX_OFF;
    dev->ipcr_tx_ring.iova = dev->ctrl_seg.iova + CTRL_SEG_IPCR_TX_OFF;
    dev->ipcr_tx_ring.size = ring_bytes;
    dev->ipcr_tx_ring.handle = NULL;
    dev->ipcr_tx_ring.map_handle = NULL;

    dev->ipcr_rx_ring.cpu = (uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_IPCR_RX_OFF;
    dev->ipcr_rx_ring.iova = dev->ctrl_seg.iova + CTRL_SEG_IPCR_RX_OFF;
    dev->ipcr_rx_ring.size = ring_bytes;
    dev->ipcr_rx_ring.handle = NULL;
    dev->ipcr_rx_ring.map_handle = NULL;

    dma_zero(dev->ipcr_tx_ring.cpu, ring_bytes);
    dma_zero(dev->ipcr_rx_ring.cpu, ring_bytes);

    volatile struct mhi_chan_ctxt *chans =
        (volatile struct mhi_chan_ctxt *)((uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_CHAN_OFF);

    // MHI v1.0 CHCFG: BRSTMODE=2 (MHI_DB_BRST_DISABLE) in [9:8], CHSTATE=1 (ENABLED) in [7:0].
    chans[MHI_CHAN_IPCR_OUT].chcfg = MHI_CHCFG_ENABLED_NO_BRST;
    chans[MHI_CHAN_IPCR_OUT].chtype = 1u;
    chans[MHI_CHAN_IPCR_OUT].erindex = 1u;
    chans[MHI_CHAN_IPCR_OUT].rbase = dev->ipcr_tx_ring.iova;
    chans[MHI_CHAN_IPCR_OUT].rlen = (uint64_t)ring_bytes;
    chans[MHI_CHAN_IPCR_OUT].rp = dev->ipcr_tx_ring.iova;
    chans[MHI_CHAN_IPCR_OUT].wp = dev->ipcr_tx_ring.iova;

    chans[MHI_CHAN_IPCR_IN].chcfg = MHI_CHCFG_ENABLED_NO_BRST;
    chans[MHI_CHAN_IPCR_IN].chtype = 2u;
    chans[MHI_CHAN_IPCR_IN].erindex = 1u;
    chans[MHI_CHAN_IPCR_IN].rbase = dev->ipcr_rx_ring.iova;
    chans[MHI_CHAN_IPCR_IN].rlen = (uint64_t)ring_bytes;
    chans[MHI_CHAN_IPCR_IN].rp = dev->ipcr_rx_ring.iova;
    chans[MHI_CHAN_IPCR_IN].wp = dev->ipcr_rx_ring.iova;
    dma_clean_inval((const void *)&chans[MHI_CHAN_IPCR_OUT], sizeof(struct mhi_chan_ctxt));
    dma_clean_inval((const void *)&chans[MHI_CHAN_IPCR_IN], sizeof(struct mhi_chan_ctxt));
    dma_wmb();

    dev->ipcr_ready = 1;
    return QCA6390_OK;
}

static void select_bar0_window(struct qca6390_wifi *dev, uint32_t soc_addr) {
    uint32_t base = soc_addr & ~QCA6390_PCIE_WINDOW_MASK;
    if (dev->remap_window_base != base) {
        bar0_wr32(dev, QCA6390_PCIE_REMAP_CTRL_OFF,
                  QCA6390_PCIE_REMAP_ENABLE | ((base >> 19) & 0x3FFu));
        (void)bar0_rd32(dev, QCA6390_PCIE_REMAP_CTRL_OFF);
        dev->remap_window_base = base;
    }
}

uint32_t qca6390_bar0_remap_read32(struct qca6390_wifi *dev, uint32_t soc_addr) {
    if (validate_dev(dev) != QCA6390_OK) return 0xFFFFFFFFu;
    if (soc_addr < QCA6390_PCIE_WINDOW_START) return bar0_rd32(dev, soc_addr);
    select_bar0_window(dev, soc_addr);
    return bar0_rd32(dev, QCA6390_PCIE_WINDOW_START + (soc_addr & QCA6390_PCIE_WINDOW_MASK));
}

void qca6390_bar0_remap_write32(struct qca6390_wifi *dev, uint32_t soc_addr, uint32_t val) {
    if (validate_dev(dev) != QCA6390_OK) return;
    if (soc_addr < QCA6390_PCIE_WINDOW_START) {
        bar0_wr32(dev, soc_addr, val);
        return;
    }
    select_bar0_window(dev, soc_addr);
    bar0_wr32(dev, QCA6390_PCIE_WINDOW_START + (soc_addr & QCA6390_PCIE_WINDOW_MASK), val);
}

int qca6390_mhi_poll_event(struct qca6390_wifi *dev, uint32_t er_idx, struct mhi_ring_elem *out_elem) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ctrl_seg.cpu || er_idx >= QCA6390_MHI_NUM_EVENT_RINGS || !out_elem) {
        return QCA6390_ERR_PARAM;
    }
    volatile struct mhi_event_ctxt *ectxt =
        &((volatile struct mhi_event_ctxt *)((uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_EVT_OFF))[er_idx];
    dma_clean_inval((const void *)ectxt, sizeof(*ectxt));
    uint64_t rbase = ectxt->rbase;
    uint64_t rlen = ectxt->rlen;
    uint64_t dev_rp = ectxt->rp;
    if (rlen == 0u || dev_rp < rbase || dev_rp >= rbase + rlen) return QCA6390_ERR_PROTO;

    uint64_t dev_rp_off = dev_rp - rbase;
    if ((dev_rp_off % sizeof(struct mhi_ring_elem)) != 0u) return QCA6390_ERR_PROTO;
    uint32_t dev_rp_idx = (uint32_t)(dev_rp_off / sizeof(struct mhi_ring_elem));
    if (dev_rp_idx == dev->er_rp_idx[er_idx]) return QCA6390_ERR_TIMEOUT;

    uint32_t ring_base_off = (er_idx == 0u) ? CTRL_SEG_EVT0_RING_OFF : CTRL_SEG_EVT1_RING_OFF;
    uint64_t elem_off = (uint64_t)dev->er_rp_idx[er_idx] * sizeof(struct mhi_ring_elem);
    dma_copy_from(out_elem, (const uint8_t *)dev->ctrl_seg.cpu + ring_base_off + elem_off,
                  sizeof(*out_elem));
    if (er_idx == 0u) {
        dev->last_er0_dw0 = out_elem->dword[0];
        dev->last_er0_dw1 = out_elem->dword[1];
    }

    // Per MHI v1.0, device owns ectxt->rp; for non-burst ERs host advances local rp_idx and
    // rings ERDB with next_wp WITHOUT dirtying ectxt->wp (same cache line as device-owned rp).
    uint32_t nelem = mhi_er_num_elements(er_idx);
    dev->er_rp_idx[er_idx] = (dev->er_rp_idx[er_idx] + 1u) % nelem;
    uint32_t next_wp_idx = (dev->er_rp_idx[er_idx] + nelem - 1u) % nelem;
    dev->er_wp_idx[er_idx] = next_wp_idx;
    uint64_t next_wp = rbase + (uint64_t)next_wp_idx * sizeof(struct mhi_ring_elem);
    int skip_erdb = 0;
    if (er_idx == 0u) {
        uint32_t ev_type = (out_elem->dword[1] >> 16) & 0xFFu;
        uint32_t code = (out_elem->dword[0] >> 24) & 0xFFu;
        if (ev_type == MHI_EV_TYPE_MHI_STATE) {
            if (code == (uint32_t)MHI_STATE_M1) {
                mhi_assert_dev_wake(dev);
                bar0_wr32(dev, dev->mhi_base + MHI_CTRL_OFF,
                          ((uint32_t)MHI_STATE_M0 << MHI_CTRL_STATE_SHIFT));
                int woke = 0;
                for (unsigned i = 0u; i < 10u; ++i) {
                    uint32_t st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
                    if (st != 0xFFFFFFFFu && (st & MHI_STATUS_SYSERR_MASK) != 0u) {
                        dev->mhi_state = MHI_STATE_SYS_ERR;
                        skip_erdb = 1;
                        break;
                    }
                    enum mhi_state cur = (enum mhi_state)((st & MHI_STATUS_STATE_MASK) >> MHI_STATUS_STATE_SHIFT);
                    if (st != 0xFFFFFFFFu && cur == MHI_STATE_M0) {
                        dev->mhi_state = MHI_STATE_M0;
                        woke = 1;
                        break;
                    }
                    delay_ms(dev, 1u);
                }
                if (!woke) {
                    skip_erdb = 1;
                }
            } else if (code == (uint32_t)MHI_STATE_SYS_ERR) {
                dev->mhi_state = MHI_STATE_SYS_ERR;
                skip_erdb = 1;
            }
        }
    }
    if (!skip_erdb) {
        ring_doorbell(dev, dev->erdb_base + er_idx * 8u, next_wp);
    }
    return QCA6390_OK;
}

void qca6390_mhi_keep_awake(struct qca6390_wifi *dev) {
    if (validate_dev(dev) != QCA6390_OK) return;
    mhi_assert_dev_wake(dev);
    bar0_wr32(dev, QCA6390_PCIE_SOC_WAKE_REG, 1u);
}

int qca6390_pci_check_link_alive(struct qca6390_wifi *dev) {
    if (validate_dev(dev) != QCA6390_OK) return 0;
    uint32_t st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
    if (st == 0xFFFFFFFFu) {
        // QCA6390 firmware can autonomously enter MHI M2 where MHISTATUS reads 0xFFFFFFFF
        // while PCIe config space stays alive. Assert SOC_WAKE + MHI WAKE_DB and poll up to 10 ms.
        bar0_wr32(dev, QCA6390_PCIE_SOC_WAKE_REG, 1u);
        mhi_assert_dev_wake(dev);
        for (unsigned i = 0u; i < 10u; ++i) {
            delay_ms(dev, 1u);
            st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
            if (st != 0xFFFFFFFFu) {
                dev->remap_window_base = 0u;
                break;
            }
        }
        if (st == 0xFFFFFFFFu) {
            return 0;
        }
    }
    if ((st & MHI_STATUS_SYSERR_MASK) != 0u) {
        dev->mhi_state = MHI_STATE_SYS_ERR;
        return 0;
    }
    enum mhi_state cur = (enum mhi_state)((st & MHI_STATUS_STATE_MASK) >> MHI_STATUS_STATE_SHIFT);
    if (cur == MHI_STATE_SYS_ERR) {
        dev->mhi_state = MHI_STATE_SYS_ERR;
        return 0;
    }
    if (cur == MHI_STATE_M1 || cur == MHI_STATE_M2) {
        mhi_assert_dev_wake(dev);
        bar0_wr32(dev, QCA6390_PCIE_SOC_WAKE_REG, 1u);
        if (cur == MHI_STATE_M1) {
            bar0_wr32(dev, dev->mhi_base + MHI_CTRL_OFF,
                      ((uint32_t)MHI_STATE_M0 << MHI_CTRL_STATE_SHIFT));
        }
        dev->remap_window_base = 0u;
        for (unsigned i = 0u; i < 10u; ++i) {
            delay_ms(dev, 1u);
            st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
            if (st == 0xFFFFFFFFu) continue;
            if ((st & MHI_STATUS_SYSERR_MASK) != 0u) {
                dev->mhi_state = MHI_STATE_SYS_ERR;
                return 0;
            }
            cur = (enum mhi_state)((st & MHI_STATUS_STATE_MASK) >> MHI_STATUS_STATE_SHIFT);
            if (cur == MHI_STATE_M0) {
                dev->mhi_state = MHI_STATE_M0;
                return 1;
            }
        }
        dev->mhi_state = cur;
        return 0;
    }
    dev->mhi_state = cur;
    return 1;
}

int qca6390_ce_wmi_tx_is_idle(struct qca6390_wifi *dev) {
    if (validate_dev(dev) != QCA6390_OK || !dev->ce_hw_ready ||
        dev->ce_wmi_tx.hp_reg_off == 0u || dev->ce_wmi_tx.tp_reg_off == 0u) {
        return 0;
    }
    if (!qca6390_pci_check_link_alive(dev)) {
        return 0;
    }
    uint32_t hw_hp = qca6390_bar0_remap_read32(dev, dev->ce_wmi_tx.hp_reg_off);
    uint32_t hw_tp = qca6390_bar0_remap_read32(dev, dev->ce_wmi_tx.tp_reg_off);
    return (hw_hp != 0xFFFFFFFFu && hw_tp != 0xFFFFFFFFu && hw_hp == hw_tp) ? 1 : 0;
}

static int qca6390_mhi_send_chan_cmd(struct qca6390_wifi *dev, uint32_t chan_id, uint32_t cmd_type) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ctrl_seg.cpu || chan_id >= QCA6390_MHI_MAX_CHANNELS) {
        return QCA6390_ERR_PARAM;
    }
    if (dev->mhi_state != MHI_STATE_M0 && dev->mhi_state != MHI_STATE_M1) return QCA6390_ERR_IO;

    dev->last_cmd_chan = chan_id;
    dev->last_cmd_cc = 0xFFu;
    dev->last_cmd_ev_dw0 = 0u;
    dev->last_cmd_ev_dw1 = 0u;
    dev->pre_cmd_mhi_st = bar0_rd32(dev, dev->mhi_base + MHI_STATUS_OFF);
    if ((dev->pre_cmd_mhi_st & MHI_STATUS_SYSERR_MASK) != 0u) {
        dev->mhi_state = MHI_STATE_SYS_ERR;
        return QCA6390_ERR_IO;
    }

    volatile struct mhi_ring_elem *cmd_ring =
        (volatile struct mhi_ring_elem *)((uint8_t *)dev->ctrl_seg.cpu + CTRL_SEG_CMD_RING_OFF);
    uint32_t idx = dev->cmd_ring_wp % QCA6390_MHI_RING_ELEMENTS;
    cmd_ring[idx].ptr = 0u;
    cmd_ring[idx].dword[0] = 0u;
    cmd_ring[idx].dword[1] = (chan_id << 24) | ((cmd_type & 0xFFu) << MHI_TRE_TYPE_SHIFT);

    dev->cmd_ring_wp = (idx + 1u) % QCA6390_MHI_RING_ELEMENTS;
    uint64_t wp_iova = dev->ctrl_seg.iova + CTRL_SEG_CMD_RING_OFF +
                       (uint64_t)dev->cmd_ring_wp * sizeof(struct mhi_ring_elem);
    // Do NOT write cmd_c->wp or clean/inval cmd_c after M0 (shares 64B cache line with device-owned cmd_c->rp);
    // CRDB doorbell delivers wp directly to the device.
    dma_clean_inval((const void *)&cmd_ring[idx], sizeof(struct mhi_ring_elem));
    ring_doorbell(dev, dev->mhi_base + MHI_CRDB_LOWER_OFF, wp_iova);

    // Wait specifically for MHI_EV_TYPE_CMD (0x21) completion on ER0, handling
    // asynchronous MHI_STATE (0x20) / EE (0x40) events posted during M0 bring-up.
    struct mhi_ring_elem ev;
    for (unsigned i = 0; i < MHI_POLL_LIMIT; ++i) {
        while (qca6390_mhi_poll_event(dev, 0u, &ev) == QCA6390_OK) {
            uint32_t ev_type = (ev.dword[1] >> 16) & 0xFFu;
            uint32_t code = (ev.dword[0] >> 24) & 0xFFu;
            if (ev_type == MHI_EV_TYPE_MHI_STATE) {
                dev->mhi_state = (enum mhi_state)code;
                if (code == (uint32_t)MHI_STATE_M0) {
                    dev->m0_ev_seen = 1u;
                } else if (code == (uint32_t)MHI_STATE_SYS_ERR) {
                    return QCA6390_ERR_IO;
                }
            } else if (ev_type == MHI_EV_TYPE_EE) {
                dev->exec_env = (enum mhi_ee)code;
                dev->ee_ev_seen = 1u;
            } else if (ev_type == MHI_EV_TYPE_CMD) {
                dev->last_cmd_cc = code;
                dev->last_cmd_ev_dw0 = ev.dword[0];
                dev->last_cmd_ev_dw1 = ev.dword[1];
                return (code == MHI_EV_CC_SUCCESS) ? QCA6390_OK : QCA6390_ERR_IO;
            }
        }
        delay_ms(dev, 2u);
    }
    return QCA6390_ERR_TIMEOUT;
}

int qca6390_mhi_start_channel(struct qca6390_wifi *dev, uint32_t chan_id) {
    return qca6390_mhi_send_chan_cmd(dev, chan_id, MHI_CMD_START_CHAN);
}

int qca6390_mhi_reset_channel(struct qca6390_wifi *dev, uint32_t chan_id) {
    return qca6390_mhi_send_chan_cmd(dev, chan_id, MHI_CMD_RESET_CHAN);
}

int qca6390_mhi_send_ipcr(struct qca6390_wifi *dev, const void *data, size_t len) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ipcr_ready || !data || len == 0u || len > 4096u) {
        return QCA6390_ERR_PARAM;
    }
    if (!dev->ipcr_tx_pkt.cpu) {
        // 4 rotating 4 KiB slots so back-to-back RESUME_TX + QMI requests never overwrite in-flight DMA.
        rc = dev->ops->dma_alloc(dev->ops->ctx, 4u * 4096u, &dev->ipcr_tx_pkt);
        if (rc != 0 || !dev->ipcr_tx_pkt.cpu) return QCA6390_ERR_NOMEM;
    }
    uint32_t idx = dev->ipcr_tx_wp % QCA6390_MHI_IPCR_ELEMENTS;
    size_t slot_off = (size_t)(idx & 3u) * 4096u;
    uint8_t *slot_cpu = (uint8_t *)dev->ipcr_tx_pkt.cpu + slot_off;
    uint64_t slot_iova = dev->ipcr_tx_pkt.iova + (uint64_t)slot_off;
    dma_copy_to(slot_cpu, data, len);

    volatile struct mhi_ring_elem *ring = (volatile struct mhi_ring_elem *)dev->ipcr_tx_ring.cpu;
    ring[idx].ptr = slot_iova;
    ring[idx].dword[0] = (uint32_t)len;
    ring[idx].dword[1] = ((uint32_t)MHI_TRE_TYPE_TRANSFER << MHI_TRE_TYPE_SHIFT) | MHI_TRE_IEOT;

    dev->ipcr_tx_wp = (idx + 1u) % QCA6390_MHI_IPCR_ELEMENTS;
    uint64_t wp_iova = dev->ipcr_tx_ring.iova + (uint64_t)dev->ipcr_tx_wp * sizeof(struct mhi_ring_elem);
    // BRST_DISABLE channel delivers wp via CHDB doorbell; do NOT dirty chans[MHI_CHAN_IPCR_OUT] after M0.
    dma_clean_inval((const void *)&ring[idx], sizeof(struct mhi_ring_elem));

    ring_doorbell(dev, dev->chdb_base + MHI_CHAN_IPCR_OUT * 8u, wp_iova);
    return QCA6390_OK;
}

int qca6390_mhi_post_ipcr_rx_bufs(struct qca6390_wifi *dev) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ipcr_ready || !dev->ipcr_rx_ring.cpu || !dev->ctrl_seg.cpu) {
        return QCA6390_ERR_PARAM;
    }
    if (!dev->ops->dma_alloc) return QCA6390_ERR_PARAM;
    if (dev->ipcr_rx_posted) return QCA6390_OK;

    // Phase 1: allocate all RX buffers before mutating ring descriptors or wp.
    uint8_t newly_alloc[QCA6390_IPCR_RX_BUF_COUNT];
    memset(newly_alloc, 0, sizeof(newly_alloc));
    for (uint32_t i = 0u; i < QCA6390_IPCR_RX_BUF_COUNT; ++i) {
        if (!dev->ipcr_rx_bufs[i].cpu) {
            rc = dev->ops->dma_alloc(dev->ops->ctx, QCA6390_IPCR_RX_BUF_SIZE, &dev->ipcr_rx_bufs[i]);
            if (rc != 0 || !dev->ipcr_rx_bufs[i].cpu) {
                if (dev->ops->dma_free) {
                    for (uint32_t j = 0u; j < i; ++j) {
                        if (newly_alloc[j] && dev->ipcr_rx_bufs[j].cpu) {
                            dev->ops->dma_free(dev->ops->ctx, &dev->ipcr_rx_bufs[j]);
                            memset(&dev->ipcr_rx_bufs[j], 0, sizeof(dev->ipcr_rx_bufs[j]));
                        }
                    }
                }
                return QCA6390_ERR_NOMEM;
            }
            newly_alloc[i] = 1u;
        }
    }

    // Phase 2: zero buffers, populate RX ring TREs, update wp and ring doorbell.
    volatile struct mhi_ring_elem *ring = (volatile struct mhi_ring_elem *)dev->ipcr_rx_ring.cpu;
    for (uint32_t i = 0u; i < QCA6390_IPCR_RX_BUF_COUNT; ++i) {
        dma_zero(dev->ipcr_rx_bufs[i].cpu, QCA6390_IPCR_RX_BUF_SIZE);

        uint32_t idx = dev->ipcr_rx_wp % QCA6390_MHI_IPCR_ELEMENTS;
        ring[idx].ptr = dev->ipcr_rx_bufs[i].iova;
        ring[idx].dword[0] = QCA6390_IPCR_RX_BUF_SIZE;
        ring[idx].dword[1] = ((uint32_t)MHI_TRE_TYPE_TRANSFER << MHI_TRE_TYPE_SHIFT) | MHI_TRE_IEOT;
        dev->ipcr_rx_wp = (idx + 1u) % QCA6390_MHI_IPCR_ELEMENTS;
    }

    uint64_t wp_iova = dev->ipcr_rx_ring.iova + (uint64_t)dev->ipcr_rx_wp * sizeof(struct mhi_ring_elem);
    // BRST_DISABLE channel delivers wp via CHDB doorbell; do NOT dirty chans[MHI_CHAN_IPCR_IN] after M0.
    dma_clean_inval(dev->ipcr_rx_ring.cpu, dev->ipcr_rx_ring.size);
    ring_doorbell(dev, dev->chdb_base + MHI_CHAN_IPCR_IN * 8u, wp_iova);
    dev->ipcr_rx_posted = 1u;
    return QCA6390_OK;
}

int qca6390_mhi_poll_ipcr_rx(struct qca6390_wifi *dev, uint8_t *out_buf, size_t cap, size_t *out_len) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ipcr_ready || !dev->ipcr_rx_posted || !out_buf || !out_len || cap == 0u) {
        return QCA6390_ERR_PARAM;
    }
    *out_len = 0u;

    const size_t ring_bytes = (size_t)QCA6390_MHI_IPCR_ELEMENTS * sizeof(struct mhi_ring_elem);
    volatile struct mhi_ring_elem *rx_ring = (volatile struct mhi_ring_elem *)dev->ipcr_rx_ring.cpu;
    struct mhi_ring_elem ev;

    for (uint32_t tries = 0u; tries < QCA6390_MHI_ER1_ELEMENTS; ++tries) {
        rc = qca6390_mhi_poll_event(dev, 1u, &ev);
        if (rc != QCA6390_OK) return rc;

        uint32_t ev_type = (ev.dword[1] >> 16) & 0xFFu;
        uint32_t chid = (ev.dword[1] >> 24) & 0xFFu;
        if (ev_type != MHI_EV_TYPE_TX || chid != MHI_CHAN_IPCR_IN) {
            continue;
        }

        // Locate the completed RX buffer via the TRE pointer in ev.ptr (or fallback to FIFO order).
        struct qca6390_dma_buf *rx_buf = NULL;
        uint64_t target_iova = 0u;
        if (ev.ptr >= dev->ipcr_rx_ring.iova &&
            ev.ptr < dev->ipcr_rx_ring.iova + ring_bytes &&
            ((ev.ptr - dev->ipcr_rx_ring.iova) % sizeof(struct mhi_ring_elem)) == 0u) {
            uint32_t tre_idx = (uint32_t)((ev.ptr - dev->ipcr_rx_ring.iova) / sizeof(struct mhi_ring_elem));
            target_iova = rx_ring[tre_idx].ptr;
        } else {
            target_iova = ev.ptr;
        }
        uint32_t matched_idx = dev->ipcr_rx_rp % QCA6390_IPCR_RX_BUF_COUNT;
        for (uint32_t i = 0u; i < QCA6390_IPCR_RX_BUF_COUNT; ++i) {
            if (dev->ipcr_rx_bufs[i].cpu && dev->ipcr_rx_bufs[i].iova == target_iova) {
                rx_buf = &dev->ipcr_rx_bufs[i];
                matched_idx = i;
                break;
            }
        }
        if (!rx_buf) {
            rx_buf = &dev->ipcr_rx_bufs[matched_idx];
        }
        if (!rx_buf->cpu) {
            return QCA6390_ERR_IO;
        }
        dev->ipcr_rx_rp = (matched_idx + 1u) % QCA6390_IPCR_RX_BUF_COUNT;

        size_t xfer_len = (size_t)(ev.dword[0] & 0xFFFFu);
        if (xfer_len > QCA6390_IPCR_RX_BUF_SIZE) {
            xfer_len = QCA6390_IPCR_RX_BUF_SIZE;
        }

        int copy_rc = QCA6390_OK;
        if (xfer_len > cap) {
            copy_rc = QCA6390_ERR_NOMEM;
        } else {
            if (xfer_len > 0u) {
                dma_copy_from(out_buf, rx_buf->cpu, xfer_len);
            }
            *out_len = xfer_len;
        }

        // Re-post the RX buffer back to MHI_CHAN_IPCR_IN and ring CHDB[21].
        dma_clean_inval(rx_buf->cpu, QCA6390_IPCR_RX_BUF_SIZE);
        uint32_t wp_idx = dev->ipcr_rx_wp % QCA6390_MHI_IPCR_ELEMENTS;
        rx_ring[wp_idx].ptr = rx_buf->iova;
        rx_ring[wp_idx].dword[0] = QCA6390_IPCR_RX_BUF_SIZE;
        rx_ring[wp_idx].dword[1] = ((uint32_t)MHI_TRE_TYPE_TRANSFER << MHI_TRE_TYPE_SHIFT) | MHI_TRE_IEOT;
        dev->ipcr_rx_wp = (wp_idx + 1u) % QCA6390_MHI_IPCR_ELEMENTS;

        uint64_t wp_iova = dev->ipcr_rx_ring.iova + (uint64_t)dev->ipcr_rx_wp * sizeof(struct mhi_ring_elem);
        // BRST_DISABLE channel delivers wp via CHDB doorbell; only clean the reposted TRE.
        dma_clean_inval((const void *)&rx_ring[wp_idx], sizeof(struct mhi_ring_elem));
        ring_doorbell(dev, dev->chdb_base + MHI_CHAN_IPCR_IN * 8u, wp_iova);
        return copy_rc;
    }
    return QCA6390_ERR_TIMEOUT;
}

int qca6390_qrtr_encode_hello(uint8_t *buf, size_t cap, size_t *out_len, uint32_t node_id) {
    if (!buf || !out_len || cap < QRTR_HDR_V1_SIZE + QRTR_CTRL_PKT_SIZE) {
        return QCA6390_ERR_PARAM;
    }
    memset(buf, 0, QRTR_HDR_V1_SIZE + QRTR_CTRL_PKT_SIZE);
    put_le32(buf + 0u,  QRTR_VERSION_1);
    put_le32(buf + 4u,  QRTR_TYPE_HELLO);
    put_le32(buf + 8u,  node_id);
    put_le32(buf + 12u, QRTR_PORT_CTRL);
    put_le32(buf + 16u, 0u);
    put_le32(buf + 20u, QRTR_CTRL_PKT_SIZE);
    put_le32(buf + 24u, 0xFFFFFFFFu);
    put_le32(buf + 28u, QRTR_PORT_CTRL);
    put_le32(buf + QRTR_HDR_V1_SIZE, QRTR_TYPE_HELLO);
    *out_len = QRTR_HDR_V1_SIZE + QRTR_CTRL_PKT_SIZE;
    return QCA6390_OK;
}

static int qca6390_qrtr_encode_resume_tx(uint8_t *buf, size_t cap, size_t *out_len,
                                         uint32_t local_node, uint32_t local_port,
                                         uint32_t remote_node) {
    if (!buf || !out_len || cap < QRTR_HDR_V1_SIZE + QRTR_CTRL_PKT_SIZE) {
        return QCA6390_ERR_PARAM;
    }
    memset(buf, 0, QRTR_HDR_V1_SIZE + QRTR_CTRL_PKT_SIZE);
    put_le32(buf + 0u,  QRTR_VERSION_1);
    put_le32(buf + 4u,  QRTR_TYPE_RESUME_TX);
    put_le32(buf + 8u,  local_node);
    put_le32(buf + 12u, QRTR_PORT_CTRL);
    put_le32(buf + 16u, 0u);
    put_le32(buf + 20u, QRTR_CTRL_PKT_SIZE);
    put_le32(buf + 24u, remote_node);
    put_le32(buf + 28u, QRTR_PORT_CTRL);
    put_le32(buf + QRTR_HDR_V1_SIZE + 0u, QRTR_TYPE_RESUME_TX);
    put_le32(buf + QRTR_HDR_V1_SIZE + 4u, local_node);
    put_le32(buf + QRTR_HDR_V1_SIZE + 8u, local_port);
    *out_len = QRTR_HDR_V1_SIZE + QRTR_CTRL_PKT_SIZE;
    return QCA6390_OK;
}

int qca6390_qrtr_encode_data(uint8_t *buf, size_t cap, size_t *out_len,
                             uint32_t src_node, uint32_t src_port,
                             uint32_t dst_node, uint32_t dst_port,
                             const uint8_t *payload, size_t payload_len) {
    if (!buf || !out_len || (!payload && payload_len > 0u)) {
        return QCA6390_ERR_PARAM;
    }
    size_t padded_len = (payload_len + 3u) & ~(size_t)3u;
    if (padded_len > cap || QRTR_HDR_V1_SIZE > cap - padded_len) {
        return QCA6390_ERR_NOMEM;
    }
    put_le32(buf + 0u,  QRTR_VERSION_1);
    put_le32(buf + 4u,  QRTR_TYPE_DATA);
    put_le32(buf + 8u,  src_node);
    put_le32(buf + 12u, src_port);
    put_le32(buf + 16u, 0u);
    put_le32(buf + 20u, (uint32_t)payload_len);
    put_le32(buf + 24u, dst_node);
    put_le32(buf + 28u, dst_port);
    if (payload_len > 0u && payload != buf + QRTR_HDR_V1_SIZE) {
        memcpy(buf + QRTR_HDR_V1_SIZE, payload, payload_len);
    }
    if (padded_len > payload_len) {
        memset(buf + QRTR_HDR_V1_SIZE + payload_len, 0, padded_len - payload_len);
    }
    *out_len = QRTR_HDR_V1_SIZE + padded_len;
    return QCA6390_OK;
}

int qca6390_qrtr_parse_packet(const uint8_t *buf, size_t len, struct qca6390_qrtr_msg *out) {
    if (!buf || !out || len < QRTR_HDR_V2_SIZE) {
        return QCA6390_ERR_PARAM;
    }
    memset(out, 0, sizeof(*out));

    uint32_t type = 0u;
    uint32_t size = 0u;
    size_t hdr_len = 0u;

    if (buf[0] == QRTR_VERSION_2) {
        // QRTR v2 (16-byte header + optional optlen):
        // [0]=ver(3), [1]=type, [2]=flags, [3]=optlen, [4..7]=size,
        // [8..9]=src_node, [10..11]=src_port, [12..13]=dst_node, [14..15]=dst_port.
        hdr_len = QRTR_HDR_V2_SIZE + (size_t)buf[3];
        if (hdr_len > len) return QCA6390_ERR_PROTO;
        type = buf[1];
        size = get_le32(buf + 4u);
        if ((size_t)size > len - hdr_len) return QCA6390_ERR_PROTO;
        out->version = QRTR_VERSION_2;
        out->type = (uint8_t)type;
        out->flags = buf[2];
        out->src_node = get_le16(buf + 8u);
        out->src_port = get_le16(buf + 10u);
        out->dst_node = get_le16(buf + 12u);
        out->dst_port = get_le16(buf + 14u);
        if (out->src_port == 0xFFFEu) out->src_port = QRTR_PORT_CTRL;
        if (out->dst_port == 0xFFFEu) out->dst_port = QRTR_PORT_CTRL;
        out->size = size;
        out->payload = (size > 0u) ? (buf + hdr_len) : NULL;
    } else {
        if (len < QRTR_HDR_V1_SIZE) return QCA6390_ERR_PARAM;
        uint32_t ver = get_le32(buf + 0u);
        if (ver != QRTR_VERSION_1) return QCA6390_ERR_PROTO;
        hdr_len = QRTR_HDR_V1_SIZE;
        type = get_le32(buf + 4u);
        size = get_le32(buf + 20u);
        if (type > 0xFFu || (size_t)size > len - hdr_len) return QCA6390_ERR_PROTO;

        out->version = (uint8_t)ver;
        out->type = (uint8_t)type;
        out->src_node = get_le32(buf + 8u);
        out->src_port = get_le32(buf + 12u);
        out->flags = (uint8_t)(get_le32(buf + 16u) & 0xFFu);
        out->size = size;
        out->dst_node = get_le32(buf + 24u);
        out->dst_port = get_le32(buf + 28u);
        out->payload = (size > 0u) ? (buf + hdr_len) : NULL;
    }

    if ((type == QRTR_TYPE_NEW_SERVER || type == QRTR_TYPE_DEL_SERVER) && size >= 12u) {
        out->ctrl_service = get_le32(out->payload + 4u);
        out->ctrl_instance = get_le32(out->payload + 8u);
        if (size >= 20u) {
            out->ctrl_node = get_le32(out->payload + 12u);
            out->ctrl_port = get_le32(out->payload + 16u);
        }
    }
    return QCA6390_OK;
}

// --- QMI WLFW (Service 0x45) ---

void qca6390_qmi_wlfw_init(struct qca6390_qmi_wlfw *qmi, uint32_t wlfw_node, uint32_t wlfw_port,
                           uint64_t msa_addr, uint32_t msa_size) {
    if (!qmi) return;
    memset(qmi, 0, sizeof(*qmi));
    qmi->state = (wlfw_port != 0u) ? QMI_WLFW_STATE_IND_REG : QMI_WLFW_STATE_INIT;
    qmi->wlfw_discovered = (wlfw_port != 0u) ? 1u : 0u;
    qmi->txn_id = 1u;
    qmi->wlfw_node = wlfw_node;
    qmi->wlfw_port = wlfw_port;
    qmi->msa_addr = msa_addr;
    qmi->msa_size = msa_size;
    qmi->m3_addr = msa_addr;
    qmi->m3_size = msa_size;
    qmi->board_id = 0xFFu;
}

static size_t append_tlv_u8(uint8_t *p, uint8_t type, uint8_t val) {
    p[0] = type;
    put_le16(p + 1u, 1u);
    p[3] = val;
    return 4u;
}

static size_t append_tlv_u32(uint8_t *p, uint8_t type, uint32_t val) {
    p[0] = type;
    put_le16(p + 1u, 4u);
    put_le32(p + 3u, val);
    return 7u;
}

static size_t append_tlv_u64(uint8_t *p, uint8_t type, uint64_t val) {
    p[0] = type;
    put_le16(p + 1u, 8u);
    put_le64(p + 3u, val);
    return 11u;
}

static size_t append_tlv_bytes(uint8_t *p, uint8_t type, const uint8_t *data, uint16_t len) {
    p[0] = type;
    put_le16(p + 1u, len);
    if (len > 0u && data) memcpy(p + 3u, data, len);
    return 3u + (size_t)len;
}

static size_t append_tlv_len16_bytes(uint8_t *p, uint8_t type, const uint8_t *data, uint16_t len) {
    p[0] = type;
    put_le16(p + 1u, (uint16_t)(2u + len));
    put_le16(p + 3u, len);
    if (len > 0u && data) memcpy(p + 5u, data, len);
    return 5u + (size_t)len;
}

static int qmi_state_expects_host_req(enum qca6390_qmi_state st) {
    switch (st) {
    case QMI_WLFW_STATE_IND_REG:
    case QMI_WLFW_STATE_HOST_CAP:
    case QMI_WLFW_STATE_RESPOND_MEM:
    case QMI_WLFW_STATE_CAP:
    case QMI_WLFW_STATE_BDF_DOWNLOAD:
    case QMI_WLFW_STATE_M3_INFO:
    case QMI_WLFW_STATE_WLAN_CFG:
    case QMI_WLFW_STATE_WLAN_MODE:
        return 1;
    default:
        return 0;
    }
}

static int qmi_parse_request_mem_ind(struct qca6390_qmi_wlfw *qmi, const uint8_t *payload, size_t payload_len) {
    size_t pos = 0u;
    while (pos + 3u <= payload_len) {
        uint8_t t = payload[pos];
        uint16_t l = get_le16(payload + pos + 1u);
        if (pos + 3u + l > payload_len) return QCA6390_ERR_PROTO;
        if (t == 0x01u && l >= 1u) {
            const uint8_t *v = payload + pos + 3u;
            uint8_t count = v[0];
            if (count > QCA6390_QMI_MAX_MEM_SEGS) return QCA6390_ERR_PROTO;
            size_t off = 1u;
            for (uint8_t i = 0u; i < count; ++i) {
                if (off + 9u > l) return QCA6390_ERR_PROTO;
                uint32_t seg_size = get_le32(v + off);
                uint32_t seg_type = get_le32(v + off + 4u);
                uint8_t cfg_len = v[off + 8u];
                off += 9u;
                size_t cfg_bytes = (size_t)cfg_len * 13u; // u64 offset + u32 size + u8 secure_flag
                if (off + cfg_bytes > l) return QCA6390_ERR_PROTO;
                off += cfg_bytes;
                qmi->mem_segs[i].addr = 0ULL;
                qmi->mem_segs[i].size = seg_size;
                qmi->mem_segs[i].type = seg_type;
            }
            qmi->mem_seg_count = count;
            qmi->mem_delayed = 0u;
            return QCA6390_OK;
        }
        pos += 3u + l;
    }
    return QCA6390_ERR_PROTO;
}

// QCA6390 target CE pipe configuration & service-to-CE map (Linux ath11k hw.c).
struct qca6390_tgt_ce_cfg {
    uint32_t pipe_num;
    uint32_t pipe_dir;
    uint32_t nentries;
    uint32_t nbytes_max;
    uint32_t flags;
};

struct qca6390_svc_ce_cfg {
    uint32_t service_id;
    uint32_t pipe_dir;
    uint32_t pipe_num;
};

static const struct qca6390_tgt_ce_cfg kQca6390TgtCeCfg[9] = {
    { 0u, 2u,  32u,  2048u,  2u }, // CE0: host->target HTC ctrl (CE_ATTR_FLAGS=2)
    { 1u, 1u,  32u,  2048u,  2u }, // CE1: target->host HTT + HTC ctrl
    { 2u, 1u,  32u,  2048u,  2u }, // CE2: target->host WMI
    { 3u, 2u,  32u,  2048u,  2u }, // CE3: host->target WMI
    { 4u, 2u, 256u,   256u, 10u }, // CE4: host->target HTT (CE_ATTR_FLAGS|DIS_INTR)
    { 5u, 1u,  32u,  2048u,  2u }, // CE5: target->host Pktlog
    { 6u, 3u,  32u, 16384u,  2u }, // CE6: autonomous hif_memcpy
    { 7u, 4u,   0u,     0u, 10u }, // CE7: unused on QCA6390 (ath11k_target_ce_config_wlan_qca6390)
    { 8u, 3u,  32u, 16384u,  2u }, // CE8: IPA
};

static const struct qca6390_svc_ce_cfg kQca6390SvcCeCfg[14] = {
    { 0x0104u, 2u, 3u }, { 0x0104u, 1u, 2u }, // WMI_DATA_VO
    { 0x0102u, 2u, 3u }, { 0x0102u, 1u, 2u }, // WMI_DATA_BK
    { 0x0101u, 2u, 3u }, { 0x0101u, 1u, 2u }, // WMI_DATA_BE
    { 0x0103u, 2u, 3u }, { 0x0103u, 1u, 2u }, // WMI_DATA_VI
    { 0x0100u, 2u, 3u }, { 0x0100u, 1u, 2u }, // WMI_CONTROL
    { 0x0001u, 2u, 0u }, { 0x0001u, 1u, 1u }, // RSVD_CTRL
    { 0x0300u, 2u, 4u }, { 0x0300u, 1u, 1u }, // HTT_DATA_MSG
};

int qca6390_qmi_wlfw_build_next_req(struct qca6390_qmi_wlfw *qmi, const uint8_t *bdf_data, size_t bdf_size,
                                    uint8_t *out_buf, size_t cap, size_t *out_len) {
    if (!qmi || !out_buf || !out_len || cap < 128u) return QCA6390_ERR_PARAM;

    uint16_t msg_id = 0u;
    size_t pos = QMI_HDR_SIZE;

    switch (qmi->state) {
    case QMI_WLFW_STATE_IND_REG:
        msg_id = QMI_WLFW_IND_REG_MSG_ID;
        pos += append_tlv_u8(out_buf + pos, 0x10u, 1u);                   // fw_ready_enable
        pos += append_tlv_u32(out_buf + pos, 0x15u, QMI_WLFW_CLIENT_ID);  // client_id = 0x4b4e454c
        pos += append_tlv_u8(out_buf + pos, 0x16u, 1u);                   // request_mem_enable
        pos += append_tlv_u8(out_buf + pos, 0x17u, 1u);                   // fw_mem_ready_enable
        pos += append_tlv_u8(out_buf + pos, 0x18u, 1u);                   // fw_init_done_enable
        pos += append_tlv_u8(out_buf + pos, 0x1Bu, 1u);                   // cal_done_enable
        break;
    case QMI_WLFW_STATE_HOST_CAP:
        msg_id = QMI_WLFW_HOST_CAP_MSG_ID;
        pos += append_tlv_u32(out_buf + pos, 0x10u, 1u); // num_clients (QMI_UNSIGNED_4_BYTE!)
        pos += append_tlv_u8(out_buf + pos, 0x14u, 1u);  // bdf_support
        pos += append_tlv_u8(out_buf + pos, 0x16u, 1u);  // m3_support
        pos += append_tlv_u8(out_buf + pos, 0x17u, 1u);  // m3_cache_support
        pos += append_tlv_u8(out_buf + pos, 0x1Au, 0u);  // cal_done
        pos += append_tlv_u8(out_buf + pos, 0x1Cu, 0u);  // mem_cfg_mode = 0
        break;
    case QMI_WLFW_STATE_RESPOND_MEM: {
        msg_id = QMI_WLFW_RESPOND_MEM_MSG_ID;
        uint8_t n = qmi->mem_delayed ? 0u : qmi->mem_seg_count;
        if (n > QCA6390_QMI_MAX_MEM_SEGS) return QCA6390_ERR_PROTO;
        uint16_t tlv_len = (uint16_t)(1u + (size_t)n * 17u);
        if (pos + 3u + tlv_len > cap) return QCA6390_ERR_NOMEM;
        out_buf[pos] = 0x01u;
        put_le16(out_buf + pos + 1u, tlv_len);
        out_buf[pos + 3u] = n;
        pos += 4u;
        for (uint8_t i = 0u; i < n; ++i) {
            put_le64(out_buf + pos, qmi->mem_segs[i].addr);
            put_le32(out_buf + pos + 8u, qmi->mem_segs[i].size);
            put_le32(out_buf + pos + 12u, qmi->mem_segs[i].type);
            out_buf[pos + 16u] = 0u; // restore = 0
            pos += 17u;
        }
        break;
    }
    case QMI_WLFW_STATE_CAP:
        msg_id = QMI_WLFW_CAP_MSG_ID; // 0x0024: empty request (0 TLVs)
        break;
    case QMI_WLFW_STATE_BDF_DOWNLOAD: {
        msg_id = QMI_WLFW_BDF_DOWNLOAD_MSG_ID;
        if ((bdf_size > 0u && !bdf_data) || bdf_size > 0x01000000u) return QCA6390_ERR_PARAM;
        qmi->bdf_total = (uint32_t)bdf_size;
        uint32_t rem = (bdf_size > qmi->bdf_offset) ? (uint32_t)(bdf_size - qmi->bdf_offset) : 0u;
        uint16_t chunk = (rem > 2048u) ? 2048u : (uint16_t)rem;
        if (pos + 48u + chunk > cap) return QCA6390_ERR_NOMEM;
        uint8_t is_end = (qmi->bdf_offset + chunk >= bdf_size) ? 1u : 0u;
        uint8_t bdf_type = QCA6390_QMI_BDF_TYPE_BIN;
        if (bdf_data && bdf_size >= 4u &&
            bdf_data[0] == 0x7Fu && bdf_data[1] == 'E' &&
            bdf_data[2] == 'L' && bdf_data[3] == 'F') {
            bdf_type = QCA6390_QMI_BDF_TYPE_ELF;
        }
        pos += append_tlv_u8(out_buf + pos, 0x01u, 1u);                // valid
        pos += append_tlv_u32(out_buf + pos, 0x10u, qmi->board_id);    // file_id
        pos += append_tlv_u32(out_buf + pos, 0x11u, rem);              // total_size (remaining)
        pos += append_tlv_u32(out_buf + pos, 0x12u, qmi->bdf_seg_id);  // seg_id
        if (chunk > 0u) {
            pos += append_tlv_len16_bytes(out_buf + pos, 0x13u, bdf_data + qmi->bdf_offset, chunk);
        }
        pos += append_tlv_u8(out_buf + pos, 0x14u, is_end);            // end
        pos += append_tlv_u8(out_buf + pos, 0x15u, bdf_type);          // bdf_type (ELF=1, BIN=0)
        qmi->bdf_offset += chunk;
        qmi->bdf_seg_id++;
        break;
    }
    case QMI_WLFW_STATE_M3_INFO:
        msg_id = QMI_WLFW_M3_INFO_MSG_ID;
        pos += append_tlv_u64(out_buf + pos, 0x01u, qmi->m3_addr);
        pos += append_tlv_u32(out_buf + pos, 0x02u, qmi->m3_size);
        break;
    case QMI_WLFW_STATE_WLAN_CFG: {
        msg_id = QMI_WLFW_WLAN_CFG_MSG_ID;
        static const char kHostVer[] = "enuma-ath11k";
        const uint16_t hv_len = (uint16_t)(sizeof(kHostVer) - 1u);
        const uint16_t tgt_tlv_len = (uint16_t)(1u + 9u * 20u);
        const uint16_t svc_tlv_len = (uint16_t)(1u + 14u * 12u);
        if (pos + (3u + hv_len) + (3u + tgt_tlv_len) + (3u + svc_tlv_len) > cap) {
            return QCA6390_ERR_NOMEM;
        }
        pos += append_tlv_bytes(out_buf + pos, 0x10u, (const uint8_t *)kHostVer, hv_len);
        out_buf[pos] = 0x11u;
        put_le16(out_buf + pos + 1u, tgt_tlv_len);
        out_buf[pos + 3u] = 9u;
        pos += 4u;
        for (size_t i = 0u; i < 9u; ++i) {
            put_le32(out_buf + pos + 0u,  kQca6390TgtCeCfg[i].pipe_num);
            put_le32(out_buf + pos + 4u,  kQca6390TgtCeCfg[i].pipe_dir);
            put_le32(out_buf + pos + 8u,  kQca6390TgtCeCfg[i].nentries);
            put_le32(out_buf + pos + 12u, kQca6390TgtCeCfg[i].nbytes_max);
            put_le32(out_buf + pos + 16u, kQca6390TgtCeCfg[i].flags);
            pos += 20u;
        }
        out_buf[pos] = 0x12u;
        put_le16(out_buf + pos + 1u, svc_tlv_len);
        out_buf[pos + 3u] = 14u;
        pos += 4u;
        for (size_t i = 0u; i < 14u; ++i) {
            put_le32(out_buf + pos + 0u, kQca6390SvcCeCfg[i].service_id);
            put_le32(out_buf + pos + 4u, kQca6390SvcCeCfg[i].pipe_dir);
            put_le32(out_buf + pos + 8u, kQca6390SvcCeCfg[i].pipe_num);
            pos += 12u;
        }
        break;
    }
    case QMI_WLFW_STATE_WLAN_MODE:
        msg_id = QMI_WLFW_WLAN_MODE_MSG_ID;
        pos += append_tlv_u32(out_buf + pos, 0x01u, 0u); // mode = MISSION (0)
        pos += append_tlv_u8(out_buf + pos, 0x10u, 0u);  // hw_debug = 0
        break;
    default:
        return QCA6390_ERR_PROTO;
    }

    out_buf[0] = QMI_CTL_REQUEST;
    put_le16(out_buf + 1u, qmi->txn_id++);
    put_le16(out_buf + 3u, msg_id);
    put_le16(out_buf + 5u, (uint16_t)(pos - QMI_HDR_SIZE));
    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_qmi_wlfw_handle_resp(struct qca6390_qmi_wlfw *qmi, const uint8_t *resp_buf, size_t resp_len) {
    if (!qmi || !resp_buf || resp_len < QMI_HDR_SIZE) return QCA6390_ERR_PARAM;
    if (resp_buf[0] != QMI_CTL_RESPONSE) return QCA6390_ERR_PROTO;

    uint16_t msg_id = get_le16(resp_buf + 3u);
    uint16_t msg_len = get_le16(resp_buf + 5u);
    if ((size_t)msg_len > resp_len - QMI_HDR_SIZE) return QCA6390_ERR_PROTO;
    qmi->last_rx_msg_id = msg_id;

    // Parse TLV 0x02 (QMI Result Code: 2B result + 2B error) and optional CAP_RESP TLV 0x11 (board_id).
    size_t pos = QMI_HDR_SIZE;
    int found_result = 0;
    uint16_t result = QMI_RESULT_FAILURE;
    uint16_t qmi_err = 0u;
    while (pos + 3u <= QMI_HDR_SIZE + msg_len) {
        uint8_t t = resp_buf[pos];
        uint16_t l = get_le16(resp_buf + pos + 1u);
        if (pos + 3u + l > QMI_HDR_SIZE + msg_len) return QCA6390_ERR_PROTO;
        if (t == 0x02u && l >= 4u) {
            result = get_le16(resp_buf + pos + 3u);
            qmi_err = get_le16(resp_buf + pos + 5u);
            found_result = 1;
        } else if (msg_id == QMI_WLFW_CAP_MSG_ID && t == 0x11u && l >= 4u) {
            qmi->board_id = get_le32(resp_buf + pos + 3u);
        }
        pos += 3u + l;
    }
    qmi->last_qmi_err = qmi_err;

    // For QCA6390 delayed memory requests (mem_seg_len=0), FW replies with result=FAILURE, err=0
    // before sending a second REQUEST_MEM_IND broken into smaller chunks.
    if (qmi->state == QMI_WLFW_STATE_RESPOND_MEM && msg_id == QMI_WLFW_RESPOND_MEM_MSG_ID &&
        qmi->mem_delayed && found_result && result != QMI_RESULT_SUCCESS &&
        (qmi_err == 0u || qmi_err == 0x0030u)) {
        qmi->last_result = QMI_RESULT_SUCCESS;
        qmi->mem_delayed = 0u;
        qmi->state = QMI_WLFW_STATE_WAIT_MEM_REQ;
        return QCA6390_OK;
    }

    if (!found_result || result != QMI_RESULT_SUCCESS) {
        qmi->last_result = found_result ? (int)result : -1;
        qmi->fail_state = (uint8_t)qmi->state;
        qmi->state = QMI_WLFW_STATE_ERROR;
        return QCA6390_ERR_IO;
    }
    qmi->last_result = QMI_RESULT_SUCCESS;

    if (qmi->state == QMI_WLFW_STATE_IND_REG && msg_id == QMI_WLFW_IND_REG_MSG_ID) {
        qmi->state = QMI_WLFW_STATE_HOST_CAP;
    } else if (qmi->state == QMI_WLFW_STATE_HOST_CAP && msg_id == QMI_WLFW_HOST_CAP_MSG_ID) {
        qmi->state = QMI_WLFW_STATE_WAIT_MEM_REQ;
    } else if (qmi->state == QMI_WLFW_STATE_RESPOND_MEM && msg_id == QMI_WLFW_RESPOND_MEM_MSG_ID) {
        if (qmi->mem_delayed) {
            qmi->mem_delayed = 0u;
            qmi->state = QMI_WLFW_STATE_WAIT_MEM_REQ;
        } else {
            qmi->state = QMI_WLFW_STATE_WAIT_MEM_RDY;
        }
    } else if (qmi->state == QMI_WLFW_STATE_CAP && msg_id == QMI_WLFW_CAP_MSG_ID) {
        qmi->bdf_offset = 0u;
        qmi->bdf_seg_id = 0u;
        qmi->state = QMI_WLFW_STATE_BDF_DOWNLOAD;
    } else if (qmi->state == QMI_WLFW_STATE_BDF_DOWNLOAD && msg_id == QMI_WLFW_BDF_DOWNLOAD_MSG_ID) {
        if (qmi->bdf_offset >= qmi->bdf_total) {
            qmi->state = QMI_WLFW_STATE_M3_INFO;
        }
    } else if (qmi->state == QMI_WLFW_STATE_M3_INFO && msg_id == QMI_WLFW_M3_INFO_MSG_ID) {
        qmi->state = QMI_WLFW_STATE_WAIT_INIT;
    } else if (qmi->state == QMI_WLFW_STATE_WLAN_CFG && msg_id == QMI_WLFW_WLAN_CFG_MSG_ID) {
        qmi->state = QMI_WLFW_STATE_WLAN_MODE;
    } else if (qmi->state == QMI_WLFW_STATE_WLAN_MODE && msg_id == QMI_WLFW_WLAN_MODE_MSG_ID) {
        qmi->state = QMI_WLFW_STATE_READY;
    } else {
        qmi->fail_state = (uint8_t)qmi->state;
        qmi->state = QMI_WLFW_STATE_ERROR;
        return QCA6390_ERR_PROTO;
    }
    return QCA6390_OK;
}

int qca6390_qmi_wlfw_handle_rx(struct qca6390_qmi_wlfw *qmi, const uint8_t *rx_buf, size_t rx_len) {
    if (!qmi || !rx_buf || rx_len < QMI_HDR_SIZE) return QCA6390_ERR_PARAM;
    if (rx_buf[0] == QMI_CTL_RESPONSE) {
        return qca6390_qmi_wlfw_handle_resp(qmi, rx_buf, rx_len);
    }
    if (rx_buf[0] == QMI_CTL_INDICATION) {
        uint16_t msg_id = get_le16(rx_buf + 3u);
        uint16_t msg_len = get_le16(rx_buf + 5u);
        if ((size_t)msg_len > rx_len - QMI_HDR_SIZE) return QCA6390_ERR_PROTO;
        qmi->last_rx_msg_id = msg_id;
        qmi->last_ind_msg_id = msg_id;
        qmi->ind_count++;
        if (msg_id == QMI_WLFW_REQUEST_MEM_IND_MSG_ID &&
            (qmi->state == QMI_WLFW_STATE_WAIT_MEM_REQ || qmi->state == QMI_WLFW_STATE_HOST_CAP)) {
            int rc = qmi_parse_request_mem_ind(qmi, rx_buf + QMI_HDR_SIZE, msg_len);
            if (rc != QCA6390_OK) {
                qmi->fail_state = (uint8_t)qmi->state;
                qmi->state = QMI_WLFW_STATE_ERROR;
                return rc;
            }
            qmi->state = QMI_WLFW_STATE_RESPOND_MEM;
        } else if (msg_id == QMI_WLFW_FW_MEM_READY_IND_MSG_ID &&
                   qmi->state == QMI_WLFW_STATE_WAIT_MEM_RDY) {
            qmi->state = QMI_WLFW_STATE_CAP;
        } else if ((msg_id == QMI_WLFW_FW_INIT_DONE_IND_MSG_ID ||
                    msg_id == QMI_WLFW_FW_READY_IND_MSG_ID) &&
                   qmi->state == QMI_WLFW_STATE_WAIT_INIT) {
            qmi->state = QMI_WLFW_STATE_WLAN_CFG;
        }
        return QCA6390_OK;
    }
    return QCA6390_ERR_PROTO;
}

static void qca6390_wlfw_alloc_mem_segs(struct qca6390_wifi *dev) {
    if (!dev || !dev->ops || !dev->ops->dma_alloc) {
        dev->qmi.mem_delayed = 1u;
        return;
    }
    // Free any previously allocated segments before allocating the new set.
    if (dev->ops->dma_free) {
        for (uint32_t i = 0u; i < QCA6390_QMI_MAX_MEM_SEGS; ++i) {
            if (dev->qmi_mem_bufs[i].cpu) {
                dev->ops->dma_free(dev->ops->ctx, &dev->qmi_mem_bufs[i]);
                memset(&dev->qmi_mem_bufs[i], 0, sizeof(dev->qmi_mem_bufs[i]));
            }
        }
    }
    dev->qmi.mem_delayed = 0u;
    for (uint8_t i = 0u; i < dev->qmi.mem_seg_count; ++i) {
        uint32_t sz = dev->qmi.mem_segs[i].size;
        if (sz == 0u) {
            dev->qmi.mem_segs[i].addr = 0ULL;
            continue;
        }
        int rc = dev->ops->dma_alloc(dev->ops->ctx, sz, &dev->qmi_mem_bufs[i]);
        if (rc != 0 || !dev->qmi_mem_bufs[i].cpu) {
            if (dev->ops->dma_free) {
                for (uint8_t j = 0u; j < i; ++j) {
                    if (dev->qmi_mem_bufs[j].cpu) {
                        dev->ops->dma_free(dev->ops->ctx, &dev->qmi_mem_bufs[j]);
                        memset(&dev->qmi_mem_bufs[j], 0, sizeof(dev->qmi_mem_bufs[j]));
                    }
                }
            }
            dev->qmi.mem_delayed = 1u;
            return;
        }
        dev->qmi.mem_segs[i].addr = dev->qmi_mem_bufs[i].iova;
    }
}

static int qca6390_wlfw_send_next_req(struct qca6390_wifi *dev, const uint8_t *bdf_data, size_t bdf_size) {
    if (!dev || !dev->ipcr_ready || !dev->qmi.wlfw_discovered || dev->qmi.wlfw_port == 0u) {
        return QCA6390_ERR_PARAM;
    }
    // Live-verified Wave 11: NEVER touch CE BAR0 remap (0x310C -> 0x01B80000) before QMI_WLFW_STATE_READY;
    // doing so before WLAN_MODE_REQ(MISSION) triggers QCA6390 MHI SYS_ERR (0xFF05).
    uint8_t *tx_pkt = dev->wlfw_tx_staging;
    const size_t tx_cap = sizeof(dev->wlfw_tx_staging);
    size_t qmi_len = 0u;
    int rc = qca6390_qmi_wlfw_build_next_req(&dev->qmi, bdf_data, bdf_size,
                                             tx_pkt + QRTR_HDR_V1_SIZE,
                                             tx_cap - QRTR_HDR_V1_SIZE,
                                             &qmi_len);
    if (rc != QCA6390_OK) return rc;

    size_t qrtr_len = 0u;
    rc = qca6390_qrtr_encode_data(tx_pkt, tx_cap, &qrtr_len,
                                  1u, 1u, dev->qmi.wlfw_node, dev->qmi.wlfw_port,
                                  tx_pkt + QRTR_HDR_V1_SIZE, qmi_len);
    if (rc != QCA6390_OK) return rc;

    return qca6390_mhi_send_ipcr(dev, tx_pkt, qrtr_len);
}

int qca6390_wlfw_step_rx(struct qca6390_wifi *dev, const uint8_t *pkt, size_t pkt_len,
                         const uint8_t *bdf_data, size_t bdf_size) {
    if (!dev || !pkt || pkt_len == 0u) return QCA6390_ERR_PARAM;

    struct qca6390_qrtr_msg msg;
    int rc = qca6390_qrtr_parse_packet(pkt, pkt_len, &msg);
    if (rc != QCA6390_OK) return rc;

    dev->qrtr_rx_count++;
    switch (msg.type) {
    case QRTR_TYPE_HELLO:
        dev->qrtr_hello_rx = 1u;
        dev->qrtr_remote_node = msg.src_node;
        return QCA6390_OK;

    case QRTR_TYPE_NEW_SERVER:
        if (msg.ctrl_service == QCA6390_WLFW_SERVICE_ID) {
            uint32_t node = (msg.ctrl_node != 0u) ? msg.ctrl_node : msg.src_node;
            uint32_t port = msg.ctrl_port;
            dev->qmi.wlfw_node = node;
            dev->qmi.wlfw_port = port;
            dev->qmi.wlfw_discovered = (port != 0u) ? 1u : 0u;
            if (dev->qmi.state == QMI_WLFW_STATE_INIT) {
                dev->qmi.state = QMI_WLFW_STATE_IND_REG;
                if (dev->qmi.txn_id == 0u) dev->qmi.txn_id = 1u;
            }
            if (dev->qmi.wlfw_discovered && dev->ipcr_ready &&
                dev->qmi.state == QMI_WLFW_STATE_IND_REG) {
                return qca6390_wlfw_send_next_req(dev, bdf_data, bdf_size);
            }
        }
        return QCA6390_OK;

    case QRTR_TYPE_DATA:
        if (!msg.payload || msg.size < QMI_HDR_SIZE) return QCA6390_ERR_PROTO;
        if ((msg.flags & 1u) != 0u && dev->ipcr_ready) {
            // Remote endpoint requested QRTR flow-control confirm_rx (window=10); send RESUME_TX immediately.
            uint8_t resume_pkt[QRTR_HDR_V1_SIZE + QRTR_CTRL_PKT_SIZE];
            size_t resume_len = 0u;
            uint32_t loc_node = (msg.dst_node != 0u) ? msg.dst_node : 1u;
            uint32_t loc_port = (msg.dst_port != 0u) ? msg.dst_port : 1u;
            if (qca6390_qrtr_encode_resume_tx(resume_pkt, sizeof(resume_pkt), &resume_len,
                                              loc_node, loc_port, msg.src_node) == QCA6390_OK) {
                (void)qca6390_mhi_send_ipcr(dev, resume_pkt, resume_len);
            }
        }
        if (dev->qmi.wlfw_port != 0u && msg.src_port != dev->qmi.wlfw_port) {
            return QCA6390_OK;
        }
        {
            int is_resp = (msg.payload[0] == QMI_CTL_RESPONSE) ? 1 : 0;
            enum qca6390_qmi_state prev_state = dev->qmi.state;
            rc = qca6390_qmi_wlfw_handle_rx(&dev->qmi, msg.payload, msg.size);
            if (rc != QCA6390_OK) return rc;
            if (dev->qmi.state == QMI_WLFW_STATE_RESPOND_MEM && prev_state != QMI_WLFW_STATE_RESPOND_MEM) {
                qca6390_wlfw_alloc_mem_segs(dev);
            }
            if (dev->ipcr_ready && dev->qmi.wlfw_discovered &&
                qmi_state_expects_host_req(dev->qmi.state) &&
                (is_resp || dev->qmi.state != prev_state)) {
                return qca6390_wlfw_send_next_req(dev, bdf_data, bdf_size);
            }
        }
        return QCA6390_OK;

    default:
        return QCA6390_OK;
    }
}

// --- Copy Engine (CE) SRNG descriptors & HAL hardware setup ---

static void ce_srng_hw_init_src(struct qca6390_wifi *dev, uint32_t r0_base, uint32_t r2_base,
                                uint32_t ring_id, uint64_t ring_iova, uint32_t nentries,
                                uint32_t entry_words, uint64_t tp_shadow_iova) {
    (void)ring_id;
    uint32_t ring_size_words = nentries * entry_words;
    uint32_t base_msb = ((uint32_t)(ring_iova >> 32) & 0xFFu) |
                        ((ring_size_words & 0xFFFFFu) << 8);
    // Matches mainline Linux ath11k/hal.c:385 (`FIELD_PREP(HAL_REO1_RING_ID_ENTRY_SIZE, srng->entry_size)`).
    uint32_t id_val = (entry_words & 0xFFu);

    // Disable ring before reprogramming R0 registers (matches ath11k_hal_srng_src_hw_init).
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_MISC, 0u);
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_BASE_LSB,
                               (uint32_t)(ring_iova & 0xFFFFFFFFu));
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_BASE_MSB, base_msb);
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_ID, id_val);
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_TP_ADDR_LSB,
                               (uint32_t)(tp_shadow_iova & 0xFFFFFFFFu));
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_TP_ADDR_MSB,
                               (uint32_t)(tp_shadow_iova >> 32));
    qca6390_bar0_remap_write32(dev, r2_base + 0x00u, 0u); // HP = 0
    qca6390_bar0_remap_write32(dev, r2_base + 0x04u, 0u); // TP = 0
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_MISC,
                               HAL_SRNG_MISC_SRNG_ENABLE | HAL_SRNG_MISC_LOOPCNT_DISABLE);
}

static void ce_srng_hw_init_dst(struct qca6390_wifi *dev, uint32_t r0_base, uint32_t r2_base,
                                uint32_t ring_id, uint64_t ring_iova, uint32_t nentries,
                                uint32_t entry_words, uint64_t hp_shadow_iova) {
    uint32_t ring_size_words = nentries * entry_words;
    uint32_t base_msb = ((uint32_t)(ring_iova >> 32) & 0xFFu) |
                        ((ring_size_words & 0xFFFFFu) << 8);
    uint32_t id_val = (entry_words & 0xFFu) | ((ring_id & 0xFFu) << 8);

    // Disable ring before reprogramming R0 registers (matches ath11k_hal_srng_dst_hw_init).
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_MISC, 0u);
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_BASE_LSB,
                               (uint32_t)(ring_iova & 0xFFFFFFFFu));
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_BASE_MSB, base_msb);
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_ID, id_val);
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_HP_ADDR_LSB,
                               (uint32_t)(hp_shadow_iova & 0xFFFFFFFFu));
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_HP_ADDR_MSB,
                               (uint32_t)(hp_shadow_iova >> 32));
    qca6390_bar0_remap_write32(dev, r2_base + 0x00u, 0u); // HP = 0
    qca6390_bar0_remap_write32(dev, r2_base + 0x04u, 0u); // TP = 0
    qca6390_bar0_remap_write32(dev, r0_base + HAL_SRNG_REG_MISC,
                               HAL_SRNG_MISC_SRNG_ENABLE);
}

int qca6390_ce_init_pipe(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                         uint32_t pipe_id, uint32_t nentries,
                         uint32_t hp_reg_off, uint32_t tp_reg_off) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !pipe || nentries == 0u || (nentries & (nentries - 1u)) != 0u) {
        return QCA6390_ERR_PARAM;
    }
    if (!dev->ops->dma_alloc) return QCA6390_ERR_PARAM;

    memset(pipe, 0, sizeof(*pipe));
    size_t ring_bytes = (size_t)nentries * sizeof(struct ath11k_ce_srng_src_desc);
    rc = dev->ops->dma_alloc(dev->ops->ctx, ring_bytes, &pipe->ring);
    if (rc != 0 || !pipe->ring.cpu) return QCA6390_ERR_NOMEM;

    dma_zero(pipe->ring.cpu, ring_bytes);
    pipe->pipe_id = pipe_id;
    pipe->nentries = nentries;
    pipe->hp_reg_off = hp_reg_off;
    pipe->tp_reg_off = tp_reg_off;
    return QCA6390_OK;
}

static int ce_init_tx_pipe_hw(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                              uint32_t pipe_id, uint32_t nentries, uint32_t shadow_slot) {
    uint32_t r0_base = QCA6390_CE_SOC_BASE + pipe_id * QCA6390_CE_SRC_STRIDE;
    uint32_t r2_base = r0_base + QCA6390_CE_SRNG_R2_OFF;

    int rc = qca6390_ce_init_pipe(dev, pipe, pipe_id, nentries, r2_base + 0x00u, r2_base + 0x04u);
    if (rc != QCA6390_OK) return rc;

    pipe->r0_base = r0_base;
    pipe->entry_words = (uint32_t)(sizeof(struct ath11k_ce_srng_src_desc) / sizeof(uint32_t));
    uint32_t slot_u32 = shadow_slot * QCA6390_CE_SHADOW_STRIDE_U32;
    pipe->tp_shadow_cpu = &((volatile uint32_t *)dev->ce_shadow_mem.cpu)[slot_u32];
    pipe->tp_shadow_iova = dev->ce_shadow_mem.iova + (uint64_t)slot_u32 * sizeof(uint32_t);
    *pipe->tp_shadow_cpu = 0u;
    dma_clean_inval((const void *)pipe->tp_shadow_cpu, 64u);

    ce_srng_hw_init_src(dev, r0_base, r2_base, pipe_id, pipe->ring.iova,
                        nentries, pipe->entry_words, pipe->tp_shadow_iova);
    return QCA6390_OK;
}

static int ce_init_rx_pipe_hw(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                              uint32_t pipe_id, uint32_t nentries,
                              uint32_t dst_shadow_slot, uint32_t status_shadow_slot) {
    uint32_t dst_r0 = QCA6390_CE_SOC_BASE + pipe_id * QCA6390_CE_SRC_STRIDE + QCA6390_CE_DST_OFFSET;
    uint32_t dst_r2 = dst_r0 + QCA6390_CE_SRNG_R2_OFF;
    uint32_t st_r0  = dst_r0 + QCA6390_CE_DST_STATUS_R0_OFF;
    uint32_t st_r2  = dst_r0 + QCA6390_CE_DST_STATUS_R2_OFF;

    memset(pipe, 0, sizeof(*pipe));
    size_t dst_bytes = (size_t)nentries * sizeof(struct hal_ce_srng_dest_desc);
    int rc = dev->ops->dma_alloc(dev->ops->ctx, dst_bytes, &pipe->ring);
    if (rc != 0 || !pipe->ring.cpu) return QCA6390_ERR_NOMEM;
    dma_zero(pipe->ring.cpu, dst_bytes);

    size_t st_bytes = (size_t)nentries * sizeof(struct hal_ce_srng_dst_status_desc);
    rc = dev->ops->dma_alloc(dev->ops->ctx, st_bytes, &pipe->status_ring);
    if (rc != 0 || !pipe->status_ring.cpu) {
        ce_free_pipe(dev, pipe);
        return QCA6390_ERR_NOMEM;
    }
    dma_zero(pipe->status_ring.cpu, st_bytes);

    size_t pool_bytes = (size_t)QCA6390_CE_RX_BUF_COUNT * QCA6390_CE_RX_BUF_SIZE;
    rc = dev->ops->dma_alloc(dev->ops->ctx, pool_bytes, &pipe->rx_pool);
    if (rc != 0 || !pipe->rx_pool.cpu) {
        ce_free_pipe(dev, pipe);
        return QCA6390_ERR_NOMEM;
    }
    dma_zero(pipe->rx_pool.cpu, pool_bytes);

    pipe->pipe_id = pipe_id;
    pipe->nentries = nentries;
    pipe->r0_base = dst_r0;
    pipe->hp_reg_off = dst_r2 + 0x00u;
    pipe->tp_reg_off = dst_r2 + 0x04u;
    pipe->entry_words = (uint32_t)(sizeof(struct hal_ce_srng_dest_desc) / sizeof(uint32_t));
    uint32_t dst_slot_u32 = dst_shadow_slot * QCA6390_CE_SHADOW_STRIDE_U32;
    pipe->tp_shadow_cpu = &((volatile uint32_t *)dev->ce_shadow_mem.cpu)[dst_slot_u32];
    pipe->tp_shadow_iova = dev->ce_shadow_mem.iova + (uint64_t)dst_slot_u32 * sizeof(uint32_t);
    *pipe->tp_shadow_cpu = 0u;
    dma_clean_inval((const void *)pipe->tp_shadow_cpu, 64u);

    pipe->status_r0_base = st_r0;
    pipe->status_hp_reg_off = st_r2 + 0x00u;
    pipe->status_tp_reg_off = st_r2 + 0x04u;
    pipe->status_entry_words = (uint32_t)(sizeof(struct hal_ce_srng_dst_status_desc) / sizeof(uint32_t));
    uint32_t st_slot_u32 = status_shadow_slot * QCA6390_CE_SHADOW_STRIDE_U32;
    pipe->status_hp_shadow_cpu = &((volatile uint32_t *)dev->ce_shadow_mem.cpu)[st_slot_u32];
    pipe->status_hp_shadow_iova = dev->ce_shadow_mem.iova + (uint64_t)st_slot_u32 * sizeof(uint32_t);
    *pipe->status_hp_shadow_cpu = 0u;
    dma_clean_inval((const void *)pipe->status_hp_shadow_cpu, 64u);

    pipe->rx_buf_count = QCA6390_CE_RX_BUF_COUNT;
    pipe->rx_buf_size = QCA6390_CE_RX_BUF_SIZE;
    pipe->rx_rp = 0u;
    pipe->rx_wp = 0u;

    ce_srng_hw_init_src(dev, dst_r0, dst_r2, pipe_id, pipe->ring.iova,
                        nentries, pipe->entry_words, pipe->tp_shadow_iova);
    ce_srng_hw_init_dst(dev, st_r0, st_r2, 80u + pipe_id, pipe->status_ring.iova,
                        nentries, pipe->status_entry_words, pipe->status_hp_shadow_iova);

    // Program CE DST ring max RX buffer size (bits [15:0]) before posting RX buffers.
    uint32_t dst_ctrl = qca6390_bar0_remap_read32(dev, dst_r0 + HAL_CE_DST_RING_CTRL_OFF);
    dst_ctrl = (dst_ctrl & ~0xFFFFu) | (pipe->rx_buf_size & 0xFFFFu);
    qca6390_bar0_remap_write32(dev, dst_r0 + HAL_CE_DST_RING_CTRL_OFF, dst_ctrl);

    // Post all RX buffers into the DST ring immediately so target can DMA HTC/WMI packets.
    for (uint32_t i = 0u; i < pipe->rx_buf_count; ++i) {
        uint64_t buf_iova = pipe->rx_pool.iova + (uint64_t)i * pipe->rx_buf_size;
        rc = qca6390_ce_recv_submit(dev, pipe, buf_iova, (uint16_t)pipe->rx_buf_size);
        if (rc != QCA6390_OK) {
            ce_free_pipe(dev, pipe);
            return rc;
        }
        pipe->rx_wp = (pipe->rx_wp + 1u) % pipe->rx_buf_count;
    }
    return QCA6390_OK;
}

int qca6390_ce_setup_pipes(struct qca6390_wifi *dev) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ops->dma_alloc) return QCA6390_ERR_PARAM;
    if (dev->ce_hw_ready) return QCA6390_OK;

    if (!dev->ce_shadow_mem.cpu) {
        rc = dev->ops->dma_alloc(dev->ops->ctx, 4096u, &dev->ce_shadow_mem);
        if (rc != 0 || !dev->ce_shadow_mem.cpu) return QCA6390_ERR_NOMEM;
        dma_zero(dev->ce_shadow_mem.cpu, 4096u);
    }

    // Assert PCIE_SOC_WAKE_PCIE_LOCAL_REG (0x3004) so QCA6390 stays awake for CE SRNG setup
    // (matches mainline Linux ath11k_pci_force_wake).
    bar0_wr32(dev, 0x3004u, 1u);
    delay_ms(dev, 5u);

    // CE0: host->target HTC control (SRC)
    rc = ce_init_tx_pipe_hw(dev, &dev->ce_htc_tx, QCA6390_CE_HTC_TX_PIPE,
                            QCA6390_CE_SRC_RING_NELEM, 0u);
    if (rc != QCA6390_OK) return rc;

    // CE1: target->host HTC/HTT (DST + DST_STATUS)
    rc = ce_init_rx_pipe_hw(dev, &dev->ce_htc_rx, QCA6390_CE_HTT_RX_PIPE,
                            QCA6390_CE_DST_RING_NELEM, 1u, 2u);
    if (rc != QCA6390_OK) return rc;

    // CE2: target->host WMI RX (DST + DST_STATUS)
    rc = ce_init_rx_pipe_hw(dev, &dev->ce_wmi_rx, QCA6390_CE_WMI_RX_PIPE,
                            QCA6390_CE_DST_RING_NELEM, 3u, 4u);
    if (rc != QCA6390_OK) return rc;

    // CE3: host->target WMI TX (SRC)
    rc = ce_init_tx_pipe_hw(dev, &dev->ce_wmi_tx, QCA6390_CE_WMI_TX_PIPE,
                            QCA6390_CE_SRC_RING_NELEM, 5u);
    if (rc != QCA6390_OK) return rc;

    // CE4: host->target HTT TX (SRC)
    rc = ce_init_tx_pipe_hw(dev, &dev->ce_htt_tx, QCA6390_CE_HTT_TX_PIPE,
                            QCA6390_CE_SRC_RING_NELEM, 6u);
    if (rc != QCA6390_OK) return rc;

    if (!dev->htc_tx_buf.cpu) {
        rc = dev->ops->dma_alloc(dev->ops->ctx, 4096u, &dev->htc_tx_buf);
        if (rc != 0 || !dev->htc_tx_buf.cpu) return QCA6390_ERR_NOMEM;
        dma_zero(dev->htc_tx_buf.cpu, 4096u);
    }
    if (!dev->wmi_tx_buf.cpu) {
        size_t wmi_pool = (size_t)QCA6390_CE_SRC_RING_NELEM * QCA6390_CE_TX_SLOT_SIZE;
        rc = dev->ops->dma_alloc(dev->ops->ctx, wmi_pool, &dev->wmi_tx_buf);
        if (rc != 0 || !dev->wmi_tx_buf.cpu) return QCA6390_ERR_NOMEM;
        dma_zero(dev->wmi_tx_buf.cpu, wmi_pool);
    }
    if (!dev->htt_tx_buf.cpu) {
        rc = dev->ops->dma_alloc(dev->ops->ctx, 4096u, &dev->htt_tx_buf);
        if (rc != 0 || !dev->htt_tx_buf.cpu) return QCA6390_ERR_NOMEM;
        dma_zero(dev->htt_tx_buf.cpu, 4096u);
    }
    if (!dev->mgmt_tx_buf.cpu) {
        rc = dev->ops->dma_alloc(dev->ops->ctx, 4096u, &dev->mgmt_tx_buf);
        if (rc != 0 || !dev->mgmt_tx_buf.cpu) return QCA6390_ERR_NOMEM;
        dma_zero(dev->mgmt_tx_buf.cpu, 4096u);
    }

    dev->ce_hw_ready = 1u;
    if (dev->htc.stage < 1u) dev->htc.stage = 1u;
    return QCA6390_OK;
}

int qca6390_ce_send(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                    uint64_t buf_iova, uint16_t len, uint16_t meta_data) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !pipe || !pipe->ring.cpu || len == 0u) return QCA6390_ERR_PARAM;

    if (pipe->entry_words != 0u && pipe->tp_shadow_cpu) {
        dma_clean_inval((const void *)pipe->tp_shadow_cpu, sizeof(uint32_t));
        uint32_t tp_words = *pipe->tp_shadow_cpu;
        pipe->tp = (tp_words / pipe->entry_words) & (pipe->nentries - 1u);
    }

    uint32_t next_hp = (pipe->hp + 1u) & (pipe->nentries - 1u);
    if (next_hp == pipe->tp) return QCA6390_ERR_NOMEM;

    volatile struct ath11k_ce_srng_src_desc *desc =
        &((volatile struct ath11k_ce_srng_src_desc *)pipe->ring.cpu)[pipe->hp];
    if (pipe->entry_words != 0u) {
        desc->buffer_addr_low = (uint32_t)(buf_iova & 0xFFFFFFFFu);
        desc->buffer_addr_high = ((uint32_t)(buf_iova >> 32) & 0xFFu) |
                                 (((uint32_t)len & 0xFFFFu) << 16);
        desc->info0 = (uint32_t)meta_data & 0xFFFFu;
        desc->info1 = 0u;
    } else {
        desc->buffer_addr_low = (uint32_t)(buf_iova & 0xFFFFFFFFu);
        desc->buffer_addr_high = (uint32_t)(buf_iova >> 32);
        desc->info0 = (uint32_t)len;
        desc->info1 = (uint32_t)meta_data;
    }
    dma_clean_inval((const void *)desc, sizeof(*desc));

    pipe->hp = next_hp;
    dma_wmb();
    // Keep QCA6390 SOC awake before ringing CE SRC HP doorbell (matches ath11k_pci_force_wake).
    if (pipe->entry_words != 0u) {
        bar0_wr32(dev, 0x3004u, 1u);
    }
    uint32_t hp_hw = (pipe->entry_words != 0u) ? (pipe->hp * pipe->entry_words) : pipe->hp;
    qca6390_bar0_remap_write32(dev, pipe->hp_reg_off, hp_hw);
    return QCA6390_OK;
}

int qca6390_ce_recv_submit(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                           uint64_t buf_iova, uint16_t cap) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !pipe || !pipe->ring.cpu || cap == 0u) return QCA6390_ERR_PARAM;

    if (pipe->entry_words != 0u && pipe->tp_shadow_cpu) {
        dma_clean_inval((const void *)pipe->tp_shadow_cpu, sizeof(uint32_t));
        uint32_t tp_words = *pipe->tp_shadow_cpu;
        pipe->tp = (tp_words / pipe->entry_words) & (pipe->nentries - 1u);
    }

    uint32_t next_hp = (pipe->hp + 1u) & (pipe->nentries - 1u);
    if (next_hp == pipe->tp) return QCA6390_ERR_NOMEM;

    if (pipe->entry_words == 2u) {
        volatile struct hal_ce_srng_dest_desc *desc =
            &((volatile struct hal_ce_srng_dest_desc *)pipe->ring.cpu)[pipe->hp];
        desc->buffer_addr_low = (uint32_t)(buf_iova & 0xFFFFFFFFu);
        desc->buffer_addr_high = (uint32_t)(buf_iova >> 32);
        dma_clean_inval((const void *)desc, sizeof(*desc));
    } else {
        volatile struct ath11k_ce_srng_dst_desc *desc =
            &((volatile struct ath11k_ce_srng_dst_desc *)pipe->ring.cpu)[pipe->hp];
        desc->buffer_addr_low = (uint32_t)(buf_iova & 0xFFFFFFFFu);
        desc->buffer_addr_high = (uint32_t)(buf_iova >> 32);
        desc->info0 = (uint32_t)cap;
        desc->info1 = 0u;
        dma_clean_inval((const void *)desc, sizeof(*desc));
    }

    pipe->hp = next_hp;
    dma_wmb();
    // Keep QCA6390 SOC awake before ringing CE SRC HP doorbell (matches ath11k_pci_force_wake).
    if (pipe->entry_words != 0u) {
        bar0_wr32(dev, 0x3004u, 1u);
    }
    uint32_t hp_hw = (pipe->entry_words != 0u) ? (pipe->hp * pipe->entry_words) : pipe->hp;
    qca6390_bar0_remap_write32(dev, pipe->hp_reg_off, hp_hw);
    return QCA6390_OK;
}

int qca6390_ce_poll_rx(struct qca6390_wifi *dev, struct qca6390_ce_pipe *pipe,
                       uint8_t *out_buf, size_t cap, size_t *out_len) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !pipe || !pipe->status_ring.cpu || !pipe->rx_pool.cpu ||
        !out_buf || !out_len || cap == 0u || pipe->status_entry_words == 0u ||
        pipe->rx_buf_count == 0u || pipe->rx_buf_size == 0u) {
        return QCA6390_ERR_PARAM;
    }

    uint32_t hw_hp_words = pipe->status_tp * pipe->status_entry_words;
    if (pipe->status_hp_shadow_cpu) {
        dma_clean_inval((const void *)pipe->status_hp_shadow_cpu, sizeof(uint32_t));
        hw_hp_words = *pipe->status_hp_shadow_cpu;
    }
    uint32_t hw_hp_idx = (hw_hp_words / pipe->status_entry_words) & (pipe->nentries - 1u);
    if (hw_hp_idx == pipe->status_tp && !pipe->status_hp_shadow_cpu) {
        // Fallback only when no DMA shadow HP is configured (avoids 300 Hz idle BAR0 remap MMIO).
        uint32_t r2_hp = qca6390_bar0_remap_read32(dev, pipe->status_hp_reg_off);
        if (r2_hp != 0xFFFFFFFFu) {
            hw_hp_idx = (r2_hp / pipe->status_entry_words) & (pipe->nentries - 1u);
        }
    }
    if (hw_hp_idx == pipe->status_tp) {
        return QCA6390_ERR_TIMEOUT;
    }

    volatile struct hal_ce_srng_dst_status_desc *st =
        &((volatile struct hal_ce_srng_dst_status_desc *)pipe->status_ring.cpu)[pipe->status_tp];
    dma_clean_inval((const void *)st, sizeof(*st));
    uint32_t nbytes = (st->info0 >> 16) & 0xFFFFu;

    uint32_t buf_idx = pipe->rx_rp;
    uint8_t *src_cpu = (uint8_t *)pipe->rx_pool.cpu + (size_t)buf_idx * pipe->rx_buf_size;
    uint64_t src_iova = pipe->rx_pool.iova + (uint64_t)buf_idx * pipe->rx_buf_size;

    if (nbytes > pipe->rx_buf_size) nbytes = pipe->rx_buf_size;
    size_t copy_len = ((size_t)nbytes > cap) ? cap : (size_t)nbytes;
    if (copy_len > 0u) {
        dma_copy_from(out_buf, src_cpu, copy_len);
    }
    *out_len = copy_len;

    pipe->status_tp = (pipe->status_tp + 1u) & (pipe->nentries - 1u);
    pipe->rx_rp = (pipe->rx_rp + 1u) % pipe->rx_buf_count;

    // Advance DST_STATUS TP to release status descriptor back to QCA6390.
    qca6390_bar0_remap_write32(dev, pipe->status_tp_reg_off,
                               pipe->status_tp * pipe->status_entry_words);

    // Re-post the consumed RX buffer back into the DST ring.
    (void)qca6390_ce_recv_submit(dev, pipe, src_iova, (uint16_t)pipe->rx_buf_size);
    pipe->rx_wp = (pipe->rx_wp + 1u) % pipe->rx_buf_count;
    return (copy_len > 0u) ? QCA6390_OK : QCA6390_ERR_PROTO;
}

// --- HTC & WMI ---

int qca6390_htc_parse_ready(struct qca6390_htc_state *htc, const uint8_t *buf, size_t len) {
    if (!htc || !buf || len < 16u) return QCA6390_ERR_PARAM;
    uint16_t msg_id = get_le16(buf + 8u);
    if (msg_id != HTC_MSG_READY_ID && msg_id != HTC_MSG_READY_EXT_ID) {
        return QCA6390_ERR_PROTO;
    }
    htc->target_credits = get_le16(buf + 10u);
    htc->credit_size = get_le16(buf + 12u);
    htc->ready_rx = 1u;
    if (htc->stage < 2u) htc->stage = 2u;
    return QCA6390_OK;
}

int qca6390_htc_encode_connect_svc(uint16_t service_id, uint8_t *buf, size_t cap, size_t *out_len) {
    if (!buf || !out_len || cap < 16u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 16u);
    // HTC frame header (8 bytes): eid=0, flags=0, payload_len=8, ctrl[0..3]=0
    put_le16(buf + 2u, 8u);
    // HTC connect service msg (8 bytes): msg_id, service_id, conn_flags, svc_meta_len
    put_le16(buf + 8u, HTC_MSG_CONNECT_SERVICE_ID);
    put_le16(buf + 10u, service_id);
    *out_len = 16u;
    return QCA6390_OK;
}

int qca6390_htc_parse_connect_resp(struct qca6390_htc_state *htc, uint16_t service_id,
                                   const uint8_t *buf, size_t len) {
    if (!htc || !buf || len < 16u) return QCA6390_ERR_PARAM;
    uint16_t msg_id = get_le16(buf + 8u);
    if (msg_id != HTC_MSG_CONNECT_SERVICE_RESP_ID) return QCA6390_ERR_PROTO;

    uint16_t svc = get_le16(buf + 10u);
    uint8_t status = buf[12];
    uint8_t eid = buf[13];
    uint16_t max_msg = get_le16(buf + 14u);
    if (svc != service_id || status != 0u) return QCA6390_ERR_IO;

    if (service_id == HTC_SVC_WMI_CONTROL) {
        htc->wmi_eid = eid;
        htc->wmi_connected = 1u;
        htc->wmi_tx_credits = (htc->target_credits >= 2u) ? 2u : 1u;
    }
    if (service_id == HTC_SVC_HTT_DATA_MSG) {
        htc->htt_eid = eid;
        htc->htt_connected = 1u;
    }
    htc->max_msg_size = max_msg;
    if (htc->stage < 3u) htc->stage = 3u;
    return QCA6390_OK;
}

int qca6390_htc_encode_setup_complete(uint8_t *buf, size_t cap, size_t *out_len) {
    if (!buf || !out_len || cap < 16u) return QCA6390_ERR_PARAM;
    // Linux ath11k/htc.c:780-788: flags=0 (credit_flow=true on QCA6390), max_msgs_per_bundled_recv=0.
    size_t total = (cap >= 20u) ? 20u : 16u;
    memset(buf, 0, total);
    put_le16(buf + 2u, (uint16_t)(total - 8u));
    put_le16(buf + 8u, HTC_MSG_SETUP_COMPLETE_EX_ID);
    *out_len = total;
    return QCA6390_OK;
}

static int htc_send_ctrl_msg(struct qca6390_wifi *dev, const uint8_t *msg, size_t msg_len) {
    if (!dev || !dev->ce_htc_tx.ring.cpu || !dev->htc_tx_buf.cpu || !msg || msg_len == 0u || msg_len > 128u) {
        return QCA6390_ERR_PARAM;
    }
    size_t slot = (size_t)(dev->ce_htc_tx.hp & (dev->ce_htc_tx.nentries - 1u));
    size_t slot_off = (slot * 128u + msg_len <= dev->htc_tx_buf.size) ? (slot * 128u) : 0u;
    dma_copy_to((uint8_t *)dev->htc_tx_buf.cpu + slot_off, msg, msg_len);
    return qca6390_ce_send(dev, &dev->ce_htc_tx, dev->htc_tx_buf.iova + slot_off,
                           (uint16_t)msg_len, 0u);
}

static int htc_send_wmi_now(struct qca6390_wifi *dev, const uint8_t *wmi_cmd, size_t wmi_len) {
    if (!dev || !wmi_cmd || wmi_len == 0u || wmi_len > (QCA6390_CE_TX_SLOT_SIZE - 8u)) {
        return QCA6390_ERR_PARAM;
    }
    if (!dev->htc.ready || !dev->ce_wmi_tx.ring.cpu) return QCA6390_ERR_IO;

    size_t slot_sz = (dev->ce_wmi_tx.entry_words != 0u) ? QCA6390_CE_TX_SLOT_SIZE : 256u;
    if (!dev->wmi_tx_buf.cpu) {
        if (!dev->ops || !dev->ops->dma_alloc) return QCA6390_ERR_PARAM;
        size_t alloc_sz = (dev->ce_wmi_tx.entry_words != 0u)
                              ? ((size_t)QCA6390_CE_SRC_RING_NELEM * slot_sz)
                              : slot_sz;
        int rc = dev->ops->dma_alloc(dev->ops->ctx, alloc_sz, &dev->wmi_tx_buf);
        if (rc != 0 || !dev->wmi_tx_buf.cpu) return QCA6390_ERR_NOMEM;
    }

    uint8_t pkt[QCA6390_CE_TX_SLOT_SIZE];
    memset(pkt, 0, 8u + wmi_len);
    pkt[0] = dev->htc.wmi_eid;
    pkt[1] = (dev->ce_wmi_tx.entry_words != 0u) ? HTC_FLAG_NEED_CREDIT_UPDATE : 0u;
    put_le16(pkt + 2u, (uint16_t)wmi_len);
    pkt[5] = dev->htc_tx_seq++;
    memcpy(pkt + 8u, wmi_cmd, wmi_len);

    size_t total_len = 8u + wmi_len;
    size_t slot_off = 0u;
    if (dev->ce_wmi_tx.nentries > 0u &&
        dev->wmi_tx_buf.size >= (size_t)dev->ce_wmi_tx.nentries * slot_sz) {
        slot_off = (size_t)(dev->ce_wmi_tx.hp & (dev->ce_wmi_tx.nentries - 1u)) * slot_sz;
    }
    dma_copy_to((uint8_t *)dev->wmi_tx_buf.cpu + slot_off, pkt, total_len);
    int rc = qca6390_ce_send(dev, &dev->ce_wmi_tx, dev->wmi_tx_buf.iova + slot_off,
                             (uint16_t)total_len, dev->htc.wmi_eid);
    if (rc == QCA6390_OK && dev->ce_wmi_tx.entry_words != 0u && dev->htc.wmi_tx_credits > 0u) {
        dev->htc.wmi_tx_credits--;
    }
    return rc;
}

int qca6390_htc_drain_wmi_tx(struct qca6390_wifi *dev) {
    if (!dev || !dev->htc.ready) return QCA6390_ERR_PARAM;
    int sent = 0;
    while (dev->wmi_tx_q_count > 0u &&
           (dev->ce_wmi_tx.entry_words == 0u || dev->htc.wmi_tx_credits > 0u)) {
        struct qca6390_wmi_tx_slot *slot = &dev->wmi_tx_q[dev->wmi_tx_q_head];
        int rc = htc_send_wmi_now(dev, slot->data, slot->len);
        if (rc != QCA6390_OK) return rc;
        dev->wmi_tx_q_head = (uint8_t)((dev->wmi_tx_q_head + 1u) % QCA6390_WMI_TX_QUEUE_DEPTH);
        dev->wmi_tx_q_count--;
        sent++;
    }
    return sent;
}

int qca6390_htc_send_wmi(struct qca6390_wifi *dev, const uint8_t *wmi_cmd, size_t wmi_len) {
    if (!dev || !wmi_cmd || wmi_len == 0u || wmi_len > (QCA6390_CE_TX_SLOT_SIZE - 8u)) {
        return QCA6390_ERR_PARAM;
    }
    if (!dev->htc.ready || !dev->ce_wmi_tx.ring.cpu) return QCA6390_ERR_IO;

    // On real HW (entry_words != 0), enforce strict HTC credit flow so CE3 never exhausts target RX buffers.
    if (dev->ce_wmi_tx.entry_words != 0u && (dev->htc.wmi_tx_credits == 0u || dev->wmi_tx_q_count > 0u)) {
        if (dev->wmi_tx_q_count >= QCA6390_WMI_TX_QUEUE_DEPTH) {
            return QCA6390_ERR_NOMEM;
        }
        struct qca6390_wmi_tx_slot *slot = &dev->wmi_tx_q[dev->wmi_tx_q_tail];
        slot->len = (uint16_t)wmi_len;
        memcpy(slot->data, wmi_cmd, wmi_len);
        dev->wmi_tx_q_tail = (uint8_t)((dev->wmi_tx_q_tail + 1u) % QCA6390_WMI_TX_QUEUE_DEPTH);
        dev->wmi_tx_q_count++;
        if (dev->htc.wmi_tx_credits > 0u) {
            (void)qca6390_htc_drain_wmi_tx(dev);
        }
        return QCA6390_OK;
    }
    return htc_send_wmi_now(dev, wmi_cmd, wmi_len);
}

int qca6390_htc_process_rx(struct qca6390_wifi *dev, const uint8_t *buf, size_t len,
                           uint8_t *out_eid, const uint8_t **out_payload, size_t *out_payload_len) {
    if (!dev || !buf || len < 8u || !out_eid || !out_payload || !out_payload_len) {
        return QCA6390_ERR_PARAM;
    }
    uint8_t eid = buf[0];
    uint8_t flags = buf[1];
    uint16_t payload_len = get_le16(buf + 2u);
    if ((size_t)payload_len > len - 8u) return QCA6390_ERR_PROTO;

    if ((flags & HTC_FLAG_TRAILER_PRESENT) != 0u) {
        uint8_t trailer_len = buf[4];
        if (trailer_len > payload_len) return QCA6390_ERR_PROTO;
        const uint8_t *tr = buf + 8u + (payload_len - trailer_len);
        size_t pos = 0u;
        int credits_added = 0;
        while (pos + 2u <= (size_t)trailer_len) {
            uint8_t rec_id = tr[pos];
            uint8_t rec_len = tr[pos + 1u];
            pos += 2u;
            if ((size_t)rec_len > (size_t)trailer_len - pos) break;
            if (rec_id == HTC_RECORD_CREDITS) {
                size_t rpos = 0u;
                while (rpos + 4u <= (size_t)rec_len) {
                    uint8_t rec_eid = tr[pos + rpos];
                    uint8_t credits = tr[pos + rpos + 1u];
                    if (rec_eid == dev->htc.wmi_eid && credits > 0u) {
                        dev->htc.wmi_tx_credits = (uint16_t)(dev->htc.wmi_tx_credits + credits);
                        credits_added = 1;
                    }
                    rpos += 4u;
                }
            }
            pos += rec_len;
        }
        payload_len = (uint16_t)(payload_len - trailer_len);
        if (credits_added && dev->htc.ready && dev->wmi_tx_q_count > 0u) {
            (void)qca6390_htc_drain_wmi_tx(dev);
        }
    }

    *out_eid = eid;
    if (payload_len == 0u) {
        *out_payload = NULL;
        *out_payload_len = 0u;
        return QCA6390_OK;
    }
    *out_payload = buf + 8u;
    *out_payload_len = (size_t)payload_len;
    return QCA6390_OK;
}

int qca6390_htc_step_rx(struct qca6390_wifi *dev, const uint8_t *buf, size_t len) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !buf || len < 16u) return QCA6390_ERR_PARAM;

    uint16_t msg_id = get_le16(buf + 8u);
    if (msg_id == HTC_MSG_READY_ID || msg_id == HTC_MSG_READY_EXT_ID) {
        rc = qca6390_htc_parse_ready(&dev->htc, buf, len);
        if (rc != QCA6390_OK) return rc;
        uint8_t conn[32];
        size_t conn_len = 0u;
        rc = qca6390_htc_encode_connect_svc(HTC_SVC_WMI_CONTROL, conn, sizeof(conn), &conn_len);
        if (rc != QCA6390_OK) return rc;
        // Allocate up to 2 credits for WMI_CONTROL (matching Wave 21 live-verified CE3 RX pool).
        uint8_t tx_alloc = (dev->htc.target_credits >= 2u) ? 2u : 1u;
        uint16_t conn_flags = (uint16_t)((uint16_t)tx_alloc << 8);
        put_le16(conn + 12u, conn_flags);
        return htc_send_ctrl_msg(dev, conn, conn_len);
    }
    if (msg_id == HTC_MSG_CONNECT_SERVICE_RESP_ID) {
        uint16_t svc = get_le16(buf + 10u);
        if (svc == HTC_SVC_WMI_CONTROL) {
            rc = qca6390_htc_parse_connect_resp(&dev->htc, HTC_SVC_WMI_CONTROL, buf, len);
            if (rc != QCA6390_OK) return rc;
            // Connect HTC_SVC_HTT_DATA_MSG (0x0300) with DISABLE_CREDIT_FLOW_CTRL (0x08), tx_alloc=0
            // BEFORE sending HTC_MSG_SETUP_COMPLETE_EX_ID.
            uint8_t conn_htt[32];
            size_t conn_htt_len = 0u;
            rc = qca6390_htc_encode_connect_svc(HTC_SVC_HTT_DATA_MSG, conn_htt, sizeof(conn_htt), &conn_htt_len);
            if (rc != QCA6390_OK) return rc;
            put_le16(conn_htt + 12u, HTC_CONN_FLAG_DISABLE_CREDIT);
            return htc_send_ctrl_msg(dev, conn_htt, conn_htt_len);
        }
        if (svc == HTC_SVC_HTT_DATA_MSG) {
            rc = qca6390_htc_parse_connect_resp(&dev->htc, HTC_SVC_HTT_DATA_MSG, buf, len);
            if (rc != QCA6390_OK) return rc;
            uint8_t done[32];
            size_t done_len = 0u;
            rc = qca6390_htc_encode_setup_complete(done, sizeof(done), &done_len);
            if (rc != QCA6390_OK) return rc;
            rc = htc_send_ctrl_msg(dev, done, done_len);
            if (rc != QCA6390_OK) return rc;
            dev->htc.stage = 4u;
            dev->htc.ready = 1;
            return QCA6390_OK;
        }
        return QCA6390_ERR_PROTO;
    }
    return QCA6390_ERR_PROTO;
}

static int htt_send_msg(struct qca6390_wifi *dev, const uint8_t *payload, size_t payload_len) {
    if (!dev || !payload || payload_len == 0u || payload_len > 120u) return QCA6390_ERR_PARAM;
    if (!dev->htc.ready || !dev->ce_htt_tx.ring.cpu || !dev->htt_tx_buf.cpu || dev->htc.htt_eid == 0u) {
        return QCA6390_ERR_IO;
    }
    uint8_t pkt[128];
    memset(pkt, 0, 8u + payload_len);
    pkt[0] = dev->htc.htt_eid;
    pkt[1] = 0u; // HTT has DISABLE_CREDIT_FLOW_CTRL
    put_le16(pkt + 2u, (uint16_t)payload_len);
    pkt[5] = dev->htc_tx_seq++;
    memcpy(pkt + 8u, payload, payload_len);

    size_t total_len = 8u + payload_len;
    size_t slot = (size_t)(dev->ce_htt_tx.hp & (dev->ce_htt_tx.nentries - 1u));
    size_t slot_off = (slot * 128u + total_len <= dev->htt_tx_buf.size) ? (slot * 128u) : 0u;
    dma_copy_to((uint8_t *)dev->htt_tx_buf.cpu + slot_off, pkt, total_len);
    return qca6390_ce_send(dev, &dev->ce_htt_tx, dev->htt_tx_buf.iova + slot_off,
                           (uint16_t)total_len, dev->htc.htt_eid);
}

int qca6390_htt_send_ver_req(struct qca6390_wifi *dev) {
    uint8_t msg[4];
    put_le32(msg, HTT_H2T_MSG_TYPE_VERSION_REQ);
    return htt_send_msg(dev, msg, sizeof(msg));
}

int qca6390_htt_send_sring_setup(struct qca6390_wifi *dev, uint8_t pdev_id,
                                 uint8_t ring_type, uint8_t ring_id,
                                 uint64_t ring_iova, uint32_t nentries,
                                 uint32_t entry_words, uint64_t hp_iova, uint64_t tp_iova) {
    // Matches Linux 6.18.54 ath11k_dp_tx_htt_srng_setup (dp_tx.c:880-980, struct htt_srng_setup_cmd = 52B).
    uint8_t msg[52];
    memset(msg, 0, sizeof(msg));
    uint32_t info0 = (HTT_H2T_MSG_TYPE_SRING_SETUP & 0xFFu) |
                     (((uint32_t)pdev_id & 0xFFu) << 8) |
                     (((uint32_t)ring_id & 0xFFu) << 16) |
                     (((uint32_t)ring_type & 0xFFu) << 24);
    uint32_t ring_size_words = nentries * entry_words;
    uint32_t info1 = (ring_size_words & 0xFFFFu) |
                     ((entry_words & 0xFFu) << 16) |
                     ((ring_type == HTT_SW_TO_HW_RING) ? (1u << 25) : 0u); // RING_LOOP_CNT_DIS
    put_le32(msg + 0u,  info0);
    put_le32(msg + 4u,  (uint32_t)(ring_iova & 0xFFFFFFFFu));
    put_le32(msg + 8u,  (uint32_t)(ring_iova >> 32));
    put_le32(msg + 12u, info1);
    put_le32(msg + 16u, (uint32_t)(hp_iova & 0xFFFFFFFFu));
    put_le32(msg + 20u, (uint32_t)(hp_iova >> 32));
    put_le32(msg + 24u, (uint32_t)(tp_iova & 0xFFFFFFFFu));
    put_le32(msg + 28u, (uint32_t)(tp_iova >> 32));
    return htt_send_msg(dev, msg, sizeof(msg));
}

int qca6390_htc_handshake(struct qca6390_wifi *dev, unsigned max_polls) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ce_hw_ready) return QCA6390_ERR_PARAM;
    if (dev->htc.ready) return QCA6390_OK;

    uint8_t rx_buf[256];
    for (unsigned i = 0u; i < max_polls; ++i) {
        size_t rx_len = 0u;
        int rx_rc = qca6390_ce_poll_rx(dev, &dev->ce_htc_rx, rx_buf, sizeof(rx_buf), &rx_len);
        if (rx_rc == QCA6390_OK) {
            (void)qca6390_htc_step_rx(dev, rx_buf, rx_len);
            if (dev->htc.ready) return QCA6390_OK;
        } else {
            delay_ms(dev, 5u);
        }
    }
    return QCA6390_ERR_TIMEOUT;
}

static void wmi_put_tlv_hdr(uint8_t *p, uint16_t tag, uint16_t len) {
    put_le32(p, ((uint32_t)tag << 16) | (uint32_t)len);
}

int qca6390_wmi_encode_init(uint8_t *buf, size_t cap, size_t *out_len, uint32_t abi_ver) {
    if (!buf || !out_len || cap < 16u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 16u);
    put_le32(buf + 0u, WMI_INIT_CMDID);
    put_le32(buf + 4u, abi_ver);
    put_le32(buf + 8u, 1u); // num_host_mem_chunks
    *out_len = 16u;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_init(uint8_t *buf, size_t cap, size_t *out_len, uint32_t abi_ver) {
    (void)abi_ver;
    const size_t total = 4u + (4u + 28u) + (4u + 288u) + 4u; // 332 bytes
    if (!buf || !out_len || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_INIT_CMDID);
    pos += 4u;

    // WMITLV_TAG_STRUCT_INIT_CMD (28B zeroed: struct wmi_abi_version[6] = 24B + num_host_mem_chunks = 0)
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_INIT_CMD, 28u);
    pos += 4u + 28u;

    // WMITLV_TAG_STRUCT_RESOURCE_CONFIG (288B payload, ath11k_init_wmi_config_qca6390() defaults)
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_RESOURCE_CONFIG, 288u);
    pos += 4u;
    put_le32(buf + pos + 0u,   3u);     // num_vdevs (core.c:267: 2 + 1)
    put_le32(buf + pos + 4u,   16u);    // num_peers
    put_le32(buf + pos + 8u,   3u);     // num_offload_peers
    put_le32(buf + pos + 12u,  3u);     // num_offload_reorder_buffs
    put_le32(buf + pos + 16u,  2u);     // num_peer_keys
    put_le32(buf + pos + 20u,  32u);    // num_tids
    put_le32(buf + pos + 24u,  16u);    // ast_skid_limit
    put_le32(buf + pos + 28u,  3u);     // tx_chain_mask
    put_le32(buf + pos + 32u,  3u);     // rx_chain_mask
    put_le32(buf + pos + 36u,  40u);    // rx_timeout_pri[0]
    put_le32(buf + pos + 40u,  40u);    // rx_timeout_pri[1]
    put_le32(buf + pos + 44u,  40u);    // rx_timeout_pri[2]
    put_le32(buf + pos + 48u,  100u);   // rx_timeout_pri[3]
    put_le32(buf + pos + 52u,  2u);     // rx_decap_mode = TARGET_DECAP_MODE_ETH (2)
    put_le32(buf + pos + 56u,  4u);     // scan_max_pending_req
    put_le32(buf + pos + 60u,  3u);     // bmiss_offload_max_vdev
    put_le32(buf + pos + 64u,  3u);     // roam_offload_max_vdev
    put_le32(buf + pos + 68u,  32u);    // roam_offload_max_ap_profiles
    put_le32(buf + pos + 84u,  1024u);  // tx_dbg_log_size
    put_le32(buf + pos + 108u, 2u);     // gtk_offload_max_vdev
    put_le32(buf + pos + 112u, 0x400u); // num_msdu_desc
    put_le32(buf + pos + 116u, 0xAu);   // max_frag_entries
    put_le32(buf + pos + 120u, 1u);     // num_tdls_vdevs
    put_le32(buf + pos + 124u, 8u);     // num_tdls_conn_table_entries
    put_le32(buf + pos + 128u, 2u);     // beacon_tx_offload_max_vdev
    put_le32(buf + pos + 132u, 0x20u);  // num_multicast_filter_entries
    put_le32(buf + pos + 136u, 0x16u);  // num_wow_filters
    put_le32(buf + pos + 172u, 0x20u);  // flag1 = WMI_RSRC_CFG_FLAG1_BSS_CHANNEL_INFO_64 (BIT(5))
    put_le32(buf + pos + 212u, 1u);     // use_pdev_id
    put_le32(buf + pos + 268u, WMI_RSRC_CFG_FLAG2_CALC_NEXT_DTIM_COUNT_SET); // flags2 (BIT(9))
    pos += 288u;

    // WMITLV_TAG_ARRAY_STRUC (0 host_mem_chunks)
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_STRUC, 0u);
    pos += 4u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_encode_start_scan(uint8_t *buf, size_t cap, size_t *out_len,
                                  uint32_t scan_id, uint32_t vdev_id, uint32_t freq_mhz) {
    if (!buf || !out_len || cap < 24u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 24u);
    put_le32(buf + 0u, WMI_START_SCAN_CMDID);
    put_le32(buf + 4u, scan_id);
    put_le32(buf + 8u, vdev_id);
    put_le32(buf + 12u, 1u); // num_chan
    put_le32(buf + 16u, freq_mhz);
    *out_len = 24u;
    return QCA6390_OK;
}

static const uint32_t kDefaultScan2gFreqs[13] = {
    2412u, 2417u, 2422u, 2427u, 2432u, 2437u, 2442u,
    2447u, 2452u, 2457u, 2462u, 2467u, 2472u,
};

int qca6390_wmi_tlv_encode_scan_chan_list(uint8_t *buf, size_t cap, size_t *out_len,
                                          uint32_t pdev_id) {
    // Matches mainline Linux ath11k_wmi_send_scan_chan_list_cmd (ath11k/wmi.c:2555).
    // WMI_CMD_HDR(4) + wmi_scan_chan_list_cmd(16) + ARRAY_STRUCT_HDR(4) + 13 * wmi_channel(28) = 388B.
    const uint32_t nch = 13u;
    const size_t arr_bytes = (size_t)nch * 28u;
    const size_t total = 4u + 16u + 4u + arr_bytes;
    if (!buf || !out_len || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_TLV_SCAN_CHAN_LIST_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_SCAN_CHAN_LIST_CMD, 12u);
    pos += 4u;
    put_le32(buf + pos + 0u, nch);     // num_scan_chans
    put_le32(buf + pos + 4u, 0u);      // flags
    put_le32(buf + pos + 8u, pdev_id); // pdev_id (0 on QCA6390 single_pdev_only)
    pos += 12u;

    // Linux ath11k wmi.c:2602 quirk: WMI_TAG_ARRAY_STRUCT len is (arr_bytes - TLV_HDR_SIZE)!
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_STRUC, (uint16_t)(arr_bytes - 4u));
    pos += 4u;
    for (uint32_t i = 0u; i < nch; ++i) {
        wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_CHANNEL, 24u);
        put_le32(buf + pos + 4u, kDefaultScan2gFreqs[i]);  // mhz
        put_le32(buf + pos + 8u, kDefaultScan2gFreqs[i]);  // band_center_freq1
        put_le32(buf + pos + 12u, 0u);                     // band_center_freq2
        put_le32(buf + pos + 16u, 0x00000001u);            // info: MODE_11G (20MHz)
        put_le32(buf + pos + 20u, (20u << 0) | (20u << 8) | (20u << 16)); // reg_info_1 (txpower)
        put_le32(buf + pos + 24u, (20u << 8));             // reg_info_2 (max_reg_power=20dBm)
        pos += 28u;
    }
    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_start_scan(uint8_t *buf, size_t cap, size_t *out_len,
                                      uint32_t scan_id, uint32_t vdev_id, uint32_t freq_mhz) {
    uint32_t num_chan = (freq_mhz != 0u) ? 1u : 13u;
    size_t chan_bytes = (size_t)num_chan * 4u;
    // Linux ath11k/wmi.c:2144-2375:
    // WMI_CMD_HDR(4) + wmi_start_scan_cmd(4+156) + chan_list(4+chan_bytes)
    // + ssid_list(4+0, ARRAY_FIXED_STRUCT) + bssid_list(4+8, ARRAY_FIXED_STRUCT, broadcast FF..FF)
    // + extra_ie(4+0, ARRAY_BYTE).
    size_t total = 4u + (4u + 156u) + (4u + chan_bytes) + 4u + (4u + 8u) + 4u;
    if (!buf || !out_len || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_TLV_START_SCAN_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_START_SCAN_CMD, 156u);
    pos += 4u;
    put_le32(buf + pos + 0u, scan_id);
    put_le32(buf + pos + 4u, scan_id);     // scan_req_id
    put_le32(buf + pos + 8u, vdev_id);
    put_le32(buf + pos + 12u, 1u);         // scan_priority = LOW
    put_le32(buf + pos + 16u, 0xFFFFu);    // notify_scan_events
    put_le32(buf + pos + 20u, 25u);        // dwell_time_active (ms) - fast scan
    put_le32(buf + pos + 24u, 60u);        // dwell_time_passive (ms)
    put_le32(buf + pos + 28u, 20u);        // min_rest_time (ms)
    put_le32(buf + pos + 32u, 40u);        // max_rest_time (ms) - fast scan
    put_le32(buf + pos + 48u, 6000u);      // max_scan_time (ms)
    put_le32(buf + pos + 52u, 5u);         // probe_delay (ms)
    // WMI_SCAN_ADD_BCAST_PROBE_REQ | ADD_CCK_RATES | ADD_OFDM_RATES | CHAN_STAT_EVENT | FILTER_PROBE_REQ (0x3E)
    put_le32(buf + pos + 56u, 0x1Eu | WMI_SCAN_FILTER_PROBE_REQ); // scan_ctrl_flags = 0x3E
    put_le32(buf + pos + 64u, num_chan);   // num_chan
    put_le32(buf + pos + 68u, 1u);         // num_bssid = 1 (broadcast)
    put_le32(buf + pos + 72u, 0u);         // num_ssids = 0
    put_le32(buf + pos + 80u, 2u);         // n_probes
    put_le32(buf + pos + 140u, 25u);       // dwell_time_active_2g (ms) - fast 2.4GHz scan
    pos += 156u;

    // Channel list TLV
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_UINT32, (uint16_t)chan_bytes);
    pos += 4u;
    if (freq_mhz != 0u) {
        put_le32(buf + pos, freq_mhz);
        pos += 4u;
    } else {
        for (uint32_t i = 0u; i < 13u; ++i) {
            put_le32(buf + pos, kDefaultScan2gFreqs[i]);
            pos += 4u;
        }
    }
    // SSID list TLV: WMI_TAG_ARRAY_FIXED_STRUCT (0x0013), len=0
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_FIXED_STRUCT, 0u);
    pos += 4u;
    // BSSID list TLV: WMI_TAG_ARRAY_FIXED_STRUCT (0x0013), 1 x 8B broadcast wmi_mac_addr
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_FIXED_STRUCT, 8u);
    pos += 4u;
    memset(buf + pos, 0xFF, 6u);
    buf[pos + 6u] = 0u;
    buf[pos + 7u] = 0u;
    pos += 8u;
    // Extra IE TLV: WMI_TAG_ARRAY_BYTE (0x0011), len=0
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_BYTE, 0u);
    pos += 4u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_stop_scan(uint8_t *buf, size_t cap, size_t *out_len,
                                     uint32_t scan_id, uint32_t vdev_id) {
    // Linux ath11k struct wmi_stop_scan_cmd:
    // WMI_CMD_HDR(4) + tlv_header(4) + requestor(4) + scan_id(4) + req_type(4) + vdev_id(4) + pdev_id(4) = 28B.
    const size_t total = 4u + (4u + 20u);
    if (!buf || !out_len || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_TLV_STOP_SCAN_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_STOP_SCAN_CMD, 20u);
    pos += 4u;
    put_le32(buf + pos + 0u, scan_id);  // requestor
    put_le32(buf + pos + 4u, scan_id);  // scan_id
    put_le32(buf + pos + 8u, (scan_id != 0u) ? WMI_SCAN_STOP_ONE : WMI_SCAN_STOP_VDEV_ALL); // req_type
    put_le32(buf + pos + 12u, vdev_id); // vdev_id
    put_le32(buf + pos + 16u, 0u);      // pdev_id (QCA6390 single_pdev_only)
    pos += 20u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_encode_vdev_create(uint8_t *buf, size_t cap, size_t *out_len,
                                   uint32_t vdev_id, const uint8_t mac[6]) {
    if (!buf || !out_len || !mac || cap < 28u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 28u);
    put_le32(buf + 0u, WMI_VDEV_CREATE_CMDID);
    put_le32(buf + 4u, vdev_id);
    put_le32(buf + 8u, WMI_VDEV_TYPE_STA); // 2 = WMI_VDEV_TYPE_STA
    put_le32(buf + 12u, 0u); // vdev_subtype
    memcpy(buf + 16u, mac, 6u); // ath11k wmi_mac_addr (mac_addr31to0 + mac_addr47to32)
    put_le32(buf + 24u, 1u); // pdev_id
    *out_len = 28u;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_vdev_create(uint8_t *buf, size_t cap, size_t *out_len,
                                       uint32_t vdev_id, const uint8_t mac[6]) {
    // Linux ath11k/wmi.c:729-775:
    // WMI_CMD_HDR(4) + wmi_vdev_create_cmd(4+36) + ARRAY_STRUCT(4 + 2 * wmi_vdev_txrx_streams(16)) = 80 bytes.
    const size_t total = 4u + (4u + 36u) + (4u + 2u * 16u); // 80 bytes
    if (!buf || !out_len || !mac || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_VDEV_CREATE_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_VDEV_CREATE_CMD, 36u);
    pos += 4u;
    put_le32(buf + pos + 0u, vdev_id);
    put_le32(buf + pos + 4u, WMI_VDEV_TYPE_STA); // 2 = WMI_VDEV_TYPE_STA
    put_le32(buf + pos + 8u, 0u);  // vdev_subtype
    memcpy(buf + pos + 12u, mac, 6u);
    put_le32(buf + pos + 20u, 2u); // num_cfg_txrx_streams = WMI_NUM_SUPPORTED_BAND_MAX (2)
    put_le32(buf + pos + 24u, 1u); // pdev_id = WMI_PDEV_ID_1ST
    put_le32(buf + pos + 28u, 0u); // mbssid_flags
    put_le32(buf + pos + 32u, 0u); // mbssid_tx_vdev_id
    pos += 36u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_STRUC, 32u);
    pos += 4u;
    // Band 0 (2G): tx=2, rx=2
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_VDEV_TXRX_STREAMS, 12u);
    put_le32(buf + pos + 4u,  0u); // WMI_TPC_CHAINMASK_CONFIG_BAND_2G
    put_le32(buf + pos + 8u,  2u); // supported_tx_streams
    put_le32(buf + pos + 12u, 2u); // supported_rx_streams
    pos += 16u;
    // Band 1 (5G): tx=2, rx=2
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_VDEV_TXRX_STREAMS, 12u);
    put_le32(buf + pos + 4u,  1u); // WMI_TPC_CHAINMASK_CONFIG_BAND_5G
    put_le32(buf + pos + 8u,  2u); // supported_tx_streams
    put_le32(buf + pos + 12u, 2u); // supported_rx_streams
    pos += 16u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_encode_peer_create(uint8_t *buf, size_t cap, size_t *out_len,
                                   uint32_t vdev_id, const uint8_t peer_mac[6]) {
    if (!buf || !out_len || !peer_mac || cap < 20u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 20u);
    put_le32(buf + 0u, WMI_PEER_CREATE_CMDID);
    put_le32(buf + 4u, vdev_id);
    memcpy(buf + 8u, peer_mac, 6u);
    put_le32(buf + 16u, 0u); // WMI_PEER_TYPE_DEFAULT
    *out_len = 20u;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_peer_create(uint8_t *buf, size_t cap, size_t *out_len,
                                       uint32_t vdev_id, const uint8_t peer_mac[6]) {
    // ath11k struct wmi_peer_create_cmd: tlv_header + vdev_id(4) + peer_macaddr(8) + peer_type(4)
    const size_t total = 4u + (4u + 16u); // 24 bytes
    if (!buf || !out_len || !peer_mac || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_PEER_CREATE_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_PEER_CREATE_CMD, 16u);
    pos += 4u;
    put_le32(buf + pos + 0u, vdev_id);
    memcpy(buf + pos + 4u, peer_mac, 6u);
    put_le32(buf + pos + 12u, 0u); // WMI_PEER_TYPE_DEFAULT
    pos += 16u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_encode_vdev_start(uint8_t *buf, size_t cap, size_t *out_len,
                                  uint32_t vdev_id, uint32_t freq_mhz,
                                  const uint8_t *ssid, size_t ssid_len) {
    if (!buf || !out_len || (!ssid && ssid_len > 0u) || ssid_len > 32u || cap < 56u) {
        return QCA6390_ERR_PARAM;
    }
    memset(buf, 0, 56u);
    put_le32(buf + 0u, WMI_VDEV_START_REQUEST_CMDID);
    put_le32(buf + 4u, vdev_id);
    put_le32(buf + 8u, freq_mhz);
    put_le32(buf + 12u, 100u); // beacon_interval (TU)
    put_le32(buf + 16u, 1u);   // dtim_period
    put_le32(buf + 20u, (uint32_t)ssid_len);
    if (ssid_len > 0u) {
        memcpy(buf + 24u, ssid, ssid_len);
    }
    *out_len = 56u;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_vdev_start(uint8_t *buf, size_t cap, size_t *out_len,
                                      uint32_t vdev_id, uint32_t freq_mhz,
                                      const uint8_t *ssid, size_t ssid_len) {
    // ath11k_wmi_vdev_start(): WMI_CMD_HDR(4) + wmi_vdev_start_request_cmd(4+104)
    //                        + wmi_channel(4+24) + empty p2p_noa_descriptor ARRAY_STRUCT(4) = 144B
    const size_t total = 4u + (4u + 104u) + (4u + 24u) + 4u;
    if (!buf || !out_len || (!ssid && ssid_len > 0u) || ssid_len > 32u || cap < total) {
        return QCA6390_ERR_PARAM;
    }
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_VDEV_START_REQUEST_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_VDEV_START_REQUEST_CMD, 104u);
    pos += 4u;
    put_le32(buf + pos + 0u, vdev_id);
    put_le32(buf + pos + 8u, 100u);        // beacon_interval (TU)
    put_le32(buf + pos + 12u, 1u);         // dtim_period
    put_le32(buf + pos + 16u, (1u << 3));  // WMI_VDEV_START_LDPC_RX_ENABLED
    put_le32(buf + pos + 20u, (uint32_t)ssid_len);
    if (ssid_len > 0u) {
        memcpy(buf + pos + 24u, ssid, ssid_len);
    }
    put_le32(buf + pos + 72u, 2u);         // preferred_tx_streams
    put_le32(buf + pos + 76u, 2u);         // preferred_rx_streams
    pos += 104u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_CHANNEL, 24u);
    pos += 4u;
    put_le32(buf + pos + 0u, freq_mhz);
    put_le32(buf + pos + 4u, freq_mhz);                       // band_center_freq1
    put_le32(buf + pos + 8u, 0u);                             // band_center_freq2
    // Linux ath11k/wmi.h: MODE_11NG_HT20 = 5 (2.4GHz), MODE_11AC_VHT20 = 8 (5GHz).
    // Previously 7 (MODE_11NA_HT40) on 2.4GHz caused immediate QCA6390 firmware SYS_ERR!
    put_le32(buf + pos + 12u, (freq_mhz >= 5000u) ? 8u : 5u);
    put_le32(buf + pos + 16u, (20u << 8) | (20u << 16));              // min=0, max=20, max_reg=20 dBm
    put_le32(buf + pos + 20u, (20u << 8));                            // ant_max=0, max_tx_power=20 dBm
    pos += 24u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_STRUC, 0u);
    pos += 4u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_encode_peer_assoc(uint8_t *buf, size_t cap, size_t *out_len,
                                  uint32_t vdev_id, const uint8_t peer_mac[6],
                                  uint32_t assoc_id, uint32_t freq_mhz, int is_wpa2) {
    if (!buf || !out_len || !peer_mac || cap < 36u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 36u);
    put_le32(buf + 0u, WMI_PEER_ASSOC_CMDID);
    put_le32(buf + 4u, vdev_id);
    memcpy(buf + 8u, peer_mac, 6u);
    put_le32(buf + 16u, assoc_id);
    put_le32(buf + 20u, freq_mhz);
    put_le32(buf + 24u, is_wpa2 ? 0x00000003u : 0x00000001u); // AUTH | NEED_PTK_4_WAY
    put_le32(buf + 28u, (freq_mhz >= 5000u) ? 10u : 7u);      // 11AC_VHT20 / 11NG_HT20
    put_le32(buf + 32u, 2u);                                  // peer_nss
    *out_len = 36u;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_peer_assoc(uint8_t *buf, size_t cap, size_t *out_len,
                                      uint32_t vdev_id, const uint8_t peer_mac[6],
                                      uint32_t assoc_id, uint32_t freq_mhz, int is_wpa2) {
    // ath11k_wmi_send_peer_assoc_cmd(): WMI_CMD_HDR(4) + wmi_peer_assoc_complete_cmd(4+160)
    // + legacy_rates ARRAY_BYTE(4+8) + ht_rates ARRAY_BYTE(4+8) + wmi_vht_rate_set(4+20) + he_rates ARRAY_STRUCT(4) = 220B
    static const uint8_t kLegacyRates[8] = { 0x82u, 0x84u, 0x8Bu, 0x96u, 0x0Cu, 0x18u, 0x30u, 0x6Cu };
    static const uint8_t kHtRates[8]     = { 0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u };
    const size_t total = 4u + (4u + 160u) + (4u + 8u) + (4u + 8u) + (4u + 20u) + 4u; // 220B
    if (!buf || !out_len || !peer_mac || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_TLV_PEER_ASSOC_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_PEER_ASSOC_COMPLETE_CMD, 160u);
    pos += 4u;
    memcpy(buf + pos + 0u, peer_mac, 6u);                                  // peer_macaddr (8B)
    put_le32(buf + pos + 8u, vdev_id);                                     // vdev_id
    put_le32(buf + pos + 12u, 1u);                                         // peer_new_assoc
    put_le32(buf + pos + 16u, assoc_id);                                   // peer_associd
    put_le32(buf + pos + 20u, WMI_PEER_AUTH | WMI_PEER_QOS |
             (is_wpa2 ? WMI_PEER_NEED_PTK_4_WAY : 0u));                    // peer_flags (0x7 / 0x3)
    put_le32(buf + pos + 28u, 10u);                                        // peer_listen_intval
    put_le32(buf + pos + 48u, 2u);                                         // peer_nss
    put_le32(buf + pos + 56u, (freq_mhz >= 5000u) ? 10u : 7u);             // peer_phymode
    put_le32(buf + pos + 68u, 8u);                                         // num_peer_legacy_rates
    put_le32(buf + pos + 72u, 8u);                                         // num_peer_ht_rates
    pos += 160u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_BYTE, 8u); pos += 4u;      // peer_legacy_rates
    memcpy(buf + pos, kLegacyRates, sizeof(kLegacyRates)); pos += 8u;
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_BYTE, 8u); pos += 4u;      // peer_ht_rates
    memcpy(buf + pos, kHtRates, sizeof(kHtRates)); pos += 8u;
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_VHT_RATE_SET, 20u);
    pos += 4u + 20u;
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_STRUC, 0u); pos += 4u;     // peer_he_mcs

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_peer_delete(uint8_t *buf, size_t cap, size_t *out_len,
                                       uint32_t vdev_id, const uint8_t peer_mac[6]) {
    // ath11k struct wmi_peer_delete_cmd: tlv_header(4) + vdev_id(4) + peer_macaddr(8) = 16B
    const size_t total = 4u + (4u + 12u); // 20 bytes
    if (!buf || !out_len || !peer_mac || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_PEER_DELETE_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_PEER_DELETE_CMD, 12u);
    pos += 4u;
    put_le32(buf + pos + 0u, vdev_id);
    memcpy(buf + pos + 4u, peer_mac, 6u);
    pos += 12u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_encode_vdev_up(uint8_t *buf, size_t cap, size_t *out_len,
                               uint32_t vdev_id, uint32_t assoc_id,
                               const uint8_t bssid[6]) {
    if (!buf || !out_len || !bssid || cap < 20u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 20u);
    put_le32(buf + 0u, WMI_VDEV_UP_CMDID);
    put_le32(buf + 4u, vdev_id);
    put_le32(buf + 8u, assoc_id);
    memcpy(buf + 12u, bssid, 6u);
    *out_len = 20u;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_vdev_up(uint8_t *buf, size_t cap, size_t *out_len,
                                   uint32_t vdev_id, uint32_t assoc_id,
                                   const uint8_t bssid[6]) {
    // ath11k struct wmi_vdev_up_cmd: tlv_header + vdev_id + assoc_id + bssid(8) + tx_bssid(8) + nontx_idx + nontx_cnt
    const size_t total = 4u + (4u + 32u); // 40 bytes
    if (!buf || !out_len || !bssid || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_VDEV_UP_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_VDEV_UP_CMD, 32u);
    pos += 4u;
    put_le32(buf + pos + 0u, vdev_id);
    put_le32(buf + pos + 4u, assoc_id);
    memcpy(buf + pos + 8u, bssid, 6u);
    pos += 32u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_encode_vdev_down(uint8_t *buf, size_t cap, size_t *out_len,
                                 uint32_t vdev_id) {
    if (!buf || !out_len || cap < 8u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 8u);
    put_le32(buf + 0u, WMI_VDEV_DOWN_CMDID);
    put_le32(buf + 4u, vdev_id);
    *out_len = 8u;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_vdev_stop(uint8_t *buf, size_t cap, size_t *out_len,
                                     uint32_t vdev_id) {
    const size_t total = 12u; // WMI_CMD_HDR(4) + TLV_HDR(4) + vdev_id(4)
    if (!buf || !out_len || cap < total) return QCA6390_ERR_PARAM;
    put_le32(buf + 0u, WMI_VDEV_STOP_CMDID);
    wmi_put_tlv_hdr(buf + 4u, WMITLV_TAG_STRUCT_VDEV_STOP_CMD, 4u);
    put_le32(buf + 8u, vdev_id);
    *out_len = total;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_vdev_down(uint8_t *buf, size_t cap, size_t *out_len,
                                     uint32_t vdev_id) {
    // ath11k struct wmi_vdev_down_cmd: tlv_header + vdev_id(4)
    const size_t total = 4u + (4u + 4u); // 12 bytes
    if (!buf || !out_len || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_VDEV_DOWN_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_VDEV_DOWN_CMD, 4u);
    pos += 4u;
    put_le32(buf + pos, vdev_id);
    pos += 4u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_encode_install_key(uint8_t *buf, size_t cap, size_t *out_len,
                                   uint32_t vdev_id, const uint8_t peer_mac[6],
                                   uint32_t key_idx, uint32_t cipher,
                                   const uint8_t *key, size_t key_len) {
    if (!buf || !out_len || !peer_mac || (!key && key_len > 0u) || key_len > 32u || cap < 64u) {
        return QCA6390_ERR_PARAM;
    }
    memset(buf, 0, 64u);
    put_le32(buf + 0u, WMI_VDEV_INSTALL_KEY_CMDID);
    put_le32(buf + 4u, vdev_id);
    memcpy(buf + 8u, peer_mac, 6u);
    put_le32(buf + 16u, key_idx);
    put_le32(buf + 20u, (key_idx == 0u) ? 0x01u : 0x02u); // pairwise vs group
    put_le32(buf + 24u, cipher);
    put_le32(buf + 28u, (uint32_t)key_len);
    if (key_len > 0u) {
        memcpy(buf + 32u, key, key_len);
    }
    *out_len = 64u;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_install_key(uint8_t *buf, size_t cap, size_t *out_len,
                                       uint32_t vdev_id, const uint8_t peer_mac[6],
                                       uint32_t key_idx, uint32_t cipher,
                                       const uint8_t *key, size_t key_len) {
    if (!buf || !out_len || !peer_mac || (!key && key_len > 0u) || key_len > 32u) {
        return QCA6390_ERR_PARAM;
    }
    size_t key_len_aligned = (key_len + 3u) & ~3u;
    // ath11k_wmi_vdev_install_key(): WMI_CMD_HDR(4) + wmi_vdev_install_key_cmd(4+100) + ARRAY_BYTE(4+key_len_aligned)
    size_t total = 4u + (4u + 100u) + (4u + key_len_aligned);
    if (cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_TLV_VDEV_INSTALL_KEY_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_VDEV_INSTALL_KEY_CMD, 100u);
    pos += 4u;
    put_le32(buf + pos + 0u, vdev_id);
    memcpy(buf + pos + 4u, peer_mac, 6u);
    put_le32(buf + pos + 12u, key_idx);
    put_le32(buf + pos + 16u, (key_idx == 0u) ? WMI_KEY_PAIRWISE : WMI_KEY_GROUP); // 0x00 pairwise, 0x01 group
    put_le32(buf + pos + 20u, cipher);
    put_le32(buf + pos + 80u, (uint32_t)key_len);
    pos += 100u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_BYTE, (uint16_t)key_len_aligned);
    pos += 4u;
    if (key_len > 0u) {
        memcpy(buf + pos, key, key_len);
    }
    pos += key_len_aligned;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_mgmt_tx_send(uint8_t *buf, size_t cap, size_t *out_len,
                                        uint32_t vdev_id, uint32_t desc_id,
                                        uint32_t chanfreq, uint64_t frame_paddr,
                                        const uint8_t *frame, size_t frame_len) {
    // Linux ath11k_wmi_mgmt_send() (wmi.c:663-702):
    // WMI_CMD_HDR(4) + wmi_mgmt_send_cmd(4+32) + ARRAY_BYTE(4 + roundup(min(frame_len, 64), 4)).
    if (!buf || !out_len || !frame || frame_len == 0u) return QCA6390_ERR_PARAM;
    size_t buf_len = (frame_len < 64u) ? frame_len : 64u;
    size_t buf_aligned = (buf_len + 3u) & ~(size_t)3u;
    size_t total = 4u + (4u + 32u) + (4u + buf_aligned);
    if (cap < total) return QCA6390_ERR_PARAM;

    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_MGMT_TX_SEND_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_MGMT_TX_SEND_CMD, 32u);
    pos += 4u;
    put_le32(buf + pos + 0u,  vdev_id);
    put_le32(buf + pos + 4u,  desc_id);
    put_le32(buf + pos + 8u,  chanfreq);
    put_le32(buf + pos + 12u, (uint32_t)(frame_paddr & 0xFFFFFFFFu));
    put_le32(buf + pos + 16u, (uint32_t)(frame_paddr >> 32));
    put_le32(buf + pos + 20u, (uint32_t)frame_len);
    put_le32(buf + pos + 24u, (uint32_t)buf_len);
    put_le32(buf + pos + 28u, 0u); // tx_params_valid = 0
    pos += 32u;

    // QCA6390 WMI TLV requires 4-byte aligned TLV payload length (ath11k roundup(buf_len, 4)).
    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_ARRAY_BYTE, (uint16_t)buf_aligned);
    pos += 4u;
    memcpy(buf + pos, frame, buf_len);
    pos += buf_aligned;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_tlv_encode_peer_set_param(uint8_t *buf, size_t cap, size_t *out_len,
                                          uint32_t vdev_id, const uint8_t peer_mac[6],
                                          uint32_t param_id, uint32_t param_val) {
    // Linux struct wmi_peer_set_param_cmd: tlv_header(4) + vdev_id(4) + peer_macaddr(8) + param_id(4) + param_value(4) = 24B.
    const size_t total = 4u + (4u + 20u); // 28 bytes
    if (!buf || !out_len || !peer_mac || cap < total) return QCA6390_ERR_PARAM;
    memset(buf, 0, total);
    size_t pos = 0u;
    put_le32(buf + pos, WMI_PEER_SET_PARAM_CMDID);
    pos += 4u;

    wmi_put_tlv_hdr(buf + pos, WMITLV_TAG_STRUCT_PEER_SET_PARAM_CMD, 20u);
    pos += 4u;
    put_le32(buf + pos + 0u,  vdev_id);
    memcpy(buf + pos + 4u, peer_mac, 6u);
    put_le32(buf + pos + 12u, param_id);
    put_le32(buf + pos + 16u, param_val);
    pos += 20u;

    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_build_auth_req(uint8_t *buf, size_t cap, size_t *out_len,
                           const uint8_t bssid[6], const uint8_t sta_mac[6], uint16_t seq) {
    if (!buf || !out_len || !bssid || !sta_mac || cap < 30u) return QCA6390_ERR_PARAM;
    memset(buf, 0, 30u);
    // 802.11 Auth frame (type=0 mgmt, subtype=0xB): FC = 0x00B0
    put_le16(buf + 0u, 0x00B0u);
    put_le16(buf + 2u, 0x0000u); // duration
    memcpy(buf + 4u,  bssid,   6u); // DA
    memcpy(buf + 10u, sta_mac, 6u); // SA
    memcpy(buf + 16u, bssid,   6u); // BSSID
    put_le16(buf + 22u, (uint16_t)((seq & 0x0FFFu) << 4));
    put_le16(buf + 24u, 0u); // Open System Auth (alg = 0)
    put_le16(buf + 26u, 1u); // Auth seq = 1
    put_le16(buf + 28u, 0u); // Status = 0
    *out_len = 30u;
    return QCA6390_OK;
}

int qca6390_build_assoc_req(uint8_t *buf, size_t cap, size_t *out_len,
                            const uint8_t bssid[6], const uint8_t sta_mac[6],
                            const uint8_t *ssid, size_t ssid_len,
                            const uint8_t *rsn_ie, size_t rsn_ie_len, uint16_t seq) {
    if (!buf || !out_len || !bssid || !sta_mac || ssid_len > 32u ||
        (ssid_len > 0u && !ssid) || (rsn_ie_len > 0u && !rsn_ie)) {
        return QCA6390_ERR_PARAM;
    }
    static const uint8_t kSuppRates[10] = { 0x01u, 0x08u, 0x82u, 0x84u, 0x8Bu, 0x96u, 0x0Cu, 0x12u, 0x18u, 0x24u };
    static const uint8_t kExtRates[6]   = { 0x32u, 0x04u, 0x30u, 0x48u, 0x60u, 0x6Cu };
    size_t total = 24u + 4u + (2u + ssid_len) + sizeof(kSuppRates) + sizeof(kExtRates) + rsn_ie_len;
    if (cap < total) return QCA6390_ERR_PARAM;

    memset(buf, 0, total);
    put_le16(buf + 0u, 0x0000u); // Assoc Req (type=0, subtype=0)
    put_le16(buf + 2u, 0x0000u);
    memcpy(buf + 4u,  bssid,   6u);
    memcpy(buf + 10u, sta_mac, 6u);
    memcpy(buf + 16u, bssid,   6u);
    put_le16(buf + 22u, (uint16_t)((seq & 0x0FFFu) << 4));
    // Cap Info: ESS (0x0001) | Short Preamble (0x0020) | Short Slot (0x0400) | Privacy (0x0010 if RSN)
    uint16_t cap_info = 0x0421u | ((rsn_ie_len > 0u) ? 0x0010u : 0u);
    put_le16(buf + 24u, cap_info);
    put_le16(buf + 26u, 10u); // Listen interval
    size_t pos = 28u;
    buf[pos++] = 0u; // SSID tag
    buf[pos++] = (uint8_t)ssid_len;
    if (ssid_len > 0u) {
        memcpy(buf + pos, ssid, ssid_len);
        pos += ssid_len;
    }
    memcpy(buf + pos, kSuppRates, sizeof(kSuppRates));
    pos += sizeof(kSuppRates);
    memcpy(buf + pos, kExtRates, sizeof(kExtRates));
    pos += sizeof(kExtRates);
    if (rsn_ie_len > 0u) {
        memcpy(buf + pos, rsn_ie, rsn_ie_len);
        pos += rsn_ie_len;
    }
    *out_len = pos;
    return QCA6390_OK;
}

int qca6390_wmi_trigger_scan(struct qca6390_wifi *dev, uint32_t scan_id, uint32_t vdev_id) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK) return rc;
    if (!dev->htc.ready || !dev->ce_wmi_tx.ring.cpu) return QCA6390_ERR_IO;

    uint8_t wmi_cmd[QCA6390_CE_TX_SLOT_SIZE - 8u];
    size_t wmi_len = 0u;
    if (dev->ce_wmi_tx.entry_words != 0u) {
        rc = qca6390_wmi_tlv_encode_start_scan(wmi_cmd, sizeof(wmi_cmd), &wmi_len,
                                               scan_id, vdev_id, 0u);
    } else {
        rc = qca6390_wmi_encode_start_scan(wmi_cmd, sizeof(wmi_cmd), &wmi_len,
                                           scan_id, vdev_id, 0u);
    }
    if (rc != QCA6390_OK) return rc;
    return qca6390_htc_send_wmi(dev, wmi_cmd, wmi_len);
}

int qca6390_wmi_stop_scan(struct qca6390_wifi *dev, uint32_t scan_id, uint32_t vdev_id) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK) return rc;
    if (!dev->htc.ready || !dev->ce_wmi_tx.ring.cpu) return QCA6390_ERR_IO;

    uint8_t wmi_cmd[64];
    size_t wmi_len = 0u;
    rc = qca6390_wmi_tlv_encode_stop_scan(wmi_cmd, sizeof(wmi_cmd), &wmi_len, scan_id, vdev_id);
    if (rc != QCA6390_OK) return rc;
    return qca6390_htc_send_wmi(dev, wmi_cmd, wmi_len);
}

// --- 802.11 Beacon / Probe-Response parser & BSS scan cache ---

uint8_t qca6390_freq_to_chan(uint16_t freq_mhz) {
    if (freq_mhz == 2484u) {
        return 14u;
    }
    if (freq_mhz >= 2412u && freq_mhz <= 2472u && ((freq_mhz - 2412u) % 5u) == 0u) {
        return (uint8_t)((freq_mhz - 2407u) / 5u);
    }
    if (freq_mhz >= 5180u && freq_mhz <= 5825u && ((freq_mhz - 5000u) % 5u) == 0u) {
        return (uint8_t)((freq_mhz - 5000u) / 5u);
    }
    return 0u;
}

static uint16_t qca6390_chan_to_freq(uint8_t chan) {
    if (chan == 14u) return 2484u;
    if (chan >= 1u && chan <= 13u) return (uint16_t)(2407u + (uint16_t)chan * 5u);
    if (chan >= 36u && chan <= 165u) return (uint16_t)(5000u + (uint16_t)chan * 5u);
    return 0u;
}

int qca6390_parse_mgmt_beacon(const uint8_t *frame, size_t len,
                              uint16_t freq_mhz, int16_t rssi_dbm,
                              struct qca6390_bss_entry *out) {
    if (!frame || !out || len < 36u) return QCA6390_ERR_PARAM;

    uint16_t fc = get_le16(frame + 0u);
    uint8_t type = (uint8_t)((fc >> 2) & 0x03u);
    uint8_t subtype = (uint8_t)((fc >> 4) & 0x0Fu);
    if (type != 0u || (subtype != 8u && subtype != 5u)) {
        return QCA6390_ERR_PROTO;
    }

    memset(out, 0, sizeof(*out));
    memcpy(out->bssid, frame + 16u, 6u);
    out->beacon_interval = get_le16(frame + 32u);
    out->cap_info = get_le16(frame + 34u);
    out->freq_mhz = freq_mhz;
    out->rssi_dbm = rssi_dbm;
    out->channel = qca6390_freq_to_chan(freq_mhz);

    size_t ies_total = len - 36u;
    size_t raw_copy = (ies_total > sizeof(out->raw_ies)) ? sizeof(out->raw_ies) : ies_total;
    if (raw_copy > 0u) {
        memcpy(out->raw_ies, frame + 36u, raw_copy);
    }
    out->ie_len = (uint8_t)raw_copy;

    size_t pos = 36u;
    while (pos + 2u <= len) {
        uint8_t tag = frame[pos];
        uint8_t ie_l = frame[pos + 1u];
        if (pos + 2u + (size_t)ie_l > len) {
            break;
        }
        const uint8_t *val = frame + pos + 2u;
        if (tag == 0u) {
            uint8_t copy_l = (ie_l > 32u) ? 32u : ie_l;
            memset(out->ssid, 0, sizeof(out->ssid));
            if (copy_l > 0u) {
                memcpy(out->ssid, val, copy_l);
            }
            out->ssid_len = copy_l;
        } else if (tag == 3u && ie_l == 1u) {
            if (val[0] != 0u) {
                out->channel = val[0];
            }
        } else if (tag == 48u) {
            out->is_wpa2 = 1u;
            size_t tlv_len = 2u + (size_t)ie_l;
            if (tlv_len > sizeof(out->rsn_ie)) {
                tlv_len = sizeof(out->rsn_ie);
            }
            memcpy(out->rsn_ie, frame + pos, tlv_len);
            out->rsn_ie[1] = (uint8_t)(tlv_len - 2u);
            out->rsn_ie_len = (uint8_t)tlv_len;
        }
        pos += 2u + (size_t)ie_l;
    }

    return QCA6390_OK;
}

int qca6390_scan_cache_upsert(struct qca6390_scan_cache *cache,
                              const struct qca6390_bss_entry *bss) {
    if (!cache || !bss) return QCA6390_ERR_PARAM;
    if (cache->count > QCA6390_SCAN_CACHE_MAX) {
        cache->count = QCA6390_SCAN_CACHE_MAX;
    }

    for (uint32_t i = 0u; i < cache->count; ++i) {
        if (memcmp(cache->entries[i].bssid, bss->bssid, 6u) == 0) {
            struct qca6390_bss_entry merged = *bss;
            if (merged.ssid_len == 0u && cache->entries[i].ssid_len > 0u) {
                merged.ssid_len = cache->entries[i].ssid_len;
                memcpy(merged.ssid, cache->entries[i].ssid, merged.ssid_len);
            }
            cache->entries[i] = merged;
            cache->scan_gen++;
            return QCA6390_OK;
        }
    }

    if (cache->count < QCA6390_SCAN_CACHE_MAX) {
        cache->entries[cache->count++] = *bss;
        cache->scan_gen++;
        return QCA6390_OK;
    }

    uint32_t worst_idx = 0u;
    for (uint32_t i = 1u; i < QCA6390_SCAN_CACHE_MAX; ++i) {
        if (cache->entries[i].rssi_dbm < cache->entries[worst_idx].rssi_dbm) {
            worst_idx = i;
        }
    }
    if (bss->rssi_dbm >= cache->entries[worst_idx].rssi_dbm) {
        cache->entries[worst_idx] = *bss;
        cache->scan_gen++;
    }
    return QCA6390_OK;
}

static int16_t qca6390_normalize_rssi(int32_t rssi_raw) {
    if (rssi_raw > 0 && rssi_raw < 96) {
        return (int16_t)(rssi_raw - 95);
    }
    if (rssi_raw < -128) return -128;
    if (rssi_raw > 0) return 0;
    return (int16_t)rssi_raw;
}

static int qca6390_wmi_extract_mgmt_rx(const uint8_t *wmi_payload, size_t len,
                                       uint16_t *out_freq_mhz, int16_t *out_rssi_dbm,
                                       const uint8_t **out_frame, size_t *out_frame_len) {
    if (!wmi_payload || !out_freq_mhz || !out_rssi_dbm || !out_frame || !out_frame_len ||
        len < QCA6390_WMI_MGMT_RX_HDR_SIZE) {
        return QCA6390_ERR_PARAM;
    }

    uint32_t evt_id = get_le32(wmi_payload + 0u) & 0x00FFFFFFu;
    uint32_t first_tag = get_le32(wmi_payload + 4u) >> 16;

    // Path A: ath11k WMI-TLV framing (WMI_TLV_MGMT_RX_EVENTID or WMITLV_TAG_STRUCT_MGMT_RX_HDR).
    if (evt_id == WMI_TLV_MGMT_RX_EVENTID ||
        (evt_id == WMI_MGMT_RX_EVENTID && first_tag == WMITLV_TAG_STRUCT_MGMT_RX_HDR)) {
        uint32_t freq_or_chan = 0u;
        int32_t snr_raw = 25;
        int32_t rssi_raw = 0;
        int has_rssi = 0;
        uint32_t hdr_buf_len = 0u;
        const uint8_t *frame_ptr = NULL;
        size_t frame_len = 0u;
        int saw_hdr = 0;

        size_t pos = 4u;
        while (pos + 4u <= len) {
            uint32_t tlv = get_le32(wmi_payload + pos);
            uint16_t tag = (uint16_t)(tlv >> 16);
            uint16_t tlen = (uint16_t)(tlv & 0xFFFFu);
            pos += 4u;
            // Linux 6.18.54 ath11k/wmi.h:4894-4911 struct wmi_mgmt_rx_hdr:
            // +0=channel, +4=snr, +16=buf_len, +44=rssi (tlen>=48), +64=chan_freq (tlen>=68).
            if ((size_t)tlen > len - pos) {
                if (saw_hdr && frame_ptr) break;
                return QCA6390_ERR_PROTO;
            }
            const uint8_t *val = wmi_payload + pos;

            if (tag == WMITLV_TAG_STRUCT_MGMT_RX_HDR && tlen >= 20u) {
                saw_hdr = 1;
                freq_or_chan = get_le32(val + 0u);
                snr_raw = (int32_t)get_le32(val + 4u);
                hdr_buf_len = get_le32(val + 16u);
                if (tlen >= 48u) {
                    int32_t rssi_field = (int32_t)get_le32(val + 44u);
                    if (rssi_field < 0 && rssi_field >= -128) {
                        rssi_raw = rssi_field;
                        has_rssi = 1;
                    }
                }
                if (tlen >= 68u) {
                    uint32_t chan_freq = get_le32(val + 64u);
                    if (chan_freq >= 2400u && chan_freq <= 6000u) freq_or_chan = chan_freq;
                }
            } else if (tag == WMITLV_TAG_ARRAY_BYTE && tlen > 0u) {
                // Linux 6.18.54 ath11k/wmi.c:5892-5897: only capture the FIRST WMI_TAG_ARRAY_BYTE
                // (frame_buf_done); trailing ARRAY_BYTE TLVs must not overwrite frame_ptr!
                if (!frame_ptr) {
                    frame_ptr = val;
                    frame_len = (hdr_buf_len > 0u && (size_t)hdr_buf_len <= (size_t)tlen)
                                    ? (size_t)hdr_buf_len
                                    : (size_t)tlen;
                }
            }

            // Linux 6.18.54 ath11k/wmi.c:223-224: advance by exact tlv_len (wire TLV len is exact).
            pos += (size_t)tlen;
        }
        if (!saw_hdr || !frame_ptr || frame_len == 0u) return QCA6390_ERR_PROTO;

        uint16_t freq_mhz = 0u;
        if (freq_or_chan >= 2400u && freq_or_chan <= 6000u) {
            freq_mhz = (uint16_t)freq_or_chan;
        } else if (freq_or_chan <= 255u) {
            freq_mhz = qca6390_chan_to_freq((uint8_t)freq_or_chan);
        }
        *out_freq_mhz = freq_mhz;
        *out_rssi_dbm = has_rssi ? qca6390_normalize_rssi(rssi_raw) : qca6390_normalize_rssi(snr_raw);
        *out_frame = frame_ptr;
        *out_frame_len = frame_len;
        return QCA6390_OK;
    }

    // Path B: legacy flat WMI_MGMT_RX_EVENTID header.
    if (evt_id != WMI_MGMT_RX_EVENTID) return QCA6390_ERR_PROTO;

    uint32_t freq_or_chan = get_le32(wmi_payload + 4u);
    int32_t rssi_raw = (int32_t)get_le32(wmi_payload + 8u);
    uint32_t buf_len = get_le32(wmi_payload + 12u);

    if (buf_len == 0u || (size_t)buf_len > len - QCA6390_WMI_MGMT_RX_HDR_SIZE) {
        return QCA6390_ERR_PROTO;
    }

    uint16_t freq_mhz = 0u;
    if (freq_or_chan >= 2400u && freq_or_chan <= 6000u) {
        freq_mhz = (uint16_t)freq_or_chan;
    } else if (freq_or_chan <= 255u) {
        freq_mhz = qca6390_chan_to_freq((uint8_t)freq_or_chan);
    }
    *out_freq_mhz = freq_mhz;
    *out_rssi_dbm = qca6390_normalize_rssi(rssi_raw);
    *out_frame = wmi_payload + QCA6390_WMI_MGMT_RX_HDR_SIZE;
    *out_frame_len = (size_t)buf_len;
    return QCA6390_OK;
}

int qca6390_wmi_parse_mgmt_rx(const uint8_t *wmi_payload, size_t len,
                              struct qca6390_scan_cache *cache) {
    if (!cache) return QCA6390_ERR_PARAM;
    uint16_t freq_mhz = 0u;
    int16_t rssi_dbm = -70;
    const uint8_t *frame = NULL;
    size_t frame_len = 0u;
    int rc = qca6390_wmi_extract_mgmt_rx(wmi_payload, len, &freq_mhz, &rssi_dbm, &frame, &frame_len);
    if (rc != QCA6390_OK) return rc;

    struct qca6390_bss_entry bss;
    rc = qca6390_parse_mgmt_beacon(frame, frame_len, freq_mhz, rssi_dbm, &bss);
    if (rc != QCA6390_OK) return rc;

    return qca6390_scan_cache_upsert(cache, &bss);
}

int qca6390_wmi_handle_event(struct qca6390_wifi *dev, const uint8_t *wmi_buf, size_t wmi_len,
                             struct qca6390_scan_cache *cache, int *scan_updated) {
    if (scan_updated) *scan_updated = 0;
    if (!dev || !wmi_buf || wmi_len < 4u) return QCA6390_ERR_PARAM;

    uint32_t evt_id = get_le32(wmi_buf + 0u) & 0x00FFFFFFu;
    dev->wmi_evt_hist[dev->wmi_evt_count & 15u] = evt_id;
    dev->wmi_evt_count++;
    dev->last_wmi_evt_id = evt_id;

    if (evt_id == WMI_TLV_SERVICE_READY_EVENTID || evt_id == WMI_SERVICE_READY_EVENTID) {
        if (dev->wmi_ready < 1u) {
            dev->wmi_ready = 1u;
        }
        return QCA6390_OK;
    }
    if (evt_id == WMI_TLV_SERVICE_READY_EXT_EVENTID || evt_id == WMI_SERVICE_READY_EXT_EVENTID) {
        dev->wmi_svc_ext_rx |= 1u;
        if (dev->wmi_ready < 1u) {
            dev->wmi_ready = 1u;
        }
        return QCA6390_OK;
    }
    if (evt_id == WMI_TLV_SERVICE_READY_EXT2_EVENTID) {
        dev->wmi_svc_ext_rx |= 2u;
        if (dev->wmi_ready < 1u) {
            dev->wmi_ready = 1u;
        }
        return QCA6390_OK;
    }
    if (evt_id == WMI_TLV_READY_EVENTID || evt_id == WMI_READY_EVENTID) {
        dev->wmi_ready = 2u;
        return QCA6390_OK;
    }
    if (evt_id == WMI_VDEV_START_RESP_EVENTID) {
        dev->mlme.vdev_start_resp_rx = 1u;
        return QCA6390_OK;
    }
    if (evt_id == WMI_PEER_ASSOC_CONF_EVENTID) {
        dev->mlme.peer_assoc_conf_rx = 1u;
        return QCA6390_OK;
    }
    if (evt_id == WMI_MGMT_RX_EVENTID || evt_id == WMI_TLV_MGMT_RX_EVENTID) {
        dev->wmi_mgmt_rx_count++;
        uint16_t freq_mhz = 0u;
        int16_t rssi_dbm = -70;
        const uint8_t *frame = NULL;
        size_t frame_len = 0u;
        int rc = qca6390_wmi_extract_mgmt_rx(wmi_buf, wmi_len, &freq_mhz, &rssi_dbm, &frame, &frame_len);
        if (rc != QCA6390_OK) {
            dev->last_mgmt_diag0 = ((uint32_t)(wmi_len & 0xFFFFu) << 16) |
                                   (((uint32_t)(-rc) & 0xFFu) << 8) | 0xFEu;
            dev->last_mgmt_diag1 = (wmi_len >= 8u) ? get_le32(wmi_buf + 4u) : 0u;
            return rc;
        }
        if (frame_len >= 24u) {
            uint16_t fc = get_le16(frame);
            uint8_t type = (uint8_t)((fc >> 2) & 0x03u);
            uint8_t subtype = (uint8_t)((fc >> 4) & 0x0Fu);
            dev->last_mgmt_diag1 = ((uint32_t)fc << 16) | (uint32_t)(frame_len & 0xFFFFu);
            if (type == 0u && subtype == 0xBu && frame_len >= 30u) {
                // 802.11 Auth Response: alg(24..25), seq(26..27), status(28..29)
                uint16_t auth_seq = get_le16(frame + 26u);
                if (auth_seq == 2u) {
                    dev->mlme.auth_status = get_le16(frame + 28u);
                    dev->mlme.auth_resp_rx = 1u;
                }
                return QCA6390_OK;
            }
            if (type == 0u && subtype == 0x1u && frame_len >= 30u) {
                // 802.11 Assoc Response: cap(24..25), status(26..27), aid(28..29)
                dev->mlme.assoc_status = get_le16(frame + 26u);
                dev->mlme.assoc_id = (uint16_t)(get_le16(frame + 28u) & 0x3FFFu);
                dev->mlme.assoc_resp_rx = 1u;
                return QCA6390_OK;
            }
        }
        if (!cache) return QCA6390_ERR_PARAM;
        struct qca6390_bss_entry bss;
        rc = qca6390_parse_mgmt_beacon(frame, frame_len, freq_mhz, rssi_dbm, &bss);
        dev->last_mgmt_diag0 = ((uint32_t)(wmi_len & 0xFFFFu) << 16) |
                               (((rc == QCA6390_OK) ? 0u : (uint32_t)(-rc)) & 0xFFu);
        if (rc != QCA6390_OK) return rc;
        rc = qca6390_scan_cache_upsert(cache, &bss);
        if (rc == QCA6390_OK && scan_updated) *scan_updated = 1;
        return rc;
    }
    if (evt_id == WMI_SCAN_EVENTID) {
        dev->wmi_scan_evt_count++;
        uint32_t event_type = 0u;
        uint32_t reason = 0u;
        if (wmi_len >= 16u && (get_le32(wmi_buf + 4u) >> 16) == WMITLV_TAG_STRUCT_SCAN_EVENT) {
            event_type = get_le32(wmi_buf + 8u);
            reason = get_le32(wmi_buf + 12u);
        } else if (wmi_len >= 12u && (get_le32(wmi_buf + 4u) >> 16) == WMITLV_TAG_STRUCT_SCAN_EVENT) {
            event_type = get_le32(wmi_buf + 8u);
        } else if (wmi_len >= 8u) {
            event_type = get_le32(wmi_buf + 4u);
        }
        dev->last_scan_evt_type = event_type;
        dev->last_scan_evt_reason = reason;
        if (scan_updated) {
            if ((event_type & WMI_SCAN_EVENT_COMPLETED) != 0u) {
                *scan_updated = 2; // WMI_SCAN_EVENT_COMPLETED
            } else if (wmi_len < 8u && cache && cache->count > 0u) {
                *scan_updated = 1;
            }
        }
        return QCA6390_OK;
    }
    return QCA6390_OK;
}

// --- Standalone C11 WPA2-PSK crypto (SHA-1, HMAC-SHA1, PBKDF2-SHA1, PRF-384, EAPOL-Key) ---

struct qca_sha1_ctx {
    uint32_t state[5];
    uint64_t bit_len;
    uint8_t buf[64];
    size_t buf_len;
};

static uint16_t get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t sha1_rotl(uint32_t x, unsigned n) {
    return (x << n) | (x >> (32u - n));
}

static void sha1_transform(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (unsigned i = 0u; i < 16u; ++i) {
        w[i] = get_be32(block + i * 4u);
    }
    for (unsigned i = 16u; i < 80u; ++i) {
        w[i] = sha1_rotl(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];

    for (unsigned i = 0u; i < 80u; ++i) {
        uint32_t f;
        uint32_t k;
        if (i < 20u) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40u) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60u) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t temp = sha1_rotl(a, 5u) + f + e + k + w[i];
        e = d;
        d = c;
        c = sha1_rotl(b, 30u);
        b = a;
        a = temp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

static void sha1_init(struct qca_sha1_ctx *ctx) {
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xEFCDAB89u;
    ctx->state[2] = 0x98BADCFEu;
    ctx->state[3] = 0x10325476u;
    ctx->state[4] = 0xC3D2E1F0u;
    ctx->bit_len = 0ULL;
    ctx->buf_len = 0u;
}

static void sha1_update(struct qca_sha1_ctx *ctx, const uint8_t *data, size_t len) {
    if (!data || len == 0u) return;
    ctx->bit_len += (uint64_t)len * 8ULL;

    size_t off = 0u;
    if (ctx->buf_len > 0u) {
        size_t take = 64u - ctx->buf_len;
        if (take > len) take = len;
        memcpy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += take;
        off += take;
        if (ctx->buf_len == 64u) {
            sha1_transform(ctx->state, ctx->buf);
            ctx->buf_len = 0u;
        }
    }
    while (off + 64u <= len) {
        sha1_transform(ctx->state, data + off);
        off += 64u;
    }
    if (off < len) {
        size_t rem = len - off;
        memcpy(ctx->buf, data + off, rem);
        ctx->buf_len = rem;
    }
}

static void sha1_final(struct qca_sha1_ctx *ctx, uint8_t out[20]) {
    uint64_t total_bits = ctx->bit_len;
    uint8_t pad = 0x80u;
    sha1_update(ctx, &pad, 1u);

    uint8_t zero = 0u;
    while (ctx->buf_len != 56u) {
        sha1_update(ctx, &zero, 1u);
    }

    uint8_t len_be[8];
    put_be32(len_be, (uint32_t)(total_bits >> 32));
    put_be32(len_be + 4u, (uint32_t)(total_bits & 0xFFFFFFFFu));
    sha1_update(ctx, len_be, 8u);

    for (unsigned i = 0u; i < 5u; ++i) {
        put_be32(out + i * 4u, ctx->state[i]);
    }
}

struct qca_hmac_sha1_ctx {
    struct qca_sha1_ctx inner;
    uint8_t k_opad[64];
};

static void hmac_sha1_init(struct qca_hmac_sha1_ctx *h, const uint8_t *key, size_t key_len) {
    uint8_t key_block[64];
    memset(key_block, 0, sizeof(key_block));
    if (key && key_len > 64u) {
        struct qca_sha1_ctx kh;
        sha1_init(&kh);
        sha1_update(&kh, key, key_len);
        sha1_final(&kh, key_block);
    } else if (key && key_len > 0u) {
        memcpy(key_block, key, key_len);
    }

    uint8_t k_ipad[64];
    for (unsigned i = 0u; i < 64u; ++i) {
        k_ipad[i] = key_block[i] ^ 0x36u;
        h->k_opad[i] = key_block[i] ^ 0x5Cu;
    }
    sha1_init(&h->inner);
    sha1_update(&h->inner, k_ipad, 64u);
}

static void hmac_sha1_update(struct qca_hmac_sha1_ctx *h, const uint8_t *data, size_t len) {
    sha1_update(&h->inner, data, len);
}

static void hmac_sha1_final(struct qca_hmac_sha1_ctx *h, uint8_t out[20]) {
    uint8_t inner_digest[20];
    sha1_final(&h->inner, inner_digest);

    struct qca_sha1_ctx outer;
    sha1_init(&outer);
    sha1_update(&outer, h->k_opad, 64u);
    sha1_update(&outer, inner_digest, 20u);
    sha1_final(&outer, out);
}

void qca6390_wpa2_derive_pmk(const char *passphrase, size_t pass_len,
                             const uint8_t *ssid, size_t ssid_len,
                             uint8_t out_pmk[32]) {
    if (!out_pmk) return;
    memset(out_pmk, 0, 32u);
    const uint8_t *pw = (const uint8_t *)passphrase;
    if (!pw) pass_len = 0u;
    if (!ssid) ssid_len = 0u;

    for (uint32_t block_idx = 1u; block_idx <= 2u; ++block_idx) {
        uint8_t be_idx[4];
        put_be32(be_idx, block_idx);

        struct qca_hmac_sha1_ctx h;
        uint8_t u[20];
        uint8_t t[20];
        hmac_sha1_init(&h, pw, pass_len);
        hmac_sha1_update(&h, ssid, ssid_len);
        hmac_sha1_update(&h, be_idx, 4u);
        hmac_sha1_final(&h, u);
        memcpy(t, u, 20u);

        for (unsigned iter = 2u; iter <= 4096u; ++iter) {
            hmac_sha1_init(&h, pw, pass_len);
            hmac_sha1_update(&h, u, 20u);
            hmac_sha1_final(&h, u);
            for (unsigned k = 0u; k < 20u; ++k) {
                t[k] ^= u[k];
            }
        }

        if (block_idx == 1u) {
            memcpy(out_pmk, t, 20u);
        } else {
            memcpy(out_pmk + 20u, t, 12u);
        }
    }
}

void qca6390_wpa2_derive_ptk(const uint8_t pmk[32],
                             const uint8_t aa[6], const uint8_t spa[6],
                             const uint8_t anonce[32], const uint8_t snonce[32],
                             uint8_t out_ptk[48]) {
    if (!pmk || !aa || !spa || !anonce || !snonce || !out_ptk) return;

    static const uint8_t kLabel[23] = "Pairwise key expansion"; // includes trailing NUL (0x00)
    uint8_t data[76];
    if (memcmp(aa, spa, 6u) < 0) {
        memcpy(data + 0u, aa, 6u);
        memcpy(data + 6u, spa, 6u);
    } else {
        memcpy(data + 0u, spa, 6u);
        memcpy(data + 6u, aa, 6u);
    }
    if (memcmp(anonce, snonce, 32u) < 0) {
        memcpy(data + 12u, anonce, 32u);
        memcpy(data + 44u, snonce, 32u);
    } else {
        memcpy(data + 12u, snonce, 32u);
        memcpy(data + 44u, anonce, 32u);
    }

    for (uint8_t counter = 0u; counter < 3u; ++counter) {
        struct qca_hmac_sha1_ctx h;
        uint8_t digest[20];
        hmac_sha1_init(&h, pmk, 32u);
        hmac_sha1_update(&h, kLabel, sizeof(kLabel));
        hmac_sha1_update(&h, data, sizeof(data));
        hmac_sha1_update(&h, &counter, 1u);
        hmac_sha1_final(&h, digest);

        size_t off = (size_t)counter * 20u;
        size_t copy_n = (off + 20u <= 48u) ? 20u : (48u - off);
        memcpy(out_ptk + off, digest, copy_n);
    }
}

void qca6390_wpa2_compute_mic(const uint8_t kck[16], const uint8_t *eapol,
                              size_t len, uint8_t out_mic[16]) {
    if (!kck || !eapol || !out_mic || len < 99u) return;

    static const uint8_t kZeroMic[16] = { 0 };
    struct qca_hmac_sha1_ctx h;
    uint8_t digest[20];
    hmac_sha1_init(&h, kck, 16u);
    hmac_sha1_update(&h, eapol, 81u);
    hmac_sha1_update(&h, kZeroMic, 16u);
    if (len > 97u) {
        hmac_sha1_update(&h, eapol + 97u, len - 97u);
    }
    hmac_sha1_final(&h, digest);
    memcpy(out_mic, digest, 16u);
}

// --- Compact FIPS-197 AES-128 Decrypt + RFC 3394 Key Unwrap (for WPA2 M3 GTK KDE) ---

static const uint8_t kAesSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

static const uint8_t kAesInvSbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d,
};

static uint8_t aes_xtime(uint8_t x) {
    return (uint8_t)((x << 1) ^ ((x & 0x80u) ? 0x1Bu : 0u));
}

static uint8_t aes_mul(uint8_t a, uint8_t b) {
    uint8_t res = 0u;
    for (unsigned i = 0u; i < 8u; ++i) {
        if (b & 1u) res ^= a;
        a = aes_xtime(a);
        b >>= 1;
    }
    return res;
}

static void aes128_expand_key(const uint8_t key[16], uint8_t rk[176]) {
    static const uint8_t kRcon[10] = { 0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36 };
    memcpy(rk, key, 16u);
    for (unsigned r = 0u; r < 10u; ++r) {
        const uint8_t *prev = rk + r * 16u;
        uint8_t *cur = rk + (r + 1u) * 16u;
        cur[0] = prev[0] ^ kAesSbox[prev[13]] ^ kRcon[r];
        cur[1] = prev[1] ^ kAesSbox[prev[14]];
        cur[2] = prev[2] ^ kAesSbox[prev[15]];
        cur[3] = prev[3] ^ kAesSbox[prev[12]];
        for (unsigned i = 4u; i < 16u; ++i) {
            cur[i] = prev[i] ^ cur[i - 4u];
        }
    }
}

static void aes128_decrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (unsigned i = 0u; i < 16u; ++i) s[i] = in[i] ^ rk[160u + i];
    for (int r = 9; r >= 0; --r) {
        // InvShiftRows
        uint8_t t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        t = s[2]; s[2] = s[10]; s[10] = t;
        t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
        // InvSubBytes + AddRoundKey
        for (unsigned i = 0u; i < 16u; ++i) s[i] = kAesInvSbox[s[i]] ^ rk[(unsigned)r * 16u + i];
        if (r > 0) {
            // InvMixColumns
            for (unsigned c = 0u; c < 4u; ++c) {
                uint8_t a0 = s[c * 4u + 0u], a1 = s[c * 4u + 1u];
                uint8_t a2 = s[c * 4u + 2u], a3 = s[c * 4u + 3u];
                s[c * 4u + 0u] = aes_mul(a0, 14) ^ aes_mul(a1, 11) ^ aes_mul(a2, 13) ^ aes_mul(a3, 9);
                s[c * 4u + 1u] = aes_mul(a0, 9)  ^ aes_mul(a1, 14) ^ aes_mul(a2, 11) ^ aes_mul(a3, 13);
                s[c * 4u + 2u] = aes_mul(a0, 13) ^ aes_mul(a1, 9)  ^ aes_mul(a2, 14) ^ aes_mul(a3, 11);
                s[c * 4u + 3u] = aes_mul(a0, 11) ^ aes_mul(a1, 13) ^ aes_mul(a2, 9)  ^ aes_mul(a3, 14);
            }
        }
    }
    memcpy(out, s, 16u);
}

int qca6390_aes_unwrap(const uint8_t kek[16], const uint8_t *cipher, size_t cipher_len,
                       uint8_t *plain, size_t plain_cap, size_t *out_plain_len) {
    if (!kek || !cipher || !plain || !out_plain_len ||
        cipher_len < 16u || (cipher_len % 8u) != 0u) {
        return QCA6390_ERR_PARAM;
    }
    size_t n = (cipher_len / 8u) - 1u;
    size_t plain_len = n * 8u;
    if (plain_cap < plain_len) return QCA6390_ERR_NOMEM;

    uint8_t rk[176];
    aes128_expand_key(kek, rk);

    uint8_t a[8];
    memcpy(a, cipher, 8u);
    memcpy(plain, cipher + 8u, plain_len);

    for (int j = 5; j >= 0; --j) {
        for (size_t i = n; i >= 1u; --i) {
            uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
            uint8_t block[16];
            memcpy(block, a, 8u);
            block[4] ^= (uint8_t)((t >> 24) & 0xFFu);
            block[5] ^= (uint8_t)((t >> 16) & 0xFFu);
            block[6] ^= (uint8_t)((t >> 8) & 0xFFu);
            block[7] ^= (uint8_t)(t & 0xFFu);
            memcpy(block + 8u, plain + (i - 1u) * 8u, 8u);
            uint8_t dec[16];
            aes128_decrypt_block(rk, block, dec);
            memcpy(a, dec, 8u);
            memcpy(plain + (i - 1u) * 8u, dec + 8u, 8u);
        }
    }

    uint8_t iv_diff = 0u;
    for (unsigned i = 0u; i < 8u; ++i) iv_diff |= (uint8_t)(a[i] ^ 0xA6u);
    if (iv_diff != 0u) {
        memset(plain, 0, plain_len);
        return QCA6390_ERR_PROTO;
    }
    *out_plain_len = plain_len;
    return QCA6390_OK;
}

int qca6390_wpa2_handle_eapol_rx(struct qca6390_wpa2_ctx *ctx,
                                 const uint8_t *eapol, size_t len,
                                 uint8_t *out_reply, size_t reply_cap,
                                 size_t *out_reply_len) {
    if (!ctx || !eapol || !out_reply || !out_reply_len) return QCA6390_ERR_PARAM;
    *out_reply_len = 0u;

    if (len < 99u) return QCA6390_ERR_PROTO;
    if (eapol[1] != 0x03u || eapol[4] != 0x02u) return QCA6390_ERR_PROTO;

    uint16_t body_len = get_be16(eapol + 2u);
    if (body_len < 95u || (size_t)body_len > len - 4u) return QCA6390_ERR_PROTO;
    size_t frame_len = 4u + (size_t)body_len;
    uint16_t key_data_len = get_be16(eapol + 97u);
    if ((size_t)key_data_len > frame_len - 99u) return QCA6390_ERR_PROTO;

    uint16_t key_info = get_be16(eapol + 5u);
    uint16_t key_desc_ver = key_info & 0x0007u;
    if (key_desc_ver == 0u) key_desc_ver = 2u;

    int is_pairwise = (key_info & 0x0008u) != 0u;
    int is_install  = (key_info & 0x0040u) != 0u;
    int is_ack      = (key_info & 0x0080u) != 0u;
    int is_mic      = (key_info & 0x0100u) != 0u;

    // Message 1: Pairwise + Ack, no MIC.
    if (is_pairwise && is_ack && !is_mic) {
        static const uint8_t kDefaultRsnIe[22] = {
            0x30, 0x14,                   // Tag 48 (RSN), len 20
            0x01, 0x00,                   // Version 1
            0x00, 0x0F, 0xAC, 0x04,       // Group cipher: CCMP
            0x01, 0x00,                   // Pairwise count: 1
            0x00, 0x0F, 0xAC, 0x04,       // Pairwise: CCMP
            0x01, 0x00,                   // AKM count: 1
            0x00, 0x0F, 0xAC, 0x02,       // AKM: PSK
            0x00, 0x00                    // RSN capabilities
        };
        const uint8_t *rsn_ptr = kDefaultRsnIe;
        size_t rsn_len = sizeof(kDefaultRsnIe);
        if (ctx->rsn_ie_len > 0u && ctx->rsn_ie_len <= sizeof(ctx->rsn_ie)) {
            rsn_ptr = ctx->rsn_ie;
            rsn_len = ctx->rsn_ie_len;
        }

        size_t m2_len = 99u + rsn_len;
        if (reply_cap < m2_len) return QCA6390_ERR_NOMEM;

        memcpy(ctx->anonce, eapol + 17u, 32u);

        uint8_t snonce_or = 0u;
        for (unsigned i = 0u; i < 32u; ++i) {
            snonce_or |= ctx->snonce[i];
        }
        if (snonce_or == 0u) {
            for (unsigned i = 0u; i < 32u; ++i) {
                ctx->snonce[i] = (uint8_t)(0xA5u ^ (uint8_t)(i * 13u + 7u));
            }
        }

        qca6390_wpa2_derive_ptk(ctx->pmk, ctx->aa, ctx->spa,
                                ctx->anonce, ctx->snonce, ctx->ptk);
        ctx->ptk_derived = 1u;
        ctx->ptk_installed = 0u;

        memset(out_reply, 0, m2_len);
        out_reply[0] = eapol[0];
        out_reply[1] = 0x03u;
        put_be16(out_reply + 2u, (uint16_t)(95u + rsn_len));
        out_reply[4] = 0x02u;
        put_be16(out_reply + 5u, (uint16_t)(0x0108u | key_desc_ver)); // Pairwise | MIC
        put_be16(out_reply + 7u, 0u);
        memcpy(out_reply + 9u, eapol + 9u, 8u);   // Replay Counter
        memcpy(out_reply + 17u, ctx->snonce, 32u); // SNonce
        put_be16(out_reply + 97u, (uint16_t)rsn_len);
        memcpy(out_reply + 99u, rsn_ptr, rsn_len);

        uint8_t mic[16];
        qca6390_wpa2_compute_mic(ctx->ptk, out_reply, m2_len, mic);
        memcpy(out_reply + 81u, mic, 16u);

        *out_reply_len = m2_len;
        return QCA6390_OK;
    }

    // Message 3: Pairwise + Ack + MIC + Install.
    if (is_pairwise && is_ack && is_mic && is_install) {
        if (!ctx->ptk_derived) return QCA6390_ERR_PROTO;

        size_t m4_len = 99u;
        if (reply_cap < m4_len) return QCA6390_ERR_NOMEM;

        uint8_t expected_mic[16];
        qca6390_wpa2_compute_mic(ctx->ptk, eapol, frame_len, expected_mic);
        uint8_t diff = 0u;
        for (unsigned i = 0u; i < 16u; ++i) {
            diff |= (uint8_t)(expected_mic[i] ^ eapol[81u + i]);
        }
        if (diff != 0u) return QCA6390_ERR_PROTO;

        ctx->ptk_installed = 1u;

        // RFC 3394 AES-128 Key Unwrap GTK KDE (OUI 00-0F-AC type 1) from M3 Encrypted Key Data.
        if ((key_info & 0x1000u) != 0u && key_data_len >= 24u &&
            (key_data_len % 8u) == 0u && key_data_len <= 256u) {
            uint8_t kd_plain[256];
            size_t kd_plain_len = 0u;
            if (qca6390_aes_unwrap(ctx->ptk + 16u, eapol + 99u, key_data_len,
                                   kd_plain, sizeof(kd_plain), &kd_plain_len) == QCA6390_OK) {
                size_t kpos = 0u;
                while (kpos + 2u <= kd_plain_len) {
                    uint8_t ktag = kd_plain[kpos];
                    uint8_t klen = kd_plain[kpos + 1u];
                    if (ktag == 0xDDu && klen == 0u) break;
                    if (kpos + 2u + (size_t)klen > kd_plain_len) break;
                    if (ktag == 0xDDu && klen >= 22u &&
                        kd_plain[kpos + 2u] == 0x00u && kd_plain[kpos + 3u] == 0x0Fu &&
                        kd_plain[kpos + 4u] == 0xACu && kd_plain[kpos + 5u] == 0x01u) {
                        ctx->gtk_idx = kd_plain[kpos + 6u] & 0x03u;
                        memcpy(ctx->gtk, kd_plain + kpos + 8u, 16u);
                        ctx->gtk_installed = 1u;
                        break;
                    }
                    kpos += 2u + (size_t)klen;
                }
            }
        }

        memset(out_reply, 0, m4_len);
        out_reply[0] = eapol[0];
        out_reply[1] = 0x03u;
        put_be16(out_reply + 2u, 95u);
        out_reply[4] = 0x02u;
        put_be16(out_reply + 5u, (uint16_t)(0x0308u | key_desc_ver)); // Pairwise | MIC | Secure
        put_be16(out_reply + 7u, 0u);
        memcpy(out_reply + 9u, eapol + 9u, 8u); // Replay Counter
        put_be16(out_reply + 97u, 0u);

        uint8_t mic[16];
        qca6390_wpa2_compute_mic(ctx->ptk, out_reply, m4_len, mic);
        memcpy(out_reply + 81u, mic, 16u);

        *out_reply_len = m4_len;
        return QCA6390_OK;
    }

    return QCA6390_ERR_PROTO;
}

// --- Stage 3B-3 / Phase C: Real Hardware Data Path (HTT + TCL1 + WBM2SW + REO1 + RXDMA) ---

static int dp_alloc_ring(struct qca6390_wifi *dev, struct qca6390_dp_ring *r,
                         uint32_t nentries, uint32_t entry_bytes,
                         uint32_t r0_base, uint32_t hp_reg_off, uint32_t tp_reg_off,
                         uint32_t shadow_slot, int is_src) {
    size_t ring_bytes = (size_t)nentries * (size_t)entry_bytes;
    int rc = dev->ops->dma_alloc(dev->ops->ctx, ring_bytes, &r->ring);
    if (rc != 0 || !r->ring.cpu) return QCA6390_ERR_NOMEM;
    dma_zero(r->ring.cpu, ring_bytes);

    r->nentries = nentries;
    r->entry_words = entry_bytes / 4u;
    r->hp = 0u;
    r->tp = 0u;
    r->r0_base = r0_base;
    r->hp_reg_off = hp_reg_off;
    r->tp_reg_off = tp_reg_off;

    uint32_t slot_u32 = shadow_slot * QCA6390_CE_SHADOW_STRIDE_U32;
    volatile uint32_t *sh_cpu = &((volatile uint32_t *)dev->dp.shadow_mem.cpu)[slot_u32];
    uint64_t sh_iova = dev->dp.shadow_mem.iova + (uint64_t)slot_u32 * sizeof(uint32_t);
    *sh_cpu = 0u;
    dma_clean_inval((const void *)sh_cpu, 64u);
    if (is_src) {
        r->tp_shadow_cpu = sh_cpu;
        r->tp_shadow_iova = sh_iova;
    } else {
        r->hp_shadow_cpu = sh_cpu;
        r->hp_shadow_iova = sh_iova;
    }
    return QCA6390_OK;
}

static void dp_free_all(struct qca6390_wifi *dev) {
    if (!dev || !dev->ops || !dev->ops->dma_free) return;
    if (dev->dp.rx_pool.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.rx_pool);
    if (dev->dp.tx_pool.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.tx_pool);
    if (dev->dp.wbm_link_pool.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.wbm_link_pool);
    if (dev->dp.reo_status_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.reo_status_ring.ring);
    if (dev->dp.reo_cmd_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.reo_cmd_ring.ring);
    if (dev->dp.sw2wbm_rel_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.sw2wbm_rel_ring.ring);
    if (dev->dp.wbm_idle_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.wbm_idle_ring.ring);
    if (dev->dp.rxdma_refill_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.rxdma_refill_ring.ring);
    if (dev->dp.rx_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.rx_ring.ring);
    if (dev->dp.tx_comp_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.tx_comp_ring.ring);
    if (dev->dp.tx_ring.ring.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.tx_ring.ring);
    if (dev->dp.shadow_mem.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->dp.shadow_mem);
    memset(&dev->dp, 0, sizeof(dev->dp));
}

int qca6390_dp_init(struct qca6390_wifi *dev) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->ops->dma_alloc) return QCA6390_ERR_PARAM;
    if (dev->dp.initialized) return QCA6390_OK;

    memset(&dev->dp, 0, sizeof(dev->dp));

    rc = dev->ops->dma_alloc(dev->ops->ctx, 4096u, &dev->dp.shadow_mem);
    if (rc != 0 || !dev->dp.shadow_mem.cpu) goto fail;
    dma_zero(dev->dp.shadow_mem.cpu, 4096u);

    // Allocate all QCA6390 HAL DP rings with exact Linux 6.18.54 entry sizes & qca6390_regs addresses.
    if (dp_alloc_ring(dev, &dev->dp.tx_ring, QCA6390_DP_TX_RING_SIZE,
                      sizeof(struct qca6390_dp_tcl_desc),
                      QCA6390_DP_TCL1_DATA_R0, QCA6390_DP_TCL1_DATA_RING_HP_OFF,
                      QCA6390_DP_TCL1_DATA_RING_TP_OFF, 0u, 1) != QCA6390_OK) goto fail;

    if (dp_alloc_ring(dev, &dev->dp.tx_comp_ring, QCA6390_DP_TX_RING_SIZE,
                      sizeof(struct qca6390_hal_wbm_release_ring),
                      QCA6390_DP_WBM2SW0_REL_R0, QCA6390_DP_WBM2SW0_REL_HP_OFF,
                      QCA6390_DP_WBM2SW0_REL_TP_OFF, 1u, 0) != QCA6390_OK) goto fail;

    if (dp_alloc_ring(dev, &dev->dp.rx_ring, QCA6390_DP_RX_RING_SIZE,
                      sizeof(struct qca6390_dp_reo_desc),
                      QCA6390_DP_REO1_DST_R0, QCA6390_DP_REO1_DST_RING_HP_OFF,
                      QCA6390_DP_REO1_DST_RING_TP_OFF, 2u, 0) != QCA6390_OK) goto fail;

    if (dp_alloc_ring(dev, &dev->dp.rxdma_refill_ring, QCA6390_DP_RX_RING_SIZE,
                      sizeof(struct qca6390_buffer_addr),
                      0u, 0u, 0u, 3u, 1) != QCA6390_OK) goto fail;
    // LMAC RXDMA_BUF ring also has a DMA HP shadow slot (slot 4) for HTT_H2T_MSG_TYPE_SRING_SETUP.
    dev->dp.rxdma_refill_ring.hp_shadow_cpu =
        &((volatile uint32_t *)dev->dp.shadow_mem.cpu)[4u * QCA6390_CE_SHADOW_STRIDE_U32];
    dev->dp.rxdma_refill_ring.hp_shadow_iova =
        dev->dp.shadow_mem.iova + (uint64_t)(4u * QCA6390_CE_SHADOW_STRIDE_U32) * sizeof(uint32_t);
    *dev->dp.rxdma_refill_ring.hp_shadow_cpu = 0u;
    dma_clean_inval((const void *)dev->dp.rxdma_refill_ring.hp_shadow_cpu, 64u);

    if (dp_alloc_ring(dev, &dev->dp.wbm_idle_ring, QCA6390_DP_RX_RING_SIZE,
                      sizeof(struct qca6390_buffer_addr),
                      QCA6390_DP_WBM_IDLE_LINK_R0, QCA6390_DP_WBM_IDLE_LINK_HP,
                      QCA6390_DP_WBM_IDLE_LINK_HP + 4u, 5u, 1) != QCA6390_OK) goto fail;

    if (dp_alloc_ring(dev, &dev->dp.sw2wbm_rel_ring, QCA6390_DP_AUX_RING_SIZE,
                      sizeof(struct qca6390_hal_wbm_release_ring),
                      QCA6390_DP_SW2WBM_REL_R0, QCA6390_DP_SW2WBM_REL_HP,
                      QCA6390_DP_SW2WBM_REL_HP + 4u, 6u, 1) != QCA6390_OK) goto fail;

    if (dp_alloc_ring(dev, &dev->dp.reo_cmd_ring, QCA6390_DP_AUX_RING_SIZE,
                      40u, QCA6390_DP_REO_CMD_R0, QCA6390_DP_REO_CMD_HP,
                      QCA6390_DP_REO_CMD_HP + 4u, 7u, 1) != QCA6390_OK) goto fail;

    if (dp_alloc_ring(dev, &dev->dp.reo_status_ring, QCA6390_DP_AUX_RING_SIZE,
                      64u, QCA6390_DP_REO_STATUS_R0, QCA6390_DP_REO_STATUS_HP,
                      QCA6390_DP_REO_STATUS_HP + 4u, 8u, 0) != QCA6390_OK) goto fail;

    const size_t link_pool_bytes = (size_t)QCA6390_DP_RX_RING_SIZE * 128u;
    const size_t tx_pool_bytes   = (size_t)QCA6390_DP_TX_RING_SIZE * QCA6390_DP_BUF_SIZE;
    const size_t rx_pool_bytes   = (size_t)QCA6390_DP_RX_RING_SIZE * QCA6390_DP_BUF_SIZE;

    rc = dev->ops->dma_alloc(dev->ops->ctx, link_pool_bytes, &dev->dp.wbm_link_pool);
    if (rc != 0 || !dev->dp.wbm_link_pool.cpu) goto fail;
    rc = dev->ops->dma_alloc(dev->ops->ctx, tx_pool_bytes, &dev->dp.tx_pool);
    if (rc != 0 || !dev->dp.tx_pool.cpu) goto fail;
    rc = dev->ops->dma_alloc(dev->ops->ctx, rx_pool_bytes, &dev->dp.rx_pool);
    if (rc != 0 || !dev->dp.rx_pool.cpu) goto fail;

    dma_zero(dev->dp.wbm_link_pool.cpu, link_pool_bytes);
    dma_zero(dev->dp.tx_pool.cpu, tx_pool_bytes);
    dma_zero(dev->dp.rx_pool.cpu, rx_pool_bytes);

    // Pre-stamp HAL_TLV_HDR on every SW2TCL1 descriptor (hal_tx.c:153-159).
    const uint32_t tcl_tlv = ((uint32_t)QCA6390_HAL_TCL_DATA_CMD_TAG << 1) | ((28u) << 10);
    volatile struct qca6390_dp_tcl_desc *tx_descs =
        (volatile struct qca6390_dp_tcl_desc *)dev->dp.tx_ring.ring.cpu;
    for (uint32_t i = 0u; i < QCA6390_DP_TX_RING_SIZE; ++i) {
        size_t off = (size_t)i * QCA6390_DP_BUF_SIZE;
        dev->dp.tx_bufs[i].cpu = (uint8_t *)dev->dp.tx_pool.cpu + off;
        dev->dp.tx_bufs[i].iova = dev->dp.tx_pool.iova + off;
        dev->dp.tx_bufs[i].size = QCA6390_DP_BUF_SIZE;
        tx_descs[i].tlv_hdr = tcl_tlv;
    }
    dma_clean_inval(dev->dp.tx_ring.ring.cpu, dev->dp.tx_ring.ring.size);

    // Populate WBM_IDLE_LINK ring with 63 link descriptors (128B each).
    volatile struct qca6390_buffer_addr *idle_descs =
        (volatile struct qca6390_buffer_addr *)dev->dp.wbm_idle_ring.ring.cpu;
    for (uint32_t i = 0u; i < QCA6390_DP_RX_RING_SIZE - 1u; ++i) {
        uint64_t ld_iova = dev->dp.wbm_link_pool.iova + (uint64_t)i * 128u;
        idle_descs[i].info0 = (uint32_t)(ld_iova & 0xFFFFFFFFu);
        idle_descs[i].info1 = ((uint32_t)(ld_iova >> 32) & 0xFFu) | (1u << 8); // WBM_IDLE_DESC_LIST
    }
    dev->dp.wbm_idle_ring.hp = QCA6390_DP_RX_RING_SIZE - 1u;
    dma_clean_inval(dev->dp.wbm_idle_ring.ring.cpu, dev->dp.wbm_idle_ring.ring.size);

    // Populate RXDMA_BUF refill ring with 63 RX buffers (sw_cookie = buf_id, RBM = SW1_BM).
    volatile struct qca6390_buffer_addr *rxdma_descs =
        (volatile struct qca6390_buffer_addr *)dev->dp.rxdma_refill_ring.ring.cpu;
    for (uint32_t i = 0u; i < QCA6390_DP_RX_RING_SIZE; ++i) {
        size_t off = (size_t)i * QCA6390_DP_BUF_SIZE;
        dev->dp.rx_bufs[i].cpu = (uint8_t *)dev->dp.rx_pool.cpu + off;
        dev->dp.rx_bufs[i].iova = dev->dp.rx_pool.iova + off;
        dev->dp.rx_bufs[i].size = QCA6390_DP_BUF_SIZE;
        if (i < QCA6390_DP_RX_RING_SIZE - 1u) {
            rxdma_descs[i].info0 = (uint32_t)(dev->dp.rx_bufs[i].iova & 0xFFFFFFFFu);
            rxdma_descs[i].info1 = ((uint32_t)(dev->dp.rx_bufs[i].iova >> 32) & 0xFFu) |
                                   ((uint32_t)QCA6390_HAL_RBM_SW1_BM << 8) |
                                   (i << 11);
        }
    }
    dev->dp.rxdma_refill_ring.hp = QCA6390_DP_RX_RING_SIZE - 1u;
    *dev->dp.rxdma_refill_ring.hp_shadow_cpu =
        dev->dp.rxdma_refill_ring.hp * dev->dp.rxdma_refill_ring.entry_words;
    dma_clean_inval(dev->dp.rxdma_refill_ring.ring.cpu, dev->dp.rxdma_refill_ring.ring.size);
    dma_clean_inval((const void *)dev->dp.rxdma_refill_ring.hp_shadow_cpu, 64u);

    // Program real QCA6390 HAL SRNG R0/R2 registers for all UMAC DP rings (qca6390_regs).
    ce_srng_hw_init_src(dev, dev->dp.wbm_idle_ring.r0_base, dev->dp.wbm_idle_ring.hp_reg_off,
                        104u, dev->dp.wbm_idle_ring.ring.iova,
                        dev->dp.wbm_idle_ring.nentries, dev->dp.wbm_idle_ring.entry_words,
                        dev->dp.wbm_idle_ring.tp_shadow_iova);
    qca6390_bar0_remap_write32(dev, dev->dp.wbm_idle_ring.hp_reg_off,
                               dev->dp.wbm_idle_ring.hp * dev->dp.wbm_idle_ring.entry_words);

    ce_srng_hw_init_src(dev, dev->dp.sw2wbm_rel_ring.r0_base, dev->dp.sw2wbm_rel_ring.hp_reg_off,
                        105u, dev->dp.sw2wbm_rel_ring.ring.iova,
                        dev->dp.sw2wbm_rel_ring.nentries, dev->dp.sw2wbm_rel_ring.entry_words,
                        dev->dp.sw2wbm_rel_ring.tp_shadow_iova);

    ce_srng_hw_init_dst(dev, dev->dp.tx_comp_ring.r0_base, dev->dp.tx_comp_ring.hp_reg_off,
                        106u, dev->dp.tx_comp_ring.ring.iova,
                        dev->dp.tx_comp_ring.nentries, dev->dp.tx_comp_ring.entry_words,
                        dev->dp.tx_comp_ring.hp_shadow_iova);

    ce_srng_hw_init_src(dev, dev->dp.tx_ring.r0_base, dev->dp.tx_ring.hp_reg_off,
                        16u, dev->dp.tx_ring.ring.iova,
                        dev->dp.tx_ring.nentries, dev->dp.tx_ring.entry_words,
                        dev->dp.tx_ring.tp_shadow_iova);

    ce_srng_hw_init_src(dev, dev->dp.reo_cmd_ring.r0_base, dev->dp.reo_cmd_ring.hp_reg_off,
                        8u, dev->dp.reo_cmd_ring.ring.iova,
                        dev->dp.reo_cmd_ring.nentries, dev->dp.reo_cmd_ring.entry_words,
                        dev->dp.reo_cmd_ring.tp_shadow_iova);

    ce_srng_hw_init_dst(dev, dev->dp.rx_ring.r0_base, dev->dp.rx_ring.hp_reg_off,
                        0u, dev->dp.rx_ring.ring.iova,
                        dev->dp.rx_ring.nentries, dev->dp.rx_ring.entry_words,
                        dev->dp.rx_ring.hp_shadow_iova);

    ce_srng_hw_init_dst(dev, dev->dp.reo_status_ring.r0_base, dev->dp.reo_status_ring.hp_reg_off,
                        9u, dev->dp.reo_status_ring.ring.iova,
                        dev->dp.reo_status_ring.nentries, dev->dp.reo_status_ring.entry_words,
                        dev->dp.reo_status_ring.hp_shadow_iova);

    // Send HTT_H2T_MSG_TYPE_VERSION_REQ + HTT_H2T_MSG_TYPE_SRING_SETUP(RXDMA_BUF) over CE4 when HTT is connected.
    if (dev->htc.ready && dev->ce_htt_tx.ring.cpu && dev->htc.htt_eid != 0u) {
        (void)qca6390_htt_send_ver_req(dev);
        (void)qca6390_htt_send_sring_setup(dev, 1u, HTT_SW_TO_HW_RING, HTT_RXDMA_HOST_BUF_RING,
                                           dev->dp.rxdma_refill_ring.ring.iova,
                                           dev->dp.rxdma_refill_ring.nentries,
                                           dev->dp.rxdma_refill_ring.entry_words,
                                           dev->dp.rxdma_refill_ring.hp_shadow_iova,
                                           dev->dp.rxdma_refill_ring.tp_shadow_iova);
        dev->dp.htt_setup_sent = 1u;
    }

    dev->dp.initialized = 1;
    return QCA6390_OK;

fail:
    dp_free_all(dev);
    return QCA6390_ERR_NOMEM;
}

uint32_t qca6390_dp_tx_reclaim(struct qca6390_wifi *dev) {
    if (!dev || !dev->dp.initialized || !dev->dp.tx_comp_ring.ring.cpu) return 0u;
    struct qca6390_dp_ring *comp = &dev->dp.tx_comp_ring;
    uint32_t hw_hp_words = comp->tp * comp->entry_words;
    if (comp->hp_shadow_cpu) {
        dma_clean_inval((const void *)comp->hp_shadow_cpu, sizeof(uint32_t));
        hw_hp_words = *comp->hp_shadow_cpu;
    }
    uint32_t hw_hp_idx = (hw_hp_words / comp->entry_words) & (comp->nentries - 1u);
    if (hw_hp_idx == comp->tp) {
        uint32_t r2_hp = qca6390_bar0_remap_read32(dev, comp->hp_reg_off);
        if (r2_hp != 0xFFFFFFFFu) {
            hw_hp_idx = (r2_hp / comp->entry_words) & (comp->nentries - 1u);
        }
    }
    uint32_t reclaimed = 0u;
    while (comp->tp != hw_hp_idx) {
        comp->tp = (comp->tp + 1u) & (comp->nentries - 1u);
        if (dev->dp.tx_ring.tp != dev->dp.tx_ring.hp) {
            dev->dp.tx_ring.tp = (dev->dp.tx_ring.tp + 1u) & (dev->dp.tx_ring.nentries - 1u);
        }
        dev->dp.tx_completions++;
        reclaimed++;
    }
    if (reclaimed > 0u) {
        dma_wmb();
        qca6390_bar0_remap_write32(dev, comp->tp_reg_off, comp->tp * comp->entry_words);
    }
    return reclaimed;
}

int qca6390_dp_tx_submit(struct qca6390_wifi *dev, const uint8_t *eth_frame, size_t len, uint8_t vdev_id) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->dp.initialized || !eth_frame ||
        len < QCA6390_DP_FRAME_MIN || len > QCA6390_DP_FRAME_MAX) {
        return QCA6390_ERR_PARAM;
    }

    (void)qca6390_dp_tx_reclaim(dev);

    uint32_t slot = dev->dp.tx_ring.hp & (dev->dp.tx_ring.nentries - 1u);
    uint32_t next_hp = (slot + 1u) & (dev->dp.tx_ring.nentries - 1u);
    if (next_hp == dev->dp.tx_ring.tp) {
        dev->dp.tx_drops++;
        return QCA6390_ERR_NOMEM;
    }

    struct qca6390_dma_buf *buf = &dev->dp.tx_bufs[slot];
    dma_copy_to(buf->cpu, eth_frame, len);

    // Exact Linux 6.18.54 hal_tlv_hdr(4B) + hal_tcl_data_cmd(28B) = 32B (8 words, hal_tx.c:37-81).
    volatile struct qca6390_dp_tcl_desc *desc =
        &((volatile struct qca6390_dp_tcl_desc *)dev->dp.tx_ring.ring.cpu)[slot];
    uint32_t tcl_metadata = (1u << 1) | (((uint32_t)vdev_id & 0xFFu) << 2); // VALID_HTT | VDEV_ID
    desc->tlv_hdr = ((uint32_t)QCA6390_HAL_TCL_DATA_CMD_TAG << 1) | ((28u) << 10);
    desc->buf_addr_info.info0 = (uint32_t)(buf->iova & 0xFFFFFFFFu);
    desc->buf_addr_info.info1 = ((uint32_t)(buf->iova >> 32) & 0xFFu) |
                                ((uint32_t)QCA6390_HAL_RBM_SW0_BM << 8) |
                                (slot << 11);
    desc->info0 = ((uint32_t)QCA6390_DP_ENCAP_ETHERNET << 2) | // ENCAP_TYPE = 2 (ETHERNET)
                  (1u << 14) |                                  // ADDRX_EN
                  ((tcl_metadata & 0xFFFFu) << 16);             // CMD_NUM = tcl_metadata
    desc->info1 = (uint32_t)len & 0xFFFFu;                      // DATA_LEN
    desc->info2 = (1u << 21);                                   // TID_OVERWRITE, tid=0, lmac_id=0
    desc->info3 = 0u;
    desc->info4 = 0u;
    dma_clean_inval((const void *)desc, sizeof(*desc));

    dev->dp.tx_ring.hp = next_hp;
    dev->dp.tx_packets++;
    dma_wmb();
    qca6390_bar0_remap_write32(dev, dev->dp.tx_ring.hp_reg_off,
                               dev->dp.tx_ring.hp * dev->dp.tx_ring.entry_words);
    return QCA6390_OK;
}

int qca6390_dp_rx_poll(struct qca6390_wifi *dev, uint8_t *out_frame, size_t cap, size_t *out_len) {
    int rc = validate_dev(dev);
    if (rc != QCA6390_OK || !dev->dp.initialized || !out_frame || !out_len || cap == 0u) {
        return QCA6390_ERR_PARAM;
    }
    *out_len = 0u;

    struct qca6390_dp_ring *reo = &dev->dp.rx_ring;
    uint32_t hw_hp_words = reo->tp * reo->entry_words;
    if (reo->hp_shadow_cpu) {
        dma_clean_inval((const void *)reo->hp_shadow_cpu, sizeof(uint32_t));
        hw_hp_words = *reo->hp_shadow_cpu;
    }
    uint32_t hw_hp_idx = (hw_hp_words / reo->entry_words) & (reo->nentries - 1u);
    if (hw_hp_idx == reo->tp && !reo->hp_shadow_cpu) {
        uint32_t r2_hp = qca6390_bar0_remap_read32(dev, reo->hp_reg_off);
        if (r2_hp != 0xFFFFFFFFu) {
            hw_hp_idx = (r2_hp / reo->entry_words) & (reo->nentries - 1u);
        }
    }
    if (hw_hp_idx == reo->tp) {
        return QCA6390_ERR_TIMEOUT;
    }

    uint32_t slot = reo->tp & (reo->nentries - 1u);
    volatile struct qca6390_dp_reo_desc *desc =
        &((volatile struct qca6390_dp_reo_desc *)reo->ring.cpu)[slot];
    dma_clean_inval((const void *)desc, sizeof(*desc));

    uint32_t buf_id = (desc->buf_addr_info.info1 >> 11) & 0x1FFFFFu;
    uint32_t frame_len = (desc->rx_msdu_info0 >> 3) & 0x3FFFu; // HAL_RX_MSDU_PKT_LENGTH_GET

    struct qca6390_dma_buf *rx_buf = (buf_id < QCA6390_DP_RX_RING_SIZE)
                                         ? &dev->dp.rx_bufs[buf_id]
                                         : &dev->dp.rx_bufs[slot];
    uint32_t recycle_id = (buf_id < QCA6390_DP_RX_RING_SIZE) ? buf_id : slot;

    int ret = QCA6390_OK;
    if (frame_len < QCA6390_DP_FRAME_MIN || frame_len > QCA6390_DP_FRAME_MAX ||
        QCA6390_HAL_RX_DESC_SIZE + frame_len > QCA6390_DP_BUF_SIZE) {
        dev->dp.rx_drops++;
        ret = QCA6390_ERR_PROTO;
    } else if ((size_t)frame_len > cap) {
        dev->dp.rx_drops++;
        ret = QCA6390_ERR_NOMEM;
    } else {
        // Skip sizeof(struct hal_rx_desc_ipq8074) (384B) to copy the Ethernet II frame.
        dma_copy_from(out_frame, (const uint8_t *)rx_buf->cpu + QCA6390_HAL_RX_DESC_SIZE,
                      (size_t)frame_len);
        *out_len = (size_t)frame_len;
        dev->dp.rx_packets++;
    }

    // Advance REO2SW1 TP (scaled by entry_words=16) to 0x00A3B034.
    reo->tp = (slot + 1u) & (reo->nentries - 1u);
    dma_wmb();
    qca6390_bar0_remap_write32(dev, reo->tp_reg_off, reo->tp * reo->entry_words);

    // Repost consumed RX buffer to RXDMA_BUF refill ring (8B ath11k_buffer_addr).
    dma_clean_inval(rx_buf->cpu, QCA6390_DP_BUF_SIZE);
    struct qca6390_dp_ring *refill = &dev->dp.rxdma_refill_ring;
    uint32_t rslot = refill->hp & (refill->nentries - 1u);
    volatile struct qca6390_buffer_addr *rdesc =
        &((volatile struct qca6390_buffer_addr *)refill->ring.cpu)[rslot];
    rdesc->info0 = (uint32_t)(rx_buf->iova & 0xFFFFFFFFu);
    rdesc->info1 = ((uint32_t)(rx_buf->iova >> 32) & 0xFFu) |
                   ((uint32_t)QCA6390_HAL_RBM_SW1_BM << 8) |
                   (recycle_id << 11);
    dma_clean_inval((const void *)rdesc, sizeof(*rdesc));
    refill->hp = (rslot + 1u) & (refill->nentries - 1u);
    if (refill->hp_shadow_cpu) {
        *refill->hp_shadow_cpu = refill->hp * refill->entry_words;
        dma_clean_inval((const void *)refill->hp_shadow_cpu, 64u);
    }
    return ret;
}

int qca6390_dp_dispatch_rx(struct qca6390_wifi *dev, const uint8_t *eth_frame, size_t len,
                           struct qca6390_wpa2_ctx *wpa2) {
    if (!dev || !eth_frame || len < QCA6390_DP_FRAME_MIN || len > QCA6390_DP_FRAME_MAX) {
        return QCA6390_ERR_PARAM;
    }

    uint16_t ethertype = get_be16(eth_frame + 12u);
    if (ethertype != QCA6390_ETH_P_EAPOL) {
        return 1; // Normal 802.3 frame -> hand off to en0 (ifnet_input)
    }

    if (!wpa2) return QCA6390_ERR_PARAM;

    uint8_t prev_installed = wpa2->ptk_installed;
    uint8_t prev_gtk = wpa2->gtk_installed;
    uint8_t reply_frame[14u + 256u];
    size_t reply_len = 0u;
    int rc = qca6390_wpa2_handle_eapol_rx(wpa2, eth_frame + 14u, len - 14u,
                                          reply_frame + 14u, 256u, &reply_len);
    if (rc != QCA6390_OK) return rc;

    if (reply_len > 0u) {
        memcpy(reply_frame + 0u, eth_frame + 6u, 6u); // DA = AP SA
        memcpy(reply_frame + 6u, wpa2->spa, 6u);      // SA = STA MAC
        put_be16(reply_frame + 12u, QCA6390_ETH_P_EAPOL);
        rc = qca6390_dp_tx_submit(dev, reply_frame, 14u + reply_len, 0u);
        if (rc != QCA6390_OK) return rc;
    }

    // On 0->1 PTK installation transition (EAPOL M3 verified), install CCMP-128 PTK (and GTK if unwrapped) via WMI.
    if (prev_installed == 0u && wpa2->ptk_installed == 1u &&
        dev->htc.ready && dev->ce_wmi_tx.ring.cpu) {
        uint8_t wmi_cmd[256];
        size_t wmi_len = 0u;
        int enc_rc = (dev->ce_wmi_tx.entry_words != 0u)
            ? qca6390_wmi_tlv_encode_install_key(wmi_cmd, sizeof(wmi_cmd), &wmi_len,
                                                 0u, wpa2->aa, 0u,
                                                 QCA6390_WMI_CIPHER_CCMP_128,
                                                 wpa2->ptk + 32u, 16u)
            : qca6390_wmi_encode_install_key(wmi_cmd, sizeof(wmi_cmd), &wmi_len,
                                             0u, wpa2->aa, 0u,
                                             QCA6390_WMI_CIPHER_CCMP_128,
                                             wpa2->ptk + 32u, 16u);
        if (enc_rc == QCA6390_OK) {
            (void)qca6390_htc_send_wmi(dev, wmi_cmd, wmi_len);
        }
        if (prev_gtk == 0u && wpa2->gtk_installed == 1u) {
            wmi_len = 0u;
            enc_rc = (dev->ce_wmi_tx.entry_words != 0u)
                ? qca6390_wmi_tlv_encode_install_key(wmi_cmd, sizeof(wmi_cmd), &wmi_len,
                                                     0u, wpa2->aa,
                                                     (wpa2->gtk_idx != 0u) ? wpa2->gtk_idx : 1u,
                                                     QCA6390_WMI_CIPHER_CCMP_128,
                                                     wpa2->gtk, 16u)
                : qca6390_wmi_encode_install_key(wmi_cmd, sizeof(wmi_cmd), &wmi_len,
                                                 0u, wpa2->aa,
                                                 (wpa2->gtk_idx != 0u) ? wpa2->gtk_idx : 1u,
                                                 QCA6390_WMI_CIPHER_CCMP_128,
                                                 wpa2->gtk, 16u);
            if (enc_rc == QCA6390_OK) {
                (void)qca6390_htc_send_wmi(dev, wmi_cmd, wmi_len);
            }
        }
    }

    return QCA6390_OK;
}
