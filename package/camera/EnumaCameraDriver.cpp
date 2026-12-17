// SPDX-License-Identifier: BSD-2-Clause-Patent
// Camera Phase 2 IOKit hardware probe driver for Xiaomi Pad 5 Pro 5G (enuma / SM8250-AC).
// Maps PM8008 QUPv3 wrap2 SE1 I2C (0x00884000), GCC (0x00100000), CAMCC (0x0AD00000),
// TLMM (west/south/north), CAM_CPAS (0x0AC40000), CCI0 (0x0AC4F000), and CCI1 (0x0AC50000).
// Performs a safe, read-only / non-destructive hardware probe of PM8008 REVID & LDO state
// and CamSS HW version, leaving all camera power rails safely off on any failure.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "EnumaGeniI2c.h"
#include "Pm8008Regulator.h"
#include "Sm8250Camss.h"
#include "../AppsSmmuLock.h"
#include "EnumaCameraSensor.h"
}

// Verified SM8250 (kona) physical addresses from .cache/firmware/fdt-live.dts.
#define ENUMA_CAM_PM8008_QUP_WRAP       2u
#define ENUMA_CAM_PM8008_QUP_SE         1u              // qupv3_se15_i2c @ 0x00884000
#define ENUMA_CAM_PM8008_I2C_SDA_GPIO   44u             // gpio44, func 1 (qup15)
#define ENUMA_CAM_PM8008_I2C_SCL_GPIO   45u             // gpio45, func 1 (qup15)
#define ENUMA_CAM_PM8008_I2C_FUNC       1u

#define ENUMA_CAM_TLMM_WEST_PHYS        0x0F100000ULL
#define ENUMA_CAM_TLMM_SOUTH_PHYS       0x0F500000ULL
#define ENUMA_CAM_TLMM_NORTH_PHYS       0x0F900000ULL
#define ENUMA_CAM_TLMM_TILE_SIZE        0x00100000ULL
#define ENUMA_CAM_TLMM_GPIO_STRIDE      0x00001000u
#define ENUMA_CAM_TLMM_GPIO_CFG_OFF     0x0000u
#define ENUMA_CAM_TLMM_GPIO_IN_OUT_OFF  0x0004u
#define ENUMA_CAM_TLMM_GPIO_ID_STAT_OFF 0x0010u

#define ENUMA_CAM_TLMM_PULL_NONE        0u
#define ENUMA_CAM_TLMM_PULL_DOWN        1u
#define ENUMA_CAM_TLMM_PULL_UP          3u
#define ENUMA_CAM_TLMM_DRV_2MA          0u

#define ENUMA_CAM_CAMCC_SIZE            0x00010000ULL
#define ENUMA_CAM_CPAS_TOP_PHYS         0x0AC40000ULL   // qcom,cam-cpas@ac40000
#define ENUMA_CAM_CPAS_TOP_SIZE         0x00001000ULL
#define ENUMA_CAM_CPAS_HW_VERSION_OFF   0x0000u

// SM8250 GCC camera branch CBCRs (from GCC base 0x00100000).
#define ENUMA_GCC_CAMERA_AHB_CBCR       0x26008u
#define ENUMA_GCC_CAMERA_XO_CBCR        0x2602Cu
#define ENUMA_CBCR_CLK_ENABLE           (1u << 0)
#define ENUMA_CBCR_CLK_OFF              (1u << 31)

// SM8250 CAMCC status registers (from CAMCC base 0x0AD00000).
#define ENUMA_CAMCC_CCI_0_CBCR          0xB0D8u
#define ENUMA_CAMCC_CPAS_AHB_CBCR       0xB114u
#define ENUMA_CAMCC_TITAN_TOP_GDSCR     0xB134u
#define ENUMA_CAMCC_CCI_1_CBCR          0xB168u
#define ENUMA_GDSCR_PWR_ON              (1u << 31)

#define ENUMA_CAM_BOOT_DELAY_MS         20000u          // 20 s delay: never impact boot/lockscreen
#define ENUMA_CAM_CLK_POLL_LIMIT        2000u

