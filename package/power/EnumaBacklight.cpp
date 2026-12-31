// SPDX-License-Identifier: BSD-2-Clause-Patent
// KTZ8866 backlight driver (EnumaBacklight) for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Hardware: ktz8866 @ 0x11 on i2c@a8c000 (QUPv3 wrap1 SE3 / qup11, GPIO 60-61), bl-max-level = 0x7ff.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/mach_time.h>
#include <stdint.h>

extern "C" {
#include "EnumaGeniI2c.h"
}

#define ENUMA_BL_I2C_PHYS       0x00A8C000ULL
#define ENUMA_BL_I2C_SIZE       0x00004000ULL
#define ENUMA_BL_QUP_WRAP       1u
#define ENUMA_BL_QUP_SE         3u

#define KTZ8866_I2C_ADDR        0x11u
#define KTZ8866_REG_BL_CFG1     0x02u
#define KTZ8866_REG_BL_CFG2     0x03u
#define KTZ8866_REG_BL_LSB      0x04u
#define KTZ8866_REG_BL_MSB      0x05u
#define KTZ8866_REG_BL_EN       0x08u
#define KTZ8866_REG_FULL_CUR    0x15u
#define KTZ8866_BL_EN_BIT       (1u << 6)

#define ENUMA_BL_MIN_LEVEL      2u      // matches stock fdt-live.dts min-level = 2
#define ENUMA_BL_MAX_LEVEL      0x7FFu  // 2047
#define ENUMA_BL_INIT_LEVEL     0x19Au  // 410
#define ENUMA_BL_MIN_NITS       2u
#define ENUMA_BL_MID_NITS       115u
#define ENUMA_BL_MAX_NITS       420u    // stock fdt-live.dts peak-brightness = 420.0 nits
#define ENUMA_BL_FADE_STEP_MS   16u

// [0]=cfg1, [1]=cfg2, [2]=full_cur, [3]=hw_lvl,
// [4]=setProperties_calls, [5]=last_goal, [6]=last_fade_ms, [7]=bl_ctrl_calls
extern "C" volatile uint32_t enuma_bl_diag[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
// [0]=wake_cnt, [1]=last_uptime_ms, [2]=last_goal, [3]=last_ms
extern "C" volatile uint32_t enuma_bl_wake_diag[4] = {0u, 0u, 0u, 0u};
// 8-entry history ring: [idx] = {uptime_ms, kind (1=init_hw,2=nits,3=brt,4=ctrl,5=setPower), raw, goal}
extern "C" volatile uint32_t enuma_bl_hist[8][4] = {};
extern "C" volatile uint32_t enuma_bl_hist_cnt = 0u;
extern "C" void native_legacy_blank_display(void) __attribute__((weak_import));
extern "C" void sheng_display_standby_notify(bool standby) __attribute__((weak_import));

static uint32_t bl_uptime_ms()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return static_cast<uint32_t>(ns / NSEC_PER_MSEC);
}

static inline void bl_hist_record(uint32_t kind, uint32_t raw, uint32_t goal)
{
    const uint32_t idx = __atomic_fetch_add(&enuma_bl_hist_cnt, 1u, __ATOMIC_RELAXED) & 7u;
    enuma_bl_hist[idx][0] = bl_uptime_ms();
    enuma_bl_hist[idx][1] = kind;
    enuma_bl_hist[idx][2] = raw;
    enuma_bl_hist[idx][3] = goal;
}

class EnumaBacklight;
static const OSMetaClass *gAppleClass = nullptr;
static bool gImpersonating = false;
static EnumaBacklight *gActiveBacklight = nullptr;

static uint32_t bl_mmio_rd(void *ctx, uint32_t reg)
{
    return static_cast<volatile uint32_t *>(ctx)[reg / 4u];
}

