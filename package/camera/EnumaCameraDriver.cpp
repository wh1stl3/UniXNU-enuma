// SPDX-License-Identifier: BSD-2-Clause-Patent
// Camera Phase 2 IOKit hardware probe driver for Xiaomi Pad 5 Pro 5G (enuma / SM8250-AC).
// Maps PM8008 QUPv3 wrap2 SE1 I2C (0x00884000), GCC (0x00100000), CAMCC (0x0AD00000),
// TLMM (west/south/north), CAM_CPAS (0x0AC40000), CCI0 (0x0AC4F000), and CCI1 (0x0AC50000).
// Performs a safe, read-only / non-destructive hardware probe of PM8008 REVID & LDO state
// and CamSS HW version, leaving all camera power rails safely off on any failure.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>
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
#include "Ov8856Init.h"
#include "Ov50c40Init.h"
#include "../AppsSmmuLock.h"
#include "../power/EnumaI2c884Lock.h"
#include "EnumaCameraSensor.h"
#include "EnumaCameraAbi.h"
#include "EnumaCameraDemosaic.h"
}

extern kmod_info_t g_kernel_kmod_info;
extern "C" void enuma_camera_service_static_init(void)
    __asm__("__GLOBAL__sub_I_EnumaCameraService.cpp");
extern "C" void enuma_camera_service_start(void);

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

// SM8250 GCC camera branch CBCRs (from GCC base 0x00100000; verified vs T970Camera.cpp).
#define ENUMA_GCC_CAMERA_AHB_CBCR       0x0B008u
#define ENUMA_GCC_CAMERA_HF_AXI_CBCR    0x0B02Cu
#define ENUMA_GCC_CAMERA_SF_AXI_CBCR    0x0B030u
#define ENUMA_CBCR_CLK_ENABLE           (1u << 0)
#define ENUMA_CBCR_CLK_OFF              (1u << 31)

// SM8250 CAMCC registers (from CAMCC base 0x0AD00000; verified vs fdt-live.dts & T970Camera.cpp).
#define ENUMA_CAMCC_MCLK_RCG(n)         (0x5000u + (0x1Cu * (n)))
#define ENUMA_CAMCC_MCLK_CBCR(n)        (0x5018u + (0x1Cu * (n)))
#define ENUMA_CAMCC_SLOW_AHB_RCG        0x7058u
#define ENUMA_CAMCC_CCI_0_RCG           0xC0BCu
#define ENUMA_CAMCC_CCI_0_CBCR          0xC0D4u
#define ENUMA_CAMCC_CCI_1_RCG           0xC0D8u
#define ENUMA_CAMCC_CCI_1_CBCR          0xC0F0u
#define ENUMA_CAMCC_CPAS_AHB_CBCR       0xC0F4u
#define ENUMA_CAMCC_CAMNOC_AXI_RCG      0xC0F8u
#define ENUMA_CAMCC_CAMNOC_AXI_CBCR     0xC114u
#define ENUMA_CAMCC_TITAN_TOP_GDSCR     0xC144u
#define ENUMA_CAMCC_TITAN_TOP_CFG_GDSCR 0xC148u
#define ENUMA_CAMCC_CORE_AHB_CBCR       0xC150u
#define ENUMA_CAMCC_GDSC_CLK_CBCR       0xC16Cu
#define ENUMA_GDSCR_SW_COLLAPSE         (1u << 0)
#define ENUMA_GDSCR_PWR_ON              (1u << 31)

// SM8250 RPMh cmd-db & apps_rsc (DRV2 TCS0) for shared camera VRM rails (ldoc1=1.8V VIO).
#define ENUMA_CMD_DB_PHYS               0x80860000ULL
#define ENUMA_CMD_DB_SIZE               0x00020000ULL
#define ENUMA_APPS_RSC_PHYS             0x18220000ULL
#define ENUMA_APPS_RSC_SIZE             0x00002000ULL

// SM8250 Phase 2 capture clocks, MMIO, apps_smmu, and enuma pil_cdsp_region carve-out.
#define ENUMA_CAM_REFGEN_PHYS           0x088E7000ULL
#define ENUMA_CAM_REFGEN_SIZE           0x00001000ULL
#define ENUMA_CAM_APPS_SMMU_PHYS        0x15000000ULL
#define ENUMA_CAM_APPS_SMMU_SIZE        0x00100000ULL
#define ENUMA_CAM_FRAME_PA              0x87800000ULL   // pil_cdsp_region (20 MiB, unused on enuma)
#define ENUMA_CAM_FRAME_SIZE            0x00400000ULL   // map 4 MiB (>= 2048 * 1224 = 2.5 MiB)

#define ENUMA_CAMCC_PLL0_MODE           0x0000u
#define ENUMA_CAMCC_PLL0_L              0x0004u
#define ENUMA_CAMCC_PLL0_CAL_L          0x0008u
#define ENUMA_CAMCC_PLL0_USER_CTL       0x000Cu
#define ENUMA_CAMCC_PLL0_USER_CTL_U     0x0010u
#define ENUMA_CAMCC_PLL0_CONFIG_CTL     0x0018u
#define ENUMA_CAMCC_PLL0_CONFIG_CTL_U   0x001Cu
#define ENUMA_CAMCC_PLL0_CONFIG_CTL_U1  0x0020u
#define ENUMA_CAMCC_PLL0_OPMODE         0x0038u
#define ENUMA_CAMCC_PLL0_ALPHA          0x0040u

#define ENUMA_CAMCC_CSI1PHYTIMER_RCG    0x6020u
#define ENUMA_CAMCC_CSI1PHYTIMER_CBCR   0x6038u
#define ENUMA_CAMCC_CSIPHY1_CBCR        0x603Cu
#define ENUMA_CAMCC_CSI4PHYTIMER_RCG    0x6080u
#define ENUMA_CAMCC_CSI4PHYTIMER_CBCR   0x6098u
#define ENUMA_CAMCC_CSIPHY4_CBCR        0x609Cu
#define ENUMA_CAMCC_CPHY_RX_RCG         0xA068u
#define ENUMA_CAMCC_IFE_LITE_RCG        0xC000u
#define ENUMA_CAMCC_IFE_LITE_CBCR       0xC018u
#define ENUMA_CAMCC_IFE_LITE_CSID_RCG   0xC01Cu
#define ENUMA_CAMCC_IFE_LITE_CSID_CBCR  0xC034u
#define ENUMA_CAMCC_IFE_LITE_CPHY_CBCR  0xC03Cu
#define ENUMA_CAMCC_IFE_LITE_AHB_CBCR   0xC040u
#define ENUMA_CAMCC_IFE_LITE_AXI_CBCR   0xC044u

// SM8250 CCI TLMM pins (verified from fdt-live.dts).
#define ENUMA_CAM_CCI0_M0_SDA_GPIO      101u
#define ENUMA_CAM_CCI0_M0_SCL_GPIO      102u
#define ENUMA_CAM_CCI0_M1_SDA_GPIO      103u
#define ENUMA_CAM_CCI0_M1_SCL_GPIO      104u
#define ENUMA_CAM_CCI1_M1_SDA_GPIO      107u
#define ENUMA_CAM_CCI1_M1_SCL_GPIO      108u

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
// Exported Phase 2 OV8856 capture diagnostics for USB CDC-ACM `cam`:
//   [0] = c4_stage (positive = ok/done, negative = failed step)
//   [1] = pll0_mode, [2] = refgen (BIAS_EN | BG_CTRL<<8)
//   [3] = csid_hw_ver, [4] = csid_rx_irq, [5] = csid_total_pkts
//   [6] = (ecc_stats & 0xFFFF) | ((crc_errs & 0xFFFF) << 16)
//   [7] = csid_captured_long_hdr
//   [8] = ife_hw_ver, [9] = ife_bus_irq
//   [10] = bytes_written (sampled every 64th byte, *64)
//   [11] = (mean) | (min << 8) | (max << 16) | ((smmu_fsr & 0xFF) << 24)
volatile uint32_t enuma_cam_cap_diag[12] = {};
// Exported rear main OV50C40 capture diagnostics for USB CDC-ACM `cam` (same layout as enuma_cam_cap_diag).
volatile uint32_t enuma_cam_rear_cap_diag[12] = {};
// Exported Phase 3 C5 IOService / IOUserClient / streaming diagnostics for USB CDC-ACM `cam`:
//   [0] = service state (1=published, <0 failed step)
//   [1] = ops (opens | starts<<8 | maps<<16 | closes<<24)
//   [2] = stream state (EnumaCameraIdle..Failed)
//   [3] = frames completed (seq)
//   [4..11] = userspace report[0..7] from EnumaCameraReport
//   [12..15] = userspace parsed_diag[0..3] from EnumaCameraReport slots 8..11
volatile uint32_t enuma_cam_c5_diag[16] = {};
}

namespace {

static void enuma_camera_c5_init_and_publish(void);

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
    EnumaI2c884Lock bus_lk;
    uint8_t addr_buf[2] = {
        static_cast<uint8_t>((reg >> 8) & 0xFFu),
        static_cast<uint8_t>(reg & 0xFFu),
    };
    int rc = enuma_geni_i2c_write(bus, slave_addr, addr_buf, sizeof(addr_buf), 1 /* stop_stretch */);
    if (rc != 0) return rc;
    return enuma_geni_i2c_read(bus, slave_addr, out_val, 1u);
}

static int pm8008_i2c_write_reg16(struct enuma_geni_i2c *bus, uint8_t slave_addr,
                                  uint16_t reg, uint8_t val)
{
    if (!bus) return PM8008_ERR_INVAL;
    EnumaI2c884Lock bus_lk;
    uint8_t buf[3] = {
        static_cast<uint8_t>((reg >> 8) & 0xFFu),
        static_cast<uint8_t>(reg & 0xFFu),
        val,
    };
    return enuma_geni_i2c_write(bus, slave_addr, buf, sizeof(buf), 0);
}

static int pm8008_cb_read(void *ctx, uint8_t slave, uint16_t reg, uint8_t *out_val)
{
    return pm8008_i2c_read_reg16(static_cast<struct enuma_geni_i2c *>(ctx), slave, reg, out_val);
}

static int pm8008_cb_write(void *ctx, uint8_t slave, uint16_t reg, uint8_t val)
{
    return pm8008_i2c_write_reg16(static_cast<struct enuma_geni_i2c *>(ctx), slave, reg, val);
}

static int pm8008_cb_set_en(void *, bool high)
{
    return cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u,
                               high ? ENUMA_CAM_TLMM_PULL_UP : ENUMA_CAM_TLMM_PULL_DOWN,
                               ENUMA_CAM_TLMM_DRV_2MA, true, high);
}

static uint32_t cam_find_cmd_db_vrm_addr(const char *res_name)
{
    IOMemoryMap *map = nullptr;
    volatile uint32_t *ptr = nullptr;
    map = map_phys_window(ENUMA_CMD_DB_PHYS, ENUMA_CMD_DB_SIZE, &ptr);
    if (!map || !ptr) return 0u;
    const uint8_t *db = reinterpret_cast<const uint8_t *>(const_cast<const uint32_t *>(ptr));
    auto rd16 = [](const uint8_t *p) -> uint16_t {
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    };
    auto rd32 = [](const uint8_t *p) -> uint32_t {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    };
    uint32_t addr = 0u;
    if (rd32(db + 4u) == 0x0C0330DBu) {
        for (unsigned s = 0u; s < 8u && addr == 0u; ++s) {
            const uint8_t *rec = db + 8u + s * 16u;
            uint16_t slv_id = rd16(rec);
            uint16_t hdr_off = rd16(rec + 2u);
            uint16_t cnt = rd16(rec + 6u);
            if (slv_id == 0u) break;
            size_t entries_at = 144u + static_cast<size_t>(hdr_off);
            if (entries_at > ENUMA_CMD_DB_SIZE ||
                static_cast<size_t>(cnt) * 24u > ENUMA_CMD_DB_SIZE - entries_at) {
                break;
            }
            for (uint16_t i = 0u; i < cnt; ++i) {
                const uint8_t *ent = db + entries_at + static_cast<size_t>(i) * 24u;
                bool eq = true;
                for (unsigned k = 0u; k < 8u; ++k) {
                    char c = res_name[k];
                    if (ent[k] != static_cast<uint8_t>(c)) { eq = false; break; }
                    if (c == '\0') break;
                }
                if (eq) {
                    addr = rd32(ent + 16u);
                    break;
                }
            }
        }
    }
    map->release();
    return addr;
}

static bool cam_rpmh_vrm_vote(const char *res_name, uint32_t mv, bool enable)
{
    uint32_t addr = cam_find_cmd_db_vrm_addr(res_name);
    if (addr == 0u) return false;
    volatile uint32_t *rsc = nullptr;
    IOMemoryMap *rsc_map = map_phys_window(ENUMA_APPS_RSC_PHYS, ENUMA_APPS_RSC_SIZE, &rsc);
    if (!rsc_map || !rsc) return false;
    const uint32_t tcs = 0x0D00u; // DRV2 TCS0
    bool idle = false;
    for (unsigned i = 0u; i < 500u; ++i) {
        if ((rsc[(tcs + 0x18u) / 4u] & 1u) != 0u) { idle = true; break; }
        IODelay(10u);
    }
    bool done = false;
    if (idle) {
        rsc[(tcs + 0x1Cu) / 4u] = 0u;                           // CMD_EN = 0
        rsc[(tcs + 0x00u) / 4u] = rsc[(tcs + 0x00u) / 4u] | 1u; // IRQ_EN |= BIT(0)
        rsc[(tcs + 0x08u) / 4u] = 1u;                           // IRQ_CLR = BIT(0)

        // SM8250 RPMh RSC TCS CMD stride is 0x14 bytes (MSGID=+0, ADDR=+4, DATA=+8, STS=+C, RESP=+10).
        if (mv > 0u && enable) {
            rsc[(tcs + 0x30u) / 4u] = 0x00010108u;              // CMD0: VRM_VOLTAGE
            rsc[(tcs + 0x34u) / 4u] = addr + 0x0u;
            rsc[(tcs + 0x38u) / 4u] = mv;
            rsc[(tcs + 0x44u) / 4u] = 0x00010108u;              // CMD1: VRM_ENABLE (+0x14)
            rsc[(tcs + 0x48u) / 4u] = addr + 0x4u;
            rsc[(tcs + 0x4Cu) / 4u] = 1u;
            rsc[(tcs + 0x1Cu) / 4u] = 0x3u;                     // Enable CMD0 + CMD1
        } else {
            rsc[(tcs + 0x30u) / 4u] = 0x00010108u;              // CMD0: VRM_ENABLE
            rsc[(tcs + 0x34u) / 4u] = addr + 0x4u;
            rsc[(tcs + 0x38u) / 4u] = enable ? 1u : 0u;
            rsc[(tcs + 0x1Cu) / 4u] = 0x1u;
        }
        cam_dsb();

        // Exact SM8250 AMC trigger sequence (matches Sm8250LpassAudio.c & Sm8250Pcie2Modem.c).
        uint32_t ctrl = rsc[(tcs + 0x14u) / 4u];
        ctrl &= ~(1u << 24);
        rsc[(tcs + 0x14u) / 4u] = ctrl;
        ctrl &= ~(1u << 16);
        rsc[(tcs + 0x14u) / 4u] = ctrl;
        rsc[(tcs + 0x14u) / 4u] = (1u << 16);
        rsc[(tcs + 0x14u) / 4u] = (1u << 16) | (1u << 24);      // AMC_MODE_EN | AMC_MODE_TRIGGER
        cam_dsb();

        for (unsigned i = 0u; i < 1000u; ++i) {
            if ((rsc[(tcs + 0x04u) / 4u] & 1u) != 0u) {
                done = true;
                break;
            }
            IODelay(10u);
        }
        rsc[(tcs + 0x08u) / 4u] = 1u;                           // IRQ_CLR
        rsc[(tcs + 0x1Cu) / 4u] = 0u;                           // CMD_EN = 0
        rsc[(tcs + 0x00u) / 4u] = rsc[(tcs + 0x00u) / 4u] & ~1u;// IRQ_EN &= ~BIT(0)
        cam_dsb();
    }
    rsc_map->release();
    return done;
}

