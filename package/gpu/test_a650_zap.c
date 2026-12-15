/*
 * test_a650_zap.c - Host unit tests for EnumaA650Zap (C11, ASan/UBSan clean).
 */
#include "EnumaA650Zap.h"

#include <assert.h>
#include <stdio.h>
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

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static void init_elf32_hdr(uint8_t *buf, uint16_t phnum)
{
    memset(buf, 0, 52);
    buf[0] = 0x7Fu;
    buf[1] = 'E';
    buf[2] = 'L';
    buf[3] = 'F';
    buf[4] = 1u; /* ELF32 */
    buf[5] = 1u; /* little-endian */
    buf[6] = 1u;
    put_le16(buf + 16, 2u);  /* ET_EXEC */
    put_le16(buf + 18, 40u); /* EM_ARM */
    put_le32(buf + 20, 1u);
    put_le32(buf + 28, 52u); /* e_phoff */
    put_le16(buf + 40, 52u); /* e_ehsize */
    put_le16(buf + 42, 32u); /* e_phentsize */
    put_le16(buf + 44, phnum);
}

static void set_elf32_phdr(uint8_t *buf, uint16_t idx, uint32_t type,
                           uint32_t off, uint32_t paddr,
                           uint32_t filesz, uint32_t memsz, uint32_t flags)
{
    uint8_t *ph = buf + 52u + (size_t)idx * 32u;
    put_le32(ph + 0, type);
    put_le32(ph + 4, off);
    put_le32(ph + 8, paddr);
    put_le32(ph + 12, paddr);
    put_le32(ph + 16, filesz);
    put_le32(ph + 20, memsz);
    put_le32(ph + 24, flags);
    put_le32(ph + 28, 0x1000u);
}

static void init_elf64_hdr(uint8_t *buf, uint16_t phnum)
{
    memset(buf, 0, 64);
    buf[0] = 0x7Fu;
    buf[1] = 'E';
    buf[2] = 'L';
    buf[3] = 'F';
    buf[4] = 2u; /* ELF64 */
    buf[5] = 1u; /* little-endian */
    buf[6] = 1u;
    put_le16(buf + 16, 2u);   /* ET_EXEC */
    put_le16(buf + 18, 183u); /* EM_AARCH64 */
    put_le32(buf + 20, 1u);
    put_le64(buf + 32, 64u);  /* e_phoff */
    put_le16(buf + 52, 64u);  /* e_ehsize */
    put_le16(buf + 54, 56u);  /* e_phentsize */
    put_le16(buf + 56, phnum);
}

static void set_elf64_phdr(uint8_t *buf, uint16_t idx, uint32_t type,
                           uint32_t flags, uint64_t off, uint64_t paddr,
                           uint64_t filesz, uint64_t memsz)
{
    uint8_t *ph = buf + 64u + (size_t)idx * 56u;
    put_le32(ph + 0, type);
    put_le32(ph + 4, flags);
    put_le64(ph + 8, off);
    put_le64(ph + 16, paddr);
    put_le64(ph + 24, paddr);
    put_le64(ph + 32, filesz);
    put_le64(ph + 40, memsz);
    put_le64(ph + 48, 0x1000u);
}

typedef struct {
    uint32_t func_id;
    uint32_t arginfo;
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
} SmcCallRec;

typedef struct {
    SmcCallRec calls[32];
    size_t     call_count;
    int        fail_on_call;      /* 1-based index, 0 = none */
    int        fail_transport;    /* non-zero -> smc_call returns this */
    int64_t    fail_r0;
    uint64_t   fail_r1;
    unsigned   ebusy_count;       /* return -12 for first N calls */
    unsigned   delay_calls;
    uint32_t   last_delay_us;
    size_t     clean_calls;
    const void *clean_addrs[8];
    size_t     clean_lens[8];
} MockEnv;

static int mock_smc_call(void *ctx, uint32_t func_id, uint32_t arginfo,
                         uint64_t a0, uint64_t a1, uint64_t a2,
                         int64_t *out_r0, uint64_t *out_r1)
{
    MockEnv *env = (MockEnv *)ctx;
    if (env->call_count < 32u) {
        env->calls[env->call_count++] = (SmcCallRec){
            func_id, arginfo, a0, a1, a2
        };
    }
    if (env->ebusy_count > 0u) {
        env->ebusy_count--;
        *out_r0 = -12;
        *out_r1 = 0;
        return 0;
    }
    if (env->fail_on_call > 0 && (int)env->call_count == env->fail_on_call) {
        if (env->fail_transport != 0) {
            return env->fail_transport;
        }
        *out_r0 = env->fail_r0;
        *out_r1 = env->fail_r1;
        return 0;
    }
    *out_r0 = 0;
    *out_r1 = 0;
    return 0;
}

