// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dual TI bq27z561 battery driver (IOPMPowerSource) for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Hardware:
//   Master pack: bq27z561 @ 0x55 on i2c@a94000 (QUPv3 wrap1 SE5 / qup13, GPIO 36-37), 4300 mAh
//   Slave  pack: bq27z561 @ 0x55 on i2c@980000 (QUPv3 wrap0 SE0 / qup0,  GPIO 28-29), 4300 mAh
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <stdint.h>

extern "C" {
#include "EnumaGeniI2c.h"
}

#define ENUMA_BAT_MASTER_I2C_PHYS   0x00A94000ULL  // qup13: wrap1 SE5
#define ENUMA_BAT_MASTER_WRAP       1u
#define ENUMA_BAT_MASTER_SE         5u

#define ENUMA_BAT_SLAVE_I2C_PHYS    0x00980000ULL  // qup0: wrap0 SE0
#define ENUMA_BAT_SLAVE_WRAP        0u
#define ENUMA_BAT_SLAVE_SE          0u

#define ENUMA_BAT_I2C_SIZE          0x00004000ULL
#define BQ27Z561_I2C_ADDR           0x55u

#define BQ27Z561_REG_TEMP           0x06u  // 0.1 K
#define BQ27Z561_REG_VOLT           0x08u  // mV
#define BQ27Z561_REG_CURR           0x0Cu  // signed mA
#define BQ27Z561_REG_REM_CAP        0x10u  // mAh
#define BQ27Z561_REG_FULL_CAP       0x12u  // mAh
#define BQ27Z561_REG_RSOC           0x2Cu  // %

#define ENUMA_BAT_DESIGN_EACH_MAH   4300u
#define ENUMA_BAT_DESIGN_TOTAL_MAH  8600u
#define ENUMA_BAT_POLL_MS           3000u

// SM8250 SPMI Arbiter v5 for PM8150B USBIN / Type-C / DCDC detection (pm8150b@2).
#define ENUMA_SPMI_CORE_PHYS        0x0C440000ULL
#define ENUMA_SPMI_CORE_SIZE        0x00001100ULL
#define ENUMA_SPMI_CNFG_PHYS        0x0C40A000ULL
#define ENUMA_SPMI_CNFG_SIZE        0x00001000ULL
#define ENUMA_SPMI_OBSRVR_PHYS      0x0E600000ULL
#define ENUMA_SPMI_OBSRVR_SIZE      0x00010000ULL
#define SPMI_CORE_FEATURES_OFF      0x004u
#define SPMI_CNFG_OWNER_OFF         0x700u
#define SPMI_APID_MAP_OFF           0x900u
#define SPMI_APID_MAX               512u
#define SPMI_OBSRVR_STRIDE          0x80u
#define SPMI_OP_EXT_READL           1u
#define ENUMA_PPID_CHGR             0x210u
#define ENUMA_PPID_MISC             0x216u
#define ENUMA_PPID_USBIN            0x213u
#define ENUMA_PPID_TYPEC            0x215u
#define ENUMA_PPID_RTC_RW           0x060u
#define PMIC_CHGR_STATUS            0x06u
#define PMIC_TYPEC_SNK_STATUS       0x06u
#define PMIC_TYPEC_SNK_RP_MASK      0x0Eu
#define PMIC_TYPEC_MISC_STATUS      0x0Bu
#define PMIC_TYPEC_CC_ATTACHED_BIT  0x01u
#define PMIC_TYPEC_SNK_SRC_MODE_BIT 0x40u  // 1=Source/OTG, 0=Sink
#define PMIC_INT_RT_STS             0x10u
#define PMIC_USBIN_COLLAPSE_BIT     0x01u
#define PMIC_USBIN_UV_BIT           0x04u
#define PMIC_USBIN_OV_BIT           0x08u
#define PMIC_USBIN_PLUGIN_BIT       0x10u
#define PMIC_RTC_RDATA0             0x48u
#define ENUMA_RTC_MIN_VALID_EPOCH   1577836800u  // 2020-01-01 00:00:00 UTC

static uint32_t bat_mmio_rd(void *ctx, uint32_t reg)
{
    return static_cast<volatile uint32_t *>(ctx)[reg / 4u];
}

