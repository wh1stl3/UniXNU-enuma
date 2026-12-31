#include "EnumaA650HwInit.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MAX_LOG 256

typedef struct {
    uint32_t off;
    uint32_t val;
} WriteRec;

typedef struct {
    WriteRec writes[MAX_LOG];
    size_t nwrites;
    size_t nreads;
    size_t nbarriers;
    uint32_t rbbm_clock_cntl_read_val;
    int fail_write_at;     /* 1-based write index to fail, 0 = never */
    int fail_read_at;      /* 1-based read index to fail, 0 = never */
    int fail_barrier_at;   /* 1-based barrier index to fail, 0 = never */
    int err_code;
} FakeIo;

static int fake_write32(void *cookie, uint32_t off, uint32_t val)
{
    FakeIo *f = (FakeIo *)cookie;
    if (f->fail_write_at > 0 && (int)(f->nwrites + 1) == f->fail_write_at)
        return f->err_code;
    assert(f->nwrites < MAX_LOG);
    f->writes[f->nwrites].off = off;
    f->writes[f->nwrites].val = val;
    f->nwrites++;
    return 0;
}

static int fake_read32(void *cookie, uint32_t off, uint32_t *val)
{
    FakeIo *f = (FakeIo *)cookie;
    if (f->fail_read_at > 0 && (int)(f->nreads + 1) == f->fail_read_at)
        return f->err_code;
    f->nreads++;
    if (off == 0x00aeu) {
        *val = f->rbbm_clock_cntl_read_val;
    } else {
        *val = 0;
    }
    return 0;
}

static int fake_barrier(void *cookie)
{
    FakeIo *f = (FakeIo *)cookie;
    if (f->fail_barrier_at > 0 && (int)(f->nbarriers + 1) == f->fail_barrier_at)
        return f->err_code;
    f->nbarriers++;
    return 0;
}

static void init_fake(FakeIo *f, EnumaA650RegIo *io)
{
    memset(f, 0, sizeof(*f));
    memset(io, 0, sizeof(*io));
    f->err_code = -42;
    io->cookie = f;
    io->write32 = fake_write32;
    io->read32 = fake_read32;
    io->barrier = fake_barrier;
}

static int find_write_idx(const FakeIo *f, uint32_t off)
{
    for (size_t i = 0; i < f->nwrites; i++) {
        if (f->writes[i].off == off)
            return (int)i;
    }
    return -1;
}

static uint32_t find_write_val(const FakeIo *f, uint32_t off)
{
    int idx = find_write_idx(f, off);
    assert(idx >= 0);
    return f->writes[idx].val;
}

static void test_tables(void)
{
    assert(enuma_a650_hwcg_count == 49u);
    assert(enuma_a650_hwcg[0].off == 0x00b0u && enuma_a650_hwcg[0].val == 0x02222222u);
    assert(enuma_a650_hwcg[48].off == 0x011au && enuma_a650_hwcg[48].val == 0x00000555u);

    /* A6XX_PROTECT_RDONLY(0x00000, 0x04ff) */
    assert(enuma_a650_protect[0] == ((0x04ffu << 18) | 0x00000u));
    /* A6XX_PROTECT_NORDWR(0x0050e, 0x0000) */
    assert(enuma_a650_protect[3] == ((1u << 31) | 0x0050eu));
    /* A6XX_PROTECT_NORDWR(0x1f8c0, 0x0000) */
    assert(enuma_a650_protect[38] == ((1u << 31) | 0x1f8c0u));
}