static bool cam_branch_on(volatile uint32_t *base, uint32_t cbcr)
{
    base[cbcr / 4u] = base[cbcr / 4u] | ENUMA_CBCR_CLK_ENABLE;
    cam_dsb();
    for (unsigned i = 0u; i < ENUMA_CAM_CLK_POLL_LIMIT; ++i) {
        uint32_t v = base[cbcr / 4u];
        if (v != 0xFFFFFFFFu && (v & ENUMA_CBCR_CLK_OFF) == 0u) return true;
        IODelay(5u);
    }
    return false;
}

static void cam_branch_off(volatile uint32_t *base, uint32_t cbcr)
{
    base[cbcr / 4u] = base[cbcr / 4u] & ~ENUMA_CBCR_CLK_ENABLE;
    cam_dsb();
}

static bool cam_root_xo(volatile uint32_t *camcc, uint32_t cmd)
{
    camcc[(cmd + 4u) / 4u] = 0u; // source=0 (XO 19.2 MHz), bypass
    camcc[cmd / 4u] = camcc[cmd / 4u] | 1u;
    cam_dsb();
    for (unsigned i = 0u; i < ENUMA_CAM_CLK_POLL_LIMIT; ++i) {
        if ((camcc[cmd / 4u] & 1u) == 0u) return true;
        IODelay(5u);
    }
    return false;
}

static bool cam_root_set(volatile uint32_t *camcc, uint32_t cmd, uint32_t src, uint32_t hid)
{
    camcc[(cmd + 4u) / 4u] = (src << 8) | hid;
    camcc[cmd / 4u] = camcc[cmd / 4u] | 1u;
    cam_dsb();
    for (unsigned i = 0u; i < ENUMA_CAM_CLK_POLL_LIMIT; ++i) {
        if ((camcc[cmd / 4u] & 1u) == 0u) return true;
        IODelay(5u);
    }
    return false;
}

static bool cam_pll0_on(volatile uint32_t *camcc)
{
    const uint32_t mode = camcc[ENUMA_CAMCC_PLL0_MODE / 4u];
    const uint32_t opmode = camcc[ENUMA_CAMCC_PLL0_OPMODE / 4u];
    if (!((opmode & 1u) != 0u && (mode & 1u) != 0u)) {
        camcc[ENUMA_CAMCC_PLL0_L / 4u] = 0x3Eu;
        camcc[ENUMA_CAMCC_PLL0_CAL_L / 4u] = 0x44u;
        camcc[ENUMA_CAMCC_PLL0_ALPHA / 4u] = 0x8000u;
        camcc[ENUMA_CAMCC_PLL0_CONFIG_CTL / 4u] = 0x20485699u;
        camcc[ENUMA_CAMCC_PLL0_CONFIG_CTL_U / 4u] = 0x00002261u;
        camcc[ENUMA_CAMCC_PLL0_CONFIG_CTL_U1 / 4u] = 0x329A699Cu;
        camcc[ENUMA_CAMCC_PLL0_USER_CTL / 4u] = 0x00003100u;
        camcc[ENUMA_CAMCC_PLL0_USER_CTL_U / 4u] = 0x00000805u;
        camcc[ENUMA_CAMCC_PLL0_MODE / 4u] = camcc[ENUMA_CAMCC_PLL0_MODE / 4u] | (1u << 23);
        camcc[ENUMA_CAMCC_PLL0_MODE / 4u] = camcc[ENUMA_CAMCC_PLL0_MODE / 4u] & ~1u;
        camcc[ENUMA_CAMCC_PLL0_OPMODE / 4u] = 0u;
        camcc[ENUMA_CAMCC_PLL0_MODE / 4u] = camcc[ENUMA_CAMCC_PLL0_MODE / 4u] | (1u << 2);
        camcc[ENUMA_CAMCC_PLL0_OPMODE / 4u] = 1u;
        cam_dsb();
        bool locked = false;
        for (unsigned i = 0u; i < 2000u; ++i) {
            if ((camcc[ENUMA_CAMCC_PLL0_MODE / 4u] & (1u << 31)) != 0u) {
                locked = true;
                break;
            }
            IODelay(5u);
        }
        enuma_cam_cap_diag[1] = camcc[ENUMA_CAMCC_PLL0_MODE / 4u];
        if (!locked) return false;
        camcc[ENUMA_CAMCC_PLL0_USER_CTL / 4u] = camcc[ENUMA_CAMCC_PLL0_USER_CTL / 4u] | 7u;
        camcc[ENUMA_CAMCC_PLL0_MODE / 4u] = camcc[ENUMA_CAMCC_PLL0_MODE / 4u] | 1u;
        cam_dsb();
    }
    enuma_cam_cap_diag[1] = camcc[ENUMA_CAMCC_PLL0_MODE / 4u];
    return true;
}

static void cam_pll0_off(volatile uint32_t *camcc)
{
    camcc[ENUMA_CAMCC_PLL0_MODE / 4u] = camcc[ENUMA_CAMCC_PLL0_MODE / 4u] & ~1u;
    camcc[ENUMA_CAMCC_PLL0_OPMODE / 4u] = 0u;
    cam_dsb();
}

struct CamSmmuState {
    volatile uint32_t *va;
    IOMemoryMap *map;
    uint32_t shift;
    uint32_t pages;
    uint32_t bank;
};

static int cam_smmu_route_ife(CamSmmuState &s)
{
    // Strictly read-only discovery: UEFI ArmSmmuDetachLib pre-routes CAMSS IFE-lite
    // SIDs (0x800, 0x840) to pass-through CB (e.g. CB9). ZERO EL1 GR0/GR1 writes.
    s = {};
    s.bank = 0xFFFFu;
    s.map = map_phys_window(ENUMA_CAM_APPS_SMMU_PHYS, ENUMA_CAM_APPS_SMMU_SIZE, &s.va);
    if (!s.map || !s.va) return -1;

    auto release_map = [&]() {
        if (s.map) {
            s.map->release();
            s.map = nullptr;
            s.va = nullptr;
        }
    };
    auto sr = [&](uint32_t off) -> uint32_t { return s.va[off / 4u]; };
    const uint32_t cr0 = sr(0x00u), id0 = sr(0x20u), id1 = sr(0x24u);
    if ((cr0 & (1u << 3)) != 0u) { release_map(); return -2; }
    const uint32_t streams = id0 & 0xFFu;
    const uint32_t banks = id1 & 0xFFu;
    s.shift = ((id1 >> 31) != 0u) ? 16u : 12u;
    s.pages = 2u << ((id1 >> 28) & 7u);
    auto cb_off = [&](uint32_t i) -> uint32_t { return (s.pages + i) << s.shift; };
    if (streams == 0u || streams > 128u || banks == 0u || banks > 128u ||
        cb_off(banks) > ENUMA_CAM_APPS_SMMU_SIZE) {
        release_map();
        return -3;
    }
    static const uint32_t kSids[4] = { 0x800u, 0x801u, 0x840u, 0x841u };
    uint32_t routed = 0u;
    uint32_t found_cb = 0xFFFFu;
    for (uint32_t i = 0u; i < streams; ++i) {
        uint32_t smr = sr(0x800u + 4u * i);
        uint32_t s2cr = sr(0xC00u + 4u * i);
        if ((smr & (1u << 31)) == 0u) {
            continue;
        }
        uint32_t sid = smr & 0x7FFFu;
        uint32_t mask = (smr >> 16) & 0x7FFFu;
        uint32_t type = (s2cr >> 16) & 3u;
        uint32_t cb = s2cr & 0xFFu;
        if (type == 0u && cb < banks && (sr(cb_off(cb)) & 1u) == 0u) {
            for (uint32_t n = 0u; n < 4u; ++n) {
                if ((routed & (1u << n)) == 0u && (sid & ~mask) == (kSids[n] & ~mask)) {
                    routed |= (1u << n);
                    found_cb = cb;
                }
            }
        }
    }
    if ((routed & 0x05u) == 0x05u) {
        // UEFI ArmSmmuDetachLib pre-routed CAMSS IFE-lite SIDs 0x800 & 0x840 to pass-through CB (e.g. CB9).
        // On SM8250, 0x801/0x841 are masked/rejected by apps-smmu SMR; accept 0x05 with ZERO EL1 GR0/GR1 writes.
        s.bank = found_cb;
        enuma_cam_cap_diag[10] = routed | (found_cb << 8);
        return static_cast<int>(routed);
    }
    enuma_cam_cap_diag[10] = routed | (streams << 8) | (banks << 16);
    release_map();
    return -9;
}

static uint32_t cam_smmu_unroute_ife(CamSmmuState &s)
{
    uint32_t fsr = 0u;
    if (s.va && s.bank != 0xFFFFu) {
        fsr = s.va[((s.pages + s.bank) << s.shift) / 4u + 0x58u / 4u];
    }
    s.bank = 0xFFFFu;
    if (s.map) {
        s.map->release();
        s.map = nullptr;
        s.va = nullptr;
    }
    return fsr;
}

static void cam_capture_rear_ov50c40_one_frame(volatile uint32_t *camcc,
                                               struct sm8250_cci *cci0)
{
    // Safe 1-frame RAW10 capture on Rear Main OV50C40 (0x10) via CSIPHY1 (3-trio C-PHY)
    // + CSID-lite0 (phy_sel=1) + IFE-lite0 (SMMU CB9, zero EL1 GR0/GR1 writes).
    if (!camcc || !cci0) {
        return;
    }
    enuma_cam_rear_cap_diag[0] = 1u;
    volatile uint32_t *refgen = nullptr;
    IOMemoryMap *refgen_map = map_phys_window(ENUMA_CAM_REFGEN_PHYS, ENUMA_CAM_REFGEN_SIZE, &refgen);
    if (refgen_map && refgen) {
        enuma_cam_rear_cap_diag[2] = (refgen[0x08u / 4u] & 0xFFu) | ((refgen[0x14u / 4u] & 0xFFu) << 8);
        refgen_map->release();
    }
    (void)cam_rpmh_vrm_vote("ldoa9", 1200u, true);
    IODelay(1000u);
    if (!cam_pll0_on(camcc)) {
        enuma_cam_rear_cap_diag[0] = static_cast<uint32_t>(-2);
        return;
    }
    enuma_cam_rear_cap_diag[1] = camcc[ENUMA_CAMCC_PLL0_MODE / 4u];