static void mock_clean_dcache(void *ctx, const void *addr, size_t len)
{
    MockEnv *env = (MockEnv *)ctx;
    if (env->clean_calls < 8u) {
        env->clean_addrs[env->clean_calls] = addr;
        env->clean_lens[env->clean_calls] = len;
    }
    env->clean_calls++;
}

static void mock_delay_us(void *ctx, uint32_t us)
{
    MockEnv *env = (MockEnv *)ctx;
    env->delay_calls++;
    env->last_delay_us = us;
}

/* Build a realistic relocatable ELF32 a650_zap image (4 phdrs: null, hash, code, data+bss) */
static size_t build_valid_elf32_zap(uint8_t *elf, size_t cap)
{
    assert(cap >= 4096u);
    memset(elf, 0, cap);
    init_elf32_hdr(elf, 4u);
    /* ph0: NULL metadata header */
    set_elf32_phdr(elf, 0u, 0u, 0u, 0u, 52u + 4u * 32u, 0u, 0u);
    /* ph1: PT_LOAD hash segment (PBT type 2 in bits [26:24]) */
    set_elf32_phdr(elf, 1u, 1u, 0x100u, 0x0u, 0x80u, 0x80u, (2u << 24));
    /* ph2: PT_LOAD relocatable code segment at 0x0, filesz=0x400, memsz=0x400 */
    set_elf32_phdr(elf, 2u, 1u, 0x200u, 0x0u, 0x400u, 0x400u, (1u << 27) | 5u);
    /* ph3: PT_LOAD relocatable data+bss segment at 0x1000, filesz=0x100, memsz=0x300 */
    set_elf32_phdr(elf, 3u, 1u, 0x600u, 0x1000u, 0x100u, 0x300u, (1u << 27) | 6u);

    for (size_t i = 0; i < 0x80u; ++i) elf[0x100u + i] = (uint8_t)(0xA0u + (i & 0x0Fu));
    for (size_t i = 0; i < 0x400u; ++i) elf[0x200u + i] = (uint8_t)(0x10u + (i & 0x3Fu));
    for (size_t i = 0; i < 0x100u; ++i) elf[0x600u + i] = (uint8_t)(0x55u ^ (i & 0xFFu));
    return 0x700u;
}

