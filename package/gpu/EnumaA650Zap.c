/*
 * EnumaA650Zap.c - Adreno 650 (SM8250-AC, enuma) ZAP shader loader and
 * CP_SET_SECURE_MODE PM4 packet builder.
 */
#include "EnumaA650Zap.h"

#include <string.h>

#define QCOM_PBT_TYPE_SHIFT 24u
#define QCOM_PBT_TYPE_MASK  7u
#define QCOM_PBT_TYPE_HASH  2u
#define QCOM_PBT_RELOC_BIT  (1u << 27)

#define SMCCC_RET_INTERRUPTED 1
#define SMCCC_RET_EBUSY       (-12)

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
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
    return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

static void mmio_zero(volatile uint8_t *dst, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        dst[i] = 0u;
    }
}

static void mmio_copy(volatile uint8_t *dst, const uint8_t *src, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        dst[i] = src[i];
    }
}

static void default_clean_dcache(void *ctx, const void *addr, size_t len)
{
    (void)ctx;
#ifdef __aarch64__
    if (addr && len > 0u) {
        uint64_t ctr = 0;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        size_t line = (size_t)4u << ((ctr >> 16) & 15u);
        uintptr_t start = (uintptr_t)addr & ~(uintptr_t)(line - 1u);
        uintptr_t end = (uintptr_t)addr + len;
        for (uintptr_t a = start; a < end; a += line) {
            __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)addr;
    (void)len;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static int default_smc_call(void *ctx, uint32_t func_id, uint32_t arginfo,
                            uint64_t a0, uint64_t a1, uint64_t a2,
                            int64_t *out_r0, uint64_t *out_r1)
{
    (void)ctx;
#ifdef __aarch64__
    uint64_t first = func_id;
    uint64_t session = 0;
    for (unsigned resume = 0, busy = 0; resume < 10000u;) {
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
            ++resume;
            continue;
        }
        if ((int64_t)x0 == SMCCC_RET_EBUSY && busy++ < 20u) {
            first = func_id;
            session = 0;
            continue;
        }
        if (out_r0) *out_r0 = (int64_t)x0;
        if (out_r1) *out_r1 = x1;
        return 0;
    }
    return ENUMA_A650_ZAP_ERR_BUSY;
#else
    (void)func_id;
    (void)arginfo;
    (void)a0;
    (void)a1;
    (void)a2;
    if (out_r0) *out_r0 = ENUMA_A650_ZAP_ERR_SMC;
    if (out_r1) *out_r1 = 0;
    return ENUMA_A650_ZAP_ERR_SMC;
#endif
}

static int invoke_pas_smc(const EnumaA650ZapOps *ops, uint32_t func_id,
                          uint32_t arginfo, uint64_t a0, uint64_t a1,
                          uint64_t a2, int64_t *out_r0, uint64_t *out_r1)
{
    int (*fn)(void *, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t,
              int64_t *, uint64_t *) =
        (ops && ops->smc_call) ? ops->smc_call : default_smc_call;
    void *ctx = ops ? ops->ctx : NULL;

    for (unsigned busy = 0; busy <= 20u; ++busy) {
        int64_t r0 = 0;
        uint64_t r1 = 0;
        int trc = fn(ctx, func_id, arginfo, a0, a1, a2, &r0, &r1);
        if (trc != 0) {
            if (out_r0) *out_r0 = trc;
            if (out_r1) *out_r1 = 0;
            return ENUMA_A650_ZAP_ERR_SMC;
        }
        if (r0 == SMCCC_RET_EBUSY) {
            if (busy < 20u) {
                if (ops && ops->delay_us) {
                    ops->delay_us(ctx, 30000u);
                }
                continue;
            }
            if (out_r0) *out_r0 = r0;
            if (out_r1) *out_r1 = r1;
            return ENUMA_A650_ZAP_ERR_BUSY;
        }
        if (out_r0) *out_r0 = r0;
        if (out_r1) *out_r1 = r1;
        return (r0 == 0 && r1 == 0) ? ENUMA_A650_ZAP_OK : ENUMA_A650_ZAP_ERR_SMC;
    }
    return ENUMA_A650_ZAP_ERR_BUSY;
}

int enuma_a650_zap_plan_elf(const uint8_t *elf_buf, size_t elf_len,
                            uint64_t region_phys, uint64_t region_size,
                            EnumaA650ZapPlan *out_plan)
{
    if (!elf_buf || !out_plan || region_size == 0u) {
        return ENUMA_A650_ZAP_ERR_PARAM;
    }
    if (region_phys > UINT64_MAX - region_size) {
        return ENUMA_A650_ZAP_ERR_OVERFLOW;
    }
    if (elf_len < 52u) {
        return ENUMA_A650_ZAP_ERR_ELF;
    }
    if (elf_buf[0] != 0x7Fu || elf_buf[1] != 'E' ||
        elf_buf[2] != 'L'   || elf_buf[3] != 'F') {
        return ENUMA_A650_ZAP_ERR_ELF;
    }
    uint8_t ei_class = elf_buf[4];
    uint8_t ei_data = elf_buf[5];
    if ((ei_class != 1u && ei_class != 2u) || ei_data != 1u) {
        return ENUMA_A650_ZAP_ERR_ELF;
    }

    uint64_t phoff = 0;
    uint16_t ehsize = 0;
    uint16_t phentsize = 0;
    uint16_t phnum = 0;

    if (ei_class == 1u) {
        ehsize = 52u;
        phoff = get_le32(&elf_buf[28]);
        phentsize = get_le16(&elf_buf[42]);
        phnum = get_le16(&elf_buf[44]);
        if (phentsize < 32u) {
            return ENUMA_A650_ZAP_ERR_ELF;
        }
    } else {
        if (elf_len < 64u) {
            return ENUMA_A650_ZAP_ERR_ELF;
        }
        ehsize = 64u;
        phoff = get_le64(&elf_buf[32]);
        phentsize = get_le16(&elf_buf[54]);
        phnum = get_le16(&elf_buf[56]);
        if (phentsize < 56u) {
            return ENUMA_A650_ZAP_ERR_ELF;
        }
    }

    if (phnum == 0u || phnum > ENUMA_A650_ZAP_MAX_SEGS) {
        return ENUMA_A650_ZAP_ERR_ELF;
    }

    uint64_t ph_table_bytes = (uint64_t)phnum * (uint64_t)phentsize;
    if (phoff > elf_len || ph_table_bytes > (uint64_t)elf_len - phoff) {
        return ENUMA_A650_ZAP_ERR_OVERFLOW;
    }
    uint64_t ehdr_bytes = (uint64_t)ehsize + ph_table_bytes;
    if (ehdr_bytes > elf_len) {
        return ENUMA_A650_ZAP_ERR_ELF;
    }

    memset(out_plan, 0, sizeof(*out_plan));
    out_plan->elf_class = ei_class;
    out_plan->phnum = phnum;
    out_plan->ehdr_bytes = ehdr_bytes;
    out_plan->min_paddr = UINT64_MAX;

    for (uint16_t i = 0; i < phnum; ++i) {
        const uint8_t *ph = elf_buf + phoff + (size_t)i * (size_t)phentsize;
        uint32_t p_type = get_le32(&ph[0]);

        uint64_t offset, paddr, filesz, memsz;
        uint32_t flags;
        if (ei_class == 1u) {
            offset = get_le32(&ph[4]);
            paddr  = get_le32(&ph[12]);
            filesz = get_le32(&ph[16]);
            memsz  = get_le32(&ph[20]);
            flags  = get_le32(&ph[24]);
        } else {
            flags  = get_le32(&ph[4]);
            offset = get_le64(&ph[8]);
            paddr  = get_le64(&ph[24]);
            filesz = get_le64(&ph[32]);
            memsz  = get_le64(&ph[40]);
        }

        if (((flags >> QCOM_PBT_TYPE_SHIFT) & QCOM_PBT_TYPE_MASK) == QCOM_PBT_TYPE_HASH) {
            if (!out_plan->has_hash) {
                if (offset > elf_len || filesz > (uint64_t)elf_len - offset) {
                    return ENUMA_A650_ZAP_ERR_OVERFLOW;
                }
                out_plan->has_hash = 1u;
                out_plan->hash_offset = offset;
                out_plan->hash_bytes = filesz;
            }
            continue;
        }

        if (p_type != 1u) { /* PT_LOAD */
            continue;
        }

        if (memsz == 0u) {
            if (filesz != 0u) {
                return ENUMA_A650_ZAP_ERR_ELF;
            }
            continue;
        }
        if (filesz > memsz) {
            return ENUMA_A650_ZAP_ERR_ELF;
        }
        if (offset > elf_len || filesz > (uint64_t)elf_len - offset) {
            return ENUMA_A650_ZAP_ERR_OVERFLOW;
        }
        if (paddr > UINT64_MAX - memsz) {
            return ENUMA_A650_ZAP_ERR_OVERFLOW;
        }
        uint64_t seg_end = paddr + memsz;
        if (seg_end > UINT64_MAX - 0xFFFull) {
            return ENUMA_A650_ZAP_ERR_OVERFLOW;
        }
        uint64_t seg_end_aligned = (seg_end + 0xFFFull) & ~0xFFFull;

        if ((flags & QCOM_PBT_RELOC_BIT) != 0u) {
            out_plan->relocate = 1u;
        }

        EnumaA650ZapSeg *s = &out_plan->segs[out_plan->seg_count++];
        s->seg_index = i;
        s->file_offset = offset;
        s->paddr = paddr;
        s->filesz = filesz;
        s->memsz = memsz;
        s->flags = flags;

        if (paddr < out_plan->min_paddr) {
            out_plan->min_paddr = paddr;
        }
        if (seg_end_aligned > out_plan->max_paddr) {
            out_plan->max_paddr = seg_end_aligned;
        }
    }

    if (out_plan->seg_count == 0u || out_plan->min_paddr >= out_plan->max_paddr) {
        return ENUMA_A650_ZAP_ERR_ELF;
    }

    out_plan->span_size = out_plan->max_paddr - out_plan->min_paddr;
    if (out_plan->span_size > region_size) {
        return ENUMA_A650_ZAP_ERR_RANGE;
    }

    for (uint32_t i = 0; i < out_plan->seg_count; ++i) {
        EnumaA650ZapSeg *s = &out_plan->segs[i];
        uint64_t base = out_plan->relocate ? out_plan->min_paddr : region_phys;
        if (s->paddr < base) {
            return ENUMA_A650_ZAP_ERR_RANGE;
        }
        s->region_offset = s->paddr - base;
        if (s->region_offset > region_size ||
            s->memsz > region_size - s->region_offset) {
            return ENUMA_A650_ZAP_ERR_RANGE;
        }
    }

    if (out_plan->ehdr_bytes > UINT64_MAX - out_plan->hash_bytes) {
        return ENUMA_A650_ZAP_ERR_OVERFLOW;
    }
    uint64_t raw_meta = out_plan->ehdr_bytes + out_plan->hash_bytes;
    if (raw_meta > UINT64_MAX - 0xFFFull) {
        return ENUMA_A650_ZAP_ERR_OVERFLOW;
    }
    out_plan->meta_bytes = (raw_meta + 0xFFFull) & ~0xFFFull;
    if (out_plan->meta_bytes > ENUMA_A650_ZAP_MAX_META_BYTES) {
        return ENUMA_A650_ZAP_ERR_RANGE;
    }

    return ENUMA_A650_ZAP_OK;
}

int enuma_a650_zap_load_and_auth(const uint8_t *elf_buf, size_t elf_len,
                                 const EnumaA650ZapConfig *cfg,
                                 const EnumaA650ZapOps *ops,
                                 EnumaA650ZapResult *out_res)
{
    EnumaA650ZapResult local_res;
    memset(&local_res, 0, sizeof(local_res));

    if (!elf_buf || !cfg || !cfg->region_va || !cfg->meta_va || cfg->meta_phys == 0ULL) {
        if (out_res) *out_res = local_res;
        return ENUMA_A650_ZAP_ERR_PARAM;
    }

    uint32_t pas_id = cfg->pas_id ? cfg->pas_id : ENUMA_A650_ZAP_PAS_ID;
    uint64_t region_phys = cfg->region_phys ? cfg->region_phys : ENUMA_A650_ZAP_REGION_PHYS;
    uint64_t region_size = cfg->region_size ? cfg->region_size : ENUMA_A650_ZAP_REGION_SIZE;

    local_res.step = 1;
    EnumaA650ZapPlan plan;
    int rc = enuma_a650_zap_plan_elf(elf_buf, elf_len, region_phys, region_size, &plan);
    if (rc != ENUMA_A650_ZAP_OK) {
        if (out_res) *out_res = local_res;
        return rc;
    }

    local_res.relocate = plan.relocate;
    local_res.span_size = plan.span_size;
    local_res.seg_count = plan.seg_count;

    if ((uint64_t)cfg->meta_size < plan.meta_bytes) {
        if (out_res) *out_res = local_res;
        return ENUMA_A650_ZAP_ERR_PARAM;
    }

    void (*clean_fn)(void *, const void *, size_t) =
        (ops && ops->clean_dcache) ? ops->clean_dcache : default_clean_dcache;
    void *ctx = ops ? ops->ctx : NULL;

    /* Step 2: stage MDT metadata (ELF header + phdrs + hash segment) and flush */
    local_res.step = 2;
    volatile uint8_t *meta = (volatile uint8_t *)cfg->meta_va;
    mmio_zero(meta, (size_t)plan.meta_bytes);
    mmio_copy(meta, elf_buf, (size_t)plan.ehdr_bytes);
    if (plan.has_hash && plan.hash_bytes > 0u) {
        mmio_copy(meta + plan.ehdr_bytes, elf_buf + plan.hash_offset, (size_t)plan.hash_bytes);
    }
    clean_fn(ctx, cfg->meta_va, (size_t)plan.meta_bytes);

    /* Step 3: TZ PAS init_image */
    local_res.step = 3;
    rc = invoke_pas_smc(ops, ENUMA_TZ_PIL_INIT_IMAGE_ID, ENUMA_TZ_PIL_INIT_ARGINFO,
                        (uint64_t)pas_id, cfg->meta_phys, 0ULL,
                        &local_res.init_r0, &local_res.init_r1);
    if (rc != ENUMA_A650_ZAP_OK) {
        if (out_res) *out_res = local_res;
        return rc;
    }

    /* Step 4: TZ PAS mem_setup (for relocatable image) */
    if (plan.relocate) {
        local_res.step = 4;
        rc = invoke_pas_smc(ops, ENUMA_TZ_PIL_MEM_SETUP_ID, ENUMA_TZ_PIL_MEM_ARGINFO,
                            (uint64_t)pas_id, region_phys, plan.span_size,
                            &local_res.mem_r0, &local_res.mem_r1);
        if (rc != ENUMA_A650_ZAP_OK) {
            if (out_res) *out_res = local_res;
            return rc;
        }
    }

    /* Step 5: copy PT_LOAD segments into pil_gpu_region and flush */
    local_res.step = 5;
    volatile uint8_t *region = (volatile uint8_t *)cfg->region_va;
    for (uint32_t i = 0; i < plan.seg_count; ++i) {
        const EnumaA650ZapSeg *s = &plan.segs[i];
        volatile uint8_t *dst = region + (size_t)s->region_offset;
        if (s->filesz > 0u) {
            mmio_copy(dst, elf_buf + (size_t)s->file_offset, (size_t)s->filesz);
        }
        if (s->memsz > s->filesz) {
            mmio_zero(dst + (size_t)s->filesz, (size_t)(s->memsz - s->filesz));
        }
    }
    clean_fn(ctx, cfg->region_va, (size_t)region_size);

    /* Step 6: TZ PAS auth_and_reset */
    local_res.step = 6;
    rc = invoke_pas_smc(ops, ENUMA_TZ_PIL_AUTH_RESET_ID, ENUMA_TZ_PIL_AUTH_ARGINFO,
                        (uint64_t)pas_id, 0ULL, 0ULL,
                        &local_res.auth_r0, &local_res.auth_r1);
    if (rc != ENUMA_A650_ZAP_OK) {
        if (out_res) *out_res = local_res;
        return rc;
    }

    local_res.step = 7;
    if (out_res) *out_res = local_res;
    return ENUMA_A650_ZAP_OK;
}

static uint32_t pm4_odd_parity_bit(uint32_t val)
{
    val ^= val >> 16;
    val ^= val >> 8;
    val ^= val >> 4;
    val ^= val >> 2;
    val ^= val >> 1;
    return (~val) & 1u;
}

int enuma_a650_build_set_secure_mode_pkt(uint32_t *out_words, size_t max_words,
                                         uint32_t mode)
{
    if (!out_words || max_words < ENUMA_A650_ZAP_SECURE_MODE_PKT_WORDS) {
        return ENUMA_A650_ZAP_ERR_PARAM;
    }
    const uint32_t opcode = ENUMA_A650_CP_SET_SECURE_MODE & 0x7Fu;
    const uint32_t count = 1u;
    out_words[0] = (0x7u << 28) |
                   (pm4_odd_parity_bit(opcode) << 23) |
                   (opcode << 16) |
                   (pm4_odd_parity_bit(count) << 15) |
                   count;
    out_words[1] = mode;
    return (int)ENUMA_A650_ZAP_SECURE_MODE_PKT_WORDS;
}
