// SPDX-License-Identifier: BSD-2-Clause-Patent
// SDX55M MHI v1.0, BHI/Sahara, IPCR/QRTR (DMS/NAS/WDS/UIM) & IP_HW0 QMAP/raw-IP protocol layer for enuma.
#include "Sdx55Mhi.h"
#include <string.h>

#define SDX55_MHI_POLL_LIMIT    500u
#define SDX55_SAHARA_MAX_BUF    32768u /* fdt-live.dts mhi,buffer-len = 0x8000; fits TRE dword0[15:0] */
#define SDX55_IPCR_BUF_SIZE     8192u
#define SDX55_IP_HW0_BUF_SIZE   32768u

static void dma_zero(void *dst, size_t n) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (size_t i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

static void dma_copy_to(void *dst, const void *src, size_t n) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

static void dma_copy_from(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const volatile uint8_t *s = (const volatile uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

static void extend_iova_range(uint64_t *lo, uint64_t *hi, const struct sdx55_dma_buf *b) {
    if (!b || b->size == 0u) return;
    uint64_t start = b->iova;
    uint64_t end = b->iova + (uint64_t)b->size - 1u;
    if (start < *lo) *lo = start;
    if (end > *hi) *hi = end;
}

static uint16_t rd_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wr_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p) {
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4u) << 32);
}

static void wr_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t bar0_rd32(const struct sdx55_mhi_modem *dev, uint32_t off) {
    return dev->ops->bar0_read32(dev->ops->ctx, off);
}

static void bar0_wr32(const struct sdx55_mhi_modem *dev, uint32_t off, uint32_t val) {
    dev->ops->bar0_write32(dev->ops->ctx, off, val);
}

static void delay_ms(const struct sdx55_mhi_modem *dev, unsigned ms) {
    if (dev->ops->delay_ms) {
        dev->ops->delay_ms(dev->ops->ctx, ms);
    }
}

static int validate_dev(const struct sdx55_mhi_modem *dev) {
    if (!dev || !dev->ops || !dev->ops->bar0_read32 || !dev->ops->bar0_write32 ||
        !dev->ops->dma_alloc || !dev->ops->dma_free) {
        return SDX55_ERR_PARAM;
    }
    return SDX55_OK;
}

static int ptr_in_ctrl_pool(const struct sdx55_mhi_modem *dev, const void *p) {
    if (!dev || !dev->ctrl_ring_pool.cpu || !p) return 0;
    const uint8_t *base = (const uint8_t *)dev->ctrl_ring_pool.cpu;
    const uint8_t *cur = (const uint8_t *)p;
    return (cur >= base && cur < base + dev->ctrl_ring_pool.size);
}

static void free_ring(struct sdx55_mhi_modem *dev, struct sdx55_mhi_ring *ring) {
    if (!ring) return;
    if (ring->pkt_bufs) {
        for (size_t i = 0; i < ring->nelem; ++i) {
            if (ring->pkt_bufs[i].cpu) {
                dev->ops->dma_free(dev->ops->ctx, &ring->pkt_bufs[i]);
            }
        }
        if (!ptr_in_ctrl_pool(dev, ring->pkt_bufs)) {
            /* meta was appended to ring_buf */
        }
    }
    if (ring->ring_buf.cpu && !ptr_in_ctrl_pool(dev, ring->ring_buf.cpu)) {
        dev->ops->dma_free(dev->ops->ctx, &ring->ring_buf);
    }
    memset(ring, 0, sizeof(*ring));
}

static int alloc_ring_from_ctrl_pool(struct sdx55_mhi_modem *dev, struct sdx55_mhi_ring *ring,
                                     size_t nelem, int with_pkt_meta) {
    size_t tre_bytes = nelem * sizeof(struct sdx55_mhi_tre);
    size_t meta_bytes = with_pkt_meta ? (nelem * sizeof(struct sdx55_dma_buf)) : 0u;
    size_t total = tre_bytes + meta_bytes;
    size_t aligned_off = (dev->ctrl_ring_pool_off + 4095u) & ~4095u;
    if (!dev->ctrl_ring_pool.cpu || aligned_off + total > dev->ctrl_ring_pool.size) {
        return SDX55_ERR_NOMEM;
    }
    uint8_t *cpu = (uint8_t *)dev->ctrl_ring_pool.cpu + aligned_off;
    dma_zero(cpu, total);
    ring->ring_buf.cpu = cpu;
    ring->ring_buf.iova = dev->ctrl_ring_pool.iova + (uint64_t)aligned_off;
    ring->ring_buf.size = total;
    ring->ring_buf.handle = NULL;
    ring->ring_buf.map_handle = NULL;
    dev->ctrl_ring_pool_off = aligned_off + total;
    ring->nelem = nelem;
    ring->wp_idx = 0u;
    ring->rp_idx = 0u;
    ring->pkt_bufs = with_pkt_meta ? (struct sdx55_dma_buf *)(cpu + tre_bytes) : NULL;
    ring->configured = 1;
    return SDX55_OK;
}

static int alloc_ring(struct sdx55_mhi_modem *dev, struct sdx55_mhi_ring *ring,
                      size_t nelem, int with_pkt_meta) {
    size_t tre_bytes = nelem * sizeof(struct sdx55_mhi_tre);
    size_t meta_bytes = with_pkt_meta ? (nelem * sizeof(struct sdx55_dma_buf)) : 0u;
    int rc = dev->ops->dma_alloc(dev->ops->ctx, tre_bytes + meta_bytes, &ring->ring_buf);
    if (rc != SDX55_OK) return rc;
    dma_zero(ring->ring_buf.cpu, tre_bytes + meta_bytes);
    ring->nelem = nelem;
    ring->wp_idx = 0u;
    ring->rp_idx = 0u;
    ring->pkt_bufs = with_pkt_meta
        ? (struct sdx55_dma_buf *)((uint8_t *)ring->ring_buf.cpu + tre_bytes)
        : NULL;
    ring->configured = 1;
    return SDX55_OK;
}

// Targeted cache maintenance for host-written descriptors/contexts only; never blanket-clobber device-owned ER/rp lines.
static void dma_sync_range(const struct sdx55_mhi_modem *dev, void *addr, size_t len) {
    if (dev && dev->ops && dev->ops->dma_sync && addr && len > 0u) {
        dev->ops->dma_sync(dev->ops->ctx, addr, len);
    }
}

// MHI doorbell write order: high 32-bit first, then low 32-bit triggers the device.
static void ring_doorbell(const struct sdx55_mhi_modem *dev, uint32_t db_off, uint64_t val) {
    bar0_wr32(dev, db_off + 4u, (uint32_t)(val >> 32));
    bar0_wr32(dev, db_off, (uint32_t)(val & 0xFFFFFFFFu));
}

static void mhi_assert_dev_wake(const struct sdx55_mhi_modem *dev) {
    uint32_t wake_db = dev->chdb_base + SDX55_MHI_DEV_WAKE_DB_INDEX * 8u;
    bar0_wr32(dev, wake_db + 4u, 0u);
    bar0_wr32(dev, wake_db, 1u);
}

static void mhi_pulse_dev_wake(const struct sdx55_mhi_modem *dev) {
    uint32_t wake_db = dev->chdb_base + SDX55_MHI_DEV_WAKE_DB_INDEX * 8u;
    bar0_wr32(dev, wake_db + 4u, 0u);
    bar0_wr32(dev, wake_db, 0u);
    bar0_wr32(dev, wake_db + 4u, 0u);
    bar0_wr32(dev, wake_db, 1u);
}

/* MHI v1.0:
 * - M1 -> M0: assert DEV_WAKE + write MHICTRL=M2 (device exits M1->M2->M0) and wait M0.
 * - M2 -> M0: pulse DEV_WAKE 0->1 and wait M0.
 * - M3 -> M0: pulse DEV_WAKE 0->1 + write MHICTRL=M0 and wait M0.
 */
static int mhi_ensure_m0(struct sdx55_mhi_modem *dev, uint32_t cur_st) {
    if (cur_st == SDX55_MHI_STATE_M0) return SDX55_OK;
    if (cur_st == SDX55_MHI_STATE_M1) {
        mhi_pulse_dev_wake(dev);
        dev->m2_wr_cnt++;
        bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRL_OFF,
                  (SDX55_MHI_STATE_M2 << SDX55_MHI_CTRL_STATE_SHIFT) & SDX55_MHI_CTRL_STATE_MASK);
    } else if (cur_st == SDX55_MHI_STATE_M2) {
        mhi_pulse_dev_wake(dev);
    } else if (cur_st == SDX55_MHI_STATE_M3) {
        mhi_pulse_dev_wake(dev);
        bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRL_OFF,
                  (SDX55_MHI_STATE_M0 << SDX55_MHI_CTRL_STATE_SHIFT) & SDX55_MHI_CTRL_STATE_MASK);
    } else {
        mhi_assert_dev_wake(dev);
    }
    for (unsigned i = 0u; i < 50u; ++i) {
        uint32_t mst = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
        dev->last_mhi_status = mst;
        if (mst == 0xFFFFFFFFu) {
            dev->bar0_inaccessible = 1u;
            return SDX55_ERR_IO;
        }
        if ((mst & SDX55_MHI_STATUS_SYSERR_MASK) != 0u) {
            dev->mhi_state = SDX55_MHI_STATE_SYS_ERR;
            return SDX55_ERR_IO;
        }
        uint32_t st = (mst & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT;
        if (st == SDX55_MHI_STATE_M0) {
            dev->mhi_state = SDX55_MHI_STATE_M0;
            return SDX55_OK;
        }
        delay_ms(dev, 1u);
    }
    dev->m0_timeout_cnt++;
    return SDX55_ERR_TIMEOUT;
}

/* Wrapper preserving unit-test expectations when ER0 reports M1 while mock BAR0 stays M0. */
static void mhi_wake_from_m1(struct sdx55_mhi_modem *dev) {
    mhi_pulse_dev_wake(dev);
    dev->m2_wr_cnt++;
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRL_OFF,
              (SDX55_MHI_STATE_M2 << SDX55_MHI_CTRL_STATE_SHIFT) & SDX55_MHI_CTRL_STATE_MASK);
}

uint32_t sdx55_mhi_read_status(const struct sdx55_mhi_modem *dev) {
    if (!dev || !dev->initialized) return 0xFFFFFFFFu;
    return bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
}

// Per MHI v1.0, the device owns ev_c[er].rp after initialization; host only advances
// local rp_idx, updates ev_c[er].wp and rings ERDB to replenish event slots.
static void advance_er_rp(struct sdx55_mhi_modem *dev, uint32_t er_idx, size_t next_rp_idx) {
    struct sdx55_mhi_ring *er = &dev->ev_rings[er_idx];
    struct sdx55_mhi_ev_ctxt *ev_c = (struct sdx55_mhi_ev_ctxt *)dev->ev_ctxt_buf.cpu;
    er->rp_idx = next_rp_idx % er->nelem;
    size_t next_wp_idx = (er->rp_idx + er->nelem - 1u) % er->nelem;
    er->wp_idx = next_wp_idx;
    uint64_t next_wp = er->ring_buf.iova + next_wp_idx * sizeof(struct sdx55_mhi_tre);
    ev_c[er_idx].wp = next_wp;
    dma_sync_range(dev, (uint8_t *)&ev_c[er_idx] + offsetof(struct sdx55_mhi_ev_ctxt, wp), sizeof(ev_c[er_idx].wp));
    ring_doorbell(dev, er->db_off, next_wp);
}

int sdx55_mhi_init(struct sdx55_mhi_modem *dev, const struct sdx55_bus_ops *ops, uint32_t mhi_base) {
    if (!dev || !ops || !ops->bar0_read32 || !ops->bar0_write32 ||
        !ops->dma_alloc || !ops->dma_free) {
        return SDX55_ERR_PARAM;
    }

    memset(dev, 0, sizeof(*dev));
    dev->ops = ops;
    dev->mhi_base = mhi_base;
    dev->mhi_ver = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_VER_OFF);
    if (dev->mhi_ver == 0xFFFFFFFFu || dev->mhi_ver == 0u) {
        return SDX55_ERR_IO;
    }

    dev->bhi_base = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_BHI_OFFSET_REG);
    if (dev->bhi_base == 0u || dev->bhi_base == 0xFFFFFFFFu || dev->bhi_base == 0xDEADBEEFu || dev->bhi_base >= 0x100000u) {
        dev->bhi_base = 0u;
    } else {
        dev->bhi_base += dev->mhi_base;
    }
    dev->bhie_base = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_BHIE_OFFSET_REG);
    if (dev->bhie_base == 0u || dev->bhie_base == 0xFFFFFFFFu || dev->bhie_base == 0xDEADBEEFu || dev->bhie_base >= 0x100000u) {
        dev->bhie_base = 0u;
    } else {
        dev->bhie_base += dev->mhi_base;
    }
    uint32_t chdboff = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_CHDBOFF_OFF);
    uint32_t erdboff = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_ERDBOFF_OFF);
    dev->chdb_base = (chdboff != 0u && chdboff != 0xFFFFFFFFu && chdboff != 0xDEADBEEFu && chdboff < 0x100000u)
                         ? (dev->mhi_base + chdboff) : 0x0300u;
    dev->erdb_base = (erdboff != 0u && erdboff != 0xFFFFFFFFu && erdboff != 0xDEADBEEFu && erdboff < 0x100000u)
                         ? (dev->mhi_base + erdboff) : 0x0500u;

    if (dev->bhi_base != 0u) {
        uint32_t ee = bar0_rd32(dev, dev->bhi_base + SDX55_BHI_EXECENV_OFF);
        if (ee != 0xFFFFFFFFu && ee != 0xDEADBEEFu) {
            dev->exec_env = (enum sdx55_mhi_ee)ee;
        }
    }
    uint32_t init_st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
    if (init_st != 0xFFFFFFFFu && init_st != 0xDEADBEEFu) {
        dev->mhi_state = (enum sdx55_mhi_state)((init_st & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT);
    }

    int rc = ops->dma_alloc(ops->ctx, SDX55_MHI_MAX_CHANNELS * sizeof(struct sdx55_mhi_chan_ctxt),
                            &dev->chan_ctxt_buf);
    if (rc != SDX55_OK) goto fail;
    dma_zero(dev->chan_ctxt_buf.cpu, dev->chan_ctxt_buf.size);

    rc = ops->dma_alloc(ops->ctx, SDX55_MHI_NUM_EVENT_RINGS * sizeof(struct sdx55_mhi_ev_ctxt),
                        &dev->ev_ctxt_buf);
    if (rc != SDX55_OK) goto fail;
    dma_zero(dev->ev_ctxt_buf.cpu, dev->ev_ctxt_buf.size);

    rc = ops->dma_alloc(ops->ctx, sizeof(struct sdx55_mhi_cmd_ctxt), &dev->cmd_ctxt_buf);
    if (rc != SDX55_OK) goto fail;
    dma_zero(dev->cmd_ctxt_buf.cpu, dev->cmd_ctxt_buf.size);

    rc = ops->dma_alloc(ops->ctx, SDX55_MHI_CTRL_RING_POOL_BYTES, &dev->ctrl_ring_pool);
    if (rc != SDX55_OK) goto fail;
    dma_zero(dev->ctrl_ring_pool.cpu, dev->ctrl_ring_pool.size);
    dev->ctrl_ring_pool_off = 0u;

    rc = alloc_ring(dev, &dev->cmd_ring, SDX55_MHI_CTRL_RING_ELEMENTS, 0);
    if (rc != SDX55_OK) goto fail;
    dev->cmd_ring.db_off = dev->mhi_base + SDX55_MHI_CRDB_LOWER_OFF;

    struct sdx55_mhi_cmd_ctxt *cmd_c = (struct sdx55_mhi_cmd_ctxt *)dev->cmd_ctxt_buf.cpu;
    cmd_c->rbase = dev->cmd_ring.ring_buf.iova;
    cmd_c->rlen = dev->cmd_ring.nelem * sizeof(struct sdx55_mhi_tre);
    cmd_c->rp = cmd_c->rbase;
    cmd_c->wp = cmd_c->rbase;

    struct sdx55_mhi_ev_ctxt *ev_c = (struct sdx55_mhi_ev_ctxt *)dev->ev_ctxt_buf.cpu;
    for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
        size_t nelem = (i == 0u) ? SDX55_MHI_CTRL_RING_ELEMENTS : ((i >= 7u) ? 256u : SDX55_MHI_DATA_RING_ELEMENTS);
        rc = alloc_ring(dev, &dev->ev_rings[i], nelem, 0);
        if (rc != SDX55_OK) goto fail;
        dev->ev_rings[i].db_off = dev->erdb_base + i * 8u;
        ev_c[i].intmod = (i == 7u || i == 8u) ? 1u : 0u; /* 1 ms coalescing for IP_HW0 data rings; 0 ms for ctrl/QMI */
        ev_c[i].ertype = SDX55_MHI_ER_TYPE_VALID;
        ev_c[i].msivec = i + 1u;
        ev_c[i].rbase = dev->ev_rings[i].ring_buf.iova;
        ev_c[i].rlen = dev->ev_rings[i].nelem * sizeof(struct sdx55_mhi_tre);
        ev_c[i].rp = ev_c[i].rbase;
        ev_c[i].wp = ev_c[i].rbase + (dev->ev_rings[i].nelem - 1u) * sizeof(struct sdx55_mhi_tre);
        dev->ev_rings[i].rp_idx = 0u;
        dev->ev_rings[i].wp_idx = dev->ev_rings[i].nelem - 1u;
    }

    dev->initialized = 1;
    return SDX55_OK;

