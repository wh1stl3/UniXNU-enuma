// SPDX-License-Identifier: BSD-2-Clause-Patent
// SDX55M MHI v1.0, BHI/Sahara, IPCR/QRTR (DMS/NAS/WDS/UIM) & IP_HW0 QMAP/raw-IP protocol layer for enuma.
#include "Sdx55Mhi.h"
#include <string.h>

#define SDX55_MHI_POLL_LIMIT    500u
#define SDX55_SAHARA_MAX_BUF    65536u
#define SDX55_IPCR_BUF_SIZE     4096u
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

static void free_ring(struct sdx55_mhi_modem *dev, struct sdx55_mhi_ring *ring) {
    if (!ring) return;
    if (ring->pkt_bufs) {
        for (size_t i = 0; i < ring->nelem; ++i) {
            if (ring->pkt_bufs[i].cpu) {
                dev->ops->dma_free(dev->ops->ctx, &ring->pkt_bufs[i]);
            }
        }
    }
    if (ring->ring_buf.cpu) {
        dev->ops->dma_free(dev->ops->ctx, &ring->ring_buf);
    }
    memset(ring, 0, sizeof(*ring));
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
    dev->bhie_base = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_BHIE_OFFSET_REG);
    uint32_t chdboff = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_CHDBOFF_OFF);
    uint32_t erdboff = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_ERDBOFF_OFF);
    dev->chdb_base = (chdboff != 0u && chdboff != 0xFFFFFFFFu) ? chdboff : 0x0300u;
    dev->erdb_base = (erdboff != 0u && erdboff != 0xFFFFFFFFu) ? erdboff : 0x0500u;

    if (dev->bhi_base != 0u && dev->bhi_base != 0xFFFFFFFFu) {
        dev->exec_env = (enum sdx55_mhi_ee)bar0_rd32(dev, dev->bhi_base + SDX55_BHI_EXECENV_OFF);
    }
    uint32_t init_st = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_STATUS_OFF);
    if (init_st != 0xFFFFFFFFu) {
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
        size_t nelem = (i == 0u) ? SDX55_MHI_CTRL_RING_ELEMENTS : SDX55_MHI_DATA_RING_ELEMENTS;
        rc = alloc_ring(dev, &dev->ev_rings[i], nelem, 0);
        if (rc != SDX55_OK) goto fail;
        dev->ev_rings[i].db_off = dev->erdb_base + i * 8u;
        ev_c[i].intmod = 0u;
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

    // Re-read CHDBOFF/ERDBOFF after MHI_STATUS_READY so doorbell bases reflect post-AMSS BAR0 offsets.
    uint32_t chdboff = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_CHDBOFF_OFF);
    if (chdboff != 0u && chdboff != 0xFFFFFFFFu && chdboff != 0xDEADBEEFu && chdboff < 0x100000u) {
        dev->chdb_base = chdboff;
    }
    uint32_t erdboff = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_ERDBOFF_OFF);
    if (erdboff != 0u && erdboff != 0xFFFFFFFFu && erdboff != 0xDEADBEEFu && erdboff < 0x100000u) {
        dev->erdb_base = erdboff;
        for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
            dev->ev_rings[i].db_off = dev->erdb_base + i * 8u;
        }
    }

    uint64_t ctrl_base = dev->chan_ctxt_buf.iova;
    uint64_t ctrl_limit = dev->chan_ctxt_buf.iova + (uint64_t)dev->chan_ctxt_buf.size - 1u;
    extend_iova_range(&ctrl_base, &ctrl_limit, &dev->ev_ctxt_buf);
    extend_iova_range(&ctrl_base, &ctrl_limit, &dev->cmd_ctxt_buf);
    extend_iova_range(&ctrl_base, &ctrl_limit, &dev->cmd_ring.ring_buf);
    for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
        extend_iova_range(&ctrl_base, &ctrl_limit, &dev->ev_rings[i].ring_buf);
    }

    // Choose MHIDATABASE/LIMIT strictly disjoint from [ctrl_base, ctrl_limit].
    uint64_t data_base = 0ULL;
    uint64_t data_limit = 0xFFFFFFFFULL;
    if (ctrl_limit < 0xFFFFFFFFULL) {
        if ((0xFFFFFFFFULL - ctrl_limit) >= ctrl_base) {
            data_base = ctrl_limit + 1ULL;
            data_limit = 0xFFFFFFFFULL;
        } else {
            data_base = 0ULL;
            data_limit = ctrl_base - 1ULL;
        }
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

    // RMW MHICFG (0x10): clear NHWER [31:24] to 0 (all SW event rings, matching Linux mhi_init_mmio()),
    // set NER [23:16] and NCH [7:0], and preserve device-reported NHWCH [15:8].
    uint32_t cfg = bar0_rd32(dev, dev->mhi_base + SDX55_MHI_CFG_OFF);
    cfg = (cfg & 0x0000FF00u) |
          (((uint32_t)SDX55_MHI_NUM_EVENT_RINGS & 0xFFu) << 16) |
          ((uint32_t)SDX55_MHI_MAX_CHANNELS & 0xFFu);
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
            struct sdx55_mhi_ev_ctxt *ev_c = (struct sdx55_mhi_ev_ctxt *)dev->ev_ctxt_buf.cpu;
            for (uint32_t er = 0u; er < SDX55_MHI_NUM_EVENT_RINGS; ++er) {
                ring_doorbell(dev, dev->ev_rings[er].db_off, ev_c[er].wp);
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
    int rc = sdx55_mhi_wait_exec_env(dev, SDX55_MHI_EE_AMSS, timeout_polls);
    if (rc != SDX55_OK) return rc;
    return sdx55_mhi_reset_and_ready(dev);
}

int sdx55_bhi_load_image(struct sdx55_mhi_modem *dev, const void *image, size_t size) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized || !image || size == 0u) return SDX55_ERR_PARAM;
    if (dev->bhi_base == 0u || dev->bhi_base == 0xFFFFFFFFu) return SDX55_ERR_STATE;

    struct sdx55_dma_buf img_buf = { 0 };
    rc = dev->ops->dma_alloc(dev->ops->ctx, size, &img_buf);
    if (rc != SDX55_OK) return rc;
    dma_copy_to(img_buf.cpu, image, size);
    dma_sync_range(dev, img_buf.cpu, size);

    dev->last_bhi_status = 0u;
    dev->last_bhi_errcode = 0u;

    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_IMGADDR_LOW_OFF, (uint32_t)img_buf.iova);
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_IMGADDR_HIGH_OFF, (uint32_t)(img_buf.iova >> 32));
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_IMGSIZE_OFF, (uint32_t)size);
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_INTVEC_OFF, 0u);
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_STATUS_OFF, 0u);
    bar0_wr32(dev, dev->bhi_base + SDX55_BHI_IMGTXDB_OFF, 1u);

    int done = 0;
    for (unsigned i = 0u; i < SDX55_MHI_POLL_LIMIT; ++i) {
        uint32_t st = bar0_rd32(dev, dev->bhi_base + SDX55_BHI_STATUS_OFF);
        dev->last_bhi_status = st;
        if (st == 0xFFFFFFFFu) {
            dev->last_bhi_errcode = 0xFFFFFFFFu;
            dev->ops->dma_free(dev->ops->ctx, &img_buf);
            return SDX55_ERR_IO;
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

    return sdx55_mhi_wait_exec_env(dev, SDX55_MHI_EE_SBL, SDX55_MHI_POLL_LIMIT);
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
        uint32_t more_pending = rd_le32(rx_buf + 8u);
        dev->sahara.images_completed++;
        dev->sahara.image_done = (more_pending == 0u) ? 1 : 0;
        return SDX55_OK;
    }
    case SDX55_SAHARA_CMD_CMD_READY:
        dev->sahara.cmd_ready = 1;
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

    int rc = alloc_ring(dev, ring, nelem, 1);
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
    ch_c[chan].chcfg = SDX55_MHI_CH_STATE_ENABLED;
    ch_c[chan].chtype = dir;
    ch_c[chan].erindex = er_idx;
    ch_c[chan].rbase = ring->ring_buf.iova;
    ch_c[chan].rlen = nelem * sizeof(struct sdx55_mhi_tre);
    ch_c[chan].rp = ring->ring_buf.iova;
    ch_c[chan].wp = (dir == SDX55_MHI_CH_TYPE_INBOUND)
        ? (ring->ring_buf.iova + (nelem - 1u) * sizeof(struct sdx55_mhi_tre))
        : ring->ring_buf.iova;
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
    // OUTBOUND ch 2 streams firmware chunks up to 64 KiB; INBOUND ch 3 receives small Sahara commands (<= 4 KiB).
    return sdx55_mhi_setup_channel_pair_ex(dev, SDX55_MHI_CHAN_SAHARA_OUT, SDX55_MHI_CHAN_SAHARA_IN,
                                           1u, 1u, SDX55_MHI_DATA_RING_ELEMENTS,
                                           SDX55_SAHARA_MAX_BUF, 4096u);
}

