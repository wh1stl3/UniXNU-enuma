// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC LPASS / ADSP / SMEM / GLINK / IPCC / PIL / APR / Q6AFE / Q6ASM implementation.
#include "Sm8250LpassAudio.h"
#include <string.h>

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t *p)
{
    return (uint64_t)get_le32(&p[0]) | ((uint64_t)get_le32(&p[4]) << 32);
}

// ---------------------------------------------------------------------------
// Memory Barriers, IPCC Doorbell, TLMM Pinmux & TZ PAS SMC
// ---------------------------------------------------------------------------

static inline void mb_dsb(void)
{
#ifdef __aarch64__
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

void sm8250_ipcc_ring_doorbell(volatile uint32_t *ipcc_base,
                               uint32_t client_id, uint32_t signal_id)
{
    if (!ipcc_base) return;
    uint32_t val = ((client_id & 0xFFFFu) << 16) | (signal_id & 0xFFFFu);
    mb_dsb();
    ipcc_base[SM8250_IPCC_REG_SEND_ID / 4u] = val;
    mb_dsb();
}

volatile uint32_t *sm8250_tlmm_find_tile(volatile uint32_t *west,
                                         volatile uint32_t *south,
                                         volatile uint32_t *north,
                                         uint32_t gpio)
{
    volatile uint32_t *tiles[3] = {west, south, north};
    uint32_t id_word = (gpio * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u;
    for (unsigned i = 0; i < 3u; ++i) {
        if (tiles[i] && (tiles[i][id_word] & 1u) != 0u) {
            return tiles[i];
        }
    }
    return NULL;
}

void sm8250_tlmm_config_pin(volatile uint32_t *tile_base, uint32_t gpio,
                            uint32_t func, uint32_t pull, uint32_t drv_val,
                            int oe, int out_high)
{
    if (!tile_base) return;
    uint32_t base_word = (gpio * SM8250_TLMM_GPIO_STRIDE) / 4u;
    if (oe) {
        tile_base[base_word + (SM8250_TLMM_GPIO_IN_OUT_OFF / 4u)] = out_high ? (1u << 1) : 0u;
    }
    uint32_t cfg = (pull & 0x3u) |
                   ((func & 0xFu) << 2) |
                   ((drv_val & 0x7u) << 6) |
                   (oe ? (1u << 9) : 0u);
    tile_base[base_word + (SM8250_TLMM_GPIO_CFG_OFF / 4u)] = cfg;
    mb_dsb();
}

int sm8250_tlmm_config_tert_tdm(volatile uint32_t *tlmm_west_base, int active)
{
    if (!tlmm_west_base) return LPASS_ERR_PARAM;
    if (active) {
        // From fdt-live.dts tert_tdm & Linux pinctrl-sm8250.c:1271:
        // GPIO 133/134/135 = func 1 (mi2s2_sck/data0/ws), GPIO 137 = func 3 (mi2s2_data1)
        sm8250_tlmm_config_pin(tlmm_west_base, ENUMA_TERT_TDM_GPIO_SCK,  1u, 0u, 3u, 1, 1);
        sm8250_tlmm_config_pin(tlmm_west_base, ENUMA_TERT_TDM_GPIO_WS,   1u, 0u, 3u, 1, 1);
        sm8250_tlmm_config_pin(tlmm_west_base, ENUMA_TERT_TDM_GPIO_DIN,  1u, 0u, 3u, 0, 0);
        sm8250_tlmm_config_pin(tlmm_west_base, ENUMA_TERT_TDM_GPIO_DOUT, 3u, 0u, 3u, 0, 0);
    } else {
        // Sleep state: func=0 (gpio), drv=2mA (0), pull-down (1)
        sm8250_tlmm_config_pin(tlmm_west_base, ENUMA_TERT_TDM_GPIO_SCK,  0u, 1u, 0u, 0, 0);
        sm8250_tlmm_config_pin(tlmm_west_base, ENUMA_TERT_TDM_GPIO_WS,   0u, 1u, 0u, 0, 0);
        sm8250_tlmm_config_pin(tlmm_west_base, ENUMA_TERT_TDM_GPIO_DIN,  0u, 1u, 0u, 0, 0);
        sm8250_tlmm_config_pin(tlmm_west_base, ENUMA_TERT_TDM_GPIO_DOUT, 0u, 1u, 0u, 0, 0);
    }
    return LPASS_OK;
}

int sm8250_tlmm_config_tert_tdm_tiles(volatile uint32_t *west,
                                      volatile uint32_t *south,
                                      volatile uint32_t *north,
                                      int active)
{
    if (!west && !south && !north) return LPASS_ERR_PARAM;
    static const uint32_t pins[4] = {
        ENUMA_TERT_TDM_GPIO_SCK,
        ENUMA_TERT_TDM_GPIO_WS,
        ENUMA_TERT_TDM_GPIO_DIN,
        ENUMA_TERT_TDM_GPIO_DOUT
    };
    for (unsigned i = 0; i < 4u; ++i) {
        volatile uint32_t *t = sm8250_tlmm_find_tile(west, south, north, pins[i]);
        if (!t) t = west ? west : (south ? south : north);
        if (active) {
            int is_clk_ws = (i < 2u) ? 1 : 0;
            uint32_t func = (pins[i] == ENUMA_TERT_TDM_GPIO_DOUT) ? 3u : 1u;
            sm8250_tlmm_config_pin(t, pins[i], func, 0u, 3u, is_clk_ws, is_clk_ws);
        } else {
            sm8250_tlmm_config_pin(t, pins[i], 0u, 1u, 0u, 0, 0);
        }
    }
    return LPASS_OK;
}

#define SMCCC_RET_INTERRUPTED 1
#define SMCCC_RET_EBUSY       (-12)

int sm8250_tz_smc_default(void *ctx, uint32_t func_id, uint32_t arginfo,
                          uint64_t a0, uint64_t a1, uint64_t a2,
                          int64_t *out_r0, uint64_t *out_r1)
{
    (void)ctx;
#ifdef __aarch64__
    uint64_t first = func_id;
    uint64_t session = 0;
    for (unsigned resume = 0; resume < 10000u; ++resume) {
        register uint64_t x0 __asm__("x0") = first;
        register uint64_t x1 __asm__("x1") = arginfo;
        register uint64_t x2 __asm__("x2") = a0;
        register uint64_t x3 __asm__("x3") = a1;
        register uint64_t x4 __asm__("x4") = a2;
        register uint64_t x5 __asm__("x5") = 0;
        register uint64_t x6 __asm__("x6") = session;
        register uint64_t x7 __asm__("x7") = 0;
        __asm__ volatile("smc #0"
                         : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
                           "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                         :
                         : "x8", "x9", "x10", "x11", "x12", "x13",
                           "x14", "x15", "x16", "x17", "memory");
        if ((int64_t)x0 == SMCCC_RET_INTERRUPTED) {
            first = SMCCC_RET_INTERRUPTED;
            session = x6;
            continue;
        }
        if (out_r0) *out_r0 = (int64_t)x0;
        if (out_r1) *out_r1 = x1;
        return 0;
    }
    return LPASS_ERR_IO;
#else
    (void)func_id; (void)arginfo; (void)a0; (void)a1; (void)a2;
    if (out_r0) *out_r0 = LPASS_ERR_STATE;
    if (out_r1) *out_r1 = 0u;
    return LPASS_ERR_STATE;
#endif
}

int sm8250_pas_call_ex(const struct sm8250_pas_ops *pas, uint32_t func_id,
                       uint32_t arginfo, uint64_t a0, uint64_t a1, uint64_t a2,
                       int64_t *out_r0, uint64_t *out_r1)
{
    int (*fn)(void *, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t,
              int64_t *, uint64_t *) =
        (pas && pas->smc_call) ? pas->smc_call : sm8250_tz_smc_default;
    void *ctx = pas ? pas->ctx : NULL;
    for (unsigned busy = 0; busy <= 20u; ++busy) {
        int64_t r0 = 0;
        uint64_t r1 = 0;
        int trc = fn(ctx, func_id, arginfo, a0, a1, a2, &r0, &r1);
        if (out_r0) *out_r0 = r0;
        if (out_r1) *out_r1 = r1;
        if (trc != 0) return LPASS_ERR_IO;
        if (r0 == SMCCC_RET_EBUSY) {
            if (busy < 20u) {
                if (pas && pas->delay_us) pas->delay_us(ctx, 30000u);
                continue;
            }
            return LPASS_ERR_IO;
        }
        return (r0 == 0 && r1 == 0) ? LPASS_OK : LPASS_ERR_IO;
    }
    return LPASS_ERR_IO;
}

static int pas_call(const struct sm8250_pas_ops *pas, uint32_t func_id,
                    uint32_t arginfo, uint64_t a0, uint64_t a1, uint64_t a2)
{
    return sm8250_pas_call_ex(pas, func_id, arginfo, a0, a1, a2, NULL, NULL);
}

int sm8250_pas_init_image(const struct sm8250_pas_ops *pas, uint32_t pas_id,
                          uint64_t mdt_phys)
{
    if (mdt_phys == 0ULL) return LPASS_ERR_PARAM;
    return pas_call(pas, TZ_PIL_INIT_ID, TZ_PIL_INIT_ARGINFO,
                    (uint64_t)pas_id, mdt_phys, 0ULL);
}

int sm8250_pas_mem_setup(const struct sm8250_pas_ops *pas, uint32_t pas_id,
                         uint64_t region_phys, uint64_t region_size)
{
    if (region_phys == 0ULL || region_size == 0ULL) return LPASS_ERR_PARAM;
    return pas_call(pas, TZ_PIL_MEM_ID, TZ_PIL_MEM_ARGINFO,
                    (uint64_t)pas_id, region_phys, region_size);
}

int sm8250_pas_auth_and_reset(const struct sm8250_pas_ops *pas, uint32_t pas_id)
{
    return pas_call(pas, TZ_PIL_AUTH_RESET_ID, TZ_PIL_AUTH_ARGINFO,
                    (uint64_t)pas_id, 0ULL, 0ULL);
}

int sm8250_pas_shutdown(const struct sm8250_pas_ops *pas, uint32_t pas_id)
{
    return pas_call(pas, TZ_PIL_SHUTDOWN_ID, TZ_PIL_SHUTDOWN_ARGINFO,
                    (uint64_t)pas_id, 0ULL, 0ULL);
}

// ---------------------------------------------------------------------------
// TCSR Hardware Spinlock, AOSS QMP Mailbox & SMP2P Reader
// ---------------------------------------------------------------------------

int sm8250_tcsr_hwlock_try_lock(volatile uint32_t *lock_reg, unsigned tries)
{
    if (!lock_reg) return LPASS_ERR_PARAM;
    unsigned limit = (tries == 0u) ? 1u : tries;
    for (unsigned i = 0u; i < limit; ++i) {
        mb_dsb();
        *lock_reg = 1u;
        mb_dsb();
        if (*lock_reg == 1u) {
            return LPASS_OK;
        }
    }
    return LPASS_ERR_STATE;
}

void sm8250_tcsr_hwlock_unlock(volatile uint32_t *lock_reg)
{
    if (!lock_reg) return;
    mb_dsb();
    *lock_reg = 0u;
    mb_dsb();
}

static uint32_t qmp_rd(volatile uint32_t *base, uint32_t off)
{
    mb_dsb();
    return base[off / 4u];
}

static void qmp_wr(volatile uint32_t *base, uint32_t off, uint32_t val)
{
    mb_dsb();
    base[off / 4u] = val;
    mb_dsb();
}

int sm8250_qmp_send(volatile uint32_t *qmp_msgram, volatile uint32_t *ipcc_base,
                    const char *msg, void (*delay_us)(void *, unsigned),
                    void *delay_ctx, unsigned max_polls)
{
    if (!qmp_msgram || !ipcc_base || !msg) return LPASS_ERR_PARAM;
    size_t msg_len = strlen(msg);
    if (msg_len == 0u || msg_len >= QMP_MSG_MAX_LEN) {
        return LPASS_ERR_PARAM;
    }

    if (qmp_rd(qmp_msgram, QMP_DESC_MAGIC_OFF) != QMP_DESC_MAGIC) {
        return LPASS_ERR_PROTO;
    }
    uint32_t mbox_sz = qmp_rd(qmp_msgram, QMP_DESC_MCORE_MBOX_SIZE_OFF);
    uint32_t mbox_off = qmp_rd(qmp_msgram, QMP_DESC_MCORE_MBOX_OFF);
    if (mbox_off < 0x40u || (mbox_off & 3u) != 0u || mbox_sz < 8u ||
        mbox_sz > SM8250_AOSS_QMP_MBOX_LIMIT ||
        (uint64_t)mbox_off + (uint64_t)mbox_sz > SM8250_AOSS_QMP_MBOX_LIMIT) {
        return LPASS_ERR_PROTO;
    }

    // Linux drivers/soc/qcom/qcom_aoss.c qmp_open() exact register ownership:
    //   APPS writes: UCORE_LINK_ACK (0x10), MCORE_LINK_STATE (0x24),
    //                MCORE_CH_STATE (0x2C), UCORE_CH_ACK (0x18)
    //   AOP writes:  UCORE_LINK_STATE (0x0C), MCORE_LINK_ACK (0x28),
    //                UCORE_CH_STATE (0x14), MCORE_CH_ACK (0x30)
    // Never skip handshake unless all 8 state/ack words are QMP_STATE_UP.
    uint32_t m_link     = qmp_rd(qmp_msgram, QMP_DESC_MCORE_LINK_STATE_OFF);
    uint32_t m_link_ack = qmp_rd(qmp_msgram, QMP_DESC_MCORE_LINK_ACK_OFF);
    uint32_t u_link     = qmp_rd(qmp_msgram, QMP_DESC_UCORE_LINK_STATE_OFF);
    uint32_t u_link_ack = qmp_rd(qmp_msgram, QMP_DESC_UCORE_LINK_ACK_OFF);
    uint32_t m_ch       = qmp_rd(qmp_msgram, QMP_DESC_MCORE_CH_STATE_OFF);
    uint32_t m_ch_ack   = qmp_rd(qmp_msgram, QMP_DESC_MCORE_CH_ACK_OFF);
    uint32_t u_ch       = qmp_rd(qmp_msgram, QMP_DESC_UCORE_CH_STATE_OFF);
    uint32_t u_ch_ack   = qmp_rd(qmp_msgram, QMP_DESC_UCORE_CH_ACK_OFF);

    if (m_link != QMP_STATE_UP || m_link_ack != QMP_STATE_UP ||
        u_link != QMP_STATE_UP || u_link_ack != QMP_STATE_UP ||
        m_ch != QMP_STATE_UP || m_ch_ack != QMP_STATE_UP ||
        u_ch != QMP_STATE_UP || u_ch_ack != QMP_STATE_UP) {
        unsigned wait_iters = (max_polls > 0u) ? max_polls : 1u;

        // 1. APPS acks AOP's link state (0x10) and raises mcore link state (0x24).
        qmp_wr(qmp_msgram, QMP_DESC_UCORE_LINK_ACK_OFF, QMP_STATE_UP);
        qmp_wr(qmp_msgram, QMP_DESC_MCORE_LINK_STATE_OFF, QMP_STATE_UP);
        sm8250_ipcc_ring_doorbell(ipcc_base, SM8250_IPCC_CLIENT_AOP,
                                  SM8250_IPCC_SIGNAL_QMP);

        // 2. Poll AOP acking APPS link state (0x28).
        int link_ok = 0;
        for (unsigned i = 0u; i < wait_iters; ++i) {
            if (qmp_rd(qmp_msgram, QMP_DESC_MCORE_LINK_ACK_OFF) == QMP_STATE_UP) {
                link_ok = 1;
                break;
            }
            if (delay_us) delay_us(delay_ctx, 50u);
        }
        if (!link_ok) return LPASS_ERR_STATE;

        // 3. APPS raises mcore channel state (0x2C).
        qmp_wr(qmp_msgram, QMP_DESC_MCORE_CH_STATE_OFF, QMP_STATE_UP);
        sm8250_ipcc_ring_doorbell(ipcc_base, SM8250_IPCC_CLIENT_AOP,
                                  SM8250_IPCC_SIGNAL_QMP);

        // 4. Poll AOP channel state (0x14) AND AOP acking APPS channel state (0x30).
        int ch_ok = 0;
        for (unsigned i = 0u; i < wait_iters; ++i) {
            if (qmp_rd(qmp_msgram, QMP_DESC_UCORE_CH_STATE_OFF) == QMP_STATE_UP &&
                qmp_rd(qmp_msgram, QMP_DESC_MCORE_CH_ACK_OFF) == QMP_STATE_UP) {
                ch_ok = 1;
                break;
            }
            if (delay_us) delay_us(delay_ctx, 50u);
        }
        if (!ch_ok) return LPASS_ERR_STATE;

        // 5. APPS acks AOP's channel state (0x18).
        qmp_wr(qmp_msgram, QMP_DESC_UCORE_CH_ACK_OFF, QMP_STATE_UP);
        sm8250_ipcc_ring_doorbell(ipcc_base, SM8250_IPCC_CLIENT_AOP,
                                  SM8250_IPCC_SIGNAL_QMP);
    }

    uint32_t aligned_len = (uint32_t)((msg_len + 1u + 3u) & ~((size_t)3u));
    if (aligned_len > QMP_MSG_MAX_LEN || aligned_len + 4u > mbox_sz ||
        (uint64_t)mbox_off + 4u + (uint64_t)aligned_len > SM8250_AOSS_QMP_MBOX_LIMIT) {
        return LPASS_ERR_NOMEM;
    }

    // Ensure previous message was consumed by AOP (length word cleared to 0).
    for (unsigned i = 0u; i < max_polls && qmp_rd(qmp_msgram, mbox_off) != 0u; ++i) {
        if (delay_us) delay_us(delay_ctx, 50u);
    }
    if (qmp_rd(qmp_msgram, mbox_off) != 0u) {
        return LPASS_ERR_STATE;
    }

    // Write NUL-padded payload as 32-bit LE words into mcore mailbox.
    uint8_t padded[QMP_MSG_MAX_LEN];
    memset(padded, 0, sizeof(padded));
    memcpy(padded, msg, msg_len);
    for (uint32_t off = 0u; off < aligned_len; off += 4u) {
        qmp_wr(qmp_msgram, mbox_off + 4u + off, get_le32(&padded[off]));
    }
    qmp_wr(qmp_msgram, mbox_off, aligned_len);
    (void)qmp_rd(qmp_msgram, mbox_off);
    sm8250_ipcc_ring_doorbell(ipcc_base, SM8250_IPCC_CLIENT_AOP,
                              SM8250_IPCC_SIGNAL_QMP);

    if (max_polls == 0u) {
        return LPASS_OK;
    }
    for (unsigned i = 0u; i < max_polls; ++i) {
        if (qmp_rd(qmp_msgram, mbox_off) == 0u) {
            return LPASS_OK;
        }
        if (delay_us) delay_us(delay_ctx, 100u);
    }
    return LPASS_ERR_IO;
}

// ---------------------------------------------------------------------------
// SM8250 RPMh ARC Proxy Rail Voting (lcx.lvl, lmx.lvl) via cmd-db + apps_rsc
// ---------------------------------------------------------------------------

static int lpass_cmd_db_id_eq(const uint8_t *id, const char *name)
{
    for (unsigned i = 0; i < 8u; ++i) {
        if (id[i] != (uint8_t)name[i]) return 0;
        if (!name[i]) return 1;
    }
    return 1;
}

static int lpass_cmd_db_lookup_arc(const uint8_t *db, size_t db_bytes,
                                   const char *name, uint16_t target_vlvl,
                                   uint32_t *out_addr, uint32_t *out_level)
{
    if (!db || !name || !out_addr || !out_level || db_bytes < 144u) {
        return LPASS_ERR_PARAM;
    }
    // cmd-db magic = 0x0C0330DB ("DB0\x0c")
    if (get_le32(&db[4]) != 0x0C0330DBu) {
        return LPASS_ERR_PROTO;
    }
    for (unsigned s = 0; s < 8u; ++s) {
        const uint8_t *rec = db + 8u + s * 16u;
        uint16_t slv_id = get_le16(&rec[0]);
        uint16_t hdr_off = get_le16(&rec[2]);
        uint16_t data_off = get_le16(&rec[4]);
        uint16_t cnt = get_le16(&rec[6]);
        if (slv_id == 0u) break;
        size_t entries_at = 144u + (size_t)hdr_off;
        if (entries_at > db_bytes || (size_t)cnt * 24u > db_bytes - entries_at) {
            return LPASS_ERR_PROTO;
        }
        for (uint16_t i = 0; i < cnt; ++i) {
            const uint8_t *ent = db + entries_at + (size_t)i * 24u;
            if (!lpass_cmd_db_id_eq(ent, name)) continue;
            *out_addr = get_le32(&ent[16]);
            uint16_t aux_len = get_le16(&ent[20]);
            uint16_t aux_off = get_le16(&ent[22]);
            uint32_t level = 5u; // fallback TURBO ARC index
            size_t aux_at = 144u + (size_t)data_off + (size_t)aux_off;
            if (aux_len >= 2u && aux_at <= db_bytes && aux_len <= db_bytes - aux_at) {
                uint32_t n = aux_len / 2u;
                uint32_t best = 0u;
                for (uint32_t k = 0; k < n; ++k) {
                    uint16_t v = get_le16(&db[aux_at + (size_t)k * 2u]);
                    if (v != 0u) best = k;
                    if (v >= target_vlvl) {
                        best = k;
                        break;
                    }
                }
                if (best > 0u) level = best;
            }
            *out_level = level;
            return LPASS_OK;
        }
    }
    return LPASS_ERR_NOENT;
}

static int lpass_rsc_send_amc(volatile uint32_t *rsc_base, uint32_t addr, uint32_t data,
                              void (*delay_us)(void *ctx, uint32_t us), void *delay_ctx)
{
    if (!rsc_base || addr == 0u) return LPASS_ERR_PARAM;
    // DRV2 TCS0 at +0xD00 (matches Sm8250Pcie.c / EnumaGpuStage1.cpp verified on SM8250)
    const uint32_t tcs = 0x0D00u;
    int idle = 0;
    for (unsigned i = 0; i < 500u; ++i) {
        if ((rsc_base[(tcs + 0x18u) / 4u] & 1u) != 0u) {
            idle = 1;
            break;
        }
        if (delay_us) delay_us(delay_ctx, 10u);
    }
    if (!idle) return LPASS_ERR_STATE;

    rsc_base[(tcs + 0x1Cu) / 4u] = 0u; // CMD_EN = 0
    uint32_t irq_en = rsc_base[(tcs + 0x00u) / 4u];
    rsc_base[(tcs + 0x00u) / 4u] = irq_en | 1u;
    rsc_base[(tcs + 0x08u) / 4u] = 1u; // IRQ_CLR
    rsc_base[(tcs + 0x30u) / 4u] = 0x00010108u; // CMD0_MSGID (write=1, resp=1, len=8)
    rsc_base[(tcs + 0x34u) / 4u] = addr;        // CMD0_ADDR
    rsc_base[(tcs + 0x38u) / 4u] = data;        // CMD0_DATA
    rsc_base[(tcs + 0x1Cu) / 4u] = 1u;          // CMD_EN = bit 0
    mb_dsb();

    uint32_t ctrl = rsc_base[(tcs + 0x14u) / 4u];
    ctrl &= ~(1u << 24);
    rsc_base[(tcs + 0x14u) / 4u] = ctrl;
    ctrl &= ~(1u << 16);
    rsc_base[(tcs + 0x14u) / 4u] = ctrl;
    rsc_base[(tcs + 0x14u) / 4u] = (1u << 16);
    rsc_base[(tcs + 0x14u) / 4u] = (1u << 16) | (1u << 24); // AMC trigger
    mb_dsb();

    int done = 0;
    for (unsigned i = 0; i < 500u; ++i) {
        if ((rsc_base[(tcs + 0x04u) / 4u] & 1u) != 0u) {
            done = 1;
            break;
        }
        if (delay_us) delay_us(delay_ctx, 10u);
    }
    rsc_base[(tcs + 0x08u) / 4u] = 1u;
    rsc_base[(tcs + 0x1Cu) / 4u] = 0u;
    rsc_base[(tcs + 0x00u) / 4u] = rsc_base[(tcs + 0x00u) / 4u] & ~1u;
    mb_dsb();
    return done ? LPASS_OK : LPASS_ERR_STATE;
}

int sm8250_lpass_vote_arc_rails(const uint8_t *cmd_db, size_t cmd_db_bytes,
                                volatile uint32_t *rsc_base, uint16_t target_vlvl,
                                void (*delay_us)(void *ctx, uint32_t us), void *delay_ctx)
{
    static const char *const kRails[2] = { "lcx.lvl", "lmx.lvl" };
    if (!cmd_db || !rsc_base) return LPASS_ERR_PARAM;
    for (unsigned i = 0; i < 2u; ++i) {
        uint32_t addr = 0u, level = 0u;
        int rc = lpass_cmd_db_lookup_arc(cmd_db, cmd_db_bytes, kRails[i],
                                         target_vlvl, &addr, &level);
        if (rc != LPASS_OK) return rc;
        rc = lpass_rsc_send_amc(rsc_base, addr, level, delay_us, delay_ctx);
        if (rc != LPASS_OK) return rc;
    }
    // Best-effort VRM enable vote for "xo.lvl" (addr + 0x4 = VRM enable, data = 1).
    uint32_t xo_addr = 0u, xo_unused = 0u;
    if (lpass_cmd_db_lookup_arc(cmd_db, cmd_db_bytes, "xo.lvl",
                                0u, &xo_addr, &xo_unused) == LPASS_OK &&
        xo_addr != 0u) {
        (void)lpass_rsc_send_amc(rsc_base, xo_addr + 0x4u, 1u, delay_us, delay_ctx);
    }
    return LPASS_OK;
}

int sm8250_qmp_send_adsp_load_state(volatile uint32_t *qmp_msgram,
                                    volatile uint32_t *ipcc_base,
                                    int on, void (*delay_us)(void *, unsigned),
                                    void *delay_ctx, unsigned max_polls)
{
    const char *msg = on
        ? "{class: image, res: load_state, name: adsp, val: on}"
        : "{class: image, res: load_state, name: adsp, val: off}";
    return sm8250_qmp_send(qmp_msgram, ipcc_base, msg, delay_us, delay_ctx, max_polls);
}

int sm8250_smp2p_read_bits(const uint8_t *part_base, uint32_t part_size,
                           uint16_t item_id, uint32_t *out_bits)
{
    if (!part_base || !out_bits || part_size < 32u) {
        return LPASS_ERR_PARAM;
    }
    uint32_t item_off = 0u;
    uint32_t item_sz = 0u;
    int rc = sm8250_smem_find_item(part_base, (size_t)part_size, item_id,
                                   &item_off, &item_sz);
    if (rc != LPASS_OK) {
        return rc;
    }
    if (item_sz < 20u) {
        return LPASS_ERR_PROTO;
    }
    mb_dsb();
    const uint8_t *item = part_base + item_off;
    if (get_le32(&item[0]) != SM8250_SMP2P_MAGIC) {
        return LPASS_ERR_PROTO;
    }
    uint16_t total_entries = get_le16(&item[12]);
    uint16_t valid_entries = get_le16(&item[14]);
    if (valid_entries > total_entries ||
        20u + (size_t)valid_entries * 20u > (size_t)item_sz) {
        return LPASS_ERR_PROTO;
    }
    if (valid_entries == 0u) {
        *out_bits = 0u;
        return LPASS_OK;
    }
    uint32_t val = get_le32(&item[20u + 16u]);
    static const char kSlaveKernel[13] = "slave-kernel";
    for (uint16_t i = 0u; i < valid_entries; ++i) {
        const volatile uint8_t *entry = item + 20u + (size_t)i * 20u;
        int eq = 1;
        for (size_t k = 0u; k < 13u; ++k) {
            if (entry[k] != (uint8_t)kSlaveKernel[k]) {
                eq = 0;
                break;
            }
        }
        if (eq) {
            val = get_le32((const uint8_t *)(item + 20u + (size_t)i * 20u + 16u));
            break;
        }
    }
    *out_bits = val;
    return LPASS_OK;
}

int sm8250_smp2p_init_outbound(uint8_t *part_base, uint32_t part_size,
                               uint16_t item_id, uint16_t local_pid,
                               uint16_t remote_pid,
                               uint32_t *out_offset, uint32_t *out_size)
{
    if (!part_base || part_size < 32u) {
        return LPASS_ERR_PARAM;
    }
    uint32_t off = 0u, sz = 0u;
    int rc = sm8250_smem_alloc_item(part_base, (size_t)part_size, item_id,
                                    SM8250_SMP2P_ITEM_SIZE, &off, &sz);
    if (rc != LPASS_OK) {
        return rc;
    }
    if (sz < SM8250_SMP2P_ITEM_SIZE ||
        (size_t)off + SM8250_SMP2P_ITEM_SIZE > (size_t)part_size) {
        return LPASS_ERR_PROTO;
    }
    uint8_t *item = part_base + off;
    if (get_le32(&item[0]) != SM8250_SMP2P_MAGIC) {
        uint8_t buf[SM8250_SMP2P_ITEM_SIZE];
        memset(buf, 0, sizeof(buf));
        put_le32(&buf[0], SM8250_SMP2P_MAGIC);
        buf[4] = 1u; // version = 1, features[5..7] = 0
        put_le16(&buf[8], local_pid);
        put_le16(&buf[10], remote_pid);
        put_le16(&buf[12], SM8250_SMP2P_MAX_ENTRIES); // total_entries = 16
        put_le16(&buf[14], 1u);                        // valid_entries = 1
        static const char kMasterKernel[] = "master-kernel";
        memcpy(&buf[20], kMasterKernel, sizeof(kMasterKernel) - 1u);
        // entry[0].value at [36..39] is 0
        volatile uint8_t *dst = (volatile uint8_t *)item;
        for (size_t i = 0u; i < sizeof(buf); ++i) {
            dst[i] = buf[i];
        }
        mb_dsb();
    }
    if (out_offset) *out_offset = off;
    if (out_size) *out_size = sz;
    return LPASS_OK;
}

// ---------------------------------------------------------------------------
// SMEM TOC & Partition Lookup
// ---------------------------------------------------------------------------

int sm8250_smem_find_partition(const uint8_t *smem_base, size_t smem_size,
                               uint16_t host0, uint16_t host1,
                               uint32_t *out_offset, uint32_t *out_size)
{
    if (!smem_base || !out_offset || !out_size || smem_size < 0x1000u) {
        return LPASS_ERR_PARAM;
    }
    size_t toc_off = smem_size - 0x1000u;
    const uint8_t *toc = smem_base + toc_off;
    // TOC header (32B): magic(4), version(4), num_entries(4), reserved[5](20)
    if (get_le32(&toc[0]) != SMEM_TOC_MAGIC) {
        return LPASS_ERR_PROTO;
    }
    uint32_t num_entries = get_le32(&toc[8]);
    // Qualcomm SMEM v12 smem_ptable_entry is 48 bytes: offset(4), size(4), flags(4), host0(2), host1(2), cacheline(4), rsvd[7](28).
    if (num_entries > SMEM_TOC_MAX_ENTRIES || 32u + num_entries * 48u > 0x1000u) {
        return LPASS_ERR_PROTO;
    }

    for (uint32_t i = 0; i < num_entries; ++i) {
        const uint8_t *e = toc + 32u + i * 48u;
        uint32_t off = get_le32(&e[0]);
        uint32_t sz = get_le32(&e[4]);
        uint16_t e_h0 = get_le16(&e[12]);
        uint16_t e_h1 = get_le16(&e[14]);
        int match = ((e_h0 == host0 && e_h1 == host1) ||
                     (e_h0 == host1 && e_h1 == host0));
        if (match) {
            if ((uint64_t)off + (uint64_t)sz > (uint64_t)toc_off) {
                return LPASS_ERR_PROTO;
            }
            *out_offset = off;
            *out_size = sz;
            return LPASS_OK;
        }
    }
    return LPASS_ERR_NOENT;
}

int sm8250_smem_find_item(const uint8_t *part_base, size_t part_size,
                          uint16_t item_id, uint32_t *out_offset,
                          uint32_t *out_size)
{
    // Partition header (32B): magic(4) "$PRT", host0(2), host1(2), size(4), offset_free_uncached(4), ...
    if (!part_base || !out_offset || !out_size || part_size < 32u) {
        return LPASS_ERR_PARAM;
    }
    if (get_le32(&part_base[0]) != SMEM_PART_MAGIC) {
        return LPASS_ERR_PROTO;
    }
    uint32_t free_uncached = get_le32(&part_base[12]);
    if (free_uncached < 32u || (size_t)free_uncached > part_size) {
        free_uncached = (uint32_t)part_size;
    }

    // Walk uncached entries from offset 32: struct smem_private_entry (16B):
    //   [0..1] canary (0xA5A5), [2..3] item, [4..7] size (total incl. pad_hdr+pad_data),
    //   [8..9] padding_data, [10..11] padding_hdr, [12..15] reserved.
    size_t pos = 32u;
    while (pos + 16u <= (size_t)free_uncached) {
        uint16_t canary = get_le16(&part_base[pos + 0u]);
        uint16_t cur_item = get_le16(&part_base[pos + 2u]);
        uint32_t total_sz = get_le32(&part_base[pos + 4u]);
        uint16_t pad_data = get_le16(&part_base[pos + 8u]);
        uint16_t pad_hdr = get_le16(&part_base[pos + 10u]);
        if (canary == 0u && cur_item == 0u && total_sz == 0u) {
            break;
        }
        if (canary != SMEM_ENTRY_CANARY) {
            return LPASS_ERR_PROTO;
        }
        size_t payload_off = pos + 16u + (size_t)pad_hdr;
        if (payload_off > part_size || (size_t)total_sz > part_size - payload_off ||
            (size_t)pad_data > (size_t)total_sz) {
            return LPASS_ERR_PROTO;
        }
        uint32_t data_sz = total_sz - (uint32_t)pad_data;
        if (cur_item == item_id) {
            *out_offset = (uint32_t)payload_off;
            *out_size = data_sz;
            return LPASS_OK;
        }
        pos = payload_off + (size_t)total_sz;
    }
    return LPASS_ERR_NOENT;
}

int sm8250_smem_alloc_item(uint8_t *part_base, size_t part_size,
                           uint16_t item_id, uint32_t req_size,
                           uint32_t *out_offset, uint32_t *out_size)
{
    if (!part_base || !out_offset || !out_size || part_size < 32u || req_size == 0u) {
        return LPASS_ERR_PARAM;
    }
    int found = sm8250_smem_find_item(part_base, part_size, item_id, out_offset, out_size);
    if (found == LPASS_OK) {
        return LPASS_OK;
    }
    if (found != LPASS_ERR_NOENT) {
        return found;
    }
    uint32_t free_uncached = get_le32(&part_base[12]);
    if (free_uncached < 32u || (size_t)free_uncached > part_size) {
        return LPASS_ERR_PROTO;
    }
    uint32_t aligned_sz = (req_size + 7u) & ~7u;
    uint16_t pad_data = (uint16_t)(aligned_sz - req_size);
    size_t need = 16u + (size_t)aligned_sz;
    if ((size_t)free_uncached + need > part_size) {
        return LPASS_ERR_NOMEM;
    }
    volatile uint8_t *dst = (volatile uint8_t *)(part_base + free_uncached);
    uint8_t hdr[16];
    memset(hdr, 0, sizeof(hdr));
    put_le16(&hdr[0], SMEM_ENTRY_CANARY);
    put_le16(&hdr[2], item_id);
    put_le32(&hdr[4], aligned_sz);
    put_le16(&hdr[8], pad_data);
    put_le16(&hdr[10], 0u);
    for (size_t i = 0; i < 16u; ++i) dst[i] = hdr[i];
    for (size_t i = 0; i < (size_t)aligned_sz; ++i) dst[16u + i] = 0u;
    mb_dsb();
    uint32_t new_free = free_uncached + (uint32_t)need;
    uint8_t nf[4];
    put_le32(nf, new_free);
    volatile uint8_t *p = (volatile uint8_t *)(part_base + 12u);
    for (size_t i = 0; i < 4u; ++i) p[i] = nf[i];
    mb_dsb();
    *out_offset = free_uncached + 16u;
    *out_size = req_size;
    return LPASS_OK;
}

// ---------------------------------------------------------------------------
// GLINK SMEM Ring Transport
// ---------------------------------------------------------------------------

static uint32_t align8_u32(uint32_t v)
{
    return (v + 7u) & ~7u;
}

static uint32_t ring_used(uint32_t head, uint32_t tail, uint32_t size)
{
    return (head >= tail) ? (head - tail) : (size - tail + head);
}

static uint32_t ring_free(uint32_t head, uint32_t tail, uint32_t size)
{
    // Keep 1 byte (or 8 bytes) slack to distinguish full from empty.
    uint32_t used = ring_used(head, tail, size);
    return (size > used + 8u) ? (size - used - 8u) : 0u;
}

static void ring_copy_in(uint8_t *fifo, uint32_t size, uint32_t *head,
                         const uint8_t *src, uint32_t len)
{
    volatile uint8_t *vfifo = (volatile uint8_t *)fifo;
    uint32_t pos = *head;
    for (uint32_t i = 0; i < len; ++i) {
        vfifo[pos] = src[i];
        if (++pos == size) pos = 0u;
    }
    *head = pos;
}

static void ring_copy_out(const uint8_t *fifo, uint32_t size, uint32_t *tail,
                          uint8_t *dst, uint32_t len)
{
    const volatile uint8_t *vfifo = (const volatile uint8_t *)fifo;
    uint32_t pos = *tail;
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t b = vfifo[pos];
        if (dst) dst[i] = b;
        if (++pos == size) pos = 0u;
    }
    *tail = pos;
}

int glink_smem_ring_init(struct glink_smem_ring *ring,
                         volatile uint32_t *desc_base,
                         uint8_t *tx_fifo, uint32_t tx_size,
                         const uint8_t *rx_fifo, uint32_t rx_size)
{
    if (!ring || !tx_fifo || !rx_fifo || tx_size < 64u || rx_size < 64u) {
        return LPASS_ERR_PARAM;
    }
    if ((tx_size & 7u) != 0u || (rx_size & 7u) != 0u) {
        return LPASS_ERR_PARAM;
    }
    memset(ring, 0, sizeof(*ring));
    ring->tx_fifo = tx_fifo;
    ring->tx_size = tx_size;
    ring->rx_fifo = rx_fifo;
    ring->rx_size = rx_size;
    if (desc_base) {
        // Qualcomm SMEM GLINK native xprt descriptor: [0]=tx_tail, [1]=tx_head, [2]=rx_tail, [3]=rx_head
        ring->tx_tail_ptr = &desc_base[0];
        ring->tx_head_ptr = &desc_base[1];
        ring->rx_tail_ptr = &desc_base[2];
        ring->rx_head_ptr = &desc_base[3];
    } else {
        ring->tx_tail_ptr = &ring->tx_tail;
        ring->tx_head_ptr = &ring->tx_head;
        ring->rx_tail_ptr = &ring->rx_tail;
        ring->rx_head_ptr = &ring->rx_head;
    }
    return LPASS_OK;
}

static uint32_t rd_ptr(volatile uint32_t *p)
{
    mb_dsb();
    return *p;
}

static void wr_ptr(volatile uint32_t *p, uint32_t v)
{
    mb_dsb();
    *p = v;
    mb_dsb();
}

static int glink_push_cmd(struct glink_smem_ring *ring, uint16_t cmd,
                          uint16_t param1, uint32_t param2,
                          const uint8_t *extra, uint32_t extra_len)
{
    uint32_t total = GLINK_HDR_SIZE + extra_len;
    uint32_t aligned = align8_u32(total);
    uint32_t tx_head = rd_ptr(ring->tx_head_ptr);
    uint32_t tx_tail = rd_ptr(ring->tx_tail_ptr);
    if (tx_head >= ring->tx_size || tx_tail >= ring->tx_size) {
        return LPASS_ERR_PROTO;
    }
    if (ring_free(tx_head, tx_tail, ring->tx_size) < aligned) {
        return LPASS_ERR_NOMEM;
    }
    uint8_t hdr[GLINK_HDR_SIZE];
    memset(hdr, 0, sizeof(hdr));
    put_le16(&hdr[0], cmd);
    put_le16(&hdr[2], param1);
    put_le32(&hdr[4], param2);
    ring_copy_in(ring->tx_fifo, ring->tx_size, &tx_head, hdr, GLINK_HDR_SIZE);
    if (extra_len > 0u && extra) {
        ring_copy_in(ring->tx_fifo, ring->tx_size, &tx_head, extra, extra_len);
    }
    uint32_t pad = aligned - total;
    if (pad > 0u) {
        uint8_t zeros[8] = {0};
        ring_copy_in(ring->tx_fifo, ring->tx_size, &tx_head, zeros, pad);
    }
    wr_ptr(ring->tx_head_ptr, tx_head);
    return LPASS_OK;
}

int glink_smem_send_version(struct glink_smem_ring *ring, uint32_t version,
                            uint32_t features)
{
    if (!ring) return LPASS_ERR_PARAM;
    return glink_push_cmd(ring, GLINK_CMD_VERSION, (uint16_t)version,
                          features, NULL, 0u);
}

int glink_smem_send_open(struct glink_smem_ring *ring, uint32_t local_cid,
                         const char *chan_name)
{
    if (!ring || !chan_name) return LPASS_ERR_PARAM;
    size_t nlen = strlen(chan_name) + 1u;
    if (nlen > 64u) return LPASS_ERR_PARAM;
    ring->local_cid = local_cid;
    return glink_push_cmd(ring, GLINK_CMD_OPEN, (uint16_t)local_cid,
                          (uint32_t)nlen, (const uint8_t *)chan_name, (uint32_t)nlen);
}

static void glink_push_remote_intent(struct glink_smem_ring *ring,
                                     uint32_t iid, uint32_t sz)
{
    if (!ring || iid == 0u) return;
    uint8_t next_head = (uint8_t)((ring->remote_iid_head + 1u) & (GLINK_MAX_REMOTE_INTENTS - 1u));
    if (next_head != ring->remote_iid_tail) {
        ring->remote_iids[ring->remote_iid_head] = iid;
        ring->remote_isizes[ring->remote_iid_head] = sz;
        ring->remote_iid_head = next_head;
    }
    if (sz > 0u) {
        ring->remote_intent_size = sz;
    }
    ring->remote_intent_ready = (ring->remote_iid_head != ring->remote_iid_tail) ? 1u : 0u;
    if (ring->remote_intent_ready) {
        ring->remote_intent_id = ring->remote_iids[ring->remote_iid_tail];
    }
}

static int glink_pop_remote_intent(struct glink_smem_ring *ring,
                                   uint32_t min_sz, uint32_t *out_iid)
{
    if (!ring || !out_iid) return 0;
    uint8_t idx = ring->remote_iid_tail;
    while (idx != ring->remote_iid_head) {
        if (ring->remote_isizes[idx] >= min_sz) {
            *out_iid = ring->remote_iids[idx];
            if (idx == ring->remote_iid_tail) {
                ring->remote_iid_tail =
                    (uint8_t)((ring->remote_iid_tail + 1u) & (GLINK_MAX_REMOTE_INTENTS - 1u));
            } else {
                uint8_t cur = idx;
                for (;;) {
                    uint8_t nxt = (uint8_t)((cur + 1u) & (GLINK_MAX_REMOTE_INTENTS - 1u));
                    if (nxt == ring->remote_iid_head) {
                        ring->remote_iid_head = cur;
                        break;
                    }
                    ring->remote_iids[cur] = ring->remote_iids[nxt];
                    ring->remote_isizes[cur] = ring->remote_isizes[nxt];
                    cur = nxt;
                }
            }
            ring->remote_intent_ready = (ring->remote_iid_head != ring->remote_iid_tail) ? 1u : 0u;
            if (ring->remote_intent_ready) {
                ring->remote_intent_id = ring->remote_iids[ring->remote_iid_tail];
                ring->remote_intent_size = ring->remote_isizes[ring->remote_iid_tail];
            } else {
                ring->remote_intent_id = 0u;
            }
            return 1;
        }
        idx = (uint8_t)((idx + 1u) & (GLINK_MAX_REMOTE_INTENTS - 1u));
    }
    return 0;
}

int glink_smem_send_rx_intent(struct glink_smem_ring *ring, uint32_t intent_id,
                              uint32_t size)
{
    if (!ring || size == 0u) return LPASS_ERR_PARAM;
    uint8_t payload[8];
    put_le32(&payload[0], size);
    put_le32(&payload[4], intent_id);
    ring->local_intent_id = intent_id;
    return glink_push_cmd(ring, GLINK_CMD_RX_INTENT, (uint16_t)ring->local_cid,
                          1u, payload, sizeof(payload));
}

int glink_smem_send_rx_intent_req(struct glink_smem_ring *ring, uint32_t size)
{
    if (!ring || size == 0u) return LPASS_ERR_PARAM;
    return glink_push_cmd(ring, GLINK_CMD_RX_INTENT_REQ, (uint16_t)ring->local_cid,
                          size, NULL, 0u);
}

int glink_smem_send_rx_done(struct glink_smem_ring *ring, uint32_t local_cid,
                            uint32_t intent_id)
{
    if (!ring) return LPASS_ERR_PARAM;
    return glink_push_cmd(ring, GLINK_CMD_RX_DONE, (uint16_t)local_cid,
                          intent_id, NULL, 0u);
}

int glink_smem_send_tx_data(struct glink_smem_ring *ring, const uint8_t *apr_pkt,
                            size_t len)
{
    if (!ring || !apr_pkt || len == 0u || len > 4096u) return LPASS_ERR_PARAM;
    if (!ring->channel_open) return LPASS_ERR_STATE;

    // Linux qcom_glink_native.c wire format:
    //   8B glink_msg: cmd=TX_DATA, param1=local_cid, param2=remote_intent_id
    //   8B data hdr:  chunk_size(4), left_size(4)
    //   payload[len] + 8B alignment pad
    uint8_t meta[8];
    put_le32(&meta[0], (uint32_t)len);
    put_le32(&meta[4], 0u);

    uint32_t total = GLINK_HDR_SIZE + (uint32_t)sizeof(meta) + (uint32_t)len;
    uint32_t aligned = align8_u32(total);
    uint32_t tx_head = rd_ptr(ring->tx_head_ptr);
    uint32_t tx_tail = rd_ptr(ring->tx_tail_ptr);
    if (tx_head >= ring->tx_size || tx_tail >= ring->tx_size) {
        return LPASS_ERR_PROTO;
    }
    if (ring_free(tx_head, tx_tail, ring->tx_size) < aligned) {
        return LPASS_ERR_NOMEM;
    }

    uint32_t riid = 0u;
    if (!glink_pop_remote_intent(ring, (uint32_t)len, &riid)) {
        if (ring->remote_iid_head == ring->remote_iid_tail &&
            ring->remote_intent_ready && ring->remote_intent_id != 0u) {
            riid = ring->remote_intent_id;
            ring->remote_intent_id = 0u;
            ring->remote_intent_ready = 0u;
        } else {
            return LPASS_ERR_STATE;
        }
    }

    uint8_t hdr[GLINK_HDR_SIZE];
    put_le16(&hdr[0], GLINK_CMD_TX_DATA);
    put_le16(&hdr[2], (uint16_t)ring->local_cid);
    put_le32(&hdr[4], riid);

    ring_copy_in(ring->tx_fifo, ring->tx_size, &tx_head, hdr, GLINK_HDR_SIZE);
    ring_copy_in(ring->tx_fifo, ring->tx_size, &tx_head, meta, sizeof(meta));
    ring_copy_in(ring->tx_fifo, ring->tx_size, &tx_head, apr_pkt, (uint32_t)len);
    uint32_t pad = aligned - total;
    if (pad > 0u) {
        uint8_t zeros[8] = {0};
        ring_copy_in(ring->tx_fifo, ring->tx_size, &tx_head, zeros, pad);
    }
    wr_ptr(ring->tx_head_ptr, tx_head);
    return LPASS_OK;
}

int glink_smem_poll_rx(struct glink_smem_ring *ring, uint8_t *out_apr,
                       size_t cap, size_t *out_apr_len, uint16_t *out_cmd)
{
    if (!ring || !out_apr_len || !out_cmd) return LPASS_ERR_PARAM;
    *out_apr_len = 0u;
    uint32_t rx_head = rd_ptr(ring->rx_head_ptr);
    uint32_t rx_tail = rd_ptr(ring->rx_tail_ptr);
    if (rx_head >= ring->rx_size || rx_tail >= ring->rx_size) {
        ring->rx_proto_err_cnt++;
        return LPASS_ERR_PROTO;
    }
    if (ring_used(rx_head, rx_tail, ring->rx_size) < GLINK_HDR_SIZE) {
        return LPASS_ERR_NOENT;
    }

    uint8_t hdr[GLINK_HDR_SIZE];
    ring_copy_out(ring->rx_fifo, ring->rx_size, &rx_tail, hdr, GLINK_HDR_SIZE);
    uint16_t cmd = get_le16(&hdr[0]);
    uint16_t param1 = get_le16(&hdr[2]);
    uint32_t param2 = get_le32(&hdr[4]);
    *out_cmd = cmd;

    if (cmd == GLINK_CMD_VERSION) {
        wr_ptr(ring->rx_tail_ptr, rx_tail);
        (void)glink_push_cmd(ring, GLINK_CMD_VERSION_ACK, param1, 0u, NULL, 0u);
        ring->version_acked = 1u;
        return LPASS_OK;
    }
    if (cmd == GLINK_CMD_VERSION_ACK) {
        ring->version_acked = 1u;
        wr_ptr(ring->rx_tail_ptr, rx_tail);
        return LPASS_OK;
    }
    if (cmd == GLINK_CMD_OPEN) {
        uint32_t skip = align8_u32(param2);
        if (ring_used(rx_head, rx_tail, ring->rx_size) < skip) {
            ring->rx_proto_err_cnt++;
            return LPASS_ERR_PROTO;
        }
        char cname[32];
        memset(cname, 0, sizeof(cname));
        uint32_t take = (param2 < sizeof(cname) - 1u) ? param2 : (uint32_t)(sizeof(cname) - 1u);
        if (take > 0u) {
            ring_copy_out(ring->rx_fifo, ring->rx_size, &rx_tail, (uint8_t *)cname, take);
        }
        if (skip > take) {
            ring_copy_out(ring->rx_fifo, ring->rx_size, &rx_tail, NULL, skip - take);
        }
        wr_ptr(ring->rx_tail_ptr, rx_tail);
        if (ring->target_chan[0] == '\0' || strcmp(cname, ring->target_chan) == 0) {
            ring->remote_cid = param1;
            (void)glink_push_cmd(ring, GLINK_CMD_OPEN_ACK, param1, 0u, NULL, 0u);
        }
        return LPASS_OK;
    }
    if (cmd == GLINK_CMD_CLOSE) {
        wr_ptr(ring->rx_tail_ptr, rx_tail);
        (void)glink_push_cmd(ring, GLINK_CMD_CLOSE_ACK, param1, 0u, NULL, 0u);
        return LPASS_OK;
    }
    if (cmd == GLINK_CMD_OPEN_ACK) {
        if (ring->local_cid == 0u || param1 == ring->local_cid) {
            ring->channel_open = 1u;
        }
        wr_ptr(ring->rx_tail_ptr, rx_tail);
        return LPASS_OK;
    }
    if (cmd == GLINK_CMD_RX_INTENT) {
        uint32_t cnt = param2;
        if (cnt > (ring->rx_size / 8u) || ring_used(rx_head, rx_tail, ring->rx_size) < cnt * 8u) {
            ring->rx_proto_err_cnt++;
            return LPASS_ERR_PROTO;
        }
        int match = (ring->remote_cid != 0u && param1 == ring->remote_cid);
        for (uint32_t i = 0u; i < cnt; ++i) {
            uint8_t meta[8];
            ring_copy_out(ring->rx_fifo, ring->rx_size, &rx_tail, meta, sizeof(meta));
            if (match) {
                uint32_t rsz = get_le32(&meta[0]);
                uint32_t riid = get_le32(&meta[4]);
                glink_push_remote_intent(ring, riid, rsz);
            }
        }
        wr_ptr(ring->rx_tail_ptr, rx_tail);
        return LPASS_OK;
    }
    if (cmd == GLINK_CMD_RX_DONE_W_REUSE) {
        wr_ptr(ring->rx_tail_ptr, rx_tail);
        if (ring->remote_cid != 0u && param1 == ring->remote_cid) {
            uint32_t rsz = ring->remote_intent_size ? ring->remote_intent_size : 1024u;
            glink_push_remote_intent(ring, param2, rsz);
        }
        return LPASS_OK;
    }
    if (cmd == GLINK_CMD_RX_INTENT_REQ) {
        wr_ptr(ring->rx_tail_ptr, rx_tail);
        if (ring->remote_cid != 0u && param1 == ring->remote_cid) {
            uint32_t req_sz = (param2 >= 64u && param2 <= 4096u) ? param2 : 1024u;
            uint32_t next_id = ring->local_intent_id + 1u;
            if (next_id == 0u) next_id = 1u;
            (void)glink_smem_send_rx_intent(ring, next_id, req_sz);
            (void)glink_push_cmd(ring, GLINK_CMD_RX_INTENT_REQ_ACK, param1, 1u, NULL, 0u);
        } else {
            (void)glink_push_cmd(ring, GLINK_CMD_RX_INTENT_REQ_ACK, param1, 0u, NULL, 0u);
        }
        return LPASS_OK;
    }
    if (cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT) {
        if (ring_used(rx_head, rx_tail, ring->rx_size) < 8u) {
            ring->rx_proto_err_cnt++;
            return LPASS_ERR_PROTO;
        }
        uint8_t meta[8];
        ring_copy_out(ring->rx_fifo, ring->rx_size, &rx_tail, meta, sizeof(meta));
        uint32_t chunk_size = get_le32(&meta[0]);
        uint32_t left_size = get_le32(&meta[4]);
        if (chunk_size > ring->rx_size) {
            ring->rx_proto_err_cnt++;
            return LPASS_ERR_PROTO;
        }
        uint32_t total = GLINK_HDR_SIZE + 8u + chunk_size;
        uint32_t aligned = align8_u32(total);
        uint32_t rem = aligned - (GLINK_HDR_SIZE + 8u);
        if (ring_used(rx_head, rx_tail, ring->rx_size) < rem) {
            ring->rx_proto_err_cnt++;
            return LPASS_ERR_PROTO;
        }
        int is_our_chan = (ring->remote_cid != 0u && param1 == ring->remote_cid);
        if (is_our_chan) {
            ring->rx_tx_data_cnt++;
        } else {
            ring->rx_tx_data_other_cnt++;
        }
        int want_copy = (is_our_chan && chunk_size > 0u && chunk_size <= cap && out_apr != NULL);
        if (want_copy) {
            ring_copy_out(ring->rx_fifo, ring->rx_size, &rx_tail, out_apr, chunk_size);
            uint32_t pad = aligned - total;
            if (pad > 0u) {
                ring_copy_out(ring->rx_fifo, ring->rx_size, &rx_tail, NULL, pad);
            }
            wr_ptr(ring->rx_tail_ptr, rx_tail);
            *out_apr_len = chunk_size;
        } else {
            if (rem > 0u) {
                ring_copy_out(ring->rx_fifo, ring->rx_size, &rx_tail, NULL, rem);
            }
            wr_ptr(ring->rx_tail_ptr, rx_tail);
            *out_apr_len = 0u;
        }
        // Always recycle local RX intent for our channel when left_size == 0 even if oversized,
        // so ADSP never runs out of RX intents.
        if (is_our_chan && left_size == 0u && ring->local_cid != 0u) {
            if (glink_push_cmd(ring, GLINK_CMD_RX_DONE_W_REUSE,
                               (uint16_t)ring->local_cid, param2, NULL, 0u) == LPASS_OK) {
                ring->rx_done_reuse_cnt++;
            }
        }
        return LPASS_OK;
    }
    wr_ptr(ring->rx_tail_ptr, rx_tail);
    return LPASS_OK;
}

int glink_smem_handshake(struct glink_smem_ring *ring, uint32_t local_cid,
                         const char *chan_name,
                         void (*ring_doorbell)(void *), void *doorbell_ctx,
                         unsigned max_polls)
{
    if (!ring || !chan_name) return LPASS_ERR_PARAM;

    size_t clen = strlen(chan_name);
    if (clen >= sizeof(ring->target_chan)) clen = sizeof(ring->target_chan) - 1u;
    memcpy(ring->target_chan, chan_name, clen);
    ring->target_chan[clen] = '\0';

    int rc = glink_smem_send_version(ring, 1u, 0u);
    if (rc != LPASS_OK) return rc;
    if (ring_doorbell) ring_doorbell(doorbell_ctx);

    uint8_t tmp[512];
    size_t tmp_len = 0;
    uint16_t cmd = 0;
    for (unsigned i = 0; i < max_polls && !ring->version_acked; ++i) {
        int prc = glink_smem_poll_rx(ring, tmp, sizeof(tmp), &tmp_len, &cmd);
        if (prc == LPASS_OK) {
            if (cmd == GLINK_CMD_VERSION && ring_doorbell) ring_doorbell(doorbell_ctx);
            continue;
        }
        if (i > 0u && (i % 40u) == 0u && ring_doorbell) ring_doorbell(doorbell_ctx);
        if (ring->poll_delay_us) ring->poll_delay_us(ring->poll_delay_ctx, 5000u);
    }
    if (!ring->version_acked) return LPASS_ERR_STATE;

    rc = glink_smem_send_open(ring, local_cid, chan_name);
    if (rc != LPASS_OK) return rc;
    if (ring_doorbell) ring_doorbell(doorbell_ctx);

    int local_intents_queued = 0;
    for (unsigned i = 0; i < max_polls; ++i) {
        // Strictly gate local RX intents on channel_open && remote_cid != 0 so ADSP has
        // already sent GLINK_CMD_OPEN("apr_audio_svc") and received our OPEN_ACK(remote_cid).
        if (ring->channel_open && ring->remote_cid != 0u && !local_intents_queued) {
            for (uint32_t id = 1u; id <= 8u; ++id) {
                (void)glink_smem_send_rx_intent(ring, id, 1024u);
            }
            local_intents_queued = 1;
            if (ring_doorbell) ring_doorbell(doorbell_ctx);
        }
        if (ring->version_acked && ring->channel_open &&
            ring->remote_cid != 0u && ring->remote_intent_ready &&
            local_intents_queued) {
            break;
        }
        int prc = glink_smem_poll_rx(ring, tmp, sizeof(tmp), &tmp_len, &cmd);
        if (prc == LPASS_OK) {
            if ((cmd == GLINK_CMD_OPEN || cmd == GLINK_CMD_RX_INTENT_REQ ||
                 cmd == GLINK_CMD_CLOSE || cmd == GLINK_CMD_TX_DATA ||
                 cmd == GLINK_CMD_TX_DATA_CONT) && ring_doorbell) {
                ring_doorbell(doorbell_ctx);
            }
            continue;
        }
        if (i > 0u && (i % 40u) == 0u && ring_doorbell) ring_doorbell(doorbell_ctx);
        if (ring->poll_delay_us) ring->poll_delay_us(ring->poll_delay_ctx, 5000u);
    }
    if (ring->channel_open && ring->remote_cid != 0u && !local_intents_queued) {
        for (uint32_t id = 1u; id <= 8u; ++id) {
            (void)glink_smem_send_rx_intent(ring, id, 1024u);
        }
        if (ring_doorbell) ring_doorbell(doorbell_ctx);
    }
    return (ring->version_acked && ring->channel_open &&
            ring->remote_cid != 0u && ring->remote_intent_ready)
               ? LPASS_OK
               : LPASS_ERR_STATE;
}

// ---------------------------------------------------------------------------
// ADSP PIL ELF32/ELF64 .mdt Segment Planner
// ---------------------------------------------------------------------------

#define QCOM_PBT_TYPE_SHIFT 24u
#define QCOM_PBT_TYPE_MASK  7u
#define QCOM_PBT_TYPE_HASH  2u
#define QCOM_PBT_RELOC_BIT  (1u << 27)

int pil_elf_plan_segments(const uint8_t *mdt_buf, size_t mdt_len,
                          uint64_t region_phys, uint64_t region_size,
                          struct pil_elf_plan *out_plan)
{
    if (!mdt_buf || !out_plan || mdt_len < 52u || region_size == 0u) {
        return LPASS_ERR_PARAM;
    }
    if (mdt_buf[0] != 0x7Fu || mdt_buf[1] != 'E' ||
        mdt_buf[2] != 'L' || mdt_buf[3] != 'F') {
        return LPASS_ERR_PROTO;
    }
    uint8_t ei_class = mdt_buf[4];
    if (ei_class != 1u && ei_class != 2u) {
        return LPASS_ERR_PROTO;
    }

    memset(out_plan, 0, sizeof(*out_plan));
    out_plan->elf_class = ei_class;
    out_plan->min_paddr = UINT64_MAX;

    uint64_t phoff = 0;
    uint16_t phentsize = 0;
    uint16_t phnum = 0;
    uint64_t ehdr_size = 0;
    if (ei_class == 1u) {
        if (mdt_len < 52u) return LPASS_ERR_PROTO;
        ehdr_size = 52u;
        out_plan->entry_addr = get_le32(&mdt_buf[24]);
        phoff = get_le32(&mdt_buf[28]);
        phentsize = get_le16(&mdt_buf[42]);
        phnum = get_le16(&mdt_buf[44]);
        if (phentsize < 32u) return LPASS_ERR_PROTO;
    } else {
        if (mdt_len < 64u) return LPASS_ERR_PROTO;
        ehdr_size = 64u;
        out_plan->entry_addr = get_le64(&mdt_buf[24]);
        phoff = get_le64(&mdt_buf[32]);
        phentsize = get_le16(&mdt_buf[54]);
        phnum = get_le16(&mdt_buf[56]);
        if (phentsize < 56u) return LPASS_ERR_PROTO;
    }

    if (phnum == 0u || phnum > PIL_MAX_SEGMENTS) {
        return LPASS_ERR_PROTO;
    }
    uint64_t ph_table_bytes = (uint64_t)phnum * (uint64_t)phentsize;
    if (phoff > mdt_len || ph_table_bytes > mdt_len - phoff) {
        return LPASS_ERR_PROTO;
    }
    out_plan->ehdr_bytes = ehdr_size + ph_table_bytes;

    uint64_t region_end = region_phys + region_size;
    if (region_end < region_phys) {
        return LPASS_ERR_PARAM;
    }

    for (uint16_t i = 0; i < phnum; ++i) {
        const uint8_t *ph = mdt_buf + phoff + (size_t)i * (size_t)phentsize;
        uint32_t p_type = get_le32(&ph[0]);
        uint64_t offset, paddr, filesz, memsz;
        uint32_t flags;
        if (ei_class == 1u) {
            offset = get_le32(&ph[4]);
            paddr = get_le32(&ph[12]);
            filesz = get_le32(&ph[16]);
            memsz = get_le32(&ph[20]);
            flags = get_le32(&ph[24]);
        } else {
            flags = get_le32(&ph[4]);
            offset = get_le64(&ph[8]);
            paddr = get_le64(&ph[24]);
            filesz = get_le64(&ph[32]);
            memsz = get_le64(&ph[40]);
        }
        uint32_t pbt = (flags >> QCOM_PBT_TYPE_SHIFT) & QCOM_PBT_TYPE_MASK;
        if (p_type == 0u && pbt == QCOM_PBT_TYPE_HASH) {
            out_plan->has_hash = 1u;
            out_plan->hash_offset = offset;
            out_plan->hash_bytes = filesz;
            continue;
        }
        if (p_type != 1u) { // PT_LOAD
            continue;
        }
        if (filesz > memsz || memsz == 0u) {
            return LPASS_ERR_PROTO;
        }
        if ((flags & QCOM_PBT_RELOC_BIT) != 0u) {
            out_plan->relocate = 1u;
        }
        if (paddr > UINT64_MAX - memsz) {
            return LPASS_ERR_PROTO;
        }
        uint64_t seg_end = paddr + memsz;
        if (seg_end > UINT64_MAX - 0xFFFull) {
            return LPASS_ERR_PROTO;
        }
        uint64_t seg_end_aligned = (seg_end + 0xFFFull) & ~0xFFFull;
        struct pil_elf_seg *s = &out_plan->segs[out_plan->seg_count++];
        s->seg_index = i;
        s->file_offset = offset;
        s->paddr = paddr;
        s->filesz = filesz;
        s->memsz = memsz;
        s->flags = flags;
        if (paddr < out_plan->min_paddr) out_plan->min_paddr = paddr;
        if (seg_end_aligned > out_plan->max_paddr) out_plan->max_paddr = seg_end_aligned;
    }
    if (out_plan->seg_count == 0u || out_plan->min_paddr >= out_plan->max_paddr) {
        return LPASS_ERR_PROTO;
    }
    out_plan->span_size = out_plan->max_paddr - out_plan->min_paddr;
    if (out_plan->span_size > region_size) {
        return LPASS_ERR_PROTO;
    }
    uint64_t base = out_plan->relocate ? out_plan->min_paddr : region_phys;
    for (uint32_t i = 0; i < out_plan->seg_count; ++i) {
        struct pil_elf_seg *s = &out_plan->segs[i];
        if (!out_plan->relocate &&
            (s->paddr < region_phys || s->paddr >= region_end || s->memsz > region_end - s->paddr)) {
            return LPASS_ERR_PROTO;
        }
        if (s->paddr < base) {
            return LPASS_ERR_PROTO;
        }
        s->region_offset = s->paddr - base;
        if (s->region_offset > region_size || s->memsz > region_size - s->region_offset) {
            return LPASS_ERR_PROTO;
        }
    }
    uint64_t raw_meta = out_plan->ehdr_bytes + out_plan->hash_bytes;
    out_plan->meta_bytes = (raw_meta + 0xFFFull) & ~0xFFFull;
    return LPASS_OK;
}

int pil_elf_validate_file_bounds(const struct pil_elf_plan *plan, size_t file_len)
{
    if (!plan || !plan->has_hash || plan->ehdr_bytes > file_len ||
        plan->hash_offset > file_len || plan->hash_bytes > file_len - plan->hash_offset) {
        return LPASS_ERR_PROTO;
    }
    for (uint32_t i = 0u; i < plan->seg_count; ++i) {
        const struct pil_elf_seg *s = &plan->segs[i];
        // BSS-only PT_LOAD segments (filesz == 0, memsz > 0) may carry a page-aligned
        // p_offset past EOF (e.g. stock SM8250 adsp.mbn seg 19: off=0x127b000 > len=0x127a0ac);
        // zero bytes are read from the file for them, so only validate file bounds when filesz > 0.
        if (s->filesz > 0u &&
            (s->file_offset > file_len || s->filesz > file_len - s->file_offset)) {
            return LPASS_ERR_PROTO;
        }
    }
    return LPASS_OK;
}

// ---------------------------------------------------------------------------
// APR v2 & Q6AFE / Q6ASM Builders
// ---------------------------------------------------------------------------

uint16_t apr_make_hdr_field(uint8_t msg_type, uint8_t hdr_bytes)
{
    uint16_t words = (uint16_t)((hdr_bytes / 4u) & 0x0Fu);
    uint16_t type = (uint16_t)(msg_type & 0x03u);
    return (uint16_t)(APR_PKT_VER | (words << 4) | (type << 8));
}

int apr_encode_packet(uint8_t *out, size_t cap, const struct apr_pkt_hdr *hdr,
                      const void *payload, size_t payload_len, size_t *out_len)
{
    if (!out || !hdr || !out_len) {
        return LPASS_ERR_PARAM;
    }
    if (payload_len > 0u && !payload) {
        return LPASS_ERR_PARAM;
    }
    if (payload_len > (size_t)(UINT16_MAX - APR_HDR_SIZE)) {
        return LPASS_ERR_PARAM;
    }
    size_t total = APR_HDR_SIZE + payload_len;
    if (total > cap) {
        return LPASS_ERR_NOMEM;
    }

    put_le16(&out[0], hdr->hdr_field);
    put_le16(&out[2], (uint16_t)total);
    out[4] = hdr->src_svc;
    out[5] = hdr->src_domain;
    put_le16(&out[6], hdr->src_port);
    out[8] = hdr->dest_svc;
    out[9] = hdr->dest_domain;
    put_le16(&out[10], hdr->dest_port);
    put_le32(&out[12], hdr->token);
    put_le32(&out[16], hdr->opcode);

    if (payload_len > 0u) {
        memcpy(&out[APR_HDR_SIZE], payload, payload_len);
    }
    *out_len = total;
    return LPASS_OK;
}

int apr_decode_header(const uint8_t *pkt, size_t len, struct apr_pkt_hdr *out_hdr)
{
    if (!pkt || !out_hdr) {
        return LPASS_ERR_PARAM;
    }
    if (len < APR_HDR_SIZE) {
        return LPASS_ERR_PROTO;
    }
    uint16_t hdr_field = get_le16(&pkt[0]);
    uint16_t pkt_size = get_le16(&pkt[2]);
    uint16_t hdr_words = (hdr_field >> 4) & 0x0Fu;
    // Matches mainline Linux drivers/soc/qcom/apr.c:204 (`ver > APR_PKT_VER + 1`).
    if ((hdr_field & 0x0Fu) > (APR_PKT_VER + 1u) || hdr_words < APR_HDR_LEN_WORDS) {
        return LPASS_ERR_PROTO;
    }
    if (pkt_size < APR_HDR_SIZE || (size_t)pkt_size > len) {
        return LPASS_ERR_PROTO;
    }

    out_hdr->hdr_field = hdr_field;
    out_hdr->pkt_size = pkt_size;
    out_hdr->src_svc = pkt[4];
    out_hdr->src_domain = pkt[5];
    out_hdr->src_port = get_le16(&pkt[6]);
    out_hdr->dest_svc = pkt[8];
    out_hdr->dest_domain = pkt[9];
    out_hdr->dest_port = get_le16(&pkt[10]);
    out_hdr->token = get_le32(&pkt[12]);
    out_hdr->opcode = get_le32(&pkt[16]);
    return LPASS_OK;
}

static struct apr_pkt_hdr make_adsp_hdr(uint8_t dest_svc, uint16_t dest_port,
                                        uint16_t src_port, uint32_t token,
                                        uint32_t opcode)
{
    struct apr_pkt_hdr h;
    memset(&h, 0, sizeof(h));
    h.hdr_field = apr_make_hdr_field(APR_MSG_TYPE_SEQ_CMD, APR_HDR_SIZE);
    h.src_svc = dest_svc;
    h.src_domain = APR_DOMAIN_APPS;
    h.src_port = src_port;
    h.dest_svc = dest_svc;
    h.dest_domain = APR_DOMAIN_ADSP;
    h.dest_port = dest_port;
    h.token = token;
    h.opcode = opcode;
    return h;
}

int q6core_build_get_fwk_version(uint8_t *out, size_t cap, uint32_t token,
                                 size_t *out_len)
{
    if (!out || !out_len) return LPASS_ERR_PARAM;
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_CORE, 0u, 0u,
                                           token, AVCS_CMD_GET_FWK_VERSION);
    return apr_encode_packet(out, cap, &hdr, NULL, 0u, out_len);
}

