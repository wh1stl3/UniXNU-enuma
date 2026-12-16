// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real QCA6390 PCIe Wi-Fi driver entry for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Connects SM8250 PCIe0 (cmd-db/RSC/GCC/TLMM/QMP-PHY/SMMU/RC) + Qca6390Wifi (BHI/MHI/QRTR/QMI/CE/HTC/WMI) to XNU IOKit.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "Sm8250Pcie.h"
#include "Qca6390Wifi.h"
#include "EnumaWifiNet.h"
}

#define ENUMA_WIFI_BAR0_MAP_SIZE  0x00100000ULL
#define ENUMA_WIFI_MSA_ALLOC_SIZE 0x00100000u

extern "C" {
extern const uint8_t g_qca6390_amss_fw[];
extern const uint8_t g_qca6390_amss_fw_end[];
extern const uint8_t g_qca6390_bdf_fw[];
extern const uint8_t g_qca6390_bdf_fw_end[];
extern const uint8_t g_qca6390_m3_fw[];
extern const uint8_t g_qca6390_m3_fw_end[];
// [0]=stage (1=mmio,2=smmu,3=pcie_init,4=ep_enum,5=bar0_msi,6=mhi_init/bhi,7=mhi_m0,8=ipcr_ce_qmi_ready)
// [1]=last_rc, [2]=ep_vendor_device, [3]=ep_bar0_size,
// [4]=mhi_ver, [5]=exec_env, [6]=mhi_state, [7]=ready_flag
volatile uint32_t enuma_wifi_diag[8] = {};
volatile uint32_t enuma_wifi_bar0_dump[8] = {};
}

