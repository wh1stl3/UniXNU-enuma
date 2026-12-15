/*
 * EnumaA650Zap.h - Adreno 650 (SM8250-AC, enuma) ZAP shader loader (TZ PAS
 * PIL pas_id=13) and CP_SET_SECURE_MODE packet builder.
 *
 * Pure C11, host-testable (all TZ SMC and cache maintenance calls go through
 * EnumaA650ZapOps with an #ifdef __aarch64__ default smc #0 implementation).
 *
 * Authoritative references:
 *   - fdt-live.dts: pil_gpu_region@8681a000 (reg = <0x0 0x8681a000 0x0 0x2000>),
 *     qcom,kgsl-hyp (qcom,pas-id = <0x0d>, qcom,firmware-name = "a650_zap")
 *   - Linux v6.6 drivers/gpu/drm/msm/adreno/a6xx_gpu.c:
 *     a6xx_zap_shader_init(), hw_init() CP_SET_SECURE_MODE(0)
 *   - ref-pipa GpuProbe.cpp: zapLoad() & leaveSecure()
 */
#ifndef ENUMA_A650_ZAP_H
#define ENUMA_A650_ZAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_A650_ZAP_PAS_ID           13u
#define ENUMA_A650_ZAP_REGION_PHYS      0x8681a000ULL
#define ENUMA_A650_ZAP_REGION_SIZE      0x2000ULL

#define ENUMA_A650_ZAP_MAX_SEGS         16u
#define ENUMA_A650_ZAP_MAX_META_BYTES   0x4000u

/* ARM SMCCC STD SMC64 OWNER_SIP PIL (service 2) function IDs */
#define ENUMA_TZ_PIL_INIT_IMAGE_ID      0x42000201u
#define ENUMA_TZ_PIL_MEM_SETUP_ID       0x42000202u
#define ENUMA_TZ_PIL_AUTH_RESET_ID      0x42000205u
#define ENUMA_TZ_PIL_SHUTDOWN_ID        0x42000206u

/* SMCCC arginfo encodings */
#define ENUMA_TZ_PIL_INIT_ARGINFO       0x82u /* 2 args: (VAL, RW) */
#define ENUMA_TZ_PIL_MEM_ARGINFO        0x03u /* 3 args: (VAL, VAL, VAL) */
#define ENUMA_TZ_PIL_AUTH_ARGINFO       0x01u /* 1 arg:  (VAL) */

/* PM4 Type 7 opcode for CP_SET_SECURE_MODE */
#define ENUMA_A650_CP_SET_SECURE_MODE       0x66u
#define ENUMA_A650_ZAP_SECURE_MODE_PKT_WORDS 2u

enum {
    ENUMA_A650_ZAP_OK           = 0,
    ENUMA_A650_ZAP_ERR_PARAM    = -1,
    ENUMA_A650_ZAP_ERR_ELF      = -2,
    ENUMA_A650_ZAP_ERR_RANGE    = -3,
    ENUMA_A650_ZAP_ERR_OVERFLOW = -4,
    ENUMA_A650_ZAP_ERR_SMC      = -5,
    ENUMA_A650_ZAP_ERR_BUSY     = -6
};

typedef struct {
    uint16_t seg_index;
    uint64_t file_offset;
    uint64_t paddr;
    uint64_t region_offset;
    uint64_t filesz;
    uint64_t memsz;
    uint32_t flags;
} EnumaA650ZapSeg;

typedef struct {
    uint8_t         elf_class; /* 1 = ELF32, 2 = ELF64 */
    uint16_t        phnum;
    uint32_t        relocate;
    uint32_t        has_hash;
    uint64_t        ehdr_bytes;
    uint64_t        hash_offset;
    uint64_t        hash_bytes;
    uint64_t        meta_bytes; /* page-aligned (ehdr_bytes + hash_bytes) */
    uint64_t        min_paddr;
    uint64_t        max_paddr;
    uint64_t        span_size;  /* max_paddr - min_paddr */
    uint32_t        seg_count;
    EnumaA650ZapSeg segs[ENUMA_A650_ZAP_MAX_SEGS];
} EnumaA650ZapPlan;

typedef struct {
    void *ctx;
    /*
     * Invoke TZ SMC. Returns 0 if transport succeeded (and sets *out_r0 / *out_r1),
     * or non-zero on transport/resume-exhaustion failure.
     * Note: if NULL, aarch64 builds use the built-in smc #0 loop (with INTERRUPTED
     * resume and EBUSY retry); non-aarch64 builds return ENUMA_A650_ZAP_ERR_SMC.
     */
    int (*smc_call)(void *ctx, uint32_t func_id, uint32_t arginfo,
                    uint64_t a0, uint64_t a1, uint64_t a2,
                    int64_t *out_r0, uint64_t *out_r1);
    /* Clean/invalidate data cache to PoC before TZ reads metadata/segments. */
    void (*clean_dcache)(void *ctx, const void *addr, size_t len);
    /* Optional microsecond delay for TZ EBUSY (-12) retry. */
    void (*delay_us)(void *ctx, uint32_t us);
} EnumaA650ZapOps;

typedef struct {
    uint32_t pas_id;      /* 0 -> ENUMA_A650_ZAP_PAS_ID (13) */
    uint64_t region_phys; /* 0 -> ENUMA_A650_ZAP_REGION_PHYS (0x8681a000) */
    uint64_t region_size; /* 0 -> ENUMA_A650_ZAP_REGION_SIZE (0x2000) */
    void    *region_va;   /* CPU mapping of pil_gpu_region */
    void    *meta_va;     /* Physically contiguous DMA buffer for MDT metadata */
    size_t   meta_size;   /* Must be >= plan.meta_bytes */
    uint64_t meta_phys;   /* Physical address of meta_va */
} EnumaA650ZapConfig;

typedef struct {
    int      step;        /* Last step reached (0..7) */
    int64_t  init_r0;
    uint64_t init_r1;
    int64_t  mem_r0;
    uint64_t mem_r1;
    int64_t  auth_r0;
    uint64_t auth_r1;
    uint32_t relocate;
    uint64_t span_size;
    uint32_t seg_count;
} EnumaA650ZapResult;

/*
 * Parse ELF32/ELF64 a650_zap.elf program headers, validate all loadable
 * PT_LOAD segments fit within [region_phys, region_phys + region_size)
 * without integer overflow, and compute metadata/segment placement.
 */
int enuma_a650_zap_plan_elf(const uint8_t *elf_buf, size_t elf_len,
                            uint64_t region_phys, uint64_t region_size,
                            EnumaA650ZapPlan *out_plan);

/*
 * Plan ELF, stage metadata into cfg->meta_va, flush cache, call TZ PAS
 * init_image -> (mem_setup if relocatable) -> copy segments to cfg->region_va
 * -> flush cache -> auth_and_reset (pas_id=13).
 */
int enuma_a650_zap_load_and_auth(const uint8_t *elf_buf, size_t elf_len,
                                 const EnumaA650ZapConfig *cfg,
                                 const EnumaA650ZapOps *ops,
                                 EnumaA650ZapResult *out_res);

/*
 * Build PM4 Type 7 CP_SET_SECURE_MODE (0x66, count=1) packet + mode word.
 * Returns ENUMA_A650_ZAP_SECURE_MODE_PKT_WORDS (2) on success, or < 0 on error.
 */
int enuma_a650_build_set_secure_mode_pkt(uint32_t *out_words, size_t max_words,
                                         uint32_t mode);

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_A650_ZAP_H */