static void bat_mmio_wr(void *ctx, uint32_t reg, uint32_t val)
{
    static_cast<volatile uint32_t *>(ctx)[reg / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void bat_delay_us(void *, unsigned us)
{
    IODelay(us);
}

struct bq_pack_bus {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    struct enuma_geni_i2c i2c = {};
    bool ready = false;
};

struct bq_pack_sample {
    uint16_t temp_dk;
    uint16_t volt_mv;
    int16_t curr_ma;
    uint16_t rem_mah;
    uint16_t full_mah;
    uint16_t rsoc_pct;
};

struct usbin_spmi_sample {
    uint8_t usbin_rt = 0u;
    uint8_t snk = 0u;
    uint8_t misc = 0u;
    bool usbin_ok = false;
    bool snk_ok = false;
    bool misc_ok = false;
};

class EnumaBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(EnumaBattery)

private:
    IOWorkLoop *m_workLoop = nullptr;
    IOTimerEventSource *m_timer = nullptr;
    struct bq_pack_bus m_master = {};
    struct bq_pack_bus m_slave = {};
    IOMemoryDescriptor *m_spmiObsDesc = nullptr;
    IOMemoryMap *m_spmiObsMap = nullptr;
    int m_chgrApid = -1;
    int m_miscApid = -1;
    int m_usbinApid = -1;
    int m_typecApid = -1;
    int m_rtcApid = -1;
    const OSSymbol *m_symAdapterDetails = nullptr;
    const OSSymbol *m_symFullyCharged = nullptr;
    const OSSymbol *m_symRawCurrentCap = nullptr;
    const OSSymbol *m_symRawMaxCap = nullptr;
    const OSSymbol *m_symDesignCap = nullptr;
    const OSSymbol *m_symTemperature = nullptr;
    bool m_hasExternal = false;
    bool m_lastExternal = false;
    bool m_hasLogged = false;
    bool m_lastLoggedExt = false;
    bool m_lastLoggedChg = false;
    uint32_t m_pollCount = 0u;
    struct bq_pack_sample m_lastM = {};
    struct bq_pack_sample m_lastS = {};
    bool m_hasLastM = false;
    bool m_hasLastS = false;

    bool initPackBus(struct bq_pack_bus *pack, uint64_t phys, unsigned wrap, unsigned se);
    void releasePackBus(struct bq_pack_bus *pack);
    void initSymbols();
    void releaseSymbols();
    void setPSNumber32(const OSSymbol *key, uint32_t value);
    void setPSNumberSigned32(const OSSymbol *key, int32_t value);
    bool initSpmiUsbin();
    void releaseSpmiUsbin();
    bool spmiReadByte(int apid, uint8_t reg, uint8_t *out);
    bool readUsbinPresent(struct usbin_spmi_sample *out);
    void syncRtcFromPmic();
    bool readPack(struct bq_pack_bus *pack, struct bq_pack_sample *out);
    void pollBattery();
    static void timerFired(OSObject *owner, IOTimerEventSource *sender);

public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
};

OSDefineMetaClassAndStructors(EnumaBattery, IOPMPowerSource)

bool EnumaBattery::initPackBus(struct bq_pack_bus *pack, uint64_t phys, unsigned wrap, unsigned se)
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
        bat_mmio_rd, bat_mmio_wr, bat_delay_us
    };
    int clk_rc = enuma_geni_i2c_enable_clocks(&gcc, wrap, se);
    OSSafeReleaseNULL(gccMap);
    OSSafeReleaseNULL(gccDesc);
    if (clk_rc != 0)
        return false;

    pack->desc = IOMemoryDescriptor::withPhysicalAddress(phys, ENUMA_BAT_I2C_SIZE, kIODirectionInOut);
    pack->map = pack->desc ? pack->desc->map(kIOMapInhibitCache) : nullptr;
    if (!pack->map) {
        OSSafeReleaseNULL(pack->desc);
        return false;
    }

    pack->i2c.se.ctx = reinterpret_cast<void *>(pack->map->getVirtualAddress());
    pack->i2c.se.rd = bat_mmio_rd;
    pack->i2c.se.wr = bat_mmio_wr;
    pack->i2c.se.delay_us = bat_delay_us;
    pack->i2c.poll_limit = 3000u;

    if (enuma_geni_i2c_init(&pack->i2c) != 0) {
        releasePackBus(pack);
        return false;
    }
    pack->ready = true;
    return true;
}

