/*
 * EnumaA650HwInit.c - see EnumaA650HwInit.h.
 *
 * Every register offset is written as a REG_A6XX_<NAME> name comment
 * immediately followed by the hex offset literal; check_a650_hw_init_offsets.py
 * verifies each against Linux a6xx.xml.h and the tables against a6xx_gpu.c.
 *
 * Deliberate deviations from Linux v6.6 hw_init() (a650 path only):
 *  1. a6xx_set_hwcg(): the `gmu_rmw(GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL)`
 *     SP-clock off/on around the table lives in GMU register space, not GPU
 *     space; it is not done here. Caller may do it around this call if the
 *     GMU window is mapped.
 *  2. hw_init() GMU-space writes (GPU_GMU_AO_GPU_CX_BUSY_MASK,
 *     GMU_CX_GMU_POWER_COUNTER_*) are omitted (perf counters only).
 *  3. RBBM_INT_0_MASK is omitted (owned by the caller's IRQ code; Linux
 *     writes it after CP_PROTECT and before the ring setup).
 *  4. CP_APRIV_CNTL is only written when opts->apriv (Linux: hw_apriv,
 *     which a650 sets in its catalog; we default to the NO_UPDATE path).
 *  5. a619/a610/a660-only branches, GMEM range (not a650 family),
 *     VBIF paths, a630 VBIF_GATE_OFF_WRREQ_EN, CP_LPAC_PROG_FIFO_SIZE,
 *     CP_CHICKEN_DBG and UCHE_CMDQ_CONFIG are not applicable to a650 and
 *     are omitted exactly as Linux skips them.
 *  6. Linux's hwcg is enabled *before* GBIF QSB/QoS (right after the
 *     ADDR_MODE writes); that order is preserved.
 *  7. Linux's `a6xx_has_gbif` write RBBM_GBIF_HALT is kept; there is no
 *     wait for GBIF idle (Linux has none at init either).
 */
#include "EnumaA650HwInit.h"

#include <stddef.h>

/* ---- encoding of CP_PROTECT entries (a6xx_gpu.h) ---- */
#define A6XX_PROTECT_NORDWR(_reg, _len) \
    ((1u << 31) | (((uint32_t)(_len) & 0x3FFFu) << 18) | ((uint32_t)(_reg) & 0x3FFFFu))
#define A6XX_PROTECT_RDONLY(_reg, _len) \
    ((((uint32_t)(_len) & 0x3FFFu) << 18) | ((uint32_t)(_reg) & 0x3FFFFu))

/* a650_protect[] (identical to a620/a650 table in Linux v6.6). */
const uint32_t enuma_a650_protect[ENUMA_A650_PROTECT_COUNT] = {
    A6XX_PROTECT_RDONLY(0x00000, 0x04ff),
    A6XX_PROTECT_RDONLY(0x00501, 0x0005),
    A6XX_PROTECT_RDONLY(0x0050b, 0x02f4),
    A6XX_PROTECT_NORDWR(0x0050e, 0x0000),
    A6XX_PROTECT_NORDWR(0x00510, 0x0000),
    A6XX_PROTECT_NORDWR(0x00534, 0x0000),
    A6XX_PROTECT_NORDWR(0x00800, 0x0082),
    A6XX_PROTECT_NORDWR(0x008a0, 0x0008),
    A6XX_PROTECT_NORDWR(0x008ab, 0x0024),
    A6XX_PROTECT_RDONLY(0x008de, 0x00ae),
    A6XX_PROTECT_NORDWR(0x00900, 0x004d),
    A6XX_PROTECT_NORDWR(0x0098d, 0x0272),
    A6XX_PROTECT_NORDWR(0x00e00, 0x0001),
    A6XX_PROTECT_NORDWR(0x00e03, 0x000c),
    A6XX_PROTECT_NORDWR(0x03c00, 0x00c3),
    A6XX_PROTECT_RDONLY(0x03cc4, 0x1fff),
    A6XX_PROTECT_NORDWR(0x08630, 0x01cf),
    A6XX_PROTECT_NORDWR(0x08e00, 0x0000),
    A6XX_PROTECT_NORDWR(0x08e08, 0x0000),
    A6XX_PROTECT_NORDWR(0x08e50, 0x001f),
    A6XX_PROTECT_NORDWR(0x08e80, 0x027f),
    A6XX_PROTECT_NORDWR(0x09624, 0x01db),
    A6XX_PROTECT_NORDWR(0x09e60, 0x0011),
    A6XX_PROTECT_NORDWR(0x09e78, 0x0187),
    A6XX_PROTECT_NORDWR(0x0a630, 0x01cf),
    A6XX_PROTECT_NORDWR(0x0ae02, 0x0000),
    A6XX_PROTECT_NORDWR(0x0ae50, 0x032f),
    A6XX_PROTECT_NORDWR(0x0b604, 0x0000),
    A6XX_PROTECT_NORDWR(0x0b608, 0x0007),
    A6XX_PROTECT_NORDWR(0x0be02, 0x0001),
    A6XX_PROTECT_NORDWR(0x0be20, 0x17df),
    A6XX_PROTECT_NORDWR(0x0f000, 0x0bff),
    A6XX_PROTECT_RDONLY(0x0fc00, 0x1fff),
    A6XX_PROTECT_NORDWR(0x18400, 0x1fff),
    A6XX_PROTECT_NORDWR(0x1a800, 0x1fff),
    A6XX_PROTECT_NORDWR(0x1f400, 0x0443),
    A6XX_PROTECT_RDONLY(0x1f844, 0x007b),
    A6XX_PROTECT_NORDWR(0x1f887, 0x001b),
    A6XX_PROTECT_NORDWR(0x1f8c0, 0x0000), /* note: infinite range */
};

