// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC (kona) Venus 5.x Stage 1 kernel bring-up driver.
// Loads /image/venus.mdt + .bXX read-only from UFS LUN 4 modem_a/modem_b,
// enables VIDEOCC GDSCs, executes TrustZone PAS 0x09 auth & reset,
// attaches GIC SPI 206 IRQ, and initializes HFI Gen1 queues (SYS_INIT).
// Strictly gated behind boot-arg enuma-venus=1 (default 0 / disabled).

#include "EnumaVenus.h"
#include "EnumaVenusCore.h"
#include "../AppsSmmuLock.h"
#include "EnumaVenusTestFrame.h"
#include "J716fFat16.h"
#include "Sm8250LpassAudio.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <libkern/OSAtomic.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" {
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks)
    __attribute__((weak_import));
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst)
    __attribute__((weak_import));
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*fn)(void *), void *ctx,
                           uint32_t *readback, uint64_t *router)
    __attribute__((weak_import));
void enuma_wait_lockscreen_flips(uint32_t min_flips, uint32_t timeout_ms)
    __attribute__((weak_import));
bool enuma_apps_smmu_lock(void) __attribute__((weak_import));
void enuma_apps_smmu_unlock(void) __attribute__((weak_import));
extern volatile uint32_t enuma_audio_diag[8] __attribute__((weak_import));
int vt_paravirt_attach(void) __attribute__((weak_import));
vm_offset_t phystokv(uint64_t pa);

volatile uint32_t enuma_venus_diag[8] = {0};
char enuma_venus_fw_ver[64] = "(none)";
char enuma_venus_last_fault_str[160] = "";
}

namespace {

static volatile uint32_t g_venus_irq_count = 0u;
static void *g_gcc_va = nullptr;
static void *g_vidc_va = nullptr;
static void *g_videocc_va = nullptr;
static IOMemoryDescriptor *g_gcc_desc = nullptr;
static IOMemoryMap *g_gcc_map = nullptr;
static IOMemoryDescriptor *g_vidc_desc = nullptr;
static IOMemoryMap *g_vidc_map = nullptr;
static IOMemoryDescriptor *g_videocc_desc = nullptr;
static IOMemoryMap *g_videocc_map = nullptr;
static IOMemoryDescriptor *g_pil_desc = nullptr;
static IOMemoryMap *g_pil_map = nullptr;
static void *g_pil_va = nullptr;
static IOBufferMemoryDescriptor *g_hfi_buf = nullptr;
static IOMemoryDescriptor *g_hfi_nc_desc = nullptr;
static IOMemoryMap *g_hfi_nc_map = nullptr;
static uint8_t *g_hfi_va = nullptr;
static uint64_t g_hfi_pa = 0ULL;
static IOLock *g_venus_lock = nullptr;

static inline uint32_t venus_le32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

static inline uint16_t venus_le16(const uint8_t *p)
{
    return static_cast<uint16_t>(p[0]) |
           static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

static inline uint32_t mmio_rd32(void *base, uint32_t off)
{
    return *reinterpret_cast<volatile uint32_t *>(static_cast<uint8_t *>(base) + off);
}

static inline void mmio_wr32(void *base, uint32_t off, uint32_t val)
{
    *reinterpret_cast<volatile uint32_t *>(static_cast<uint8_t *>(base) + off) = val;
}

static void venus_dcache_clean_inv(const void *va, size_t len)
{
    if (!va || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(va) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~static_cast<uintptr_t>(63u);
    for (uintptr_t p = start; p < end; p += 64u) {
        __asm__ volatile("dc civac, %0" : : "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" : : : "memory");
}

static void venus_dcache_clean(const void *va, size_t len)
{
    if (!va || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(va) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~static_cast<uintptr_t>(63u);
    for (uintptr_t p = start; p < end; p += 64u) {
        __asm__ volatile("dc cvac, %0" : : "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" : : : "memory");
}

static bool venus_map_mmio(uint64_t phys, uint64_t size,
                           IOMemoryDescriptor **out_desc,
                           IOMemoryMap **out_map,
                           void **out_va);

/* SM8250 apps_smmu@15000000 CB8 Stage-1 mapper (shared with audio 1:1 identity).
 *   T0SZ=30 (16 GiB VA, L1[0..15]):
 *     L1[1..15] (0x40000000..0x3FFFFFFFF) = 1 GiB 1:1 identity blocks (keeps audio & HFI glitch-free)
 *     L1[0]     (0x00000000..0x3FFFFFFF)  = L2 table (Page 1):
 *       L2[304..431] (0x26000000..0x35FFFFFF, 256 MiB = 65536 x 4 KiB) -> L3 pages 2..129
 *       All other L2[j] = 2 MiB 1:1 identity blocks. */
namespace {

constexpr uint32_t kVenusIovaBase     = 0x26000000u;
constexpr uint32_t kVenusIovaL2Start  = 304u; /* 0x26000000 / 2 MiB */
constexpr uint32_t kVenusIovaL2Count  = 208u; /* 416 MiB (0x26000000..0x3FFFFFFF) for 4K60 */
constexpr uint32_t kVenusIovaPages    = kVenusIovaL2Count * 512u; /* 106496 */
constexpr uint32_t kVenusPtPages      = 2u + kVenusIovaL2Count;   /* 210 pages = 840 KiB */

constexpr uint64_t kSmmuDescBlock = 0x1ULL;
constexpr uint64_t kSmmuDescTable = 0x3ULL;
constexpr uint64_t kSmmuDescPage  = 0x3ULL;
constexpr uint64_t kSmmuDescApRw  = 1ULL << 6;  /* AP[2:1]=0b01: RW for privileged & unprivileged */
constexpr uint64_t kSmmuDescAf    = 1ULL << 10;
constexpr uint64_t kSmmuDescShOut = 2ULL << 8;
constexpr uint64_t kSmmuDescAttr0 = 0ULL << 2; /* MAIR[0] = 0x44 (Normal NC) */
constexpr uint64_t kSmmuPaMask    = 0x0000FFFFFFFFF000ULL;

struct VenusSmmuCtx {
    IOMemoryDescriptor *smmuDesc;
    IOMemoryMap *smmuMap;
    void *smmuVa;
    uint32_t cb;
    uint32_t cbOff;
    uint32_t origSctlr;
    IOBufferMemoryDescriptor *ptDesc;
    uint64_t *ptVa;
    uint64_t ptPa;
    uint32_t bitmap[kVenusIovaPages / 32u]; /* 8 KiB */
    struct IovaRec { uint32_t iova; uint32_t size; };
    IovaRec last_unmap[8];
    uint32_t last_unmap_idx;
    IovaRec last_map[8];
    uint32_t last_map_idx;
    IOLock *lock;
    bool ready;
    bool faulted;
    uint32_t quarantined_pages;
};

static VenusSmmuCtx g_vsmmu = {};

static int vsmmu_tlbi_sync_locked(void)
{
    if (!g_vsmmu.smmuVa) return -5;
    mmio_wr32(g_vsmmu.smmuVa, g_vsmmu.cbOff + 0x618u, 0u); /* CB_TLBIALL */
    __asm__ volatile("dsb sy" : : : "memory");
    mmio_wr32(g_vsmmu.smmuVa, g_vsmmu.cbOff + 0x7F0u, 0u); /* CB_TLBSYNC */
    __asm__ volatile("dsb sy" : : : "memory");
    for (unsigned i = 0u; i < 10000u; ++i) {
        if ((mmio_rd32(g_vsmmu.smmuVa, g_vsmmu.cbOff + 0x7F4u) & 1u) == 0u) return 0;
        IODelay(1u);
    }
    g_vsmmu.faulted = true;
    enuma_venus_diag[5] = enuma_venus_diag[5] + 1u;
    return -110;
}

static bool vsmmu_bitmap_test(uint32_t idx)
{
    return (g_vsmmu.bitmap[idx >> 5] & (1u << (idx & 31u))) != 0u;
}

static void vsmmu_bitmap_set(uint32_t idx)
{
    g_vsmmu.bitmap[idx >> 5] |= (1u << (idx & 31u));
}

static void vsmmu_bitmap_clear(uint32_t idx)
{
    g_vsmmu.bitmap[idx >> 5] &= ~(1u << (idx & 31u));
}

static bool venus_smmu_init_cb8(void)
{
    if (g_vsmmu.ready) return true;
    if (!g_vsmmu.lock) g_vsmmu.lock = IOLockAlloc();
    if (!venus_map_mmio(ENUMA_APPS_SMMU_PHYS, ENUMA_APPS_SMMU_SIZE,
                        &g_vsmmu.smmuDesc, &g_vsmmu.smmuMap, &g_vsmmu.smmuVa)) {
        enuma_venus_diag[5] = 0xDEAD0001u;
        return false;
    }

    const uint32_t idr0 = mmio_rd32(g_vsmmu.smmuVa, 0x20u);
    const uint32_t idr1 = mmio_rd32(g_vsmmu.smmuVa, 0x24u);
    const uint32_t idr2 = mmio_rd32(g_vsmmu.smmuVa, 0x28u);
    const uint32_t gfsr = mmio_rd32(g_vsmmu.smmuVa, 0x48u);
    const bool exids = (idr0 & (1u << 8)) != 0u;
    uint32_t num_smr = idr0 & 0xFFu;
    if (num_smr == 0u || num_smr > 128u) num_smr = 128u;
    const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    const uint32_t num_pages = 1u << (((idr1 >> 28) & 0x7u) + 1u);
    const uint32_t cb_base = num_pages * pg;
    const uint32_t gr1_base = pg;
    const uint32_t id_bits = exids ? 0xFFFFu : 0x7FFFu;

    int found_cb = -1;
    uint32_t f_slot = 0u, f_smr = 0u, f_s2cr = 0u;
    for (uint32_t i = 0u; i < num_smr; ++i) {
        const uint32_t smr = mmio_rd32(g_vsmmu.smmuVa, 0x800u + i * 4u);
        const uint32_t s2cr = mmio_rd32(g_vsmmu.smmuVa, 0xC00u + i * 4u);
        const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & (1u << 31)) != 0u);
        if (!valid) continue;
        const uint32_t id = smr & id_bits;
        const uint32_t mask = (smr >> 16) & id_bits;
        if ((id & ~mask) == (ENUMA_VENUS_SMMU_NS_SID & ~mask) && ((s2cr >> 16) & 3u) == 0u) {
            found_cb = static_cast<int>(s2cr & 0xFFu);
            f_slot = i; f_smr = smr; f_s2cr = s2cr;
            break;
        }
    }
    IOLog("EnumaVenus: SMMU venus_ns(0x2100) found=%d cb=%d slot=%u smr=0x%08x s2cr=0x%08x gfsr=0x%08x\n",
          found_cb >= 0 ? 1 : 0, found_cb, f_slot, f_smr, f_s2cr, gfsr);
    if (found_cb < 0) {
        enuma_venus_diag[5] = gfsr ? gfsr : 0xDEAD2100u;
        return false;
    }

    const uint32_t cb = static_cast<uint32_t>(found_cb);
    const uint32_t cb_off = cb_base + cb * pg;
    if (cb_off + pg > ENUMA_APPS_SMMU_SIZE) {
        enuma_venus_diag[5] = 0xDEAD0002u;
        return false;
    }

    const uint32_t cbar = mmio_rd32(g_vsmmu.smmuVa, gr1_base + cb * 4u);
    const uint32_t cba2r = mmio_rd32(g_vsmmu.smmuVa, gr1_base + 0x800u + cb * 4u);
    const uint32_t sctlr = mmio_rd32(g_vsmmu.smmuVa, cb_off + 0x00u);
    IOLog("EnumaVenus: CB%u cbar=0x%08x cba2r=0x%08x sctlr=0x%08x\n", cb, cbar, cba2r, sctlr);
    if ((sctlr & 1u) != 0u || (cba2r & 1u) == 0u) {
        enuma_venus_diag[5] = 0xDEAD0003u;
        return false;
    }

    const size_t pt_bytes = static_cast<size_t>(kVenusPtPages) * 4096u;
    g_vsmmu.ptDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        static_cast<mach_vm_size_t>(pt_bytes), 0xFFFFFFFFULL);
    if (!g_vsmmu.ptDesc || g_vsmmu.ptDesc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        enuma_venus_diag[5] = 0xDEAD0004u;
        return false;
    }
    IOByteCount seg = 0;
    const uint64_t pt_pa = static_cast<uint64_t>(g_vsmmu.ptDesc->getPhysicalSegment(0, &seg, kIOMemoryMapperNone));
    uint64_t *pt_va = static_cast<uint64_t *>(g_vsmmu.ptDesc->getBytesNoCopy());
    if (!pt_va || !pt_pa || seg < pt_bytes) {
        enuma_venus_diag[5] = 0xDEAD0005u;
        return false;
    }
    memset(pt_va, 0, pt_bytes);

    uint64_t *l1 = pt_va;
    uint64_t *l2 = pt_va + 512u;
    const uint64_t l2_pa = pt_pa + 4096ULL;
    l1[0] = (l2_pa & kSmmuPaMask) | kSmmuDescTable;
    for (uint32_t i = 1u; i < 16u; ++i) {
        l1[i] = (static_cast<uint64_t>(i) << 30) | kSmmuDescAf | kSmmuDescShOut | kSmmuDescApRw | kSmmuDescAttr0 | kSmmuDescBlock;
    }
    for (uint32_t j = 0u; j < 512u; ++j) {
        if (j >= kVenusIovaL2Start && j < kVenusIovaL2Start + kVenusIovaL2Count) {
            const uint32_t l3_idx = j - kVenusIovaL2Start;
            const uint64_t l3_pa = pt_pa + static_cast<uint64_t>(2u + l3_idx) * 4096ULL;
            l2[j] = (l3_pa & kSmmuPaMask) | kSmmuDescTable;
        } else {
            l2[j] = (static_cast<uint64_t>(j) << 21) | kSmmuDescAf | kSmmuDescShOut | kSmmuDescApRw | kSmmuDescAttr0 | kSmmuDescBlock;
        }
    }
    venus_dcache_clean(pt_va, pt_bytes);

    g_vsmmu.cb = cb;
    g_vsmmu.cbOff = cb_off;
    g_vsmmu.origSctlr = sctlr;
    g_vsmmu.ptVa = pt_va;
    g_vsmmu.ptPa = pt_pa;

    const bool locked = (&enuma_apps_smmu_lock) ? enuma_apps_smmu_lock() : false;
    const uint32_t oas = (idr2 >> 4) & 0x7u;
    const uint32_t tcr2 = (7u << 15) | (1u << 4) | (oas & 0x7u);
    const uint32_t tcr  = (2u << 30) | 0x2000u | 30u | (1u << 23); /* T0SZ=30 -> 16 GiB VA */
    const uint64_t asid_hi = static_cast<uint64_t>(cb) << 48;
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x10u, tcr2);
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x30u, tcr);
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x20u, static_cast<uint32_t>(pt_pa & 0xFFFFFFFFULL));
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x24u, static_cast<uint32_t>((pt_pa | asid_hi) >> 32));
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x28u, 0u);
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x2Cu, static_cast<uint32_t>(asid_hi >> 32));
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x38u, 0x0000FF44u);
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x3Cu, 0u);
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x58u, 0xFFFFFFFFu);
    __asm__ volatile("dsb sy" : : : "memory");
    vsmmu_tlbi_sync_locked();
    mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x00u, 0x1167u);
    __asm__ volatile("dsb sy" : : : "memory");
    IODelay(50u);
    const uint32_t fsr = mmio_rd32(g_vsmmu.smmuVa, cb_off + 0x58u);
    if ((fsr & 0xC00001FEu) != 0u) {
        mmio_wr32(g_vsmmu.smmuVa, cb_off + 0x00u, sctlr);
        __asm__ volatile("dsb sy" : : : "memory");
        if (locked && &enuma_apps_smmu_unlock) enuma_apps_smmu_unlock();
        enuma_venus_diag[5] = fsr;
        IOLog("EnumaVenus: CB%u enable FAULT fsr=0x%08x (rolled back)\n", cb, fsr);
        return false;
    }
    if (locked && &enuma_apps_smmu_unlock) enuma_apps_smmu_unlock();
    g_vsmmu.ready = true;
    enuma_venus_diag[5] = 0u;
    IOLog("EnumaVenus: CB%u Stage-1 active (T0SZ=30, IOVA 0x%08x..0x%08x)\n",
          cb, kVenusIovaBase, kVenusIovaBase + kVenusIovaPages * 4096u);
    return true;
}

} // namespace

