// SPDX-License-Identifier: BSD-2-Clause-Patent
// PM8150 hardware buttons (Power, Vol+, Vol-) over SM8250 SPMI Arbiter v5
// for enuma (Xiaomi Pad 5 Pro 5G). Feeds NativeHidInput.cpp Report 2.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <stdint.h>

#include "EnumaButtonsCore.h"
#include "EnumaSpmiLock.h"

#define ENUMA_SPMI_CORE_PHYS    0x0C440000ULL
#define ENUMA_SPMI_CORE_SIZE    0x00001100ULL
#define ENUMA_SPMI_CNFG_PHYS    0x0C40A000ULL
#define ENUMA_SPMI_CNFG_SIZE    0x00001000ULL
#define ENUMA_SPMI_OBSRVR_PHYS  0x0E600000ULL
#define ENUMA_SPMI_OBSRVR_SIZE  0x00010000ULL  // EE=0, 512 APIDs * 0x80 = 0x10000

#define SPMI_CORE_FEATURES_OFF  0x004u
#define SPMI_CNFG_OWNER_OFF     0x700u
#define SPMI_APID_MAP_OFF       0x900u
#define SPMI_APID_MAX           512u
#define SPMI_OBSRVR_STRIDE      0x80u
#define SPMI_OP_EXT_READL       1u

// Verified against sm8250-xiaomi-enuma.dts:
// - pm8150@0/qcom,power-on@800: ppid 0x008, INT_RT_STS (0x10) bit0=KPDPWR, bit1=RESIN (Vol-)
// - pm8150@0/pinctrl@c000 pm8150_gpio6: ppid 0x0c5, INT_RT_STS (0x10) bit0=Vol+ (active-low)
#define ENUMA_PPID_PON          0x008u
#define ENUMA_PPID_VOL_UP       0x0C5u
#define PMIC_INT_RT_STS         0x10u
#define PMIC_INT_SET_TYPE       0x11u
#define PMIC_INT_POL_HIGH       0x12u
#define PMIC_INT_POL_LOW        0x13u
#define PMIC_INT_LATCHED_CLR    0x14u
#define PMIC_INT_EN_SET         0x15u

// NativeHidInput Report 2 bitmask: bit0=Home, bits 1..3=Power/Vol+/Vol-:
#define HID_BTN_HOME            (1u << 0)
#define HID_BTN_POWER           (1u << 1)
#define HID_BTN_VOL_UP          (1u << 2)
#define HID_BTN_VOL_DOWN        (1u << 3)

// [0]=events, [1]=last_mask, [2]=last_uptime_ms, [3]=spmi_err
extern "C" volatile uint32_t enuma_btn_diag[4] = {0u, 0u, 0u, 0u};
extern "C" volatile uint32_t enuma_pwrctl_diag[8] __attribute__((weak_import));
extern "C" void enuma_display_early_wake_vblank(void) __attribute__((weak_import));
extern "C" void enuma_cpufreq_kick(void) __attribute__((weak_import));
extern "C" void enuma_gpu_dcvs_kick(void) __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_touch_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_powerkey_ns __attribute__((weak_import));
extern "C" int enuma_spmi_irq_register(uint32_t apid, void (*cb)(uint32_t st)) __attribute__((weak_import));
extern "C" volatile uint32_t enuma_spmi_irq_diag[4] __attribute__((weak_import));
static volatile uint32_t g_btn_wake = 0u;
static volatile uint32_t g_btn_irq_dirty = 0u;

static void btn_spmi_irq_cb(uint32_t)
{
    __atomic_store_n(&g_btn_irq_dirty, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_btn_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_btn_wake)));
}

static uint32_t btn_uptime_ms()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return static_cast<uint32_t>(ns / NSEC_PER_MSEC);
}

static void (*g_btn_sink)(void *, uint32_t) = nullptr;
static void *g_btn_sink_ctx = nullptr;
static volatile uint32_t g_injected_btn_mask = 0u;
static volatile uint32_t g_hw_btn_mask = 0u;

extern "C" void native_buttons_set_sink(void (*fn)(void *, uint32_t), void *ctx)
{
    __atomic_store_n(&g_btn_sink_ctx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&g_btn_sink, fn, __ATOMIC_RELEASE);
}