static void test_elf32_reloc_success(void)
{
    uint8_t elf[4096];
    size_t elf_len = build_valid_elf32_zap(elf, sizeof(elf));

    EnumaA650ZapPlan plan;
    int rc = enuma_a650_zap_plan_elf(elf, elf_len,
                                     ENUMA_A650_ZAP_REGION_PHYS,
                                     ENUMA_A650_ZAP_REGION_SIZE,
                                     &plan);
    assert(rc == ENUMA_A650_ZAP_OK);
    assert(plan.elf_class == 1u);
    assert(plan.relocate == 1u);
    assert(plan.has_hash == 1u);
    assert(plan.ehdr_bytes == 52u + 4u * 32u);
    assert(plan.hash_offset == 0x100u);
    assert(plan.hash_bytes == 0x80u);
    assert(plan.meta_bytes == 0x1000u);
    assert(plan.min_paddr == 0x0u);
    assert(plan.max_paddr == 0x2000u);
    assert(plan.span_size == 0x2000u);
    assert(plan.seg_count == 2u);
    assert(plan.segs[0].region_offset == 0x0u);
    assert(plan.segs[1].region_offset == 0x1000u);

    uint8_t meta_buf[0x1000];
    uint8_t region_buf[ENUMA_A650_ZAP_REGION_SIZE];
    memset(region_buf, 0xCC, sizeof(region_buf));

    MockEnv env;
    memset(&env, 0, sizeof(env));

    EnumaA650ZapConfig cfg = {
        .pas_id = 0u, /* default -> 13 */
        .region_phys = 0u,
        .region_size = 0u,
        .region_va = region_buf,
        .meta_va = meta_buf,
        .meta_size = sizeof(meta_buf),
        .meta_phys = 0x100000000ULL,
    };
    EnumaA650ZapOps ops = {
        .ctx = &env,
        .smc_call = mock_smc_call,
        .clean_dcache = mock_clean_dcache,
        .delay_us = mock_delay_us,
    };
    EnumaA650ZapResult res;
    rc = enuma_a650_zap_load_and_auth(elf, elf_len, &cfg, &ops, &res);
    assert(rc == ENUMA_A650_ZAP_OK);
    assert(res.step == 7);
    assert(res.relocate == 1u);
    assert(res.span_size == 0x2000u);
    assert(res.seg_count == 2u);
    assert(res.init_r0 == 0 && res.init_r1 == 0);
    assert(res.mem_r0 == 0 && res.mem_r1 == 0);
    assert(res.auth_r0 == 0 && res.auth_r1 == 0);

    /* Verify SMC sequence: init_image -> mem_setup -> auth_and_reset */
    assert(env.call_count == 3u);
    assert(env.calls[0].func_id == ENUMA_TZ_PIL_INIT_IMAGE_ID);
    assert(env.calls[0].arginfo == ENUMA_TZ_PIL_INIT_ARGINFO);
    assert(env.calls[0].a0 == ENUMA_A650_ZAP_PAS_ID);
    assert(env.calls[0].a1 == cfg.meta_phys);
    assert(env.calls[0].a2 == 0ULL);

    assert(env.calls[1].func_id == ENUMA_TZ_PIL_MEM_SETUP_ID);
    assert(env.calls[1].arginfo == ENUMA_TZ_PIL_MEM_ARGINFO);
    assert(env.calls[1].a0 == ENUMA_A650_ZAP_PAS_ID);
    assert(env.calls[1].a1 == ENUMA_A650_ZAP_REGION_PHYS);
    assert(env.calls[1].a2 == 0x2000ULL);

    assert(env.calls[2].func_id == ENUMA_TZ_PIL_AUTH_RESET_ID);
    assert(env.calls[2].arginfo == ENUMA_TZ_PIL_AUTH_ARGINFO);
    assert(env.calls[2].a0 == ENUMA_A650_ZAP_PAS_ID);

    /* Verify cache flushes */
    assert(env.clean_calls == 2u);
    assert(env.clean_addrs[0] == meta_buf && env.clean_lens[0] == 0x1000u);
    assert(env.clean_addrs[1] == region_buf && env.clean_lens[1] == ENUMA_A650_ZAP_REGION_SIZE);

    /* Verify staged metadata */
    assert(memcmp(meta_buf, elf, (size_t)plan.ehdr_bytes) == 0);
    assert(memcmp(meta_buf + plan.ehdr_bytes, elf + 0x100u, 0x80u) == 0);
    for (size_t i = (size_t)(plan.ehdr_bytes + 0x80u); i < sizeof(meta_buf); ++i) {
        assert(meta_buf[i] == 0u);
    }

    /* Verify copied segments and BSS zeroing */
    assert(memcmp(region_buf, elf + 0x200u, 0x400u) == 0);
    assert(memcmp(region_buf + 0x1000u, elf + 0x600u, 0x100u) == 0);
    for (size_t i = 0x1100u; i < 0x1300u; ++i) {
        assert(region_buf[i] == 0u);
    }
}

static void test_elf64_non_reloc_success(void)
{
    uint8_t elf[2048];
    memset(elf, 0, sizeof(elf));
    init_elf64_hdr(elf, 2u);
    set_elf64_phdr(elf, 0u, 1u, (2u << 24), 0x100u, 0u, 0x40u, 0x40u);
    set_elf64_phdr(elf, 1u, 1u, 5u, 0x200u,
                   ENUMA_A650_ZAP_REGION_PHYS + 0x400u, 0x200u, 0x400u);
    for (size_t i = 0; i < 0x200u; ++i) {
        elf[0x200u + i] = (uint8_t)(i ^ 0x3Au);
    }

    uint8_t meta_buf[0x1000];
    uint8_t region_buf[ENUMA_A650_ZAP_REGION_SIZE];
    MockEnv env;
    memset(&env, 0, sizeof(env));

    EnumaA650ZapConfig cfg = {
        .pas_id = ENUMA_A650_ZAP_PAS_ID,
        .region_phys = ENUMA_A650_ZAP_REGION_PHYS,
        .region_size = ENUMA_A650_ZAP_REGION_SIZE,
        .region_va = region_buf,
        .meta_va = meta_buf,
        .meta_size = sizeof(meta_buf),
        .meta_phys = 0x90000000ULL,
    };
    EnumaA650ZapOps ops = {
        .ctx = &env,
        .smc_call = mock_smc_call,
        .clean_dcache = mock_clean_dcache,
    };
    EnumaA650ZapResult res;
    int rc = enuma_a650_zap_load_and_auth(elf, sizeof(elf), &cfg, &ops, &res);
    assert(rc == ENUMA_A650_ZAP_OK);
    assert(res.step == 7);
    assert(res.relocate == 0u);
    /* Non-relocatable skips mem_setup -> 2 SMC calls */
    assert(env.call_count == 2u);
    assert(env.calls[0].func_id == ENUMA_TZ_PIL_INIT_IMAGE_ID);
    assert(env.calls[1].func_id == ENUMA_TZ_PIL_AUTH_RESET_ID);
    assert(memcmp(region_buf + 0x400u, elf + 0x200u, 0x200u) == 0);
    for (size_t i = 0x600u; i < 0x800u; ++i) {
        assert(region_buf[i] == 0u);
    }
}

