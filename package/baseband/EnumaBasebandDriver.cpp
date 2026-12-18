// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real SDX55M 5G/4G PCIe2 Baseband driver entry for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Connects SM8250 PCIe2 (cmd-db/RSC/GCC/TLMM/QMP-PHY/SMMU CB7/RC) + Sdx55Mhi + RAM-backed Sdx55Rmtfs
// to XNU IOKit & QcomBaseband (coachz_baseband.cpp).
// HARD SAFETY INVARIANT: NEVER writes to real UFS modemst1/modemst2/fsg/fsc partitions!
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "Sm8250Pcie2Modem.h"
#include "Sdx55Mhi.h"
#include "Sdx55Rmtfs.h"
#include "../AppsSmmuLock.h"
#include "QcomBaseband.h"
}

#define ENUMA_BB_BAR0_MAP_SIZE   0x00100000ULL
#define ENUMA_BB_QRTR_LOCAL_NODE 1u
#define ENUMA_BB_RMTFS_PART_SZ   0x10000u  // 64 KiB volatile RAM backing per EFS partition (ZERO UFS access)
#define ENUMA_BB_RMTFS_SHARED_SZ 0x10000u  // 64 KiB shared DMA buffer for QMI RMTFS RW_IOVEC

extern "C" {
// [0]=stage (1=mmio,2=smmu,3=pcie2_init,4=ep_enum,5=bar0_msi,6=mhi_init,7=mhi_m0_rmtfs,8=ipcr_qrtr)
// [1]=last_rc, [2]=ep_vid_did, [3]=bar0_size,
// [4]=mhi_ver, [5]=exec_env, [6]=mhi_state, [7]=qrtr_ready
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

static Pcie2MmioWindows g_win = {};
static struct sm8250_pcie2_modem g_pcie = {};
static struct sdx55_mhi_modem g_mhi = {};
static struct sdx55_rmtfs g_rmtfs = {};
static struct sdx55_dma_buf g_rmtfs_shared = {};
static uint8_t *g_rmtfs_ram_parts[SDX55_RMTFS_PART_COUNT] = {};
static uint8_t g_bb_rx_buf[4096] = {};
static uint8_t g_bb_tx_buf[4096] = {};
static uint8_t g_rmtfs_resp_buf[1024] = {};
static void (*g_modem_data_rx)(uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t ip_version) = nullptr;

static IOMemoryMap *map_phys_window(uint64_t phys, uint64_t size, volatile uint32_t **out_ptr)
{
    const uint64_t page_off = phys & 0x3FFFULL;
    const uint64_t aligned_phys = phys & ~0x3FFFULL;
    const uint64_t aligned_size = (size + page_off + 0x3FFFULL) & ~0x3FFFULL;
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(aligned_phys), static_cast<IOByteCount>(aligned_size), kIODirectionInOut);
    if (!desc) return nullptr;
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    desc->release();
    if (!map) return nullptr;
    *out_ptr = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + page_off);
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

static int pcie2_gpio_set(void *, unsigned gpio, int level)
{
    enum sm8250_pcie2_space tile = sm8250_pcie2_tlmm_find_tile(&g_pcie, gpio);
    if (gpio == SM8250_PCIE2_GPIO_CLKREQ) {
        return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, tile, gpio, 1u /* pci_e2 */,
                                                 SM8250_TLMM_CFG_PULL_UP, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
    }
    if (gpio == SM8250_PCIE2_GPIO_WAKE) {
        return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, tile, gpio, 0u,
                                                 SM8250_TLMM_CFG_PULL_UP, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
    }
    if (gpio == SM8250_MDM_GPIO_AP2MDM_STATUS || gpio == SM8250_MDM_GPIO_AP2MDM_ERRFATAL) {
        // fdt-live.dts ap2mdm_active: drive-strength = <0x10> (16mA), bias-disable.
        return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, tile, gpio, 0u,
                                                 SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_16MA, 1, level);
    }
    return sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, tile, gpio, 0u,
                                             SM8250_TLMM_CFG_PULL_DOWN, SM8250_TLMM_CFG_DRV_2MA, 1, level);
}

static int pcie2_gpio_get(void *, unsigned gpio)
{
    enum sm8250_pcie2_space tile = sm8250_pcie2_tlmm_find_tile(&g_pcie, gpio);
    int level = 0;
    if (sm8250_pcie2_tlmm_get_gpio(&g_pcie, tile, gpio, &level) != SM8250_PCIE2_OK) {
        return 0;
    }
    return level;
}

static int pcie2_clock_enable(void *, int enable)
{
    return sm8250_pcie2_gcc_power_and_clocks(&g_pcie, enable);
}

static int pcie2_regulator_enable(void *, int enable)
{
    if (!g_win.cmd_db || !g_win.rsc) return 0;
    return sm8250_pcie2_power_rails_enable(&g_pcie, g_win.cmd_db, SM8250_CMD_DB_SIZE, enable);
}

static void pcie2_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static uint32_t bb_bar0_rd32(void *, uint32_t off)
{
    if (!g_win.mem || off >= ENUMA_BB_BAR0_MAP_SIZE) return 0xFFFFFFFFu;
    return g_win.mem[off / 4u];
}