int q6afe_build_clock_set(uint8_t *out, size_t cap, uint32_t token,
                          uint16_t port_id, uint32_t clk_id,
                          uint32_t freq_hz, uint32_t enable, size_t *out_len)
{
    (void)port_id;
    if (!out || !out_len) return LPASS_ERR_PARAM;
    // afe_svc_cmd_set_param (16B) + afe_port_param_data_v2 (12B) + afe_clk_set (20B) = 48B
    // Matches Linux 6.18.54 sound/soc/qcom/qdsp6/q6afe.c:616-623, 1073-1117.
    uint8_t payload[48];
    memset(payload, 0, sizeof(payload));
    put_le32(&payload[0], 12u + 20u); // payload_size (u32 at [0..3]) = 32
    put_le32(&payload[16], AFE_MODULE_CLOCK_SET);
    put_le32(&payload[20], AFE_PARAM_ID_CLOCK_SET);
    put_le16(&payload[24], 20u); // param_size = sizeof(struct afe_clk_set)
    put_le32(&payload[28], 1u);  // clk_set_minor_version = 1
    put_le32(&payload[32], clk_id);
    put_le32(&payload[36], freq_hz);
    put_le16(&payload[40], Q6AFE_LPASS_CLK_ATTR_COUPLE_NO);
    put_le16(&payload[42], 0u);  // clk_root = 0 (default)
    put_le32(&payload[44], enable ? 1u : 0u);

    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_AFE, 0u, 0u,
                                           token, AFE_SVC_CMD_SET_PARAM);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6afe_build_tdm_slot_mapping(uint8_t *out, size_t cap, uint32_t token,
                                 const struct q6afe_tdm_cfg *cfg, size_t *out_len)
{
    if (!out || !out_len || !cfg) return LPASS_ERR_PARAM;
    if (cfg->num_channels == 0u || cfg->num_channels > 8u || cfg->slot_width == 0u) {
        return LPASS_ERR_PARAM;
    }

    // afe_port_cmd_set_param_v2 (16B) + afe_port_param_data_v2 (12B) +
    // afe_param_id_slot_mapping_cfg (28B) = 56B (Linux q6afe.c:625-631, 1372-1382).
    uint8_t payload[56];
    memset(payload, 0, sizeof(payload));
    put_le16(&payload[0], cfg->port_id);
    put_le16(&payload[2], 12u + 28u); // payload_size = 40

    put_le32(&payload[16], AFE_MODULE_TDM);
    put_le32(&payload[20], AFE_PARAM_ID_PORT_SLOT_MAPPING_CONFIG);
    put_le16(&payload[24], 28u); // param_size = sizeof(afe_param_id_slot_mapping_cfg)

    put_le32(&payload[28], AFE_API_VERSION_SLOT_MAPPING_CONFIG); // minor_version = 1
    put_le16(&payload[32], cfg->num_channels);
    put_le16(&payload[34], cfg->bit_width);
    put_le32(&payload[36], 0u); // data_align_type = 0

    uint16_t slot_bytes = (cfg->slot_width >= 8u) ? (uint16_t)(cfg->slot_width / 8u) : 4u;
    for (uint16_t i = 0u; i < 8u; ++i) {
        uint16_t off = (i < cfg->num_channels) ? (uint16_t)(i * slot_bytes) : 0xFFFFu;
        put_le16(&payload[40u + i * 2u], off);
    }

    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_AFE, 0u, 0u,
                                           token, AFE_PORT_CMD_SET_PARAM_V2);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6afe_build_tdm_set_param(uint8_t *out, size_t cap, uint32_t token,
                              const struct q6afe_tdm_cfg *cfg, size_t *out_len)
{
    if (!cfg) return LPASS_ERR_PARAM;
    if (cfg->sample_rate == 0u || cfg->num_channels == 0u ||
        cfg->nslots_per_frame == 0u || cfg->slot_width == 0u) {
        return LPASS_ERR_PARAM;
    }

    // afe_port_cmd_set_param_v2 (16B) + afe_port_param_data_v2 (12B) +
    // afe_param_id_tdm_cfg (36B) = 64B (matching Linux sound/soc/qcom/qdsp6/q6afe.c).
    uint8_t payload[64];
    memset(payload, 0, sizeof(payload));
    put_le16(&payload[0], cfg->port_id);
    put_le16(&payload[2], 12u + 36u); // payload_size (u16 at [2..3])

    put_le32(&payload[16], AFE_MODULE_AUDIO_DEV_INTERFACE);
    put_le32(&payload[20], AFE_PARAM_ID_TDM_CONFIG);
    put_le16(&payload[24], 36u); // param_size

    put_le32(&payload[28], AFE_API_VERSION_TDM_CONFIG);
    put_le32(&payload[32], cfg->num_channels);
    put_le32(&payload[36], cfg->sample_rate);
    put_le32(&payload[40], cfg->bit_width);
    put_le16(&payload[44], AFE_TDM_DATA_FORMAT_LINEAR);
    put_le16(&payload[46], cfg->sync_mode);
    put_le16(&payload[48], cfg->sync_src);
    put_le16(&payload[50], cfg->nslots_per_frame);
    put_le16(&payload[52], 0u); // ctrl_data_out_enable
    put_le16(&payload[54], cfg->invert_sync);
    put_le16(&payload[56], cfg->data_delay);
    put_le16(&payload[58], cfg->slot_width);
    put_le32(&payload[60], cfg->slot_mask);

    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_AFE, 0u, 0u,
                                           token, AFE_PORT_CMD_SET_PARAM_V2);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6afe_build_cdc_dma_set_param(uint8_t *out, size_t cap, uint32_t token,
                                  uint16_t port_id, uint32_t sample_rate,
                                  uint16_t channels, uint16_t bit_width,
                                  uint32_t active_ch_mask, size_t *out_len)
{
    if (!out || !out_len || sample_rate == 0u || channels == 0u || channels > 8u ||
        (bit_width != 16u && bit_width != 24u && bit_width != 32u)) {
        return LPASS_ERR_PARAM;
    }
    // afe_port_cmd_set_param_v2 (16B) + afe_port_param_data_v2 (12B) +
    // afe_param_id_cdc_dma_cfg (16B) = 44B
    uint8_t payload[44];
    memset(payload, 0, sizeof(payload));
    put_le16(&payload[0], port_id);
    put_le16(&payload[2], 12u + 16u); // payload_size

    put_le32(&payload[16], AFE_MODULE_AUDIO_DEV_INTERFACE);
    put_le32(&payload[20], AFE_PARAM_ID_CDC_DMA_CONFIG);
    put_le16(&payload[24], 16u); // param_size

    // struct afe_param_id_cdc_dma_cfg (16B): u32 ver, u32 sr, u16 bitw, u16 fmt, u16 ch, u16 mask
    // Matches Linux 6.18.54 sound/soc/qcom/qdsp6/q6afe.c:514-521.
    put_le32(&payload[28], AFE_API_VERSION_CDC_DMA_CONFIG);
    put_le32(&payload[32], sample_rate);
    put_le16(&payload[36], bit_width);
    put_le16(&payload[38], AFE_TDM_DATA_FORMAT_LINEAR);
    put_le16(&payload[40], channels);
    put_le16(&payload[42], (uint16_t)(active_ch_mask & 0xFFFFu));

    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_AFE, 0u, 0u,
                                           token, AFE_PORT_CMD_SET_PARAM_V2);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6afe_build_port_cmd(uint8_t *out, size_t cap, uint32_t token,
                         uint16_t port_id, uint32_t opcode, size_t *out_len)
{
    uint8_t payload[4];
    memset(payload, 0, sizeof(payload));
    put_le16(&payload[0], port_id);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_AFE, 0u, 0u, token, opcode);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

