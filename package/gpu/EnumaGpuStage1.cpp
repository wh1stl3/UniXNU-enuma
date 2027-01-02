// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno A650 GPU Stage 1 bring-up for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC):
// cmd-db parse, SMMU-500 S2CR pre-clear, CX/AHB/SMMU/GMU clocks, GMU regions,
// A650GmuColdStart, and A650GmuPowerGx.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "A650Gmu.h"
#include "A650GmuPower.h"
#include "A650GmuRegions.h"
#include "AdrenoFirmware.h"
#include "AdrenoHfi.h"
#include "AdrenoHfiStartup.h"
#include "AdrenoHfiVotes.h"
#include "AdrenoPM4.h"
#include "ArmSmmu4K.h"
#include "ArmSmmu4KContext.h"
#include "ArmSmmu4KMmio.h"
#include "ArmSmmu4KProgram.h"
#include "ArmSmmu4KStreams.h"
#include "EnumaA650HwInit.h"
#include "EnumaA650Zap.h"
#include "EnumaFreqOptPolicy.h"
#include "EnumaGpuHurryPolicy.h"
}
#include "a650_fw_blobs.h"
#include "NativeAdrenoABI.h"
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoIrq.h"
#include "NativeAdrenoRing.h"
#include "NativeAdrenoSubmit.h"
#include "NativeAdrenoTimer.h"
#include "NativeAdrenoVm.h"

extern "C" volatile uint32_t enuma_gpu_diag[6] = {0u, 0u, 0u, 0u, 0u, 0u};
extern "C" volatile uint32_t enuma_gpu_diag2[6] = {0u, 0u, 0u, 0u, 0u, 0u};
extern "C" volatile uint32_t enuma_gpu_diag3[6] = {0u, 0u, 0u, 0u, 0u, 0u};
extern "C" volatile uint32_t enuma_gpu_ifpc_diag[4] = {0u, 0u, 0u, 0u}; /* [0]=en, [1]=ctrl_rb, [2]=pwr_st, [3]=fence_timeouts */
extern "C" volatile uint32_t enuma_llcc_diag[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
extern "C" volatile uint32_t enuma_gpu_smmu_fault[4] = {0u, 0u, 0u, 0u};
extern "C" volatile uint8_t *enuma_gpu_mmio_base = nullptr;
extern "C" size_t enuma_gpu_mmio_bytes = 0u;

extern "C" IOReturn native_adreno_publish(
    NativeAdrenoVm *vm, NativeAdrenoSubmit *submit, NativeAdrenoRing *ring,
    const NativeAdrenoRingClock *clock, const NativeAdrenoTimer *timer,
    const NativeAdrenoAbiDeviceInfo *info, uint32_t input_bits, uint32_t output_bits);
extern "C" uint32_t enuma_gpu_accelerator_publish(void);
extern "C" struct NativeAdrenoMetalDiag {
    uint32_t opens, busy, bad, closes, reports, property_reads, foreign_opens, foreign_type;
    uint32_t name_reads, calls, last_selector, last_status, ext_entries, ext_selector, ext_status;
    uint32_t ext_in, ext_out, tunnel_calls, probes, sel_bits[8], mb_maps, mb_calls;
    uint32_t marks_total, marks[16], chk_macf, chk_res, chk_type, type_pass_lo, type_pass_hi;
    uint32_t attach_status, inflight, inflight_since_calls, forced_unmaps;
} native_adreno_metal_diag;
extern "C" volatile uint32_t native_adreno_mount_fail[4];
extern "C" volatile uint32_t native_adreno_cp_aperture[4];
extern "C" volatile uint32_t native_adreno_wc_enabled;
extern "C" volatile uint32_t native_adreno_io_coherent;
extern "C" volatile uint32_t native_adreno_owned_coherent __attribute__((weak_import));
extern "C" volatile uint32_t *enuma_adreno_ring0_fence_ptr __attribute__((weak_import));
extern "C" volatile uint32_t enuma_adreno_ring0_submitted __attribute__((weak_import));
extern "C" volatile uint64_t enuma_active_frame_ns __attribute__((weak_import));
extern "C" volatile uint32_t enuma_venus_media_diag[14] __attribute__((weak_import));
extern "C" void native_adreno_gpu_interrupt(uint32_t status) __attribute__((weak_import));
// Weak fallbacks for optional upstream sheng-* hooks referenced by Adreno740@5c79c4f / GopFramebuffer@85d0873
// under static kernel link (strong board implementations override automatically if present).
extern "C" volatile uint64_t enuma_gpu_disp_wait_ns = 0ULL;
extern "C" void enuma_gpu_dcvs_kick(void);
extern "C" void enuma_gpu_busy_note_submit(void);
/* #77: Software GPU active-time accounting (immune to GMU 0x5044/0x5045 GX-on saturation under IFPC=0). */
static volatile uint64_t g_gpu_busy_start_ns = 0ULL;
static volatile uint64_t g_gpu_busy_accum_ns = 0ULL;

static inline uint64_t gpu_uptime_ns(void)
{
    uint64_t ticks = 0ULL, ns = 0ULL;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    return ns;
}

extern "C" void enuma_gpu_busy_note_submit(void)
{
    const uint64_t now = gpu_uptime_ns();
    uint64_t expected = 0ULL;
    (void)__atomic_compare_exchange_n(&g_gpu_busy_start_ns, &expected, now,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

static void enuma_gpu_busy_note_fence_irq(void)
{
    const volatile uint32_t *fp = (&enuma_adreno_ring0_fence_ptr)
        ? __atomic_load_n(&enuma_adreno_ring0_fence_ptr, __ATOMIC_ACQUIRE) : nullptr;
    const uint32_t ring_sub = (&enuma_adreno_ring0_submitted)
        ? __atomic_load_n(&enuma_adreno_ring0_submitted, __ATOMIC_ACQUIRE) : 0u;
    const bool still_inflight = (fp != nullptr) &&
                                (ring_sub != __atomic_load_n(fp + 1, __ATOMIC_ACQUIRE));
    if (still_inflight) return;
    const uint64_t start = __atomic_exchange_n(&g_gpu_busy_start_ns, 0ULL, __ATOMIC_ACQ_REL);
    if (start != 0ULL) {
        const uint64_t now = gpu_uptime_ns();
        if (now > start) {
            __atomic_fetch_add(&g_gpu_busy_accum_ns, now - start, __ATOMIC_RELEASE);
        }
    }
}

static uint32_t enuma_gpu_busy_sample_permille(uint64_t cur_ns, uint64_t delta_ns, bool ring_inflight)
{
    uint64_t active_ns = __atomic_exchange_n(&g_gpu_busy_accum_ns, 0ULL, __ATOMIC_ACQ_REL);
    if (ring_inflight) {
        uint64_t start = __atomic_load_n(&g_gpu_busy_start_ns, __ATOMIC_ACQUIRE);
        if (start != 0ULL && cur_ns > start) {
            if (__atomic_compare_exchange_n(&g_gpu_busy_start_ns, &start, cur_ns,
                                            false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                active_ns += (cur_ns - start);
            }
        }
    } else {
        const uint64_t start = __atomic_exchange_n(&g_gpu_busy_start_ns, 0ULL, __ATOMIC_ACQ_REL);
        if (start != 0ULL && cur_ns > start) {
            active_ns += (cur_ns - start);
        }
    }
    if (delta_ns == 0ULL) return 0u;
    uint64_t pm = (active_ns * 1000ULL) / delta_ns;
    if (pm > 1000ULL) pm = 1000ULL;
    return static_cast<uint32_t>(pm);
}
extern "C" __attribute__((weak)) void enuma_gpu_run_pending_purge(void) {}
extern "C" __attribute__((weak)) void sheng_sched_note_gpu_client_thread(void) {}
extern "C" void sheng_gpu_note_display_wait(void) {
    uint64_t ticks = 0ULL, ns = 0ULL;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    __atomic_store_n(&enuma_gpu_disp_wait_ns, ns + 250ULL * 1000000ULL, __ATOMIC_RELEASE);
    enuma_gpu_dcvs_kick();
}
extern "C" __attribute__((weak)) void sheng_display_standby_notify(bool) {}
extern "C" __attribute__((weak)) void sheng_display_standby_wait_awake(void) {}
extern "C" volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
// Strong board implementation overriding ArmCpu@d606344 weak stub so PSCI idle
// will not power down cores while GPU renders are actively inflight.
extern "C" bool sheng_sched_has_active_gpu_render(void) {
    if (__atomic_load_n(&native_adreno_metal_diag.inflight, __ATOMIC_RELAXED) > 0u)
        return true;
    const volatile uint32_t *fp = (&enuma_adreno_ring0_fence_ptr)
        ? __atomic_load_n(&enuma_adreno_ring0_fence_ptr, __ATOMIC_ACQUIRE) : nullptr;
    const uint32_t ring_sub = (&enuma_adreno_ring0_submitted)
        ? __atomic_load_n(&enuma_adreno_ring0_submitted, __ATOMIC_ACQUIRE) : 0u;
    return (fp != nullptr) && (ring_sub != __atomic_load_n(fp + 1, __ATOMIC_ACQUIRE));
}
extern "C" volatile uint32_t enuma_gpu_coherent_diag = 0u;
extern "C" volatile uint32_t native_gpu_dcvs[15];
extern "C" volatile uint64_t enuma_last_touch_ns;
extern "C" volatile uint64_t enuma_last_scroll_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_drag_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_launch_boost_until_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_frame_miss_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_wi_overrun_until_ns __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_thermal_gpu_cap __attribute__((weak_import));
extern "C" volatile uint32_t enuma_thermal_allow_boost __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bcl_gpu_cap __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bcl_allow_boost __attribute__((weak_import));
extern "C" boolean_t ml_get_interrupts_enabled(void);
extern "C" boolean_t ml_at_interrupt_context(void);
extern "C" int get_preemption_level(void);
extern "C" IOReturn armcpu_spi_attach(
    uint32_t intid, bool edge, void (*handler)(void *), void *context,
    uint32_t *readback, uint64_t *router);

#define A650_GPU_BASE_PDC          0x0b290000ULL
#define A650_SMMU_S2CR_IDLE_BAD    0x000203ffu
#define A650_SMMU_S2CR_IDLE_CLEAN  0x00020000u

// A650 CP / RBBM dword register offsets (verified against a6xx.xml / NativeAdrenoA740HwInit.h).
#define A650_RBBM_INT_0_MASK       0x00038u
#define A650_CP_RB_BASE            0x00800u
#define A650_CP_RB_CNTL            0x00802u
#define A650_CP_RB_RPTR_ADDR       0x00804u
#define A650_CP_RB_RPTR            0x00806u
#define A650_CP_RB_WPTR            0x00807u
#define A650_CP_SQE_CNTL           0x00808u
#define A650_CP_SQE_INSTR_BASE     0x00830u

// A6xx PM4 opcodes and events (verified against adreno_pm4.xml / NativeAdrenoRing.cpp / NativeAdrenoCpInit.cpp).
#define A650_PM4_MEM_WRITE         0x3du
#define A650_PM4_EVENT_WRITE       0x46u
#define A650_PM4_ME_INIT           0x48u
#define A650_EVT_CACHE_FLUSH_TS    0x04u
#define A650_EVT_CCU_INV_DEPTH     0x18u
#define A650_EVT_CCU_INV_COLOR     0x19u
#define A650_EVT_CACHE_INVALIDATE  0x31u

namespace {

volatile bool g_gpu_irq_attached = false;
volatile uint32_t g_gpu_irq_count = 0u;
uint32_t g_gpu_idle_timeout_us = 500u;
volatile uint32_t g_gpu_irq_seen = 0u;
volatile uint32_t g_gpu_irq_last = 0u;
volatile uint32_t g_gpu_irq_repeat = 0u;
volatile uint32_t g_gpu_irq_masked = 0u;
volatile uint32_t g_gpu_dcvs_event = 0u;
volatile uint32_t g_gpu_dcvs_sleeping = 0u;
volatile uint32_t g_gpu_dcvs_kick_seq = 0u;

struct MmioWindow {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint8_t *base = nullptr;
    size_t bytes = 0;

    bool init(uint64_t phys, size_t size) {
        desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(phys), size, kIODirectionInOut);
        if (!desc) return false;
        map = desc->createMappingInTask(
            kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        if (!map) {
            desc->release();
            desc = nullptr;
            return false;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        bytes = size;
        return base != nullptr;
    }

    void release() {
        if (map) {
            map->release();
            map = nullptr;
        }
        if (desc) {
            desc->release();
            desc = nullptr;
        }
        base = nullptr;
        bytes = 0;
    }

    int read32(size_t offset, uint32_t *out) const {
        if (!base || !out || (offset & 3u) != 0 || offset + 4u > bytes)
            return -1;
        *out = *reinterpret_cast<const volatile uint32_t *>(base + offset);
        return 0;
    }

    int write32(size_t offset, uint32_t val) const {
        if (!base || (offset & 3u) != 0 || offset + 4u > bytes)
            return -1;
        *reinterpret_cast<volatile uint32_t *>(base + offset) = val;
        __asm__ volatile("dsb sy" ::: "memory");
        return 0;
    }
};

struct GpuStage1Context {
    MmioWindow win[A650GpuWindows];
    MmioWindow pdc;
};

int gpu_io_read32(void *cookie, unsigned window, size_t byte_offset, uint32_t *out) {
    auto *ctx = static_cast<GpuStage1Context *>(cookie);
    if (!ctx || window >= A650GpuWindows) return -1;
    return ctx->win[window].read32(byte_offset, out);
}

int gpu_io_write32(void *cookie, unsigned window, size_t byte_offset, uint32_t value) {
    auto *ctx = static_cast<GpuStage1Context *>(cookie);
    if (!ctx || window >= A650GpuWindows) return -1;
    return ctx->win[window].write32(byte_offset, value);
}

int gpu_io_barrier(void *) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

extern "C" void nanoseconds_to_absolutetime(uint64_t nanoseconds, uint64_t *result);

static void spin_us(unsigned us) {
    static uint64_t ticks_per_us = 0;
    if (!ticks_per_us) {
        uint64_t one_us = 0;
        nanoseconds_to_absolutetime(1000ULL, &one_us);
        ticks_per_us = one_us ? one_us : 1ULL;
    }
    const uint64_t deadline = mach_absolute_time() + static_cast<uint64_t>(us) * ticks_per_us;
    while (mach_absolute_time() < deadline) __asm__ volatile("yield" ::: "memory");
}

void gpu_io_delay_us(void *, unsigned us) {
    spin_us(us);
}

const MmioWindow *gmu_window(const GpuStage1Context *ctx, unsigned window) {
    if (!ctx) return nullptr;
    switch (window) {
        case A650GmuCore: return &ctx->win[A650GpuWinGmu];
        case A650GmuRscc: return &ctx->win[A650GpuWinRscc];
        case A650GmuPdc:  return &ctx->pdc;
        default:          return nullptr;
    }
}

int gmu_io_read32(void *cookie, unsigned window, size_t byte_offset, uint32_t *out) {
    const MmioWindow *w = gmu_window(static_cast<GpuStage1Context *>(cookie), window);
    return w ? w->read32(byte_offset, out) : -1;
}

int gmu_io_write32(void *cookie, unsigned window, size_t byte_offset, uint32_t value) {
    const MmioWindow *w = gmu_window(static_cast<GpuStage1Context *>(cookie), window);
    return w ? w->write32(byte_offset, value) : -1;
}

int gmu_now_us(void *, uint64_t *out_us) {
    if (!out_us) return -1;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    *out_us = ns / 1000ULL;
    return 0;
}

// GMU memory the CPU fills (icache/dummy/log/hfi). The mappings are non-cacheable, so this only clears any
// stale dirty line another alias left behind; it runs on every barrier of the cold start.
struct FlushRange { uintptr_t base; size_t bytes; };
FlushRange g_gmu_flush[4];
unsigned g_gmu_flush_count = 0;
unsigned g_gmu_flush_budget = 0;

int gmu_wait_us(void *, unsigned us) {
    IODelay(us);
    return 0;
}

int gmu_runtime_wait_us(void *, unsigned us) {
    if (us >= 1000u && ml_get_interrupts_enabled() &&
        !ml_at_interrupt_context() && get_preemption_level() == 0) {
        IOSleep(us / 1000u);
    } else {
        spin_us(us);
    }
    return 0;
}

int gmu_io_barrier(void *) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int gmu_runtime_read32(void *cookie, unsigned window, size_t byte_offset, uint32_t *out) {
    auto *w = static_cast<MmioWindow *>(cookie);
    if (!w || window != A650GmuCore) return -1;
    return w->read32(byte_offset, out);
}

int gmu_runtime_write32(void *cookie, unsigned window, size_t byte_offset, uint32_t value) {
    auto *w = static_cast<MmioWindow *>(cookie);
    if (!w || window != A650GmuCore) return -1;
    return w->write32(byte_offset, value);
}

int gmu_runtime_barrier(void *) {
    for (unsigned r = 0u; r < g_gmu_flush_count; ++r) {
        for (size_t off = 0; off < g_gmu_flush[r].bytes; off += 64u)
            __asm__ volatile("dc civac, %0" :: "r"(g_gmu_flush[r].base + off) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

struct DmaBuffer {
    IOBufferMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    A650GmuMemory mem = {nullptr, 0, 0};

    bool alloc(size_t bytes) {
        desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
            bytes, 0x00000000FFFFF000ULL);
        if (!desc) return false;
        if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
            desc->release();
            desc = nullptr;
            return false;
        }
        IOPhysicalAddress pa = desc->getPhysicalAddress();
        void *cached = desc->getBytesNoCopy();
        if (!pa || !cached) {
            desc->complete(kIODirectionInOut);
            desc->release();
            desc = nullptr;
            return false;
        }
        // Peer alignment (j716f/gts7xlwifi/pdx203): zero & dc civac the cached VA once,
        // then map as Normal-NC (WriteCombineCache) matching GMU SMMU MAIR0[0]=0x44.
        memset(cached, 0, bytes);
        uintptr_t p = reinterpret_cast<uintptr_t>(cached);
        for (size_t off = 0; off < bytes; off += 64u) {
            __asm__ volatile("dc civac, %0" :: "r"(p + off) : "memory");
        }
        __asm__ volatile("dsb sy" ::: "memory");
        IODeviceMemory *devMem = IODeviceMemory::withRange(pa, bytes);
        map = devMem ? devMem->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
        if (devMem) devMem->release();
        if (!map) {
            desc->complete(kIODirectionInOut);
            desc->release();
            desc = nullptr;
            return false;
        }
        void *va = reinterpret_cast<void *>(map->getVirtualAddress());
        mem.cpu = reinterpret_cast<volatile uint32_t *>(va);
        mem.bytes = bytes;
        mem.iova = static_cast<uint64_t>(pa);
        return true;
    }

    void release() {
        if (map) {
            map->release();
            map = nullptr;
        }
        if (desc) {
            desc->complete(kIODirectionInOut);
            desc->release();
            desc = nullptr;
        }
        mem = {nullptr, 0, 0};
    }
};

static uint32_t g_ddr_mc0_addr = 0u;
static uint32_t g_ddr_sh0_addr = 0u;
static uint32_t g_ddr_acv_addr = 0u;
static IOLock *g_ddr_bw_lock = nullptr;
static volatile uint32_t g_ddr_vote_evt = 0u;
static volatile uint32_t g_ddr_vote_pending = 0u;
static volatile uint32_t g_ddr_vote_worker_started = 0u;
static thread_t g_ddr_vote_thread = THREAD_NULL;
static struct enuma_ddr_async_state g_ddr_async = {0u, 0u, 0u, 0ULL, 0u, 0u, 0u, 0u, 0u, 0ULL};
static int g_ddr_async_enabled = -1;
extern "C" {
volatile uint32_t enuma_ddr_boost_votes = 0u;
volatile uint32_t enuma_ddr_boost_active = 0u;
}

static bool enuma_ddr_is_async_enabled(void) {
    int en = __atomic_load_n(&g_ddr_async_enabled, __ATOMIC_RELAXED);
    if (en < 0) {
        uint32_t v = 1u;
        (void)PE_parse_boot_argn("enuma-ddr-async", &v, sizeof(v));
        en = (v != 0u) ? 1 : 0;
        __atomic_store_n(&g_ddr_async_enabled, en, __ATOMIC_RELAXED);
    }
    return en != 0 && __atomic_load_n(&g_ddr_vote_worker_started, __ATOMIC_ACQUIRE) != 0u;
}

static bool enuma_rpmh_send_ddr_vote(uint32_t mc0, uint32_t sh0, uint32_t acv, uint32_t tier,
                                     unsigned *out_id, unsigned *out_polls, uint32_t status[3]) {
    /* Serialized under g_ddr_bw_lock: map APPS_RSC once persistently to avoid hot-path
     * IOMemoryDescriptor alloc/map/unmap + TLB shootdowns on every DDR tier change. */
    static MmioWindow s_ddr_rsc = {};
    if (!s_ddr_rsc.base && !s_ddr_rsc.init(0x18220000ULL, 0x10000u)) {
        return false;
    }
    MmioWindow &rsc = s_ddr_rsc;
    auto r = [&](uint32_t off) -> uint32_t {
        uint32_t v = 0u;
        (void)rsc.read32(off, &v);
        return v;
    };
    auto w = [&](uint32_t off, uint32_t v) {
        (void)rsc.write32(off, v);
    };
    const uint32_t cfg = r(0x0cu);  // DRV_PRNT_CHLD_CONFIG
    const uint32_t tcs_count = (cfg >> 12) & 0x3fu;
    const uint32_t per_tcs = (cfg >> 27) & 0x1fu;
    constexpr uint32_t kTcsBase = 0xd00u;
    constexpr uint32_t kTcsStride = 672u;
    constexpr uint32_t kCmdStride = 20u;
    auto tcs = [&](unsigned id, uint32_t reg) -> uint32_t {
        return kTcsBase + kTcsStride * id + reg;
    };
    unsigned id = 0u;
    for (; id < 2u; ++id) {
        if (r(tcs(id, 0x18u)) != 0u) break;  // RSC_DRV_STATUS nonzero: idle
    }
    if (id == 2u || tcs_count < 2u || per_tcs < 3u) {
        return false;
    }
    uint32_t top = 0u, acv_val = 0u;
    enuma_ddr_bcm_encode_votes(tier, &top, &acv_val);
    const uint32_t addrs[3] = {mc0, sh0, acv};
    const uint32_t datas[3] = {top, top, acv_val};

    w(tcs(id, 0x1cu), 0u);  // RSC_DRV_CMD_ENABLE
    w(kTcsBase + 0x00u, r(kTcsBase + 0x00u) | (1u << id));  // RSC_DRV_IRQ_ENABLE
    for (unsigned c = 0u; c < 3u; ++c) {
        w(tcs(id, 0x30u) + kCmdStride * c, 8u | (1u << 16) | (1u << 8));  // MSGID: len 8, write, resp
        w(tcs(id, 0x34u) + kCmdStride * c, addrs[c]);
        w(tcs(id, 0x38u) + kCmdStride * c, datas[c]);
    }
    w(tcs(id, 0x1cu), 7u);
    uint32_t control = r(tcs(id, 0x14u));  // RSC_DRV_CONTROL: AMC trigger off, AMC off, AMC on, trigger
    control &= ~(1u << 24);
    w(tcs(id, 0x14u), control);
    control &= ~(1u << 16);
    w(tcs(id, 0x14u), control);
    w(tcs(id, 0x14u), 1u << 16);
    w(tcs(id, 0x14u), (1u << 16) | (1u << 24));

    unsigned polls = 0u;
    for (; polls < 10000u && !(r(kTcsBase + 0x04u) & (1u << id)); ++polls) {  // RSC_DRV_IRQ_STATUS
        spin_us(1u);
    }
    for (unsigned c = 0u; c < 3u; ++c) {
        status[c] = r(tcs(id, 0x3cu) + kCmdStride * c);
    }
    w(kTcsBase + 0x08u, 1u << id);  // RSC_DRV_IRQ_CLEAR
    w(tcs(id, 0x1cu), 0u);
    w(kTcsBase + 0x00u, r(kTcsBase + 0x00u) & ~(1u << id));
    if (out_id) *out_id = id;
    if (out_polls) *out_polls = polls;
    return polls < 10000u;
}

static void enuma_ddr_vote_worker(void *, wait_result_t) {
    for (;;) {
        const uint32_t mc0 = __atomic_load_n(&g_ddr_mc0_addr, __ATOMIC_ACQUIRE);
        const uint32_t sh0 = __atomic_load_n(&g_ddr_sh0_addr, __ATOMIC_ACQUIRE);
        const uint32_t acv = __atomic_load_n(&g_ddr_acv_addr, __ATOMIC_ACQUIRE);
        if (!mc0 || !sh0 || !acv || !g_ddr_bw_lock) {
            assert_wait_timeout(
                reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_ddr_vote_evt)),
                THREAD_UNINT, 100u, NSEC_PER_MSEC);
            thread_block(THREAD_CONTINUE_NULL);
            continue;
        }
        uint32_t send_tier = 0u;
        uint64_t wait_ns = 0ULL;
        const uint64_t now_ns = gpu_uptime_ns();
        IOLockLock(g_ddr_bw_lock);
        const bool have_work = enuma_ddr_async_next_tier(&g_ddr_async, now_ns, &send_tier, &wait_ns);
        IOLockUnlock(g_ddr_bw_lock);
        if (have_work) {
            /* Wave 13 P1-6: Never hold g_ddr_bw_lock across up to 10 ms RPMh MMIO polling! */
            unsigned id = 0u, polls = 0u;
            uint32_t status[3] = {0u, 0u, 0u};
            const bool ok = enuma_rpmh_send_ddr_vote(mc0, sh0, acv, send_tier, &id, &polls, status);
            const uint64_t done_ns = gpu_uptime_ns();
            IOLockLock(g_ddr_bw_lock);
            enuma_ddr_async_complete_at(&g_ddr_async, send_tier, ok, done_ns);
            if (ok) {
                __atomic_store_n(&enuma_ddr_boost_active, send_tier, __ATOMIC_RELEASE);
                __atomic_add_fetch(&enuma_ddr_boost_votes, 1u, __ATOMIC_RELAXED);
            }
            IOLockUnlock(g_ddr_bw_lock);
            continue;
        }

        const uint32_t seen = __atomic_exchange_n(&g_ddr_vote_pending, 0u, __ATOMIC_SEQ_CST);
        if (seen != 0u) continue;
        if (wait_ns > 0ULL) {
            uint32_t wait_us = static_cast<uint32_t>((wait_ns + 999ULL) / 1000ULL);
            if (wait_us < 1000u) wait_us = 1000u;
            if (wait_us > 100000u) wait_us = 100000u;
            assert_wait_timeout(
                reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_ddr_vote_evt)),
                THREAD_UNINT, wait_us, NSEC_PER_USEC);
        } else {
            assert_wait(
                reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_ddr_vote_evt)),
                THREAD_UNINT);
        }
        if (__atomic_load_n(&g_ddr_vote_pending, __ATOMIC_SEQ_CST) != 0u) {
            clear_wait(current_thread(), THREAD_AWAKENED);
        } else {
            thread_block(THREAD_CONTINUE_NULL);
        }
    }
}

extern "C" int enuma_ddr_bw_set_level(uint32_t high) {
    const uint32_t mc0 = __atomic_load_n(&g_ddr_mc0_addr, __ATOMIC_ACQUIRE);
    const uint32_t sh0 = __atomic_load_n(&g_ddr_sh0_addr, __ATOMIC_ACQUIRE);
    const uint32_t acv = __atomic_load_n(&g_ddr_acv_addr, __ATOMIC_ACQUIRE);
    if (!mc0 || !sh0 || !acv || !g_ddr_bw_lock) return -19;
    static int dcvs_enabled = -1;
    int en = __atomic_load_n(&dcvs_enabled, __ATOMIC_RELAXED);
    if (en < 0) {
        uint32_t v = 1u;
        (void)PE_parse_boot_argn("enuma-ddr-dcvs", &v, sizeof(v));
        en = (v != 0u) ? 1 : 0;
        __atomic_store_n(&dcvs_enabled, en, __ATOMIC_RELAXED);
    }
    if (!en) return 0;
    const uint32_t want = (high >= ENUMA_DDR_TIER_HIGH) ? ENUMA_DDR_TIER_HIGH :
                          (high == ENUMA_DDR_TIER_MID ? ENUMA_DDR_TIER_MID : ENUMA_DDR_TIER_IDLE);
    if (enuma_ddr_is_async_enabled()) {
        if (__atomic_load_n(&g_ddr_async.requested, __ATOMIC_RELAXED) == want &&
            __atomic_load_n(&enuma_ddr_boost_active, __ATOMIC_ACQUIRE) == want) {
            return 0;
        }
        IOLockLock(g_ddr_bw_lock);
        const bool wake = enuma_ddr_async_request(&g_ddr_async, want, gpu_uptime_ns());
        IOLockUnlock(g_ddr_bw_lock);
        if (wake) {
            __atomic_store_n(&g_ddr_vote_pending, 1u, __ATOMIC_SEQ_CST);
            thread_wakeup_one(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_ddr_vote_evt)));
        }
        return 0;
    }
    if (__atomic_load_n(&enuma_ddr_boost_active, __ATOMIC_ACQUIRE) == want) return 0;
    IOLockLock(g_ddr_bw_lock);
    int rc = 0;
    if (__atomic_load_n(&enuma_ddr_boost_active, __ATOMIC_RELAXED) != want) {
        unsigned id = 0u, polls = 0u;
        uint32_t status[3] = {0u, 0u, 0u};
        if (enuma_rpmh_send_ddr_vote(mc0, sh0, acv,
                                     want, &id, &polls, status)) {
            __atomic_store_n(&enuma_ddr_boost_active, want, __ATOMIC_RELEASE);
            __atomic_add_fetch(&enuma_ddr_boost_votes, 1u, __ATOMIC_RELAXED);
        } else {
            rc = -60;
        }
    }
    IOLockUnlock(g_ddr_bw_lock);
    return rc;
}