static void vsmmu_refresh_fsr(void)
{
    if (!g_vsmmu.ready || !g_vsmmu.smmuVa) return;
    const uint32_t fsr = mmio_rd32(g_vsmmu.smmuVa, g_vsmmu.cbOff + 0x58u);
    if ((fsr & 0xC00001FEu) != 0u) {
        const uint32_t far_lo = mmio_rd32(g_vsmmu.smmuVa, g_vsmmu.cbOff + 0x60u);
        const uint32_t far_hi = mmio_rd32(g_vsmmu.smmuVa, g_vsmmu.cbOff + 0x64u);
        enuma_venus_diag[5] = fsr;
        const bool locked = (&enuma_apps_smmu_lock) ? enuma_apps_smmu_lock() : false;
        mmio_wr32(g_vsmmu.smmuVa, g_vsmmu.cbOff + 0x58u, fsr);
        __asm__ volatile("dsb sy" : : : "memory");
        if (locked && &enuma_apps_smmu_unlock) enuma_apps_smmu_unlock();
        static volatile uint32_t s_fault_logs = 0u;
        uint32_t n = __atomic_fetch_add(&s_fault_logs, 1u, __ATOMIC_RELAXED);
        if (n < 8u) {
            uint64_t far64 = (static_cast<uint64_t>(far_hi) << 32) | far_lo;
            uint64_t pte = 0ULL;
            if (g_vsmmu.ptVa && far64 >= kVenusIovaBase &&
                far64 < static_cast<uint64_t>(kVenusIovaBase) + static_cast<uint64_t>(kVenusIovaPages) * 4096ULL) {
                uint32_t idx = static_cast<uint32_t>((far64 - kVenusIovaBase) >> 12);
                pte = g_vsmmu.ptVa[2u * 512u + idx];
            }
            const char *hit_kind = "none";
            uint32_t hit_iova = 0u, hit_sz = 0u;
            for (unsigned i = 0u; i < 8u; ++i) {
                const auto &r = g_vsmmu.last_unmap[i];
                if (r.size && far64 >= r.iova && far64 < static_cast<uint64_t>(r.iova) + r.size + 0x40000ULL) {
                    hit_kind = "unmap"; hit_iova = r.iova; hit_sz = r.size; break;
                }
            }
            if (hit_sz == 0u) {
                for (unsigned i = 0u; i < 8u; ++i) {
                    const auto &r = g_vsmmu.last_map[i];
                    if (r.size && far64 >= r.iova && far64 < static_cast<uint64_t>(r.iova) + r.size + 0x40000ULL) {
                        hit_kind = "map"; hit_iova = r.iova; hit_sz = r.size; break;
                    }
                }
            }
            if (enuma_venus_last_fault_str[0] == '\0') {
                char sfr_s[52];
                size_t sp = 0u;
                sfr_s[0] = '\0';
                if (g_hfi_va) {
                    const uint8_t *sfr = g_hfi_va + ENUMA_HFI_SFR_OFFSET + 4u;
                    while (sp < 48u && sfr[sp] != 0u) {
                        uint8_t ch = sfr[sp];
                        sfr_s[sp] = (ch >= 0x20u && ch <= 0x7Eu) ? static_cast<char>(ch) : ' ';
                        sp++;
                    }
                    sfr_s[sp] = '\0';
                }
                snprintf(enuma_venus_last_fault_str, sizeof(enuma_venus_last_fault_str),
                         "fsr=0x%08x far=0x%08x%08x pte=0x%llx near=%s(0x%08x+0x%x) sfr=[%s]",
                         fsr, far_hi, far_lo,
                         static_cast<unsigned long long>(pte), hit_kind, hit_iova, hit_sz, sfr_s);
            }
            IOLog("EnumaVenus: CB%u FAULT #%u fsr=0x%08x far=0x%08x%08x pte=0x%llx near=%s(0x%08x+0x%x)\n",
                  g_vsmmu.cb, n + 1u, fsr, far_hi, far_lo,
                  static_cast<unsigned long long>(pte), hit_kind, hit_iova, hit_sz);
        }
    }
}

extern "C" int enuma_venus_smmu_map_desc(void *iomem_desc, uint32_t size, uint32_t *out_iova)
{
    if (!g_vsmmu.ready || !iomem_desc || size == 0u || !out_iova) return -22;
    auto *desc = static_cast<IOMemoryDescriptor *>(iomem_desc);
    const uint32_t npages = (size + 4095u) >> 12;
    if (npages == 0u || npages > kVenusIovaPages) return -12;

    if (!g_vsmmu.lock) g_vsmmu.lock = IOLockAlloc();
    IOLockLock(g_vsmmu.lock);
    uint32_t run_start = 0u, run_len = 0u;
    for (uint32_t i = 0u; i < kVenusIovaPages; ++i) {
        if (!vsmmu_bitmap_test(i)) {
            if (run_len == 0u) run_start = i;
            if (++run_len == npages) break;
        } else {
            run_len = 0u;
        }
    }
    if (run_len < npages) {
        IOLockUnlock(g_vsmmu.lock);
        return -12;
    }

    uint64_t *l3_base = g_vsmmu.ptVa + 2u * 512u;
    IOByteCount off = 0;
    for (uint32_t p = 0u; p < npages; ++p) {
        IOByteCount seg = 0;
        uint64_t pa = static_cast<uint64_t>(desc->getPhysicalSegment(off, &seg, kIOMemoryMapperNone));
        if (pa == 0ULL || seg == 0u || (pa & 0xFFFull) != 0ULL) {
            for (uint32_t q = 0u; q < p; ++q) {
                l3_base[run_start + q] = 0ULL;
                vsmmu_bitmap_clear(run_start + q);
            }
            if (p > 0u) venus_dcache_clean(l3_base + run_start, size_t(p) * sizeof(uint64_t));
            IOLockUnlock(g_vsmmu.lock);
            return -14;
        }
        l3_base[run_start + p] = (pa & kSmmuPaMask) | kSmmuDescAf | kSmmuDescShOut | kSmmuDescApRw | kSmmuDescAttr0 | kSmmuDescPage;
        vsmmu_bitmap_set(run_start + p);
        off += 4096u;
    }
    venus_dcache_clean(l3_base + run_start, size_t(npages) * sizeof(uint64_t));
    const bool smmu_lk = (&enuma_apps_smmu_lock) ? enuma_apps_smmu_lock() : false;
    const int tlbi_rc = vsmmu_tlbi_sync_locked();
    if (smmu_lk && &enuma_apps_smmu_unlock) enuma_apps_smmu_unlock();
    if (tlbi_rc != 0) {
        for (uint32_t q = 0u; q < npages; ++q) {
            l3_base[run_start + q] = 0ULL;
            /* Keep IOVA quarantined on TLBSYNC timeout so DMA cannot reuse stale TLB. */
        }
        venus_dcache_clean(l3_base + run_start, size_t(npages) * sizeof(uint64_t));
        g_vsmmu.quarantined_pages += npages;
        IOLockUnlock(g_vsmmu.lock);
        return tlbi_rc;
    }
    const uint32_t map_iova = kVenusIovaBase + (run_start << 12);
    g_vsmmu.last_map[g_vsmmu.last_map_idx & 7u] = { map_iova, npages << 12 };
    g_vsmmu.last_map_idx++;
    IOLockUnlock(g_vsmmu.lock);
    *out_iova = map_iova;
    return 0;
}

extern "C" int enuma_venus_smmu_remap_desc(uint32_t iova, void *iomem_desc, uint32_t size)
{
    if (!g_vsmmu.ready || iova < kVenusIovaBase || !iomem_desc || size == 0u) return -22;
    const uint32_t start = (iova - kVenusIovaBase) >> 12;
    const uint32_t npages = (size + 4095u) >> 12;
    if (npages == 0u || start >= kVenusIovaPages || start + npages > kVenusIovaPages) return -22;
    auto *desc = static_cast<IOMemoryDescriptor *>(iomem_desc);

    /* Validate all physical segments BEFORE mutating any PTE so existing mappings stay intact on error. */
    IOByteCount off = 0;
    for (uint32_t p = 0u; p < npages; ++p) {
        IOByteCount seg = 0;
        uint64_t pa = static_cast<uint64_t>(desc->getPhysicalSegment(off, &seg, kIOMemoryMapperNone));
        if (pa == 0ULL || seg == 0u || (pa & 0xFFFull) != 0ULL) return -14;
        off += 4096u;
    }

    if (!g_vsmmu.lock) g_vsmmu.lock = IOLockAlloc();
    IOLockLock(g_vsmmu.lock);
    uint64_t *l3_base = g_vsmmu.ptVa + 2u * 512u;
    off = 0;
    for (uint32_t p = 0u; p < npages; ++p) {
        IOByteCount seg = 0;
        uint64_t pa = static_cast<uint64_t>(desc->getPhysicalSegment(off, &seg, kIOMemoryMapperNone));
        if (pa == 0ULL || seg == 0u || (pa & 0xFFFull) != 0ULL) {
            /* Should not happen after pre-validation; keep slot valid & clean what we updated. */
            venus_dcache_clean(l3_base + start, size_t(p) * sizeof(uint64_t));
            IOLockUnlock(g_vsmmu.lock);
            return -14;
        }
        /* In-place overwrite: PTE remains valid at every instant (no PTE=0 window for Venus AXI writes). */
        l3_base[start + p] = (pa & kSmmuPaMask) | kSmmuDescAf | kSmmuDescShOut | kSmmuDescApRw | kSmmuDescAttr0 | kSmmuDescPage;
        off += 4096u;
    }
    venus_dcache_clean(l3_base + start, size_t(npages) * sizeof(uint64_t));
    const bool smmu_lk = (&enuma_apps_smmu_lock) ? enuma_apps_smmu_lock() : false;
    const int tlbi_rc = vsmmu_tlbi_sync_locked();
    if (smmu_lk && &enuma_apps_smmu_unlock) enuma_apps_smmu_unlock();
    g_vsmmu.last_map[g_vsmmu.last_map_idx & 7u] = { iova, npages << 12 };
    g_vsmmu.last_map_idx++;
    IOLockUnlock(g_vsmmu.lock);
    return tlbi_rc;
}

extern "C" int enuma_venus_smmu_unmap(uint32_t iova, uint32_t size)
{
    if (!g_vsmmu.ready || iova < kVenusIovaBase || size == 0u) return -22;
    const uint32_t start = (iova - kVenusIovaBase) >> 12;
    const uint32_t npages = (size + 4095u) >> 12;
    if (start >= kVenusIovaPages || start + npages > kVenusIovaPages) return -22;

    IOLockLock(g_vsmmu.lock);
    uint64_t *l3_base = g_vsmmu.ptVa + 2u * 512u;
    for (uint32_t p = 0u; p < npages; ++p) {
        l3_base[start + p] = 0ULL;
    }
    venus_dcache_clean(l3_base + start, size_t(npages) * sizeof(uint64_t));
    const bool smmu_lk = (&enuma_apps_smmu_lock) ? enuma_apps_smmu_lock() : false;
    const int tlbi_rc = vsmmu_tlbi_sync_locked();
    if (smmu_lk && &enuma_apps_smmu_unlock) enuma_apps_smmu_unlock();
    if (tlbi_rc == 0) {
        for (uint32_t p = 0u; p < npages; ++p) {
            vsmmu_bitmap_clear(start + p);
        }
    } else {
        /* TLBSYNC timed out: keep bitmap bits set (quarantined) and report failure so caller
         * retains IOMemoryDescriptor instead of returning DMA-accessible pages to the OS. */
        g_vsmmu.quarantined_pages += npages;
    }
    g_vsmmu.last_unmap[g_vsmmu.last_unmap_idx & 7u] = { kVenusIovaBase + (start << 12), npages << 12 };
    g_vsmmu.last_unmap_idx++;
    IOLockUnlock(g_vsmmu.lock);
    return tlbi_rc;
}

static IOBufferMemoryDescriptor *venus_alloc_paged_mapped(size_t size, IODirection dir,
                                                          uint32_t *out_iova, void **out_va)
{
    if (size == 0u || !out_iova || !out_va) return nullptr;
    *out_iova = 0u;
    *out_va = nullptr;
    IOBufferMemoryDescriptor *bm = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, dir | kIOMemoryPageable, static_cast<mach_vm_size_t>(size), 4096u);
    if (!bm || bm->prepare(dir) != kIOReturnSuccess) {
        if (bm) bm->release();
        return nullptr;
    }
    void *va = bm->getBytesNoCopy();
    uint32_t iova = 0u;
    if (!va || enuma_venus_smmu_map_desc(bm, static_cast<uint32_t>(size), &iova) != 0) {
        bm->complete(dir);
        bm->release();
        return nullptr;
    }
    *out_iova = iova;
    *out_va = va;
    return bm;
}

static void venus_delay_us(void *, uint32_t us)
{
    IODelay(us);
}

static bool venus_map_mmio(uint64_t phys, uint64_t size,
                           IOMemoryDescriptor **out_desc,
                           IOMemoryMap **out_map,
                           void **out_va)
{
    *out_desc = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);
    if (!*out_desc) return false;
    *out_map = (*out_desc)->map(kIOMapInhibitCache);
    if (!*out_map) {
        OSSafeReleaseNULL(*out_desc);
        return false;
    }
    *out_va = reinterpret_cast<void *>((*out_map)->getVirtualAddress());
    if (!*out_va) {
        OSSafeReleaseNULL(*out_map);
        OSSafeReleaseNULL(*out_desc);
        return false;
    }
    return true;
}

static bool venus_map_dram_wc(uint64_t phys, uint64_t size,
                              IOMemoryDescriptor **out_desc,
                              IOMemoryMap **out_map,
                              void **out_va)
{
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) return false;
    *out_desc = mem;
    *out_map = mem->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    if (!*out_map) {
        OSSafeReleaseNULL(*out_desc);
        return false;
    }
    *out_va = reinterpret_cast<void *>((*out_map)->getVirtualAddress());
    if (!*out_va) {
        OSSafeReleaseNULL(*out_map);
        OSSafeReleaseNULL(*out_desc);
        return false;
    }
    return true;
}

static int venus_ufs_read_cb(void *ctx, uint64_t lba4k, uint32_t count4k, uint8_t *dst)
{
    const uint32_t lun = *static_cast<const uint32_t *>(ctx);
    return native_ufs_part_read(lun, lba4k, count4k, dst) ? J716F_FAT_OK : J716F_FAT_ERR_IO;
}