/* a650_hwcg[] (terminating {} entry excluded). */
const EnumaA650RegVal enuma_a650_hwcg[] = {
    { /* REG_A6XX_RBBM_CLOCK_CNTL_SP0 */ 0x00b0, 0x02222222 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL2_SP0 */ 0x00b4, 0x02222220 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_SP0 */ 0x00b8, 0x00000080 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_SP0 */ 0x00bc, 0x0000F3CF },
    { /* REG_A6XX_RBBM_CLOCK_CNTL_TP0 */ 0x00c0, 0x02222222 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL2_TP0 */ 0x00c4, 0x22222222 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL3_TP0 */ 0x00c8, 0x22222222 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL4_TP0 */ 0x00cc, 0x00022222 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_TP0 */ 0x00d0, 0x11111111 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY2_TP0 */ 0x00d4, 0x11111111 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY3_TP0 */ 0x00d8, 0x11111111 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY4_TP0 */ 0x00dc, 0x00011111 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_TP0 */ 0x00e0, 0x77777777 },
    { /* REG_A6XX_RBBM_CLOCK_HYST2_TP0 */ 0x00e4, 0x77777777 },
    { /* REG_A6XX_RBBM_CLOCK_HYST3_TP0 */ 0x00e8, 0x77777777 },
    { /* REG_A6XX_RBBM_CLOCK_HYST4_TP0 */ 0x00ec, 0x00077777 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL_RB0 */ 0x00f0, 0x22222222 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL2_RB0 */ 0x00f4, 0x01002222 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL_CCU0 */ 0x00f8, 0x00002220 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_RB_CCU0 */ 0x0100, 0x00040F00 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL_RAC */ 0x0104, 0x25222022 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL2_RAC */ 0x0105, 0x00005555 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_RAC */ 0x0106, 0x00000011 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_RAC */ 0x0107, 0x00445044 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL_TSE_RAS_RBBM */ 0x0108, 0x04222222 },
    { /* REG_A6XX_RBBM_CLOCK_MODE_VFD */ 0x0111, 0x00002222 },
    { /* REG_A6XX_RBBM_CLOCK_MODE_GPC */ 0x0114, 0x00222222 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_HLSQ_2 */ 0x0117, 0x00000002 },
    { /* REG_A6XX_RBBM_CLOCK_MODE_HLSQ */ 0x011b, 0x00002222 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_TSE_RAS_RBBM */ 0x0109, 0x00004000 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_VFD */ 0x0112, 0x00002222 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_GPC */ 0x0115, 0x00000200 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_HLSQ */ 0x011c, 0x00000000 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_TSE_RAS_RBBM */ 0x010a, 0x00000000 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_VFD */ 0x0113, 0x00000000 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_GPC */ 0x0116, 0x04104004 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_HLSQ */ 0x011d, 0x00000000 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL_TEX_FCHE */ 0x0120, 0x00000222 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_TEX_FCHE */ 0x0121, 0x00000111 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_TEX_FCHE */ 0x0122, 0x00000777 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL_UCHE */ 0x010b, 0x22222222 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_UCHE */ 0x0110, 0x00000004 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_UCHE */ 0x010f, 0x00000002 },
    { /* REG_A6XX_RBBM_ISDB_CNT */ 0x0533, 0x00000182 },
    { /* REG_A6XX_RBBM_RAC_THRESHOLD_CNT */ 0x0044, 0x00000000 },
    { /* REG_A6XX_RBBM_SP_HYST_CNT */ 0x0042, 0x00000000 },
    { /* REG_A6XX_RBBM_CLOCK_CNTL_GMU_GX */ 0x0118, 0x00000222 },
    { /* REG_A6XX_RBBM_CLOCK_DELAY_GMU_GX */ 0x0119, 0x00000111 },
    { /* REG_A6XX_RBBM_CLOCK_HYST_GMU_GX */ 0x011a, 0x00000555 },
};
const size_t enuma_a650_hwcg_count =
    sizeof(enuma_a650_hwcg) / sizeof(enuma_a650_hwcg[0]);