namespace {

struct PcieMmioWindows {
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

static PcieMmioWindows g_win = {};
static struct sm8250_pcie g_pcie = {};
static struct qca6390_wifi g_wifi = {};
static struct qca6390_dma_buf g_msa_buf = {};
static uint8_t g_wifi_rx_buf[QCA6390_IPCR_RX_BUF_SIZE] = {};
static uint8_t g_ce_rx_buf[QCA6390_CE_RX_BUF_SIZE] = {};
static struct qca6390_scan_cache g_scan_cache = {};
static struct qca6390_wpa2_ctx g_wpa2 = {};
static uint32_t g_scan_id = 1u;
static bool g_wmi_init_sent = false;
static bool g_wmi_vdev_sent = false;
static const uint8_t kFallbackMac[6] = {0x02u, 0x82u, 0x50u, 0x63u, 0x90u, 0x01u};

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

static volatile uint32_t *space_base(enum sm8250_pcie_space space)
{
    switch (space) {
    case SM8250_PCIE_SPACE_PARF:       return g_win.parf;
    case SM8250_PCIE_SPACE_PHY:        return g_win.phy;
    case SM8250_PCIE_SPACE_DM_CORE:    return g_win.dm_core;
    case SM8250_PCIE_SPACE_ELBI:       return g_win.elbi;
    case SM8250_PCIE_SPACE_IATU:       return g_win.iatu;
    case SM8250_PCIE_SPACE_CONF:       return g_win.conf;
    case SM8250_PCIE_SPACE_GCC:        return g_win.gcc;
    case SM8250_PCIE_SPACE_SMMU:       return g_win.smmu;
    case SM8250_PCIE_SPACE_TLMM_WEST:  return g_win.tlmm_west;
    case SM8250_PCIE_SPACE_TLMM_SOUTH: return g_win.tlmm_south;
    case SM8250_PCIE_SPACE_TLMM_NORTH: return g_win.tlmm_north;
    case SM8250_PCIE_SPACE_RSC:        return g_win.rsc;
    default:                           return nullptr;
    }
}

static uint32_t pcie_mmio_rd32(void *, enum sm8250_pcie_space space, uint32_t off)
{
    volatile uint32_t *base = space_base(space);
    if (!base) return 0xFFFFFFFFu;
    return base[off / 4u];
}

static void pcie_mmio_wr32(void *, enum sm8250_pcie_space space, uint32_t off, uint32_t val)
{
    volatile uint32_t *base = space_base(space);
    if (!base) return;
    base[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static int pcie_gpio_set(void *, unsigned gpio, int level)
{
    enum sm8250_pcie_space tile = sm8250_pcie_tlmm_find_tile(&g_pcie, gpio);
    if (gpio == SM8250_PCIE0_GPIO_CLKREQ) {
        return sm8250_pcie_tlmm_config_gpio_drv(&g_pcie, tile, gpio, 1u /* pci_e0 */,
                                                SM8250_TLMM_CFG_PULL_UP, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
    }
    if (gpio == SM8250_CNSS_GPIO_WLAN_EN) {
        return sm8250_pcie_tlmm_config_gpio_drv(&g_pcie, tile, gpio, 0u,
                                                SM8250_TLMM_CFG_PULL_UP, SM8250_TLMM_CFG_DRV_16MA, 1, level);
    }
    if (gpio == SM8250_PCIE0_GPIO_WAKE) {
        return sm8250_pcie_tlmm_config_gpio_drv(&g_pcie, tile, gpio, 0u,
                                                SM8250_TLMM_CFG_PULL_UP, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
    }
    return sm8250_pcie_tlmm_config_gpio_drv(&g_pcie, tile, gpio, 0u,
                                            SM8250_TLMM_CFG_PULL_DOWN, SM8250_TLMM_CFG_DRV_2MA, 1, level);
}

static int pcie_clock_enable(void *, int enable)
{
    return sm8250_pcie_gcc_power_and_clocks(&g_pcie, enable);
}

static int pcie_regulator_enable(void *, int enable)
{
    if (!g_win.cmd_db || !g_win.rsc) return 0;
    return sm8250_wlan_power_rails_enable(&g_pcie, g_win.cmd_db, SM8250_CMD_DB_SIZE, enable);
}

static void pcie_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static uint32_t qca_bar0_rd32(void *, uint32_t off)
{
    if (!g_win.mem || off >= ENUMA_WIFI_BAR0_MAP_SIZE) return 0xFFFFFFFFu;
    return g_win.mem[off / 4u];
}

static void qca_bar0_wr32(void *, uint32_t off, uint32_t val)
{
    if (!g_win.mem || off >= ENUMA_WIFI_BAR0_MAP_SIZE) return;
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

// 32 MiB Stage-1 IOVA arena (0xA0000000..0xA1FFFFFF) on apps-smmu CB6 (SID 0x1C00/0x1C01).
// Prevents QCA6390 DMA from touching out-of-bounds physical memory and guarantees 512 KiB alignment at 0xA0000000,
// with headroom for amss20.bin (4.5 MiB) + QMI REQUEST_MEM_IND target DDR + m3.bin + IPCR/CE/DP rings.
static constexpr uint64_t kWifiIovaBase    = 0xA0000000ULL;
static constexpr uint32_t kWifiArenaChunks = 64u;       // 64 x 512 KiB = 32 MiB
static constexpr size_t   kWifiChunkBytes  = 0x80000u;  // 512 KiB
static constexpr uint32_t kWifiL3Pages     = (kWifiArenaChunks * kWifiChunkBytes) / 0x200000u; // 16 L3 pages (2 MiB each)
static constexpr uint64_t kWifiMsiSinkIova = kWifiIovaBase + (kWifiArenaChunks * kWifiChunkBytes) - 4096ULL;

struct WifiSmmuArena {
    uint32_t cb;
    uint32_t cb_off;
    IOBufferMemoryDescriptor *pt_desc;
    uint64_t *pt_va;
    uint64_t pt_pa;
    IOBufferMemoryDescriptor *chunk_desc[kWifiArenaChunks];
    IOMemoryMap *chunk_map[kWifiArenaChunks];
    uint8_t *chunk_va[kWifiArenaChunks];
    size_t cursor;
    bool ready;
};

static WifiSmmuArena g_arena = {};

static int wifi_smmu_cb6_init(uint32_t cb)
{
    if (g_arena.ready) return SM8250_PCIE_OK;
    const uint32_t idr1 = g_win.smmu[0x24u / 4u];
    const uint32_t idr2 = g_win.smmu[0x28u / 4u];
    const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    const uint32_t cb_base = (1u << (((idr1 >> 28) & 0x7u) + 1u)) * pg;
    const uint32_t gr1_base = pg;
    const uint32_t cb_off = cb_base + cb * pg;
    if (cb_off + pg > 0x00100000u) return SM8250_PCIE_ERR_IO;

    const uint32_t cba2r = g_win.smmu[(gr1_base + 0x800u + cb * 4u) / 4u];
    const uint32_t cbar  = g_win.smmu[(gr1_base + cb * 4u) / 4u];
    enuma_wifi_bar0_dump[0] = cbar;
    enuma_wifi_bar0_dump[1] = cba2r;
    if ((cba2r & 1u) == 0u) {
        return SM8250_PCIE_ERR_NODEV; // CBA2R.VA64 == 0 (needs UEFI GR1 VA64 init)
    }

    // Allocate contiguous 4 KiB page-table pages: 1 L1 + 1 L2 + kWifiL3Pages L3 (covers 0xA0000000..0xA17FFFFF = 24 MiB).
    constexpr size_t kPtPages = 2u + kWifiL3Pages;
    constexpr size_t kPtBytes = kPtPages * 4096u;
    g_arena.pt_desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        kPtBytes, 0x00000000FFFFFFFFULL);
    if (!g_arena.pt_desc || g_arena.pt_desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        return SM8250_PCIE_ERR_NOMEM;
    }
    IOByteCount seg_len = 0;
    const uint64_t pt_pa = static_cast<uint64_t>(g_arena.pt_desc->getPhysicalSegment(0, &seg_len, kIOMemoryMapperNone));
    uint64_t *pt_va = static_cast<uint64_t *>(g_arena.pt_desc->getBytesNoCopy());
    if (!pt_va || !pt_pa || seg_len < kPtBytes) return SM8250_PCIE_ERR_NOMEM;
    memset(pt_va, 0, kPtBytes);

    constexpr uint64_t kDescTable = 0x3ULL;
    // Match T970WifiStack.cpp kLeaf: AF, Inner Shareable, nG, AP=EL0/EL1 RW, UXN/PXN, Page, AttrIndx=0 (MAIR0[0]=0xFF WB coherent)
    constexpr uint64_t kDescLeaf  = 0x0060000000000F43ULL;
    constexpr uint64_t kPaMask    = 0x0000FFFFFFFFF000ULL;

    uint64_t *l1 = pt_va;
    uint64_t *l2 = pt_va + 512u;
    l1[(kWifiIovaBase >> 30) & 3u] = ((pt_pa + 4096ULL) & kPaMask) | kDescTable;
    for (uint32_t i = 0u; i < kWifiL3Pages; ++i) {
        const uint64_t l3_pa = pt_pa + static_cast<uint64_t>(2u + i) * 4096ULL;
        l2[((kWifiIovaBase >> 21) & 511u) + i] = (l3_pa & kPaMask) | kDescTable;
    }

    // Back the 8 MiB arena with 16 x 512 KiB contiguous chunks and map every 4 KiB page into L3.
    uint64_t *l3_base = pt_va + 1024u;
    for (uint32_t c = 0u; c < kWifiArenaChunks; ++c) {
        IOBufferMemoryDescriptor *bmd = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
            kWifiChunkBytes, 0x00000000FFFFFFFFULL);
        if (!bmd) return SM8250_PCIE_ERR_NOMEM;
        if (bmd->prepare() != kIOReturnSuccess) {
            bmd->release();
            return SM8250_PCIE_ERR_NOMEM;
        }
        // Must match SMMU CB6 kDescLeaf (MAIR0[0]=0xFF WB-WA Inner Shareable) + PARF_NO_SNOOP_OVERRIDE=snoop.
        // Using kIOMapInhibitCache (VM_WIMG_IO / Device-nGnRnE) creates ARM64 mismatched memory attributes:
        // CPU uncached reads bypass SLC/L3 and miss QCA6390 coherent writes to ectxt[0].rp / ev0[].
        IOMemoryMap *map = bmd->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapDefaultCache);
        if (!map) {
            bmd->complete();
            bmd->release();
            return SM8250_PCIE_ERR_NOMEM;
        }
        IOByteCount clen = 0;
        const uint64_t cpa = static_cast<uint64_t>(bmd->getPhysicalSegment(0, &clen));
        if (!cpa || clen < kWifiChunkBytes) {
            map->release();
            bmd->complete();
            bmd->release();
            return SM8250_PCIE_ERR_NOMEM;
        }
        uint8_t *cva = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
        memset(cva, 0, kWifiChunkBytes);
        dma_cache_clean_inval(cva, kWifiChunkBytes);
        g_arena.chunk_desc[c] = bmd;
        g_arena.chunk_map[c] = map;
        g_arena.chunk_va[c] = cva;
        for (uint32_t p = 0u; p < kWifiChunkBytes / 4096u; ++p) {
            const uint64_t page_pa = cpa + static_cast<uint64_t>(p) * 4096ULL;
            l3_base[c * (kWifiChunkBytes / 4096u) + p] = (page_pa & kPaMask) | kDescLeaf;
        }
    }
    dma_cache_clean_inval(pt_va, kPtBytes);

    // Program CB registers ONLY (identical to EnumaDpuSmmu.cpp CB4 Stage-1).
    auto cb_wr32 = [&](uint32_t off, uint32_t v) { g_win.smmu[(cb_off + off) / 4u] = v; };
    auto cb_rd32 = [&](uint32_t off) -> uint32_t { return g_win.smmu[(cb_off + off) / 4u]; };
    const uint32_t oas = (idr2 >> 4) & 0x7u;
    const uint32_t tcr2 = (7u << 15) | (1u << 4) | (oas & 0x7u);
    const uint32_t tcr  = (2u << 30) | 0x2000u | 32u | (1u << 23);
    const uint64_t asid_hi = 0xFBULL << 48; // private ASID distinct from CB4
    cb_wr32(0x10u, tcr2);
    cb_wr32(0x30u, tcr);
    cb_wr32(0x20u, static_cast<uint32_t>((pt_pa & kPaMask) & 0xFFFFFFFFULL));
    cb_wr32(0x24u, static_cast<uint32_t>(((pt_pa & kPaMask) | asid_hi) >> 32));
    cb_wr32(0x28u, 0u);
    cb_wr32(0x2Cu, static_cast<uint32_t>(asid_hi >> 32));
    cb_wr32(0x38u, 0x000044FFu); // MAIR0: attr0=WB (0xFF coherent with PARF_NO_SNOOP_OVERRIDE), attr1=NC (0x44)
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
    return SM8250_PCIE_OK;
}

static int qca_dma_alloc_aligned(size_t size, size_t align, struct qca6390_dma_buf *out)
{
    if (!out || size == 0u || !g_arena.ready) return QCA6390_ERR_PARAM;
    if (align < 4096u) align = 4096u;
    size_t off = (g_arena.cursor + align - 1u) & ~(align - 1u);
    if (size <= kWifiChunkBytes) {
        // Keep <=512 KiB allocations inside a single 512 KiB chunk so CPU VA is contiguous.
        if ((off / kWifiChunkBytes) != ((off + size - 1u) / kWifiChunkBytes)) {
            off = ((off / kWifiChunkBytes) + 1u) * kWifiChunkBytes;
        }
    } else {
        // Multi-chunk IOVA-contiguous allocation (QMI REQUEST_MEM_IND target DDR segments):
        // SMMU CB6 maps all 64 chunks contiguously in IOVA space; CPU does not access target DDR.
        if (align < 65536u) {
            off = (off + 65535u) & ~65535u;
        }
    }
    const size_t arena_limit = (kWifiArenaChunks * kWifiChunkBytes) - 4096u; // reserve last page for MSI sink
    if (off + size > arena_limit) return QCA6390_ERR_NOMEM;

    size_t rem = size;
    size_t cur = off;
    while (rem > 0u) {
        const uint32_t chunk = static_cast<uint32_t>(cur / kWifiChunkBytes);
        const size_t in_chunk = cur % kWifiChunkBytes;
        size_t take = kWifiChunkBytes - in_chunk;
        if (take > rem) take = rem;
        void *slice = g_arena.chunk_va[chunk] + in_chunk;
        memset(slice, 0, take);
        dma_cache_clean_inval(slice, take);
        cur += take;
        rem -= take;
    }

    const uint32_t first_chunk = static_cast<uint32_t>(off / kWifiChunkBytes);
    const size_t first_in_chunk = off % kWifiChunkBytes;
    g_arena.cursor = off + size;
    out->cpu = g_arena.chunk_va[first_chunk] + first_in_chunk;
    out->iova = kWifiIovaBase + static_cast<uint64_t>(off);
    out->size = size;
    out->handle = nullptr;
    out->map_handle = nullptr;
    return QCA6390_OK;
}

static int qca_dma_alloc(void *, size_t size, struct qca6390_dma_buf *out)
{
    return qca_dma_alloc_aligned(size, 4096u, out);
}

static void qca_dma_free(void *, struct qca6390_dma_buf *buf)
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

static void qca_delay_ms(void *, unsigned ms)
{
    IOSleep(ms);
}

// Full-Boot-Chain (FBC) download for QCA6390 (ath11k/mhi.c: sbl_size=512K, seg_len=512K, fbc_download=true).
// Allocates individual 512 KiB contiguous DMA buffers so large multi-MB contiguous allocation never fails.
static struct qca6390_dma_buf g_fbc_segs[16];
static struct qca6390_dma_buf g_fbc_vec;
static size_t g_fbc_nseg = 0u;
static size_t g_fbc_vec_bytes = 0u;

static int qca_prepare_fbc_buffers(const uint8_t *fw, size_t fw_size)
{
    if (g_fbc_vec.cpu && g_fbc_nseg > 0u && g_fbc_vec_bytes > 0u) return QCA6390_OK;
    static constexpr size_t kSegLen = 0x80000u; // 512 KiB
    const size_t nseg = (fw_size + kSegLen - 1u) / kSegLen;
    if (nseg == 0u || nseg > 16u) return QCA6390_ERR_PARAM;

    for (size_t i = 0u; i < nseg; ++i) {
        const size_t off = i * kSegLen;
        const size_t chunk = (fw_size - off > kSegLen) ? kSegLen : (fw_size - off);
        // QCA6390 PBL requires BHI/BHIe buffers to be aligned to their size (512 KiB), not just 4 KiB!
        int rc = qca_dma_alloc_aligned(kSegLen, kSegLen, &g_fbc_segs[i]);
        if (rc != QCA6390_OK) return rc;
        volatile uint64_t *dst64 = static_cast<volatile uint64_t *>(g_fbc_segs[i].cpu);
        const uint8_t *src = fw + off;
        const size_t n64 = chunk / sizeof(uint64_t);
        for (size_t j = 0u; j < n64; ++j) {
            uint64_t word = 0ULL;
            memcpy(&word, src + j * sizeof(uint64_t), sizeof(uint64_t));
            dst64[j] = word;
        }
        volatile uint8_t *dst8 = static_cast<volatile uint8_t *>(g_fbc_segs[i].cpu);
        for (size_t j = n64 * sizeof(uint64_t); j < chunk; ++j) {
            dst8[j] = src[j];
        }
        // Flush copied firmware segment from CPU D-cache to DDR so QCA6390 PBL DMA reads real ELF bytes!
        dma_cache_clean_inval(g_fbc_segs[i].cpu, kSegLen);
        g_fbc_nseg = i + 1u;
    }

    const size_t vec_bytes = nseg * sizeof(struct bhie_vec_entry);
    int rc = qca_dma_alloc(nullptr, 4096u, &g_fbc_vec);
    if (rc != QCA6390_OK) return rc;
    volatile struct bhie_vec_entry *vecs = static_cast<volatile struct bhie_vec_entry *>(g_fbc_vec.cpu);
    for (size_t i = 0u; i < nseg; ++i) {
        const size_t off = i * kSegLen;
        const size_t chunk = (fw_size - off > kSegLen) ? kSegLen : (fw_size - off);
        vecs[i].addr = g_fbc_segs[i].iova;
        vecs[i].size = static_cast<uint64_t>(chunk);
    }
    dma_cache_clean_inval(g_fbc_vec.cpu, 4096u);
    g_fbc_vec_bytes = vec_bytes;
    return QCA6390_OK;
}

// Step A (Linux ath11k FBC order): BHI load amss20.bin SBL segment (512 KiB) until ee == MHI_EE_SBL (1),
// then refresh MHI_VER / CHDBOFF / ERDBOFF before host enters MHI M0.
static int qca_load_sbl_bhi(struct qca6390_wifi *dev, const uint8_t *fw, size_t fw_size)
{
    static constexpr size_t kSegLen = 0x80000u; // 512 KiB
    int rc = qca_prepare_fbc_buffers(fw, fw_size);
    if (rc != QCA6390_OK) return rc;

    // Pre-BHI QCA6390 cleanup (matching T970WifiProbe.cpp / ath11k):
    // clear QFPROM shutdown/blow bits, WARM_SW_ENTRY, stale BHIe vectors, then SOC_GLOBAL_RESET + MHICTRL_RESET.
    {
        auto soc_rd = [](uint32_t off) -> uint32_t {
            qca_bar0_wr32(nullptr, 0x310Cu, 0x40000000u | ((off >> 19) & 0x3Fu));
            (void)qca_bar0_rd32(nullptr, 0x310Cu);
            return qca_bar0_rd32(nullptr, 0x80000u + (off & 0x7FFFFu));
        };
        auto soc_wr = [](uint32_t off, uint32_t v) {
            qca_bar0_wr32(nullptr, 0x310Cu, 0x40000000u | ((off >> 19) & 0x3Fu));
            (void)qca_bar0_rd32(nullptr, 0x310Cu);
            qca_bar0_wr32(nullptr, 0x80000u + (off & 0x7FFFFu), v);
        };
        soc_wr(0x1E08228u, 0xFFFFFFFFu);                         // PCIE_PCIE_INT_ALL_CLEAR
        soc_wr(0x1F8031Cu, soc_rd(0x1F8031Cu) & ~5u);            // WLAON_QFPROM_PWR_CTRL_REG
        qca_bar0_wr32(nullptr, 0x0360u, 0u);
        qca_bar0_wr32(nullptr, 0x0368u, 0u);
        qca_bar0_wr32(nullptr, 0x0394u, 0u);
        qca_bar0_wr32(nullptr, 0x039Cu, 0u);
        soc_wr(0x1F80504u, 0u);                                  // WLAON_WARM_SW_ENTRY
        IOSleep(10u);
        const uint32_t rst = qca_bar0_rd32(nullptr, 0x3008u);    // PCIE_SOC_GLOBAL_RESET
        qca_bar0_wr32(nullptr, 0x3008u, rst | 1u);
        IOSleep(10u);
        qca_bar0_wr32(nullptr, 0x3008u, rst & ~1u);
        IOSleep(10u);
        qca_bar0_wr32(nullptr, dev->mhi_base + MHI_CTRL_OFF, MHI_CTRL_RESET_MASK);
        IOSleep(10u);
    }
    const size_t sbl_size = (fw_size < kSegLen) ? fw_size : kSegLen;
    qca_bar0_wr32(nullptr, dev->bhi_base + BHI_INTVEC_OFF, 0u);
    qca_bar0_wr32(nullptr, dev->bhi_base + BHI_STATUS_OFF, 0u);
    qca_bar0_wr32(nullptr, dev->bhi_base + BHI_IMGADDR_HIGH_OFF, static_cast<uint32_t>(g_fbc_segs[0].iova >> 32));
    qca_bar0_wr32(nullptr, dev->bhi_base + BHI_IMGADDR_LOW_OFF, static_cast<uint32_t>(g_fbc_segs[0].iova & 0xFFFFFFFFu));
    qca_bar0_wr32(nullptr, dev->bhi_base + BHI_IMGSIZE_OFF, static_cast<uint32_t>(sbl_size));
    __asm__ volatile("dsb sy" ::: "memory");
    qca_bar0_wr32(nullptr, dev->bhi_base + BHI_IMGTXDB_OFF, 1u);

    uint32_t bhi_st = 0u;
    for (unsigned i = 0u; i < 600u; ++i) {
        bhi_st = qca_bar0_rd32(nullptr, dev->bhi_base + BHI_STATUS_OFF);
        if (bhi_st == 0xFFFFFFFFu) {
            IOSleep(5u);
            continue;
        }
        if ((bhi_st & BHI_STATUS_MASK) == BHI_STATUS_SUCCESS) break;
        if ((bhi_st & BHI_STATUS_MASK) == BHI_STATUS_ERROR) {
            enuma_wifi_bar0_dump[0] = qca_bar0_rd32(nullptr, dev->bhi_base + 0x34u); // BHI_ERRDBG1
            enuma_wifi_bar0_dump[1] = qca_bar0_rd32(nullptr, dev->bhi_base + 0x38u); // BHI_ERRDBG2
            enuma_wifi_bar0_dump[2] = qca_bar0_rd32(nullptr, dev->bhi_base + 0x3Cu); // BHI_ERRDBG3
            enuma_wifi_bar0_dump[3] = static_cast<uint32_t>(g_fbc_segs[0].iova & 0xFFFFFFFFu);
            enuma_wifi_bar0_dump[4] = g_win.smmu ? g_win.smmu[0x48u / 4u] : 0u;     // SMMU GFSR
            enuma_wifi_bar0_dump[5] = g_win.smmu ? g_win.smmu[0x54u / 4u] : 0u;     // SMMU GFSYNR1 (SID)
            enuma_wifi_bar0_dump[6] = bhi_st;
            enuma_wifi_bar0_dump[7] = qca_bar0_rd32(nullptr, dev->bhi_base + BHI_ERRCODE_OFF);
            return QCA6390_ERR_IO;
        }
        IOSleep(5u);
    }
    enuma_wifi_bar0_dump[6] = bhi_st;
    if (bhi_st == 0xFFFFFFFFu || (bhi_st & BHI_STATUS_MASK) != BHI_STATUS_SUCCESS) {
        enuma_wifi_bar0_dump[0] = qca_bar0_rd32(nullptr, dev->bhi_base + 0x34u); // BHI_ERRDBG1
        enuma_wifi_bar0_dump[1] = g_win.smmu[(g_arena.cb_off + 0x58u) / 4u];     // CB6_FSR
        enuma_wifi_bar0_dump[2] = g_win.smmu[(g_arena.cb_off + 0x60u) / 4u];     // CB6_FAR_LO
        enuma_wifi_bar0_dump[3] = g_win.smmu[(g_arena.cb_off + 0x68u) / 4u];     // CB6_FSYNR0
        enuma_wifi_bar0_dump[4] = g_win.smmu[0x48u / 4u];                        // SMMU GFSR
        enuma_wifi_bar0_dump[5] = g_win.smmu[0x54u / 4u];                        // SMMU GFSYNR1
        enuma_wifi_bar0_dump[6] = bhi_st;
        enuma_wifi_bar0_dump[7] = qca_bar0_rd32(nullptr, dev->bhi_base + BHI_ERRCODE_OFF);
        return QCA6390_ERR_TIMEOUT;
    }

    // Wait for MHI READY after SBL fetch.
    uint32_t mhi_st = 0u;
    for (unsigned i = 0u; i < 600u; ++i) {
        mhi_st = qca_bar0_rd32(nullptr, dev->mhi_base + MHI_STATUS_OFF);
        const uint32_t mhi_ctrl = qca_bar0_rd32(nullptr, dev->mhi_base + MHI_CTRL_OFF);
        if (mhi_st != 0xFFFFFFFFu && (mhi_ctrl & MHI_CTRL_RESET_MASK) == 0u && (mhi_st & MHI_STATUS_READY_MASK) != 0u) {
            break;
        }
        IOSleep(5u);
    }
    enuma_wifi_bar0_dump[1] = mhi_st;

    // Wait for QCA6390 to transition PBL (0) -> SBL (1) or AMSS (2).
    uint32_t ee = 0u;
    for (unsigned i = 0u; i < 400u; ++i) {
        ee = qca_bar0_rd32(nullptr, dev->bhi_base + BHI_EXECENV_OFF);
        if (ee == MHI_EE_SBL || ee == MHI_EE_AMSS) break;
        IOSleep(5u);
    }
    dev->exec_env = static_cast<enum mhi_ee>(ee);
    enuma_wifi_diag[5] = ee;

    // Refresh MHI_VER & doorbell offsets once in SBL.
    dev->mhi_ver = qca_bar0_rd32(nullptr, dev->mhi_base + MHI_VER_OFF);
    enuma_wifi_diag[4] = dev->mhi_ver;
    const uint32_t chdboff = qca_bar0_rd32(nullptr, dev->mhi_base + MHI_CHDBOFF_OFF);
    if (chdboff != 0u && chdboff != 0xFFFFFFFFu && chdboff != 0xDEADBEEFu) dev->chdb_base = dev->mhi_base + chdboff;
    const uint32_t erdboff = qca_bar0_rd32(nullptr, dev->mhi_base + MHI_ERDBOFF_OFF);
    if (erdboff != 0u && erdboff != 0xFFFFFFFFu && erdboff != 0xDEADBEEFu) dev->erdb_base = dev->mhi_base + erdboff;
    if (ee != MHI_EE_SBL && ee != MHI_EE_AMSS) return QCA6390_ERR_TIMEOUT;
    return QCA6390_OK;
}

// Step B (Linux ath11k FBC order): BHIe upload full amss20.bin while MHI is already in M0 (SBL).
static int qca_load_amss_bhie(struct qca6390_wifi *dev, const uint8_t *fw, size_t fw_size)
{
    int rc = qca_prepare_fbc_buffers(fw, fw_size);
    if (rc != QCA6390_OK) return rc;

    const uint32_t bhie_off = qca_bar0_rd32(nullptr, dev->mhi_base + MHI_BHIE_OFFSET_REG);
    if (bhie_off != 0u && bhie_off != 0xFFFFFFFFu && bhie_off != 0xDEADBEEFu) {
        dev->bhie_base = dev->mhi_base + bhie_off;
    }
    qca_bar0_wr32(nullptr, dev->bhie_base + BHIE_TXVECADDR_HIGH_OFF, static_cast<uint32_t>(g_fbc_vec.iova >> 32));
    qca_bar0_wr32(nullptr, dev->bhie_base + BHIE_TXVECADDR_LOW_OFF, static_cast<uint32_t>(g_fbc_vec.iova & 0xFFFFFFFFu));
    qca_bar0_wr32(nullptr, dev->bhie_base + BHIE_TXVECSIZE_OFF, static_cast<uint32_t>(g_fbc_vec_bytes));
    __asm__ volatile("dsb sy" ::: "memory");
    qca_bar0_wr32(nullptr, dev->bhie_base + BHIE_TXVECDB_OFF, 2u);

    uint32_t bhie_st = 0u;
    for (unsigned i = 0u; i < 600u; ++i) {
        bhie_st = qca_bar0_rd32(nullptr, dev->bhie_base + BHIE_TXVECSTATUS_OFF);
        if (bhie_st == 0xFFFFFFFFu || (bhie_st & 0x3FFFFFFFu) != 2u) {
            IOSleep(5u);
            continue;
        }
        const uint32_t code = bhie_st >> BHIE_TXVECSTATUS_STATUS_SHIFT;
        if (code == 2u) break; // BHIE_TXVECSTATUS_STATUS_XFER_COMPL = 0x02
        if (code == 3u) {      // BHIE_TXVECSTATUS_STATUS_ERROR = 0x03
            enuma_wifi_bar0_dump[7] = bhie_st;
            return QCA6390_ERR_IO;
        }
        IOSleep(5u);
    }
    enuma_wifi_bar0_dump[7] = bhie_st;
    if ((bhie_st >> BHIE_TXVECSTATUS_STATUS_SHIFT) != 2u) return QCA6390_ERR_TIMEOUT;
    return QCA6390_OK;
}

static int wifi_send_wmi_cmd(struct qca6390_wifi *dev, const uint8_t *wmi_cmd, size_t wmi_len)
{
    if (!dev || !wmi_cmd || wmi_len == 0u || wmi_len > (QCA6390_CE_TX_SLOT_SIZE - 8u)) return QCA6390_ERR_PARAM;
    if (!dev->htc.ready || !dev->ce_wmi_tx.ring.cpu) return QCA6390_ERR_IO;
    const size_t slot_sz = QCA6390_CE_TX_SLOT_SIZE;
    const size_t pool_bytes = static_cast<size_t>(QCA6390_CE_SRC_RING_NELEM) * slot_sz;
    if (!dev->wmi_tx_buf.cpu) {
        int rc = qca_dma_alloc(nullptr, pool_bytes, &dev->wmi_tx_buf);
        if (rc != QCA6390_OK || !dev->wmi_tx_buf.cpu) return QCA6390_ERR_NOMEM;
    }

    uint8_t pkt[QCA6390_CE_TX_SLOT_SIZE];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = dev->htc.wmi_eid;
    pkt[1] = 0u;
    pkt[2] = static_cast<uint8_t>(wmi_len & 0xFFu);
    pkt[3] = static_cast<uint8_t>((wmi_len >> 8) & 0xFFu);
    memcpy(pkt + 8u, wmi_cmd, wmi_len);

    const size_t total_len = 8u + wmi_len;
    size_t slot_off = 0u;
    if (dev->ce_wmi_tx.nentries > 0u &&
        dev->wmi_tx_buf.size >= static_cast<size_t>(dev->ce_wmi_tx.nentries) * slot_sz) {
        slot_off = static_cast<size_t>(dev->ce_wmi_tx.hp & (dev->ce_wmi_tx.nentries - 1u)) * slot_sz;
    }
    uint8_t *slot_cpu = static_cast<uint8_t *>(dev->wmi_tx_buf.cpu) + slot_off;
    memcpy(slot_cpu, pkt, total_len);
    dma_cache_clean_inval(slot_cpu, total_len);
    return qca6390_ce_send(dev, &dev->ce_wmi_tx, dev->wmi_tx_buf.iova + slot_off,
                           static_cast<uint16_t>(total_len), dev->htc.wmi_eid);
}

static void wifi_update_htc_diag(const struct qca6390_wifi *dev)
{
    if (!dev) return;
    enuma_wifi_bar0_dump[3] = (static_cast<uint32_t>(dev->qmi.mem_seg_count) << 24) |
                              ((dev->qmi.ind_count & 0xFFu) << 16) |
                              (static_cast<uint32_t>(dev->qmi.fail_state) << 8) |
                              ((static_cast<uint32_t>(dev->htc.stage) & 0x0Fu) << 4) |
                              ((dev->wmi_ready >= 2u ? 1u : 0u) << 2) |
                              ((dev->wmi_ready >= 1u ? 1u : 0u) << 1) |
                              (dev->htc.ready ? 1u : 0u);
}

static void wifi_send_wmi_init(struct qca6390_wifi *dev)
{
    if (!dev || !dev->htc.ready || g_wmi_init_sent) return;
    uint8_t wmi_cmd[160];
    size_t wmi_len = 0u;
    if (qca6390_wmi_tlv_encode_init(wmi_cmd, sizeof(wmi_cmd), &wmi_len, 1u) == QCA6390_OK) {
        (void)wifi_send_wmi_cmd(dev, wmi_cmd, wmi_len);
    }
    g_wmi_init_sent = true;
}

static void wifi_send_wmi_vdev_and_scan(struct qca6390_wifi *dev, const uint8_t mac[6])
{
    if (!dev || !dev->htc.ready || g_wmi_vdev_sent) return;
    uint8_t wmi_cmd[160];
    size_t wmi_len = 0u;
    if (qca6390_wmi_tlv_encode_vdev_create(wmi_cmd, sizeof(wmi_cmd), &wmi_len, 0u, mac) == QCA6390_OK) {
        (void)wifi_send_wmi_cmd(dev, wmi_cmd, wmi_len);
    }
    (void)qca6390_dp_init(dev);
    if (qca6390_wmi_tlv_encode_start_scan(wmi_cmd, sizeof(wmi_cmd), &wmi_len, g_scan_id++, 0u, 0u) == QCA6390_OK) {
        (void)wifi_send_wmi_cmd(dev, wmi_cmd, wmi_len);
    }
    g_wmi_vdev_sent = true;
}

static void wifi_post_qmi_wmi_bringup(struct qca6390_wifi *dev)
{
    if (!dev || dev->qmi.state != QMI_WLFW_STATE_READY || dev->htc.ready) return;

    // 1. Program real QCA6390 CE0/CE1/CE2/CE3 SRNG hardware registers & post RX buffers.
    if (qca6390_ce_setup_pipes(dev) != QCA6390_OK) {
        return;
    }
    wifi_update_htc_diag(dev);

    // 2. Real HTC handshake on CE1/CE0 (READY -> CONNECT_SERVICE(WMI) -> RESP -> SETUP_COMPLETE_EX).
    // Never hardcode dev->htc.ready = 1; do NOT send WMI_INIT here — wifi_worker() polls CE2/CE1
    // for WMI_SERVICE_READY_EVENTID first before sending WMI_INIT_CMDID.
    (void)qca6390_htc_handshake(dev, 200u);
    wifi_update_htc_diag(dev);
}

static int wifi_tx_cb(void *ctx, const uint8_t *frame, size_t len)
{
    struct qca6390_wifi *dev = static_cast<struct qca6390_wifi *>(ctx);
    if (!dev || !dev->dp.initialized) return QCA6390_ERR_IO;
    return qca6390_dp_tx_submit(dev, frame, len, 0u);
}

static void wifi_scan_cb(void *ctx)
{
    struct qca6390_wifi *dev = static_cast<struct qca6390_wifi *>(ctx);
    if (!dev || !dev->htc.ready) return;
    (void)qca6390_wmi_trigger_scan(dev, g_scan_id++, 0u);
}

static void wifi_assoc_cb(void *ctx, const struct enuma_wifi_assoc_req *req)
{
    struct qca6390_wifi *dev = static_cast<struct qca6390_wifi *>(ctx);
    if (!dev || !req) return;

    memset(&g_wpa2, 0, sizeof(g_wpa2));
    memcpy(g_wpa2.aa, req->bssid, 6u);
    memcpy(g_wpa2.spa, kFallbackMac, 6u);
    if (req->is_wpa2 && req->key_len > 0u) {
        qca6390_wpa2_derive_pmk(reinterpret_cast<const char *>(req->key), req->key_len,
                                req->ssid, req->ssid_len, g_wpa2.pmk);
    }

    if (!dev->htc.ready) return;

    uint8_t cmd[96];
    size_t cmd_len = 0u;
    if (qca6390_wmi_encode_peer_create(cmd, sizeof(cmd), &cmd_len, 0u, req->bssid) == QCA6390_OK) {
        (void)wifi_send_wmi_cmd(dev, cmd, cmd_len);
    }
    if (qca6390_wmi_encode_vdev_start(cmd, sizeof(cmd), &cmd_len, 0u, 2412u,
                                      req->ssid, req->ssid_len) == QCA6390_OK) {
        (void)wifi_send_wmi_cmd(dev, cmd, cmd_len);
    }
    if (qca6390_wmi_encode_peer_assoc(cmd, sizeof(cmd), &cmd_len, 0u, req->bssid,
                                      1u, 2412u, req->is_wpa2 ? 1 : 0) == QCA6390_OK) {
        (void)wifi_send_wmi_cmd(dev, cmd, cmd_len);
    }
    if (qca6390_wmi_encode_vdev_up(cmd, sizeof(cmd), &cmd_len, 0u, 1u, req->bssid) == QCA6390_OK) {
        (void)wifi_send_wmi_cmd(dev, cmd, cmd_len);
    }
}

static void wifi_disassoc_cb(void *ctx)
{
    struct qca6390_wifi *dev = static_cast<struct qca6390_wifi *>(ctx);
    memset(&g_wpa2, 0, sizeof(g_wpa2));
    if (!dev || !dev->htc.ready) return;

    uint8_t cmd[32];
    size_t cmd_len = 0u;
    if (qca6390_wmi_encode_vdev_down(cmd, sizeof(cmd), &cmd_len, 0u) == QCA6390_OK) {
        (void)wifi_send_wmi_cmd(dev, cmd, cmd_len);
    }
}

static void wifi_update_er_diag(const struct qca6390_wifi *dev)
{
    if (!dev) return;
    // Pack MHI ER0/ER1 live telemetry into enuma_wifi_bar0_dump[6] (COM4 iatu0=0xMM_EE_R0_R1):
    // [31:24]=m0_ev_seen, [23:16]=ee_ev_seen, [15:8]=er_rp_idx[0], [7:0]=er_rp_idx[1].
    enuma_wifi_bar0_dump[6] = ((static_cast<uint32_t>(dev->m0_ev_seen & 1u)) << 24) |
                              ((static_cast<uint32_t>(dev->ee_ev_seen & 1u)) << 16) |
                              ((dev->er_rp_idx[0] & 0xFFu) << 8) |
                              (dev->er_rp_idx[1] & 0xFFu);
    if (dev->ctrl_seg.cpu) {
        const volatile struct mhi_chan_ctxt *chans =
            reinterpret_cast<const volatile struct mhi_chan_ctxt *>(
                static_cast<const uint8_t *>(dev->ctrl_seg.cpu) + QCA6390_CTRL_SEG_CHAN_OFF);
        // Pack IPCR channel CHCFG (CH21[31:16] | CH20[15:0]) into enuma_wifi_bar0_dump[7] (COM4 rc_cmd).
        enuma_wifi_bar0_dump[7] = ((chans[MHI_CHAN_IPCR_IN].chcfg & 0xFFFFu) << 16) |
                                  (chans[MHI_CHAN_IPCR_OUT].chcfg & 0xFFFFu);
    }
}

static void wifi_worker(void *, wait_result_t)
{
    // Let early boot & USB CDC-ACM initialize first.
    IOSleep(12000u);
    enuma_wifi_diag[0] = 1u;
    g_win.parf_map       = map_phys_window(SM8250_PCIE0_PARF_PHYS, SM8250_PCIE0_PARF_SIZE, &g_win.parf);
    g_win.phy_map        = map_phys_window(SM8250_PCIE0_PHY_PHYS, SM8250_PCIE0_PHY_SIZE, &g_win.phy);
    g_win.dm_core_map    = map_phys_window(SM8250_PCIE0_DM_CORE_PHYS, SM8250_PCIE0_DM_CORE_SIZE, &g_win.dm_core);
    g_win.elbi_map       = map_phys_window(SM8250_PCIE0_ELBI_PHYS, SM8250_PCIE0_ELBI_SIZE, &g_win.elbi);
    g_win.iatu_map       = map_phys_window(SM8250_PCIE0_IATU_PHYS, SM8250_PCIE0_IATU_SIZE, &g_win.iatu);
    g_win.conf_map       = map_phys_window(SM8250_PCIE0_CONF_PHYS, SM8250_PCIE0_CONF_SIZE, &g_win.conf);
    g_win.mem_map        = map_phys_window(SM8250_PCIE0_MEM_PHYS, ENUMA_WIFI_BAR0_MAP_SIZE, &g_win.mem);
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
        enuma_wifi_diag[1] = static_cast<uint32_t>(SM8250_PCIE_ERR_IO);
        IOLog("enuma wifi: MMIO map failed\n");
        unmap_all_windows();
        return;
    }

    static const struct sm8250_pcie_ops pcie_ops = {
        nullptr, pcie_mmio_rd32, pcie_mmio_wr32,
        pcie_gpio_set, pcie_clock_enable, pcie_regulator_enable, pcie_delay_us,
    };

    // Read-only verify UEFI ArmSmmuDetachLib routed PCIe0 SID 0x1C00/0x1C01 -> CBx (SCTLR.M == 0).
    // NEVER write apps-smmu GR0 from XNU EL1 on SM8250 (HYP-protected -> SError)!
    enuma_wifi_diag[0] = 2u;
    g_pcie.ops = &pcie_ops;
    int rc = SM8250_PCIE_ERR_IO;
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
        uint32_t found_cb = 6u;
        for (uint32_t i = 0; i < num_smr; ++i) {
            const uint32_t smr = g_win.smmu[(0x800u + i * 4u) / 4u];
            const uint32_t s2cr = g_win.smmu[(0xC00u + i * 4u) / 4u];
            const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & (1u << 31)) != 0u);
            if (!valid) continue;
            const uint32_t id = smr & id_bits;
            const uint32_t mask = (smr >> 16) & id_bits;
            const bool match_rc = ((id & ~mask) == (SM8250_PCIE0_SMMU_SID_RC & ~mask));
            const bool match_ep = ((id & ~mask) == (SM8250_PCIE0_SMMU_SID_EP & ~mask));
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
            rc = wifi_smmu_cb6_init(found_cb);
        }
    }
    enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
    if (rc != SM8250_PCIE_OK) {
        IOLog("enuma wifi: SMMU SID 0x1C00/0x1C01 pass-through not found rc=%d\n", rc);
        unmap_all_windows();
        return;
    }

