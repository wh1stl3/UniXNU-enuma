// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC / PM8150 true shutdown/reboot (PE_halt_restart) & platform-sleep wake source
// (KPDPWR_N via SPMI v5 + PDC pin 1 + GIC SPI 481 = INTID 513) for enuma.
//
// References (BSD-2-Clause-Patent):
//   - Denis0x00-UniXNU-j716f/package/power/J716fPowerControlCore.h @ bb3e147
//   - Denis0x00-UniXNU-j716f/package/power/J716fSleepCore.h @ bb3e147
//   - shinyquagsire23-UniXNU-pdx203/patches/xnu/zzzzzzzzzm-halt-board.patch @ 3983e71

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "../AppsSmmuLock.h"
#include "../EnumaSpmiLock.h"

extern "C" {
extern int (*PE_halt_restart)(unsigned int type);
extern void enuma_panic_fastboot_reboot(void) __attribute__((weak_import));
extern void enuma_lasthang_capture_lockless(uint32_t reason) __attribute__((weak_import));
extern int armcpu_psci_idle_control(int set, int value) __attribute__((weak_import));
extern volatile uint32_t enuma_usb_diag[6] __attribute__((weak_import));
extern volatile uint32_t enuma_usb_cdc_hb __attribute__((weak_import));
extern volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));

struct armcpu_sleep_board {
    void (*prepare)(void);
    int (*should_wake)(uint32_t intid);
    void (*restore)(void);
    const uint32_t *wake_spis;
    uint32_t wake_spi_count;
    void (*tick)(void);
    uint32_t tick_s;
};
extern int armcpu_sleep_register(const struct armcpu_sleep_board *board) __attribute__((weak_import));
extern IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                                  uint32_t *rb, uint64_t *router) __attribute__((weak_import));
extern IOReturn armcpu_spi_mask(uint32_t intid, bool masked) __attribute__((weak_import));

// [0]=ready, [1]=pon_apid, [2]=psci_off_avail, [3]=psci_rst_avail,
// [4]=sleep_reg_ok, [5]=pdc_ver, [6]=pe_hooked, [7]=wake_cnt
volatile uint32_t enuma_pwrctl_diag[8] = {};
// [0]=pic_ready, [1]=pic_irqs, [2]=pic_dispatched, [3]=pic_spurious
volatile uint32_t enuma_spmi_irq_diag[4] = {};
extern volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
}

namespace {

constexpr uint64_t kSpmiCoreBase   = 0x0C440000ULL;
constexpr uint64_t kSpmiChnlsBase  = 0x0C600000ULL;
constexpr uint64_t kSpmiObsrvrBase = 0x0E600000ULL;
constexpr uint64_t kSpmiIntrBase   = 0x0E700000ULL; // SPMI PIC EE0 summary bitmap
constexpr uint32_t kSpmiApidMax    = 512u;
constexpr uint64_t kSpmiCnfgBase   = 0x0C40A000ULL;
constexpr uint64_t kPdcBase        = 0x0B220000ULL;
constexpr uint64_t kImemBase       = 0x146BF000ULL;
constexpr uint32_t kImemReasonOff  = 0x65Cu;
constexpr uint32_t kImemFastboot   = 0x77665500u;
constexpr uint64_t kMpmPsHoldBase  = 0x0C264000ULL;
constexpr uint64_t kApcsWdtBase    = 0x17C10000ULL; // qcom,wdt@17c10000 (qcom,apss-wdt-sm8250)
constexpr uint32_t kWdtRstOff      = 0x04u;
constexpr uint32_t kWdtEnOff       = 0x08u;
constexpr uint32_t kWdtStsOff      = 0x0Cu;
constexpr uint32_t kWdtBarkOff     = 0x10u;
constexpr uint32_t kWdtBiteOff     = 0x14u;
constexpr uint32_t kWdtSleepClkHz  = 32768u;
constexpr uint32_t kWdtBarkSec     = 20u;
constexpr uint32_t kWdtBiteSec     = 25u;
constexpr uint32_t kWdtPetMs       = 2000u;
constexpr uint32_t kWdtPetOffMs    = 8000u;
constexpr uint32_t kWdtUsbStallMax = 6u; // 6 * 2s = 12s stall -> withhold pet -> bite at +25s

constexpr uint32_t kSpmiFeaturesOff = 0x0004u;
constexpr uint32_t kSpmiApidMapOff  = 0x0900u;
constexpr uint32_t kSpmiCnfgOwnOff  = 0x0700u;
constexpr uint32_t kSpmiObsStride   = 0x0080u;
constexpr uint32_t kSpmiChnlStride  = 0x10000u;
constexpr uint32_t kSpmiCmdOff      = 0x00u;
constexpr uint32_t kSpmiStatusOff   = 0x08u;
constexpr uint32_t kSpmiWdata0Off   = 0x10u;
constexpr uint32_t kSpmiRdata0Off   = 0x18u;
constexpr uint32_t kSpmiPicAccEn    = 0x0100u;
constexpr uint32_t kSpmiPicIrqSt    = 0x0104u;
constexpr uint32_t kSpmiPicIrqClr   = 0x0108u;

constexpr uint32_t kPonPpid         = 0x008u;
constexpr uint8_t  kPonRtSts        = 0x10u;
constexpr uint8_t  kPonLatchedClr   = 0x14u;
constexpr uint8_t  kPonEnSet        = 0x15u;
constexpr uint8_t  kPonPsHoldCtl    = 0x5Au;
constexpr uint8_t  kPonPsHoldCtl2   = 0x5Bu;
constexpr uint8_t  kPonSoftRbSpare  = 0x8Fu;
constexpr uint8_t  kPonReasonMask   = 0xFEu;
constexpr uint8_t  kPonFastbootVal  = 0x04u; // (2 << 1)
constexpr uint8_t  kPonPowerBit     = 0x01u;
constexpr uint8_t  kPonResetEn      = 0x80u;
constexpr uint8_t  kPonTypeShutdown = 0x04u;
constexpr uint8_t  kPonTypeHardRst  = 0x07u;

constexpr uint32_t kPdcPin          = 1u;
constexpr uint32_t kPowerWakeIntid  = 32u + 481u; // SPI 481 -> INTID 513
constexpr uint32_t kPdcVersionOff   = 0x1000u;
constexpr uint32_t kPdcEnableBank   = 0x0010u;
constexpr uint32_t kPdcIrqCfg       = 0x0110u;
constexpr uint32_t kPdcV32          = 0x00030200u;

constexpr uint32_t kPsciSystemOff   = 0x84000008u;
constexpr uint32_t kPsciSystemReset = 0x84000009u;
constexpr uint32_t kPsciFeatures    = 0x8400000Au;
constexpr uint64_t kScmHaltPmicArb  = 0xC2000901ULL;

struct MmioMap {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint8_t *base = nullptr;

