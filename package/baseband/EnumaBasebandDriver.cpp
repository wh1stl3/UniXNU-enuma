// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real SDX55M 5G PCIe2 baseband driver entry for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Pure-data modem support (no AUDIO_VOICE_0): PCIe2 + SMMU + MHI + BHI/Sahara + IPCR/QRTR + software IP_HW0 (QMAP/raw-IP) + QcomBaseband bridge.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "Sm8250Pcie2Modem.h"
#include "Sdx55Mhi.h"
#include "Sdx55Rmtfs.h"
#include "QcomBaseband.h"
}

#define ENUMA_BB_BAR0_MAP_SIZE  0x00100000ULL
#define ENUMA_BB_SMMU_MAP_SIZE  0x00100000ULL
#define ENUMA_BB_LOCAL_NODE     1u

extern "C" {
// [0]=stage (1=mmio,2=smmu,3=mdm_gpio,4=pcie2_init,5=ep_enum,6=bar0_msi,7=mhi_init,8=mhi_m0,9=bhi_sahara,10=ipcr_iphw0_ready)
// [1]=last_rc, [2]=ep_vendor_device, [3]=ep_bar0_size,
// [4]=mhi_ver, [5]=exec_env, [6]=mhi_state, [7]=ready_flag
volatile uint32_t enuma_baseband_diag[8] = {};
}

namespace {

struct Pcie2MmioWindows {
    IOMemoryMap *parf_map;
    IOMemoryMap *phy_map;
    IOMemoryMap *dm_core_map;
    IOMemoryMap *elbi_map;
    IOMemoryMap *iatu_map;
    IOMemoryMap *conf_map;
    IOMemoryMap *mem_map;
    IOMemoryMap *gcc_map;
    IOMemoryMap *smmu_map;
    IOMemoryMap *tlmm_west_map;
    IOMemoryMap *tlmm_south_map;
    IOMemoryMap *tlmm_north_map;
    IOMemoryMap *rsc_map;
    IOMemoryMap *cmd_db_map;

    volatile uint32_t *parf;
    volatile uint32_t *phy;
    volatile uint32_t *dm_core;
    volatile uint32_t *elbi;
    volatile uint32_t *iatu;
    volatile uint32_t *conf;
    volatile uint32_t *mem;
    volatile uint32_t *gcc;
    volatile uint32_t *smmu;
    volatile uint32_t *tlmm_west;
    volatile uint32_t *tlmm_south;
    volatile uint32_t *tlmm_north;
    volatile uint32_t *rsc;
    const uint8_t *cmd_db;
};

struct SaharaImageEntry {
    uint32_t image_id;
    const char *filename;
};

// Mapping from Qualcomm Sahara image IDs to .cache/firmware/sdx55m/ files (see modemr.jsn).
static const SaharaImageEntry k_sahara_image_map[] = {
    { 0x10u, "aop.mbn" },
    { 0x11u, "tz.mbn" },
    { 0x12u, "hyp.mbn" },
    { 0x14u, "apps.mbn" },
    { 0x15u, "sbl1.mbn" },
    { 0x1Cu, "qdsp6sw.mbn" },
    { 0x1Fu, "acdb.mbn" },
    { 0x22u, "devcfg.mbn" },
    { 0x23u, "xbl_cfg.elf" },
};

static Pcie2MmioWindows g_win = {};
static struct sm8250_pcie2_modem g_pcie2 = {};
static struct sdx55_mhi_modem g_modem = {};
static struct sdx55_rmtfs g_rmtfs = {};
static struct sdx55_dma_buf g_rmtfs_shared = {};
static uint8_t g_rmtfs_fs1_ram[65536] = {};
static uint8_t g_rmtfs_fs2_ram[65536] = {};
static uint8_t g_rmtfs_fsg_ram[65536] = {};
static uint8_t g_rmtfs_fsc_ram[4096] = {};
static const uint8_t *g_rmtfs_seed_ptr[SDX55_RMTFS_PART_COUNT] = {};
static size_t g_rmtfs_seed_len[SDX55_RMTFS_PART_COUNT] = {};
static void (*g_data_rx_cb)(uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t ip_version) = nullptr;
static sdx55_sahara_image_fn g_fw_provider = nullptr;
static void *g_fw_provider_ctx = nullptr;
static uint8_t g_rx_scratch[SDX55_QMAP_MAX_PKT_SIZE + 64u] = {};
static uint8_t g_tx_scratch[SDX55_QMAP_MAX_PKT_SIZE + 64u] = {};
static uint8_t g_sahara_rx[4096] = {};
static uint8_t g_sahara_tx[65536] = {};
static uint8_t g_rmtfs_resp[512] = {};

static IOMemoryMap *map_phys_window(uint64_t phys, uint64_t size, volatile uint32_t **out_ptr)
{
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(phys), static_cast<IOByteCount>(size), kIODirectionInOut);
    if (!desc) return nullptr;
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    desc->release();
    if (!map) return nullptr;
    *out_ptr = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    return map;
}

