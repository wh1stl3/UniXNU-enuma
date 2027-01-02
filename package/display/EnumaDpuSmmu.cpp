// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC (enuma) MDSS DPU 6.0 SMMUv2 CB4 Stage-1 zero-copy mapper.
//
// Hardware facts verified on enuma via COM4 `dpu` probe:
//   - apps_smmu@15000000: SMR[4]=0x84020820 (SID 0x820/0x822/0xC20/0xC22), S2CR[4]=0x00000004 (CB4)
//   - CB4 is Non-Secure EL1 accessible (initial SCTLR=0xE0, M=0).
//   - GR0 and GR1 are HYP-protected on SM8250: NEVER write GR0 or GR1 from EL1!
//     Instead, read-only verify CBA2R[4].VA64 == 1 and CBAR[4].TYPE == 1 before enabling CB4.
//   - L1[2] (0x80000000..0xBFFFFFFF) = 1 GiB 1:1 identity block -> keeps live UEFI GOP (0x9C000000)
//     100% glitch-free across SCTLR.M 0->1 transition.
//   - L1[3] (0xC0000000..0xC7FFFFFF) = 4 x 32 MiB contiguous IOVA slots (8192 x 4 KiB pages each),
//     mapping arbitrary scatter-gather 48-bit IOSurface physical pages.

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "EnumaFrameTrace.h"
#include "EnumaDfpsCore.h"

extern "C" volatile uint32_t native_ufs_dpu_state = 0u;
extern "C" volatile uint32_t enuma_dpu_smmu_diag[6] = {0u, 0u, 0u, 0u, 0u, 0u};
// [0]=registered, [1]=armed, [2]=vblank_irqs, [3]=stray_masked, [4]=init_en, [5]=init_st, [6]=cur_en, [7]=attach_rc
extern "C" volatile uint32_t enuma_dpu_vblank_diag[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
// [0]=standby_active, [1]=enter_cnt, [2]=exit_cnt, [3]=dsi0_ver, [4]=dsi0_ctrl, [5]=dsi1_ctrl, [6]=dsi_rc, [7]=dsi_sleep_en
extern "C" volatile uint32_t enuma_standby_diag[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern "C" int armcpu_psci_idle_control(int set, int value) __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));

static IOLock *volatile g_apps_smmu_lock = nullptr;

extern "C" bool enuma_apps_smmu_lock(void) {
    IOLock *l = __atomic_load_n(&g_apps_smmu_lock, __ATOMIC_ACQUIRE);
    if (!l) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) return false;
        IOLock *expected = nullptr;
        if (!__atomic_compare_exchange_n(&g_apps_smmu_lock, &expected, fresh, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            IOLockFree(fresh);
            l = expected;
        } else {
            l = fresh;
        }
    }
    IOLockLock(l);
    return true;
}

extern "C" void enuma_apps_smmu_unlock(void) {
    IOLock *l = __atomic_load_n(&g_apps_smmu_lock, __ATOMIC_ACQUIRE);
    if (l) IOLockUnlock(l);
}

extern "C" void enuma_wait_lockscreen_flips(uint32_t target_flips, uint32_t max_wait_ms) {
    uint32_t waited = 0u;
    while (waited < max_wait_ms) {
        if (&native_legacy_swapstat &&
            __atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_ACQUIRE) >= target_flips) {
            return;
        }
        IOSleep(500u);
        waited += 500u;
    }
}

extern "C" boolean_t ml_set_interrupts_enabled(boolean_t enable);
extern "C" IOReturn armcpu_spi_attach(
    uint32_t intid, bool edge, void (*handler)(void *), void *context,
    uint32_t *readback, uint64_t *router);

namespace {

constexpr uint64_t kAppsSmmuPhys = 0x15000000ULL;
constexpr size_t   kAppsSmmuSize = 0x00100000u;
constexpr uint32_t kMdssSid      = 0x0820u;

constexpr uint32_t kNumSlots     = 8u;
constexpr uint32_t kPagesPerSlot = 8192u; // 32 MiB / 4 KiB
constexpr uint32_t kL3PerSlot    = 16u;   // 16 * 512 = 8192 PTEs
constexpr uint32_t kTotalPtPages = 2u + kNumSlots * kL3PerSlot; // 1 L1 + 1 L2 + 128 L3 = 130 pages
constexpr uint32_t kSlotIovaBase = 0xC0000000u;
constexpr uint32_t kSlotStride   = 0x02000000u; // 32 MiB

// ARMv8-A 4 KiB descriptor bits (Stage-1, Normal Non-Cacheable MAIR[0]=0x44, Outer Shareable, AP=RW)
constexpr uint64_t kDescBlock = 0x1ULL;
constexpr uint64_t kDescTable = 0x3ULL;
constexpr uint64_t kDescPage  = 0x3ULL;
constexpr uint64_t kDescAf    = 1ULL << 10;
constexpr uint64_t kDescShOut = 2ULL << 8;
constexpr uint64_t kDescAttr0 = 0ULL << 2; // MAIR[0] = 0x44 (Normal NC)
constexpr uint64_t kPaMask    = 0x0000FFFFFFFFF000ULL;

struct DpuSmmuCtx {
    IOMemoryDescriptor *smmuDesc;
    IOMemoryMap *smmuMap;
    volatile uint8_t *smmuBase;
    uint32_t cbOff;
    uint32_t origSctlr;
    IOBufferMemoryDescriptor *ptDesc;
    uint64_t *ptVa;
    uint64_t ptPa;
    bool ready;
};

static DpuSmmuCtx g_dpu;
static volatile uint32_t g_last_seq = 0u;
static volatile uint32_t g_last_slot = 0u;
static volatile uint32_t g_last_count = 0u;
struct DpuUbwcSlotMeta {
    uint32_t active;
    uint32_t pixel_offset;
    uint32_t pixel_pitch;
    uint32_t flag_pitch;
    uint32_t total_bytes;
};
static DpuUbwcSlotMeta g_slot_ubwc[kNumSlots] = {};

static inline uint32_t rd32(uint32_t off)
{
    return *reinterpret_cast<volatile uint32_t *>(g_dpu.smmuBase + off);
}

static inline void wr32(uint32_t off, uint32_t val)
{
    *reinterpret_cast<volatile uint32_t *>(g_dpu.smmuBase + off) = val;
}

static inline void wr64(uint32_t off, uint64_t val)
{
    wr32(off, static_cast<uint32_t>(val & 0xFFFFFFFFULL));
    wr32(off + 4u, static_cast<uint32_t>(val >> 32));
}

static void cleanRange(const void *addr, size_t len)
{
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + len + 63u) & ~static_cast<uintptr_t>(63u);
    for (uintptr_t p = start; p < end; p += 64u)
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static bool tlbiSync()
{
    wr32(g_dpu.cbOff + 0x618u, 0u); // CB_TLBIALL
    __asm__ volatile("dsb sy" ::: "memory");
    wr32(g_dpu.cbOff + 0x7F0u, 0u); // CB_TLBSYNC
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0; i < 10000u; ++i) {
        if ((rd32(g_dpu.cbOff + 0x7F4u) & 1u) == 0u) // CB_TLBSTATUS.SACTIVE
            return true;
        IODelay(1u);
    }
    return false;
}

} // namespace