#define CP_PROTECT_ACCESS_PROT_EN            0x00000001u
#define CP_PROTECT_ACCESS_FAULT_ON_VIOL_EN   0x00000002u
#define CP_PROTECT_LAST_SPAN_INF_RANGE       0x00000008u
#define PERF_CP_ALWAYS_COUNT                 0u
#define PERF_CP_BUSY_CYCLES                  1u

typedef struct {
    const EnumaA650RegIo *io;
    EnumaA650HwInitResult *res;
    int err;
} Ctx;

static int wr(Ctx *c, uint32_t off, uint32_t v)
{
    int rc;
    if (c->err)
        return c->err;
    rc = c->io->write32(c->io->cookie, off, v);
    if (rc) {
        c->err = rc;
        c->res->fail_off = off;
        c->res->fail_code = rc;
        return rc;
    }
    c->res->writes++;
    return 0;
}

static int wr64(Ctx *c, uint32_t off, uint64_t v)
{
    if (wr(c, off, (uint32_t)v))
        return c->err;
    return wr(c, off + 1u, (uint32_t)(v >> 32));
}

static int rd(Ctx *c, uint32_t off, uint32_t *v)
{
    int rc;
    if (c->err)
        return c->err;
    rc = c->io->read32(c->io->cookie, off, v);
    if (rc) {
        c->err = rc;
        c->res->fail_off = off;
        c->res->fail_code = rc;
        return rc;
    }
    c->res->reads++;
    return 0;
}

static void done(Ctx *c, uint32_t stage)
{
    if (!c->err)
        c->res->stages_done |= stage;
}

void enuma_a650_hw_init_default_opts(EnumaA650HwInitOpts *o)
{
    if (!o)
        return;
    o->ubwc_hbb_lo = 3;
    o->ubwc_hbb_hi = 0;
    o->ubwc_amsbc = 1;
    o->ubwc_rgb565_predicator = 1;
    o->ubwc_uavflagprd_inv = 2;
    o->ubwc_min_acc_len = 0;
    o->ubwc_mode = 0;
    o->enable_hwcg = 1;
    o->program_cp_protect = 1;
    o->apriv = 0;
    o->uche_write_range_max = 0x0001ffffffffffc0ull;
    o->uche_trap_base = 0x0001fffffffff000ull;
    o->uche_write_thru_base = 0x0001fffffffff000ull;
    o->gpu_llc_scid = 0u;
}