    static const uint32_t kBranches[7] = {
        ENUMA_CAMCC_CSIPHY1_CBCR,
        ENUMA_CAMCC_CSI1PHYTIMER_CBCR,
        ENUMA_CAMCC_IFE_LITE_AHB_CBCR,
        ENUMA_CAMCC_IFE_LITE_AXI_CBCR,
        ENUMA_CAMCC_IFE_LITE_CBCR,
        ENUMA_CAMCC_IFE_LITE_CSID_CBCR,
        ENUMA_CAMCC_IFE_LITE_CPHY_CBCR,
    };
    if (!cam_root_set(camcc, ENUMA_CAMCC_CPHY_RX_RCG, 3u, 1u) ||
        !cam_root_set(camcc, ENUMA_CAMCC_CSI1PHYTIMER_RCG, 2u, 3u) ||
        !cam_root_set(camcc, ENUMA_CAMCC_IFE_LITE_RCG, 3u, 1u) ||
        !cam_root_set(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG, 3u, 1u) ||
        !cam_root_set(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG, 3u, 1u)) {
        enuma_cam_rear_cap_diag[0] = static_cast<uint32_t>(-3);
        cam_pll0_off(camcc);
        return;
    }
    for (size_t i = 0u; i < 7u; ++i) {
        if (!cam_branch_on(camcc, kBranches[i])) {
            for (size_t j = i; j > 0u; --j) cam_branch_off(camcc, kBranches[j - 1u]);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_RCG);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_CSI1PHYTIMER_RCG);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_CPHY_RX_RCG);
            cam_pll0_off(camcc);
            enuma_cam_rear_cap_diag[0] = static_cast<uint32_t>(-4);
            return;
        }
    }

    const uint32_t stride = sm8250_raw10_stride_bytes(OV50C40_MODE_WIDTH); // 5120
    const uint32_t lines = OV50C40_MODE_HEIGHT; // 3072
    const uint32_t frame_bytes = stride * lines; // 15,728,640 B <= 16 MiB pool

    volatile uint32_t *phy1 = nullptr, *csid = nullptr, *ife = nullptr, *frame = nullptr;
    IOMemoryMap *phy1_map = map_phys_window(SM8250_CSIPHY1_PHYS, SM8250_CSIPHY_SIZE, &phy1);
    IOMemoryMap *csid_map = map_phys_window(SM8250_CSID_LITE0_PHYS, SM8250_CSID_LITE0_SIZE, &csid);
    IOMemoryMap *ife_map = map_phys_window(SM8250_IFE_LITE0_PHYS, SM8250_IFE_LITE0_SIZE, &ife);
    IOMemoryMap *frame_map = map_phys_window(ENUMA_CAM_FRAME_PA, ENUMA_CAMERA_FRAME_POOL_BYTES, &frame);
    if (!phy1_map || !csid_map || !ife_map || !frame_map || !phy1 || !csid || !ife || !frame) {
        if (frame_map) frame_map->release();
        if (ife_map) ife_map->release();
        if (csid_map) csid_map->release();
        if (phy1_map) phy1_map->release();
        for (size_t j = 7u; j > 0u; --j) cam_branch_off(camcc, kBranches[j - 1u]);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_RCG);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_CSI1PHYTIMER_RCG);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_CPHY_RX_RCG);
        cam_pll0_off(camcc);
        enuma_cam_rear_cap_diag[0] = static_cast<uint32_t>(-5);
        return;
    }

    // Zero full probe buffer so non-zero bytes prove real DMA write.
    volatile uint32_t *p = frame;
    for (uint32_t i = 0u; i < (frame_bytes / 4u); ++i) {
        p[i] = 0u;
    }
    cam_dsb();

    enuma_cam_rear_cap_diag[3] = csid[CSID_HW_VERSION / 4u];
    enuma_cam_rear_cap_diag[8] = ife[IFE_LITE_HW_VERSION / 4u];

    CamSmmuState smmu = {};
    int smmu_rc = cam_smmu_route_ife(smmu);
    if (smmu_rc < 0) {
        enuma_cam_rear_cap_diag[0] = static_cast<uint32_t>(-10 + smmu_rc);
    } else {
        struct sm8250_mmio_ops phy_io = { const_cast<uint32_t *>(phy1), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
        struct sm8250_mmio_ops csid_io = { const_cast<uint32_t *>(csid), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
        struct sm8250_mmio_ops ife_io = { const_cast<uint32_t *>(ife), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
        struct sm8250_csiphy phy = {};
        struct sm8250_csiphy_cfg phy_cfg = {
            SM8250_CSIPHY_CPHY_3PHASE, OV50C40_MODE_TRIOS, OV50C40_MODE_LINK_MHZ, 0u
        };
        struct sm8250_camss_rdi_pipe pipe = {};
        struct sm8250_rdi_format fmt = {
            OV50C40_MODE_WIDTH, OV50C40_MODE_HEIGHT, MIPI_CSI2_DT_RAW10, 0u, 1u,
            OV50C40_MODE_TRIOS, SM8250_CSIPHY_CPHY_3PHASE
        };
        const uint64_t iovas[SM8250_CAMSS_RING_FRAMES] = {
            ENUMA_CAM_FRAME_PA,
            ENUMA_CAM_FRAME_PA + 0x100u,
            ENUMA_CAM_FRAME_PA + 0x200u,
            ENUMA_CAM_FRAME_PA + 0x300u,
        };
        int rc = sm8250_csiphy_init(&phy, 1u, &phy_io, &phy_cfg);
        if (rc == CAMSS_OK) rc = sm8250_rdi_pipe_init(&pipe, &csid_io, &ife_io);
        if (rc == CAMSS_OK) rc = sm8250_rdi_ring_bind(&pipe, &fmt, iovas, frame_bytes);
        if (rc == CAMSS_OK) rc = sm8250_rdi_pipe_start(&pipe);
        if (rc != CAMSS_OK) {
            enuma_cam_rear_cap_diag[0] = static_cast<uint32_t>(-6);
        } else {
            int s_rc = sm8250_cci_write_table(
                cci0, 0u, OV50C40_I2C_ADDR7,
                SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_8BIT,
                k_ov50c40_init,
                sizeof(k_ov50c40_init) / sizeof(k_ov50c40_init[0]));
            if (s_rc == CAMSS_OK) {
                s_rc = sm8250_cci_write_table(
                    cci0, 0u, OV50C40_I2C_ADDR7,
                    SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_8BIT,
                    k_ov50c40_4096x3072_3trio,
                    sizeof(k_ov50c40_4096x3072_3trio) / sizeof(k_ov50c40_4096x3072_3trio[0]));
            }
            if (s_rc == CAMSS_OK) {
                s_rc = sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7,
                                            SM8250_CCI_ADDR_16BIT, OV50C40_REG_STREAM_CTRL,
                                            SM8250_CCI_DATA_8BIT, 1u);
            }
            if (s_rc != CAMSS_OK) {
                enuma_cam_rear_cap_diag[0] = static_cast<uint32_t>(-7);
            } else {
                uint32_t bus_irq = 0u, rx_irq = 0u, pkts = 0u, ecc = 0u, crc = 0u, hdr = 0u;
                uint32_t rdi0_irq = 0u;
                bool frame_done = false;
                for (unsigned t = 0u; t < 120u; ++t) {
                    IOSleep(5u);
                    rx_irq |= csid[CSID_CSI2_RX_IRQ_STATUS / 4u];
                    rdi0_irq |= csid[CSID_RDI0_IRQ_STATUS / 4u];
                    uint32_t birq = ife[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u];
                    bus_irq |= birq;
                    if (birq != 0u) {
                        ife[IFE_LITE_BUS_WR_IRQ_CLEAR0 / 4u] = birq;
                        ife[IFE_LITE_BUS_WR_IRQ_CMD / 4u] = 1u;
                        cam_dsb();
                    }
                    pkts = csid[CSID_CSI2_RX_TOTAL_PKTS / 4u];
                    ecc = csid[CSID_CSI2_RX_ECC_STATS / 4u];
                    crc = csid[CSID_CSI2_RX_CRC_ERRS / 4u];
                    hdr = csid[CSID_CSI2_RX_CAPTURED_LONG / 4u];
                    if ((bus_irq & IFE_LITE_IRQ_WM0_FRAME_DONE) != 0u) {
                        frame_done = true;
                        break;
                    }
                }
                if (pkts == 0u && rx_irq == 0u) {
                    uint16_t s0100 = 0u;
                    (void)sm8250_cci_read_reg(cci0, 0u, OV50C40_I2C_ADDR7,
                                              SM8250_CCI_ADDR_16BIT, OV50C40_REG_STREAM_CTRL,
                                              SM8250_CCI_DATA_8BIT, &s0100);
                    uint32_t phy1_st = phy1[CSIPHY_COMMON_STATUS0 / 4u];
                    hdr = (phy1_st & 0xFFFFu) | ((static_cast<uint32_t>(s0100) & 0xFFu) << 16) |
                          ((rdi0_irq & 0xFFu) << 24);
                }
                enuma_cam_rear_cap_diag[4] = rx_irq;
                enuma_cam_rear_cap_diag[5] = pkts;
                enuma_cam_rear_cap_diag[6] = (ecc & 0xFFFFu) | ((crc & 0xFFFFu) << 16);
                enuma_cam_rear_cap_diag[7] = hdr;
                enuma_cam_rear_cap_diag[9] = bus_irq;

                (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7,
                                           SM8250_CCI_ADDR_16BIT, OV50C40_REG_STREAM_CTRL,
                                           SM8250_CCI_DATA_8BIT, 0u);
                IOSleep(20u);
                (void)sm8250_rdi_pipe_stop(&pipe);
                (void)sm8250_csiphy_deinit(&phy);

                const volatile uint8_t *fb = reinterpret_cast<const volatile uint8_t *>(frame);
                uint32_t nz = 0u, min_v = 255u, max_v = 0u, cnt = 0u;
                uint64_t sum = 0u;
                for (uint32_t y = 0u; y < lines; y += 64u) {
                    for (uint32_t x = 0u; x < OV50C40_MODE_WIDTH; x += 64u) {
                        uint32_t v = fb[y * stride + (x / 4u) * 5u + (x % 4u)];
                        if (v != 0u) ++nz;
                        if (v < min_v) min_v = v;
                        if (v > max_v) max_v = v;
                        sum += v;
                        ++cnt;
                    }
                }
                uint32_t mean = (cnt > 0u) ? static_cast<uint32_t>(sum / cnt) : 0u;
                enuma_cam_rear_cap_diag[10] = nz;
                enuma_cam_rear_cap_diag[11] = (mean & 0xFFu) | ((min_v & 0xFFu) << 8) | ((max_v & 0xFFu) << 16);
                enuma_cam_rear_cap_diag[0] = frame_done ? 7u : (pkts > 0u ? 6u : 5u);
            }
        }
        uint32_t fsr = cam_smmu_unroute_ife(smmu);
        enuma_cam_rear_cap_diag[11] = (enuma_cam_rear_cap_diag[11] & 0x00FFFFFFu) | ((fsr & 0xFFu) << 24);
    }

    frame_map->release();
    ife_map->release();
    csid_map->release();
    phy1_map->release();

    for (size_t j = 7u; j > 0u; --j) cam_branch_off(camcc, kBranches[j - 1u]);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CSI1PHYTIMER_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CPHY_RX_RCG);
    cam_pll0_off(camcc);
    (void)cam_rpmh_vrm_vote("ldoa9", 1200u, false);
}

static void cam_capture_front_ov8856_one_frame(volatile uint32_t *camcc,
                                               struct sm8250_cci *cci1)
{
    // Safe Phase 2 1-frame RAW10 capture on Front OV8856 (0x10) via CSIPHY4 + CSID-lite0 + IFE-lite0.
    // All clocks, SMMU routes, and power rails are strictly torn down before return.
    enuma_cam_cap_diag[0] = 1u;

    // 1. Read-only refgen check + RPMh ldoa9 (1.2V mipi-csi-vdd).
    volatile uint32_t *refgen = nullptr;
    IOMemoryMap *refgen_map = map_phys_window(ENUMA_CAM_REFGEN_PHYS, ENUMA_CAM_REFGEN_SIZE, &refgen);
    if (refgen_map && refgen) {
        enuma_cam_cap_diag[2] = (refgen[0x08u / 4u] & 0xFFu) | ((refgen[0x14u / 4u] & 0xFFu) << 8);
        refgen_map->release();
    }
    (void)cam_rpmh_vrm_vote("ldoa9", 1200u, true);
    IODelay(1000u);

    // 2. Lock CAMCC Lucid PLL0 (1200 MHz -> even 600, odd 400) and enable Phase 2 clocks.
    if (!cam_pll0_on(camcc)) {
        enuma_cam_cap_diag[0] = static_cast<uint32_t>(-2);
        return;
    }
    enuma_cam_cap_diag[0] = 2u;