static void unmap_all_windows(void)
{
    if (g_win.cmd_db_map)     { g_win.cmd_db_map->release();     g_win.cmd_db_map = nullptr; }
    if (g_win.rsc_map)        { g_win.rsc_map->release();        g_win.rsc_map = nullptr; }
    if (g_win.tlmm_north_map) { g_win.tlmm_north_map->release(); g_win.tlmm_north_map = nullptr; }
    if (g_win.tlmm_south_map) { g_win.tlmm_south_map->release(); g_win.tlmm_south_map = nullptr; }
    if (g_win.tlmm_west_map)  { g_win.tlmm_west_map->release();  g_win.tlmm_west_map = nullptr; }
    if (g_win.smmu_map)       { g_win.smmu_map->release();       g_win.smmu_map = nullptr; }
    if (g_win.gcc_map)        { g_win.gcc_map->release();        g_win.gcc_map = nullptr; }
    if (g_win.mem_map)        { g_win.mem_map->release();        g_win.mem_map = nullptr; }
    if (g_win.conf_map)       { g_win.conf_map->release();       g_win.conf_map = nullptr; }
    if (g_win.iatu_map)       { g_win.iatu_map->release();       g_win.iatu_map = nullptr; }
    if (g_win.elbi_map)       { g_win.elbi_map->release();       g_win.elbi_map = nullptr; }
    if (g_win.dm_core_map)    { g_win.dm_core_map->release();    g_win.dm_core_map = nullptr; }
    if (g_win.phy_map)        { g_win.phy_map->release();        g_win.phy_map = nullptr; }
    if (g_win.parf_map)       { g_win.parf_map->release();       g_win.parf_map = nullptr; }
}

static volatile uint32_t *space_base(enum sm8250_pcie2_space space)
{
    switch (space) {
    case SM8250_PCIE2_SPACE_PARF:       return g_win.parf;
    case SM8250_PCIE2_SPACE_PHY:        return g_win.phy;
    case SM8250_PCIE2_SPACE_DM_CORE:    return g_win.dm_core;
    case SM8250_PCIE2_SPACE_ELBI:       return g_win.elbi;
    case SM8250_PCIE2_SPACE_IATU:       return g_win.iatu;
    case SM8250_PCIE2_SPACE_CONF:       return g_win.conf;
    case SM8250_PCIE2_SPACE_GCC:        return g_win.gcc;
    case SM8250_PCIE2_SPACE_SMMU:       return g_win.smmu;
    case SM8250_PCIE2_SPACE_TLMM_WEST:  return g_win.tlmm_west;
    case SM8250_PCIE2_SPACE_TLMM_SOUTH: return g_win.tlmm_south;
    case SM8250_PCIE2_SPACE_TLMM_NORTH: return g_win.tlmm_north;
    case SM8250_PCIE2_SPACE_RSC:        return g_win.rsc;
    default:                            return nullptr;
    }
}

static uint32_t pcie2_mmio_rd32(void *, enum sm8250_pcie2_space space, uint32_t off)
{
    volatile uint32_t *base = space_base(space);
    if (!base) return 0xFFFFFFFFu;
    return base[off / 4u];
}

static void pcie2_mmio_wr32(void *, enum sm8250_pcie2_space space, uint32_t off, uint32_t val)
{
    volatile uint32_t *base = space_base(space);
    if (!base) return;
    base[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static enum sm8250_pcie2_space tlmm_tile_for_pin(unsigned gpio)
{
    return sm8250_pcie2_tlmm_find_tile(&g_pcie2, gpio);
}

static int pcie2_gpio_set(void *, unsigned gpio, int level)
{
    enum sm8250_pcie2_space tile = tlmm_tile_for_pin(gpio);
    if (gpio == SM8250_PCIE2_GPIO_CLKREQ) {
        return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie2, tile, gpio, 1u /* pci_e2 */,
                                                 SM8250_TLMM_CFG_PULL_UP, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
    }
    if (gpio == SM8250_PCIE2_GPIO_PERST) {
        return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie2, tile, gpio, 0u,
                                                 SM8250_TLMM_CFG_PULL_DOWN, SM8250_TLMM_CFG_DRV_2MA, 1, level);
    }
    if (gpio == SM8250_PCIE2_GPIO_WAKE) {
        return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie2, tile, gpio, 0u,
                                                 SM8250_TLMM_CFG_PULL_UP, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
    }
    if (gpio == SM8250_MDM_GPIO_AP2MDM_STATUS || gpio == SM8250_MDM_GPIO_AP2MDM_ERRFATAL) {
        return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie2, tile, gpio, 0u,
                                                 SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_16MA, 1, level);
    }
    return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie2, tile, gpio, 0u,
                                             SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_2MA, 1, level);
}

static int pcie2_gpio_get(void *, unsigned gpio)
{
    int level = 0;
    enum sm8250_pcie2_space tile = tlmm_tile_for_pin(gpio);
    if (gpio == SM8250_MDM_GPIO_MDM2AP_ERRFATAL || gpio == SM8250_MDM_GPIO_MDM2AP_STATUS) {
        (void)sm8250_pcie2_tlmm_config_gpio(&g_pcie2, tile, gpio, 0u, SM8250_TLMM_CFG_PULL_NONE, 0, 0);
    }
    if (sm8250_pcie2_tlmm_get_gpio(&g_pcie2, tile, gpio, &level) != SM8250_PCIE2_OK) {
        return 0;
    }
    return level;
}

static int pcie2_clock_enable(void *, int enable)
{
    return sm8250_pcie2_gcc_power_and_clocks(&g_pcie2, enable);
}

static int pcie2_regulator_enable(void *, int enable)
{
    if (!g_win.cmd_db || !g_win.rsc) return SM8250_PCIE2_ERR_IO;
    return sm8250_pcie2_power_rails_enable(&g_pcie2, g_win.cmd_db, SM8250_CMD_DB_SIZE, enable);
}

static void pcie2_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static uint32_t sdx55_bar0_rd32(void *, uint32_t off)
{
    if (!g_win.mem || off >= ENUMA_BB_BAR0_MAP_SIZE) return 0xFFFFFFFFu;
    return g_win.mem[off / 4u];
}