static void bb_bar0_wr32(void *, uint32_t off, uint32_t val)
{
    if (!g_win.mem || off >= ENUMA_BB_BAR0_MAP_SIZE) return;
    __asm__ volatile("dsb sy" ::: "memory");
    g_win.mem[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void dma_cache_clean_inval(void *addr, size_t size)
{
    if (!addr || size == 0u) return;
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

static void bb_dma_sync(void *, void *addr, size_t len)
{
    dma_cache_clean_inval(addr, len);
}

// 16 MiB Stage-1 IOVA arena (0xB0000000..0xB0FFFFFF) on apps-smmu CB7 (SID 0x1D00/0x1D01).
// Matches EnumaWifiDriver.cpp CB6 coherent WB-WA Stage-1 setup with distinct ASID 0xFA.
// 16 x 1 MiB chunks so sbl1.mbn (548,056 B) fits in a single contiguous VA+IOVA chunk.
static constexpr uint64_t kBbIovaBase    = 0xB0000000ULL;
static constexpr uint32_t kBbArenaChunks = 16u;        // 16 x 1 MiB = 16 MiB
static constexpr size_t   kBbChunkBytes  = 0x100000u;  // 1 MiB
static constexpr uint32_t kBbL3Pages     = (kBbArenaChunks * kBbChunkBytes) / 0x200000u; // 8 L3 pages (2 MiB each)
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
    if (cb_off + pg > 0x00100000u) return SM8250_PCIE2_ERR_IO;

    const uint32_t cba2r = g_win.smmu[(gr1_base + 0x800u + cb * 4u) / 4u];
    if ((cba2r & 1u) == 0u) {
        return SM8250_PCIE2_ERR_NODEV; // CBA2R.VA64 == 0 (needs UEFI GR1 VA64 init)
    }

    // Allocate contiguous 4 KiB page-table pages: 1 L1 + 1 L2 + kBbL3Pages L3 (covers 0xB0000000..0xB0FFFFFF = 16 MiB).
    constexpr size_t kPtPages = 2u + kBbL3Pages;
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
    // AF, Inner Shareable, nG, AP=EL0/EL1 RW, UXN/PXN, Page, AttrIndx=0 (MAIR0[0]=0xFF WB coherent)
    constexpr uint64_t kDescLeaf  = 0x0060000000000F43ULL;
    constexpr uint64_t kPaMask    = 0x0000FFFFFFFFF000ULL;

    uint64_t *l1 = pt_va;
    uint64_t *l2 = pt_va + 512u;
    l1[(kBbIovaBase >> 30) & 3u] = ((pt_pa + 4096ULL) & kPaMask) | kDescTable;
    for (uint32_t i = 0u; i < kBbL3Pages; ++i) {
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
        // Match SMMU CB7 kDescLeaf (MAIR0[0]=0xFF WB-WA Inner Shareable) + PARF_NO_SNOOP_OVERRIDE=snoop.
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

    // Program CB registers ONLY (never touch GR0 from EL1).
    auto cb_wr32 = [&](uint32_t off, uint32_t v) { g_win.smmu[(cb_off + off) / 4u] = v; };
    auto cb_rd32 = [&](uint32_t off) -> uint32_t { return g_win.smmu[(cb_off + off) / 4u]; };
    const uint32_t oas = (idr2 >> 4) & 0x7u;
    const uint32_t tcr2 = (7u << 15) | (1u << 4) | (oas & 0x7u);
    const uint32_t tcr  = (2u << 30) | 0x2000u | 32u | (1u << 23);
    const uint64_t asid_hi = 0xFAULL << 48; // private ASID distinct from CB4 & CB6 (0xFB)
    cb_wr32(0x10u, tcr2);
    cb_wr32(0x30u, tcr);
    cb_wr32(0x20u, static_cast<uint32_t>((pt_pa & kPaMask) & 0xFFFFFFFFULL));
    cb_wr32(0x24u, static_cast<uint32_t>(((pt_pa & kPaMask) | asid_hi) >> 32));
    cb_wr32(0x28u, 0u);
    cb_wr32(0x2Cu, static_cast<uint32_t>(asid_hi >> 32));
    cb_wr32(0x38u, 0x000044FFu); // MAIR0: attr0=WB (0xFF coherent), attr1=NC (0x44)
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

static int bb_dma_alloc(void *, size_t size, struct sdx55_dma_buf *out)
{
    if (!out || size == 0u || !g_arena.ready) return SDX55_ERR_PARAM;
    if (size > kBbChunkBytes) return SDX55_ERR_NOMEM; // hard guard: single contiguous VA+IOVA chunk only
    const size_t align = 4096u;
    size_t off = (g_arena.cursor + align - 1u) & ~(align - 1u);
    if ((off / kBbChunkBytes) != ((off + size - 1u) / kBbChunkBytes)) {
        off = ((off / kBbChunkBytes) + 1u) * kBbChunkBytes;
    }
    const size_t arena_limit = (kBbArenaChunks * kBbChunkBytes) - 4096u; // reserve last page for MSI sink
    if (off + size > arena_limit) return SDX55_ERR_NOMEM;

    const uint32_t chunk = static_cast<uint32_t>(off / kBbChunkBytes);
    const size_t in_chunk = off % kBbChunkBytes;
    uint8_t *va = g_arena.chunk_va[chunk] + in_chunk;
    memset(va, 0, size);
    dma_cache_clean_inval(va, size);

    g_arena.cursor = off + size;
    out->cpu = va;
    out->iova = kBbIovaBase + static_cast<uint64_t>(off);
    out->size = size;
    out->handle = nullptr;
    out->map_handle = nullptr;
    return SDX55_OK;
}

static void bb_dma_free(void *, struct sdx55_dma_buf *buf)
{
    if (!buf) return;
    if (buf->map_handle) {
        static_cast<IOMemoryMap *>(buf->map_handle)->release();
    }
    if (buf->handle) {
        IOBufferMemoryDescriptor *bmd = static_cast<IOBufferMemoryDescriptor *>(buf->handle);
        bmd->complete();
        bmd->release();
    }
    memset(buf, 0, sizeof(*buf));
}

static void bb_delay_ms(void *, unsigned ms)
{
    IOSleep(ms);
}

// Read-only Data-Volume VFS firmware loader for SDX55M (/private/var/ngpu/firmware/sdx55m/).
// Matches EnumaAudioDriver.cpp:252-305 (vnode_lookup + vn_rdwr(UIO_READ) + vnode_put, strictly read-only).
static constexpr size_t kBbVfsChunkBytes   = 65536u;
static constexpr size_t kBbSaharaScratchSz = 65536u;

static int bb_vfs_load_small_file(const char *path, uint8_t **out_buf, size_t *out_len, size_t max_bytes)
{
    if (!path || !out_buf || !out_len || max_bytes == 0u) return SDX55_ERR_PARAM;
    *out_buf = nullptr;
    *out_len = 0u;

    vfs_context_t ctx = vfs_context_current();
    if (!ctx) return SDX55_ERR_STATE;

    vnode_t vp = NULLVP;
    errno_t err = vnode_lookup(path, 0, &vp, ctx);
    if (err != 0 || vp == NULLVP) return SDX55_ERR_IO;

    if (vnode_vtype(vp) != VREG) {
        (void)vnode_put(vp);
        return SDX55_ERR_IO;
    }

    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    err = vnode_getattr(vp, &va, ctx);
    if (err != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size) ||
        va.va_data_size < 4096u || va.va_data_size > max_bytes) {
        (void)vnode_put(vp);
        return SDX55_ERR_IO;
    }

    const size_t file_size = static_cast<size_t>(va.va_data_size);
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(file_size));
    if (!buf) {
        (void)vnode_put(vp);
        return SDX55_ERR_NOMEM;
    }

    size_t offset = 0u;
    bool read_ok = true;
    kauth_cred_t cred = vfs_context_ucred(ctx);
    proc_t proc = vfs_context_proc(ctx);
    while (offset < file_size) {
        size_t rem = file_size - offset;
        int chunk = static_cast<int>(rem > kBbVfsChunkBytes ? kBbVfsChunkBytes : rem);
        int resid = 0;
        int rerr = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(buf + offset),
                           chunk, static_cast<off_t>(offset), UIO_SYSSPACE,
                           IO_NOAUTH, cred, &resid, proc);
        if (rerr != 0 || resid < 0 || resid >= chunk) {
            read_ok = false;
            break;
        }
        offset += static_cast<size_t>(chunk - resid);
    }

    (void)vnode_put(vp);

    if (!read_ok || offset != file_size ||
        buf[0] != 0x7Fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') {
        IOFreeData(buf, file_size);
        return SDX55_ERR_IO;
    }

    *out_buf = buf;
    *out_len = file_size;
    return SDX55_OK;
}

static const char *bb_sahara_image_path(uint32_t image_id)
{
    switch (image_id) {
    case 16u: return "/private/var/ngpu/firmware/sdx55m/efs1.bin";
    case 17u: return "/private/var/ngpu/firmware/sdx55m/efs2.bin";
    case 20u: return "/private/var/ngpu/firmware/sdx55m/efs3.bin";
    case 21u: return "/private/var/ngpu/firmware/sdx55m/sbl1.mbn";
    case 23u: return "/private/var/ngpu/firmware/sdx55m/aop.mbn";
    case 25u: return "/private/var/ngpu/firmware/sdx55m/tz.mbn";
    case 28u: return "/private/var/ngpu/firmware/sdx55m/dsp1.mbn";
    case 29u: return "/private/var/ngpu/firmware/sdx55m/acdb.mbn";
    case 30u: return "/private/var/ngpu/firmware/sdx55m/mba.mbn";
    case 31u: return "/private/var/ngpu/firmware/sdx55m/qdsp6sw.mbn";
    case 32u: return "/private/var/ngpu/firmware/sdx55m/apps.mbn";
    case 33u: return "/private/var/ngpu/firmware/sdx55m/hyp.mbn";
    case 34u: return "/private/var/ngpu/firmware/sdx55m/devcfg.mbn";
    case 35u: return "/private/var/ngpu/firmware/sdx55m/xbl_cfg.elf";
    case 36u: return "/private/var/ngpu/firmware/sdx55m/sec.elf";
    case 37u: return "/private/var/ngpu/firmware/sdx55m/modemr.jsn";
    default:  return nullptr;
    }
}

struct BbSaharaVfsCtx {
    vnode_t vp;
    uint32_t image_id;
    uint64_t file_size;
    bool open;
};

static void bb_sahara_vfs_close(BbSaharaVfsCtx *vctx)
{
    if (vctx && vctx->open && vctx->vp != NULLVP) {
        (void)vnode_put(vctx->vp);
    }
    if (vctx) {
        vctx->vp = NULLVP;
        vctx->image_id = 0u;
        vctx->file_size = 0u;
        vctx->open = false;
    }
}

static int bb_sahara_vfs_read(void *ctx, uint32_t image_id, uint64_t offset, void *buf, size_t len)
{
    auto *vctx = static_cast<BbSaharaVfsCtx *>(ctx);
    if (!vctx || !buf || len == 0u) return SDX55_ERR_PARAM;

    vfs_context_t vfs = vfs_context_current();
    if (!vfs) return SDX55_ERR_STATE;

    if (!vctx->open || vctx->image_id != image_id) {
        bb_sahara_vfs_close(vctx);
        const char *path = bb_sahara_image_path(image_id);
        if (!path) {
            IOLog("enuma bb: sahara unmapped image_id=%u\n", image_id);
            return SDX55_ERR_IO;
        }
        vnode_t vp = NULLVP;
        errno_t err = vnode_lookup(path, 0, &vp, vfs);
        if (err != 0 || vp == NULLVP) {
            IOLog("enuma bb: sahara missing image_id=%u path=%s err=%d\n", image_id, path, err);
            return SDX55_ERR_IO;
        }
        if (vnode_vtype(vp) != VREG) {
            (void)vnode_put(vp);
            return SDX55_ERR_IO;
        }
        struct vnode_attr va;
        VATTR_INIT(&va);
        VATTR_WANTED(&va, va_data_size);
        err = vnode_getattr(vp, &va, vfs);
        if (err != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size)) {
            (void)vnode_put(vp);
            return SDX55_ERR_IO;
        }
        vctx->vp = vp;
        vctx->image_id = image_id;
        vctx->file_size = va.va_data_size;
        vctx->open = true;
        IOLog("enuma bb: sahara streaming image_id=%u path=%s size=%llu\n",
              image_id, path, static_cast<unsigned long long>(vctx->file_size));
    }

    if (offset > vctx->file_size || static_cast<uint64_t>(len) > vctx->file_size - offset) {
        return SDX55_ERR_PROTO;
    }

    size_t done = 0u;
    kauth_cred_t cred = vfs_context_ucred(vfs);
    proc_t proc = vfs_context_proc(vfs);
    uint8_t *dst = static_cast<uint8_t *>(buf);
    while (done < len) {
        size_t rem = len - done;
        int chunk = static_cast<int>(rem > kBbVfsChunkBytes ? kBbVfsChunkBytes : rem);
        int resid = 0;
        int rerr = vn_rdwr(UIO_READ, vctx->vp, reinterpret_cast<caddr_t>(dst + done),
                           chunk, static_cast<off_t>(offset + done), UIO_SYSSPACE,
                           IO_NOAUTH, cred, &resid, proc);
        if (rerr != 0 || resid < 0 || resid >= chunk) {
            return SDX55_ERR_IO;
        }
        done += static_cast<size_t>(chunk - resid);
    }
    return SDX55_OK;
}