static void bl_mmio_wr(void *ctx, uint32_t reg, uint32_t val)
{
    static_cast<volatile uint32_t *>(ctx)[reg / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void bl_delay_us(void *, unsigned us)
{
    IODelay(us);
}

// #55: Lifted perceptual curve mapped to 2..420 nits (fixed 16.16):
// Raises 10%-40% brightness (10% ~20, 20% ~43, 30% ~69, 40% ~96 nits) and aligns
// 50% (~118 nits) with ENUMA_BL_MID_NITS (115 nits). Verified KTZ8866 cfg1=0x33 linear mode.
static const int32_t kCieLstarNitsFx16[20] = {
    0x00020000, 0x000a0000, 0x00140000, 0x001f0000, 0x002b0000,
    0x00380000, 0x00450000, 0x00520000, 0x00600000, 0x006e0000,
    0x007e0000, 0x00900000, 0x00a60000, 0x00c00000, 0x00de0000,
    0x01000000, 0x01250000, 0x014d0000, 0x01770000, 0x01a40000,
};

static uint32_t levelForNits(int32_t fixed)
{
    if (fixed <= 0)
        return 0u;
    if (fixed <= kCieLstarNitsFx16[0])
        return ENUMA_BL_MIN_LEVEL;
    if (fixed >= kCieLstarNitsFx16[19])
        return ENUMA_BL_MAX_LEVEL;
    for (uint32_t i = 0u; i < 19u; ++i) {
        const int32_t lo = kCieLstarNitsFx16[i];
        const int32_t hi = kCieLstarNitsFx16[i + 1u];
        if (fixed <= hi) {
            const uint64_t span = static_cast<uint64_t>(hi - lo);
            const uint64_t frac_q16 = span ? ((static_cast<uint64_t>(fixed - lo) << 16) / span) : 0ULL;
            const uint64_t pos_q16 = (static_cast<uint64_t>(i) << 16) + frac_q16;
            uint32_t level = static_cast<uint32_t>(
                (pos_q16 * ENUMA_BL_MAX_LEVEL + (19ULL << 15)) / (19ULL << 16));
            if (level < ENUMA_BL_MIN_LEVEL)
                level = ENUMA_BL_MIN_LEVEL;
            if (level > ENUMA_BL_MAX_LEVEL)
                level = ENUMA_BL_MAX_LEVEL;
            return level;
        }
    }
    return ENUMA_BL_MAX_LEVEL;
}

static uint32_t milliNitsForLevel(uint32_t value)
{
    if (value == 0u)
        return 0u;
    if (value >= ENUMA_BL_MAX_LEVEL)
        return ENUMA_BL_MAX_NITS * 1000u;
    const uint64_t pos_q16 = (static_cast<uint64_t>(value) * (19ULL << 16)) / ENUMA_BL_MAX_LEVEL;
    uint32_t idx = static_cast<uint32_t>(pos_q16 >> 16);
    if (idx >= 19u)
        idx = 18u;
    const uint64_t frac_q16 = pos_q16 - (static_cast<uint64_t>(idx) << 16);
    const int64_t lo = kCieLstarNitsFx16[idx];
    const int64_t hi = kCieLstarNitsFx16[idx + 1u];
    const uint64_t fx16 = static_cast<uint64_t>(lo + (((hi - lo) * static_cast<int64_t>(frac_q16)) >> 16));
    uint32_t milli = static_cast<uint32_t>((fx16 * 1000ULL + 32768ULL) >> 16);
    if (milli < ENUMA_BL_MIN_NITS * 1000u)
        milli = ENUMA_BL_MIN_NITS * 1000u;
    if (milli > ENUMA_BL_MAX_NITS * 1000u)
        milli = ENUMA_BL_MAX_NITS * 1000u;
    return milli;
}

static OSDictionary *makeParamEntry(uint32_t minVal, uint32_t maxVal, uint32_t curVal)
{
    OSDictionary *entry = OSDictionary::withCapacity(3);
    if (!entry) return nullptr;
    OSNumber *nMin = OSNumber::withNumber(minVal, 32);
    OSNumber *nMax = OSNumber::withNumber(maxVal, 32);
    OSNumber *nVal = OSNumber::withNumber(curVal, 32);
    if (nMin) { entry->setObject("min", nMin); nMin->release(); }
    if (nMax) { entry->setObject("max", nMax); nMax->release(); }
    if (nVal) { entry->setObject("value", nVal); nVal->release(); }
    return entry;
}

class EnumaBacklight : public IOService {
    OSDeclareDefaultStructors(EnumaBacklight)

private:
    IOMemoryDescriptor *m_seDesc = nullptr;
    IOMemoryMap *m_seMap = nullptr;
    struct enuma_geni_i2c m_i2c = {};
    bool m_i2cReady = false;
    bool m_hwSynced = false;
    bool m_blEnabled = true;
    volatile uint32_t m_stopWorker = 0u;
    uint32_t m_hwLevel = ENUMA_BL_INIT_LEVEL;
    volatile uint32_t m_userTargetLevel = ENUMA_BL_INIT_LEVEL;
    volatile uint32_t m_powerOn = 1u;
    volatile uint32_t m_lastWakeMs = 0u;
    volatile uint32_t m_reqSeq = 0u;
    volatile uint32_t m_reqMs = 0u;
    uint32_t m_publishedLevel = 0xFFFFFFFFu;
    uint8_t  m_blEnReg = 0x7Fu;
    uint32_t m_fadeFrom = ENUMA_BL_INIT_LEVEL;
    uint32_t m_fadeTo = ENUMA_BL_INIT_LEVEL;
    uint64_t m_fadeStart = 0;
    uint64_t m_fadePeriod = 0;
    bool     m_fading = false;

    bool impersonate();
    void publishCalibration();
    void publishDisplayParameters(uint32_t value);
    bool hwSetBlEnable(bool enable);
    bool hwSetBrightness(uint32_t level);
    bool initHardware();
    void beginFade(uint32_t goal, uint32_t milliseconds);
    void stepFade();
    void recordWakeDiag(uint32_t goal, uint32_t milliseconds);
    void scheduleLevel(uint32_t goal, uint32_t milliseconds);
    static void workerLoop(void *arg, wait_result_t);

public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual IOReturn setProperties(OSObject *properties) override;
    void setPower(bool on, uint32_t milliseconds = 0u);
};

// Present the service as AppleARMBacklight via getMetaClass() so IOObjectConformsTo()
// and backboardd's sandbox profile match without colliding at OSMetaClass registration.
EnumaBacklight::MetaClass EnumaBacklight::gMetaClass;
const OSMetaClass * const EnumaBacklight::metaClass = &EnumaBacklight::gMetaClass;
const OSMetaClass * const EnumaBacklight::superClass = &IOService::gMetaClass;
EnumaBacklight::EnumaBacklight(const OSMetaClass *meta) : IOService(meta) {}
EnumaBacklight::~EnumaBacklight() {}
const OSMetaClass *EnumaBacklight::getMetaClass() const
{
    return (__atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleClass)
               ? gAppleClass
               : &gMetaClass;
}
OSMetaClassConstructorInit(EnumaBacklight, IOService, )
OSDefineDefaultStructors(EnumaBacklight, IOService)

bool EnumaBacklight::impersonate()
{
    const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
    gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!gAppleClass)
        return false;
    __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
    return true;
}

void EnumaBacklight::publishCalibration()
{
    if (OSData *marketing = OSData::withBytes(kCieLstarNitsFx16, sizeof(kCieLstarNitsFx16))) {
        setProperty("backlight-marketing-table", marketing);
        marketing->release();
    }
    // Keep iPadOS 17.7.11 CoreBrightness calibration schema (validated on 532b36cf);
    // removing the 4 mA/scale keys or changing Lmin/LmidProduct types stalls backboardd before first swap.
    const struct {
        const char *key;
        int32_t fx16;
    } products[] = {
        { "LminProduct", static_cast<int32_t>(ENUMA_BL_MIN_NITS << 16) },
        { "LmidProduct", static_cast<int32_t>(ENUMA_BL_MID_NITS << 16) },
        { "LmaxProduct", static_cast<int32_t>(ENUMA_BL_MAX_NITS << 16) },
    };
    for (const auto &product : products) {
        if (OSData *val = OSData::withBytes(&product.fx16, sizeof(product.fx16))) {
            setProperty(product.key, val);
            val->release();
        }
    }
    OSDictionary *calibration = OSDictionary::withCapacity(10);
    if (!calibration)
        return;
    const struct {
        const char *key;
        uint32_t val;
    } fields[] = {
        { "lMinProduct",                ENUMA_BL_MIN_NITS },
        { "lMidProduct",                ENUMA_BL_MID_NITS },
        { "lMaxProduct",                ENUMA_BL_MAX_NITS },
        { "lMinPanel",                  ENUMA_BL_MIN_NITS },
        { "lMidPanel",                  ENUMA_BL_MID_NITS },
        { "lMaxPanel",                  ENUMA_BL_MAX_NITS },
        { "current-for-max-backlight",  20u },
        { "current-for-mid-backlight",  10u },
        { "hardware-max-current-limit", 25u },
        { "milliAmps2NitsScaleFactor",  1u },
    };
    for (const auto &field : fields) {
        if (OSNumber *num = OSNumber::withNumber(static_cast<uint64_t>(field.val) << 16, 32)) {
            calibration->setObject(field.key, num);
            num->release();
        }
    }
    setProperty("backlight-calibration-parameters", calibration);
    calibration->release();
}

void EnumaBacklight::publishDisplayParameters(uint32_t value)
{
    if (value > ENUMA_BL_MAX_LEVEL)
        value = ENUMA_BL_MAX_LEVEL;
    if (value == m_publishedLevel)
        return;
    m_publishedLevel = value;
    OSDictionary *params = OSDictionary::withCapacity(2);
    OSDictionary *brt = makeParamEntry(0u, ENUMA_BL_MAX_LEVEL, value);
    uint32_t curMilli = milliNitsForLevel(value);
    OSDictionary *milli = makeParamEntry(
        ENUMA_BL_MIN_NITS * 1000u, ENUMA_BL_MAX_NITS * 1000u, curMilli);
    if (params && brt && milli) {
        params->setObject("brightness", brt);
        params->setObject("BrightnessMilliNits", milli);
        setProperty("IODisplayParameters", params);
    }
    OSSafeReleaseNULL(brt);
    OSSafeReleaseNULL(milli);
    OSSafeReleaseNULL(params);
}

bool EnumaBacklight::hwSetBlEnable(bool enable)
{
    if (!m_i2cReady)
        return false;
    uint8_t next = enable
        ? static_cast<uint8_t>(m_blEnReg | KTZ8866_BL_EN_BIT)
        : 0x00u;
    if (enable != m_blEnabled) {
        if (enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_EN, next) != 0)
            return false;
    }
    m_blEnabled = enable;
    return true;
}