static void sdx55_bar0_wr32(void *, uint32_t off, uint32_t val)
{
    if (!g_win.mem || off >= ENUMA_BB_BAR0_MAP_SIZE) return;
    __asm__ volatile("dsb sy" ::: "memory");
    g_win.mem[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void dma_cache_clean_inval(void *addr, size_t size)
{
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uintptr_t line = static_cast<uintptr_t>(4u) << ((ctr >> 16) & 15u);
    if (line < 16u) line = 64u;
    uintptr_t cur = reinterpret_cast<uintptr_t>(addr) & ~(line - 1u);
    uintptr_t end = reinterpret_cast<uintptr_t>(addr) + size;
    while (cur < end) {
        __asm__ volatile("dc civac, %0" :: "r"(cur) : "memory");
        cur += line;
    }
    __asm__ volatile("dsb sy; isb" ::: "memory");
}

// 8 MiB Stage-1 IOVA arena (0xA1000000..0xA17FFFFF) on apps-smmu CB7 (SID 0x1D00/0x1D01).
// Mirrors proven Wi-Fi CB6 arena (0xA0000000..0xA07FFFFF) with distinct ASID 0xFA and WB coherent mapping.
static constexpr uint64_t kBbIovaBase    = 0xA1000000ULL;
static constexpr uint32_t kBbArenaChunks = 16u;       // 16 x 512 KiB = 8 MiB
static constexpr size_t   kBbChunkBytes  = 0x80000u;  // 512 KiB
static constexpr uint64_t kBbMsiSinkIova = kBbIovaBase + (kBbArenaChunks * kBbChunkBytes) - 4096ULL;

struct BbSmmuArena {
    uint32_t cb;
    uint32_t cb_off;
    IOBufferMemoryDescriptor *pt_desc;
    uint64_t *pt_va;
    uint64_t pt_pa;
    IOBufferMemoryDescriptor *chunk_desc[kBbArenaChunks];
    IOMemoryMap *chunk_map[kBbArenaChunks];
    uint8_t *chunk_va[kBbArenaChunks];
    size_t cursor;
    bool ready;
};

static BbSmmuArena g_arena = {};

static int bb_smmu_cb7_init(uint32_t cb)
{
    if (g_arena.ready) return SM8250_PCIE2_OK;
    const uint32_t idr1 = g_win.smmu[0x24u / 4u];
    const uint32_t idr2 = g_win.smmu[0x28u / 4u];
    const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    const uint32_t cb_base = (1u << (((idr1 >> 28) & 0x7u) + 1u)) * pg;
    const uint32_t gr1_base = pg;
    const uint32_t cb_off = cb_base + cb * pg;
    if (cb_off + pg > ENUMA_BB_SMMU_MAP_SIZE) return SM8250_PCIE2_ERR_IO;

    const uint32_t cba2r = g_win.smmu[(gr1_base + 0x800u + cb * 4u) / 4u];
    if ((cba2r & 1u) == 0u) {
        return SM8250_PCIE2_ERR_NODEV; // CBA2R.VA64 == 0 (needs UEFI ArmSmmuDetachLib CB7 init)
    }

    constexpr size_t kPtPages = 6u;
    constexpr size_t kPtBytes = kPtPages * 4096u;
    g_arena.pt_desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        kPtBytes, 0x00000000FFFFFFFFULL);
    if (!g_arena.pt_desc || g_arena.pt_desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        return SM8250_PCIE2_ERR_NOMEM;
    }
    IOByteCount seg_len = 0;
    const uint64_t pt_pa = static_cast<uint64_t>(g_arena.pt_desc->getPhysicalSegment(0, &seg_len, kIOMemoryMapperNone));
    uint64_t *pt_va = static_cast<uint64_t *>(g_arena.pt_desc->getBytesNoCopy());
    if (!pt_va || !pt_pa || seg_len < kPtBytes) return SM8250_PCIE2_ERR_NOMEM;
    memset(pt_va, 0, kPtBytes);

    constexpr uint64_t kDescTable = 0x3ULL;
    constexpr uint64_t kDescLeaf  = 0x0060000000000F43ULL; // AF, ISH, nG, RW, UXN/PXN, MAIR0[0]=0xFF WB coherent
    constexpr uint64_t kPaMask    = 0x0000FFFFFFFFF000ULL;

    uint64_t *l1 = pt_va;
    uint64_t *l2 = pt_va + 512u;
    l1[(kBbIovaBase >> 30) & 3u] = ((pt_pa + 4096ULL) & kPaMask) | kDescTable;
    for (uint32_t i = 0u; i < 4u; ++i) {
        const uint64_t l3_pa = pt_pa + static_cast<uint64_t>(2u + i) * 4096ULL;
        l2[((kBbIovaBase >> 21) & 511u) + i] = (l3_pa & kPaMask) | kDescTable;
    }

    uint64_t *l3_base = pt_va + 1024u;
    for (uint32_t c = 0u; c < kBbArenaChunks; ++c) {
        IOBufferMemoryDescriptor *bmd = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
            kBbChunkBytes, 0x00000000FFFFFFFFULL);
        if (!bmd) return SM8250_PCIE2_ERR_NOMEM;
        if (bmd->prepare() != kIOReturnSuccess) {
            bmd->release();
            return SM8250_PCIE2_ERR_NOMEM;
        }
        // Match SMMU CB7 MAIR0[0]=0xFF WB-WA Inner Shareable + PARF_NO_SNOOP_OVERRIDE=snoop.
        IOMemoryMap *map = bmd->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapDefaultCache);
        if (!map) {
            bmd->complete();
            bmd->release();
            return SM8250_PCIE2_ERR_NOMEM;
        }
        IOByteCount clen = 0;
        const uint64_t cpa = static_cast<uint64_t>(bmd->getPhysicalSegment(0, &clen));
        if (!cpa || clen < kBbChunkBytes) {
            map->release();
            bmd->complete();
            bmd->release();
            return SM8250_PCIE2_ERR_NOMEM;
        }
        uint8_t *cva = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
        memset(cva, 0, kBbChunkBytes);
        dma_cache_clean_inval(cva, kBbChunkBytes);
        g_arena.chunk_desc[c] = bmd;
        g_arena.chunk_map[c] = map;
        g_arena.chunk_va[c] = cva;
        for (uint32_t p = 0u; p < kBbChunkBytes / 4096u; ++p) {
            const uint64_t page_pa = cpa + static_cast<uint64_t>(p) * 4096ULL;
            l3_base[c * (kBbChunkBytes / 4096u) + p] = (page_pa & kPaMask) | kDescLeaf;
        }
    }
    dma_cache_clean_inval(pt_va, kPtBytes);

    auto cb_wr32 = [&](uint32_t off, uint32_t v) { g_win.smmu[(cb_off + off) / 4u] = v; };
    auto cb_rd32 = [&](uint32_t off) -> uint32_t { return g_win.smmu[(cb_off + off) / 4u]; };
    const uint32_t oas = (idr2 >> 4) & 0x7u;
    const uint32_t tcr2 = (7u << 15) | (1u << 4) | (oas & 0x7u);
    const uint32_t tcr  = (2u << 30) | 0x2000u | 32u | (1u << 23);
    const uint64_t asid_hi = 0xFAULL << 48; // private ASID distinct from CB4 & CB6
    cb_wr32(0x10u, tcr2);
    cb_wr32(0x30u, tcr);
    cb_wr32(0x20u, static_cast<uint32_t>((pt_pa & kPaMask) & 0xFFFFFFFFULL));
    cb_wr32(0x24u, static_cast<uint32_t>(((pt_pa & kPaMask) | asid_hi) >> 32));
    cb_wr32(0x28u, 0u);
    cb_wr32(0x2Cu, static_cast<uint32_t>(asid_hi >> 32));
    cb_wr32(0x38u, 0x000044FFu); // MAIR0: attr0=WB (0xFF), attr1=NC (0x44)
    cb_wr32(0x3Cu, 0u);
    cb_wr32(0x58u, 0xFFFFFFFFu); // Clear stale FSR
    __asm__ volatile("dsb sy" ::: "memory");
    cb_wr32(0x618u, 0u);         // CB_TLBIALL
    __asm__ volatile("dsb sy" ::: "memory");
    cb_wr32(0x7F0u, 0u);         // CB_TLBSYNC
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0; i < 10000u; ++i) {
        if ((cb_rd32(0x7F4u) & 1u) == 0u) break;
        IODelay(1u);
    }
    cb_wr32(0x00u, 0x1167u);     // SCTLR: M=1, TRE=1, AFE=1, CFRE=1, HUPCF=1, ASIDPNE=1
    __asm__ volatile("dsb sy" ::: "memory");
    IODelay(50u);

    g_arena.cb = cb;
    g_arena.cb_off = cb_off;
    g_arena.pt_va = pt_va;
    g_arena.pt_pa = pt_pa;
    g_arena.cursor = 0u;
    g_arena.ready = true;
    return SM8250_PCIE2_OK;
}