void EnumaBattery::releasePackBus(struct bq_pack_bus *pack)
{
    pack->ready = false;
    OSSafeReleaseNULL(pack->map);
    OSSafeReleaseNULL(pack->desc);
}

void EnumaBattery::initSymbols()
{
    m_symAdapterDetails = OSSymbol::withCString("AdapterDetails");
    m_symFullyCharged = OSSymbol::withCString("FullyCharged");
    m_symRawCurrentCap = OSSymbol::withCString("AppleRawCurrentCapacity");
    m_symRawMaxCap = OSSymbol::withCString("AppleRawMaxCapacity");
    m_symDesignCap = OSSymbol::withCString("DesignCapacity");
    m_symTemperature = OSSymbol::withCString("Temperature");
}

void EnumaBattery::releaseSymbols()
{
    OSSafeReleaseNULL(m_symAdapterDetails);
    OSSafeReleaseNULL(m_symFullyCharged);
    OSSafeReleaseNULL(m_symRawCurrentCap);
    OSSafeReleaseNULL(m_symRawMaxCap);
    OSSafeReleaseNULL(m_symDesignCap);
    OSSafeReleaseNULL(m_symTemperature);
}

void EnumaBattery::setPSNumber32(const OSSymbol *key, uint32_t value)
{
    if (!key)
        return;
    if (OSNumber *num = OSNumber::withNumber(value, 32)) {
        setPSProperty(key, num);
        num->release();
    }
}

void EnumaBattery::setPSNumberSigned32(const OSSymbol *key, int32_t value)
{
    if (!key)
        return;
    if (OSNumber *num = OSNumber::withNumber(static_cast<unsigned long long>(static_cast<int64_t>(value)), 32)) {
        setPSProperty(key, num);
        num->release();
    }
}

bool EnumaBattery::initSpmiUsbin()
{
    IOMemoryDescriptor *coreDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CORE_PHYS, ENUMA_SPMI_CORE_SIZE, kIODirectionInOut);
    IOMemoryMap *coreMap = coreDesc ? coreDesc->map(kIOMapInhibitCache) : nullptr;
    if (!coreMap) {
        OSSafeReleaseNULL(coreDesc);
        return false;
    }
    IOMemoryDescriptor *cnfgDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CNFG_PHYS, ENUMA_SPMI_CNFG_SIZE, kIODirectionInOut);
    IOMemoryMap *cnfgMap = cnfgDesc ? cnfgDesc->map(kIOMapInhibitCache) : nullptr;

    void *core = reinterpret_cast<void *>(coreMap->getVirtualAddress());
    void *cnfg = cnfgMap ? reinterpret_cast<void *>(cnfgMap->getVirtualAddress()) : nullptr;

    uint32_t max_apids = bat_mmio_rd(core, SPMI_CORE_FEATURES_OFF) & 0x7FFu;
    if (max_apids > SPMI_APID_MAX)
        max_apids = SPMI_APID_MAX;

    struct {
        uint32_t ppid;
        int *target;
        int found;
        bool ee0;
    } slots[] = {
        { ENUMA_PPID_CHGR,   &m_chgrApid,  -1, false },
        { ENUMA_PPID_MISC,   &m_miscApid,  -1, false },
        { ENUMA_PPID_USBIN,  &m_usbinApid, -1, false },
        { ENUMA_PPID_TYPEC,  &m_typecApid, -1, false },
        { ENUMA_PPID_RTC_RW, &m_rtcApid,   -1, false },
    };

    for (uint32_t apid = 0; apid < max_apids; ++apid) {
        uint32_t map = bat_mmio_rd(core, SPMI_APID_MAP_OFF + apid * 4u);
        if (!map)
            continue;
        uint32_t ppid = (map >> 8) & 0xFFFu;
        bool ee0 = cnfg ? ((bat_mmio_rd(cnfg, SPMI_CNFG_OWNER_OFF + apid * 4u) & 0x7u) == 0u) : false;
        for (auto &slot : slots) {
            if (ppid == slot.ppid && (!slot.ee0 || ee0)) {
                slot.found = static_cast<int>(apid);
                slot.ee0 = ee0;
            }
        }
    }

    OSSafeReleaseNULL(cnfgMap);
    OSSafeReleaseNULL(cnfgDesc);
    OSSafeReleaseNULL(coreMap);
    OSSafeReleaseNULL(coreDesc);

    bool any = false;
    for (const auto &slot : slots) {
        if (slot.found >= 0) {
            any = true;
            break;
        }
    }
    if (!any)
        return false;

    m_spmiObsDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_OBSRVR_PHYS, ENUMA_SPMI_OBSRVR_SIZE, kIODirectionInOut);
    m_spmiObsMap = m_spmiObsDesc ? m_spmiObsDesc->map(kIOMapInhibitCache) : nullptr;
    if (!m_spmiObsMap) {
        OSSafeReleaseNULL(m_spmiObsDesc);
        return false;
    }
    for (const auto &slot : slots)
        *slot.target = slot.found;
    return true;
}