extern "C" {
// Exported camera diagnostics for USB CDC-ACM `cam` / `status`:
//   [0] = stage (0=uninit, 1=mmio, 2=i2c_ready, 3=pm8008_ok, 4=camcc_ok, 5=camss_checked, 6=done)
//   [1] = last_rc (cast uint32_t)
//   [2] = pm8008_rev ((periph_type<<24)|(subtype<<16)|(rev2<<8)|rev1)
//   [3] = front_chip_id
//   [4] = rear_chip_id
//   [5] = camss_ver (CAM_CPAS or CCI0 HW version when TITAN_TOP is powered & clocked)
//   [6] = pm8008_ldo_mask (read-only bitmask of enabled PM8008 LDOs L1..L7)
//   [7] = ready (1 when safe hardware probe succeeded)
volatile uint32_t enuma_cam_diag[8] = {};
}

namespace {

struct CameraMmioWindows {
    IOMemoryMap *gcc_map;
    IOMemoryMap *camcc_map;
    IOMemoryMap *pm8008_i2c_map;
    IOMemoryMap *tlmm_west_map;
    IOMemoryMap *tlmm_south_map;
    IOMemoryMap *tlmm_north_map;
    IOMemoryMap *cpas_map;
    IOMemoryMap *cci0_map;
    IOMemoryMap *cci1_map;