static void test_default_sequence(void)
{
    FakeIo f;
    EnumaA650RegIo io;
    EnumaA650HwInitResult res;
    int rc;

    init_fake(&f, &io);
    rc = enuma_a650_hw_init_regs(&io, NULL, &res);
    assert(rc == 0);

    /*
     * 2 (GBIF halt) + 16 (SECVID_TSB + 12 ADDR_MODE) + 50 (49 hwcg + CLOCK_CNTL)
     * + 6 (GBIF QoS + GPU_BUSY_MASKED) + 8 (UCHE) + 7 (CP + PC_DBG_ECO)
     * + 4 (UBWC) + 7 (fault + TPL1 bicubic) + 40 (CP_PROTECT_CNTL + 39 slots)
     * = 140 writes.
     */
    assert(f.nwrites == 141u);
    assert(res.writes == 141u);
    assert(res.reads == 1u);
    assert(f.nreads == 1u);
    assert(f.nbarriers == 1u);
    assert(res.fail_off == ENUMA_A650_NO_FAIL_OFF);
    assert(res.fail_code == 0);
    assert(res.hwcg_skipped == 0);
    assert(res.apriv_needs_priv_mapping == 0);
    assert(res.stages_done == (
        ENUMA_A650_STAGE_GBIF_HALT |
        ENUMA_A650_STAGE_SECVID_ADDR |
        ENUMA_A650_STAGE_HWCG |
        ENUMA_A650_STAGE_GBIF_QOS |
        ENUMA_A650_STAGE_UCHE |
        ENUMA_A650_STAGE_CP |
        ENUMA_A650_STAGE_UBWC |
        ENUMA_A650_STAGE_FAULT_TPL1 |
        ENUMA_A650_STAGE_CP_PROTECT));

    /* Check Linux ordering between major stages */
    int idx_halt = find_write_idx(&f, 0x3c45u);
    int idx_tsb = find_write_idx(&f, 0xf803u);
    int idx_hwcg_first = find_write_idx(&f, 0x00b0u);
    int idx_clock_cntl = find_write_idx(&f, 0x00aeu);
    int idx_qsb = find_write_idx(&f, 0x3c03u);
    int idx_uche = find_write_idx(&f, 0x0e05u);
    int idx_roq = find_write_idx(&f, 0x08c2u);
    int idx_ubwc = find_write_idx(&f, 0x8e08u);
    int idx_hang = find_write_idx(&f, 0x001fu);
    int idx_bicubic = find_write_idx(&f, 0xb608u);
    int idx_prot_cntl = find_write_idx(&f, 0x084fu);
    int idx_prot_last = find_write_idx(&f, 0x0850u + 47u);

    assert(idx_halt == 0);
    assert(idx_halt < idx_tsb);
    assert(idx_tsb < idx_hwcg_first);
    assert(idx_hwcg_first < idx_clock_cntl);
    assert(idx_clock_cntl < idx_qsb);
    assert(idx_qsb < idx_uche);
    assert(idx_uche < idx_roq);
    assert(idx_roq < idx_ubwc);
    assert(idx_ubwc < idx_hang);
    assert(idx_hang < idx_bicubic);
    assert(idx_bicubic < idx_prot_cntl);
    assert(idx_prot_cntl < idx_prot_last);
    assert(idx_prot_last == 140);

    /* Check 64-bit UCHE defaults (low dword first, high dword second) */
    assert(find_write_val(&f, 0x0e05u) == 0xffffffc0u);
    assert(find_write_val(&f, 0x0e06u) == 0x0001ffffu);
    assert(find_write_val(&f, 0x0e09u) == 0xfffff000u);
    assert(find_write_val(&f, 0x0e0au) == 0x0001ffffu);
    assert(find_write_val(&f, 0x0e07u) == 0xfffff000u);
    assert(find_write_val(&f, 0x0e08u) == 0x0001ffffu);

    /* Check UBWC shift-computed values for a650 defaults */
    assert(find_write_val(&f, 0x8e08u) == ((1u << 11) | (1u << 4) | (3u << 1)));
    assert(find_write_val(&f, 0xb604u) == (3u << 1));
    assert(find_write_val(&f, 0xae02u) == ((2u << 4) | (3u << 1)));
    assert(find_write_val(&f, 0x0e01u) == (3u << 21));

    /* Check CP_PROTECT: slots 0..37 written, 38..46 untouched, 47 gets last entry */
    assert(find_write_val(&f, 0x084fu) == 0xbu);
    for (uint32_t i = 0; i < 38u; i++) {
        assert(find_write_val(&f, 0x0850u + i) == enuma_a650_protect[i]);
    }
    for (uint32_t i = 38u; i < 47u; i++) {
        assert(find_write_idx(&f, 0x0850u + i) == -1);
    }
    assert(find_write_val(&f, 0x0850u + 47u) == enuma_a650_protect[38]);
}

static void test_hwcg_skip_and_opts(void)
{
    FakeIo f;
    EnumaA650RegIo io;
    EnumaA650HwInitOpts opts;
    EnumaA650HwInitResult res;

    /* 1. RBBM_CLOCK_CNTL already equals 0x8aa8aa82 -> skips 50 writes */
    init_fake(&f, &io);
    f.rbbm_clock_cntl_read_val = 0x8aa8aa82u;
    assert(enuma_a650_hw_init_regs(&io, NULL, &res) == 0);
    assert(res.hwcg_skipped == 1);
    assert(res.writes == 91u);
    assert(res.reads == 1u);

    /* 2. enable_hwcg=0, program_cp_protect=0, apriv=1 */
    init_fake(&f, &io);
    enuma_a650_hw_init_default_opts(&opts);
    opts.enable_hwcg = 0;
    opts.program_cp_protect = 0;
    opts.apriv = 1;
    assert(enuma_a650_hw_init_regs(&io, &opts, &res) == 0);
    assert(res.writes == 52u); /* 140 - 50 - 40 + 1 */
    assert(res.reads == 0u);
    assert(res.apriv_needs_priv_mapping == 1);
    assert((res.stages_done & ENUMA_A650_STAGE_APRIV) != 0);
    assert((res.stages_done & ENUMA_A650_STAGE_HWCG) == 0);
    assert((res.stages_done & ENUMA_A650_STAGE_CP_PROTECT) == 0);
    assert(find_write_val(&f, 0x0844u) == 0x6eu);
}

