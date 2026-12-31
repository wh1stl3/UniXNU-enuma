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
#include "Sdx55QmiLoc.h"
#include "Sdx55Tftp.h"
#include "../audio/J716fFat16.h"
#include "../AppsSmmuLock.h"
#include "../EnumaSpmiLock.h"
#include "QcomBaseband.h"
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));
}

#define ENUMA_BB_BAR0_MAP_SIZE   0x00100000ULL
#define ENUMA_BB_QRTR_LOCAL_NODE 1u
#define ENUMA_BB_RMTFS_PART_SZ   0x200000u  // 2 MiB volatile RAM backing per EFS partition (ZERO UFS access)
#define ENUMA_BB_RMTFS_SHARED_SZ 0x100000u  // 1 MiB shared DMA buffer (fits single kBbChunkBytes arena slot)

extern "C" {
// [0]=stage (1=mmio,2=smmu,3=pcie2_init,4=ep_enum,5=bar0_msi,6=mhi_init,7=mhi_m0_rmtfs,8=ipcr_qrtr)
// [1]=last_rc, [2]=ep_vid_did, [3]=bar0_size,
// [4]=mhi_ver, [5]=exec_env, [6]=mhi_state, [7]=qrtr_ready
volatile uint32_t enuma_baseband_diag[8] = {};
// [0]=bhi_base, [1]=vfs_rc, [2]=fat_rc, [3]=last_bhi_status, [4]=last_bhi_errcode, [5]=cb7_fsr, [6]=sahara_imgs, [7]=last_req_id
volatile uint32_t enuma_baseband_bhi_diag[8] = {};
// [0]=pbl_mhi_st, [1]=cfg0, [2]=data_base, [3]=rst_flags, [4]=last_chan, [5]=last_cc, [6]=hello_done, [7]=(rx<<16)|tx
volatile uint32_t enuma_baseband_mhi_diag[8] = {};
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
static struct sdx55_loc_fsm g_loc_fsm = {};
static struct sdx55_probe_summary g_probe_sum = {};
static struct sdx55_qrtr_server g_loc_srv = {};
static struct sdx55_qrtr_server g_dms_srv = {};
static struct sdx55_qrtr_server g_nas_srv = {};
static struct sdx55_qrtr_server g_pdc_srv = {};
static uint16_t g_loc_txn = 1u;
static uint16_t g_probe_txn = 10u;
static volatile uint32_t g_bb_qrtr_active = 0u;
static volatile uint32_t g_bb_online_req = 0u;
static volatile uint32_t g_bb_pdc_act_req = 0u; /* 1=HW, 2=SW, 3=HW+SW */
static volatile uint32_t g_bb_auto_online_done = 0u;
static volatile uint32_t g_loc_pending_req_mask = 0u; /* bit0=acquire, bit1=release */
static volatile int g_loc_pending_disp = -1; /* 0=off, 1=on, -1=none */
static struct sdx55_dma_buf g_rmtfs_shared = {};
static uint8_t *g_rmtfs_ram_parts[SDX55_RMTFS_PART_COUNT] = {};
static uint8_t g_bb_rx_buf[4096] = {};
static uint8_t g_bb_tx_buf[4096] = {};
static uint8_t g_rmtfs_resp_buf[1024] = {};
static IOLock *g_ip_hw0_tx_lock = nullptr;
static IOLock *g_mhi_lock = nullptr; /* Lock order: g_ip_hw0_tx_lock (outer) -> g_mhi_lock (inner) */
static uint32_t g_rmtfs_seed_bytes[SDX55_RMTFS_PART_COUNT] = {};
static uint8_t g_ip_hw0_tx_buf[4096] = {};
static uint8_t g_ip_hw0_rx_buf[SDX55_QMAP_MAX_PKT_SIZE] = {};
static volatile uint32_t g_ip_hw0_ready = 0u;
static volatile int32_t g_ip_hw0_rc = -1;
static volatile uint32_t g_data_tx_pkts = 0u;
static volatile uint32_t g_data_tx_err = 0u;
static volatile uint32_t g_data_rx_pkts = 0u;
static volatile uint32_t g_data_rx_err = 0u;
static volatile uint32_t g_sahara_retries = 0u;
static bool g_rmtfs_inited = false;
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

struct Pmx55SpmiCtx {
    volatile uint32_t *obs;
    volatile uint32_t *chnl;
};

static bool pmx55_spmi_wait(volatile uint32_t *base)
{
    IODelay(5u);
    for (unsigned i = 0u; i < 20000u; ++i) {
        const uint32_t st = base[0x08u / 4u];
        if (st & 1u) return (st & 0x0Eu) == 0u;
    }
    return false;
}

static int pmx55_spmi_read8(void *ctx, uint8_t reg, uint8_t *out)
{
    auto *sc = static_cast<Pmx55SpmiCtx *>(ctx);
    if (!sc || !sc->obs || !out) return -1;
    sc->obs[0x00u / 4u] = (1u << 27) | (static_cast<uint32_t>(reg) << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    if (!pmx55_spmi_wait(sc->obs)) return -1;
    *out = static_cast<uint8_t>(sc->obs[0x18u / 4u]);
    return 0;
}

static int pmx55_spmi_write8(void *ctx, uint8_t reg, uint8_t val)
{
    auto *sc = static_cast<Pmx55SpmiCtx *>(ctx);
    if (!sc || !sc->chnl) return -1;
    sc->chnl[0x10u / 4u] = val;
    sc->chnl[0x00u / 4u] = (0u << 27) | (static_cast<uint32_t>(reg) << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    return pmx55_spmi_wait(sc->chnl) ? 0 : -1;
}

static void pmx55_spmi_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static int pcie2_pmx55_modem_reset(void *, int hard_reset)
{
    constexpr uint64_t kSpmiCoreBase   = 0x0C440000ULL;
    constexpr uint64_t kSpmiChnlsBase  = 0x0C600000ULL;
    constexpr uint64_t kSpmiObsrvrBase = 0x0E600000ULL;
    constexpr uint64_t kSpmiCnfgBase   = 0x0C40A000ULL;
    constexpr uint32_t kSpmiFeatures   = 0x0004u;
    constexpr uint32_t kSpmiApidMap    = 0x0900u;
    constexpr uint32_t kSpmiCnfgOwn    = 0x0700u;
    constexpr uint32_t kSpmiApidMax    = 512u;

    volatile uint32_t *core = nullptr;
    volatile uint32_t *cnfg = nullptr;
    IOMemoryMap *core_map = map_phys_window(kSpmiCoreBase, 0x2000ULL, &core);
    IOMemoryMap *cnfg_map = map_phys_window(kSpmiCnfgBase, 0x1000ULL, &cnfg);
    if (!core_map || !cnfg_map || !core || !cnfg) {
        if (cnfg_map) cnfg_map->release();
        if (core_map) core_map->release();
        IOLog("enuma bb: PMX55 SPMI core/cnfg map failed\n");
        return SM8250_PCIE2_ERR_IO;
    }

    const uint32_t ver = core[0];
    uint32_t apids = core[kSpmiFeatures / 4u] & 0x7FFu;
    if (apids > kSpmiApidMax) apids = kSpmiApidMax;
    int matched = -1;
    if (ver >= 0x50000000u && ver < 0x70000000u && apids > 0u) {
        for (uint32_t i = 0u; i < apids; ++i) {
            const uint32_t m = core[(kSpmiApidMap + 4u * i) / 4u];
            if (m == 0u) continue;
            // HARD SAFETY INVARIANT: match ONLY PPID 0x0808 (PMX55 USID=8 PID=8), NEVER 0x008!
            if (((m >> 8) & 0xFFFu) != SM8250_PMX55_PON_PPID) continue;
            const uint32_t owner = cnfg[(kSpmiCnfgOwn + 4u * i) / 4u] & 7u;
            if (owner == 0u) {
                matched = static_cast<int>(i);
                break;
            }
        }
    }
    cnfg_map->release();
    core_map->release();

    if (matched < 0) {
        IOLog("enuma bb: PMX55 PON PPID=0x%03x EE0 APID not found (ver=0x%08x apids=%u)\n",
              SM8250_PMX55_PON_PPID, ver, apids);
        return SM8250_PCIE2_ERR_NODEV;
    }

    const uint64_t obs_phys = kSpmiObsrvrBase + static_cast<uint64_t>(matched) * 0x80ULL;
    const uint64_t chnl_phys = kSpmiChnlsBase + static_cast<uint64_t>(matched) * 0x10000ULL;
    volatile uint32_t *obs = nullptr;
    volatile uint32_t *chnl = nullptr;
    IOMemoryMap *obs_map = map_phys_window(obs_phys, 0x80ULL, &obs);
    IOMemoryMap *chnl_map = map_phys_window(chnl_phys, 0x1000ULL, &chnl);
    if (!obs_map || !chnl_map || !obs || !chnl) {
        if (chnl_map) chnl_map->release();
        if (obs_map) obs_map->release();
        IOLog("enuma bb: PMX55 SPMI obs/chnl map failed apid=%d\n", matched);
        return SM8250_PCIE2_ERR_IO;
    }

    Pmx55SpmiCtx sctx = { obs, chnl };
    const struct sm8250_spmi_reg_ops spmi_ops = {
        &sctx, pmx55_spmi_read8, pmx55_spmi_write8, pmx55_spmi_delay_us,
    };

    uint8_t ptype = 0u, psub = 0u;
    int rc;
    {
        EnumaSpmiLock spmiGuard;
        (void)pmx55_spmi_read8(&sctx, SM8250_PMX55_PON_PERPH_TYPE_OFF, &ptype);
        (void)pmx55_spmi_read8(&sctx, SM8250_PMX55_PON_PERPH_SUBTYPE_OFF, &psub);
        rc = sm8250_pcie2_pmx55_pon_reset(SM8250_PMX55_PON_PPID, &spmi_ops, hard_reset);
    }

    chnl_map->release();
    obs_map->release();

    IOLog("enuma bb: PMX55 PON reset ppid=0x%03x apid=%d type=0x%02x sub=0x%02x hard=%d rc=%d\n",
          SM8250_PMX55_PON_PPID, matched, ptype, psub, hard_reset, rc);
    if (rc == SM8250_PCIE2_OK) {
        if (hard_reset) enuma_baseband_mhi_diag[3] |= 1u;
        IOSleep(hard_reset ? 300u : 150u);
    }
    return rc;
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

static void bb_dma_sync(void *, void *, size_t)
{
    __asm__ volatile("dsb sy" ::: "memory");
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
        // Match SMMU CB7 kDescLeaf (MAIR0[0]=0xFF WB-WA Inner Shareable) + PARF_NO_SNOOP_OVERRIDE=snoop
        // (same proven coherent setup as EnumaWifiDriver.cpp CB6). Avoid kIOMapInhibitCache (Device-nGnRnE)
        // which causes ARM64 mismatched memory attributes and clobbers/misses coherent DMA reads.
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
    const uint32_t tcr  = 0x00803520u; // SH0=IS, ORGN0=WB-WA, IRGN0=WB-WA, EPD1=1, T0SZ=32 (matches EnumaWifiDriver CB6)
    const uint64_t asid_hi = 0xFAULL << 48; // private ASID distinct from CB4 & CB6 (0xFB)
    cb_wr32(0x10u, tcr2);
    cb_wr32(0x30u, tcr);
    cb_wr32(0x20u, static_cast<uint32_t>((pt_pa & kPaMask) & 0xFFFFFFFFULL));
    cb_wr32(0x24u, static_cast<uint32_t>(((pt_pa & kPaMask) | asid_hi) >> 32));
    cb_wr32(0x28u, 0u);
    cb_wr32(0x2Cu, static_cast<uint32_t>(asid_hi >> 32));
    cb_wr32(0x38u, 0x000044FFu); // MAIR0: attr0=WB-WA (0xFF), attr1=NC (0x44)
    cb_wr32(0x3Cu, 0u);
    cb_wr32(0x58u, 0xFFFFFFFFu); // Clear stale FSR
    __asm__ volatile("dsb sy" ::: "memory");
    cb_wr32(0x618u, 0u);         // CB_TLBIALL
    __asm__ volatile("dsb sy" ::: "memory");
    cb_wr32(0x7F0u, 0u);         // CB_TLBSYNC
    __asm__ volatile("dsb sy" ::: "memory");
    bool tlbi_ok = false;
    for (unsigned i = 0; i < 10000u; ++i) {
        if ((cb_rd32(0x7F4u) & 1u) == 0u) {
            tlbi_ok = true;
            break;
        }
        IODelay(1u);
    }
    if (!tlbi_ok) {
        return SM8250_PCIE2_ERR_TIMEOUT;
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
static constexpr size_t kBbSaharaScratchSz = 32768u;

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

static int bb_ufs_read_cb(void *ctx, uint64_t lba4k, uint32_t count4k, uint8_t *dst)
{
    uint32_t lun = *static_cast<const uint32_t *>(ctx);
    if (!&native_ufs_part_read) return J716F_FAT_ERR_IO;
    return native_ufs_part_read(lun, lba4k, count4k, dst) ? J716F_FAT_OK : J716F_FAT_ERR_IO;
}

static bool bb_mount_modem_fat16(J716fFat16Vol *vol, uint32_t *out_lun)
{
    if (!vol || !out_lun || !&native_ufs_part_find || !&native_ufs_part_read) return false;
    uint32_t lun = 0u;
    uint64_t first = 0u, blocks = 0u;
    if (!native_ufs_part_find("modem_a", &lun, &first, &blocks) &&
        !native_ufs_part_find("modem_b", &lun, &first, &blocks)) {
        return false;
    }
    *out_lun = lun;
    return j716f_fat16_mount(vol, bb_ufs_read_cb, out_lun, first, blocks) == J716F_FAT_OK;
}

static const char *bb_sahara_image_name(uint32_t image_id)
{
    switch (image_id) {
    case 6u:  return "apps.mbn";
    case 8u:  return "qdsp6sw.mbn";
    case 16u: return "efs1.bin";
    case 17u: return "efs2.bin";
    case 20u: return "efs3.bin";
    case 21u: return "sbl1.mbn";
    case 23u: return "aop.mbn";
    case 25u: return "tz.mbn";
    case 29u: return "acdb.mbn";
    case 33u: return "hyp.mbn";
    case 34u: return "mdmddr.mbn";
    case 36u: return "multi_image_qti.mbn";
    case 37u: return "multi_image.mbn";
    case 38u: return "xbl_cfg.elf";
    case 40u: return "apdp.mbn";
    case 41u: return "devcfg.mbn";
    case 42u: return "sec.elf";
    default:  return nullptr;
    }
}

static int bb_fat16_load_small_file(const char *name, uint8_t **out_buf, size_t *out_len, size_t max_bytes)
{
    if (!name || !out_buf || !out_len || max_bytes == 0u) return SDX55_ERR_PARAM;
    *out_buf = nullptr;
    *out_len = 0u;
    J716fFat16Vol vol = {};
    uint32_t lun = 0u;
    if (!bb_mount_modem_fat16(&vol, &lun)) return SDX55_ERR_IO;
    char p1[96];
    snprintf(p1, sizeof(p1), "/image/sdx55m/%s", name);
    J716fFat16File f = {};
    if (j716f_fat16_find(&vol, p1, &f) != J716F_FAT_OK) {
        snprintf(p1, sizeof(p1), "/image/%s", name);
        if (j716f_fat16_find(&vol, p1, &f) != J716F_FAT_OK) return SDX55_ERR_IO;
    }
    if (f.size < 4u || f.size > max_bytes) return SDX55_ERR_IO;
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(f.size));
    if (!buf) return SDX55_ERR_NOMEM;
    if (j716f_fat16_read(&vol, &f, 0u, buf, f.size) != J716F_FAT_OK ||
        buf[0] != 0x7Fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') {
        IOFreeData(buf, f.size);
        return SDX55_ERR_IO;
    }
    *out_buf = buf;
    *out_len = f.size;
    return SDX55_OK;
}

struct BbSaharaVfsCtx {
    vnode_t vp;
    uint32_t image_id;
    uint64_t file_size;
    bool open;
    bool use_fat;
    bool use_ufs_efs;
    uint32_t fat_lun;
    uint32_t ufs_lun;
    uint64_t ufs_first;
    uint64_t ufs_blocks;
    J716fFat16Vol fat_vol;
    J716fFat16File fat_file;
};

/* Per-EFS Sahara read telemetry: [0]=id16(efs1), [1]=id17(efs2), [2]=id20(efs3). Zero EFS content logged! */
static uint32_t g_sahara_efs_src[3] = {};     /* 0=unseen, 1=UFS mdm1m9kefs*, 2=VFS/FAT fallback */
static uint32_t g_sahara_efs_reqs[3] = {};
static uint64_t g_sahara_efs_max_end[3] = {};
static uint64_t g_sahara_efs_bytes[3] = {};
static uint8_t g_sahara_efs_blk[4096] = {};

static int bb_sahara_efs_index(uint32_t image_id)
{
    if (image_id == 16u) return 0;
    if (image_id == 17u) return 1;
    if (image_id == 20u) return 2;
    return -1;
}

static const char *bb_sahara_efs_part_name(uint32_t image_id)
{
    if (image_id == 16u) return "mdm1m9kefs1";
    if (image_id == 17u) return "mdm1m9kefs2";
    if (image_id == 20u) return "mdm1m9kefs3";
    return nullptr;
}

static void bb_sahara_vfs_close(BbSaharaVfsCtx *vctx)
{
    if (vctx && vctx->open && !vctx->use_fat && !vctx->use_ufs_efs && vctx->vp != NULLVP) {
        (void)vnode_put(vctx->vp);
    }
    if (vctx) {
        vctx->vp = NULLVP;
        vctx->image_id = 0u;
        vctx->file_size = 0u;
        vctx->open = false;
        vctx->use_fat = false;
        vctx->use_ufs_efs = false;
        vctx->ufs_lun = 0u;
        vctx->ufs_first = 0ULL;
        vctx->ufs_blocks = 0ULL;
    }
}

static int bb_sahara_vfs_read(void *ctx, uint32_t image_id, uint64_t offset, void *buf, size_t len)
{
    auto *vctx = static_cast<BbSaharaVfsCtx *>(ctx);
    if (!vctx || !buf || len == 0u) return SDX55_ERR_PARAM;

    const int efs_idx = bb_sahara_efs_index(image_id);
    if (!vctx->open || vctx->image_id != image_id) {
        bb_sahara_vfs_close(vctx);
        enuma_baseband_bhi_diag[7] = image_id;
        /* Round 3 fix: intercept Sahara EFS IDs 16/17/20 and serve real mdm1m9kefs1/2/3 strictly read-only. */
        if (efs_idx >= 0) {
            const char *part_name = bb_sahara_efs_part_name(image_id);
            uint32_t lun = 0u;
            uint64_t first = 0ULL, blocks = 0ULL;
            if (part_name && &native_ufs_part_find && &native_ufs_part_read &&
                native_ufs_part_find(part_name, &lun, &first, &blocks) != 0 &&
                blocks > 0ULL && blocks <= (8ULL * 1024ULL * 1024ULL / 4096ULL)) {
                vctx->image_id = image_id;
                vctx->ufs_lun = lun;
                vctx->ufs_first = first;
                vctx->ufs_blocks = blocks;
                vctx->file_size = blocks * 4096ULL;
                vctx->use_ufs_efs = true;
                vctx->open = true;
                __atomic_store_n(&g_sahara_efs_src[efs_idx], 1u, __ATOMIC_RELEASE);
                IOLog("enuma bb: sahara id=%u bound RO UFS %s (%llu B, zero UFS writes)\n",
                      image_id, part_name, static_cast<unsigned long long>(vctx->file_size));
            }
        }
        if (!vctx->open) {
            const char *name = bb_sahara_image_name(image_id);
            if (!name) {
                IOLog("enuma bb: sahara unmapped image_id=%u\n", image_id);
                return SDX55_ERR_IO;
            }
            if (efs_idx >= 0) {
                __atomic_store_n(&g_sahara_efs_src[efs_idx], 2u, __ATOMIC_RELEASE);
            }
            char vfs_path[96];
            snprintf(vfs_path, sizeof(vfs_path), "/private/var/ngpu/firmware/sdx55m/%s", name);
            vfs_context_t vfs = vfs_context_current();
            vnode_t vp = NULLVP;
            if (vfs && vnode_lookup(vfs_path, 0, &vp, vfs) == 0 && vp != NULLVP && vnode_vtype(vp) == VREG) {
                struct vnode_attr va;
                VATTR_INIT(&va);
                VATTR_WANTED(&va, va_data_size);
                if (vnode_getattr(vp, &va, vfs) == 0 && VATTR_IS_SUPPORTED(&va, va_data_size)) {
                    vctx->vp = vp;
                    vctx->image_id = image_id;
                    vctx->file_size = va.va_data_size;
                    vctx->open = true;
                    vctx->use_fat = false;
                } else {
                    (void)vnode_put(vp);
                }
            } else if (vp != NULLVP) {
                (void)vnode_put(vp);
            }
            if (!vctx->open) {
                if (bb_mount_modem_fat16(&vctx->fat_vol, &vctx->fat_lun)) {
                    char fpath[96];
                    snprintf(fpath, sizeof(fpath), "/image/sdx55m/%s", name);
                    if (j716f_fat16_find(&vctx->fat_vol, fpath, &vctx->fat_file) != J716F_FAT_OK) {
                        snprintf(fpath, sizeof(fpath), "/image/%s", name);
                        if (j716f_fat16_find(&vctx->fat_vol, fpath, &vctx->fat_file) != J716F_FAT_OK) {
                            return SDX55_ERR_IO;
                        }
                    }
                    vctx->image_id = image_id;
                    vctx->file_size = vctx->fat_file.size;
                    vctx->open = true;
                    vctx->use_fat = true;
                } else {
                    return SDX55_ERR_IO;
                }
            }
        }
    }

    if (offset > vctx->file_size || static_cast<uint64_t>(len) > vctx->file_size - offset) {
        return SDX55_ERR_PROTO;
    }

    if (vctx->use_ufs_efs) {
        uint8_t *dst = static_cast<uint8_t *>(buf);
        size_t done = 0u;
        while (done < len) {
            const uint64_t cur = offset + done;
            const uint64_t lba_rel = cur / 4096ULL;
            const size_t blk_off = static_cast<size_t>(cur % 4096ULL);
            const size_t rem = len - done;
            const size_t take = (rem < (4096u - blk_off)) ? rem : (4096u - blk_off);
            if (lba_rel >= vctx->ufs_blocks) return SDX55_ERR_PROTO;
            if (!native_ufs_part_read(vctx->ufs_lun, vctx->ufs_first + lba_rel, 1u, g_sahara_efs_blk)) {
                return SDX55_ERR_IO;
            }
            memcpy(dst + done, g_sahara_efs_blk + blk_off, take);
            done += take;
        }
        if (efs_idx >= 0) {
            const uint64_t end = offset + len;
            __atomic_fetch_add(&g_sahara_efs_reqs[efs_idx], 1u, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_sahara_efs_bytes[efs_idx], static_cast<uint64_t>(len), __ATOMIC_RELAXED);
            uint64_t prev = __atomic_load_n(&g_sahara_efs_max_end[efs_idx], __ATOMIC_RELAXED);
            while (end > prev && !__atomic_compare_exchange_n(&g_sahara_efs_max_end[efs_idx], &prev, end,
                                                              false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
        }
        return SDX55_OK;
    }

    if (vctx->use_fat) {
        int frc = (j716f_fat16_read(&vctx->fat_vol, &vctx->fat_file, static_cast<uint32_t>(offset),
                                    static_cast<uint8_t *>(buf), static_cast<uint32_t>(len)) == J716F_FAT_OK)
                      ? SDX55_OK : SDX55_ERR_IO;
        if (frc == SDX55_OK && efs_idx >= 0) {
            const uint64_t end = offset + len;
            __atomic_fetch_add(&g_sahara_efs_reqs[efs_idx], 1u, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_sahara_efs_bytes[efs_idx], static_cast<uint64_t>(len), __ATOMIC_RELAXED);
            uint64_t prev = __atomic_load_n(&g_sahara_efs_max_end[efs_idx], __ATOMIC_RELAXED);
            while (end > prev && !__atomic_compare_exchange_n(&g_sahara_efs_max_end[efs_idx], &prev, end,
                                                              false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
        }
        return frc;
    }

    vfs_context_t vfs = vfs_context_current();
    if (!vfs) return SDX55_ERR_STATE;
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
    if (efs_idx >= 0) {
        const uint64_t end = offset + len;
        __atomic_fetch_add(&g_sahara_efs_reqs[efs_idx], 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_sahara_efs_bytes[efs_idx], static_cast<uint64_t>(len), __ATOMIC_RELAXED);
        uint64_t prev = __atomic_load_n(&g_sahara_efs_max_end[efs_idx], __ATOMIC_RELAXED);
        while (end > prev && !__atomic_compare_exchange_n(&g_sahara_efs_max_end[efs_idx], &prev, end,
                                                          false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    }
    return SDX55_OK;
}

static int bb_sahara_mhi_send(void *, const void *buf, size_t len)
{
    for (unsigned retry = 0u; retry < 10000u; ++retry) {
        if (sdx55_mhi_is_syserr(&g_mhi)) {
            IOLog("enuma bb: Sahara TX aborted on MHI SYS_ERR\n");
            return SDX55_ERR_IO;
        }
        int rc = sdx55_mhi_send_chan(&g_mhi, SDX55_MHI_CHAN_SAHARA_OUT, buf, len);
        if (rc != SDX55_ERR_NOMEM) return rc;
        IOSleep(1u);
    }
    IOLog("enuma bb: Sahara TX timeout mhi_st=0x%08x mhi_ctrl=0x%08x tx=%u rx=%u\n",
          bb_bar0_rd32(nullptr, SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF),
          bb_bar0_rd32(nullptr, SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CTRL_OFF),
          g_mhi.tx_packets, g_mhi.rx_packets);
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

    BbSaharaVfsCtx vctx = {};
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
                uint32_t scmd = 0u, spkt = 0u, sw2 = 0u;
                if (rx_len >= 4u) memcpy(&scmd, g_bb_rx_buf + 0u, 4u);
                if (rx_len >= 8u) memcpy(&spkt, g_bb_rx_buf + 4u, 4u);
                if (rx_len >= 12u) memcpy(&sw2, g_bb_rx_buf + 8u, 4u);
                enuma_baseband_mhi_diag[4] = ((scmd & 0xFFFFu) << 16) | (spkt & 0xFFFFu);
                enuma_baseband_mhi_diag[5] = ((uint32_t)(rx_len & 0xFFFFu) << 16) | (sw2 & 0xFFFFu);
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

static int bb_mhi_send_locked(uint32_t chan, const void *buf, size_t len)
{
    if (!g_mhi_lock) return sdx55_mhi_send_chan(&g_mhi, chan, buf, len);
    IOLockLock(g_mhi_lock);
    const int rc = sdx55_mhi_send_chan(&g_mhi, chan, buf, len);
    IOLockUnlock(g_mhi_lock);
    return rc;
}

static void bb_mhi_poll_state_locked(void)
{
    if (!g_mhi_lock) {
        sdx55_mhi_poll_state(&g_mhi);
        return;
    }
    IOLockLock(g_mhi_lock);
    sdx55_mhi_poll_state(&g_mhi);
    IOLockUnlock(g_mhi_lock);
}

static int bb_mhi_poll_rx_locked(uint32_t chan, uint32_t er_idx, uint8_t *buf, size_t cap, size_t *out_len)
{
    if (!g_mhi_lock) return sdx55_mhi_poll_chan_rx(&g_mhi, chan, er_idx, buf, cap, out_len);
    IOLockLock(g_mhi_lock);
    const int rc = sdx55_mhi_poll_chan_rx(&g_mhi, chan, er_idx, buf, cap, out_len);
    IOLockUnlock(g_mhi_lock);
    return rc;
}

// Strictly READ-ONLY UFS preload into volatile RAM RMTFS buffer (ZERO UFS writes ever).
static size_t bb_ufs_preload_part_ro(const char *primary, const char *fallback, uint8_t *dst, size_t dst_cap)
{
    if (!dst || dst_cap < 4096u || !&native_ufs_part_find || !&native_ufs_part_read) return 0u;
    uint32_t lun = 0u;
    uint64_t first = 0ULL, blocks = 0ULL;
    bool found = (primary && native_ufs_part_find(primary, &lun, &first, &blocks) != 0);
    if (!found && fallback) {
        found = (native_ufs_part_find(fallback, &lun, &first, &blocks) != 0);
    }
    if (!found || blocks == 0ULL) return 0u;
    const uint64_t max_blocks = dst_cap / 4096u;
    const uint64_t to_read = (blocks < max_blocks) ? blocks : max_blocks;
    size_t done = 0u;
    for (uint64_t off = 0ULL; off < to_read; ) {
        const uint64_t rem = to_read - off;
        const uint32_t chunk = static_cast<uint32_t>(rem > 16ULL ? 16ULL : rem);
        if (!native_ufs_part_read(lun, first + off, chunk, dst + done)) {
            break;
        }
        done += static_cast<size_t>(chunk) * 4096u;
        off += chunk;
    }
    return done;
}

static int bb_init_ram_rmtfs(void)
{
    // HARD SAFETY INVARIANT: strictly RAM-backed / read-only preload, ZERO UFS writes to modemst1/2/fsg/fsc!
    static const char *const k_prim[SDX55_RMTFS_PART_COUNT] = {
        "mdm1m9kefs1", "mdm1m9kefs2", "mdm1m9kefs3", "mdm1m9kefsc"
    };
    static const char *const k_fall[SDX55_RMTFS_PART_COUNT] = {
        "modemst1", "modemst2", "fsg", "fsc"
    };
    int rc = bb_dma_alloc(nullptr, ENUMA_BB_RMTFS_SHARED_SZ, &g_rmtfs_shared);
    if (rc != SDX55_OK) return rc;
    rc = sdx55_rmtfs_init(&g_rmtfs, static_cast<uint8_t *>(g_rmtfs_shared.cpu),
                          g_rmtfs_shared.iova, g_rmtfs_shared.size);
    if (rc != 0) return SDX55_ERR_IO;

    for (unsigned i = 0u; i < SDX55_RMTFS_PART_COUNT; ++i) {
        g_rmtfs_ram_parts[i] = static_cast<uint8_t *>(IOMallocData(ENUMA_BB_RMTFS_PART_SZ));
        if (!g_rmtfs_ram_parts[i]) return SDX55_ERR_NOMEM;
        memset(g_rmtfs_ram_parts[i], 0, ENUMA_BB_RMTFS_PART_SZ);
        const size_t seeded = bb_ufs_preload_part_ro(k_prim[i], k_fall[i],
                                                     g_rmtfs_ram_parts[i], ENUMA_BB_RMTFS_PART_SZ);
        g_rmtfs_seed_bytes[i] = static_cast<uint32_t>(seeded);
        const int ro = (i == SDX55_RMTFS_PART_FSG) ? 1 : 0;
        rc = sdx55_rmtfs_attach_part(&g_rmtfs, static_cast<enum sdx55_rmtfs_part_id>(i),
                                     g_rmtfs_ram_parts[i], ENUMA_BB_RMTFS_PART_SZ,
                                     (seeded > 0u) ? g_rmtfs_ram_parts[i] : nullptr, seeded, ro);
        if (rc != 0) return SDX55_ERR_IO;
    }
    IOLog("enuma bb: RMTFS RO preload bytes=%u/%u/%u/%u (100%% RAM-only)\n",
          g_rmtfs_seed_bytes[0], g_rmtfs_seed_bytes[1], g_rmtfs_seed_bytes[2], g_rmtfs_seed_bytes[3]);
    return SDX55_OK;
}

struct BbFirstErrSnap {
    uint32_t valid;
    uint32_t trigger;       // 0=baseline, 1=bar0_ff, 2=syserr, 3=tx_err
    uint64_t t_ms;
    uint32_t bar0_mhi_st;
    uint32_t bar0_mhi_ctrl;
    uint32_t ep_vid_did;
    uint32_t ep_cmd;
    uint32_t ep_bar0;
    uint32_t ep_lnkctl;
    uint32_t ep_l1ss_ctl1;
    uint32_t rc_lnkctl;
    uint32_t elbi_stts;
    uint32_t parf_ltssm;
    uint32_t gpio_mdm_st;
    uint32_t gpio_mdm_err;
    uint64_t ch20_rbase;
    uint64_t ch20_rlen;
    uint64_t ch20_rp;
    uint64_t ch20_wp;
    uint32_t ch20_sw_rp;
    uint32_t ch20_sw_wp;
    uint32_t er4_rp;
    uint32_t er2_rp;
    int last_tx_rc;
    uint32_t ap2m_cfg;
    uint32_t ap2m_lvl;
    uint32_t ap2ef_cfg;
    uint32_t ap2ef_lvl;
    uint32_t ch20_raw[11];
    uint32_t m1_cnt;
    uint32_t m2_cnt;
    uint32_t m0_to_cnt;
    uint64_t dms_op_ms;
    uint64_t first_m2_ms;
    uint32_t rmt_lkp_cnt;
    int rmt_ann_rc;
};

static BbFirstErrSnap g_snap_ok = {};
static BbFirstErrSnap g_snap_err = {};
/* 2-state atomic publish latch: 0=empty, 1=writing, 2=published (readable with acquire) */
static volatile uint32_t g_snap_ok_latched = 0u;
static volatile uint32_t g_snap_err_latched = 0u;
static volatile int g_last_qrtr_tx_rc = 0;
static volatile uint64_t g_dms_op_rx_ms = 0ULL;

struct DmsHistEntry {
    uint32_t t_rel_ms;
    uint8_t  op_mode;
    uint8_t  hw_restricted;
    uint16_t offline_reason;
};
static DmsHistEntry g_dms_hist[12] = {};
static volatile uint32_t g_dms_hist_cnt = 0u;
static uint64_t g_dms_hist_t0_ms = 0ULL;
static uint64_t g_dms_hist_last_poll_ms = 0ULL;
static uint32_t g_dms_hist_polls = 0u;
static volatile uint64_t g_first_m2_ms = 0ULL;
static volatile uint32_t g_rmtfs_lookup_cnt = 0u;
static volatile int g_rmtfs_ann_rc = -1;

static uint64_t bb_loc_now_ms(void);

static void bb_capture_snap(BbFirstErrSnap *s, uint32_t trigger, int last_tx_rc)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->trigger = trigger;
    s->t_ms = bb_loc_now_ms();
    s->last_tx_rc = last_tx_rc;
    s->m1_cnt = g_mhi.m1_ev_cnt;
    s->m2_cnt = g_mhi.m2_wr_cnt;
    s->m0_to_cnt = g_mhi.m0_timeout_cnt;
    s->dms_op_ms = __atomic_load_n(&g_dms_op_rx_ms, __ATOMIC_RELAXED);
    s->first_m2_ms = __atomic_load_n(&g_first_m2_ms, __ATOMIC_RELAXED);
    s->rmt_lkp_cnt = __atomic_load_n(&g_rmtfs_lookup_cnt, __ATOMIC_RELAXED);
    s->rmt_ann_rc = __atomic_load_n(&g_rmtfs_ann_rc, __ATOMIC_RELAXED);
    s->bar0_mhi_st = bb_bar0_rd32(nullptr, SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF);
    s->bar0_mhi_ctrl = bb_bar0_rd32(nullptr, SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CTRL_OFF);
    if (g_win.elbi) s->elbi_stts = g_win.elbi[PCIE_ELBI_SYS_STTS / 4u];
    if (g_win.parf) s->parf_ltssm = g_win.parf[PCIE_PARF_LTSSM / 4u];
    if (g_win.dm_core) s->rc_lnkctl = g_win.dm_core[0x80u / 4u];
    s->gpio_mdm_st = static_cast<uint32_t>(pcie2_gpio_get(nullptr, SM8250_MDM_GPIO_MDM2AP_STATUS) != 0);
    s->gpio_mdm_err = static_cast<uint32_t>(pcie2_gpio_get(nullptr, SM8250_MDM_GPIO_MDM2AP_ERRFATAL) != 0);
    if (g_pcie.ops) {
        enum sm8250_pcie2_space t56 = sm8250_pcie2_tlmm_find_tile(&g_pcie, SM8250_MDM_GPIO_AP2MDM_STATUS);
        if (t56 == SM8250_PCIE2_SPACE_TLMM_WEST ||
            t56 == SM8250_PCIE2_SPACE_TLMM_SOUTH ||
            t56 == SM8250_PCIE2_SPACE_TLMM_NORTH) {
            s->ap2m_cfg = pcie2_mmio_rd32(nullptr, t56, SM8250_MDM_GPIO_AP2MDM_STATUS * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_CFG_OFF);
            s->ap2m_lvl = pcie2_mmio_rd32(nullptr, t56, SM8250_MDM_GPIO_AP2MDM_STATUS * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_IN_OUT_OFF);
        }
        enum sm8250_pcie2_space t57 = sm8250_pcie2_tlmm_find_tile(&g_pcie, SM8250_MDM_GPIO_AP2MDM_ERRFATAL);
        if (t57 == SM8250_PCIE2_SPACE_TLMM_WEST ||
            t57 == SM8250_PCIE2_SPACE_TLMM_SOUTH ||
            t57 == SM8250_PCIE2_SPACE_TLMM_NORTH) {
            s->ap2ef_cfg = pcie2_mmio_rd32(nullptr, t57, SM8250_MDM_GPIO_AP2MDM_ERRFATAL * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_CFG_OFF);
            s->ap2ef_lvl = pcie2_mmio_rd32(nullptr, t57, SM8250_MDM_GPIO_AP2MDM_ERRFATAL * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_IN_OUT_OFF);
        }
    }
    if (g_pcie.ops) {
        (void)sm8250_pcie2_cfg_read32(&g_pcie, SDX55_DEFAULT_BDF, 0x00u, &s->ep_vid_did);
        (void)sm8250_pcie2_cfg_read32(&g_pcie, SDX55_DEFAULT_BDF, 0x04u, &s->ep_cmd);
        (void)sm8250_pcie2_cfg_read32(&g_pcie, SDX55_DEFAULT_BDF, 0x10u, &s->ep_bar0);
        // Read EP PCIe cap LNKCTL (cap 0x10 + 0x10) & L1SS CTL1 (ext cap 0x1E + 0x08).
        uint32_t cap_ptr = 0u;
        if (sm8250_pcie2_cfg_read32(&g_pcie, SDX55_DEFAULT_BDF, 0x34u, &cap_ptr) == SM8250_PCIE2_OK) {
            uint8_t off = static_cast<uint8_t>(cap_ptr & 0xFCu);
            for (unsigned i = 0u; i < 16u && off >= 0x40u; ++i) {
                uint32_t hdr = 0u;
                if (sm8250_pcie2_cfg_read32(&g_pcie, SDX55_DEFAULT_BDF, off, &hdr) != SM8250_PCIE2_OK) break;
                if ((hdr & 0xFFu) == 0x10u) {
                    (void)sm8250_pcie2_cfg_read32(&g_pcie, SDX55_DEFAULT_BDF, static_cast<uint16_t>(off + 0x10u), &s->ep_lnkctl);
                    break;
                }
                off = static_cast<uint8_t>((hdr >> 8) & 0xFCu);
            }
        }
        uint16_t ecap = 0x100u;
        for (unsigned i = 0u; i < 32u && ecap >= 0x100u && ecap <= 0xFF4u; ++i) {
            uint32_t ehdr = 0u;
            if (sm8250_pcie2_cfg_read32(&g_pcie, SDX55_DEFAULT_BDF, ecap, &ehdr) != SM8250_PCIE2_OK ||
                ehdr == 0u || ehdr == 0xFFFFFFFFu) break;
            if ((ehdr & 0xFFFFu) == 0x001Eu) {
                (void)sm8250_pcie2_cfg_read32(&g_pcie, SDX55_DEFAULT_BDF, static_cast<uint16_t>(ecap + 0x08u), &s->ep_l1ss_ctl1);
                break;
            }
            uint16_t next = static_cast<uint16_t>((ehdr >> 20) & 0xFFCu);
            if (next == 0u || next == ecap) break;
            ecap = next;
        }
    }
    if (g_mhi.initialized && g_mhi.chan_ctxt_buf.cpu) {
        const struct sdx55_mhi_chan_ctxt *ch_c =
            reinterpret_cast<const struct sdx55_mhi_chan_ctxt *>(g_mhi.chan_ctxt_buf.cpu);
        s->ch20_rbase = ch_c[SDX55_MHI_CHAN_IPCR_OUT].rbase;
        s->ch20_rlen = ch_c[SDX55_MHI_CHAN_IPCR_OUT].rlen;
        s->ch20_rp = ch_c[SDX55_MHI_CHAN_IPCR_OUT].rp;
        s->ch20_wp = ch_c[SDX55_MHI_CHAN_IPCR_OUT].wp;
        s->ch20_sw_rp = static_cast<uint32_t>(g_mhi.chan_rings[SDX55_MHI_CHAN_IPCR_OUT].rp_idx);
        s->ch20_sw_wp = static_cast<uint32_t>(g_mhi.chan_rings[SDX55_MHI_CHAN_IPCR_OUT].wp_idx);
        s->er4_rp = static_cast<uint32_t>(g_mhi.ev_rings[4].rp_idx);
        s->er2_rp = static_cast<uint32_t>(g_mhi.ev_rings[2].rp_idx);
        memcpy(s->ch20_raw, &ch_c[SDX55_MHI_CHAN_IPCR_OUT], sizeof(s->ch20_raw));
    }
    __atomic_store_n(&s->valid, 1u, __ATOMIC_RELEASE);
}

static void bb_maybe_latch_err_snap(uint32_t trigger, int last_tx_rc)
{
    uint32_t expected = 0u;
    if (__atomic_compare_exchange_n(&g_snap_err_latched, &expected, 1u, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        bb_capture_snap(&g_snap_err, trigger, last_tx_rc);
        __atomic_store_n(&g_snap_err_latched, 2u, __ATOMIC_RELEASE);
    }
}

static int bb_qrtr_send_rc(uint32_t local_port, uint32_t node, uint32_t port,
                           const void *message, uint32_t length)
{
    size_t pkt_len = 0u;
    int rc = sdx55_qrtr_encode_v2(g_bb_tx_buf, sizeof(g_bb_tx_buf), &pkt_len,
                                  SDX55_QRTR_TYPE_DATA,
                                  ENUMA_BB_QRTR_LOCAL_NODE, local_port,
                                  node, port, message, length);
    if (rc == SDX55_OK) {
        rc = bb_mhi_send_locked(SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, pkt_len);
    }
    __atomic_store_n(&g_last_qrtr_tx_rc, rc, __ATOMIC_RELEASE);
    if (rc != SDX55_OK) {
        bb_maybe_latch_err_snap(g_mhi.bar0_inaccessible ? 1u : 3u, rc);
    }
    return rc;
}

static void bb_qrtr_send(uint32_t local_port, uint32_t node, uint32_t port,
                         const void *message, uint32_t length)
{
    (void)bb_qrtr_send_rc(local_port, node, port, message, length);
}

static void bb_qrtr_del_client(uint32_t local_port)
{
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    const uint32_t cmd = SDX55_QRTR_TYPE_DEL_CLIENT;
    const uint32_t nd  = ENUMA_BB_QRTR_LOCAL_NODE;
    memcpy(ctrl + 0u, &cmd, 4u);
    memcpy(ctrl + 4u, &nd, 4u);
    memcpy(ctrl + 8u, &local_port, 4u);
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode_v2(g_bb_tx_buf, sizeof(g_bb_tx_buf), &pkt_len,
                             SDX55_QRTR_TYPE_DEL_CLIENT,
                             ENUMA_BB_QRTR_LOCAL_NODE, local_port,
                             0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                             ctrl, SDX55_QRTR_CTRL_PKT_SIZE) == SDX55_OK) {
        (void)bb_mhi_send_locked(SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, pkt_len);
    }
}

static void bb_qrtr_send_lookups(void)
{
    static const uint32_t k_svcs[] = {
        SDX55_QMI_SVC_WDS, SDX55_QMI_SVC_DMS, SDX55_QMI_SVC_NAS,
        SDX55_QMI_SVC_UIM, SDX55_QMI_SVC_WMS, SDX55_QMI_SVC_LOC,
    };
    for (unsigned i = 0u; i < sizeof(k_svcs) / sizeof(k_svcs[0]); ++i) {
        uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
        memset(ctrl, 0, sizeof(ctrl));
        const uint32_t cmd = SDX55_QRTR_TYPE_NEW_LOOKUP;
        const uint32_t svc = k_svcs[i];
        memcpy(ctrl + 0u, &cmd, 4u);
        memcpy(ctrl + 4u, &svc, 4u);
        size_t pkt_len = 0u;
        if (sdx55_qrtr_encode_v2(g_bb_tx_buf, sizeof(g_bb_tx_buf), &pkt_len,
                                 SDX55_QRTR_TYPE_NEW_LOOKUP,
                                 ENUMA_BB_QRTR_LOCAL_NODE, SDX55_QRTR_PORT_CTRL,
                                 0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                                 ctrl, SDX55_QRTR_CTRL_PKT_SIZE) == SDX55_OK) {
            (void)bb_mhi_send_locked(SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, pkt_len);
        }
    }
}

// Minimal QRTR TFTP (0x1000 v3/v1) adapter: /readonly/* -> modem_a FAT16 (RO), /readwrite/* -> volatile RAM (ZERO UFS writes).
struct BbTftpRamFile {
    uint8_t used;
    char path[192];
    uint32_t size;
    uint8_t data[16384];
};
struct BbTftpRoHandle {
    uint8_t used;
    uint8_t is_ram;
    uint8_t ram_idx;
    J716fFat16File fat;
};
static struct sdx55_tftp_state g_tftp = {};
static J716fFat16Vol g_tftp_fat_vol = {};
static uint32_t g_tftp_fat_lun = 0u;
static bool g_tftp_fat_ready = false;
static BbTftpRamFile g_tftp_ram[8] = {};
static BbTftpRoHandle g_tftp_handles[SDX55_TFTP_SLOTS] = {};
static uint32_t g_qrtr_lkp_svcs[8] = {};
static volatile uint32_t g_qrtr_lkp_cnt = 0u;
static uint32_t g_qrtr_srv_svcs[64] = {};
static volatile uint32_t g_qrtr_srv_cnt = 0u;

static int bb_tftp_send_cb(void *, uint32_t src_port, uint32_t dst_node, uint32_t dst_port,
                           const uint8_t *buf, uint32_t len)
{
    return (bb_qrtr_send_rc(src_port, dst_node, dst_port, buf, len) == SDX55_OK) ? 0 : -1;
}

static void bb_tftp_store_ram_cb(void *, const char *path, uint32_t path_len, uint64_t offset,
                                 const uint8_t *src, uint32_t len)
{
    if (!path || path_len == 0u || path_len >= 192u || !src) return;
    int idx = -1;
    for (int i = 0; i < 8; ++i) {
        if (g_tftp_ram[i].used && strlen(g_tftp_ram[i].path) == path_len &&
            memcmp(g_tftp_ram[i].path, path, path_len) == 0) {
            idx = i;
            break;
        }
        if (!g_tftp_ram[i].used && idx < 0) idx = i;
    }
    if (idx < 0) return;
    if (!g_tftp_ram[idx].used) {
        memset(&g_tftp_ram[idx], 0, sizeof(g_tftp_ram[idx]));
        g_tftp_ram[idx].used = 1u;
        memcpy(g_tftp_ram[idx].path, path, path_len);
        g_tftp_ram[idx].path[path_len] = '\0';
    } else if (offset == 0ULL) {
        g_tftp_ram[idx].size = 0u;
    }
    if (offset < sizeof(g_tftp_ram[idx].data)) {
        uint32_t room = static_cast<uint32_t>(sizeof(g_tftp_ram[idx].data) - offset);
        uint32_t take = (len < room) ? len : room;
        memcpy(g_tftp_ram[idx].data + offset, src, take);
        if (offset + take > g_tftp_ram[idx].size) {
            g_tftp_ram[idx].size = static_cast<uint32_t>(offset + take);
        }
    }
}

static int bb_tftp_open_ro_cb(void *, const char *path, uint32_t path_len, void **out_h, uint64_t *out_sz)
{
    if (!path || path_len == 0u || path_len >= 192u || !out_h || !out_sz) return -1;
    for (uint32_t i = 0u; i + 1u < path_len; ++i) {
        if (path[i] == '.' && path[i + 1u] == '.') return -1;
    }
    int hslot = -1;
    for (int i = 0; i < static_cast<int>(SDX55_TFTP_SLOTS); ++i) {
        if (!g_tftp_handles[i].used) { hslot = i; break; }
    }
    if (hslot < 0) return -1;

    // 1) Check volatile RAM store first (/readwrite/* written earlier in this session).
    for (int i = 0; i < 8; ++i) {
        if (g_tftp_ram[i].used && strlen(g_tftp_ram[i].path) == path_len &&
            memcmp(g_tftp_ram[i].path, path, path_len) == 0) {
            g_tftp_handles[hslot].used = 1u;
            g_tftp_handles[hslot].is_ram = 1u;
            g_tftp_handles[hslot].ram_idx = static_cast<uint8_t>(i);
            *out_h = &g_tftp_handles[hslot];
            *out_sz = g_tftp_ram[i].size;
            return 0;
        }
    }

    // 2) Map /readonly/firmware/image/... (or /readonly/...) strictly READ-ONLY to modem_a FAT16.
    if (!g_tftp_fat_ready) {
        g_tftp_fat_ready = bb_mount_modem_fat16(&g_tftp_fat_vol, &g_tftp_fat_lun);
    }
    if (!g_tftp_fat_ready) return -1;

    const char *rel = path;
    static const char *const k_pfx[] = {
        "/readonly/firmware/image/", "/readonly/vendor/firmware_mnt/image/",
        "/readonly/vendor/firmware_mnt/", "/readonly/firmware/", "/readonly/", "/firmware/image/",
    };
    for (unsigned p = 0u; p < sizeof(k_pfx) / sizeof(k_pfx[0]); ++p) {
        size_t pl = strlen(k_pfx[p]);
        if (path_len > pl && memcmp(path, k_pfx[p], pl) == 0) {
            rel = path + pl;
            break;
        }
    }
    while (*rel == '/') rel++;
    char fpath[224];
    snprintf(fpath, sizeof(fpath), "/image/%s", rel);
    J716fFat16File ff = {};
    if (j716f_fat16_find(&g_tftp_fat_vol, fpath, &ff) != J716F_FAT_OK) {
        snprintf(fpath, sizeof(fpath), "/%s", rel);
        if (j716f_fat16_find(&g_tftp_fat_vol, fpath, &ff) != J716F_FAT_OK) return -1;
    }
    g_tftp_handles[hslot].used = 1u;
    g_tftp_handles[hslot].is_ram = 0u;
    g_tftp_handles[hslot].fat = ff;
    *out_h = &g_tftp_handles[hslot];
    *out_sz = ff.size;
    return 0;
}

static int bb_tftp_read_ro_cb(void *, void *h, uint64_t off, uint8_t *dst, uint32_t len)
{
    auto *rh = static_cast<BbTftpRoHandle *>(h);
    if (!rh || !rh->used || !dst) return -1;
    if (rh->is_ram) {
        const auto &rf = g_tftp_ram[rh->ram_idx];
        if (off >= rf.size || len > rf.size - off) return -1;
        memcpy(dst, rf.data + off, len);
        return 0;
    }
    return (j716f_fat16_read(&g_tftp_fat_vol, &rh->fat, static_cast<uint32_t>(off), dst, len) == J716F_FAT_OK) ? 0 : -1;
}

static void bb_tftp_close_ro_cb(void *, void *h)
{
    auto *rh = static_cast<BbTftpRoHandle *>(h);
    if (rh) rh->used = 0u;
}

static const struct sdx55_tftp_ops g_tftp_ops = {
    bb_tftp_open_ro_cb, bb_tftp_read_ro_cb, bb_tftp_close_ro_cb,
    bb_tftp_store_ram_cb, bb_tftp_send_cb,
};

static void bb_qrtr_send_new_server(uint32_t dst_node, uint32_t svc, uint32_t ver, uint32_t port)
{
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    const uint32_t cmd = SDX55_QRTR_TYPE_NEW_SERVER;
    const uint32_t vi  = ver; /* version in low byte, instance=0 in high byte */
    const uint32_t nd  = ENUMA_BB_QRTR_LOCAL_NODE;
    memcpy(ctrl + 0u,  &cmd, 4u);
    memcpy(ctrl + 4u,  &svc, 4u);
    memcpy(ctrl + 8u,  &vi,  4u);
    memcpy(ctrl + 12u, &nd,  4u);
    memcpy(ctrl + 16u, &port, 4u);
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode_v2(g_bb_tx_buf, sizeof(g_bb_tx_buf), &pkt_len,
                             SDX55_QRTR_TYPE_NEW_SERVER,
                             ENUMA_BB_QRTR_LOCAL_NODE, SDX55_QRTR_PORT_CTRL,
                             dst_node, SDX55_QRTR_PORT_CTRL,
                             ctrl, SDX55_QRTR_CTRL_PKT_SIZE) == SDX55_OK) {
        (void)bb_mhi_send_locked(SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, pkt_len);
    }
}

static void bb_qrtr_reply_lookup(uint32_t dst_node, uint32_t req_svc)
{
    uint32_t lcnt = __atomic_load_n(&g_qrtr_lkp_cnt, __ATOMIC_RELAXED);
    if (req_svc != 0u && lcnt < 8u) {
        bool seen = false;
        for (uint32_t i = 0u; i < lcnt; ++i) {
            if (g_qrtr_lkp_svcs[i] == req_svc) { seen = true; break; }
        }
        if (!seen) {
            g_qrtr_lkp_svcs[lcnt] = req_svc;
            __atomic_store_n(&g_qrtr_lkp_cnt, lcnt + 1u, __ATOMIC_RELEASE);
        }
    }
    if (req_svc == 0u || req_svc == SDX55_TFTP_SERVICE) {
        bb_qrtr_send_new_server(dst_node, SDX55_TFTP_SERVICE, SDX55_TFTP_VERSION_V3, SDX55_TFTP_PORT_V3);
        bb_qrtr_send_new_server(dst_node, SDX55_TFTP_SERVICE, SDX55_TFTP_VERSION_V1, SDX55_TFTP_PORT_V1);
    }
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    const uint32_t cmd = SDX55_QRTR_TYPE_NEW_SERVER;
    memcpy(ctrl + 0u, &cmd, 4u);
    size_t pkt_len = 0u;
    if (sdx55_qrtr_encode_v2(g_bb_tx_buf, sizeof(g_bb_tx_buf), &pkt_len,
                             SDX55_QRTR_TYPE_NEW_SERVER,
                             ENUMA_BB_QRTR_LOCAL_NODE, SDX55_QRTR_PORT_CTRL,
                             dst_node, SDX55_QRTR_PORT_CTRL,
                             ctrl, SDX55_QRTR_CTRL_PKT_SIZE) == SDX55_OK) {
        (void)bb_mhi_send_locked(SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, pkt_len);
    }
}

static uint64_t bb_loc_now_ms(void)
{
    uint64_t abs_t = 0ULL;
    uint64_t ns = 0ULL;
    clock_get_uptime(&abs_t);
    absolutetime_to_nanoseconds(abs_t, &ns);
    return ns / 1000000ULL;
}

static void bb_loc_exec_action(enum sdx55_loc_action act)
{
    if (act == SDX55_LOC_ACT_NONE || !g_loc_srv.active) return;
    uint8_t sdu[128];
    size_t slen = 0u;
    uint16_t txn = g_loc_txn++;
    if (g_loc_txn == 0u) g_loc_txn = 1u;

    int rc = SDX55_LOC_ERR_PARAM;
    switch (act) {
    case SDX55_LOC_ACT_SEND_REG_AFW:
        rc = sdx55_loc_encode_reg_events(sdu, sizeof(sdu), &slen, txn, 1);
        break;
    case SDX55_LOC_ACT_SEND_REG_BASIC:
        rc = sdx55_loc_encode_reg_events(sdu, sizeof(sdu), &slen, txn, 0);
        break;
    case SDX55_LOC_ACT_SEND_OP_MODE:
        rc = sdx55_loc_encode_set_op_mode(sdu, sizeof(sdu), &slen, txn, SDX55_LOC_OP_MODE_STANDALONE);
        break;
    case SDX55_LOC_ACT_SEND_INJ_TIME: {
        clock_sec_t secs = 0;
        clock_usec_t usecs = 0;
        clock_get_calendar_microtime(&secs, &usecs);
        uint64_t utc_ms = (uint64_t)secs * 1000ULL + (uint64_t)(usecs / 1000u);
        rc = sdx55_loc_encode_inject_utc(sdu, sizeof(sdu), &slen, txn, utc_ms, 10000u);
        break;
    }
    case SDX55_LOC_ACT_SEND_START:
        rc = sdx55_loc_encode_start(sdu, sizeof(sdu), &slen, txn, SDX55_LOC_SESSION_ID, 1000u);
        break;
    case SDX55_LOC_ACT_SEND_STOP:
        rc = sdx55_loc_encode_stop(sdu, sizeof(sdu), &slen, txn, SDX55_LOC_SESSION_ID);
        break;
    default:
        return;
    }
    if (rc == SDX55_LOC_OK && slen > 0u) {
        if (act == SDX55_LOC_ACT_SEND_REG_AFW || act == SDX55_LOC_ACT_SEND_REG_BASIC) {
            g_loc_fsm.reg_sent_ms = bb_loc_now_ms();
        }
        if (bb_qrtr_send_rc(SDX55_QMI_LOC_LOCAL_PORT, g_loc_srv.node, g_loc_srv.port,
                            sdu, static_cast<uint32_t>(slen)) == SDX55_OK) {
            g_loc_fsm.tx_cnt++;
        }
    }
}

static int bb_ip_hw0_on_qmap_ip(void *, uint32_t mux_id, const uint8_t *ip_pkt,
                                uint32_t ip_len, uint32_t ip_version)
{
    __atomic_add_fetch(&g_data_rx_pkts, 1u, __ATOMIC_RELAXED);
    if (g_modem_data_rx) {
        g_modem_data_rx(mux_id, ip_pkt, ip_len, ip_version);
    }
    return SDX55_OK;
}

static void bb_send_dms_set_op_mode(uint8_t mode)
{
    if (!g_dms_srv.active) return;
    uint8_t sdu[16];
    size_t slen = 0u;
    uint16_t txn = g_probe_txn++;
    if (g_probe_txn == 0u) g_probe_txn = 10u;
    if (sdx55_probe_encode_dms_set_op_mode(sdu, sizeof(sdu), &slen, txn, mode) == SDX55_LOC_OK) {
        if (bb_qrtr_send_rc(SDX55_PROBE_PORT_DMS, g_dms_srv.node, g_dms_srv.port,
                            sdu, static_cast<uint32_t>(slen)) == SDX55_OK) {
            g_probe_sum.dms_set_op_sent = 1u;
        }
    }
}

static void bb_send_dms_set_online(void)
{
    bb_send_dms_set_op_mode(SDX55_DMS_OP_MODE_ONLINE);
}

static void bb_send_pdc_activate(uint32_t config_type)
{
    if (!g_pdc_srv.active || config_type > 1u) return;
    uint8_t sdu[16];
    size_t slen = 0u;
    uint16_t txn = g_probe_txn++;
    if (g_probe_txn == 0u) g_probe_txn = 10u;
    if (sdx55_probe_encode_pdc_activate(sdu, sizeof(sdu), &slen, txn, config_type) == SDX55_LOC_OK) {
        bb_qrtr_send(SDX55_PROBE_PORT_PDC, g_pdc_srv.node, g_pdc_srv.port,
                     sdu, static_cast<uint32_t>(slen));
    }
}

static void bb_refresh_pdc_selected(void)
{
    if (!g_pdc_srv.active) return;
    uint8_t sdu[16];
    size_t slen = 0u;
    if (sdx55_probe_encode_pdc_get_selected(sdu, sizeof(sdu), &slen, g_probe_txn++, 0u) == SDX55_LOC_OK)
        bb_qrtr_send(SDX55_PROBE_PORT_PDC, g_pdc_srv.node, g_pdc_srv.port, sdu, static_cast<uint32_t>(slen));
    if (sdx55_probe_encode_pdc_get_selected(sdu, sizeof(sdu), &slen, g_probe_txn++, 1u) == SDX55_LOC_OK)
        bb_qrtr_send(SDX55_PROBE_PORT_PDC, g_pdc_srv.node, g_pdc_srv.port, sdu, static_cast<uint32_t>(slen));
}

static void bb_refresh_dms_nas_probe(void)
{
    uint8_t sdu[16];
    size_t slen = 0u;
    if (g_dms_srv.active &&
        sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, g_probe_txn++, SDX55_DMS_MSG_GET_OP_MODE) == SDX55_LOC_OK) {
        bb_qrtr_send(SDX55_PROBE_PORT_DMS, g_dms_srv.node, g_dms_srv.port, sdu, static_cast<uint32_t>(slen));
    }
    if (g_nas_srv.active) {
        if (sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, g_probe_txn++, SDX55_NAS_MSG_GET_SERVING_SYSTEM) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_NAS, g_nas_srv.node, g_nas_srv.port, sdu, static_cast<uint32_t>(slen));
        if (sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, g_probe_txn++, SDX55_NAS_MSG_GET_SIGNAL_STRENGTH) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_NAS, g_nas_srv.node, g_nas_srv.port, sdu, static_cast<uint32_t>(slen));
    }
}

static void bb_wait_ufs_fw_ready(uint32_t max_ms)
{
    const uint32_t step_ms = 200u;
    for (uint32_t waited = 0u; waited < max_ms; waited += step_ms) {
        if (&native_ufs_part_find) {
            uint32_t lun = 0u;
            uint64_t first = 0ULL, blocks = 0ULL;
            if (native_ufs_part_find("modem_a", &lun, &first, &blocks) != 0 ||
                native_ufs_part_find("modem_b", &lun, &first, &blocks) != 0) {
                IOLog("enuma bb: UFS modem partition ready after %u ms (early async start)\n", waited);
                return;
            }
        }
        vnode_t vp = NULLVP;
        if (vnode_lookup("/private/var/ngpu/firmware/sdx55m/sbl1.mbn", 0, &vp, vfs_context_kernel()) == 0 && vp != NULLVP) {
            vnode_put(vp);
            IOLog("enuma bb: UFS fw ready after %u ms (early async start)\n", waited);
            return;
        }
        IOSleep(step_ms);
    }
    IOLog("enuma bb: UFS fw wait timed out after %u ms, proceeding\n", max_ms);
}

static uint32_t g_qmi_probed_mask = 0u;

static void bb_send_service_qmi_probe(const struct sdx55_qrtr_server *srv)
{
    if (!srv || !srv->active) return;
    uint8_t sdu[16];
    size_t slen = 0u;
    if (srv->service == SDX55_QMI_SVC_DMS && (g_qmi_probed_mask & SDX55_SVC_BIT_DMS) == 0u) {
        g_qmi_probed_mask |= SDX55_SVC_BIT_DMS;
        if (sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, 1u, SDX55_DMS_MSG_GET_REV_ID) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_DMS, srv->node, srv->port, sdu, static_cast<uint32_t>(slen));
        if (sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, 2u, SDX55_DMS_MSG_GET_OP_MODE) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_DMS, srv->node, srv->port, sdu, static_cast<uint32_t>(slen));
        if (sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, 6u, SDX55_DMS_MSG_GET_CAP) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_DMS, srv->node, srv->port, sdu, static_cast<uint32_t>(slen));
    } else if (srv->service == SDX55_QMI_SVC_PDC_ID && (g_qmi_probed_mask & (1u << 16)) == 0u) {
        g_qmi_probed_mask |= (1u << 16);
        uint8_t pdc_sdu[32];
        size_t pdc_len = 0u;
        if (sdx55_probe_encode_pdc_get_selected(pdc_sdu, sizeof(pdc_sdu), &pdc_len, 7u, 0u /* HW */) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_PDC, srv->node, srv->port, pdc_sdu, static_cast<uint32_t>(pdc_len));
        if (sdx55_probe_encode_pdc_get_selected(pdc_sdu, sizeof(pdc_sdu), &pdc_len, 8u, 1u /* SW */) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_PDC, srv->node, srv->port, pdc_sdu, static_cast<uint32_t>(pdc_len));
        if (sdx55_probe_encode_pdc_list(pdc_sdu, sizeof(pdc_sdu), &pdc_len, 9u, 0xFFFFFFFFu /* empty */) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_PDC, srv->node, srv->port, pdc_sdu, static_cast<uint32_t>(pdc_len));
        if (sdx55_probe_encode_pdc_list(pdc_sdu, sizeof(pdc_sdu), &pdc_len, 10u, 1u /* SW TLV 0x12 */) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_PDC, srv->node, srv->port, pdc_sdu, static_cast<uint32_t>(pdc_len));
    } else if (srv->service == SDX55_QMI_SVC_UIM && (g_qmi_probed_mask & SDX55_SVC_BIT_UIM) == 0u) {
        g_qmi_probed_mask |= SDX55_SVC_BIT_UIM;
        if (sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, 3u, SDX55_UIM_MSG_GET_CARD_STATUS) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_UIM, srv->node, srv->port, sdu, static_cast<uint32_t>(slen));
    } else if (srv->service == SDX55_QMI_SVC_NAS && (g_qmi_probed_mask & SDX55_SVC_BIT_NAS) == 0u) {
        g_qmi_probed_mask |= SDX55_SVC_BIT_NAS;
        if (sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, 4u, SDX55_NAS_MSG_GET_SERVING_SYSTEM) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_NAS, srv->node, srv->port, sdu, static_cast<uint32_t>(slen));
        if (sdx55_probe_encode_empty_req(sdu, sizeof(sdu), &slen, 5u, SDX55_NAS_MSG_GET_SIGNAL_STRENGTH) == SDX55_LOC_OK)
            bb_qrtr_send(SDX55_PROBE_PORT_NAS, srv->node, srv->port, sdu, static_cast<uint32_t>(slen));
    }
}

static void bb_qrtr_send_hello_and_sync(void)
{
    uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(ctrl, 0, sizeof(ctrl));
    const uint32_t cmd = SDX55_QRTR_TYPE_HELLO;
    memcpy(ctrl + 0u, &cmd, 4u);
    size_t hello_len = 0u;
    if (sdx55_qrtr_encode_v2(g_bb_tx_buf, sizeof(g_bb_tx_buf), &hello_len,
                             SDX55_QRTR_TYPE_HELLO,
                             ENUMA_BB_QRTR_LOCAL_NODE, SDX55_QRTR_PORT_CTRL,
                             0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                             ctrl, SDX55_QRTR_CTRL_PKT_SIZE) == SDX55_OK) {
        (void)bb_mhi_send_locked(SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, hello_len);
    }
    // Announce read-only/volatile-RAM QRTR TFTP server (0x1000 v3 & v1) for SDX55M MCFG carrier config.
    bb_qrtr_send_new_server(0xFFFFFFFFu, SDX55_TFTP_SERVICE, SDX55_TFTP_VERSION_V3, SDX55_TFTP_PORT_V3);
    bb_qrtr_send_new_server(0xFFFFFFFFu, SDX55_TFTP_SERVICE, SDX55_TFTP_VERSION_V1, SDX55_TFTP_PORT_V1);
    bb_qrtr_send_lookups();
}

static void baseband_worker(void *, wait_result_t)
{
    // Early async bringup: start once UFS firmware path is readable without blocking lockscreen.
    bb_wait_ufs_fw_ready(30000u);
    if (!g_ip_hw0_tx_lock) {
        g_ip_hw0_tx_lock = IOLockAlloc();
    }
    if (!g_mhi_lock) {
        g_mhi_lock = IOLockAlloc();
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
        pcie2_pmx55_modem_reset,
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
        uint32_t rc_cb = 0xFFFFu;
        uint32_t ep_cb = 0xFFFFu;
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
                if (type == 0u && cb_base + cb * pg + 4u <= 0x00100000u) {
                    const uint32_t sctlr = g_win.smmu[(cb_base + cb * pg) / 4u];
                    if ((sctlr & 1u) == 0u) {
                        if (match_rc) { rc_ok = true; rc_cb = cb; }
                        if (match_ep) { ep_ok = true; ep_cb = cb; }
                    }
                }
            }
        }
        bool exclusive_cb = (rc_ok && ep_ok && rc_cb == ep_cb);
        if (exclusive_cb) {
            for (uint32_t i = 0; i < num_smr; ++i) {
                const uint32_t smr = g_win.smmu[(0x800u + i * 4u) / 4u];
                const uint32_t s2cr = g_win.smmu[(0xC00u + i * 4u) / 4u];
                const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & (1u << 31)) != 0u);
                if (!valid) continue;
                const uint32_t type = (s2cr >> 16) & 3u;
                const uint32_t cb = s2cr & 0xFFu;
                if (type == 0u && cb == rc_cb) {
                    const uint32_t id = smr & id_bits;
                    const uint32_t mask = (smr >> 16) & id_bits;
                    const bool match_rc = ((id & ~mask) == (SM8250_PCIE2_SMMU_SID_RC & ~mask));
                    const bool match_ep = ((id & ~mask) == (SM8250_PCIE2_SMMU_SID_EP & ~mask));
                    if (!match_rc && !match_ep) {
                        exclusive_cb = false;
                        break;
                    }
                }
            }
        }
        if (exclusive_cb) {
            rc = bb_smmu_cb7_init(rc_cb);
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
    // Explicitly drive ap2mdm_errfatal (GPIO 57) low (output 0, bias-disable, 16mA) so it never floats high.
    {
        enum sm8250_pcie2_space t1 = sm8250_pcie2_tlmm_find_tile(&g_pcie, SM8250_MDM_GPIO_MDM2AP_ERRFATAL);
        enum sm8250_pcie2_space t3 = sm8250_pcie2_tlmm_find_tile(&g_pcie, SM8250_MDM_GPIO_MDM2AP_STATUS);
        enum sm8250_pcie2_space t57 = sm8250_pcie2_tlmm_find_tile(&g_pcie, SM8250_MDM_GPIO_AP2MDM_ERRFATAL);
        (void)sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, t1, SM8250_MDM_GPIO_MDM2AP_ERRFATAL, 0u,
                                                SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
        (void)sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, t3, SM8250_MDM_GPIO_MDM2AP_STATUS, 0u,
                                                SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_2MA, 0, 0);
        (void)sm8250_pcie2_tlmm_config_gpio_drv(&g_pcie, t57, SM8250_MDM_GPIO_AP2MDM_ERRFATAL, 0u,
                                                SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_16MA, 1, 0);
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
    if (rc == SM8250_PCIE2_ERR_TIMEOUT &&
        (g_pcie.init_substep & 0xF0000000u) == 0x50000000u) {
        IOLog("enuma bb: LTSSM timeout sub=0x%08x, retrying with PMX55 HARD_RESET (0x07)\n",
              g_pcie.init_substep);
        (void)pcie2_gpio_set(nullptr, SM8250_PCIE2_GPIO_PERST, 0);
        (void)pcie2_gpio_set(nullptr, SM8250_MDM_GPIO_AP2MDM_STATUS, 0);
        int hr_rc = pcie2_pmx55_modem_reset(nullptr, 1);
        (void)pcie2_gpio_set(nullptr, SM8250_MDM_GPIO_AP2MDM_STATUS, 1);
        if (hr_rc == SM8250_PCIE2_OK) {
            rc = sm8250_pcie2_init(&g_pcie, &pcie2_ops);
        }
    }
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

    // Phase 6: apps.mbn owns QMI RMTFS (0x0E) locally; skip redundant 8 MiB RAM RMTFS preload.
    (void)bb_init_ram_rmtfs;
    (void)g_rmtfs_inited;
    const size_t arena_mhi_mark = g_arena.cursor;

    // Release AppsSmmuLock once SMMU CB7 + PCIe2 RC/EP/BAR0/MSI setup is complete so
    // Audio/SLPI/Wi-Fi/Camera/Venus are not blocked during BHI/Sahara (15-30s).
    smmuGuard.unlock();

    struct sdx55_sahara_retry_state retry_st = {};
    sdx55_sahara_retry_init(&retry_st);
    for (;;) {
        enuma_baseband_bhi_diag[7] = 0u;
        enuma_baseband_mhi_diag[4] = 0u;
        enuma_baseband_mhi_diag[5] = 0u;
        enuma_baseband_diag[0] = 6u;
        rc = sdx55_mhi_init(&g_mhi, &mhi_ops, SDX55_DEFAULT_MHI_BASE);
        enuma_baseband_mhi_diag[0] = bb_bar0_rd32(nullptr, SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF);
        enuma_baseband_mhi_diag[1] = bb_bar0_rd32(nullptr, SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CFG_OFF);
        enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
        enuma_baseband_diag[4] = g_mhi.mhi_ver;
        enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
        enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
        if (rc == SDX55_OK) {
            enuma_baseband_diag[0] = 7u;
        }
        if (rc == SDX55_OK && g_mhi.exec_env == SDX55_MHI_EE_PBL) {
            enuma_baseband_bhi_diag[0] = g_mhi.bhi_base;
            uint8_t *sbl_buf = nullptr;
            size_t sbl_len = 0u;
            int vfs_rc = bb_vfs_load_small_file("/private/var/ngpu/firmware/sdx55m/sbl1.mbn",
                                                &sbl_buf, &sbl_len, kBbChunkBytes);
            enuma_baseband_bhi_diag[1] = static_cast<uint32_t>(vfs_rc);
            if (vfs_rc != SDX55_OK) {
                int fat_rc = bb_fat16_load_small_file("sbl1.mbn", &sbl_buf, &sbl_len, kBbChunkBytes);
                enuma_baseband_bhi_diag[2] = static_cast<uint32_t>(fat_rc);
                rc = fat_rc;
            } else {
                rc = vfs_rc;
            }
            if (rc == SDX55_OK) {
                rc = sdx55_bhi_load_image(&g_mhi, sbl_buf, sbl_len);
                IOFreeData(sbl_buf, sbl_len);
                enuma_baseband_bhi_diag[3] = g_mhi.last_bhi_status;
                enuma_baseband_bhi_diag[4] = g_mhi.last_bhi_errcode;
                if (g_arena.ready) {
                    enuma_baseband_bhi_diag[5] = g_win.smmu[(g_arena.cb_off + 0x58u) / 4u];
                }
                enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
                if (rc == SDX55_OK) {
                    IOLog("enuma bb: BHI sbl1.mbn loaded (%zu B), EE=%u\n",
                          sbl_len, static_cast<unsigned>(g_mhi.exec_env));
                }
            }
        }
        if (rc == SDX55_OK && g_mhi.exec_env == SDX55_MHI_EE_SBL) {
            rc = sdx55_mhi_power_up(&g_mhi);
            enuma_baseband_mhi_diag[2] = bb_bar0_rd32(nullptr, SDX55_DEFAULT_MHI_BASE + SDX55_MHI_DATABASE_LOWER_OFF);
            enuma_baseband_diag[4] = g_mhi.mhi_ver;
            enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
            enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
            if (rc == SDX55_OK) {
                rc = bb_run_sahara_session();
                enuma_baseband_bhi_diag[6] = g_mhi.sahara.images_completed;
                if (rc == SDX55_OK) {
                    enuma_baseband_mhi_diag[4] = g_mhi.last_cmd_chan;
                    enuma_baseband_mhi_diag[5] = g_mhi.last_cmd_cc;
                }
                enuma_baseband_mhi_diag[6] = static_cast<uint32_t>(g_mhi.sahara.hello_done);
                enuma_baseband_mhi_diag[7] = (g_mhi.rx_packets << 16) | (g_mhi.tx_packets & 0xFFFFu);
                if (enuma_baseband_bhi_diag[7] == 0u) {
                    enuma_baseband_bhi_diag[7] = (static_cast<uint32_t>(g_mhi.last_cmd_chan) << 24) |
                                                 (static_cast<uint32_t>(g_mhi.last_cmd_cc) << 16) |
                                                 (g_mhi.sahara.hello_done ? 0x100u : 0u) |
                                                 (g_mhi.sahara.req_image_count & 0xFFu);
                }
                if (rc == SDX55_OK) {
                    rc = sdx55_mhi_reenter_amss(&g_mhi, 6000u);
                }
            } else {
                enuma_baseband_bhi_diag[7] = g_mhi.pre_cmd_mhi_st;
            }
        } else if (rc == SDX55_OK) {
            rc = sdx55_mhi_power_up(&g_mhi);
        }

        enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
        enuma_baseband_diag[4] = g_mhi.mhi_ver;
        enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
        enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
        if (rc == SDX55_OK) {
            break;
        }
        if (!sdx55_sahara_retry_on_fail(&retry_st, rc)) {
            IOLog("enuma bb: MHI/Sahara failed rc=%d after retries=%u\n", rc, retry_st.retries);
            sdx55_mhi_deinit(&g_mhi);
            unmap_all_windows();
            return;
        }
        __atomic_store_n(&g_sahara_retries, retry_st.retries, __ATOMIC_RELEASE);
        IOLog("enuma bb: MHI/Sahara rc=%d, auto-retry #%u via PMX55 HARD_RESET (0x07)\n",
              rc, retry_st.retries);
        sdx55_mhi_deinit(&g_mhi);
        g_arena.cursor = arena_mhi_mark;
        sm8250_pcie2_deinit(&g_pcie);
        IOSleep(100u);
        int pwr_rc = sm8250_pcie2_mdm_power_on(&g_pcie, 1500u);
        const char *fail_step = "init";
        rc = sm8250_pcie2_init(&g_pcie, &pcie2_ops);
        if (rc == SM8250_PCIE2_OK) {
            fail_step = "enum";
            rc = sm8250_pcie2_enumerate_ep(&g_pcie, SDX55_DEFAULT_BDF,
                                           SDX55_PCI_VENDOR_ID, SDX55_PCI_DEVICE_ID);
        }
        if (rc == SM8250_PCIE2_OK) {
            fail_step = "bar0";
            rc = sm8250_pcie2_enable_ep_bar0_and_msi(&g_pcie, SDX55_DEFAULT_BDF,
                                                     SM8250_PCIE2_MEM_PHYS,
                                                     kBbMsiSinkIova,
                                                     SM8250_PCIE2_MSI_SPI_BASE);
        }
        if (rc != SM8250_PCIE2_OK) {
            enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
            enuma_baseband_diag[4] = g_pcie.init_substep;
            IOLog("enuma bb: PCIe2 re-init on Sahara retry #%u failed step=%s rc=%d pwr=%d sub=0x%08x\n",
                  retry_st.retries, fail_step, rc, pwr_rc, g_pcie.init_substep);
            unmap_all_windows();
            return;
        }
    }

    enuma_baseband_diag[0] = 8u;
    rc = sdx55_mhi_setup_ipcr_rings(&g_mhi);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_mhi, SDX55_MHI_CHAN_IPCR_OUT);
    if (rc == SDX55_OK) rc = sdx55_mhi_start_channel(&g_mhi, SDX55_MHI_CHAN_IPCR_IN);
    enuma_baseband_diag[1] = static_cast<uint32_t>(rc);
    enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
    enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
    if (rc != SDX55_OK) {
        bb_maybe_latch_err_snap(99u, rc);
        IOLog("enuma bb: IPCR channel start failed rc=%d ch=%u cc=0x%02x\n",
              rc, g_mhi.last_cmd_chan, g_mhi.last_cmd_cc);
        sdx55_mhi_deinit(&g_mhi);
        unmap_all_windows();
        return;
    }

    // Configure QcomBaseband bridge (publishes AppleBaseband/PCIControl/PCIInterface/PDPManager when /chosen/coachz-baseband=1).
    coachz_baseband_configure(bb_qrtr_send, bb_qrtr_del_client);

    // Send QRTR v2 HELLO + announce local RAM-backed RMTFS (service 0x0E) + lookups on SDX55M IPCR.
    bb_qrtr_send_hello_and_sync();

    IOLog("enuma bb: SDX55M M0/IPCR/QRTR active (vid=0x%08x ver=0x%08x ee=%u mst=%u)\n",
          g_pcie.ep_vendor_device, g_mhi.mhi_ver,
          static_cast<unsigned>(g_mhi.exec_env), static_cast<unsigned>(g_mhi.mhi_state));

    // Release AppsSmmuLock before entering steady-state QRTR <-> QcomBaseband + RMTFS pump.
    smmuGuard.unlock();
    {
        uint32_t expected = 0u;
        if (__atomic_compare_exchange_n(&g_snap_ok_latched, &expected, 1u, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            bb_capture_snap(&g_snap_ok, 0u, 0);
            __atomic_store_n(&g_snap_ok_latched, 2u, __ATOMIC_RELEASE);
        }
    }
    sdx55_loc_fsm_init(&g_loc_fsm);
    __atomic_store_n(&g_bb_qrtr_active, 1u, __ATOMIC_RELEASE);
    uint32_t rmtfs_qmi_cnt = 0u;
    uint32_t qrtr_ok_cnt = 0u;
    uint32_t qrtr_bad_cnt = 0u;
    uint32_t qrtr_first_hdr = 0u;
    uint32_t rehello_cnt = 0u;
    uint64_t last_rehello_ms = bb_loc_now_ms();
    uint64_t last_tick_ms = last_rehello_ms;
    uint32_t idle_streak = 0u;
    for (;;) {
        bool did_work = false;
        const uint64_t now_ms = bb_loc_now_ms();
        const int pending_disp = __atomic_exchange_n(&g_loc_pending_disp, -1, __ATOMIC_ACQ_REL);
        if (pending_disp == 0 || pending_disp == 1) {
            bb_loc_exec_action(sdx55_loc_fsm_set_display(&g_loc_fsm, pending_disp, now_ms));
            did_work = true;
        }
        const uint32_t pending_mask = __atomic_exchange_n(&g_loc_pending_req_mask, 0u, __ATOMIC_ACQ_REL);
        if ((pending_mask & 1u) != 0u) {
            bb_loc_exec_action(sdx55_loc_fsm_acquire(&g_loc_fsm, now_ms));
            did_work = true;
        }
        if ((pending_mask & 2u) != 0u) {
            bb_loc_exec_action(sdx55_loc_fsm_release(&g_loc_fsm, now_ms));
            did_work = true;
        }
        // Early 5s DMS_GET_OP_MODE transition timeline (10 polls every 500 ms after DMS discovery).
        if (g_dms_srv.active && g_dms_hist_polls < 10u) {
            if (g_dms_hist_t0_ms == 0ULL) {
                g_dms_hist_t0_ms = now_ms;
            }
            if (g_dms_hist_polls == 0u || (now_ms - g_dms_hist_last_poll_ms) >= 500u) {
                uint8_t dms_sdu[16];
                size_t dms_len = 0u;
                uint16_t txn = g_probe_txn++;
                if (g_probe_txn == 0u) g_probe_txn = 10u;
                if (sdx55_probe_encode_empty_req(dms_sdu, sizeof(dms_sdu), &dms_len, txn,
                                                 SDX55_DMS_MSG_GET_OP_MODE) == SDX55_LOC_OK) {
                    (void)bb_qrtr_send_rc(SDX55_PROBE_PORT_DMS, g_dms_srv.node, g_dms_srv.port,
                                          dms_sdu, static_cast<uint32_t>(dms_len));
                }
                g_dms_hist_last_poll_ms = now_ms;
                g_dms_hist_polls++;
            }
        }
        if (now_ms - last_tick_ms >= 1000u) {
            last_tick_ms = now_ms;
            bb_mhi_poll_state_locked();
            if (g_mhi.m2_wr_cnt > 0u && __atomic_load_n(&g_first_m2_ms, __ATOMIC_RELAXED) == 0ULL) {
                __atomic_store_n(&g_first_m2_ms, now_ms, __ATOMIC_RELEASE);
            }
            if (g_mhi.bar0_inaccessible != 0u) {
                bb_maybe_latch_err_snap(1u, __atomic_load_n(&g_last_qrtr_tx_rc, __ATOMIC_RELAXED));
            } else if (g_mhi.mhi_state == SDX55_MHI_STATE_SYS_ERR) {
                bb_maybe_latch_err_snap(2u, __atomic_load_n(&g_last_qrtr_tx_rc, __ATOMIC_RELAXED));
            }
            bb_loc_exec_action(sdx55_loc_fsm_tick(&g_loc_fsm, now_ms));
        }
        uint32_t op_req = __atomic_exchange_n(&g_bb_online_req, 0u, __ATOMIC_ACQ_REL);
        if (op_req != 0u) {
            uint8_t target_mode = static_cast<uint8_t>(op_req - 1u);
            bb_send_dms_set_op_mode(target_mode);
            did_work = true;
        }
        uint32_t pdc_req = __atomic_exchange_n(&g_bb_pdc_act_req, 0u, __ATOMIC_ACQ_REL);
        if (pdc_req != 0u) {
            if (pdc_req & 1u) bb_send_pdc_activate(0u /* HW */);
            if (pdc_req & 2u) bb_send_pdc_activate(1u /* SW */);
            did_work = true;
        }
        // Re-announce QRTR HELLO + RMTFS + lookups every 5s (up to 6x) until services appear.
        if (g_mhi.discovered_svc_mask == 0u && rehello_cnt < 6u && (now_ms - last_rehello_ms) >= 5000u) {
            last_rehello_ms = now_ms;
            rehello_cnt++;
            bb_qrtr_send_hello_and_sync();
        }

        for (unsigned burst = 0u; burst < 16u; ++burst) {
            size_t rx_len = 0u;
            int rx_rc = bb_mhi_poll_rx_locked(SDX55_MHI_CHAN_IPCR_IN, 2u,
                                              g_bb_rx_buf, sizeof(g_bb_rx_buf), &rx_len);
            if (rx_rc != SDX55_OK || rx_len == 0u) break;
            did_work = true;

            struct sdx55_qrtr_pkt pkt = {};
            if (sdx55_qrtr_decode(g_bb_rx_buf, rx_len, &pkt) != SDX55_OK) {
                qrtr_bad_cnt++;
                if (qrtr_first_hdr == 0u && rx_len >= 8u) {
                    uint32_t w0 = 0u, w1 = 0u;
                    memcpy(&w0, g_bb_rx_buf + 0u, 4u);
                    memcpy(&w1, g_bb_rx_buf + 4u, 4u);
                    qrtr_first_hdr = ((w0 & 0xFFFFu) << 16) | (w1 & 0xFFFFu);
                }
                continue;
            }
            qrtr_ok_cnt++;
            if (qrtr_first_hdr == 0u && rx_len >= 8u) {
                qrtr_first_hdr = ((1u << 16) | (pkt.type & 0xFFFFu));
            }

            if (pkt.confirm_rx != 0u) {
                uint8_t ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
                memset(ctrl, 0, sizeof(ctrl));
                const uint32_t cmd = SDX55_QRTR_TYPE_RESUME_TX;
                memcpy(ctrl + 0u, &cmd, 4u);
                memcpy(ctrl + 4u, &pkt.dst_node, 4u);
                memcpy(ctrl + 8u, &pkt.dst_port, 4u);
                size_t rtx_len = 0u;
                if (sdx55_qrtr_encode_v2(g_bb_tx_buf, sizeof(g_bb_tx_buf), &rtx_len,
                                         SDX55_QRTR_TYPE_RESUME_TX,
                                         ENUMA_BB_QRTR_LOCAL_NODE, SDX55_QRTR_PORT_CTRL,
                                         pkt.src_node, SDX55_QRTR_PORT_CTRL,
                                         ctrl, SDX55_QRTR_CTRL_PKT_SIZE) == SDX55_OK) {
                    (void)bb_mhi_send_locked(SDX55_MHI_CHAN_IPCR_OUT, g_bb_tx_buf, rtx_len);
                }
            }

            if (pkt.type == SDX55_QRTR_TYPE_HELLO) {
                bb_qrtr_send_hello_and_sync();
            } else if (pkt.type == SDX55_QRTR_TYPE_NEW_LOOKUP && pkt.payload && pkt.payload_len >= 8u) {
                uint32_t req_svc = 0u;
                memcpy(&req_svc, pkt.payload + 4u, 4u);
                bb_qrtr_reply_lookup(pkt.src_node, req_svc);
            } else if (pkt.type == SDX55_QRTR_TYPE_NEW_SERVER ||
                pkt.type == SDX55_QRTR_TYPE_DEL_SERVER ||
                pkt.dst_port == SDX55_QRTR_PORT_CTRL) {
                uint32_t ev_type = 0u;
                struct sdx55_qrtr_server srv = {};
                if (sdx55_qrtr_ctrl_process(&g_mhi, &pkt, &ev_type, &srv) == SDX55_OK) {
                    if (ev_type == SDX55_QRTR_TYPE_NEW_SERVER) {
                        uint32_t scnt = __atomic_load_n(&g_qrtr_srv_cnt, __ATOMIC_RELAXED);
                        if (scnt < 64u) {
                            bool sseen = false;
                            for (uint32_t si = 0u; si < scnt; ++si) {
                                if (g_qrtr_srv_svcs[si] == srv.service) { sseen = true; break; }
                            }
                            if (!sseen) {
                                g_qrtr_srv_svcs[scnt] = srv.service;
                                __atomic_store_n(&g_qrtr_srv_cnt, scnt + 1u, __ATOMIC_RELEASE);
                            }
                        }
                        if (srv.service == SDX55_QMI_SVC_LOC) {
                            if (!g_loc_srv.active) {
                                g_loc_srv = srv;
                                g_loc_srv.active = 1u;
                                bb_loc_exec_action(sdx55_loc_fsm_set_svc_ready(&g_loc_fsm, 1, now_ms));
                            }
                        } else if (srv.service == SDX55_QMI_SVC_DMS) {
                            if (!g_dms_srv.active) {
                                g_dms_srv = srv;
                                g_dms_srv.active = 1u;
                            }
                        } else if (srv.service == SDX55_QMI_SVC_NAS) {
                            if (!g_nas_srv.active) {
                                g_nas_srv = srv;
                                g_nas_srv.active = 1u;
                            }
                        } else if (srv.service == SDX55_QMI_SVC_PDC_ID) {
                            if (!g_pdc_srv.active) {
                                g_pdc_srv = srv;
                                g_pdc_srv.active = 1u;
                            }
                        } else if (srv.service == 0x42u) {
                            g_probe_sum.servreg_seen = 1u;
                        }
                        bb_send_service_qmi_probe(&srv);
                        coachz_baseband_new_server(srv.service, srv.version_instance, srv.node, srv.port);
                    } else if (ev_type == SDX55_QRTR_TYPE_DEL_SERVER) {
                        if (srv.service == SDX55_QMI_SVC_LOC) {
                            g_loc_srv.active = 0u;
                            (void)sdx55_loc_fsm_set_svc_ready(&g_loc_fsm, 0, now_ms);
                        } else if (srv.service == SDX55_QMI_SVC_DMS) {
                            g_dms_srv.active = 0u;
                        } else if (srv.service == SDX55_QMI_SVC_NAS) {
                            g_nas_srv.active = 0u;
                        } else if (srv.service == SDX55_QMI_SVC_PDC_ID) {
                            g_pdc_srv.active = 0u;
                        }
                        coachz_baseband_del_server(srv.service, srv.node, srv.port);
                    }
                    if (sdx55_qrtr_core_services_ready(&g_mhi)) {
                        enuma_baseband_diag[7] = 1u;
                        if (__atomic_load_n(&g_ip_hw0_ready, __ATOMIC_RELAXED) == 0u &&
                            __atomic_load_n(&g_ip_hw0_rc, __ATOMIC_RELAXED) == -1) {
                            int drc = SDX55_OK;
                            if (g_mhi_lock) IOLockLock(g_mhi_lock);
                            drc = sdx55_mhi_setup_ip_hw0_rings(&g_mhi);
                            if (drc == SDX55_OK) drc = sdx55_mhi_start_channel(&g_mhi, SDX55_MHI_CHAN_IP_HW0_OUT);
                            if (drc == SDX55_OK) drc = sdx55_mhi_start_channel(&g_mhi, SDX55_MHI_CHAN_IP_HW0_IN);
                            if (g_mhi_lock) IOLockUnlock(g_mhi_lock);
                            __atomic_store_n(&g_ip_hw0_rc, drc, __ATOMIC_RELEASE);
                            if (drc == SDX55_OK) {
                                __atomic_store_n(&g_ip_hw0_ready, 1u, __ATOMIC_RELEASE);
                            }
                            IOLog("enuma bb: IP_HW0 (chan 100/101) init rc=%d\n", drc);
                        }
                    }
                }
            } else if (pkt.type == SDX55_QRTR_TYPE_DATA && pkt.payload && pkt.payload_len > 0u) {
                if (pkt.dst_port == SDX55_TFTP_PORT_V1 || pkt.dst_port == SDX55_TFTP_PORT_V3 ||
                    (pkt.dst_port >= SDX55_TFTP_XFER_PORT_BASE &&
                     pkt.dst_port < SDX55_TFTP_XFER_PORT_BASE + SDX55_TFTP_SLOTS)) {
                    (void)sdx55_tftp_serve(&g_tftp, pkt.dst_port, pkt.src_node, pkt.src_port,
                                           pkt.payload, pkt.payload_len, &g_tftp_ops, nullptr);
                } else if (pkt.dst_port == SDX55_RMTFS_LOCAL_PORT) {
                    rmtfs_qmi_cnt++;
                    size_t resp_len = 0u;
                    if (sdx55_rmtfs_handle_qmi(&g_rmtfs, pkt.payload, pkt.payload_len,
                                               g_rmtfs_resp_buf, sizeof(g_rmtfs_resp_buf), &resp_len) == 0 &&
                        resp_len > 0u) {
                        bb_qrtr_send(SDX55_RMTFS_LOCAL_PORT, pkt.src_node, pkt.src_port,
                                     g_rmtfs_resp_buf, static_cast<uint32_t>(resp_len));
                    }
                } else if (pkt.dst_port == SDX55_PROBE_PORT_DMS) {
                    (void)sdx55_probe_decode_dms_rev(pkt.payload, pkt.payload_len, &g_probe_sum);
                    (void)sdx55_probe_decode_dms_cap(pkt.payload, pkt.payload_len, &g_probe_sum);
                    if (sdx55_probe_decode_dms_op_mode(pkt.payload, pkt.payload_len, &g_probe_sum) == SDX55_LOC_OK) {
                        if (__atomic_load_n(&g_dms_op_rx_ms, __ATOMIC_RELAXED) == 0ULL) {
                            __atomic_store_n(&g_dms_op_rx_ms, now_ms, __ATOMIC_RELEASE);
                        }
                        uint32_t hidx = __atomic_load_n(&g_dms_hist_cnt, __ATOMIC_RELAXED);
                        if (hidx < 12u) {
                            uint64_t t0 = (g_dms_hist_t0_ms != 0ULL) ? g_dms_hist_t0_ms : now_ms;
                            g_dms_hist[hidx].t_rel_ms = (now_ms >= t0) ? static_cast<uint32_t>(now_ms - t0) : 0u;
                            g_dms_hist[hidx].op_mode = g_probe_sum.dms_op_mode;
                            g_dms_hist[hidx].hw_restricted = g_probe_sum.dms_hw_restricted;
                            g_dms_hist[hidx].offline_reason = g_probe_sum.dms_offline_reason;
                            __atomic_store_n(&g_dms_hist_cnt, hidx + 1u, __ATOMIC_RELEASE);
                        }
                    }
                    if (sdx55_probe_decode_dms_set_op_mode(pkt.payload, pkt.payload_len, &g_probe_sum) == SDX55_LOC_OK) {
                        IOLog("enuma bb: DMS_SET_OP_MODE resp err=%u\n", (unsigned)g_probe_sum.dms_set_op_err);
                        bb_refresh_dms_nas_probe();
                    }
                    char line[256];
                    if (sdx55_probe_format_diag(&g_probe_sum, line, sizeof(line)) > 0) {
                        IOLog("enuma bb: %s\n", line);
                    }
                } else if (pkt.dst_port == SDX55_PROBE_PORT_PDC) {
                    if (sdx55_probe_decode_pdc_get_selected_resp(pkt.payload, pkt.payload_len, &g_probe_sum) == SDX55_LOC_OK ||
                        sdx55_probe_decode_pdc_get_selected_ind(pkt.payload, pkt.payload_len, &g_probe_sum) == SDX55_LOC_OK) {
                        IOLog("enuma bb: PDC sel valid=%u err=%u ind=%u/%u act=%u pend=%u\n",
                              g_probe_sum.pdc_sel_valid, (unsigned)g_probe_sum.pdc_sel_err,
                              g_probe_sum.pdc_sel_ind_valid, (unsigned)g_probe_sum.pdc_sel_ind_err,
                              g_probe_sum.pdc_sel_has_active, g_probe_sum.pdc_sel_has_pending);
                    } else if (sdx55_probe_decode_pdc_list(pkt.payload, pkt.payload_len, &g_probe_sum) == SDX55_LOC_OK) {
                        IOLog("enuma bb: PDC list valid=%u err=%u ind=%u/%u count=%u\n",
                              g_probe_sum.pdc_list_valid, (unsigned)g_probe_sum.pdc_list_err,
                              g_probe_sum.pdc_list_ind_valid, (unsigned)g_probe_sum.pdc_list_ind_err,
                              g_probe_sum.pdc_config_count);
                    } else if (sdx55_probe_decode_pdc_activate_resp(pkt.payload, pkt.payload_len, &g_probe_sum) == SDX55_LOC_OK ||
                               sdx55_probe_decode_pdc_activate_ind(pkt.payload, pkt.payload_len, &g_probe_sum) == SDX55_LOC_OK) {
                        IOLog("enuma bb: PDC act valid=%u err=%u ind=%u/%u\n",
                              g_probe_sum.pdc_act_valid, (unsigned)g_probe_sum.pdc_act_err,
                              g_probe_sum.pdc_act_ind_valid, (unsigned)g_probe_sum.pdc_act_ind_err);
                        if (g_probe_sum.pdc_act_ind_valid && g_probe_sum.pdc_act_ind_err == 0u) {
                            bb_refresh_pdc_selected();
                            bb_refresh_dms_nas_probe();
                        }
                    }
                } else if (pkt.dst_port == SDX55_PROBE_PORT_UIM) {
                    (void)sdx55_probe_decode_uim_card_status(pkt.payload, pkt.payload_len, &g_probe_sum);
                    if (g_probe_sum.uim_card_present == 1u && g_probe_sum.dms_op_mode_valid &&
                        g_probe_sum.dms_op_mode != SDX55_DMS_OP_MODE_ONLINE &&
                        __atomic_exchange_n(&g_bb_auto_online_done, 1u, __ATOMIC_ACQ_REL) == 0u) {
                        bb_send_dms_set_online();
                    }
                    char line[256];
                    if (sdx55_probe_format_diag(&g_probe_sum, line, sizeof(line)) > 0) {
                        IOLog("enuma bb: %s\n", line);
                    }
                } else if (pkt.dst_port == SDX55_PROBE_PORT_NAS) {
                    (void)sdx55_probe_decode_nas_serving_sys(pkt.payload, pkt.payload_len, &g_probe_sum);
                    (void)sdx55_probe_decode_nas_signal(pkt.payload, pkt.payload_len, &g_probe_sum);
                    char line[256];
                    if (sdx55_probe_format_diag(&g_probe_sum, line, sizeof(line)) > 0) {
                        IOLog("enuma bb: %s\n", line);
                    }
                } else if (pkt.dst_port == SDX55_QMI_LOC_LOCAL_PORT) {
                    const uint8_t qtype = pkt.payload[0];
                    uint16_t msg_id = (pkt.payload_len >= 5u)
                        ? static_cast<uint16_t>(pkt.payload[3] | (pkt.payload[4] << 8)) : 0u;
                    if (qtype == SDX55_QMI_TYPE_RESP && pkt.payload_len >= 7u) {
                        g_loc_fsm.resp_cnt++;
                        g_loc_fsm.last_msg_id = msg_id;
                        uint16_t qmi_err = 0xFFFFu;
                        int prc = sdx55_loc_parse_result_tlv(pkt.payload, pkt.payload_len, &qmi_err);
                        g_loc_fsm.last_qmi_err = (prc == SDX55_LOC_OK) ? qmi_err : 0xFFFFu;
                        IOLog("enuma bb: LOC RESP msg=0x%04x err=%u st=%u\n",
                              msg_id, (unsigned)g_loc_fsm.last_qmi_err, (unsigned)g_loc_fsm.state);
                        if (prc == SDX55_LOC_OK) {
                            if (msg_id == SDX55_LOC_MSG_REG_EVENTS) {
                                bb_loc_exec_action(sdx55_loc_fsm_on_reg_resp(&g_loc_fsm, qmi_err, now_ms));
                            } else if (msg_id == SDX55_LOC_MSG_SET_OP_MODE) {
                                bb_loc_exec_action(sdx55_loc_fsm_on_op_mode_resp(&g_loc_fsm, qmi_err, now_ms));
                            } else if (msg_id == SDX55_LOC_MSG_INJECT_UTC_TIME) {
                                bb_loc_exec_action(sdx55_loc_fsm_on_inj_time_resp(&g_loc_fsm, now_ms));
                            } else if (msg_id == SDX55_LOC_MSG_START) {
                                sdx55_loc_fsm_on_start_resp(&g_loc_fsm, qmi_err, now_ms);
                            } else if (msg_id == SDX55_LOC_MSG_STOP) {
                                sdx55_loc_fsm_on_stop_resp(&g_loc_fsm, qmi_err);
                            }
                        }
                    } else if (qtype == SDX55_QMI_TYPE_IND) {
                        sdx55_loc_fsm_on_ind(&g_loc_fsm, msg_id);
                        if (msg_id == SDX55_LOC_MSG_POS_REPORT_IND) {
                            if (sdx55_loc_decode_position_ind(pkt.payload, pkt.payload_len, &g_loc_fsm.fix) == SDX55_LOC_OK) {
                                sdx55_loc_fsm_on_fix(&g_loc_fsm, now_ms);
                            }
                        } else if (msg_id == SDX55_LOC_MSG_GNSS_SV_INFO_IND) {
                            (void)sdx55_loc_decode_sv_info_ind(pkt.payload, pkt.payload_len, &g_loc_fsm.fix);
                        }
                    }
                } else {
                    (void)coachz_baseband_qrtr(pkt.dst_port, pkt.src_node, pkt.src_port,
                                               pkt.payload, pkt.payload_len);
                }
            }
        }

        if (__atomic_load_n(&g_ip_hw0_ready, __ATOMIC_ACQUIRE) != 0u) {
            for (unsigned dburst = 0u; dburst < 16u; ++dburst) {
                size_t dl_len = 0u;
                int dl_rc = bb_mhi_poll_rx_locked(SDX55_MHI_CHAN_IP_HW0_IN, 8u,
                                                  g_ip_hw0_rx_buf, sizeof(g_ip_hw0_rx_buf), &dl_len);
                if (dl_rc != SDX55_OK || dl_len == 0u) break;
                did_work = true;
                int qrc = sdx55_qmap_decode_iter(g_ip_hw0_rx_buf, dl_len, bb_ip_hw0_on_qmap_ip, nullptr);
                if (qrc < 0) {
                    const uint8_t ip_ver = static_cast<uint8_t>(g_ip_hw0_rx_buf[0] >> 4);
                    if (dl_len >= 20u && (ip_ver == 4u || ip_ver == 6u)) {
                        (void)bb_ip_hw0_on_qmap_ip(nullptr, 0u, g_ip_hw0_rx_buf,
                                                   static_cast<uint32_t>(dl_len), ip_ver);
                    } else {
                        __atomic_add_fetch(&g_data_rx_err, 1u, __ATOMIC_RELAXED);
                    }
                }
            }
        }

        coachz_baseband_poll();
        enuma_baseband_diag[5] = static_cast<uint32_t>(g_mhi.exec_env);
        enuma_baseband_diag[6] = static_cast<uint32_t>(g_mhi.mhi_state);
        enuma_baseband_mhi_diag[4] = g_mhi.discovered_svc_mask;
        enuma_baseband_mhi_diag[5] = (rmtfs_qmi_cnt << 16) | (g_rmtfs.sync_count & 0xFFFFu);
        enuma_baseband_mhi_diag[7] = (g_mhi.rx_packets << 16) | (g_mhi.tx_packets & 0xFFFFu);
        enuma_baseband_bhi_diag[5] = (qrtr_ok_cnt << 16) | (qrtr_bad_cnt & 0xFFFFu);
        if (qrtr_first_hdr != 0u) enuma_baseband_bhi_diag[7] = qrtr_first_hdr;

        if (!did_work) {
            if (idle_streak < 200u) ++idle_streak;
            const uint32_t sleep_ms = (idle_streak >= 100u) ? 100u : ((idle_streak >= 20u) ? 50u : 10u);
            IOSleep(sleep_ms);
        } else {
            idle_streak = 0u;
        }
    }
}

}  // namespace