// #55: Concave hardware lift curve for KTZ8866 linear PWM (cfg1=0x33) applied ONLY at the
// register write boundary in hwSetBrightness(). Logical brightness (0..2047) stays untouched
// across m_hwLevel, m_userTargetLevel, IODisplayParameters, and BL_HIST so Control Center
// keeps zero rebound while 10%-40% physical brightness is lifted ~1.6x-2.2x.
static const uint32_t kLogicalToHwLevel[17] = {
    0u, 560u, 820u, 1010u, 1170u, 1300u, 1410u, 1510u, 1600u,
    1680u, 1750u, 1815u, 1875u, 1925u, 1970u, 2010u, 2047u,
};

static uint32_t hwLevelForLogical(uint32_t logical)
{
    if (logical == 0u) return 0u;
    if (logical >= ENUMA_BL_MAX_LEVEL) return ENUMA_BL_MAX_LEVEL;
    const uint32_t scaled = logical * 16u;
    uint32_t idx = scaled / ENUMA_BL_MAX_LEVEL;
    if (idx >= 16u) return ENUMA_BL_MAX_LEVEL;
    const uint32_t rem = scaled - idx * ENUMA_BL_MAX_LEVEL;
    const uint32_t lo = kLogicalToHwLevel[idx];
    const uint32_t hi = kLogicalToHwLevel[idx + 1u];
    uint32_t hw = lo + ((hi - lo) * rem + (ENUMA_BL_MAX_LEVEL / 2u)) / ENUMA_BL_MAX_LEVEL;
    if (hw < ENUMA_BL_MIN_LEVEL) hw = ENUMA_BL_MIN_LEVEL;
    if (hw > ENUMA_BL_MAX_LEVEL) hw = ENUMA_BL_MAX_LEVEL;
    return hw;
}