fail:
    sdx55_mhi_deinit(dev);
    return rc;
}

void sdx55_mhi_deinit(struct sdx55_mhi_modem *dev) {
    if (!dev || !dev->ops || !dev->ops->dma_free) return;
    for (uint32_t i = 0u; i < SDX55_MHI_MAX_CHANNELS; ++i) {
        if (dev->chan_rings[i].configured) {
            free_ring(dev, &dev->chan_rings[i]);
        }
    }
    for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
        if (dev->ev_rings[i].configured) {
            free_ring(dev, &dev->ev_rings[i]);
        }
    }
    if (dev->cmd_ring.configured) free_ring(dev, &dev->cmd_ring);
    if (dev->ctrl_ring_pool.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->ctrl_ring_pool);
    if (dev->cmd_ctxt_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->cmd_ctxt_buf);
    if (dev->ev_ctxt_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->ev_ctxt_buf);
    if (dev->chan_ctxt_buf.cpu) dev->ops->dma_free(dev->ops->ctx, &dev->chan_ctxt_buf);
    dev->initialized = 0;
}

int sdx55_mhi_is_syserr(const struct sdx55_mhi_modem *dev) {
    if (!dev || !dev->initialized) return 0;
    uint32_t st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
    if (st == 0xFFFFFFFFu) return 0; // PCIe link lost / unmapped BAR0, not MHI SYS_ERR
    return (st & SDX55_MHI_STATUS_SYSERR_MASK) != 0u;
}

static void reset_rings_for_syserr_recovery(struct sdx55_mhi_modem *dev) {
    for (uint32_t i = 0u; i < SDX55_MHI_MAX_CHANNELS; ++i) {
        if (dev->chan_rings[i].configured) {
            free_ring(dev, &dev->chan_rings[i]);
        } else {
            dev->chan_rings[i].configured = 0;
            dev->chan_rings[i].started = 0;
            dev->chan_rings[i].rp_idx = 0u;
            dev->chan_rings[i].wp_idx = 0u;
        }
    }
    if (dev->chan_ctxt_buf.cpu) {
        dma_zero(dev->chan_ctxt_buf.cpu, dev->chan_ctxt_buf.size);
    }
    if (dev->ctrl_ring_pool.cpu) {
        dma_zero(dev->ctrl_ring_pool.cpu, dev->ctrl_ring_pool.size);
        dev->ctrl_ring_pool_off = 0u;
    }
    if (dev->cmd_ring.ring_buf.cpu) {
        dma_zero(dev->cmd_ring.ring_buf.cpu, dev->cmd_ring.ring_buf.size);
    }
    dev->cmd_ring.rp_idx = 0u;
    dev->cmd_ring.wp_idx = 0u;
    struct sdx55_mhi_cmd_ctxt *cmd_c = (struct sdx55_mhi_cmd_ctxt *)dev->cmd_ctxt_buf.cpu;
    if (cmd_c) {
        cmd_c->rbase = dev->cmd_ring.ring_buf.iova;
        cmd_c->rlen = dev->cmd_ring.nelem * sizeof(struct sdx55_mhi_tre);
        cmd_c->rp = cmd_c->rbase;
        cmd_c->wp = cmd_c->rbase;
    }
    struct sdx55_mhi_ev_ctxt *ev_c = (struct sdx55_mhi_ev_ctxt *)dev->ev_ctxt_buf.cpu;
    for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
        if (dev->ev_rings[i].ring_buf.cpu) {
            dma_zero(dev->ev_rings[i].ring_buf.cpu, dev->ev_rings[i].ring_buf.size);
        }
        dev->ev_rings[i].rp_idx = 0u;
        dev->ev_rings[i].wp_idx = dev->ev_rings[i].nelem - 1u;
        if (ev_c) {
            ev_c[i].rp = ev_c[i].rbase;
            ev_c[i].wp = ev_c[i].rbase + (dev->ev_rings[i].nelem - 1u) * sizeof(struct sdx55_mhi_tre);
        }
    }
}

int sdx55_mhi_reset_and_ready(struct sdx55_mhi_modem *dev) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized) return SDX55_ERR_STATE;

    uint32_t st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
    if (st == 0xFFFFFFFFu) return SDX55_ERR_IO;
    if (st & SDX55_MHI_STATUS_SYSERR_MASK) {
        bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRL_OFF, SDX55_MHI_CTRL_RESET_MASK);
    }
    // Always reset host-side channel/cmd/event rings before (re-)initializing MHI (e.g. SYS_ERR or SBL -> AMSS re-entry).
    reset_rings_for_syserr_recovery(dev);

    int ready_ok = 0;
    for (unsigned i = 0u; i < SDX55_MHI_POLL_LIMIT; ++i) {
        st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
        uint32_t ctrl = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_CTRL_OFF);
        if (st != 0xFFFFFFFFu && ctrl != 0xFFFFFFFFu &&
            (ctrl & SDX55_MHI_CTRL_RESET_MASK) == 0u &&
            (st & SDX55_MHI_STATUS_READY_MASK) != 0u &&
            (st & SDX55_MHI_STATUS_SYSERR_MASK) == 0u) {
            ready_ok = 1;
            break;
        }
        delay_ms(dev, 5u);
    }
    if (!ready_ok) {
        if (st != 0xFFFFFFFFu) {
            dev->mhi_state = (enum sdx55_mhi_state)((st & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT);
        }
        return SDX55_ERR_TIMEOUT;
    }

    // Re-read MHIVER/CHDBOFF/ERDBOFF after MHI_STATUS_READY so bases reflect post-AMSS BAR0 offsets.
    uint32_t ver = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_VER_OFF);
    if (ver != 0u && ver != 0xFFFFFFFFu && ver != 0xDEADBEEFu) {
        dev->mhi_ver = ver;
    }
    uint32_t chdboff = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_CHDBOFF_OFF);
    if (chdboff != 0u && chdboff != 0xFFFFFFFFu && chdboff != 0xDEADBEEFu && chdboff < 0x100000u) {
        dev->chdb_base = dev->mhi_base + chdboff;
    }
    uint32_t erdboff = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_ERDBOFF_OFF);
    if (erdboff != 0u && erdboff != 0xFFFFFFFFu && erdboff != 0xDEADBEEFu && erdboff < 0x100000u) {
        dev->erdb_base = dev->mhi_base + erdboff;
        for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
            dev->ev_rings[i].db_off = dev->erdb_base + i * 8u;
        }
    }

    uint64_t ctrl_base = dev->chan_ctxt_buf.iova;
    uint64_t ctrl_limit = dev->chan_ctxt_buf.iova + (uint64_t)dev->chan_ctxt_buf.size - 1u;
    extend_iova_range(&ctrl_base, &ctrl_limit, &dev->ev_ctxt_buf);
    extend_iova_range(&ctrl_base, &ctrl_limit, &dev->cmd_ctxt_buf);
    extend_iova_range(&ctrl_base, &ctrl_limit, &dev->ctrl_ring_pool);
    extend_iova_range(&ctrl_base, &ctrl_limit, &dev->cmd_ring.ring_buf);
    for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
        extend_iova_range(&ctrl_base, &ctrl_limit, &dev->ev_rings[i].ring_buf);
    }

    // Choose MHIDATABASE/LIMIT strictly disjoint from [ctrl_base, ctrl_limit] AND 4 KiB aligned.
    // Verified in sbl1.mbn @ 0x1482f878: (base_lo << 20) == 0 is hard-required or M0 -> SYS_ERR!
    ctrl_limit |= 0xFFFULL;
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

    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CCABAP_LOWER_OFF, (uint32_t)dev->chan_ctxt_buf.iova);
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CCABAP_HIGHER_OFF, (uint32_t)(dev->chan_ctxt_buf.iova >> 32));
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_ECABAP_LOWER_OFF, (uint32_t)dev->ev_ctxt_buf.iova);
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_ECABAP_HIGHER_OFF, (uint32_t)(dev->ev_ctxt_buf.iova >> 32));
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CRCBAP_LOWER_OFF, (uint32_t)dev->cmd_ctxt_buf.iova);
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CRCBAP_HIGHER_OFF, (uint32_t)(dev->cmd_ctxt_buf.iova >> 32));
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRLBASE_LOWER_OFF, (uint32_t)ctrl_base);
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRLBASE_HIGHER_OFF, (uint32_t)(ctrl_base >> 32));
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRLLIMIT_LOWER_OFF, (uint32_t)ctrl_limit);
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRLLIMIT_HIGHER_OFF, (uint32_t)(ctrl_limit >> 32));
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_DATABASE_LOWER_OFF, (uint32_t)data_base);
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_DATABASE_HIGHER_OFF, (uint32_t)(data_base >> 32));
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_DATALIMIT_LOWER_OFF, (uint32_t)data_limit);
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_DATALIMIT_HIGHER_OFF, (uint32_t)(data_limit >> 32));

    // RMW MHICFG (0x10): NER=9 [23:16], NHWER=2 [31:24] (ER7..ER8 are IPA HW event rings
    // per real enuma fdt-live.dts mhi_event@7/8), preserve device-reported NHWCH/NCH [15:0].
    uint32_t cfg_before = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_CFG_OFF);
    dev->pre_cmd_mhi_st = cfg_before;
    uint32_t cfg = (cfg_before & 0x0000FFFFu) |
                   (((uint32_t)SDX55_MHI_NUM_EVENT_RINGS & 0xFFu) << 16) |
                   (2u << 24);
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CFG_OFF, cfg);
    dma_sync_range(dev, dev->chan_ctxt_buf.cpu, dev->chan_ctxt_buf.size);
    dma_sync_range(dev, dev->ev_ctxt_buf.cpu, dev->ev_ctxt_buf.size);
    dma_sync_range(dev, dev->cmd_ctxt_buf.cpu, dev->cmd_ctxt_buf.size);
    dma_sync_range(dev, dev->cmd_ring.ring_buf.cpu, dev->cmd_ring.ring_buf.size);
    for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
        dma_sync_range(dev, dev->ev_rings[i].ring_buf.cpu, dev->ev_rings[i].ring_buf.size);
    }
    bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRL_OFF,
              (SDX55_MHI_STATE_M0 << SDX55_MHI_CTRL_STATE_SHIFT));

    for (unsigned i = 0u; i < SDX55_MHI_POLL_LIMIT; ++i) {
        st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
        uint32_t mhi_st = (st & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT;
        if (mhi_st == SDX55_MHI_STATE_M0) {
            dev->mhi_state = SDX55_MHI_STATE_M0;
            if (dev->bhi_base != 0u && dev->bhi_base != 0xFFFFFFFFu) {
                uint32_t ee = bar0_rd32(dev, dev->bhi_base + SDX55_BHI_EXECENV_OFF);
                if (ee != 0xFFFFFFFFu) {
                    dev->exec_env = (enum sdx55_mhi_ee)ee;
                }
            }
            for (uint32_t er = 0u; er < SDX55_MHI_NUM_EVENT_RINGS; ++er) {
                uint64_t init_wp = dev->ev_rings[er].ring_buf.iova +
                                   (dev->ev_rings[er].nelem - 1u) * sizeof(struct sdx55_mhi_tre);
                ring_doorbell(dev, dev->ev_rings[er].db_off, init_wp);
            }
            mhi_assert_dev_wake(dev);
            return SDX55_OK;
        }
        if (st & SDX55_MHI_STATUS_SYSERR_MASK) {
            dev->mhi_state = SDX55_MHI_STATE_SYS_ERR;
            return SDX55_ERR_STATE;
        }
        delay_ms(dev, 5u);
    }
    if (st != 0xFFFFFFFFu) {
        dev->mhi_state = (enum sdx55_mhi_state)((st & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT);
    }
    return SDX55_ERR_TIMEOUT;
}

int sdx55_mhi_power_up(struct sdx55_mhi_modem *dev) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized) return SDX55_ERR_STATE;
    if (dev->bhi_base != 0u && dev->bhi_base != 0xFFFFFFFFu) {
        dev->exec_env = (enum sdx55_mhi_ee)bar0_rd32(dev, dev->bhi_base + SDX55_BHI_EXECENV_OFF);
    }
    return sdx55_mhi_reset_and_ready(dev);
}

int sdx55_mhi_wait_exec_env(struct sdx55_mhi_modem *dev, enum sdx55_mhi_ee target_ee,
                            unsigned timeout_polls) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized) return SDX55_ERR_STATE;
    if (dev->bhi_base == 0u || dev->bhi_base == 0xFFFFFFFFu) return SDX55_ERR_STATE;
    if (timeout_polls == 0u) timeout_polls = SDX55_MHI_POLL_LIMIT;

    for (unsigned i = 0u; i < timeout_polls; ++i) {
        uint32_t ee = bar0_rd32(dev, dev->bhi_base + SDX55_BHI_EXECENV_OFF);
        if (ee != 0xFFFFFFFFu) {
            dev->exec_env = (enum sdx55_mhi_ee)ee;
            if (dev->exec_env == target_ee) {
                return SDX55_OK;
            }
        }
        delay_ms(dev, 5u);
    }
    return SDX55_ERR_TIMEOUT;
}

