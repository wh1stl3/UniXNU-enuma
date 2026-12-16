// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real hardware RTC driver for Qualcomm PM8150 SPMI RTC (PPID 0x060) on enuma (SM8250-AC).
// Hardware RTC is strictly read-only (never writes 0x40..0x43); wall-clock adjustments are
// tracked via a signed offset persisted asynchronously to /private/var/db/unixnu-rtc-offset.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <sys/fcntl.h>
#include <sys/mount.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "EnumaRtcCore.h"
}

// SM8250 SPMI Arbiter v5 register windows (verified against fdt-live.dts).
#define ENUMA_SPMI_CORE_PHYS        0x0C440000ULL
#define ENUMA_SPMI_CORE_SIZE        0x00001100ULL
#define ENUMA_SPMI_CNFG_PHYS        0x0C40A000ULL
#define ENUMA_SPMI_CNFG_SIZE        0x00026000ULL
#define ENUMA_SPMI_OBSRVR_PHYS      0x0E600000ULL
#define ENUMA_SPMI_OBSRVR_SIZE      0x00100000ULL

#define SPMI_CORE_FEATURES_OFF      0x004u
#define SPMI_CNFG_OWNER_OFF         0x700u
#define SPMI_APID_MAP_OFF           0x900u
#define SPMI_APID_MAX               512u
#define SPMI_OBSRVR_STRIDE          0x80u
#define SPMI_OP_EXT_READL           1u