    bool init(uint64_t phys, size_t size) {
        desc = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);
        if (!desc) return false;
        map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
        if (!map) {
            OSSafeReleaseNULL(desc);
            return false;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        return true;
    }
    uint32_t rd32(uint32_t off) const {
        return *reinterpret_cast<volatile uint32_t *>(base + off);
    }
    void wr32(uint32_t off, uint32_t val) const {
        *reinterpret_cast<volatile uint32_t *>(base + off) = val;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};

struct PowerCtx {
    MmioMap obs;
    MmioMap chnl;
    MmioMap intr;
    MmioMap imem;
    MmioMap pshold;
    MmioMap pdc;
    MmioMap wdt;
    uint32_t obs_off = 0u;
    uint32_t pon_apid = 0xFFFFu;
    uint32_t pdc_ver = 0u;
    bool spmi_ok = false;
    bool pic_ok = false;
    bool psci_off_ok = false;
    bool psci_rst_ok = false;
    volatile int panicking = 0;
    volatile uint32_t wdog_armed = 0u;
    volatile uint32_t wdog_disarmed = 0u;
};

PowerCtx g_pwr;
const uint32_t g_wake_spis[1] = { kPowerWakeIntid };
int (*g_prev_halt_restart)(unsigned int type) = nullptr;
static IOLock *g_spmi_bus_lock = nullptr;
static IOLock *g_spmi_irq_reg_lock = nullptr;

// Shared SPMI v5 PIC dispatcher (INTID 513, level-high).
// Handlers run in primary IRQ context: MUST NOT take IOLock or do SPMI bus I/O.
struct SpmiIrqSlot {
    void (*cb)(uint32_t st);
    MmioMap chnl;
    volatile uint32_t active;
};
static uint32_t g_ee0_owned[kSpmiApidMax / 32u] = {};
static uint32_t g_pic_max_apids = 0u;
static volatile uint32_t g_spmi_spurious_streak = 0u;
static SpmiIrqSlot g_spmi_irq_slots[kSpmiApidMax] = {};

static inline bool is_ee0_owned(uint32_t apid) {
    if (apid >= kSpmiApidMax) return false;
    return (g_ee0_owned[apid / 32u] & (1u << (apid % 32u))) != 0u;
}

static void spmi_pic_isr(void *) {
    __atomic_fetch_add(&enuma_spmi_irq_diag[1], 1u, __ATOMIC_RELAXED);
    if (!g_pwr.intr.base) return;
    const uint32_t words = (g_pic_max_apids + 31u) / 32u;
    uint32_t handled = 0u;
    for (uint32_t w = 0u; w < words && w < (kSpmiApidMax / 32u); ++w) {
        // SPMI v5 PIC EE0 summary word offset: 0x0004 * w + 0x0800 (per-APID) or raw bitmap at +0.
        uint32_t bits = g_pwr.intr.rd32(w * 4u) & g_ee0_owned[w];
        while (bits) {
            const uint32_t b = static_cast<uint32_t>(__builtin_ctz(bits));
            bits &= ~(1u << b);
            const uint32_t apid = w * 32u + b;
            if (apid >= kSpmiApidMax) break;
            SpmiIrqSlot *slot = &g_spmi_irq_slots[apid];
            if (__atomic_load_n(&slot->active, __ATOMIC_ACQUIRE) && slot->chnl.base) {
                const uint32_t st = slot->chnl.rd32(kSpmiPicIrqSt);
                if (st) {
                    slot->chnl.wr32(kSpmiPicIrqClr, st);
                    ++handled;
                    if (slot->cb) slot->cb(st);
                }
            }
        }
    }
    if (handled) {
        __atomic_fetch_add(&enuma_spmi_irq_diag[2], handled, __ATOMIC_RELAXED);
        __atomic_store_n(&g_spmi_spurious_streak, 0u, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&enuma_spmi_irq_diag[3], 1u, __ATOMIC_RELAXED);
        if (__atomic_add_fetch(&g_spmi_spurious_streak, 1u, __ATOMIC_RELAXED) >= 64u) {
            if (&armcpu_spi_mask) {
                (void)armcpu_spi_mask(kPowerWakeIntid, true);
            }
            if (g_pwr.pdc.base) {
                const uint32_t bank_off = kPdcEnableBank + 4u * (kPdcPin / 32u);
                const uint32_t bank = g_pwr.pdc.rd32(bank_off);
                g_pwr.pdc.wr32(bank_off, bank & ~(1u << (kPdcPin % 32u)));
            }
            __atomic_store_n(&enuma_spmi_irq_diag[0], 0x80000000u, __ATOMIC_RELEASE);
        }
    }
}

extern "C" int enuma_spmi_irq_register(uint32_t apid, void (*cb)(uint32_t st)) {
    if (apid >= kSpmiApidMax || !is_ee0_owned(apid)) return -1;
    IOLock *lk = __atomic_load_n(&g_spmi_irq_reg_lock, __ATOMIC_ACQUIRE);
    if (!lk) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) return -12;
        IOLock *expected = nullptr;
        if (__atomic_compare_exchange_n(&g_spmi_irq_reg_lock, &expected, fresh, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            lk = fresh;
        } else {
            IOLockFree(fresh);
            lk = expected;
        }
    }
    IOLockLock(lk);
    SpmiIrqSlot *slot = &g_spmi_irq_slots[apid];
    if (__atomic_load_n(&slot->active, __ATOMIC_ACQUIRE) && slot->cb != cb) {
        IOLockUnlock(lk);
        return -16; /* EBUSY: prevent concurrent overwrite of active APID slot */
    }
    if (!slot->chnl.base) {
        const uint64_t chnl_phys = kSpmiChnlsBase + static_cast<uint64_t>(apid) * kSpmiChnlStride;
        if (!slot->chnl.init(chnl_phys, 0x1000u)) {
            IOLockUnlock(lk);
            return -12;
        }
    }
    slot->chnl.wr32(kSpmiPicIrqClr, 0xFFu);
    slot->chnl.wr32(kSpmiPicAccEn, 1u);
    slot->cb = cb;
    __atomic_store_n(&slot->active, 1u, __ATOMIC_RELEASE);
    IOLockUnlock(lk);
    return 0;
}

extern "C" void enuma_spmi_irq_enable(uint32_t apid, bool enable) {
    if (apid >= kSpmiApidMax) return;
    SpmiIrqSlot *slot = &g_spmi_irq_slots[apid];
    if (!slot->chnl.base) return;
    if (enable) slot->chnl.wr32(kSpmiPicIrqClr, 0xFFu);
    slot->chnl.wr32(kSpmiPicAccEn, enable ? 1u : 0u);
}

extern "C" bool enuma_spmi_bus_lock(void) {
    if (__atomic_load_n(&g_pwr.panicking, __ATOMIC_ACQUIRE) || !ml_get_interrupts_enabled()) {
        return false;
    }
    IOLock *lk = __atomic_load_n(&g_spmi_bus_lock, __ATOMIC_ACQUIRE);
    if (!lk) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) return false;
        IOLock *expected = nullptr;
        if (__atomic_compare_exchange_n(&g_spmi_bus_lock, &expected, fresh, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            lk = fresh;
        } else {
            IOLockFree(fresh);
            lk = expected;
        }
    }
    if (!lk) return false;
    IOLockLock(lk);
    return true;
}

