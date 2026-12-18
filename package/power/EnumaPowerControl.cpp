// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC / PM8150 true shutdown/reboot (PE_halt_restart) & platform-sleep wake source
// (KPDPWR_N via SPMI v5 + PDC pin 1 + GIC SPI 481 = INTID 513) for enuma.
//
// References (BSD-2-Clause-Patent):
//   - Denis0x00-UniXNU-j716f/package/power/J716fPowerControlCore.h @ bb3e147
//   - Denis0x00-UniXNU-j716f/package/power/J716fSleepCore.h @ bb3e147
//   - shinyquagsire23-UniXNU-pdx203/patches/xnu/zzzzzzzzzm-halt-board.patch @ 3983e71

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "../AppsSmmuLock.h"

extern "C" {
extern int (*PE_halt_restart)(unsigned int type);
extern void enuma_panic_fastboot_reboot(void) __attribute__((weak_import));
extern int armcpu_psci_idle_control(int set, int value) __attribute__((weak_import));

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

// [0]=ready, [1]=pon_apid, [2]=psci_off_avail, [3]=psci_rst_avail,
// [4]=sleep_reg_ok, [5]=pdc_ver, [6]=pe_hooked, [7]=wake_cnt
volatile uint32_t enuma_pwrctl_diag[8] = {};
}

namespace {

constexpr uint64_t kSpmiCoreBase   = 0x0C440000ULL;
constexpr uint64_t kSpmiChnlsBase  = 0x0C600000ULL;
constexpr uint64_t kSpmiObsrvrBase = 0x0E600000ULL;
constexpr uint64_t kSpmiCnfgBase   = 0x0C40A000ULL;
constexpr uint64_t kPdcBase        = 0x0B220000ULL;
constexpr uint64_t kImemBase       = 0x146BF000ULL;
constexpr uint32_t kImemReasonOff  = 0x65Cu;
constexpr uint64_t kMpmPsHoldBase  = 0x0C264000ULL;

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
    MmioMap imem;
    MmioMap pshold;
    MmioMap pdc;
    uint32_t obs_off = 0u;
    uint32_t pon_apid = 0xFFFFu;
    uint32_t pdc_ver = 0u;
    bool spmi_ok = false;
    bool psci_off_ok = false;
    bool psci_rst_ok = false;
    volatile int panicking = 0;
};

PowerCtx g_pwr;
const uint32_t g_wake_spis[1] = { kPowerWakeIntid };
int (*g_prev_halt_restart)(unsigned int type) = nullptr;

inline int64_t smc_call(uint64_t fn, uint64_t a1, uint64_t a2 = 0u, uint64_t a3 = 0u) {
    register uint64_t x0 __asm__("x0") = fn;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory");
    return static_cast<int64_t>(x0);
}

bool spmi_wait(const MmioMap &m, uint32_t base_off) {
    for (unsigned i = 0u; i < 20000u; ++i) {
        uint32_t st = m.rd32(base_off + kSpmiStatusOff);
        if (st & 1u) return (st & 0x0Eu) == 0u;
    }
    return false;
}

bool pon_read8(uint8_t reg, uint8_t *out) {
    if (!g_pwr.spmi_ok || !g_pwr.obs.base) return false;
    g_pwr.obs.wr32(g_pwr.obs_off + kSpmiCmdOff, (1u << 27) | (static_cast<uint32_t>(reg) << 4));
    if (!spmi_wait(g_pwr.obs, g_pwr.obs_off)) return false;
    *out = static_cast<uint8_t>(g_pwr.obs.rd32(g_pwr.obs_off + kSpmiRdata0Off));
    return true;
}

bool pon_write8(uint8_t reg, uint8_t val) {
    if (!g_pwr.spmi_ok || !g_pwr.chnl.base) return false;
    g_pwr.chnl.wr32(kSpmiWdata0Off, val);
    g_pwr.chnl.wr32(kSpmiCmdOff, (0u << 27) | (static_cast<uint32_t>(reg) << 4));
    return spmi_wait(g_pwr.chnl, 0u);
}

bool pon_update8(uint8_t reg, uint8_t mask, uint8_t val) {
    uint8_t cur = 0u;
    if (!pon_read8(reg, &cur)) return false;
    return pon_write8(reg, static_cast<uint8_t>((cur & ~mask) | (val & mask)));
}

void prepare_pon_pshold(uint8_t reset_type) {
    if (!g_pwr.spmi_ok) return;
    // Clear bootloader reboot reason in PM8150 SOFT_RB_SPARE & IMEM so next boot is normal.
    (void)pon_update8(kPonSoftRbSpare, 0xFEu, 0x00u);
    if (g_pwr.imem.base) {
        g_pwr.imem.wr32(kImemReasonOff, 0u);
    }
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
    int matched = -1;
    if (ver >= 0x50000000u && ver < 0x70000000u && apids > 0u && apids <= 512u) {
        for (uint32_t i = 0u; i < apids; ++i) {
            uint32_t m = core.rd32(kSpmiApidMapOff + 4u * i);
            if (m == 0u || ((m >> 8) & 0xFFFu) != kPonPpid) continue;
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

static void pwrctl_init_worker(void *, wait_result_t) {
    // Wait for early IOKit, ArmCpu, and USB CDC-ACM to finish initializing before touching SPMI/PDC.
    IOSleep(4000u);

    find_pon_apid();
    (void)g_pwr.imem.init(kImemBase, 0x1000u);
    (void)g_pwr.pshold.init(kMpmPsHoldBase, 0x1000u);
    if (g_pwr.pdc.init(kPdcBase, 0x2000u)) {
        g_pwr.pdc_ver = g_pwr.pdc.rd32(kPdcVersionOff);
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

    // Promote armcpu-psci-idle 1 -> 2 after lockscreen is reached (flips >= 4, past Apple logo) so early boot
    // avoids PSCI power-down latency while bright-screen steady state gets adaptive core power-collapse.
    uint32_t psci_auto = 1u;
    PE_parse_boot_argn("enuma-psci-auto", &psci_auto, sizeof(psci_auto));
    if (psci_auto != 0u && &armcpu_psci_idle_control != nullptr && &enuma_wait_lockscreen_flips != nullptr) {
        enuma_wait_lockscreen_flips(4u, 300000u);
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