namespace {

static IOLock *g_spmi_lock = nullptr;
static IOLock *g_save_lock = nullptr;
static IOMemoryDescriptor *g_obs_desc = nullptr;
static IOMemoryMap *g_obs_map = nullptr;
static volatile uint32_t *g_obs_va = nullptr;

static int32_t  g_apid = -1;
static int32_t  g_ee = -1;
static uint32_t g_ctrl = 0u;
static uint32_t g_last_raw = 0u;
static int64_t  g_offset = 0;
static uint32_t g_restored = 0u;
static uint32_t g_saves = 0u;
static uint32_t g_errs = 0u;
static uint32_t g_save_req_seq = 0u;
static uint32_t g_save_done_seq = 0u;
static int      g_save_event = 0;

static inline uint32_t rtc_mmio_rd(volatile uint32_t *base, uint32_t off)
{
    return base[off / 4u];
}

static inline void rtc_mmio_wr(volatile uint32_t *base, uint32_t off, uint32_t val)
{
    base[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

// Caller must hold g_spmi_lock.
static int spmi_obs_read_byte_locked(void *, uint8_t reg, uint8_t *out)
{
    if (g_apid < 0 || !g_obs_va || !out)
        return -1;
    const uint32_t base = static_cast<uint32_t>(g_apid) * SPMI_OBSRVR_STRIDE;
    const uint32_t cmd = (SPMI_OP_EXT_READL << 27) | (static_cast<uint32_t>(reg) << 4);
    rtc_mmio_wr(g_obs_va, base + 0x00u, cmd);
    for (unsigned i = 0u; i < 200u; ++i) {
        const uint32_t st = rtc_mmio_rd(g_obs_va, base + 0x08u);
        if (st & 1u) {
            if (st & 0x0Eu)
                return -1;
            *out = static_cast<uint8_t>(rtc_mmio_rd(g_obs_va, base + 0x18u) & 0xFFu);
            return 0;
        }
        IODelay(5);
    }
    return -1;
}

static bool read_raw_and_ctrl(uint32_t *out_raw, uint32_t *out_ctrl)
{
    if (!g_spmi_lock || g_apid < 0 || !g_obs_va)
        return false;

    IOLockLock(g_spmi_lock);
    uint8_t ctrl_byte = 0u;
    if (out_ctrl) {
        if (spmi_obs_read_byte_locked(nullptr, ENUMA_PMIC_RTC_CTRL, &ctrl_byte) == 0)
            *out_ctrl = static_cast<uint32_t>(ctrl_byte);
    }
    uint32_t raw = 0u;
    const int rc = enuma_rtc_double_read_raw(spmi_obs_read_byte_locked, nullptr, &raw);
    IOLockUnlock(g_spmi_lock);

    if (rc != 0) {
        __atomic_add_fetch(&g_errs, 1u, __ATOMIC_RELAXED);
        return false;
    }

    __atomic_store_n(&g_last_raw, raw, __ATOMIC_RELEASE);
    if (out_raw)
        *out_raw = raw;
    return true;
}

static bool init_spmi_rtc()
{
    IOMemoryDescriptor *coreDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CORE_PHYS, ENUMA_SPMI_CORE_SIZE, kIODirectionInOut);
    IOMemoryMap *coreMap = coreDesc ? coreDesc->map(kIOMapInhibitCache) : nullptr;
    if (!coreMap) {
        OSSafeReleaseNULL(coreDesc);
        return false;
    }

    IOMemoryDescriptor *cnfgDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CNFG_PHYS, ENUMA_SPMI_CNFG_SIZE, kIODirectionInOut);
    IOMemoryMap *cnfgMap = cnfgDesc ? cnfgDesc->map(kIOMapInhibitCache) : nullptr;

    auto *core = reinterpret_cast<volatile uint32_t *>(coreMap->getVirtualAddress());
    auto *cnfg = cnfgMap ? reinterpret_cast<volatile uint32_t *>(cnfgMap->getVirtualAddress()) : nullptr;

    uint32_t max_apids = rtc_mmio_rd(core, SPMI_CORE_FEATURES_OFF) & 0x7FFu;
    if (max_apids == 0u || max_apids > SPMI_APID_MAX)
        max_apids = SPMI_APID_MAX;

    int32_t found_apid = -1;
    int32_t found_ee = -1;
    bool found_ee0 = false;

    for (uint32_t apid = 0u; apid < max_apids; ++apid) {
        const uint32_t val = rtc_mmio_rd(core, SPMI_APID_MAP_OFF + apid * 4u);
        if (!val)
            continue;
        const uint32_t ppid = (val >> 8) & 0xFFFu;
        if (ppid != ENUMA_PPID_RTC_RW)
            continue;
        const uint32_t ee = cnfg ? (rtc_mmio_rd(cnfg, SPMI_CNFG_OWNER_OFF + apid * 4u) & 0x7u) : 0u;
        const bool is_ee0 = (ee == 0u);
        if (found_apid < 0 || (!found_ee0 && is_ee0)) {
            found_apid = static_cast<int32_t>(apid);
            found_ee = static_cast<int32_t>(ee);
            found_ee0 = is_ee0;
        }
    }

    OSSafeReleaseNULL(cnfgMap);
    OSSafeReleaseNULL(cnfgDesc);
    OSSafeReleaseNULL(coreMap);
    OSSafeReleaseNULL(coreDesc);

    if (found_apid < 0)
        return false;

    g_obs_desc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_OBSRVR_PHYS, ENUMA_SPMI_OBSRVR_SIZE, kIODirectionInOut);
    g_obs_map = g_obs_desc ? g_obs_desc->map(kIOMapInhibitCache) : nullptr;
    if (!g_obs_map) {
        OSSafeReleaseNULL(g_obs_desc);
        return false;
    }

    g_obs_va = reinterpret_cast<volatile uint32_t *>(g_obs_map->getVirtualAddress());
    g_apid = found_apid;
    g_ee = found_ee;
    return g_obs_va != nullptr;
}