extern "C" void enuma_spmi_bus_unlock(void) {
    IOLock *lk = __atomic_load_n(&g_spmi_bus_lock, __ATOMIC_ACQUIRE);
    if (lk) IOLockUnlock(lk);
}

inline int64_t smc_call(uint64_t fn, uint64_t a1, uint64_t a2 = 0u, uint64_t a3 = 0u) {
    register uint64_t x0 __asm__("x0") = fn;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory");
    return static_cast<int64_t>(x0);
}

bool spmi_wait(const MmioMap &m, uint32_t base_off) {
    IODelay(5);
    for (unsigned i = 0u; i < 20000u; ++i) {
        uint32_t st = m.rd32(base_off + kSpmiStatusOff);
        if (st & 1u) return (st & 0x0Eu) == 0u;
    }
    return false;
}

bool pon_read8_unlocked(uint8_t reg, uint8_t *out) {
    if (!g_pwr.spmi_ok || !g_pwr.obs.base) return false;
    g_pwr.obs.wr32(g_pwr.obs_off + kSpmiCmdOff, (1u << 27) | (static_cast<uint32_t>(reg) << 4));
    if (!spmi_wait(g_pwr.obs, g_pwr.obs_off)) return false;
    *out = static_cast<uint8_t>(g_pwr.obs.rd32(g_pwr.obs_off + kSpmiRdata0Off));
    return true;
}