static int hwcg_enable(Ctx *c)
{
    const uint32_t clock_cntl_on = 0x8aa8aa82u; /* non-a630/a610 */
    uint32_t val = 0;
    size_t i;

    if (rd(c, /* REG_A6XX_RBBM_CLOCK_CNTL */ 0x00ae, &val))
        return c->err;
    /* Don't re-program the registers if they are already correct */
    if (val == clock_cntl_on) {
        c->res->hwcg_skipped = 1;
        return 0;
    }
    if (c->io->sptprac_clk_ctl)
        c->io->sptprac_clk_ctl(c->io->sptprac_cookie, 0);
    for (i = 0; i < enuma_a650_hwcg_count; i++) {
        if (wr(c, enuma_a650_hwcg[i].off, enuma_a650_hwcg[i].val)) {
            if (c->io->sptprac_clk_ctl)
                c->io->sptprac_clk_ctl(c->io->sptprac_cookie, 1);
            return c->err;
        }
    }
    if (c->io->sptprac_clk_ctl)
        c->io->sptprac_clk_ctl(c->io->sptprac_cookie, 1);
    return wr(c, /* REG_A6XX_RBBM_CLOCK_CNTL */ 0x00ae, clock_cntl_on);
}

static int cp_protect(Ctx *c)
{
    uint32_t i;

    /* enable access protection, fault on violation, last span = infinite */
    if (wr(c, /* REG_A6XX_CP_PROTECT_CNTL */ 0x084f,
           CP_PROTECT_ACCESS_PROT_EN | CP_PROTECT_ACCESS_FAULT_ON_VIOL_EN |
           CP_PROTECT_LAST_SPAN_INF_RANGE))
        return c->err;
    for (i = 0; i < ENUMA_A650_PROTECT_COUNT - 1u; i++) {
        /* Intentionally skip writing to some registers (zero entries) */
        if (enuma_a650_protect[i] &&
            wr(c, /* REG_A6XX_CP_PROTECT */ 0x0850 + i, enuma_a650_protect[i]))
            return c->err;
    }
    /* last CP_PROTECT has "infinite" length: goes to slot count_max - 1 */
    return wr(c, /* REG_A6XX_CP_PROTECT */ 0x0850 + (ENUMA_A650_PROTECT_MAX - 1u),
              enuma_a650_protect[i]);
}