static int sdx55_dma_alloc(void *, size_t size, struct sdx55_dma_buf *out)
{
    if (!out || size == 0u || !g_arena.ready) return SDX55_ERR_PARAM;
    if (size > kBbChunkBytes) return SDX55_ERR_NOMEM;
    size_t off = (g_arena.cursor + 4095u) & ~static_cast<size_t>(4095u);
    if ((off / kBbChunkBytes) != ((off + size - 1u) / kBbChunkBytes)) {
        off = ((off / kBbChunkBytes) + 1u) * kBbChunkBytes;
    }
    const size_t arena_limit = (kBbArenaChunks * kBbChunkBytes) - 4096u;
    if (off + size > arena_limit) return SDX55_ERR_NOMEM;

    const uint32_t chunk = static_cast<uint32_t>(off / kBbChunkBytes);
    const size_t in_chunk = off % kBbChunkBytes;
    void *cpu = g_arena.chunk_va[chunk] + in_chunk;
    memset(cpu, 0, size);
    dma_cache_clean_inval(cpu, size);

    g_arena.cursor = off + size;
    out->cpu = cpu;
    out->iova = kBbIovaBase + static_cast<uint64_t>(off);
    out->size = size;
    out->handle = nullptr;
    out->map_handle = nullptr;
    return SDX55_OK;
}

static void sdx55_dma_sync(void *, void *addr, size_t len)
{
    if (addr && len > 0u) {
        dma_cache_clean_inval(addr, len);
    }
}

static void sdx55_dma_free(void *, struct sdx55_dma_buf *buf)
{
    if (!buf) return;
    memset(buf, 0, sizeof(*buf));
}

static void sdx55_delay_ms(void *, unsigned ms)
{
    IOSleep(ms);
}

static const char *sahara_filename_for_id(uint32_t image_id)
{
    for (size_t i = 0; i < sizeof(k_sahara_image_map) / sizeof(k_sahara_image_map[0]); ++i) {
        if (k_sahara_image_map[i].image_id == image_id) {
            return k_sahara_image_map[i].filename;
        }
    }
    return "unknown.mbn";
}

static int sahara_get_image_cb(void *, uint32_t image_id, const uint8_t **out_data, size_t *out_size)
{
    if (g_fw_provider) {
        return g_fw_provider(g_fw_provider_ctx, image_id, out_data, out_size);
    }
    IOLog("enuma baseband: Sahara requested image_id=0x%02x (%s) but no firmware provider registered\n",
          image_id, sahara_filename_for_id(image_id));
    return SDX55_ERR_IO;
}