static void q6dsp_fill_channel_map(uint8_t ch_map[8], uint16_t channels)
{
    // Matches Linux 6.18.54 sound/soc/qcom/qdsp6/q6dsp-common.c:49-58
    memset(ch_map, 0, 8u);
    switch (channels) {
    case 1u:
        ch_map[0] = 3u; // PCM_CHANNEL_FC
        break;
    case 2u:
        ch_map[0] = 1u; ch_map[1] = 2u; // FL, FR
        break;
    case 3u:
        ch_map[0] = 1u; ch_map[1] = 2u; ch_map[2] = 3u;
        break;
    case 4u:
        ch_map[0] = 1u; ch_map[1] = 2u; ch_map[2] = 4u; ch_map[3] = 5u;
        break;
    case 5u:
        ch_map[0] = 1u; ch_map[1] = 2u; ch_map[2] = 3u; ch_map[3] = 4u; ch_map[4] = 5u;
        break;
    case 6u:
        ch_map[0] = 1u; ch_map[1] = 2u; ch_map[2] = 6u; ch_map[3] = 3u;
        ch_map[4] = 4u; ch_map[5] = 5u;
        break;
    case 8u:
        ch_map[0] = 1u; ch_map[1] = 2u; ch_map[2] = 6u; ch_map[3] = 3u;
        ch_map[4] = 4u; ch_map[5] = 5u; ch_map[6] = 8u; ch_map[7] = 9u;
        break;
    default:
        for (uint16_t i = 0u; i < channels && i < 8u; ++i) {
            ch_map[i] = (uint8_t)(i + 1u);
        }
        break;
    }
}

