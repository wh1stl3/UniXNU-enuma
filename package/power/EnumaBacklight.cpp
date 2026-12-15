// SPDX-License-Identifier: BSD-2-Clause-Patent
// KTZ8866 backlight driver (EnumaBacklight) for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Hardware: ktz8866 @ 0x11 on i2c@a8c000 (QUPv3 wrap1 SE3 / qup11, GPIO 60-61), bl-max-level = 0x7ff.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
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
#define KTZ8866_REG_BL_LSB      0x04u
#define KTZ8866_REG_BL_MSB      0x05u
#define KTZ8866_REG_BL_EN       0x08u
#define KTZ8866_BL_EN_BIT       (1u << 6)

#define ENUMA_BL_MAX_LEVEL      0x7FFu  // 2047
#define ENUMA_BL_INIT_LEVEL     0x19Au  // 410
#define ENUMA_BL_MIN_NITS       2u
#define ENUMA_BL_MID_NITS       140u
#define ENUMA_BL_MAX_NITS       500u
#define ENUMA_BL_FADE_STEP_MS   16u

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
    IOWorkLoop *m_workLoop = nullptr;
    IOTimerEventSource *m_requestTimer = nullptr;
    IOTimerEventSource *m_fadeTimer = nullptr;
    struct enuma_geni_i2c m_i2c = {};
    bool m_i2cReady = false;
    bool m_hwSynced = false;
    bool m_blEnabled = true;
    uint32_t m_hwLevel = ENUMA_BL_INIT_LEVEL;
    uint32_t m_lastNonZeroLevel = ENUMA_BL_INIT_LEVEL;
    uint32_t m_fadeFrom = ENUMA_BL_INIT_LEVEL;
    uint32_t m_fadeTo = ENUMA_BL_INIT_LEVEL;
    uint64_t m_fadeStart = 0;
    uint64_t m_fadePeriod = 0;
    uint64_t m_request = 0;

    bool impersonate();
    void publishCalibration();
    void publishDisplayParameters(uint32_t value);
    void hwSetBlEnable(bool enable);
    void hwSetBrightness(uint32_t level);
    bool initHardware();
    void beginFade(uint32_t goal, uint32_t milliseconds);
    void scheduleLevel(uint32_t goal, uint32_t milliseconds);
    static void requestFired(OSObject *owner, IOTimerEventSource *sender);
    static void fadeStep(OSObject *owner, IOTimerEventSource *sender);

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
            ((ENUMA_BL_MAX_NITS - ENUMA_BL_MIN_NITS) * i) / 19u;
        table[i] = static_cast<int32_t>(nits << 16);
    }
    if (OSData *marketing = OSData::withBytes(table, sizeof(table))) {
        setProperty("backlight-marketing-table", marketing);
        marketing->release();
    }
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
    OSDictionary *params = OSDictionary::withCapacity(2);
    OSDictionary *brt = makeParamEntry(0u, ENUMA_BL_MAX_LEVEL, value);
    uint32_t curMilli = static_cast<uint32_t>(
        (static_cast<uint64_t>(value) * ENUMA_BL_MAX_NITS * 1000ULL) / ENUMA_BL_MAX_LEVEL);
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
    uint8_t reg = 0u;
    if (enuma_geni_i2c_reg_read(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_EN, &reg, 1u) != 0)
        return;
    uint8_t next = enable
        ? static_cast<uint8_t>(reg | KTZ8866_BL_EN_BIT)
        : static_cast<uint8_t>(reg & ~KTZ8866_BL_EN_BIT);
    if (next != reg)
        (void)enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_EN, next);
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
    } else {
        m_lastNonZeroLevel = level;
        uint8_t lsb = static_cast<uint8_t>(level & 0x07u);
        uint8_t msb = static_cast<uint8_t>((level >> 3) & 0xFFu);
        (void)enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_LSB, lsb);
        (void)enuma_geni_i2c_reg_write8(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_MSB, msb);
        if (!m_blEnabled)
            hwSetBlEnable(true);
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
    m_i2c.poll_limit = 3000u;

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
    if (enuma_geni_i2c_reg_read(&m_i2c, KTZ8866_I2C_ADDR, KTZ8866_REG_BL_EN, &bl_en, 1u) == 0)
        m_blEnabled = (bl_en & KTZ8866_BL_EN_BIT) != 0u;
    return true;
}