extern "C" int coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t length)
{
    if (__atomic_load_n(&g_ip_hw0_ready, __ATOMIC_ACQUIRE) == 0u ||
        !ip || length == 0u || length > 3900u || !g_ip_hw0_tx_lock) {
        __atomic_add_fetch(&g_data_tx_err, 1u, __ATOMIC_RELAXED);
        return -1;
    }
    IOLockLock(g_ip_hw0_tx_lock);
    size_t qlen = 0u;
    int rc = sdx55_qmap_encode(g_ip_hw0_tx_buf, sizeof(g_ip_hw0_tx_buf), &qlen, mux, ip, length);
    if (rc == SDX55_OK) {
        rc = bb_mhi_send_locked(SDX55_MHI_CHAN_IP_HW0_OUT, g_ip_hw0_tx_buf, qlen);
    }
    IOLockUnlock(g_ip_hw0_tx_lock);
    if (rc == SDX55_OK) {
        __atomic_add_fetch(&g_data_tx_pkts, 1u, __ATOMIC_RELAXED);
        return 0;
    }
    __atomic_add_fetch(&g_data_tx_err, 1u, __ATOMIC_RELAXED);
    return -1;
}

extern "C" int enuma_baseband_request_op_mode(uint8_t mode)
{
    if (__atomic_load_n(&g_bb_qrtr_active, __ATOMIC_ACQUIRE) == 0u || !g_dms_srv.active) {
        return -1;
    }
    if (mode == 0u || mode == 1u || mode == 2u || mode == 4u) {
        __atomic_store_n(&g_bb_online_req, static_cast<uint32_t>(mode) + 1u, __ATOMIC_RELEASE);
        return 0;
    }
    return -1;
}