    volatile uint32_t *gcc;
    volatile uint32_t *camcc;
    volatile uint32_t *pm8008_i2c;
    volatile uint32_t *tlmm_west;
    volatile uint32_t *tlmm_south;
    volatile uint32_t *tlmm_north;
    volatile uint32_t *cpas;
    volatile uint32_t *cci0;
    volatile uint32_t *cci1;
};

struct CameraDriverState {
    CameraMmioWindows win;
    struct enuma_geni_i2c pm8008_bus;
    bool i2c_ready;
    bool pm8008_ok;
    bool camcc_clocked;
};

static CameraDriverState g_cam = {};

static inline void cam_dsb(void)
{
#ifdef __aarch64__
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

static IOMemoryMap *map_phys_window(uint64_t phys, uint64_t size, volatile uint32_t **out_ptr)
{
    const uint64_t page_off = phys & 0x3FFFULL;
    const uint64_t aligned_phys = phys & ~0x3FFFULL;
    const uint64_t aligned_size = (size + page_off + 0x3FFFULL) & ~0x3FFFULL;
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(aligned_phys),
        static_cast<IOByteCount>(aligned_size),
        kIODirectionInOut);
    if (!desc) return nullptr;
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    desc->release();
    if (!map) return nullptr;
    const IOVirtualAddress va = map->getVirtualAddress();
    if (!va) {
        map->release();
        return nullptr;
    }
    *out_ptr = reinterpret_cast<volatile uint32_t *>(va + page_off);
    return map;
}

static void unmap_all_windows(void)
{
    CameraMmioWindows &w = g_cam.win;
    if (w.cci1_map)       { w.cci1_map->release();       w.cci1_map = nullptr;       w.cci1 = nullptr; }
    if (w.cci0_map)       { w.cci0_map->release();       w.cci0_map = nullptr;       w.cci0 = nullptr; }
    if (w.cpas_map)       { w.cpas_map->release();       w.cpas_map = nullptr;       w.cpas = nullptr; }
    if (w.tlmm_north_map) { w.tlmm_north_map->release(); w.tlmm_north_map = nullptr; w.tlmm_north = nullptr; }
    if (w.tlmm_south_map) { w.tlmm_south_map->release(); w.tlmm_south_map = nullptr; w.tlmm_south = nullptr; }
    if (w.tlmm_west_map)  { w.tlmm_west_map->release();  w.tlmm_west_map = nullptr;  w.tlmm_west = nullptr; }
    if (w.pm8008_i2c_map) { w.pm8008_i2c_map->release(); w.pm8008_i2c_map = nullptr; w.pm8008_i2c = nullptr; }
    if (w.camcc_map)      { w.camcc_map->release();      w.camcc_map = nullptr;      w.camcc = nullptr; }
    if (w.gcc_map)        { w.gcc_map->release();        w.gcc_map = nullptr;        w.gcc = nullptr; }
}

static bool map_all_windows(void)
{
    CameraMmioWindows &w = g_cam.win;
    w.gcc_map        = map_phys_window(ENUMA_GCC_BASE_PHYS,        ENUMA_GCC_SIZE,          &w.gcc);
    w.camcc_map      = map_phys_window(SM8250_CAMCC_PHYS,          ENUMA_CAM_CAMCC_SIZE,    &w.camcc);
    w.pm8008_i2c_map = map_phys_window(PM8008_I2C_BUS_PHYS,        PM8008_I2C_BUS_SIZE,     &w.pm8008_i2c);
    w.tlmm_west_map  = map_phys_window(ENUMA_CAM_TLMM_WEST_PHYS,   ENUMA_CAM_TLMM_TILE_SIZE,&w.tlmm_west);
    w.tlmm_south_map = map_phys_window(ENUMA_CAM_TLMM_SOUTH_PHYS,  ENUMA_CAM_TLMM_TILE_SIZE,&w.tlmm_south);
    w.tlmm_north_map = map_phys_window(ENUMA_CAM_TLMM_NORTH_PHYS,  ENUMA_CAM_TLMM_TILE_SIZE,&w.tlmm_north);
    w.cpas_map       = map_phys_window(ENUMA_CAM_CPAS_TOP_PHYS,    ENUMA_CAM_CPAS_TOP_SIZE, &w.cpas);
    w.cci0_map       = map_phys_window(SM8250_CCI0_PHYS,           SM8250_CCI_SIZE,         &w.cci0);
    w.cci1_map       = map_phys_window(SM8250_CCI1_PHYS,           SM8250_CCI_SIZE,         &w.cci1);

    if (!w.gcc || !w.camcc || !w.pm8008_i2c ||
        !w.tlmm_west || !w.tlmm_south || !w.tlmm_north ||
        !w.cpas || !w.cci0 || !w.cci1) {
        unmap_all_windows();
        return false;
    }
    return true;
}

static uint32_t cam_mmio_rd32(void *ctx, uint32_t reg)
{
    return static_cast<volatile uint32_t *>(ctx)[reg / 4u];
}

static void cam_mmio_wr32(void *ctx, uint32_t reg, uint32_t val)
{
    static_cast<volatile uint32_t *>(ctx)[reg / 4u] = val;
    cam_dsb();
}

static void cam_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static volatile uint32_t *cam_tlmm_find_tile(uint32_t gpio)
{
    volatile uint32_t *tiles[3] = {
        g_cam.win.tlmm_west,
        g_cam.win.tlmm_south,
        g_cam.win.tlmm_north,
    };
    const uint32_t id_word = (gpio * ENUMA_CAM_TLMM_GPIO_STRIDE + ENUMA_CAM_TLMM_GPIO_ID_STAT_OFF) / 4u;
    for (unsigned i = 0u; i < 3u; ++i) {
        if (tiles[i] && (tiles[i][id_word] & 1u) != 0u) {
            return tiles[i];
        }
    }
    return nullptr;
}

static int cam_tlmm_config_pin(uint32_t gpio, uint32_t func, uint32_t pull,
                               uint32_t drv, bool oe, bool out_high)
{
    volatile uint32_t *tile = cam_tlmm_find_tile(gpio);
    if (!tile) return ENUMA_CAM_ERR_NODEV;

    const uint32_t base_word = (gpio * ENUMA_CAM_TLMM_GPIO_STRIDE) / 4u;
    if (oe) {
        tile[base_word + (ENUMA_CAM_TLMM_GPIO_IN_OUT_OFF / 4u)] = out_high ? (1u << 1) : 0u;
    }
    const uint32_t cfg = (pull & 0x3u) |
                         ((func & 0xFu) << 2) |
                         ((drv & 0x7u) << 6) |
                         (oe ? (1u << 9) : 0u);
    tile[base_word + (ENUMA_CAM_TLMM_GPIO_CFG_OFF / 4u)] = cfg;
    cam_dsb();
    return ENUMA_CAM_OK;
}

static void cam_ensure_qup15_i2c_pins(void)
{
    const uint32_t pins[2] = { ENUMA_CAM_PM8008_I2C_SDA_GPIO, ENUMA_CAM_PM8008_I2C_SCL_GPIO };
    for (unsigned i = 0u; i < 2u; ++i) {
        volatile uint32_t *tile = cam_tlmm_find_tile(pins[i]);
        if (!tile) continue;
        const uint32_t cfg_word = (pins[i] * ENUMA_CAM_TLMM_GPIO_STRIDE + ENUMA_CAM_TLMM_GPIO_CFG_OFF) / 4u;
        const uint32_t cur_func = (tile[cfg_word] >> 2) & 0xFu;
        if (cur_func != ENUMA_CAM_PM8008_I2C_FUNC) {
            (void)cam_tlmm_config_pin(pins[i], ENUMA_CAM_PM8008_I2C_FUNC,
                                      ENUMA_CAM_TLMM_PULL_NONE, ENUMA_CAM_TLMM_DRV_2MA,
                                      false, false);
        }
    }
}

static void cam_hold_sensor_resets_low(void)
{
    // Verify reset GPIO tiles exist and keep front (109) & rear main (93) safely in reset.
    (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_RESET_GPIO, 0u,
                              ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
    (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_RESET_GPIO, 0u,
                              ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
}

// PM8008 QPNP-over-I2C 16-bit big-endian register read/write via EnumaGeniI2c.
static int pm8008_i2c_read_reg16(struct enuma_geni_i2c *bus, uint8_t slave_addr,
                                 uint16_t reg, uint8_t *out_val)
{
    if (!bus || !out_val) return PM8008_ERR_INVAL;
    uint8_t addr_buf[2] = {
        static_cast<uint8_t>((reg >> 8) & 0xFFu),
        static_cast<uint8_t>(reg & 0xFFu),
    };
    int rc = enuma_geni_i2c_write(bus, slave_addr, addr_buf, sizeof(addr_buf), 1 /* stop_stretch */);
    if (rc != 0) return rc;
    return enuma_geni_i2c_read(bus, slave_addr, out_val, 1u);
}

static int cam_probe_pm8008_readonly(void)
{
    // Assert PM8008 enable GPIO 76 high (per fdt-live.dts pm8008_active) before I2C access.
    int rc = cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u,
                                 ENUMA_CAM_TLMM_PULL_UP, ENUMA_CAM_TLMM_DRV_2MA,
                                 true, true);
    if (rc != ENUMA_CAM_OK) {
        return rc;
    }
    IODelay(2000u);

    // Non-destructive probe of PM8008 REVID peripheral on slave 0x08.
    uint8_t periph_type = 0u;
    uint8_t periph_subtype = 0u;
    uint8_t rev1 = 0u;
    uint8_t rev2 = 0u;

    rc = pm8008_i2c_read_reg16(&g_cam.pm8008_bus, PM8008_I2C_ADDR_CHIP,
                               PM8008_REVID_PERIPH_TYPE, &periph_type);
    if (rc != 0) {
        // Leave PM8008 disabled if I2C probe fails.
        (void)cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u,
                                  ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA,
                                  true, false);
        return rc;
    }

    (void)pm8008_i2c_read_reg16(&g_cam.pm8008_bus, PM8008_I2C_ADDR_CHIP,
                                PM8008_REVID_PERIPH_SUBTYPE, &periph_subtype);
    (void)pm8008_i2c_read_reg16(&g_cam.pm8008_bus, PM8008_I2C_ADDR_CHIP,
                                PM8008_REVID_REVISION1, &rev1);
    (void)pm8008_i2c_read_reg16(&g_cam.pm8008_bus, PM8008_I2C_ADDR_CHIP,
                                PM8008_REVID_REVISION2, &rev2);

    enuma_cam_diag[2] = (static_cast<uint32_t>(periph_type) << 24) |
                        (static_cast<uint32_t>(periph_subtype) << 16) |
                        (static_cast<uint32_t>(rev2) << 8) |
                        static_cast<uint32_t>(rev1);

    if (periph_type != PM8008_REVID_TYPE_EXPECTED) {
        (void)cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u,
                                  ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA,
                                  true, false);
        return PM8008_ERR_NODEV;
    }