static int load_venus_mbn_from_modem(uint8_t **out_buf, size_t *out_len)
{
    if (!out_buf || !out_len) return -1;
    *out_buf = nullptr;
    *out_len = 0u;
    if (!&native_ufs_part_find || !&native_ufs_part_read) return -2;

    uint32_t lun = 0u;
    uint64_t first = 0u, blocks = 0u;
    if (!native_ufs_part_find("modem_a", &lun, &first, &blocks) &&
        !native_ufs_part_find("modem_b", &lun, &first, &blocks)) {
        IOLog("EnumaVenus: modem_a/modem_b GPT not found\n");
        return -3;
    }

    J716fFat16Vol vol = {};
    int frc = j716f_fat16_mount(&vol, venus_ufs_read_cb, &lun, first, blocks);
    if (frc != J716F_FAT_OK) {
        IOLog("EnumaVenus: modem FAT16 mount failed rc=%d lun=%u\n", frc, lun);
        return -4;
    }

    J716fFat16File mdt = {};
    frc = j716f_fat16_find(&vol, "/image/venus.mdt", &mdt);
    if (frc != J716F_FAT_OK || mdt.size < 52u || mdt.size > 65536u) {
        IOLog("EnumaVenus: /image/venus.mdt missing/bad rc=%d sz=%u\n", frc, mdt.size);
        return -5;
    }

    uint8_t *hdr = static_cast<uint8_t *>(IOMallocData(mdt.size));
    if (!hdr) return -6;
    frc = j716f_fat16_read(&vol, &mdt, 0u, hdr, mdt.size);
    if (frc != J716F_FAT_OK || hdr[0] != 0x7fu || hdr[1] != 'E' ||
        hdr[2] != 'L' || hdr[3] != 'F' || hdr[4] != 1u) {
        IOFreeData(hdr, mdt.size);
        return -7;
    }

    const uint32_t phoff = venus_le32(hdr + 28u);
    const uint16_t phentsize = venus_le16(hdr + 42u);
    const uint16_t phnum = venus_le16(hdr + 44u);
    if (phentsize < 32u || phnum == 0u || phnum > 32u ||
        uint64_t(phoff) + uint64_t(phentsize) * phnum > mdt.size) {
        IOFreeData(hdr, mdt.size);
        return -8;
    }

    uint64_t max_end = mdt.size;
    for (uint16_t i = 0u; i < phnum; ++i) {
        const uint8_t *ph = hdr + phoff + uint32_t(i) * phentsize;
        const uint32_t off = venus_le32(ph + 4u);
        const uint32_t fsz = venus_le32(ph + 16u);
        if (fsz == 0u) continue;
        const uint64_t end = uint64_t(off) + fsz;
        if (end > max_end) max_end = end;
    }
    if (enuma_venus_validate_fw_bounds(static_cast<size_t>(max_end), ENUMA_VENUS_PIL_SIZE) != 0) {
        IOFreeData(hdr, mdt.size);
        return -9;
    }

    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(static_cast<size_t>(max_end)));
    if (!buf) {
        IOFreeData(hdr, mdt.size);
        return -10;
    }
    memset(buf, 0, static_cast<size_t>(max_end));
    memcpy(buf, hdr, mdt.size);

    bool ok = true;
    for (uint16_t i = 0u; i < phnum; ++i) {
        const uint8_t *ph = hdr + phoff + uint32_t(i) * phentsize;
        const uint32_t off = venus_le32(ph + 4u);
        const uint32_t fsz = venus_le32(ph + 16u);
        if (fsz == 0u) continue;
        char bname[32];
        snprintf(bname, sizeof(bname), "/image/venus.b%02u", unsigned(i));
        J716fFat16File bf = {};
        if (j716f_fat16_find(&vol, bname, &bf) != J716F_FAT_OK || bf.size < fsz ||
            j716f_fat16_read(&vol, &bf, 0u, buf + off, fsz) != J716F_FAT_OK) {
            IOLog("EnumaVenus: failed reading %s (need=%u got=%u)\n", bname, fsz, bf.size);
            ok = false;
            break;
        }
    }
    IOFreeData(hdr, mdt.size);
    if (!ok) {
        IOFreeData(buf, static_cast<size_t>(max_end));
        return -11;
    }
    *out_buf = buf;
    *out_len = static_cast<size_t>(max_end);
    IOLog("EnumaVenus: loaded Venus ELF read-only from LUN%u modem (%u segs, %zu B)\n",
          lun, unsigned(phnum), *out_len);
    return 0;
}

static volatile uint32_t g_venus_rx_gen = 0u;
static uint32_t g_venus_cur_opp = 0u;
static bool g_venus_mmcx_voted = false;

static void venus_irq_isr(void *)
{
    __atomic_fetch_add(&g_venus_irq_count, 1u, __ATOMIC_RELAXED);
    enuma_venus_diag[3] = __atomic_load_n(&g_venus_irq_count, __ATOMIC_RELAXED);
    uint32_t st = 0u;
    if (g_vidc_va) {
        /* Iris2/V6 (SM8250): read status, clear A2H softint unconditionally, and do NOT
         * write WRAPPER_INTR_CLEAR per upstream Linux venus_isr(). Mask any unexpected
         * non-A2H asserted bits (e.g. WDT) to prevent level-triggered IRQ storms. */
        st = mmio_rd32(g_vidc_va, ENUMA_VIDC_WRAPPER_INTR_STATUS);
        mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_A2HSOFTINTCLR, 1u);
        const uint32_t non_a2h = st & ~ENUMA_VIDC_WRAPPER_INTR_A2H_BIT;
        if (non_a2h != 0u) {
            uint32_t cur_mask = mmio_rd32(g_vidc_va, ENUMA_VIDC_WRAPPER_INTR_MASK);
            uint32_t next_mask = enuma_venus_irq_mask_update(st, cur_mask);
            if (next_mask != cur_mask) {
                mmio_wr32(g_vidc_va, ENUMA_VIDC_WRAPPER_INTR_MASK, next_mask);
            }
            if ((st & ENUMA_VIDC_WRAPPER_INTR_WDT_BIT) != 0u) {
                enuma_venus_diag[4] = st;
            }
        }
    }
    __asm__ volatile("dsb sy" : : : "memory");
    if ((st & ENUMA_VIDC_WRAPPER_INTR_A2H_BIT) != 0u) {
        __atomic_fetch_add(&g_venus_rx_gen, 1u, __ATOMIC_SEQ_CST);
        thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_venus_rx_gen)));
    }
}

static bool enable_cbcr(void *cc_va, uint32_t off)
{
    uint32_t v = mmio_rd32(cc_va, off);
    if (v == 0xFFFFFFFFu) return false;
    mmio_wr32(cc_va, off, v | ENUMA_CBCR_CLK_ENABLE);
    for (uint32_t i = 0u; i < 2000u; ++i) {
        uint32_t cur = mmio_rd32(cc_va, off);
        if (cur != 0xFFFFFFFFu && (cur & ENUMA_CBCR_CLK_OFF) == 0u) {
            return true;
        }
        IODelay(10u);
    }
    return false;
}

static bool enable_gdsc(void *cc_va, uint32_t off)
{
    uint32_t v = mmio_rd32(cc_va, off);
    if (v == 0xFFFFFFFFu) return false;
    v &= ~1u; /* clear SW_COLLAPSE */
    mmio_wr32(cc_va, off, v);
    for (uint32_t i = 0u; i < 500u; ++i) {
        uint32_t cur = mmio_rd32(cc_va, off);
        if (cur != 0xFFFFFFFFu && (cur & ENUMA_GDSCR_PWR_ON) != 0u) {
            return true; /* PWR_ON */
        }
        IODelay(10u);
    }
    return false;
}

extern "C" {
volatile uint32_t enuma_venus_clk_diag[2] = {0};
int enuma_venus_set_opp(uint32_t opp);
}

static bool enable_video_pll0_and_mvs0_rcg(void *cc_va)
{
    uint32_t mode = mmio_rd32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE);
    if (mode == 0xFFFFFFFFu) {
        return false;
    }
    if ((mode & 0x80000005u) != 0x80000005u) {
        /* 37.5 * 19.2 MHz = 720 MHz (SVS corner per upstream Linux videocc-sm8250.c) */
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_L_VAL, 0x25u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_CAL_L_VAL, 0x44u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_ALPHA_VAL, 0x8000u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_CONFIG_CTL, 0x20485699u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_CONFIG_CTL_U, 0x00002261u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_CONFIG_CTL_U1, 0x329A699Cu);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_USER_CTL, 0x00000001u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_USER_CTL_U, 0x00000805u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_USER_CTL_U1, 0x0u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_OPMODE, 0x0u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE, 0x6u);
        IODelay(10u);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_OPMODE, 0x1u);
        bool locked = false;
        for (uint32_t i = 0u; i < 500u; ++i) {
            if ((mmio_rd32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE) & 0x80000000u) != 0u) {
                locked = true;
                break;
            }
            IODelay(10u);
        }
        if (!locked) {
            enuma_venus_clk_diag[0] = mmio_rd32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE);
            return false;
        }
        uint32_t cur = mmio_rd32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE);
        mmio_wr32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE, cur | 0x1u);
    }

    uint32_t cfg = (mmio_rd32(cc_va, ENUMA_VIDEOCC_MVS0_CFG_RCGR) & ~0x071Fu) | (1u << 8) | 1u;
    mmio_wr32(cc_va, ENUMA_VIDEOCC_MVS0_CFG_RCGR, cfg);
    uint32_t cmd = mmio_rd32(cc_va, ENUMA_VIDEOCC_MVS0_CMD_RCGR) | 1u;
    mmio_wr32(cc_va, ENUMA_VIDEOCC_MVS0_CMD_RCGR, cmd);
    for (uint32_t i = 0u; i < 500u; ++i) {
        if ((mmio_rd32(cc_va, ENUMA_VIDEOCC_MVS0_CMD_RCGR) & 1u) == 0u) {
            break;
        }
        IODelay(10u);
    }
    enuma_venus_clk_diag[0] = mmio_rd32(cc_va, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE);
    enuma_venus_clk_diag[1] = mmio_rd32(cc_va, ENUMA_VIDEOCC_MVS0_CFG_RCGR);
    return true;
}

static bool venus_prealloc_hfi_buf(void)
{
    if (g_hfi_buf) return true;
    /* Prefer 1 MiB natively 1 MiB-aligned (256 contiguous 4 KiB pages) before boot fragmentation. */
    g_hfi_buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        static_cast<mach_vm_size_t>(ENUMA_HFI_TOTAL_MEM_BYTES), 0x00000000FFF00000ULL);
    if (g_hfi_buf && g_hfi_buf->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        g_hfi_buf->release();
        g_hfi_buf = nullptr;
    }
    if (!g_hfi_buf) {
        g_hfi_buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
            static_cast<mach_vm_size_t>(0x00200000u), 0x00000000FFFFF000ULL);
        if (g_hfi_buf && g_hfi_buf->prepare(kIODirectionInOut) != kIOReturnSuccess) {
            g_hfi_buf->release();
            g_hfi_buf = nullptr;
        }
    }
    return g_hfi_buf != nullptr;
}