void EnumaBattery::releaseSpmiUsbin()
{
    m_chgrApid = -1;
    m_miscApid = -1;
    m_usbinApid = -1;
    m_typecApid = -1;
    m_rtcApid = -1;
    OSSafeReleaseNULL(m_spmiObsMap);
    OSSafeReleaseNULL(m_spmiObsDesc);
}

bool EnumaBattery::spmiReadByte(int apid, uint8_t reg, uint8_t *out)
{
    if (apid < 0 || !m_spmiObsMap || !out)
        return false;
    void *obsrvr = reinterpret_cast<void *>(m_spmiObsMap->getVirtualAddress());
    uint32_t base = static_cast<uint32_t>(apid) * SPMI_OBSRVR_STRIDE;
    uint32_t cmd = (SPMI_OP_EXT_READL << 27) | (static_cast<uint32_t>(reg) << 4);
    bat_mmio_wr(obsrvr, base + 0x00u, cmd);
    for (unsigned i = 0; i < 200u; ++i) {
        uint32_t st = bat_mmio_rd(obsrvr, base + 0x08u);
        if (st & 1u) {
            if (st & 0x0Eu) return false;
            *out = static_cast<uint8_t>(bat_mmio_rd(obsrvr, base + 0x18u) & 0xFFu);
            return true;
        }
        IODelay(5);
    }
    return false;
}

bool EnumaBattery::readUsbinPresent(struct usbin_spmi_sample *out)
{
    struct usbin_spmi_sample s = {};
    if (m_usbinApid >= 0)
        s.usbin_ok = spmiReadByte(m_usbinApid, PMIC_INT_RT_STS, &s.usbin_rt);
    if (m_typecApid >= 0) {
        s.snk_ok = spmiReadByte(m_typecApid, PMIC_TYPEC_SNK_STATUS, &s.snk);
        s.misc_ok = spmiReadByte(m_typecApid, PMIC_TYPEC_MISC_STATUS, &s.misc);
    }
    if (out)
        *out = s;

    if (s.usbin_ok) {
        bool usbin_in = (s.usbin_rt & PMIC_USBIN_PLUGIN_BIT) != 0u;
        if (s.misc_ok && (s.misc & PMIC_TYPEC_SNK_SRC_MODE_BIT) != 0u)
            return false;
        if (usbin_in &&
            (s.usbin_rt & (PMIC_USBIN_UV_BIT | PMIC_USBIN_COLLAPSE_BIT)) != 0u &&
            s.misc_ok && (s.misc & PMIC_TYPEC_CC_ATTACHED_BIT) == 0u)
            return false;
        return usbin_in;
    }

    return s.misc_ok && (s.misc & PMIC_TYPEC_CC_ATTACHED_BIT) != 0u &&
           (s.misc & PMIC_TYPEC_SNK_SRC_MODE_BIT) == 0u &&
           s.snk_ok && (s.snk & PMIC_TYPEC_SNK_RP_MASK) != 0u;
}

void EnumaBattery::syncRtcFromPmic()
{
    if (m_rtcApid < 0)
        return;
    uint32_t secs1 = 0u, secs2 = 0u;
    bool stable = false;
    for (unsigned attempt = 0; attempt < 4u; ++attempt) {
        uint8_t b1[4] = {}, b2[4] = {};
        bool ok = true;
        for (unsigned i = 0; i < 4u && ok; ++i)
            ok = spmiReadByte(m_rtcApid, static_cast<uint8_t>(PMIC_RTC_RDATA0 + i), &b1[i]);
        for (unsigned i = 0; i < 4u && ok; ++i)
            ok = spmiReadByte(m_rtcApid, static_cast<uint8_t>(PMIC_RTC_RDATA0 + i), &b2[i]);
        if (!ok)
            return;
        secs1 = static_cast<uint32_t>(b1[0]) | (static_cast<uint32_t>(b1[1]) << 8) |
                (static_cast<uint32_t>(b1[2]) << 16) | (static_cast<uint32_t>(b1[3]) << 24);
        secs2 = static_cast<uint32_t>(b2[0]) | (static_cast<uint32_t>(b2[1]) << 8) |
                (static_cast<uint32_t>(b2[2]) << 16) | (static_cast<uint32_t>(b2[3]) << 24);
        if (secs1 == secs2) {
            stable = true;
            break;
        }
    }
    if (!stable)
        return;
    printf("enuma rtc: ppid=0x60 raw=%u\n", secs1);
    if (secs1 > ENUMA_RTC_MIN_VALID_EPOCH)
        clock_set_calendar_microtime(secs1, 0);
}