static void enuma_rpmh_vote_ddr(uint32_t mc0, uint32_t sh0, uint32_t acv) {
    unsigned vote = 1u;
    PE_parse_boot_argn("enuma-ddr-vote", &vote, sizeof(vote));
    if (!vote) return;
    if (!mc0 || !sh0 || !acv) {
        printf("enuma gpu: ddr vote skipped (missing bcm mc0=%x sh0=%x acv=%x)\n", mc0, sh0, acv);
        return;
    }
    if (!g_ddr_bw_lock) g_ddr_bw_lock = IOLockAlloc();
    if (!g_ddr_bw_lock) return;
    IOLockLock(g_ddr_bw_lock);
    unsigned id = 0u, polls = 0u;
    uint32_t status[3] = {0u, 0u, 0u};
    const bool ok = enuma_rpmh_send_ddr_vote(mc0, sh0, acv, ENUMA_DDR_TIER_MID, &id, &polls, status);
    if (ok) {
        __atomic_store_n(&enuma_ddr_boost_active, ENUMA_DDR_TIER_MID, __ATOMIC_RELEASE);
        __atomic_add_fetch(&enuma_ddr_boost_votes, 1u, __ATOMIC_RELAXED);
        g_ddr_async.requested = ENUMA_DDR_TIER_MID;
        g_ddr_async.acked = ENUMA_DDR_TIER_MID;
        g_ddr_async.inflight = 0u;
        g_ddr_async.down_since_ns = 0ULL;
        g_ddr_async.votes = 1u;
        __atomic_store_n(&g_ddr_mc0_addr, mc0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ddr_sh0_addr, sh0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ddr_acv_addr, acv, __ATOMIC_RELEASE);
        if (__atomic_load_n(&g_ddr_vote_worker_started, __ATOMIC_RELAXED) == 0u) {
            thread_t th = THREAD_NULL;
            if (kernel_thread_start(enuma_ddr_vote_worker, nullptr, &th) == KERN_SUCCESS && th) {
                g_ddr_vote_thread = th;
                __atomic_store_n(&g_ddr_vote_worker_started, 1u, __ATOMIC_RELEASE);
                thread_deallocate(th);
            }
        }
        printf("enuma gpu: ddr vote tcs=%u polls=%u st=%x/%x/%x async=%u\n",
               id, polls, status[0], status[1], status[2],
               __atomic_load_n(&g_ddr_vote_worker_started, __ATOMIC_RELAXED));
    } else {
        printf("enuma gpu: ddr vote failed polls=%u\n", polls);
    }
    IOLockUnlock(g_ddr_bw_lock);
}

static bool enuma_llcc_activate_slice(const MmioWindow &base, const MmioWindow &bcast,
                                      uint32_t scid, uint32_t attr0, uint32_t attr1,
                                      bool set_wrsc, uint32_t *out_st) {
    const size_t a0_off = 0x21000u + static_cast<size_t>(scid) * 8u;
    const size_t a1_off = 0x21004u + static_cast<size_t>(scid) * 8u;
    const size_t act_off = static_cast<size_t>(scid) * 0x1000u;
    const size_t st_off = act_off + 4u;

    uint32_t cur_a0 = 0u, cur_a1 = 0u;
    (void)base.read32(a0_off, &cur_a0);
    (void)base.read32(a1_off, &cur_a1);
    if (cur_a0 == 0u || cur_a0 != attr0) {
        (void)bcast.write32(a0_off, attr0);
    }
    if (cur_a1 == 0u || cur_a1 != attr1) {
        (void)bcast.write32(a1_off, attr1);
    }

    uint32_t st = 0u;
    (void)base.read32(st_off, &st);
    if ((st & 0x3u) != 0x1u) {
        (void)bcast.write32(act_off, 0x3u);
        (void)bcast.write32(act_off, 0x2u);
        for (unsigned i = 0u; i < 1000u; ++i) {
            if (base.read32(st_off, &st) == 0 && (st & 0x2u) == 0u && (st & 0x1u) == 1u) {
                break;
            }
            spin_us(5u);
        }
    }

    if (set_wrsc) {
        uint32_t wrsc = 0u;
        if (base.read32(0x21f20u, &wrsc) == 0) {
            const uint32_t want = wrsc | (1u << scid);
            if (want != wrsc) {
                (void)bcast.write32(0x21f20u, want);
            }
        }
    }

    (void)base.read32(st_off, &st);
    if (out_st) *out_st = st;
    return (st & 0x1u) != 0u;
}

static bool enuma_llcc_init(uint32_t mode) {
    enuma_llcc_diag[0] = mode;
    if (mode == 0u) {
        return false;
    }
    MmioWindow base, bcast;
    // Map only 0x50000 bytes; never touch EDAC/DRP registers >= 0x80000.
    if (!base.init(0x09200000ULL, 0x50000u)) {
        printf("enuma llcc: map base 0x09200000 failed\n");
        return false;
    }
    if (!bcast.init(0x09600000ULL, 0x50000u)) {
        printf("enuma llcc: map bcast 0x09600000 failed\n");
        base.release();
        return false;
    }
    uint32_t hw_info = 0u, st0 = 0u;
    (void)base.read32(0x30000u, &hw_info);
    (void)base.read32(0x3000cu, &st0);
    enuma_llcc_diag[1] = hw_info;
    enuma_llcc_diag[2] = st0;
    if ((hw_info >> 24) != 2u) {
        printf("enuma llcc: unexpected hw_info=0x%x (want major=2)\n", hw_info);
        bcast.release();
        base.release();
        return false;
    }

    uint32_t st_cpuss = 0u, st_htw = 0u, st_gpu = 0u, wrsc = 0u;
    bool gpu_ok = false;
    if (mode >= 1u) {
        (void)enuma_llcc_activate_slice(base, bcast, 1u, 0x0fff0000u, 0x03000018u, false, &st_cpuss);
    }
    if (mode >= 2u) {
        (void)enuma_llcc_activate_slice(base, bcast, 11u, 0x0fff0000u, 0x01000018u, false, &st_htw);
        gpu_ok = enuma_llcc_activate_slice(base, bcast, 12u, 0x0fff0000u, 0x01000010u, true, &st_gpu);
    }
    (void)base.read32(0x21f20u, &wrsc);
    enuma_llcc_diag[3] = st_cpuss;
    enuma_llcc_diag[4] = st_gpu;
    enuma_llcc_diag[5] = st_htw;
    enuma_llcc_diag[7] = wrsc;
    bcast.release();
    base.release();
    printf("enuma llcc: mode=%u hw=0x%x st0=0x%x cpuss=0x%x htw=0x%x gpu=0x%x wrsc=0x%x\n",
           mode, hw_info, st0, st_cpuss, st_htw, st_gpu, wrsc);
    return gpu_ok;
}