static void venus_bringup_worker(void *, wait_result_t)
{
    /* Pre-allocate contiguous HFI DMA buffer early before SpringBoard fragments 4 KiB pages. */
    (void)venus_prealloc_hfi_buf();

    /* Wait until lockscreen is fully live so COM4 and boot are never impacted */
    if (&enuma_wait_lockscreen_flips) {
        enuma_wait_lockscreen_flips(15u, 180000u);
    } else {
        IOSleep(20000u);
    }
    IOSleep(2000u);

    IOLog("EnumaVenus: starting Stage 1 bring-up (enuma-venus=1, Iris2/V6)\n");

    if (!venus_map_mmio(ENUMA_GCC_BASE_PHYS, 0x00020000ULL,
                        &g_gcc_desc, &g_gcc_map, &g_gcc_va) ||
        !venus_map_mmio(ENUMA_VIDEOCC_BASE_PHYS, ENUMA_VIDEOCC_REG_SIZE,
                        &g_videocc_desc, &g_videocc_map, &g_videocc_va) ||
        !venus_map_mmio(ENUMA_VIDC_BASE_PHYS, ENUMA_VIDC_REG_SIZE,
                        &g_vidc_desc, &g_vidc_map, &g_vidc_va)) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-20);
        IOLog("EnumaVenus: failed to map GCC/VIDEOCC/VIDC MMIO\n");
        return;
    }

    /* 1a. Enable GCC video branch clocks FIRST (fail-closed: never touch VIDEOCC while gated!) */
    bool gcc_ahb = enable_cbcr(g_gcc_va, ENUMA_GCC_VIDEO_AHB_CBCR);
    bool gcc_xo = enable_cbcr(g_gcc_va, ENUMA_GCC_VIDEO_XO_CBCR);
    bool gcc_axi = enable_cbcr(g_gcc_va, ENUMA_GCC_VIDEO_AXI0_CBCR);
    uint32_t r_gahb = mmio_rd32(g_gcc_va, ENUMA_GCC_VIDEO_AHB_CBCR);
    uint32_t r_gxo  = mmio_rd32(g_gcc_va, ENUMA_GCC_VIDEO_XO_CBCR);
    uint32_t r_gaxi = mmio_rd32(g_gcc_va, ENUMA_GCC_VIDEO_AXI0_CBCR);
    IOLog("EnumaVenus: GCC ahb=%d(0x%08x) xo=%d(0x%08x) axi0=%d(0x%08x)\n",
          gcc_ahb ? 1 : 0, r_gahb, gcc_xo ? 1 : 0, r_gxo, gcc_axi ? 1 : 0, r_gaxi);
    if (!gcc_ahb || !gcc_xo) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-21);
        enuma_venus_diag[6] = r_gahb;
        IOLog("EnumaVenus: fail-closed abort before VIDEOCC (GCC gated)\n");
        return;
    }

    /* 1b. Enable VIDEOCC AHB/XO clocks, VIDEO_PLL0 (720 MHz), MVS0 RCG, MVS0C/MVS0 GDSCs & branch clocks */
    bool v_ahb = enable_cbcr(g_videocc_va, ENUMA_VIDEOCC_AHB_CBCR);
    bool v_xo  = enable_cbcr(g_videocc_va, ENUMA_VIDEOCC_XO_CBCR);
    bool pll_ok = enable_video_pll0_and_mvs0_rcg(g_videocc_va);
    if (pll_ok) {
        /* #77: Boot at OPP0 (240 MHz MVS0) to avoid permanent NOM mmcx.lvl vote at idle/1080p.
         * Runtime sessions dynamically scale OPP0 -> OPP1 (1080p60) -> OPP3 (4K60).
         * Explicit boot-arg enuma-venus-opp=0..3 still acts as an upper cap/override. */
        uint32_t want_opp = 0u;
        if (PE_parse_boot_argn("enuma-venus-opp", &want_opp, sizeof(want_opp)) && want_opp > 0u) {
            (void)enuma_venus_set_opp(want_opp);
        }
    }
    IOLog("EnumaVenus: VIDEO_PLL0 ok=%d mode=0x%08x mvs0_rcg=0x%08x\n",
          pll_ok ? 1 : 0, enuma_venus_clk_diag[0], enuma_venus_clk_diag[1]);
    bool c_on  = enable_gdsc(g_videocc_va, ENUMA_VIDEOCC_MVS0C_GDSCR);
    bool c_clk = enable_cbcr(g_videocc_va, ENUMA_VIDEOCC_MVS0C_CBCR);
    bool m_on  = enable_gdsc(g_videocc_va, ENUMA_VIDEOCC_MVS0_GDSCR);
    bool m_clk = enable_cbcr(g_videocc_va, ENUMA_VIDEOCC_MVS0_CBCR);
    uint32_t r_mvs0c_g = mmio_rd32(g_videocc_va, ENUMA_VIDEOCC_MVS0C_GDSCR);
    uint32_t r_mvs0_g  = mmio_rd32(g_videocc_va, ENUMA_VIDEOCC_MVS0_GDSCR);
    IOLog("EnumaVenus: VIDEOCC ahb=%d xo=%d mvs0c=%d/%d(0x%08x) mvs0=%d/%d(0x%08x)\n",
          v_ahb ? 1 : 0, v_xo ? 1 : 0, c_on ? 1 : 0, c_clk ? 1 : 0, r_mvs0c_g,
          m_on ? 1 : 0, m_clk ? 1 : 0, r_mvs0_g);
    if (!c_on || !c_clk) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-22);
        enuma_venus_diag[6] = r_mvs0c_g;
        IOLog("EnumaVenus: fail-closed abort before VIDC (MVS0C off)\n");
        return;
    }
    enuma_venus_diag[0] = static_cast<uint32_t>(ENUMA_VENUS_CLK_ON);

    /* 2. Load Venus firmware read-only from UFS LUN 4 modem_a/modem_b */
    uint8_t *mbn = nullptr;
    size_t mbn_len = 0u;
    int fw_rc = load_venus_mbn_from_modem(&mbn, &mbn_len);
    enuma_venus_diag[2] = static_cast<uint32_t>(fw_rc == 0 ? mbn_len : fw_rc);
    if (fw_rc != 0 || !mbn) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(fw_rc);
        return;
    }

    /* Plan ELF32 PT_LOAD segments directly (Venus MDT has empty msz=0 placeholder PT_LOADs
     * at indices 11/13/15/17 that Sm8250LpassAudio's pil_elf_plan_segments rejects with -71). */
    const uint32_t e_phoff = venus_le32(mbn + 28u);
    const uint16_t e_phentsz = venus_le16(mbn + 42u);
    const uint16_t e_phnum = venus_le16(mbn + 44u);
    if (e_phentsz < 32u || e_phnum == 0u || e_phnum > 32u ||
        uint64_t(e_phoff) + uint64_t(e_phentsz) * e_phnum > mbn_len) {
        IOFreeData(mbn, mbn_len);
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-30);
        return;
    }

    uint64_t min_pa = ~0ULL;
    uint64_t max_pa = 0ULL;
    const uint64_t ehdr_bytes = uint64_t(e_phoff) + uint64_t(e_phentsz) * e_phnum;
    uint64_t hash_off = 0ULL;
    uint64_t hash_bytes = 0ULL;
    for (uint16_t i = 0u; i < e_phnum; ++i) {
        const uint8_t *ph = mbn + e_phoff + uint32_t(i) * e_phentsz;
        const uint32_t p_type = venus_le32(ph + 0u);
        const uint32_t p_off = venus_le32(ph + 4u);
        const uint32_t p_pa = venus_le32(ph + 12u);
        const uint32_t p_fsz = venus_le32(ph + 16u);
        const uint32_t p_msz = venus_le32(ph + 20u);
        const uint32_t p_fl = venus_le32(ph + 24u);
        if (p_type == 0u && ((p_fl >> 24) & 0x7u) == 2u) { /* QCOM_PBT_TYPE_HASH */
            hash_off = p_off;
            hash_bytes = p_fsz;
            continue;
        }
        if (p_type != 1u || (p_fsz == 0u && p_msz == 0u)) continue;
        if (p_fsz > p_msz) {
            IOFreeData(mbn, mbn_len);
            enuma_venus_diag[0] = 0xFFFFFFFFu;
            enuma_venus_diag[1] = static_cast<uint32_t>(-30);
            return;
        }
        if (p_pa < min_pa) min_pa = p_pa;
        uint64_t end = (uint64_t(p_pa) + uint64_t(p_msz) + 0xFFFull) & ~0xFFFull;
        if (end > max_pa) max_pa = end;
    }
    if (min_pa >= max_pa || (max_pa - min_pa) > ENUMA_VENUS_PIL_SIZE) {
        IOFreeData(mbn, mbn_len);
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-30);
        IOLog("EnumaVenus: ELF span invalid min=0x%llx max=0x%llx\n",
              static_cast<unsigned long long>(min_pa),
              static_cast<unsigned long long>(max_pa));
        return;
    }

    if (!venus_map_dram_wc(ENUMA_VENUS_PIL_PHYS, ENUMA_VENUS_PIL_SIZE,
                           &g_pil_desc, &g_pil_map, &g_pil_va)) {
        IOFreeData(mbn, mbn_len);
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-31);
        return;
    }

    /* 3. Build contiguous .mdt metadata buffer (ehdr + phdrs + hash segment) for TZ PAS 0x09 */
    uint8_t *pil_bytes = static_cast<uint8_t *>(g_pil_va);
    memset(pil_bytes, 0, ENUMA_VENUS_PIL_SIZE);
    size_t mdt_len = static_cast<size_t>(ehdr_bytes + hash_bytes);
    if (mdt_len == 0u || hash_off + hash_bytes > mbn_len) {
        IOFreeData(mbn, mbn_len);
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-32);
        return;
    }

    IOBufferMemoryDescriptor *mdt_buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        static_cast<mach_vm_size_t>(mdt_len), 0x00000000FFFFF000ULL);
    if (!mdt_buf || mdt_buf->prepare(kIODirectionOut) != kIOReturnSuccess) {
        if (mdt_buf) mdt_buf->release();
        IOFreeData(mbn, mbn_len);
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-32);
        return;
    }
    uint8_t *meta_va = static_cast<uint8_t *>(mdt_buf->getBytesNoCopy());
    IOByteCount meta_seg_len = 0;
    uint64_t mdt_pa = static_cast<uint64_t>(mdt_buf->getPhysicalSegment(0, &meta_seg_len, kIOMemoryMapperNone));
    memset(meta_va, 0, mdt_len);
    memcpy(meta_va, mbn, static_cast<size_t>(ehdr_bytes));
    if (hash_bytes > 0u) {
        memcpy(meta_va + ehdr_bytes, mbn + hash_off, static_cast<size_t>(hash_bytes));
    }
    venus_dcache_clean_inv(meta_va, mdt_len);

    int64_t smc_r0 = 0;
    uint64_t smc_r1 = 0;
    struct sm8250_pas_ops pas = {nullptr, sm8250_tz_smc_default, venus_delay_us};
    int pas_rc = sm8250_pas_call_ex(&pas, TZ_PIL_INIT_ID, TZ_PIL_INIT_ARGINFO,
                                    ENUMA_VENUS_PAS_ID, mdt_pa, 0u, &smc_r0, &smc_r1);
    enuma_venus_diag[7] = static_cast<uint32_t>(pas_rc);
    IOLog("EnumaVenus: PAS_INIT(0x09) rc=%d r0=%lld r1=0x%llx mdt_pa=0x%llx len=%zu\n",
          pas_rc, static_cast<long long>(smc_r0), static_cast<unsigned long long>(smc_r1),
          static_cast<unsigned long long>(mdt_pa), mdt_len);

    if (pas_rc == 0) {
        pas_rc = sm8250_pas_call_ex(&pas, TZ_PIL_MEM_ID, TZ_PIL_MEM_ARGINFO,
                                    ENUMA_VENUS_PAS_ID, ENUMA_VENUS_PIL_PHYS,
                                    ENUMA_VENUS_PIL_SIZE, &smc_r0, &smc_r1);
        enuma_venus_diag[7] = static_cast<uint32_t>(pas_rc);
        IOLog("EnumaVenus: PAS_MEM(0x09) rc=%d r0=%lld r1=0x%llx\n",
              pas_rc, static_cast<long long>(smc_r0), static_cast<unsigned long long>(smc_r1));
    }

    if (pas_rc == 0) {
        for (uint16_t i = 0u; i < e_phnum; ++i) {
            const uint8_t *ph = mbn + e_phoff + uint32_t(i) * e_phentsz;
            const uint32_t p_type = venus_le32(ph + 0u);
            const uint32_t p_off = venus_le32(ph + 4u);
            const uint32_t p_pa = venus_le32(ph + 12u);
            const uint32_t p_fsz = venus_le32(ph + 16u);
            const uint32_t p_msz = venus_le32(ph + 20u);
            if (p_type != 1u || (p_fsz == 0u && p_msz == 0u)) continue;
            const uint64_t dst_off = uint64_t(p_pa) - min_pa;
            if (p_fsz > 0u && uint64_t(p_off) + p_fsz <= mbn_len &&
                dst_off + p_fsz <= ENUMA_VENUS_PIL_SIZE) {
                memcpy(pil_bytes + dst_off, mbn + p_off, p_fsz);
            }
            if (p_msz > p_fsz && dst_off + p_msz <= ENUMA_VENUS_PIL_SIZE) {
                memset(pil_bytes + dst_off + p_fsz, 0, p_msz - p_fsz);
            }
        }
        __asm__ volatile("dsb sy" : : : "memory");
        OSSafeReleaseNULL(g_pil_map);
        OSSafeReleaseNULL(g_pil_desc);
        g_pil_va = nullptr;
        enuma_venus_diag[0] = static_cast<uint32_t>(ENUMA_VENUS_FW_LOADED);

        pas_rc = sm8250_pas_call_ex(&pas, TZ_PIL_AUTH_RESET_ID, TZ_PIL_AUTH_ARGINFO,
                                    ENUMA_VENUS_PAS_ID, 0u, 0u, nullptr, nullptr);
        enuma_venus_diag[7] = static_cast<uint32_t>(pas_rc);
        IOLog("EnumaVenus: PAS_AUTH_AND_RESET(0x09) rc=%d\n", pas_rc);
    }

    mdt_buf->complete(kIODirectionOut);
    mdt_buf->release();
    IOFreeData(mbn, mbn_len);

    if (pas_rc != 0) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(pas_rc);
        return;
    }

    /* 4. Attach Venus GIC SPI 206 IRQ (6-arg ABI matching EnumaDpuSmmu / EnumaGpuStage1) */
    if (&armcpu_spi_attach) {
        uint32_t irq_rb = 0u;
        uint64_t irq_router = 0u;
        IOReturn irc = armcpu_spi_attach(ENUMA_VIDC_GIC_INTID, false, venus_irq_isr,
                                         nullptr, &irq_rb, &irq_router);
        IOLog("EnumaVenus: armcpu_spi_attach(%u) rc=0x%x rb=0x%x router=0x%llx\n",
              ENUMA_VIDC_GIC_INTID, irc, irq_rb, static_cast<unsigned long long>(irq_router));
    }

    /* 5. Reuse early pre-allocated contiguous HFI DMA buffer (or allocate now as fallback). */
    if (!venus_prealloc_hfi_buf()) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-40);
        return;
    }
    uint8_t *raw_va = static_cast<uint8_t *>(g_hfi_buf->getBytesNoCopy());
    IOByteCount hfi_seg_len = 0;
    uint64_t raw_pa = static_cast<uint64_t>(g_hfi_buf->getPhysicalSegment(0, &hfi_seg_len, kIOMemoryMapperNone));
    uint64_t hfi_pa = (raw_pa + 0xFFFFFULL) & ~0xFFFFFULL;
    uint64_t align_off = hfi_pa - raw_pa;
    uint8_t *hfi_va = raw_va ? (raw_va + align_off) : nullptr;
    if (!hfi_va || raw_pa == 0ULL || hfi_seg_len < ENUMA_HFI_TOTAL_MEM_BYTES ||
        align_off + ENUMA_HFI_TOTAL_MEM_BYTES > hfi_seg_len ||
        hfi_pa + ENUMA_HFI_UC_REGION_SIZE > 0xE0000000ULL) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-44);
        IOLog("EnumaVenus: invalid HFI DMA raw=0x%llx aligned=0x%llx seg=%llu\n",
              static_cast<unsigned long long>(raw_pa),
              static_cast<unsigned long long>(hfi_pa),
              static_cast<unsigned long long>(hfi_seg_len));
        return;
    }
    /* Zero & flush the WB alias once so zero dirty cache lines exist before mapping WC/NC. */
    memset(hfi_va, 0, ENUMA_HFI_TOTAL_MEM_BYTES);
    venus_dcache_clean_inv(hfi_va, ENUMA_HFI_TOTAL_MEM_BYTES);
    void *hfi_nc_va = nullptr;
    if (!venus_map_dram_wc(hfi_pa, ENUMA_HFI_TOTAL_MEM_BYTES,
                           &g_hfi_nc_desc, &g_hfi_nc_map, &hfi_nc_va)) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-41);
        return;
    }
    hfi_va = static_cast<uint8_t *>(hfi_nc_va);
    if (enuma_hfi_init_queue_table(hfi_va, ENUMA_HFI_TOTAL_MEM_BYTES,
                                   static_cast<uint32_t>(hfi_pa)) != 0) {
        enuma_venus_diag[0] = 0xFFFFFFFFu;
        enuma_venus_diag[1] = static_cast<uint32_t>(-41);
        return;
    }
    /* 5b. Enable Stage-1 SMMU-500 CB8 (1:1 identity for audio/HFI + 256 MiB IOVA pool 0x26000000..0x35FFFFFF) */
    (void)venus_smmu_init_cb8();

    uint64_t sfr_pa = hfi_pa + ENUMA_HFI_SFR_OFFSET;
    g_hfi_va = hfi_va;
    g_hfi_pa = hfi_pa;
    __asm__ volatile("dsb sy" : : : "memory");

    /* 6. Apply sm8250_reg_preset & program HFI V6/Iris2 registers matching Linux venus_run() */
    mmio_wr32(g_vidc_va, 0x000B0088u, 0u);
    mmio_wr32(g_vidc_va, ENUMA_VIDC_UC_REGION_ADDR, static_cast<uint32_t>(hfi_pa));
    mmio_wr32(g_vidc_va, ENUMA_VIDC_UC_REGION_SIZE, ENUMA_HFI_UC_REGION_SIZE);
    mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_SCIACMDARG2, static_cast<uint32_t>(hfi_pa));
    mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_SCIACMDARG1, 1u);
    mmio_wr32(g_vidc_va, ENUMA_VIDC_SFR_ADDR, static_cast<uint32_t>(sfr_pa));

    uint32_t mask_val = mmio_rd32(g_vidc_va, ENUMA_VIDC_WRAPPER_INTR_MASK);
    mask_val &= ~(ENUMA_VIDC_WRAPPER_INTR_A2H_BIT | ENUMA_VIDC_WRAPPER_INTR_WDT_BIT);
    mmio_wr32(g_vidc_va, ENUMA_VIDC_WRAPPER_INTR_MASK, mask_val);
    mmio_wr32(g_vidc_va, ENUMA_VIDC_CTRL_INIT, ENUMA_VIDC_CTRL_INIT_READY);

    uint32_t ctrl_st = 0u;
    for (uint32_t i = 0u; i < 500u; ++i) {
        IOSleep(5u);
        ctrl_st = mmio_rd32(g_vidc_va, ENUMA_VIDC_CPU_CS_SCIACMDARG0);
        if (ctrl_st != 0u) break;
    }
    mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_H2XSOFTINTEN, 1u);
    mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_X2RPMH, 0u);
    enuma_venus_diag[6] = ctrl_st;
    uint32_t tz_cpu_st = mmio_rd32(g_vidc_va, 0x000C0010u);
    IOLog("EnumaVenus: CTRL_STATUS=0x%08x tz_cpu=0x%08x hfi_pa=0x%llx irq=%u\n",
          ctrl_st, tz_cpu_st, static_cast<unsigned long long>(hfi_pa), g_venus_irq_count);

    if ((ctrl_st & ENUMA_VIDC_CTRL_STATUS_READY) == 0u || (ctrl_st & 0xFEu) == 4u) {
        enuma_venus_diag[0] = static_cast<uint32_t>(ENUMA_VENUS_FW_LOADED);
        enuma_venus_diag[1] = static_cast<uint32_t>(-42);
        return;
    }

    /* 7. Send HFI_CMD_SYS_INIT FIRST, wait for SYS_INIT_DONE before GET_PROPERTY (no race) */
    uint8_t pkt[32];
    size_t pkt_len = 0u;
    if (enuma_venus_encode_sys_init(pkt, sizeof(pkt), 1u /* HFI_VIDEO_ARCH_OX */, &pkt_len) == 0 &&
        enuma_hfi_queue_write(hfi_va, ENUMA_HFI_IFACEQ_CMD_IDX, pkt, pkt_len) == 0) {
        __asm__ volatile("dsb sy" : : : "memory");
        mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_H2ASOFTINT, 1u);
        __asm__ volatile("dsb sy" : : : "memory");
    }

    /* 8. Poll MSG queue for SYS_INIT_DONE (cap=4096B for Iris2 capabilities) */
    bool init_ok = false;
    bool sent_pwr_ctrl = false;
    bool sent_get_prop = false;
    bool got_ver = false;
    static uint8_t rx[4096];
    uint32_t msg_cnt = 0u;
    uint32_t last_type = 0u, last_sz = 0u, last_err_w = 0u;
    for (uint32_t i = 0u; i < 150u; ++i) {
        IOSleep(10u);
        __asm__ volatile("dsb sy" : : : "memory");
        size_t rx_len = 0u;
        int rrc = 0;
        while ((rrc = enuma_hfi_queue_read(hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX, rx, sizeof(rx), &rx_len)) == 0) {
            msg_cnt++;
            last_sz = venus_le32(rx + 0u);
            last_type = venus_le32(rx + 4u);
            last_err_w = (rx_len >= 12u) ? venus_le32(rx + 8u) : 0u;
            uint32_t err_type = 0u;
            if (enuma_venus_parse_sys_init_done(rx, rx_len, &err_type) == 0) {
                init_ok = true;
                enuma_venus_diag[4] = 1u;
                enuma_venus_diag[0] = static_cast<uint32_t>(ENUMA_VENUS_HFI_READY);
                uint32_t cs_init = mmio_rd32(g_vidc_va, ENUMA_VIDC_CPU_CS_SCIACMDARG0);
                snprintf(enuma_venus_fw_ver, sizeof(enuma_venus_fw_ver),
                         "cs_i=0x%x/sz=%zu", cs_init, rx_len);
                IOLog("EnumaVenus: HFI_MSG_SYS_INIT_DONE OK (sz=%zu cs=0x%x)\n", rx_len, cs_init);
                if (!sent_pwr_ctrl &&
                    enuma_venus_encode_sys_power_control(pkt, sizeof(pkt), 0u, &pkt_len) == 0 &&
                    enuma_hfi_queue_write(hfi_va, ENUMA_HFI_IFACEQ_CMD_IDX, pkt, pkt_len) == 0) {
                    sent_pwr_ctrl = true;
                    __asm__ volatile("dsb sy" : : : "memory");
                    mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_H2ASOFTINT, 1u);
                    __asm__ volatile("dsb sy" : : : "memory");
                }
                if (!sent_get_prop &&
                    enuma_venus_encode_sys_get_property(pkt, sizeof(pkt),
                                                        ENUMA_HFI_PROP_SYS_IMAGE_VERSION, &pkt_len) == 0 &&
                    enuma_hfi_queue_write(hfi_va, ENUMA_HFI_IFACEQ_CMD_IDX, pkt, pkt_len) == 0) {
                    sent_get_prop = true;
                    __asm__ volatile("dsb sy" : : : "memory");
                    mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_H2ASOFTINT, 1u);
                    __asm__ volatile("dsb sy" : : : "memory");
                }
            } else {
                char ver[64];
                if (enuma_venus_parse_sys_image_version(rx, rx_len, ver, sizeof(ver)) == 0) {
                    strlcpy(enuma_venus_fw_ver, ver, sizeof(enuma_venus_fw_ver));
                    got_ver = true;
                    IOLog("EnumaVenus: FW version='%s'\n", enuma_venus_fw_ver);
                } else {
                    uint32_t cs_m = mmio_rd32(g_vidc_va, ENUMA_VIDC_CPU_CS_SCIACMDARG0);
                    snprintf(enuma_venus_fw_ver, sizeof(enuma_venus_fw_ver),
                             "m=0x%x/%zu/w2=0x%x/cs=0x%x", last_type, rx_len, last_err_w, cs_m);
                    IOLog("EnumaVenus: MSG type=0x%08x sz=%zu w2=0x%08x cs=0x%x\n",
                          last_type, rx_len, last_err_w, cs_m);
                }
            }
        }
        if (rrc < 0) {
            struct enuma_hfi_queue_header *mqh = enuma_hfi_get_qhdr(hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX);
            snprintf(enuma_venus_fw_ver, sizeof(enuma_venus_fw_ver),
                     "qerr=%d r=%u w=%u", rrc, mqh ? mqh->read_idx : 0u, mqh ? mqh->write_idx : 0u);
            break;
        }
        if (init_ok && got_ver) break;
    }

    if (!init_ok) {
        enuma_venus_diag[1] = static_cast<uint32_t>(-43);
        if (enuma_venus_fw_ver[0] == '(') {
            struct enuma_hfi_queue_header *mqh = enuma_hfi_get_qhdr(hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX);
            snprintf(enuma_venus_fw_ver, sizeof(enuma_venus_fw_ver),
                     "n=%u t=0x%x s=%u e=%u r=%u w=%u",
                     msg_cnt, last_type, last_sz, last_err_w,
                     mqh ? mqh->read_idx : 0u, mqh ? mqh->write_idx : 0u);
        }
        IOLog("EnumaVenus: SYS_INIT_DONE timeout (irq=%u %s)\n", g_venus_irq_count, enuma_venus_fw_ver);
    }
}

} // namespace

