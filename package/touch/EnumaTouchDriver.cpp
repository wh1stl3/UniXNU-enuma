// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real Novatek NT36523 SPI touch driver for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Connects QcomGeniSpi (spi@990000) + Nvt36523 protocol to NativeHidInput.cpp.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "EnumaFrameTrace.h"
#include "../power/EnumaFreqOptPolicy.h"
#include "EnumaGeniI2c.h"
#include "EnumaTouchGuard.h"
#include "GeniSpi.h"
#include "Nvt36523.h"
}
#include "nvt36523_fw_blob.h"

#define ENUMA_GCC_BASE_PHYS      0x00100000ULL
#define ENUMA_GCC_SIZE           0x00080000ULL
#define GCC_APCS_CLK_ENA_VOTE_1  0x52008u
#define GCC_QUPV3_S4_CMD_RCGR    0x174D0u
#define GCC_QUPV3_S4_CFG_RCGR    0x174D4u
#define GCC_QUPV3_SE4_VOTE_MASK  ((1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 14))
#define ENUMA_TLMM_SPI_PHYS      0x0F908000ULL  // SM8250 TLMM_NORTH (0x0F900000) + gpio8..11 (qup4)
#define ENUMA_TLMM_SPI_SIZE      0x00004000ULL
#define ENUMA_TLMM_IRQ_PHYS      0x0F527000ULL  // SM8250 TLMM_SOUTH (0x0F500000) + gpio39 (touch IRQ)
#define ENUMA_TLMM_IRQ_SIZE      0x00001000ULL

#define ENUMA_SPI_BASE_PHYS      0x00990000ULL
#define ENUMA_SPI_SIZE           0x00004000ULL
#define ENUMA_QUP_WRAPPER_PHYS   0x009C0000ULL
#define ENUMA_QUP_WRAPPER_SIZE   0x00002000ULL
#define ENUMA_SPI_SPEED_HZ          19200000u
#define ENUMA_SPI_SCLK_HZ           19200000u
#define ENUMA_TOUCH_POLL_ACTIVE_MS  4u    // 250Hz while finger down or within release tail
#define ENUMA_TOUCH_POLL_IDLE_MS    8u    // 125Hz while screen on & idle
#define ENUMA_TOUCH_POLL_OFF_MS     200u  // fallback only if IRQ unavailable
#define ENUMA_TOUCH_ACTIVE_TAIL_NS  (250ULL * 1000000ULL)
#define ENUMA_PDC_PHYS              0x0B220000ULL
#define ENUMA_PDC_SIZE              0x00002000ULL
#define ENUMA_PDC_ENABLE_BANK       0x0010u
#define ENUMA_PDC_IRQ_CFG           0x0110u
#define ENUMA_PDC_TOUCH_PIN         73u          // live.dts gpio39 -> PDC pin 0x49 (73)
#define ENUMA_TOUCH_GIC_INTID       (32u + 553u) // SPI 0x1e0 + 73 = 553 -> INTID 585

extern "C" IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                                      uint32_t *rb, uint64_t *router) __attribute__((weak_import));
extern "C" IOReturn armcpu_spi_mask(uint32_t intid, bool masked) __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_touch_down_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_scroll_ns __attribute__((weak_import));
extern "C" volatile uint64_t enuma_last_drag_ns __attribute__((weak_import));

static int g_touch_down_x = 0;
static int g_touch_down_y = 0;
static bool g_touch_down_valid = false;
static bool g_touch_kicked_gpu_for_stroke = false;

static volatile uint32_t g_touch_irq_seq = 0u;
static volatile uint32_t g_touch_irqs = 0u;

static void touch_gpio_isr(void *)
{
    __atomic_fetch_add(&g_touch_irqs, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_touch_irq_seq, 1u, __ATOMIC_SEQ_CST);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_touch_irq_seq)));
}

extern "C" void enuma_touch_wake(void)
{
    __atomic_fetch_add(&g_touch_irq_seq, 1u, __ATOMIC_SEQ_CST);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_touch_irq_seq)));
}

static constexpr int kHidMaxX = NVT36523_HID_X_MAX - 1;
static constexpr int kHidMaxY = NVT36523_HID_Y_MAX - 1;