static int run_bhi_and_sahara_if_needed(void)
{
    if (g_modem.exec_env == SDX55_MHI_EE_AMSS) {
        IOLog("enuma baseband: modem already in EE=AMSS, skipping BHI/Sahara\n");
        return SDX55_OK;
    }

    if (g_modem.exec_env == SDX55_MHI_EE_PBL && g_fw_provider) {
        const uint8_t *sbl_data = nullptr;
        size_t sbl_size = 0u;
        if (g_fw_provider(g_fw_provider_ctx, 0x15u, &sbl_data, &sbl_size) == SDX55_OK && sbl_data) {
            int rc = sdx55_bhi_load_image(&g_modem, sbl_data, sbl_size);
            if (rc != SDX55_OK) return rc;
        }
    }

    if (g_modem.exec_env == SDX55_MHI_EE_SBL) {
        int rc = sdx55_mhi_setup_sahara_rings(&g_modem);
        if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_modem, SDX55_MHI_CHAN_SAHARA_OUT);
        if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_modem, SDX55_MHI_CHAN_SAHARA_IN);
        if (rc != SDX55_OK) return rc;

        for (unsigned poll = 0u; poll < 500u && !g_modem.sahara.image_done; ++poll) {
            size_t rx_len = 0u;
            if (sdx55_mhi_poll_chan_rx(&g_modem, SDX55_MHI_CHAN_SAHARA_IN, 1u,
                                       g_sahara_rx, sizeof(g_sahara_rx), &rx_len) == SDX55_OK) {
                size_t tx_len = 0u;
                rc = sdx55_sahara_handle_rx(&g_modem, g_sahara_rx, rx_len,
                                            sahara_get_image_cb, nullptr,
                                            g_sahara_tx, sizeof(g_sahara_tx), &tx_len);
                if (rc != SDX55_OK) return rc;
                if (tx_len > 0u) {
                    rc = sdx55_mhi_send_chan(&g_modem, SDX55_MHI_CHAN_SAHARA_OUT, g_sahara_tx, tx_len);
                    if (rc != SDX55_OK) return rc;
                }
            } else {
                IOSleep(10u);
            }
        }
    }
    return SDX55_OK;
}

static void bb_qrtr_send(uint32_t local_port, uint32_t node, uint32_t port, const void *body, uint32_t size)
{
    if (enuma_baseband_diag[7] == 0u) return;
    uint8_t pkt[4096];
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode(pkt, sizeof(pkt), &pkt_len, SDX55_QRTR_TYPE_DATA,
                          ENUMA_BB_LOCAL_NODE, local_port, node, port, body, size) == SDX55_OK) {
        (void)sdx55_mhi_send_chan(&g_modem, SDX55_MHI_CHAN_IPCR_OUT, pkt, pkt_len);
    }
}

static void bb_qrtr_del_client(uint32_t local_port)
{
    if (enuma_baseband_diag[7] == 0u) return;
    uint8_t pkt[128];
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode_del_client(pkt, sizeof(pkt), &pkt_len, ENUMA_BB_LOCAL_NODE, local_port) == SDX55_OK) {
        (void)sdx55_mhi_send_chan(&g_modem, SDX55_MHI_CHAN_IPCR_OUT, pkt, pkt_len);
    }
}

static int on_qmap_ip_rx(void *, uint32_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len, uint32_t ip_version)
{
    g_modem.qmap_rx_packets++;
    if (g_data_rx_cb) {
        g_data_rx_cb(mux_id, ip_pkt, ip_len, ip_version);
    }
    return SDX55_OK;
}

static int init_ram_backed_rmtfs(void)
{
    // Allocate a 64 KiB DMA buffer inside CB7 Stage-1 IOVA arena for RMTFS RW_IOVEC transfers.
    // All partitions live strictly in volatile RAM — NEVER writes to UFS modemst1/2/fsg!
    int rc = sdx55_dma_alloc(nullptr, 65536u, &g_rmtfs_shared);
    if (rc != SDX55_OK) return rc;
    (void)sdx55_rmtfs_init(&g_rmtfs, static_cast<uint8_t *>(g_rmtfs_shared.cpu),
                           g_rmtfs_shared.iova, g_rmtfs_shared.size);
    (void)sdx55_rmtfs_attach_part(&g_rmtfs, SDX55_RMTFS_PART_FS1, g_rmtfs_fs1_ram, sizeof(g_rmtfs_fs1_ram),
                                  g_rmtfs_seed_ptr[SDX55_RMTFS_PART_FS1], g_rmtfs_seed_len[SDX55_RMTFS_PART_FS1], 0);
    (void)sdx55_rmtfs_attach_part(&g_rmtfs, SDX55_RMTFS_PART_FS2, g_rmtfs_fs2_ram, sizeof(g_rmtfs_fs2_ram),
                                  g_rmtfs_seed_ptr[SDX55_RMTFS_PART_FS2], g_rmtfs_seed_len[SDX55_RMTFS_PART_FS2], 0);
    (void)sdx55_rmtfs_attach_part(&g_rmtfs, SDX55_RMTFS_PART_FSG, g_rmtfs_fsg_ram, sizeof(g_rmtfs_fsg_ram),
                                  g_rmtfs_seed_ptr[SDX55_RMTFS_PART_FSG], g_rmtfs_seed_len[SDX55_RMTFS_PART_FSG], 1);
    (void)sdx55_rmtfs_attach_part(&g_rmtfs, SDX55_RMTFS_PART_FSC, g_rmtfs_fsc_ram, sizeof(g_rmtfs_fsc_ram),
                                  g_rmtfs_seed_ptr[SDX55_RMTFS_PART_FSC], g_rmtfs_seed_len[SDX55_RMTFS_PART_FSC], 0);
    return SDX55_OK;
}