int q6adm_build_device_open_v5_mode(uint8_t *out, size_t cap, uint32_t token,
                                    uint16_t afe_port_id, uint16_t mode,
                                    uint16_t channels, uint32_t sample_rate,
                                    uint16_t bits_per_sample, size_t *out_len)
{
    if (sample_rate == 0u || channels == 0u || channels > 8u ||
        (mode != ADM_CMD_DEVICE_OPEN_MODE_RX && mode != ADM_CMD_DEVICE_OPEN_MODE_TX) ||
        (bits_per_sample != 16u && bits_per_sample != 24u && bits_per_sample != 32u)) {
        return LPASS_ERR_PARAM;
    }
    // adm_cmd_device_open_v5 (28B): flags(2), mode(2), ep1(2), ep2(2)=0,
    // topology_id(4)=0x00010312 (NULL_COPP_TOPOLOGY, matches Linux q6routing.c:393),
    // num_ch(2), bit_width(2), sample_rate(4), ch_map[8].
    uint8_t payload[28];
    memset(payload, 0, sizeof(payload));
    put_le16(&payload[0], 0u);
    put_le16(&payload[2], mode);
    put_le16(&payload[4], afe_port_id);
    put_le16(&payload[6], 0u);
    put_le32(&payload[8], 0x00010312u); // NULL_COPP_TOPOLOGY (Linux q6adm.h:8)
    put_le16(&payload[12], channels);
    put_le16(&payload[14], bits_per_sample);
    put_le32(&payload[16], sample_rate);
    q6dsp_fill_channel_map(&payload[20], channels);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ADM, afe_port_id, afe_port_id,
                                           token, ADM_CMD_DEVICE_OPEN_V5);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6adm_build_device_open_v5(uint8_t *out, size_t cap, uint32_t token,
                               uint16_t afe_port_id, uint16_t channels,
                               uint32_t sample_rate, uint16_t bits_per_sample,
                               size_t *out_len)
{
    return q6adm_build_device_open_v5_mode(out, cap, token, afe_port_id,
                                           ADM_CMD_DEVICE_OPEN_MODE_RX, channels,
                                           sample_rate, bits_per_sample, out_len);
}