extern "C" {
volatile uint32_t native_touch_seq = 0;
volatile uint32_t native_touch_count = 0;
volatile uint32_t native_touch_hid_reports = 0;
volatile int native_touch_xs[12] = {};
volatile int native_touch_ys[12] = {};
volatile int native_touch_ids[12] = {};
volatile uint32_t enuma_touch_diag[6] = {};
volatile uint64_t enuma_last_touch_ns = 0ULL;
extern volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
}

static void (*g_touch_sink)(void *) = nullptr;
static void *g_touch_sink_ctx = nullptr;

extern "C" void native_touch_set_sink(void (*fn)(void *), void *ctx)
{
    __atomic_store_n(&g_touch_sink_ctx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&g_touch_sink, fn, __ATOMIC_RELEASE);
}

static uint32_t mmio_rd(void *ctx, uint32_t reg)
{
    volatile uint32_t *base = static_cast<volatile uint32_t *>(ctx);
    return base[reg / 4];
}

static uint32_t wrapper_rd_stub(void *, uint32_t reg)
{
    return (reg == QUPV3_HW_VER_REG) ? 0x20000000u : 0u;
}

static void mmio_wr(void *ctx, uint32_t reg, uint32_t val)
{
    volatile uint32_t *base = static_cast<volatile uint32_t *>(ctx);
    base[reg / 4] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void mmio_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static int spi_bus_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len)
{
    struct geni_spi *spi = static_cast<struct geni_spi *>(ctx);
    return geni_spi_transfer(spi, tx, rx, len, 0);
}

static void spi_bus_delay_ms(void *, unsigned ms)
{
    IOSleep(ms);
}

static inline uint64_t touch_now_ns(void)
{
    uint64_t ticks = 0ULL, ns = 0ULL;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    return ns;
}

static void normalize_contacts(struct nvt36523_contact *cur, unsigned count,
                               const struct nvt36523_contact *prev, unsigned prev_count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (cur[i].x < 0) cur[i].x = 0;
        else if (cur[i].x > kHidMaxX) cur[i].x = kHidMaxX;
        if (cur[i].y < 0) cur[i].y = 0;
        else if (cur[i].y > kHidMaxY) cur[i].y = kHidMaxY;
        // Note: do NOT snap y >= kHidMaxY - kEdgeY to kHidMaxY; in landscape
        // orientation that warps bottom-left keyboard keys (e.g. ".?123") into
        // the bezel edge zone. NativeHidInput's edge::kEdgeX/Y already handles
        // true bezel edge gestures accurately for 1600x2560.
        (void)prev;
        (void)prev_count;
    }
}

extern "C" {
extern void enuma_gpu_dcvs_kick(void) __attribute__((weak));
extern void enuma_cpufreq_kick(void) __attribute__((weak));
}

static void publish_contacts(const struct nvt36523_contact *contacts, unsigned count)
{
    if (count > NVT36523_MAX_FINGERS) count = NVT36523_MAX_FINGERS;
    uint32_t seq = native_touch_seq;
    native_touch_seq = seq + 1;
    __asm__ volatile("dmb ish" ::: "memory");
    for (unsigned i = 0; i < count; ++i) {
        native_touch_ids[i] = contacts[i].id;
        native_touch_xs[i] = contacts[i].x;
        native_touch_ys[i] = contacts[i].y;
    }
    const uint32_t prev_count = native_touch_count;
    native_touch_count = count;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = seq + 2;
    const uint64_t t_now = touch_now_ns();
    __atomic_store_n(&enuma_last_touch_ns, t_now, __ATOMIC_RELEASE);
    if (count > 0u) {
        if (prev_count == 0u) {
            g_touch_down_x = contacts[0].x;
            g_touch_down_y = contacts[0].y;
            g_touch_down_valid = true;
            g_touch_kicked_gpu_for_stroke = false;
            if (&enuma_last_touch_down_ns) {
                /* HyperOS OS1.0.3.0: short tap lifts Little only (1344 MHz x 120 ms). */
                __atomic_store_n(&enuma_last_touch_down_ns, t_now, __ATOMIC_RELEASE);
            }
            if (&enuma_cpufreq_kick) enuma_cpufreq_kick();
        } else if (g_touch_down_valid) {
            const int32_t dx = static_cast<int32_t>(contacts[0].x) - static_cast<int32_t>(g_touch_down_x);
            const int32_t dy = static_cast<int32_t>(contacts[0].y) - static_cast<int32_t>(g_touch_down_y);
            const enum enuma_touch_gesture g = enuma_touch_classify_gesture(dx, dy);
            if (g >= ENUMA_GESTURE_SCROLL) {
                if (&enuma_last_scroll_ns)
                    __atomic_store_n(&enuma_last_scroll_ns, t_now, __ATOMIC_RELEASE);
                if (g == ENUMA_GESTURE_DRAG && &enuma_last_drag_ns)
                    __atomic_store_n(&enuma_last_drag_ns, t_now, __ATOMIC_RELEASE);
                if (!g_touch_kicked_gpu_for_stroke) {
                    g_touch_kicked_gpu_for_stroke = true;
                    if (&enuma_cpufreq_kick) enuma_cpufreq_kick();
                    if (&enuma_gpu_dcvs_kick) enuma_gpu_dcvs_kick();
                }
            }
        }
    } else {
        g_touch_down_valid = false;
        g_touch_kicked_gpu_for_stroke = false;
    }
    enuma_touch_diag[4] = enuma_touch_diag[4] + 1u;
    enuma_touch_diag[5] = count > 0
        ? ((static_cast<uint32_t>(contacts[0].x) << 16) |
           (static_cast<uint32_t>(contacts[0].y) & 0xFFFFu))
        : 0u;

    void (*fn)(void *) = __atomic_load_n(&g_touch_sink, __ATOMIC_ACQUIRE);
    void *ctx = __atomic_load_n(&g_touch_sink_ctx, __ATOMIC_ACQUIRE);
    if (fn) fn(ctx);
}