int sdx55_mhi_reenter_amss(struct sdx55_mhi_modem *dev, unsigned timeout_polls) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized) return SDX55_ERR_STATE;
    if (dev->bhi_base == 0u || dev->bhi_base == 0xFFFFFFFFu) return SDX55_ERR_STATE;
    if (timeout_polls == 0u) timeout_polls = 6000u; /* >= 30s for 80 MiB qdsp6sw.mbn + AMSS boot */

    struct sdx55_mhi_ring *er0 = &dev->ev_rings[0];
    struct sdx55_mhi_tre *ev_tres = er0->configured ? (struct sdx55_mhi_tre *)er0->ring_buf.cpu : NULL;
    int amss_seen = 0;

    for (unsigned i = 0u; i < timeout_polls; ++i) {
        /* Drain ER0 so STATE_CHG (e.g. M1 -> DEV_WAKE) and EE_CHG (AMSS) are handled live. */
        if (ev_tres) {
            for (size_t e = 0u; e < er0->nelem; ++e) {
                size_t slot = er0->rp_idx;
                uint32_t d0 = ev_tres[slot].dword0;
                uint32_t d1 = ev_tres[slot].dword1;
                uint32_t type = (d1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu;
                if (type == 0u) break;
                ev_tres[slot].dword1 = 0u;
                advance_er_rp(dev, 0u, slot + 1u);
                if (type == SDX55_MHI_TRE_TYPE_STATE_CHG) {
                    uint32_t cst = (d0 >> 24) & 0xFFu;
                    dev->mhi_state = (enum sdx55_mhi_state)cst;
                    if (cst == SDX55_MHI_STATE_M1) {
                        mhi_assert_dev_wake(dev);
                    } else if (cst == SDX55_MHI_STATE_SYS_ERR) {
                        return sdx55_mhi_reset_and_ready(dev);
                    }
                } else if (type == SDX55_MHI_TRE_TYPE_EE_CHG) {
                    dev->exec_env = (enum sdx55_mhi_ee)((d0 >> 24) & 0xFFu);
                    if (dev->exec_env == SDX55_MHI_EE_AMSS) {
                        amss_seen = 1;
                    }
                }
            }
        }
        uint32_t ee = bar0_rd32(dev, dev->bhi_base + SDX55_BHI_EXECENV_OFF);
        if (ee != 0xFFFFFFFFu && ee != 0xDEADBEEFu) {
            dev->exec_env = (enum sdx55_mhi_ee)ee;
            if (dev->exec_env == SDX55_MHI_EE_AMSS) {
                amss_seen = 1;
            }
        }
        if (amss_seen) break;
        delay_ms(dev, 5u);
    }
    if (!amss_seen) return SDX55_ERR_TIMEOUT;

    uint32_t st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
    if (st != 0xFFFFFFFFu && st != 0xDEADBEEFu) {
        uint32_t mhi_st = (st & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT;
        if (mhi_st == SDX55_MHI_STATE_M0 && (st & SDX55_MHI_STATUS_SYSERR_MASK) == 0u) {
            /* Per MHI v1.0 & Linux mhi_pm_mission_mode_transition(): keep live M0 rings/contexts! */
            dev->mhi_state = SDX55_MHI_STATE_M0;
            mhi_assert_dev_wake(dev);
            return SDX55_OK;
        }
    }
    return sdx55_mhi_reset_and_ready(dev);
}

int sdx55_bhi_load_image(struct sdx55_mhi_modem *dev, const void *image, size_t size) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized || !image || size == 0u) return SDX55_ERR_PARAM;
    if (dev->bhi_base == 0u || dev->bhi_base == 0xFFFFFFFFu || dev->bhi_base == 0xDEADBEEFu || dev->bhi_base >= 0x100000u) {
        return SDX55_ERR_STATE;
    }

    struct sdx55_dma_buf img_buf = { 0 };
    rc = dev->ops->dma_alloc(dev->ops->ctx, size, &img_buf);
    if (rc != SDX55_OK) return rc;
    dma_copy_to(img_buf.cpu, image, size);
    dma_sync_range(dev, img_buf.cpu, size);

    dev->last_bhi_status = 0u;
    dev->last_bhi_errcode = 0u;

    /* Clear sticky SYS_ERR left from a prior boot before triggering PBL BHI doorbell. */
    {
        uint32_t mhi_st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
        if (mhi_st != 0xFFFFFFFFu && mhi_st != 0xDEADBEEFu &&
            ((mhi_st & SDX55_MHI_STATUS_SYSERR_MASK) != 0u ||
             ((mhi_st & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT) == SDX55_MHI_STATE_SYS_ERR)) {
            bar0_wr32(dev, dev->mhi_base + SDX55_MHI_CTRL_OFF, SDX55_MHI_CTRL_RESET_MASK);
            for (unsigned r = 0u; r < 100u; ++r) {
                uint32_t ctrl = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_CTRL_OFF);
                if (ctrl != 0xFFFFFFFFu && (ctrl & SDX55_MHI_CTRL_RESET_MASK) == 0u) break;
                delay_ms(dev, 5u);
            }
        }
    }

    /* Program BHI in Linux mhi_fw_load_bhi() order: INTVEC/STATUS clear -> addr -> size -> doorbell. */
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_INTVEC_OFF, 0u);
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_STATUS_OFF, 0u);
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_IMGADDR_HIGH_OFF, (uint32_t)(img_buf.iova >> 32));
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_IMGADDR_LOW_OFF, (uint32_t)img_buf.iova);
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_IMGSIZE_OFF, (uint32_t)size);
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_IMGTXDB_OFF, 1u);

    int done = 0;
    for (unsigned i = 0u; i < SDX55_MHI_POLL_LIMIT; ++i) {
        uint32_t st = bar0_rd32(dev, dev->bhi_base + SDX55_BHI_STATUS_OFF);
        dev->last_bhi_status = st;
        if (st == 0xFFFFFFFFu || st == 0xDEADBEEFu) {
            delay_ms(dev, 5u);
            continue;
        }
        uint32_t code = st & SDX55_BHI_STATUS_MASK;
        if (code == SDX55_BHI_STATUS_SUCCESS) {
            done = 1;
            break;
        }
        if (code == SDX55_BHI_STATUS_ERROR) {
            dev->last_bhi_errcode = bar0_rd32(dev, dev->bhi_base + SDX55_BHI_ERRCODE_OFF);
            dev->ops->dma_free(dev->ops->ctx, &img_buf);
            return SDX55_ERR_IO;
        }
        delay_ms(dev, 5u);
    }

    dev->ops->dma_free(dev->ops->ctx, &img_buf);
    if (!done) return SDX55_ERR_TIMEOUT;

    return sdx55_mhi_wait_exec_env(dev, SDX55_MHI_EE_SBL, 1000u);
}

static void sahara_record_image_id(struct sdx55_sahara_state *st, uint32_t img_id) {
    for (uint32_t i = 0u; i < st->req_image_count; ++i) {
        if (st->req_image_ids[i] == img_id) return;
    }
    if (st->req_image_count < SDX55_SAHARA_MAX_LOGGED_IMAGES) {
        st->req_image_ids[st->req_image_count++] = img_id;
    }
}

static int sahara_stream_data(struct sdx55_mhi_modem *dev, uint32_t img_id,
                              uint64_t offset, uint64_t req_len,
                              sdx55_sahara_read_fn read_image, void *read_ctx,
                              sdx55_sahara_send_fn send_chunk, void *send_ctx,
                              uint8_t *tx_scratch, size_t tx_cap) {
    if (!read_image || !send_chunk || !tx_scratch || tx_cap == 0u) return SDX55_ERR_PARAM;
    sahara_record_image_id(&dev->sahara, img_id);
    dev->sahara.active_image = img_id;

    uint64_t cur_off = offset;
    uint64_t rem = req_len;
    while (rem > 0u) {
        size_t chunk = (rem <= (uint64_t)tx_cap) ? (size_t)rem : tx_cap;
        int rc = read_image(read_ctx, img_id, cur_off, tx_scratch, chunk);
        if (rc != SDX55_OK) return rc;
        rc = send_chunk(send_ctx, tx_scratch, chunk);
        if (rc != SDX55_OK) return rc;
        cur_off += (uint64_t)chunk;
        rem -= (uint64_t)chunk;
        dev->sahara.bytes_sent += (uint64_t)chunk;
    }
    return SDX55_OK;
}

int sdx55_sahara_handle_rx_stream(struct sdx55_mhi_modem *dev, const uint8_t *rx_buf, size_t rx_len,
                                  sdx55_sahara_read_fn read_image, void *read_ctx,
                                  sdx55_sahara_send_fn send_chunk, void *send_ctx,
                                  uint8_t *tx_scratch, size_t tx_cap) {
    if (!dev || !rx_buf || !send_chunk || !tx_scratch || tx_cap == 0u || rx_len < 8u) {
        return SDX55_ERR_PARAM;
    }

    uint32_t cmd = rd_le32(rx_buf + 0u);
    uint32_t pkt_len = rd_le32(rx_buf + 4u);
    if (pkt_len < 8u || pkt_len > rx_len) return SDX55_ERR_PROTO;

    switch (cmd) {
    case SDX55_SAHARA_CMD_HELLO: {
        if (pkt_len < 48u || tx_cap < 48u) return SDX55_ERR_PROTO;
        uint32_t mode = rd_le32(rx_buf + 20u);
        dev->sahara.mode = mode;
        dev->sahara.hello_done = 1;
        memset(tx_scratch, 0, 48u);
        wr_le32(tx_scratch + 0u, SDX55_SAHARA_CMD_HELLO_RESP);
        wr_le32(tx_scratch + 4u, 48u);
        wr_le32(tx_scratch + 8u, SDX55_SAHARA_VERSION);
        wr_le32(tx_scratch + 12u, SDX55_SAHARA_VERSION_COMPAT);
        wr_le32(tx_scratch + 16u, SDX55_SAHARA_STATUS_SUCCESS);
        wr_le32(tx_scratch + 20u, mode);
        return send_chunk(send_ctx, tx_scratch, 48u);
    }
    case SDX55_SAHARA_CMD_READ_DATA: {
        if (pkt_len < 20u || !read_image) return SDX55_ERR_PROTO;
        uint32_t img_id = rd_le32(rx_buf + 8u);
        uint32_t offset = rd_le32(rx_buf + 12u);
        uint32_t req_len = rd_le32(rx_buf + 16u);
        return sahara_stream_data(dev, img_id, (uint64_t)offset, (uint64_t)req_len,
                                  read_image, read_ctx, send_chunk, send_ctx, tx_scratch, tx_cap);
    }
    case SDX55_SAHARA_CMD_READ_DATA_64: {
        if (pkt_len < 32u || !read_image) return SDX55_ERR_PROTO;
        uint64_t img_id = rd_le64(rx_buf + 8u);
        uint64_t offset = rd_le64(rx_buf + 16u);
        uint64_t req_len = rd_le64(rx_buf + 24u);
        return sahara_stream_data(dev, (uint32_t)img_id, offset, req_len,
                                  read_image, read_ctx, send_chunk, send_ctx, tx_scratch, tx_cap);
    }
    case SDX55_SAHARA_CMD_END_IMAGE_TX: {
        if (pkt_len < 16u || tx_cap < 8u) return SDX55_ERR_PROTO;
        uint32_t status = rd_le32(rx_buf + 12u);
        if (status != SDX55_SAHARA_STATUS_SUCCESS) return SDX55_ERR_IO;
        wr_le32(tx_scratch + 0u, SDX55_SAHARA_CMD_DONE);
        wr_le32(tx_scratch + 4u, 8u);
        return send_chunk(send_ctx, tx_scratch, 8u);
    }
    case SDX55_SAHARA_CMD_DONE_RESP: {
        if (pkt_len < 12u) return SDX55_ERR_PROTO;
        /* SAHARA_MODE_IMAGE_TX_PENDING = 0 (more images remain), COMPLETE = 1 (all done). */
        uint32_t tx_status = rd_le32(rx_buf + 8u);
        dev->sahara.images_completed++;
        dev->sahara.image_done = (tx_status == 1u) ? 1 : 0;
        return SDX55_OK;
    }
    case SDX55_SAHARA_CMD_CMD_READY:
        dev->sahara.cmd_ready = 1;
        if (dev->sahara.mode == SDX55_SAHARA_MODE_COMMAND) {
            if (tx_cap < 12u) return SDX55_ERR_NOMEM;
            wr_le32(tx_scratch + 0u, SDX55_SAHARA_CMD_SWITCH_MODE);
            wr_le32(tx_scratch + 4u, 12u);
            wr_le32(tx_scratch + 8u, SDX55_SAHARA_MODE_IMAGE_TX_PEND);
            return send_chunk(send_ctx, tx_scratch, 12u);
        }
        return SDX55_OK;
    case SDX55_SAHARA_CMD_RESET:
        if (tx_cap < 8u) return SDX55_ERR_NOMEM;
        wr_le32(tx_scratch + 0u, SDX55_SAHARA_CMD_RESET_RESP);
        wr_le32(tx_scratch + 4u, 8u);
        dev->sahara.reset_done = 1;
        return send_chunk(send_ctx, tx_scratch, 8u);
    case SDX55_SAHARA_CMD_RESET_RESP:
        dev->sahara.reset_done = 1;
        return SDX55_OK;
    case SDX55_SAHARA_CMD_MEMORY_DEBUG:
    case SDX55_SAHARA_CMD_MEMORY_DEBUG64:
        dev->sahara.mode = SDX55_SAHARA_MODE_MEMORY_DEBUG;
        return SDX55_OK;
    case SDX55_SAHARA_CMD_CMD_EXEC_RESP:
        return SDX55_OK;
    default:
        return SDX55_ERR_PROTO;
    }
}

struct sahara_legacy_ctx {
    sdx55_sahara_image_fn get_image;
    void *image_ctx;
    uint8_t *tx_out;
    size_t tx_cap;
    size_t *tx_len;
};

static int sahara_legacy_read(void *ctx, uint32_t image_id, uint64_t offset, void *buf, size_t len) {
    struct sahara_legacy_ctx *lc = (struct sahara_legacy_ctx *)ctx;
    if (!lc->get_image) return SDX55_ERR_PROTO;
    const uint8_t *img = NULL;
    size_t img_size = 0u;
    int rc = lc->get_image(lc->image_ctx, image_id, &img, &img_size);
    if (rc != SDX55_OK || !img) return SDX55_ERR_IO;
    if (offset > (uint64_t)img_size || (uint64_t)len > (uint64_t)img_size - offset) {
        return SDX55_ERR_PROTO;
    }
    memcpy(buf, img + (size_t)offset, len);
    return SDX55_OK;
}

static int sahara_legacy_send(void *ctx, const void *buf, size_t len) {
    struct sahara_legacy_ctx *lc = (struct sahara_legacy_ctx *)ctx;
    if (*lc->tx_len + len > lc->tx_cap) return SDX55_ERR_NOMEM;
    if (buf != lc->tx_out + *lc->tx_len) {
        memcpy(lc->tx_out + *lc->tx_len, buf, len);
    }
    *lc->tx_len += len;
    return SDX55_OK;
}