    enuma_wifi_diag[0] = 3u;
    rc = sm8250_pcie_init(&g_pcie, &pcie_ops);
    enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
    enuma_wifi_diag[4] = g_pcie.init_substep;
    if (rc != SM8250_PCIE_OK) {
        IOLog("enuma wifi: sm8250_pcie_init failed rc=%d sub=0x%08x\n", rc, g_pcie.init_substep);
        unmap_all_windows();
        return;
    }

    enuma_wifi_diag[0] = 4u;
    rc = sm8250_pcie_enumerate_ep(&g_pcie, QCA6390_DEFAULT_BDF,
                                  QCA6390_PCI_VENDOR_ID, QCA6390_PCI_DEVICE_ID);
    enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
    enuma_wifi_diag[2] = g_pcie.ep_vendor_device;
    if (rc != SM8250_PCIE_OK) {
        IOLog("enuma wifi: EP enumerate failed rc=%d id=0x%08x\n", rc, g_pcie.ep_vendor_device);
        unmap_all_windows();
        return;
    }

    enuma_wifi_diag[0] = 5u;
    rc = sm8250_pcie_enable_ep_bar0_and_msi(&g_pcie, QCA6390_DEFAULT_BDF,
                                            SM8250_PCIE0_MEM_PHYS,
                                            kWifiMsiSinkIova,
                                            SM8250_PCIE0_MSI_SPI_BASE);
    enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
    enuma_wifi_diag[3] = g_pcie.ep_bar0_size;
    if (rc != SM8250_PCIE_OK) {
        IOLog("enuma wifi: BAR0/MSI config failed rc=%d\n", rc);
        unmap_all_windows();
        return;
    }