extern "C" int enuma_touch_inject_point(int x_px, int y_px, int down)
{
    if (x_px < 0) x_px = 0;
    else if (x_px > 2559) x_px = 2559;
    if (y_px < 0) y_px = 0;
    else if (y_px > 1599) y_px = 1599;

    // NativeHidInput expects X in [0, NVT36523_HID_X_MAX-1] (long axis 30480)
    // and Y in [0, NVT36523_HID_Y_MAX-1] (short axis 20320).
    const int hid_x = static_cast<int>(
        (static_cast<uint64_t>(x_px) * static_cast<uint64_t>(kHidMaxX)) / 2559ULL);
    const int hid_y = static_cast<int>(
        (static_cast<uint64_t>(y_px) * static_cast<uint64_t>(kHidMaxY)) / 1599ULL);

    uint32_t seq = native_touch_seq;
    native_touch_seq = seq + 1u;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_ids[0] = 1;
    native_touch_xs[0] = hid_x;
    native_touch_ys[0] = hid_y;
    native_touch_count = down ? 1u : 0u;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = seq + 2u;

    const uint64_t t_now = touch_now_ns();
    __atomic_store_n(&enuma_last_touch_ns, t_now, __ATOMIC_RELEASE);
    if (down) {
        if (!g_touch_down_valid) {
            g_touch_down_x = hid_x;
            g_touch_down_y = hid_y;
            g_touch_down_valid = true;
            g_touch_kicked_gpu_for_stroke = false;
            if (&enuma_last_touch_down_ns)
                __atomic_store_n(&enuma_last_touch_down_ns, t_now, __ATOMIC_RELEASE);
            if (&enuma_cpufreq_kick) enuma_cpufreq_kick();
        } else {
            const int32_t dx = static_cast<int32_t>(hid_x) - static_cast<int32_t>(g_touch_down_x);
            const int32_t dy = static_cast<int32_t>(hid_y) - static_cast<int32_t>(g_touch_down_y);
            const enum enuma_touch_gesture g = enuma_touch_classify_gesture(dx, dy);
            if (g >= ENUMA_GESTURE_SCROLL) {
                if (&enuma_last_scroll_ns)
                    __atomic_store_n(&enuma_last_scroll_ns, t_now, __ATOMIC_RELEASE);
                if (g == ENUMA_GESTURE_DRAG && &enuma_last_drag_ns)
                    __atomic_store_n(&enuma_last_drag_ns, t_now, __ATOMIC_RELEASE);
                if (!g_touch_kicked_gpu_for_stroke) {
                    g_touch_kicked_gpu_for_stroke = true;
                    if (&enuma_cpufreq_kick) enuma_cpufreq_kick();
                    if (&enuma_gpu_dcvs_kick) enuma_gpu_dcvs_kick();
                }
            }
        }
    } else {
        g_touch_down_valid = false;
        g_touch_kicked_gpu_for_stroke = false;
    }
    enuma_touch_diag[4] = enuma_touch_diag[4] + 1u;
    enuma_touch_diag[5] = down
        ? ((static_cast<uint32_t>(hid_x) << 16) | (static_cast<uint32_t>(hid_y) & 0xFFFFu))
        : 0u;

    void (*fn)(void *) = __atomic_load_n(&g_touch_sink, __ATOMIC_ACQUIRE);
    void *ctx = __atomic_load_n(&g_touch_sink_ctx, __ATOMIC_ACQUIRE);
    if (fn) fn(ctx);

    if (enuma_trace_is_enabled()) {
        enuma_trace_record(ENUMA_TRACE_CAT_TOUCH,
                           down ? ENUMA_TRACE_EV_TOUCH_DOWN : ENUMA_TRACE_EV_TOUCH_UP,
                           ENUMA_TRACE_PHASE_INSTANT,
                           mach_absolute_time(),
                           static_cast<uint32_t>(x_px),
                           static_cast<uint32_t>(y_px));
    }
    return 0;
}