static int bb_sahara_mhi_send(void *, const void *buf, size_t len)
{
    for (unsigned retry = 0u; retry < 2000u; ++retry) {
        int rc = sdx55_mhi_send_chan(&g_mhi, SDX55_MHI_CHAN_SAHARA_OUT, buf, len);
        if (rc != SDX55_ERR_NOMEM) return rc;
        IOSleep(1u);
    }
    return SDX55_ERR_TIMEOUT;
}

static int bb_run_sahara_session(void)
{
    int rc = sdx55_mhi_setup_sahara_rings(&g_mhi);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_mhi, SDX55_MHI_CHAN_SAHARA_OUT);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_mhi, SDX55_MHI_CHAN_SAHARA_IN);
    if (rc != SDX55_OK) {
        IOLog("enuma bb: Sahara channel start failed rc=%d ch=%u cc=0x%02x\n",
              rc, g_mhi.last_cmd_chan, g_mhi.last_cmd_cc);
        return rc;
    }

    uint8_t *scratch = static_cast<uint8_t *>(IOMallocData(kBbSaharaScratchSz));
    if (!scratch) return SDX55_ERR_NOMEM;

    BbSaharaVfsCtx vctx = { NULLVP, 0u, 0u, false };
    unsigned idle_ticks = 0u;
    int sahara_rc = SDX55_ERR_TIMEOUT;
    while (idle_ticks < 6000u) { // up to 60s idle timeout
        size_t rx_len = 0u;
        int rx_rc = sdx55_mhi_poll_chan_rx(&g_mhi, SDX55_MHI_CHAN_SAHARA_IN, 1u,
                                           g_bb_rx_buf, sizeof(g_bb_rx_buf), &rx_len);
        if (rx_rc == SDX55_OK && rx_len > 0u) {
            idle_ticks = 0u;
            int hrc = sdx55_sahara_handle_rx_stream(&g_mhi, g_bb_rx_buf, rx_len,
                                                    bb_sahara_vfs_read, &vctx,
                                                    bb_sahara_mhi_send, nullptr,
                                                    scratch, kBbSaharaScratchSz);
            if (hrc != SDX55_OK) {
                sahara_rc = hrc;
                break;
            }
            if (g_mhi.sahara.image_done) {
                sahara_rc = SDX55_OK;
                break;
            }
        } else {
            idle_ticks++;
            IOSleep(10u);
        }
    }

    bb_sahara_vfs_close(&vctx);
    IOFreeData(scratch, kBbSaharaScratchSz);

    IOLog("enuma bb: Sahara session rc=%d imgs=%u req_ids=%u bytes=%llu\n",
          sahara_rc, g_mhi.sahara.images_completed, g_mhi.sahara.req_image_count,
          static_cast<unsigned long long>(g_mhi.sahara.bytes_sent));
    return sahara_rc;
}