extern "C" int enuma_buttons_inject_key(int key, int down)
{
    uint32_t bit = 0u;
    if (key == 1) bit = HID_BTN_POWER;
    else if (key == 2) bit = HID_BTN_VOL_UP;
    else if (key == 3) bit = HID_BTN_VOL_DOWN;
    else if (key == 4) bit = HID_BTN_HOME;
    else return -1;

    if (down)
        __atomic_fetch_or(&g_injected_btn_mask, bit, __ATOMIC_RELEASE);
    else
        __atomic_fetch_and(&g_injected_btn_mask, ~bit, __ATOMIC_RELEASE);

    const uint32_t mask = __atomic_load_n(&g_hw_btn_mask, __ATOMIC_ACQUIRE) |
                          __atomic_load_n(&g_injected_btn_mask, __ATOMIC_ACQUIRE);
    __atomic_fetch_add(&enuma_btn_diag[0], 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&enuma_btn_diag[1], mask, __ATOMIC_RELAXED);
    __atomic_store_n(&enuma_btn_diag[2], btn_uptime_ms(), __ATOMIC_RELAXED);
    void (*fn)(void *, uint32_t) = __atomic_load_n(&g_btn_sink, __ATOMIC_ACQUIRE);
    void *ctx = __atomic_load_n(&g_btn_sink_ctx, __ATOMIC_ACQUIRE);
    if (fn) fn(ctx, mask);
    return 0;
}

static inline uint32_t spmi_rd32(void *base, uint32_t off)
{
    return static_cast<volatile uint32_t *>(base)[off / 4];
}