static volatile int32_t g_venus_rx_pause = 0;

extern "C" void enuma_venus_pause_rx(int pause)
{
    if (pause) __atomic_fetch_add(&g_venus_rx_pause, 1, __ATOMIC_ACQ_REL);
    else {
        __atomic_fetch_sub(&g_venus_rx_pause, 1, __ATOMIC_ACQ_REL);
        __atomic_fetch_add(&g_venus_rx_gen, 1u, __ATOMIC_SEQ_CST);
        thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_venus_rx_gen)));
    }
}

extern "C" int enuma_venus_rx_paused(void)
{
    return (__atomic_load_n(&g_venus_rx_pause, __ATOMIC_ACQUIRE) > 0) ? 1 : 0;
}

extern "C" uint32_t enuma_venus_rx_gen_snapshot(void)
{
    return __atomic_load_n(&g_venus_rx_gen, __ATOMIC_SEQ_CST);
}

extern "C" void enuma_venus_wake_rx(void)
{
    __atomic_fetch_add(&g_venus_rx_gen, 1u, __ATOMIC_SEQ_CST);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_venus_rx_gen)));
}

extern "C" void enuma_venus_wait_rx_since(uint32_t seen_gen, uint32_t timeout_ms)
{
    if (timeout_ms == 0u) {
        assert_wait(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_venus_rx_gen)), THREAD_UNINT);
    } else {
        assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_venus_rx_gen)),
                            THREAD_UNINT, timeout_ms, NSEC_PER_MSEC);
    }
    if (__atomic_load_n(&g_venus_rx_gen, __ATOMIC_SEQ_CST) != seen_gen) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return;
    }
    thread_block(THREAD_CONTINUE_NULL);
}

extern "C" void enuma_venus_wait_rx(uint32_t timeout_ms)
{
    enuma_venus_wait_rx_since(enuma_venus_rx_gen_snapshot(), timeout_ms);
}

/* SM8250-AC VIDEO_PLL0 OPP table (live.dts qcom,allowed-clock-rates):
 *   OPP0: PLL0=720MHz  (L=0x25, A=0x8000) -> MVS0=240MHz (LOW_SVS 0x40)
 *   OPP1: PLL0=1014MHz (L=0x34, A=0xD000) -> MVS0=338MHz (SVS 0x80)
 *   OPP2: PLL0=1098MHz (L=0x39, A=0x3000) -> MVS0=366MHz (SVS_L1 0xC0)
 *   OPP3: PLL0=1332MHz (L=0x45, A=0x6000) -> MVS0=444MHz (NOM 0x100)  -- SM8250-AC MAX */
static bool venus_cmd_db_lookup_arc(const uint8_t *db, size_t db_bytes, const char *name,
                                    uint16_t target_vlvl, uint32_t *out_addr, uint32_t *out_hlvl)
{
    if (!db || db_bytes < 0x100u || !name || !out_addr || !out_hlvl) return false;
    const uint32_t magic = *reinterpret_cast<const uint32_t *>(db + 4u);
    if (magic != 0x0C0330DBu) return false;
    const uint16_t *rsc = reinterpret_cast<const uint16_t *>(db + 16u);
    for (unsigned s = 0u; s < 8u; ++s) {
        const uint16_t sid = rsc[s * 8u];
        if (sid != 3u) continue; /* CMD_DB_HW_ARC */
        const uint16_t cnt = rsc[s * 8u + 4u];
        const uint16_t hdr_off = rsc[s * 8u + 5u];
        const uint16_t data_off = rsc[s * 8u + 6u];
        const size_t entries_at = 144u + static_cast<size_t>(hdr_off);
        if (entries_at > db_bytes || static_cast<size_t>(cnt) * 24u > db_bytes - entries_at) return false;
        for (uint16_t i = 0u; i < cnt; ++i) {
            const uint8_t *ent = db + entries_at + static_cast<size_t>(i) * 24u;
            bool match = true;
            for (unsigned k = 0u; k < 8u; ++k) {
                const uint8_t c = (name[k] != '\0') ? static_cast<uint8_t>(name[k]) : 0u;
                if (ent[k] != c) { match = false; break; }
                if (c == 0u) break;
            }
            if (!match) continue;
            *out_addr = *reinterpret_cast<const uint32_t *>(ent + 16u);
            /* Exact layout from Sm8250LpassAudio.c: ent[20..21]=aux_len, ent[22..23]=aux_off. */
            const uint16_t aux_len = *reinterpret_cast<const uint16_t *>(ent + 20u);
            const uint16_t aux_off = *reinterpret_cast<const uint16_t *>(ent + 22u);
            uint32_t level = 5u; /* fallback TURBO ARC index */
            const size_t aux_at = 144u + static_cast<size_t>(data_off) + static_cast<size_t>(aux_off);
            if (aux_len >= 2u && aux_at <= db_bytes && aux_len <= db_bytes - aux_at) {
                const uint32_t n = aux_len / 2u;
                uint32_t best = 0u;
                const uint16_t *aux = reinterpret_cast<const uint16_t *>(db + aux_at);
                for (uint32_t k = 0u; k < n; ++k) {
                    const uint16_t v = aux[k];
                    if (v != 0u) best = k;
                    if (v >= target_vlvl) {
                        best = k;
                        break;
                    }
                }
                if (best > 0u) level = best;
            }
            *out_hlvl = level;
            return true;
        }
    }
    return false;
}

static bool venus_rpmh_amc_write(volatile uint32_t *rsc_base, uint32_t addr, uint32_t hlvl)
{
    /* Exact APPS_RSC_DRV2 TCS0 offsets verified in Sm8250LpassAudio.c:467-515. */
    if (!rsc_base || addr == 0u) return false;
    const uint32_t tcs = 0x0D00u;
    bool idle = false;
    for (unsigned i = 0u; i < 500u; ++i) {
        if ((rsc_base[(tcs + 0x18u) / 4u] & 1u) != 0u) {
            idle = true;
            break;
        }
        IODelay(10u);
    }
    if (!idle) return false;

    rsc_base[(tcs + 0x1Cu) / 4u] = 0u; /* CMD_EN = 0 */
    const uint32_t irq_en = rsc_base[(tcs + 0x00u) / 4u];
    rsc_base[(tcs + 0x00u) / 4u] = irq_en | 1u;
    rsc_base[(tcs + 0x08u) / 4u] = 1u; /* IRQ_CLR */
    rsc_base[(tcs + 0x30u) / 4u] = 0x00010108u; /* write=1, resp=1, len=8 */
    rsc_base[(tcs + 0x34u) / 4u] = addr;
    rsc_base[(tcs + 0x38u) / 4u] = hlvl;
    rsc_base[(tcs + 0x1Cu) / 4u] = 1u; /* CMD_EN = bit 0 */
    __asm__ volatile("dsb sy" : : : "memory");

    uint32_t ctrl = rsc_base[(tcs + 0x14u) / 4u];
    ctrl &= ~(1u << 24);
    rsc_base[(tcs + 0x14u) / 4u] = ctrl;
    ctrl &= ~(1u << 16);
    rsc_base[(tcs + 0x14u) / 4u] = ctrl;
    rsc_base[(tcs + 0x14u) / 4u] = (1u << 16);
    rsc_base[(tcs + 0x14u) / 4u] = (1u << 16) | (1u << 24); /* AMC trigger */
    __asm__ volatile("dsb sy" : : : "memory");

    bool done = false;
    for (unsigned i = 0u; i < 500u; ++i) {
        if ((rsc_base[(tcs + 0x04u) / 4u] & 1u) != 0u) {
            done = true;
            break;
        }
        IODelay(10u);
    }
    rsc_base[(tcs + 0x08u) / 4u] = 1u;
    rsc_base[(tcs + 0x1Cu) / 4u] = 0u;
    rsc_base[(tcs + 0x00u) / 4u] = rsc_base[(tcs + 0x00u) / 4u] & ~1u;
    __asm__ volatile("dsb sy" : : : "memory");
    return done;
}

static bool venus_vote_mmcx_nom(void)
{
    if (g_venus_mmcx_voted) return true;
    IOMemoryDescriptor *dbDesc = nullptr, *rscDesc = nullptr;
    IOMemoryMap *dbMap = nullptr, *rscMap = nullptr;
    void *dbVa = nullptr, *rscVa = nullptr;
    if (!venus_map_mmio(0x80860000ULL, 0x20000ULL, &dbDesc, &dbMap, &dbVa) ||
        !venus_map_mmio(0x18220000ULL, 0x10000ULL, &rscDesc, &rscMap, &rscVa)) {
        OSSafeReleaseNULL(dbMap); OSSafeReleaseNULL(dbDesc);
        OSSafeReleaseNULL(rscMap); OSSafeReleaseNULL(rscDesc);
        return false;
    }
    uint32_t mx_addr = 0u, mx_hlvl = 0u, mmcx_addr = 0u, mmcx_hlvl = 0u;
    const uint8_t *db = static_cast<const uint8_t *>(dbVa);
    bool ok = venus_cmd_db_lookup_arc(db, 0x20000u, "mx.lvl", 0x100u, &mx_addr, &mx_hlvl) &&
              venus_cmd_db_lookup_arc(db, 0x20000u, "mmcx.lvl", 0x100u, &mmcx_addr, &mmcx_hlvl);
    if (ok) {
        AppsSmmuLock lk;
        volatile uint32_t *rsc = static_cast<volatile uint32_t *>(rscVa);
        /* Parent mx.lvl before child mmcx.lvl, using ARC hlvl index (NOT raw 0x100!) */
        ok = venus_rpmh_amc_write(rsc, mx_addr, mx_hlvl) &&
             venus_rpmh_amc_write(rsc, mmcx_addr, mmcx_hlvl);
    }
    OSSafeReleaseNULL(dbMap); OSSafeReleaseNULL(dbDesc);
    OSSafeReleaseNULL(rscMap); OSSafeReleaseNULL(rscDesc);
    if (ok) {
        g_venus_mmcx_voted = true;
        IOLog("EnumaVenus: voted mx.lvl(hlvl=%u) & mmcx.lvl(hlvl=%u) >= NOM(0x100)\n", mx_hlvl, mmcx_hlvl);
    }
    return ok;
}