bool pon_write8_unlocked(uint8_t reg, uint8_t val) {
    if (!g_pwr.spmi_ok || !g_pwr.chnl.base) return false;
    g_pwr.chnl.wr32(kSpmiWdata0Off, val);
    g_pwr.chnl.wr32(kSpmiCmdOff, (0u << 27) | (static_cast<uint32_t>(reg) << 4));
    return spmi_wait(g_pwr.chnl, 0u);
}

bool pon_read8(uint8_t reg, uint8_t *out) {
    EnumaSpmiLock lk;
    return pon_read8_unlocked(reg, out);
}

bool pon_write8(uint8_t reg, uint8_t val) {
    EnumaSpmiLock lk;
    return pon_write8_unlocked(reg, val);
}

bool pon_update8(uint8_t reg, uint8_t mask, uint8_t val) {
    EnumaSpmiLock lk;
    uint8_t cur = 0u;
    if (!pon_read8_unlocked(reg, &cur)) return false;
    return pon_write8_unlocked(reg, static_cast<uint8_t>((cur & ~mask) | (val & mask)));
}

void wdog_program_and_enable() {
    g_pwr.wdt.wr32(kWdtEnOff, 0u);
    g_pwr.wdt.wr32(kWdtRstOff, 1u);
    g_pwr.wdt.wr32(kWdtBarkOff, kWdtBarkSec * kWdtSleepClkHz);
    g_pwr.wdt.wr32(kWdtBiteOff, kWdtBiteSec * kWdtSleepClkHz);
    g_pwr.wdt.wr32(kWdtEnOff, 1u);
    g_pwr.wdt.wr32(kWdtRstOff, 1u);
}

void wdog_disable_hw() {
    __atomic_store_n(&g_pwr.wdog_disarmed, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pwr.wdog_armed, 0u, __ATOMIC_RELEASE);
    if (g_pwr.wdt.base) {
        g_pwr.wdt.wr32(kWdtEnOff, 0u);
    }
}

void arm_fastboot_reason() {
    if (g_pwr.spmi_ok) {
        (void)pon_update8(kPonSoftRbSpare, kPonReasonMask, kPonFastbootVal);
    }
    if (g_pwr.imem.base) {
        g_pwr.imem.wr32(kImemReasonOff, kImemFastboot);
    }
}

void clear_fastboot_reason() {
    if (g_pwr.spmi_ok) {
        (void)pon_update8(kPonSoftRbSpare, kPonReasonMask, 0x00u);
    }
    if (g_pwr.imem.base) {
        g_pwr.imem.wr32(kImemReasonOff, 0u);
    }
}

void prepare_pon_pshold(uint8_t reset_type) {
    wdog_disable_hw();
    // Clear bootloader reboot reason in PM8150 SOFT_RB_SPARE & IMEM unconditionally so next boot is normal.
    clear_fastboot_reason();
    if (!g_pwr.spmi_ok) return;
    uint8_t en = 0u;
    if (pon_read8(kPonPsHoldCtl2, &en)) {
        if (en & kPonResetEn) {
            (void)pon_update8(kPonPsHoldCtl2, kPonResetEn, 0u);
            IODelay(350u);
        }
        (void)pon_update8(kPonPsHoldCtl, 0x0Fu, reset_type);
        if (en & kPonResetEn) {
            (void)pon_update8(kPonPsHoldCtl2, kPonResetEn, kPonResetEn);
        }
    }
}