bool EnumaBattery::readPack(struct bq_pack_bus *pack, struct bq_pack_sample *out)
{
    if (!pack->ready || !out)
        return false;
    uint16_t raw_curr = 0u;
    if (enuma_geni_i2c_reg_read16_le(&pack->i2c, BQ27Z561_I2C_ADDR, BQ27Z561_REG_VOLT, &out->volt_mv) != 0)
        return false;
    if (enuma_geni_i2c_reg_read16_le(&pack->i2c, BQ27Z561_I2C_ADDR, BQ27Z561_REG_RSOC, &out->rsoc_pct) != 0)
        return false;
    if (enuma_geni_i2c_reg_read16_le(&pack->i2c, BQ27Z561_I2C_ADDR, BQ27Z561_REG_REM_CAP, &out->rem_mah) != 0)
        return false;
    if (enuma_geni_i2c_reg_read16_le(&pack->i2c, BQ27Z561_I2C_ADDR, BQ27Z561_REG_FULL_CAP, &out->full_mah) != 0)
        return false;
    if (enuma_geni_i2c_reg_read16_le(&pack->i2c, BQ27Z561_I2C_ADDR, BQ27Z561_REG_CURR, &raw_curr) != 0)
        return false;
    if (enuma_geni_i2c_reg_read16_le(&pack->i2c, BQ27Z561_I2C_ADDR, BQ27Z561_REG_TEMP, &out->temp_dk) != 0)
        return false;
    out->curr_ma = static_cast<int16_t>(raw_curr);
    return true;
}