    static const uint32_t kBranches[7] = {
        ENUMA_CAMCC_CSIPHY4_CBCR,
        ENUMA_CAMCC_CSI4PHYTIMER_CBCR,
        ENUMA_CAMCC_IFE_LITE_AHB_CBCR,
        ENUMA_CAMCC_IFE_LITE_AXI_CBCR,
        ENUMA_CAMCC_IFE_LITE_CBCR,
        ENUMA_CAMCC_IFE_LITE_CSID_CBCR,
        ENUMA_CAMCC_IFE_LITE_CPHY_CBCR,
    };
    if (!cam_root_set(camcc, ENUMA_CAMCC_CPHY_RX_RCG, 3u, 1u) ||
        !cam_root_set(camcc, ENUMA_CAMCC_CSI4PHYTIMER_RCG, 2u, 3u) ||
        !cam_root_set(camcc, ENUMA_CAMCC_IFE_LITE_RCG, 3u, 1u) ||
        !cam_root_set(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG, 3u, 1u) ||
        !cam_root_set(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG, 3u, 1u)) {
        enuma_cam_cap_diag[0] = static_cast<uint32_t>(-3);
        cam_pll0_off(camcc);
        return;
    }
    for (uint32_t br : kBranches) {
        if (!cam_branch_on(camcc, br)) {
            enuma_cam_cap_diag[0] = static_cast<uint32_t>(-3);
            for (uint32_t b2 : kBranches) cam_branch_off(camcc, b2);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_RCG);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_CSI4PHYTIMER_RCG);
            (void)cam_root_xo(camcc, ENUMA_CAMCC_CPHY_RX_RCG);
            cam_pll0_off(camcc);
            return;
        }
    }
    enuma_cam_cap_diag[0] = 3u;

    // 3. Map CSIPHY4, CSID-lite0, IFE-lite0, and pil_cdsp_region@0x87800000.
    volatile uint32_t *phy4 = nullptr, *csid = nullptr, *ife = nullptr, *frame = nullptr;
    IOMemoryMap *phy4_map = map_phys_window(SM8250_CSIPHY4_PHYS, SM8250_CSIPHY_SIZE, &phy4);
    IOMemoryMap *csid_map = map_phys_window(SM8250_CSID_LITE0_PHYS, SM8250_CSID_LITE0_SIZE, &csid);
    IOMemoryMap *ife_map = map_phys_window(SM8250_IFE_LITE0_PHYS, SM8250_IFE_LITE0_SIZE, &ife);
    IOMemoryMap *frame_map = map_phys_window(ENUMA_CAM_FRAME_PA, ENUMA_CAM_FRAME_SIZE, &frame);
    if (!phy4_map || !csid_map || !ife_map || !frame_map || !phy4 || !csid || !ife || !frame) {
        if (frame_map) frame_map->release();
        if (ife_map) ife_map->release();
        if (csid_map) csid_map->release();
        if (phy4_map) phy4_map->release();
        for (uint32_t b2 : kBranches) cam_branch_off(camcc, b2);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_RCG);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_CSI4PHYTIMER_RCG);
        (void)cam_root_xo(camcc, ENUMA_CAMCC_CPHY_RX_RCG);
        cam_pll0_off(camcc);
        enuma_cam_cap_diag[0] = static_cast<uint32_t>(-4);
        return;
    }

    enuma_cam_cap_diag[3] = csid[CSID_HW_VERSION / 4u];
    enuma_cam_cap_diag[8] = ife[IFE_LITE_HW_VERSION / 4u];

    const uint32_t stride = sm8250_raw10_stride_bytes(OV8856_MODE_WIDTH); // 2048
    const uint32_t lines = OV8856_MODE_HEIGHT; // 1224
    const uint32_t line_bytes = (OV8856_MODE_WIDTH * 10u) / 8u; // 2040
    for (uint32_t i = 0u; i < (stride * lines) / 4u; ++i) {
        frame[i] = 0xA5A5A5A5u;
    }
    cam_dsb();

    // 4. Route msm_cam_smmu_ife SMRs to bypass CB (never touching CB4/6/7/8).
    CamSmmuState smmu = {};
    int smmu_rc = cam_smmu_route_ife(smmu);
    if (smmu_rc < 0) {
        enuma_cam_cap_diag[0] = static_cast<uint32_t>(-5);
        enuma_cam_cap_diag[9] = static_cast<uint32_t>(smmu_rc);
    } else {
        enuma_cam_cap_diag[0] = 4u;
        struct sm8250_mmio_ops phy_io = { const_cast<uint32_t *>(phy4), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
        struct sm8250_mmio_ops csid_io = { const_cast<uint32_t *>(csid), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
        struct sm8250_mmio_ops ife_io = { const_cast<uint32_t *>(ife), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
        struct sm8250_csiphy phy = {};
        struct sm8250_csiphy_cfg phy_cfg = {
            SM8250_CSIPHY_DPHY, OV8856_MODE_LANES, OV8856_MODE_LINK_MHZ, 0u
        };
        struct sm8250_camss_rdi_pipe pipe = {};
        struct sm8250_rdi_format fmt = {
            OV8856_MODE_WIDTH, OV8856_MODE_HEIGHT, MIPI_CSI2_DT_RAW10, 0u, 4u,
            OV8856_MODE_LANES, SM8250_CSIPHY_DPHY
        };
        const uint64_t iovas[SM8250_CAMSS_RING_FRAMES] = {
            ENUMA_CAM_FRAME_PA,
            ENUMA_CAM_FRAME_PA + 0x00400000ULL,
            ENUMA_CAM_FRAME_PA + 0x00800000ULL,
            ENUMA_CAM_FRAME_PA + 0x00C00000ULL,
        };
        int rc = sm8250_csiphy_init(&phy, 4u, &phy_io, &phy_cfg);
        if (rc == CAMSS_OK) rc = sm8250_rdi_pipe_init(&pipe, &csid_io, &ife_io);
        if (rc == CAMSS_OK) rc = sm8250_rdi_ring_bind(&pipe, &fmt, iovas, stride * lines);
        if (rc == CAMSS_OK) rc = sm8250_rdi_pipe_start(&pipe);
        if (rc == CAMSS_OK) {
            enuma_cam_cap_diag[0] = 5u;
            // 5. Program OV8856 19.2 MHz 2-lane 1640x1232 (720 Mbps/lane) table & stream.
            int s_rc = sm8250_cci_write_table(
                cci1, 1u, OV8856_I2C_ADDR7,
                SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_8BIT,
                k_ov8856_1640x1232_2lane,
                sizeof(k_ov8856_1640x1232_2lane) / sizeof(k_ov8856_1640x1232_2lane[0]));
            if (s_rc == CAMSS_OK) {
                s_rc = sm8250_cci_write_reg(cci1, 1u, OV8856_I2C_ADDR7,
                                            SM8250_CCI_ADDR_16BIT, OV8856_REG_STREAM_CTRL,
                                            SM8250_CCI_DATA_8BIT, 1u);
            }
            if (s_rc == CAMSS_OK) {
                enuma_cam_cap_diag[0] = 6u;
                uint32_t rx_irq_seen = 0u, ife_irq_seen = 0u;
                bool frame_done = false;
                for (unsigned t = 0u; t < 200u; ++t) {
                    IOSleep(5u);
                    rx_irq_seen |= csid[CSID_CSI2_RX_IRQ_STATUS / 4u];
                    uint32_t birq = ife[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u];
                    ife_irq_seen |= birq;
                    if (birq != 0u) {
                        ife[IFE_LITE_BUS_WR_IRQ_CLEAR0 / 4u] = birq;
                        ife[IFE_LITE_BUS_WR_IRQ_CMD / 4u] = 1u;
                        cam_dsb();
                    }
                    if ((birq & IFE_LITE_IRQ_WM0_FRAME_DONE) != 0u) {
                        frame_done = true;
                        break;
                    }
                }
                enuma_cam_cap_diag[4] = rx_irq_seen;
                enuma_cam_cap_diag[5] = csid[CSID_CSI2_RX_TOTAL_PKTS / 4u];
                enuma_cam_cap_diag[6] = (csid[CSID_CSI2_RX_ECC_STATS / 4u] & 0xFFFFu) |
                                        ((csid[CSID_CSI2_RX_CRC_ERRS / 4u] & 0xFFFFu) << 16);
                enuma_cam_cap_diag[7] = csid[CSID_CSI2_RX_CAPTURED_LONG / 4u];
                enuma_cam_cap_diag[9] = ife_irq_seen;

                // Stop OV8856 stream first.
                (void)sm8250_cci_write_reg(cci1, 1u, OV8856_I2C_ADDR7,
                                           SM8250_CCI_ADDR_16BIT, OV8856_REG_STREAM_CTRL,
                                           SM8250_CCI_DATA_8BIT, 0u);
                IOSleep(50u);

                // Measure real pixels in uncached carve-out.
                const volatile uint8_t *b = reinterpret_cast<const volatile uint8_t *>(frame);
                uint64_t written = 0u, sum = 0u, n = 0u;
                uint32_t lo = 255u, hi = 0u;
                for (uint32_t y = 0u; y < lines; ++y) {
                    for (uint32_t i = (y * 7u) % 64u; i < line_bytes; i += 64u) {
                        if (b[y * stride + i] != 0xA5u) ++written;
                    }
                }
                for (uint32_t y = 0u; y < lines; y += 8u) {
                    for (uint32_t xp = 0u; xp < OV8856_MODE_WIDTH; xp += 8u) {
                        uint32_t v = b[y * stride + (xp / 4u) * 5u + (xp % 4u)];
                        sum += v;
                        ++n;
                        if (v < lo) lo = v;
                        if (v > hi) hi = v;
                    }
                }
                enuma_cam_cap_diag[10] = static_cast<uint32_t>(written * 64u);
                enuma_cam_cap_diag[11] = (n ? static_cast<uint32_t>(sum / n) : 0u) |
                                         (lo << 8) | (hi << 16);
                enuma_cam_cap_diag[0] = frame_done ? 7u : 6u;
            } else {
                enuma_cam_cap_diag[0] = static_cast<uint32_t>(-7);
                enuma_cam_cap_diag[9] = static_cast<uint32_t>(s_rc);
            }
        } else {
            enuma_cam_cap_diag[0] = static_cast<uint32_t>(-6);
            enuma_cam_cap_diag[9] = static_cast<uint32_t>(rc);
        }
        (void)sm8250_rdi_pipe_stop(&pipe);
        (void)sm8250_csiphy_deinit(&phy);
    }

    uint32_t fsr = cam_smmu_unroute_ife(smmu);
    enuma_cam_cap_diag[11] = (enuma_cam_cap_diag[11] & 0x00FFFFFFu) | ((fsr & 0xFFu) << 24);

    frame_map->release();
    ife_map->release();
    csid_map->release();
    phy4_map->release();

    for (uint32_t b2 : kBranches) cam_branch_off(camcc, b2);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CSI4PHYTIMER_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CPHY_RX_RCG);
    cam_pll0_off(camcc);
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

    g_cam.pm8008_ok = true;
    return PM8008_OK;
}

static int cam_probe_gcc_camcc_and_sensors(void)
{
    volatile uint32_t *gcc = g_cam.win.gcc;
    volatile uint32_t *camcc = g_cam.win.camcc;

    // 1. Verified SM8250 GCC camera clocks (0x0B008 AHB, 0x0B02C HF_AXI, 0x0B030 SF_AXI).
    if (!cam_branch_on(gcc, ENUMA_GCC_CAMERA_AHB_CBCR)) {
        return CAMSS_ERR_TIMEOUT;
    }
    gcc[ENUMA_GCC_CAMERA_HF_AXI_CBCR / 4u] |= ENUMA_CBCR_CLK_ENABLE;
    gcc[ENUMA_GCC_CAMERA_SF_AXI_CBCR / 4u] |= ENUMA_CBCR_CLK_ENABLE;
    cam_dsb();

    // 2. Enable TITAN_TOP_GDSC (0xC144) and poll PWR_ON / CFG_GDSCR[16].
    uint32_t gdscr = camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u];
    if ((gdscr & ENUMA_GDSCR_SW_COLLAPSE) != 0u) {
        camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u] = gdscr & ~ENUMA_GDSCR_SW_COLLAPSE;
        cam_dsb();
    }
    bool gdsc_on = false;
    for (unsigned i = 0u; i < 500u; ++i) {
        uint32_t g = camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u];
        uint32_t c = camcc[ENUMA_CAMCC_TITAN_TOP_CFG_GDSCR / 4u];
        if ((g & ENUMA_GDSCR_PWR_ON) != 0u || (c & (1u << 16)) != 0u) {
            gdsc_on = true;
            break;
        }
        IODelay(10u);
    }
    if (!gdsc_on) {
        return CAMSS_ERR_TIMEOUT;
    }

    // 3. Root clocks on XO 19.2 MHz (no PLL0 needed for Phase 1 ID probe).
    if (!cam_root_xo(camcc, ENUMA_CAMCC_SLOW_AHB_RCG) ||
        !cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG) ||
        !cam_root_xo(camcc, ENUMA_CAMCC_CCI_0_RCG) ||
        !cam_root_xo(camcc, ENUMA_CAMCC_CCI_1_RCG) ||
        !cam_root_xo(camcc, ENUMA_CAMCC_MCLK_RCG(0u)) ||
        !cam_root_xo(camcc, ENUMA_CAMCC_MCLK_RCG(1u)) ||
        !cam_root_xo(camcc, ENUMA_CAMCC_MCLK_RCG(3u))) {
        return CAMSS_ERR_TIMEOUT;
    }

    if (!cam_branch_on(camcc, ENUMA_CAMCC_GDSC_CLK_CBCR) ||
        !cam_branch_on(camcc, ENUMA_CAMCC_CORE_AHB_CBCR) ||
        !cam_branch_on(camcc, ENUMA_CAMCC_CPAS_AHB_CBCR) ||
        !cam_branch_on(camcc, ENUMA_CAMCC_CAMNOC_AXI_CBCR) ||
        !cam_branch_on(camcc, ENUMA_CAMCC_CCI_0_CBCR) ||
        !cam_branch_on(camcc, ENUMA_CAMCC_CCI_1_CBCR)) {
        return CAMSS_ERR_TIMEOUT;
    }
    g_cam.camcc_clocked = true;
    enuma_cam_diag[0] = 4u;
    enuma_cam_diag[5] = g_cam.win.cpas[ENUMA_CAM_CPAS_HW_VERSION_OFF / 4u];

    // 4. Vote shared VIO 1.8V (pm8150a_l1 = ldoc1) & PM8008 L1/L2 parent (pm8150a_s8 = smpc8).
    bool vio_ok = cam_rpmh_vrm_vote("ldoc1", 1800u, true);
    (void)cam_rpmh_vrm_vote("smpc8", 1352u, true);
    if (!vio_ok) {
        IOLog("EnumaCamera: ldoc1 (1.8V VIO) RPMh vote failed\n");
    }
    IODelay(2000u);

    // Configure CCI0/CCI1 TLMM pins (func 1 = cci_i2c).
    const uint32_t cci_pins[6] = {
        ENUMA_CAM_CCI0_M0_SDA_GPIO, ENUMA_CAM_CCI0_M0_SCL_GPIO,
        ENUMA_CAM_CCI0_M1_SDA_GPIO, ENUMA_CAM_CCI0_M1_SCL_GPIO,
        ENUMA_CAM_CCI1_M1_SDA_GPIO, ENUMA_CAM_CCI1_M1_SCL_GPIO,
    };
    for (unsigned i = 0u; i < 6u; ++i) {
        (void)cam_tlmm_config_pin(cci_pins[i], 1u, ENUMA_CAM_TLMM_PULL_UP,
                                  ENUMA_CAM_TLMM_DRV_2MA, false, false);
    }

    // 5. Initialize PM8008 ops & SM8250 CCI0/CCI1.
    struct pm8008_i2c_ops pm_ops = {
        &g_cam.pm8008_bus,
        pm8008_cb_write,
        pm8008_cb_read,
        pm8008_cb_set_en,
        cam_delay_us,
    };
    struct pm8008_dev pm_dev = {};
    uint32_t ldo_mask = 0u;
    bool pm_inited = (g_cam.pm8008_ok && pm8008_init(&pm_dev, &pm_ops) == PM8008_OK);

    struct sm8250_mmio_ops cci0_io = { const_cast<uint32_t *>(g_cam.win.cci0), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
    struct sm8250_mmio_ops cci1_io = { const_cast<uint32_t *>(g_cam.win.cci1), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
    struct sm8250_cci cci0 = {}, cci1 = {};
    bool cci0_ok = (sm8250_cci_init(&cci0, 0u, &cci0_io) == CAMSS_OK);
    bool cci1_ok = (sm8250_cci_init(&cci1, 1u, &cci1_io) == CAMSS_OK);

    // Override both CCI masters to verified 19.2 MHz standard mode (100 kHz).
    auto set_cci_19m2_100k = [](volatile uint32_t *base, uint32_t m) {
        base[CCI_I2C_M_SCL_CTL(m) / 4u]   = (78u << 16) | 114u;
        base[CCI_I2C_M_SDA_CTL_0(m) / 4u] = (28u << 16) | 28u;
        base[CCI_I2C_M_SDA_CTL_1(m) / 4u] = (10u << 16) | 77u;
        base[CCI_I2C_M_SDA_CTL_2(m) / 4u] = 118u;
        base[CCI_I2C_M_MISC_CTL(m) / 4u]  = (0u << 8) | (6u << 4) | 1u;
        cam_dsb();
    };
    if (cci0_ok) { set_cci_19m2_100k(g_cam.win.cci0, 0u); set_cci_19m2_100k(g_cam.win.cci0, 1u); }
    if (cci1_ok) { set_cci_19m2_100k(g_cam.win.cci1, 0u); set_cci_19m2_100k(g_cam.win.cci1, 1u); }

    // 6. Probe Front sensor (OV8856: CCI1 M1, MCLK3 GPIO 97, RESET GPIO 109, PM8008 L1 1.2V + L5 2.8V).
    if (pm_inited && cci1_ok) {
        int r1 = pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO1, 1200u, nullptr);
        if (r1 == PM8008_OK) r1 = pm8008_ldo_enable(&pm_dev, PM8008_LDO1);
        int r5 = pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO5, 2800u, nullptr);
        if (r5 == PM8008_OK) r5 = pm8008_ldo_enable(&pm_dev, PM8008_LDO5);
        if (r1 == PM8008_OK) ldo_mask |= (1u << 0);
        if (r5 == PM8008_OK) ldo_mask |= (1u << 4);
        (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_MCLK_GPIO, 1u, ENUMA_CAM_TLMM_PULL_NONE, 1u, false, false);
        (void)cam_branch_on(camcc, ENUMA_CAMCC_MCLK_CBCR(3u));
        IODelay(3000u);
        (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_RESET_GPIO, 0u, ENUMA_CAM_TLMM_PULL_NONE, ENUMA_CAM_TLMM_DRV_2MA, true, true);
        IODelay(15000u);

        uint16_t hi = 0u, lo = 0u;
        if (sm8250_cci_read_reg(&cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                OV8856_REG_CHIP_ID_HI, SM8250_CCI_DATA_8BIT, &hi) == CAMSS_OK &&
            sm8250_cci_read_reg(&cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                OV8856_REG_CHIP_ID_LO, SM8250_CCI_DATA_8BIT, &lo) == CAMSS_OK) {
            uint32_t fid = ((hi & 0xFFu) << 8) | (lo & 0xFFu);
            enuma_cam_diag[3] = fid;
            if (fid == OV8856_CHIP_ID) {
                cam_capture_front_ov8856_one_frame(camcc, &cci1);
            }
        } else {
            // Safe CCI1 M1 fallback scan (0x08..0x77 skipping 0x50..0x5F EEPROMs)
            for (uint8_t a = 0x08u; a <= 0x77u; ++a) {
                if (a >= 0x50u && a <= 0x5Fu) continue;
                uint16_t v = 0u, v2 = 0u;
                if (sm8250_cci_read_reg(&cci1, 1u, a, SM8250_CCI_ADDR_16BIT, 0x300Bu, SM8250_CCI_DATA_8BIT, &v) == CAMSS_OK &&
                    sm8250_cci_read_reg(&cci1, 1u, a, SM8250_CCI_ADDR_16BIT, 0x300Cu, SM8250_CCI_DATA_8BIT, &v2) == CAMSS_OK &&
                    ((v & 0xFFu) | (v2 & 0xFFu)) != 0u) {
                    enuma_cam_diag[3] = (0x80000000u | (static_cast<uint32_t>(a) << 16) | ((v & 0xFFu) << 8) | (v2 & 0xFFu));
                    break;
                }
                if (sm8250_cci_read_reg(&cci1, 1u, a, SM8250_CCI_ADDR_16BIT, 0x0000u, SM8250_CCI_DATA_16BIT, &v) == CAMSS_OK && v != 0u) {
                    enuma_cam_diag[3] = (0x81000000u | (static_cast<uint32_t>(a) << 16) | (v & 0xFFFFu));
                    break;
                }
                if (sm8250_cci_read_reg(&cci1, 1u, a, SM8250_CCI_ADDR_16BIT, 0x0016u, SM8250_CCI_DATA_16BIT, &v) == CAMSS_OK && v != 0u) {
                    enuma_cam_diag[3] = (0x82000000u | (static_cast<uint32_t>(a) << 16) | (v & 0xFFFFu));
                    break;
                }
                if (sm8250_cci_read_reg(&cci1, 1u, a, SM8250_CCI_ADDR_16BIT, 0x0F16u, SM8250_CCI_DATA_16BIT, &v) == CAMSS_OK && v != 0u) {
                    enuma_cam_diag[3] = (0x83000000u | (static_cast<uint32_t>(a) << 16) | (v & 0xFFFFu));
                    break;
                }
                if (sm8250_cci_read_reg(&cci1, 1u, a, SM8250_CCI_ADDR_16BIT, 0x300Au, SM8250_CCI_DATA_16BIT, &v) == CAMSS_OK) {
                    enuma_cam_diag[3] = (0x84000000u | (static_cast<uint32_t>(a) << 16) | (v & 0xFFFFu));
                    break;
                }
            }
        }

        // Strict reverse power-down immediately after probe.
        (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_RESET_GPIO, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
        cam_branch_off(camcc, ENUMA_CAMCC_MCLK_CBCR(3u));
        (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_MCLK_GPIO, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO5);
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO1);
    }

    // 7. Probe Rear Main sensor (CCI0 M0, MCLK0 GPIO 94, RESET GPIO 93, PM8008 L2 1.2V + L7 2.8V).
    if (pm_inited && cci0_ok) {
        int r2 = pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO2, 1200u, nullptr);
        if (r2 == PM8008_OK) r2 = pm8008_ldo_enable(&pm_dev, PM8008_LDO2);
        int r7 = pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO7, 2800u, nullptr);
        if (r7 == PM8008_OK) r7 = pm8008_ldo_enable(&pm_dev, PM8008_LDO7);
        if (r2 == PM8008_OK) ldo_mask |= (1u << 1);
        if (r7 == PM8008_OK) ldo_mask |= (1u << 6);
        (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_MCLK_GPIO, 1u, ENUMA_CAM_TLMM_PULL_NONE, 1u, false, false);
        (void)cam_branch_on(camcc, ENUMA_CAMCC_MCLK_CBCR(0u));
        IODelay(3000u);
        (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_RESET_GPIO, 0u, ENUMA_CAM_TLMM_PULL_NONE, ENUMA_CAM_TLMM_DRV_2MA, true, true);
        IODelay(15000u);

        uint16_t bank = 0u, hi = 0u, lo = 0u;
        if (sm8250_cci_read_reg(&cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                OV50C40_REG_CHIP_ID_BANK, SM8250_CCI_DATA_8BIT, &bank) == CAMSS_OK &&
            sm8250_cci_read_reg(&cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                OV50C40_REG_CHIP_ID_HI, SM8250_CCI_DATA_8BIT, &hi) == CAMSS_OK &&
            sm8250_cci_read_reg(&cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                OV50C40_REG_CHIP_ID_LO, SM8250_CCI_DATA_8BIT, &lo) == CAMSS_OK) {
            enuma_cam_diag[4] = ((bank & 0xFFu) << 16) | ((hi & 0xFFu) << 8) | (lo & 0xFFu);
            if (((hi & 0xFFu) << 8 | (lo & 0xFFu)) == OV50C40_CHIP_ID) {
                cam_capture_rear_ov50c40_one_frame(camcc, &cci0);
            }
        } else {
            // Safe CCI0 M0 fallback scan (0x08..0x77 skipping 0x50..0x5F EEPROMs)
            for (uint8_t a = 0x08u; a <= 0x77u; ++a) {
                if (a >= 0x50u && a <= 0x5Fu) continue;
                uint16_t v = 0u, v2 = 0u;
                if (sm8250_cci_read_reg(&cci0, 0u, a, SM8250_CCI_ADDR_16BIT, 0x300Bu, SM8250_CCI_DATA_8BIT, &v) == CAMSS_OK &&
                    sm8250_cci_read_reg(&cci0, 0u, a, SM8250_CCI_ADDR_16BIT, 0x300Cu, SM8250_CCI_DATA_8BIT, &v2) == CAMSS_OK &&
                    ((v & 0xFFu) | (v2 & 0xFFu)) != 0u) {
                    enuma_cam_diag[4] = (0x80000000u | (static_cast<uint32_t>(a) << 16) | ((v & 0xFFu) << 8) | (v2 & 0xFFu));
                    break;
                }
                if (sm8250_cci_read_reg(&cci0, 0u, a, SM8250_CCI_ADDR_16BIT, 0x0000u, SM8250_CCI_DATA_16BIT, &v) == CAMSS_OK && v != 0u) {
                    enuma_cam_diag[4] = (0x81000000u | (static_cast<uint32_t>(a) << 16) | (v & 0xFFFFu));
                    break;
                }
                if (sm8250_cci_read_reg(&cci0, 0u, a, SM8250_CCI_ADDR_16BIT, 0x0016u, SM8250_CCI_DATA_16BIT, &v) == CAMSS_OK && v != 0u) {
                    enuma_cam_diag[4] = (0x82000000u | (static_cast<uint32_t>(a) << 16) | (v & 0xFFFFu));
                    break;
                }
                if (sm8250_cci_read_reg(&cci0, 0u, a, SM8250_CCI_ADDR_16BIT, 0x0F16u, SM8250_CCI_DATA_16BIT, &v) == CAMSS_OK && v != 0u) {
                    enuma_cam_diag[4] = (0x83000000u | (static_cast<uint32_t>(a) << 16) | (v & 0xFFFFu));
                    break;
                }
                if (sm8250_cci_read_reg(&cci0, 0u, a, SM8250_CCI_ADDR_16BIT, 0x300Au, SM8250_CCI_DATA_16BIT, &v) == CAMSS_OK) {
                    enuma_cam_diag[4] = (0x84000000u | (static_cast<uint32_t>(a) << 16) | (v & 0xFFFFu));
                    break;
                }
            }
        }

        // Strict reverse power-down immediately after probe.
        (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_RESET_GPIO, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
        cam_branch_off(camcc, ENUMA_CAMCC_MCLK_CBCR(0u));
        (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_MCLK_GPIO, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO7);
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO2);
    }

    enuma_cam_diag[6] = ldo_mask;
    // Strict idle/sleep power safety: disable all PM8008 LDOs, pull GPIO 76 low, gate CCI branches.
    if (pm_inited) {
        (void)pm8008_disable_all(&pm_dev);
    }
    (void)cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
    cam_branch_off(camcc, ENUMA_CAMCC_CCI_0_CBCR);
    cam_branch_off(camcc, ENUMA_CAMCC_CCI_1_CBCR);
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

    {
        EnumaI2c884Lock bus_lk;
        rc = enuma_geni_i2c_init(&g_cam.pm8008_bus);
        if (rc == 0) {
            rc = enuma_geni_i2c_set_bus_freq(&g_cam.pm8008_bus, GENI_I2C_FREQ_FAST_HZ);
        }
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

    // Step 2: SM8250 GCC/CAMCC clocks, PM8008 per-slot LDOs, CCI v1.7 real chip-ID probe, reverse power-down.
    int camss_rc = cam_probe_gcc_camcc_and_sensors();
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

    // Phase 3 C5: initialize control page + 16 MiB frame pool descriptor and publish EnumaCamera.
    if (g_cam.pm8008_ok &&
        (enuma_cam_diag[3] == OV8856_CHIP_ID || (enuma_cam_diag[4] & 0xFFFFu) == OV50C40_CHIP_ID)) {
        enuma_camera_c5_init_and_publish();
    }
}

