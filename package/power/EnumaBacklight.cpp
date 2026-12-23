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
extern "C" void native_legacy_blank_display(void) __attribute__((weak_import));
extern "C" void sheng_display_standby_notify(bool standby) __attribute__((weak_import));

static uint32_t bl_uptime_ms()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return static_cast<uint32_t>(ns / NSEC_PER_MSEC);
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

static uint32_t levelForNits(int32_t fixed)
{
    if (fixed <= 0)
        return 0u;
    const uint64_t scale = static_cast<uint64_t>(ENUMA_BL_MAX_NITS) << 16;
    const uint64_t scaled =
        (static_cast<uint64_t>(fixed) * ENUMA_BL_MAX_LEVEL + scale / 2ULL) / scale;
    if (scaled < 1ULL)
        return 1u;
    if (scaled > ENUMA_BL_MAX_LEVEL)
        return ENUMA_BL_MAX_LEVEL;
    return static_cast<uint32_t>(scaled);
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
    volatile uint32_t m_lastNonZeroLevel = ENUMA_BL_INIT_LEVEL;
    uint32_t m_publishedLevel = 0xFFFFFFFFu;
    uint8_t  m_blEnReg = 0x7Fu;
    uint32_t m_fadeFrom = ENUMA_BL_INIT_LEVEL;
    uint32_t m_fadeTo = ENUMA_BL_INIT_LEVEL;
    uint64_t m_fadeStart = 0;
    uint64_t m_fadePeriod = 0;
    bool     m_fading = false;
    volatile uint64_t m_request = 0;

    bool impersonate();
    void publishCalibration();
    void publishDisplayParameters(uint32_t value);
    void hwSetBlEnable(bool enable);
    void hwSetBrightness(uint32_t level);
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
    int32_t table[20] = {};
    for (uint32_t i = 0; i < 20u; ++i) {
        const uint32_t nits = ENUMA_BL_MIN_NITS +
            ((ENUMA_BL_MAX_NITS - ENUMA_BL_MIN_NITS) * i * i) / (19u * 19u);
        table[i] = static_cast<int32_t>(nits << 16);
    }
    if (OSData *marketing = OSData::withBytes(table, sizeof(table))) {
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
    uint32_t curMilli = static_cast<uint32_t>(
        (static_cast<uint64_t>(value) * ENUMA_BL_MAX_NITS * 1000ULL) / ENUMA_BL_MAX_LEVEL);
    if (value > 0u && curMilli < ENUMA_BL_MIN_NITS * 1000u)
        curMilli = ENUMA_BL_MIN_NITS * 1000u;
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

void EnumaBacklight::hwSetBlEnable(bool enable)
{
    if (!m_i2cReady)
        return;
    uint8_t next = enable
        ? static_cast<uint8_t>(m_blEnReg | KTZ8866_BL_EN_BIT)
        : 0x00u;
    if (enable != m_blEnabled) {
        (void)enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_EN, next);
    }
    m_blEnabled = enable;
}

void EnumaBacklight::hwSetBrightness(uint32_t level)
{
    if (!m_i2cReady) return;
    if (level > ENUMA_BL_MAX_LEVEL) level = ENUMA_BL_MAX_LEVEL;
    if (level == 0u) {
        (void)enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_LSB, 0u);
        (void)enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_MSB, 0u);
        if (m_blEnabled)
            hwSetBlEnable(false);
        enuma_bl_diag[3] = 0u;
    } else {
        if (level < ENUMA_BL_MIN_LEVEL)
            level = ENUMA_BL_MIN_LEVEL;
        m_lastNonZeroLevel = level;
        uint8_t lsb = static_cast<uint8_t>(level & 0x07u);
        uint8_t msb = static_cast<uint8_t>((level >> 3) & 0xFFu);
        (void)enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_LSB, lsb);
        (void)enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_MSB, msb);
        if (!m_blEnabled)
            hwSetBlEnable(true);
        enuma_bl_diag[3] = level;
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
        uint32_t cur = (static_cast<uint32_t>(msb) << 3) | (lsb & 0x07u);
        if (cur > 0u && cur <= ENUMA_BL_MAX_LEVEL) {
            m_hwLevel = cur;
            m_lastNonZeroLevel = cur;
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
        hwSetBrightness(next);
        __atomic_store_n(&m_hwLevel, next, __ATOMIC_RELEASE);
        m_hwSynced = true;
        if (next > 0u)
            __atomic_store_n(&m_lastNonZeroLevel, next, __ATOMIC_RELEASE);
        if (next == 0u && prev != 0u) {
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

void EnumaBacklight::workerLoop(void *arg, wait_result_t)
{
    EnumaBacklight *self = static_cast<EnumaBacklight *>(arg);
    if (!self)
        return;
    while (__atomic_load_n(&self->m_stopWorker, __ATOMIC_ACQUIRE) == 0u) {
        const uint64_t req = __atomic_exchange_n(&self->m_request, 0ULL, __ATOMIC_ACQ_REL);
        if (req >> 63) {
            const uint32_t goal = static_cast<uint32_t>((req >> 16) & 0xFFFFu);
            const uint32_t ms = static_cast<uint32_t>(req & 0xFFFFu);
            self->beginFade(goal, ms);
        } else if (self->m_fading) {
            self->stepFade();
        }
        IOSleep(ENUMA_BL_FADE_STEP_MS);
    }
}

bool EnumaBacklight::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;

    m_i2cReady = initHardware();
    m_fadeFrom = m_hwLevel;
    m_fadeTo = m_hwLevel;
    __atomic_store_n(&m_lastNonZeroLevel, m_hwLevel ? m_hwLevel : ENUMA_BL_INIT_LEVEL, __ATOMIC_RELEASE);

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
    if (goal > 0u)
        __atomic_store_n(&m_lastNonZeroLevel, goal, __ATOMIC_RELEASE);
    // Lock-free handoff to async workerLoop: never block backboardd's setProperties() thread!
    const uint64_t req = (1ULL << 63) | (static_cast<uint64_t>(goal) << 16) |
                         static_cast<uint64_t>(milliseconds);
    __atomic_store_n(&m_request, req, __ATOMIC_RELEASE);
}

void EnumaBacklight::setPower(bool on, uint32_t milliseconds)
{
    if (milliseconds > 5000u)
        milliseconds = 5000u;
    uint32_t goal = 0u;
    if (on) {
        const uint32_t last = __atomic_load_n(&m_lastNonZeroLevel, __ATOMIC_ACQUIRE);
        goal = last ? last : ENUMA_BL_INIT_LEVEL;
    }
    const uint64_t req = (1ULL << 63) | (static_cast<uint64_t>(goal) << 16) |
                         static_cast<uint64_t>(milliseconds);
    __atomic_store_n(&m_request, req, __ATOMIC_RELEASE);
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
            if (rawNits <= 0) {
                // 21H461 CoreBrightness emits a dummy brightness-nits=0 sidecar write ~3 ms after
                // remembered brightness; ignoring it prevents a spurious panel_off=1 standby entry.
                return kIOReturnSuccess;
            }
            const uint32_t goal = levelForNits(rawNits);
            recordWakeDiag(goal, 0u);
            __atomic_store_n(&enuma_bl_diag[5], goal, __ATOMIC_RELAXED);
            __atomic_store_n(&enuma_bl_diag[6], 0u, __ATOMIC_RELAXED);
            scheduleLevel(goal, 0u);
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
                const uint32_t last = __atomic_load_n(&m_lastNonZeroLevel, __ATOMIC_ACQUIRE);
                recordWakeDiag(last ? last : ENUMA_BL_INIT_LEVEL, static_cast<uint32_t>(milliseconds));
            }
            __atomic_fetch_add(&enuma_bl_diag[7], 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&enuma_bl_diag[6], static_cast<uint32_t>(milliseconds), __ATOMIC_RELAXED);
            printf("enuma backlight: backlight-control=%d\n", ctrlOn ? 1 : 0);
            setPower(ctrlOn, static_cast<uint32_t>(milliseconds));
        }
    }
    return kIOReturnSuccess;
}

extern "C" void enuma_backlight_set_power(bool on)
{
    EnumaBacklight *bl = __atomic_load_n(&gActiveBacklight, __ATOMIC_ACQUIRE);
    if (!bl)
        return;
    printf("enuma backlight: set_power(%d)\n", on ? 1 : 0);
    bl->setPower(on, 0u);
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