void gpu_stage1_thread(void *, wait_result_t) {
    printf("enuma gpu: stage1 start (gmu_fw=%zu sqe_fw=%zu zap_fw=%zu)\n",
           sizeof(g_a650_gmu_fw), sizeof(g_a650_sqe_fw), sizeof(g_a650_zap_fw));

    // 1. Map cmd-db and build HFI startup tables.
    MmioWindow cmd_db;
    if (!cmd_db.init(A650_CMD_DB_BASE, A650_CMD_DB_BYTES)) {
        printf("enuma gpu: cmd-db map failed\n");
        return;
    }
    A650GpuDbResult db_res;
    memset(&db_res, 0, sizeof(db_res));
    const A650GpuDbStatus db_rc = A650GpuCommandDbParse(
        const_cast<const uint8_t *>(reinterpret_cast<const volatile uint8_t *>(cmd_db.base)),
        cmd_db.bytes, &db_res);
    printf("enuma gpu: cmd-db parse rc=%u sh0=0x%x mc0=0x%x acv=0x%x cn0=0x%x "
           "gfx=%zu mx=%zu cx=%zu gmxc=%d\n",
           static_cast<unsigned>(db_rc), db_res.sh0, db_res.mc0, db_res.acv, db_res.cn0,
           db_res.gfx_bytes, db_res.mx_bytes, db_res.cx_bytes, db_res.gmxc_present);
    if (db_rc == A650GpuDbSuccess) {
        auto dump_lvls = [](const char *tag, const uint8_t *buf, size_t bytes) {
            printf("enuma gpu: cmd-db %s[%zu]:", tag, bytes / 2u);
            const size_t n = (bytes / 2u) > 16u ? 16u : (bytes / 2u);
            for (size_t i = 0u; i < n; ++i) {
                printf(" %u", A650GpuLe16(buf + i * 2u));
            }
            printf("\n");
        };
        dump_lvls("gfx", db_res.gfx, db_res.gfx_bytes);
        dump_lvls("mx", db_res.mx, db_res.mx_bytes);
        dump_lvls("cx", db_res.cx, db_res.cx_bytes);
    }
    if (db_rc != A650GpuDbSuccess) {
        cmd_db.release();
        return;
    }

    AdrenoHfiStartupConfig startup_cfg;
    memset(&startup_cfg, 0, sizeof(startup_cfg));
    const AdrenoHfiStartupStatus build_rc = A650GmuBuildStartup(
        db_res.gfx, db_res.gfx_bytes, db_res.mx, db_res.mx_bytes,
        db_res.cx, db_res.cx_bytes, db_res.mc0, db_res.sh0,
        db_res.acv, db_res.cn0, &startup_cfg);
    uint32_t cmd_gfx_addr = 0u, cmd_mx_addr = 0u;
    if (db_rc == A650GpuDbSuccess) {
        const volatile uint8_t *db_bytes = reinterpret_cast<const volatile uint8_t *>(cmd_db.base);
        auto find_cmd_addr = [&](const char *name) -> uint32_t {
            for (unsigned s = 0u; s < 8u; ++s) {
                const volatile uint8_t *rec = db_bytes + 8u + 16u * s;
                const uint32_t slv = A650GpuLe16(const_cast<const uint8_t *>(rec));
                if (!slv) break;
                const uint32_t hdr_off = A650GpuLe16(const_cast<const uint8_t *>(rec + 2u));
                const uint32_t cnt = A650GpuLe16(const_cast<const uint8_t *>(rec + 6u));
                for (unsigned i = 0u; i < cnt; ++i) {
                    const volatile uint8_t *ent = db_bytes + 144u + hdr_off + 24u * i;
                    bool match = true;
                    for (unsigned k = 0u; k < 8u; ++k) {
                        if (ent[k] != static_cast<uint8_t>(name[k])) { match = false; break; }
                        if (!name[k]) break;
                    }
                    if (match) return A650GpuLe32(const_cast<const uint8_t *>(ent + 16u));
                }
            }
            return 0u;
        };
        cmd_gfx_addr = find_cmd_addr("gfx.lvl");
        cmd_mx_addr = find_cmd_addr("mx.lvl");
    }
    cmd_db.release();
    printf("enuma gpu: build startup rc=%u\n", static_cast<unsigned>(build_rc));
    if (build_rc != AdrenoHfiStartupSuccess) return;
    enuma_gpu_diag3[0] = db_res.sh0;
    enuma_gpu_diag3[1] = db_res.mc0;
    enuma_gpu_diag3[2] = db_res.acv;
    enuma_gpu_diag3[3] = db_res.cn0;
    enuma_gpu_diag3[4] = startup_cfg.gpu[1].vote;
    enuma_gpu_diag3[5] = startup_cfg.gmu[1].vote;

    // 2. Map GPU/GMU/SMMU/PDC MMIO windows.
    static const struct { uint64_t phys; size_t size; } kWins[A650GpuWindows] = {
        {A650_GPU_BASE_GCC_GPU,  0x00001000u},
        {A650_GPU_BASE_GCC_VOTE, 0x00001000u},
        {A650_GPU_BASE_GPUCC,    0x00009000u},
        {A650_GPU_BASE_SMMU_GR0, 0x00010000u},
        {A650_GPU_BASE_GPU,      0x00040000u},
        {A650_GPU_BASE_GMU,      A650_GMU_CORE_BYTES},
        {A650_GPU_BASE_RSCC,     A650_GMU_RSCC_BYTES},
    };
    GpuStage1Context ctx;
    unsigned have_windows = 0;
    for (unsigned i = 0; i < A650GpuWindows; ++i) {
        if (ctx.win[i].init(kWins[i].phys, kWins[i].size))
            have_windows |= (1u << i);
        else
            printf("enuma gpu: map win[%u] 0x%llx failed\n", i,
                   static_cast<unsigned long long>(kWins[i].phys));
    }
    const bool have_pdc = ctx.pdc.init(A650_GPU_BASE_PDC, A650_GMU_PDC_BYTES);
    if (!have_pdc)
        printf("enuma gpu: map pdc 0x%llx failed\n", static_cast<unsigned long long>(A650_GPU_BASE_PDC));

    const unsigned required_wins = (1u << A650GpuWinGccGpu) | (1u << A650GpuWinGccVote) |
                                   (1u << A650GpuWinGpucc) | (1u << A650GpuWinSmmu) |
                                   (1u << A650GpuWinGmu) | (1u << A650GpuWinRscc);
    if ((have_windows & required_wins) != required_wins || !have_pdc) {
        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
        ctx.pdc.release();
        return;
    }

    // 3. Bring up CX/AHB/SMMU clocks (mode 3).
    A650GpuIo gpu_io = {};
    gpu_io.cookie = &ctx;
    gpu_io.read32 = gpu_io_read32;
    gpu_io.write32 = gpu_io_write32;
    gpu_io.barrier = gpu_io_barrier;
    gpu_io.delay_us = gpu_io_delay_us;

    A650GpuResult gpu_res;
    memset(&gpu_res, 0, sizeof(gpu_res));
    A650GpuBringup(&gpu_io, 3u, have_windows, &gpu_res);
    printf("enuma gpu: bringup cx=%u clocks=%u ahb=%u io_err=%d smmu_id0=0x%x\n",
           gpu_res.powered_cx, gpu_res.powered_clocks, gpu_res.enabled_ahb,
           gpu_res.io_error, gpu_res.id0);

    // 4. Normalize idle SMMU-500 S2CR(n) slots (0x000203ff -> 0x00020000) before GMU attach.
    uint32_t smmu_id0 = 0;
    unsigned normalized = 0;
    if (ctx.win[A650GpuWinSmmu].read32(A650_SMMU_ID0, &smmu_id0) == 0) {
        unsigned nsmr = A650GpuSmmuNumSmrs(smmu_id0);
        if (nsmr > A650_SMMU_MAX_SMR) nsmr = A650_SMMU_MAX_SMR;
        for (unsigned n = 0; n < nsmr; ++n) {
            uint32_t s2cr = 0;
            if (ctx.win[A650GpuWinSmmu].read32(A650_SMMU_S2CR(n), &s2cr) == 0 &&
                ((s2cr >> 16) & 3u) == 2u && s2cr != A650_SMMU_S2CR_IDLE_CLEAN) {
                if (ctx.win[A650GpuWinSmmu].write32(A650_SMMU_S2CR(n), A650_SMMU_S2CR_IDLE_CLEAN) == 0)
                    ++normalized;
            }
        }
    }
    printf("enuma gpu: smmu s2cr pre-clear normalized=%u\n", normalized);

    // 4b. Enable GCC_GPU_IREF_EN (0x0018c014 BIT(0), poll BIT(31)==0) for GPU PLL analog IREF bias.
    uint32_t gcc_iref_state = 0xdead0000u;
    {
        MmioWindow gcc_iref_win;
        if (!gcc_iref_win.init(0x0018c000ULL, 0x1000u)) {
            printf("enuma gpu: map gcc_iref 0x0018c000 failed\n");
            gcc_iref_state = 0xdead0001u;
        } else {
            uint32_t iref_before = 0u, iref_after = 0u;
            unsigned iref_polls = 0u;
            if (gcc_iref_win.read32(0x14u, &iref_before) == 0) {
                if ((iref_before & 1u) == 0u) {
                    (void)gcc_iref_win.write32(0x14u, iref_before | 1u);
                    __asm__ volatile("dsb sy" ::: "memory");
                }
                for (iref_polls = 0u; iref_polls < 500u; ++iref_polls) {
                    if (gcc_iref_win.read32(0x14u, &iref_after) != 0) break;
                    if ((iref_after & (1u << 31)) == 0u) break;
                    IODelay(1);
                }
                gcc_iref_state = iref_after;
                printf("enuma gpu: gcc_gpu_iref_en before=0x%x after=0x%x polls=%u\n",
                       iref_before, iref_after, iref_polls);
            } else {
                printf("enuma gpu: gcc_gpu_iref_en read failed\n");
                gcc_iref_state = 0xdead0002u;
            }
            gcc_iref_win.release();
        }
    }

    uint32_t gcc_misc_before = 0u;
    (void)ctx.win[A650GpuWinGccGpu].read32(A650_GCC_GPU_MISC, &gcc_misc_before);

    // 5. Enable GMU clocks (mode 6).
    A650GmuClocksResult clk_res;
    memset(&clk_res, 0, sizeof(clk_res));
    const int clk_rc = A650GmuClocksEnable(&gpu_io, &gpu_res, &clk_res);
    printf("enuma gpu: gmu clocks rc=%d step=%u failed=%d\n",
           clk_rc, clk_res.step, clk_res.failed);
    if (clk_rc != 0) {
        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
        ctx.pdc.release();
        return;
    }

    // Enable auxiliary CX/AON/APB/DVM GPUCC clocks before GMU cold start.
    {
        static const uint32_t kAuxGpuccClks[4] = {0x1004u, 0x107cu, 0x1088u, 0x108cu};
        for (uint32_t off : kAuxGpuccClks) {
            uint32_t val = 0u;
            if (ctx.win[A650GpuWinGpucc].read32(off, &val) == 0 && !(val & A650_CBCR_ENABLE)) {
                (void)ctx.win[A650GpuWinGpucc].write32(off, val | A650_CBCR_ENABLE);
            }
            for (unsigned i = 0u; i < 200u; ++i) {
                if (ctx.win[A650GpuWinGpucc].read32(off, &val) != 0 || A650GpuClockIsOn(val)) {
                    break;
                }
                spin_us(1);
            }
        }
    }

    // 6. Build clipped GMU firmware region table.
    AdrenoFirmwareRegion regions[16];
    size_t region_count = 0;
    const A650RegionsStatus reg_rc = A650GmuBuildRegions(
        g_a650_gmu_fw, sizeof(g_a650_gmu_fw), regions, 16, &region_count);
    printf("enuma gpu: gmu regions rc=%u count=%zu\n",
           static_cast<unsigned>(reg_rc), region_count);
    if (reg_rc != A650RegionsSuccess) {
        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
        ctx.pdc.release();
        return;
    }

    // 7. Allocate GMU memory regions, map them in GMU SMMU bank 1 (SIDs 0x0005, 0x0405), and run A650GmuColdStart.
    DmaBuffer gmu_smmu_tables, icache, dummy, debugbuf, logbuf;
    static DmaBuffer hfibuf;
    if (!gmu_smmu_tables.alloc(0x10000u) || !icache.alloc(0x160000u) || !dummy.alloc(0x4000u) ||
        !debugbuf.alloc(0x7000u) || !logbuf.alloc(0x4000u) || !hfibuf.alloc(0x4000u)) {
        printf("enuma gpu: gmu dma buffer alloc failed\n");
        hfibuf.release(); logbuf.release(); debugbuf.release(); dummy.release(); icache.release(); gmu_smmu_tables.release();
        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
        ctx.pdc.release();
        return;
    }

    uint32_t gmu_cb1_off = 0u;
    {
        uint32_t gmu_id0 = 0, gmu_id2 = 0;
        if (ctx.win[A650GpuWinSmmu].read32(0x20u, &gmu_id0) != 0 ||
            ctx.win[A650GpuWinSmmu].read32(0x28u, &gmu_id2) != 0) {
            printf("enuma gpu: gmu smmu id read failed\n");
            hfibuf.release(); logbuf.release(); debugbuf.release(); dummy.release(); icache.release(); gmu_smmu_tables.release();
            for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
            ctx.pdc.release();
            return;
        }
        static const unsigned kGmuAddrBits[6] = {32u, 36u, 40u, 42u, 44u, 48u};
        const unsigned ubs_code = gmu_id2 & 0xfu;
        const unsigned oas_code = (gmu_id2 >> 4) & 0xfu;
        const unsigned ubs = ubs_code < 6u ? kGmuAddrBits[ubs_code] : 36u;
        unsigned oas = oas_code < 6u ? kGmuAddrBits[oas_code] : 36u;
        if (oas > 40u) oas = 40u;
        const unsigned ias = ubs >= 39u ? 39u : ubs;

        const uint64_t kGmuIcacheIova = 0x00004000ULL;
        const uint64_t kGmuDummyIova  = 0x60000000ULL;
        const uint64_t kGmuLogIova    = 0x60004000ULL;
        const uint64_t kGmuHfiIova    = 0x60008000ULL;
        const uint64_t kGmuDebugIova  = 0x60400000ULL;

        ArmSmmu4KConfig gmu_pt_cfg = {};
        gmu_pt_cfg.input_bits = ias;
        gmu_pt_cfg.output_bits = oas;
        gmu_pt_cfg.table_physical = gmu_smmu_tables.mem.iova;
        gmu_pt_cfg.leaf_budget = 1024u;

        const ArmSmmu4KRange gmu_ranges[5] = {
            {kGmuIcacheIova, icache.mem.iova, icache.mem.bytes,
             ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KExecute | ArmSmmu4KPrivileged, 0u, 3u},
            {kGmuDummyIova, dummy.mem.iova, dummy.mem.bytes,
             ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KExecute, 0u, 3u},
            {kGmuLogIova, logbuf.mem.iova, logbuf.mem.bytes,
             ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KExecute, 0u, 3u},
            {kGmuHfiIova, hfibuf.mem.iova, hfibuf.mem.bytes,
             ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KExecute, 0u, 3u},
            {kGmuDebugIova, debugbuf.mem.iova, debugbuf.mem.bytes,
             ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KExecute, 0u, 3u},
        };
        ArmSmmu4KResult gmu_pt_res = {};
        const ArmSmmu4KStatus gmu_pt_rc = ArmSmmu4KBuild(
            &gmu_pt_cfg, gmu_ranges, 5u,
            reinterpret_cast<uint64_t *>(const_cast<uint32_t *>(gmu_smmu_tables.mem.cpu)),
            gmu_smmu_tables.mem.bytes / 0x1000u, &gmu_pt_res);
        {
            uintptr_t tp = reinterpret_cast<uintptr_t>(const_cast<uint32_t *>(gmu_smmu_tables.mem.cpu));
            for (size_t off = 0; off < gmu_smmu_tables.mem.bytes; off += 64u) {
                __asm__ volatile("dc civac, %0" :: "r"(tp + off) : "memory");
            }
            __asm__ volatile("dsb sy; isb" ::: "memory");
        }

        ArmSmmu4KMmio gmu_smmu_mmio = {ctx.win[A650GpuWinSmmu].base, ctx.win[A650GpuWinSmmu].bytes};
        ArmSmmu4KIo gmu_smmu_io = {};
        const ArmSmmu4KStatus gmu_bind_rc = (gmu_pt_rc == ArmSmmu4KSuccess)
            ? ArmSmmu4KBindMmio(&gmu_smmu_mmio, &gmu_smmu_io)
            : gmu_pt_rc;

        ArmSmmu4KContextConfig gmu_cb_cfg = {};
        gmu_cb_cfg.lower = &gmu_pt_cfg;
        gmu_cb_cfg.lower_tables = &gmu_pt_res;
        gmu_cb_cfg.id0 = gmu_id0;
        gmu_cb_cfg.id2 = gmu_id2;
        gmu_cb_cfg.asid = 1u;
        gmu_cb_cfg.coherent_walk = 0u;

        ArmSmmu4KProgramResult gmu_prog_res = {};
        const ArmSmmu4KStatus gmu_prog_rc = (gmu_bind_rc == ArmSmmu4KSuccess)
            ? ArmSmmu4KProgramDisabledContext(&gmu_smmu_io, 1u, &gmu_cb_cfg, 1000u, &gmu_prog_res)
            : gmu_bind_rc;
        gmu_cb1_off = gmu_prog_res.context_offset;

        unsigned gmu_slots[2] = {2u, 3u};
        unsigned gmu_found = 0u;
        unsigned nsmr = A650GpuSmmuNumSmrs(gmu_id0);
        if (nsmr > A650_SMMU_MAX_SMR) nsmr = A650_SMMU_MAX_SMR;
        for (unsigned n = 2u; n < nsmr && gmu_found < 2u; ++n) {
            uint32_t smr = 0u, s2cr = 0u;
            if (ctx.win[A650GpuWinSmmu].read32(0x800u + n * 4u, &smr) == 0 &&
                ctx.win[A650GpuWinSmmu].read32(A650_SMMU_S2CR(n), &s2cr) == 0 &&
                (smr & (1u << 31)) == 0u && ((s2cr >> 16) & 3u) == 2u) {
                gmu_slots[gmu_found++] = n;
            }
        }

        ArmSmmu4KStreamState gmu_stream_state = {};
        ArmSmmu4KStreamResult gmu_stream_res = {};
        const ArmSmmu4KStream gmu_streams[2] = {
            {gmu_slots[0], 0x0005u},
            {gmu_slots[1], 0x0405u},
        };
        const ArmSmmu4KStatus gmu_attach_rc = (gmu_prog_rc == ArmSmmu4KSuccess)
            ? ArmSmmu4KAttachStreams(&gmu_smmu_io, &gmu_stream_state, gmu_streams, 2u, 1u, &gmu_cb_cfg, &gmu_stream_res)
            : gmu_prog_rc;

        if (gmu_attach_rc != ArmSmmu4KSuccess) {
            enuma_gpu_diag[0] = 4u;
            enuma_gpu_diag[1] = static_cast<uint32_t>(gmu_attach_rc);
            enuma_gpu_diag[2] = (static_cast<uint32_t>(gmu_pt_rc) << 12) |
                                (static_cast<uint32_t>(gmu_bind_rc) << 8) |
                                (static_cast<uint32_t>(gmu_prog_rc) << 4) |
                                static_cast<uint32_t>(gmu_attach_rc);
            if (gmu_prog_rc != ArmSmmu4KSuccess) {
                hfibuf.release(); logbuf.release(); debugbuf.release(); dummy.release(); icache.release(); gmu_smmu_tables.release();
            }
            for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
            ctx.pdc.release();
            return;
        }

        icache.mem.iova = static_cast<uint32_t>(kGmuIcacheIova);
        dummy.mem.iova  = static_cast<uint32_t>(kGmuDummyIova);
        logbuf.mem.iova = static_cast<uint32_t>(kGmuLogIova);
        hfibuf.mem.iova = static_cast<uint32_t>(kGmuHfiIova);
    }

    static A650GmuDevice gmu_dev;
    memset(&gmu_dev, 0, sizeof(gmu_dev));
    gmu_dev.io.cookie = &ctx;
    gmu_dev.io.bytes[A650GmuCore] = A650_GMU_CORE_BYTES;
    gmu_dev.io.bytes[A650GmuRscc] = A650_GMU_RSCC_BYTES;
    gmu_dev.io.bytes[A650GmuPdc]  = A650_GMU_PDC_BYTES;
    gmu_dev.io.read32 = gmu_io_read32;
    gmu_dev.io.write32 = gmu_io_write32;
    gmu_dev.io.barrier = gmu_io_barrier;
    g_gmu_flush[0] = {reinterpret_cast<uintptr_t>(icache.mem.cpu), icache.mem.bytes};
    g_gmu_flush[1] = {reinterpret_cast<uintptr_t>(dummy.mem.cpu), dummy.mem.bytes};
    g_gmu_flush[2] = {reinterpret_cast<uintptr_t>(logbuf.mem.cpu), logbuf.mem.bytes};
    g_gmu_flush[3] = {reinterpret_cast<uintptr_t>(hfibuf.mem.cpu), hfibuf.mem.bytes};
    g_gmu_flush_count = 4;
    g_gmu_flush_budget = 24;
    gmu_dev.services.cookie = nullptr;
    gmu_dev.services.now_us = gmu_now_us;
    gmu_dev.services.wait_us = gmu_wait_us;

    A650GmuConfig gmu_cfg;
    memset(&gmu_cfg, 0, sizeof(gmu_cfg));
    gmu_cfg.chip_id = A650_GMU_CHIP_ID;
    gmu_cfg.firmware = g_a650_gmu_fw;
    gmu_cfg.firmware_bytes = sizeof(g_a650_gmu_fw);
    gmu_cfg.icache = icache.mem;
    gmu_cfg.dummy = dummy.mem;
    gmu_cfg.log = logbuf.mem;
    gmu_cfg.hfi = hfibuf.mem;
    gmu_cfg.poll_budget = 500u;

    uint32_t pll0_mode_before = 0u, pll1_mode_before = 0u;
    ctx.win[A650GpuWinGpucc].read32(0x0000u, &pll0_mode_before);
    ctx.win[A650GpuWinGpucc].read32(0x0100u, &pll1_mode_before);
    printf("enuma gpu: pre-cold pll0=0x%x pll1=0x%x\n", pll0_mode_before, pll1_mode_before);

    (void)cmd_gfx_addr;
    (void)cmd_mx_addr;
    A650GmuStartupLimits limits = {10000u, 100u, 1000000ULL, 2000000ULL};
    A650GmuStartupResult cold_res;
    memset(&cold_res, 0, sizeof(cold_res));
    A650GmuStatus cold_rc = A650GmuColdStart(
        &gmu_dev, &gmu_cfg, &startup_cfg, &limits, &cold_res);
    if (cold_rc == A650GmuTimeout) {
        (void)gmu_io_write32(&ctx, A650GmuCore, 0x5000u * 4u, 1u);
        (void)gmu_io_write32(&ctx, A650GmuCore, 0x5180u * 4u, 0u);
        (void)gmu_io_write32(&ctx, A650GmuCore, 0x501cu * 4u, 0u);
        spin_us(1000u);
        memset(&gmu_dev, 0, sizeof(gmu_dev));
        gmu_dev.io.cookie = &ctx;
        gmu_dev.io.bytes[A650GmuCore] = A650_GMU_CORE_BYTES;
        gmu_dev.io.bytes[A650GmuRscc] = A650_GMU_RSCC_BYTES;
        gmu_dev.io.bytes[A650GmuPdc]  = A650_GMU_PDC_BYTES;
        gmu_dev.io.read32 = gmu_io_read32;
        gmu_dev.io.write32 = gmu_io_write32;
        gmu_dev.io.barrier = gmu_io_barrier;
        gmu_dev.services.cookie = nullptr;
        gmu_dev.services.now_us = gmu_now_us;
        gmu_dev.services.wait_us = gmu_wait_us;
        g_gmu_flush_count = 4;
        g_gmu_flush_budget = 24;
        memset(&cold_res, 0, sizeof(cold_res));
        cold_rc = A650GmuColdStart(&gmu_dev, &gmu_cfg, &startup_cfg, &limits, &cold_res);
    }
    uint32_t gfsr = 0u, gfsynr1 = 0u, cb1_fsr = 0u, cb1_far_lo = 0u;
    if (cold_rc != A650GmuSuccess) {
        g_gmu_flush_count = 0;
        ctx.win[A650GpuWinSmmu].read32(0x48u, &gfsr);
        ctx.win[A650GpuWinSmmu].read32(0x54u, &gfsynr1);
        if (gmu_cb1_off != 0u && gmu_cb1_off + 0x64u <= ctx.win[A650GpuWinSmmu].bytes) {
            ctx.win[A650GpuWinSmmu].read32(gmu_cb1_off + 0x58u, &cb1_fsr);
            ctx.win[A650GpuWinSmmu].read32(gmu_cb1_off + 0x60u, &cb1_far_lo);
        }
    }
    const uint32_t cb1_fault = cb1_fsr & 0xC00001FEu;
    const uint32_t g_fault = gfsr & 0x800003FFu;
    enuma_gpu_diag[0] = 5u;
    if (cold_rc == A650GmuSuccess) {
        enuma_gpu_diag[1] = 0u;
        enuma_gpu_diag[2] = cb1_fault ? cb1_fault : (g_fault ? g_fault : cold_res.load.firmware_init_result);
        enuma_gpu_diag[3] = cold_res.load.phase;
        enuma_gpu_diag[4] = cb1_fault ? cb1_far_lo : (g_fault ? gfsynr1 : cold_res.load.ao_fault_status);
    } else {
        // Failure: pack a wider snapshot (banner prints rc/gx/fn/pub as hex).
        //  rc  = status | cb1 fault<<8 | gfsr fault<<9 | cm3 fault<<16 | ao fault<<24
        //  gx  = DTCM probe: changed dwords (of the first 1024) <<16 | first changed offset; 0 = CM3 never wrote its
        //        data memory (never ran); 0xdead0000 = probe unavailable
        //  fn  = nonzero dword count: log buffer <<16 | dummy page
        //  pub = 0x80000000 | CM3_SYSRESET<<16 | FW_INIT_RESULT low 16 (read after the failure reset)
        uint32_t log_nz = 0u, dummy_nz = 0u;
        uint32_t log_tail[6] = {0u, 0u, 0u, 0u, 0u, 0u};
        for (size_t off = 0; off < logbuf.mem.bytes; off += 64u)
            __asm__ volatile("dc civac, %0" :: "r"(reinterpret_cast<uintptr_t>(logbuf.mem.cpu) + off) : "memory");
        for (size_t off = 0; off < hfibuf.mem.bytes; off += 64u)
            __asm__ volatile("dc civac, %0" :: "r"(reinterpret_cast<uintptr_t>(hfibuf.mem.cpu) + off) : "memory");
        __asm__ volatile("dsb sy" ::: "memory");
        for (size_t i = 0; i < logbuf.mem.bytes / 4u; ++i) {
            const uint32_t v = logbuf.mem.cpu[i];
            if (v) {
                ++log_nz;
                log_tail[0] = log_tail[1];
                log_tail[1] = log_tail[2];
                log_tail[2] = log_tail[3];
                log_tail[3] = log_tail[4];
                log_tail[4] = log_tail[5];
                log_tail[5] = v;
            }
        }
        for (size_t i = 0; i < dummy.mem.bytes / 4u; ++i)
            if (dummy.mem.cpu[i]) ++dummy_nz;
        uint32_t sysreset = 0u, init_res = 0u, gmu2host_info = 0u;
        uint32_t rscc_busy = 0u, rscc_tcs0 = 0u, rscc_tcs1 = 0u;
        ctx.win[A650GpuWinGmu].read32(0x5000u * 4u, &sysreset);
        ctx.win[A650GpuWinGmu].read32(0x501cu * 4u, &init_res);
        ctx.win[A650GpuWinGmu].read32(0x5192u * 4u, &gmu2host_info);
        ctx.win[A650GpuWinRscc].read32(0x101u * 4u, &rscc_busy);
        ctx.win[A650GpuWinRscc].read32(0x346u * 4u, &rscc_tcs0);
        ctx.win[A650GpuWinRscc].read32(0x3eeu * 4u, &rscc_tcs1);
        const volatile uint32_t *hfi_m = hfibuf.mem.cpu;
        const uint32_t q0_rd = hfi_m[6u + 10u], q0_wr = hfi_m[6u + 11u];
        const uint32_t q1_rd = hfi_m[6u + 12u + 10u], q1_wr = hfi_m[6u + 12u + 11u];
        enuma_gpu_diag[1] = (static_cast<uint32_t>(cold_rc) & 0xffu) |
                            (cb1_fault ? 0x100u : 0u) | (g_fault ? 0x200u : 0u) |
                            ((cold_res.load.cm3_fault_status & 0xffu) << 16) |
                            ((cold_res.load.ao_fault_status & 0xffu) << 24);
        enuma_gpu_diag[2] = (cold_res.load.dtcm_probe_valid
                                 ? (((cold_res.load.dtcm_changed > 0xffffu ? 0xffffu : cold_res.load.dtcm_changed) << 16) |
                                    (cold_res.load.dtcm_first_off & 0xffffu))
                                 : 0xdead0000u);
        enuma_gpu_diag[3] = (cold_res.load.phase == 8u)
                                ? (((cold_res.protocol.acknowledged_stages & 0xffu) << 24) |
                                   ((static_cast<uint32_t>(cold_res.protocol.stage) & 0xffu) << 16))
                                : cold_res.load.phase;
        enuma_gpu_diag[4] = ((log_nz & 0xffffu) << 16) | (dummy_nz & 0xffffu);
        enuma_gpu_diag[5] = 0x80000000u | ((sysreset & 0xffu) << 16) | (init_res & 0xffffu);
        enuma_gpu_diag2[0] = gmu2host_info;
        enuma_gpu_diag2[1] = ((q1_rd & 0xffffu) << 16) | (q1_wr & 0xffffu);
        enuma_gpu_diag2[2] = ((q0_rd & 0xffffu) << 16) | (q0_wr & 0xffffu);
        enuma_gpu_diag2[3] = rscc_busy;
        enuma_gpu_diag2[4] = rscc_tcs0;
        enuma_gpu_diag2[5] = rscc_tcs1;
        for (unsigned i = 0; i < 6u; ++i) enuma_gpu_diag3[i] = log_tail[i];
    }
    printf("enuma gpu: cold start rc=%u phase=%u fw_ver=0x%x hfi_st=0x%x proto=%u\n",
           static_cast<unsigned>(cold_rc), cold_res.load.phase,
           cold_res.load.firmware_version, cold_res.load.hfi_status,
           static_cast<unsigned>(cold_res.protocol_status));

    if (cold_rc == A650GmuSuccess) {
        unsigned boot_perf = 0u;
        const bool fixed_perf = PE_parse_boot_argn("enuma-gpu-perf", &boot_perf, sizeof(boot_perf)) &&
                                boot_perf >= 1u && boot_perf <= 7u;
        const unsigned init_perf = fixed_perf ? boot_perf : 4u;
        A650GmuDdrVote = 1u;
        A650GmuGxResult gx_res;
        memset(&gx_res, 0, sizeof(gx_res));
        const A650GmuStatus gx_rc = A650GmuPowerGx(&gmu_dev, init_perf, &gx_res);
        printf("enuma gpu: power gx rc=%u gx_on=%u before=0x%x after=0x%x\n",
               static_cast<unsigned>(gx_rc), gx_res.gx_on,
               gx_res.gx_before, gx_res.gx_after);

        bool gx_cpu_ok = false;
        if (gx_rc != A650GmuSuccess || gx_res.gx_on != 1u) {
            uint32_t gmu_sysreset = 0u, gmu_fw_init = 0u, gmu_pwr_clk = 0u, gmu_hfi_st = 0u;
            uint32_t gmu2host_info = 0u, gmu_rpmh_state = 0u, ao_irq = 0u, ao_cx_busy = 0u;
            ctx.win[A650GpuWinGmu].read32(0x5000u * 4u, &gmu_sysreset);
            ctx.win[A650GpuWinGmu].read32(0x501cu * 4u, &gmu_fw_init);
            ctx.win[A650GpuWinGmu].read32(0x50d0u * 4u, &gmu_pwr_clk);
            ctx.win[A650GpuWinGmu].read32(0x5180u * 4u, &gmu_hfi_st);
            ctx.win[A650GpuWinGmu].read32(0x5192u * 4u, &gmu2host_info);
            ctx.win[A650GpuWinGmu].read32(0x50ecu * 4u, &gmu_rpmh_state);
            ctx.win[A650GpuWinGmu].read32(0x9305u * 4u, &ao_irq);
            ctx.win[A650GpuWinGmu].read32(0x930cu * 4u, &ao_cx_busy);

            uint32_t rscc_busy = 0u, rscc_tcs0 = 0u, rscc_tcs1 = 0u, rscc_tcs2 = 0u, rscc_tcs3 = 0u;
            ctx.win[A650GpuWinRscc].read32(0x101u * 4u, &rscc_busy);
            ctx.win[A650GpuWinRscc].read32(0x346u * 4u, &rscc_tcs0);
            ctx.win[A650GpuWinRscc].read32(0x3eeu * 4u, &rscc_tcs1);
            ctx.win[A650GpuWinRscc].read32(0x496u * 4u, &rscc_tcs2);
            ctx.win[A650GpuWinRscc].read32(0x53eu * 4u, &rscc_tcs3);

            uint32_t pll0_mode = 0u, pll0_l_val = 0u, pll0_opmode = 0u, pll1_mode = 0u, cxo_aon = 0u;
            uint32_t pll0_user = 0u, pll0_cfg = 0u, pll0_mode_cpu = 0u, pll0_opmode_cpu = 0u;
            uint32_t gx_gdscr = 0u, gx_misc = 0u, cx_gdscr = 0u, gx_clamp = 0u, pdc_enable = 0u;
            ctx.win[A650GpuWinGpucc].read32(0x0000u, &pll0_mode);
            ctx.win[A650GpuWinGpucc].read32(0x0004u, &pll0_l_val);
            ctx.win[A650GpuWinGpucc].read32(0x000cu, &pll0_user);
            ctx.win[A650GpuWinGpucc].read32(0x0018u, &pll0_cfg);
            ctx.win[A650GpuWinGpucc].read32(0x0038u, &pll0_opmode);
            ctx.win[A650GpuWinGpucc].read32(0x0100u, &pll1_mode);
            ctx.win[A650GpuWinGpucc].read32(0x1004u, &cxo_aon);
            ctx.win[A650GpuWinGpucc].read32(0x100cu, &gx_gdscr);
            ctx.win[A650GpuWinGpucc].read32(0x1054u, &gx_misc);
            ctx.win[A650GpuWinGpucc].read32(0x106cu, &cx_gdscr);
            ctx.win[A650GpuWinGpucc].read32(0x1508u, &gx_clamp);
            ctx.pdc.read32(0x1140u * 4u, &pdc_enable);

            uint32_t post_pll0_polls = 0u;
            (void)ctx.win[A650GpuWinGpucc].write32(0x0038u, 1u);
            for (post_pll0_polls = 0u; post_pll0_polls < 1000u; ++post_pll0_polls) {
                if (ctx.win[A650GpuWinGpucc].read32(0x0000u, &pll0_mode_cpu) == 0 &&
                    (pll0_mode_cpu & (1u << 31)) != 0u) {
                    break;
                }
                IODelay(10);
            }
            ctx.win[A650GpuWinGpucc].read32(0x0038u, &pll0_opmode_cpu);

            ctx.win[A650GpuWinSmmu].read32(0x48u, &gfsr);
            if (gmu_cb1_off != 0u && gmu_cb1_off + 0x64u <= ctx.win[A650GpuWinSmmu].bytes) {
                ctx.win[A650GpuWinSmmu].read32(gmu_cb1_off + 0x58u, &cb1_fsr);
                ctx.win[A650GpuWinSmmu].read32(gmu_cb1_off + 0x60u, &cb1_far_lo);
            }

            printf("enuma gpu: gx fail vote_st=%u vote_err=0x%x oob_polls=%u oob_info=0x%x "
                   "hfi_skip=%u hdr=0x%x code=0x%x\n",
                   gx_res.vote_status, gx_res.vote_error, gx_res.oob_polls, gx_res.oob_info,
                   gmu_dev.hfi.skipped, gmu_dev.hfi.skipped_header, gmu_dev.hfi.skipped_code);
            printf("enuma gpu: gmu rst=0x%x fw_init=0x%x pwr=0x%x hfi=0x%x g2h=0x%x rpmh=0x%x ao_irq=0x%x cx_busy=0x%x\n",
                   gmu_sysreset, gmu_fw_init, gmu_pwr_clk, gmu_hfi_st, gmu2host_info,
                   gmu_rpmh_state, ao_irq, ao_cx_busy);
            printf("enuma gpu: rscc busy=0x%x tcs=0x%x/0x%x/0x%x/0x%x\n",
                   rscc_busy, rscc_tcs0, rscc_tcs1, rscc_tcs2, rscc_tcs3);
            printf("enuma gpu: gpucc pll0=0x%x opmode=0x%x pll1=0x%x aon=0x%x gx=0x%x misc=0x%x cx=0x%x clamp=0x%x "
                   "smmu gfsr=0x%x cb1_fsr=0x%x cb1_far=0x%x\n",
                   pll0_mode, pll0_opmode, pll1_mode, cxo_aon, gx_gdscr, gx_misc, cx_gdscr, gx_clamp,
                   gfsr, cb1_fsr, cb1_far_lo);

            {
                const volatile uint32_t *hfi_m = hfibuf.mem.cpu;
                const volatile uint32_t *q2_hdr = hfi_m + 6u + 12u * 2u;
                const uint32_t q2_rd = q2_hdr[10];
                const uint32_t q2_wr = q2_hdr[11];
                printf("enuma gpu: hfi q2 rd=%u wr=%u\n", q2_rd, q2_wr);
                if (q2_rd < 1024u && q2_wr < 1024u && (q2_rd & 3u) == 0u && (q2_wr & 3u) == 0u) {
                    const volatile uint32_t *q2_data = hfi_m + 3u * 1024u;
                    uint32_t cur = q2_rd;
                    for (unsigned n = 0u; n < 8u && cur != q2_wr; ++n) {
                        const uint32_t hdr = q2_data[cur];
                        const uint32_t cnt = (hdr >> 8) & 0xffu;
                        const uint32_t w1 = cnt > 1u ? q2_data[(cur + 1u) & 1023u] : 0u;
                        const uint32_t w2 = cnt > 2u ? q2_data[(cur + 2u) & 1023u] : 0u;
                        const uint32_t w3 = cnt > 3u ? q2_data[(cur + 3u) & 1023u] : 0u;
                        printf("enuma gpu: hfi q2[%u] hdr=0x%x id=%u cnt=%u w1=0x%x w2=0x%x w3=0x%x\n",
                               n, hdr, hdr & 0xffu, cnt, w1, w2, w3);
                        if (cnt == 0u || cnt > 64u) break;
                        const uint32_t padded = (cnt + 3u) & ~3u;
                        cur = (cur + padded) & 1023u;
                    }
                }
            }

            const uint32_t gx_cb1_fault = cb1_fsr & 0xC00001FEu;
            (void)gcc_iref_state;
            enuma_gpu_diag[0] = 6u;
            enuma_gpu_diag[1] = (static_cast<uint32_t>(gx_rc) & 0xffu) |
                                ((gx_res.vote_status & 0xffu) << 8) |
                                ((gx_res.oob_polls & 0xffu) << 16) |
                                ((gx_res.gx_before & 0xffu) << 24);
            const volatile uint32_t *hfi_m1 = hfibuf.mem.cpu;
            const volatile uint32_t *q1_hdr = hfi_m1 + 6u + 12u * 1u;
            const uint32_t q1_rd = q1_hdr[10];
            const uint32_t q1_wr = q1_hdr[11];
            enuma_gpu_diag[2] = ((gx_res.gx_after & 0xffffu) << 16) |
                                (gx_cb1_fault ? (cb1_fsr & 0xffffu) : (gx_res.oob_info >> 16));
            enuma_gpu_diag[3] = (gx_res.gx_on & 1u) |
                                ((ao_irq & 0xffu) << 8) |
                                ((have_windows & 0xffu) << 16) |
                                ((rscc_busy & 0xffu) << 24);
            enuma_gpu_diag[4] = gx_gdscr;
            enuma_gpu_diag[5] = gmu_dev.hfi.skipped ? gmu_dev.hfi.skipped_code : pll0_mode;

            enuma_gpu_diag2[0] = gmu2host_info;
            enuma_gpu_diag2[1] = ((q1_rd & 0xffffu) << 16) | (q1_wr & 0xffffu);
            enuma_gpu_diag2[2] = ao_irq;
            enuma_gpu_diag2[3] = gmu_hfi_st;
            enuma_gpu_diag2[4] = gx_gdscr;
            enuma_gpu_diag2[5] = ((gcc_misc_before & 0xffffu) << 16) | (gmu_pwr_clk & 0xffffu);

            enuma_gpu_diag3[0] = rscc_tcs1;
            enuma_gpu_diag3[1] = gmu_rpmh_state;
            enuma_gpu_diag3[2] = pdc_enable;
            enuma_gpu_diag3[3] = pll0_l_val;
            enuma_gpu_diag3[4] = pll0_opmode;
            enuma_gpu_diag3[5] = pll0_user;
        } else {
            // Peer alignment (gts7xlwifi/pdx203): vote DDR BCMs only after A650GmuPowerGx succeeds.
            enuma_rpmh_vote_ddr(db_res.mc0, db_res.sh0, db_res.acv);
            uint32_t llcc_mode = 2u;
            PE_parse_boot_argn("enuma-llcc", &llcc_mode, sizeof(llcc_mode));
            (void)enuma_llcc_init(llcc_mode);
            uint32_t ok_pll0 = 0u, ok_gdscr = 0u, ok_1054 = 0u, ok_101c = 0u;
            ctx.win[A650GpuWinGpucc].read32(0x0000u, &ok_pll0);
            ctx.win[A650GpuWinGpucc].read32(0x100cu, &ok_gdscr);
            ctx.win[A650GpuWinGpucc].read32(0x1054u, &ok_1054);
            ctx.win[A650GpuWinGpucc].read32(0x101cu, &ok_101c);
            enuma_gpu_diag[0] = 6u;
            enuma_gpu_diag[1] = static_cast<uint32_t>(gx_rc);
            enuma_gpu_diag[2] = gx_res.gx_on;
            enuma_gpu_diag[3] = gx_res.gx_after;
            enuma_gpu_diag2[0] = ok_pll0;
            enuma_gpu_diag2[1] = ok_gdscr;
            enuma_gpu_diag2[2] = ok_1054;
            enuma_gpu_diag2[3] = ok_101c;
        }
        if (((gx_rc == A650GmuSuccess && gx_res.gx_on == 1u) || gx_cpu_ok) &&
            (have_windows & (1u << A650GpuWinGpu)) != 0u) {
            enuma_gpu_diag[0] = 70u;
            static MmioWindow g_gpu_win;
            static MmioWindow g_smmu_win;
            static MmioWindow g_gmu_win;
            static NativeAdrenoRing g_ring;
            static NativeAdrenoCpInit g_cp_init;
            static NativeAdrenoIrq g_irq;
            static NativeAdrenoSubmit g_submit;
            static NativeAdrenoTimer g_timer;
            static NativeAdrenoRingClock g_clock;
            static NativeAdrenoAbiDeviceInfo g_dev_info;

            g_gpu_win = ctx.win[A650GpuWinGpu];
            g_smmu_win = ctx.win[A650GpuWinSmmu];
            __atomic_store_n(&enuma_gpu_mmio_bytes, g_gpu_win.bytes, __ATOMIC_RELAXED);
            __atomic_store_n(&enuma_gpu_mmio_base, g_gpu_win.base, __ATOMIC_RELEASE);
            ctx.win[A650GpuWinGpu] = MmioWindow{};
            ctx.win[A650GpuWinSmmu] = MmioWindow{};

            uint32_t id0 = 0, id2 = 0;
            if (g_smmu_win.read32(0x20u, &id0) != 0 || g_smmu_win.read32(0x28u, &id2) != 0) {
                printf("enuma gpu: smmu id read failed\n");
            } else {
                static const unsigned kAddrBits[6] = {32u, 36u, 40u, 42u, 44u, 48u};
                const unsigned oas_code = (id2 >> 4) & 0xfu;
                unsigned oas = oas_code < 6u ? kAddrBits[oas_code] : 36u;
                if (oas > 40u) oas = 40u;

                unsigned free_slots[4] = {0u, 1u, 4u, 5u};
                unsigned found_slots = 0u;
                unsigned nsmr = A650GpuSmmuNumSmrs(id0);
                if (nsmr > A650_SMMU_MAX_SMR) nsmr = A650_SMMU_MAX_SMR;
                for (unsigned n = 0u; n < nsmr && found_slots < 4u; ++n) {
                    uint32_t smr = 0u, s2cr = 0u;
                    if (g_smmu_win.read32(0x800u + n * 4u, &smr) == 0 &&
                        g_smmu_win.read32(A650_SMMU_S2CR(n), &s2cr) == 0 &&
                        (smr & (1u << 31)) == 0u && ((s2cr >> 16) & 3u) == 2u) {
                        free_slots[found_slots++] = n;
                    }
                }
                if (found_slots < 4u) {
                    printf("enuma gpu: warning only %u free smmu smr slots found\n", found_slots);
                }

                enuma_gpu_diag[0] = 71u;
                static const unsigned kGpuSids[4] = {0x0000u, 0x0001u, 0x0400u, 0x0401u};
                NativeAdrenoGmuContextReport gpu_ctx_rep = {};
                const IOReturn ctx_rc = NativeAdrenoGpuContextBringupRoutes(
                    g_smmu_win.base, g_smmu_win.bytes, 0u, 2u,
                    free_slots, kGpuSids, 4u,
                    nullptr, &gpu_ctx_rep);
                if (ctx_rc == kIOReturnSuccess) {
                    // ARM MMU-500 errata 841119/826419: clear CB0_ACTLR.CPRE (bit 1), then TLBIALL + TLBSYNC.
                    uint32_t id1 = 0u;
                    if (g_smmu_win.read32(0x24u, &id1) == 0) {
                        const size_t cb0_off =
                            (static_cast<size_t>((id1 >> 31) ? 0x10000u : 0x1000u))
                            << (((id1 >> 28) & 7u) + 1u);
                        uint32_t actlr = 0u;
                        if (cb0_off + 0x800u <= g_smmu_win.bytes &&
                            g_smmu_win.read32(cb0_off + 0x04u, &actlr) == 0) {
                            (void)g_smmu_win.write32(cb0_off + 0x04u, actlr & ~2u);
                            (void)g_smmu_win.write32(cb0_off + 0x618u, 0u);  // CB0_TLBIALL
                            (void)g_smmu_win.write32(cb0_off + 0x7f0u, 0u);  // CB0_TLBSYNC
                            for (unsigned i = 0u; i < 1000u; ++i) {
                                uint32_t tlb_st = 0u;
                                if (g_smmu_win.read32(cb0_off + 0x7f4u, &tlb_st) != 0 ||
                                    (tlb_st & 1u) == 0u) {
                                    break;
                                }
                                IODelay(1u);
                            }
                        }
                    }
                }
                NativeAdrenoGpuContext *gpu_ctx = NativeAdrenoGpuContextObject();
                NativeAdrenoVm *vm = NativeAdrenoGpuContextVm();
                const unsigned ias = NativeAdrenoGpuContextInputBits();

                enuma_gpu_diag[0] = 7u;
                enuma_gpu_diag[1] = static_cast<uint32_t>(ctx_rc);
                enuma_gpu_diag[2] = ias;
                enuma_gpu_diag[3] = oas;
                const size_t sqe_payload_bytes =
                    sizeof(g_a650_sqe_fw) > 4u ? (sizeof(g_a650_sqe_fw) - 4u) : 0u;
                NativeAdrenoGpuBuffer gpu_bufs[GpuBufferCount] = {};
                static IOMemoryMap *g_nb_maps[3] = {nullptr, nullptr, nullptr};
                static volatile uint8_t *g_nb_cpu[3] = {nullptr, nullptr, nullptr};
                bool nb_wc_ok = false;
                if (ctx_rc == kIOReturnSuccess && gpu_ctx && vm && ias && sqe_payload_bytes &&
                    NativeAdrenoGpuContextBuffers(gpu_bufs) == kIOReturnSuccess &&
                    sqe_payload_bytes <= gpu_bufs[0].bytes) {
                    nb_wc_ok = true;
                    for (unsigned i = 0u; i < 3u; ++i) {
                        IODeviceMemory *m = IODeviceMemory::withRange(
                            static_cast<IOPhysicalAddress>(gpu_bufs[i].physical),
                            static_cast<IOByteCount>(gpu_bufs[i].bytes));
                        if (m) {
                            g_nb_maps[i] = m->map(kIOMapAnywhere | kIOMapWriteCombineCache);
                            m->release();
                        }
                        if (!g_nb_maps[i] || !g_nb_maps[i]->getVirtualAddress()) {
                            nb_wc_ok = false;
                            break;
                        }
                        g_nb_cpu[i] = reinterpret_cast<volatile uint8_t *>(
                            g_nb_maps[i]->getVirtualAddress());
                    }
                }
                if (!nb_wc_ok) {
                    printf("enuma gpu: gpu context bringup/wc-map failed rc=0x%x ias=%u\n",
                           static_cast<unsigned>(ctx_rc), ias);
                } else {
                    for (size_t i = 0u; i < sqe_payload_bytes; ++i) {
                        g_nb_cpu[0][i] = g_a650_sqe_fw[4u + i];
                    }
                    __asm__ volatile("dsb sy" ::: "memory");

                    static bool g_gpu_ifpc_enabled = false;
                    {
                        uint32_t ifpc_arg = 0u;
                        PE_parse_boot_argn("enuma-gpu-ifpc", &ifpc_arg, sizeof(ifpc_arg));
                        g_gpu_ifpc_enabled = (ifpc_arg != 0u);
                        enuma_gpu_ifpc_diag[0] = g_gpu_ifpc_enabled ? 1u : 0u;
                    }
                    const NativeAdrenoRingIo ring_io = {
                        .cookie = &g_gpu_win,
                        .write32 = [](void *c, uint32_t reg, uint32_t v) -> int {
                            return static_cast<MmioWindow *>(c)->write32(static_cast<size_t>(reg) * 4u, v);
                        },
                        .read32 = [](void *c, uint32_t reg, uint32_t *v) -> int {
                            return static_cast<MmioWindow *>(c)->read32(static_cast<size_t>(reg) * 4u, v);
                        },
                        .barrier = [](void *) -> int {
                            __asm__ volatile("dsb sy" ::: "memory");
                            return 0;
                        },
                        .fence_cookie = &g_gmu_win,
                        .fence_status = [](void *c, int clear, uint32_t *status) -> int {
                            if (!g_gpu_ifpc_enabled) {
                                *status = 0u;
                                return 0;
                            }
                            MmioWindow *gmu = static_cast<MmioWindow *>(c);
                            if (!gmu || !gmu->base) {
                                *status = 0u;
                                return 0;
                            }
                            uint32_t st = 0u;
                            int rc = gmu->read32(0x5010u * 4u, &st);
                            if (rc == 0 && clear && st != 0u) {
                                (void)gmu->write32(0x5011u * 4u, st);
                            }
                            *status = st;
                            return rc;
                        },
                    };
                    // Kernel buffers 0..2 are Normal non-cacheable for GPU and Write-Combine for CPU: ordering only.
                    const NativeAdrenoRingCache ring_cache = {
                        .cookie = nullptr,
                        .publish = [](void *, const volatile uint32_t *, size_t) -> int {
                            __asm__ volatile("dsb sy" ::: "memory");
                            return 0;
                        },
                        .acquire = [](void *, volatile uint32_t *, size_t) -> int {
                            __asm__ volatile("dsb sy" ::: "memory");
                            return 0;
                        },
                    };
                    static auto gpu_irq_handler = [](void *cookie) {
                        MmioWindow *win = static_cast<MmioWindow *>(cookie);
                        if (!win || !win->base) return;
                        // Hold GMU keepalive (SM8250 A650: 0x50c3) and wait for AO AHB fence clear (0x5010) when IFPC is active.
                        const bool ifpc_ka = g_gpu_ifpc_enabled && g_gmu_win.base != nullptr;
                        if (ifpc_ka) {
                            (void)g_gmu_win.write32(0x50c3u * 4u, 1u);
                            uint32_t fst = 0u;
                            bool cleared = false;
                            for (unsigned i = 0u; i < 100u; ++i) {
                                if (g_gmu_win.read32(0x5010u * 4u, &fst) == 0 && (fst & 1u) == 0u) {
                                    cleared = true;
                                    break;
                                }
                                IODelay(1u);
                            }
                            if (!cleared) {
                                enuma_gpu_ifpc_diag[3] = enuma_gpu_ifpc_diag[3] + 1u;
                            }
                        }
                        uint32_t status = 0u;
                        (void)win->read32(0x0201u * 4u, &status);
                        if (status) {
                            (void)win->write32(0x0037u * 4u, status);
                            __asm__ volatile("dsb sy" ::: "memory");
                            if (&native_adreno_gpu_interrupt)
                                native_adreno_gpu_interrupt(status);
                            enuma_gpu_busy_note_fence_irq();
                        }
                        if (ifpc_ka) {
                            (void)g_gmu_win.write32(0x50c3u * 4u, 0u);
                        }
                        g_gpu_irq_repeat = (status == g_gpu_irq_last && !(status & (1u << 20)))
                                               ? (g_gpu_irq_repeat + 1u)
                                               : 0u;
                        g_gpu_irq_last = status;
                        g_gpu_irq_seen = g_gpu_irq_seen | status;
                        g_gpu_irq_count = g_gpu_irq_count + 1u;
                        if (status & (1u << 9)) {
                            uint32_t m = 0u;
                            (void)win->read32(0x0038u * 4u, &m);
                            (void)win->write32(0x0038u * 4u, m & ~(1u << 9));
                            __asm__ volatile("dsb sy" ::: "memory");
                        }
                        if (g_gpu_irq_repeat > 100000u) {
                            (void)win->write32(0x0038u * 4u, 0u);
                            g_gpu_irq_masked = 1u;
                        }
                        thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_gpu_irq_count)));
                    };
                    g_clock = {
                        .cookie = nullptr,
                        .now_us = [](void *) -> uint64_t {
                            uint64_t ticks = 0, ns = 0;
                            clock_get_uptime(&ticks);
                            absolutetime_to_nanoseconds(ticks, &ns);
                            return ns / 1000ULL;
                        },
                        .idle = [](void *) -> int {
                            if (g_gpu_irq_attached && ml_get_interrupts_enabled() &&
                                !ml_at_interrupt_context() && get_preemption_level() == 0) {
                                const uint32_t before = __atomic_load_n(&g_gpu_irq_count, __ATOMIC_ACQUIRE);
                                assert_wait_timeout(
                                    reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_gpu_irq_count)),
                                    THREAD_UNINT, g_gpu_idle_timeout_us, NSEC_PER_USEC);
                                if (__atomic_load_n(&g_gpu_irq_count, __ATOMIC_ACQUIRE) != before) {
                                    clear_wait(current_thread(), THREAD_AWAKENED);
                                } else {
                                    thread_block(THREAD_CONTINUE_NULL);
                                }
                            } else {
                                IODelay(20u);
                            }
                            return 0;
                        },
                    };

                    const EnumaA650RegIo hw_io = {
                        .cookie = &g_gpu_win,
                        .write32 = [](void *c, uint32_t reg, uint32_t v) -> int {
                            return static_cast<MmioWindow *>(c)->write32(static_cast<size_t>(reg) * 4u, v);
                        },
                        .read32 = [](void *c, uint32_t reg, uint32_t *v) -> int {
                            return static_cast<MmioWindow *>(c)->read32(static_cast<size_t>(reg) * 4u, v);
                        },
                        .barrier = [](void *) -> int {
                            __asm__ volatile("dsb sy" ::: "memory");
                            return 0;
                        },
                        .sptprac_cookie = &ctx,
                        .sptprac_clk_ctl = [](void *c, int enable) {
                            uint32_t v = 0u;
                            if (gmu_io_read32(c, A650GmuCore, 0x0080u * 4u, &v) == 0) {
                                (void)gmu_io_write32(c, A650GmuCore, 0x0080u * 4u,
                                                     enable ? (v | 1u) : (v & ~1u));
                                __asm__ volatile("dsb sy" ::: "memory");
                            }
                        },
                    };
                    enuma_gpu_diag[0] = 72u;
                    EnumaA650HwInitOpts hw_opts = {};
                    enuma_a650_hw_init_default_opts(&hw_opts);
                    hw_opts.apriv = 1u;
                    if (enuma_llcc_diag[0] >= 2u && (enuma_llcc_diag[4] & 1u) != 0u) {
                        hw_opts.gpu_llc_scid = 12u;
                    }
                    EnumaA650HwInitResult hw_res = {};
                    const int hw_rc = enuma_a650_hw_init_regs(&hw_io, &hw_opts, &hw_res);
                    printf("enuma gpu: a650 hw_init rc=%d writes=%u fail_off=0x%x\n",
                           hw_rc, hw_res.writes, hw_res.fail_off);
                    uint32_t post_hw_rbbm = 0u, post_hw_gbif = 0u, post_gbif_cntl1 = 0u;
                    (void)g_gpu_win.read32(0x0210u * 4u, &post_hw_rbbm);
                    (void)g_gpu_win.read32(0x3c03u * 4u, &post_hw_gbif);
                    (void)g_gpu_win.read32(0x3c02u * 4u, &post_gbif_cntl1);
                    enuma_llcc_diag[6] = post_gbif_cntl1;
                    enuma_gpu_diag[1] = static_cast<uint32_t>(hw_rc);
                    enuma_gpu_diag[2] = hw_res.writes;
                    enuma_gpu_diag[3] = hw_res.stages_done;
                    enuma_gpu_diag[4] = post_hw_rbbm;
                    enuma_gpu_diag[5] = post_hw_gbif;
                    uint32_t irq_mask = 0u, st8_step = 0u;
                    IOReturn rc = (hw_rc == 0) ? g_irq.attach(&ring_io) : (st8_step = 1u, kIOReturnIOError);
                    if (rc == kIOReturnSuccess) { st8_step = 2u; rc = g_irq.programMask(&irq_mask); }
                    if (rc == kIOReturnSuccess) {
                        st8_step = 3u;
                        rc = g_ring.attach(&ring_io, &ring_cache,
                                           const_cast<uint8_t *>(g_nb_cpu[1]), gpu_bufs[1].bytes, GpuRingIova,
                                           const_cast<uint8_t *>(g_nb_cpu[2]), gpu_bufs[2].bytes, GpuMemptrsIova);
                    }
                    uint32_t init_fence = 0u;
                    if (rc == kIOReturnSuccess) {
                        st8_step = 4u;
                        (void)ring_io.write32(ring_io.cookie, A650_CP_SQE_INSTR_BASE,
                                              static_cast<uint32_t>(GpuSqeIova));
                        (void)ring_io.write32(ring_io.cookie, A650_CP_SQE_INSTR_BASE + 1u,
                                              static_cast<uint32_t>(GpuSqeIova >> 32));
                        (void)ring_io.write32(ring_io.cookie, A650_CP_SQE_CNTL, 1u);
                        const NativeAdrenoCpInitConfig cp_cfg = {
                            .sqe_iova = GpuSqeIova,
                            .pwrup_reglist_iova = 0u,
                            .sqe_base_programmed = true,
                        };
                        rc = g_cp_init.run(&ring_io, &g_ring, &cp_cfg, &init_fence, true);
                    }
                    if (rc == kIOReturnSuccess) {
                        enuma_gpu_diag[0] = 8u;
                        enuma_gpu_diag[1] = 0u;
                        enuma_gpu_diag[4] = init_fence;
                        uint32_t observed = 0u, rbbm_st = 0u, cp_fault = 0u;
                        const NativeAdrenoRingFence wrc =
                            g_ring.wait(init_fence, &g_clock, 500000u, &observed);
                        (void)g_gpu_win.read32(0x0210u * 4u, &rbbm_st);
                        (void)g_gpu_win.read32(0x0821u * 4u, &cp_fault);
                        enuma_gpu_diag[2] = static_cast<uint32_t>(wrc);
                        enuma_gpu_diag[3] = hw_res.stages_done;
                        enuma_gpu_diag[4] = observed;
                        enuma_gpu_diag[5] = rbbm_st;
                        enuma_gpu_diag2[0] = hw_res.stages_done;
                        enuma_gpu_diag2[1] = hw_res.writes;
                        enuma_gpu_diag2[2] = init_fence;
                        enuma_gpu_diag2[3] = observed;
                        enuma_gpu_diag2[4] = rbbm_st;
                        enuma_gpu_diag2[5] = cp_fault;
                        if (wrc != NativeAdrenoRingFenceComplete) {
                            rc = kIOReturnTimeout;
                        }
                    } else {
                        uint32_t rbbm_mask = 0u, rbbm_st = 0u;
                        (void)g_gpu_win.read32(0x0038u * 4u, &rbbm_mask);
                        (void)g_gpu_win.read32(0x0210u * 4u, &rbbm_st);
                        enuma_gpu_diag[0] = 8u;
                        enuma_gpu_diag[1] = static_cast<uint32_t>(rc);
                        enuma_gpu_diag[2] = st8_step;
                        enuma_gpu_diag[3] = (hw_rc != 0) ? hw_res.fail_off : hw_res.stages_done;
                        enuma_gpu_diag[4] = rbbm_mask;
                        enuma_gpu_diag[5] = rbbm_st;
                        uint32_t cp_am = 0u, c54 = 0u, rcmd = 0u, r1024 = 0u, r1028 = 0u;
                        (void)g_gpu_win.read32(0x0842u * 4u, &cp_am);
                        (void)ctx.win[A650GpuWinGpucc].read32(0x1054u, &c54);
                        (void)ctx.win[A650GpuWinGpucc].read32(0x101cu, &rcmd);
                        (void)ctx.win[A650GpuWinGpucc].read32(0x1024u, &r1024);
                        (void)ctx.win[A650GpuWinGpucc].read32(0x1028u, &r1028);
                        enuma_gpu_diag3[0] = rbbm_mask;
                        enuma_gpu_diag3[1] = cp_am;
                        enuma_gpu_diag3[2] = c54;
                        enuma_gpu_diag3[3] = rcmd;
                        enuma_gpu_diag3[4] = r1024;
                        enuma_gpu_diag3[5] = r1028;
                    }
                    if (rc == kIOReturnSuccess) {
                        // Load a650_zap via TZ PAS (pas_id=13) into pil_gpu_region@8681a000 and exit secure mode.
                        enuma_gpu_diag[0] = 9u;
                        enuma_gpu_diag[1] = 0u;
                        bool zap_ok = false;
                        int zap_rc = ENUMA_A650_ZAP_ERR_PARAM;
                        EnumaA650ZapResult zap_res = {};
                        NativeAdrenoRingFence sec_wrc = NativeAdrenoRingFenceTimeout;
                        {
                            MmioWindow zap_region;
                            DmaBuffer zap_meta;
                            if (zap_region.init(ENUMA_A650_ZAP_REGION_PHYS, ENUMA_A650_ZAP_REGION_SIZE) &&
                                zap_meta.alloc(ENUMA_A650_ZAP_MAX_META_BYTES)) {
                                EnumaA650ZapConfig zap_cfg = {};
                                zap_cfg.pas_id = ENUMA_A650_ZAP_PAS_ID;
                                zap_cfg.region_phys = ENUMA_A650_ZAP_REGION_PHYS;
                                zap_cfg.region_size = ENUMA_A650_ZAP_REGION_SIZE;
                                zap_cfg.region_va = reinterpret_cast<void *>(const_cast<uint8_t *>(zap_region.base));
                                zap_cfg.meta_va = reinterpret_cast<void *>(const_cast<uint32_t *>(zap_meta.mem.cpu));
                                zap_cfg.meta_size = zap_meta.mem.bytes;
                                zap_cfg.meta_phys = zap_meta.mem.iova;
                                EnumaA650ZapOps zap_ops = {};
                                zap_ops.delay_us = [](void *, uint32_t us) { IODelay(us); };
                                zap_rc = enuma_a650_zap_load_and_auth(
                                    g_a650_zap_fw, sizeof(g_a650_zap_fw), &zap_cfg, &zap_ops, &zap_res);
                                printf("enuma gpu: zap load rc=%d step=%d init=0x%llx mem=0x%llx auth=0x%llx\n",
                                       zap_rc, zap_res.step,
                                       static_cast<unsigned long long>(zap_res.init_r0),
                                       static_cast<unsigned long long>(zap_res.mem_r0),
                                       static_cast<unsigned long long>(zap_res.auth_r0));
                            } else {
                                printf("enuma gpu: zap map/meta alloc failed\n");
                            }
                            zap_meta.release();
                            zap_region.release();
                        }
                        if (zap_rc == ENUMA_A650_ZAP_OK) {
                            uint32_t sec_pkt[ENUMA_A650_ZAP_SECURE_MODE_PKT_WORDS] = {};
                            if (enuma_a650_build_set_secure_mode_pkt(sec_pkt, 2u, 0u) == 2) {
                                uint32_t sec_fence = 0u, sec_obs = 0u;
                                if (g_ring.submit(sec_pkt, 2u, &sec_fence) == kIOReturnSuccess) {
                                    sec_wrc = g_ring.wait(sec_fence, &g_clock, 500000u, &sec_obs);
                                    zap_ok = (sec_wrc == NativeAdrenoRingFenceComplete);
                                }
                            }
                        }
                        enuma_gpu_diag3[0] = static_cast<uint32_t>(zap_rc);
                        enuma_gpu_diag3[1] = static_cast<uint32_t>(zap_res.step);
                        enuma_gpu_diag3[2] = static_cast<uint32_t>(zap_res.init_r0);
                        enuma_gpu_diag3[3] = static_cast<uint32_t>(zap_res.mem_r0);
                        enuma_gpu_diag3[4] = static_cast<uint32_t>(zap_res.auth_r0);
                        enuma_gpu_diag3[5] = static_cast<uint32_t>(sec_wrc);
                        if (!zap_ok) {
                            rc = kIOReturnIOError;
                            enuma_gpu_diag[1] = static_cast<uint32_t>(rc);
                            enuma_gpu_diag[2] = static_cast<uint32_t>(zap_res.step);
                            enuma_gpu_diag[3] = static_cast<uint32_t>(zap_rc);
                            enuma_gpu_diag[4] = static_cast<uint32_t>(sec_wrc);
                        }
                        // Keep GMU OOB GPU_SET asserted (no IFPC runtime PM wake path yet, matching SM8250 reference).
                        if (rc == kIOReturnSuccess) {
                            uint32_t idle_us = 0u;
                            if (PE_parse_boot_argn("enuma-gpu-idle-us", &idle_us, sizeof(idle_us)) && idle_us > 0u) {
                                if (idle_us < 50u) idle_us = 50u;
                                if (idle_us > 2000u) idle_us = 2000u;
                                g_gpu_idle_timeout_us = idle_us;
                            }
                            uint32_t irq_rb = 0u;
                            uint64_t irq_router = ~0ULL;
                            const IOReturn irq_rc = armcpu_spi_attach(
                                32u + 300u, false, gpu_irq_handler, &g_gpu_win, &irq_rb, &irq_router);
                            g_gpu_irq_attached = (irq_rc == kIOReturnSuccess);
                            printf("enuma gpu: spi300 attach rc=0x%x rb=0x%x router=0x%llx\n",
                                   static_cast<unsigned>(irq_rc), irq_rb,
                                   static_cast<unsigned long long>(irq_router));
                            rc = g_submit.attach(vm, &g_ring);
                        }
                        if (rc == kIOReturnSuccess) {
                            g_gmu_win = ctx.win[A650GpuWinGmu];
                            ctx.win[A650GpuWinGmu] = MmioWindow{};
                            const NativeAdrenoTimeIo time_io = {
                                .cookie = &g_gmu_win,
                                .read32 = [](void *c, uint32_t byte_off, uint32_t *v) -> int {
                                    return static_cast<MmioWindow *>(c)->read32(static_cast<size_t>(byte_off), v);
                                },
                            };
                            rc = g_timer.attach(&time_io, NativeAdrenoTimeGmu);
                        }
                        if (rc == kIOReturnSuccess) {
                            g_dev_info = {};
                            g_dev_info.chip_id = 0x06050002u;
                            g_dev_info.gmem_bytes = 0x120000u;
                            g_dev_info.gmem_base = 0ULL;
                            g_dev_info.uche_trap_base = 0x0001fffffffff000ULL;
                            g_dev_info.va_start = GpuClientVaStart;
                            g_dev_info.va_size = (1ULL << ias) - GpuClientVaStart;
                            g_dev_info.highest_bank_bit = 16u;
                            g_dev_info.ubwc_swizzle = 0x6u;
                            g_dev_info.macrotile_mode = 1u;
                            g_dev_info.ubwc_version = 4u;
                            g_dev_info.flags = NativeAdrenoDeviceClientIova;
                            uint32_t gpu_wc = 1u;
                            PE_parse_boot_argn("enuma-gpu-wc", &gpu_wc, sizeof(gpu_wc));
                            native_adreno_wc_enabled = gpu_wc ? 1u : 0u;

                            // Boot-time bidirectional CPU<->GPU coherence probe (gates native_adreno_io_coherent).
                            uint32_t gpu_coh_arg = 1u;
                            PE_parse_boot_argn("enuma-gpu-coherent", &gpu_coh_arg, sizeof(gpu_coh_arg));
                            uint32_t coh_diag = 1u; // bit0: probed
                            if (gpu_coh_arg != 0u) {
                                NativeAdrenoMemory probe_mem;
                                uint64_t probe_iova = 0ULL, probe_handle = 0ULL;
                                if (probe_mem.allocate(4096u, oas, true, 4096u) == kIOReturnSuccess &&
                                    vm->findAddress(0u, 4096u, 4096u, &probe_iova) == kIOReturnSuccess &&
                                    vm->map(&probe_mem, 0u, probe_iova, 3u, 1u, 3u, &probe_handle) == kIOReturnSuccess) {
                                    volatile uint32_t *pva = static_cast<volatile uint32_t *>(probe_mem.mapping());
                                    if (pva) {
                                        // Initialize lines and flush so DDR starts with known sentinels.
                                        pva[0] = 0x11111111u;
                                        pva[16] = 0x22222222u;
                                        pva[32] = 0x33333333u;
                                        for (uint32_t off = 0; off < 256u; off += 64u) {
                                            __asm__ volatile("dc civac, %0" :: "r"(reinterpret_cast<uintptr_t>(pva) + off) : "memory");
                                        }
                                        __asm__ volatile("dsb sy" ::: "memory");

                                        // Test 1 (CPU->GPU): write 0x13572468 WITHOUT cache flush; CP_MEM_TO_MEM copies line0 -> line1.
                                        // Test 2 (GPU->CPU): warm line2 into CPU cache; CP_MEM_WRITE writes 0x24681357; read back WITHOUT invalidate.
                                        pva[0] = 0x13572468u;
                                        const uint32_t warm_l2 = pva[32];
                                        (void)warm_l2;
                                        __asm__ volatile("dmb ish" ::: "memory");

                                        const uint64_t src_iova = probe_iova;
                                        const uint64_t dst1_iova = probe_iova + 64ULL;
                                        const uint64_t dst2_iova = probe_iova + 128ULL;
                                        auto pm4_t7 = [](uint32_t op, uint32_t cnt) -> uint32_t {
                                            uint32_t h = (7u << 28) | ((op & 0x7Fu) << 16) | (cnt & 0x7FFFu);
                                            uint32_t p_op = __builtin_parity(op & 0x7Fu) ^ 1u;
                                            uint32_t p_cnt = __builtin_parity(cnt & 0x7FFFu) ^ 1u;
                                            return h | (p_op << 23) | (p_cnt << 15);
                                        };
                                        const uint32_t probe_pkts[] = {
                                            pm4_t7(0x73u, 5u), // CP_MEM_TO_MEM
                                            0u,
                                            static_cast<uint32_t>(dst1_iova & 0xFFFFFFFFu),
                                            static_cast<uint32_t>(dst1_iova >> 32),
                                            static_cast<uint32_t>(src_iova & 0xFFFFFFFFu),
                                            static_cast<uint32_t>(src_iova >> 32),
                                            pm4_t7(0x3Du, 3u), // CP_MEM_WRITE
                                            static_cast<uint32_t>(dst2_iova & 0xFFFFFFFFu),
                                            static_cast<uint32_t>(dst2_iova >> 32),
                                            0x24681357u,
                                        };
                                        uint32_t pfence = 0u, pobs = 0u;
                                        if (g_ring.submit(probe_pkts, static_cast<uint32_t>(sizeof(probe_pkts) / sizeof(probe_pkts[0])), &pfence) == kIOReturnSuccess &&
                                            g_ring.wait(pfence, &g_clock, 100000u, &pobs) == NativeAdrenoRingFenceComplete) {
                                            const uint32_t got_g2c = pva[32];
                                            __asm__ volatile("dc civac, %0; dsb sy" :: "r"(reinterpret_cast<uintptr_t>(pva) + 64u) : "memory");
                                            const uint32_t got_c2g = pva[16];
                                            if (got_c2g == 0x13572468u) coh_diag |= 2u;
                                            if (got_g2c == 0x24681357u) coh_diag |= 4u;
                                            if ((coh_diag & 6u) == 6u) {
                                                native_adreno_io_coherent = 1u;
                                                coh_diag |= 8u;
                                                if (&native_adreno_owned_coherent) {
                                                    uint32_t owned_coh = 1u;
                                                    (void)PE_parse_boot_argn("enuma-gpu-owned-coherent", &owned_coh, sizeof(owned_coh));
                                                    if (owned_coh != 0u) {
                                                        native_adreno_owned_coherent = 1u;
                                                        coh_diag |= 16u;
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    (void)vm->unmap(probe_handle);
                                }
                                if (probe_mem.backed()) {
                                    (void)probe_mem.release();
                                }
                            }
                            enuma_gpu_coherent_diag = coh_diag;
                            {
                                uint32_t tm2_en = 1u;
                                (void)PE_parse_boot_argn("enuma-gpu-tm2", &tm2_en, sizeof(tm2_en));
                                if (tm2_en != 0u) {
                                    auto smc4 = [](uint32_t fnid, uint32_t arginfo,
                                                   uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                                   int64_t *out_r0, uint64_t *out_r1) {
                                        for (unsigned tries = 0u; tries < 64u; ++tries) {
                                            register uint64_t x0 __asm__("x0") = fnid;
                                            register uint64_t x1 __asm__("x1") = arginfo;
                                            register uint64_t x2 __asm__("x2") = a0;
                                            register uint64_t x3 __asm__("x3") = a1;
                                            register uint64_t x4 __asm__("x4") = a2;
                                            register uint64_t x5 __asm__("x5") = a3;
                                            register uint64_t x6 __asm__("x6") = 0u;
                                            __asm__ volatile("smc #0"
                                                             : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
                                                               "+r"(x4), "+r"(x5), "+r"(x6)
                                                             :
                                                             : "x7", "x8", "x9", "x10", "x11", "x12",
                                                               "x13", "x14", "x15", "x16", "x17", "memory");
                                            const int64_t s0 = static_cast<int64_t>(x0);
                                            if (s0 == 1) {
                                                // SMCCC_RET_INTERRUPTED: resume with session id in x6.
                                                a0 = x6;
                                                continue;
                                            }
                                            if (s0 == -12) {
                                                spin_us(1000u);
                                                continue;
                                            }
                                            if (out_r0) *out_r0 = s0;
                                            if (out_r1) *out_r1 = x1;
                                            return;
                                        }
                                        if (out_r0) *out_r0 = -12;
                                        if (out_r1) *out_r1 = 0u;
                                    };
                                    int64_t r0 = -1;
                                    uint64_t r1 = 0u;
                                    smc4(0x42000601u, 0x01u, 0x02000c1bu, 0u, 0u, 0u, &r0, &r1);
                                    if (r0 == 0 && r1 != 0u) {
                                        native_adreno_cp_aperture[0] = static_cast<uint32_t>(r1);
                                        int64_t set_r0 = -1;
                                        uint64_t set_r1 = 0u;
                                        smc4(0x42000c1bu, 0x04u, 0xffff0000u, 0xffffffffu,
                                             0xffffffffu, 0xffffffffu, &set_r0, &set_r1);
                                        native_adreno_cp_aperture[1] = static_cast<uint32_t>(set_r0);
                                    } else {
                                        native_adreno_cp_aperture[0] = 0x80000000u | static_cast<uint32_t>(r0 & 0xFFFFu);
                                        native_adreno_cp_aperture[1] = 0xFFFFFFFFu;
                                    }
                                }
                            }
                            rc = native_adreno_publish(vm, &g_submit, &g_ring, &g_clock,
                                                       &g_timer, &g_dev_info, ias, oas);
                            printf("enuma gpu: cp_aperture avail=0x%x set=0x%x chk=0x%x mode=%u\n",
                                   native_adreno_cp_aperture[0], native_adreno_cp_aperture[1],
                                   native_adreno_cp_aperture[2], native_adreno_cp_aperture[3]);
                            enuma_gpu_diag[0] = 10u;
                            enuma_gpu_diag[1] = static_cast<uint32_t>(rc);
                            if (rc == kIOReturnSuccess) {
                                enuma_gpu_diag[5] = enuma_gpu_accelerator_publish();
                            }
                        }
                    }
                    printf("enuma gpu: native_adreno_publish rc=0x%x fence=%u ias=%u oas=%u\n",
                           static_cast<unsigned>(rc), init_fence, ias, oas);
                    if (enuma_gpu_diag[0] == 10u && rc == kIOReturnSuccess) {
                        uint32_t smmu_id1 = 0u;
                        size_t cb0_off = 0u;
                        if (g_smmu_win.read32(0x24u, &smmu_id1) == 0) {
                            const size_t pg = (smmu_id1 & (1u << 31)) ? 0x10000u : 0x1000u;
                            const unsigned n = (smmu_id1 >> 28) & 0x7u;
                            cb0_off = (static_cast<size_t>(1u) << (n + 1u)) * pg;
                        }
                        g_gmu_flush[0] = {reinterpret_cast<uintptr_t>(hfibuf.mem.cpu), hfibuf.mem.bytes};
                        g_gmu_flush_count = 1u;
                        g_gmu_flush_budget = 0u;
                        gmu_dev.io.cookie = &g_gmu_win;
                        gmu_dev.io.read32 = gmu_runtime_read32;
                        gmu_dev.io.write32 = gmu_runtime_write32;
                        gmu_dev.io.barrier = gmu_runtime_barrier;
                        gmu_dev.services.wait_us = gmu_runtime_wait_us;
                        // Release GMU_OOB_GPU_SET so subsequent runtime HFI_H2F_MSG_GX_BW_PERF_VOTE DCVS transitions are ACKed.
                        (void)A650GmuClearOobGpuSet(&gmu_dev);
                        if (g_gpu_ifpc_enabled) {
                            (void)g_gmu_win.write32(0x50c2u * 4u, 0x00004000u); // GMU_PWR_COL_INTER_FRAME_HYST
                            (void)g_gmu_win.write32(0x50c0u * 4u, 0x9c40401u);  // GMU_PWR_COL_INTER_FRAME_CTRL | IFPC_ENABLE
                            uint32_t ifpc_rb = 0u, pwr_st = 0u;
                            (void)g_gmu_win.read32(0x50c0u * 4u, &ifpc_rb);
                            (void)g_gmu_win.read32(0x50d0u * 4u, &pwr_st);
                            enuma_gpu_ifpc_diag[1] = ifpc_rb;
                            enuma_gpu_ifpc_diag[2] = pwr_st;
                            printf("enuma gpu: IFPC enabled (ctrl=0x%x pwr_st=0x%x)\n", ifpc_rb, pwr_st);
                        }
                        (void)g_gmu_win.write32(0x930eu * 4u, 0xff000000u);
                        {
                            uint32_t sel0 = 0u;
                            if (g_gmu_win.read32(0x5041u * 4u, &sel0) == 0) {
                                (void)g_gmu_win.write32(0x5041u * 4u, (sel0 & ~0xffu) | (1u << 5));
                            }
                        }
                        (void)g_gmu_win.write32(0x5040u * 4u, 1u);
                        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
                        ctx.pdc.release();

                        auto read_busy_xoclk = [&]() -> uint64_t {
                            uint32_t hi1 = 0u, lo = 0u, hi2 = 0u;
                            for (unsigned attempt = 0u; attempt < 4u; ++attempt) {
                                (void)g_gmu_win.read32(0x5045u * 4u, &hi1);
                                (void)g_gmu_win.read32(0x5044u * 4u, &lo);
                                (void)g_gmu_win.read32(0x5045u * 4u, &hi2);
                                if (hi1 == hi2) break;
                            }
                            return (static_cast<uint64_t>(hi2) << 32) | static_cast<uint64_t>(lo);
                        };
                        (void)read_busy_xoclk;
                        unsigned gpu_boost_ms = ENUMA_GPU_DCVS_BOOST_MS_DEFAULT;
                        PE_parse_boot_argn("enuma-gpu-dcvs-boost-ms", &gpu_boost_ms, sizeof(gpu_boost_ms));
                        unsigned gpu_idle_drop_ms = ENUMA_GPU_DCVS_DEEP_IDLE_MS_DEFAULT;
                        PE_parse_boot_argn("enuma-gpu-deep-idle-ms", &gpu_idle_drop_ms, sizeof(gpu_idle_drop_ms));
                        unsigned gpu_up_span = ENUMA_GPU_DCVS_UP_SPAN_DEFAULT;
                        PE_parse_boot_argn("enuma-gpu-dcvs-span", &gpu_up_span, sizeof(gpu_up_span));
                        unsigned gpu_legacy_touch_l6 = 0u;
                        PE_parse_boot_argn("enuma-gpu-touch-l6", &gpu_legacy_touch_l6, sizeof(gpu_legacy_touch_l6));
                        const bool legacy_touch_l6 = (gpu_legacy_touch_l6 != 0u);
                        struct enuma_gpu_dcvs_state dcvs_policy_st = {};
                        struct enuma_gpu_hurry_state hurry_st = {};
                        uint64_t last_seen_miss_ns = 0ULL;
                        uint32_t last_seen_flips = (&native_legacy_swapstat)
                            ? __atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) : 0u;
                        unsigned dcvs_min = 1u;
                        PE_parse_boot_argn("enuma-gpu-dcvs-min", &dcvs_min, sizeof(dcvs_min));
                        if (dcvs_min < 1u) dcvs_min = 1u;
                        if (dcvs_min > 7u) dcvs_min = 7u;
                        unsigned dcvs_active_min = 2u;
                        PE_parse_boot_argn("enuma-gpu-dcvs-active-min", &dcvs_active_min, sizeof(dcvs_active_min));
                        if (dcvs_active_min < 1u) dcvs_active_min = 1u;
                        if (dcvs_active_min > 7u) dcvs_active_min = 7u;
                        const uint64_t gpu_boost_ns = static_cast<uint64_t>(gpu_boost_ms) * 1000000ULL;
                        const uint64_t gpu_miss_boost_ns = 250ULL * 1000000ULL;
                        const uint64_t down_dwell_ns = 180ULL * 1000000ULL;
                        uint64_t wake_boost_until_ns = 0ULL;
                        uint64_t last_active_ns = 0ULL;
                        bool was_idle = true;

                        unsigned cur_perf = init_perf;
                        unsigned err_streak = 0u;
                        uint32_t switches_ok = 0u;
                        uint32_t switches_err = 0u;
                        bool dcvs_faulted = false;
                        uint64_t dcvs_backoff_until_ns = 0ULL;
                        const uint32_t dcvs_mode = fixed_perf ? 1u : 2u;
                        native_gpu_dcvs[0] = dcvs_mode;
                        native_gpu_dcvs[1] = cur_perf;
                        native_gpu_dcvs[2] = 0u;
                        native_gpu_dcvs[3] = 0u;
                        native_gpu_dcvs[4] = 0u;
                        auto read_cp_perfctr = [&](uint32_t lo_reg) -> uint64_t {
                            uint32_t hi1 = 0u, lo = 0u, hi2 = 0u;
                            for (unsigned attempt = 0u; attempt < 4u; ++attempt) {
                                (void)g_gpu_win.read32((lo_reg + 1u) * 4u, &hi1);
                                (void)g_gpu_win.read32(lo_reg * 4u, &lo);
                                (void)g_gpu_win.read32((lo_reg + 1u) * 4u, &hi2);
                                if (hi1 == hi2) break;
                            }
                            return (static_cast<uint64_t>(hi2) << 32) | static_cast<uint64_t>(lo);
                        };
                        uint64_t prev_cp0 = (!g_gpu_ifpc_enabled && g_gpu_win.base != nullptr) ? read_cp_perfctr(0x0400u) : 0ULL;
                        uint64_t prev_cp1 = (!g_gpu_ifpc_enabled && g_gpu_win.base != nullptr) ? read_cp_perfctr(0x0402u) : 0ULL;
                        uint32_t prev_venus_etb = 0u, prev_venus_ftb = 0u;
                        uint64_t venus_active_until_ns = 0ULL;
                        uint64_t prev_ticks = 0ULL, prev_ns = 0ULL;
                        clock_get_uptime(&prev_ticks);
                        absolutetime_to_nanoseconds(prev_ticks, &prev_ns);
                        const uint64_t dcvs_start_ns = prev_ns;
                        uint64_t last_diag_ns = prev_ns;
                        uint32_t sleep_ms = 8u;
                        struct enuma_kick_coalesce s_gpu_rekick = { 0u, ENUMA_KICK_REKICK_MAX_DEFAULT };
                        uint32_t pre_kick = __atomic_load_n(&g_gpu_dcvs_kick_seq, __ATOMIC_ACQUIRE);

                        for (;;) {
                            const uint32_t post_kick = __atomic_load_n(&g_gpu_dcvs_kick_seq, __ATOMIC_SEQ_CST);
                            if (enuma_governor_should_rekick(pre_kick, post_kick, &s_gpu_rekick)) {
                                pre_kick = post_kick;
                            } else {
                                if (ml_get_interrupts_enabled() && !ml_at_interrupt_context() &&
                                    get_preemption_level() == 0) {
                                    __atomic_store_n(&g_gpu_dcvs_sleeping, 1u, __ATOMIC_SEQ_CST);
                                    assert_wait_timeout(
                                        reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_gpu_dcvs_event)),
                                        THREAD_UNINT, sleep_ms, NSEC_PER_MSEC);
                                    if (__atomic_load_n(&g_gpu_dcvs_kick_seq, __ATOMIC_SEQ_CST) != post_kick) {
                                        clear_wait(current_thread(), THREAD_AWAKENED);
                                    } else {
                                        thread_block(THREAD_CONTINUE_NULL);
                                    }
                                    __atomic_store_n(&g_gpu_dcvs_sleeping, 0u, __ATOMIC_RELEASE);
                                } else {
                                    IOSleep(sleep_ms);
                                }
                                pre_kick = __atomic_load_n(&g_gpu_dcvs_kick_seq, __ATOMIC_ACQUIRE);
                            }
                            uint64_t cur_ticks = 0ULL, cur_ns = 0ULL;
                            clock_get_uptime(&cur_ticks);
                            absolutetime_to_nanoseconds(cur_ticks, &cur_ns);
                            const uint64_t delta_ns = (cur_ns > prev_ns) ? (cur_ns - prev_ns) : 0ULL;
                            prev_ns = cur_ns;
                            const volatile uint32_t *fp = (&enuma_adreno_ring0_fence_ptr)
                                ? __atomic_load_n(&enuma_adreno_ring0_fence_ptr, __ATOMIC_ACQUIRE) : nullptr;
                            const uint32_t ring_sub = (&enuma_adreno_ring0_submitted)
                                ? __atomic_load_n(&enuma_adreno_ring0_submitted, __ATOMIC_ACQUIRE) : 0u;
                            const bool ring_inflight = (fp != nullptr) &&
                                (ring_sub != __atomic_load_n(fp + 1, __ATOMIC_ACQUIRE));
                            uint32_t busy_permille = enuma_gpu_busy_sample_permille(cur_ns, delta_ns, ring_inflight);
                            if (!g_gpu_ifpc_enabled && g_gpu_win.base != nullptr) {
                                const uint64_t cur_cp0 = read_cp_perfctr(0x0400u);
                                const uint64_t cur_cp1 = read_cp_perfctr(0x0402u);
                                const uint64_t d0 = (cur_cp0 >= prev_cp0) ? (cur_cp0 - prev_cp0) : 0ULL;
                                const uint64_t d1 = (cur_cp1 >= prev_cp1) ? (cur_cp1 - prev_cp1) : 0ULL;
                                prev_cp0 = cur_cp0;
                                prev_cp1 = cur_cp1;
                                if (d0 > 0ULL) {
                                    uint64_t pm = (d1 * 1000ULL) / d0;
                                    if (pm > 1000ULL) pm = 1000ULL;
                                    busy_permille = static_cast<uint32_t>(pm);
                                }
                            }
                            const uint32_t cur_v_etb = (&enuma_venus_media_diag)
                                ? __atomic_load_n(&enuma_venus_media_diag[10], __ATOMIC_RELAXED) : 0u;
                            const uint32_t cur_v_ftb = (&enuma_venus_media_diag)
                                ? __atomic_load_n(&enuma_venus_media_diag[11], __ATOMIC_RELAXED) : 0u;
                            if (cur_v_etb != prev_venus_etb || cur_v_ftb != prev_venus_ftb) {
                                prev_venus_etb = cur_v_etb;
                                prev_venus_ftb = cur_v_ftb;
                                venus_active_until_ns = cur_ns + 350ULL * 1000000ULL;
                            }
                            const bool gpu_venus_playing = (cur_ns < venus_active_until_ns);
                            unsigned effective_min = dcvs_min;
                            uint32_t inflight = 0u;

                            if (!fixed_perf && !dcvs_faulted) {
                                const uint64_t last_touch_ns =
                                    __atomic_load_n(&enuma_last_touch_ns, __ATOMIC_ACQUIRE);
                                const uint64_t last_scroll_ns = (&enuma_last_scroll_ns != nullptr)
                                    ? __atomic_load_n(&enuma_last_scroll_ns, __ATOMIC_ACQUIRE) : 0ULL;
                                const uint64_t last_drag_ns = (&enuma_last_drag_ns != nullptr)
                                    ? __atomic_load_n(&enuma_last_drag_ns, __ATOMIC_ACQUIRE) : 0ULL;
                                const uint64_t launch_until_ns = (&enuma_launch_boost_until_ns != nullptr)
                                    ? __atomic_load_n(&enuma_launch_boost_until_ns, __ATOMIC_ACQUIRE) : 0ULL;
                                const uint64_t last_miss_ns = (&enuma_last_frame_miss_ns)
                                    ? __atomic_load_n(&enuma_last_frame_miss_ns, __ATOMIC_ACQUIRE) : 0ULL;
                                const bool ui_ready =
                                    (&native_legacy_swapstat) &&
                                    (__atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) >= 15u);
                                const bool gpu_bcl_boost_ok =
                                    (!(&enuma_bcl_allow_boost)) ||
                                    (__atomic_load_n(&enuma_bcl_allow_boost, __ATOMIC_ACQUIRE) != 0u);
                                const bool gpu_thermal_boost_ok =
                                    ((!(&enuma_thermal_allow_boost)) ||
                                     (__atomic_load_n(&enuma_thermal_allow_boost, __ATOMIC_ACQUIRE) != 0u)) &&
                                    gpu_bcl_boost_ok;
                                const bool boot_boost_active = gpu_thermal_boost_ok &&
                                    (cur_ns >= dcvs_start_ns && (cur_ns - dcvs_start_ns) < 45000000000ULL);
                                const bool launch_keep_awake = gpu_thermal_boost_ok && ui_ready &&
                                    (launch_until_ns != 0ULL) && (cur_ns < launch_until_ns);
                                const uint64_t wi_ovr_ns = (&enuma_wi_overrun_until_ns)
                                    ? __atomic_load_n(&enuma_wi_overrun_until_ns, __ATOMIC_ACQUIRE) : 0ULL;
                                const bool wi_overrun_active =
                                    gpu_thermal_boost_ok && ui_ready && (wi_ovr_ns != 0ULL) && (cur_ns < wi_ovr_ns);
                                inflight =
                                    __atomic_load_n(&native_adreno_metal_diag.inflight, __ATOMIC_RELAXED) |
                                    (ring_inflight ? 1u : 0u);
                                const bool touch_boost_active =
                                    gpu_thermal_boost_ok && ui_ready && (gpu_boost_ms > 0u) && (last_touch_ns != 0ULL) &&
                                    (cur_ns <= last_touch_ns || (cur_ns - last_touch_ns) <= gpu_boost_ns);
                                const bool scroll_active =
                                    gpu_thermal_boost_ok && ui_ready && (gpu_boost_ms > 0u) && (last_scroll_ns != 0ULL) &&
                                    (cur_ns <= last_scroll_ns || (cur_ns - last_scroll_ns) <= gpu_boost_ns);
                                const bool drag_boost_active =
                                    gpu_thermal_boost_ok && ui_ready && (last_drag_ns != 0ULL) &&
                                    (cur_ns <= last_drag_ns ||
                                     (cur_ns - last_drag_ns) <= static_cast<uint64_t>(ENUMA_HYPEROS_DRAG_MS) * 1000000ULL);
                                const bool touch_grace_3s =
                                    gpu_thermal_boost_ok && ui_ready && (last_touch_ns != 0ULL) &&
                                    (cur_ns <= last_touch_ns || (cur_ns - last_touch_ns) <= 3000ULL * 1000000ULL);
                                /* #77/Wave9: Keep 3s scroll inertia unthrottled; only suppress untouched steady video. */
                                const bool suppress_video_boost = gpu_venus_playing && !touch_grace_3s;
                                const bool allow_heavy_video_boost = (busy_permille >= 650u);
                                const bool gpu_actually_busy = (busy_permille >= 40u) || (inflight > 0u);
                                const bool miss_boost_active = gpu_actually_busy &&
                                    (!suppress_video_boost || allow_heavy_video_boost) && (
                                    wi_overrun_active ||
                                    (gpu_thermal_boost_ok && ui_ready && (last_miss_ns != 0ULL) &&
                                    (cur_ns <= last_miss_ns || (cur_ns - last_miss_ns) <= gpu_miss_boost_ns)));
                                const uint64_t act_frame_ns = (&enuma_active_frame_ns)
                                    ? __atomic_load_n(&enuma_active_frame_ns, __ATOMIC_ACQUIRE) : 0ULL;
                                const bool flip_active = ui_ready && (act_frame_ns != 0ULL) &&
                                    (cur_ns <= act_frame_ns || (cur_ns - act_frame_ns) <= 350ULL * 1000000ULL);

                                const uint64_t disp_wait_until_ns =
                                    __atomic_load_n(&enuma_gpu_disp_wait_ns, __ATOMIC_ACQUIRE);
                                const bool disp_wait_boost = !suppress_video_boost &&
                                    (busy_permille >= 100u || inflight > 0u) &&
                                    gpu_thermal_boost_ok && (disp_wait_until_ns != 0ULL) && (cur_ns < disp_wait_until_ns);
                                if (boot_boost_active || (legacy_touch_l6 ? touch_boost_active : (scroll_active || drag_boost_active)) ||
                                    launch_keep_awake || miss_boost_active || disp_wait_boost) {
                                    last_active_ns = cur_ns;
                                }
                                const bool active_window =
                                    (gpu_boost_ms > 0u) && (last_active_ns != 0ULL) &&
                                    (cur_ns <= last_active_ns || (cur_ns - last_active_ns) <= gpu_boost_ns);
                                effective_min = (active_window && dcvs_active_min > dcvs_min)
                                    ? dcvs_active_min : dcvs_min;

                                // Idle -> active immediate wake boost (180ms @ lvl 7) to avoid cold-start ramp.
                                if (was_idle && !suppress_video_boost && busy_permille >= 120u && gpu_thermal_boost_ok) {
                                    wake_boost_until_ns = cur_ns + 180ULL * 1000000ULL;
                                }
                                was_idle = (busy_permille < 20u && inflight == 0u);
                                const bool wake_boost_active = !suppress_video_boost && gpu_thermal_boost_ok && (cur_ns < wake_boost_until_ns);

                                /* Wave 13 P1-5: Shift 0 for normal completed frames and 1 for late frames. */
                                const bool hurry_screen_off = (&enuma_bl_diag != nullptr) &&
                                    (__atomic_load_n(&enuma_bl_diag[3], __ATOMIC_RELAXED) == 0u) &&
                                    (__atomic_load_n(&enuma_bl_diag[5], __ATOMIC_RELAXED) == 0u);
                                const uint32_t cur_flips = (&native_legacy_swapstat)
                                    ? __atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) : last_seen_flips;
                                const uint32_t delta_flips = cur_flips - last_seen_flips;
                                last_seen_flips = cur_flips;
                                const bool miss_arrived = (last_miss_ns != 0ULL && last_miss_ns != last_seen_miss_ns);
                                if (miss_arrived) {
                                    last_seen_miss_ns = last_miss_ns;
                                }
                                if (hurry_screen_off || (suppress_video_boost && !allow_heavy_video_boost) ||
                                    delta_ns > 500000000ULL) {
                                    enuma_gpu_hurry_reset_window(&hurry_st);
                                } else if (miss_arrived) {
                                    (void)enuma_gpu_hurry_note_frames(
                                        &hurry_st, cur_ns, delta_flips > 0u ? (delta_flips - 1u) : 0u, true);
                                } else if (delta_flips > 0u) {
                                    (void)enuma_gpu_hurry_note_frames(&hurry_st, cur_ns, delta_flips, false);
                                }
                                const bool hurry_boost_active = gpu_actually_busy &&
                                    (!suppress_video_boost || allow_heavy_video_boost) &&
                                    enuma_gpu_hurry_active(&hurry_st, cur_ns, gpu_thermal_boost_ok);

                                const uint64_t gpu_idle_drop_ns = static_cast<uint64_t>(gpu_idle_drop_ms) * 1000000ULL;
                                const uint64_t idle_elapsed_ns = (last_active_ns == 0ULL)
                                    ? gpu_idle_drop_ns
                                    : ((cur_ns > last_active_ns) ? (cur_ns - last_active_ns) : 0ULL);
                                struct enuma_gpu_dcvs_inputs dcvs_in = {};
                                dcvs_in.cur_perf = cur_perf;
                                dcvs_in.dcvs_min = dcvs_min;
                                dcvs_in.effective_min = effective_min;
                                dcvs_in.busy_pm = busy_permille;
                                dcvs_in.inflight = inflight;
                                dcvs_in.up_span = gpu_up_span;
                                dcvs_in.delta_ns = delta_ns;
                                dcvs_in.down_dwell_ns = down_dwell_ns;
                                dcvs_in.idle_drop_ns = gpu_idle_drop_ns;
                                dcvs_in.idle_elapsed_ns = idle_elapsed_ns;
                                dcvs_in.ui_ready = ui_ready;
                                dcvs_in.boot_boost = boot_boost_active;
                                dcvs_in.touch_boost = touch_boost_active;
                                dcvs_in.miss_boost = miss_boost_active;
                                dcvs_in.disp_wait_boost = disp_wait_boost;
                                dcvs_in.wake_boost = wake_boost_active;
                                dcvs_in.hurry_boost = hurry_boost_active;
                                dcvs_in.flip_active = flip_active;
                                dcvs_in.idle_drop_enabled = (gpu_idle_drop_ms > 0u);
                                dcvs_in.scroll_active = scroll_active;
                                dcvs_in.drag_boost = drag_boost_active;
                                dcvs_in.launch_keep_awake = launch_keep_awake;
                                dcvs_in.legacy_touch_l6 = legacy_touch_l6;
                                dcvs_in.thermal_cap = (&enuma_thermal_gpu_cap)
                                    ? __atomic_load_n(&enuma_thermal_gpu_cap, __ATOMIC_ACQUIRE) : 0u;
                                dcvs_in.bcl_cap = (&enuma_bcl_gpu_cap)
                                    ? __atomic_load_n(&enuma_bcl_gpu_cap, __ATOMIC_ACQUIRE) : 0u;
                                unsigned target_perf = enuma_gpu_dcvs_eval_target(&dcvs_policy_st, &dcvs_in);
                                /* Cap pure hurry_boost to L6 when GPU is light (<35% busy) to avoid L7 thermal soak. */
                                if (hurry_boost_active && !boot_boost_active && !miss_boost_active &&
                                    !wake_boost_active && busy_permille < 350u && target_perf > 6u) {
                                    target_perf = 6u;
                                }
                                /* #77/Wave9: Cap untouched steady video playback GPU to L6 (587 MHz) to avoid L7 cliff while keeping danmaku/1080p smooth. */
                                if (suppress_video_boost && target_perf > 6u) {
                                    target_perf = 6u;
                                }
                                if (target_perf != cur_perf && cur_ns >= dcvs_backoff_until_ns) {
                                    A650GmuGxResult dcvs_res;
                                    memset(&dcvs_res, 0, sizeof(dcvs_res));
                                    const A650GmuStatus dcvs_rc = A650GmuSetPerf(&gmu_dev, target_perf, &dcvs_res);
                                    if (dcvs_rc == A650GmuSuccess) {
                                        cur_perf = target_perf;
                                        ++switches_ok;
                                        err_streak = 0u;
                                        dcvs_backoff_until_ns = 0ULL;
                                    } else {
                                        ++switches_err;
                                        ++err_streak;
                                        native_gpu_dcvs[5] = static_cast<uint32_t>(dcvs_rc);
                                        native_gpu_dcvs[6] = static_cast<uint32_t>(dcvs_res.vote_status);
                                        native_gpu_dcvs[7] = dcvs_res.vote_error;
                                        {
                                            uint32_t pwr_st = 0u, intr_info = 0u;
                                            (void)g_gmu_win.read32(0x50d0u * 4u, &pwr_st);
                                            (void)g_gmu_win.read32(0x5192u * 4u, &intr_info);
                                            volatile uint32_t *m = hfibuf.mem.cpu;
                                            native_gpu_dcvs[8] = (m[6 + 10] << 16) | (m[6 + 11] & 0xFFFFu);
                                            native_gpu_dcvs[9] = (m[18 + 10] << 16) | (m[18 + 11] & 0xFFFFu);
                                            native_gpu_dcvs[10] = pwr_st;
                                            native_gpu_dcvs[11] = intr_info;
                                        }
                                        const bool fatal_rc =
                                            (dcvs_rc == A650GmuFault) ||
                                            (dcvs_rc == A650GmuPoisoned) ||
                                            (dcvs_rc == A650GmuProtocolError);
                                        if (fatal_rc && err_streak >= 5u) {
                                            dcvs_faulted = true;
                                        } else {
                                            uint64_t backoff_ms = 64ULL;
                                            const unsigned shift = (err_streak > 1u)
                                                ? ((err_streak - 1u < 5u) ? (err_streak - 1u) : 5u)
                                                : 0u;
                                            backoff_ms <<= shift;
                                            if (backoff_ms > 2000ULL) backoff_ms = 2000ULL;
                                            uint64_t err_ticks = 0ULL, err_ns = 0ULL;
                                            clock_get_uptime(&err_ticks);
                                            absolutetime_to_nanoseconds(err_ticks, &err_ns);
                                            dcvs_backoff_until_ns = err_ns + backoff_ms * 1000000ULL;
                                        }
                                    }
                                }
                            }
                            native_gpu_dcvs[0] = dcvs_mode;
                            native_gpu_dcvs[1] = cur_perf;
                            native_gpu_dcvs[2] = busy_permille;
                            native_gpu_dcvs[3] = switches_ok;
                            native_gpu_dcvs[4] = switches_err;
                            enuma_gpu_run_pending_purge();
                            const bool gpu_screen_off = (&enuma_bl_diag != nullptr) &&
                                (__atomic_load_n(&enuma_bl_diag[3], __ATOMIC_RELAXED) == 0u) &&
                                (__atomic_load_n(&enuma_bl_diag[5], __ATOMIC_RELAXED) == 0u);
                            sleep_ms = (gpu_screen_off && inflight == 0u)
                                ? 2000u
                                : ((cur_perf > effective_min || busy_permille >= 20u || inflight > 0u) ? 8u : 50u);

                            if (gpu_screen_off && inflight == 0u) continue;
                            if (cur_ns <= last_diag_ns || (cur_ns - last_diag_ns) < 1000000000ULL) continue;
                            last_diag_ns = cur_ns;
                            const uint32_t mt = native_adreno_metal_diag.marks_total;
                            const uint32_t lm = mt ? native_adreno_metal_diag.marks[(mt - 1u) & 15u] : 0u;
                            uint32_t rbbm_st = 0u, cp_rptr = 0u, cp_wptr = 0u, cb0_fsr = 0u;
                            (void)g_gpu_win.read32(0x0210u * 4u, &rbbm_st);
                            (void)g_gpu_win.read32(0x0806u * 4u, &cp_rptr);
                            (void)g_gpu_win.read32(0x0807u * 4u, &cp_wptr);
                            if (cb0_off && cb0_off + 0x70u <= g_smmu_win.bytes) {
                                (void)g_smmu_win.read32(cb0_off + 0x58u, &cb0_fsr);
                                /* ARM SMMUv2 CBn_FSR bits [10:9] = FORMAT (0x400 = AArch64), NOT a fault. */
                                const uint32_t fault_bits = cb0_fsr & ~0x600u;
                                if (fault_bits != 0u) {
                                    uint32_t far_lo = 0u, far_hi = 0u, syn0 = 0u, syn1 = 0u;
                                    (void)g_smmu_win.read32(cb0_off + 0x60u, &far_lo);
                                    (void)g_smmu_win.read32(cb0_off + 0x64u, &far_hi);
                                    (void)g_smmu_win.read32(cb0_off + 0x68u, &syn0);
                                    (void)g_smmu_win.read32(cb0_off + 0x6cu, &syn1);
                                    enuma_gpu_smmu_fault[0] = far_lo;
                                    enuma_gpu_smmu_fault[1] = far_hi;
                                    enuma_gpu_smmu_fault[2] = syn0;
                                    enuma_gpu_smmu_fault[3] = syn1;
                                } else {
                                    cb0_fsr = 0u;
                                    enuma_gpu_smmu_fault[0] = 0u;
                                    enuma_gpu_smmu_fault[1] = 0u;
                                    enuma_gpu_smmu_fault[2] = 0u;
                                    enuma_gpu_smmu_fault[3] = 0u;
                                }
                            }
                            enuma_gpu_diag2[0] = ((native_adreno_metal_diag.name_reads & 0xffu) << 24) |
                                                 ((native_adreno_metal_diag.opens & 0xffu) << 16) |
                                                 ((native_adreno_metal_diag.busy & 0xffu) << 8) |
                                                 (native_adreno_metal_diag.foreign_opens & 0xffu);
                            enuma_gpu_diag2[1] = native_adreno_metal_diag.calls;
                            enuma_gpu_diag2[2] = ((native_adreno_metal_diag.inflight & 0xffffu) << 16) |
                                                 (native_adreno_metal_diag.last_selector & 0xffffu);
                            enuma_gpu_diag2[3] = native_adreno_metal_diag.last_status;
                            enuma_gpu_diag2[4] = ((mt & 0xffffu) << 16) | (lm & 0xffffu);
                            enuma_gpu_diag2[5] = g_gpu_irq_count;
                            enuma_gpu_diag3[0] = g_gpu_irq_seen;
                            if (g_gpu_irq_seen & (1u << 9)) {
                                uint32_t cp_ist = 0u, cp_prot = 0u, cp_flt = 0u, ib1_rem = 0u, sqe_op = 0u;
                                (void)g_gpu_win.read32(0x0823u * 4u, &cp_ist);
                                (void)g_gpu_win.read32(0x0824u * 4u, &cp_prot);
                                (void)g_gpu_win.read32(0x0821u * 4u, &cp_flt);
                                (void)g_gpu_win.read32(0x092au * 4u, &ib1_rem);
                                (void)g_gpu_win.write32(0x0908u * 4u, 1u);
                                __asm__ volatile("dsb sy" ::: "memory");
                                (void)g_gpu_win.read32(0x0909u * 4u, &sqe_op);
                                enuma_gpu_diag3[1] = cp_ist;
                                enuma_gpu_diag3[2] = cp_prot;
                                enuma_gpu_diag3[3] = cp_flt;
                                enuma_gpu_diag3[4] = sqe_op;
                                enuma_gpu_diag3[5] = ((cp_rptr & 0xffffu) << 16) | (ib1_rem & 0xffffu);
                            } else {
                                enuma_gpu_diag3[1] = cb0_fsr;
                                enuma_gpu_diag3[2] = ((native_adreno_mount_fail[0] & 0xffu) << 24) |
                                                     ((native_adreno_mount_fail[3] & 0xffu) << 16) |
                                                     ((native_adreno_metal_diag.chk_macf & 0xffu) << 8) |
                                                     (native_adreno_metal_diag.chk_res & 0xffu);
                                enuma_gpu_diag3[3] = native_adreno_mount_fail[1];
                                enuma_gpu_diag3[4] = rbbm_st;
                                enuma_gpu_diag3[5] = ((cp_rptr & 0xffffu) << 16) | (cp_wptr & 0xffffu);
                            }
                        }
                    }
                }
            }
        }
    }

    g_gmu_flush_count = 0;
    if (cold_rc != A650GmuSuccess) {
        hfibuf.release();
        logbuf.release();
        debugbuf.release();
        dummy.release();
        icache.release();
    }
    for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
    ctx.pdc.release();
}

}  // namespace

extern "C" void enuma_gpu_dcvs_kick(void) {
    __atomic_fetch_add(&g_gpu_dcvs_kick_seq, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_gpu_dcvs_sleeping, __ATOMIC_SEQ_CST) != 0u) {
        thread_wakeup_one(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_gpu_dcvs_event)));
    }
}

extern "C" void enuma_gpu_start(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("enuma-gpu", &mode, sizeof(mode)) || mode < 1u)
        return;
    static uint32_t s_gpu_started = 0u;
    if (__atomic_exchange_n(&s_gpu_started, 1u, __ATOMIC_ACQ_REL) != 0u)
        return;
    thread_t th = nullptr;
    if (kernel_thread_start(gpu_stage1_thread, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
    } else {
        printf("enuma gpu: failed to start stage1 thread\n");
    }
}