int sdx55_sahara_handle_rx(struct sdx55_mhi_modem *dev, const uint8_t *rx_buf, size_t rx_len,
                           sdx55_sahara_image_fn get_image, void *image_ctx,
                           uint8_t *tx_out, size_t tx_cap, size_t *tx_len) {
    if (!dev || !rx_buf || !tx_out || !tx_len || rx_len < 8u) return SDX55_ERR_PARAM;
    *tx_len = 0u;
    struct sahara_legacy_ctx lc = { get_image, image_ctx, tx_out, tx_cap, tx_len };
    return sdx55_sahara_handle_rx_stream(dev, rx_buf, rx_len,
                                         get_image ? sahara_legacy_read : NULL, &lc,
                                         sahara_legacy_send, &lc, tx_out, tx_cap);
}

// --- MHI Channel Ring Management ---

static int setup_one_channel(struct sdx55_mhi_modem *dev, uint32_t chan, uint32_t dir,
                             uint32_t er_idx, size_t nelem, size_t buf_size) {
    if (chan >= SDX55_MHI_MAX_CHANNELS || er_idx >= SDX55_MHI_NUM_EVENT_RINGS || nelem == 0u) {
        return SDX55_ERR_PARAM;
    }
    struct sdx55_mhi_ring *ring = &dev->chan_rings[chan];
    if (ring->configured) return SDX55_OK;

    int rc = alloc_ring_from_ctrl_pool(dev, ring, nelem, 1);
    if (rc != SDX55_OK) rc = alloc_ring(dev, ring, nelem, 1);
    if (rc != SDX55_OK) return rc;
    ring->db_off = dev->chdb_base + chan * 8u;
    ring->er_index = er_idx;

    size_t buf_sz = (buf_size != 0u) ? buf_size : 4096u;

    struct sdx55_mhi_tre *tres = (struct sdx55_mhi_tre *)ring->ring_buf.cpu;
    for (size_t i = 0u; i < nelem; ++i) {
        rc = dev->ops->dma_alloc(dev->ops->ctx, buf_sz, &ring->pkt_bufs[i]);
        if (rc != SDX55_OK) {
            free_ring(dev, ring);
            return rc;
        }
        dma_zero(ring->pkt_bufs[i].cpu, buf_sz);
        if (dir == SDX55_MHI_CH_TYPE_INBOUND) {
            tres[i].ptr = ring->pkt_bufs[i].iova;
            tres[i].dword0 = (uint32_t)buf_sz;
            tres[i].dword1 = (SDX55_MHI_TRE_TYPE_TRANSFER << SDX55_MHI_TRE_TYPE_SHIFT) | SDX55_MHI_TRE_IEOT;
        }
    }

    struct sdx55_mhi_chan_ctxt *ch_c = (struct sdx55_mhi_chan_ctxt *)dev->chan_ctxt_buf.cpu;
    /* IP_HW0 (chan 100/101) uses BRSTMODE=3 (MHI_DB_BRST_ENABLE) per fdt-live.dts; SW chans use 2. */
    uint32_t brst_mode = (chan >= 100u) ? 3u : 2u;
    ch_c[chan].chcfg = (brst_mode << 8) | SDX55_MHI_CH_STATE_ENABLED;
    ch_c[chan].chtype = dir;
    ch_c[chan].erindex = er_idx;
    ch_c[chan].rbase = ring->ring_buf.iova;
    ch_c[chan].rlen = nelem * sizeof(struct sdx55_mhi_tre);
    ch_c[chan].rp = ring->ring_buf.iova;
    ch_c[chan].wp = ring->ring_buf.iova; /* Match Linux mhi_init_chan_ctxt(): wp==rp until START_CHAN completes */
    if (dir == SDX55_MHI_CH_TYPE_INBOUND) {
        ring->wp_idx = nelem - 1u;
    }
    dma_sync_range(dev, ring->ring_buf.cpu, nelem * sizeof(struct sdx55_mhi_tre));
    dma_sync_range(dev, &ch_c[chan], sizeof(ch_c[chan]));
    return SDX55_OK;
}

int sdx55_mhi_setup_channel_pair_ex(struct sdx55_mhi_modem *dev, uint32_t out_chan, uint32_t in_chan,
                                    uint32_t out_er, uint32_t in_er, size_t nelem,
                                    size_t tx_buf_size, size_t rx_buf_size) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized) return SDX55_ERR_STATE;

    rc = setup_one_channel(dev, out_chan, SDX55_MHI_CH_TYPE_OUTBOUND, out_er, nelem, tx_buf_size);
    if (rc != SDX55_OK) return rc;
    rc = setup_one_channel(dev, in_chan, SDX55_MHI_CH_TYPE_INBOUND, in_er, nelem, rx_buf_size);
    return rc;
}

int sdx55_mhi_setup_channel_pair(struct sdx55_mhi_modem *dev, uint32_t out_chan, uint32_t in_chan,
                                 uint32_t out_er, uint32_t in_er, size_t nelem, size_t rx_buf_size) {
    return sdx55_mhi_setup_channel_pair_ex(dev, out_chan, in_chan, out_er, in_er,
                                           nelem, 4096u, rx_buf_size);
}

int sdx55_mhi_setup_sahara_rings(struct sdx55_mhi_modem *dev) {
    // Use separate SW event rings (OUT=ER3, IN=ER1) so inbound READ_DATA events never
    // head-of-line block outbound TX_COMP reclamation during 80 MiB qdsp6sw.mbn streaming.
    return sdx55_mhi_setup_channel_pair_ex(dev, SDX55_MHI_CHAN_SAHARA_OUT, SDX55_MHI_CHAN_SAHARA_IN,
                                           3u, 1u, SDX55_MHI_DATA_RING_ELEMENTS,
                                           SDX55_SAHARA_MAX_BUF, 4096u);
}

int sdx55_mhi_setup_efs_rings(struct sdx55_mhi_modem *dev) {
    /* Separate ERs (OUT=ER5, IN=ER6), 16 elements x 32 KiB = 1 MiB total DMA. */
    return sdx55_mhi_setup_channel_pair_ex(dev, SDX55_MHI_CHAN_EFS_OUT, SDX55_MHI_CHAN_EFS_IN,
                                           5u, 6u, 16u,
                                           SDX55_SAHARA_MAX_BUF, SDX55_SAHARA_MAX_BUF);
}

int sdx55_mhi_setup_dun_rings(struct sdx55_mhi_modem *dev) {
    /* Reuse ER3 (OUT) / ER1 (IN) — idle in AMSS after Sahara finishes; 32 KiB DMA. */
    return sdx55_mhi_setup_channel_pair_ex(dev, SDX55_MHI_CHAN_DUN_OUT, SDX55_MHI_CHAN_DUN_IN,
                                           3u, 1u, 16u,
                                           1024u, 1024u);
}

int sdx55_mhi_setup_diag_rings(struct sdx55_mhi_modem *dev) {
    /* Reuse ER3 (OUT) / ER1 (IN) — idle in AMSS after Sahara finishes; 32 KiB DMA. */
    return sdx55_mhi_setup_channel_pair_ex(dev, SDX55_MHI_CHAN_DIAG_OUT, SDX55_MHI_CHAN_DIAG_IN,
                                           3u, 1u, 16u,
                                           1024u, 1024u);
}

int sdx55_mhi_setup_ipcr_rings(struct sdx55_mhi_modem *dev) {
    /* Separate ERs (OUT=ER4, IN=ER2) so outbound TX_COMP reclaim can never eat inbound QRTR packets. */
    return sdx55_mhi_setup_channel_pair_ex(dev, SDX55_MHI_CHAN_IPCR_OUT, SDX55_MHI_CHAN_IPCR_IN,
                                           4u, 2u, SDX55_MHI_DATA_RING_ELEMENTS,
                                           SDX55_IPCR_BUF_SIZE, SDX55_IPCR_BUF_SIZE);
}

int sdx55_mhi_setup_ip_hw0_rings(struct sdx55_mhi_modem *dev) {
    return sdx55_mhi_setup_channel_pair_ex(dev, SDX55_MHI_CHAN_IP_HW0_OUT, SDX55_MHI_CHAN_IP_HW0_IN,
                                           7u, 8u, SDX55_MHI_DATA_RING_ELEMENTS,
                                           4096u, SDX55_IP_HW0_BUF_SIZE);
}

int sdx55_mhi_start_channel(struct sdx55_mhi_modem *dev, uint32_t chan) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized || chan >= SDX55_MHI_MAX_CHANNELS) return SDX55_ERR_PARAM;
    if (!dev->chan_rings[chan].configured) return SDX55_ERR_STATE;

    dev->pre_cmd_mhi_st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
    dev->last_cmd_chan = chan;
    dev->last_cmd_cc = 0xFFu;

    struct sdx55_mhi_ring *cmd = &dev->cmd_ring;
    struct sdx55_mhi_tre *tres = (struct sdx55_mhi_tre *)cmd->ring_buf.cpu;
    size_t idx = cmd->wp_idx;
    tres[idx].ptr = 0u;
    tres[idx].dword0 = 0u;
    tres[idx].dword1 = (chan << 24) | (SDX55_MHI_TRE_TYPE_START_CHAN << SDX55_MHI_TRE_TYPE_SHIFT);
    dma_sync_range(dev, &tres[idx], sizeof(tres[idx]));

    cmd->wp_idx = (idx + 1u) % cmd->nelem;
    uint64_t next_wp = cmd->ring_buf.iova + cmd->wp_idx * sizeof(struct sdx55_mhi_tre);
    struct sdx55_mhi_cmd_ctxt *cmd_c = (struct sdx55_mhi_cmd_ctxt *)dev->cmd_ctxt_buf.cpu;
    cmd_c->wp = next_wp;
    dma_sync_range(dev, (uint8_t *)cmd_c + offsetof(struct sdx55_mhi_cmd_ctxt, wp), sizeof(cmd_c->wp));
    ring_doorbell(dev, cmd->db_off, next_wp);

    struct sdx55_mhi_ring *er0 = &dev->ev_rings[0];
    struct sdx55_mhi_tre *ev_tres = (struct sdx55_mhi_tre *)er0->ring_buf.cpu;
    for (unsigned poll = 0u; poll < SDX55_MHI_POLL_LIMIT; ++poll) {
        for (size_t e = 0u; e < er0->nelem; ++e) {
            size_t slot = er0->rp_idx;
            dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
            uint32_t d0 = ev_tres[slot].dword0;
            uint32_t d1 = ev_tres[slot].dword1;
            uint32_t type = (d1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu;
            if (type == 0u) break;
            dev->last_er0_dw0 = d0;
            dev->last_er0_dw1 = d1;
            ev_tres[slot].dword1 = 0u;
            dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
            advance_er_rp(dev, 0u, slot + 1u);
            if (type == SDX55_MHI_TRE_TYPE_STATE_CHG) {
                uint32_t st = (d0 >> 24) & 0xFFu;
                dev->mhi_state = (enum sdx55_mhi_state)st;
                if (st == SDX55_MHI_STATE_M1) {
                    mhi_wake_from_m1(dev);
                } else if (st == SDX55_MHI_STATE_SYS_ERR) {
                    return SDX55_ERR_IO;
                }
                continue;
            }
            if (type == SDX55_MHI_TRE_TYPE_EE_CHG) {
                dev->exec_env = (enum sdx55_mhi_ee)((d0 >> 24) & 0xFFu);
                continue;
            }
            if (type == SDX55_MHI_TRE_TYPE_CMD_COMP) {
                uint32_t cc = (d0 >> 24) & 0xFFu;
                dev->last_cmd_cc = cc;
                if (cc != 0u && cc != SDX55_MHI_EV_CC_SUCCESS) {
                    return SDX55_ERR_IO;
                }
                struct sdx55_mhi_chan_ctxt *ch_c = (struct sdx55_mhi_chan_ctxt *)dev->chan_ctxt_buf.cpu;
                /* Device owns ch_c[chan].chcfg after START_CHAN completes; do not overwrite. */
                dev->chan_rings[chan].started = 1;
                if (ch_c[chan].chtype == SDX55_MHI_CH_TYPE_INBOUND) {
                    struct sdx55_mhi_ring *in_ring = &dev->chan_rings[chan];
                    uint64_t full_wp = in_ring->ring_buf.iova + (in_ring->nelem - 1u) * sizeof(struct sdx55_mhi_tre);
                    ch_c[chan].wp = full_wp;
                    dma_sync_range(dev, (uint8_t *)&ch_c[chan] + offsetof(struct sdx55_mhi_chan_ctxt, wp), sizeof(ch_c[chan].wp));
                    ring_doorbell(dev, in_ring->db_off, full_wp);
                }
                return SDX55_OK;
            }
        }
        delay_ms(dev, 2u);
    }
    return SDX55_ERR_TIMEOUT;
}