    static const struct qca6390_bus_ops wifi_ops = {
        nullptr, qca_bar0_rd32, qca_bar0_wr32, qca_dma_alloc, qca_dma_free, qca_delay_ms,
    };

    enuma_wifi_diag[0] = 6u;
    // Wake QCA6390 PCIe local domain (ath11k_pci_force_wake: PCIE_SOC_WAKE_PCIE_LOCAL_REG = 0x3004).
    // Do NOT trigger PCIE_SOC_GLOBAL_RESET on a freshly powered-on PBL (MHI_VER==0xdeadbeef is normal in PBL).
    qca_bar0_wr32(nullptr, 0x3004u, 1u);
    IOSleep(20u);
    enuma_wifi_bar0_dump[0] = qca_bar0_rd32(nullptr, 0x0000u);
    enuma_wifi_bar0_dump[1] = qca_bar0_rd32(nullptr, 0x0008u);
    enuma_wifi_bar0_dump[2] = qca_bar0_rd32(nullptr, 0x0028u);
    enuma_wifi_bar0_dump[3] = qca_bar0_rd32(nullptr, 0x0048u);
    enuma_wifi_bar0_dump[4] = qca_bar0_rd32(nullptr, 0x0100u);
    enuma_wifi_bar0_dump[5] = qca_bar0_rd32(nullptr, 0x0108u);
    enuma_wifi_bar0_dump[6] = pcie_mmio_rd32(nullptr, SM8250_PCIE_SPACE_IATU, 0x0004u);
    enuma_wifi_bar0_dump[7] = pcie_mmio_rd32(nullptr, SM8250_PCIE_SPACE_DM_CORE, 0x0004u);
    rc = qca6390_wifi_init(&g_wifi, &wifi_ops, QCA6390_DEFAULT_MHI_BASE);
    enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
    enuma_wifi_diag[4] = g_wifi.mhi_ver;
    enuma_wifi_diag[5] = static_cast<uint32_t>(g_wifi.exec_env);
    if (rc != QCA6390_OK) {
        IOLog("enuma wifi: qca6390_wifi_init failed rc=%d\n", rc);
        unmap_all_windows();
        return;
    }