void drop_pshold() {
    (void)smc_call(kScmHaltPmicArb, 1u, 0u, 0u);
    if (g_pwr.pshold.base) {
        g_pwr.pshold.wr32(0u, 0u);
    }
    IODelay(500000u);
}

void sleep_prepare() {
    if (__atomic_load_n(&g_pwr.wdog_armed, __ATOMIC_ACQUIRE) && g_pwr.wdt.base) {
        g_pwr.wdt.wr32(kWdtRstOff, 1u);
        g_pwr.wdt.wr32(kWdtEnOff, 0u);
    }
    if (!g_pwr.spmi_ok) return;
    (void)pon_write8(kPonLatchedClr, kPonPowerBit);
    (void)pon_write8(kPonEnSet, kPonPowerBit);
    if (g_pwr.chnl.base) {
        g_pwr.chnl.wr32(kSpmiPicIrqClr, kPonPowerBit);
        g_pwr.chnl.wr32(kSpmiPicAccEn, 1u);
    }
    if (g_pwr.pdc.base) {
        if (g_pwr.pdc_ver < kPdcV32) {
            g_pwr.pdc.wr32(kPdcIrqCfg + 4u * kPdcPin, 4u); // level high
            uint32_t bank = g_pwr.pdc.rd32(kPdcEnableBank + 4u * (kPdcPin / 32u));
            g_pwr.pdc.wr32(kPdcEnableBank + 4u * (kPdcPin / 32u), bank | (1u << (kPdcPin % 32u)));
        } else {
            g_pwr.pdc.wr32(kPdcIrqCfg + 4u * kPdcPin, (1u << 3) | 4u);
        }
    }
}

int sleep_should_wake(uint32_t intid) {
    if (intid != kPowerWakeIntid) return 0;
    uint8_t rt = 0u;
    (void)pon_read8(kPonRtSts, &rt);
    uint32_t st = g_pwr.chnl.base ? g_pwr.chnl.rd32(kSpmiPicIrqSt) : 0u;
    if (((static_cast<uint32_t>(rt) | st) & kPonPowerBit) != 0u) {
        __atomic_fetch_add(&enuma_pwrctl_diag[7], 1u, __ATOMIC_RELAXED);
        return 1;
    }
    if (g_pwr.chnl.base && st != 0u) {
        g_pwr.chnl.wr32(kSpmiPicIrqClr, st);
    }
    return 0;
}

void sleep_restore() {
    if (__atomic_load_n(&g_pwr.wdog_armed, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_pwr.wdog_disarmed, __ATOMIC_ACQUIRE) &&
        g_pwr.wdt.base) {
        wdog_program_and_enable();
    }
    if (g_pwr.chnl.base) {
        g_pwr.chnl.wr32(kSpmiPicIrqClr, kPonPowerBit);
    }
    (void)pon_write8(kPonLatchedClr, kPonPowerBit);
}

const struct armcpu_sleep_board g_sleep_board = {
    sleep_prepare,
    sleep_should_wake,
    sleep_restore,
    g_wake_spis,
    1u,
    nullptr,
    0u,
};

int enuma_pe_halt_restart(unsigned int type) {
    switch (type) {
    case kPEPanicBegin:
    case kPEPanicEnd:
    case kPEPanicDiagnosticsDone:
    case kPEPanicDiagnosticsInProgress:
        __atomic_store_n(&g_pwr.panicking, 1, __ATOMIC_RELEASE);
        if (type == kPEPanicBegin && &enuma_lasthang_capture_lockless) {
            enuma_lasthang_capture_lockless(5u /* ENUMA_LH_REASON_PANIC */);
        }
        return g_prev_halt_restart ? g_prev_halt_restart(type) : 0;

    case kPEPanicRestartCPU:
    case kPEPanicRestartCPUNoCallouts:
        __atomic_store_n(&g_pwr.panicking, 1, __ATOMIC_RELEASE);
        if (&enuma_panic_fastboot_reboot) {
            enuma_panic_fastboot_reboot();
        }
        return g_prev_halt_restart ? g_prev_halt_restart(type) : -1;

    case kPEPanicSync:
    case kPEPagingOff:
        return 0;

    case kPEHaltCPU:
    case kPEUPSDelayHaltCPU:
        if (__atomic_load_n(&g_pwr.panicking, __ATOMIC_ACQUIRE)) {
            if (&enuma_panic_fastboot_reboot) enuma_panic_fastboot_reboot();
            return -1;
        }
        prepare_pon_pshold(kPonTypeShutdown);
        if (g_pwr.psci_off_ok) {
            (void)smc_call(kPsciSystemOff, 0u);
        }
        drop_pshold();
        return -1;

    case kPERestartCPU:
        if (__atomic_load_n(&g_pwr.panicking, __ATOMIC_ACQUIRE)) {
            if (&enuma_panic_fastboot_reboot) enuma_panic_fastboot_reboot();
            return -1;
        }
        prepare_pon_pshold(kPonTypeHardRst);
        if (g_pwr.psci_rst_ok) {
            (void)smc_call(kPsciSystemReset, 0u);
        }
        drop_pshold();
        return -1;

    default:
        return g_prev_halt_restart ? g_prev_halt_restart(type) : -1;
    }
}