static int bb_init_ram_rmtfs(void)
{
    // HARD SAFETY INVARIANT: strictly RAM-backed / read-only, ZERO UFS writes to modemst1/2/fsg/fsc!
    int rc = bb_dma_alloc(nullptr, ENUMA_BB_RMTFS_SHARED_SZ, &g_rmtfs_shared);
    if (rc != SDX55_OK) return rc;
    rc = sdx55_rmtfs_init(&g_rmtfs, static_cast<uint8_t *>(g_rmtfs_shared.cpu),
                          g_rmtfs_shared.iova, g_rmtfs_shared.size);
    if (rc != 0) return SDX55_ERR_IO;

    for (unsigned i = 0u; i < SDX55_RMTFS_PART_COUNT; ++i) {
        g_rmtfs_ram_parts[i] = static_cast<uint8_t *>(IOMallocData(ENUMA_BB_RMTFS_PART_SZ));
        if (!g_rmtfs_ram_parts[i]) return SDX55_ERR_NOMEM;
        memset(g_rmtfs_ram_parts[i], 0, ENUMA_BB_RMTFS_PART_SZ);
        const int ro = (i == SDX55_RMTFS_PART_FSG) ? 1 : 0;
        rc = sdx55_rmtfs_attach_part(&g_rmtfs, static_cast<enum sdx55_rmtfs_part_id>(i),
                                     g_rmtfs_ram_parts[i], ENUMA_BB_RMTFS_PART_SZ,
                                     nullptr, 0u, ro);
        if (rc != 0) return SDX55_ERR_IO;
    }
    return SDX55_OK;
}