    // Read-only query of LDO L1..L7 enable bits on slave 0x09 (never enables any rail).
    uint32_t ldo_mask = 0u;
    for (unsigned i = 1u; i <= PM8008_LDO_COUNT; ++i) {
        const struct pm8008_ldo_spec *spec = pm8008_get_ldo_spec(static_cast<enum pm8008_ldo_id>(i));
        if (!spec) continue;
        uint8_t en_reg = 0u;
        if (pm8008_i2c_read_reg16(&g_cam.pm8008_bus, PM8008_I2C_ADDR_REGULATOR,
                                  static_cast<uint16_t>(spec->base_reg + PM8008_LDO_ENABLE_OFF),
                                  &en_reg) == 0) {
            if ((en_reg & PM8008_LDO_ENABLE_BIT) != 0u) {
                ldo_mask |= (1u << (i - 1u));
            }
        }
    }
    enuma_cam_diag[6] = ldo_mask;
    g_cam.pm8008_ok = true;
    return PM8008_OK;
}

static int cam_probe_gcc_camcc_and_camss(const struct enuma_geni_io *gcc_io)
{
    // Safe clock vote on GCC_CAMERA_AHB_CBCR (0x26008) & check GCC_CAMERA_XO_CBCR (0x2602C).
    // NEVER touch CAMCC (0x0AD0xxxx) unless BOTH AHB and XO clocks are running (MMCX powered),
    // otherwise SM8250 raises an immediate NoC SError panic.
    enuma_gcc_vote_bits(gcc_io, ENUMA_GCC_CAMERA_AHB_CBCR, ENUMA_CBCR_CLK_ENABLE);

    bool ahb_on = false;
    for (unsigned i = 0u; i < ENUMA_CAM_CLK_POLL_LIMIT; ++i) {
        uint32_t cbcr = gcc_io->rd(gcc_io->ctx, ENUMA_GCC_CAMERA_AHB_CBCR);
        if (cbcr != 0xFFFFFFFFu && (cbcr & ENUMA_CBCR_CLK_OFF) == 0u) {
            ahb_on = true;
            break;
        }
        IODelay(10u);
    }
    if (!ahb_on) {
        return CAMSS_ERR_TIMEOUT;
    }

    const uint32_t xo_cbcr = gcc_io->rd(gcc_io->ctx, ENUMA_GCC_CAMERA_XO_CBCR);
    if (xo_cbcr == 0xFFFFFFFFu || (xo_cbcr & ENUMA_CBCR_CLK_OFF) != 0u) {
        enuma_cam_diag[0] = 4u;
        enuma_cam_diag[5] = 0u;
        return CAMSS_OK;
    }

    g_cam.camcc_clocked = true;
    enuma_cam_diag[0] = 4u;

    // Read-only verify of CAMCC TITAN_TOP GDSC & CPAS/CCI branch clock status.
    // CRITICAL SAFETY: Only read 0x0AC4xxxx (CAM_CPAS / CCI0 / CCI1) if TITAN_TOP_GDSCR.PWR_ON
    // is already asserted and the corresponding branch CBCR has CLK_OFF == 0, avoiding SError.
    const uint32_t gdscr     = g_cam.win.camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u];
    const uint32_t cpas_cbcr = g_cam.win.camcc[ENUMA_CAMCC_CPAS_AHB_CBCR / 4u];
    const uint32_t cci0_cbcr = g_cam.win.camcc[ENUMA_CAMCC_CCI_0_CBCR / 4u];

    uint32_t camss_ver = 0u;
    if (gdscr != 0xFFFFFFFFu && (gdscr & ENUMA_GDSCR_PWR_ON) != 0u) {
        if (cpas_cbcr != 0xFFFFFFFFu && (cpas_cbcr & ENUMA_CBCR_CLK_OFF) == 0u) {
            camss_ver = g_cam.win.cpas[ENUMA_CAM_CPAS_HW_VERSION_OFF / 4u];
        } else if (cci0_cbcr != 0xFFFFFFFFu && (cci0_cbcr & ENUMA_CBCR_CLK_OFF) == 0u) {
            camss_ver = g_cam.win.cci0[CCI_HW_VERSION / 4u];
        }
    }

    enuma_cam_diag[5] = camss_ver;
    enuma_cam_diag[0] = 5u;
    return CAMSS_OK;
}