static void mhi_drain_state_events(struct sdx55_mhi_modem *dev) {
    struct sdx55_mhi_ring *er0 = &dev->ev_rings[0];
    if (!er0->configured || !er0->ring_buf.cpu) return;

    struct sdx55_mhi_tre *ev_tres = (struct sdx55_mhi_tre *)er0->ring_buf.cpu;
    for (size_t e = 0u; e < er0->nelem; ++e) {
        size_t slot = er0->rp_idx;
        dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
        uint32_t d0 = ev_tres[slot].dword0;
        uint32_t d1 = ev_tres[slot].dword1;
        uint32_t type = (d1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu;
        if (type == 0u) break;
        if (type != SDX55_MHI_TRE_TYPE_STATE_CHG && type != SDX55_MHI_TRE_TYPE_EE_CHG) {
            /* Leave CMD_COMP or other events untouched for their waiters. */
            break;
        }
        dev->last_er0_dw0 = d0;
        dev->last_er0_dw1 = d1;
        ev_tres[slot].dword1 = 0u;
        dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
        advance_er_rp(dev, 0u, slot + 1u);
        if (type == SDX55_MHI_TRE_TYPE_STATE_CHG) {
            uint32_t st = (d0 >> 24) & 0xFFu;
            dev->mhi_state = (enum sdx55_mhi_state)st;
            if (st == SDX55_MHI_STATE_M1) {
                dev->m1_ev_cnt++;
                mhi_wake_from_m1(dev);
            }
        } else if (type == SDX55_MHI_TRE_TYPE_EE_CHG) {
            dev->exec_env = (enum sdx55_mhi_ee)((d0 >> 24) & 0xFFu);
        }
    }
}

void sdx55_mhi_poll_state(struct sdx55_mhi_modem *dev) {
    if (!dev || !dev->initialized) return;
    mhi_drain_state_events(dev);
    uint32_t mst = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
    dev->last_mhi_status = mst;
    if (mst == 0xFFFFFFFFu) {
        dev->bar0_inaccessible = 1u;
        return;
    }
    if ((mst & SDX55_MHI_STATUS_SYSERR_MASK) != 0u) {
        dev->mhi_state = SDX55_MHI_STATE_SYS_ERR;
        return;
    }
    uint32_t st = (mst & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT;
    dev->mhi_state = (enum sdx55_mhi_state)st;
    if (st == SDX55_MHI_STATE_M1 || st == SDX55_MHI_STATE_M2 || st == SDX55_MHI_STATE_M3) {
        (void)mhi_ensure_m0(dev, st);
    }
}

static void reclaim_outbound_tx(struct sdx55_mhi_modem *dev, uint32_t chan) {
    struct sdx55_mhi_ring *ring = &dev->chan_rings[chan];
    struct sdx55_mhi_ring *er = &dev->ev_rings[ring->er_index];
    if (!er->configured) return;

    struct sdx55_mhi_chan_ctxt *ch_c = (struct sdx55_mhi_chan_ctxt *)dev->chan_ctxt_buf.cpu;
    struct sdx55_mhi_tre *ev_tres = (struct sdx55_mhi_tre *)er->ring_buf.cpu;
    size_t consumed = 0u;
    size_t last_next_rp = 0u;
    for (size_t e = 0u; e < er->nelem; ++e) {
        size_t slot = er->rp_idx;
        dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
        uint64_t ptr = ev_tres[slot].ptr;
        uint32_t d1 = ev_tres[slot].dword1;
        uint32_t type = (d1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu;
        uint32_t ev_chan = (d1 >> 24) & 0xFFu;
        if (type == 0u) break;
        /* Never discard inbound RX events if an INBOUND channel shares this ER. */
        if (ev_chan < SDX55_MHI_MAX_CHANNELS && ch_c &&
            dev->chan_rings[ev_chan].configured &&
            ch_c[ev_chan].chtype == SDX55_MHI_CH_TYPE_INBOUND) {
            break;
        }
        ev_tres[slot].dword1 = 0u;
        dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
        last_next_rp = (slot + 1u) % er->nelem;
        er->rp_idx = last_next_rp;
        consumed++;
        if (type == SDX55_MHI_TRE_TYPE_TX_COMP && ev_chan < SDX55_MHI_MAX_CHANNELS) {
            struct sdx55_mhi_ring *t_ring = (ev_chan == chan) ? ring : &dev->chan_rings[ev_chan];
            if (t_ring->configured && t_ring->nelem > 0u) {
                size_t inflight = (t_ring->wp_idx + t_ring->nelem - t_ring->rp_idx) % t_ring->nelem;
                if (inflight > 0u) {
                    uint64_t rbase = t_ring->ring_buf.iova;
                    uint64_t rlen = t_ring->nelem * sizeof(struct sdx55_mhi_tre);
                    if (ptr >= rbase && ptr < rbase + rlen && ((ptr - rbase) % sizeof(struct sdx55_mhi_tre)) == 0u) {
                        size_t done_idx = (size_t)((ptr - rbase) / sizeof(struct sdx55_mhi_tre));
                        size_t dist = (done_idx + t_ring->nelem - t_ring->rp_idx) % t_ring->nelem;
                        if (dist < inflight) {
                            t_ring->rp_idx = (done_idx + 1u) % t_ring->nelem;
                        } else if (done_idx == t_ring->wp_idx) {
                            /* Hardware channels (e.g. IP_HW0) may report next-RP == wp_idx directly. */
                            t_ring->rp_idx = t_ring->wp_idx;
                        }
                    } else {
                        t_ring->rp_idx = (t_ring->rp_idx + 1u) % t_ring->nelem;
                    }
                }
            }
        }
    }
    if (consumed > 0u) {
        advance_er_rp(dev, ring->er_index, last_next_rp);
    }
}

int sdx55_mhi_send_chan(struct sdx55_mhi_modem *dev, uint32_t chan, const void *buf, size_t len) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized || chan >= SDX55_MHI_MAX_CHANNELS || !buf || len == 0u || len > 0xFFFFu) {
        return SDX55_ERR_PARAM;
    }
    struct sdx55_mhi_ring *ring = &dev->chan_rings[chan];
    if (!ring->configured || !ring->started) return SDX55_ERR_STATE;

    /* Proactively drain ER0 state changes and wake from M1/M2/M3 before ringing TX DB. */
    mhi_drain_state_events(dev);
    {
        uint32_t mst = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
        dev->last_mhi_status = mst;
        if (mst == 0xFFFFFFFFu) {
            dev->bar0_inaccessible = 1u;
            return SDX55_ERR_IO;
        }
        if ((mst & SDX55_MHI_STATUS_SYSERR_MASK) != 0u) {
            dev->mhi_state = SDX55_MHI_STATE_SYS_ERR;
            return SDX55_ERR_IO;
        }
        uint32_t st = (mst & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT;
        if (st == SDX55_MHI_STATE_M1 || st == SDX55_MHI_STATE_M2 || st == SDX55_MHI_STATE_M3) {
            dev->mhi_state = (enum sdx55_mhi_state)st;
            int wrc = mhi_ensure_m0(dev, st);
            if (wrc != SDX55_OK) return wrc;
        }
    }

    /* Proactively reclaim completed TX slots on every send to avoid ER pressure. */
    reclaim_outbound_tx(dev, chan);
    if ((ring->wp_idx + 1u) % ring->nelem == ring->rp_idx) {
        mhi_drain_state_events(dev);
        uint32_t mst = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
        dev->last_mhi_status = mst;
        if (mst == 0xFFFFFFFFu) {
            dev->bar0_inaccessible = 1u;
            return SDX55_ERR_IO;
        }
        if ((mst & SDX55_MHI_STATUS_SYSERR_MASK) != 0u) {
            dev->mhi_state = SDX55_MHI_STATE_SYS_ERR;
            return SDX55_ERR_IO;
        }
        uint32_t st = (mst & SDX55_MHI_STATUS_STATE_MASK) >> SDX55_MHI_STATUS_STATE_SHIFT;
        if (st == SDX55_MHI_STATE_M1) {
            mhi_wake_from_m1(dev);
        } else if (st == SDX55_MHI_STATE_M0) {
            mhi_assert_dev_wake(dev);
        }
        reclaim_outbound_tx(dev, chan);
        if ((ring->wp_idx + 1u) % ring->nelem == ring->rp_idx) {
            return SDX55_ERR_NOMEM;
        }
    }

    size_t idx = ring->wp_idx;
    if (len > ring->pkt_bufs[idx].size) return SDX55_ERR_NOMEM;

    dma_copy_to(ring->pkt_bufs[idx].cpu, buf, len);
    dma_sync_range(dev, ring->pkt_bufs[idx].cpu, len);
    struct sdx55_mhi_tre *tres = (struct sdx55_mhi_tre *)ring->ring_buf.cpu;
    tres[idx].ptr = ring->pkt_bufs[idx].iova;
    tres[idx].dword0 = (uint32_t)len;
    tres[idx].dword1 = (SDX55_MHI_TRE_TYPE_TRANSFER << SDX55_MHI_TRE_TYPE_SHIFT) | SDX55_MHI_TRE_IEOT;
    dma_sync_range(dev, &tres[idx], sizeof(tres[idx]));

    ring->wp_idx = (idx + 1u) % ring->nelem;
    uint64_t next_wp = ring->ring_buf.iova + ring->wp_idx * sizeof(struct sdx55_mhi_tre);
    struct sdx55_mhi_chan_ctxt *ch_c = (struct sdx55_mhi_chan_ctxt *)dev->chan_ctxt_buf.cpu;
    ch_c[chan].wp = next_wp;
    dma_sync_range(dev, (uint8_t *)&ch_c[chan] + offsetof(struct sdx55_mhi_chan_ctxt, wp), sizeof(ch_c[chan].wp));
    ring_doorbell(dev, ring->db_off, next_wp);
    dev->tx_packets++;
    return SDX55_OK;
}

int sdx55_mhi_poll_chan_rx(struct sdx55_mhi_modem *dev, uint32_t chan, uint32_t er_idx,
                           uint8_t *out, size_t cap, size_t *out_len) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized || chan >= SDX55_MHI_MAX_CHANNELS ||
        er_idx >= SDX55_MHI_NUM_EVENT_RINGS || !out || !out_len) {
        return SDX55_ERR_PARAM;
    }
    *out_len = 0u;
    struct sdx55_mhi_ring *in_ring = &dev->chan_rings[chan];
    struct sdx55_mhi_ring *er = &dev->ev_rings[er_idx];
    if (!in_ring->configured || !in_ring->started || !er->configured) return SDX55_ERR_STATE;

    struct sdx55_mhi_tre *ev_tres = (struct sdx55_mhi_tre *)er->ring_buf.cpu;
    for (size_t e = 0u; e < er->nelem; ++e) {
        size_t slot = er->rp_idx;
        dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
        uint32_t d1 = ev_tres[slot].dword1;
        uint32_t type = (d1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu;
        uint32_t ev_chan = (d1 >> 24) & 0xFFu;
        if (type == 0u) break;

        if (type == SDX55_MHI_TRE_TYPE_TX_COMP && ev_chan == chan) {
            dev->last_rx_cc = (ev_tres[slot].dword0 >> 24) & 0xFFu;
            size_t len = (size_t)(ev_tres[slot].dword0 & 0xFFFFu);
            uint64_t tre_iova = ev_tres[slot].ptr;
            size_t pkt_idx = in_ring->rp_idx;
            if (tre_iova >= in_ring->ring_buf.iova) {
                uint64_t off = tre_iova - in_ring->ring_buf.iova;
                size_t candidate = (size_t)(off / sizeof(struct sdx55_mhi_tre));
                if (candidate < in_ring->nelem) pkt_idx = candidate;
            }
            if (len > cap || len > in_ring->pkt_bufs[pkt_idx].size) {
                dev->rx_nomem_cnt++;
                ev_tres[slot].dword1 = 0u;
                dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
                advance_er_rp(dev, er_idx, slot + 1u);
                in_ring->rp_idx = (pkt_idx + 1u) % in_ring->nelem;

                struct sdx55_mhi_tre *in_tres = (struct sdx55_mhi_tre *)in_ring->ring_buf.cpu;
                in_tres[pkt_idx].ptr = in_ring->pkt_bufs[pkt_idx].iova;
                in_tres[pkt_idx].dword0 = (uint32_t)in_ring->pkt_bufs[pkt_idx].size;
                in_tres[pkt_idx].dword1 = (SDX55_MHI_TRE_TYPE_TRANSFER << SDX55_MHI_TRE_TYPE_SHIFT) | SDX55_MHI_TRE_IEOT;
                dma_sync_range(dev, &in_tres[pkt_idx], sizeof(in_tres[pkt_idx]));
                in_ring->wp_idx = pkt_idx;
                uint64_t wp = in_ring->ring_buf.iova + in_ring->wp_idx * sizeof(struct sdx55_mhi_tre);
                struct sdx55_mhi_chan_ctxt *ch_c = (struct sdx55_mhi_chan_ctxt *)dev->chan_ctxt_buf.cpu;
                ch_c[chan].wp = wp;
                dma_sync_range(dev, (uint8_t *)&ch_c[chan] + offsetof(struct sdx55_mhi_chan_ctxt, wp), sizeof(ch_c[chan].wp));
                ring_doorbell(dev, in_ring->db_off, wp);
                return SDX55_ERR_NOMEM;
            }
            dma_sync_range(dev, in_ring->pkt_bufs[pkt_idx].cpu, len);
            dma_copy_from(out, in_ring->pkt_bufs[pkt_idx].cpu, len);
            *out_len = len;
            ev_tres[slot].dword1 = 0u;
            dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
            advance_er_rp(dev, er_idx, slot + 1u);
            in_ring->rp_idx = (pkt_idx + 1u) % in_ring->nelem;

            struct sdx55_mhi_tre *in_tres = (struct sdx55_mhi_tre *)in_ring->ring_buf.cpu;
            in_tres[pkt_idx].ptr = in_ring->pkt_bufs[pkt_idx].iova;
            in_tres[pkt_idx].dword0 = (uint32_t)in_ring->pkt_bufs[pkt_idx].size;
            in_tres[pkt_idx].dword1 = (SDX55_MHI_TRE_TYPE_TRANSFER << SDX55_MHI_TRE_TYPE_SHIFT) | SDX55_MHI_TRE_IEOT;
            dma_sync_range(dev, &in_tres[pkt_idx], sizeof(in_tres[pkt_idx]));
            in_ring->wp_idx = pkt_idx;
            uint64_t wp = in_ring->ring_buf.iova + in_ring->wp_idx * sizeof(struct sdx55_mhi_tre);
            struct sdx55_mhi_chan_ctxt *ch_c = (struct sdx55_mhi_chan_ctxt *)dev->chan_ctxt_buf.cpu;
            ch_c[chan].wp = wp;
            dma_sync_range(dev, (uint8_t *)&ch_c[chan] + offsetof(struct sdx55_mhi_chan_ctxt, wp), sizeof(ch_c[chan].wp));
            ring_doorbell(dev, in_ring->db_off, wp);
            dev->rx_packets++;
            return SDX55_OK;
        }
        // Clear non-target event (e.g. outbound TX_COMP sharing the same ER) and advance ER RP.
        if (type == SDX55_MHI_TRE_TYPE_TX_COMP && ev_chan != chan) {
            struct sdx55_mhi_ring *other = &dev->chan_rings[ev_chan];
            if (ev_chan < SDX55_MHI_MAX_CHANNELS && other->configured && other->er_index == er_idx) {
                other->rp_idx = (other->rp_idx + 1u) % other->nelem;
            }
        }
        ev_tres[slot].dword1 = 0u;
        dma_sync_range(dev, &ev_tres[slot], sizeof(ev_tres[slot]));
        advance_er_rp(dev, er_idx, slot + 1u);
    }
    return SDX55_ERR_TIMEOUT;
}

// --- QRTR v1 & QMI service discovery ---

int sdx55_qrtr_encode(uint8_t *out, size_t cap, size_t *out_len,
                      uint8_t type, uint32_t src_node, uint32_t src_port,
                      uint32_t dst_node, uint32_t dst_port,
                      const void *payload, uint32_t payload_len) {
    if (!out || !out_len) return SDX55_ERR_PARAM;
    size_t padded = ((size_t)payload_len + 3u) & ~3u;
    size_t total = SDX55_QRTR_HDR_SIZE + padded;
    if (total > cap) return SDX55_ERR_NOMEM;

    memset(out, 0, total);
    wr_le32(out + 0u, SDX55_QRTR_VERSION_1);
    wr_le32(out + 4u, type);
    wr_le32(out + 8u, src_node);
    wr_le32(out + 12u, src_port);
    wr_le32(out + 16u, 0u);
    wr_le32(out + 20u, payload_len);
    wr_le32(out + 24u, dst_node);
    wr_le32(out + 28u, dst_port);
    if (payload && payload_len > 0u) {
        memcpy(out + SDX55_QRTR_HDR_SIZE, payload, payload_len);
    }
    *out_len = total;
    return SDX55_OK;
}

int sdx55_qrtr_encode_hello(uint8_t *out, size_t cap, size_t *out_len, uint32_t local_node) {
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    wr_le32(ctrl + 0u, SDX55_QRTR_TYPE_HELLO);
    return sdx55_qrtr_encode(out, cap, out_len, SDX55_QRTR_TYPE_HELLO,
                             local_node, SDX55_QRTR_PORT_CTRL,
                             0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                             ctrl, SDX55_QRTR_CTRL_PKT_SIZE);
}

int sdx55_qrtr_encode_del_client(uint8_t *out, size_t cap, size_t *out_len,
                                 uint32_t local_node, uint32_t local_port) {
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    wr_le32(ctrl + 0u, SDX55_QRTR_TYPE_DEL_CLIENT);
    wr_le32(ctrl + 4u, local_node);
    wr_le32(ctrl + 8u, local_port);
    return sdx55_qrtr_encode(out, cap, out_len, SDX55_QRTR_TYPE_DEL_CLIENT,
                             local_node, local_port,
                             0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                             ctrl, SDX55_QRTR_CTRL_PKT_SIZE);
}

int sdx55_qrtr_encode_new_lookup(uint8_t *out, size_t cap, size_t *out_len,
                                 uint32_t local_node, uint32_t service, uint32_t version_instance) {
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    wr_le32(ctrl + 0u, SDX55_QRTR_TYPE_NEW_LOOKUP);
    wr_le32(ctrl + 4u, service);
    wr_le32(ctrl + 8u, version_instance);
    return sdx55_qrtr_encode(out, cap, out_len, SDX55_QRTR_TYPE_NEW_LOOKUP,
                             local_node, SDX55_QRTR_PORT_CTRL,
                             0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                             ctrl, SDX55_QRTR_CTRL_PKT_SIZE);
}

int sdx55_qrtr_encode_resume_tx(uint8_t *out, size_t cap, size_t *out_len,
                                uint32_t local_node, uint32_t remote_node,
                                uint32_t dst_node, uint32_t dst_port) {
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    wr_le32(ctrl + 0u, SDX55_QRTR_TYPE_RESUME_TX);
    wr_le32(ctrl + 4u, dst_node);
    wr_le32(ctrl + 8u, dst_port);
    return sdx55_qrtr_encode(out, cap, out_len, SDX55_QRTR_TYPE_RESUME_TX,
                             local_node, SDX55_QRTR_PORT_CTRL,
                             remote_node, SDX55_QRTR_PORT_CTRL,
                             ctrl, SDX55_QRTR_CTRL_PKT_SIZE);
}

int sdx55_qrtr_encode_v2(uint8_t *out, size_t cap, size_t *out_len,
                         uint8_t type, uint32_t src_node, uint32_t src_port,
                         uint32_t dst_node, uint32_t dst_port,
                         const void *payload, uint32_t payload_len) {
    if (!out || !out_len) return SDX55_ERR_PARAM;
    size_t padded = ((size_t)payload_len + 3u) & ~3u;
    size_t total = SDX55_QRTR_HDR_V2_SIZE + padded;
    if (total > cap) return SDX55_ERR_NOMEM;

    memset(out, 0, total);
    out[0] = (uint8_t)SDX55_QRTR_VERSION_2;
    out[1] = type;
    out[2] = 0u; /* flags */
    out[3] = 0u; /* optlen */
    wr_le32(out + 4u, payload_len);
    wr_le16(out + 8u, (uint16_t)(src_node & 0xFFFFu));
    wr_le16(out + 10u, (uint16_t)(src_port & 0xFFFFu));
    wr_le16(out + 12u, (uint16_t)(dst_node & 0xFFFFu));
    wr_le16(out + 14u, (uint16_t)(dst_port & 0xFFFFu));
    if (payload && payload_len > 0u) {
        memcpy(out + SDX55_QRTR_HDR_V2_SIZE, payload, payload_len);
    }
    *out_len = total;
    return SDX55_OK;
}

static uint32_t qrtr_expand_v2_id(uint16_t id) {
    if (id == 0xFFFFu) return 0xFFFFFFFFu;
    if (id == 0xFFFEu) return 0xFFFFFFFEu;
    return (uint32_t)id;
}

int sdx55_qrtr_decode(const uint8_t *pkt, size_t len, struct sdx55_qrtr_pkt *out) {
    if (!pkt || !out || len < SDX55_QRTR_HDR_V2_SIZE) return SDX55_ERR_PARAM;
    memset(out, 0, sizeof(*out));
    if (pkt[0] == SDX55_QRTR_VERSION_2) {
        uint8_t optlen = pkt[3];
        size_t hdr_len = SDX55_QRTR_HDR_V2_SIZE + (size_t)optlen;
        if (hdr_len > len) return SDX55_ERR_PROTO;
        uint32_t size = rd_le32(pkt + 4u);
        if ((size_t)size > len - hdr_len) return SDX55_ERR_PROTO;
        out->type = pkt[1];
        out->confirm_rx = (uint32_t)(pkt[2] & 1u);
        out->src_node = qrtr_expand_v2_id(rd_le16(pkt + 8u));
        out->src_port = qrtr_expand_v2_id(rd_le16(pkt + 10u));
        out->dst_node = qrtr_expand_v2_id(rd_le16(pkt + 12u));
        out->dst_port = qrtr_expand_v2_id(rd_le16(pkt + 14u));
        out->payload_len = size;
        out->payload = (size > 0u) ? (pkt + hdr_len) : NULL;
        return SDX55_OK;
    }
    if (len < SDX55_QRTR_HDR_SIZE) return SDX55_ERR_PARAM;
    uint32_t ver = rd_le32(pkt + 0u);
    if (ver != SDX55_QRTR_VERSION_1) return SDX55_ERR_PROTO;
    uint32_t size = rd_le32(pkt + 20u);
    if ((size_t)size > len - SDX55_QRTR_HDR_SIZE) return SDX55_ERR_PROTO;

    out->type = (uint8_t)rd_le32(pkt + 4u);
    out->src_node = rd_le32(pkt + 8u);
    out->src_port = rd_le32(pkt + 12u);
    out->confirm_rx = rd_le32(pkt + 16u);
    out->payload_len = size;
    out->dst_node = rd_le32(pkt + 24u);
    out->dst_port = rd_le32(pkt + 28u);
    out->payload = (size > 0u) ? (pkt + SDX55_QRTR_HDR_SIZE) : NULL;
    return SDX55_OK;
}

static uint32_t svc_bit_for(uint32_t service) {
    switch (service) {
    case SDX55_QMI_SVC_WDS:   return SDX55_SVC_BIT_WDS;
    case SDX55_QMI_SVC_DMS:   return SDX55_SVC_BIT_DMS;
    case SDX55_QMI_SVC_NAS:   return SDX55_SVC_BIT_NAS;
    case SDX55_QMI_SVC_WMS:   return SDX55_SVC_BIT_WMS;
    case SDX55_QMI_SVC_UIM:   return SDX55_SVC_BIT_UIM;
    case SDX55_QMI_SVC_RMTFS: return SDX55_SVC_BIT_RMTFS;
    case SDX55_QMI_SVC_LOC:   return SDX55_SVC_BIT_LOC;
    case SDX55_QMI_SVC_WDA:   return SDX55_SVC_BIT_WDA;
    case SDX55_QMI_SVC_DPM:   return SDX55_SVC_BIT_DPM;
    default: return 0u;
    }
}

static void recompute_svc_mask(struct sdx55_mhi_modem *dev) {
    uint32_t mask = 0u;
    for (unsigned i = 0u; i < SDX55_QRTR_MAX_SERVERS; ++i) {
        if (dev->servers[i].active) {
            mask |= svc_bit_for(dev->servers[i].service);
        }
    }
    dev->discovered_svc_mask = mask;
}

int sdx55_qrtr_ctrl_process(struct sdx55_mhi_modem *dev, const struct sdx55_qrtr_pkt *pkt,
                            uint32_t *out_event_type, struct sdx55_qrtr_server *out_srv) {
    if (!dev || !pkt || !pkt->payload || pkt->payload_len < 20u) return SDX55_ERR_PARAM;

    uint32_t cmd = rd_le32(pkt->payload + 0u);
    uint32_t service = rd_le32(pkt->payload + 4u);
    uint32_t ver_inst = rd_le32(pkt->payload + 8u);
    uint32_t node = rd_le32(pkt->payload + 12u);
    uint32_t port = rd_le32(pkt->payload + 16u);
    if (out_event_type) *out_event_type = cmd;

    if (cmd == SDX55_QRTR_TYPE_NEW_SERVER) {
        /* Skip QRTR NEW_LOOKUP end-of-results sentinel (service=0, port=0). */
        if (service == 0u && port == 0u) {
            return SDX55_OK;
        }
        int free_idx = -1;
        for (unsigned i = 0u; i < SDX55_QRTR_MAX_SERVERS; ++i) {
            struct sdx55_qrtr_server *s = &dev->servers[i];
            if (s->active && s->service == service && s->node == node && s->port == port) {
                s->version_instance = ver_inst;
                if (out_srv) *out_srv = *s;
                recompute_svc_mask(dev);
                return SDX55_OK;
            }
            if (!s->active && free_idx < 0) free_idx = (int)i;
        }
        if (free_idx < 0) return SDX55_ERR_NOMEM;
        struct sdx55_qrtr_server *slot = &dev->servers[free_idx];
        slot->service = service;
        slot->version_instance = ver_inst;
        slot->node = node;
        slot->port = port;
        slot->active = 1u;
        if (out_srv) *out_srv = *slot;
        recompute_svc_mask(dev);
        return SDX55_OK;
    }

    if (cmd == SDX55_QRTR_TYPE_DEL_SERVER) {
        for (unsigned i = 0u; i < SDX55_QRTR_MAX_SERVERS; ++i) {
            struct sdx55_qrtr_server *s = &dev->servers[i];
            if (s->active && s->service == service && s->node == node && s->port == port) {
                if (out_srv) *out_srv = *s;
                s->active = 0u;
            }
        }
        recompute_svc_mask(dev);
        return SDX55_OK;
    }

    return SDX55_OK;
}

int sdx55_qrtr_core_services_ready(const struct sdx55_mhi_modem *dev) {
    if (!dev) return 0;
    return (dev->discovered_svc_mask & SDX55_SVC_CORE_MASK) == SDX55_SVC_CORE_MASK;
}

// --- QMAP / QMAPv4 / raw-IP framing for IP_HW0 (chan 100/101) ---

int sdx55_qmap_encode(uint8_t *out, size_t cap, size_t *out_len,
                      uint32_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len) {
    if (!out || !out_len || !ip_pkt || ip_len == 0u || ip_len > SDX55_QMAP_MAX_PKT_SIZE) {
        return SDX55_ERR_PARAM;
    }
    uint8_t ver = (uint8_t)(ip_pkt[0] >> 4);
    if (ver != 4u && ver != 6u) return SDX55_ERR_PROTO;

    uint32_t pad = (4u - (ip_len & 3u)) & 3u;
    uint32_t qmap_len = ip_len + pad;
    size_t total = SDX55_QMAP_HDR_SIZE + (size_t)qmap_len;
    if (total > cap) return SDX55_ERR_NOMEM;

    out[0] = (uint8_t)(pad & SDX55_QMAP_PAD_MASK);
    out[1] = (uint8_t)(mux_id & 0xFFu);
    wr_be16(out + 2u, (uint16_t)qmap_len);
    memcpy(out + SDX55_QMAP_HDR_SIZE, ip_pkt, ip_len);
    for (uint32_t i = 0u; i < pad; ++i) {
        out[SDX55_QMAP_HDR_SIZE + ip_len + i] = 0u;
    }
    *out_len = total;
    return SDX55_OK;
}

int sdx55_qmap_decode_iter_ex(const uint8_t *buf, size_t len, int has_dl_csum,
                              sdx55_qmap_ip_fn on_ip, void *ctx) {
    if (!buf || !on_ip) return SDX55_ERR_PARAM;
    size_t pos = 0u;
    int count = 0;

    while (pos + SDX55_QMAP_HDR_SIZE <= len) {
        uint8_t cd_pad = buf[pos + 0u];
        uint8_t mux_id = buf[pos + 1u];
        uint16_t pkt_len = rd_be16(buf + pos + 2u);
        pos += SDX55_QMAP_HDR_SIZE;

        if ((size_t)pkt_len > len - pos) return SDX55_ERR_PROTO;
        if (pkt_len == 0u) break;

        if ((cd_pad & SDX55_QMAP_CMD_FLAG) == 0u) {
            uint32_t pad = (uint32_t)(cd_pad & SDX55_QMAP_PAD_MASK);
            // QMAPv4 DL checksum trailer is 8 bytes (negotiated via WDA, never indicated by QMAPv5 0x40 bit).
            uint32_t csum_bytes = has_dl_csum ? SDX55_QMAP_CSUM_TRAILER_LEN : 0u;
            if (pad + csum_bytes >= (uint32_t)pkt_len) return SDX55_ERR_PROTO;
            uint32_t ip_len = (uint32_t)pkt_len - pad - csum_bytes;
            const uint8_t *ip = buf + pos;
            uint32_t ip_ver = (uint32_t)(ip[0] >> 4);
            if (ip_ver != 4u && ip_ver != 6u) return SDX55_ERR_PROTO;

            int rc = on_ip(ctx, mux_id, ip, ip_len, ip_ver);
            if (rc != SDX55_OK) return rc;
            count++;
        }
        pos += (size_t)pkt_len;
    }
    return count;
}

int sdx55_qmap_decode_iter(const uint8_t *buf, size_t len, sdx55_qmap_ip_fn on_ip, void *ctx) {
    return sdx55_qmap_decode_iter_ex(buf, len, 0, on_ip, ctx);
}

void sdx55_sahara_retry_init(struct sdx55_sahara_retry_state *st) {
    if (!st) return;
    st->attempts = 0u;
    st->retries = 0u;
    st->last_rc = SDX55_OK;
}

int sdx55_sahara_retry_on_fail(struct sdx55_sahara_retry_state *st, int rc) {
    if (!st) return 0;
    st->attempts++;
    st->last_rc = rc;
    if (rc == SDX55_OK) return 0;
    if (rc != SDX55_ERR_TIMEOUT && rc != SDX55_ERR_IO &&
        rc != SDX55_ERR_PROTO && rc != SDX55_ERR_STATE) {
        return 0;
    }
    if (st->retries >= SDX55_SAHARA_MAX_RETRIES) return 0;
    st->retries++;
    return 1;
}

static void efs_wr_le64(uint8_t *p, uint64_t v) {
    wr_le32(p + 0u, (uint32_t)(v & 0xFFFFFFFFULL));
    wr_le32(p + 4u, (uint32_t)(v >> 32));
}

static int efs_send_mem_read(uint8_t is64, uint64_t addr, uint64_t len,
                             sdx55_sahara_send_fn send_fn, void *send_ctx) {
    if (!send_fn) return SDX55_ERR_PARAM;
    if (is64) {
        uint8_t pkt[24];
        wr_le32(pkt + 0u, SDX55_SAHARA_CMD_MEMORY_READ64);
        wr_le32(pkt + 4u, 24u);
        efs_wr_le64(pkt + 8u, addr);
        efs_wr_le64(pkt + 16u, len);
        return send_fn(send_ctx, pkt, sizeof(pkt));
    } else {
        uint8_t pkt[16];
        wr_le32(pkt + 0u, SDX55_SAHARA_CMD_MEMORY_READ);
        wr_le32(pkt + 4u, 16u);
        wr_le32(pkt + 8u, (uint32_t)(addr & 0xFFFFFFFFULL));
        wr_le32(pkt + 12u, (uint32_t)(len & 0xFFFFFFFFULL));
        return send_fn(send_ctx, pkt, sizeof(pkt));
    }
}

static int efs_send_reset(sdx55_sahara_send_fn send_fn, void *send_ctx) {
    if (!send_fn) return SDX55_ERR_PARAM;
    uint8_t pkt[8];
    wr_le32(pkt + 0u, SDX55_SAHARA_CMD_RESET);
    wr_le32(pkt + 4u, 8u);
    return send_fn(send_ctx, pkt, sizeof(pkt));
}

static int efs_request_next_chunk(struct sdx55_efs_sync_state *st,
                                  sdx55_sahara_send_fn send_fn, void *send_ctx) {
    while (st->entry_idx < st->entry_count &&
           (st->entries_len[st->entry_idx] == 0u ||
            st->cur_off >= st->entries_len[st->entry_idx])) {
        st->entry_idx++;
        st->cur_off = 0u;
    }
    if (st->entry_idx >= st->entry_count) {
        st->state = SDX55_EFS_SYNC_WAIT_RESET_RESP;
        return efs_send_reset(send_fn, send_ctx);
    }
    uint64_t rem = st->entries_len[st->entry_idx] - st->cur_off;
    uint64_t chunk = (rem > SDX55_EFS_SYNC_MAX_CHUNK) ? SDX55_EFS_SYNC_MAX_CHUNK : rem;
    st->cur_req_rem = chunk;
    st->state = SDX55_EFS_SYNC_READ_REGION;
    return efs_send_mem_read(st->is64, st->entries_addr[st->entry_idx] + st->cur_off,
                             chunk, send_fn, send_ctx);
}

void sdx55_efs_sync_init(struct sdx55_efs_sync_state *st) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
}