// Persist signed offset to /private/var/db/unixnu-rtc-offset using strictly
// vnode_lookup / vn_rdwr / vnode_setattr / VNOP_FSYNC / vnode_put (never vnode_open/vnode_close).
static bool persist_offset_to_vfs(int64_t offset_secs)
{
    char buf[ENUMA_RTC_OFFSET_BUF_CAP];
    const size_t len = enuma_rtc_format_offset(offset_secs, buf, sizeof(buf));
    if (len == 0u)
        return false;

    vfs_context_t ctx = vfs_context_current();
    if (!ctx)
        return false;

    vnode_t vp = NULLVP;
    errno_t err = vnode_lookup(ENUMA_RTC_OFFSET_PATH, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
    if (err != 0 || vp == NULLVP)
        return false;

    bool ok = false;
    if (vnode_vtype(vp) == VREG) {
        int resid = 0;
        err = vn_rdwr(UIO_WRITE, vp, reinterpret_cast<caddr_t>(buf),
                      static_cast<int>(len), 0, UIO_SYSSPACE, IO_NOAUTH,
                      vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
        if (err == 0 && resid == 0) {
            struct vnode_attr va;
            VATTR_INIT(&va);
            VATTR_SET(&va, va_data_size, static_cast<uint64_t>(len));
            (void)vnode_setattr(vp, &va, ctx);
            if (VNOP_FSYNC(vp, MNT_WAIT, ctx) == 0)
                ok = true;
        }
    }

    (void)vnode_put(vp);
    return ok;
}

static void rtc_persist_worker(void *, wait_result_t)
{
    for (;;) {
        IOLockLock(g_save_lock);
        while (__atomic_load_n(&g_save_req_seq, __ATOMIC_ACQUIRE) == g_save_done_seq) {
            (void)IOLockSleep(g_save_lock, &g_save_event, THREAD_UNINT);
        }
        const uint32_t target_seq = __atomic_load_n(&g_save_req_seq, __ATOMIC_ACQUIRE);
        const int64_t off = __atomic_load_n(&g_offset, __ATOMIC_ACQUIRE);
        IOLockUnlock(g_save_lock);

        if (persist_offset_to_vfs(off)) {
            __atomic_add_fetch(&g_saves, 1u, __ATOMIC_RELAXED);
        } else {
            __atomic_add_fetch(&g_errs, 1u, __ATOMIC_RELAXED);
        }

        IOLockLock(g_save_lock);
        g_save_done_seq = target_seq;
        IOLockUnlock(g_save_lock);
    }
}

}  // namespace

class EnumaPmicRtc : public IOService {
    OSDeclareDefaultStructors(EnumaPmicRtc)

public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
};

OSDefineMetaClassAndStructors(EnumaPmicRtc, IOService)

bool EnumaPmicRtc::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;

    setProperty("IORTCReadOnly", kOSBooleanTrue);
    publishResource("IORTC", this);
    return true;
}

void EnumaPmicRtc::stop(IOService *provider)
{
    IOService::stop(provider);
}

extern "C" int enuma_rtc_get_utc(long *out_secs);

extern "C" void enuma_rtc_set_loaded_offset(int64_t off)
{
    __atomic_store_n(&g_offset, off, __ATOMIC_RELEASE);
    __atomic_store_n(&g_restored, 1u, __ATOMIC_RELEASE);

    // If hardware RTC is already running, apply calendar time immediately when valid.
    long wall = 0;
    if (g_apid >= 0 && g_obs_va && enuma_rtc_get_utc(&wall) == 1) {
        if (enuma_rtc_wall_is_valid(static_cast<int64_t>(wall)))
            clock_set_calendar_microtime(static_cast<clock_sec_t>(wall), 0);
    }
}

extern "C" int enuma_rtc_get_utc(long *out_secs)
{
    if (!out_secs || g_apid < 0 || !g_obs_va)
        return 0;

    uint32_t raw = 0u;
    if (!read_raw_and_ctrl(&raw, nullptr))
        return 0;

    const int64_t off = __atomic_load_n(&g_offset, __ATOMIC_ACQUIRE);
    const int64_t wall = enuma_rtc_raw_to_wall(raw, off);
    *out_secs = static_cast<long>(wall);
    return 1;
}

extern "C" int enuma_rtc_set_utc(long new_secs)
{
    if (g_apid < 0 || !g_obs_va)
        return 0;

    uint32_t raw = 0u;
    if (!read_raw_and_ctrl(&raw, nullptr))
        return 0;

    const int64_t new_off = enuma_rtc_compute_offset(static_cast<int64_t>(new_secs), raw);
    __atomic_store_n(&g_offset, new_off, __ATOMIC_RELEASE);
    if (enuma_rtc_wall_is_valid(static_cast<int64_t>(new_secs))) {
        clock_set_calendar_microtime(static_cast<clock_sec_t>(new_secs), 0);
    }

    if (g_save_lock) {
        IOLockLock(g_save_lock);
        __atomic_add_fetch(&g_save_req_seq, 1u, __ATOMIC_RELEASE);
        IOLockWakeup(g_save_lock, &g_save_event, true);
        IOLockUnlock(g_save_lock);
    }
    return 1;
}