extern "C" uint32_t enuma_venus_get_cur_opp(void)
{
    return __atomic_load_n(&g_venus_cur_opp, __ATOMIC_ACQUIRE);
}

extern "C" int enuma_venus_set_opp(uint32_t opp)
{
    static const struct { uint32_t l; uint32_t alpha; uint32_t mhz; } kOpps[4] = {
        { 0x25u, 0x8000u, 240u }, /* OPP0: 720 MHz PLL0 -> 240 MHz MVS0 */
        { 0x34u, 0xD000u, 338u }, /* OPP1: 1014 MHz PLL0 -> 338 MHz MVS0 */
        { 0x39u, 0x3000u, 366u }, /* OPP2: 1098 MHz PLL0 -> 366 MHz MVS0 */
        { 0x45u, 0x6000u, 444u }, /* OPP3: 1332 MHz PLL0 -> 444 MHz MVS0 */
    };
    uint32_t max_opp = 3u; /* Upper cap; runtime dynamic OPP picks 0/1 for <=1080p, 3 for >1080p/4K60. */
    PE_parse_boot_argn("enuma-venus-opp", &max_opp, sizeof(max_opp));
    if (opp > max_opp) opp = max_opp;
    if (opp > 3u) opp = 3u;
    if (!g_videocc_va) return -19;
    if (opp == g_venus_cur_opp) return 0;
    /* Safe runtime Lucid PLL0 reprogram: vote NOM mmcx.lvl before raising opp > 0,
     * park MVS0_CFG_RCGR on BI_TCXO under g_venus_lock, relock PLL0, and switch back. */
    if (opp > 0u && !venus_vote_mmcx_nom()) {
        /* Fail closed: never raise PLL0 without NOM mmcx.lvl vote */
        return -5;
    }
    if (!g_venus_lock) g_venus_lock = IOLockAlloc();
    IOLockLock(g_venus_lock);
    void *cc = g_videocc_va;
    /* Safe Lucid PLL reprogram: park MVS0 RCG on BI_TCXO (src 0) -> standby -> L/ALPHA -> lock -> switch */
    uint32_t cfg_tcxo = mmio_rd32(cc, ENUMA_VIDEOCC_MVS0_CFG_RCGR) & ~0x071Fu;
    mmio_wr32(cc, ENUMA_VIDEOCC_MVS0_CFG_RCGR, cfg_tcxo);
    mmio_wr32(cc, ENUMA_VIDEOCC_MVS0_CMD_RCGR, mmio_rd32(cc, ENUMA_VIDEOCC_MVS0_CMD_RCGR) | 1u);
    for (uint32_t i = 0u; i < 500u && (mmio_rd32(cc, ENUMA_VIDEOCC_MVS0_CMD_RCGR) & 1u); ++i) IODelay(2u);

    mmio_wr32(cc, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_OPMODE, 0x0u);
    mmio_wr32(cc, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_L_VAL, kOpps[opp].l);
    mmio_wr32(cc, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_ALPHA_VAL, kOpps[opp].alpha);
    IODelay(10u);
    mmio_wr32(cc, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_OPMODE, 0x1u);
    bool locked = false;
    for (uint32_t i = 0u; i < 500u; ++i) {
        if ((mmio_rd32(cc, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE) & 0x80000000u) != 0u) {
            locked = true;
            break;
        }
        IODelay(10u);
    }
    uint32_t cfg_pll = (mmio_rd32(cc, ENUMA_VIDEOCC_MVS0_CFG_RCGR) & ~0x071Fu) | (1u << 8) | 1u;
    mmio_wr32(cc, ENUMA_VIDEOCC_MVS0_CFG_RCGR, cfg_pll);
    mmio_wr32(cc, ENUMA_VIDEOCC_MVS0_CMD_RCGR, mmio_rd32(cc, ENUMA_VIDEOCC_MVS0_CMD_RCGR) | 1u);
    for (uint32_t i = 0u; i < 500u && (mmio_rd32(cc, ENUMA_VIDEOCC_MVS0_CMD_RCGR) & 1u); ++i) IODelay(2u);
    enuma_venus_clk_diag[0] = mmio_rd32(cc, ENUMA_VIDEOCC_PLL0_BASE + ENUMA_PLL_OFF_MODE);
    enuma_venus_clk_diag[1] = mmio_rd32(cc, ENUMA_VIDEOCC_MVS0_CFG_RCGR);
    if (locked) {
        g_venus_cur_opp = opp;
        IOLog("EnumaVenus: OPP%u -> MVS0 %u MHz (L=0x%x A=0x%x)\n", opp, kOpps[opp].mhz, kOpps[opp].l, kOpps[opp].alpha);
    }
    IOLockUnlock(g_venus_lock);
    return locked ? 0 : -110;
}