    // Linux ath11k FBC boot order:
    // - PBL (0): Step A (BHI SBL -> ee=1) -> MHI M0 power_up (in SBL) -> Step B (BHIe amss20.bin) -> wait EE=AMSS (600)
    // - SBL (1): MHI M0 power_up -> Step B (BHIe amss20.bin) -> wait EE=AMSS (600)
    // - AMSS (2): MHI M0 power_up -> wait EE=AMSS (200)
    const size_t amss_size = static_cast<size_t>(g_qca6390_amss_fw_end - g_qca6390_amss_fw);
    if (g_wifi.exec_env == MHI_EE_PBL) {
        rc = qca_load_sbl_bhi(&g_wifi, g_qca6390_amss_fw, amss_size);
        enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
        if (rc != QCA6390_OK) {
            IOLog("enuma wifi: BHI SBL load failed rc=%d ee=%u\n", rc, static_cast<unsigned>(g_wifi.exec_env));
            qca6390_wifi_deinit(&g_wifi);
            unmap_all_windows();
            return;
        }
    }

    const bool need_bhie = (g_wifi.exec_env == MHI_EE_SBL);

    enuma_wifi_diag[0] = 7u;
    rc = qca6390_mhi_power_up(&g_wifi);
    enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
    enuma_wifi_diag[6] = static_cast<uint32_t>(g_wifi.mhi_state);
    if (rc != QCA6390_OK) {
        enuma_wifi_bar0_dump[1] = qca_bar0_rd32(nullptr, g_wifi.mhi_base + MHI_STATUS_OFF);
        enuma_wifi_bar0_dump[2] = g_win.smmu[(g_arena.cb_off + 0x58u) / 4u]; // CB6_FSR
        IOLog("enuma wifi: qca6390_mhi_power_up failed rc=%d\n", rc);
        qca6390_wifi_deinit(&g_wifi);
        unmap_all_windows();
        return;
    }

