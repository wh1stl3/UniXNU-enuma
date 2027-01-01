// SPDX-License-Identifier: BSD-2-Clause-Patent
// Self-contained Qualcomm QCA6390 ("Hastings" v2.0) Bluetooth kernel driver for
// Xiaomi Pad 5 Pro 5G (enuma, SM8250-AC, pure arm64, zero PAC).
//
// Brings up QCA6390 BT rails (including ldoa16 @ 3025 mV bt-vdd-asd via SM8250
// RPMh VRM), SM8250 QUP0 SE6 GENI UART6 FIFO mode, BT_EN reset, 3.2 Mbps baud
// switch, htbtfw20.tlv / htnv20.bin download with BD_ADDR + IBS patching,
// publishes IOService("bluetooth") + /chosen mac-address-bluetooth0, and bridges
// H4/IBS frames with Skywalk kernel-pipe com.apple.uart.sk.bluetooth.
//
// Strictly gated behind boot-arg `enuma-bt=1`; never touches WLAN_EN (GPIO 20).
#include "EnumaBtBoard.h"
#include "EnumaBtTransport.h"
#include "Sm8250Pcie.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
extern const uint8_t g_qca6390_bt_fw[];
extern const uint8_t g_qca6390_bt_fw_end[];
extern const uint8_t g_qca6390_bt_nv[];
extern const uint8_t g_qca6390_bt_nv_end[];

// Diagnostic snapshot for `COM4 bt`:
//   [0] state: 0=off, 1=booting, 2=running, -1=error
//   [1] stage: 1=mapped, 2=rails, 3=clocks, 4=pins/reset, 5=probe115k,
//              6=baud3.2m, 7=tlv_fw, 8=nvm, 9=hci_reset, 10=ready
//   [2] last_err (0 or negative errno)
//   [3] soc_id (e.g. 0x400A0200)
//   [4] rom_ver | (patch_ver << 16)
//   [5] tx_frames
//   [6] rx_frames
//   [7] (ibs_wake_rx << 16) | (ibs_wake_tx & 0xFFFF)
//   [8] (ibs_sleep_rx << 16) | (ibs_ack_rx & 0xFFFF)
//   [9] (active << 31) | (ibs_tx_state << 24) | (pwr_reqs << 16) | (ctl_conn << 8) | chan_reqs
volatile int32_t enuma_bt_diag[10] = {};
/* [0]attached [1]irq_cnt [2]wake_cnt [3]timeout_cnt */
volatile uint32_t enuma_bt_irq_diag[4] = {0u, 0u, 0u, 0u};
/* [0]inq [1]le [2]lext [3]acl_tx [4]acl_tx_bytes [5]acl_rx [6]sco_tx [7]sco_rx [8]drops [9]sleep_backoff */
volatile uint64_t enuma_bt_ext_diag[10] = {};
extern "C" volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
extern "C" IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *),
                                      void *context, uint32_t *out_rb, uint64_t *out_router) __attribute__((weak_import));
}

namespace {

struct MmioRegion {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *va = nullptr;
};

MmioRegion gCmdDb;
MmioRegion gRscDrv;
MmioRegion gGcc;
MmioRegion gTlmmNorth;
MmioRegion gUart6;

bool gMapped = false;
bool gRailsAttempted = false;
bool gAddrPublished = false;
IOService *gBtRadioSvc = nullptr;

volatile uint32_t gBtWake = 0u;
volatile uint32_t gBtPowerReq = 0u;
bool gBtIrqAttached = false;

struct Uart6RxRing {
    uint8_t buf[4096];
    uint32_t head;
    uint32_t count;
};

Uart6RxRing gRxRing = {};
EnumaBtIbsState gIbs = {};

uint32_t gUartClkHz = 0u;
uint32_t gUartHwParam1 = 0u;
uint8_t gBtAddr[6] = {};
uint8_t gBtBdAddrReadback[6] = {};
EnumaQcaBtVersion gVer = {};
uint32_t gTxFrames = 0u;
uint32_t gRxFrames = 0u;

/* Static worker scratch buffers to keep XNU 16 KiB kernel stack usage minimal. */
uint8_t gWorkerTxBuf[2056] = {};
uint8_t gWorkerRxPkt[2056] = {};
EnumaBtTelemetry gBtTelem = {};
uint64_t gBtSleepBackoffCnt = 0ULL;
uint64_t gBtLastActivityNs = 0ULL;

static const EnumaBtRailSpec kBtRails[] = {
    {"smpa6",   950u, false}, /* vdd-wlan-aon / bt-vdd-aon / bt-vdd-dig */
    {"smpf2",   950u, true }, /* optional pm8009_s2 (unpopulated on enuma) */
    {"smpa4",  1800u, false}, /* vdd-wlan-io */
    {"smpa5",  1900u, false}, /* bt-vdd-rfa1 */
    {"smpc8",  1350u, false}, /* bt-vdd-rfa2 */
    {"ldoc5",  1800u, true }, /* optional wlan-ant-switch */
    {"ldoa16", ENUMA_BT_VDD_ASD_MV, false}, /* bt-vdd-asd (3025 mV, required for BT) */
};

bool mapPhysRegion(uint64_t phys, uint64_t len, MmioRegion &r) {
    if (r.va) return true;
    const uint64_t pageOff = phys & 0x3FFFULL;
    const uint64_t alignedPhys = phys & ~0x3FFFULL;
    const uint64_t alignedLen = (len + pageOff + 0x3FFFULL) & ~0x3FFFULL;
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(alignedPhys),
        static_cast<IOByteCount>(alignedLen),
        kIODirectionInOut);
    if (!desc) return false;
    r.map = desc->map(kIOMapInhibitCache);
    desc->release();
    if (!r.map) return false;
    r.va = reinterpret_cast<volatile uint32_t *>(r.map->getVirtualAddress() + pageOff);
    return r.va != nullptr;
}

inline uint32_t rd32(const MmioRegion &r, uint32_t off) {
    return r.va[off / 4u];
}