// ============================================================================
// Phase 3 (C5): EnumaCamera IOService/IOUserClient backend & continuous streaming
// ============================================================================

static IOBufferMemoryDescriptor *g_c5_ctl_desc = nullptr;
static IOMemoryDescriptor       *g_c5_frm_desc = nullptr;
static EnumaCameraControl       *g_c5_ctl = nullptr;
static volatile uint32_t         g_c5_stop_req = 0u;
static volatile uint32_t         g_c5_running = 0u;
static volatile uint32_t         g_c5_service_published = 0u;
static uint32_t                  g_c5_lock = 0u;

static inline void c5_lock(void)
{
    while (__atomic_exchange_n(&g_c5_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        IODelay(1u);
    }
}

static inline void c5_unlock(void)
{
    __atomic_store_n(&g_c5_lock, 0u, __ATOMIC_RELEASE);
}

static void cam_ov8856_apply_exposure(struct sm8250_cci *cci1, uint32_t lines, uint32_t gain)
{
    if (!cci1) return;
    if (lines < 4u) lines = 4u;
    if (lines > 0x0FF0u) lines = 0x0FF0u;
    if (gain < 0x80u) gain = 0x80u;
    if (gain > 0x07FFu) gain = 0x07FFu;
    // OV8856 exposure (20-bit, shifted left 4 bits across 0x3500..0x3502)
    uint32_t exp = lines << 4;
    (void)sm8250_cci_write_reg(cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               0x3500u, SM8250_CCI_DATA_8BIT, (exp >> 16) & 0x0Fu);
    (void)sm8250_cci_write_reg(cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               0x3501u, SM8250_CCI_DATA_8BIT, (exp >> 8) & 0xFFu);
    (void)sm8250_cci_write_reg(cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               0x3502u, SM8250_CCI_DATA_8BIT, exp & 0xFFu);
    // OV8856 analog gain (11-bit across 0x3508..0x3509, 0x80 = 1x)
    (void)sm8250_cci_write_reg(cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               0x3508u, SM8250_CCI_DATA_8BIT, (gain >> 8) & 0x07u);
    (void)sm8250_cci_write_reg(cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               0x3509u, SM8250_CCI_DATA_8BIT, gain & 0xFFu);
}

static void cam_ov50c40_apply_exposure(struct sm8250_cci *cci0, uint32_t lines, uint32_t gain)
{
    if (!cci0) return;
    if (lines < 8u) lines = 8u;
    if (lines > 0x0FF0u) lines = 0x0FF0u;
    if (gain < 0x0100u) gain = 0x0100u;
    if (gain > 0x0F80u) gain = 0x0F80u;
    (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               OV50C40_REG_GROUP_HOLD, SM8250_CCI_DATA_8BIT, 0x00u);
    (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               OV50C40_REG_EXP_HI, SM8250_CCI_DATA_8BIT, (lines >> 16) & 0xFFu);
    (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               OV50C40_REG_EXP_MID, SM8250_CCI_DATA_8BIT, (lines >> 8) & 0xFFu);
    (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               OV50C40_REG_EXP_LO, SM8250_CCI_DATA_8BIT, lines & 0xFFu);
    (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               OV50C40_REG_GAIN_HI, SM8250_CCI_DATA_8BIT, (gain >> 8) & 0xFFu);
    (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               OV50C40_REG_GAIN_LO, SM8250_CCI_DATA_8BIT, gain & 0xFFu);
    (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               OV50C40_REG_GROUP_HOLD, SM8250_CCI_DATA_8BIT, 0x10u);
    (void)sm8250_cci_write_reg(cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                               OV50C40_REG_GROUP_HOLD, SM8250_CCI_DATA_8BIT, 0xA0u);
}

static void cam_stream_worker_rear_ov50c40(EnumaCameraControl *ctl)
{
    if (!g_cam.win.cci0) {
        ctl->error = -1;
        ctl->state = EnumaCameraFailed;
        enuma_cam_c5_diag[2] = EnumaCameraFailed;
        __atomic_store_n(&g_c5_running, 0u, __ATOMIC_RELEASE);
        return;
    }

    ctl->width = ENUMA_CAMERA_REAR_WIDTH;
    ctl->height = ENUMA_CAMERA_REAR_HEIGHT;
    ctl->stride = ENUMA_CAMERA_REAR_STRIDE;
    ctl->frame_bytes = ENUMA_CAMERA_REAR_STRIDE * ENUMA_CAMERA_REAR_HEIGHT;
    ctl->buffers = ENUMA_CAMERA_REAR_BUFFERS;
    ctl->buffer_offset[0] = 0u;
    ctl->bayer_order = ENUMA_CAM_BAYER_GBRG; /* #22: verified by CAM_C5 site_means_packed=0x47372f46 */
    ctl->state = EnumaCameraStarting;
    enuma_cam_c5_diag[2] = EnumaCameraStarting;
    ctl->error = 0;
    ctl->seq = 0u;
    ctl->latest = ENUMA_CAMERA_NONE;
    ctl->writing = ENUMA_CAMERA_NONE;
    ctl->timeouts = 0u;

    volatile uint32_t *gcc = g_cam.win.gcc;
    volatile uint32_t *camcc = g_cam.win.camcc;
    (void)cam_branch_on(gcc, ENUMA_GCC_CAMERA_AHB_CBCR);
    gcc[ENUMA_GCC_CAMERA_HF_AXI_CBCR / 4u] |= ENUMA_CBCR_CLK_ENABLE;
    gcc[ENUMA_GCC_CAMERA_SF_AXI_CBCR / 4u] |= ENUMA_CBCR_CLK_ENABLE;
    cam_dsb();
    uint32_t gdscr = camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u];
    if ((gdscr & ENUMA_GDSCR_SW_COLLAPSE) != 0u) {
        camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u] = gdscr & ~ENUMA_GDSCR_SW_COLLAPSE;
        cam_dsb();
        for (unsigned i = 0u; i < 500u; ++i) {
            if ((camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u] & ENUMA_GDSCR_PWR_ON) != 0u) break;
            IODelay(10u);
        }
    }
    (void)cam_root_xo(camcc, ENUMA_CAMCC_SLOW_AHB_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CCI_0_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_MCLK_RCG(0u));
    (void)cam_branch_on(camcc, ENUMA_CAMCC_GDSC_CLK_CBCR);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_CORE_AHB_CBCR);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_CPAS_AHB_CBCR);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_CAMNOC_AXI_CBCR);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_CCI_0_CBCR);

    (void)cam_rpmh_vrm_vote("ldoc1", 1800u, true);
    (void)cam_rpmh_vrm_vote("smpc8", 1352u, true);
    (void)cam_rpmh_vrm_vote("ldoa9", 1200u, true);
    (void)cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u, ENUMA_CAM_TLMM_PULL_UP, ENUMA_CAM_TLMM_DRV_2MA, true, true);
    IODelay(2000u);

    struct pm8008_i2c_ops pm_ops = {
        &g_cam.pm8008_bus, pm8008_cb_write, pm8008_cb_read, pm8008_cb_set_en, cam_delay_us,
    };
    struct pm8008_dev pm_dev = {};
    bool pm_ok = (pm8008_init(&pm_dev, &pm_ops) == PM8008_OK);
    if (pm_ok) {
        (void)pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO2, 1200u, nullptr);
        (void)pm8008_ldo_enable(&pm_dev, PM8008_LDO2);
        (void)pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO7, 2800u, nullptr);
        (void)pm8008_ldo_enable(&pm_dev, PM8008_LDO7);
        (void)pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO4, 2800u, nullptr);
        (void)pm8008_ldo_enable(&pm_dev, PM8008_LDO4);
    }
    (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_MCLK_GPIO, 1u, ENUMA_CAM_TLMM_PULL_NONE, 1u, false, false);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_MCLK_CBCR(0u));
    IODelay(3000u);
    (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_RESET_GPIO, 0u, ENUMA_CAM_TLMM_PULL_NONE, ENUMA_CAM_TLMM_DRV_2MA, true, true);
    IODelay(15000u);

    static const uint32_t kBranches[7] = {
        ENUMA_CAMCC_CSIPHY1_CBCR, ENUMA_CAMCC_CSI1PHYTIMER_CBCR,
        ENUMA_CAMCC_IFE_LITE_AHB_CBCR, ENUMA_CAMCC_IFE_LITE_AXI_CBCR,
        ENUMA_CAMCC_IFE_LITE_CBCR, ENUMA_CAMCC_IFE_LITE_CSID_CBCR,
        ENUMA_CAMCC_IFE_LITE_CPHY_CBCR,
    };
    bool pll_ok = cam_pll0_on(camcc) &&
                  cam_root_set(camcc, ENUMA_CAMCC_CPHY_RX_RCG, 3u, 1u) &&
                  cam_root_set(camcc, ENUMA_CAMCC_CSI1PHYTIMER_RCG, 2u, 3u) &&
                  cam_root_set(camcc, ENUMA_CAMCC_IFE_LITE_RCG, 3u, 1u) &&
                  cam_root_set(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG, 3u, 1u) &&
                  cam_root_set(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG, 3u, 1u);
    if (pll_ok) {
        for (uint32_t br : kBranches) {
            if (!cam_branch_on(camcc, br)) { pll_ok = false; break; }
        }
    }

    volatile uint32_t *phy1 = nullptr, *csid = nullptr, *ife = nullptr, *frames = nullptr;
    IOMemoryMap *phy1_map = pll_ok ? map_phys_window(SM8250_CSIPHY1_PHYS, SM8250_CSIPHY_SIZE, &phy1) : nullptr;
    IOMemoryMap *csid_map = pll_ok ? map_phys_window(SM8250_CSID_LITE0_PHYS, SM8250_CSID_LITE0_SIZE, &csid) : nullptr;
    IOMemoryMap *ife_map  = pll_ok ? map_phys_window(SM8250_IFE_LITE0_PHYS, SM8250_IFE_LITE0_SIZE, &ife) : nullptr;
    IOMemoryMap *frm_map  = pll_ok ? map_phys_window(ENUMA_CAM_FRAME_PA, ENUMA_CAMERA_FRAME_POOL_BYTES, &frames) : nullptr;

    struct sm8250_mmio_ops cci0_io = { const_cast<uint32_t *>(g_cam.win.cci0), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
    struct sm8250_cci cci0 = {};
    bool cci_ok = (sm8250_cci_init(&cci0, 0u, &cci0_io) == CAMSS_OK);
    if (cci_ok) {
        volatile uint32_t *base = g_cam.win.cci0;
        base[CCI_I2C_M_SCL_CTL(0u) / 4u]   = (78u << 16) | 114u;
        base[CCI_I2C_M_SDA_CTL_0(0u) / 4u] = (28u << 16) | 28u;
        base[CCI_I2C_M_SDA_CTL_1(0u) / 4u] = (10u << 16) | 77u;
        base[CCI_I2C_M_SDA_CTL_2(0u) / 4u] = 118u;
        base[CCI_I2C_M_MISC_CTL(0u) / 4u]  = (0u << 8) | (6u << 4) | 1u;
        cam_dsb();
    }

    CamSmmuState smmu = {};
    bool smmu_routed = false;
    if (pll_ok && pm_ok && cci_ok && phy1_map && csid_map && ife_map && frm_map) {
        {
            AppsSmmuLock smmuGuard;
            smmu_routed = (cam_smmu_route_ife(smmu) >= 0);
        }
        if (smmu_routed) {
            struct sm8250_mmio_ops phy_io = { const_cast<uint32_t *>(phy1), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
            struct sm8250_mmio_ops csid_io = { const_cast<uint32_t *>(csid), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
            struct sm8250_mmio_ops ife_io = { const_cast<uint32_t *>(ife), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
            struct sm8250_csiphy phy = {};
            struct sm8250_csiphy_cfg phy_cfg = {
                SM8250_CSIPHY_CPHY_3PHASE, OV50C40_MODE_TRIOS, OV50C40_MODE_LINK_MHZ, 0u
            };
            struct sm8250_camss_rdi_pipe pipe = {};
            struct sm8250_rdi_format fmt = {
                OV50C40_MODE_WIDTH, OV50C40_MODE_HEIGHT, MIPI_CSI2_DT_RAW10, 0u, 1u,
                OV50C40_MODE_TRIOS, SM8250_CSIPHY_CPHY_3PHASE
            };
            const uint32_t stride = OV50C40_MODE_STRIDE;
            const uint32_t lines = OV50C40_MODE_HEIGHT;
            const uint64_t iovas[SM8250_CAMSS_RING_FRAMES] = {
                ENUMA_CAM_FRAME_PA,
                ENUMA_CAM_FRAME_PA + 0x100u,
                ENUMA_CAM_FRAME_PA + 0x200u,
                ENUMA_CAM_FRAME_PA + 0x300u,
            };
            int rc = sm8250_csiphy_init(&phy, 1u, &phy_io, &phy_cfg);
            if (rc == CAMSS_OK) rc = sm8250_rdi_pipe_init(&pipe, &csid_io, &ife_io);
            if (rc == CAMSS_OK) rc = sm8250_rdi_ring_bind(&pipe, &fmt, iovas, stride * lines);
            if (rc == CAMSS_OK) rc = sm8250_rdi_pipe_start(&pipe);
            if (rc == CAMSS_OK) {
                rc = sm8250_cci_write_table(
                    &cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_8BIT,
                    k_ov50c40_init, sizeof(k_ov50c40_init) / sizeof(k_ov50c40_init[0]));
            }
            if (rc == CAMSS_OK) {
                rc = sm8250_cci_write_table(
                    &cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_8BIT,
                    k_ov50c40_4096x3072_3trio,
                    sizeof(k_ov50c40_4096x3072_3trio) / sizeof(k_ov50c40_4096x3072_3trio[0]));
            }
            if (rc == CAMSS_OK) {
                rc = sm8250_cci_write_reg(&cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                          OV50C40_REG_STREAM_CTRL, SM8250_CCI_DATA_8BIT, 1u);
            }
            if (rc == CAMSS_OK) {
                uint32_t cur_exp = 0x0C50u;   /* #22: full frame-time exposure below VTS (0x0C66) */
                uint32_t cur_gain = 0x0480u;  /* #22: 4.5x indoor gain for rear OV50C40 */
                cam_ov50c40_apply_exposure(&cci0, cur_exp, cur_gain);
                ctl->exposure = cur_exp;
                ctl->gain = cur_gain;
                ctl->state = EnumaCameraStreaming;
                enuma_cam_c5_diag[2] = EnumaCameraStreaming;

                uint32_t consec_to = 0u;
                while (__atomic_load_n(&g_c5_stop_req, __ATOMIC_ACQUIRE) == 0u) {
                    uint32_t cur_slot = enuma_cam_ring_pick_next_slot(ENUMA_CAMERA_REAR_BUFFERS, ctl->latest, ctl->reading);
                    if (cur_slot >= ENUMA_CAMERA_REAR_BUFFERS) {
                        IOSleep(1u);
                        continue;
                    }
                    ctl->writing = cur_slot;
                    cam_dsb();
                    ife[IFE_LITE_BUS_WR_IRQ_CLEAR0 / 4u] = 0xFFFFFFFFu;
                    ife[IFE_LITE_BUS_WR_IRQ_CMD / 4u]    = 1u;
                    ife[IFE_LITE_WM0_IMAGE_ADDR / 4u] = static_cast<uint32_t>(ENUMA_CAM_FRAME_PA & 0xFFFFFFFFu);
                    ife[IFE_LITE_WM0_CFG / 4u]        = IFE_LITE_WM0_CFG_EN;
                    ife[IFE_LITE_WM0_REG_UPDATE / 4u] = 1u;
                    cam_dsb();

                    bool done = false;
                    for (unsigned t = 0u; t < 200u; ++t) {
                        if (__atomic_load_n(&g_c5_stop_req, __ATOMIC_ACQUIRE) != 0u) break;
                        IOSleep(1u);
                        uint32_t birq = ife[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u];
                        if (birq != 0u) {
                            ife[IFE_LITE_BUS_WR_IRQ_CLEAR0 / 4u] = birq;
                            ife[IFE_LITE_BUS_WR_IRQ_CMD / 4u] = 1u;
                            cam_dsb();
                        }
                        if ((birq & IFE_LITE_IRQ_WM0_FRAME_DONE) != 0u) {
                            done = true;
                            break;
                        }
                    }
                    ife[IFE_LITE_WM0_CFG / 4u] = 0u;
                    cam_dsb();
                    if (!done) {
                        ctl->timeouts = ctl->timeouts + 1u;
                        if (++consec_to >= 10u) {
                            ctl->error = -1;
                            ctl->state = EnumaCameraFailed;
                            enuma_cam_c5_diag[2] = EnumaCameraFailed;
                            break;
                        }
                        continue;
                    }
                    consec_to = 0u;
                    ctl->writing = ENUMA_CAMERA_NONE;
                    ctl->latest = 0u;
                    ctl->timestamp = mach_absolute_time();
                    cam_dsb();
                    uint32_t seq = ctl->seq + 1u;
                    ctl->seq = seq;
                    enuma_cam_c5_diag[3] = seq;

                    if ((seq & 3u) == 0u) {
                        const volatile uint8_t *fb = reinterpret_cast<const volatile uint8_t *>(frames);
                        uint32_t sum = 0u, cnt = 0u;
                        for (uint32_t y = 128u; y < lines; y += 128u) {
                            for (uint32_t x = 128u; x < OV50C40_MODE_WIDTH; x += 128u) {
                                sum += fb[y * stride + (x / 4u) * 5u + (x % 4u)];
                                ++cnt;
                            }
                        }
                        uint32_t mean = cnt ? (sum / cnt) : 0u;
                        ctl->mean = mean;
                        uint32_t m_exp = ctl->manual_exposure;
                        uint32_t m_gain = ctl->manual_gain;
                        if (m_exp != 0u || m_gain != 0u) {
                            cam_ov50c40_apply_exposure(&cci0, m_exp ? m_exp : cur_exp, m_gain ? m_gain : cur_gain);
                            ctl->exposure = m_exp ? m_exp : cur_exp;
                            ctl->gain = m_gain ? m_gain : cur_gain;
                        } else if (enuma_cam_ae_step(mean, 0x0040u, 0x0C50u, 0x0100u, 0x0C00u, &cur_exp, &cur_gain)) {
                            cam_ov50c40_apply_exposure(&cci0, cur_exp, cur_gain);
                            ctl->exposure = cur_exp;
                            ctl->gain = cur_gain;
                        }
                    }
                }
            } else {
                ctl->error = rc;
                ctl->state = EnumaCameraFailed;
                enuma_cam_c5_diag[2] = EnumaCameraFailed;
            }
            (void)sm8250_cci_write_reg(&cci0, 0u, OV50C40_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                       OV50C40_REG_STREAM_CTRL, SM8250_CCI_DATA_8BIT, 0u);
            IOSleep(20u);
            (void)sm8250_rdi_pipe_stop(&pipe);
            (void)sm8250_csiphy_deinit(&phy);
        } else {
            ctl->error = -5;
            ctl->state = EnumaCameraFailed;
            enuma_cam_c5_diag[2] = EnumaCameraFailed;
        }
    } else {
        ctl->error = -4;
        ctl->state = EnumaCameraFailed;
        enuma_cam_c5_diag[2] = EnumaCameraFailed;
    }

    if (smmu_routed) {
        AppsSmmuLock smmuGuard;
        uint32_t fsr = cam_smmu_unroute_ife(smmu);
        enuma_cam_rear_cap_diag[11] = (enuma_cam_rear_cap_diag[11] & 0x00FFFFFFu) | ((fsr & 0xFFu) << 24);
    }

    if (frm_map)  frm_map->release();
    if (ife_map)  ife_map->release();
    if (csid_map) csid_map->release();
    if (phy1_map) phy1_map->release();

    for (uint32_t b2 : kBranches) cam_branch_off(camcc, b2);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CSI1PHYTIMER_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CPHY_RX_RCG);
    cam_pll0_off(camcc);

    (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_RESET_GPIO, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
    cam_branch_off(camcc, ENUMA_CAMCC_MCLK_CBCR(0u));
    (void)cam_tlmm_config_pin(ENUMA_CAM_REAR_MAIN_MCLK_GPIO, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
    if (pm_ok) {
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO4);
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO7);
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO2);
        (void)pm8008_disable_all(&pm_dev);
    }
    (void)cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
    cam_branch_off(camcc, ENUMA_CAMCC_CCI_0_CBCR);
    (void)cam_rpmh_vrm_vote("ldoa9", 1200u, false);
    (void)cam_rpmh_vrm_vote("smpc8", 1352u, false);
    (void)cam_rpmh_vrm_vote("ldoc1", 1800u, false);

    ctl->writing = ENUMA_CAMERA_NONE;
    if (ctl->state != EnumaCameraFailed) {
        ctl->state = EnumaCameraStopped;
        enuma_cam_c5_diag[2] = EnumaCameraStopped;
    }
    __atomic_store_n(&g_c5_running, 0u, __ATOMIC_RELEASE);
}

static void cam_stream_worker(void *, wait_result_t)
{
    EnumaCameraControl *ctl = g_c5_ctl;
    if (!ctl || !g_cam.win.gcc || !g_cam.win.camcc || !g_cam.pm8008_ok) {
        if (ctl) { ctl->error = -1; ctl->state = EnumaCameraFailed; }
        enuma_cam_c5_diag[2] = EnumaCameraFailed;
        __atomic_store_n(&g_c5_running, 0u, __ATOMIC_RELEASE);
        return;
    }
    if (ctl->active_camera == ENUMA_CAMERA_SLOT_REAR) {
        cam_stream_worker_rear_ov50c40(ctl);
        return;
    }
    if (!g_cam.win.cci1) {
        ctl->error = -1;
        ctl->state = EnumaCameraFailed;
        enuma_cam_c5_diag[2] = EnumaCameraFailed;
        __atomic_store_n(&g_c5_running, 0u, __ATOMIC_RELEASE);
        return;
    }

    ctl->width = ENUMA_CAMERA_FRONT_WIDTH;
    ctl->height = ENUMA_CAMERA_FRONT_HEIGHT;
    ctl->stride = ENUMA_CAMERA_FRONT_STRIDE;
    ctl->frame_bytes = ENUMA_CAMERA_FRONT_STRIDE * ENUMA_CAMERA_FRONT_HEIGHT;
    ctl->buffers = ENUMA_CAMERA_MAX_BUFFERS;
    for (uint32_t i = 0u; i < ENUMA_CAMERA_MAX_BUFFERS; ++i) {
        ctl->buffer_offset[i] = i * ENUMA_CAMERA_SLOT_BYTES;
    }
    ctl->bayer_order = ENUMA_CAM_BAYER_GRBG; /* #22: verified by front skin/blue swap + 0x422e3242 */

    ctl->state = EnumaCameraStarting;
    enuma_cam_c5_diag[2] = EnumaCameraStarting;
    ctl->error = 0;
    ctl->seq = 0u;
    ctl->latest = ENUMA_CAMERA_NONE;
    ctl->writing = ENUMA_CAMERA_NONE;
    ctl->timeouts = 0u;

    volatile uint32_t *gcc = g_cam.win.gcc;
    volatile uint32_t *camcc = g_cam.win.camcc;

    // 1. Power GCC camera clocks + TITAN_TOP_GDSC + base clocks
    (void)cam_branch_on(gcc, ENUMA_GCC_CAMERA_AHB_CBCR);
    gcc[ENUMA_GCC_CAMERA_HF_AXI_CBCR / 4u] |= ENUMA_CBCR_CLK_ENABLE;
    gcc[ENUMA_GCC_CAMERA_SF_AXI_CBCR / 4u] |= ENUMA_CBCR_CLK_ENABLE;
    cam_dsb();
    uint32_t gdscr = camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u];
    if ((gdscr & ENUMA_GDSCR_SW_COLLAPSE) != 0u) {
        camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u] = gdscr & ~ENUMA_GDSCR_SW_COLLAPSE;
        cam_dsb();
        for (unsigned i = 0u; i < 500u; ++i) {
            if ((camcc[ENUMA_CAMCC_TITAN_TOP_GDSCR / 4u] & ENUMA_GDSCR_PWR_ON) != 0u) break;
            IODelay(10u);
        }
    }
    (void)cam_root_xo(camcc, ENUMA_CAMCC_SLOW_AHB_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CCI_1_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_MCLK_RCG(3u));
    (void)cam_branch_on(camcc, ENUMA_CAMCC_GDSC_CLK_CBCR);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_CORE_AHB_CBCR);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_CPAS_AHB_CBCR);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_CAMNOC_AXI_CBCR);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_CCI_1_CBCR);

    // 2. Shared rails + PM8008 L1/L5 for front OV8856
    (void)cam_rpmh_vrm_vote("ldoc1", 1800u, true);
    (void)cam_rpmh_vrm_vote("smpc8", 1352u, true);
    (void)cam_rpmh_vrm_vote("ldoa9", 1200u, true);
    (void)cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u, ENUMA_CAM_TLMM_PULL_UP, ENUMA_CAM_TLMM_DRV_2MA, true, true);
    IODelay(2000u);

    struct pm8008_i2c_ops pm_ops = {
        &g_cam.pm8008_bus, pm8008_cb_write, pm8008_cb_read, pm8008_cb_set_en, cam_delay_us,
    };
    struct pm8008_dev pm_dev = {};
    bool pm_ok = (pm8008_init(&pm_dev, &pm_ops) == PM8008_OK);
    if (pm_ok) {
        (void)pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO1, 1200u, nullptr);
        (void)pm8008_ldo_enable(&pm_dev, PM8008_LDO1);
        (void)pm8008_ldo_set_voltage_mv(&pm_dev, PM8008_LDO5, 2800u, nullptr);
        (void)pm8008_ldo_enable(&pm_dev, PM8008_LDO5);
    }
    (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_MCLK_GPIO, 1u, ENUMA_CAM_TLMM_PULL_NONE, 1u, false, false);
    (void)cam_branch_on(camcc, ENUMA_CAMCC_MCLK_CBCR(3u));
    IODelay(3000u);
    (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_RESET_GPIO, 0u, ENUMA_CAM_TLMM_PULL_NONE, ENUMA_CAM_TLMM_DRV_2MA, true, true);
    IODelay(15000u);

    // 3. PLL0 + Phase 2 branches
    static const uint32_t kBranches[7] = {
        ENUMA_CAMCC_CSIPHY4_CBCR, ENUMA_CAMCC_CSI4PHYTIMER_CBCR,
        ENUMA_CAMCC_IFE_LITE_AHB_CBCR, ENUMA_CAMCC_IFE_LITE_AXI_CBCR,
        ENUMA_CAMCC_IFE_LITE_CBCR, ENUMA_CAMCC_IFE_LITE_CSID_CBCR,
        ENUMA_CAMCC_IFE_LITE_CPHY_CBCR,
    };
    bool pll_ok = cam_pll0_on(camcc) &&
                  cam_root_set(camcc, ENUMA_CAMCC_CPHY_RX_RCG, 3u, 1u) &&
                  cam_root_set(camcc, ENUMA_CAMCC_CSI4PHYTIMER_RCG, 2u, 3u) &&
                  cam_root_set(camcc, ENUMA_CAMCC_IFE_LITE_RCG, 3u, 1u) &&
                  cam_root_set(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG, 3u, 1u) &&
                  cam_root_set(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG, 3u, 1u);
    if (pll_ok) {
        for (uint32_t br : kBranches) {
            if (!cam_branch_on(camcc, br)) { pll_ok = false; break; }
        }
    }

    // 4. Map CSIPHY4, CSID-lite0, IFE-lite0, and full 16 MiB frame pool
    volatile uint32_t *phy4 = nullptr, *csid = nullptr, *ife = nullptr, *frames = nullptr;
    IOMemoryMap *phy4_map = pll_ok ? map_phys_window(SM8250_CSIPHY4_PHYS, SM8250_CSIPHY_SIZE, &phy4) : nullptr;
    IOMemoryMap *csid_map = pll_ok ? map_phys_window(SM8250_CSID_LITE0_PHYS, SM8250_CSID_LITE0_SIZE, &csid) : nullptr;
    IOMemoryMap *ife_map  = pll_ok ? map_phys_window(SM8250_IFE_LITE0_PHYS, SM8250_IFE_LITE0_SIZE, &ife) : nullptr;
    IOMemoryMap *frm_map  = pll_ok ? map_phys_window(ENUMA_CAM_FRAME_PA, ENUMA_CAMERA_FRAME_POOL_BYTES, &frames) : nullptr;

    struct sm8250_mmio_ops cci1_io = { const_cast<uint32_t *>(g_cam.win.cci1), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
    struct sm8250_cci cci1 = {};
    bool cci_ok = (sm8250_cci_init(&cci1, 1u, &cci1_io) == CAMSS_OK);
    if (cci_ok) {
        volatile uint32_t *base = g_cam.win.cci1;
        base[CCI_I2C_M_SCL_CTL(1u) / 4u]   = (78u << 16) | 114u;
        base[CCI_I2C_M_SDA_CTL_0(1u) / 4u] = (28u << 16) | 28u;
        base[CCI_I2C_M_SDA_CTL_1(1u) / 4u] = (10u << 16) | 77u;
        base[CCI_I2C_M_SDA_CTL_2(1u) / 4u] = 118u;
        base[CCI_I2C_M_MISC_CTL(1u) / 4u]  = (0u << 8) | (6u << 4) | 1u;
        cam_dsb();
    }

    CamSmmuState smmu = {};
    bool smmu_routed = false;
    if (pll_ok && pm_ok && cci_ok && phy4_map && csid_map && ife_map && frm_map) {
        // Short AppsSmmuLock window ONLY for SMR/S2CR/CB programming (never held during streaming!)
        {
            AppsSmmuLock smmuGuard;
            smmu_routed = (cam_smmu_route_ife(smmu) >= 0);
        }
        if (smmu_routed) {
            struct sm8250_mmio_ops phy_io = { const_cast<uint32_t *>(phy4), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
            struct sm8250_mmio_ops csid_io = { const_cast<uint32_t *>(csid), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
            struct sm8250_mmio_ops ife_io = { const_cast<uint32_t *>(ife), cam_mmio_rd32, cam_mmio_wr32, cam_delay_us };
            struct sm8250_csiphy phy = {};
            struct sm8250_csiphy_cfg phy_cfg = { SM8250_CSIPHY_DPHY, OV8856_MODE_LANES, OV8856_MODE_LINK_MHZ, 0u };
            struct sm8250_camss_rdi_pipe pipe = {};
            struct sm8250_rdi_format fmt = {
                OV8856_MODE_WIDTH, OV8856_MODE_HEIGHT, MIPI_CSI2_DT_RAW10, 0u, 4u,
                OV8856_MODE_LANES, SM8250_CSIPHY_DPHY
            };
            const uint32_t stride = sm8250_raw10_stride_bytes(OV8856_MODE_WIDTH);
            const uint32_t lines = OV8856_MODE_HEIGHT;
            const uint64_t iovas[SM8250_CAMSS_RING_FRAMES] = {
                ENUMA_CAM_FRAME_PA,
                ENUMA_CAM_FRAME_PA + ENUMA_CAMERA_SLOT_BYTES,
                ENUMA_CAM_FRAME_PA + 2u * ENUMA_CAMERA_SLOT_BYTES,
                ENUMA_CAM_FRAME_PA + 3u * ENUMA_CAMERA_SLOT_BYTES,
            };
            int rc = sm8250_csiphy_init(&phy, 4u, &phy_io, &phy_cfg);
            if (rc == CAMSS_OK) rc = sm8250_rdi_pipe_init(&pipe, &csid_io, &ife_io);
            if (rc == CAMSS_OK) rc = sm8250_rdi_ring_bind(&pipe, &fmt, iovas, stride * lines);
            if (rc == CAMSS_OK) rc = sm8250_rdi_pipe_start(&pipe);
            if (rc == CAMSS_OK) {
                rc = sm8250_cci_write_table(
                    &cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT, SM8250_CCI_DATA_8BIT,
                    k_ov8856_1640x1232_2lane,
                    sizeof(k_ov8856_1640x1232_2lane) / sizeof(k_ov8856_1640x1232_2lane[0]));
            }
            if (rc == CAMSS_OK) {
                rc = sm8250_cci_write_reg(&cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                          OV8856_REG_STREAM_CTRL, SM8250_CCI_DATA_8BIT, 1u);
            }
            if (rc == CAMSS_OK) {
                uint32_t cur_exp = 0x0400u;
                uint32_t cur_gain = 0x0100u;
                ctl->exposure = cur_exp;
                ctl->gain = cur_gain;
                ctl->state = EnumaCameraStreaming;
                enuma_cam_c5_diag[2] = EnumaCameraStreaming;

                uint32_t consec_to = 0u;
                uint32_t cur_slot = 0u;
                uint32_t seq = 0u;
                /* #22: Keep WM0 continuously enabled and double-buffer next_slot on FRAME_DONE
                 * to eliminate mid-frame DMA restarts (horizontal banding) and skipped VBLANKs. */
                ctl->writing = cur_slot;
                ife[IFE_LITE_BUS_WR_IRQ_CLEAR0 / 4u] = 0xFFFFFFFFu;
                ife[IFE_LITE_BUS_WR_IRQ_CMD / 4u]    = 1u;
                ife[IFE_LITE_WM0_IMAGE_ADDR / 4u]    = static_cast<uint32_t>(iovas[cur_slot] & 0xFFFFFFFFu);
                ife[IFE_LITE_WM0_CFG / 4u]           = IFE_LITE_WM0_CFG_EN;
                ife[IFE_LITE_WM0_REG_UPDATE / 4u]    = 1u;
                cam_dsb();

                while (__atomic_load_n(&g_c5_stop_req, __ATOMIC_ACQUIRE) == 0u) {
                    bool done = false;
                    for (unsigned t = 0u; t < 160u; ++t) {
                        if (__atomic_load_n(&g_c5_stop_req, __ATOMIC_ACQUIRE) != 0u) break;
                        IOSleep(1u);
                        uint32_t birq = ife[IFE_LITE_BUS_WR_IRQ_STATUS0 / 4u];
                        if (birq != 0u) {
                            ife[IFE_LITE_BUS_WR_IRQ_CLEAR0 / 4u] = birq;
                            ife[IFE_LITE_BUS_WR_IRQ_CMD / 4u] = 1u;
                            cam_dsb();
                        }
                        if ((birq & IFE_LITE_IRQ_WM0_FRAME_DONE) != 0u) {
                            done = true;
                            break;
                        }
                    }
                    if (!done) {
                        if (__atomic_load_n(&g_c5_stop_req, __ATOMIC_ACQUIRE) != 0u) break;
                        ctl->timeouts = ctl->timeouts + 1u;
                        if (++consec_to >= 10u) {
                            ctl->error = -1;
                            ctl->state = EnumaCameraFailed;
                            enuma_cam_c5_diag[2] = EnumaCameraFailed;
                            break;
                        }
                        ife[IFE_LITE_WM0_IMAGE_ADDR / 4u] = static_cast<uint32_t>(iovas[cur_slot] & 0xFFFFFFFFu);
                        ife[IFE_LITE_WM0_REG_UPDATE / 4u] = 1u;
                        cam_dsb();
                        continue;
                    }
                    consec_to = 0u;
                    uint32_t next_slot = enuma_cam_ring_pick_next_slot(ENUMA_CAMERA_MAX_BUFFERS, cur_slot, ctl->reading);
                    if (next_slot >= ENUMA_CAMERA_MAX_BUFFERS) {
                        next_slot = cur_slot;
                    }
                    /* Arm next_slot immediately so hardware latches it cleanly at the next SOF. */
                    ife[IFE_LITE_WM0_IMAGE_ADDR / 4u] = static_cast<uint32_t>(iovas[next_slot] & 0xFFFFFFFFu);
                    ife[IFE_LITE_WM0_REG_UPDATE / 4u] = 1u;
                    cam_dsb();

                    ctl->latest = cur_slot;
                    ctl->timestamp = mach_absolute_time();
                    cam_dsb();
                    ++seq;
                    ctl->seq = seq;
                    enuma_cam_c5_diag[3] = seq;
                    ctl->writing = next_slot;

                    // #22: Coupled exposure + analog gain AE every 4 frames (exp clamped below VTS 0x05EA)
                    if ((seq & 3u) == 0u) {
                        const volatile uint8_t *fb = reinterpret_cast<const volatile uint8_t *>(frames) +
                                                     cur_slot * ENUMA_CAMERA_SLOT_BYTES;
                        const uint32_t ae_stride = stride;
                        uint32_t sum = 0u, cnt = 0u;
                        for (uint32_t y = 64u; y < lines; y += 64u) {
                            for (uint32_t x = 64u; x < OV8856_MODE_WIDTH; x += 64u) {
                                sum += fb[y * ae_stride + (x / 4u) * 5u + (x % 4u)];
                                ++cnt;
                            }
                        }
                        uint32_t mean = cnt ? (sum / cnt) : 0u;
                        ctl->mean = mean;
                        uint32_t m_exp = ctl->manual_exposure;
                        uint32_t m_gain = ctl->manual_gain;
                        if (m_exp != 0u || m_gain != 0u) {
                            cam_ov8856_apply_exposure(&cci1, m_exp ? m_exp : cur_exp, m_gain ? m_gain : cur_gain);
                            ctl->exposure = m_exp ? m_exp : cur_exp;
                            ctl->gain = m_gain ? m_gain : cur_gain;
                        } else if (enuma_cam_ae_step(mean, 0x0040u, 0x05E0u, 0x0080u, 0x0600u, &cur_exp, &cur_gain)) {
                            cam_ov8856_apply_exposure(&cci1, cur_exp, cur_gain);
                            ctl->exposure = cur_exp;
                            ctl->gain = cur_gain;
                        }
                    }
                    cur_slot = next_slot;
                }
                ife[IFE_LITE_WM0_CFG / 4u] = 0u;
                cam_dsb();
            } else {
                ctl->error = rc;
                ctl->state = EnumaCameraFailed;
                enuma_cam_c5_diag[2] = EnumaCameraFailed;
            }
            // Reverse stop sensor & CAMSS pipe
            (void)sm8250_cci_write_reg(&cci1, 1u, OV8856_I2C_ADDR7, SM8250_CCI_ADDR_16BIT,
                                       OV8856_REG_STREAM_CTRL, SM8250_CCI_DATA_8BIT, 0u);
            IOSleep(20u);
            (void)sm8250_rdi_pipe_stop(&pipe);
            (void)sm8250_csiphy_deinit(&phy);
        } else {
            ctl->error = -5;
            ctl->state = EnumaCameraFailed;
            enuma_cam_c5_diag[2] = EnumaCameraFailed;
        }
    } else {
        ctl->error = -4;
        ctl->state = EnumaCameraFailed;
        enuma_cam_c5_diag[2] = EnumaCameraFailed;
    }

    // Strict reverse SMMU unroute (short lock window)
    if (smmu_routed) {
        AppsSmmuLock smmuGuard;
        uint32_t fsr = cam_smmu_unroute_ife(smmu);
        enuma_cam_cap_diag[11] = (enuma_cam_cap_diag[11] & 0x00FFFFFFu) | ((fsr & 0xFFu) << 24);
    }

    if (frm_map)  frm_map->release();
    if (ife_map)  ife_map->release();
    if (csid_map) csid_map->release();
    if (phy4_map) phy4_map->release();

    // Reverse power-down clocks, PLL0, GDSC, PM8008, GPIO 76, RPMh votes
    for (uint32_t b2 : kBranches) cam_branch_off(camcc, b2);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CAMNOC_AXI_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_CSID_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_IFE_LITE_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CSI4PHYTIMER_RCG);
    (void)cam_root_xo(camcc, ENUMA_CAMCC_CPHY_RX_RCG);
    cam_pll0_off(camcc);

    (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_RESET_GPIO, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
    cam_branch_off(camcc, ENUMA_CAMCC_MCLK_CBCR(3u));
    (void)cam_tlmm_config_pin(ENUMA_CAM_FRONT_MCLK_GPIO, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
    if (pm_ok) {
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO5);
        (void)pm8008_ldo_disable(&pm_dev, PM8008_LDO1);
        (void)pm8008_disable_all(&pm_dev);
    }
    (void)cam_tlmm_config_pin(PM8008_GPIO_ENABLE, 0u, ENUMA_CAM_TLMM_PULL_DOWN, ENUMA_CAM_TLMM_DRV_2MA, true, false);
    cam_branch_off(camcc, ENUMA_CAMCC_CCI_1_CBCR);
    (void)cam_rpmh_vrm_vote("ldoa9", 1200u, false);
    (void)cam_rpmh_vrm_vote("smpc8", 1352u, false);
    (void)cam_rpmh_vrm_vote("ldoc1", 1800u, false);

    ctl->writing = ENUMA_CAMERA_NONE;
    if (ctl->state != EnumaCameraFailed) {
        ctl->state = EnumaCameraStopped;
        enuma_cam_c5_diag[2] = EnumaCameraStopped;
    }
    __atomic_store_n(&g_c5_running, 0u, __ATOMIC_RELEASE);
}

static void enuma_camera_c5_init_and_publish(void)
{
    if (__atomic_load_n(&g_c5_service_published, __ATOMIC_ACQUIRE) != 0u) {
        return;
    }
    g_c5_ctl_desc = IOBufferMemoryDescriptor::withOptions(
        kIODirectionInOut | kIOMemoryKernelUserShared, 4096u, 4096u);
    if (!g_c5_ctl_desc) {
        enuma_cam_c5_diag[0] = static_cast<uint32_t>(-10);
        return;
    }
    g_c5_ctl = static_cast<EnumaCameraControl *>(g_c5_ctl_desc->getBytesNoCopy());
    memset(g_c5_ctl, 0, sizeof(*g_c5_ctl));
    g_c5_ctl->magic = ENUMA_CAMERA_MAGIC;
    g_c5_ctl->version = ENUMA_CAMERA_VERSION;
    g_c5_ctl->state = EnumaCameraIdle;
    g_c5_ctl->width = ENUMA_CAMERA_FRONT_WIDTH;
    g_c5_ctl->height = ENUMA_CAMERA_FRONT_HEIGHT;
    g_c5_ctl->stride = sm8250_raw10_stride_bytes(OV8856_MODE_WIDTH); // 2064 B = align16(2050)
    g_c5_ctl->bayer_order = ENUMA_CAM_BAYER_GRBG; /* #22: verified by front skin/blue swap + 0x422e3242 */
    g_c5_ctl->data_type = ENUMA_CAMERA_DT_RAW10;
    g_c5_ctl->buffers = ENUMA_CAMERA_MAX_BUFFERS;
    for (uint32_t i = 0u; i < ENUMA_CAMERA_MAX_BUFFERS; ++i) {
        g_c5_ctl->buffer_offset[i] = i * ENUMA_CAMERA_SLOT_BYTES;
    }
    g_c5_ctl->latest = ENUMA_CAMERA_NONE;
    g_c5_ctl->writing = ENUMA_CAMERA_NONE;
    g_c5_ctl->reading = ENUMA_CAMERA_NONE;
    g_c5_ctl->frame_bytes = ENUMA_CAMERA_FRAME_POOL_BYTES;

    g_c5_frm_desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(ENUMA_CAM_FRAME_PA),
        static_cast<IOByteCount>(ENUMA_CAMERA_FRAME_POOL_BYTES),
        kIODirectionInOut);
    if (!g_c5_frm_desc) {
        enuma_cam_c5_diag[0] = static_cast<uint32_t>(-11);
        return;
    }

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        enuma_cam_c5_diag[0] = static_cast<uint32_t>(-12);
        return;
    }
    enuma_camera_service_static_init();
    if (OSMetaClass::postModLoad(handle) != KERN_SUCCESS) {
        enuma_cam_c5_diag[0] = static_cast<uint32_t>(-13);
        return;
    }
    enuma_camera_service_start();
    __atomic_store_n(&g_c5_service_published, 1u, __ATOMIC_RELEASE);
}