void EnumaBattery::pollBattery()
{
    struct bq_pack_sample m = {}, s = {};
    bool okM = readPack(&m_master, &m);
    bool okS = readPack(&m_slave, &s);

    if (okM) {
        m_lastM = m;
        m_hasLastM = true;
    } else if (m_hasLastM) {
        m = m_lastM;
        okM = true;
    }

    if (okS) {
        m_lastS = s;
        m_hasLastS = true;
    } else if (m_hasLastS) {
        s = m_lastS;
        okS = true;
    }

    if (!okM && !okS)
        return;

    uint32_t volt_mv = 0u;
    int32_t curr_ma = 0;
    uint32_t rem_mah = 0u;
    uint32_t full_mah = 0u;
    uint32_t soc_pct = 0u;
    uint32_t temp_dk = 2981u;  // 25.0 C

    if (okM && okS) {
        volt_mv = (static_cast<uint32_t>(m.volt_mv) + static_cast<uint32_t>(s.volt_mv)) / 2u;
        curr_ma = static_cast<int32_t>(m.curr_ma) + static_cast<int32_t>(s.curr_ma);
        rem_mah = static_cast<uint32_t>(m.rem_mah) + static_cast<uint32_t>(s.rem_mah);
        full_mah = static_cast<uint32_t>(m.full_mah) + static_cast<uint32_t>(s.full_mah);
        soc_pct = (static_cast<uint32_t>(m.rsoc_pct) + static_cast<uint32_t>(s.rsoc_pct)) / 2u;
        temp_dk = (static_cast<uint32_t>(m.temp_dk) + static_cast<uint32_t>(s.temp_dk)) / 2u;
    } else if (okM) {
        volt_mv = m.volt_mv;
        curr_ma = m.curr_ma;
        rem_mah = m.rem_mah;
        full_mah = m.full_mah ? m.full_mah : ENUMA_BAT_DESIGN_EACH_MAH;
        soc_pct = m.rsoc_pct;
        temp_dk = m.temp_dk;
    } else {
        volt_mv = s.volt_mv;
        curr_ma = s.curr_ma;
        rem_mah = s.rem_mah;
        full_mah = s.full_mah ? s.full_mah : ENUMA_BAT_DESIGN_EACH_MAH;
        soc_pct = s.rsoc_pct;
        temp_dk = s.temp_dk;
    }

    if (soc_pct > 100u) soc_pct = 100u;
    if (full_mah == 0u) full_mah = ENUMA_BAT_DESIGN_TOTAL_MAH;

    struct usbin_spmi_sample spmi = {};
    bool usb_in = readUsbinPresent(&spmi);
    bool ext = usb_in;
    bool full = (soc_pct >= 100u);
    uint8_t chgr_sts = 0u;
    bool chgr_ok = (m_chgrApid >= 0) && spmiReadByte(m_chgrApid, PMIC_CHGR_STATUS, &chgr_sts);
    bool charging = false;
    if (ext && !full) {
        uint8_t stage = chgr_sts & 0x07u;
        bool stage_active = (stage >= 1u && stage <= 4u) || (stage == 0u && volt_mv < 3200u);
        bool usbin_healthy = spmi.usbin_ok
            ? ((spmi.usbin_rt & (PMIC_USBIN_UV_BIT | PMIC_USBIN_OV_BIT)) == 0u)
            : true;
        charging = (chgr_ok && stage_active && usbin_healthy) || (curr_ma > 50);
    }

    const bool state_changed = !m_hasLogged || m_lastLoggedExt != ext || m_lastLoggedChg != charging;
    if (state_changed || (m_pollCount % 10u) == 0u) {
        printf("enuma battery: poll ext=%d chg=%d usbin=0x%02x(%d) snk=0x%02x(%d) misc=0x%02x(%d) chgr=0x%02x(%d) curr=%d soc=%u\n",
               ext ? 1 : 0, charging ? 1 : 0,
               spmi.usbin_rt, spmi.usbin_ok ? 1 : 0,
               spmi.snk, spmi.snk_ok ? 1 : 0,
               spmi.misc, spmi.misc_ok ? 1 : 0,
               chgr_sts, chgr_ok ? 1 : 0,
               curr_ma, soc_pct);
        m_hasLogged = true;
        m_lastLoggedExt = ext;
        m_lastLoggedChg = charging;
    }
    ++m_pollCount;

    int32_t temp_centi_c = static_cast<int32_t>(temp_dk) * 10 - 27315;
    int time_rem = 0xFFFF;
    if (charging && curr_ma > 10 && full_mah > rem_mah) {
        uint32_t mins = ((full_mah - rem_mah) * 60u) / static_cast<uint32_t>(curr_ma);
        time_rem = static_cast<int>(mins > 0xFFFEu ? 0xFFFEu : mins);
    } else if (!charging && curr_ma < -10) {
        uint32_t mins = (rem_mah * 60u) / static_cast<uint32_t>(-curr_ma);
        time_rem = static_cast<int>(mins > 0xFFFEu ? 0xFFFEu : mins);
    }

    setBatteryInstalled(true);
    setExternalConnected(ext);
    setExternalChargeCapable(ext);
    setIsCharging(charging);
    setAtWarnLevel(soc_pct <= 20u);
    setAtCriticalLevel(soc_pct <= 5u);
    setTimeRemaining(time_rem);
    if (ext) {
        OSDictionary *adapter = OSDictionary::withCapacity(5);
        if (adapter) {
            OSNumber *nWatts = OSNumber::withNumber(18u, 32);
            OSNumber *nCurr = OSNumber::withNumber(2000u, 32);
            OSNumber *nVolt = OSNumber::withNumber(9000u, 32);
            OSNumber *nFam = OSNumber::withNumber(0xE000400Au, 32);
            if (nWatts) { adapter->setObject("Watts", nWatts); nWatts->release(); }
            if (nCurr) { adapter->setObject("Current", nCurr); nCurr->release(); }
            if (nVolt) { adapter->setObject("AdapterVoltage", nVolt); nVolt->release(); }
            if (nFam) { adapter->setObject("FamilyCode", nFam); nFam->release(); }
            adapter->setObject("IsWireless", kOSBooleanFalse);
            if (m_symAdapterDetails)
                setPSProperty(m_symAdapterDetails, adapter);
            adapter->release();
        }
    } else {
        if (properties && m_symAdapterDetails && properties->getObject(m_symAdapterDetails)) {
            properties->removeObject(m_symAdapterDetails);
            settingsChangedSinceUpdate = true;
        }
        removeProperty("AdapterDetails");
    }
    if (m_symFullyCharged)
        setPSProperty(m_symFullyCharged, full ? kOSBooleanTrue : kOSBooleanFalse);
    setCurrentCapacity(soc_pct);
    setMaxCapacity(100u);
    setVoltage(volt_mv);
    setAmperage(curr_ma);
    setPSNumber32(m_symRawCurrentCap, rem_mah);
    setPSNumber32(m_symRawMaxCap, full_mah);
    setPSNumber32(m_symDesignCap, ENUMA_BAT_DESIGN_TOTAL_MAH);
    setPSNumberSigned32(m_symTemperature, temp_centi_c);
    updateStatus();
    if (!m_hasExternal || m_lastExternal != ext) {
        m_hasExternal = true;
        m_lastExternal = ext;
        if (IOPMrootDomain *domain = IOService::getPMRootDomain())
            domain->receivePowerNotification(kIOPMSetACAdaptorConnected | (ext ? kIOPMSetValue : 0u));
    }
}