static void announce_rmtfs_qrtr_server(void)
{
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE] = {};
    uint32_t ver_inst = SDX55_RMTFS_SERVICE_VERSION | (SDX55_RMTFS_SERVICE_INSTANCE << 8);
    auto wr32 = [](uint8_t *p, uint32_t v) {
        p[0] = static_cast<uint8_t>(v & 0xFFu);
        p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    wr32(ctrl + 0u, SDX55_QRTR_TYPE_NEW_SERVER);
    wr32(ctrl + 4u, SDX55_RMTFS_SERVICE_ID);
    wr32(ctrl + 8u, ver_inst);
    wr32(ctrl + 12u, ENUMA_BB_LOCAL_NODE);
    wr32(ctrl + 16u, SDX55_RMTFS_LOCAL_PORT);

    uint8_t pkt[96];
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode(pkt, sizeof(pkt), &pkt_len, SDX55_QRTR_TYPE_NEW_SERVER,
                          ENUMA_BB_LOCAL_NODE, SDX55_QRTR_PORT_CTRL,
                          0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                          ctrl, sizeof(ctrl)) == SDX55_OK) {
        (void)sdx55_mhi_send_chan(&g_modem, SDX55_MHI_CHAN_IPCR_OUT, pkt, pkt_len);
    }
}

static int start_data_and_ipcr_channels(void)
{
    int rc = sdx55_mhi_setup_ipcr_rings(&g_modem);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_modem, SDX55_MHI_CHAN_IPCR_OUT);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_modem, SDX55_MHI_CHAN_IPCR_IN);
    if (rc == SDX55_OK) rc = sdx55_mhi_setup_ip_hw0_rings(&g_modem);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_modem, SDX55_MHI_CHAN_IP_HW0_OUT);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_modem, SDX55_MHI_CHAN_IP_HW0_IN);

    uint8_t hello_pkt[64];
    size_t hello_len = 0u;
    if (rc == SDX55_OK) rc = sdx55_qrtr_encode_hello(hello_pkt, sizeof(hello_pkt), &hello_len, ENUMA_BB_LOCAL_NODE);
    if (rc == SDX55_OK) rc = sdx55_mhi_send_chan(&g_modem, SDX55_MHI_CHAN_IPCR_OUT, hello_pkt, hello_len);
    if (rc == SDX55_OK) {
        announce_rmtfs_qrtr_server();
    }
    return rc;
}

static void baseband_pump_once(void)
{
    size_t rx_len = 0u;
    while (sdx55_mhi_poll_chan_rx(&g_modem, SDX55_MHI_CHAN_IPCR_IN, 2u,
                                  g_rx_scratch, sizeof(g_rx_scratch), &rx_len) == SDX55_OK) {
        struct sdx55_qrtr_pkt qp = {};
        if (sdx55_qrtr_decode(g_rx_scratch, rx_len, &qp) == SDX55_OK) {
            if (qp.type == SDX55_QRTR_TYPE_HELLO) {
                uint8_t reply[64];
                size_t reply_len = 0u;
                if (sdx55_qrtr_encode_hello(reply, sizeof(reply), &reply_len, ENUMA_BB_LOCAL_NODE) == SDX55_OK) {
                    (void)sdx55_mhi_send_chan(&g_modem, SDX55_MHI_CHAN_IPCR_OUT, reply, reply_len);
                }
            } else if (qp.type == SDX55_QRTR_TYPE_RESUME_TX) {
                // Flow-control resume indication (QRTR_TYPE_RESUME_TX = 7); synchronous TX needs no action.
            } else if (qp.dst_port == SDX55_QRTR_PORT_CTRL) {
                uint32_t ev_type = 0u;
                struct sdx55_qrtr_server srv = {};
                if (sdx55_qrtr_ctrl_process(&g_modem, &qp, &ev_type, &srv) == SDX55_OK) {
                    if (ev_type == SDX55_QRTR_TYPE_NEW_SERVER) {
                        coachz_baseband_new_server(srv.service, srv.version_instance, srv.node, srv.port);
                    } else if (ev_type == SDX55_QRTR_TYPE_DEL_SERVER) {
                        coachz_baseband_del_server(srv.service, srv.node, srv.port);
                    }
                }
            } else if (qp.type == SDX55_QRTR_TYPE_DATA && qp.payload) {
                if (qp.dst_port == SDX55_RMTFS_LOCAL_PORT) {
                    size_t resp_len = 0u;
                    if (sdx55_rmtfs_handle_qmi(&g_rmtfs, qp.payload, qp.payload_len,
                                               g_rmtfs_resp, sizeof(g_rmtfs_resp), &resp_len) == 0 &&
                        resp_len > 0u) {
                        bb_qrtr_send(SDX55_RMTFS_LOCAL_PORT, qp.src_node, qp.src_port,
                                     g_rmtfs_resp, static_cast<uint32_t>(resp_len));
                    }
                } else {
                    (void)coachz_baseband_qrtr(qp.dst_port, qp.src_node, qp.src_port, qp.payload, qp.payload_len);
                }
            }
        }
    }

    while (sdx55_mhi_poll_chan_rx(&g_modem, SDX55_MHI_CHAN_IP_HW0_IN, 8u,
                                  g_rx_scratch, sizeof(g_rx_scratch), &rx_len) == SDX55_OK) {
        (void)sdx55_qmap_decode_iter(g_rx_scratch, rx_len, on_qmap_ip_rx, nullptr);
    }

    coachz_baseband_poll();
}