void find_pon_apid() {
    MmioMap core, cnfg;
    if (!core.init(kSpmiCoreBase, 0x2000u) || !cnfg.init(kSpmiCnfgBase, 0x1000u)) {
        return;
    }
    uint32_t ver = core.rd32(0u);
    uint32_t apids = core.rd32(kSpmiFeaturesOff) & 0x7FFu;
    if (apids > kSpmiApidMax) apids = kSpmiApidMax;
    g_pic_max_apids = apids;
    int matched = -1;
    if (ver >= 0x50000000u && ver < 0x70000000u && apids > 0u) {
        for (uint32_t i = 0u; i < apids; ++i) {
            uint32_t m = core.rd32(kSpmiApidMapOff + 4u * i);
            if (m == 0u) continue;
            if ((cnfg.rd32(kSpmiCnfgOwnOff + 4u * i) & 7u) == 0u) {
                g_ee0_owned[i / 32u] |= (1u << (i % 32u));
            }
            if (((m >> 8) & 0xFFFu) != kPonPpid) continue;
            if (matched < 0 || (cnfg.rd32(kSpmiCnfgOwnOff + 4u * i) & 7u) == 0u) {
                matched = static_cast<int>(i);
            }
        }
    }
    if (matched >= 0 && (cnfg.rd32(kSpmiCnfgOwnOff + 4u * matched) & 7u) == 0u) {
        g_pwr.pon_apid = static_cast<uint32_t>(matched);
        uint64_t obs_phys = kSpmiObsrvrBase + static_cast<uint64_t>(matched) * kSpmiObsStride;
        uint64_t obs_page = obs_phys & ~0xFFFULL;
        g_pwr.obs_off = static_cast<uint32_t>(obs_phys - obs_page);
        uint64_t chnl_phys = kSpmiChnlsBase + static_cast<uint64_t>(matched) * kSpmiChnlStride;
        if (g_pwr.obs.init(obs_page, 0x1000u) && g_pwr.chnl.init(chnl_phys, 0x1000u)) {
            g_pwr.spmi_ok = true;
        }
    }
    OSSafeReleaseNULL(core.map);
    OSSafeReleaseNULL(core.desc);
    OSSafeReleaseNULL(cnfg.map);
    OSSafeReleaseNULL(cnfg.desc);
}

} // namespace

extern "C" void enuma_wdog_disarm_for_reboot(void) {
    wdog_disable_hw();
    clear_fastboot_reason();
}