extern "C" int enuma_venus_run_self_test(char *out_buf, int out_cap)
{
    if (!out_buf || out_cap <= 0) return -1;
    if (enuma_venus_diag[0] != static_cast<uint32_t>(ENUMA_VENUS_HFI_READY) || !g_hfi_va || !g_vidc_va) {
        snprintf(out_buf, static_cast<size_t>(out_cap), "VENUS_TEST err=not_ready st=%d",
                 static_cast<int32_t>(enuma_venus_diag[0]));
        return -19;
    }
    enuma_venus_pause_rx(1);
    IOSleep(10u);
    if (!g_venus_lock) g_venus_lock = IOLockAlloc();
    IOLockLock(g_venus_lock);

    auto send_cmd = [](const uint8_t *pkt, size_t len) -> int {
        int rc = enuma_hfi_queue_write(g_hfi_va, ENUMA_HFI_IFACEQ_CMD_IDX, pkt, len);
        if (rc == 0) {
            volatile struct enuma_hfi_queue_header *mq =
                (volatile struct enuma_hfi_queue_header *)enuma_hfi_get_qhdr(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX);
            if (mq) mq->rx_req = 1u;
            __asm__ volatile("dsb sy" : : : "memory");
            mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_H2ASOFTINT, 1u);
            __asm__ volatile("dsb sy" : : : "memory");
        }
        return rc;
    };

    uint32_t last_seen_type = 0u;
    char msg_trace[128];
    size_t tr_pos = 0u;
    bool record_trace = false;
    msg_trace[0] = '\0';
    auto trace_msg = [&msg_trace, &tr_pos, &record_trace](uint32_t mt, uint32_t ew, uint32_t d1) {
        if (!record_trace || tr_pos + 26u >= sizeof(msg_trace)) return;
        int n = (mt == ENUMA_HFI_MSG_EVENT_NOTIFY)
            ? snprintf(msg_trace + tr_pos, sizeof(msg_trace) - tr_pos,
                       "%s%x:%x/%x", tr_pos ? " " : "", mt, ew, d1)
            : snprintf(msg_trace + tr_pos, sizeof(msg_trace) - tr_pos,
                       "%s%x:%x", tr_pos ? " " : "", mt, ew);
        if (n > 0) tr_pos += static_cast<size_t>(n);
    };
    auto wait_msg = [&last_seen_type, &trace_msg](uint32_t want_type, uint32_t timeout_ms, uint32_t *out_err, uint32_t *out_filled) -> int {
        static uint8_t rx_buf[4096];
        for (uint32_t elapsed = 0u; elapsed < timeout_ms; elapsed += 5u) {
            __asm__ volatile("dsb sy" : : : "memory");
            size_t rx_len = 0u;
            while (enuma_hfi_queue_read(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX, rx_buf, sizeof(rx_buf), &rx_len) == 0) {
                if (rx_len < 12u) continue;
                uint32_t msg_type = venus_le32(rx_buf + 4u);
                uint32_t ew = (rx_len >= 16u) ? venus_le32(rx_buf + 12u) : 0u;
                uint32_t d1 = (rx_len >= 20u) ? venus_le32(rx_buf + 16u) : 0u;
                last_seen_type = msg_type;
                trace_msg(msg_type, ew, d1);
                if (msg_type == want_type) {
                    if (out_err) *out_err = ew;
                    if (out_filled && rx_len >= 28u) *out_filled = venus_le32(rx_buf + 24u);
                    return 0;
                }
            }
            IOSleep(5u);
        }
        return -110;
    };

    uint8_t pkt[64];
    size_t plen = 0u;
    uint32_t cycles_ok = 0u;
    int last_rc = 0;

    /* 1. 10x H.264 decoder SESSION_INIT / SESSION_END cycle */
    for (uint32_t c = 0u; c < 10u; ++c) {
        const uint32_t sid = 0x100u + c;
        uint32_t err_w = 0u;
        if (enuma_venus_encode_session_init(pkt, sizeof(pkt), sid, ENUMA_HFI_SESSION_TYPE_DEC,
                                            ENUMA_HFI_VIDEO_CODEC_H264, &plen) != 0) {
            last_rc = -1;
            break;
        }
        int sc = send_cmd(pkt, plen);
        if (sc != 0) {
            last_rc = -200 + sc;
            break;
        }
        last_rc = wait_msg(ENUMA_HFI_MSG_SYS_SESSION_INIT_DONE, 1500u, &err_w, nullptr);
        if (last_rc != 0 || err_w != 0u) {
            if (last_rc == 0) last_rc = static_cast<int>(err_w ? err_w : 1u);
            break;
        }
        if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SYS_SESSION_END, sid, &plen) != 0 ||
            send_cmd(pkt, plen) != 0) {
            last_rc = -2;
            break;
        }
        last_rc = wait_msg(ENUMA_HFI_MSG_SYS_SESSION_END_DONE, 500u, &err_w, nullptr);
        if (last_rc != 0 || err_w != 0u) {
            if (last_rc == 0) last_rc = static_cast<int>(err_w ? err_w : 2u);
            break;
        }
        cycles_ok++;
    }

    /* 2. Single-frame H.264 Annex-B IDR submit test (SM8250 Iris2/V6 dual-port UBWC DPB + linear NV12 OPB) */
    uint32_t ebd_rc = 0xFFFFFFFFu, fbd_rc = 0xFFFFFFFFu, fbd_bytes = 0u, fbd_off = 0u, nz_bytes = 0u, ny_bytes = 0u, nuv_bytes = 0u, out_crc = 0u;
    int load_rc = -1, start_rc = -1;
    uint32_t evt_seen = 0u, evt_id = 0u;
    uint32_t intbuf_alloc = 0u;
    uint32_t dbg_in_pa = 0u, dbg_dpb_pa = 0u, dbg_out_pa = 0u;
    struct IntBufRec {
        IOBufferMemoryDescriptor *bmd;
        uint32_t type;
        uint32_t size;
        uint32_t pa;
    };
    if (cycles_ok == 10u) {
        const uint32_t sid = 0x200u;
        uint32_t err_w = 0u;
        IntBufRec int_bufs[24] = {};
        uint32_t int_bmd_cnt = 0u;
        if (enuma_venus_encode_session_init(pkt, sizeof(pkt), sid, ENUMA_HFI_SESSION_TYPE_DEC,
                                            ENUMA_HFI_VIDEO_CODEC_H264, &plen) == 0 &&
            send_cmd(pkt, plen) == 0 &&
            wait_msg(ENUMA_HFI_MSG_SYS_SESSION_INIT_DONE, 1000u, &err_w, nullptr) == 0 && err_w == 0u) {
            record_trace = true;
            /* SM8250 Iris2/V6 sequence matching upstream Linux vdec_start_output() */
            if (enuma_venus_encode_set_u32_prop(pkt, sizeof(pkt), sid, ENUMA_HFI_PROP_PARAM_WORK_MODE,
                                                1u /* VIDC_WORK_MODE_1 for <=720p */, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_u32_prop(pkt, sizeof(pkt), sid, ENUMA_HFI_PROP_PARAM_WORK_ROUTE,
                                                4u /* num_vpp_pipes */, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_frame_size(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_INPUT,
                                                  320u, 240u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_uncompressed_fmt(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT,
                                                        ENUMA_HFI_COLOR_FORMAT_NV12_UBWC, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_multistream(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT,
                                                   0u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_multistream(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT2,
                                                   1u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_uncompressed_fmt(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT2,
                                                        ENUMA_HFI_COLOR_FORMAT_NV12, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_plane_constraints(pkt, sizeof(pkt), sid,
                                                         ENUMA_HFI_BUFFER_OUTPUT2, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_frame_size(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT,
                                                  320u, 240u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_frame_size(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT2,
                                                  320u, 240u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_INPUT,
                                                 4u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT,
                                                 4u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT2,
                                                 4u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT,
                                                262144u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT2,
                                                262144u, &plen) == 0) {
                (void)send_cmd(pkt, plen);
            }
            (void)wait_msg(0xFFFFFFFFu, 30u, nullptr, nullptr);

            /* Query HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS and allocate internal buffers (0x4..0x8) */
            if (enuma_venus_encode_session_get_prop(pkt, sizeof(pkt), sid,
                                                    ENUMA_HFI_PROP_CONFIG_BUFFER_REQUIREMENTS, &plen) == 0 &&
                send_cmd(pkt, plen) == 0) {
                static uint8_t prop_rx[4096];
                bool got_bufreq = false;
                for (uint32_t elapsed = 0u; elapsed < 500u && !got_bufreq; elapsed += 5u) {
                    __asm__ volatile("dsb sy" : : : "memory");
                    size_t rx_len = 0u;
                    while (enuma_hfi_queue_read(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX,
                                                prop_rx, sizeof(prop_rx), &rx_len) == 0) {
                        if (rx_len < 12u) continue;
                        uint32_t mt = venus_le32(prop_rx + 4u);
                        uint32_t ew = (rx_len >= 16u) ? venus_le32(prop_rx + 12u) : 0u;
                        uint32_t d1 = (rx_len >= 20u) ? venus_le32(prop_rx + 16u) : 0u;
                        last_seen_type = mt;
                        trace_msg(mt, ew, d1);
                        if (mt == ENUMA_HFI_MSG_SESSION_PROPERTY_INFO && rx_len >= 24u) {
                            uint32_t prop_id = venus_le32(prop_rx + 16u);
                            if (prop_id == ENUMA_HFI_PROP_CONFIG_BUFFER_REQUIREMENTS) {
                                got_bufreq = true;
                                size_t pos = 20u;
                                while (pos + 32u <= rx_len && int_bmd_cnt < 16u) {
                                    uint32_t btype = venus_le32(prop_rx + pos + 0u);
                                    uint32_t bsize = venus_le32(prop_rx + pos + 4u);
                                    uint32_t bcnt  = venus_le32(prop_rx + pos + 20u);
                                    if (bcnt == 0u) bcnt = 1u;
                                    if (bcnt > 4u) bcnt = 4u;
                                    if (btype >= ENUMA_HFI_BUFFER_INTERNAL_PERSIST &&
                                        btype <= ENUMA_HFI_BUFFER_INTERNAL_SCRATCH_2 &&
                                        bsize > 0u && bsize <= 0x01000000u) {
                                        IOLog("EnumaVenus: intbuf type=0x%x size=%u cnt=%u\n", btype, bsize, bcnt);
                                        size_t alloc_sz = (size_t(bsize) + 4095u) & ~size_t(4095u);
                                        for (uint32_t bi = 0u; bi < bcnt && int_bmd_cnt < 16u; ++bi) {
                                            uint32_t iova = 0u;
                                            void *va = nullptr;
                                            IOBufferMemoryDescriptor *bm = venus_alloc_paged_mapped(
                                                alloc_sz, kIODirectionInOut, &iova, &va);
                                            if (bm) {
                                                memset(va, 0, alloc_sz);
                                                venus_dcache_clean_inv(va, alloc_sz);
                                                if (enuma_venus_encode_set_buffer(pkt, sizeof(pkt), sid, btype,
                                                                                  bsize, iova, &plen) == 0) {
                                                    (void)send_cmd(pkt, plen);
                                                }
                                                int_bufs[int_bmd_cnt++] = { bm, btype, bsize, iova };
                                                intbuf_alloc++;
                                            }
                                        }
                                    }
                                    pos += 32u;
                                }
                            }
                        }
                    }
                    if (!got_bufreq) enuma_venus_wait_rx(5u);
                }
            }

            /* Ensure MVS0 GDSC and branch clock are enabled before LOAD_RESOURCES */
            if (g_videocc_va) {
                (void)enable_gdsc(g_videocc_va, ENUMA_VIDEOCC_MVS0_GDSCR);
                (void)enable_cbcr(g_videocc_va, ENUMA_VIDEOCC_MVS0_CBCR);
            }
            if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_LOAD_RESOURCES, sid, &plen) == 0 &&
                send_cmd(pkt, plen) == 0) {
                load_rc = wait_msg(ENUMA_HFI_MSG_SESSION_LOAD_RES_DONE, 2000u, &err_w, nullptr);
                if (load_rc == 0 && err_w != 0u) load_rc = static_cast<int>(err_w);
            }
            if (load_rc == 0 &&
                enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_START, sid, &plen) == 0 &&
                send_cmd(pkt, plen) == 0) {
                start_rc = wait_msg(ENUMA_HFI_MSG_SESSION_START_DONE, 1000u, &err_w, nullptr);
                if (start_rc == 0 && err_w != 0u) start_rc = static_cast<int>(err_w);
            }

            if (start_rc == 0) {
                constexpr uint32_t kSlotSize = 262144u;
                constexpr uint32_t kNumSlots = 8u;
                constexpr uint32_t kPoolSize = kSlotSize * kNumSlots; /* 2 MiB */
                uint32_t in_pa = 0u, dpb_pa = 0u, out_pa = 0u;
                void *in_va_raw = nullptr, *dpb_va_raw = nullptr, *out_va_raw = nullptr;
                IOBufferMemoryDescriptor *in_bmd = venus_alloc_paged_mapped(
                    65536u, kIODirectionOut, &in_pa, &in_va_raw);
                IOBufferMemoryDescriptor *dpb_bmd = venus_alloc_paged_mapped(
                    kPoolSize, kIODirectionInOut, &dpb_pa, &dpb_va_raw);
                IOBufferMemoryDescriptor *out_bmd = venus_alloc_paged_mapped(
                    kPoolSize, kIODirectionInOut, &out_pa, &out_va_raw);
                if (in_bmd && dpb_bmd && out_bmd) {
                    dbg_in_pa = in_pa;
                    dbg_dpb_pa = dpb_pa;
                    dbg_out_pa = out_pa;
                    uint8_t *in_va = static_cast<uint8_t *>(in_va_raw);
                    uint8_t *dpb_va = static_cast<uint8_t *>(dpb_va_raw);
                    uint8_t *out_va = static_cast<uint8_t *>(out_va_raw);
                    memcpy(in_va, kEnVenusTestH264, sizeof(kEnVenusTestH264));
                    memset(dpb_va, 0, kPoolSize);
                    memset(out_va, 0, kPoolSize);
                    venus_dcache_clean_inv(in_va, 65536u);
                    venus_dcache_clean_inv(dpb_va, kPoolSize);
                    venus_dcache_clean_inv(out_va, kPoolSize);

                    auto queue_pool = [&](uint32_t tag_base) {
                        for (uint32_t si = 0u; si < kNumSlots; ++si) {
                            if (enuma_venus_encode_ftb_stream(pkt, sizeof(pkt), sid, 0u,
                                                              static_cast<uint32_t>(dpb_pa + si * kSlotSize),
                                                              kSlotSize, tag_base + si, &plen) == 0) {
                                (void)send_cmd(pkt, plen);
                            }
                            if (enuma_venus_encode_ftb_stream(pkt, sizeof(pkt), sid, 1u,
                                                              static_cast<uint32_t>(out_pa + si * kSlotSize),
                                                              kSlotSize, tag_base + 10u + si, &plen) == 0) {
                                (void)send_cmd(pkt, plen);
                            }
                        }
                    };
                    /* Per Linux vdec_start_output(): submit ONLY ETB before SEQUENCE_CHANGED */
                    if (enuma_venus_encode_etb(pkt, sizeof(pkt), sid, static_cast<uint32_t>(in_pa),
                                               65536u, sizeof(kEnVenusTestH264), 1u, 0x10u, &plen) == 0) {
                        (void)send_cmd(pkt, plen);
                    }
                    uint32_t fbd_tag = 0u;
                    bool reconf_done = false;
                    static uint8_t rx_buf[4096];
                    for (uint32_t elapsed = 0u; elapsed < 2500u; elapsed += 5u) {
                        __asm__ volatile("dsb sy" : : : "memory");
                        size_t rx_len = 0u;
                        while (enuma_hfi_queue_read(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX,
                                                    rx_buf, sizeof(rx_buf), &rx_len) == 0) {
                            if (rx_len < 12u) continue;
                            uint32_t mt = venus_le32(rx_buf + 4u);
                            uint32_t ew = (rx_len >= 16u) ? venus_le32(rx_buf + 12u) : 0u;
                            uint32_t d1 = (rx_len >= 20u) ? venus_le32(rx_buf + 16u) : 0u;
                            last_seen_type = mt;
                            trace_msg(mt, ew, d1);
                            if (mt == ENUMA_HFI_MSG_SESSION_EBD) {
                                ebd_rc = (rx_len >= 16u) ? venus_le32(rx_buf + 12u) : 0u;
                            } else if (mt == ENUMA_HFI_MSG_SESSION_FBD) {
                                /* struct hfi_msg_session_fbd_uncompressed_plane0_pkt */
                                uint32_t sid_out = (rx_len >= 16u) ? venus_le32(rx_buf + 12u) : 0u;
                                uint32_t rc_out = (rx_len >= 24u) ? venus_le32(rx_buf + 20u) : 0u;
                                uint32_t fl_out = (rx_len >= 56u) ? venus_le32(rx_buf + 52u) : 0u;
                                uint32_t off_out = (rx_len >= 60u) ? venus_le32(rx_buf + 56u) : 0u;
                                uint32_t tag_out = (rx_len >= 84u) ? venus_le32(rx_buf + 80u) : 0u;
                                if ((sid_out == 1u && fl_out > 0u) || fbd_rc == 0xFFFFFFFFu || (fbd_bytes == 0u && fl_out > 0u)) {
                                    fbd_rc = rc_out;
                                    fbd_bytes = fl_out;
                                    fbd_off = off_out;
                                    fbd_tag = tag_out;
                                }
                            } else if (mt == ENUMA_HFI_MSG_EVENT_NOTIFY) {
                                evt_seen++;
                                evt_id = ew;
                                if (!reconf_done && (evt_id == 0x1000001u || evt_id == 0x1000002u || evt_id == 0x1000003u)) {
                                    reconf_done = true;
                                    /* Per Linux vdec_start_capture() exact order:
                                     * 1) Keep 320x240 (do NOT shrink to 128x128); set num_bufs & buf_size BEFORE intbufs_realloc */
                                    if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_INPUT,
                                                                         4u, &plen) == 0) {
                                        (void)send_cmd(pkt, plen);
                                    }
                                    if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT,
                                                                         kNumSlots, &plen) == 0) {
                                        (void)send_cmd(pkt, plen);
                                    }
                                    if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT2,
                                                                         kNumSlots, &plen) == 0) {
                                        (void)send_cmd(pkt, plen);
                                    }
                                    if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT,
                                                                        kSlotSize, &plen) == 0) {
                                        (void)send_cmd(pkt, plen);
                                    }
                                    if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), sid, ENUMA_HFI_BUFFER_OUTPUT2,
                                                                        kSlotSize, &plen) == 0) {
                                        (void)send_cmd(pkt, plen);
                                    }
                                    /* 2) Release existing SCRATCH* (0x6..0x8) BEFORE re-allocating; keep PERSIST* (0x4..0x5). */
                                    for (uint32_t bi = 0u; bi < int_bmd_cnt; ++bi) {
                                        if (!int_bufs[bi].bmd || !enuma_venus_reconf_should_release(int_bufs[bi].type)) {
                                            continue;
                                        }
                                        if (enuma_venus_encode_release_buffer(pkt, sizeof(pkt), sid,
                                                                              int_bufs[bi].type, int_bufs[bi].size,
                                                                              int_bufs[bi].pa, 1u, &plen) == 0 &&
                                            send_cmd(pkt, plen) == 0) {
                                            (void)wait_msg(ENUMA_HFI_MSG_SESSION_REL_BUF_DONE, 500u, nullptr, nullptr);
                                        }
                                        int_bufs[bi].bmd->complete(kIODirectionInOut);
                                        int_bufs[bi].bmd->release();
                                        enuma_venus_smmu_unmap(int_bufs[bi].pa, (int_bufs[bi].size + 4095u) & ~4095u);
                                        int_bufs[bi].bmd = nullptr;
                                        int_bufs[bi].type = 0u;
                                        int_bufs[bi].size = 0u;
                                        int_bufs[bi].pa = 0u;
                                    }
                                    /* 3) Re-query BUFFER_REQUIREMENTS & re-allocate SCRATCH* buffers (0x6..0x8). */
                                    if (enuma_venus_encode_session_get_prop(pkt, sizeof(pkt), sid,
                                                                            ENUMA_HFI_PROP_CONFIG_BUFFER_REQUIREMENTS, &plen) == 0 &&
                                        send_cmd(pkt, plen) == 0) {
                                        static uint8_t re_rx[4096];
                                        bool got_re = false;
                                        for (uint32_t re = 0u; re < 500u && !got_re; re += 5u) {
                                            __asm__ volatile("dsb sy" : : : "memory");
                                            size_t rlen = 0u;
                                            while (enuma_hfi_queue_read(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX,
                                                                        re_rx, sizeof(re_rx), &rlen) == 0) {
                                                if (rlen < 12u) continue;
                                                uint32_t rmt = venus_le32(re_rx + 4u);
                                                uint32_t rew = (rlen >= 16u) ? venus_le32(re_rx + 12u) : 0u;
                                                uint32_t rd1 = (rlen >= 20u) ? venus_le32(re_rx + 16u) : 0u;
                                                trace_msg(rmt, rew, rd1);
                                                if (rmt == ENUMA_HFI_MSG_SESSION_PROPERTY_INFO && rlen >= 24u &&
                                                    venus_le32(re_rx + 16u) == ENUMA_HFI_PROP_CONFIG_BUFFER_REQUIREMENTS) {
                                                    got_re = true;
                                                    size_t pos = 20u;
                                                    while (pos + 32u <= rlen && int_bmd_cnt < 24u) {
                                                        uint32_t btype = venus_le32(re_rx + pos + 0u);
                                                        uint32_t bsize = venus_le32(re_rx + pos + 4u);
                                                        uint32_t bcnt = venus_le32(re_rx + pos + 20u);
                                                        if (enuma_venus_reconf_should_release(btype) &&
                                                            bsize > 0u && bsize <= 0x01000000u) {
                                                            if (bcnt == 0u) bcnt = 1u;
                                                            if (bcnt > 4u) bcnt = 4u;
                                                            size_t alloc_sz = (size_t(bsize) + 4095u) & ~size_t(4095u);
                                                            for (uint32_t bi = 0u; bi < bcnt && int_bmd_cnt < 24u; ++bi) {
                                                                uint32_t iova = 0u;
                                                                void *va = nullptr;
                                                                IOBufferMemoryDescriptor *bm = venus_alloc_paged_mapped(
                                                                    alloc_sz, kIODirectionInOut, &iova, &va);
                                                                if (bm) {
                                                                    memset(va, 0, alloc_sz);
                                                                    venus_dcache_clean_inv(va, alloc_sz);
                                                                    if (enuma_venus_encode_set_buffer(pkt, sizeof(pkt), sid, btype,
                                                                                                      bsize, iova, &plen) == 0) {
                                                                        (void)send_cmd(pkt, plen);
                                                                    }
                                                                    int_bufs[int_bmd_cnt++] = { bm, btype, bsize, iova };
                                                                    intbuf_alloc++;
                                                                }
                                                            }
                                                        }
                                                        pos += 32u;
                                                    }
                                                }
                                            }
                                            if (!got_re) enuma_venus_wait_rx(5u);
                                        }
                                    }
                                    /* 4) Continue, queue 8 DPB + 8 OPB buffers, and flush EOS */
                                    if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt),
                                                                       ENUMA_HFI_CMD_SESSION_CONTINUE,
                                                                       sid, &plen) == 0) {
                                        (void)send_cmd(pkt, plen);
                                    }
                                    queue_pool(30u);
                                    if (enuma_venus_encode_etb(pkt, sizeof(pkt), sid, static_cast<uint32_t>(in_pa),
                                                               65536u, 0u, 2u, 0x01u, &plen) == 0) {
                                        (void)send_cmd(pkt, plen);
                                    }
                                }
                            }
                        }
                        if (ebd_rc != 0xFFFFFFFFu && fbd_rc != 0xFFFFFFFFu && fbd_bytes > 0u) break;
                        enuma_venus_wait_rx(5u);
                    }
                    venus_dcache_clean_inv(out_va, kPoolSize);
                    /* Select matching OPB slot by tag, or fall back to first non-zero slot */
                    uint32_t slot_idx = 0u;
                    if (fbd_tag >= 20u && fbd_tag < 20u + kNumSlots) slot_idx = fbd_tag - 20u;
                    else if (fbd_tag >= 40u && fbd_tag < 40u + kNumSlots) slot_idx = fbd_tag - 40u;
                    uint8_t *slot_va = out_va + slot_idx * kSlotSize;
                    size_t off = (fbd_off < kSlotSize) ? fbd_off : 0u;
                    size_t max_len = kSlotSize - off;
                    size_t span = (fbd_bytes > 0u && fbd_bytes <= max_len) ? fbd_bytes : max_len;
                    for (size_t k = 0u; k < span; ++k) {
                        if (slot_va[off + k] != 0u) nz_bytes++;
                    }
                    if (nz_bytes == 0u) {
                        for (uint32_t si = 0u; si < kNumSlots; ++si) {
                            uint32_t cnt = 0u;
                            for (size_t k = 0u; k < kSlotSize; ++k) {
                                if (out_va[si * kSlotSize + k] != 0u) cnt++;
                            }
                            if (cnt > nz_bytes) {
                                nz_bytes = cnt;
                                slot_va = out_va + si * kSlotSize;
                                off = 0u;
                                span = kSlotSize;
                            }
                        }
                    }
                    if (nz_bytes > 0u) {
                        const size_t y_bytes = 320u * 240u;
                        const size_t uv_bytes = (320u * 240u) / 2u;
                        for (size_t k = 0u; k < y_bytes && k < span; ++k) {
                            if (slot_va[off + k] != 0u) ny_bytes++;
                        }
                        for (size_t k = y_bytes; k < y_bytes + uv_bytes && k < span; ++k) {
                            if (slot_va[off + k] != 0u) nuv_bytes++;
                        }
                        out_crc = enuma_venus_crc32(slot_va + off, span);
                    }
                    in_bmd->complete(kIODirectionOut);
                    dpb_bmd->complete(kIODirectionInOut);
                    out_bmd->complete(kIODirectionInOut);
                }
                if (in_bmd) { enuma_venus_smmu_unmap(dbg_in_pa, 65536u); in_bmd->release(); }
                if (dpb_bmd) { enuma_venus_smmu_unmap(dbg_dpb_pa, kPoolSize); dpb_bmd->release(); }
                if (out_bmd) { enuma_venus_smmu_unmap(dbg_out_pa, kPoolSize); out_bmd->release(); }
            }

            (void)enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_STOP, sid, &plen);
            (void)send_cmd(pkt, plen);
            (void)wait_msg(ENUMA_HFI_MSG_SESSION_STOP_DONE, 300u, nullptr, nullptr);
            (void)enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_RELEASE_RES, sid, &plen);
            (void)send_cmd(pkt, plen);
            (void)wait_msg(ENUMA_HFI_MSG_SESSION_REL_RES_DONE, 300u, nullptr, nullptr);
            (void)enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SYS_SESSION_END, sid, &plen);
            (void)send_cmd(pkt, plen);
            (void)wait_msg(ENUMA_HFI_MSG_SYS_SESSION_END_DONE, 300u, nullptr, nullptr);
            for (uint32_t i = 0u; i < int_bmd_cnt; ++i) {
                if (int_bufs[i].bmd) {
                    int_bufs[i].bmd->complete(kIODirectionInOut);
                    int_bufs[i].bmd->release();
                    enuma_venus_smmu_unmap(int_bufs[i].pa, (int_bufs[i].size + 4095u) & ~4095u);
                    int_bufs[i].bmd = nullptr;
                }
            }
        }
    }

    __asm__ volatile("dsb sy" : : : "memory");
    struct enuma_hfi_queue_header *cqh = enuma_hfi_get_qhdr(g_hfi_va, ENUMA_HFI_IFACEQ_CMD_IDX);
    struct enuma_hfi_queue_header *mqh = enuma_hfi_get_qhdr(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX);
    uint32_t ctrl_now = mmio_rd32(g_vidc_va, ENUMA_VIDC_CPU_CS_SCIACMDARG0);
    char sfr_str[68];
    sfr_str[0] = '\0';
    if (ctrl_now == 0x3u && g_hfi_va) {
        const uint8_t *sfr = g_hfi_va + ENUMA_HFI_SFR_OFFSET + 4u;
        size_t sp = 0u;
        while (sp < 64u && sfr[sp] != 0u) {
            uint8_t ch = sfr[sp];
            sfr_str[sp] = (ch >= 0x20u && ch <= 0x7Eu) ? static_cast<char>(ch) : ' ';
            sp++;
        }
        sfr_str[sp] = '\0';
    }
    vsmmu_refresh_fsr();
    IOLockUnlock(g_venus_lock);
    enuma_venus_pause_rx(0);
    if (sfr_str[0] != '\0') {
        uint32_t m0_g = g_videocc_va ? mmio_rd32(g_videocc_va, ENUMA_VIDEOCC_MVS0_GDSCR) : 0u;
        uint32_t m0_c = g_videocc_va ? mmio_rd32(g_videocc_va, ENUMA_VIDEOCC_MVS0_CBCR) : 0u;
        snprintf(out_buf, static_cast<size_t>(out_cap),
                 "VENUS_TEST cyc=%u/10 last=%d ib=%u ld=%d st=%d ebd=%u fbd=%u b=%u off=%u nz=%u ny=%u nuv=%u crc=0x%08x evt=%u(0x%x) mt=0x%x irq=%u c=%u/%u m=%u/%u cs=0x%x m0=0x%x/%x pa=0x%x/%x/%x tr=[%s] sfr=[%s]",
                 cycles_ok, last_rc, intbuf_alloc, load_rc, start_rc, ebd_rc, fbd_rc, fbd_bytes, fbd_off, nz_bytes, ny_bytes, nuv_bytes, out_crc,
                 evt_seen, evt_id, last_seen_type, g_venus_irq_count,
                 cqh ? cqh->read_idx : 0u, cqh ? cqh->write_idx : 0u,
                 mqh ? mqh->read_idx : 0u, mqh ? mqh->write_idx : 0u,
                 ctrl_now, m0_g, m0_c, dbg_in_pa, dbg_dpb_pa, dbg_out_pa, msg_trace, sfr_str);
    } else {
        snprintf(out_buf, static_cast<size_t>(out_cap),
                 "VENUS_TEST cyc=%u/10 last=%d ib=%u ld=%d st=%d ebd=%u fbd=%u b=%u off=%u nz=%u ny=%u nuv=%u crc=0x%08x evt=%u(0x%x) mt=0x%x irq=%u c=%u/%u m=%u/%u cs=0x%x pa=0x%x/%x/%x tr=[%s]",
                 cycles_ok, last_rc, intbuf_alloc, load_rc, start_rc, ebd_rc, fbd_rc, fbd_bytes, fbd_off, nz_bytes, ny_bytes, nuv_bytes, out_crc,
                 evt_seen, evt_id, last_seen_type, g_venus_irq_count,
                 cqh ? cqh->read_idx : 0u, cqh ? cqh->write_idx : 0u,
                 mqh ? mqh->read_idx : 0u, mqh ? mqh->write_idx : 0u,
                 ctrl_now, dbg_in_pa, dbg_dpb_pa, dbg_out_pa, msg_trace);
    }
    return (cycles_ok == 10u) ? 0 : -1;
}