extern "C" void enuma_dpu_smmu_init(void)
{
    static bool attempted = false;
    if (attempted) return;
    attempted = true;

    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("sheng-dpu-scanout", &mode, sizeof(mode)) || mode < 2u) {
        native_ufs_dpu_state = 1u;
        return;
    }

    memset(&g_dpu, 0, sizeof(g_dpu));
    g_dpu.smmuDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(kAppsSmmuPhys), kAppsSmmuSize, kIODirectionInOut);
    if (!g_dpu.smmuDesc) { native_ufs_dpu_state = 2u; return; }
    g_dpu.smmuMap = g_dpu.smmuDesc->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
    if (!g_dpu.smmuMap) { native_ufs_dpu_state = 3u; return; }
    g_dpu.smmuBase = reinterpret_cast<volatile uint8_t *>(g_dpu.smmuMap->getVirtualAddress());
    if (!g_dpu.smmuBase) { native_ufs_dpu_state = 4u; return; }

    // 1. Locate MDSS SMR/S2CR read-only (NEVER write GR0 or GR1 on SM8250).
    const uint32_t idr0 = rd32(0x20u);
    const uint32_t idr1 = rd32(0x24u);
    const uint32_t idr2 = rd32(0x28u);
    const bool exids = ((idr0 >> 8) & 1u) != 0u;
    uint32_t numSmr = idr0 & 0xFFu;
    if (numSmr == 0u || numSmr > 128u) numSmr = 128u;
    const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    const uint32_t numPages = 1u << (((idr1 >> 28) & 0x7u) + 1u);
    const uint32_t cbBase = numPages * pg;
    const uint32_t gr1Base = pg;
    const uint32_t idBits = exids ? 0xFFFFu : 0x7FFFu;

    int foundCb = -1;
    for (uint32_t i = 0; i < numSmr; ++i) {
        const uint32_t smr = rd32(0x800u + i * 4u);
        const uint32_t s2cr = rd32(0xC00u + i * 4u);
        const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & (1u << 31)) != 0u);
        if (!valid) continue;
        const uint32_t id = smr & idBits;
        const uint32_t mask = (smr >> 16) & idBits;
        if ((id & ~mask) == (kMdssSid & ~mask) && ((s2cr >> 16) & 3u) == 0u) {
            foundCb = static_cast<int>(s2cr & 0xFFu);
            break;
        }
    }
    if (foundCb < 0) {
        native_ufs_dpu_state = 5u;
        return;
    }

    const uint32_t cb = static_cast<uint32_t>(foundCb);
    const uint32_t cbOff = cbBase + cb * pg;
    if (cbOff + pg > kAppsSmmuSize) {
        native_ufs_dpu_state = 6u;
        return;
    }

    // Read-only verify GR1 CBAR[cb] & CBA2R[cb] (must already be Stage-1 VA64; fail closed if not).
    const uint32_t cbar = rd32(gr1Base + cb * 4u);
    const uint32_t cba2r = rd32(gr1Base + 0x800u + cb * 4u);
    const uint32_t sctlr = rd32(cbOff + 0x00u);
    enuma_dpu_smmu_diag[0] = cb;
    enuma_dpu_smmu_diag[1] = cbar;
    enuma_dpu_smmu_diag[2] = cba2r;
    enuma_dpu_smmu_diag[3] = sctlr;
    if ((sctlr & 1u) != 0u) {
        native_ufs_dpu_state = 7u; // already enabled by someone else
        return;
    }
    if ((cba2r & 1u) == 0u) {
        // CBA2R.VA64 is 0; GR1 is HYP-locked on SM8250 so fail closed safely without writing GR1!
        native_ufs_dpu_state = 8u;
        return;
    }

    // 2. Allocate contiguous 66-page (264 KiB) Stage-1 page-table pool (< 4 GiB PA safe).
    const size_t ptBytes = static_cast<size_t>(kTotalPtPages) * 4096u;
    g_dpu.ptDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        ptBytes,
        0xFFFFFFFFULL);
    if (!g_dpu.ptDesc || g_dpu.ptDesc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        native_ufs_dpu_state = 9u;
        return;
    }
    IOByteCount segLen = 0;
    const uint64_t ptPa = static_cast<uint64_t>(g_dpu.ptDesc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone));
    uint64_t *ptVa = static_cast<uint64_t *>(g_dpu.ptDesc->getBytesNoCopy());
    if (!ptVa || !ptPa || segLen < ptBytes) {
        native_ufs_dpu_state = 10u;
        return;
    }
    memset(ptVa, 0, ptBytes);

    // Page 0: L1 (4 entries for 32-bit IA, T0SZ=32).
    //   L1[2] (0x80000000..0xBFFFFFFF) = 1 GiB 1:1 identity block covering UEFI GOP 0x9C000000!
    //   L1[3] (0xC0000000..0xFFFFFFFF) = L2 table (Page 1).
    uint64_t *l1 = ptVa;
    uint64_t *l2 = ptVa + 512u;
    const uint64_t l2Pa = ptPa + 4096ULL;
    l1[2] = 0x80000000ULL | kDescAf | kDescShOut | kDescAttr0 | kDescBlock;
    l1[3] = (l2Pa & kPaMask) | kDescTable;

    // Page 1: L2[0..63] -> L3 pages 2..65 (covering 0xC0000000..0xC7FFFFFF = 4 x 32 MiB slots).
    for (uint32_t i = 0; i < kNumSlots * kL3PerSlot; ++i) {
        const uint64_t l3Pa = ptPa + static_cast<uint64_t>(2u + i) * 4096ULL;
        l2[i] = (l3Pa & kPaMask) | kDescTable;
    }
    cleanRange(ptVa, ptBytes);

    g_dpu.cbOff = cbOff;
    g_dpu.origSctlr = sctlr;
    g_dpu.ptVa = ptVa;
    g_dpu.ptPa = ptPa;

    // 3. Program CB registers ONLY (while SCTLR.M == 0), matching ArmSmmu4KContext.c on SM8250!
    const uint32_t oas = (idr2 >> 4) & 0x7u;
    // CB_TCR2: SEP=0b111 at bits [17:15] (UPSTREAM = no sign-ext from bit 31!), AS=16-bit (bit 4), PASize=OAS (2:0).
    const uint32_t tcr2 = (7u << 15) | (1u << 4) | (oas & 0x7u);
    // CB_TCR: TG1=4K (2<<30), non-coherent Outer-Shareable walk (0x2000), T0SZ=32 (4 GiB VA -> L1), EPD1=1 (bit 23).
    const uint32_t tcr = (2u << 30) | 0x2000u | 32u | (1u << 23);
    const uint64_t asidHi = static_cast<uint64_t>(cb) << 48;
    wr32(cbOff + 0x10u, tcr2);
    wr32(cbOff + 0x30u, tcr);
    wr64(cbOff + 0x20u, (ptPa & kPaMask) | asidHi); // TTBR0 + ASID=cb
    wr64(cbOff + 0x28u, asidHi);                    // TTBR1
    wr32(cbOff + 0x38u, 0x0000FF44u);               // MAIR0: attr0=NC, attr1=WB
    wr32(cbOff + 0x3Cu, 0u);                        // MAIR1
    wr32(cbOff + 0x58u, 0xFFFFFFFFu);               // Clear stale FSR
    __asm__ volatile("dsb sy" ::: "memory");
    if (!tlbiSync()) {
        native_ufs_dpu_state = 0x1Fu;
        return;
    }

    // Enable Stage-1 matching ArmSmmu4KContext.c (M=1, TRE=1, AFE=1, CFRE=1, HUPCF=1, ASIDPNE=1 -> 0x1167).
    wr32(cbOff + 0x00u, 0x1167u);
    __asm__ volatile("dsb sy" ::: "memory");
    IODelay(50u);

    const uint32_t fsr = rd32(cbOff + 0x58u);
    enuma_dpu_smmu_diag[4] = rd32(cbOff + 0x00u);
    enuma_dpu_smmu_diag[5] = fsr;
    if ((fsr & 0xC00001FEu) != 0u) {
        // Record FAR_LO in diag[4] and immediately roll back to M=0 bypass on any fault!
        enuma_dpu_smmu_diag[4] = rd32(cbOff + 0x60u);
        wr32(cbOff + 0x00u, sctlr);
        __asm__ volatile("dsb sy" ::: "memory");
        native_ufs_dpu_state = 0x10u | (fsr & 0x3FFu);
        return;
    }

    g_dpu.ready = true;
    native_ufs_dpu_state = 0x80000000u | cb;
}