static void hw_wdog_worker(void *, wait_result_t) {
    uint32_t wdog_en = 1u;
    PE_parse_boot_argn("enuma-hw-wdog", &wdog_en, sizeof(wdog_en));
    if (wdog_en == 0u) {
        printf("enuma wdog: disabled by boot-arg\n");
        return;
    }

    uint32_t usb_cdc_mode = 0u;
    PE_parse_boot_argn("enuma-usb-cdc", &usb_cdc_mode, sizeof(usb_cdc_mode));
    // Wait until EnumaUsbCdc has run init_panic_spmi_premap() and cleared stale PON/IMEM reasons.
    if (usb_cdc_mode >= 1u && &enuma_usb_diag != nullptr) {
        for (unsigned i = 0u; i < 40u && __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_ACQUIRE) < 1u; ++i) {
            IOSleep(250u);
        }
    }

    if (!g_pwr.wdt.init(kApcsWdtBase, 0x1000u)) {
        printf("enuma wdog: mmio map 0x%llx failed\n", static_cast<unsigned long long>(kApcsWdtBase));
        return;
    }

    // Stop, reset, program bark/bite thresholds (32.768 kHz sleep_clk), pre-arm fastboot reason, enable.
    if (__atomic_load_n(&g_pwr.wdog_disarmed, __ATOMIC_ACQUIRE)) {
        return;
    }
    g_pwr.wdt.wr32(kWdtEnOff, 0u);
    g_pwr.wdt.wr32(kWdtRstOff, 1u);
    g_pwr.wdt.wr32(kWdtBarkOff, kWdtBarkSec * kWdtSleepClkHz);
    g_pwr.wdt.wr32(kWdtBiteOff, kWdtBiteSec * kWdtSleepClkHz);
    if (__atomic_load_n(&g_pwr.wdog_disarmed, __ATOMIC_ACQUIRE)) {
        return;
    }
    arm_fastboot_reason();
    __atomic_store_n(&g_pwr.wdog_armed, 1u, __ATOMIC_RELEASE);
    g_pwr.wdt.wr32(kWdtEnOff, 1u);
    g_pwr.wdt.wr32(kWdtRstOff, 1u);
    if (__atomic_load_n(&g_pwr.wdog_disarmed, __ATOMIC_ACQUIRE)) {
        wdog_disable_hw();
        clear_fastboot_reason();
        return;
    }
    const uint32_t sts = g_pwr.wdt.rd32(kWdtStsOff);
    printf("enuma wdog: armed bark=%us bite=%us pon_fb=%u sts=0x%x\n",
           kWdtBarkSec, kWdtBiteSec, g_pwr.spmi_ok ? 1u : 0u, sts);

    uint32_t prev_hb = (&enuma_usb_cdc_hb != nullptr)
        ? __atomic_load_n(&enuma_usb_cdc_hb, __ATOMIC_RELAXED) : 0u;
    uint32_t stall_ticks = 0u;
    uint32_t alive_ticks = 0u;
    bool stall_logged = false;
    bool boot_to_logged = false;

    for (;;) {
        const bool disp_off = (&enuma_bl_diag != nullptr) &&
            (__atomic_load_n(&enuma_bl_diag[3], __ATOMIC_RELAXED) == 0u) &&
            (__atomic_load_n(&enuma_bl_diag[5], __ATOMIC_RELAXED) == 0u);
        const uint32_t usb_st_now = (usb_cdc_mode >= 1u && &enuma_usb_diag != nullptr)
            ? __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_ACQUIRE) : 0u;
        const uint32_t pet_ms = (disp_off && usb_st_now <= 3u) ? kWdtPetOffMs : kWdtPetMs;
        IOSleep(pet_ms);
        if (!__atomic_load_n(&g_pwr.wdog_armed, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&g_pwr.wdog_disarmed, __ATOMIC_ACQUIRE)) {
            return;
        }
        if (__atomic_load_n(&g_pwr.panicking, __ATOMIC_ACQUIRE)) {
            continue;
        }
        ++alive_ticks;
        // Guard against partial-core hangs (e.g. cpu4..6 wedged while cpu0 keeps running usb_cdc_worker):
        // if display still has < 4 flips after 260s (~130 * 2s), withhold pet so WDT bites to fastboot.
        if (&native_legacy_swapstat != nullptr && alive_ticks >= 130u &&
            __atomic_load_n(&native_legacy_swapstat[9], __ATOMIC_RELAXED) < 4u) {
            if (!boot_to_logged) {
                boot_to_logged = true;
                if (&enuma_lasthang_capture_lockless) {
                    enuma_lasthang_capture_lockless(4u /* ENUMA_LH_REASON_WDT_HANG */);
                }
                printf("enuma wdog: boot flips<4 after %us, withholding pet for fastboot reset\n",
                       alive_ticks * (kWdtPetMs / 1000u));
            }
            continue;
        }
        bool usb_stalled = false;
        if (usb_cdc_mode >= 1u && &enuma_usb_diag != nullptr && &enuma_usb_cdc_hb != nullptr) {
            const uint32_t usb_st = __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_ACQUIRE);
            if (usb_st >= 3u && usb_st <= 5u) {
                const uint32_t hb = __atomic_load_n(&enuma_usb_cdc_hb, __ATOMIC_RELAXED);
                if (hb == prev_hb) {
                    if (stall_ticks < kWdtUsbStallMax) {
                        ++stall_ticks;
                    }
                    if (stall_ticks >= kWdtUsbStallMax) {
                        usb_stalled = true;
                    }
                } else {
                    prev_hb = hb;
                    stall_ticks = 0u;
                    stall_logged = false;
                }
            }
        }
        if (usb_stalled) {
            if (!stall_logged) {
                stall_logged = true;
                if (&enuma_lasthang_capture_lockless) {
                    enuma_lasthang_capture_lockless(4u /* ENUMA_LH_REASON_WDT_HANG */);
                }
                printf("enuma wdog: usb_cdc stalled >=%us, withholding pet for fastboot reset\n",
                       kWdtUsbStallMax * (kWdtPetMs / 1000u));
            }
            continue;
        }
        g_pwr.wdt.wr32(kWdtRstOff, 1u);
    }
}