int sdx55_mhi_setup_ipcr_rings(struct sdx55_mhi_modem *dev) {
    return sdx55_mhi_setup_channel_pair_ex(dev, SDX55_MHI_CHAN_IPCR_OUT, SDX55_MHI_CHAN_IPCR_IN,
                                           2u, 2u, SDX55_MHI_DATA_RING_ELEMENTS,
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
            uint32_t d0 = ev_tres[slot].dword0;
            uint32_t d1 = ev_tres[slot].dword1;
            uint32_t type = (d1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu;
            if (type == 0u) break;
            dev->last_er0_dw0 = d0;
            dev->last_er0_dw1 = d1;
            ev_tres[slot].dword1 = 0u;
            advance_er_rp(dev, 0u, slot + 1u);
            if (type == SDX55_MHI_TRE_TYPE_STATE_CHG) {
                uint32_t st = (d0 >> 24) & 0xFFu;
                dev->mhi_state = (enum sdx55_mhi_state)st;
                if (st == SDX55_MHI_STATE_M1) {
                    mhi_assert_dev_wake(dev);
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
                ch_c[chan].chcfg = SDX55_MHI_CH_STATE_RUNNING;
                dev->chan_rings[chan].started = 1;
                if (ch_c[chan].chtype == SDX55_MHI_CH_TYPE_INBOUND) {
                    ring_doorbell(dev, dev->chan_rings[chan].db_off, ch_c[chan].wp);
                }
                return SDX55_OK;
            }
        }
        delay_ms(dev, 2u);
    }
    return SDX55_ERR_TIMEOUT;
}

static void reclaim_outbound_tx(struct sdx55_mhi_modem *dev, uint32_t chan) {
    struct sdx55_mhi_ring *ring = &dev->chan_rings[chan];
    struct sdx55_mhi_ring *er = &dev->ev_rings[ring->er_index];
    if (!er->configured) return;

    struct sdx55_mhi_tre *ev_tres = (struct sdx55_mhi_tre *)er->ring_buf.cpu;
    for (size_t e = 0u; e < er->nelem; ++e) {
        size_t slot = er->rp_idx;
        uint32_t d1 = ev_tres[slot].dword1;
        uint32_t type = (d1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu;
        uint32_t ev_chan = (d1 >> 24) & 0xFFu;
        if (type == 0u) break;
        if (type == SDX55_MHI_TRE_TYPE_TX_COMP && ev_chan == chan) {
            ev_tres[slot].dword1 = 0u;
            ring->rp_idx = (ring->rp_idx + 1u) % ring->nelem;
            advance_er_rp(dev, ring->er_index, slot + 1u);
        } else {
            break;
        }
    }
}

int sdx55_mhi_send_chan(struct sdx55_mhi_modem *dev, uint32_t chan, const void *buf, size_t len) {
    int rc = validate_dev(dev);
    if (rc != SDX55_OK || !dev->initialized || chan >= SDX55_MHI_MAX_CHANNELS || !buf || len == 0u) {
        return SDX55_ERR_PARAM;
    }
    struct sdx55_mhi_ring *ring = &dev->chan_rings[chan];
    if (!ring->configured || !ring->started) return SDX55_ERR_STATE;

    if ((ring->wp_idx + 1u) % ring->nelem == ring->rp_idx) {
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
        uint32_t d1 = ev_tres[slot].dword1;
        uint32_t type = (d1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu;
        uint32_t ev_chan = (d1 >> 24) & 0xFFu;
        if (type == 0u) break;

        if (type == SDX55_MHI_TRE_TYPE_TX_COMP && ev_chan == chan) {
            size_t len = (size_t)(ev_tres[slot].dword0 & 0xFFFFu);
            uint64_t tre_iova = ev_tres[slot].ptr;
            size_t pkt_idx = in_ring->rp_idx;
            if (tre_iova >= in_ring->ring_buf.iova) {
                uint64_t off = tre_iova - in_ring->ring_buf.iova;
                size_t candidate = (size_t)(off / sizeof(struct sdx55_mhi_tre));
                if (candidate < in_ring->nelem) pkt_idx = candidate;
            }
            if (len > cap || len > in_ring->pkt_bufs[pkt_idx].size) {
                return SDX55_ERR_NOMEM;
            }
            dma_copy_from(out, in_ring->pkt_bufs[pkt_idx].cpu, len);
            *out_len = len;
            ev_tres[slot].dword1 = 0u;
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

int sdx55_qrtr_decode(const uint8_t *pkt, size_t len, struct sdx55_qrtr_pkt *out) {
    if (!pkt || !out || len < SDX55_QRTR_HDR_SIZE) return SDX55_ERR_PARAM;
    memset(out, 0, sizeof(*out));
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