extern "C" uint32_t native_ufs_dpu_map(unsigned slot, const uint64_t *pages, unsigned count)
{
    if (!g_dpu.ready || slot >= kNumSlots || !pages || count == 0u || count > kPagesPerSlot)
        return 0u;

    const uint32_t seq = __atomic_load_n(&g_last_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&g_last_seq, seq + 1u, __ATOMIC_RELEASE);

    static uint32_t s_slot_prev_pages[kNumSlots] = {};
    uint64_t *l3Slot = g_dpu.ptVa + (2u + slot * kL3PerSlot) * 512u;
    for (unsigned i = 0; i < count; ++i)
        l3Slot[i] = (pages[i] & kPaMask) | kDescAf | kDescShOut | kDescAttr0 | kDescPage;
    const uint32_t prev = s_slot_prev_pages[slot];
    if (count < prev)
        memset(l3Slot + count, 0, (prev - count) * sizeof(uint64_t));
    const uint32_t dirty_pages = (count > prev) ? count : prev;
    s_slot_prev_pages[slot] = count;

    cleanRange(l3Slot, dirty_pages * sizeof(uint64_t));
    if (!tlbiSync()) {
        return 0u;
    }

    __atomic_store_n(&g_last_slot, slot, __ATOMIC_RELAXED);
    __atomic_store_n(&g_last_count, count, __ATOMIC_RELAXED);
    __atomic_store_n(&g_last_seq, seq + 2u, __ATOMIC_RELEASE);

    if (enuma_trace_is_enabled()) {
        enuma_trace_record(ENUMA_TRACE_CAT_DPU, ENUMA_TRACE_EV_DPU_SWAP,
                           ENUMA_TRACE_PHASE_INSTANT, mach_absolute_time(),
                           slot, count);
    }
    return kSlotIovaBase + slot * kSlotStride;
}

extern "C" void enuma_dpu_set_slot_ubwc(uint32_t iova, uint32_t active,
                                        uint32_t pixel_offset, uint32_t pixel_pitch,
                                        uint32_t flag_pitch, uint32_t total_bytes)
{
    if (iova < kSlotIovaBase)
        return;
    const uint32_t off = iova - kSlotIovaBase;
    const uint32_t slot = off / kSlotStride;
    if (slot >= kNumSlots)
        return;
    g_slot_ubwc[slot] = { active, pixel_offset, pixel_pitch, flag_pitch, total_bytes };
    __asm__ volatile("dmb ishst" ::: "memory");
}

extern "C" int enuma_dpu_snapshot_get_ubwc_info(uint32_t *out_active,
                                                uint32_t *out_pixel_offset,
                                                uint32_t *out_pixel_pitch,
                                                uint32_t *out_flag_pitch,
                                                uint32_t *out_total_bytes)
{
    if (!out_active || !out_pixel_offset || !out_pixel_pitch || !out_flag_pitch || !out_total_bytes)
        return -1;
    *out_active = 0u;
    *out_pixel_offset = 0u;
    *out_pixel_pitch = 0u;
    *out_flag_pitch = 0u;
    *out_total_bytes = 0u;
    if (!g_dpu.ready || __atomic_load_n(&g_last_count, __ATOMIC_ACQUIRE) == 0u)
        return 0;
    const uint32_t slot = __atomic_load_n(&g_last_slot, __ATOMIC_RELAXED);
    if (slot >= kNumSlots)
        return -1;
    const DpuUbwcSlotMeta m = g_slot_ubwc[slot];
    *out_active = m.active;
    *out_pixel_offset = m.pixel_offset;
    *out_pixel_pitch = m.pixel_pitch;
    *out_flag_pitch = m.flag_pitch;
    *out_total_bytes = m.total_bytes;
    return 0;
}