extern "C" int enuma_baseband_set_online(void)
{
    return enuma_baseband_request_op_mode(SDX55_DMS_OP_MODE_ONLINE);
}

extern "C" int enuma_baseband_pdc_activate(uint8_t which)
{
    if (__atomic_load_n(&g_bb_qrtr_active, __ATOMIC_ACQUIRE) == 0u || !g_pdc_srv.active) {
        return -1;
    }
    if (which == 0u) {
        __atomic_store_n(&g_bb_pdc_act_req, 1u, __ATOMIC_RELEASE);
        return 0;
    }
    if (which == 1u) {
        __atomic_store_n(&g_bb_pdc_act_req, 2u, __ATOMIC_RELEASE);
        return 0;
    }
    if (which == 2u) {
        __atomic_store_n(&g_bb_pdc_act_req, 3u, __ATOMIC_RELEASE);
        return 0;
    }
    return -1;
}

extern "C" int enuma_baseband_get_data_line(char *out, size_t cap)
{
    if (!out || cap == 0u) return -1;
    uint32_t live_st = sdx55_mhi_read_status(&g_mhi);
    uint32_t sw_rp = 0u, sw_wp = 0u;
    if (g_mhi.initialized && g_mhi.chan_rings[SDX55_MHI_CHAN_IPCR_OUT].configured) {
        sw_rp = static_cast<uint32_t>(g_mhi.chan_rings[SDX55_MHI_CHAN_IPCR_OUT].rp_idx);
        sw_wp = static_cast<uint32_t>(g_mhi.chan_rings[SDX55_MHI_CHAN_IPCR_OUT].wp_idx);
    }
    return snprintf(out, cap, "BB_DATA ip_hw0=%u/%d tx=%u/%u rx=%u/%u retry=%u st=0x%x bar0_bad=%u last_tx=%d sw20=%u/%u dms=%u:%u loc=%u:%u",
                    __atomic_load_n(&g_ip_hw0_ready, __ATOMIC_RELAXED),
                    __atomic_load_n(&g_ip_hw0_rc, __ATOMIC_RELAXED),
                    __atomic_load_n(&g_data_tx_pkts, __ATOMIC_RELAXED),
                    __atomic_load_n(&g_data_tx_err, __ATOMIC_RELAXED),
                    __atomic_load_n(&g_data_rx_pkts, __ATOMIC_RELAXED),
                    __atomic_load_n(&g_data_rx_err, __ATOMIC_RELAXED),
                    __atomic_load_n(&g_sahara_retries, __ATOMIC_RELAXED),
                    live_st,
                    g_mhi.bar0_inaccessible,
                    __atomic_load_n(&g_last_qrtr_tx_rc, __ATOMIC_RELAXED),
                    sw_rp, sw_wp,
                    g_dms_srv.active ? g_dms_srv.node : 0u, g_dms_srv.active ? g_dms_srv.port : 0u,
                    g_loc_srv.active ? g_loc_srv.node : 0u, g_loc_srv.active ? g_loc_srv.port : 0u);
}