inline void wr32(const MmioRegion &r, uint32_t off, uint32_t val) {
    r.va[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void btUart6Isr(void *) {
    if (gUart6.va) {
        const uint32_t st = rd32(gUart6, ENUMA_GENI_S_IRQ_STATUS);
        wr32(gUart6, ENUMA_GENI_S_IRQ_EN, 0u);
        if (st) wr32(gUart6, ENUMA_GENI_S_IRQ_CLEAR, st);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    __atomic_fetch_add(&enuma_bt_irq_diag[1], 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&gBtWake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gBtWake)));
}

static void attachBtUart6Irq() {
    if (gBtIrqAttached || !gUart6.va || !&armcpu_spi_attach) return;
    uint32_t force_poll = 0u;
    if (PE_parse_boot_argn("enuma-bt-poll", &force_poll, sizeof(force_poll)) && force_poll != 0u) {
        return;
    }
    uint32_t rb = 0u;
    uint64_t router = ~0ULL;
    const IOReturn irc = armcpu_spi_attach(ENUMA_BT_UART6_INTID, false, btUart6Isr,
                                           nullptr, &rb, &router);
    if (irc == kIOReturnSuccess) {
        wr32(gUart6, ENUMA_GENI_IRQ_EN, (1u << 3)); /* GENI_S_IRQ_EN */
        gBtIrqAttached = true;
        __atomic_store_n(&enuma_bt_irq_diag[0], 1u, __ATOMIC_RELEASE);
        IOLog("[ENUMA bt] UART6 irq attached intid=%u rb=0x%x router=0x%llx\n",
              ENUMA_BT_UART6_INTID, rb, static_cast<unsigned long long>(router));
    } else {
        IOLog("[ENUMA bt] UART6 irq attach failed rc=0x%x (polling)\n",
              static_cast<unsigned>(irc));
    }
}

uint64_t btNowNs() {
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

void updateDiag(int32_t state, int32_t stage, int32_t err) {
    enuma_bt_diag[0] = state;
    enuma_bt_diag[1] = stage;
    enuma_bt_diag[2] = err;
    enuma_bt_diag[3] = static_cast<int32_t>(gVer.soc_id);
    enuma_bt_diag[4] = static_cast<int32_t>(
        (static_cast<uint32_t>(gVer.patch_ver) << 16) | static_cast<uint32_t>(gVer.rom_ver));
    enuma_bt_diag[5] = static_cast<int32_t>(gTxFrames);
    enuma_bt_diag[6] = static_cast<int32_t>(gRxFrames);
    enuma_bt_diag[7] = static_cast<int32_t>(
        ((gIbs.wake_rx_cnt & 0xFFFFu) << 16) | (gIbs.wake_tx_cnt & 0xFFFFu));
    enuma_bt_diag[8] = static_cast<int32_t>(
        ((gIbs.sleep_rx_cnt & 0xFFFFu) << 16) | (gIbs.ack_rx_cnt & 0xFFFFu));
    const uint32_t pwr = __atomic_load_n(&enuma_bt_transport_activity[0], __ATOMIC_RELAXED) & 0xFFu;
    const uint32_t ctl = __atomic_load_n(&enuma_bt_transport_activity[2], __ATOMIC_RELAXED) & 0xFFu;
    const uint32_t chn = __atomic_load_n(&enuma_bt_transport_activity[3], __ATOMIC_RELAXED) & 0xFFu;
    const uint32_t act = enuma_bt_transport_active() ? 1u : 0u;
    enuma_bt_diag[9] = static_cast<int32_t>(
        (act << 31) | ((static_cast<uint32_t>(gIbs.tx_state) & 0x7Fu) << 24) |
        (pwr << 16) | (ctl << 8) | chn);
    enuma_bt_ext_diag[0] = gBtTelem.inq_events;
    enuma_bt_ext_diag[1] = gBtTelem.le_adv_events;
    enuma_bt_ext_diag[2] = gBtTelem.le_ext_adv_events;
    enuma_bt_ext_diag[3] = gBtTelem.acl_tx_pkts;
    enuma_bt_ext_diag[4] = gBtTelem.acl_tx_bytes;
    enuma_bt_ext_diag[5] = gBtTelem.acl_rx_pkts;
    enuma_bt_ext_diag[6] = gBtTelem.sco_tx_pkts;
    enuma_bt_ext_diag[7] = gBtTelem.sco_rx_pkts;
    enuma_bt_ext_diag[8] = enuma_bt_transport_rx_dropped() + gBtTelem.h4_invalid_drops;
    enuma_bt_ext_diag[9] = gBtSleepBackoffCnt;
}

bool ensureMapped() {
    if (gMapped) {
        return gCmdDb.va && gRscDrv.va && gGcc.va && gTlmmNorth.va && gUart6.va;
    }
    (void)mapPhysRegion(SM8250_CMD_DB_PHYS, SM8250_CMD_DB_SIZE, gCmdDb);
    (void)mapPhysRegion(SM8250_APPS_RSC_DRV2_PHYS, SM8250_APPS_RSC_DRV2_SIZE, gRscDrv);
    (void)mapPhysRegion(ENUMA_BT_GCC_BASE, ENUMA_BT_GCC_SIZE, gGcc);
    (void)mapPhysRegion(ENUMA_BT_TLMM_NORTH_BASE, ENUMA_BT_TLMM_NORTH_SIZE, gTlmmNorth);
    (void)mapPhysRegion(ENUMA_BT_UART6_BASE, ENUMA_BT_UART6_SIZE, gUart6);
    gMapped = true;
    return gCmdDb.va && gRscDrv.va && gGcc.va && gTlmmNorth.va && gUart6.va;
}

/* Reuse enuma's verified Sm8250Pcie.c RPMh VRM helper for idempotent shared rails + ldoa16. */
uint32_t btRscMmioRd32(void *, enum sm8250_pcie_space space, uint32_t off) {
    if (space == SM8250_PCIE_SPACE_RSC && gRscDrv.va) return rd32(gRscDrv, off);
    return 0xFFFFFFFFu;
}

void btRscMmioWr32(void *, enum sm8250_pcie_space space, uint32_t off, uint32_t val) {
    if (space == SM8250_PCIE_SPACE_RSC && gRscDrv.va) wr32(gRscDrv, off, val);
}

void btRscDelayUs(void *, unsigned us) {
    IODelay(us);
}

int powerOnBtRails() {
    if (!gCmdDb.va || !gRscDrv.va) return -12;
    if (gRailsAttempted) return 0;

    static const struct sm8250_pcie_ops kRscOps = {
        nullptr, btRscMmioRd32, btRscMmioWr32,
        nullptr, nullptr, nullptr, btRscDelayUs,
    };
    struct sm8250_pcie rscHandle = {};
    rscHandle.ops = &kRscOps;

    const uint8_t *cmdDb = reinterpret_cast<const uint8_t *>(
        const_cast<const uint32_t *>(gCmdDb.va));
    int firstErr = 0;
    for (size_t i = 0; i < sizeof(kBtRails) / sizeof(kBtRails[0]); ++i) {
        uint32_t addr = 0u;
        int rc = sm8250_cmd_db_lookup_addr(cmdDb, SM8250_CMD_DB_SIZE, kBtRails[i].name, &addr);
        if (rc == SM8250_PCIE_ERR_NODEV && kBtRails[i].optional) {
            continue;
        }
        if (rc != SM8250_PCIE_OK) {
            IOLog("[ENUMA bt] cmd-db missing rail %s rc=%d\n", kBtRails[i].name, rc);
            if (!firstErr) firstErr = rc;
            continue;
        }
        /* Retry up to 3 times if apps_rsc TCS0 is briefly busy with concurrent Wi-Fi votes. */
        for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
            rc = sm8250_rsc_vrm_vote(&rscHandle, addr, kBtRails[i].mv, 1);
            if (rc == SM8250_PCIE_OK) break;
            IOSleep(20u);
        }
        if (rc != SM8250_PCIE_OK) {
            IOLog("[ENUMA bt] RPMh VRM vote failed rail=%s mv=%u addr=0x%x rc=%d\n",
                  kBtRails[i].name, kBtRails[i].mv, addr, rc);
            if (!firstErr && !kBtRails[i].optional) firstErr = rc;
        }
        IOSleep(2u);
    }
    if (firstErr == 0) {
        gRailsAttempted = true;
    }
    IOSleep(25u);
    return firstErr;
}

uint32_t gpioCfgOff(unsigned pin) { return pin * ENUMA_BT_TLMM_GPIO_STRIDE; }
uint32_t gpioIoOff(unsigned pin)  { return pin * ENUMA_BT_TLMM_GPIO_STRIDE + 4u; }

void setNorthPin(unsigned pin, uint32_t cfg, int outLevel) {
    if (!gTlmmNorth.va) return;
    if (outLevel >= 0) wr32(gTlmmNorth, gpioIoOff(pin), outLevel ? 2u : 0u);
    wr32(gTlmmNorth, gpioCfgOff(pin), cfg);
    if (outLevel >= 0) wr32(gTlmmNorth, gpioIoOff(pin), outLevel ? 2u : 0u);
}

void ensureGpll0() {
    wr32(gGcc, ENUMA_BT_GCC_APCS_GPLL_ENA_VOTE,
         rd32(gGcc, ENUMA_BT_GCC_APCS_GPLL_ENA_VOTE) | 1u);
    for (unsigned i = 0u; i < 5000u && !(rd32(gGcc, ENUMA_BT_GCC_GPLL0_MODE) & (1u << 31)); ++i) {
        IODelay(10u);
    }
}

bool setUart6ClockSource(uint32_t baud, uint32_t *outHz) {
    EnumaBtUartClkSpec spec = {};
    if (!enuma_bt_uart6_clk_spec(baud, &spec) || !gGcc.va) return false;

    uint32_t cfg = ENUMA_BT_GCC_CFG_SRC_GPLL0_EVEN | (static_cast<uint32_t>(spec.hid_div) & 0x1Fu);
    uint32_t mVal = 0u, notNM = 0u, not2D = 0u;
    if (spec.m && spec.n) {
        cfg |= ENUMA_BT_GCC_CFG_MODE_DUAL_EDGE;
        mVal = spec.m;
        notNM = (~static_cast<uint32_t>(spec.n - spec.m)) & 0xFFFFu;
        not2D = (~static_cast<uint32_t>(spec.n)) & 0xFFFFu;
    }

    wr32(gGcc, ENUMA_BT_GCC_QUP0_S6_M, mVal);
    wr32(gGcc, ENUMA_BT_GCC_QUP0_S6_N, notNM);
    wr32(gGcc, ENUMA_BT_GCC_QUP0_S6_D, not2D);

    const uint32_t oldCfg = rd32(gGcc, ENUMA_BT_GCC_QUP0_S6_CFG_RCGR);
    wr32(gGcc, ENUMA_BT_GCC_QUP0_S6_CFG_RCGR, (oldCfg & ~0x3FFFu) | cfg);

    const uint32_t cmd = rd32(gGcc, ENUMA_BT_GCC_QUP0_S6_CMD_RCGR);
    wr32(gGcc, ENUMA_BT_GCC_QUP0_S6_CMD_RCGR, cmd | 1u);

    for (unsigned wait = 0u; wait < 1000u; ++wait) {
        if ((rd32(gGcc, ENUMA_BT_GCC_QUP0_S6_CMD_RCGR) & 1u) == 0u) {
            if (outHz) *outHz = spec.freq_hz;
            return true;
        }
        IODelay(2u);
    }
    return false;
}

bool enableUart6Clocks() {
    if (!gGcc.va) return false;
    ensureGpll0();

    uint32_t hz = 0u;
    if (!setUart6ClockSource(115200u, &hz)) return false;
    gUartClkHz = hz;

    wr32(gGcc, ENUMA_BT_GCC_APCS_CLK_ENA_VOTE,
         rd32(gGcc, ENUMA_BT_GCC_APCS_CLK_ENA_VOTE) | ENUMA_BT_GCC_QUP0_VOTE_MASK);

    auto running = [](uint32_t cbcr) { return !(cbcr & (1u << 31)) || (cbcr & 2u); };
    for (unsigned i = 0u; i < 3000u; ++i) {
        const uint32_t m  = rd32(gGcc, ENUMA_BT_GCC_QUP0_M_AHB_CBCR);
        const uint32_t s  = rd32(gGcc, ENUMA_BT_GCC_QUP0_S_AHB_CBCR);
        const uint32_t c  = rd32(gGcc, ENUMA_BT_GCC_QUP0_CORE_CBCR);
        const uint32_t c2 = rd32(gGcc, ENUMA_BT_GCC_QUP0_CORE_2X_CBCR);
        const uint32_t s6 = rd32(gGcc, ENUMA_BT_GCC_QUP0_S6_CBCR);
        if (running(m) && running(s) && running(c) && running(c2) && !(s6 & (1u << 31))) {
            return true;
        }
        IODelay(10u);
    }
    return false;
}

void configureBtPinsAndReset() {
    /* UART6 pins GPIO 16..19 (func 1 = qup6), SW_CTRL GPIO 124 input; never touch WLAN_EN=20. */
    setNorthPin(ENUMA_BT_GPIO_UART_CTS, (ENUMA_BT_GPIO_FUNC_QUP6 << 2) | (0u << 6) | 1u, -1);
    setNorthPin(ENUMA_BT_GPIO_UART_RTS, (ENUMA_BT_GPIO_FUNC_QUP6 << 2) | (0u << 6) | 0u, -1);
    setNorthPin(ENUMA_BT_GPIO_UART_TX,  (ENUMA_BT_GPIO_FUNC_QUP6 << 2) | (0u << 6) | 0u, -1);
    setNorthPin(ENUMA_BT_GPIO_UART_RX,  (ENUMA_BT_GPIO_FUNC_QUP6 << 2) | (0u << 6) | 3u, -1);
    setNorthPin(ENUMA_BT_GPIO_SW_CTRL,  0u, -1);

    const uint32_t btEnCfg = (7u << 6) | (1u << 9); /* 16 mA drive, OE */
    setNorthPin(ENUMA_BT_GPIO_BT_EN, btEnCfg, 0);
    IOSleep(60u);
    setNorthPin(ENUMA_BT_GPIO_BT_EN, btEnCfg, 1);
    IOSleep(160u);
}

void cancelActiveSequencers() {
    const uint32_t st = rd32(gUart6, ENUMA_GENI_STATUS);
    if (st & 1u) {
        wr32(gUart6, ENUMA_GENI_M_CMD_CTRL, (1u << 2));
        for (unsigned i = 0u; i < 2000u && (rd32(gUart6, ENUMA_GENI_STATUS) & 1u); ++i) {
            IODelay(10u);
        }
        if (rd32(gUart6, ENUMA_GENI_STATUS) & 1u) {
            wr32(gUart6, ENUMA_GENI_M_CMD_CTRL, (1u << 1));
            IODelay(500u);
        }
    }
    if (st & (1u << 12)) {
        wr32(gUart6, ENUMA_GENI_S_CMD_CTRL, (1u << 2));
        for (unsigned i = 0u; i < 2000u && (rd32(gUart6, ENUMA_GENI_STATUS) & (1u << 12)); ++i) {
            IODelay(10u);
        }
        if (rd32(gUart6, ENUMA_GENI_STATUS) & (1u << 12)) {
            wr32(gUart6, ENUMA_GENI_S_CMD_CTRL, (1u << 1));
            IODelay(500u);
        }
    }
}

void initUart6Fifo() {
    cancelActiveSequencers();

    wr32(gUart6, ENUMA_GENI_IRQ_EN, 0u);
    wr32(gUart6, ENUMA_GENI_GSI_EVENT_EN, 0u);
    wr32(gUart6, ENUMA_GENI_M_IRQ_EN, 0u);
    /* Unmask S_RX_FIFO_WATERMARK (bit 26) and S_RX_FIFO_LAST (bit 27) in S_IRQ_EN while
     * keeping top-level GENI_IRQ_EN = 0 so the RX stale engine arms cleanly in FIFO mode. */
    wr32(gUart6, ENUMA_GENI_S_IRQ_EN, (1u << 26) | (1u << 27));
    wr32(gUart6, ENUMA_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    wr32(gUart6, ENUMA_GENI_S_IRQ_CLEAR, 0xFFFFFFFFu);
    wr32(gUart6, ENUMA_GENI_DMA_TX_IRQ_CLR, 0xFFFFFFFFu);
    wr32(gUart6, ENUMA_GENI_DMA_RX_IRQ_CLR, 0xFFFFFFFFu);

    wr32(gUart6, ENUMA_GENI_CGC_CTRL, rd32(gUart6, ENUMA_GENI_CGC_CTRL) | 0x7Fu);
    wr32(gUart6, ENUMA_GENI_DMA_CFG, rd32(gUart6, ENUMA_GENI_DMA_CFG) | 0x0Fu);
    wr32(gUart6, ENUMA_GENI_OUTPUT_CTRL, 0x7Fu);
    wr32(gUart6, ENUMA_GENI_FORCE_DEFAULT, 1u);
    wr32(gUart6, ENUMA_GENI_DMA_MODE_EN, 0u);

    /* TX: 4x8-bit packing (exact byte count in UART_TX_LEN).
     * RX: 1x8-bit packing (stop=1 on vector 0) so every 1-byte IBS control byte and
     * non-4B-aligned HCI event enters RX_FIFO immediately without waiting on RX_STALE. */
    wr32(gUart6, ENUMA_GENI_TX_PACK0, 0x4380Eu);
    wr32(gUart6, ENUMA_GENI_TX_PACK1, 0xC3E0Eu);
    wr32(gUart6, ENUMA_GENI_RX_PACK0, 0x0000000Fu);
    wr32(gUart6, ENUMA_GENI_RX_PACK1, 0x00000000u);
    wr32(gUart6, ENUMA_GENI_BYTE_GRAN, 0u);

    wr32(gUart6, ENUMA_GENI_UART_TX_WORD, 8u);
    wr32(gUart6, ENUMA_GENI_UART_RX_WORD, 8u);
    wr32(gUart6, ENUMA_GENI_UART_TX_STOP, 0u);
    wr32(gUart6, ENUMA_GENI_UART_TX_PARITY, 0u);
    wr32(gUart6, ENUMA_GENI_UART_RX_PARITY, 0u);
    wr32(gUart6, ENUMA_GENI_UART_TX_CFG, 0u);
    wr32(gUart6, ENUMA_GENI_UART_RX_CFG, 0u);
    wr32(gUart6, ENUMA_GENI_UART_LOOPBACK, 0u);
    wr32(gUart6, ENUMA_GENI_UART_RX_STALE, 160u);

    const uint32_t depth = (gUartHwParam1 >> 16) & 0xFFu;
    wr32(gUart6, ENUMA_GENI_RX_WM, 1u);
    wr32(gUart6, ENUMA_GENI_RX_RFR_WM, depth > 4u ? (depth - 2u) : 2u);

    /* 7.3728 MHz / (4 * 16) = 115200 bps exact. */
    const uint32_t div = (gUartClkHz + (115200u * 16u) / 2u) / (115200u * 16u);
    const uint32_t clkCfg = ((div ? div : 1u) << 4) | 1u;
    wr32(gUart6, ENUMA_GENI_M_CLK_CFG, clkCfg);
    wr32(gUart6, ENUMA_GENI_S_CLK_CFG, clkCfg);
    wr32(gUart6, ENUMA_GENI_CLK_SEL, 0u);
    wr32(gUart6, ENUMA_GENI_UART_MANUAL_RFR, 0u);
}

void uart6RxReset() {
    gRxRing.head = 0u;
    gRxRing.count = 0u;
}

void uart6DrainRx() {
    for (unsigned guard = 0u; guard < 64u; ++guard) {
        const uint32_t sirq = rd32(gUart6, ENUMA_GENI_S_IRQ_STATUS);
        const uint32_t rfs = rd32(gUart6, ENUMA_GENI_RX_FIFO_STATUS);
        const uint32_t words = rfs & 0x01FFFFFFu;
        if (words == 0u) {
            if (sirq != 0u) wr32(gUart6, ENUMA_GENI_S_IRQ_CLEAR, sirq);
            break;
        }
        for (uint32_t w = 0u; w < words; ++w) {
            const uint8_t ch = static_cast<uint8_t>(rd32(gUart6, ENUMA_GENI_RX_FIFO) & 0xFFu);
            if (gRxRing.count < sizeof(gRxRing.buf)) {
                const uint32_t tail = (gRxRing.head + gRxRing.count) % sizeof(gRxRing.buf);
                gRxRing.buf[tail] = ch;
                ++gRxRing.count;
            }
        }
        if (sirq != 0u) wr32(gUart6, ENUMA_GENI_S_IRQ_CLEAR, sirq);
    }
}

uint8_t uart6RxPeek(uint32_t idx) {
    return gRxRing.buf[(gRxRing.head + idx) % sizeof(gRxRing.buf)];
}

void uart6RxDrop(uint32_t n) {
    if (n > gRxRing.count) n = gRxRing.count;
    gRxRing.head = (gRxRing.head + n) % sizeof(gRxRing.buf);
    gRxRing.count -= n;
}

void uart6SetFlow(bool enable) {
    const uint32_t cfg = rd32(gUart6, ENUMA_GENI_UART_TX_CFG);
    wr32(gUart6, ENUMA_GENI_UART_TX_CFG, enable ? (cfg & ~2u) : (cfg | 2u));
    wr32(gUart6, ENUMA_GENI_UART_MANUAL_RFR, enable ? 0u : ENUMA_GENI_RFR_OFF);
}

bool uart6SendFifo(const uint8_t *tx, uint32_t txLen) {
    if (!tx || txLen == 0u) return true;
    for (unsigned i = 0u; i < 20000u && (rd32(gUart6, ENUMA_GENI_STATUS) & 1u); ++i) {
        uart6DrainRx();
        IODelay(10u);
    }
    if (rd32(gUart6, ENUMA_GENI_STATUS) & 1u) return false;

    wr32(gUart6, ENUMA_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    wr32(gUart6, ENUMA_GENI_UART_TX_LEN, txLen);
    wr32(gUart6, ENUMA_GENI_M_CMD0, (1u << 27));
    for (uint32_t off = 0u; off < txLen; off += 4u) {
        for (unsigned w = 0u; w < 20000u; ++w) {
            uart6DrainRx();
            if ((rd32(gUart6, ENUMA_GENI_TX_FIFO_STATUS) & 0x0FFFFFFFu) < 12u) break;
            IODelay(5u);
        }
        uint32_t word = 0u;
        for (uint32_t b = 0u; b < 4u && (off + b) < txLen; ++b) {
            word |= static_cast<uint32_t>(tx[off + b]) << (8u * b);
        }
        wr32(gUart6, ENUMA_GENI_TX_FIFO, word);
    }
    for (unsigned i = 0u; i < 40000u; ++i) {
        uart6DrainRx();
        if (!(rd32(gUart6, ENUMA_GENI_STATUS) & 1u) &&
            (rd32(gUart6, ENUMA_GENI_TX_FIFO_STATUS) & 0x0FFFFFFFu) == 0u) {
            return true;
        }
        IODelay(5u);
    }
    return false;
}

bool uart6TryPopEvent(uint8_t *out, uint32_t cap, uint32_t *outLen) {
    uart6DrainRx();
    while (gRxRing.count > 0u) {
        const uint8_t pktType = uart6RxPeek(0u);
        if (pktType == 0x04u) {
            if (gRxRing.count < 3u) return false;
            const uint32_t total = 3u + static_cast<uint32_t>(uart6RxPeek(2u));
            if (gRxRing.count < total) return false;
            const uint32_t copy = total <= cap ? total : cap;
            for (uint32_t i = 0u; i < copy; ++i) out[i] = uart6RxPeek(i);
            uart6RxDrop(total);
            if (outLen) *outLen = copy;
            return true;
        }
        if (pktType == 0x02u) {
            if (gRxRing.count < 5u) return false;
            const uint32_t alen = static_cast<uint32_t>(uart6RxPeek(3u)) |
                                  (static_cast<uint32_t>(uart6RxPeek(4u)) << 8);
            const uint32_t total = 5u + alen;
            if (total > sizeof(gRxRing.buf)) {
                uart6RxDrop(1u);
                continue;
            }
            if (gRxRing.count < total) return false;
            uart6RxDrop(total);
            continue;
        }
        if (pktType == ENUMA_QCA_IBS_WAKE_IND) {
            uart6RxDrop(1u);
            static const uint8_t kWakeAck[1] = {ENUMA_QCA_IBS_WAKE_ACK};
            (void)uart6SendFifo(kWakeAck, 1u);
            continue;
        }
        uart6RxDrop(1u);
    }
    return false;
}

bool uart6WaitCmdComplete(uint16_t opcode, uint8_t *out, uint32_t cap, uint32_t *outLen,
                          unsigned timeoutMs, bool ignoreNonZeroTlv) {
    const uint64_t tStart = mach_absolute_time();
    const uint64_t limitNs = static_cast<uint64_t>(timeoutMs) * 1000000ULL;
    uint8_t ev[260];
    uint32_t evLen = 0u;
    for (;;) {
        while (uart6TryPopEvent(ev, sizeof(ev), &evLen)) {
            if (evLen >= 7u && ev[0] == 0x04u && ev[1] == 0x0Eu) {
                const uint16_t evOp = static_cast<uint16_t>(ev[4]) |
                                      (static_cast<uint16_t>(ev[5]) << 8);
                if (evOp == opcode) {
                    if (ignoreNonZeroTlv && opcode == 0xFC00u && evLen >= 8u &&
                        ev[7] == 0x1Eu && ev[6] != 0u) {
                        continue;
                    }
                    const uint32_t copy = evLen <= cap ? evLen : cap;
                    if (out && copy > 0u) memcpy(out, ev, copy);
                    if (outLen) *outLen = copy;
                    return true;
                }
            }
        }
        uint64_t elapsedNs = 0ULL;
        absolutetime_to_nanoseconds(mach_absolute_time() - tStart, &elapsedNs);
        if (elapsedNs >= limitNs) return false;
        IODelay(100u);
    }
}

bool uart6HciCmdSync(uint16_t opcode, const uint8_t *params, uint8_t plen,
                     uint8_t *out, uint32_t cap, uint32_t *outLen, unsigned timeoutMs) {
    uint8_t frame[260];
    frame[0] = 0x01u;
    frame[1] = static_cast<uint8_t>(opcode & 0xFFu);
    frame[2] = static_cast<uint8_t>(opcode >> 8);
    frame[3] = plen;
    if (plen > 0u && params) memcpy(frame + 4u, params, plen);
    if (!uart6SendFifo(frame, 4u + static_cast<uint32_t>(plen))) return false;
    return uart6WaitCmdComplete(opcode, out, cap, outLen, timeoutMs, false);
}

bool uart6SwitchBaud(uint32_t baud, uint8_t qcaCode) {
    uart6SetFlow(false);
    const uint8_t cmd[5] = {0x01u, 0x48u, 0xFCu, 0x01u, qcaCode};
    if (!uart6SendFifo(cmd, sizeof(cmd))) {
        uart6SetFlow(true);
        return false;
    }
    IOSleep(2u);

    /* Stop RX secondary sequencer cleanly before changing SE6 RCG frequency. */
    if (rd32(gUart6, ENUMA_GENI_STATUS) & (1u << 12)) {
        wr32(gUart6, ENUMA_GENI_S_CMD_CTRL, (1u << 2));
        for (unsigned i = 0u; i < 2000u && (rd32(gUart6, ENUMA_GENI_STATUS) & (1u << 12)); ++i) {
            IODelay(10u);
        }
        if (rd32(gUart6, ENUMA_GENI_STATUS) & (1u << 12)) {
            wr32(gUart6, ENUMA_GENI_S_CMD_CTRL, (1u << 1));
            IODelay(500u);
        }
    }

    uint32_t hz = 0u;
    if (!setUart6ClockSource(baud, &hz)) {
        uart6SetFlow(true);
        return false;
    }
    gUartClkHz = hz;
    const uint32_t target = baud * 16u;
    const uint32_t div = (hz + target / 2u) / target;
    const uint32_t clkCfg = ((div ? div : 1u) << 4) | 1u;
    wr32(gUart6, ENUMA_GENI_M_CLK_CFG, clkCfg);
    wr32(gUart6, ENUMA_GENI_S_CLK_CFG, clkCfg);
    wr32(gUart6, ENUMA_GENI_CLK_SEL, 0u);

    uart6RxReset();
    wr32(gUart6, ENUMA_GENI_S_IRQ_CLEAR, 0xFFFFFFFFu);
    wr32(gUart6, ENUMA_GENI_S_CMD0, (1u << 27) | (1u << 7));
    IODelay(200u);
    uart6SetFlow(true);

    uint8_t ev[32];
    uint32_t evLen = 0u;
    (void)uart6WaitCmdComplete(0xFC48u, ev, sizeof(ev), &evLen, 300u, false);
    IOSleep(25u);
    uart6DrainRx();
    uart6RxReset();
    return true;
}

bool qcaDownloadTlv(const uint8_t *data, uint32_t len, uint8_t dnldMode) {
    if (!data || len < 4u) return false;
    uint8_t frame[4u + 2u + ENUMA_QCA_TLV_MAX_SEG];
    uint8_t ev[32];
    uint32_t evLen = 0u;
    uint32_t off = 0u;

    while (off < len) {
        const uint32_t rem = len - off;
        const uint32_t seg = rem > ENUMA_QCA_TLV_MAX_SEG ? ENUMA_QCA_TLV_MAX_SEG : rem;
        const bool isLast = (off + seg >= len);

        frame[0] = 0x01u;
        frame[1] = 0x00u;
        frame[2] = 0xFCu;
        frame[3] = static_cast<uint8_t>(2u + seg);
        frame[4] = 0x1Eu; /* EDL_PATCH_TLV_REQ_CMD */
        frame[5] = static_cast<uint8_t>(seg);
        memcpy(frame + 6u, data + off, seg);

        if (!uart6SendFifo(frame, 6u + seg)) return false;
        off += seg;

        /* QCA_SKIP_EVT_VSE_CC (3): skip per-chunk CC on intermediate segments,
         * but ALWAYS wait for final CC (status 0) on the last segment.
         * NVM (dnldMode 0): wait for CC on every segment. */
        const bool waitCc = isLast || (dnldMode == 0u) || (dnldMode == 1u);
        if (waitCc) {
            if (!uart6WaitCmdComplete(0xFC00u, ev, sizeof(ev), &evLen,
                                      isLast ? 2000u : 500u, true)) {
                return false;
            }
            if (evLen < 7u || ev[6] != 0u) return false;
        } else {
            uart6DrainRx();
            if (gRxRing.count > 1024u) uart6RxReset();
        }
    }
    return true;
}

bool btIbsWakeSync(unsigned timeoutMs) {
    static const uint8_t kWakeInd[1] = {ENUMA_QCA_IBS_WAKE_IND};
    static const uint8_t kWakeAck[1] = {ENUMA_QCA_IBS_WAKE_ACK};
    if (!uart6SendFifo(kWakeInd, 1u)) return false;
    gIbs.wake_tx_cnt++;
    const uint64_t deadline = btNowNs() + static_cast<uint64_t>(timeoutMs) * 1000000ULL;
    while (btNowNs() < deadline) {
        uart6DrainRx();
        while (gRxRing.count > 0u) {
            const uint8_t ty = uart6RxPeek(0u);
            if (ty == ENUMA_QCA_IBS_WAKE_ACK) {
                uart6RxDrop(1u);
                gIbs.ack_rx_cnt++;
                return true;
            }
            if (ty == ENUMA_QCA_IBS_WAKE_IND) {
                uart6RxDrop(1u);
                (void)uart6SendFifo(kWakeAck, 1u);
                gIbs.wake_rx_cnt++;
                continue;
            }
            if (ty == ENUMA_QCA_IBS_SLEEP_IND) {
                uart6RxDrop(1u);
                gIbs.sleep_rx_cnt++;
                continue;
            }
            break;
        }
        IODelay(100u);
    }
    return false;
}

void publishBtAddress() {
    if (gAddrPublished) return;

    uint64_t hash = 0xcbf29ce484222325ULL;
    static const char kDomain[] = "unixnu-enuma-bluetooth";
    for (unsigned i = 0u; i < sizeof(kDomain) - 1u; ++i) {
        hash = (hash ^ static_cast<uint8_t>(kDomain[i])) * 0x100000001b3ULL;
    }
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (chosen) {
        OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
        if (id && id->getLength() >= 4u) {
            const uint8_t *seed = static_cast<const uint8_t *>(id->getBytesNoCopy());
            for (unsigned i = 0u; i < id->getLength(); ++i) {
                hash = (hash ^ seed[i]) * 0x100000001b3ULL;
            }
        }
    }
    for (unsigned i = 0u; i < 6u; ++i) {
        gBtAddr[i] = static_cast<uint8_t>(hash >> (i * 8u));
    }
    gBtAddr[0] = (gBtAddr[0] & 0xFEu) | 0x02u; /* locally administered unicast */

    if (chosen) {
        (void)chosen->setProperty("mac-address-bluetooth0", gBtAddr, 6u);
    }
    IORegistryEntry *node = IORegistryEntry::fromPath("/arm-io/bluetooth", gIODTPlane);
    if (node) {
        (void)node->setProperty("local-mac-address", gBtAddr, 6u);
    }
    if (!gBtRadioSvc) {
        IOService *radio = new IOService;
        if (radio && radio->init()) {
            radio->setName("bluetooth");
            uint32_t enc = 1u;
            uint32_t spd = ENUMA_BT_OPER_BAUD_HZ;
            (void)radio->setProperty("device_type", "bluetooth");
            (void)radio->setProperty("transport-encoding", &enc, sizeof(enc));
            (void)radio->setProperty("transport-speed", &spd, sizeof(spd));
            (void)radio->setProperty("local-mac-address", gBtAddr, 6u);
            IOService *plat = IOService::getPlatform();
            if (plat && radio->attach(plat)) {
                gBtRadioSvc = radio;
                radio->registerService();
            } else {
                radio->release();
            }
        } else if (radio) {
            radio->release();
        }
    }
    if (node) node->release();
    if (chosen) chosen->release();
    gAddrPublished = true;
}

int btProbeRom115k() {
    updateDiag(1, 2, 0);
    const int railRc = powerOnBtRails();
    if (railRc != 0) return railRc;

    updateDiag(1, 3, 0);
    if (!enableUart6Clocks()) return -110;

    gUartHwParam1 = rd32(gUart6, ENUMA_GENI_HW_PARAM1);
    const uint32_t ifDis = rd32(gUart6, ENUMA_GENI_IF_DISABLE);
    if (ifDis & 1u) return -95; /* FIFO interface disabled; DMA-only not expected on SE6 */

    updateDiag(1, 4, 0);
    configureBtPinsAndReset();

    updateDiag(1, 5, 0);
    initUart6Fifo();
    wr32(gUart6, ENUMA_GENI_S_CMD0, (1u << 27) | (1u << 7));
    IODelay(200u);

    static const uint8_t kGetVerCmd[5] = {0x01u, 0x00u, 0xFCu, 0x01u, 0x19u};
    wr32(gUart6, ENUMA_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    wr32(gUart6, ENUMA_GENI_UART_TX_LEN, sizeof(kGetVerCmd));
    wr32(gUart6, ENUMA_GENI_M_CMD0, (1u << 27));
    for (uint32_t off = 0u; off < sizeof(kGetVerCmd); off += 4u) {
        uint32_t word = 0u;
        for (uint32_t b = 0u; b < 4u && (off + b) < sizeof(kGetVerCmd); ++b) {
            word |= static_cast<uint32_t>(kGetVerCmd[off + b]) << (8u * b);
        }
        wr32(gUart6, ENUMA_GENI_TX_FIFO, word);
    }

    uint8_t rxBuf[64] = {};
    uint32_t got = 0u;
    unsigned idleMs = 0u;
    for (unsigned ms = 0u; ms < 500u && got < sizeof(rxBuf); ++ms) {
        const uint32_t words = rd32(gUart6, ENUMA_GENI_RX_FIFO_STATUS) & 0x01FFFFFFu;
        if (words > 0u) {
            idleMs = 0u;
            for (uint32_t w = 0u; w < words && got < sizeof(rxBuf); ++w) {
                rxBuf[got++] = static_cast<uint8_t>(rd32(gUart6, ENUMA_GENI_RX_FIFO) & 0xFFu);
            }
        } else if (got >= 21u) {
            if (++idleMs >= 15u) break;
        }
        IOSleep(1u);
    }

    gVer = {};
    if (!enuma_qca_parse_ver_evt(rxBuf, got, &gVer)) {
        IOLog("[ENUMA bt] ROM version probe failed rx=%u\n", got);
        return -61;
    }
    IOLog("[ENUMA bt] QCA6390 ROM soc=0x%08x rom=0x%04x patch=0x%04x\n",
          gVer.soc_id, gVer.rom_ver, gVer.patch_ver);
    return 0;
}

int btBootPatchedHardware() {
    const size_t fwSize = static_cast<size_t>(g_qca6390_bt_fw_end - g_qca6390_bt_fw);
    const size_t nvSize = static_cast<size_t>(g_qca6390_bt_nv_end - g_qca6390_bt_nv);
    if (fwSize < 40u || nvSize < 32u) return -2;

    enuma_bt_ibs_reset(&gIbs, false);
    const int prc = btProbeRom115k();
    if (prc != 0) return prc;

    uart6RxReset();
    uart6DrainRx();
    uart6RxReset();

    updateDiag(1, 6, 0);
    if (!uart6SwitchBaud(ENUMA_BT_OPER_BAUD_HZ, ENUMA_QCA_BAUD_3200000)) return -5;

    uint8_t ev[260];
    uint32_t evLen = 0u;
    const uint8_t getVerParam[1] = {0x19u};
    if (!uart6HciCmdSync(0xFC00u, getVerParam, 1u, ev, sizeof(ev), &evLen, 500u)) return -110;

    updateDiag(1, 7, 0);
    const uint8_t tlvDnldMode = g_qca6390_bt_fw[14];
    if (!qcaDownloadTlv(g_qca6390_bt_fw, static_cast<uint32_t>(fwSize), tlvDnldMode)) {
        return -71;
    }
    IOSleep(10u);

    updateDiag(1, 8, 0);
    uint8_t bdLe[6];
    for (unsigned i = 0u; i < 6u; ++i) bdLe[i] = gBtAddr[5u - i];
    uint8_t *nvmCopy = static_cast<uint8_t *>(IOMallocData(nvSize));
    if (!nvmCopy) return -12;
    memcpy(nvmCopy, g_qca6390_bt_nv, nvSize);
    (void)enuma_qca_patch_nvm(nvmCopy, nvSize, ENUMA_QCA_BAUD_3200000, true, false);
    (void)enuma_qca_patch_nvm_bdaddr(nvmCopy, nvSize, bdLe);
    const bool nvmOk = qcaDownloadTlv(nvmCopy, static_cast<uint32_t>(nvSize), 0u);
    IOFreeData(nvmCopy, nvSize);
    if (!nvmOk) return -72;

    updateDiag(1, 9, 0);
    static const uint8_t kDisableLog[2] = {0x14u, 0x00u};
    (void)uart6HciCmdSync(0xFC17u, kDisableLog, sizeof(kDisableLog), ev, sizeof(ev), &evLen, 1000u);
    if (!uart6HciCmdSync(0x0C03u, nullptr, 0u, ev, sizeof(ev), &evLen, 2000u) ||
        evLen < 7u || ev[6] != 0u) {
        return -73;
    }
    IOSleep(25u);

    /* QCA6390 activates IBS after HCI_Reset; wake explicitly before post-reset HCI commands. */
    (void)btIbsWakeSync(50u);
    (void)uart6HciCmdSync(0xFC14u, gBtAddr, 6u, ev, sizeof(ev), &evLen, 1000u);
    if (uart6HciCmdSync(0x1009u, nullptr, 0u, ev, sizeof(ev), &evLen, 1000u) &&
        evLen >= 13u && ev[6] == 0u) {
        memcpy(gBtBdAddrReadback, ev + 7u, 6u);
        IOLog("[ENUMA bt] HCI 0x1009 bdaddr=%02x:%02x:%02x:%02x:%02x:%02x\n",
              gBtBdAddrReadback[5], gBtBdAddrReadback[4], gBtBdAddrReadback[3],
              gBtBdAddrReadback[2], gBtBdAddrReadback[1], gBtBdAddrReadback[0]);
    }
    uart6DrainRx();
    uart6RxReset();
    /* Start runtime worker in IBS ASLEEP so first H4 command performs 0xFD -> 0xFC handshake. */
    enuma_bt_ibs_reset(&gIbs, true);
    updateDiag(2, 10, 0);
    return 0;
}

void btWakeCb(void *) {
    __atomic_store_n(&gBtWake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gBtWake)));
}

int btPowerCb(void *, bool enabled) {
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&gBtPowerReq, &expected, enabled ? 1u : 2u,
                                     false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return 16; /* EBUSY */
    }
    btWakeCb(nullptr);
    return 0;
}

bool btPumpRxToHost() {
    uart6DrainRx();
    bool work = false;
    while (gRxRing.count > 0u) {
        const uint8_t ty = uart6RxPeek(0u);
        EnumaBtIbsAction act = ENUMA_BT_IBS_ACT_NONE;
        if (enuma_bt_ibs_on_rx_byte(&gIbs, ty, btNowNs(), &act)) {
            uart6RxDrop(1u);
            if (act == ENUMA_BT_IBS_ACT_SEND_ACK) {
                static const uint8_t kWakeAck[1] = {ENUMA_QCA_IBS_WAKE_ACK};
                (void)uart6SendFifo(kWakeAck, 1u);
                work = true;
            } else if (ty == ENUMA_QCA_IBS_WAKE_ACK && gIbs.tx_state == ENUMA_BT_IBS_AWAKE) {
                work = true;
            }
            continue;
        }

        uint8_t hdr[5] = {};
        const uint32_t hdrCopy = gRxRing.count < 5u ? gRxRing.count : 5u;
        for (uint32_t i = 0u; i < hdrCopy; ++i) hdr[i] = uart6RxPeek(i);

        size_t total = 0u;
        const EnumaH4FrameStatus st = enuma_h4_frame_len(
            hdr, gRxRing.count, sizeof(gWorkerRxPkt), &total);
        if (st == ENUMA_H4_INVALID) {
            gBtTelem.h4_invalid_drops++;
            uart6RxDrop(1u);
            continue;
        }
        if (st == ENUMA_H4_INCOMPLETE) {
            break;
        }
        if (enuma_h4_is_qca_debug_acl(hdr, hdrCopy)) {
            uart6RxDrop(static_cast<uint32_t>(total));
            continue;
        }
        for (size_t i = 0u; i < total; ++i) {
            gWorkerRxPkt[i] = uart6RxPeek(static_cast<uint32_t>(i));
        }
        if (enuma_bt_transport_active()) {
            const uint32_t taken = enuma_bt_transport_receive(
                gWorkerRxPkt, static_cast<uint32_t>(total));
            if (taken < total) break; /* backpressure */
            gRxFrames++;
            enuma_bt_telemetry_on_rx(&gBtTelem, gWorkerRxPkt, total);
        }
        uart6RxDrop(static_cast<uint32_t>(total));
        work = true;
    }
    return work;
}

void btWorker(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "enuma-bt-svc");
    /* Let early Wi-Fi / PCIe RPMh rail bring-up settle before sharing apps_rsc TCS0. */
    IOSleep(250u);

    if (!ensureMapped()) {
        updateDiag(-1, 1, -12);
        return;
    }
    updateDiag(1, 1, 0);
    publishBtAddress();

    const struct enuma_bt_transport_ops ops = {nullptr, btWakeCb, btPowerCb};
    (void)enuma_bt_transport_init(&ops);

    int32_t state = 1;
    int err = btBootPatchedHardware();
    state = (err == 0) ? 2 : -1;
    if (err == 0) {
        attachBtUart6Irq();
    }
    updateDiag(state, err == 0 ? 10 : enuma_bt_diag[1], err);
    enuma_bt_transport_power_result(err == 0, err < 0 ? -err : err,
                                    "qca6390-htbtfw20", ENUMA_BT_OPER_BAUD_HZ);
    IOLog("[ENUMA bt] boot rc=%d bd=%02x:%02x:%02x:%02x:%02x:%02x\n",
          err, gBtAddr[0], gBtAddr[1], gBtAddr[2], gBtAddr[3], gBtAddr[4], gBtAddr[5]);

    uint32_t txLen = 0u;
    bool wasActive = false;
    uint64_t nextDiagAt = 0ULL;

    for (;;) {
        const uint32_t req = __atomic_exchange_n(&gBtPowerReq, 0u, __ATOMIC_ACQ_REL);
        if (req == 1u) {
            if (state != 2) {
                state = 1;
                updateDiag(state, 1, 0);
                err = btBootPatchedHardware();
                state = (err == 0) ? 2 : -1;
                updateDiag(state, err == 0 ? 10 : enuma_bt_diag[1], err);
                enuma_bt_transport_power_result(err == 0, err < 0 ? -err : err,
                                                "qca6390-htbtfw20", ENUMA_BT_OPER_BAUD_HZ);
            } else {
                enuma_bt_transport_power_result(true, 0, "qca6390-htbtfw20", ENUMA_BT_OPER_BAUD_HZ);
            }
        } else if (req == 2u) {
            txLen = 0u;
            /* Never turn off shared QCA6390 rails while Wi-Fi may be active. */
            enuma_bt_transport_power_result(false, 0, "qca6390-htbtfw20", ENUMA_BT_OPER_BAUD_HZ);
        }

        const bool active = enuma_bt_transport_active();
        if (active != wasActive) {
            if (!active) txLen = 0u;
            wasActive = active;
        }

        bool busy = false;
        const uint64_t nowNs = btNowNs();
        if (state == 2) {
            if (btPumpRxToHost()) busy = true;
            if (active && txLen < sizeof(gWorkerTxBuf)) {
                const uint32_t got = enuma_bt_transport_tx_take(
                    gWorkerTxBuf + txLen,
                    static_cast<uint32_t>(sizeof(gWorkerTxBuf) - txLen));
                if (got > 0u) {
                    txLen += got;
                    busy = true;
                }
            }
            if (txLen > 0u) {
                EnumaBtIbsAction act = ENUMA_BT_IBS_ACT_NONE;
                const bool wasAsleep = (gIbs.tx_state == ENUMA_BT_IBS_ASLEEP);
                if (!enuma_bt_ibs_prepare_tx(&gIbs, nowNs, &act) &&
                    act == ENUMA_BT_IBS_ACT_SEND_WAKE) {
                    static const uint8_t kWakeInd[1] = {ENUMA_QCA_IBS_WAKE_IND};
                    (void)uart6SendFifo(kWakeInd, 1u);
                    if (wasAsleep) {
                        for (unsigned p = 0u; p < 50u && gIbs.tx_state == ENUMA_BT_IBS_WAKING; ++p) {
                            IODelay(100u);
                            (void)btPumpRxToHost();
                        }
                    }
                    busy = true;
                }
            }
            while (txLen > 0u && (!gIbs.enabled || gIbs.tx_state == ENUMA_BT_IBS_AWAKE)) {
                size_t flen = 0u;
                const EnumaH4FrameStatus st = enuma_h4_frame_len(
                    gWorkerTxBuf, txLen, sizeof(gWorkerTxBuf), &flen);
                if (st == ENUMA_H4_INVALID) {
                    if (gWorkerTxBuf[0] == 0x01u || gWorkerTxBuf[0] == 0x02u ||
                        gWorkerTxBuf[0] == 0x03u || gWorkerTxBuf[0] == 0x05u) {
                        txLen = 0u;
                        break;
                    }
                    memmove(gWorkerTxBuf, gWorkerTxBuf + 1u, --txLen);
                    continue;
                }
                if (st == ENUMA_H4_INCOMPLETE) break;

                static uint32_t sTxRetryStreak = 0u;
                static uint32_t sTxErrCount = 0u;
                static uint32_t sTxDropCount = 0u;
                const bool sent = uart6SendFifo(gWorkerTxBuf, static_cast<uint32_t>(flen));
                const int txAct = enuma_bt_tx_handle_result(sent, &sTxRetryStreak,
                                                            &sTxErrCount, &sTxDropCount);
                if (txAct == 0) {
                    /* Retain frame in gWorkerTxBuf and retry on next worker pass. */
                    break;
                }
                if (txAct > 0) {
                    gTxFrames++;
                    enuma_bt_telemetry_on_tx(&gBtTelem, gWorkerTxBuf, flen);
                    enuma_bt_ibs_on_tx_frame(&gIbs, btNowNs());
                }
                txLen -= static_cast<uint32_t>(flen);
                if (txLen > 0u) memmove(gWorkerTxBuf, gWorkerTxBuf + flen, txLen);
                busy = true;
            }
            if (enuma_bt_ibs_check_idle(&gIbs, txLen > 0u, btNowNs()) == ENUMA_BT_IBS_ACT_SEND_SLEEP) {
                static const uint8_t kSleepInd[1] = {ENUMA_QCA_IBS_SLEEP_IND};
                const bool sleepSent = uart6SendFifo(kSleepInd, 1u);
                enuma_bt_ibs_commit_sleep(&gIbs, sleepSent);
                if (!sleepSent) busy = true;
            }
        }

        if (busy) {
            gBtLastActivityNs = nowNs;
        }
        if (busy || nowNs >= nextDiagAt) {
            updateDiag(state, enuma_bt_diag[1], err);
            nextDiagAt = nowNs + 500000000ULL;
        }

        if (!busy) {
            if (!__atomic_exchange_n(&gBtWake, 0u, __ATOMIC_ACQ_REL)) {
                if (gBtIrqAttached && state == 2 && gUart6.va) {
                    wr32(gUart6, ENUMA_GENI_S_IRQ_EN, (1u << 26) | (1u << 27));
                    __asm__ volatile("dsb sy" ::: "memory");
                    if (rd32(gUart6, ENUMA_GENI_RX_FIFO_STATUS) != 0u) {
                        continue;
                    }
                }
                const bool screenOff = (&enuma_bl_diag != nullptr) &&
                    (__atomic_load_n(&enuma_bl_diag[3], __ATOMIC_RELAXED) == 0u) &&
                    (__atomic_load_n(&enuma_bl_diag[5], __ATOMIC_RELAXED) == 0u);
                uint32_t sleepMs = enuma_bt_idle_sleep_ms(
                    active, screenOff, txLen > 0u,
                    gIbs.tx_state != ENUMA_BT_IBS_ASLEEP,
                    gIbs.rx_awake,
                    nowNs, gBtLastActivityNs);
                if (gBtIrqAttached && __atomic_load_n(&enuma_bt_irq_diag[1], __ATOMIC_RELAXED) > 0u &&
                    txLen == 0u && gIbs.tx_state == ENUMA_BT_IBS_ASLEEP && sleepMs < 500u) {
                    sleepMs = 500u;
                }
                if (sleepMs >= 50u) gBtSleepBackoffCnt++;
                assert_wait_timeout(
                    reinterpret_cast<event_t>(const_cast<uint32_t *>(&gBtWake)),
                    THREAD_UNINT, sleepMs, NSEC_PER_MSEC);
                if (!__atomic_exchange_n(&gBtWake, 0u, __ATOMIC_ACQ_REL)) {
                    const wait_result_t wr = thread_block(THREAD_CONTINUE_NULL);
                    if (wr == THREAD_TIMED_OUT) {
                        __atomic_fetch_add(&enuma_bt_irq_diag[3], 1u, __ATOMIC_RELAXED);
                    } else {
                        __atomic_fetch_add(&enuma_bt_irq_diag[2], 1u, __ATOMIC_RELAXED);
                    }
                } else {
                    clear_wait(current_thread(), THREAD_AWAKENED);
                    __atomic_fetch_add(&enuma_bt_irq_diag[2], 1u, __ATOMIC_RELAXED);
                }
            }
        }
    }
}

}  // namespace

extern "C" void enuma_bt_start(void) {
    static bool started = false;
    if (started) return;
    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("enuma-bt", &mode, sizeof(mode)) || mode < 1u) {
        return;
    }
    started = true;
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(btWorker, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
    } else {
        updateDiag(-1, 0, -12);
    }
}