static uint32_t logicalForHwLevel(uint32_t hw)
{
    if (hw == 0u) return 0u;
    if (hw >= ENUMA_BL_MAX_LEVEL) return ENUMA_BL_MAX_LEVEL;
    for (uint32_t i = 0u; i < 16u; ++i) {
        const uint32_t lo = kLogicalToHwLevel[i];
        const uint32_t hi = kLogicalToHwLevel[i + 1u];
        if (hw <= hi) {
            const uint32_t span = hi - lo;
            const uint32_t num = (i * ENUMA_BL_MAX_LEVEL) +
                                 (span ? ((hw - lo) * ENUMA_BL_MAX_LEVEL + span / 2u) / span : 0u);
            uint32_t logical = (num + 8u) / 16u;
            if (logical < ENUMA_BL_MIN_LEVEL) logical = ENUMA_BL_MIN_LEVEL;
            if (logical > ENUMA_BL_MAX_LEVEL) logical = ENUMA_BL_MAX_LEVEL;
            return logical;
        }
    }
    return ENUMA_BL_MAX_LEVEL;
}

bool EnumaBacklight::hwSetBrightness(uint32_t level)
{
    if (!m_i2cReady) return false;
    if (level > ENUMA_BL_MAX_LEVEL) level = ENUMA_BL_MAX_LEVEL;
    if (level == 0u) {
        int rc0 = enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_LSB, 0u);
        int rc1 = enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_MSB, 0u);
        if (rc0 != 0 || rc1 != 0)
            return false;
        if (m_blEnabled && !hwSetBlEnable(false))
            return false;
        enuma_bl_diag[3] = 0u;
        return true;
    } else {
        if (level < ENUMA_BL_MIN_LEVEL)
            level = ENUMA_BL_MIN_LEVEL;
        // NEVER modify m_userTargetLevel here; fades pass intermediate dim values.
        const uint32_t hwLevel = hwLevelForLogical(level);
        uint8_t lsb = static_cast<uint8_t>(hwLevel & 0x07u);
        uint8_t msb = static_cast<uint8_t>((hwLevel >> 3) & 0xFFu);
        int rc0 = enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_LSB, lsb);
        int rc1 = enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_MSB, msb);
        if (rc0 != 0 || rc1 != 0)
            return false;
        if (!m_blEnabled && !hwSetBlEnable(true))
            return false;
        enuma_bl_diag[3] = level;
        return true;
    }
}