static int bb_fmt_snap(const char *tag, const BbFirstErrSnap *s, char *out, size_t cap)
{
    if (!s || !s->valid || !out || cap == 0u) return 0;
    return snprintf(out, cap,
                    "%s trig=%u t=%llu st=0x%x ctrl=0x%x vid=0x%x cmd=0x%x bar=0x%x elbi=0x%x ltssm=0x%x "
                    "g_st=%u g_ef=%u ap2m=0x%x/%u ap2ef=0x%x/%u rclk=0x%x eplk=0x%x l1ss=0x%x er=%u/%u txrc=%d "
                    "m1=%u m2=%u@%llu m0to=%u dmst=%llu rmt=%u/%d "
                    "rbase=0x%llx rlen=0x%llx rp=0x%llx wp=0x%llx sw=%u/%u\r\n"
                    "%s_CH20 %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\r\n",
                    tag, s->trigger, static_cast<unsigned long long>(s->t_ms),
                    s->bar0_mhi_st, s->bar0_mhi_ctrl, s->ep_vid_did, s->ep_cmd, s->ep_bar0,
                    s->elbi_stts, s->parf_ltssm, s->gpio_mdm_st, s->gpio_mdm_err,
                    s->ap2m_cfg, s->ap2m_lvl,
                    s->ap2ef_cfg, s->ap2ef_lvl,
                    s->rc_lnkctl, s->ep_lnkctl, s->ep_l1ss_ctl1,
                    s->er4_rp, s->er2_rp, s->last_tx_rc,
                    s->m1_cnt, s->m2_cnt, static_cast<unsigned long long>(s->first_m2_ms),
                    s->m0_to_cnt, static_cast<unsigned long long>(s->dms_op_ms),
                    s->rmt_lkp_cnt, s->rmt_ann_rc,
                    static_cast<unsigned long long>(s->ch20_rbase),
                    static_cast<unsigned long long>(s->ch20_rlen),
                    static_cast<unsigned long long>(s->ch20_rp),
                    static_cast<unsigned long long>(s->ch20_wp),
                    s->ch20_sw_rp, s->ch20_sw_wp,
                    tag,
                    s->ch20_raw[0], s->ch20_raw[1], s->ch20_raw[2], s->ch20_raw[3],
                    s->ch20_raw[4], s->ch20_raw[5], s->ch20_raw[6], s->ch20_raw[7],
                    s->ch20_raw[8], s->ch20_raw[9], s->ch20_raw[10]);
}