static void test_elf_validation_and_bounds(void)
{
    uint8_t elf[4096];
    size_t elf_len = build_valid_elf32_zap(elf, sizeof(elf));
    EnumaA650ZapPlan plan;

    /* Bad params */
    assert(enuma_a650_zap_plan_elf(NULL, elf_len, ENUMA_A650_ZAP_REGION_PHYS,
                                   ENUMA_A650_ZAP_REGION_SIZE, &plan) == ENUMA_A650_ZAP_ERR_PARAM);
    assert(enuma_a650_zap_plan_elf(elf, elf_len, ENUMA_A650_ZAP_REGION_PHYS,
                                   0u, &plan) == ENUMA_A650_ZAP_ERR_PARAM);
    assert(enuma_a650_zap_plan_elf(elf, elf_len, UINT64_MAX - 0x1000u,
                                   0x2000u, &plan) == ENUMA_A650_ZAP_ERR_OVERFLOW);

    /* Bad magic */
    elf[0] = 0x00u;
    assert(enuma_a650_zap_plan_elf(elf, elf_len, ENUMA_A650_ZAP_REGION_PHYS,
                                   ENUMA_A650_ZAP_REGION_SIZE, &plan) == ENUMA_A650_ZAP_ERR_ELF);
    elf[0] = 0x7Fu;

    /* Out of pil_gpu_region range (span > 0x2000) */
    set_elf32_phdr(elf, 3u, 1u, 0x600u, 0x2000u, 0x100u, 0x300u, (1u << 27) | 6u);
    assert(enuma_a650_zap_plan_elf(elf, elf_len, ENUMA_A650_ZAP_REGION_PHYS,
                                   ENUMA_A650_ZAP_REGION_SIZE, &plan) == ENUMA_A650_ZAP_ERR_RANGE);

    /* filesz > memsz */
    build_valid_elf32_zap(elf, sizeof(elf));
    set_elf32_phdr(elf, 2u, 1u, 0x200u, 0x0u, 0x500u, 0x400u, (1u << 27) | 5u);
    assert(enuma_a650_zap_plan_elf(elf, elf_len, ENUMA_A650_ZAP_REGION_PHYS,
                                   ENUMA_A650_ZAP_REGION_SIZE, &plan) == ENUMA_A650_ZAP_ERR_ELF);

    /* offset + filesz > elf_len (overflow/truncated) */
    build_valid_elf32_zap(elf, sizeof(elf));
    set_elf32_phdr(elf, 2u, 1u, 0x600u, 0x0u, 0x400u, 0x400u, (1u << 27) | 5u);
    assert(enuma_a650_zap_plan_elf(elf, elf_len, ENUMA_A650_ZAP_REGION_PHYS,
                                   ENUMA_A650_ZAP_REGION_SIZE, &plan) == ENUMA_A650_ZAP_ERR_OVERFLOW);

    /* Non-relocatable below region_phys */
    uint8_t elf64[2048];
    memset(elf64, 0, sizeof(elf64));
    init_elf64_hdr(elf64, 1u);
    set_elf64_phdr(elf64, 0u, 1u, 5u, 0x200u,
                   ENUMA_A650_ZAP_REGION_PHYS - 0x1000u, 0x100u, 0x100u);
    assert(enuma_a650_zap_plan_elf(elf64, sizeof(elf64), ENUMA_A650_ZAP_REGION_PHYS,
                                   ENUMA_A650_ZAP_REGION_SIZE, &plan) == ENUMA_A650_ZAP_ERR_RANGE);

    /* ELF64 paddr + memsz integer overflow */
    set_elf64_phdr(elf64, 0u, 1u, (1u << 27) | 5u, 0x200u,
                   UINT64_MAX - 0x100u, 0x100u, 0x200u);
    assert(enuma_a650_zap_plan_elf(elf64, sizeof(elf64), ENUMA_A650_ZAP_REGION_PHYS,
                                   ENUMA_A650_ZAP_REGION_SIZE, &plan) == ENUMA_A650_ZAP_ERR_OVERFLOW);
}