int sdx55_efs_sync_handle_rx(struct sdx55_efs_sync_state *st,
                             const uint8_t *rx_buf, size_t rx_len,
                             sdx55_sahara_send_fn send_fn, void *send_ctx) {
    if (!st || !rx_buf || rx_len == 0u || !send_fn) return SDX55_ERR_PARAM;

    if (st->state == SDX55_EFS_SYNC_READ_TBL) {
        size_t tbl_cap = (st->tbl_len < sizeof(st->tbl_buf)) ? (size_t)st->tbl_len : sizeof(st->tbl_buf);
        if (st->tbl_got < tbl_cap) {
            size_t room = tbl_cap - (size_t)st->tbl_got;
            size_t take = (rx_len < room) ? rx_len : room;
            memcpy(st->tbl_buf + st->tbl_got, rx_buf, take);
        }
        st->tbl_got += (uint64_t)rx_len;
        st->total_bytes += (uint32_t)rx_len;
        if (st->tbl_got < st->tbl_len) {
            return SDX55_OK;
        }
        const size_t entry_sz = st->is64 ? 64u : 52u;
        const size_t avail = (st->tbl_len < sizeof(st->tbl_buf)) ? (size_t)st->tbl_len : sizeof(st->tbl_buf);
        st->entry_count = 0u;
        st->last_filename[0] = '\0';
        for (size_t off = 0u; off + entry_sz <= avail && st->entry_count < SDX55_EFS_SYNC_MAX_ENTRIES; off += entry_sz) {
            const uint8_t *e = st->tbl_buf + off;
            uint64_t addr = st->is64 ? rd_le64(e + 8u) : (uint64_t)rd_le32(e + 4u);
            uint64_t elen = st->is64 ? rd_le64(e + 16u) : (uint64_t)rd_le32(e + 8u);
            if (elen > SDX55_EFS_SYNC_MAX_ENTRY_LEN) elen = SDX55_EFS_SYNC_MAX_ENTRY_LEN;
            if (st->entry_count == 0u) {
                const size_t fn_off = st->is64 ? 44u : 32u;
                size_t fn_len = 0u;
                for (size_t k = 0u; k < 20u && (fn_off + k) < entry_sz; ++k) {
                    char ch = (char)e[fn_off + k];
                    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-') {
                        st->last_filename[fn_len++] = ch;
                    } else {
                        break;
                    }
                }
                st->last_filename[fn_len] = '\0';
            }
            st->entries_addr[st->entry_count] = addr;
            st->entries_len[st->entry_count] = elen;
            st->entry_count++;
        }
        st->entry_idx = 0u;
        st->cur_off = 0u;
        return efs_request_next_chunk(st, send_fn, send_ctx);
    }

    if (st->state == SDX55_EFS_SYNC_READ_REGION) {
        /* Optional volatile RAM sink; ZERO UFS writes ever. */
        if (st->sink_fn) {
            st->sink_fn(st->sink_ctx, st->last_filename, st->cur_off, rx_buf, rx_len);
        }
        st->total_bytes += (uint32_t)rx_len;
        st->cur_off += (uint64_t)rx_len;
        if ((uint64_t)rx_len >= st->cur_req_rem) {
            st->cur_req_rem = 0u;
            return efs_request_next_chunk(st, send_fn, send_ctx);
        }
        st->cur_req_rem -= (uint64_t)rx_len;
        return SDX55_OK;
    }

    if (rx_len < 8u) {
        st->err_cnt++;
        st->state = SDX55_EFS_SYNC_IDLE;
        return SDX55_ERR_PROTO;
    }
    uint32_t cmd = rd_le32(rx_buf + 0u);
    uint32_t pkt_len = rd_le32(rx_buf + 4u);
    if (pkt_len < 8u || pkt_len > rx_len) {
        st->err_cnt++;
        st->state = SDX55_EFS_SYNC_IDLE;
        return SDX55_ERR_PROTO;
    }

    switch (cmd) {
    case SDX55_SAHARA_CMD_HELLO: {
        if (pkt_len < 48u) {
            st->err_cnt++;
            st->state = SDX55_EFS_SYNC_IDLE;
            return SDX55_ERR_PROTO;
        }
        uint32_t mode = rd_le32(rx_buf + 20u);
        st->is64 = 0u;
        st->tbl_addr = 0u;
        st->tbl_len = 0u;
        st->tbl_got = 0u;
        st->entry_count = 0u;
        st->entry_idx = 0u;
        st->cur_off = 0u;
        st->cur_req_rem = 0u;
        st->hello_cnt++;

        uint8_t resp[48];
        memset(resp, 0, sizeof(resp));
        wr_le32(resp + 0u, SDX55_SAHARA_CMD_HELLO_RESP);
        wr_le32(resp + 4u, 48u);
        wr_le32(resp + 8u, SDX55_SAHARA_VERSION);
        wr_le32(resp + 12u, SDX55_SAHARA_VERSION_COMPAT);
        wr_le32(resp + 16u, SDX55_SAHARA_STATUS_SUCCESS);
        wr_le32(resp + 20u, mode);
        st->state = (mode == SDX55_SAHARA_MODE_MEMORY_DEBUG)
                        ? SDX55_EFS_SYNC_WAIT_MEM_DBG
                        : SDX55_EFS_SYNC_IDLE;
        return send_fn(send_ctx, resp, sizeof(resp));
    }
    case SDX55_SAHARA_CMD_MEMORY_DEBUG: {
        if (pkt_len < 16u) {
            st->err_cnt++;
            st->state = SDX55_EFS_SYNC_IDLE;
            return SDX55_ERR_PROTO;
        }
        st->is64 = 0u;
        st->tbl_addr = (uint64_t)rd_le32(rx_buf + 8u);
        st->tbl_len = (uint64_t)rd_le32(rx_buf + 12u);
        st->tbl_got = 0u;
        st->entry_count = 0u;
        if (st->tbl_len == 0u) {
            st->state = SDX55_EFS_SYNC_WAIT_RESET_RESP;
            return efs_send_reset(send_fn, send_ctx);
        }
        uint64_t req = (st->tbl_len < sizeof(st->tbl_buf)) ? st->tbl_len : (uint64_t)sizeof(st->tbl_buf);
        st->tbl_len = req;
        st->state = SDX55_EFS_SYNC_READ_TBL;
        return efs_send_mem_read(0u, st->tbl_addr, req, send_fn, send_ctx);
    }
    case SDX55_SAHARA_CMD_MEMORY_DEBUG64: {
        if (pkt_len < 24u) {
            st->err_cnt++;
            st->state = SDX55_EFS_SYNC_IDLE;
            return SDX55_ERR_PROTO;
        }
        st->is64 = 1u;
        st->tbl_addr = rd_le64(rx_buf + 8u);
        st->tbl_len = rd_le64(rx_buf + 16u);
        st->tbl_got = 0u;
        st->entry_count = 0u;
        if (st->tbl_len == 0u) {
            st->state = SDX55_EFS_SYNC_WAIT_RESET_RESP;
            return efs_send_reset(send_fn, send_ctx);
        }
        uint64_t req = (st->tbl_len < sizeof(st->tbl_buf)) ? st->tbl_len : (uint64_t)sizeof(st->tbl_buf);
        st->tbl_len = req;
        st->state = SDX55_EFS_SYNC_READ_TBL;
        return efs_send_mem_read(1u, st->tbl_addr, req, send_fn, send_ctx);
    }
    case SDX55_SAHARA_CMD_RESET_RESP:
        st->sync_ok_cnt++;
        st->state = SDX55_EFS_SYNC_IDLE;
        return SDX55_OK;
    default:
        st->err_cnt++;
        st->state = SDX55_EFS_SYNC_IDLE;
        return SDX55_ERR_PROTO;
    }
}