extern "C" int enuma_baseband_get_snap_lines(char *out, size_t cap)
{
    if (!out || cap == 0u) return -1;
    int n = 0;
    if (__atomic_load_n(&g_snap_ok_latched, __ATOMIC_ACQUIRE) == 2u) {
        int w1 = bb_fmt_snap("BB_SNAP_OK", &g_snap_ok, out, cap);
        if (w1 > 0 && static_cast<size_t>(w1) < cap) n = w1;
    }
    if (__atomic_load_n(&g_snap_err_latched, __ATOMIC_ACQUIRE) == 2u) {
        int w2 = bb_fmt_snap("BB_SNAP_ERR", &g_snap_err, out + n, cap - static_cast<size_t>(n));
        if (w2 > 0 && static_cast<size_t>(n + w2) < cap) n += w2;
    }
    int w3 = snprintf(out + n, cap - static_cast<size_t>(n),
                      "BB_RMTFS seed=%u/%u/%u/%u req=%u open=%u alloc=%u r=%u w=%u err=%u last_err=%u sync=%u lkp=%u ann=%d\r\n"
                      "BB_SAH_EFS id16=%u:%u:%llu:%llu id17=%u:%u:%llu:%llu id20=%u:%u:%llu:%llu\r\n",
                      g_rmtfs_seed_bytes[0], g_rmtfs_seed_bytes[1], g_rmtfs_seed_bytes[2], g_rmtfs_seed_bytes[3],
                      __atomic_load_n(&g_rmtfs.req_count, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs.open_cnt, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs.alloc_cnt, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs.rw_read_cnt, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs.rw_write_cnt, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs.dev_err_cnt, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs.last_err, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs.sync_count, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs_lookup_cnt, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_rmtfs_ann_rc, __ATOMIC_RELAXED),
                      __atomic_load_n(&g_sahara_efs_src[0], __ATOMIC_ACQUIRE),
                      __atomic_load_n(&g_sahara_efs_reqs[0], __ATOMIC_RELAXED),
                      static_cast<unsigned long long>(__atomic_load_n(&g_sahara_efs_max_end[0], __ATOMIC_RELAXED)),
                      static_cast<unsigned long long>(__atomic_load_n(&g_sahara_efs_bytes[0], __ATOMIC_RELAXED)),
                      __atomic_load_n(&g_sahara_efs_src[1], __ATOMIC_ACQUIRE),
                      __atomic_load_n(&g_sahara_efs_reqs[1], __ATOMIC_RELAXED),
                      static_cast<unsigned long long>(__atomic_load_n(&g_sahara_efs_max_end[1], __ATOMIC_RELAXED)),
                      static_cast<unsigned long long>(__atomic_load_n(&g_sahara_efs_bytes[1], __ATOMIC_RELAXED)),
                      __atomic_load_n(&g_sahara_efs_src[2], __ATOMIC_ACQUIRE),
                      __atomic_load_n(&g_sahara_efs_reqs[2], __ATOMIC_RELAXED),
                      static_cast<unsigned long long>(__atomic_load_n(&g_sahara_efs_max_end[2], __ATOMIC_RELAXED)),
                      static_cast<unsigned long long>(__atomic_load_n(&g_sahara_efs_bytes[2], __ATOMIC_RELAXED)));
    if (w3 > 0) {
        if (static_cast<size_t>(n + w3) < cap) n += w3;
        else n = static_cast<int>(cap - 1u);
    }
    uint32_t hcnt = __atomic_load_n(&g_dms_hist_cnt, __ATOMIC_ACQUIRE);
    if (hcnt > 0u && static_cast<size_t>(n) + 16u < cap) {
        int wh = snprintf(out + n, cap - static_cast<size_t>(n), "BB_DMS_HIST");
        if (wh > 0 && static_cast<size_t>(n + wh) < cap) n += wh;
        for (uint32_t i = 0u; i < hcnt && i < 12u; ++i) {
            int we = snprintf(out + n, cap - static_cast<size_t>(n), " %u:%u",
                              g_dms_hist[i].t_rel_ms, static_cast<unsigned>(g_dms_hist[i].op_mode));
            if (we > 0 && static_cast<size_t>(n + we) < cap) n += we;
            else break;
        }
        int wn = snprintf(out + n, cap - static_cast<size_t>(n), "\r\n");
        if (wn > 0 && static_cast<size_t>(n + wn) < cap) n += wn;
    }
    if (static_cast<size_t>(n) + 64u < cap) {
        int wt = snprintf(out + n, cap - static_cast<size_t>(n),
                          "BB_TFTP req=%u r=%u w=%u miss=%u ref=%u blk=%u err=%u",
                          __atomic_load_n(&g_tftp.reqs, __ATOMIC_RELAXED),
                          __atomic_load_n(&g_tftp.reads, __ATOMIC_RELAXED),
                          __atomic_load_n(&g_tftp.writes, __ATOMIC_RELAXED),
                          __atomic_load_n(&g_tftp.missing, __ATOMIC_RELAXED),
                          __atomic_load_n(&g_tftp.refused, __ATOMIC_RELAXED),
                          __atomic_load_n(&g_tftp.blocks_sent, __ATOMIC_RELAXED),
                          __atomic_load_n(&g_tftp.send_err, __ATOMIC_RELAXED));
        if (wt > 0 && static_cast<size_t>(n + wt) < cap) n += wt;
        uint32_t lcnt = __atomic_load_n(&g_qrtr_lkp_cnt, __ATOMIC_ACQUIRE);
        if (lcnt > 0u) {
            int wl = snprintf(out + n, cap - static_cast<size_t>(n), " lkp=");
            if (wl > 0 && static_cast<size_t>(n + wl) < cap) n += wl;
            for (uint32_t i = 0u; i < lcnt && i < 8u; ++i) {
                int we = snprintf(out + n, cap - static_cast<size_t>(n), "%s0x%x",
                                  (i ? "," : ""), g_qrtr_lkp_svcs[i]);
                if (we > 0 && static_cast<size_t>(n + we) < cap) n += we;
                else break;
            }
        }
        uint32_t scnt = __atomic_load_n(&g_qrtr_srv_cnt, __ATOMIC_ACQUIRE);
        if (scnt > 0u) {
            int ws = snprintf(out + n, cap - static_cast<size_t>(n), " srv=");
            if (ws > 0 && static_cast<size_t>(n + ws) < cap) n += ws;
            for (uint32_t i = 0u; i < scnt && i < 64u; ++i) {
                int we = snprintf(out + n, cap - static_cast<size_t>(n), "%s0x%x",
                                  (i ? "," : ""), g_qrtr_srv_svcs[i]);
                if (we > 0 && static_cast<size_t>(n + we) < cap) n += we;
                else break;
            }
        }
        int wn = snprintf(out + n, cap - static_cast<size_t>(n), "\r\n");
        if (wn > 0 && static_cast<size_t>(n + wn) < cap) n += wn;
    }
    return n;
}

extern "C" void coachz_modem_data_receiver(void (*receiver)(uint32_t mux, const uint8_t *ip,
                                                            uint32_t length, uint32_t ip_version))
{
    g_modem_data_rx = receiver;
}

extern "C" void enuma_gnss_set_display(int on)
{
    __atomic_store_n(&g_loc_pending_disp, on ? 1 : 0, __ATOMIC_RELEASE);
}

extern "C" int enuma_gnss_self_test(int acquire)
{
    if (__atomic_load_n(&g_bb_qrtr_active, __ATOMIC_ACQUIRE) == 0u) return -1;
    __atomic_fetch_or(&g_loc_pending_req_mask, acquire ? 1u : 2u, __ATOMIC_RELEASE);
    return 0;
}

extern "C" int enuma_baseband_get_probe_line(char *out, size_t cap)
{
    return sdx55_probe_format_diag(&g_probe_sum, out, cap);
}

extern "C" int enuma_gnss_get_diag_line(char *out, size_t cap)
{
    return sdx55_loc_format_diag(&g_loc_fsm, out, cap);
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