static void bb_qrtr_send(uint32_t local_port, uint32_t node, uint32_t port,
                         const void *message, uint32_t length)
{
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode(g_bb_tx_buf, sizeof(g_bb_tx_buf), &pkt_len,
                          SDX55_QRTR_TYPE_DATA,
                          ENUMA_BB_QRTR_LOCAL_NODE, local_port,
                          node, port, message, length) == SDX55_OK) {
        (void)sdx55_mhi_send_chan(&g_mhi, SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, pkt_len);
    }
}

static void bb_qrtr_del_client(uint32_t local_port)
{
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode_del_client(g_bb_tx_buf, sizeof(g_bb_tx_buf), &pkt_len,
                                     ENUMA_BB_QRTR_LOCAL_NODE, local_port) == SDX55_OK) {
        (void)sdx55_mhi_send_chan(&g_mhi, SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, pkt_len);
    }
}

static void bb_qrtr_announce_rmtfs(void)
{
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    const uint32_t cmd = SDX55_QRTR_TYPE_NEW_SERVER;
    const uint32_t svc = SDX55_RMTFS_SERVICE_ID;
    const uint32_t vi  = (SDX55_RMTFS_SERVICE_INSTANCE << 8) | SDX55_RMTFS_SERVICE_VERSION;
    const uint32_t nd  = ENUMA_BB_QRTR_LOCAL_NODE;
    const uint32_t pt  = SDX55_RMTFS_LOCAL_PORT;
    memcpy(ctrl + 0u,  &cmd, 4u);
    memcpy(ctrl + 4u,  &svc, 4u);
    memcpy(ctrl + 8u,  &vi,  4u);
    memcpy(ctrl + 12u, &nd,  4u);
    memcpy(ctrl + 16u, &pt,  4u);
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode(g_bb_tx_buf, sizeof(g_bb_tx_buf), &pkt_len,
                          SDX55_QRTR_TYPE_NEW_SERVER,
                          ENUMA_BB_QRTR_LOCAL_NODE, SDX55_QRTR_PORT_CTRL,
                          0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                          ctrl, SDX55_QRTR_CTRL_PKT_SIZE) == SDX55_OK) {
        (void)sdx55_mhi_send_chan(&g_mhi, SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, pkt_len);
    }
}