bool EnumaBacklight::initHardware()
{
    IOMemoryDescriptor *gccDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_GCC_BASE_PHYS, ENUMA_GCC_SIZE, kIODirectionInOut);
    IOMemoryMap *gccMap = gccDesc ? gccDesc->map(kIOMapInhibitCache) : nullptr;
    if (!gccMap) {
        OSSafeReleaseNULL(gccDesc);
        return false;
    }
    struct enuma_geni_io gcc = {
        reinterpret_cast<void *>(gccMap->getVirtualAddress()),
        bl_mmio_rd, bl_mmio_wr, bl_delay_us
    };
    int clk_rc = enuma_geni_i2c_enable_clocks(&gcc, ENUMA_BL_QUP_WRAP, ENUMA_BL_QUP_SE);
    OSSafeReleaseNULL(gccMap);
    OSSafeReleaseNULL(gccDesc);
    if (clk_rc != 0) {
        printf("enuma backlight: qup11 clocks failed rc=%d\n", clk_rc);
        return false;
    }

    m_seDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_BL_I2C_PHYS, ENUMA_BL_I2C_SIZE, kIODirectionInOut);
    m_seMap = m_seDesc ? m_seDesc->map(kIOMapInhibitCache) : nullptr;
    if (!m_seMap) {
        OSSafeReleaseNULL(m_seDesc);
        return false;
    }

    m_i2c.se.ctx = reinterpret_cast<void *>(m_seMap->getVirtualAddress());
    m_i2c.se.rd = bl_mmio_rd;
    m_i2c.se.wr = bl_mmio_wr;
    m_i2c.se.delay_us = bl_delay_us;
    m_i2c.poll_limit = 500u;

    int rc = enuma_geni_i2c_init(&m_i2c);
    if (rc != 0) {
        printf("enuma backlight: geni i2c init failed rc=%d\n", rc);
        return false;
    }

    // Probe current brightness and BL_EN from KTZ8866 if it ACKs; keep defaults otherwise.
    uint8_t lsb = 0u, msb = 0u, bl_en = 0u;
    if (enuma_geni_i2c_reg_read(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_LSB, &lsb, 1u) == 0 &&
        enuma_geni_i2c_reg_read(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_MSB, &msb, 1u) == 0) {
        uint32_t cur_hw = (static_cast<uint32_t>(msb) << 3) | (lsb & 0x07u);
        uint32_t cur = (cur_hw > 0u && cur_hw <= ENUMA_BL_MAX_LEVEL) ? logicalForHwLevel(cur_hw) : cur_hw;
        bl_hist_record(1u, cur, (cur > 0u && cur <= ENUMA_BL_MAX_LEVEL) ? cur : m_hwLevel);
        if (cur > 0u && cur <= ENUMA_BL_MAX_LEVEL) {
            m_hwLevel = cur;
            m_userTargetLevel = cur;
            m_hwSynced = true;
        }
    }
    if (enuma_geni_i2c_reg_read(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_EN, &bl_en, 1u) == 0) {
        m_blEnReg = bl_en;
        m_blEnabled = (bl_en & KTZ8866_BL_EN_BIT) != 0u;
    }
    uint8_t cfg1 = 0u, cfg2 = 0u, full_cur = 0u;
    if (enuma_geni_i2c_reg_read(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_CFG1, &cfg1, 1u) == 0)
        enuma_bl_diag[0] = cfg1;
    if (enuma_geni_i2c_reg_read(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_CFG2, &cfg2, 1u) == 0)
        enuma_bl_diag[1] = cfg2;
    if (enuma_geni_i2c_reg_read(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_FULL_CUR, &full_cur, 1u) == 0)
        enuma_bl_diag[2] = full_cur;
    enuma_bl_diag[3] = m_hwLevel;
    return true;
}

void EnumaBacklight::stepFade()
{
    const uint64_t elapsed = mach_absolute_time() - m_fadeStart;
    uint32_t next = m_fadeTo;
    if (m_fadePeriod > 0ULL && elapsed < m_fadePeriod) {
        const int64_t delta = static_cast<int64_t>(m_fadeTo) -
                              static_cast<int64_t>(m_fadeFrom);
        next = static_cast<uint32_t>(
            static_cast<int64_t>(m_fadeFrom) +
            (delta * static_cast<int64_t>(elapsed)) / static_cast<int64_t>(m_fadePeriod));
    }
    if (next != m_hwLevel || !m_hwSynced) {
        const uint32_t prev = m_hwLevel;
        if (prev == 0u && next > 0u && &sheng_display_standby_notify)
            sheng_display_standby_notify(false);
        const bool ok = hwSetBrightness(next);
        if (ok) {
            __atomic_store_n(&m_hwLevel, next, __ATOMIC_RELEASE);
            m_hwSynced = true;
        }
        if (next == 0u && prev != 0u && ok) {
            if (&native_legacy_blank_display)
                native_legacy_blank_display();
            if (&sheng_display_standby_notify)
                sheng_display_standby_notify(true);
        }
        if ((next == 0u && prev != 0u) || (prev == 0u && next > 0u)) {
#if !defined(ENUMA_DIAG_LEVEL) || ENUMA_DIAG_LEVEL >= 2
            printf("enuma backlight: level %u -> %u (bl_en=%d)\n",
                   prev, next, m_blEnabled ? 1 : 0);
#endif
            (void)prev;
        }
    }
    if (next == m_fadeTo) {
        m_fading = false;
    }
}