extern "C" int enuma_dpu_snapshot_get_pages(uint64_t *out_pas, uint32_t max_pages,
                                            uint32_t *out_count, uint32_t *out_w,
                                            uint32_t *out_h, uint32_t *out_stride)
{
    if (!out_pas || max_pages == 0u || !out_count || !out_w || !out_h || !out_stride)
        return -1;

    uint32_t w = static_cast<uint32_t>(PE_state.video.v_width);
    uint32_t h = static_cast<uint32_t>(PE_state.video.v_height);
    uint32_t stride = static_cast<uint32_t>(PE_state.video.v_rowBytes);
    if (w == 0u || h == 0u || stride < w * 4u) {
        w = 1600u;
        h = 2560u;
        stride = 6400u;
    }
    *out_w = w;
    *out_h = h;
    *out_stride = stride;

    if (g_dpu.ready && g_dpu.ptVa && __atomic_load_n(&g_last_count, __ATOMIC_ACQUIRE) > 0u) {
        uint32_t lw = 0u, lh = 0u;
        if (PE_parse_boot_argn("fb-logical-w", &lw, sizeof(lw)) &&
            PE_parse_boot_argn("fb-logical-h", &lh, sizeof(lh)) &&
            lw > 0u && lh > 0u && lw <= 4096u && lh <= 4096u) {
            // Match Adreno/IOSurface 256-byte row pitch alignment (e.g. 1620*4 -> 6656 = 0x1a00).
            const uint32_t lstride = ((lw * 4u) + 255u) & ~255u;
            if (static_cast<uint64_t>(lstride) * static_cast<uint64_t>(lh) <=
                static_cast<uint64_t>(kPagesPerSlot) * 4096ULL) {
                *out_w = lw;
                *out_h = lh;
                *out_stride = lstride;
            }
        }
        for (unsigned attempt = 0u; attempt < 8u; ++attempt) {
            const uint32_t s1 = __atomic_load_n(&g_last_seq, __ATOMIC_ACQUIRE);
            if (s1 & 1u) {
                IODelay(5u);
                continue;
            }
            const uint32_t slot = __atomic_load_n(&g_last_slot, __ATOMIC_RELAXED);
            const uint32_t cnt = __atomic_load_n(&g_last_count, __ATOMIC_RELAXED);
            if (slot >= kNumSlots || cnt == 0u)
                break;
            uint32_t n = (cnt > kPagesPerSlot) ? kPagesPerSlot : cnt;
            if (n > max_pages)
                n = max_pages;
            const uint64_t *l3Slot = g_dpu.ptVa + (2u + slot * kL3PerSlot) * 512u;
            for (uint32_t i = 0u; i < n; ++i)
                out_pas[i] = l3Slot[i] & kPaMask;
            __asm__ volatile("dmb ishld" ::: "memory");
            const uint32_t s2 = __atomic_load_n(&g_last_seq, __ATOMIC_ACQUIRE);
            if (s1 == s2) {
                *out_count = n;
                return 0;
            }
        }
    }

    // Fallback to contiguous UEFI GOP / PE_state.video framebuffer physical pages.
    const uint64_t base_pa = static_cast<uint64_t>(PE_state.video.v_baseAddr) & ~0xFFFULL;
    if (base_pa == 0ULL) {
        *out_count = 0u;
        return -1;
    }
    const uint64_t total_bytes = static_cast<uint64_t>(stride) * static_cast<uint64_t>(h);
    uint32_t pages = static_cast<uint32_t>((total_bytes + 4095ULL) / 4096ULL);
    if (pages > max_pages)
        pages = max_pages;
    for (uint32_t i = 0u; i < pages; ++i)
        out_pas[i] = base_pa + static_cast<uint64_t>(i) * 4096ULL;
    *out_count = pages;
    return 0;
}

// -----------------------------------------------------------------------------
// SM8250 DPU 6.0 Hardware VBlank IRQ (INTF_1 DSI0 Master VSYNC, GIC SPI 83)
// -----------------------------------------------------------------------------
namespace {

constexpr uint64_t kMdssPhysBase     = 0x0AE00000ULL;
constexpr size_t   kMdssMapSize      = 0x2000u;
constexpr uint32_t kMdpIntrEnOff     = 0x1010u; // 0x0AE01000 + 0x10
constexpr uint32_t kMdpIntrStatusOff = 0x1014u; // 0x0AE01000 + 0x14
constexpr uint32_t kMdpIntrClearOff  = 0x1018u; // 0x0AE01000 + 0x18
constexpr uint32_t kIntf1VsyncBit    = (1u << 27); // DPU 6.0 MDP_SSPP_TOP0_INTR bit 27
constexpr uint32_t kMdssGicIntid     = 32u + 83u;  // SPI 83 (0x53), level-high

struct DpuVblankState {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint8_t *mmio = nullptr;
    void (*cb)(void *) = nullptr;
    void *ctx = nullptr;
    bool registered = false;
    bool armed = false;
};

DpuVblankState g_vb;
volatile uint64_t g_vb_last_abs = 0ULL;
volatile uint32_t enuma_dfps_diag[8] = {120u, 0u, 0u, 0u, 0u, 0u, 0u, 0u}; /* [0]=hz [1]=vblank_us [2]=to60 [3]=to120 [4]=vt120 [5]=vt60 [6]=rb [7]=en */

inline uint32_t vbRd32(uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(g_vb.mmio + off);
}

inline void vbWr32(uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(g_vb.mmio + off) = val;
}

void dpu_vblank_isr(void *) {
    if (!g_vb.mmio) return;
    const uint32_t st = vbRd32(kMdpIntrStatusOff);
    const uint32_t en = vbRd32(kMdpIntrEnOff);
    if (st & kIntf1VsyncBit) {
        const uint64_t ts = mach_absolute_time();
        const uint64_t prev_ts = __atomic_load_n(&g_vb_last_abs, __ATOMIC_RELAXED);
        if (prev_ts != 0ULL && ts > prev_ts) {
            uint64_t dt_ns = 0ULL;
            absolutetime_to_nanoseconds(ts - prev_ts, &dt_ns);
            __atomic_store_n(&enuma_dfps_diag[1], static_cast<uint32_t>(dt_ns / 1000ULL), __ATOMIC_RELAXED);
        }
        vbWr32(kMdpIntrClearOff, kIntf1VsyncBit);
        __asm__ volatile("dsb sy" ::: "memory");
        __atomic_store_n(&g_vb_last_abs, ts, __ATOMIC_RELEASE);
        __atomic_fetch_add(&enuma_dpu_vblank_diag[2], 1u, __ATOMIC_RELAXED);
        if (enuma_trace_is_enabled()) {
            enuma_trace_record(ENUMA_TRACE_CAT_DPU, ENUMA_TRACE_EV_DPU_VSYNC,
                               ENUMA_TRACE_PHASE_INSTANT, ts, st, en);
        }
        if (g_vb.cb) {
            g_vb.cb(g_vb.ctx);
        }
    }
    // Level-triggered SPI 115 storm guard: mask and clear any unexpected active MDP bits.
    const uint32_t stray = (st & ~kIntf1VsyncBit) & en;
    if (stray != 0u) {
        vbWr32(kMdpIntrEnOff, en & ~stray);
        vbWr32(kMdpIntrClearOff, stray);
        __asm__ volatile("dsb sy" ::: "memory");
        __atomic_fetch_add(&enuma_dpu_vblank_diag[3], 1u, __ATOMIC_RELAXED);
        enuma_dpu_vblank_diag[6] = vbRd32(kMdpIntrEnOff);
    }
}

} // namespace