static void baseband_worker(void *, wait_result_t)
{
    // Stage 3 (post-lockscreen): defer SDX55M baseband bringup until flips >= 15 (fallback 180s).
    if (&enuma_wait_lockscreen_flips) {
        enuma_wait_lockscreen_flips(15u, 180000u);
    } else {
        IOSleep(15000u);
    }
    AppsSmmuLock smmuGuard;

    enuma_baseband_diag[0] = 1u;
    g_win.parf_map       = map_phys_window(SM8250_PCIE2_PARF_PHYS, SM8250_PCIE2_PARF_SIZE, &g_win.parf);
    g_win.phy_map        = map_phys_window(SM8250_PCIE2_PHY_PHYS, SM8250_PCIE2_PHY_SIZE, &g_win.phy);
    g_win.dm_core_map    = map_phys_window(SM8250_PCIE2_DM_CORE_PHYS, SM8250_PCIE2_DM_CORE_SIZE, &g_win.dm_core);
    g_win.elbi_map       = map_phys_window(SM8250_PCIE2_ELBI_PHYS, SM8250_PCIE2_ELBI_SIZE, &g_win.elbi);
    g_win.iatu_map       = map_phys_window(SM8250_PCIE2_IATU_PHYS, SM8250_PCIE2_IATU_SIZE, &g_win.iatu);
    g_win.conf_map       = map_phys_window(SM8250_PCIE2_CONF_PHYS, SM8250_PCIE2_CONF_SIZE, &g_win.conf);
    g_win.mem_map        = map_phys_window(SM8250_PCIE2_MEM_PHYS, ENUMA_BB_BAR0_MAP_SIZE, &g_win.mem);
    g_win.gcc_map        = map_phys_window(SM8250_GCC_PHYS, SM8250_GCC_SIZE, &g_win.gcc);
    g_win.smmu_map       = map_phys_window(SM8250_APPS_SMMU_PHYS, 0x00100000ULL, &g_win.smmu);
    g_win.tlmm_west_map  = map_phys_window(SM8250_TLMM_WEST_PHYS, SM8250_TLMM_TILE_SIZE, &g_win.tlmm_west);
    g_win.tlmm_south_map = map_phys_window(SM8250_TLMM_SOUTH_PHYS, SM8250_TLMM_TILE_SIZE, &g_win.tlmm_south);
    g_win.tlmm_north_map = map_phys_window(SM8250_TLMM_NORTH_PHYS, SM8250_TLMM_TILE_SIZE, &g_win.tlmm_north);
    g_win.rsc_map        = map_phys_window(SM8250_APPS_RSC_DRV2_PHYS, SM8250_APPS_RSC_DRV2_SIZE, &g_win.rsc);
    volatile uint32_t *cmd_db_ptr = nullptr;
    g_win.cmd_db_map     = map_phys_window(SM8250_CMD_DB_PHYS, SM8250_CMD_DB_SIZE, &cmd_db_ptr);
    g_win.cmd_db         = reinterpret_cast<const uint8_t *>(const_cast<const uint32_t *>(cmd_db_ptr));

    if (!g_win.parf || !g_win.phy || !g_win.dm_core || !g_win.elbi || !g_win.iatu ||
        !g_win.conf || !g_win.mem || !g_win.gcc || !g_win.smmu ||
        !g_win.tlmm_west || !g_win.tlmm_south || !g_win.tlmm_north) {
        enuma_baseband_diag[1] = static_cast<uint32_t>(SM8250_PCIE2_ERR_IO);
        IOLog("enuma bb: MMIO map failed\n");
        unmap_all_windows();
        return;
    }

    static const struct sm8250_pcie2_ops pcie2_ops = {
        nullptr, pcie2_mmio_rd32, pcie2_mmio_wr32,
        pcie2_gpio_set, pcie2_gpio_get,
        pcie2_clock_enable, pcie2_regulator_enable, pcie2_delay_us,
    };

    // Read-only verify UEFI ArmSmmuDetachLib routed PCIe2 SID 0x1D00/0x1D01 -> CB7 (SCTLR.M == 0).
    // NEVER write apps-smmu GR0 from XNU EL1 on SM8250 (HYP-protected -> SError)!
    enuma_baseband_diag[0] = 2u;
    g_pcie.ops = &pcie2_ops;
    int rc = SM8250_PCIE2_ERR_IO;
    {
        const uint32_t idr0 = g_win.smmu[0x20u / 4u];
        const uint32_t idr1 = g_win.smmu[0x24u / 4u];
        const bool exids = ((idr0 >> 8) & 1u) != 0u;
        uint32_t num_smr = idr0 & 0xFFu;
        if (num_smr == 0u || num_smr > 128u) num_smr = 128u;
        const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
        const uint32_t cb_base = (1u << (((idr1 >> 28) & 0x7u) + 1u)) * pg;
        const uint32_t id_bits = exids ? 0xFFFFu : 0x7FFFu;
        bool rc_ok = false;
        bool ep_ok = false;
        uint32_t found_cb = SM8250_PCIE2_SMMU_CB_DEFAULT;
        for (uint32_t i = 0; i < num_smr; ++i) {
            const uint32_t smr = g_win.smmu[(0x800u + i * 4u) / 4u];
            const uint32_t s2cr = g_win.smmu[(0xC00u + i * 4u) / 4u];
            const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & (1u << 31)) != 0u);
            if (!valid) continue;
            const uint32_t id = smr & id_bits;
            const uint32_t mask = (smr >> 16) & id_bits;
            const bool match_rc = ((id & ~mask) == (SM8250_PCIE2_SMMU_SID_RC & ~mask));
            const bool match_ep = ((id & ~mask) == (SM8250_PCIE2_SMMU_SID_EP & ~mask));
            if (match_rc || match_ep) {
                const uint32_t type = (s2cr >> 16) & 3u;
                const uint32_t cb = s2cr & 0xFFu;
                bool pass = false;
                if (type == 0u && cb_base + cb * pg + 4u <= 0x00100000u) {
                    const uint32_t sctlr = g_win.smmu[(cb_base + cb * pg) / 4u];
                    if ((sctlr & 1u) == 0u) {
                        pass = true;
                        found_cb = cb;
                    }
                }
                if (pass) {
                    if (match_rc) rc_ok = true;
                    if (match_ep) ep_ok = true;
                }
            }
        }
        if (rc_ok && ep_ok) {
            rc = bb_smmu_cb7_init(found_cb);
        }
    }
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma bb: SMMU SID 0x1D00/0x1D01 CB7 pass-through not found rc=%d\n", rc);
        unmap_all_windows();
        return;
    }

    enuma_baseband_diag[0] = 3u;
    // Configure mdm2ap_errfatal (GPIO 1) & mdm2ap_status (GPIO 3) as bias-disable inputs (fdt-live.dts mdm2ap_active).
    {
        enum sm8250_pcie2_space t1 = sm8250_pcie2_tlmm_find_tile(&g_pcie, SM8250_MDM_GPIO_MDM2AP_ERRFATAL);
        enum sm8250_pcie2_space t3 = sm8250_pcie2_tlmm_find_tile(&g_pcie, SM8250_MDM_GPIO_MDM2AP_STATUS);
        (void)sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, t1, SM8250_MDM_GPIO_MDM2AP_ERRFATAL, 0u,
                                                SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
        (void)sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, t3, SM8250_MDM_GPIO_MDM2AP_STATUS, 0u,
                                                SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
    }
    int mdm_rc = sm8250_pcie2_mdm_power_on(&g_pcie, 500u);
    const uint32_t mdm_status_lvl = static_cast<uint32_t>(pcie2_gpio_get(nullptr, SM8250_MDM_GPIO_MDM2AP_STATUS) != 0);
    const uint32_t mdm_errfat_lvl = static_cast<uint32_t>(pcie2_gpio_get(nullptr, SM8250_MDM_GPIO_MDM2AP_ERRFATAL) != 0);
    // Stage 3 diag[5]: bit0=mdm_ready, bit1=mdm2ap_status, bit2=mdm2ap_errfatal, bit8=mdm_power_on_timeout (overwritten by exec_env in stage 6).
    enuma_baseband_diag[5] = (static_cast<uint32_t>(g_pcie.mdm_ready != 0) << 0) |
                             (mdm_status_lvl << 1) |
                             (mdm_errfat_lvl << 2) |
                             ((mdm_rc != SM8250_PCIE2_OK ? 1u : 0u) << 8);
    if (mdm_rc == SM8250_PCIE2_ERR_MODEM_FATAL) {
        enuma_baseband_diag[1] = static_cast<uint32_t>(mdm_rc);
        IOLog("enuma bb: SDX55M MDM2AP_ERRFATAL asserted\n");
        unmap_all_windows();
        return;
    }
    rc = sm8250_pcie2_init(&g_pcie, &pcie2_ops);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[4] = g_pcie.init_substep;
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma bb: sm8250_pcie2_init failed rc=%d sub=0x%08x mdm=0x%x\n",
              rc, g_pcie.init_substep, static_cast<unsigned>(enuma_baseband_diag[5]));
        unmap_all_windows();
        return;
    }

    enuma_baseband_diag[0] = 4u;
    rc = sm8250_pcie2_enumerate_ep(&g_pcie, SDX55_DEFAULT_BDF,
                                   SDX55_PCI_VENDOR_ID, SDX55_PCI_DEVICE_ID);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[2] = g_pcie.ep_vendor_device;
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma bb: EP enumerate failed rc=%d id=0x%08x\n", rc, g_pcie.ep_vendor_device);
        unmap_all_windows();
        return;
    }

    enuma_baseband_diag[0] = 5u;
    rc = sm8250_pcie2_enable_ep_bar0_and_msi(&g_pcie, SDX55_DEFAULT_BDF,
                                             SM8250_PCIE2_MEM_PHYS,
                                             kBbMsiSinkIova,
                                             SM8250_PCIE2_MSI_SPI_BASE);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[3] = g_pcie.ep_bar0_size;
    if (rc != SM8250_PCIE2_OK) {
        IOLog("enuma bb: BAR0/MSI config failed rc=%d\n", rc);
        unmap_all_windows();
        return;
    }

    static const struct sdx55_bus_ops mhi_ops = {
        nullptr, bb_bar0_rd32, bb_bar0_wr32, bb_dma_alloc, bb_dma_free, bb_delay_ms, bb_dma_sync,
    };

    enuma_baseband_diag[0] = 6u;
    rc = sdx55_mhi_init(&g_mhi, &mhi_ops, SDX55_DEFAULT_MHI_BASE);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[4] = g_mhi.mhi_ver;
    enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
    enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
    if (rc != SDX55_OK) {
        IOLog("enuma bb: sdx55_mhi_init failed rc=%d ver=0x%08x\n", rc, g_mhi.mhi_ver);
        unmap_all_windows();
        return;
    }

    enuma_baseband_diag[0] = 7u;
    rc = bb_init_ram_rmtfs();
    if (rc != SDX55_OK) {
        enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
        IOLog("enuma bb: RAM RMTFS init failed rc=%d\n", rc);
        sdx55_mhi_deinit(&g_mhi);
        unmap_all_windows();
        return;
    }

    if (g_mhi.exec_env == SDX55_MHI_EE_PBL) {
        uint8_t *sbl_buf = nullptr;
        size_t sbl_len = 0u;
        rc = bb_vfs_load_small_file("/private/var/ngpu/firmware/sdx55m/sbl1.mbn",
                                    &sbl_buf, &sbl_len, kBbChunkBytes);
        if (rc != SDX55_OK) {
            enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
            IOLog("enuma bb: failed to load /private/var/ngpu/firmware/sdx55m/sbl1.mbn rc=%d\n", rc);
            sdx55_mhi_deinit(&g_mhi);
            unmap_all_windows();
            return;
        }
        rc = sdx55_bhi_load_image(&g_mhi, sbl_buf, sbl_len);
        IOFreeData(sbl_buf, sbl_len);
        enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
        enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
        if (rc != SDX55_OK) {
            IOLog("enuma bb: BHI sbl1.mbn load failed rc=%d st=0x%08x err=0x%08x ee=%u\n",
                  rc, g_mhi.last_bhi_status, g_mhi.last_bhi_errcode,
                  static_cast<unsigned>(g_mhi.exec_env));
            sdx55_mhi_deinit(&g_mhi);
            unmap_all_windows();
            return;
        }
        IOLog("enuma bb: BHI sbl1.mbn loaded (%zu B), EE=%u\n",
              sbl_len, static_cast<unsigned>(g_mhi.exec_env));
    }

    if (g_mhi.exec_env == SDX55_MHI_EE_SBL) {
        rc = sdx55_mhi_power_up(&g_mhi);
        enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
        enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
        enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
        if (rc != SDX55_OK) {
            IOLog("enuma bb: SBL MHI power_up failed rc=%d mst=%u\n",
                  rc, static_cast<unsigned>(g_mhi.mhi_state));
            sdx55_mhi_deinit(&g_mhi);
            unmap_all_windows();
            return;
        }
        rc = bb_run_sahara_session();
        if (rc != SDX55_OK) {
            enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
            sdx55_mhi_deinit(&g_mhi);
            unmap_all_windows();
            return;
        }
        // SBL -> AMSS MHI re-entry: poll BHI_EXECENV == AMSS, then re-run sdx55_mhi_reset_and_ready().
        rc = sdx55_mhi_reenter_amss(&g_mhi, 2000u);
    } else {
        rc = sdx55_mhi_power_up(&g_mhi);
    }
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[4] = g_mhi.mhi_ver;
    enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
    enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
    if (rc != SDX55_OK) {
        IOLog("enuma bb: AMSS MHI power_up/re-entry failed rc=%d ee=%u mst=%u\n",
              rc, static_cast<unsigned>(g_mhi.exec_env), static_cast<unsigned>(g_mhi.mhi_state));
        sdx55_mhi_deinit(&g_mhi);
        unmap_all_windows();
        return;
    }

    enuma_baseband_diag[0] = 8u;
    rc = sdx55_mhi_setup_ipcr_rings(&g_mhi);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_mhi, SDX55_MHI_CHAN_IPCR_OUT);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_mhi, SDX55_MHI_CHAN_IPCR_IN);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
    enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
    if (rc != SDX55_OK) {
        IOLog("enuma bb: IPCR channel start failed rc=%d ch=%u cc=0x%02x\n",
              rc, g_mhi.last_cmd_chan, g_mhi.last_cmd_cc);
        sdx55_mhi_deinit(&g_mhi);
        unmap_all_windows();
        return;
    }

    // Configure QcomBaseband bridge (publishes AppleBaseband/PCIControl/PCIInterface/PDPManager when /chosen/coachz-baseband=1).
    coachz_baseband_configure(bb_qrtr_send, bb_qrtr_del_client);

    // Send QRTR HELLO + announce local RAM-backed RMTFS (service 0x0E) on SDX55M IPCR.
    size_t hello_len = 0u;
    if (sdx55_qrtr_encode_hello(g_bb_tx_buf, sizeof(g_bb_tx_buf), &hello_len, ENUMA_BB_QRTR_LOCAL_NODE) == SDX55_OK) {
        (void)sdx55_mhi_send_chan(&g_mhi, SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, hello_len);
    }
    bb_qrtr_announce_rmtfs();

    IOLog("enuma bb: SDX55M M0/IPCR/QRTR active (vid=0x%08x ver=0x%08x ee=%u mst=%u)\n",
          g_pcie.ep_vendor_device, g_mhi.mhi_ver,
          static_cast<unsigned>(g_mhi.exec_env), static_cast<unsigned>(g_mhi.mhi_state));

    // Release AppsSmmuLock before entering steady-state QRTR <-> QcomBaseband + RMTFS pump.
    smmuGuard.unlock();
    for (;;) {
        bool did_work = false;
        for (unsigned burst = 0u; burst < 16u; ++burst) {
            size_t rx_len = 0u;
            int rx_rc = sdx55_mhi_poll_chan_rx(&g_mhi, SDX55_MHI_CHAN_IPCR_IN, 2u,
                                               g_bb_rx_buf, sizeof(g_bb_rx_buf), &rx_len);
            if (rx_rc != SDX55_OK || rx_len == 0u) break;
            did_work = true;

            struct sdx55_qrtr_pkt pkt = {};
            if (sdx55_qrtr_decode(g_bb_rx_buf, rx_len, &pkt) != SDX55_OK) continue;

            if (pkt.confirm_rx != 0u) {
                size_t rtx_len = 0u;
                if (sdx55_qrtr_encode_resume_tx(g_bb_tx_buf, sizeof(g_bb_tx_buf), &rtx_len,
                                                ENUMA_BB_QRTR_LOCAL_NODE, pkt.src_node,
                                                pkt.dst_node, pkt.dst_port) == SDX55_OK) {
                    (void)sdx55_mhi_send_chan(&g_mhi, SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, rtx_len);
                }
            }

            if (pkt.type == SDX55_QRTR_TYPE_NEW_SERVER ||
                pkt.type == SDX55_QRTR_TYPE_DEL_SERVER ||
                pkt.dst_port == SDX55_QRTR_PORT_CTRL) {
                uint32_t ev_type = 0u;
                struct sdx55_qrtr_server srv = {};
                if (sdx55_qrtr_ctrl_process(&g_mhi, &pkt, &ev_type, &srv) == SDX55_OK) {
                    if (ev_type == SDX55_QRTR_TYPE_NEW_SERVER) {
                        coachz_baseband_new_server(srv.service, srv.version_instance, srv.node, srv.port);
                    } else if (ev_type == SDX55_QRTR_TYPE_DEL_SERVER) {
                        coachz_baseband_del_server(srv.service, srv.node, srv.port);
                    }
                    if (sdx55_qrtr_core_services_ready(&g_mhi)) {
                        enuma_baseband_diag[7] = 1u;
                    }
                }
            } else if (pkt.type == SDX55_QRTR_TYPE_DATA && pkt.payload && pkt.payload_len > 0u) {
                if (pkt.dst_port == SDX55_RMTFS_LOCAL_PORT) {
                    size_t resp_len = 0u;
                    if (sdx55_rmtfs_handle_qmi(&g_rmtfs, pkt.payload, pkt.payload_len,
                                               g_rmtfs_resp_buf, sizeof(g_rmtfs_resp_buf), &resp_len) == 0 &&
                        resp_len > 0u) {
                        bb_qrtr_send(SDX55_RMTFS_LOCAL_PORT, pkt.src_node, pkt.src_port,
                                     g_rmtfs_resp_buf, static_cast<uint32_t>(resp_len));
                    }
                } else {
                    (void)coachz_baseband_qrtr(pkt.dst_port, pkt.src_node, pkt.src_port,
                                               pkt.payload, pkt.payload_len);
                }
            }
        }

        coachz_baseband_poll();
        enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
        enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);

        if (!did_work) {
            IOSleep(10u);
        }
    }
}

}  // namespace

extern "C" int coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t length)
{
    (void)mux;
    (void)ip;
    (void)length;
    return -1;  // IPA/IP_HW0 data path stubbed in Phase 2 (control/QMI/SMS bringup)
}

extern "C" void coachz_modem_data_receiver(void (*receiver)(uint32_t mux, const uint8_t *ip,
                                                            uint32_t length, uint32_t ip_version))
{
    g_modem_data_rx = receiver;
}

extern "C" void enuma_baseband_start(void)
{
    static bool started = false;
    if (started) return;
    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("enuma-baseband", &mode, sizeof(mode))) {
        (void)PE_parse_boot_argn("enuma-bb", &mode, sizeof(mode));
    }
    if (mode < 1u)
        return;
    started = true;
    thread_t thread = nullptr;
    if (kernel_thread_start(baseband_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    }
}