static bool contacts_equal(const struct nvt36523_contact *a, unsigned na,
                           const struct nvt36523_contact *b, unsigned nb)
{
    if (na != nb) return false;
    for (unsigned i = 0; i < na; ++i) {
        if (a[i].id != b[i].id || a[i].x != b[i].x || a[i].y != b[i].y)
            return false;
    }
    return true;
}

static bool enable_qupv3_wrap0_se4_clocks(uint32_t *out_level, uint64_t *out_hz)
{
    /* Match SM8250/NabuTouch: vote all 5 wrap0/se4 clocks, but only poll
     * m_ahb (0x17004) and se4 (0x174CC); s_ahb (0x17008) is HWCG-gated so
     * its CLK_OFF stays 1 while idle. */
    static const uint32_t halt_regs[] = { 0x17004u, 0x174CCu };
    *out_level = 0;
    *out_hz = 19200000ULL;
    IOMemoryDescriptor *gccDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_GCC_BASE_PHYS, ENUMA_GCC_SIZE, kIODirectionInOut);
    IOMemoryMap *gccMap = gccDesc ? gccDesc->map(kIOMapInhibitCache) : nullptr;
    if (!gccMap) {
        OSSafeReleaseNULL(gccDesc);
        return false;
    }
    void *gcc = reinterpret_cast<void *>(gccMap->getVirtualAddress());
    struct enuma_geni_io gcc_io = { gcc, mmio_rd, mmio_wr, mmio_delay_us };
    enuma_gcc_vote_bits(&gcc_io, GCC_APCS_CLK_ENA_VOTE_1, GCC_QUPV3_SE4_VOTE_MASK);
    uint32_t fail_mask = 0;
    for (unsigned r = 0; r < sizeof(halt_regs) / sizeof(halt_regs[0]); ++r) {
        bool ready = false;
        for (unsigned i = 0; i < 2000; ++i) {
            if ((mmio_rd(gcc, halt_regs[r]) & (1u << 31)) == 0u) {
                ready = true;
                break;
            }
            IODelay(10);
        }
        if (!ready) fail_mask |= (1u << r);
    }
    bool ok = (fail_mask == 0);
    if (!ok) enuma_touch_diag[2] = fail_mask;
    if (ok) {
        uint32_t dfs = mmio_rd(gcc, GCC_QUPV3_S4_CMD_RCGR + 0x14u);
        if (dfs & 1u) {
            uint64_t best_hz = 0;
            uint32_t best_lvl = 0;
            for (uint32_t l = 0; l < 8; ++l) {
                uint32_t perf = mmio_rd(gcc, GCC_QUPV3_S4_CMD_RCGR + 0x1Cu + 4u * l);
                uint32_t src = (perf >> 8) & 7u, div = perf & 0x1Fu, mode = (perf >> 12) & 3u;
                uint64_t f = src == 0 ? 19200000ULL : src == 1 ? 600000000ULL : src == 6 ? 300000000ULL : 0;
                if (div) f = f * 2 / (div + 1);
                if (mode && f) {
                    uint32_t mv = mmio_rd(gcc, GCC_QUPV3_S4_CMD_RCGR + 0x5Cu + 4u * l) & 0xFFFFu;
                    uint32_t nv = ((~mmio_rd(gcc, GCC_QUPV3_S4_CMD_RCGR + 0x9Cu + 4u * l)) & 0xFFFFu) + mv;
                    f = nv ? f * mv / nv : 0;
                }
                if (f && (!best_hz || f < best_hz)) { best_hz = f; best_lvl = l; }
            }
            *out_level = best_lvl;
            *out_hz = best_hz ? best_hz : 128000000ULL;
        } else {
            mmio_wr(gcc, GCC_QUPV3_S4_CFG_RCGR, mmio_rd(gcc, GCC_QUPV3_S4_CFG_RCGR) & ~0x371Fu);
            mmio_wr(gcc, GCC_QUPV3_S4_CMD_RCGR, mmio_rd(gcc, GCC_QUPV3_S4_CMD_RCGR) | 1u);
            for (unsigned i = 0; i < 2000 && (mmio_rd(gcc, GCC_QUPV3_S4_CMD_RCGR) & 1u); ++i)
                IODelay(1);
            *out_level = 0;
            *out_hz = 19200000ULL;
        }
    }
    OSSafeReleaseNULL(gccMap);
    OSSafeReleaseNULL(gccDesc);
    return ok;
}