void EnumaBacklight::beginFade(uint32_t goal, uint32_t milliseconds)
{
    m_fadeFrom = m_hwLevel;
    m_fadeTo = goal;
    m_fadeStart = mach_absolute_time();
    nanoseconds_to_absolutetime(static_cast<uint64_t>(milliseconds) * NSEC_PER_MSEC, &m_fadePeriod);
    m_fading = true;
    stepFade();
}

extern "C" void enuma_touch_wake(void) __attribute__((weak_import));
static volatile uint32_t g_bl_wake = 0u;

static inline void bl_kick_worker()
{
    __atomic_store_n(&g_bl_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_bl_wake)));
}

void EnumaBacklight::workerLoop(void *arg, wait_result_t)
{
    EnumaBacklight *self = static_cast<EnumaBacklight *>(arg);
    if (!self)
        return;
    uint32_t seenSeq = 0u;
    while (__atomic_load_n(&self->m_stopWorker, __ATOMIC_ACQUIRE) == 0u) {
        const uint32_t curSeq = __atomic_load_n(&self->m_reqSeq, __ATOMIC_ACQUIRE);
        if (curSeq != seenSeq) {
            seenSeq = curSeq;
            const bool pwr = (__atomic_load_n(&self->m_powerOn, __ATOMIC_ACQUIRE) != 0u);
            const uint32_t target = __atomic_load_n(&self->m_userTargetLevel, __ATOMIC_ACQUIRE);
            const uint32_t goal = pwr ? (target ? target : ENUMA_BL_INIT_LEVEL) : 0u;
            const uint32_t ms = __atomic_load_n(&self->m_reqMs, __ATOMIC_ACQUIRE);
            self->beginFade(goal, ms);
        } else if (self->m_fading) {
            self->stepFade();
        }
        if (self->m_fading) {
            IOSleep(ENUMA_BL_FADE_STEP_MS);
        } else if (__atomic_load_n(&self->m_reqSeq, __ATOMIC_ACQUIRE) == seenSeq &&
                   __atomic_load_n(&self->m_stopWorker, __ATOMIC_ACQUIRE) == 0u) {
            assert_wait(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_bl_wake)), THREAD_UNINT);
            if (__atomic_exchange_n(&g_bl_wake, 0u, __ATOMIC_ACQ_REL) != 0u ||
                __atomic_load_n(&self->m_reqSeq, __ATOMIC_ACQUIRE) != seenSeq) {
                clear_wait(current_thread(), THREAD_AWAKENED);
            } else {
                thread_block(THREAD_CONTINUE_NULL);
                __atomic_store_n(&g_bl_wake, 0u, __ATOMIC_RELEASE);
            }
        }
    }
}

bool EnumaBacklight::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;

    m_i2cReady = initHardware();
    m_fadeFrom = m_hwLevel;
    m_fadeTo = m_hwLevel;
    __atomic_store_n(&m_userTargetLevel, m_hwLevel ? m_hwLevel : ENUMA_BL_INIT_LEVEL, __ATOMIC_RELEASE);
    __atomic_store_n(&m_powerOn, m_hwLevel ? 1u : 0u, __ATOMIC_RELEASE);

    const bool impersonated = impersonate();
    if (impersonated) {
        setProperty("NativeSandboxGrantProcess", "backboardd");
        setProperty("backlight-control", true);
    }
    publishCalibration();
    publishDisplayParameters(m_hwLevel);
    __atomic_store_n(&gActiveBacklight, this, __ATOMIC_RELEASE);

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(&EnumaBacklight::workerLoop, this, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    }

    printf("enuma backlight: EnumaBacklight started i2c=%d imp=%d brt=%u/%u bl_en=%d\n",
           m_i2cReady ? 1 : 0, impersonated ? 1 : 0, m_hwLevel, ENUMA_BL_MAX_LEVEL,
           m_blEnabled ? 1 : 0);
    return true;
}