static void camera_probe_worker(void *, wait_result_t)
{
    // Stage 3 (post-lockscreen): defer camera sensor/CAMSS probe until flips >= 15 (fallback 180s).
    if (&enuma_wait_lockscreen_flips) {
        enuma_wait_lockscreen_flips(15u, 180000u);
    } else {
        IOSleep(ENUMA_CAM_BOOT_DELAY_MS);
    }
    AppsSmmuLock smmuGuard;

    if (!map_all_windows()) {
        enuma_cam_diag[1] = static_cast<uint32_t>(ENUMA_CAM_ERR_IO);
        IOLog("EnumaCamera: MMIO map failed\n");
        return;
    }
    enuma_cam_diag[0] = 1u;

    // Keep camera sensor reset GPIOs (front=109, rear=93) safely low during probe.
    cam_hold_sensor_resets_low();

    // Enable QUPv3 wrap2 SE1 (i2c@0x884000) clocks and initialize GENI I2C at 400 kHz.
    struct enuma_geni_io gcc_io = {
        const_cast<uint32_t *>(g_cam.win.gcc),
        cam_mmio_rd32,
        cam_mmio_wr32,
        cam_delay_us,
    };

    cam_ensure_qup15_i2c_pins();

    int rc = enuma_geni_i2c_enable_clocks(&gcc_io, ENUMA_CAM_PM8008_QUP_WRAP, ENUMA_CAM_PM8008_QUP_SE);
    if (rc != 0) {
        enuma_cam_diag[1] = static_cast<uint32_t>(rc);
        IOLog("EnumaCamera: QUPv3 wrap2 SE1 clock enable failed rc=%d\n", rc);
        unmap_all_windows();
        return;
    }

    memset(&g_cam.pm8008_bus, 0, sizeof(g_cam.pm8008_bus));
    g_cam.pm8008_bus.se.ctx = const_cast<uint32_t *>(g_cam.win.pm8008_i2c);
    g_cam.pm8008_bus.se.rd = cam_mmio_rd32;
    g_cam.pm8008_bus.se.wr = cam_mmio_wr32;
    g_cam.pm8008_bus.se.delay_us = cam_delay_us;

    rc = enuma_geni_i2c_init(&g_cam.pm8008_bus);
    if (rc == 0) {
        rc = enuma_geni_i2c_set_bus_freq(&g_cam.pm8008_bus, GENI_I2C_FREQ_FAST_HZ);
    }
    if (rc != 0) {
        enuma_cam_diag[1] = static_cast<uint32_t>(rc);
        IOLog("EnumaCamera: GENI I2C init failed rc=%d\n", rc);
        unmap_all_windows();
        return;
    }
    g_cam.i2c_ready = true;
    enuma_cam_diag[0] = 2u;

    // Step 1: Safe read-only PM8008 REVID & LDO status probe.
    rc = cam_probe_pm8008_readonly();
    if (rc != PM8008_OK) {
        enuma_cam_diag[1] = static_cast<uint32_t>(rc);
        IOLog("EnumaCamera: PM8008 probe failed rc=%d rev=0x%08x\n", rc, enuma_cam_diag[2]);
        // Continue to read-only CamCC/CamSS check while keeping PM8008 off.
    } else {
        enuma_cam_diag[0] = 3u;
    }

    // Step 2: Safe GCC camera AHB vote + CAMCC / CamSS HW version check.
    int camss_rc = cam_probe_gcc_camcc_and_camss(&gcc_io);
    if (camss_rc != CAMSS_OK && rc == PM8008_OK) {
        rc = camss_rc;
    }

    enuma_cam_diag[1] = static_cast<uint32_t>(rc);
    if (g_cam.pm8008_ok) {
        enuma_cam_diag[0] = 6u;
        enuma_cam_diag[7] = 1u;
    }

    IOLog("EnumaCamera: probe done st=%u rc=%d pm8008=0x%08x ldo_mask=0x%x camss_ver=0x%08x ready=%u\n",
          enuma_cam_diag[0], rc, enuma_cam_diag[2], enuma_cam_diag[6],
          enuma_cam_diag[5], enuma_cam_diag[7]);
}

}  // namespace

extern "C" void enuma_camera_start(void)
{
    static bool started = false;
    if (started) return;

    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("enuma-camera", &mode, sizeof(mode)) || mode < 2u) {
        return;
    }

    started = true;
    thread_t thread = nullptr;
    if (kernel_thread_start(camera_probe_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    }
}