extern "C" int enuma_venus_is_ready(void)
{
    return (enuma_venus_diag[0] == static_cast<uint32_t>(ENUMA_VENUS_HFI_READY) &&
            g_hfi_va != nullptr && g_vidc_va != nullptr) ? 1 : 0;
}

extern "C" void enuma_venus_ensure_mvs0_on(void)
{
    if (g_videocc_va) {
        (void)enable_gdsc(g_videocc_va, ENUMA_VIDEOCC_MVS0_GDSCR);
        (void)enable_cbcr(g_videocc_va, ENUMA_VIDEOCC_MVS0_CBCR);
    }
}

extern "C" void enuma_venus_dcache_sync(const void *va, uint32_t len)
{
    venus_dcache_clean_inv(va, static_cast<size_t>(len));
}

extern "C" {
volatile uint64_t enuma_venus_civac_calls = 0ULL;
volatile uint64_t enuma_venus_civac_bytes = 0ULL;
volatile uint64_t enuma_venus_civac_us = 0ULL;
}

static bool enuma_venus_fullsync_enabled(void)
{
    static int cached = -1;
    int st = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (st < 0) {
        uint32_t val = 0u;
        (void)PE_parse_boot_argn("enuma-venus-fullsync", &val, sizeof(val));
        st = (val != 0u) ? 1 : 0;
        __atomic_store_n(&cached, st, __ATOMIC_RELAXED);
    }
    return st != 0;
}

extern "C" int enuma_venus_fullsync_is_enabled(void)
{
    return enuma_venus_fullsync_enabled() ? 1 : 0;
}

/* Broadcast Inner-Shareable dc civac by VA across every physical segment of an
 * IOMemoryDescriptor, bypassing XNU's dcache_incoherent_io_flush64() which on
 * SM8250 (FEAT_CCIDX=1 without arm64-ccidx-cache-info) degrades to single-core
 * Set-0 DC CISW. Matches NativeAdrenoMaintainPhysicalPages() pattern. */
extern "C" int enuma_venus_dcache_sync_desc(void *iomem_desc, uint64_t offset, uint64_t len)
{
    IOMemoryDescriptor *desc = reinterpret_cast<IOMemoryDescriptor *>(iomem_desc);
    if (!desc || len == 0u) return 0;
    const uint64_t desc_len = static_cast<uint64_t>(desc->getLength());
    if (offset >= desc_len) return -22;
    if (len > desc_len - offset) len = desc_len - offset;
    uint64_t t0 = 0ULL, t1 = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &t0);
    uint64_t cur = offset;
    uint64_t end = offset + len;
    uint64_t synced = 0ULL;
    int rc = 0;
    while (cur < end) {
        IOByteCount seg_len = 0u;
        addr64_t pa = desc->getPhysicalSegment(static_cast<IOByteCount>(cur),
                                               &seg_len, kIOMemoryMapperNone);
        if (pa == 0u || seg_len == 0u) {
            rc = -14; /* EFAULT: invalid physical segment */
            break;
        }
        uint64_t chunk = static_cast<uint64_t>(seg_len);
        if (chunk > end - cur) chunk = end - cur;
        if (pa >= 0x80000000ULL) {
            vm_offset_t kva = phystokv(static_cast<uint64_t>(pa));
            uintptr_t start = static_cast<uintptr_t>(kva) & ~static_cast<uintptr_t>(63u);
            uintptr_t vend = (static_cast<uintptr_t>(kva) + static_cast<size_t>(chunk) + 63u) &
                             ~static_cast<uintptr_t>(63u);
            for (uintptr_t p = start; p < vend; p += 64u) {
                __asm__ volatile("dc civac, %0" : : "r"(p) : "memory");
            }
            synced += chunk;
        }
        cur += chunk;
    }
    __asm__ volatile("dsb sy" : : : "memory");
    absolutetime_to_nanoseconds(mach_absolute_time(), &t1);
    __atomic_add_fetch(&enuma_venus_civac_calls, 1ULL, __ATOMIC_RELAXED);
    __atomic_add_fetch(&enuma_venus_civac_bytes, synced, __ATOMIC_RELAXED);
    if (t1 > t0) {
        __atomic_add_fetch(&enuma_venus_civac_us, (t1 - t0) / 1000ULL, __ATOMIC_RELAXED);
    }
    return rc;
}

extern "C" int enuma_venus_dcache_inv_probe_desc(void *iomem_desc, uint64_t y_bytes, uint64_t total_bytes)
{
    if (enuma_venus_fullsync_enabled()) {
        return enuma_venus_dcache_sync_desc(iomem_desc, 0u, total_bytes);
    }
    IOMemoryDescriptor *desc = reinterpret_cast<IOMemoryDescriptor *>(iomem_desc);
    if (!desc || total_bytes == 0u) return -22;
    if (y_bytes < 128u || total_bytes < y_bytes + 64u) {
        return enuma_venus_dcache_sync_desc(iomem_desc, 0u, total_bytes < 192u ? total_bytes : 192u);
    }
    int rc = enuma_venus_dcache_sync_desc(iomem_desc, 0u, 64u);
    if (rc == 0) rc = enuma_venus_dcache_sync_desc(iomem_desc, y_bytes / 2u, 64u);
    if (rc == 0) rc = enuma_venus_dcache_sync_desc(iomem_desc, y_bytes, 64u);
    return rc;
}

static bool venus_desc_read_sample(IOMemoryDescriptor *desc, uint64_t offset, uint8_t *out, uint32_t len)
{
    uint64_t got = 0u;
    while (got < len) {
        IOByteCount seg_len = 0u;
        addr64_t pa = desc->getPhysicalSegment(static_cast<IOByteCount>(offset + got),
                                               &seg_len, kIOMemoryMapperNone);
        if (pa < 0x80000000ULL || seg_len == 0u) return false;
        uint64_t chunk = static_cast<uint64_t>(seg_len);
        if (chunk > len - got) chunk = len - got;
        memcpy(out + got, reinterpret_cast<const void *>(phystokv(static_cast<uint64_t>(pa))),
               static_cast<size_t>(chunk));
        got += chunk;
    }
    return true;
}

extern "C" int enuma_venus_desc_is_zero_frame(void *iomem_desc, uint64_t y_bytes, uint64_t total_bytes)
{
    IOMemoryDescriptor *desc = reinterpret_cast<IOMemoryDescriptor *>(iomem_desc);
    if (!desc || y_bytes < 128u || total_bytes < y_bytes + 64u) return 0;
    const uint64_t desc_len = static_cast<uint64_t>(desc->getLength());
    if (desc_len < y_bytes + 64u) return 0;
    uint8_t yh[64], ym[64], uvh[64];
    if (!venus_desc_read_sample(desc, 0u, yh, 64u)) return 0;
    if (!venus_desc_read_sample(desc, y_bytes / 2u, ym, 64u)) return 0;
    if (!venus_desc_read_sample(desc, y_bytes, uvh, 64u)) return 0;
    return enuma_venus_sample_is_all_zero(yh, ym, uvh, 64u);
}

extern "C" int enuma_venus_send_cmd(const uint8_t *pkt, uint32_t len)
{
    if (!enuma_venus_is_ready() || !pkt || len == 0u) return -19;
    if (!g_venus_lock) g_venus_lock = IOLockAlloc();
    IOLockLock(g_venus_lock);
    int rc = enuma_hfi_queue_write(g_hfi_va, ENUMA_HFI_IFACEQ_CMD_IDX, pkt, static_cast<size_t>(len));
    if (rc == 0) {
        volatile struct enuma_hfi_queue_header *mq =
            (volatile struct enuma_hfi_queue_header *)enuma_hfi_get_qhdr(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX);
        if (mq) mq->rx_req = 1u;
        __asm__ volatile("dsb sy" : : : "memory");
        mmio_wr32(g_vidc_va, ENUMA_VIDC_CPU_CS_H2ASOFTINT, 1u);
        __asm__ volatile("dsb sy" : : : "memory");
    }
    vsmmu_refresh_fsr();
    IOLockUnlock(g_venus_lock);
    return rc;
}

extern "C" int enuma_venus_read_msg(uint8_t *out_pkt, uint32_t cap, uint32_t *out_len)
{
    if (!enuma_venus_is_ready() || !out_pkt || cap < 4u) return -19;
    if (!g_venus_lock) g_venus_lock = IOLockAlloc();
    IOLockLock(g_venus_lock);
    __asm__ volatile("dsb sy" : : : "memory");
    size_t rlen = 0u;
    int rc = enuma_hfi_queue_read(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX, out_pkt, static_cast<size_t>(cap), &rlen);
    if (rc == 0) {
        if (out_len) *out_len = static_cast<uint32_t>(rlen);
    } else if (rc == 1) {
        /* Re-arm rx_req when MSG queue drains, then re-check once so messages arriving
         * between drain and rx_req=1 never lose an A2H IRQ. */
        volatile struct enuma_hfi_queue_header *mq =
            reinterpret_cast<volatile struct enuma_hfi_queue_header *>(
                enuma_hfi_get_qhdr(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX));
        if (mq) {
            mq->rx_req = 1u;
            __asm__ volatile("dsb sy" : : : "memory");
            rc = enuma_hfi_queue_read(g_hfi_va, ENUMA_HFI_IFACEQ_MSG_IDX, out_pkt, static_cast<size_t>(cap), &rlen);
            if (rc == 0 && out_len) {
                *out_len = static_cast<uint32_t>(rlen);
            }
        }
    }
    vsmmu_refresh_fsr();
    IOLockUnlock(g_venus_lock);
    return rc;
}

extern "C" void enuma_venus_start(void)
{
    static uint32_t s_started = 0u;
    if (!OSCompareAndSwap(0u, 1u, &s_started)) {
        return;
    }
    uint32_t enabled = 1u;   /* default ON; pass enuma-venus=0 to disable */
    PE_parse_boot_argn("enuma-venus", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        return;
    }
    /* Publish VideoToolbox paravirtualization driver early before mediaserverd starts */
    if (&vt_paravirt_attach) {
        (void)vt_paravirt_attach();
    }
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(venus_bringup_worker, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
    }
}