extern "C" int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) {
    if (!cb) return -1;
    if (g_vb.registered) {
        g_vb.cb = cb;
        g_vb.ctx = ctx;
        return 0;
    }

    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(kMdssPhysBase),
        static_cast<IOByteCount>(kMdssMapSize),
        kIODirectionInOut);
    if (!desc) {
        enuma_dpu_vblank_diag[7] = 0xE001u;
        return -1;
    }
    IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (!map) {
        desc->release();
        enuma_dpu_vblank_diag[7] = 0xE002u;
        return -1;
    }

    g_vb.desc = desc;
    g_vb.map = map;
    g_vb.mmio = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    g_vb.cb = cb;
    g_vb.ctx = ctx;

    const boolean_t prev = ml_set_interrupts_enabled(FALSE);
    const uint32_t init_en = vbRd32(kMdpIntrEnOff);
    const uint32_t init_st = vbRd32(kMdpIntrStatusOff);
    enuma_dpu_vblank_diag[4] = init_en;
    enuma_dpu_vblank_diag[5] = init_st;
    // Keep INTF_1_VSYNC masked until GopFramebuffer arms it; clear any stale status.
    vbWr32(kMdpIntrEnOff, init_en & ~kIntf1VsyncBit);
    vbWr32(kMdpIntrClearOff, kIntf1VsyncBit);
    __asm__ volatile("dsb sy" ::: "memory");
    enuma_dpu_vblank_diag[6] = vbRd32(kMdpIntrEnOff);
    ml_set_interrupts_enabled(prev);

    uint32_t rb = 0u;
    uint64_t router = 0ULL;
    const IOReturn rc = armcpu_spi_attach(kMdssGicIntid, false, dpu_vblank_isr, nullptr, &rb, &router);
    enuma_dpu_vblank_diag[7] = static_cast<uint32_t>(rc);
    if (rc != kIOReturnSuccess) {
        return -1;
    }

    g_vb.registered = true;
    enuma_dpu_vblank_diag[0] = 1u;
    return 0;
}

extern "C" void sheng_dpu_vblank_arm(bool enable) {
    if (!g_vb.registered || !g_vb.mmio) return;
    const boolean_t prev = ml_set_interrupts_enabled(FALSE);
    if (enable) {
        if (!g_vb.armed) {
            vbWr32(kMdpIntrClearOff, kIntf1VsyncBit);
            const uint32_t en = vbRd32(kMdpIntrEnOff) | kIntf1VsyncBit;
            vbWr32(kMdpIntrEnOff, en);
            __asm__ volatile("dsb sy" ::: "memory");
            g_vb.armed = true;
            enuma_dpu_vblank_diag[1] = 1u;
            enuma_dpu_vblank_diag[6] = en;
        }
    } else {
        if (g_vb.armed) {
            const uint32_t en = vbRd32(kMdpIntrEnOff) & ~kIntf1VsyncBit;
            vbWr32(kMdpIntrEnOff, en);
            vbWr32(kMdpIntrClearOff, kIntf1VsyncBit);
            __asm__ volatile("dsb sy" ::: "memory");
            g_vb.armed = false;
            enuma_dpu_vblank_diag[1] = 0u;
            enuma_dpu_vblank_diag[6] = en;
        }
    }
    ml_set_interrupts_enabled(prev);
}

extern "C" uint64_t sheng_dpu_vblank_last_abs(void) {
    return __atomic_load_n(&g_vb_last_abs, __ATOMIC_ACQUIRE);
}

namespace {
// Qualcomm SM8250 DSI v2.4 controller registers (ref: Denis0x00-UniXNU-j716f/package/display/J716fBacklightDsi.h).
constexpr uint64_t kDsi0Phys = 0x0AE94000ULL;
constexpr uint64_t kDsi1Phys = 0x0AE96000ULL;
constexpr size_t   kDsiSize  = 0x00000400u;

constexpr uint32_t kDsiHwVer          = 0x0000u;
constexpr uint32_t kDsiCtrl           = 0x0004u;
constexpr uint32_t kDsiStatus         = 0x0008u;
constexpr uint32_t kDsiCmdDmaCtrl     = 0x003Cu;
constexpr uint32_t kDsiDmaCmdLen      = 0x004Cu;
constexpr uint32_t kDsiTrigCtrl       = 0x0084u;
constexpr uint32_t kDsiCmdSwTrig      = 0x0090u;
constexpr uint32_t kDsiIntCtrl        = 0x0110u;
constexpr uint32_t kDsiClkCtrl        = 0x011Cu;
constexpr uint32_t kDsiTpgCtrl        = 0x015Cu;
constexpr uint32_t kDsiTpgDmaVal      = 0x017Cu;
constexpr uint32_t kDsiTpgFifoReset   = 0x01ECu;

constexpr uint32_t kDsiCtrlEn         = (1u << 0);
constexpr uint32_t kDsiCtrlCmdEn      = (1u << 2);
constexpr uint32_t kDsiClkForceOn     = 0x00200B3Fu;
constexpr uint32_t kDsiTpgFifoCfg     = (1u << 1) | (1u << 2) | (3u << 16);

struct DsiCtrlMap {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint8_t *base = nullptr;
    uint32_t saved_ctrl = 0u;
    bool active = false;