int q6adm_build_matrix_map_routings_v5_dir(uint8_t *out, size_t cap, uint32_t token,
                                           uint32_t matrix_id, uint16_t session_id,
                                           uint16_t copp_id, size_t *out_len)
{
    if (session_id == 0u ||
        (matrix_id != ADM_MATRIX_ID_AUDIO_RX && matrix_id != ADM_MATRIX_ID_AUDIO_TX)) {
        return LPASS_ERR_PARAM;
    }
    // adm_cmd_matrix_map_routings_v5 (8B) + session_map_node_v5 (8B) = 16B
    uint8_t payload[16];
    memset(payload, 0, sizeof(payload));
    put_le32(&payload[0], matrix_id);
    put_le32(&payload[4], 1u); // num_sessions
    put_le16(&payload[8], session_id);
    put_le16(&payload[10], 1u); // num_copps
    put_le16(&payload[12], copp_id);
    put_le16(&payload[14], 0u);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ADM, 0u, 0u,
                                           token, ADM_CMD_MATRIX_MAP_ROUTINGS_V5);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6adm_build_matrix_map_routings_v5(uint8_t *out, size_t cap, uint32_t token,
                                       uint16_t session_id, uint16_t copp_id,
                                       size_t *out_len)
{
    return q6adm_build_matrix_map_routings_v5_dir(out, cap, token,
                                                  ADM_MATRIX_ID_AUDIO_RX,
                                                  session_id, copp_id, out_len);
}