void EnumaBattery::timerFired(OSObject *owner, IOTimerEventSource *sender)
{
    EnumaBattery *self = OSDynamicCast(EnumaBattery, owner);
    if (!self) return;
    self->pollBattery();
    if (sender)
        sender->setTimeoutMS(ENUMA_BAT_POLL_MS);
}

bool EnumaBattery::start(IOService *provider)
{
    if (!IOPMPowerSource::start(provider))
        return false;

    initSymbols();
    bool mOk = initPackBus(&m_master, ENUMA_BAT_MASTER_I2C_PHYS,
                           ENUMA_BAT_MASTER_WRAP, ENUMA_BAT_MASTER_SE);
    bool sOk = initPackBus(&m_slave, ENUMA_BAT_SLAVE_I2C_PHYS,
                           ENUMA_BAT_SLAVE_WRAP, ENUMA_BAT_SLAVE_SE);
    bool uOk = initSpmiUsbin();
    if (uOk)
        syncRtcFromPmic();

    pollBattery();

    m_workLoop = IOWorkLoop::workLoop();
    if (!m_workLoop) {
        printf("enuma battery: failed to create IOWorkLoop, polling disabled\n");
    } else {
        m_timer = IOTimerEventSource::timerEventSource(this, &EnumaBattery::timerFired);
        if (!m_timer) {
            printf("enuma battery: failed to create IOTimerEventSource, polling disabled\n");
        } else {
            IOReturn rc = m_workLoop->addEventSource(m_timer);
            if (rc != kIOReturnSuccess) {
                printf("enuma battery: addEventSource failed (0x%x), polling disabled\n", rc);
                OSSafeReleaseNULL(m_timer);
            } else {
                m_timer->setTimeoutMS(ENUMA_BAT_POLL_MS);
            }
        }
    }

    printf("enuma battery: EnumaBattery started master=%d slave=%d chgr=%d misc=%d usbin=%d typec=%d\n",
           mOk ? 1 : 0, sOk ? 1 : 0, m_chgrApid, m_miscApid, m_usbinApid, m_typecApid);
    return true;
}

void EnumaBattery::stop(IOService *provider)
{
    if (m_timer) {
        m_timer->cancelTimeout();
        if (m_workLoop)
            m_workLoop->removeEventSource(m_timer);
        OSSafeReleaseNULL(m_timer);
    }
    OSSafeReleaseNULL(m_workLoop);
    releasePackBus(&m_master);
    releasePackBus(&m_slave);
    releaseSpmiUsbin();
    releaseSymbols();
    IOPMPowerSource::stop(provider);
}

extern "C" void enuma_battery_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;

    IOService *provider = IOService::getPMRootDomain();
    if (!provider) provider = IOService::getResourceService();
    if (!provider) {
        printf("enuma battery: no PMRootDomain/ResourceService\n");
        return;
    }
    EnumaBattery *bat = OSTypeAlloc(EnumaBattery);
    if (!bat || !bat->init()) {
        OSSafeReleaseNULL(bat);
        return;
    }
    if (!bat->attach(provider) || !bat->start(provider)) {
        bat->detach(provider);
        OSSafeReleaseNULL(bat);
        return;
    }
    bat->registerService();
}