    void init(uint64_t phys) {
        if (base) return;
        desc = IOMemoryDescriptor::withPhysicalAddress(phys, kDsiSize, kIODirectionInOut);
        if (!desc) return;
        map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
        if (!map) {
            OSSafeReleaseNULL(desc);
            return;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        uint32_t ctrl = rd(kDsiCtrl);
        saved_ctrl = ctrl;
        active = (ctrl & kDsiCtrlEn) != 0u;
    }
    uint32_t rd(uint32_t off) const {
        return *reinterpret_cast<volatile uint32_t *>(base + off);
    }
    void wr(uint32_t off, uint32_t val) const {
        *reinterpret_cast<volatile uint32_t *>(base + off) = val;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};

DsiCtrlMap g_dsi0, g_dsi1;
bool g_standby_inited = false;
volatile bool g_standby_active = false;
bool g_dsi_sleep_enabled = true;
IOLock *volatile g_standby_lock = nullptr;

IOLock *get_standby_lock() {
    IOLock *l = __atomic_load_n(&g_standby_lock, __ATOMIC_ACQUIRE);
    if (!l) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) return nullptr;
        IOLock *expected = nullptr;
        if (!__atomic_compare_exchange_n(&g_standby_lock, &expected, fresh, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            IOLockFree(fresh);
            l = expected;
        } else {
            l = fresh;
        }
    }
    return l;
}

// In video-mode dual-DSI (saved_ctrl=0x77), send DCS short writes in HS mode (USE_LPM=0)
// without clearing VIDEO_MODE_EN, matching sm8250-xiaomi-enuma.dts:
//   qcom,mdss-dsi-displayoff-command-state = "dsi_hs_mode" (0x28)
//   qcom,mdss-dsi-displayon-command-state  = "dsi_hs_mode" (0x29)
int dsi_send_dcs_word_hs(DsiCtrlMap &dsi, uint32_t word0) {
    if (!dsi.base || !dsi.active) return 0;
    const uint32_t prev_clk = dsi.rd(kDsiClkCtrl);
    const uint32_t prev_dma = dsi.rd(kDsiCmdDmaCtrl);
    const uint32_t prev_trig = dsi.rd(kDsiTrigCtrl);
    const uint32_t prev_tpg = dsi.rd(kDsiTpgCtrl);
    const uint32_t prev_ctrl = dsi.rd(kDsiCtrl);

    dsi.wr(kDsiClkCtrl, prev_clk | kDsiClkForceOn);
    if ((prev_ctrl & kDsiCtrlCmdEn) == 0u) {
        dsi.wr(kDsiCtrl, prev_ctrl | kDsiCtrlCmdEn);
    }
    // Wait briefly for command engine idle
    for (unsigned i = 0u; i < 200u; ++i) {
        if ((dsi.rd(kDsiStatus) & 0x6u) == 0u) break;
        IODelay(50u);
    }
    // Reset TPG DMA FIFO & push 4-byte DCS short write packet in HS mode (bit 26 USE_LPM = 0)
    dsi.wr(kDsiTpgFifoReset, 1u);
    IODelay(10u);
    dsi.wr(kDsiTpgFifoReset, 0u);
    dsi.wr(kDsiTpgCtrl, kDsiTpgFifoCfg);
    dsi.wr(kDsiTpgDmaVal, word0);
    dsi.wr(kDsiDmaCmdLen, 4u);
    dsi.wr(kDsiCmdDmaCtrl, (1u << 30) | (1u << 28)); // MASTER | EMBEDDED | HS (LPM=0)
    dsi.wr(kDsiTrigCtrl, (prev_trig & ~0x7u) | 0x4u); // SW trigger
    dsi.wr(kDsiIntCtrl, dsi.rd(kDsiIntCtrl) | 1u);    // W1C CMD_DMA_DONE
    dsi.wr(kDsiCmdSwTrig, 1u);

    int rc = -5;
    for (unsigned i = 0u; i < 400u; ++i) {
        if ((dsi.rd(kDsiIntCtrl) & 1u) != 0u) {
            dsi.wr(kDsiIntCtrl, dsi.rd(kDsiIntCtrl) | 1u);
            rc = 0;
            break;
        }
        IODelay(50u);
    }
    dsi.wr(kDsiTpgCtrl, prev_tpg);
    dsi.wr(kDsiTrigCtrl, prev_trig);
    dsi.wr(kDsiCmdDmaCtrl, prev_dma);
    dsi.wr(kDsiClkCtrl, prev_clk);
    return rc;
}

int dsi_send_dcs_short0_hs(DsiCtrlMap &dsi, uint8_t cmd) {
    // DT=0x05 (DCS Short Write, 0 params), LAST=BIT(7) in header byte 3
    return dsi_send_dcs_word_hs(dsi, 0x80050000u | static_cast<uint32_t>(cmd));
}

void ensure_dsi_init() {
    if (g_standby_inited) return;
    g_standby_inited = true;
    // Default 1: HS-mode DCS 0x28/0x29 display off/on while keeping video-mode 120 Hz intact.
    // Pass enuma-dsi-sleep=0 to fall back to VBlank-only standby.
    uint32_t arg = 1u;
    PE_parse_boot_argn("enuma-dsi-sleep", &arg, sizeof(arg));
    g_dsi_sleep_enabled = (arg != 0u);
    g_dsi0.init(kDsi0Phys);
    g_dsi1.init(kDsi1Phys);
    enuma_standby_diag[3] = g_dsi0.base ? g_dsi0.rd(kDsiHwVer) : 0u;
    enuma_standby_diag[4] = g_dsi0.saved_ctrl;
    enuma_standby_diag[5] = g_dsi1.saved_ctrl;
    enuma_standby_diag[7] = g_dsi_sleep_enabled ? 1u : 0u;
}

} // namespace

// Non-blocking early VBlank wake called on Power button press while asleep so
// backboardd does not stall waiting on a VBlank timeout before raising backlight.
extern "C" void enuma_display_early_wake_vblank(void) {
    if (!g_vb.registered) return;
    if (!__atomic_load_n(&g_standby_active, __ATOMIC_ACQUIRE)) return;
    if (&native_legacy_panel_off) {
        __atomic_store_n(&native_legacy_panel_off, 0u, __ATOMIC_RELEASE);
    }
    sheng_dpu_vblank_arm(true);
}

// Strong board implementation overriding EnumaGpuStage1 weak stub:
// Stops DPU VBlank IRQ, sets native_legacy_panel_off=1 (enabling ArmCpu PSCI idle),
// and issues MIPI DCS 0x28/0x29 on active DSI links. Serialized with IOLock because
// EnumaBacklight::workerLoop and NativeLegacyDisplay can call this concurrently.
extern "C" void enuma_touch_wake(void) __attribute__((weak_import));
extern "C" void enuma_slpi_standby_notify(bool standby) __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_powerkey_ns __attribute__((weak_import));
extern "C" void enuma_cpufreq_kick(void) __attribute__((weak_import));
extern "C" void sheng_display_standby_notify(bool standby) {
    if (!g_vb.registered) return;
    IOLock *lock = get_standby_lock();
    if (lock) IOLockLock(lock);
    ensure_dsi_init();
    if (standby == __atomic_load_n(&g_standby_active, __ATOMIC_ACQUIRE)) {
        if (lock) IOLockUnlock(lock);
        return;
    }
    __atomic_store_n(&g_standby_active, standby, __ATOMIC_RELEASE);
    enuma_standby_diag[0] = standby ? 1u : 0u;

    if (standby) {
        __atomic_fetch_add(&enuma_standby_diag[1], 1u, __ATOMIC_RELAXED);
        if (&native_legacy_panel_off) {
            __atomic_store_n(&native_legacy_panel_off, 1u, __ATOMIC_RELEASE);
        }
        sheng_dpu_vblank_arm(false);
        if (g_dsi_sleep_enabled) {
            // Keep VIDEO_MODE_EN intact (0x77) and issue HS-mode DCS 0x28 (DISPLAY_OFF)
            // per sm8250-xiaomi-enuma.dts qcom,mdss-dsi-displayoff-command-state = "dsi_hs_mode".
            int rc0 = dsi_send_dcs_short0_hs(g_dsi0, 0x28u);
            int rc1 = dsi_send_dcs_short0_hs(g_dsi1, 0x28u);
            IOSleep(32u);
            enuma_standby_diag[6] = static_cast<uint32_t>((rc0 | rc1) ? 1u : 0u);
        }
        if (&enuma_slpi_standby_notify) {
            enuma_slpi_standby_notify(true);
        }
    } else {
        __atomic_fetch_add(&enuma_standby_diag[2], 1u, __ATOMIC_RELAXED);
        if (&native_legacy_panel_off) {
            __atomic_store_n(&native_legacy_panel_off, 0u, __ATOMIC_RELEASE);
        }
        sheng_dpu_vblank_arm(true);
        if (g_dsi_sleep_enabled) {
            int rc0 = dsi_send_dcs_short0_hs(g_dsi0, 0x29u);
            int rc1 = dsi_send_dcs_short0_hs(g_dsi1, 0x29u);
            IOSleep(20u);
            enuma_standby_diag[6] = static_cast<uint32_t>((rc0 | rc1) ? 2u : 0u);
        }
        if (&enuma_last_powerkey_ns) {
            uint64_t wake_ns = 0ULL;
            absolutetime_to_nanoseconds(mach_absolute_time(), &wake_ns);
            __atomic_store_n(&enuma_last_powerkey_ns, wake_ns, __ATOMIC_RELEASE);
        }
        if (&enuma_cpufreq_kick) {
            enuma_cpufreq_kick();
        }
        if (&enuma_touch_wake) {
            enuma_touch_wake();
        }
        if (&enuma_slpi_standby_notify) {
            enuma_slpi_standby_notify(false);
        }
    }
    if (lock) IOLockUnlock(lock);
}

// -----------------------------------------------------------------------------
// SM8250-AC LCD VFP Dynamic Refresh Rate (120 Hz <-> 60 Hz, no PLL reload)
// -----------------------------------------------------------------------------
namespace {
constexpr uint64_t kIntf1Phys = 0x0AE6B800ULL;
constexpr uint64_t kIntf2Phys = 0x0AE6C000ULL;
constexpr size_t   kIntfSize  = 0x00000100u;
constexpr uint32_t kIntfHsyncCtl = 0x0004u;
constexpr uint32_t kIntfVsyncPer = 0x0008u;
constexpr uint32_t kDsiVidTotal  = 0x002Cu;

struct DfpsHw {
    IOMemoryDescriptor *i1d = nullptr, *i2d = nullptr;
    IOMemoryMap *i1m = nullptr, *i2m = nullptr;
    volatile uint8_t *i1 = nullptr, *i2 = nullptr;
    struct enuma_dfps_timing t1 = {}, t2 = {};
    struct enuma_dfps_state st = {};
    IOLock *lock = nullptr;
    volatile uint32_t init_state = 0u; /* 0=uninit, 1=initing, 2=ready */
    bool hw_ok = false;