extern "C" IOMemoryDescriptor *enuma_camera_memory(uint32_t type)
{
    IOMemoryDescriptor *d = nullptr;
    if (type == EnumaCameraMemoryControl) d = g_c5_ctl_desc;
    else if (type == EnumaCameraMemoryFrames) d = g_c5_frm_desc;
    if (d) d->retain();
    return d;
}

extern "C" int enuma_camera_request(uint32_t selector, uint32_t a, uint32_t b)
{
    static volatile uint32_t s_stream_owner = 0u;
    if (!g_c5_ctl) return -1;
    switch (selector) {
    case EnumaCameraStart: {
        const uint32_t cam_slot = (a <= 1u) ? a : 0u;
        const uint32_t owner = b;
        c5_lock();
        if (__atomic_load_n(&g_c5_running, __ATOMIC_ACQUIRE) != 0u) {
            if (g_c5_ctl->active_camera != cam_slot) {
                __atomic_store_n(&g_c5_stop_req, 1u, __ATOMIC_RELEASE);
                c5_unlock();
                for (unsigned w = 0u; w < 200u && __atomic_load_n(&g_c5_running, __ATOMIC_ACQUIRE) != 0u; ++w) {
                    IOSleep(10u);
                }
                c5_lock();
                if (__atomic_load_n(&g_c5_running, __ATOMIC_ACQUIRE) != 0u) {
                    c5_unlock();
                    return 1; /* timed out waiting for old slot to stop */
                }
            } else {
                c5_unlock();
                return 1; /* busy */
            }
        }
        g_c5_ctl->active_camera = cam_slot;
        __atomic_store_n(&s_stream_owner, owner, __ATOMIC_RELEASE);
        __atomic_store_n(&g_c5_stop_req, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_c5_running, 1u, __ATOMIC_RELEASE);
        c5_unlock();
        thread_t t = nullptr;
        if (kernel_thread_start(cam_stream_worker, nullptr, &t) == KERN_SUCCESS && t) {
            thread_deallocate(t);
            return 0;
        }
        __atomic_store_n(&s_stream_owner, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_c5_running, 0u, __ATOMIC_RELEASE);
        return -1;
    }
    case EnumaCameraStop: {
        const uint32_t cur_owner = __atomic_load_n(&s_stream_owner, __ATOMIC_ACQUIRE);
        if (a != 0u && cur_owner != 0u && a != cur_owner) {
            return 1; /* reject stop from non-owner client */
        }
        __atomic_store_n(&g_c5_stop_req, 1u, __ATOMIC_RELEASE);
        for (unsigned w = 0u; w < 200u && __atomic_load_n(&g_c5_running, __ATOMIC_ACQUIRE) != 0u; ++w) {
            IOSleep(10u);
        }
        if (__atomic_load_n(&g_c5_running, __ATOMIC_ACQUIRE) != 0u) {
            return 1;
        }
        __atomic_store_n(&s_stream_owner, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    case EnumaCameraSetExposure:
        g_c5_ctl->manual_exposure = a;
        g_c5_ctl->manual_gain = b;
        return 0;
    case EnumaCameraReport:
        if (a < 8u) {
            g_c5_ctl->report[a] = b;
            enuma_cam_c5_diag[4u + a] = b;
        } else if (a < 12u) {
            g_c5_ctl->parsed_diag[a - 8u] = b;
            enuma_cam_c5_diag[4u + a] = b;
        }
        return 0;
    default:
        return -1;
    }
}

extern "C" void enuma_camera_on_sleep(void)
{
    __atomic_store_n(&g_c5_stop_req, 1u, __ATOMIC_RELEASE);
}

}  // namespace

static void publish_isp_presence_node(void)
{
    IORegistryEntry *existing = IORegistryEntry::fromPath("/arm-io/isp", gIODTPlane);
    if (existing != nullptr) {
        existing->release();
        return;
    }
    IORegistryEntry *armIo = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (armIo == nullptr) {
        IOLog("enuma-cam: /arm-io missing, skipping /arm-io/isp\n");
        return;
    }
    IOService *isp = OSTypeAlloc(IOService);
    if (isp == nullptr || !isp->init()) {
        if (isp != nullptr) isp->release();
        armIo->release();
        return;
    }
    isp->setName("isp");
    isp->setName("isp", gIODTPlane);
    const uint32_t one = 1u;
    OSData *oneData = OSData::withBytes(&one, sizeof(one));
    if (oneData != nullptr) {
        isp->setProperty("camera-front", oneData);
        oneData->release();
    }
    if (isp->attachToParent(armIo, gIODTPlane)) {
        IOLog("enuma-cam: published /arm-io/isp camera-front=1\n");
    } else {
        IOLog("enuma-cam: failed to attach /arm-io/isp\n");
    }
    isp->release();
    armIo->release();
}

extern "C" void enuma_camera_start(void)
{
    static bool started = false;
    if (started) return;

    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("enuma-camera", &mode, sizeof(mode)) || mode < 2u) {
        return;
    }

    started = true;
    publish_isp_presence_node();
    thread_t thread = nullptr;
    if (kernel_thread_start(camera_probe_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    }
}