static void test_failure_paths(void)
{
    FakeIo f;
    EnumaA650RegIo io;
    EnumaA650HwInitResult res;

    /* Bad args */
    assert(enuma_a650_hw_init_regs(NULL, NULL, &res) == -1);
    init_fake(&f, &io);
    io.write32 = NULL;
    assert(enuma_a650_hw_init_regs(&io, NULL, &res) == -1);
    io.write32 = fake_write32;
    io.read32 = NULL;
    assert(enuma_a650_hw_init_regs(&io, NULL, &res) == -1);

    /* Fail on first write (GBIF_HALT 0x3c45) */
    init_fake(&f, &io);
    f.fail_write_at = 1;
    assert(enuma_a650_hw_init_regs(&io, NULL, &res) == -42);
    assert(res.writes == 0u);
    assert(res.fail_off == 0x3c45u);
    assert(res.fail_code == -42);
    assert(res.stages_done == 0u);

    /* Fail on barrier after RBBM_GBIF_HALT (0x0016) */
    init_fake(&f, &io);
    f.fail_barrier_at = 1;
    assert(enuma_a650_hw_init_regs(&io, NULL, &res) == -42);
    assert(res.writes == 2u);
    assert(res.fail_off == 0x0016u);
    assert(res.stages_done == 0u);

    /* Fail on read32 (RBBM_CLOCK_CNTL 0x00ae) */
    init_fake(&f, &io);
    f.fail_read_at = 1;
    assert(enuma_a650_hw_init_regs(&io, NULL, &res) == -42);
    assert(res.writes == 18u);
    assert(res.reads == 0u);
    assert(res.fail_off == 0x00aeu);
    assert(res.stages_done == (ENUMA_A650_STAGE_GBIF_HALT | ENUMA_A650_STAGE_SECVID_ADDR));

    /* Fail on final write (CP_PROTECT(47) = 0x087f, write #141) */
    init_fake(&f, &io);
    f.fail_write_at = 141;
    assert(enuma_a650_hw_init_regs(&io, NULL, &res) == -42);
    assert(res.writes == 140u);
    assert(res.fail_off == 0x087fu);
    assert((res.stages_done & ENUMA_A650_STAGE_CP_PROTECT) == 0);

    /* NULL res and NULL barrier must be accepted */
    init_fake(&f, &io);
    io.barrier = NULL;
    assert(enuma_a650_hw_init_regs(&io, NULL, NULL) == 0);
    assert(f.nwrites == 141u);
}

static uint32_t g_fake_cntl1_val = 0u;
static int fake_read32_cntl1(void *cookie, uint32_t off, uint32_t *v)
{
    if (off == 0x3c02u) {
        *v = g_fake_cntl1_val;
        ((FakeIo *)cookie)->nreads++;
        return 0;
    }
    return fake_read32(cookie, off, v);
}

static void test_llcc_scid(void)
{
    FakeIo f;
    EnumaA650RegIo io;
    EnumaA650HwInitOpts opts;
    EnumaA650HwInitResult res;

    init_fake(&f, &io);
    io.read32 = fake_read32_cntl1;
    g_fake_cntl1_val = 0xa5000000u; /* upper bits [31:25] must be preserved */
    enuma_a650_hw_init_default_opts(&opts);
    opts.enable_hwcg = 0;
    opts.program_cp_protect = 0;
    opts.gpu_llc_scid = 12u;
    assert(enuma_a650_hw_init_regs(&io, &opts, &res) == 0);
    assert((res.stages_done & ENUMA_A650_STAGE_LLCC) != 0);
    assert(find_write_val(&f, 0x3c02u) == 0xa4c6318cu); /* 0xa4000000 | 0x00c6318c */
    /* Never write GBIF_SCACHE_CNTL0 (0x3c01u) */
    for (size_t i = 0; i < f.nwrites; ++i) {
        assert(f.writes[i].off != 0x3c01u);
    }
}

int main(void)
{
    test_tables();
    test_default_sequence();
    test_hwcg_skip_and_opts();
    test_failure_paths();
    test_llcc_scid();
    printf("test_a650_hw_init: ALL PASSED\n");
    return 0;
}