    static uint32_t rd(volatile uint8_t *b, uint32_t off) {
        return *reinterpret_cast<volatile uint32_t *>(b + off);
    }
    static void wr(volatile uint8_t *b, uint32_t off, uint32_t v) {
        *reinterpret_cast<volatile uint32_t *>(b + off) = v;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void ensure_init() {
        uint32_t s = __atomic_load_n(&init_state, __ATOMIC_ACQUIRE);
        if (s == 2u) return;
        uint32_t expected = 0u;
        if (__atomic_compare_exchange_n(&init_state, &expected, 1u, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            lock = IOLockAlloc();
            uint32_t en = 1u;
            PE_parse_boot_argn("enuma-dfps", &en, sizeof(en));
            uint64_t now_ns = 0ULL;
            absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
            enuma_dfps_init(&st, en != 0u, now_ns);
            __atomic_store_n(&enuma_dfps_diag[7], st.enabled ? 1u : 0u, __ATOMIC_RELAXED);
            ensure_dsi_init();
            i1d = IOMemoryDescriptor::withPhysicalAddress(kIntf1Phys, kIntfSize, kIODirectionInOut);
            i2d = IOMemoryDescriptor::withPhysicalAddress(kIntf2Phys, kIntfSize, kIODirectionInOut);
            i1m = i1d ? i1d->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
            i2m = i2d ? i2d->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
            if (!i1m || !i2m || !g_dsi0.base || !g_dsi1.base) {
                hw_ok = false;
            } else {
                i1 = reinterpret_cast<volatile uint8_t *>(i1m->getVirtualAddress());
                i2 = reinterpret_cast<volatile uint8_t *>(i2m->getVirtualAddress());
                const uint32_t raw_p1 = rd(i1, kIntfVsyncPer);
                const uint32_t raw_h1 = rd(i1, kIntfHsyncCtl);
                const uint32_t raw_d1 = g_dsi0.rd(kDsiVidTotal);
                const bool ok1 = enuma_dfps_compute_60hz(raw_p1, raw_h1, raw_d1, &t1);
                const bool ok2 = enuma_dfps_compute_60hz(rd(i2, kIntfVsyncPer), rd(i2, kIntfHsyncCtl),
                                                         g_dsi1.rd(kDsiVidTotal), &t2);
                hw_ok = ok1 && ok2;
                if (hw_ok) {
                    __atomic_store_n(&enuma_dfps_diag[4], t1.vtotal_120, __ATOMIC_RELAXED);
                    __atomic_store_n(&enuma_dfps_diag[5], t1.vtotal_60, __ATOMIC_RELAXED);
                } else {
                    __atomic_store_n(&enuma_dfps_diag[4], raw_p1, __ATOMIC_RELAXED);
                    __atomic_store_n(&enuma_dfps_diag[5], raw_h1, __ATOMIC_RELAXED);
                    __atomic_store_n(&enuma_dfps_diag[6], raw_d1, __ATOMIC_RELAXED);
                }
            }
            __atomic_store_n(&init_state, 2u, __ATOMIC_RELEASE);
            return;
        }
        while (__atomic_load_n(&init_state, __ATOMIC_ACQUIRE) != 2u) {
            IODelay(10u);
        }
    }
};

DfpsHw g_dfps;

int dfps_apply_hz_locked(uint32_t target_hz) {
    if (!g_dfps.hw_ok) {
        return -19;
    }
    if (!enuma_dfps_can_apply(&g_dfps.st, target_hz)) {
        return g_dfps.st.faulted ? -5 : -19;
    }
    if (g_dfps.st.cur_hz == target_hz) {
        return 0;
    }
    const uint32_t p1 = (target_hz == ENUMA_DFPS_HZ_LOW) ? g_dfps.t1.intf_vsync_period_60 : g_dfps.t1.intf_vsync_period_120;
    const uint32_t p2 = (target_hz == ENUMA_DFPS_HZ_LOW) ? g_dfps.t2.intf_vsync_period_60 : g_dfps.t2.intf_vsync_period_120;
    const uint32_t d1 = (target_hz == ENUMA_DFPS_HZ_LOW) ? g_dfps.t1.dsi_vid_total_60 : g_dfps.t1.dsi_vid_total_120;
    const uint32_t d2 = (target_hz == ENUMA_DFPS_HZ_LOW) ? g_dfps.t2.dsi_vid_total_60 : g_dfps.t2.dsi_vid_total_120;

    /* Dual-DSI VFP porch update (no PLL reload): write INTF + DSI video total atomically. */
    DfpsHw::wr(g_dfps.i1, kIntfVsyncPer, p1);
    DfpsHw::wr(g_dfps.i2, kIntfVsyncPer, p2);
    g_dsi0.wr(kDsiVidTotal, d1);
    g_dsi1.wr(kDsiVidTotal, d2);

    const bool ok = (DfpsHw::rd(g_dfps.i1, kIntfVsyncPer) == p1) &&
                    (DfpsHw::rd(g_dfps.i2, kIntfVsyncPer) == p2) &&
                    (g_dsi0.rd(kDsiVidTotal) == d1) &&
                    (g_dsi1.rd(kDsiVidTotal) == d2);
    if (!ok) {
        /* Fail-closed rollback to 120 Hz. */
        DfpsHw::wr(g_dfps.i1, kIntfVsyncPer, g_dfps.t1.intf_vsync_period_120);
        DfpsHw::wr(g_dfps.i2, kIntfVsyncPer, g_dfps.t2.intf_vsync_period_120);
        g_dsi0.wr(kDsiVidTotal, g_dfps.t1.dsi_vid_total_120);
        g_dsi1.wr(kDsiVidTotal, g_dfps.t2.dsi_vid_total_120);
    }
    enuma_dfps_note_switch(&g_dfps.st, target_hz, ok);
    __atomic_store_n(&enuma_dfps_diag[0], g_dfps.st.cur_hz, __ATOMIC_RELAXED);
    __atomic_store_n(&enuma_dfps_diag[2], static_cast<uint32_t>(g_dfps.st.switches_to_60), __ATOMIC_RELAXED);
    __atomic_store_n(&enuma_dfps_diag[3], static_cast<uint32_t>(g_dfps.st.switches_to_120), __ATOMIC_RELAXED);
    __atomic_store_n(&enuma_dfps_diag[6], static_cast<uint32_t>(g_dfps.st.rollbacks), __ATOMIC_RELAXED);
    return ok ? 0 : -5;
}
} // namespace

extern "C" int enuma_dfps_apply_hz(uint32_t target_hz) {
    g_dfps.ensure_init();
    if (!g_dfps.lock) return -12;
    if (target_hz != ENUMA_DFPS_HZ_LOW && target_hz != ENUMA_DFPS_HZ_HIGH) return -22;
    IOLockLock(g_dfps.lock);
    const int rc = dfps_apply_hz_locked(target_hz);
    IOLockUnlock(g_dfps.lock);
    return rc;
}

extern "C" int enuma_dfps_auto_tick(uint64_t now_ns,
                                    bool screen_on,
                                    bool touch_active,
                                    bool frame_active,
                                    bool video_playing) {
    g_dfps.ensure_init();
    if (!g_dfps.lock) return -12;
    IOLockLock(g_dfps.lock);
    if (!g_dfps.hw_ok || !g_dfps.st.enabled) {
        IOLockUnlock(g_dfps.lock);
        return 0;
    }
    const uint32_t target_hz = enuma_dfps_eval_target_hz(
        &g_dfps.st, now_ns, screen_on, touch_active, frame_active, video_playing);
    if (target_hz == g_dfps.st.cur_hz) {
        IOLockUnlock(g_dfps.lock);
        return 0;
    }
    const int rc = dfps_apply_hz_locked(target_hz);
    IOLockUnlock(g_dfps.lock);
    return rc;
}

extern "C" uint32_t enuma_dfps_get_hz(void) {
    return __atomic_load_n(&enuma_dfps_diag[0], __ATOMIC_RELAXED);
}

extern "C" void enuma_dfps_get_diag(uint32_t out[8]) {
    if (!out) return;
    g_dfps.ensure_init();
    for (int i = 0; i < 8; ++i) {
        out[i] = __atomic_load_n(&enuma_dfps_diag[i], __ATOMIC_RELAXED);
    }
}