void EnumaBacklight::stop(IOService *provider)
{
    EnumaBacklight *expected = this;
    __atomic_compare_exchange_n(&gActiveBacklight, &expected, nullptr, false,
                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    __atomic_store_n(&m_stopWorker, 1u, __ATOMIC_RELEASE);
    bl_kick_worker();
    IOSleep(ENUMA_BL_FADE_STEP_MS * 2u);
    OSSafeReleaseNULL(m_seMap);
    OSSafeReleaseNULL(m_seDesc);
    __atomic_store_n(&gImpersonating, false, __ATOMIC_RELEASE);
    IOService::stop(provider);
}

void EnumaBacklight::recordWakeDiag(uint32_t goal, uint32_t milliseconds)
{
    if (__atomic_load_n(&m_hwLevel, __ATOMIC_ACQUIRE) == 0u && goal > 0u) {
        __atomic_fetch_add(&enuma_bl_wake_diag[0], 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_bl_wake_diag[1], bl_uptime_ms(), __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_bl_wake_diag[2], goal, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_bl_wake_diag[3], milliseconds, __ATOMIC_RELAXED);
    }
}

void EnumaBacklight::scheduleLevel(uint32_t goal, uint32_t milliseconds)
{
    if (goal > ENUMA_BL_MAX_LEVEL)
        goal = ENUMA_BL_MAX_LEVEL;
    if (milliseconds > 5000u)
        milliseconds = 5000u;
    if (goal > 0u) {
        if (__atomic_load_n(&m_powerOn, __ATOMIC_ACQUIRE) == 0u)
            __atomic_store_n(&m_lastWakeMs, bl_uptime_ms(), __ATOMIC_RELEASE);
        __atomic_store_n(&m_userTargetLevel, goal, __ATOMIC_RELEASE);
        __atomic_store_n(&m_powerOn, 1u, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&m_powerOn, 0u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&m_reqMs, milliseconds, __ATOMIC_RELEASE);
    __atomic_fetch_add(&m_reqSeq, 1u, __ATOMIC_RELEASE);
    bl_kick_worker();
    if (goal > 0u && &enuma_touch_wake)
        enuma_touch_wake();
}

void EnumaBacklight::setPower(bool on, uint32_t milliseconds)
{
    if (milliseconds > 5000u)
        milliseconds = 5000u;
    /* #55: Never abort an already-running fade toward the same power state with a 0 ms cut. */
    if (milliseconds == 0u && m_fading && ((on && m_fadeTo > 0u) || (!on && m_fadeTo == 0u))) {
        return;
    }
    if (milliseconds == 0u) {
        milliseconds = on ? 220u : 180u;
    }
    uint32_t goal = 0u;
    if (on) {
        const uint32_t target = __atomic_load_n(&m_userTargetLevel, __ATOMIC_ACQUIRE);
        goal = target ? target : ENUMA_BL_INIT_LEVEL;
        __atomic_store_n(&m_lastWakeMs, bl_uptime_ms(), __ATOMIC_RELEASE);
        __atomic_store_n(&m_powerOn, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_bl_diag[5], goal, __ATOMIC_RELAXED);
    } else {
        __atomic_store_n(&m_powerOn, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_bl_diag[5], 0u, __ATOMIC_RELAXED);
    }
    bl_hist_record(5u, on ? 1u : 0u, goal);
    __atomic_store_n(&m_reqMs, milliseconds, __ATOMIC_RELEASE);
    __atomic_fetch_add(&m_reqSeq, 1u, __ATOMIC_RELEASE);
    bl_kick_worker();
    if (on && &enuma_touch_wake)
        enuma_touch_wake();
}

IOReturn EnumaBacklight::setProperties(OSObject *properties)
{
    __atomic_fetch_add(&enuma_bl_diag[4], 1u, __ATOMIC_RELAXED);

    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (!dict)
        return kIOReturnBadArgument;

    OSDictionary *inner = OSDynamicCast(OSDictionary, dict->getObject("IODisplayParameters"));
    OSDictionary *src = inner ? inner : dict;

    OSNumber *fadePeriod = OSDynamicCast(OSNumber, src->getObject("FadePeriod"));
    if (!fadePeriod && inner)
        fadePeriod = OSDynamicCast(OSNumber, dict->getObject("FadePeriod"));
    uint64_t milliseconds = fadePeriod
        ? ((static_cast<uint64_t>(fadePeriod->unsigned32BitValue()) * 1000ULL) >> 16)
        : 0ULL;
    if (milliseconds > 5000ULL)
        milliseconds = 5000ULL;

    OSObject *brtObj = src->getObject("brightness");
    if (!brtObj)
        brtObj = src->getObject("linear-brightness");

    if (!brtObj) {
        if (OSNumber *nits = OSDynamicCast(OSNumber, src->getObject("brightness-nits"))) {
            const int32_t rawNits = static_cast<int32_t>(nits->unsigned32BitValue());
            const uint32_t nowMs = bl_uptime_ms();
            const uint32_t wakeMs = __atomic_load_n(&m_lastWakeMs, __ATOMIC_ACQUIRE);
            const bool inTransient = (nowMs < 15000u) || (nowMs >= wakeMs && (nowMs - wakeMs) < 1500u);
            if (rawNits <= 0 || (inTransient && rawNits <= static_cast<int32_t>(ENUMA_BL_MIN_NITS << 16))) {
                // Only ignore CoreBrightness dummy <=2-nit sidecar writes during boot/wake transient window.
                bl_hist_record(2u, static_cast<uint32_t>(rawNits), m_hwLevel);
                return kIOReturnSuccess;
            }
            const uint32_t goal = levelForNits(rawNits);
            const uint32_t fadeMs = static_cast<uint32_t>(milliseconds);
            bl_hist_record(2u, static_cast<uint32_t>(rawNits), goal);
            recordWakeDiag(goal, fadeMs);
            __atomic_store_n(&enuma_bl_diag[5], goal, __ATOMIC_RELAXED);
            __atomic_store_n(&enuma_bl_diag[6], fadeMs, __ATOMIC_RELAXED);
            scheduleLevel(goal, fadeMs);
            publishDisplayParameters(goal);
            return kIOReturnSuccess;
        }
    }

    int32_t requested = 0;
    bool valid = false;
    if (brtObj) {
        if (OSNumber *num = OSDynamicCast(OSNumber, brtObj)) {
            requested = static_cast<int32_t>(num->unsigned32BitValue());
            valid = true;
        } else if (OSDictionary *d = OSDynamicCast(OSDictionary, brtObj)) {
            if (OSNumber *v = OSDynamicCast(OSNumber, d->getObject("value"))) {
                requested = static_cast<int32_t>(v->unsigned32BitValue());
                valid = true;
            }
        }
    }

    if (valid) {
        uint32_t goal = requested < 0 ? 0u
            : (static_cast<uint32_t>(requested) > ENUMA_BL_MAX_LEVEL
                   ? ENUMA_BL_MAX_LEVEL
                   : static_cast<uint32_t>(requested));
        recordWakeDiag(goal, static_cast<uint32_t>(milliseconds));
        bl_hist_record(3u, static_cast<uint32_t>(requested), goal);
        __atomic_store_n(&enuma_bl_diag[5], goal, __ATOMIC_RELAXED);
        __atomic_store_n(&enuma_bl_diag[6], static_cast<uint32_t>(milliseconds), __ATOMIC_RELAXED);
        scheduleLevel(goal, static_cast<uint32_t>(milliseconds));
        publishDisplayParameters(goal);
        return kIOReturnSuccess;
    }

    OSObject *ctrlObj = src->getObject("backlight-control");
    if (!ctrlObj && inner)
        ctrlObj = dict->getObject("backlight-control");
    if (ctrlObj) {
        bool ctrlOn = false;
        bool validCtrl = false;
        if (OSBoolean *b = OSDynamicCast(OSBoolean, ctrlObj)) {
            ctrlOn = b->getValue();
            validCtrl = true;
        } else if (OSNumber *n = OSDynamicCast(OSNumber, ctrlObj)) {
            ctrlOn = (n->unsigned32BitValue() != 0u);
            validCtrl = true;
        }
        if (validCtrl) {
            if (ctrlOn) {
                const uint32_t last = __atomic_load_n(&m_userTargetLevel, __ATOMIC_ACQUIRE);
                recordWakeDiag(last ? last : ENUMA_BL_INIT_LEVEL, static_cast<uint32_t>(milliseconds));
            }
            const uint32_t ctrlFadeMs = (milliseconds > 0) ? static_cast<uint32_t>(milliseconds)
                                                           : (ctrlOn ? 220u : 180u);
            __atomic_fetch_add(&enuma_bl_diag[7], 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&enuma_bl_diag[6], ctrlFadeMs, __ATOMIC_RELAXED);
            bl_hist_record(4u, ctrlOn ? 1u : 0u, ctrlFadeMs);
            printf("enuma backlight: backlight-control=%d ms=%u\n", ctrlOn ? 1 : 0, ctrlFadeMs);
            setPower(ctrlOn, ctrlFadeMs);
        }
    }
    return kIOReturnSuccess;
}

extern "C" int enuma_backlight_is_on(void)
{
    EnumaBacklight *bl = __atomic_load_n(&gActiveBacklight, __ATOMIC_ACQUIRE);
    if (!bl)
        return 1;
    return __atomic_load_n(&enuma_bl_diag[5], __ATOMIC_RELAXED) != 0u ? 1 : 0;
}

extern "C" void enuma_backlight_set_power(bool on)
{
    EnumaBacklight *bl = __atomic_load_n(&gActiveBacklight, __ATOMIC_ACQUIRE);
    if (!bl)
        return;
    printf("enuma backlight: set_power(%d)\n", on ? 1 : 0);
    bl->setPower(on, on ? 220u : 180u);
}

extern "C" void enuma_backlight_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;

    IOPlatformExpert *platform = IOService::getPlatform();
    if (!platform) {
        printf("enuma backlight: getPlatform() returned null\n");
        return;
    }
    EnumaBacklight *bl = OSTypeAlloc(EnumaBacklight);
    if (!bl || !bl->init()) {
        OSSafeReleaseNULL(bl);
        return;
    }
    if (!bl->attach(platform) || !bl->start(platform)) {
        bl->detach(platform);
        OSSafeReleaseNULL(bl);
        return;
    }
    bl->setName("AppleARMBacklight");
    bl->registerService();
}