    if (need_bhie) {
        rc = qca_load_amss_bhie(&g_wifi, g_qca6390_amss_fw, amss_size);
        enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
        if (rc != QCA6390_OK) {
            IOLog("enuma wifi: BHIe AMSS load failed rc=%d ee=%u\n", rc, static_cast<unsigned>(g_wifi.exec_env));
            qca6390_wifi_deinit(&g_wifi);
            unmap_all_windows();
            return;
        }
    }

    enuma_wifi_diag[0] = 8u;
    enuma_wifi_bar0_dump[4] = 0u;
    enuma_wifi_bar0_dump[5] = 0u;
    // Wait for QCA6390 AMSS MHI_EV_TYPE_EE (0x40, MHI_EE_AMSS) on ER0 before starting IPCR channels
    // (matches Linux mhi_process_ctrl_ev_ring -> DEV_ST_TRANSITION_MISSION_MODE -> mhi_prepare_channel).
    (void)qca6390_mhi_wait_ee(&g_wifi, MHI_EE_AMSS, need_bhie ? 600u : 200u);
    enuma_wifi_diag[5] = static_cast<uint32_t>(g_wifi.exec_env);
    wifi_update_er_diag(&g_wifi);
    rc = qca6390_mhi_setup_ipcr_rings(&g_wifi);
    if (rc == QCA6390_OK) {
        rc = qca6390_mhi_start_channel(&g_wifi, MHI_CHAN_IPCR_OUT);
        wifi_update_er_diag(&g_wifi);
    }
    if (rc == QCA6390_OK) {
        rc = qca6390_mhi_start_channel(&g_wifi, MHI_CHAN_IPCR_IN);
        wifi_update_er_diag(&g_wifi);
    }
    if (rc != QCA6390_OK) {
        const uint32_t live_mhi_st = qca_bar0_rd32(nullptr, g_wifi.mhi_base + MHI_STATUS_OFF);
        enuma_wifi_diag[6] = (live_mhi_st & MHI_STATUS_STATE_MASK) >> MHI_STATUS_STATE_SHIFT;
        // Preserve exact first-attempt pre-command MHISTATUS, last ER0 event dwords, and live MHISTATUS.
        enuma_wifi_bar0_dump[1] = g_wifi.pre_cmd_mhi_st;
        enuma_wifi_bar0_dump[2] = g_wifi.last_er0_dw0;
        enuma_wifi_bar0_dump[3] = g_wifi.last_er0_dw1;
        // Encode failed START_CHAN channel ID [23:16] & exact MHI completion code [7:0] (0xFF = no CMD event).
        enuma_wifi_bar0_dump[4] = ((g_wifi.last_cmd_chan & 0xFFu) << 16) | (g_wifi.last_cmd_cc & 0xFFu);
        enuma_wifi_bar0_dump[5] = live_mhi_st;
        wifi_update_er_diag(&g_wifi);
    }
    if (rc == QCA6390_OK) rc = qca6390_mhi_post_ipcr_rx_bufs(&g_wifi);

