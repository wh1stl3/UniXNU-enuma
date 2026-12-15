/*
 * EnumaA650HwInit.h - Adreno 650 (SM8250, chip_id 0x06050002) register
 * programming that Linux v6.6 a6xx_hw_init() performs before CP_ME_INIT.
 *
 * Pure C11, no platform dependencies; all register access goes through
 * EnumaA650RegIo so the sequence is host-testable with a recording fake.
 *
 * Source of truth: drivers/gpu/drm/msm/adreno/a6xx_gpu.c (v6.6) hw_init(),
 * a6xx_set_cp_protect(), a6xx_set_ubwc_config(), a6xx_set_hwcg(),
 * a650_protect[], a650_hwcg[]; offsets from a6xx.xml.h (checked by
 * check_a650_hw_init_offsets.py).
 *
 * All offsets passed to read32/write32 are DWORD offsets from the GPU
 * register base (same unit as Linux gpu_write()). 64-bit registers are
 * written as two 32-bit writes, low dword at off, high dword at off+1
 * (Linux gpu_write64()).
 *
 * Order relative to the caller's work (Linux hw_init() order):
 *   1. [caller] GMU OOB GPU_SET (GX must be on; all registers here are GX).
 *   2. enuma_a650_hw_init_regs()           <-- this file
 *        GBIF halt clear -> SECVID_TSB + *_ADDR_MODE_CNTL -> hwcg
 *        -> GBIF QoS -> perf busy mask -> UCHE -> CP ROQ/MEM_POOL
 *        -> PC_DBG_ECO -> CP_AHB -> PERFCTR -> UBWC -> hang int -> UCHE PF
 *        -> TPL1 bicubic -> CP_PROTECT -> (optional) CP_APRIV_CNTL
 *   3. [caller] RBBM_INT_0_MASK (adreno_hw_init() / Stage1 IRQ code); the
 *      GMU counter writes (GPU_CX_BUSY_MASK, POWER_COUNTER_*) are GMU
 *      space and not performed here.
 *   4. [caller] CP_SQE_INSTR_BASE, CP_RB_BASE, CP_RB_CNTL, RPTR shadow,
 *      CP_SQE_CNTL=1 (SQE load/ring).
 *   5. [caller] CP_ME_INIT + idle.
 *   6. [caller] leave secure mode. Linux has two paths:
 *        a. zap shader loads (PAS id 13): submit CP_SET_SECURE_MODE(0) on
 *           ring 0 and wait for idle;
 *        b. no zap (-ENODEV, "zap-shader" absent from DT): write
 *           RBBM_SECVID_TRUST_CNTL = 0 directly (blocked/violation if the
 *           guess about secure fuse state is wrong).
 *      Neither is done here; SECVID_TRUST_CNTL / CP_SET_SECURE_MODE / ZAP
 *      belong to the caller.
 *   7. [caller] clear GMU OOB.
 */
#ifndef ENUMA_A650_HW_INIT_H
#define ENUMA_A650_HW_INIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *cookie;
    /* return 0 on success, non-zero error code otherwise */
    int (*write32)(void *cookie, uint32_t dword_off, uint32_t v);
    int (*read32)(void *cookie, uint32_t dword_off, uint32_t *v);
    /* full memory barrier (Linux mb()); may be NULL to skip */
    int (*barrier)(void *cookie);
    /* optional: toggle GMU GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL bit 0 around hwcg[] */
    void *sptprac_cookie;
    void (*sptprac_clk_ctl)(void *sptprac_cookie, int enable);
} EnumaA650RegIo;