int enuma_a650_hw_init_regs(const EnumaA650RegIo *io,
                            const EnumaA650HwInitOpts *opts,
                            EnumaA650HwInitResult *res)
{
    EnumaA650HwInitOpts def;
    EnumaA650HwInitResult dummy;
    Ctx c;
    uint32_t hl, hh, am, mal, mode;

    if (!io || !io->write32 || !io->read32)
        return -1;
    if (!opts) {
        enuma_a650_hw_init_default_opts(&def);
        opts = &def;
    }
    if (!res)
        res = &dummy;
    res->writes = 0;
    res->reads = 0;
    res->fail_off = ENUMA_A650_NO_FAIL_OFF;
    res->fail_code = 0;
    res->stages_done = 0;
    res->hwcg_skipped = 0;
    res->apriv_needs_priv_mapping = 0;
    c.io = io;
    c.res = res;
    c.err = 0;

    /* Clear GBIF halt in case GX domain was not collapsed */
    wr(&c, /* REG_A6XX_GBIF_HALT */ 0x3c45, 0);
    wr(&c, /* REG_A6XX_RBBM_GBIF_HALT */ 0x0016, 0);
    /* Let's make extra sure that the GPU can access the memory.. */
    if (!c.err && io->barrier) {
        int rc = io->barrier(io->cookie);
        if (rc) {
            c.err = rc;
            res->fail_off = /* REG_A6XX_RBBM_GBIF_HALT */ 0x0016;
            res->fail_code = rc;
        }
    }
    done(&c, ENUMA_A650_STAGE_GBIF_HALT);

    wr(&c, /* REG_A6XX_RBBM_SECVID_TSB_CNTL */ 0xf803, 0);
    /* Disable the trusted memory range */
    wr64(&c, /* REG_A6XX_RBBM_SECVID_TSB_TRUSTED_BASE */ 0xf800, 0);
    wr(&c, /* REG_A6XX_RBBM_SECVID_TSB_TRUSTED_SIZE */ 0xf802, 0);
    /* Turn on 64 bit addressing for all blocks */
    wr(&c, /* REG_A6XX_CP_ADDR_MODE_CNTL */ 0x0842, 1);
    wr(&c, /* REG_A6XX_VSC_ADDR_MODE_CNTL */ 0x0c01, 1);
    wr(&c, /* REG_A6XX_GRAS_ADDR_MODE_CNTL */ 0x8601, 1);
    wr(&c, /* REG_A6XX_RB_ADDR_MODE_CNTL */ 0x8e05, 1);
    wr(&c, /* REG_A6XX_PC_ADDR_MODE_CNTL */ 0x9e01, 1);
    wr(&c, /* REG_A6XX_HLSQ_ADDR_MODE_CNTL */ 0xbe05, 1);
    wr(&c, /* REG_A6XX_VFD_ADDR_MODE_CNTL */ 0xa601, 1);
    wr(&c, /* REG_A6XX_VPC_ADDR_MODE_CNTL */ 0x9601, 1);
    wr(&c, /* REG_A6XX_UCHE_ADDR_MODE_CNTL */ 0x0e00, 1);
    wr(&c, /* REG_A6XX_SP_ADDR_MODE_CNTL */ 0xae01, 1);
    wr(&c, /* REG_A6XX_TPL1_ADDR_MODE_CNTL */ 0xb601, 1);
    wr(&c, /* REG_A6XX_RBBM_SECVID_TSB_ADDR_MODE_CNTL */ 0xf810, 1);
    done(&c, ENUMA_A650_STAGE_SECVID_ADDR);

    /* enable hardware clockgating */
    if (opts->enable_hwcg) {
        hwcg_enable(&c);
        done(&c, ENUMA_A650_STAGE_HWCG);
    }

    /* GBIF start (a650 family) */
    wr(&c, /* REG_A6XX_GBIF_QSB_SIDE0 */ 0x3c03, 0x00071620);
    wr(&c, /* REG_A6XX_GBIF_QSB_SIDE1 */ 0x3c04, 0x00071620);
    wr(&c, /* REG_A6XX_GBIF_QSB_SIDE2 */ 0x3c05, 0x00071620);
    wr(&c, /* REG_A6XX_GBIF_QSB_SIDE3 */ 0x3c06, 0x00071620);
    wr(&c, /* REG_A6XX_RBBM_GBIF_CLIENT_QOS_CNTL */ 0x0011, 0x3);
    /* Make all blocks contribute to the GPU BUSY perf counter */
    wr(&c, /* REG_A6XX_RBBM_PERFCTR_GPU_BUSY_MASKED */ 0x050b, 0xffffffffu);
    done(&c, ENUMA_A650_STAGE_GBIF_QOS);

    /* Disable L2 bypass in the UCHE (no GMEM range on a650 family) */
    wr64(&c, /* REG_A6XX_UCHE_WRITE_RANGE_MAX */ 0x0e05, opts->uche_write_range_max);
    wr64(&c, /* REG_A6XX_UCHE_TRAP_BASE */ 0x0e09, opts->uche_trap_base);
    wr64(&c, /* REG_A6XX_UCHE_WRITE_THRU_BASE */ 0x0e07, opts->uche_write_thru_base);
    wr(&c, /* REG_A6XX_UCHE_FILTER_CNTL */ 0x0e18, 0x804);
    wr(&c, /* REG_A6XX_UCHE_CACHE_WAYS */ 0x0e17, 0x4);
    done(&c, ENUMA_A650_STAGE_UCHE);

    wr(&c, /* REG_A6XX_CP_ROQ_THRESHOLDS_2 */ 0x08c2, 0x02000140);
    wr(&c, /* REG_A6XX_CP_ROQ_THRESHOLDS_1 */ 0x08c1, 0x8040362c);
    wr(&c, /* REG_A6XX_CP_MEM_POOL_SIZE */ 0x08c3, 128);
    /* primFifo thresholds default + vccCacheSkipDis=1 */
    wr(&c, /* REG_A6XX_PC_DBG_ECO_CNTL */ 0x9e00, 0x00300200);
    /* Set the AHB default slave response to "ERROR" */
    wr(&c, /* REG_A6XX_CP_AHB_CNTL */ 0x098d, 0x1);
    /* Turn on performance counters */
    wr(&c, /* REG_A6XX_RBBM_PERFCTR_CNTL */ 0x0500, 0x1);
    /* Select CP0 to always count cycles and CP1 to count true CP busy cycles (#77). */
    wr(&c, /* REG_A6XX_CP_PERFCTR_CP_SEL */ 0x08d0 + 0u, PERF_CP_ALWAYS_COUNT);
    wr(&c, /* REG_A6XX_CP_PERFCTR_CP_SEL */ 0x08d0 + 1u, PERF_CP_BUSY_CYCLES);
    done(&c, ENUMA_A650_STAGE_CP);

    /* a6xx_set_ubwc_config() */
    hl = opts->ubwc_hbb_lo;
    hh = opts->ubwc_hbb_hi;
    am = opts->ubwc_amsbc;
    mal = opts->ubwc_min_acc_len;
    mode = opts->ubwc_mode;
    wr(&c, /* REG_A6XX_RB_NC_MODE_CNTL */ 0x8e08,
       opts->ubwc_rgb565_predicator << 11 | hh << 10 | am << 4 |
       mal << 3 | hl << 1 | mode);
    wr(&c, /* REG_A6XX_TPL1_NC_MODE_CNTL */ 0xb604, hh << 4 | mal << 3 | hl << 1 | mode);
    wr(&c, /* REG_A6XX_SP_NC_MODE_CNTL */ 0xae02,
       hh << 10 | opts->ubwc_uavflagprd_inv << 4 | mal << 3 | hl << 1 | mode);
    wr(&c, /* REG_A6XX_UCHE_MODE_CNTL */ 0x0e01, mal << 23 | hl << 21);
    done(&c, ENUMA_A650_STAGE_UBWC);

    /* Enable fault detection */
    wr(&c, /* REG_A6XX_RBBM_INTERFACE_HANG_INT_CNTL */ 0x001f, (1u << 30) | 0x1fffffu);
    wr(&c, /* REG_A6XX_UCHE_CLIENT_PF */ 0x0e19, 1);
    /* Set weights for bicubic filtering */
    wr(&c, /* REG_A6XX_TPL1_BICUBIC_WEIGHTS_TABLE_0 */ 0xb608, 0);
    wr(&c, /* REG_A6XX_TPL1_BICUBIC_WEIGHTS_TABLE_1 */ 0xb609, 0x3fe05ff4);
    wr(&c, /* REG_A6XX_TPL1_BICUBIC_WEIGHTS_TABLE_2 */ 0xb60a, 0x3fa0ebee);
    wr(&c, /* REG_A6XX_TPL1_BICUBIC_WEIGHTS_TABLE_3 */ 0xb60b, 0x3f5193ed);
    wr(&c, /* REG_A6XX_TPL1_BICUBIC_WEIGHTS_TABLE_4 */ 0xb60c, 0x3f0243f0);
    done(&c, ENUMA_A650_STAGE_FAULT_TPL1);

    /* Protect registers from the CP */
    if (opts->program_cp_protect) {
        cp_protect(&c);
        done(&c, ENUMA_A650_STAGE_CP_PROTECT);
    }

    /* Optional SM8250 LLCC SCID for GPU (MMU-500: RMW bits [24:0] only, never touch [29:25] or CNTL0) */
    if (opts->gpu_llc_scid != 0u) {
        uint32_t scid = opts->gpu_llc_scid & 0x1fu;
        uint32_t mask25 = 0x01ffffffu;
        uint32_t packed = scid | (scid << 5) | (scid << 10) | (scid << 15) | (scid << 20);
        uint32_t cntl1 = 0u;
        if (rd(&c, /* REG_A6XX_GBIF_SCACHE_CNTL1 */ 0x3c02u, &cntl1) == 0) {
            wr(&c, /* REG_A6XX_GBIF_SCACHE_CNTL1 */ 0x3c02u, (cntl1 & ~mask25) | packed);
            done(&c, ENUMA_A650_STAGE_LLCC);
        }
    }

    /* Enable expanded apriv for targets that support it */
    if (opts->apriv) {
        wr(&c, /* REG_A6XX_CP_APRIV_CNTL */ 0x0844,
           (1u << 6) | (1u << 5) | (1u << 3) | (1u << 2) | (1u << 1));
        if (!c.err)
            res->apriv_needs_priv_mapping = 1;
        done(&c, ENUMA_A650_STAGE_APRIV);
    }

    return c.err;
}