    const size_t m3_size = static_cast<size_t>(g_qca6390_m3_fw_end - g_qca6390_m3_fw);
    const size_t m3_alloc = (m3_size > 0u) ? ((m3_size + 4095u) & ~4095u) : 0x40000u;
    if (rc == QCA6390_OK) {
        rc = qca_dma_alloc(nullptr, m3_alloc, &g_msa_buf);
    }
    if (rc == QCA6390_OK) {
        if (m3_size > 0u && g_msa_buf.cpu) {
            memcpy(g_msa_buf.cpu, g_qca6390_m3_fw, m3_size);
            dma_cache_clean_inval(g_msa_buf.cpu, m3_alloc);
        }
        qca6390_qmi_wlfw_init(&g_wifi.qmi, 0u, 0u, g_msa_buf.iova, static_cast<uint32_t>(m3_size));
    }

    uint8_t hello_pkt[64];
    size_t hello_len = 0u;
    if (rc == QCA6390_OK) rc = qca6390_qrtr_encode_hello(hello_pkt, sizeof(hello_pkt), &hello_len, 1u);
    if (rc == QCA6390_OK) rc = qca6390_mhi_send_ipcr(&g_wifi, hello_pkt, hello_len);

    if (rc == QCA6390_OK) {
        // Poll IPCR_IN (ER1) in a bounded loop (~4s max idle) for QRTR HELLO + NEW_SERVER(0x45) and QMI WLFW progress.
        // Do NOT touch CE BAR0 remap before QMI WLFW reaches READY!
        uint32_t qrtr_rx_cnt = 0u;
        unsigned idle_polls = 0u;
        unsigned rx_guard = 0u;
        enuma_wifi_bar0_dump[4] = 0u;
        enuma_wifi_bar0_dump[5] = static_cast<uint32_t>(g_wifi.qmi.state);
        while (idle_polls < 800u && rx_guard < 512u) {
            size_t rx_len = 0u;
            int rx_rc = qca6390_mhi_poll_ipcr_rx(&g_wifi, g_wifi_rx_buf, sizeof(g_wifi_rx_buf), &rx_len);
            if (rx_rc == QCA6390_OK) {
                qrtr_rx_cnt++;
                rx_guard++;
                idle_polls = 0u;
                const size_t bdf_len = static_cast<size_t>(g_qca6390_bdf_fw_end - g_qca6390_bdf_fw);
                (void)qca6390_wlfw_step_rx(&g_wifi, g_wifi_rx_buf, rx_len, g_qca6390_bdf_fw, bdf_len);
                enuma_wifi_bar0_dump[2] = (static_cast<uint32_t>(g_wifi.qmi.last_rx_msg_id) << 16) |
                                          static_cast<uint32_t>(g_wifi.qmi.last_qmi_err);
                enuma_wifi_bar0_dump[3] = (static_cast<uint32_t>(g_wifi.qmi.mem_seg_count) << 24) |
                                          ((g_wifi.qmi.ind_count & 0xFFu) << 16) |
                                          (static_cast<uint32_t>(g_wifi.qmi.fail_state) << 8) |
                                          (g_wifi.htc.ready ? 1u : 0u);
                enuma_wifi_bar0_dump[4] = (qrtr_rx_cnt << 16) | (g_wifi.qmi.wlfw_port & 0xFFFFu);
                enuma_wifi_bar0_dump[5] = static_cast<uint32_t>(g_wifi.qmi.state);
                if (g_wifi.qmi.state == QMI_WLFW_STATE_READY || g_wifi.qmi.state == QMI_WLFW_STATE_ERROR) {
                    break;
                }
            } else {
                struct mhi_ring_elem ev0;
                if (qca6390_mhi_poll_event(&g_wifi, 0u, &ev0) == QCA6390_OK) {
                    g_wifi.last_er0_dw0 = ev0.dword[0];
                    g_wifi.last_er0_dw1 = ev0.dword[1];
                }
                IOSleep(10u);
                idle_polls++;
            }
        }
        if (g_wifi.qmi.state != QMI_WLFW_STATE_READY) {
            enuma_wifi_bar0_dump[0] = qca_bar0_rd32(nullptr, g_wifi.mhi_base + MHI_STATUS_OFF);
            enuma_wifi_bar0_dump[1] = g_wifi.last_er0_dw0;
        }
        enuma_wifi_bar0_dump[2] = (static_cast<uint32_t>(g_wifi.qmi.last_rx_msg_id) << 16) |
                                  static_cast<uint32_t>(g_wifi.qmi.last_qmi_err);
        enuma_wifi_bar0_dump[3] = (static_cast<uint32_t>(g_wifi.qmi.mem_seg_count) << 24) |
                                  ((g_wifi.qmi.ind_count & 0xFFu) << 16) |
                                  (static_cast<uint32_t>(g_wifi.qmi.fail_state) << 8) |
                                  (g_wifi.htc.ready ? 1u : 0u);
        enuma_wifi_bar0_dump[4] = (qrtr_rx_cnt << 16) | (g_wifi.qmi.wlfw_port & 0xFFFFu);
        enuma_wifi_bar0_dump[5] = static_cast<uint32_t>(g_wifi.qmi.state);
        wifi_update_er_diag(&g_wifi);
    }
    enuma_wifi_diag[1] = static_cast<uint32_t>(rc);
    if (rc == QCA6390_OK) {
        if (g_wifi.qmi.state == QMI_WLFW_STATE_READY) {
            wifi_post_qmi_wmi_bringup(&g_wifi);
            wifi_update_htc_diag(&g_wifi);
        }
        enuma_wifi_net_set_scan_cb(wifi_scan_cb, &g_wifi);
        enuma_wifi_net_set_assoc_cb(wifi_assoc_cb, wifi_disassoc_cb, &g_wifi);
        enuma_wifi_net_set_tx_cb(wifi_tx_cb, &g_wifi);
        enuma_wifi_diag[7] = 1u;
        uint32_t net_force = 0u;
        PE_parse_boot_argn("enuma-wifi-net", &net_force, sizeof(net_force));
        if (net_force >= 1u || g_wifi.qmi.state == QMI_WLFW_STATE_READY) {
            enuma_wifi_net_start(kFallbackMac);
        }
        IOLog("enuma wifi: QCA6390 M0/IPCR/QRTR ready (ver=0x%08x ee=%u msa=0x%llx htc=%d stg=%u)\n",
              g_wifi.mhi_ver, static_cast<unsigned>(g_wifi.exec_env),
              static_cast<unsigned long long>(g_msa_buf.iova), g_wifi.htc.ready,
              static_cast<unsigned>(g_wifi.htc.stage));

        // Keep wifi_worker() alive as a bounded RX/event polling loop for CE1 (HTC) & CE2 (WMI) + DP RX.
        if (g_wifi.ce_hw_ready) {
            uint8_t last_stage = g_wifi.htc.stage;
            uint8_t last_wmi_rdy = g_wifi.wmi_ready;
            for (;;) {
                int any_scan_update = 0;

                // Bounded CE1 (HTC / HTT RX) poll.
                for (unsigned burst = 0u; burst < 8u; ++burst) {
                    size_t rx_len = 0u;
                    if (qca6390_ce_poll_rx(&g_wifi, &g_wifi.ce_htc_rx,
                                           g_ce_rx_buf, sizeof(g_ce_rx_buf), &rx_len) != QCA6390_OK) {
                        break;
                    }
                    if (!g_wifi.htc.ready) {
                        (void)qca6390_htc_step_rx(&g_wifi, g_ce_rx_buf, rx_len);
                    } else if (rx_len > 8u && g_ce_rx_buf[0] == g_wifi.htc.wmi_eid) {
                        const uint16_t payload_len =
                            static_cast<uint16_t>(g_ce_rx_buf[2]) |
                            (static_cast<uint16_t>(g_ce_rx_buf[3]) << 8);
                        if (payload_len != 0u && (8u + static_cast<size_t>(payload_len)) <= rx_len) {
                            int updated = 0;
                            (void)qca6390_wmi_handle_event(&g_wifi, g_ce_rx_buf + 8u, payload_len,
                                                           &g_scan_cache, &updated);
                            if (updated) any_scan_update = 1;
                        }
                    }
                }

                // Bounded CE2 (WMI RX) poll.
                for (unsigned burst = 0u; burst < 8u; ++burst) {
                    size_t rx_len = 0u;
                    if (qca6390_ce_poll_rx(&g_wifi, &g_wifi.ce_wmi_rx,
                                           g_ce_rx_buf, sizeof(g_ce_rx_buf), &rx_len) != QCA6390_OK) {
                        break;
                    }
                    if (!g_wifi.htc.ready) {
                        // Belt-and-suspenders fallback in case target delivers HTC control on CE2.
                        (void)qca6390_htc_step_rx(&g_wifi, g_ce_rx_buf, rx_len);
                    } else if (rx_len > 8u) {
                        const uint16_t payload_len =
                            static_cast<uint16_t>(g_ce_rx_buf[2]) |
                            (static_cast<uint16_t>(g_ce_rx_buf[3]) << 8);
                        if (payload_len != 0u && (8u + static_cast<size_t>(payload_len)) <= rx_len) {
                            int updated = 0;
                            (void)qca6390_wmi_handle_event(&g_wifi, g_ce_rx_buf + 8u, payload_len,
                                                           &g_scan_cache, &updated);
                            if (updated) any_scan_update = 1;
                        }
                    }
                }

                // Drive WMI_SERVICE_READY -> WMI_INIT_CMDID -> WMI_READY -> VDEV_CREATE + START_SCAN.
                if (g_wifi.htc.ready && g_wifi.wmi_ready >= 1u && !g_wmi_init_sent) {
                    wifi_send_wmi_init(&g_wifi);
                }
                if (g_wifi.htc.ready && g_wifi.wmi_ready >= 2u && !g_wmi_vdev_sent) {
                    wifi_send_wmi_vdev_and_scan(&g_wifi, kFallbackMac);
                }

                if (any_scan_update && g_scan_cache.count > 0u) {
                    enuma_wifi_net_update_scan_results(g_scan_cache.entries, g_scan_cache.count);
                }

                // Bounded DP RX poll (Ethernet / EAPOL frames once data path is initialized).
                if (g_wifi.dp.initialized) {
                    for (unsigned burst = 0u; burst < 4u; ++burst) {
                        size_t rx_len = 0u;
                        if (qca6390_dp_rx_poll(&g_wifi, g_ce_rx_buf, sizeof(g_ce_rx_buf), &rx_len) != QCA6390_OK) {
                            break;
                        }
                        if (rx_len >= QCA6390_DP_FRAME_MIN) {
                            (void)qca6390_dp_dispatch_rx(&g_wifi, g_ce_rx_buf, rx_len, &g_wpa2);
                            enuma_wifi_net_rx(g_ce_rx_buf, rx_len);
                        }
                    }
                }

                if (g_wifi.htc.stage != last_stage || g_wifi.wmi_ready != last_wmi_rdy) {
                    last_stage = g_wifi.htc.stage;
                    last_wmi_rdy = g_wifi.wmi_ready;
                    wifi_update_htc_diag(&g_wifi);
                }

                IOSleep(10u);
            }
        }
    } else {
        IOLog("enuma wifi: IPCR/QRTR setup failed rc=%d pre_st=0x%08x er0=(0x%08x,0x%08x) cmd_ch=%u cc=0x%02x\n",
              rc, g_wifi.pre_cmd_mhi_st, g_wifi.last_er0_dw0, g_wifi.last_er0_dw1,
              g_wifi.last_cmd_chan, g_wifi.last_cmd_cc);
        if (g_msa_buf.cpu) qca_dma_free(nullptr, &g_msa_buf);
        qca6390_wifi_deinit(&g_wifi);
        unmap_all_windows();
    }
}

}  // namespace

extern "C" void enuma_wifi_start(void)
{
    static bool started = false;
    if (started) return;
    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("enuma-wifi", &mode, sizeof(mode)) || mode < 1u)
        return;
    started = true;
    thread_t thread = nullptr;
    if (kernel_thread_start(wifi_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    }
}

extern "C" int enuma_wifi_is_ready(void)
{
    return (enuma_wifi_diag[7] != 0u) ? 1 : 0;
}
