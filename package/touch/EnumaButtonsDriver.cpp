// SPDX-License-Identifier: BSD-2-Clause-Patent
// PM8150 hardware buttons (Power, Vol+, Vol-) over SM8250 SPMI Arbiter v5
// for enuma (Xiaomi Pad 5 Pro 5G). Feeds NativeHidInput.cpp Report 2.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <stdint.h>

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

// NativeHidInput Report 2 bitmask (bits 1..3 pass through & 0xe):
#define HID_BTN_POWER           (1u << 1)
#define HID_BTN_VOL_UP          (1u << 2)
#define HID_BTN_VOL_DOWN        (1u << 3)

#define ENUMA_BTN_POLL_MS       20u

static void (*g_btn_sink)(void *, uint32_t) = nullptr;
static void *g_btn_sink_ctx = nullptr;

extern "C" void native_buttons_set_sink(void (*fn)(void *, uint32_t), void *ctx)
{
    __atomic_store_n(&g_btn_sink_ctx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&g_btn_sink, fn, __ATOMIC_RELEASE);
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
    uint32_t base = apid * SPMI_OBSRVR_STRIDE;
    uint32_t cmd = (SPMI_OP_EXT_READL << 27) | (static_cast<uint32_t>(reg) << 4);
    spmi_wr32(obsrvr, base + 0x00u, cmd);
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

    uint32_t prev_mask = 0;
    for (;;) {
        uint32_t mask = 0;
        uint8_t pon_val = 0;
        uint8_t volup_val = 0;
        if (pon_apid >= 0 && spmi_read_byte(obs, static_cast<uint32_t>(pon_apid), PMIC_INT_RT_STS, &pon_val)) {
            if (pon_val & 0x01u) mask |= HID_BTN_POWER;
            if (pon_val & 0x02u) mask |= HID_BTN_VOL_DOWN;
        }
        if (volup_apid >= 0 && spmi_read_byte(obs, static_cast<uint32_t>(volup_apid), PMIC_INT_RT_STS, &volup_val)) {
            if ((volup_val & 0x01u) == 0u) mask |= HID_BTN_VOL_UP; // GPIO_ACTIVE_LOW
        }
        if (mask != prev_mask) {
            prev_mask = mask;
            void (*fn)(void *, uint32_t) = __atomic_load_n(&g_btn_sink, __ATOMIC_ACQUIRE);
            void *ctx = __atomic_load_n(&g_btn_sink_ctx, __ATOMIC_ACQUIRE);
            printf("enuma buttons: mask=0x%x pon=0x%02x volup=0x%02x sink=%d\n",
                   mask, pon_val, volup_val, fn != nullptr ? 1 : 0);
            if (fn) fn(ctx, mask);
        }
        IOSleep(ENUMA_BTN_POLL_MS);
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