static inline void spmi_wr32(void *base, uint32_t off, uint32_t val)
{
    static_cast<volatile uint32_t *>(base)[off / 4] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static int spmi_find_apid(void *core, void *cnfg, uint32_t max_apids, uint32_t ppid)
{
    int found = -1;
    bool found_ee0 = false;
    for (uint32_t apid = 0; apid < max_apids; ++apid) {
        uint32_t map = spmi_rd32(core, SPMI_APID_MAP_OFF + apid * 4u);
        if (!map)
            continue;
        if (((map >> 8) & 0xFFFu) == ppid) {
            bool ee0 = cnfg ? ((spmi_rd32(cnfg, SPMI_CNFG_OWNER_OFF + apid * 4u) & 0x7u) == 0u) : false;
            if (!found_ee0 || ee0) {
                found = static_cast<int>(apid);
                found_ee0 = ee0;
            }
        }
    }
    return found;
}

static bool spmi_read_byte(void *obsrvr, uint32_t apid, uint8_t reg, uint8_t *out)
{
    EnumaSpmiLock lk;
    uint32_t base = apid * SPMI_OBSRVR_STRIDE;
    uint32_t cmd = (SPMI_OP_EXT_READL << 27) | (static_cast<uint32_t>(reg) << 4);
    spmi_wr32(obsrvr, base + 0x00u, cmd);
    IODelay(5);
    for (unsigned i = 0; i < 200; ++i) {
        uint32_t st = spmi_rd32(obsrvr, base + 0x08u);
        if (st & 1u) {
            if (st & 0x0Eu) return false;
            *out = static_cast<uint8_t>(spmi_rd32(obsrvr, base + 0x18u) & 0xFFu);
            return true;
        }
        IODelay(5);
    }
    return false;
}

#define ENUMA_SPMI_CHNLS_PHYS   0x0C600000ULL
#define ENUMA_SPMI_CHNL_STRIDE  0x10000ULL

static bool spmi_write_byte(void *chnl, uint8_t reg, uint8_t val)
{
    if (!chnl) return false;
    EnumaSpmiLock lk;
    spmi_wr32(chnl, 0x10u, val);
    spmi_wr32(chnl, 0x00u, (0u << 27) | (static_cast<uint32_t>(reg) << 4));
    IODelay(5);
    for (unsigned i = 0; i < 200; ++i) {
        uint32_t st = spmi_rd32(chnl, 0x08u);
        if (st & 1u) return (st & 0x0Eu) == 0u;
        IODelay(5);
    }
    return false;
}

static void buttons_worker(void *, wait_result_t)
{
    IOMemoryDescriptor *coreDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CORE_PHYS, ENUMA_SPMI_CORE_SIZE, kIODirectionInOut);
    IOMemoryDescriptor *obsDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_OBSRVR_PHYS, ENUMA_SPMI_OBSRVR_SIZE, kIODirectionInOut);
    IOMemoryMap *coreMap = coreDesc ? coreDesc->map(kIOMapInhibitCache) : nullptr;
    IOMemoryMap *obsMap = obsDesc ? obsDesc->map(kIOMapInhibitCache) : nullptr;
    if (!coreMap || !obsMap) {
        printf("enuma buttons: spmi map failed core=%d obs=%d\n", coreMap != nullptr, obsMap != nullptr);
        OSSafeReleaseNULL(coreMap);
        OSSafeReleaseNULL(obsMap);
        OSSafeReleaseNULL(coreDesc);
        OSSafeReleaseNULL(obsDesc);
        return;
    }

    IOMemoryDescriptor *cnfgDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CNFG_PHYS, ENUMA_SPMI_CNFG_SIZE, kIODirectionInOut);
    IOMemoryMap *cnfgMap = cnfgDesc ? cnfgDesc->map(kIOMapInhibitCache) : nullptr;

    void *core = reinterpret_cast<void *>(coreMap->getVirtualAddress());
    void *cnfg = cnfgMap ? reinterpret_cast<void *>(cnfgMap->getVirtualAddress()) : nullptr;
    void *obs = reinterpret_cast<void *>(obsMap->getVirtualAddress());

    uint32_t max_apids = spmi_rd32(core, SPMI_CORE_FEATURES_OFF) & 0x7FFu;
    if (max_apids > SPMI_APID_MAX)
        max_apids = SPMI_APID_MAX;

    int pon_apid = spmi_find_apid(core, cnfg, max_apids, ENUMA_PPID_PON);
    int volup_apid = spmi_find_apid(core, cnfg, max_apids, ENUMA_PPID_VOL_UP);
    printf("enuma buttons: pon_apid=%d volup_apid=%d\n", pon_apid, volup_apid);
    OSSafeReleaseNULL(cnfgMap);
    OSSafeReleaseNULL(cnfgDesc);
    OSSafeReleaseNULL(coreMap);
    OSSafeReleaseNULL(coreDesc);
    if (pon_apid < 0 && volup_apid < 0) {
        OSSafeReleaseNULL(obsMap);
        OSSafeReleaseNULL(obsDesc);
        return;
    }

    struct enuma_btn_state bst = {};
    const uint32_t init_wake_cnt = (&enuma_pwrctl_diag != nullptr)
        ? __atomic_load_n(&enuma_pwrctl_diag[7], __ATOMIC_RELAXED)
        : 0u;
    enuma_btn_init(&bst, init_wake_cnt);

    // Map channel pages for edge-triggered IRQ arm/clear and register with shared SPMI PIC.
    IOMemoryDescriptor *ponChnlDesc = (pon_apid >= 0)
        ? IOMemoryDescriptor::withPhysicalAddress(
              ENUMA_SPMI_CHNLS_PHYS + static_cast<uint64_t>(pon_apid) * ENUMA_SPMI_CHNL_STRIDE,
              0x1000u, kIODirectionInOut)
        : nullptr;
    IOMemoryMap *ponChnlMap = ponChnlDesc ? ponChnlDesc->map(kIOMapInhibitCache) : nullptr;
    void *ponChnl = ponChnlMap ? reinterpret_cast<void *>(ponChnlMap->getVirtualAddress()) : nullptr;

    IOMemoryDescriptor *volChnlDesc = (volup_apid >= 0)
        ? IOMemoryDescriptor::withPhysicalAddress(
              ENUMA_SPMI_CHNLS_PHYS + static_cast<uint64_t>(volup_apid) * ENUMA_SPMI_CHNL_STRIDE,
              0x1000u, kIODirectionInOut)
        : nullptr;
    IOMemoryMap *volChnlMap = volChnlDesc ? volChnlDesc->map(kIOMapInhibitCache) : nullptr;
    void *volChnl = volChnlMap ? reinterpret_cast<void *>(volChnlMap->getVirtualAddress()) : nullptr;

    bool pon_irq_ok = false;
    bool volup_irq_ok = false;
    if (&enuma_spmi_irq_register && &enuma_spmi_irq_diag != nullptr) {
        for (unsigned wait = 0u; wait < 80u; ++wait) {
            const uint32_t st = __atomic_load_n(&enuma_spmi_irq_diag[0], __ATOMIC_ACQUIRE);
            if (st != 0u) break;
            IOSleep(100u);
        }
        if (__atomic_load_n(&enuma_spmi_irq_diag[0], __ATOMIC_ACQUIRE) == 1u) {
            if (pon_apid >= 0 && ponChnl) {
                (void)spmi_write_byte(ponChnl, PMIC_INT_SET_TYPE, 0x03u);
                (void)spmi_write_byte(ponChnl, PMIC_INT_POL_HIGH, 0x03u);
                (void)spmi_write_byte(ponChnl, PMIC_INT_POL_LOW, 0x03u);
                (void)spmi_write_byte(ponChnl, PMIC_INT_LATCHED_CLR, 0x03u);
                (void)spmi_write_byte(ponChnl, PMIC_INT_EN_SET, 0x03u);
                if (enuma_spmi_irq_register(static_cast<uint32_t>(pon_apid), btn_spmi_irq_cb) == 0) {
                    pon_irq_ok = true;
                }
            }
            if (volup_apid >= 0 && volChnl) {
                (void)spmi_write_byte(volChnl, PMIC_INT_SET_TYPE, 0x01u);
                (void)spmi_write_byte(volChnl, PMIC_INT_POL_HIGH, 0x01u);
                (void)spmi_write_byte(volChnl, PMIC_INT_POL_LOW, 0x01u);
                (void)spmi_write_byte(volChnl, PMIC_INT_LATCHED_CLR, 0x01u);
                (void)spmi_write_byte(volChnl, PMIC_INT_EN_SET, 0x01u);
                if (enuma_spmi_irq_register(static_cast<uint32_t>(volup_apid), btn_spmi_irq_cb) == 0) {
                    volup_irq_ok = true;
                }
            }
        }
    }
    const bool spmi_masked_init = (&enuma_spmi_irq_diag != nullptr) &&
        ((__atomic_load_n(&enuma_spmi_irq_diag[0], __ATOMIC_ACQUIRE) & 0x80000000u) != 0u);
    bool irq_mode = enuma_buttons_should_use_irq_mode(pon_irq_ok ? 1 : 0,
                                                      volup_irq_ok ? 1 : 0,
                                                      spmi_masked_init ? 1 : 0) != 0;
    printf("enuma buttons: irq_mode=%d pon_irq=%d volup_irq=%d\n",
           irq_mode ? 1 : 0, pon_irq_ok ? 1 : 0, volup_irq_ok ? 1 : 0);

    for (;;) {
        if (__atomic_exchange_n(&g_btn_irq_dirty, 0u, __ATOMIC_ACQ_REL) != 0u) {
            if (ponChnl) (void)spmi_write_byte(ponChnl, PMIC_INT_LATCHED_CLR, 0x03u);
            if (volChnl) (void)spmi_write_byte(volChnl, PMIC_INT_LATCHED_CLR, 0x01u);
        }
        uint8_t pon_val = 0u;
        uint8_t volup_val = 0u;
        bool pon_ok = false;
        bool volup_ok = false;
        if (pon_apid >= 0) {
            for (unsigned retry = 0u; retry < 3u; ++retry) {
                pon_ok = spmi_read_byte(obs, static_cast<uint32_t>(pon_apid), PMIC_INT_RT_STS, &pon_val);
                if (pon_ok && pon_val != 0xFFu) break;
                pon_ok = false;
                IODelay(15);
            }
            if (!pon_ok) {
                __atomic_fetch_add(&enuma_btn_diag[3], 1u, __ATOMIC_RELAXED);
            }
        }
        if (volup_apid >= 0) {
            volup_ok = spmi_read_byte(obs, static_cast<uint32_t>(volup_apid), PMIC_INT_RT_STS, &volup_val);
            if (!volup_ok || volup_val == 0xFFu) {
                volup_ok = false;
                __atomic_fetch_add(&enuma_btn_diag[3], 1u, __ATOMIC_RELAXED);
            }
        }
        const uint32_t wake_cnt = (&enuma_pwrctl_diag != nullptr)
            ? __atomic_load_n(&enuma_pwrctl_diag[7], __ATOMIC_RELAXED)
            : 0u;
        uint32_t raw_mask = 0u;
        int pwr_rising = 0;
        if (enuma_btn_step(&bst, pon_ok ? 1 : 0, pon_val,
                           volup_ok ? 1 : 0, volup_val,
                           wake_cnt, &raw_mask, &pwr_rising)) {
            const uint32_t reported_mask = bst.reported_mask;
            if (pwr_rising) {
                uint64_t ticks = 0ULL, now_ns = 0ULL;
                clock_get_uptime(&ticks);
                absolutetime_to_nanoseconds(ticks, &now_ns);
                if (&enuma_last_powerkey_ns) {
                    __atomic_store_n(&enuma_last_powerkey_ns, now_ns, __ATOMIC_RELEASE);
                }
                if (&enuma_last_touch_ns) {
                    __atomic_store_n(&enuma_last_touch_ns, now_ns, __ATOMIC_RELEASE);
                }
                if (&enuma_display_early_wake_vblank) {
                    enuma_display_early_wake_vblank();
                }
                if (&enuma_cpufreq_kick) enuma_cpufreq_kick();
                if (&enuma_gpu_dcvs_kick) enuma_gpu_dcvs_kick();
            }
            __atomic_store_n(&g_hw_btn_mask, reported_mask, __ATOMIC_RELEASE);
            const uint32_t out_mask = reported_mask |
                                      __atomic_load_n(&g_injected_btn_mask, __ATOMIC_ACQUIRE);
            __atomic_fetch_add(&enuma_btn_diag[0], 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&enuma_btn_diag[1], out_mask, __ATOMIC_RELAXED);
            __atomic_store_n(&enuma_btn_diag[2], btn_uptime_ms(), __ATOMIC_RELAXED);
            void (*fn)(void *, uint32_t) = __atomic_load_n(&g_btn_sink, __ATOMIC_ACQUIRE);
            void *ctx = __atomic_load_n(&g_btn_sink_ctx, __ATOMIC_ACQUIRE);
#if !defined(ENUMA_DIAG_LEVEL) || ENUMA_DIAG_LEVEL >= 2
            printf("enuma buttons: mask=0x%x raw=0x%x pon=0x%02x volup=0x%02x sink=%d\n",
                   out_mask, raw_mask, pon_val, volup_val, fn != nullptr ? 1 : 0);
#endif
            if (fn) fn(ctx, out_mask);
        }
        if (irq_mode && &enuma_spmi_irq_diag != nullptr &&
            (__atomic_load_n(&enuma_spmi_irq_diag[0], __ATOMIC_ACQUIRE) & 0x80000000u) != 0u) {
            irq_mode = false;
            printf("enuma buttons: spmi irq masked out, falling back to polling\n");
        }
        if (irq_mode && bst.reported_mask == 0u && bst.wake_swallow_wait_rel == 0u && bst.wake_swallow_ticks == 0u &&
            raw_mask == 0u) {
            assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_btn_wake)),
                                THREAD_UNINT, 5000u, NSEC_PER_MSEC);
            if (__atomic_exchange_n(&g_btn_wake, 0u, __ATOMIC_ACQ_REL) != 0u) {
                clear_wait(current_thread(), THREAD_AWAKENED);
            } else {
                thread_block(THREAD_CONTINUE_NULL);
                __atomic_store_n(&g_btn_wake, 0u, __ATOMIC_RELEASE);
            }
        } else {
            IOSleep(ENUMA_BTN_POLL_MS);
        }
    }
}

extern "C" void enuma_buttons_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(buttons_worker, nullptr, &thread) == KERN_SUCCESS && thread)
        thread_deallocate(thread);
}