void EnumaBacklight::fadeStep(OSObject *owner, IOTimerEventSource *sender)
{
    EnumaBacklight *self = static_cast<EnumaBacklight *>(owner);  // see impersonate()
    if (!self)
        return;
    const uint64_t elapsed = mach_absolute_time() - self->m_fadeStart;
    uint32_t next = self->m_fadeTo;
    if (elapsed < self->m_fadePeriod) {
        const int64_t delta = static_cast<int64_t>(self->m_fadeTo) -
                              static_cast<int64_t>(self->m_fadeFrom);
        next = static_cast<uint32_t>(
            static_cast<int64_t>(self->m_fadeFrom) +
            (delta * static_cast<int64_t>(elapsed)) / static_cast<int64_t>(self->m_fadePeriod));
    }
    if (next != self->m_hwLevel || !self->m_hwSynced) {
        const uint32_t prev = self->m_hwLevel;
        self->hwSetBrightness(next);
        self->m_hwLevel = next;
        self->m_hwSynced = true;
        if ((next == 0u && prev != 0u) || (prev == 0u && next > 0u)) {
            printf("enuma backlight: level %u -> %u (bl_en=%d)\n",
                   prev, next, self->m_blEnabled ? 1 : 0);
        }
    }
    if (next != self->m_fadeTo && sender)
        sender->setTimeoutMS(ENUMA_BL_FADE_STEP_MS);
}

void EnumaBacklight::beginFade(uint32_t goal, uint32_t milliseconds)
{
    if (!m_fadeTimer)
        return;
    m_fadeTimer->cancelTimeout();
    m_fadeFrom = m_hwLevel;
    m_fadeTo = goal;
    m_fadeStart = mach_absolute_time();
    nanoseconds_to_absolutetime(static_cast<uint64_t>(milliseconds) * NSEC_PER_MSEC, &m_fadePeriod);
    fadeStep(this, m_fadeTimer);
}

void EnumaBacklight::requestFired(OSObject *owner, IOTimerEventSource *)
{
    EnumaBacklight *self = static_cast<EnumaBacklight *>(owner);  // see impersonate()
    if (!self)
        return;
    const uint64_t req = __atomic_exchange_n(&self->m_request, 0ULL, __ATOMIC_ACQUIRE);
    if (req >> 63) {
        uint32_t goal = static_cast<uint32_t>((req >> 16) & 0xFFFFu);
        uint32_t ms = static_cast<uint32_t>(req & 0xFFFFu);
        self->beginFade(goal, ms);
    }
}