static void test_smc_errors_and_ebusy(void)
{
    uint8_t elf[4096];
    size_t elf_len = build_valid_elf32_zap(elf, sizeof(elf));
    uint8_t meta_buf[0x1000];
    uint8_t region_buf[ENUMA_A650_ZAP_REGION_SIZE];

    EnumaA650ZapConfig cfg = {
        .region_va = region_buf,
        .meta_va = meta_buf,
        .meta_size = sizeof(meta_buf),
        .meta_phys = 0x100000000ULL,
    };

    /* 1. init_image fails with r0 = -22 */
    MockEnv env = { .fail_on_call = 1, .fail_r0 = -22 };
    EnumaA650ZapOps ops = { .ctx = &env, .smc_call = mock_smc_call };
    EnumaA650ZapResult res;
    int rc = enuma_a650_zap_load_and_auth(elf, elf_len, &cfg, &ops, &res);
    assert(rc == ENUMA_A650_ZAP_ERR_SMC);
    assert(res.step == 3);
    assert(res.init_r0 == -22);
    assert(env.call_count == 1u);

    /* 2. mem_setup fails with r1 = 1 */
    memset(&env, 0, sizeof(env));
    env.fail_on_call = 2;
    env.fail_r1 = 1u;
    rc = enuma_a650_zap_load_and_auth(elf, elf_len, &cfg, &ops, &res);
    assert(rc == ENUMA_A650_ZAP_ERR_SMC);
    assert(res.step == 4);
    assert(res.mem_r1 == 1u);
    assert(env.call_count == 2u);

    /* 3. auth_and_reset transport error */
    memset(&env, 0, sizeof(env));
    env.fail_on_call = 3;
    env.fail_transport = -5;
    rc = enuma_a650_zap_load_and_auth(elf, elf_len, &cfg, &ops, &res);
    assert(rc == ENUMA_A650_ZAP_ERR_SMC);
    assert(res.step == 6);
    assert(env.call_count == 3u);

    /* 4. EBUSY (-12) twice then succeed */
    memset(&env, 0, sizeof(env));
    env.ebusy_count = 2u;
    ops.delay_us = mock_delay_us;
    rc = enuma_a650_zap_load_and_auth(elf, elf_len, &cfg, &ops, &res);
    assert(rc == ENUMA_A650_ZAP_OK);
    assert(res.step == 7);
    assert(env.delay_calls == 2u);
    assert(env.last_delay_us == 30000u);
    assert(env.call_count == 5u);

    /* 5. EBUSY exhausted */
    memset(&env, 0, sizeof(env));
    env.ebusy_count = 25u;
    rc = enuma_a650_zap_load_and_auth(elf, elf_len, &cfg, &ops, &res);
    assert(rc == ENUMA_A650_ZAP_ERR_BUSY);
}

static void test_pm4_set_secure_mode_pkt(void)
{
    uint32_t words[2] = { 0xDEADBEEFu, 0xDEADBEEFu };
    int n = enuma_a650_build_set_secure_mode_pkt(words, 2u, 0u);
    assert(n == 2);
    /* PKT7(0x66, 1): type=7, parity(0x66)=1, opcode=0x66, parity(1)=0, count=1 */
    assert(words[0] == 0x70E60001u);
    assert(words[1] == 0x00000000u);

    n = enuma_a650_build_set_secure_mode_pkt(words, 2u, 1u);
    assert(n == 2);
    assert(words[0] == 0x70E60001u);
    assert(words[1] == 0x00000001u);

    assert(enuma_a650_build_set_secure_mode_pkt(NULL, 2u, 0u) == ENUMA_A650_ZAP_ERR_PARAM);
    assert(enuma_a650_build_set_secure_mode_pkt(words, 1u, 0u) == ENUMA_A650_ZAP_ERR_PARAM);
}

int main(void)
{
    test_elf32_reloc_success();
    test_elf64_non_reloc_success();
    test_elf_validation_and_bounds();
    test_smc_errors_and_ebusy();
    test_pm4_set_secure_mode_pkt();
    printf("test_a650_zap: ALL PASSED\n");
    return 0;
}