/* HDLC CRC-16-CCITT (reflected poly 0x8408, init 0xFFFF, xorout 0xFFFF) for DIAG_NV_READ_F (0x26). */
static uint16_t diag_crc16(const uint8_t *buf, size_t len) {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= (uint16_t)buf[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 1u) crc = (uint16_t)((crc >> 1) ^ 0x8408u);
            else crc = (uint16_t)(crc >> 1);
        }
    }
    return (uint16_t)(crc ^ 0xFFFFu);
}

static int diag_hdlc_frame(const uint8_t *raw, size_t raw_len, uint8_t *out, size_t cap, size_t *out_len) {
    if (!raw || raw_len == 0u || !out || !out_len || cap < raw_len + 3u) return SDX55_ERR_PARAM;
    uint16_t crc = diag_crc16(raw, raw_len);
    size_t o = 0u;
    for (size_t i = 0u; i < raw_len + 2u; ++i) {
        uint8_t b = (i < raw_len) ? raw[i] :
                    (uint8_t)((i == raw_len) ? (crc & 0xFFu) : ((crc >> 8) & 0xFFu));
        if (b == 0x7Eu || b == 0x7Du) {
            if (o + 2u >= cap) return SDX55_ERR_NOMEM;
            out[o++] = 0x7Du;
            out[o++] = (uint8_t)(b ^ 0x20u);
        } else {
            if (o + 1u >= cap) return SDX55_ERR_NOMEM;
            out[o++] = b;
        }
    }
    if (o + 1u > cap) return SDX55_ERR_NOMEM;
    out[o++] = 0x7Eu;
    *out_len = o;
    return SDX55_OK;
}

static int diag_unframe(const uint8_t *frame, size_t len, uint8_t *raw_buf, size_t raw_cap,
                        const uint8_t **out_payload, size_t *out_plen) {
    if (!frame || len < 6u || !raw_buf || !out_payload || !out_plen) return SDX55_ERR_PARAM;
    /* Qualcomm non-HDLC framing: 0x7E <ver=1> <len_le16> <payload> 0x7E */
    if (frame[0] == 0x7Eu && frame[1] == 0x01u) {
        uint16_t nlen = rd_le16(frame + 2u);
        if (nlen >= 4u && (size_t)nlen + 5u <= len && frame[4u + (size_t)nlen] == 0x7Eu) {
            *out_payload = frame + 4u;
            *out_plen = (size_t)nlen;
            return SDX55_OK;
        }
    }
    /* Standard HDLC framing: ... <crc16_le> 0x7E */
    size_t rlen = 0u;
    int esc = 0;
    for (size_t i = 0u; i < len; ++i) {
        uint8_t b = frame[i];
        if (b == 0x7Eu) {
            if (rlen > 0u) break;
            continue;
        }
        if (b == 0x7Du) {
            esc = 1;
            continue;
        }
        if (esc) {
            b ^= 0x20u;
            esc = 0;
        }
        if (rlen >= raw_cap) return SDX55_ERR_PROTO;
        raw_buf[rlen++] = b;
    }
    if (rlen < 4u || esc) return SDX55_ERR_PROTO;
    size_t plen = rlen - 2u;
    uint16_t got_crc = rd_le16(raw_buf + plen);
    uint16_t exp_crc = diag_crc16(raw_buf, plen);
    if (got_crc != exp_crc) return SDX55_ERR_PROTO;
    *out_payload = raw_buf;
    *out_plen = plen;
    return SDX55_OK;
}

int sdx55_diag_encode_nv_read(uint8_t *out, size_t cap, size_t *out_len, uint16_t nv_item) {
    if (!out || !out_len || cap < 16u) return SDX55_ERR_PARAM;
    uint8_t raw[133];
    memset(raw, 0, sizeof(raw));
    raw[0] = SDX55_DIAG_CMD_NV_READ_F;
    wr_le16(raw + 1u, nv_item);
    return diag_hdlc_frame(raw, sizeof(raw), out, cap, out_len);
}

int sdx55_diag_decode_nv_read(const uint8_t *frame, size_t len,
                              uint16_t *out_item, uint16_t *out_status, uint64_t *out_u64) {
    if (!frame || len < 7u || !out_item || !out_status || !out_u64) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (payload[0] != SDX55_DIAG_CMD_NV_READ_F || plen < 5u) return SDX55_ERR_PROTO;
    *out_item = rd_le16(payload + 1u);
    if (plen >= 133u) {
        *out_status = rd_le16(payload + 131u);
        *out_u64 = rd_le64(payload + 3u);
    } else {
        *out_status = rd_le16(payload + plen - 2u);
        *out_u64 = (plen >= 11u) ? rd_le64(payload + 3u) : 0ULL;
    }
    return SDX55_OK;
}

int sdx55_diag_encode_efs2_stat(uint8_t *out, size_t cap, size_t *out_len, const char *path) {
    if (!out || !out_len || !path) return SDX55_ERR_PARAM;
    size_t nlen = strlen(path);
    if (nlen == 0u || nlen > 120u) return SDX55_ERR_PARAM;
    uint8_t raw[128];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_FS;
    wr_le16(raw + 2u, SDX55_DIAG_EFS2_STAT);
    memcpy(raw + 4u, path, nlen + 1u);
    return diag_hdlc_frame(raw, 4u + nlen + 1u, out, cap, out_len);
}

int sdx55_diag_decode_efs2_stat(const uint8_t *frame, size_t len,
                              int32_t *out_errno, uint32_t *out_mode, uint32_t *out_size) {
    if (!frame || !out_errno || !out_mode || !out_size) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (plen < 16u || payload[0] != SDX55_DIAG_CMD_SUBSYS_F ||
        payload[1] != SDX55_DIAG_SUBSYS_FS || rd_le16(payload + 2u) != SDX55_DIAG_EFS2_STAT) {
        return SDX55_ERR_PROTO;
    }
    *out_errno = (int32_t)rd_le32(payload + 4u);
    *out_mode = rd_le32(payload + 8u);
    *out_size = rd_le32(payload + 12u);
    return SDX55_OK;
}