static void baseband_worker(void *, wait_result_t)
{
    enuma_baseband_diag[0] = 1u;
    g_win.parf_map       = map_phys_window(SM8250_PCIE2_PARF_PHYS, SM8250_PCIE2_PARF_SIZE, &g_win.parf);
    g_win.phy_map        = map_phys_window(SM8250_PCIE2_PHY_PHYS, SM8250_PCIE2_PHY_SIZE, &g_win.phy);
    g_win.dm_core_map    = map_phys_window(SM8250_PCIE2_DM_CORE_PHYS, SM8250_PCIE2_DM_CORE_SIZE, &g_win.dm_core);
    g_win.elbi_map       = map_phys_window(SM8250_PCIE2_ELBI_PHYS, SM8250_PCIE2_ELBI_SIZE, &g_win.elbi);
    g_win.iatu_map       = map_phys_window(SM8250_PCIE2_IATU_PHYS, SM8250_PCIE2_IATU_SIZE, &g_win.iatu);
    g_win.conf_map       = map_phys_window(SM8250_PCIE2_CONF_PHYS, SM8250_PCIE2_CONF_SIZE, &g_win.conf);
    g_win.mem_map        = map_phys_window(SM8250_PCIE2_MEM_PHYS, ENUMA_BB_BAR0_MAP_SIZE, &g_win.mem);
    g_win.gcc_map        = map_phys_window(SM8250_GCC_PHYS, SM8250_GCC_SIZE, &g_win.gcc);
    g_win.smmu_map       = map_phys_window(SM8250_APPS_SMMU_PHYS, ENUMA_BB_SMMU_MAP_SIZE, &g_win.smmu);
    g_win.tlmm_west_map  = map_phys_window(SM8250_TLMM_WEST_PHYS, SM8250_TLMM_TILE_SIZE, &g_win.tlmm_west);
    g_win.tlmm_south_map = map_phys_window(SM8250_TLMM_SOUTH_PHYS, SM8250_TLMM_TILE_SIZE, &g_win.tlmm_south);
    g_win.tlmm_north_map = map_phys_window(SM8250_TLMM_NORTH_PHYS, SM8250_TLMM_TILE_SIZE, &g_win.tlmm_north);
    g_win.rsc_map        = map_phys_window(SM8250_APPS_RSC_DRV2_PHYS, SM8250_APPS_RSC_DRV2_SIZE, &g_win.rsc);
    volatile uint32_t *cmd_db_ptr = nullptr;
    g_win.cmd_db_map     = map_phys_window(SM8250_CMD_DB_PHYS, SM8250_CMD_DB_SIZE, &cmd_db_ptr);
    g_win.cmd_db         = reinterpret_cast<const uint8_t *>(cmd_db_ptr);

    if (!g_win.parf || !g_win.phy || !g_win.dm_core || !g_win.elbi || !g_win.iatu ||
        !g_win.conf || !g_win.mem || !g_win.gcc || !g_win.smmu ||
        !g_win.tlmm_west || !g_win.tlmm_north || !g_win.tlmm_south) {
        enuma_baseband_diag[1] = static_cast<uint32_t>(SM8250_PCIE2_ERR_IO);
        IOLog("enuma baseband: MMIO map failed\n");
        unmap_all_windows();
        return;
    }

    static const struct sm8250_pcie2_ops pcie2_ops = {
        nullptr, pcie2_mmio_rd32, pcie2_mmio_wr32,
        pcie2_gpio_set, pcie2_gpio_get, pcie2_clock_enable, pcie2_regulator_enable, pcie2_delay_us,
    };

    enuma_baseband_diag[0] = 2u;
    g_pcie2.ops = &pcie2_ops;
    int rc = sm8250_pcie2_smmu_attach_rc_and_ep(&g_pcie2, SM8250_PCIE2_SMMU_SID_RC,
                                                SM8250_PCIE2_SMMU_SID_EP,
                                                SM8250_PCIE2_SMMU_CB_DEFAULT, 0);
    if (rc == SM8250_PCIE2_OK) {
        rc = bb_smmu_cb7_init(g_pcie2.smmu_cb_idx ? g_pcie2.smmu_cb_idx : SM8250_PCIE2_SMMU_CB_DEFAULT);
    }
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma baseband: SMMU CB7 Stage-1 attach failed rc=%d\n", rc);
        return;
    }

    // Power-on order: configure mdm0 & WAKE# GPIOs -> confirm MDM2AP_STATUS -> PCIe2 regulators/clocks/PHY/link.
    enuma_baseband_diag[0] = 3u;
    (void)sm8250_pcie2_tlmm_config_gpio(&g_pcie2, tlmm_tile_for_pin(SM8250_MDM_GPIO_MDM2AP_ERRFATAL),
                                        SM8250_MDM_GPIO_MDM2AP_ERRFATAL, 0u, SM8250_TLMM_CFG_PULL_NONE, 0, 0);
    (void)sm8250_pcie2_tlmm_config_gpio(&g_pcie2, tlmm_tile_for_pin(SM8250_MDM_GPIO_MDM2AP_STATUS),
                                        SM8250_MDM_GPIO_MDM2AP_STATUS, 0u, SM8250_TLMM_CFG_PULL_NONE, 0, 0);
    (void)sm8250_pcie2_tlmm_config_gpio(&g_pcie2, tlmm_tile_for_pin(SM8250_PCIE2_GPIO_WAKE),
                                        SM8250_PCIE2_GPIO_WAKE, 0u, SM8250_TLMM_CFG_PULL_UP, 0, 0);
    rc = sm8250_pcie2_mdm_power_on(&g_pcie2, 3000u);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma baseband: mdm0 GPIO handshake failed rc=%d\n", rc);
        return;
    }

    enuma_baseband_diag[0] = 4u;
    rc = sm8250_pcie2_init(&g_pcie2, &pcie2_ops);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma baseband: sm8250_pcie2_init failed rc=%d\n", rc);
        return;
    }

    enuma_baseband_diag[0] = 5u;
    rc = sm8250_pcie2_enumerate_ep(&g_pcie2, SDX55_DEFAULT_BDF,
                                   SDX55_PCI_VENDOR_ID, SDX55_PCI_DEVICE_ID);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[2] = g_pcie2.ep_vendor_device;
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma baseband: EP enumerate failed rc=%d id=0x%08x\n", rc, g_pcie2.ep_vendor_device);
        return;
    }

    enuma_baseband_diag[0] = 6u;
    rc = sm8250_pcie2_enable_ep_bar0_and_msi(&g_pcie2, SDX55_DEFAULT_BDF,
                                             SM8250_PCIE2_MEM_PHYS,
                                             kBbMsiSinkIova,
                                             SM8250_PCIE2_MSI_SPI_BASE);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[3] = g_pcie2.ep_bar0_size;
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma baseband: BAR0/MSI config failed rc=%d\n", rc);
        return;
    }

    static const struct sdx55_bus_ops bus_ops = {
        nullptr, sdx55_bar0_rd32, sdx55_bar0_wr32, sdx55_dma_alloc, sdx55_dma_free, sdx55_delay_ms, sdx55_dma_sync,
    };

    (void)init_ram_backed_rmtfs();

    enuma_baseband_diag[0] = 7u;
    rc = sdx55_mhi_init(&g_modem, &bus_ops, SDX55_DEFAULT_MHI_BASE);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[4] = g_modem.mhi_ver;
    enuma_baseband_diag[5] = static_cast<uint32_t>(g_modem.exec_env);
    if (rc != SDX55_OK) {
        IOLog("enuma baseband: sdx55_mhi_init failed rc=%d\n", rc);
        return;
    }

    enuma_baseband_diag[0] = 8u;
    rc = sdx55_mhi_power_up(&g_modem);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[6] = static_cast<uint32_t>(g_modem.mhi_state);
    if (rc != SDX55_OK) {
        IOLog("enuma baseband: sdx55_mhi_power_up failed rc=%d\n", rc);
        return;
    }

    enuma_baseband_diag[0] = 9u;
    rc = run_bhi_and_sahara_if_needed();
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    if (rc != SDX55_OK) {
        IOLog("enuma baseband: BHI/Sahara failed rc=%d\n", rc);
        return;
    }

    enuma_baseband_diag[0] = 10u;
    rc = start_data_and_ipcr_channels();
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    if (rc != SDX55_OK) {
        IOLog("enuma baseband: MHI IPCR/IP_HW0 setup failed rc=%d\n", rc);
        return;
    }

    coachz_baseband_configure(bb_qrtr_send, bb_qrtr_del_client);
    enuma_baseband_diag[7] = 1u;
    IOLog("enuma baseband: SDX55M M0/IPCR/IP_HW0 ready (ver=0x%08x ee=%u)\n",
          g_modem.mhi_ver, static_cast<unsigned>(g_modem.exec_env));

    unsigned sec = 0u;
    unsigned ticks = 0u;
    while (!sm8250_pcie2_mdm_is_errfatal(&g_pcie2)) {
        if (sdx55_mhi_is_syserr(&g_modem)) {
            IOLog("enuma baseband: MHI SYS_ERR detected, attempting recovery\n");
            enuma_baseband_diag[7] = 0u;
            if (sdx55_mhi_power_up(&g_modem) == SDX55_OK &&
                start_data_and_ipcr_channels() == SDX55_OK) {
                enuma_baseband_diag[7] = 1u;
            } else {
                break;
            }
        }
        baseband_pump_once();
        IOSleep(10u);
        if (++ticks >= 100u) {
            ticks = 0u;
            coachz_baseband_report(++sec);
        }
    }
    IOLog("enuma baseband: modem stopped (errfatal=%d)\n",
          sm8250_pcie2_mdm_is_errfatal(&g_pcie2));
    enuma_baseband_diag[7] = 0u;
}

}  // namespace