static uint16_t make_asm_port(uint16_t session_id, uint16_t stream_id)
{
    return (uint16_t)(((session_id & 0xFFu) << 8) | (stream_id & 0xFFu));
}

static uint64_t q6asm_adsp_dma_addr(uint64_t phys_addr)
{
    return ((phys_addr >> 32) == 0ULL) ? (phys_addr | SM8250_ADSP_AUDIO_SMMU_SID_HI) : phys_addr;
}

int q6asm_build_mem_map_regions(uint8_t *out, size_t cap, uint32_t token,
                                uint16_t session_id, uint64_t phys_addr,
                                uint32_t size_bytes, size_t *out_len)
{
    (void)session_id;
    if (phys_addr == 0ULL || size_bytes == 0u) return LPASS_ERR_PARAM;
    const uint64_t adsp_addr = q6asm_adsp_dma_addr(phys_addr);
    // Linux q6asm.c: avs_cmd_shared_mem_map_regions (8B) + avs_shared_map_region_payload (12B) = 20B,
    // sent to ASM service port 0 (src_port=0, dst_port=0).
    uint8_t payload[20];
    memset(payload, 0, sizeof(payload));
    put_le16(&payload[0], ADSP_MEMORY_MAP_SHMEM8_4K_POOL); // mem_pool_id = 3
    put_le16(&payload[2], 1u);                             // num_regions = 1
    put_le32(&payload[4], 0u);                             // property_flag = 0 (physical)
    put_le32(&payload[8], (uint32_t)(adsp_addr & 0xFFFFFFFFu));
    put_le32(&payload[12], (uint32_t)((adsp_addr >> 32) & 0xFFFFFFFFu));
    put_le32(&payload[16], size_bytes);

    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, 0u, 0u,
                                           token, ASM_CMD_SHARED_MEM_MAP_REGIONS);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6asm_build_mem_unmap_regions(uint8_t *out, size_t cap, uint32_t token,
                                  uint16_t session_id, uint32_t mem_map_handle,
                                  size_t *out_len)
{
    (void)session_id;
    if (mem_map_handle == 0u) return LPASS_ERR_PARAM;
    uint8_t payload[4];
    put_le32(&payload[0], mem_map_handle);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, 0u, 0u,
                                           token, ASM_CMD_SHARED_MEM_UNMAP_REGIONS);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6asm_build_open_write_v3(uint8_t *out, size_t cap, uint32_t token,
                              uint16_t session_id, uint16_t stream_id,
                              uint32_t sample_rate, uint16_t channels,
                              uint16_t bits_per_sample, size_t *out_len)
{
    (void)sample_rate;
    if (sample_rate == 0u || channels == 0u ||
        (bits_per_sample != 16u && bits_per_sample != 24u && bits_per_sample != 32u)) {
        return LPASS_ERR_PARAM;
    }
    // asm_stream_cmd_open_write_v3 (16B): mode_flags(4)=0, sink_ep_type(2)=0,
    // bits_per_sample(2), postproc_topo_id(4), dec_fmt_id(4)=MULTI_CHANNEL_PCM_V2.
    uint8_t payload[16];
    memset(payload, 0, sizeof(payload));
    put_le16(&payload[6], bits_per_sample);
    put_le32(&payload[8], 0x00010C68u); // ASM_NULL_POPP_TOPOLOGY (Linux q6asm.c:30, 955)
    put_le32(&payload[12], ASM_MEDIA_FMT_MULTI_CHANNEL_PCM_V2);

    uint16_t port = make_asm_port(session_id, stream_id);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, port, port,
                                           token, ASM_STREAM_CMD_OPEN_WRITE_V3);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6asm_build_open_read_v3(uint8_t *out, size_t cap, uint32_t token,
                             uint16_t session_id, uint16_t stream_id,
                             uint32_t sample_rate, uint16_t channels,
                             uint16_t bits_per_sample, size_t *out_len)
{
    (void)sample_rate;
    if (sample_rate == 0u || channels == 0u || channels > 8u ||
        (bits_per_sample != 16u && bits_per_sample != 24u && bits_per_sample != 32u)) {
        return LPASS_ERR_PARAM;
    }
    // asm_stream_cmd_open_read_v3 (20B): mode_flags(4)=0, src_endpointtype(4)=0,
    // preprocopo_id(4)=0x00010BE4, enc_cfg_id(4)=MULTI_CHANNEL_PCM_V2,
    // bits_per_sample(2), reserved(2).
    uint8_t payload[20];
    memset(payload, 0, sizeof(payload));
    put_le32(&payload[8], 0x00010BE4u); // ASM_STREAM_PREPROC_TOPO_ID_DEFAULT
    put_le32(&payload[12], ASM_MEDIA_FMT_MULTI_CHANNEL_PCM_V2);
    put_le16(&payload[16], bits_per_sample);

    uint16_t port = make_asm_port(session_id, stream_id);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, port, port,
                                           token, ASM_STREAM_CMD_OPEN_READ_V3);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6asm_build_media_fmt_update_v2(uint8_t *out, size_t cap, uint32_t token,
                                    uint16_t session_id, uint16_t stream_id,
                                    uint32_t sample_rate, uint16_t channels,
                                    uint16_t bits_per_sample, size_t *out_len)
{
    if (sample_rate == 0u || channels == 0u || channels > 8u ||
        (bits_per_sample != 16u && bits_per_sample != 24u && bits_per_sample != 32u)) {
        return LPASS_ERR_PARAM;
    }
    // asm_data_cmd_media_fmt_update_v2 (4B fmt_blk_size) +
    // asm_multi_channel_pcm_fmt_blk_v2 body (20B) = 24B (matches Linux q6asm.c:1115).
    uint8_t payload[24];
    memset(payload, 0, sizeof(payload));
    put_le32(&payload[0], 20u); // fmt_blk_size = sizeof(*fmt) - sizeof(fmt_blk)
    put_le16(&payload[4], channels);
    put_le16(&payload[6], bits_per_sample);
    put_le32(&payload[8], sample_rate);
    put_le16(&payload[12], 1u); // is_signed = 1
    q6dsp_fill_channel_map(&payload[16], channels);
    uint16_t port = make_asm_port(session_id, stream_id);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, port, port,
                                           token, ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6asm_build_run_v2(uint8_t *out, size_t cap, uint32_t token,
                       uint16_t session_id, uint16_t stream_id, size_t *out_len)
{
    // asm_session_cmd_run_v2 (12B): flags(4)=0, time_lsw(4)=0, time_msw(4)=0
    uint8_t payload[12];
    memset(payload, 0, sizeof(payload));
    uint16_t port = make_asm_port(session_id, stream_id);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, port, port,
                                           token, ASM_SESSION_CMD_RUN_V2);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6asm_build_write_v2(uint8_t *out, size_t cap, uint32_t token,
                         uint16_t session_id, uint16_t stream_id,
                         uint32_t mem_map_handle, uint64_t phys_addr,
                         uint32_t size_bytes, uint32_t flags, size_t *out_len)
{
    if (size_bytes == 0u || phys_addr == 0ULL) {
        return LPASS_ERR_PARAM;
    }
    // asm_data_cmd_write_v2 (32B): buf_addr_lsw(0), buf_addr_msw(4), mem_map_handle(8),
    // buf_size(12), seq_id(16), timestamp_lsw(20), timestamp_msw(24), flags(28).
    const uint64_t adsp_addr = q6asm_adsp_dma_addr(phys_addr);
    uint8_t payload[32];
    memset(payload, 0, sizeof(payload));
    put_le32(&payload[0], (uint32_t)(adsp_addr & 0xFFFFFFFFu));
    put_le32(&payload[4], (uint32_t)((adsp_addr >> 32) & 0xFFFFFFFFu));
    put_le32(&payload[8], mem_map_handle);
    put_le32(&payload[12], size_bytes);
    put_le32(&payload[28], flags);

    uint16_t port = make_asm_port(session_id, stream_id);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, port, port,
                                           token, ASM_DATA_CMD_WRITE_V2);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6asm_build_read_v2(uint8_t *out, size_t cap, uint32_t token,
                        uint16_t session_id, uint16_t stream_id,
                        uint32_t mem_map_handle, uint64_t phys_addr,
                        uint32_t size_bytes, uint32_t seq_id, size_t *out_len)
{
    if (size_bytes == 0u || phys_addr == 0ULL) {
        return LPASS_ERR_PARAM;
    }
    // asm_data_cmd_read_v2 (20B): buf_addr_lsw(0), buf_addr_msw(4),
    // mem_map_handle(8), buf_size(12), seq_id(16).
    const uint64_t adsp_addr = q6asm_adsp_dma_addr(phys_addr);
    uint8_t payload[20];
    memset(payload, 0, sizeof(payload));
    put_le32(&payload[0], (uint32_t)(adsp_addr & 0xFFFFFFFFu));
    put_le32(&payload[4], (uint32_t)((adsp_addr >> 32) & 0xFFFFFFFFu));
    put_le32(&payload[8], mem_map_handle);
    put_le32(&payload[12], size_bytes);
    put_le32(&payload[16], seq_id);

    uint16_t port = make_asm_port(session_id, stream_id);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, port, port,
                                           token, ASM_DATA_CMD_READ_V2);
    return apr_encode_packet(out, cap, &hdr, payload, sizeof(payload), out_len);
}