extern "C" void enuma_rtc_get_diag(struct enuma_rtc_diag_snap *out)
{
    if (!out)
        return;

    uint32_t raw = __atomic_load_n(&g_last_raw, __ATOMIC_ACQUIRE);
    uint32_t ctrl = __atomic_load_n(&g_ctrl, __ATOMIC_ACQUIRE);
    if (g_apid >= 0 && g_obs_va) {
        uint32_t live_raw = 0u;
        uint32_t live_ctrl = ctrl;
        if (read_raw_and_ctrl(&live_raw, &live_ctrl)) {
            raw = live_raw;
            ctrl = live_ctrl;
            __atomic_store_n(&g_ctrl, ctrl, __ATOMIC_RELEASE);
        }
    }

    const int64_t off = __atomic_load_n(&g_offset, __ATOMIC_ACQUIRE);
    out->apid = g_apid;
    out->ee = g_ee;
    out->ctrl = ctrl;
    out->raw = raw;
    out->offset = off;
    out->wall = enuma_rtc_raw_to_wall(raw, off);
    out->restored = __atomic_load_n(&g_restored, __ATOMIC_ACQUIRE);
    out->saves = __atomic_load_n(&g_saves, __ATOMIC_ACQUIRE);
    out->errs = __atomic_load_n(&g_errs, __ATOMIC_ACQUIRE);
}

extern "C" int64_t enuma_rtc_preloaded_offset;
extern "C" uint32_t enuma_rtc_preloaded_valid;

extern "C" void enuma_rtc_start(void)
{
    static bool started = false;
    if (started)
        return;
    started = true;

    if (enuma_rtc_preloaded_valid != 0u) {
        __atomic_store_n(&g_offset, enuma_rtc_preloaded_offset, __ATOMIC_RELEASE);
        __atomic_store_n(&g_restored, 1u, __ATOMIC_RELEASE);
    }

    g_spmi_lock = IOLockAlloc();
    g_save_lock = IOLockAlloc();
    if (!g_spmi_lock || !g_save_lock) {
        printf("enuma rtc: IOLockAlloc failed\n");
        return;
    }

    if (!init_spmi_rtc()) {
        printf("enuma rtc: PM8150 PPID 0x060 not found\n");
        return;
    }

    uint32_t raw = 0u;
    uint32_t ctrl = 0u;
    const bool read_ok = read_raw_and_ctrl(&raw, &ctrl);
    __atomic_store_n(&g_ctrl, ctrl, __ATOMIC_RELEASE);

    const int64_t off = __atomic_load_n(&g_offset, __ATOMIC_ACQUIRE);
    const int64_t wall = read_ok ? enuma_rtc_raw_to_wall(raw, off) : 0;
    if (read_ok && enuma_rtc_wall_is_valid(wall)) {
        clock_set_calendar_microtime(static_cast<clock_sec_t>(wall), 0);
    }

    thread_t th = THREAD_NULL;
    if (kernel_thread_start(rtc_persist_worker, nullptr, &th) == KERN_SUCCESS && th)
        thread_deallocate(th);

    IOService *provider = IOService::getResourceService();
    if (provider) {
        EnumaPmicRtc *rtc = OSTypeAlloc(EnumaPmicRtc);
        if (rtc && rtc->init() && rtc->attach(provider) && rtc->start(provider)) {
            rtc->registerService();
        } else {
            if (rtc)
                rtc->detach(provider);
            OSSafeReleaseNULL(rtc);
        }
    }

    printf("enuma rtc: apid=%d ee=%d ctrl=0x%02x raw=%u off=%lld wall=%lld restored=%u ok=%d\n",
           g_apid, g_ee, ctrl, raw,
           static_cast<long long>(off), static_cast<long long>(wall),
           __atomic_load_n(&g_restored, __ATOMIC_ACQUIRE), read_ok ? 1 : 0);
}