typedef struct {
    /* UBWC (a6xx_set_ubwc_config, a650 values) */
    uint32_t ubwc_hbb_lo;           /* default 3 */
    uint32_t ubwc_hbb_hi;           /* default 0 */
    uint32_t ubwc_amsbc;            /* default 1 */
    uint32_t ubwc_rgb565_predicator;/* default 1 */
    uint32_t ubwc_uavflagprd_inv;   /* default 2 */
    uint32_t ubwc_min_acc_len;      /* default 0 */
    uint32_t ubwc_mode;             /* default 0 */

    int enable_hwcg;                /* default 1 (a6xx_set_hwcg(true)) */
    int program_cp_protect;         /* default 1 */

    /*
     * Expanded APRIV (Linux gpu->hw_apriv). Default 0: keep the current
     * CP_RB_CNTL NO_UPDATE ring path and do not write CP_APRIV_CNTL.
     * If 1, CP_APRIV_CNTL is written and res->apriv_needs_priv_mapping is
     * set: the caller MUST then map ring / SQE ucode / memptrs / RPTR shadow
     * in the GPU SMMU context with the PRIV attribute, or the CP faults.
     */
    int apriv;

    /*
     * UCHE ranges. Linux defaults. NOTE: Stage1 currently hands userspace
     * g_dev_info.uche_trap_base = 0x0000010000000000, which does NOT match
     * the Linux value 0x0001fffffffff000 programmed here; the caller must
     * reconcile (report the value actually programmed, or change one side).
     */
    uint64_t uche_write_range_max;  /* default 0x0001ffffffffffc0 */
    uint64_t uche_trap_base;        /* default 0x0001fffffffff000 */
    uint64_t uche_write_thru_base;  /* default 0x0001fffffffff000 */
} EnumaA650HwInitOpts;

/* stage-complete bits in EnumaA650HwInitResult.stages_done */
enum {
    ENUMA_A650_STAGE_GBIF_HALT   = 1u << 0,
    ENUMA_A650_STAGE_SECVID_ADDR = 1u << 1,
    ENUMA_A650_STAGE_HWCG        = 1u << 2,
    ENUMA_A650_STAGE_GBIF_QOS    = 1u << 3,
    ENUMA_A650_STAGE_UCHE        = 1u << 4,
    ENUMA_A650_STAGE_CP          = 1u << 5, /* ROQ, MEM_POOL, PC_DBG_ECO, AHB, PERFCTR */
    ENUMA_A650_STAGE_UBWC        = 1u << 6,
    ENUMA_A650_STAGE_FAULT_TPL1  = 1u << 7, /* hang int, UCHE_CLIENT_PF, bicubic */
    ENUMA_A650_STAGE_CP_PROTECT  = 1u << 8,
    ENUMA_A650_STAGE_APRIV       = 1u << 9
};

#define ENUMA_A650_NO_FAIL_OFF 0xFFFFFFFFu

typedef struct {
    uint32_t writes;              /* successful write32 calls */
    uint32_t reads;               /* successful read32 calls */
    uint32_t fail_off;            /* dword offset of first failing access, or NO_FAIL_OFF */
    int      fail_code;           /* io error code of that access */
    uint32_t stages_done;         /* ENUMA_A650_STAGE_* bits completed */
    int      hwcg_skipped;        /* RBBM_CLOCK_CNTL already at target: Linux skips the table */
    int      apriv_needs_priv_mapping; /* caller must add PRIV to SMMU maps */
} EnumaA650HwInitResult;

#define ENUMA_A650_PROTECT_COUNT 39u /* ARRAY_SIZE(a650_protect) */
#define ENUMA_A650_PROTECT_MAX   48u /* count_max: last entry goes to CP_PROTECT(47) */

typedef struct { uint32_t off; uint32_t val; } EnumaA650RegVal;

/* Tables exposed for tests. */
extern const uint32_t enuma_a650_protect[ENUMA_A650_PROTECT_COUNT];
extern const EnumaA650RegVal enuma_a650_hwcg[];
extern const size_t enuma_a650_hwcg_count;

void enuma_a650_hw_init_default_opts(EnumaA650HwInitOpts *opts);

/*
 * Returns 0 on success; -1 on bad arguments; otherwise the non-zero code
 * returned by the failing io callback. On failure it stops immediately and
 * res->fail_off names the register. opts may be NULL (= defaults); res may
 * be NULL.
 *
 * Preconditions: GX powered and GMU OOB GPU_SET held (Linux hw_init()).
 *
 * Deliberate deviations from Linux: see the comment block at the top of
 * EnumaA650HwInit.c.
 */
int enuma_a650_hw_init_regs(const EnumaA650RegIo *io,
                            const EnumaA650HwInitOpts *opts,
                            EnumaA650HwInitResult *res);

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_A650_HW_INIT_H */