int q6asm_build_close(uint8_t *out, size_t cap, uint32_t token,
                      uint16_t session_id, uint16_t stream_id, size_t *out_len)
{
    uint16_t port = make_asm_port(session_id, stream_id);
    struct apr_pkt_hdr hdr = make_adsp_hdr(APR_SVC_ADSP_ASM, port, port,
                                           token, ASM_STREAM_CMD_CLOSE);
    return apr_encode_packet(out, cap, &hdr, NULL, 0u, out_len);
}

// ---------------------------------------------------------------------------
// High-Level LPASS Audio Lifecycle
// ---------------------------------------------------------------------------

static int send_apr_and_notify(struct sm8250_lpass_audio *ctx,
                               const uint8_t *pkt, size_t len)
{
    if (!ctx || !ctx->ops || !ctx->ops->send_apr) {
        return LPASS_ERR_PARAM;
    }
    int rc = ctx->ops->send_apr(ctx->ops->ctx, pkt, len);
    if (rc != 0) {
        return LPASS_ERR_IO;
    }
    ctx->apr_tx_count++;
    if (ctx->ops->ring_ipcc) {
        ctx->ops->ring_ipcc(ctx->ops->ctx, SM8250_IPCC_CLIENT_LPASS,
                            SM8250_IPCC_SIGNAL_GLINK);
    }
    return LPASS_OK;
}

void sm8250_lpass_audio_init(struct sm8250_lpass_audio *ctx,
                             const struct sm8250_lpass_transport_ops *ops)
{
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->ops = ops;
    ctx->state = LPASS_STATE_UNINIT;
    ctx->next_token = 1u;
    ctx->asm_session_id = 1u;
    ctx->asm_stream_id = 1u;
    ctx->tx_afe_port_id = AFE_PORT_ID_TX_CODEC_DMA_TX_3;
    ctx->tx_asm_session_id = 2u;
    ctx->tx_asm_stream_id = 1u;
    ctx->tdm.port_id = AFE_PORT_ID_TERTIARY_TDM_RX_0;
    ctx->tdm.sample_rate = 48000u;
    ctx->tdm.bit_width = 16u;
    ctx->tdm.num_channels = 8u;
    ctx->tdm.nslots_per_frame = 8u;
    ctx->tdm.slot_width = 32u;
    ctx->tdm.slot_mask = 0xFFu;
    ctx->tdm.sync_mode = AFE_TDM_SYNC_SHORT;
    ctx->tdm.sync_src = AFE_TDM_SYNC_SRC_INTERNAL;
    ctx->tdm.invert_sync = 1u;
    ctx->tdm.data_delay = 1u;
}

int sm8250_lpass_audio_bringup(struct sm8250_lpass_audio *ctx)
{
    if (!ctx || !ctx->ops || !ctx->ops->pil_boot_adsp || !ctx->ops->glink_open) {
        return LPASS_ERR_PARAM;
    }
    int rc = ctx->ops->pil_boot_adsp(ctx->ops->ctx);
    if (rc != 0) {
        return (rc < 0) ? rc : LPASS_ERR_IO;
    }
    ctx->state = LPASS_STATE_PIL_READY;

    rc = ctx->ops->glink_open(ctx->ops->ctx, SM8250_GLINK_LABEL_LPASS,
                              SM8250_APR_GLINK_CHANNEL);
    if (rc != 0) {
        return (rc < 0) ? rc : LPASS_ERR_IO;
    }
    ctx->state = LPASS_STATE_GLINK_OPEN;
    ctx->state = LPASS_STATE_APR_READY;

    // Best-effort APR_SVC_ADSP_CORE readiness probe before Q6AFE/Q6ADM/Q6ASM commands.
    (void)sm8250_lpass_audio_probe_q6core(ctx);
    return LPASS_OK;
}