bool EnumaBacklight::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;

    m_workLoop = IOWorkLoop::workLoop();
    m_requestTimer = IOTimerEventSource::timerEventSource(this, &EnumaBacklight::requestFired);
    m_fadeTimer = IOTimerEventSource::timerEventSource(this, &EnumaBacklight::fadeStep);
    if (!m_workLoop || !m_requestTimer || !m_fadeTimer ||
        m_workLoop->addEventSource(m_requestTimer) != kIOReturnSuccess ||
        m_workLoop->addEventSource(m_fadeTimer) != kIOReturnSuccess) {
        stop(provider);
        return false;
    }

    m_i2cReady = initHardware();
    m_fadeFrom = m_hwLevel;
    m_fadeTo = m_hwLevel;

    const bool impersonated = impersonate();
    if (impersonated) {
        setProperty("NativeSandboxGrantProcess", "backboardd");
        setProperty("backlight-control", true);
    }
    publishCalibration();
    publishDisplayParameters(m_hwLevel);
    __atomic_store_n(&gActiveBacklight, this, __ATOMIC_RELEASE);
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
    if (m_requestTimer) {
        m_requestTimer->cancelTimeout();
        if (m_workLoop)
            m_workLoop->removeEventSource(m_requestTimer);
        OSSafeReleaseNULL(m_requestTimer);
    }
    if (m_fadeTimer) {
        m_fadeTimer->cancelTimeout();
        if (m_workLoop)
            m_workLoop->removeEventSource(m_fadeTimer);
        OSSafeReleaseNULL(m_fadeTimer);
    }
    OSSafeReleaseNULL(m_workLoop);
    OSSafeReleaseNULL(m_seMap);
    OSSafeReleaseNULL(m_seDesc);
    __atomic_store_n(&gImpersonating, false, __ATOMIC_RELEASE);
    IOService::stop(provider);
}

void EnumaBacklight::scheduleLevel(uint32_t goal, uint32_t milliseconds)
{
    if (!m_workLoop)
        return;
    if (goal > ENUMA_BL_MAX_LEVEL)
        goal = ENUMA_BL_MAX_LEVEL;
    if (milliseconds > 5000u)
        milliseconds = 5000u;

    struct RequestCtx {
        uint64_t req;
        uint32_t goal;
    } rctx = {
        (1ULL << 63) | (static_cast<uint64_t>(goal) << 16) | static_cast<uint64_t>(milliseconds),
        goal,
    };
    m_workLoop->runAction(
        [](OSObject *target, void *arg0, void *, void *, void *) -> IOReturn {
            EnumaBacklight *self = static_cast<EnumaBacklight *>(target);
            RequestCtx *c = static_cast<RequestCtx *>(arg0);
            if (!self || !c)
                return kIOReturnBadArgument;
            __atomic_store_n(&self->m_request, c->req, __ATOMIC_RELEASE);
            if (self->m_requestTimer)
                self->m_requestTimer->setTimeoutUS(1u);
            self->publishDisplayParameters(c->goal);
            return kIOReturnSuccess;
        },
        this, &rctx, nullptr, nullptr, nullptr);
}

void EnumaBacklight::setPower(bool on, uint32_t milliseconds)
{
    if (!m_workLoop)
        return;
    if (milliseconds > 5000u)
        milliseconds = 5000u;

    struct PowerCtx {
        bool on;
        uint32_t ms;
    } pctx = { on, milliseconds };
    m_workLoop->runAction(
        [](OSObject *target, void *arg0, void *, void *, void *) -> IOReturn {
            EnumaBacklight *self = static_cast<EnumaBacklight *>(target);
            PowerCtx *c = static_cast<PowerCtx *>(arg0);
            if (!self || !c)
                return kIOReturnBadArgument;
            uint32_t goal = self->m_hwLevel;
            bool shouldSchedule = false;
            if (!c->on) {
                goal = 0u;
                shouldSchedule = true;
            } else if (self->m_hwLevel == 0u) {
                goal = self->m_lastNonZeroLevel ? self->m_lastNonZeroLevel : ENUMA_BL_INIT_LEVEL;
                shouldSchedule = true;
            }
            if (shouldSchedule) {
                uint64_t req = (1ULL << 63) | (static_cast<uint64_t>(goal) << 16) |
                               static_cast<uint64_t>(c->ms);
                __atomic_store_n(&self->m_request, req, __ATOMIC_RELEASE);
                if (self->m_requestTimer)
                    self->m_requestTimer->setTimeoutUS(1u);
                self->publishDisplayParameters(goal);
            }
            return kIOReturnSuccess;
        },
        this, &pctx, nullptr, nullptr, nullptr);
}

IOReturn EnumaBacklight::setProperties(OSObject *properties)
{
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
        scheduleLevel(goal, static_cast<uint32_t>(milliseconds));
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