extern "C" int coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t length)
{
    if (enuma_baseband_diag[7] == 0u) return 50; // ENETDOWN
    if (!ip || length == 0u) return 22;          // EINVAL
    size_t frame_len = 0u;
    int rc = sdx55_qmap_encode(g_tx_scratch, sizeof(g_tx_scratch), &frame_len, mux, ip, length);
    if (rc != SDX55_OK) {
        return (rc == SDX55_ERR_NOMEM) ? 40 : 22; // EMSGSIZE (40) / EINVAL (22)
    }
    rc = sdx55_mhi_send_chan(&g_modem, SDX55_MHI_CHAN_IP_HW0_OUT, g_tx_scratch, frame_len);
    if (rc != SDX55_OK) {
        if (rc == SDX55_ERR_NOMEM) return 16; // EBUSY
        if (rc == SDX55_ERR_STATE) return 50; // ENETDOWN
        return 5;                             // EIO
    }
    g_modem.qmap_tx_packets++;
    return 0;
}

extern "C" void coachz_modem_data_receiver(void (*receiver)(uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t ip_version))
{
    g_data_rx_cb = receiver;
}

extern "C" void enuma_baseband_set_firmware_provider(sdx55_sahara_image_fn provider, void *ctx)
{
    g_fw_provider = provider;
    g_fw_provider_ctx = ctx;
}

extern "C" int enuma_baseband_seed_rmtfs(enum sdx55_rmtfs_part_id id, const uint8_t *data, size_t size)
{
    if (static_cast<unsigned>(id) >= static_cast<unsigned>(SDX55_RMTFS_PART_COUNT)) return -1;
    g_rmtfs_seed_ptr[id] = data;
    g_rmtfs_seed_len[id] = size;
    return 0;
}

extern "C" void enuma_baseband_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;
    thread_t thread = nullptr;
    if (kernel_thread_start(baseband_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    }
}

extern "C" int enuma_baseband_is_ready(void)
{
    return (enuma_baseband_diag[7] != 0u) ? 1 : 0;
}