int sm8250_lpass_audio_probe_q6core(struct sm8250_lpass_audio *ctx)
{
    if (!ctx) return LPASS_ERR_PARAM;
    if (ctx->state < LPASS_STATE_APR_READY) return LPASS_ERR_STATE;
    if (!ctx->ops || !ctx->ops->send_apr) return LPASS_ERR_STATE;

    ctx->q6core_ready = 0u;
    uint8_t pkt[64];
    size_t len = 0u;
    int rc = q6core_build_get_fwk_version(pkt, sizeof(pkt), ctx->next_token++, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    if (ctx->ops->recv_apr) {
        uint8_t rx[512];
        int got_rsp = 0;
        int hard_err = 0;
        for (unsigned wait = 0u; wait < 1000u && !got_rsp && !hard_err; ) {
            int rrc = LPASS_ERR_NOENT;
            for (unsigned drain = 0u; drain < 64u && !got_rsp; ++drain) {
                size_t rx_len = 0u;
                rrc = ctx->ops->recv_apr(ctx->ops->ctx, rx, sizeof(rx), &rx_len);
                if (rrc == LPASS_OK) {
                    if (rx_len == 0u) {
                        continue;
                    }
                    struct apr_pkt_hdr rx_hdr;
                    int dec_ok = (apr_decode_header(rx, rx_len, &rx_hdr) == LPASS_OK);
                    int hrc = sm8250_lpass_audio_handle_apr_rx(ctx, rx, rx_len);
                    if (dec_ok &&
                        (rx_hdr.opcode == AVCS_CMDRSP_GET_FWK_VERSION ||
                         (rx_hdr.opcode == APR_BASIC_RSP_RESULT && hrc == LPASS_OK))) {
                        ctx->q6core_ready = 1u;
                        got_rsp = 1;
                    }
                } else if (rrc == LPASS_ERR_NOENT) {
                    break;
                } else {
                    hard_err = 1;
                    break;
                }
            }
            if (!got_rsp && !hard_err) {
                wait++;
                if (rrc == LPASS_ERR_NOENT && ctx->ops->delay_us) {
                    ctx->ops->delay_us(ctx->ops->ctx, 500u);
                }
            }
        }
    }
    return ctx->q6core_ready ? LPASS_OK : LPASS_ERR_STATE;
}

static int wait_for_apr_rsp(struct sm8250_lpass_audio *ctx,
                            uint32_t expected_opcode,
                            uint32_t expected_cmd_opcode)
{
    if (!ctx || !ctx->ops || !ctx->ops->recv_apr) {
        return LPASS_OK;
    }
    uint8_t rx[512];
    int hard_err = 0;
    for (unsigned wait = 0u; wait < 1000u && !hard_err; ) {
        int rrc = LPASS_ERR_NOENT;
        for (unsigned drain = 0u; drain < 64u; ++drain) {
            size_t rx_len = 0u;
            rrc = ctx->ops->recv_apr(ctx->ops->ctx, rx, sizeof(rx), &rx_len);
            if (rrc == LPASS_OK) {
                if (rx_len == 0u) {
                    // GLINK control frame drained without burning timeout budget.
                    continue;
                }
                struct apr_pkt_hdr rx_hdr;
                int dec_ok = (apr_decode_header(rx, rx_len, &rx_hdr) == LPASS_OK);
                int hrc = sm8250_lpass_audio_handle_apr_rx(ctx, rx, rx_len);
                if (dec_ok && rx_hdr.opcode == expected_opcode) {
                    if (expected_opcode == APR_BASIC_RSP_RESULT && expected_cmd_opcode != 0u) {
                        size_t hdr_bytes = (size_t)(((rx_hdr.hdr_field >> 4) & 0x0Fu) * 4u);
                        if (hdr_bytes < APR_HDR_SIZE || hdr_bytes > (size_t)rx_hdr.pkt_size) {
                            hdr_bytes = APR_HDR_SIZE;
                        }
                        if ((size_t)rx_hdr.pkt_size >= hdr_bytes + 8u) {
                            uint32_t rsp_cmd = get_le32(rx + hdr_bytes);
                            if (rsp_cmd != expected_cmd_opcode) {
                                continue;
                            }
                        }
                    }
                    return hrc;
                }
            } else if (rrc == LPASS_ERR_NOENT) {
                break;
            } else {
                hard_err = 1;
                break;
            }
        }
        if (!hard_err) {
            wait++;
            if (rrc == LPASS_ERR_NOENT && ctx->ops->delay_us) {
                ctx->ops->delay_us(ctx->ops->ctx, 500u);
            }
        }
    }
    return LPASS_ERR_IO;
}

int sm8250_lpass_audio_start_tdm(struct sm8250_lpass_audio *ctx,
                                 const struct q6afe_tdm_cfg *cfg)
{
    if (!ctx || !cfg) return LPASS_ERR_PARAM;
    if (ctx->state < LPASS_STATE_APR_READY) return LPASS_ERR_STATE;

    uint8_t pkt[128];
    size_t len = 0;
    const uint32_t bclk_hz = cfg->sample_rate * (uint32_t)cfg->num_channels * (uint32_t)cfg->slot_width;
    int rc = q6afe_build_clock_set(pkt, sizeof(pkt), ctx->next_token++,
                                   cfg->port_id, Q6AFE_LPASS_CLK_ID_TER_TDM_IBIT,
                                   bclk_hz, 1u, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, APR_BASIC_RSP_RESULT, AFE_SVC_CMD_SET_PARAM);
    if (rc != LPASS_OK) return rc;

    rc = q6afe_build_tdm_set_param(pkt, sizeof(pkt), ctx->next_token++, cfg, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, APR_BASIC_RSP_RESULT, AFE_PORT_CMD_SET_PARAM_V2);
    if (rc != LPASS_OK) return rc;

    rc = q6afe_build_tdm_slot_mapping(pkt, sizeof(pkt), ctx->next_token++, cfg, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, APR_BASIC_RSP_RESULT, AFE_PORT_CMD_SET_PARAM_V2);
    if (rc != LPASS_OK) return rc;

    rc = q6afe_build_port_cmd(pkt, sizeof(pkt), ctx->next_token++,
                              cfg->port_id, AFE_PORT_CMD_DEVICE_START, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, APR_BASIC_RSP_RESULT, AFE_PORT_CMD_DEVICE_START);
    if (rc != LPASS_OK) return rc;

    ctx->tdm = *cfg;
    ctx->state = LPASS_STATE_AFE_STARTED;
    return LPASS_OK;
}

int sm8250_lpass_audio_map_pcm_buffer(struct sm8250_lpass_audio *ctx,
                                      uint64_t phys_addr, uint32_t size_bytes)
{
    if (!ctx) return LPASS_ERR_PARAM;
    if (ctx->state < LPASS_STATE_APR_READY) return LPASS_ERR_STATE;

    uint8_t pkt[96];
    size_t len = 0;
    int rc = q6asm_build_mem_map_regions(pkt, sizeof(pkt), ctx->next_token++,
                                         ctx->asm_session_id, phys_addr,
                                         size_bytes, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, ASM_CMDRSP_SHARED_MEM_MAP_REGIONS, 0u);
    if (rc != LPASS_OK) return rc;
    if (ctx->ops && ctx->ops->recv_apr && ctx->mem_map_handle == 0u) {
        return LPASS_ERR_IO;
    }
    return LPASS_OK;
}

int sm8250_lpass_audio_unmap_pcm_buffer(struct sm8250_lpass_audio *ctx)
{
    if (!ctx) return LPASS_ERR_PARAM;
    if (ctx->mem_map_handle == 0u) return LPASS_OK;

    uint8_t pkt[64];
    size_t len = 0;
    int rc = q6asm_build_mem_unmap_regions(pkt, sizeof(pkt), ctx->next_token++,
                                           ctx->asm_session_id,
                                           ctx->mem_map_handle, &len);
    if (rc != LPASS_OK) return rc;
    ctx->mem_map_handle = 0u;
    return send_apr_and_notify(ctx, pkt, len);
}

int sm8250_lpass_audio_open_and_run_pcm(struct sm8250_lpass_audio *ctx,
                                        uint32_t sample_rate,
                                        uint16_t channels,
                                        uint16_t bits_per_sample)
{
    if (!ctx) return LPASS_ERR_PARAM;
    if (ctx->state < LPASS_STATE_AFE_STARTED) return LPASS_ERR_STATE;

    uint8_t pkt[128];
    size_t len = 0;
    // Linux 6.18.54 Q6ASM/Q6ADM exact ordering:
    // 1. OPEN_WRITE_V3 -> wait ack
    int rc = q6asm_build_open_write_v3(pkt, sizeof(pkt), ctx->next_token++,
                                       ctx->asm_session_id, ctx->asm_stream_id,
                                       sample_rate, channels, bits_per_sample, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, APR_BASIC_RSP_RESULT, ASM_STREAM_CMD_OPEN_WRITE_V3);
    if (rc != LPASS_OK) return rc;

    // 2. ADM_OPEN -> wait ADM_CMDRSP_DEVICE_OPEN_V5 (with 2ch stereo fallback if 8ch COPP rejected)
    rc = q6adm_build_device_open_v5(pkt, sizeof(pkt), ctx->next_token++,
                                    ctx->tdm.port_id, channels, sample_rate,
                                    bits_per_sample, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    if (ctx->ops && ctx->ops->recv_apr) {
        uint8_t rx[512];
        int got_adm_rsp = 0;
        int hard_err = 0;
        for (unsigned wait = 0u; wait < 1000u && !got_adm_rsp && !hard_err; ) {
            int rrc = LPASS_ERR_NOENT;
            for (unsigned drain = 0u; drain < 64u && !got_adm_rsp; ++drain) {
                size_t rx_len = 0u;
                rrc = ctx->ops->recv_apr(ctx->ops->ctx, rx, sizeof(rx), &rx_len);
                if (rrc == LPASS_OK) {
                    if (rx_len == 0u) {
                        continue;
                    }
                    struct apr_pkt_hdr rx_hdr;
                    int is_adm_open = (apr_decode_header(rx, rx_len, &rx_hdr) == LPASS_OK &&
                                       rx_hdr.opcode == ADM_CMDRSP_DEVICE_OPEN_V5);
                    int hrc = sm8250_lpass_audio_handle_apr_rx(ctx, rx, rx_len);
                    if (is_adm_open) {
                        if (hrc != LPASS_OK && channels > 2u) {
                            channels = 2u;
                            int rc2 = q6adm_build_device_open_v5(pkt, sizeof(pkt), ctx->next_token++,
                                                                 ctx->tdm.port_id, channels, sample_rate,
                                                                 bits_per_sample, &len);
                            if (rc2 == LPASS_OK && send_apr_and_notify(ctx, pkt, len) == LPASS_OK) {
                                continue;
                            }
                        }
                        if (hrc != LPASS_OK) return hrc;
                        got_adm_rsp = 1;
                    }
                } else if (rrc == LPASS_ERR_NOENT) {
                    break;
                } else {
                    hard_err = 1;
                    break;
                }
            }
            if (!got_adm_rsp && !hard_err) {
                wait++;
                if (rrc == LPASS_ERR_NOENT && ctx->ops->delay_us) {
                    ctx->ops->delay_us(ctx->ops->ctx, 500u);
                }
            }
        }
        if (!got_adm_rsp) return LPASS_ERR_IO;
    }

    // 3. MATRIX_MAP -> wait ack
    rc = q6adm_build_matrix_map_routings_v5(pkt, sizeof(pkt), ctx->next_token++,
                                            ctx->asm_session_id, ctx->adm_copp_id, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, APR_BASIC_RSP_RESULT, ADM_CMD_MATRIX_MAP_ROUTINGS_V5);
    if (rc != LPASS_OK) return rc;

    // 4. MEDIA_FMT_UPDATE_V2 -> wait ack
    rc = q6asm_build_media_fmt_update_v2(pkt, sizeof(pkt), ctx->next_token++,
                                         ctx->asm_session_id, ctx->asm_stream_id,
                                         sample_rate, channels, bits_per_sample, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, APR_BASIC_RSP_RESULT, ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2);
    if (rc != LPASS_OK) return rc;

    // 5. RUN_V2 -> wait ack
    rc = q6asm_build_run_v2(pkt, sizeof(pkt), ctx->next_token++,
                            ctx->asm_session_id, ctx->asm_stream_id, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    rc = wait_for_apr_rsp(ctx, APR_BASIC_RSP_RESULT, ASM_SESSION_CMD_RUN_V2);
    if (rc != LPASS_OK) return rc;

    ctx->active_channels = channels;
    ctx->state = LPASS_STATE_ASM_RUNNING;
    return LPASS_OK;
}

int sm8250_lpass_audio_submit_pcm(struct sm8250_lpass_audio *ctx,
                                  uint64_t phys_addr, uint32_t size_bytes)
{
    if (!ctx) return LPASS_ERR_PARAM;
    if (ctx->state != LPASS_STATE_ASM_RUNNING) return LPASS_ERR_STATE;

    uint8_t pkt[96];
    size_t len = 0;
    int rc = q6asm_build_write_v2(pkt, sizeof(pkt), ctx->next_token++,
                                  ctx->asm_session_id, ctx->asm_stream_id,
                                  ctx->mem_map_handle, phys_addr,
                                  size_bytes, 0u, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    ctx->frames_submitted++;
    return LPASS_OK;
}

int sm8250_lpass_audio_handle_apr_rx(struct sm8250_lpass_audio *ctx,
                                     const uint8_t *pkt, size_t len)
{
    if (!ctx || !pkt) return LPASS_ERR_PARAM;
    struct apr_pkt_hdr hdr;
    int rc = apr_decode_header(pkt, len, &hdr);
    if (rc != LPASS_OK) {
        ctx->apr_decode_err_cnt++;
        if (ctx->apr_rx_count == 0u) {
            ctx->last_rx_opcode = (len >= 4u) ? get_le32(pkt) : (uint32_t)len;
            ctx->last_rsp_status = (uint32_t)len;
        }
        return rc;
    }

    ctx->apr_rx_count++;
    ctx->last_rx_opcode = hdr.opcode;
    size_t hdr_bytes = (size_t)(((hdr.hdr_field >> 4) & 0x0Fu) * 4u);
    if (hdr_bytes < APR_HDR_SIZE || hdr_bytes > (size_t)hdr.pkt_size) {
        hdr_bytes = APR_HDR_SIZE;
    }
    const uint8_t *payload = pkt + hdr_bytes;
    size_t plen = (size_t)hdr.pkt_size - hdr_bytes;

    if (hdr.opcode == AVCS_CMDRSP_GET_FWK_VERSION) {
        ctx->q6core_ready = 1u;
        return LPASS_OK;
    }

    if (hdr.opcode == ASM_BASIC_RSP_RESULT && plen >= 8u) {
        ctx->last_rsp_status = get_le32(&payload[4]);
        return (ctx->last_rsp_status == 0u) ? LPASS_OK : LPASS_ERR_IO;
    }
    if (hdr.opcode == ASM_CMDRSP_SHARED_MEM_MAP_REGIONS && plen >= 4u) {
        ctx->mem_map_handle = get_le32(&payload[0]);
        return (ctx->mem_map_handle != 0u) ? LPASS_OK : LPASS_ERR_IO;
    }
    if (hdr.opcode == ADM_CMDRSP_DEVICE_OPEN_V5 && plen >= 6u) {
        uint32_t status = get_le32(&payload[0]);
        ctx->last_rsp_status = status;
        if (status == 0u) {
            ctx->adm_copp_id = get_le16(&payload[4]);
            return LPASS_OK;
        }
        return LPASS_ERR_IO;
    }
    if (hdr.opcode == ASM_DATA_EVENT_WRITE_DONE_V2 && plen >= 16u) {
        uint32_t status = get_le32(&payload[12]);
        ctx->last_rsp_status = status;
        ctx->frames_completed++;
        return (status == 0u) ? LPASS_OK : LPASS_ERR_IO;
    }
    if (hdr.opcode == ASM_DATA_EVENT_READ_DONE_V2 && plen >= 20u) {
        uint32_t status = get_le32(&payload[0]);
        uint32_t read_bytes = get_le32(&payload[16]);
        ctx->last_rsp_status = status;
        ctx->tx_last_read_bytes = read_bytes;
        ctx->tx_frames_completed++;
        return (status == 0u) ? LPASS_OK : LPASS_ERR_IO;
    }
    return LPASS_OK;
}

int sm8250_lpass_audio_start_tx_capture(struct sm8250_lpass_audio *ctx,
                                        uint16_t afe_port_id,
                                        uint32_t sample_rate,
                                        uint16_t channels,
                                        uint16_t bits_per_sample,
                                        uint32_t active_ch_mask)
{
    if (!ctx || sample_rate == 0u || channels == 0u || channels > 8u) {
        return LPASS_ERR_PARAM;
    }
    if (ctx->state < LPASS_STATE_APR_READY) {
        return LPASS_ERR_STATE;
    }

    uint8_t pkt[128];
    size_t len = 0u;
    uint16_t port_id = (afe_port_id != 0u) ? afe_port_id : AFE_PORT_ID_TX_CODEC_DMA_TX_3;

    int rc = q6afe_build_cdc_dma_set_param(pkt, sizeof(pkt), ctx->next_token++,
                                           port_id, sample_rate, channels,
                                           bits_per_sample, active_ch_mask, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    rc = q6afe_build_port_cmd(pkt, sizeof(pkt), ctx->next_token++,
                              port_id, AFE_PORT_CMD_DEVICE_START, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    rc = q6asm_build_open_read_v3(pkt, sizeof(pkt), ctx->next_token++,
                                  ctx->tx_asm_session_id, ctx->tx_asm_stream_id,
                                  sample_rate, channels, bits_per_sample, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    rc = q6adm_build_device_open_v5_mode(pkt, sizeof(pkt), ctx->next_token++,
                                         port_id, ADM_CMD_DEVICE_OPEN_MODE_TX,
                                         channels, sample_rate, bits_per_sample, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    if (ctx->ops && ctx->ops->recv_apr) {
        uint8_t rx[512];
        int got_adm_rsp = 0;
        int hard_err = 0;
        for (unsigned wait = 0u; wait < 1000u && !got_adm_rsp && !hard_err; ) {
            int rrc = LPASS_ERR_NOENT;
            for (unsigned drain = 0u; drain < 64u && !got_adm_rsp; ++drain) {
                size_t rx_len = 0u;
                rrc = ctx->ops->recv_apr(ctx->ops->ctx, rx, sizeof(rx), &rx_len);
                if (rrc == LPASS_OK) {
                    if (rx_len == 0u) {
                        continue;
                    }
                    struct apr_pkt_hdr rx_hdr;
                    int is_adm_open = (apr_decode_header(rx, rx_len, &rx_hdr) == LPASS_OK &&
                                       rx_hdr.opcode == ADM_CMDRSP_DEVICE_OPEN_V5);
                    int hrc = sm8250_lpass_audio_handle_apr_rx(ctx, rx, rx_len);
                    if (is_adm_open) {
                        if (hrc != LPASS_OK) return hrc;
                        ctx->tx_adm_copp_id = ctx->adm_copp_id;
                        got_adm_rsp = 1;
                    }
                } else if (rrc == LPASS_ERR_NOENT) {
                    break;
                } else {
                    hard_err = 1;
                    break;
                }
            }
            if (!got_adm_rsp && !hard_err) {
                wait++;
                if (rrc == LPASS_ERR_NOENT && ctx->ops->delay_us) {
                    ctx->ops->delay_us(ctx->ops->ctx, 500u);
                }
            }
        }
    }

    rc = q6adm_build_matrix_map_routings_v5_dir(pkt, sizeof(pkt), ctx->next_token++,
                                                ADM_MATRIX_ID_AUDIO_TX,
                                                ctx->tx_asm_session_id,
                                                ctx->tx_adm_copp_id, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    rc = q6asm_build_run_v2(pkt, sizeof(pkt), ctx->next_token++,
                            ctx->tx_asm_session_id, ctx->tx_asm_stream_id, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    ctx->tx_afe_port_id = port_id;
    ctx->tx_active = 1u;
    return LPASS_OK;
}

int sm8250_lpass_audio_submit_capture_buf(struct sm8250_lpass_audio *ctx,
                                          uint64_t phys_addr,
                                          uint32_t size_bytes)
{
    if (!ctx || phys_addr == 0ULL || size_bytes == 0u) {
        return LPASS_ERR_PARAM;
    }
    if (!ctx->tx_active) {
        return LPASS_ERR_STATE;
    }
    uint32_t handle = (ctx->tx_mem_map_handle != 0u) ? ctx->tx_mem_map_handle
                                                     : ctx->mem_map_handle;
    uint8_t pkt[96];
    size_t len = 0u;
    int rc = q6asm_build_read_v2(pkt, sizeof(pkt), ctx->next_token++,
                                 ctx->tx_asm_session_id, ctx->tx_asm_stream_id,
                                 handle, phys_addr, size_bytes,
                                 ctx->tx_frames_submitted, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;
    ctx->tx_frames_submitted++;
    return LPASS_OK;
}

int sm8250_lpass_audio_stop_tx_capture(struct sm8250_lpass_audio *ctx)
{
    if (!ctx) return LPASS_ERR_PARAM;
    if (!ctx->tx_active) return LPASS_OK;

    uint8_t pkt[64];
    size_t len = 0u;
    int rc = q6asm_build_close(pkt, sizeof(pkt), ctx->next_token++,
                               ctx->tx_asm_session_id, ctx->tx_asm_stream_id, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    rc = q6afe_build_port_cmd(pkt, sizeof(pkt), ctx->next_token++,
                              ctx->tx_afe_port_id, AFE_PORT_CMD_DEVICE_STOP, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    ctx->tx_active = 0u;
    return LPASS_OK;
}

int sm8250_lpass_audio_stop(struct sm8250_lpass_audio *ctx)
{
    if (!ctx) return LPASS_ERR_PARAM;
    if (ctx->state < LPASS_STATE_AFE_STARTED) return LPASS_OK;

    uint8_t pkt[64];
    size_t len = 0;
    int rc;
    if (ctx->state == LPASS_STATE_ASM_RUNNING) {
        rc = q6asm_build_close(pkt, sizeof(pkt), ctx->next_token++,
                               ctx->asm_session_id, ctx->asm_stream_id, &len);
        if (rc != LPASS_OK) return rc;
        rc = send_apr_and_notify(ctx, pkt, len);
        if (rc != LPASS_OK) return rc;
    }

    rc = q6afe_build_port_cmd(pkt, sizeof(pkt), ctx->next_token++,
                              ctx->tdm.port_id, AFE_PORT_CMD_DEVICE_STOP, &len);
    if (rc != LPASS_OK) return rc;
    rc = send_apr_and_notify(ctx, pkt, len);
    if (rc != LPASS_OK) return rc;

    ctx->state = LPASS_STATE_APR_READY;
    return LPASS_OK;
}

// ---------------------------------------------------------------------------
// Pure-integer 48kHz Multi-Channel S16LE Test Tone Generator
// ---------------------------------------------------------------------------

// 16-entry quarter-wave sine LUT (scaled by 32767)
static const int16_t k_qtr_sine[17] = {
    0, 3212, 6393, 9512, 12539, 15446, 18204, 20787,
    23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609, 32767
};

static int16_t eval_sine_64(uint32_t idx64, int16_t amp)
{
    uint32_t q = (idx64 >> 4) & 3u;
    uint32_t off = idx64 & 15u;
    int32_t s;
    if (q == 0u) {
        s = k_qtr_sine[off];
    } else if (q == 1u) {
        s = k_qtr_sine[16u - off];
    } else if (q == 2u) {
        s = -k_qtr_sine[off];
    } else {
        s = -k_qtr_sine[16u - off];
    }
    return (int16_t)((s * (int32_t)amp) / 32767);
}

int enuma_audio_generate_test_tone_s16(int16_t *pcm_out, size_t frames,
                                       uint16_t channels, uint32_t sample_rate,
                                       uint32_t freq_hz, int16_t amplitude)
{
    if (!pcm_out || frames == 0u || channels == 0u || channels > 8u ||
        sample_rate == 0u || freq_hz == 0u) {
        return LPASS_ERR_PARAM;
    }
    uint32_t phase = 0u;
    uint32_t phase_step = (uint32_t)(((uint64_t)freq_hz << 32) / (uint64_t)sample_rate);
    for (size_t f = 0; f < frames; ++f) {
        int16_t sample = eval_sine_64(phase >> 26, amplitude);
        for (uint16_t ch = 0; ch < channels; ++ch) {
            pcm_out[f * (size_t)channels + (size_t)ch] = sample;
        }
        phase += phase_step;
    }
    return LPASS_OK;
}

static void clean_dma_range(const void *addr, size_t len)
{
#ifdef __aarch64__
    if (addr && len > 0u) {
        uint64_t ctr = 0;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        size_t line = (size_t)4u << ((ctr >> 16) & 15u);
        uintptr_t p = (uintptr_t)addr & ~(uintptr_t)(line - 1u);
        uintptr_t end = (uintptr_t)addr + len;
        for (; p < end; p += line) {
            __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
        }
    }
#else
    (void)addr;
    (void)len;
#endif
    mb_dsb();
}

void sm8250_audio_stereo_to_tdm8(const int16_t *stereo_in, int16_t *tdm8_out,
                                 uint32_t frames, int muted)
{
    if (!tdm8_out || frames == 0u) {
        return;
    }
    if (muted != 0 || !stereo_in) {
        memset(tdm8_out, 0, (size_t)frames * 8u * sizeof(int16_t));
        return;
    }
    for (uint32_t f = 0u; f < frames; ++f) {
        int16_t l = stereo_in[(size_t)f * 2u + 0u];
        int16_t r = stereo_in[(size_t)f * 2u + 1u];
        int16_t *dst = tdm8_out + (size_t)f * 8u;
        dst[0] = l;
        dst[1] = l;
        dst[2] = l;
        dst[3] = l;
        dst[4] = r;
        dst[5] = r;
        dst[6] = r;
        dst[7] = r;
    }
}

int sm8250_lpass_stream_write_tdm8(struct sm8250_lpass_audio *lpass,
                                   const int16_t *tdm8_pcm,
                                   uint32_t frames,
                                   uint32_t period_idx)
{
    if (!lpass || !tdm8_pcm || frames == 0u) {
        return LPASS_ERR_PARAM;
    }
    if (lpass->state < LPASS_STATE_ASM_RUNNING ||
        lpass->mem_map_handle == 0u ||
        !lpass->pcm_dma_va || lpass->pcm_dma_phys == 0ULL ||
        lpass->pcm_dma_size < 2u) {
        return LPASS_ERR_STATE;
    }

    uint64_t byte_len = (uint64_t)frames * 8u * (uint64_t)sizeof(int16_t);
    uint32_t half_size = lpass->pcm_dma_size / 2u;
    if (byte_len > (uint64_t)half_size) {
        return LPASS_ERR_NOMEM;
    }

    uint32_t offset = (period_idx & 1u) ? half_size : 0u;
    uint8_t *dst = lpass->pcm_dma_va + offset;
    memcpy(dst, tdm8_pcm, (size_t)byte_len);
    clean_dma_range(dst, (size_t)byte_len);

    int rc = sm8250_lpass_audio_submit_pcm(lpass,
                                           lpass->pcm_dma_phys + (uint64_t)offset,
                                           (uint32_t)byte_len);
    if (rc != LPASS_OK) {
        return rc;
    }
    lpass->pcm_periods_sent++;
    return LPASS_OK;
}