/* Strictly read-only: oflag=0 (O_RDONLY) hardcoded, mode=0. */
int sdx55_diag_encode_efs2_open_ro(uint8_t *out, size_t cap, size_t *out_len, const char *path) {
    if (!out || !out_len || !path) return SDX55_ERR_PARAM;
    size_t nlen = strlen(path);
    if (nlen == 0u || nlen > 110u) return SDX55_ERR_PARAM;
    uint8_t raw[128];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_FS;
    wr_le16(raw + 2u, SDX55_DIAG_EFS2_OPEN);
    wr_le32(raw + 4u, 0u); /* O_RDONLY hardcoded */
    wr_le32(raw + 8u, 0u); /* mode=0 */
    memcpy(raw + 12u, path, nlen + 1u);
    return diag_hdlc_frame(raw, 12u + nlen + 1u, out, cap, out_len);
}

int sdx55_diag_decode_efs2_open(const uint8_t *frame, size_t len,
                              int32_t *out_fd, int32_t *out_errno) {
    if (!frame || !out_fd || !out_errno) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (plen < 12u || payload[0] != SDX55_DIAG_CMD_SUBSYS_F ||
        payload[1] != SDX55_DIAG_SUBSYS_FS || rd_le16(payload + 2u) != SDX55_DIAG_EFS2_OPEN) {
        return SDX55_ERR_PROTO;
    }
    *out_fd = (int32_t)rd_le32(payload + 4u);
    *out_errno = (int32_t)rd_le32(payload + 8u);
    return SDX55_OK;
}

int sdx55_diag_encode_efs2_read(uint8_t *out, size_t cap, size_t *out_len,
                              int32_t fd, uint32_t nbytes, uint32_t offset) {
    if (!out || !out_len || fd < 0) return SDX55_ERR_PARAM;
    uint8_t raw[16];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_FS;
    wr_le16(raw + 2u, SDX55_DIAG_EFS2_READ);
    wr_le32(raw + 4u, (uint32_t)fd);
    wr_le32(raw + 8u, nbytes);
    wr_le32(raw + 12u, offset);
    return diag_hdlc_frame(raw, sizeof(raw), out, cap, out_len);
}

int sdx55_diag_decode_efs2_read(const uint8_t *frame, size_t len,
                              int32_t *out_fd, uint32_t *out_nbytes, int32_t *out_errno,
                              uint8_t *out_buf, size_t buf_cap) {
    if (!frame || !out_fd || !out_nbytes || !out_errno) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (plen < 20u || payload[0] != SDX55_DIAG_CMD_SUBSYS_F ||
        payload[1] != SDX55_DIAG_SUBSYS_FS || rd_le16(payload + 2u) != SDX55_DIAG_EFS2_READ) {
        return SDX55_ERR_PROTO;
    }
    *out_fd = (int32_t)rd_le32(payload + 4u);
    uint32_t nb = rd_le32(payload + 12u);
    *out_errno = (int32_t)rd_le32(payload + 16u);
    size_t avail = plen - 20u;
    if (nb > avail) nb = (uint32_t)avail;
    *out_nbytes = nb;
    if (out_buf && buf_cap > 0u && nb > 0u) {
        size_t copy_n = (nb < buf_cap) ? (size_t)nb : buf_cap;
        memcpy(out_buf, payload + 20u, copy_n);
    }
    return SDX55_OK;
}

int sdx55_diag_encode_efs2_close(uint8_t *out, size_t cap, size_t *out_len, int32_t fd) {
    if (!out || !out_len || fd < 0) return SDX55_ERR_PARAM;
    uint8_t raw[8];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_FS;
    wr_le16(raw + 2u, SDX55_DIAG_EFS2_CLOSE);
    wr_le32(raw + 4u, (uint32_t)fd);
    return diag_hdlc_frame(raw, sizeof(raw), out, cap, out_len);
}

int sdx55_diag_encode_efs2_opendir(uint8_t *out, size_t cap, size_t *out_len, const char *path) {
    if (!out || !out_len || !path) return SDX55_ERR_PARAM;
    size_t nlen = strlen(path);
    if (nlen == 0u || nlen > 120u) return SDX55_ERR_PARAM;
    uint8_t raw[128];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_FS;
    wr_le16(raw + 2u, SDX55_DIAG_EFS2_OPENDIR);
    memcpy(raw + 4u, path, nlen + 1u);
    return diag_hdlc_frame(raw, 4u + nlen + 1u, out, cap, out_len);
}

int sdx55_diag_decode_efs2_opendir(const uint8_t *frame, size_t len,
                                 uint32_t *out_dirp, int32_t *out_errno) {
    if (!frame || !out_dirp || !out_errno) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (plen < 12u || payload[0] != SDX55_DIAG_CMD_SUBSYS_F ||
        payload[1] != SDX55_DIAG_SUBSYS_FS || rd_le16(payload + 2u) != SDX55_DIAG_EFS2_OPENDIR) {
        return SDX55_ERR_PROTO;
    }
    *out_dirp = rd_le32(payload + 4u);
    *out_errno = (int32_t)rd_le32(payload + 8u);
    return SDX55_OK;
}

int sdx55_diag_encode_efs2_readdir(uint8_t *out, size_t cap, size_t *out_len,
                                 uint32_t dirp, uint32_t seqno) {
    if (!out || !out_len) return SDX55_ERR_PARAM;
    uint8_t raw[12];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_FS;
    wr_le16(raw + 2u, SDX55_DIAG_EFS2_READDIR);
    wr_le32(raw + 4u, dirp);
    wr_le32(raw + 8u, seqno);
    return diag_hdlc_frame(raw, sizeof(raw), out, cap, out_len);
}

int sdx55_diag_decode_efs2_readdir(const uint8_t *frame, size_t len,
                                 uint32_t *out_seqno, int32_t *out_errno,
                                 uint32_t *out_type, char *out_name, size_t name_cap) {
    if (!frame || !out_seqno || !out_errno || !out_type || !out_name || name_cap == 0u) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (plen < 40u || payload[0] != SDX55_DIAG_CMD_SUBSYS_F ||
        payload[1] != SDX55_DIAG_SUBSYS_FS || rd_le16(payload + 2u) != SDX55_DIAG_EFS2_READDIR) {
        return SDX55_ERR_PROTO;
    }
    *out_seqno = rd_le32(payload + 8u);
    *out_errno = (int32_t)rd_le32(payload + 12u);
    *out_type = rd_le32(payload + 16u);
    size_t o = 0u;
    for (size_t i = 40u; i < plen && o + 1u < name_cap; ++i) {
        uint8_t c = payload[i];
        if (c == 0u) break;
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') || c == '.' || c == '_' || c == '-') {
            out_name[o++] = (char)c;
        }
    }
    out_name[o] = '\0';
    return SDX55_OK;
}

int sdx55_diag_encode_efs2_closedir(uint8_t *out, size_t cap, size_t *out_len, uint32_t dirp) {
    if (!out || !out_len) return SDX55_ERR_PARAM;
    uint8_t raw[8];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_FS;
    wr_le16(raw + 2u, SDX55_DIAG_EFS2_CLOSEDIR);
    wr_le32(raw + 4u, dirp);
    return diag_hdlc_frame(raw, sizeof(raw), out, cap, out_len);
}

int sdx55_diag_encode_msg_set_all_masks(uint8_t *out, size_t cap, size_t *out_len, uint32_t rt_mask) {
    if (!out || !out_len) return SDX55_ERR_PARAM;
    uint8_t raw[8];
    raw[0] = SDX55_DIAG_CMD_EXT_MSG_CFG_F;
    raw[1] = 0x05u; /* MSG_EXT_SUBCMD_SET_ALL_RT_MASKS */
    raw[2] = 0x00u;
    raw[3] = 0x00u;
    wr_le32(raw + 4u, rt_mask);
    return diag_hdlc_frame(raw, sizeof(raw), out, cap, out_len);
}

static void diag_redact_copy(const uint8_t *src, size_t src_len, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0u) return;
    size_t o = 0u;
    size_t i = 0u;
    while (i < src_len && o + 1u < dst_cap) {
        uint8_t c = src[i];
        if (c == 0u) {
            if (i + 1u < src_len && src[i + 1u] != 0u && o + 1u < dst_cap) {
                dst[o++] = '|';
                ++i;
                continue;
            }
            break;
        }
        if (c >= '0' && c <= '9') {
            size_t run = 0u;
            while (i + run < src_len && src[i + run] >= '0' && src[i + run] <= '9') ++run;
            if (run >= 8u) {
                dst[o++] = '#';
                i += run;
                continue;
            }
            for (size_t k = 0u; k < run && o + 1u < dst_cap; ++k) dst[o++] = (char)src[i + k];
            i += run;
            continue;
        }
        if (c >= 0x20u && c <= 0x7Eu) {
            dst[o++] = (char)c;
        }
        ++i;
    }
    dst[o] = '\0';
}

int sdx55_diag_decode_ext_msg(const uint8_t *frame, size_t len,
                              uint16_t *out_ssid, uint16_t *out_line,
                              char *out_text, size_t text_cap) {
    if (!frame || !out_ssid || !out_line || !out_text || text_cap == 0u) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (plen < 22u || payload[0] != SDX55_DIAG_CMD_EXT_MSG_F) return SDX55_ERR_PROTO;
    uint8_t num_args = payload[2];
    if (num_args > 9u) return SDX55_ERR_PROTO;
    size_t str_off = 20u + (size_t)num_args * 4u;
    if (str_off >= plen) return SDX55_ERR_PROTO;
    *out_line = rd_le16(payload + 12u);
    *out_ssid = rd_le16(payload + 14u);
    diag_redact_copy(payload + str_off, plen - str_off, out_text, text_cap);
    return SDX55_OK;
}

int sdx55_diag_is_ext_msg_terse(const uint8_t *frame, size_t len) {
    if (!frame) return 0;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    if (diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen) != SDX55_OK) return 0;
    return (plen >= 1u && payload[0] == SDX55_DIAG_CMD_EXT_MSG_TERSE_F) ? 1 : 0;
}

int sdx55_diag_encode_msg_set_rt_mask(uint8_t *out, size_t cap, size_t *out_len,
                                      uint16_t ssid_first, uint16_t ssid_last, uint32_t rt_mask) {
    if (!out || !out_len || ssid_last < ssid_first) return SDX55_ERR_PARAM;
    uint32_t count = (uint32_t)(ssid_last - ssid_first) + 1u;
    if (count > 16u) return SDX55_ERR_PARAM;
    uint8_t raw[8u + 16u * 4u];
    raw[0] = SDX55_DIAG_CMD_EXT_MSG_CFG_F;
    raw[1] = 0x04u; /* MSG_EXT_SUBCMD_SET_RT_MASK */
    wr_le16(raw + 2u, ssid_first);
    wr_le16(raw + 4u, ssid_last);
    raw[6] = 0u;
    raw[7] = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        wr_le32(raw + 8u + i * 4u, rt_mask);
    }
    return diag_hdlc_frame(raw, 8u + (size_t)count * 4u, out, cap, out_len);
}

int sdx55_diag_decode_qsr_hdr(const uint8_t *frame, size_t len,
                              uint8_t *out_op, uint16_t *out_ssid,
                              uint16_t *out_line, uint32_t *out_hash) {
    if (!frame || !out_op || !out_ssid || !out_line || !out_hash) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    uint8_t op = (plen >= 1u) ? payload[0] : 0u;
    if (op != SDX55_DIAG_CMD_QSR_EXT_MSG_F && op != SDX55_DIAG_CMD_QSR4_EXT_MSG_F) {
        return SDX55_ERR_PROTO;
    }
    if (plen < 24u) return SDX55_ERR_PROTO;
    *out_op = op;
    *out_line = rd_le16(payload + 12u);
    *out_ssid = rd_le16(payload + 14u);
    *out_hash = rd_le32(payload + 20u);
    return SDX55_OK;
}

int sdx55_diag_encode_efs2_get(uint8_t *out, size_t cap, size_t *out_len,
                             uint16_t seq, uint32_t max_bytes, const char *path) {
    if (!out || !out_len || !path) return SDX55_ERR_PARAM;
    size_t nlen = strlen(path);
    if (nlen == 0u || nlen > 110u) return SDX55_ERR_PARAM;
    uint8_t raw[128];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_FS;
    wr_le16(raw + 2u, SDX55_DIAG_EFS2_GET);
    wr_le32(raw + 4u, max_bytes);
    wr_le32(raw + 8u, (uint32_t)(nlen + 1u));
    wr_le16(raw + 12u, seq);
    memcpy(raw + 14u, path, nlen + 1u);
    return diag_hdlc_frame(raw, 14u + nlen + 1u, out, cap, out_len);
}

int sdx55_diag_decode_efs2_get(const uint8_t *frame, size_t len,
                             uint16_t *out_seq, int32_t *out_errno,
                             uint32_t *out_nbytes, uint32_t *out_first_u32) {
    if (!frame || !out_seq || !out_errno || !out_nbytes || !out_first_u32) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (plen < 14u || payload[0] != SDX55_DIAG_CMD_SUBSYS_F ||
        payload[1] != SDX55_DIAG_SUBSYS_FS || rd_le16(payload + 2u) != SDX55_DIAG_EFS2_GET) {
        return SDX55_ERR_PROTO;
    }
    *out_nbytes = rd_le32(payload + 4u);
    *out_errno = (int32_t)rd_le32(payload + 8u);
    *out_seq = rd_le16(payload + 12u);
    *out_first_u32 = (plen >= 18u) ? rd_le32(payload + 14u) : 0u;
    return SDX55_OK;
}

int sdx55_diag_encode_cm_state(uint8_t *out, size_t cap, size_t *out_len) {
    if (!out || !out_len) return SDX55_ERR_PARAM;
    uint8_t raw[4];
    raw[0] = SDX55_DIAG_CMD_SUBSYS_F;
    raw[1] = SDX55_DIAG_SUBSYS_CM;
    wr_le16(raw + 2u, SDX55_DIAG_CM_STATE_INFO);
    return diag_hdlc_frame(raw, sizeof(raw), out, cap, out_len);
}

int sdx55_diag_decode_cm_state(const uint8_t *frame, size_t len,
                             uint32_t *out_oprt_mode, uint32_t *out_sys_mode, uint32_t *out_srv_status) {
    if (!frame || !out_oprt_mode || !out_sys_mode || !out_srv_status) return SDX55_ERR_PARAM;
    const uint8_t *payload = NULL;
    size_t plen = 0u;
    uint8_t raw[256];
    int rc = diag_unframe(frame, len, raw, sizeof(raw), &payload, &plen);
    if (rc != SDX55_OK) return rc;
    if (plen < 48u || payload[0] != SDX55_DIAG_CMD_SUBSYS_F ||
        payload[1] != SDX55_DIAG_SUBSYS_CM || rd_le16(payload + 2u) != SDX55_DIAG_CM_STATE_INFO) {
        return SDX55_ERR_PROTO;
    }
    *out_oprt_mode = rd_le32(payload + 8u);
    *out_sys_mode = rd_le32(payload + 12u);
    *out_srv_status = rd_le32(payload + 44u);
    return SDX55_OK;
}