static void configure_spi_pins(void)
{
    IOMemoryDescriptor *pinDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_TLMM_SPI_PHYS, ENUMA_TLMM_SPI_SIZE, kIODirectionInOut);
    IOMemoryMap *pinMap = pinDesc ? pinDesc->map(kIOMapInhibitCache) : nullptr;
    if (pinMap) {
        void *tlmm = reinterpret_cast<void *>(pinMap->getVirtualAddress());
        // gpio8..11: qup4 = func 1 (1<<2=0x04), 6 mA drive (2<<6=0x80), no pull -> 0x084
        for (uint32_t i = 0; i < 4; ++i)
            mmio_wr(tlmm, i * 0x1000u, 0x084u);
    }
    OSSafeReleaseNULL(pinMap);
    OSSafeReleaseNULL(pinDesc);
}

static void touch_worker(void *, wait_result_t)
{
    enuma_touch_diag[0] = 1;
    uint32_t dfs_level = 0;
    uint64_t se_hz = 19200000ULL;
    if (!enable_qupv3_wrap0_se4_clocks(&dfs_level, &se_hz)) {
        enuma_touch_diag[1] = static_cast<uint32_t>(-1);
        printf("enuma touch: qupv3 wrap0 se4 clocks failed\n");
        return;
    }
    configure_spi_pins();
    IOMemoryDescriptor *seDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPI_BASE_PHYS, ENUMA_SPI_SIZE, kIODirectionInOut);
    IOMemoryMap *seMap = seDesc ? seDesc->map(kIOMapInhibitCache) : nullptr;
    if (!seMap) {
        printf("enuma touch: mmio map failed se=%d\n", seMap != nullptr);
        OSSafeReleaseNULL(seMap);
        OSSafeReleaseNULL(seDesc);
        return;
    }

    struct geni_spi spi;
    memset(&spi, 0, sizeof(spi));
    spi.se.ctx = reinterpret_cast<void *>(seMap->getVirtualAddress());
    spi.se.rd = mmio_rd;
    spi.se.wr = mmio_wr;
    spi.se.delay_us = mmio_delay_us;
    spi.wrapper.ctx = nullptr;
    spi.wrapper.rd = wrapper_rd_stub;
    spi.wrapper.wr = nullptr;
    spi.wrapper.delay_us = mmio_delay_us;
    spi.poll_only = 1;
    spi.allow_fifo_disabled = 1;

    enuma_touch_diag[0] = 2;
    int rc = geni_spi_init(&spi);
    if (!rc) rc = geni_spi_setup(&spi, 0, 0);
    if (!rc) {
        uint32_t div = static_cast<uint32_t>((se_hz + 9600000ULL - 1ULL) / 9600000ULL);
        if (div < 1u) div = 1u;
        if (div > 0xFFFu) div = 0xFFFu;
        mmio_wr(spi.se.ctx, SE_GENI_CLK_SEL, dfs_level);
        mmio_wr(spi.se.ctx, GENI_SER_M_CLK_CFG, (div << 4) | 1u);
        spi.cur_speed_hz = static_cast<uint32_t>(se_hz / div);
        spi.poll_limit = 500000u;
    }
    enuma_touch_diag[1] = static_cast<uint32_t>(rc);
    enuma_touch_diag[3] = (static_cast<uint32_t>(spi.info.protocol) << 8) | (spi.info.tx_fifo_depth & 0xFFu);
    printf("enuma touch: spi@990000 init=%d proto=%u fifo=%u\n",
           rc, spi.info.protocol, spi.info.tx_fifo_depth);
    if (rc) return;

    uint8_t *scratch = static_cast<uint8_t *>(IOMalloc(NVT36523_TRANSFER_LEN + 8));
    uint8_t *rxbuf = static_cast<uint8_t *>(IOMalloc(NVT36523_READ_MAX + 2));
    if (!scratch || !rxbuf) {
        printf("enuma touch: alloc failed\n");
        if (scratch) IOFree(scratch, NVT36523_TRANSFER_LEN + 8);
        if (rxbuf) IOFree(rxbuf, NVT36523_READ_MAX + 2);
        return;
    }

    struct nvt36523_bus bus = { &spi, spi_bus_xfer, spi_bus_delay_ms };
    struct nvt36523_chip chip;
    memset(&chip, 0, sizeof(chip));
    chip.bus = &bus;
    chip.scratch = scratch;
    chip.rxbuf = rxbuf;

    enuma_touch_diag[0] = 3;
    rc = nvt36523_identify(&chip);
    enuma_touch_diag[1] = static_cast<uint32_t>(rc);
    enuma_touch_diag[2] = (static_cast<uint32_t>(chip.id[3]) << 16) |
                          (static_cast<uint32_t>(chip.id[4]) << 8) |
                          static_cast<uint32_t>(chip.id[5]);
    printf("enuma touch: chip_id=%02x %02x %02x %02x %02x %02x rc=%d\n",
           chip.id[0], chip.id[1], chip.id[2], chip.id[3], chip.id[4], chip.id[5], rc);
    if (rc) return;

    enuma_touch_diag[0] = 4;
    struct nvt36523_fw fw;
    rc = nvt36523_fw_parse(&fw, g_nvt36523_fw_blob, sizeof(g_nvt36523_fw_blob));
    if (!rc) rc = nvt36523_download_firmware(&chip, &fw);
    enuma_touch_diag[1] = static_cast<uint32_t>(rc);
    enuma_touch_diag[3] = (static_cast<uint32_t>(chip.dl_stage) << 8) | chip.dl_reset_state[0];
    printf("enuma touch: fw_dl rc=%d parts=%u casc=%d stage=%u reset=%02x\n",
           rc, fw.count, fw.cascade_2nd_header, chip.dl_stage, chip.dl_reset_state[0]);
    if (rc) return;

    enuma_touch_diag[0] = 5;
    struct nvt36523_fw_info info;
    int info_rc = nvt36523_get_fw_info(&chip, &info);
    uint16_t panel_w = (!info_rc && info.abs_x_max > 1) ? info.abs_x_max : NVT36523_DEFAULT_PANEL_W;
    uint16_t panel_h = (!info_rc && info.abs_y_max > 1) ? info.abs_y_max : NVT36523_DEFAULT_PANEL_H;
    enuma_touch_diag[0] = 6;
    enuma_touch_diag[3] = (static_cast<uint32_t>(info.fw_ver) << 8) | (info_rc & 0xFFu);
    printf("enuma touch: fw_info rc=%d ver=0x%02x pid=0x%04x panel=%ux%u\n",
           info_rc, info.fw_ver, info.pid, panel_w, panel_h);

    IOMemoryDescriptor *irqDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_TLMM_IRQ_PHYS, ENUMA_TLMM_IRQ_SIZE, kIODirectionInOut);
    IOMemoryMap *irqMap = irqDesc ? irqDesc->map(kIOMapInhibitCache) : nullptr;
    void *irqReg = irqMap ? reinterpret_cast<void *>(irqMap->getVirtualAddress()) : nullptr;
    if (irqReg) {
        mmio_wr(irqReg, 0x0u, 0x1c1u); // input, pull-down, 16 mA
        mmio_wr(irqReg, 0x8u, 0x16u);  // rising edge latched in RAW_STATUS, no TLMM summary IRQ
        mmio_wr(irqReg, 0xcu, 0u);
    }

    // Configure PDC pin 73 (GPIO 39) -> GIC INTID 585 (rising-edge) for zero-polling sleep/idle.
    bool touch_irq_ok = false;
    IOMemoryDescriptor *pdcDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_PDC_PHYS, ENUMA_PDC_SIZE, kIODirectionInOut);
    IOMemoryMap *pdcMap = pdcDesc ? pdcDesc->map(kIOMapInhibitCache) : nullptr;
    void *pdcReg = pdcMap ? reinterpret_cast<void *>(pdcMap->getVirtualAddress()) : nullptr;
    if (pdcReg && &armcpu_spi_attach) {
        const uint32_t pdc_ver = mmio_rd(pdcReg, 0x1000u);
        if (pdc_ver < 0x00030200u) {
            mmio_wr(pdcReg, ENUMA_PDC_IRQ_CFG + 4u * ENUMA_PDC_TOUCH_PIN, 1u); // rising edge
            const uint32_t bank_off = ENUMA_PDC_ENABLE_BANK + 4u * (ENUMA_PDC_TOUCH_PIN / 32u);
            mmio_wr(pdcReg, bank_off, mmio_rd(pdcReg, bank_off) | (1u << (ENUMA_PDC_TOUCH_PIN % 32u)));
        } else {
            mmio_wr(pdcReg, ENUMA_PDC_IRQ_CFG + 4u * ENUMA_PDC_TOUCH_PIN, (1u << 3) | 1u);
        }
        uint32_t rb = 0u;
        uint64_t router = 0u;
        if (armcpu_spi_attach(ENUMA_TOUCH_GIC_INTID, true, touch_gpio_isr, nullptr, &rb, &router) == kIOReturnSuccess) {
            touch_irq_ok = true;
            printf("enuma touch: GPIO39 PDC pin=%u intid=%u IRQ armed\n",
                   ENUMA_PDC_TOUCH_PIN, ENUMA_TOUCH_GIC_INTID);
        }
    }
    bool irq_masked_off = false;

    uint8_t pt[NVT36523_POINT_DATA_LEN];
    struct nvt36523_contact prev[NVT36523_MAX_FINGERS];
    unsigned prev_count = 0;
    struct enuma_touch_guard touch_guard;
    enuma_touch_guard_init(&touch_guard);
    bool logged_first = false;
    uint32_t irq_latches = 0;
    unsigned wdt_run = 0;
    uint64_t last_active_ns = 0ULL;

    for (;;) {
        // Gate touch only when BOTH hwLevel (diag[3]) and goal (diag[5]) are 0 (truly screen-off).
        // During wake fade-in, goal > 0 before hwLevel ramps up so touch works immediately on wake.
        const bool display_off = (&enuma_bl_diag != nullptr) &&
            (__atomic_load_n(&enuma_bl_diag[3], __ATOMIC_RELAXED) == 0u) &&
            (__atomic_load_n(&enuma_bl_diag[5], __ATOMIC_RELAXED) == 0u);
        if (display_off) {
            if (prev_count > 0u) {
                publish_contacts(nullptr, 0u);
                prev_count = 0u;
            }
            if (touch_irq_ok && !irq_masked_off && &armcpu_spi_mask) {
                (void)armcpu_spi_mask(ENUMA_TOUCH_GIC_INTID, true);
                irq_masked_off = true;
            }
            // True 0 Hz while screen is off (no SPI transactions, no firmware deep-sleep so SRAM survives).
            // Woken immediately by enuma_touch_wake() from EnumaBacklight / sheng_display_standby_notify.
            const uint32_t pre_off_seq = __atomic_load_n(&g_touch_irq_seq, __ATOMIC_SEQ_CST);
            assert_wait(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_touch_irq_seq)), THREAD_UNINT);
            if (__atomic_load_n(&g_touch_irq_seq, __ATOMIC_SEQ_CST) != pre_off_seq) {
                clear_wait(current_thread(), THREAD_AWAKENED);
            } else {
                thread_block(THREAD_CONTINUE_NULL);
            }
            continue;
        }
        if (irq_masked_off && touch_irq_ok && &armcpu_spi_mask) {
            (void)armcpu_spi_mask(ENUMA_TOUCH_GIC_INTID, false);
            irq_masked_off = false;
        }
        if (irqReg && (mmio_rd(irqReg, 0xcu) & 1u)) {
            mmio_wr(irqReg, 0xcu, 0u);
            ++irq_latches;
            enuma_touch_diag[3] = (static_cast<uint32_t>(info.fw_ver) << 8) | (irq_latches & 0xFFu);
        }
        const uint32_t pre_irq_seq = __atomic_load_n(&g_touch_irq_seq, __ATOMIC_SEQ_CST);
        unsigned cur_count = prev_count;
        int prc = nvt36523_read_point_data(&chip, pt);
        if (prc == 0) {
            enuma_touch_diag[2] = (static_cast<uint32_t>(pt[0]) << 16) |
                                  (static_cast<uint32_t>(pt[1]) << 8) |
                                  static_cast<uint32_t>(pt[2]);
            bool wdt = true;
            for (unsigned i = 0; i < 6; ++i)
                wdt = wdt && (pt[i] == 0xFDu || pt[i] == 0xFEu);
            if (wdt) {
                if (++wdt_run > 10) {
                    wdt_run = 0;
                    (void)nvt36523_download_firmware(&chip, &fw);
                }
            } else {
                wdt_run = 0;
                struct nvt36523_contact cur[NVT36523_MAX_FINGERS];
                unsigned count = display_off
                    ? 0u
                    : nvt36523_decode_points(pt, panel_w, panel_h, cur);
                if (count > 0u)
                    normalize_contacts(cur, count, prev, prev_count);
                count = enuma_touch_guard_filter(&touch_guard, cur, count, touch_now_ns());
                cur_count = count;
                if (count > 0u && !logged_first) {
                    logged_first = true;
                    printf("enuma touch: first_touch count=%u id=%d x=%d y=%d\n",
                           count, cur[0].id, cur[0].x, cur[0].y);
                }
                if (count > 0u || prev_count > 0u) {
                    last_active_ns = touch_now_ns();
                    // Zero-movement deduplication: skip identical reports, always send down/up/move.
                    if (!contacts_equal(cur, count, prev, prev_count)) {
                        if (enuma_trace_is_enabled()) {
                            const uint8_t ev = (count > 0u && prev_count == 0u)
                                ? ENUMA_TRACE_EV_TOUCH_DOWN
                                : (count == 0u && prev_count > 0u)
                                    ? ENUMA_TRACE_EV_TOUCH_UP
                                    : ENUMA_TRACE_EV_TOUCH_MOVE;
                            enuma_trace_record(ENUMA_TRACE_CAT_TOUCH,
                                               ev,
                                               ENUMA_TRACE_PHASE_INSTANT,
                                               mach_absolute_time(),
                                               count > 0u ? static_cast<uint32_t>(cur[0].x) : 0u,
                                               count > 0u ? static_cast<uint32_t>(cur[0].y) : 0u);
                        }
                        publish_contacts(cur, count);
                        if (count > 0u)
                            memcpy(prev, cur, count * sizeof(cur[0]));
                        prev_count = count;
                    }
                }
            }
        } else {
            enuma_touch_diag[1] = static_cast<uint32_t>(prc);
        }

        unsigned sleep_ms = ENUMA_TOUCH_POLL_IDLE_MS;
        bool is_tail = false;
        if (cur_count > 0u) {
            sleep_ms = ENUMA_TOUCH_POLL_ACTIVE_MS;
        } else if (last_active_ns != 0ULL) {
            const uint64_t now_ns = touch_now_ns();
            const uint64_t tail_ns = (now_ns >= last_active_ns) ? (now_ns - last_active_ns) : 0ULL;
            if (tail_ns < ENUMA_TOUCH_ACTIVE_TAIL_NS) {
                is_tail = true;
                /* Wave 13 P1-4: Keep 4 ms through 60 ms release tail before 12 -> 24 ms backoff. */
                if (touch_irq_ok) {
                    if (tail_ns < 60000000ULL) sleep_ms = ENUMA_TOUCH_POLL_ACTIVE_MS;
                    else if (tail_ns < 140000000ULL) sleep_ms = 12u;
                    else sleep_ms = 24u;
                } else {
                    sleep_ms = ENUMA_TOUCH_POLL_ACTIVE_MS;
                }
            }
        }
        if (touch_irq_ok) {
            const uint32_t wait_ms = (cur_count == 0u && !is_tail) ? 500u : sleep_ms;
            assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_touch_irq_seq)),
                                THREAD_UNINT, wait_ms, NSEC_PER_MSEC);
            if (__atomic_load_n(&g_touch_irq_seq, __ATOMIC_SEQ_CST) != pre_irq_seq) {
                clear_wait(current_thread(), THREAD_AWAKENED);
            } else {
                thread_block(THREAD_CONTINUE_NULL);
            }
        } else {
            IOSleep(sleep_ms);
        }
    }
}

extern "C" void enuma_touch_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(touch_worker, nullptr, &thread) == KERN_SUCCESS && thread)
        thread_deallocate(thread);
}