static void pwrctl_init_worker(void *, wait_result_t) {
    // Wait for early IOKit, ArmCpu, and USB CDC-ACM to finish initializing before touching SPMI/PDC.
    IOSleep(4000u);

    find_pon_apid();
    (void)g_pwr.imem.init(kImemBase, 0x1000u);
    (void)g_pwr.pshold.init(kMpmPsHoldBase, 0x1000u);
    if (g_pwr.pdc.init(kPdcBase, 0x2000u)) {
        g_pwr.pdc_ver = g_pwr.pdc.rd32(kPdcVersionOff);
    }

    // Initialize shared SPMI v5 PIC dispatcher on INTID 513 (PDC pin 1, level-high).
    // This also satisfies ArmCpuSleep GICD wakeup enable precondition for platform-sleep.
    if (g_pwr.spmi_ok && g_pwr.intr.init(kSpmiIntrBase, 0x1000u) && &armcpu_spi_attach) {
        if (g_pwr.pdc.base) {
            if (g_pwr.pdc_ver < kPdcV32) {
                g_pwr.pdc.wr32(kPdcIrqCfg + 4u * kPdcPin, 4u); // level high
                uint32_t bank = g_pwr.pdc.rd32(kPdcEnableBank + 4u * (kPdcPin / 32u));
                g_pwr.pdc.wr32(kPdcEnableBank + 4u * (kPdcPin / 32u), bank | (1u << (kPdcPin % 32u)));
            } else {
                g_pwr.pdc.wr32(kPdcIrqCfg + 4u * kPdcPin, (1u << 3) | 4u);
            }
        }
        uint32_t rb = 0u;
        uint64_t router = 0u;
        IOReturn irc = armcpu_spi_attach(kPowerWakeIntid, false, spmi_pic_isr, nullptr, &rb, &router);
        if (irc == kIOReturnSuccess) {
            g_pwr.pic_ok = true;
            __atomic_store_n(&enuma_spmi_irq_diag[0], 1u, __ATOMIC_RELEASE);
        }
        printf("enuma spmi-pic: intid=%u rc=0x%x rb=0x%x router=0x%llx\n",
               kPowerWakeIntid, irc, rb, static_cast<unsigned long long>(router));
    }

    g_pwr.psci_off_ok = (smc_call(kPsciFeatures, kPsciSystemOff) >= 0);
    g_pwr.psci_rst_ok = (smc_call(kPsciFeatures, kPsciSystemReset) >= 0);

    g_prev_halt_restart = PE_halt_restart;
    PE_halt_restart = enuma_pe_halt_restart;

    int sleep_rc = -1;
    if (&armcpu_sleep_register && g_pwr.spmi_ok) {
        sleep_rc = armcpu_sleep_register(&g_sleep_board);
    }

    enuma_pwrctl_diag[0] = (g_pwr.spmi_ok && g_pwr.pshold.base) ? 1u : 0u;
    enuma_pwrctl_diag[1] = g_pwr.pon_apid;
    enuma_pwrctl_diag[2] = g_pwr.psci_off_ok ? 1u : 0u;
    enuma_pwrctl_diag[3] = g_pwr.psci_rst_ok ? 1u : 0u;
    enuma_pwrctl_diag[4] = (sleep_rc == 0) ? 1u : 0u;
    enuma_pwrctl_diag[5] = g_pwr.pdc_ver;
    enuma_pwrctl_diag[6] = 1u;
    printf("enuma pwrctl: ready=%u pon_apid=%u psci_off=%u psci_rst=%u sleep_reg=%u pdc=0x%x\n",
           enuma_pwrctl_diag[0], enuma_pwrctl_diag[1], enuma_pwrctl_diag[2],
           enuma_pwrctl_diag[3], enuma_pwrctl_diag[4], enuma_pwrctl_diag[5]);

    thread_t wdog_thread = THREAD_NULL;
    if (kernel_thread_start(hw_wdog_worker, nullptr, &wdog_thread) == KERN_SUCCESS && wdog_thread) {
        thread_deallocate(wdog_thread);
    }

    // Promote armcpu-psci-idle 1 -> 2 only after lockscreen is truly reached (flips >= 48 on 21H461)
    // so boot avoids PSCI core power-collapse wakeups during the SpringBoard/lsd startup burst.
    uint32_t psci_auto = 1u;
    PE_parse_boot_argn("enuma-psci-auto", &psci_auto, sizeof(psci_auto));
    if (psci_auto != 0u && &armcpu_psci_idle_control != nullptr && &enuma_wait_lockscreen_flips != nullptr) {
        enuma_wait_lockscreen_flips(48u, 300000u);
        if (armcpu_psci_idle_control(0, 0) == 1) {
            int prc = armcpu_psci_idle_control(1, 2);
            printf("enuma pwrctl: promoted armcpu-psci-idle 1 -> 2 post-lockscreen (rc=%d)\n", prc);
        }
    }
}

extern "C" void enuma_power_control_start(void) {
    static bool started = false;
    if (started) return;
    started = true;

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(pwrctl_init_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    }
}
