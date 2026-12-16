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
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
#include "Bq25970Pump.h"
#include "EnumaGeniI2c.h"
#include "EnumaThermal.h"
#include "Pm8150bPdPhy.h"
}

extern "C" struct enuma_thermal_state enuma_thermal_state __attribute__((weak));
extern "C" volatile uint32_t enuma_usb_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));

// Exported battery / fast-charging telemetry for USB CDC-ACM `status` (zero hot-path overhead)
extern "C" volatile uint32_t enuma_batt_diag[6] = {0u, 0u, 0u, 0u, 0u, 0u};
// [0]=ext_chg, [1]=chg_chg, [2]=adapter_chg, [3]=last_chg_uptime_ms
extern "C" volatile uint32_t enuma_batt_wake_diag[4] = {0u, 0u, 0u, 0u};
// [0]=state, [1]=req_vbus_mv, [2]=req_ibus_ma, [3]=fault_reason|(master_en<<16)|(slave_en<<17)|(pps_valid<<18)|(pm_ready<<19)
extern "C" volatile uint32_t enuma_pps_diag[4] = {0u, 0u, 0u, 0u};

static uint32_t batt_uptime_ms()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return static_cast<uint32_t>(ns / NSEC_PER_MSEC);
}

#define ENUMA_BAT_MASTER_I2C_PHYS   0x00A94000ULL  // qup13: wrap1 SE5
#define ENUMA_BAT_MASTER_WRAP       1u
#define ENUMA_BAT_MASTER_SE         5u

#define ENUMA_BAT_SLAVE_I2C_PHYS    0x00980000ULL  // qup0: wrap0 SE0
#define ENUMA_BAT_SLAVE_WRAP        0u
#define ENUMA_BAT_SLAVE_SE          0u

#define ENUMA_PUMP_I2C_PHYS         BQ25970_I2C_BUS_PHYS  // qup15: wrap2 SE1 (0x00884000)
#define ENUMA_PUMP_I2C_WRAP         2u
#define ENUMA_PUMP_I2C_SE           1u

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
#define ENUMA_BAT_ADAPTER_DEBOUNCE  3u     // 3 consecutive ticks (9s) before AdapterDetails update
#define ENUMA_BAT_SCREENOFF_TICKS   10u    // 10 * 3s = 30s updateStatus() interval when screen off & unchanged

// SM8250 SPMI Arbiter v5 for PM8150B USBIN / Type-C / DCDC detection (pm8150b@2).
#define ENUMA_SPMI_CORE_PHYS        0x0C440000ULL
#define ENUMA_SPMI_CORE_SIZE        0x00001100ULL
#define ENUMA_SPMI_CNFG_PHYS        0x0C40A000ULL
#define ENUMA_SPMI_CNFG_SIZE        0x00001000ULL
#define ENUMA_SPMI_OBSRVR_PHYS      0x0E600000ULL
#define ENUMA_SPMI_OBSRVR_SIZE      0x00010000ULL
#define ENUMA_SPMI_CHNLS_PHYS       0x0C600000ULL
#define SPMI_CHNL_STRIDE            0x10000ULL
#define SPMI_CHNL_MAP_SIZE          0x1000ULL
#define SPMI_CORE_FEATURES_OFF      0x004u
#define SPMI_CNFG_OWNER_OFF         0x700u
#define SPMI_APID_MAP_OFF           0x900u
#define SPMI_APID_MAX               512u
#define SPMI_OBSRVR_STRIDE          0x80u
#define SPMI_OP_EXT_WRITEL          0u
#define SPMI_OP_EXT_READL           1u
#define ENUMA_PPID_CHGR             0x210u
#define ENUMA_PPID_MISC             0x216u
#define ENUMA_PPID_USBIN            0x213u
#define ENUMA_PPID_TYPEC            0x215u
#define ENUMA_PPID_PDPHY            0x217u
#define ENUMA_PPID_RTC_RW           0x060u
#define PMIC_PDPHY_INT_LATCHED_CLR  0x14u
#define PMIC_PDPHY_INT_LATCHED_STS  0x18u
#define PMIC_PDPHY_INT_MSG_RX_BIT   (1u << 3)
#define PMIC_PDPHY_MSG_CONFIG_REG   0x40u
#define PMIC_PDPHY_TX_SIZE_REG      0x42u
#define PMIC_PDPHY_TX_CONTROL_REG   0x44u
#define PMIC_PDPHY_EN_CONTROL_REG   0x46u
#define PMIC_PDPHY_RX_SIZE_REG      0x48u
#define PMIC_PDPHY_TX_BUF_HDR_REG   0x60u
#define PMIC_PDPHY_TX_BUF_DATA_REG  0x62u
#define PMIC_PDPHY_RX_BUF_REG       0x80u
#define USBPD_MSG_TYPE_SRC_CAPS     0x01u
#define USBPD_MSG_TYPE_REQUEST      0x02u
#define PMIC_CHGR_STATUS            0x06u
#define PMIC_CHGR_ENABLE_CMD        0x42u
#define PMIC_CHGR_FCC_CFG           0x61u  // 50 mA/LSB on PM8150B (max 3000 mA)
#define PMIC_CHGR_FV_CFG            0x70u  // 3600 mV + 10 mV/LSB
#define PMIC_USBIN_APSD_STATUS      0x07u
#define PMIC_APSD_DONE_BIT          0x01u
#define PMIC_USBIN_APSD_RESULT_STS  0x08u
#define PMIC_APSD_SDP_BIT           (1u << 0)
#define PMIC_APSD_CDP_BIT           (1u << 2)
#define PMIC_APSD_DCP_BIT           (1u << 3)
#define PMIC_APSD_QC2_BIT           (1u << 5)
#define PMIC_APSD_QC3_BIT           (1u << 6)
#define PMIC_USBIN_CMD_IL           0x40u
#define PMIC_USBIN_SUSPEND_BIT      (1u << 0)
#define PMIC_USBIN_CMD_APSD         0x41u
#define PMIC_USBIN_CMD_ICL_OVERRIDE 0x42u  // smb5-reg.h: CMD_ICL_OVERRIDE_REG
#define PMIC_USBIN_ICL_OVERRIDE_BIT (1u << 0)
#define PMIC_USBIN_ADAPTER_ALLOW    0x60u
#define PMIC_USBIN_ALLOW_5V_TO_9V   0x03u
#define PMIC_USBIN_OPTIONS_1_CFG    0x62u
#define PMIC_USBIN_HVDCP_EN_BIT     (1u << 2)
#define PMIC_USBIN_AUTO_SRC_DET_BIT (1u << 3)
#define PMIC_USBIN_HVDCP_AUTO_BIT   (1u << 5)
#define PMIC_USBIN_LOAD_CFG         0x65u
#define PMIC_USBIN_ICL_OVRD_APSD    (1u << 4)
#define PMIC_USBIN_ICL_OPTIONS      0x66u
#define PMIC_USBIN_MODE_CHG_BIT     (1u << 0)
#define PMIC_USBIN_ICL_CFG          0x70u  // 50 mA/LSB
#define PMIC_USBIN_AICL_OPTIONS_CFG 0x80u
#define PMIC_USBIN_SUSP_ON_COLLAPSE (1u << 7)
#define PMIC_MISC_WDOG_PET_CMD        0x43u
#define PMIC_MISC_WD_CFG              0x51u
#define PMIC_MISC_WDOG_TIMER_EN_BIT   (1u << 0)
#define PMIC_MISC_SNARL_BARK_BITE_CFG 0x53u
#define PMIC_MISC_BITE_DIS_CHG_BIT    (1u << 7)
#define PMIC_TYPEC_SNK_STATUS       0x06u
#define PMIC_TYPEC_SNK_RP_3P0A_BIT  (1u << 1)  // PM8150B smb5-reg.h: BIT(1)=3.0A
#define PMIC_TYPEC_SNK_RP_1P5A_BIT  (1u << 2)  // BIT(2)=1.5A
#define PMIC_TYPEC_SNK_RP_STD_BIT   (1u << 3)  // BIT(3)=Default 500mA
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

static int pump_i2c_read_reg(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *val)
{
    auto *bus = static_cast<struct enuma_geni_i2c *>(ctx);
    if (!bus || !val)
        return -1;
    return enuma_geni_i2c_reg_read(bus, addr7, reg, val, 1u);
}

static int pump_i2c_write_reg(void *ctx, uint8_t addr7, uint8_t reg, uint8_t val)
{
    auto *bus = static_cast<struct enuma_geni_i2c *>(ctx);
    if (!bus)
        return -1;
    return enuma_geni_i2c_reg_write8(bus, addr7, reg, val);
}

static void pump_delay_ms(void *, uint32_t ms)
{
    if (ms > 0u)
        IOSleep(ms);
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

struct spmi_write_chnl {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    void *va = nullptr;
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
    struct bq_pack_bus m_pumpBus = {};
    IOMemoryDescriptor *m_spmiObsDesc = nullptr;
    IOMemoryMap *m_spmiObsMap = nullptr;
    struct spmi_write_chnl m_chgrChnl = {};
    struct spmi_write_chnl m_usbinChnl = {};
    struct spmi_write_chnl m_miscChnl = {};
    struct spmi_write_chnl m_pdphyChnl = {};
    int m_chgrApid = -1;
    int m_miscApid = -1;
    int m_usbinApid = -1;
    int m_typecApid = -1;
    int m_pdphyApid = -1;
    int m_rtcApid = -1;
    struct bq25970_dev m_pumpMaster = {};
    struct bq25970_dev m_pumpSlave = {};
    struct enuma_pps_pm m_ppsPm = {};
    struct usbpd_pps_cap m_ppsCap = {};
    uint32_t m_ppsEnabled = 1u;
    bool m_pumpMasterReady = false;
    bool m_pumpSlaveReady = false;
    bool m_ppsPmReady = false;
    bool m_pdphyEnabled = false;
    bool m_ppsActive = false;
    uint8_t m_pdMsgId = 0u;
    uint32_t m_lastPpsRdo = 0u;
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
    uint32_t m_fastchgEnabled = 1u;
    uint32_t m_fgFailStreak = 0u;
    uint32_t m_extDropStreak = 0u;
    bool m_debouncedExt = false;
    uint32_t m_chgDropStreak = 0u;
    bool m_debouncedChg = false;
    bool m_hvdcpConfigured = false;
    bool m_wdogEnabled = false;
    bool m_hasAppliedFastchg = false;
    uint32_t m_appliedIclMa = 0u;
    uint32_t m_appliedFccMa = 0u;
    uint32_t m_appliedFvMv = 0u;
    bool m_appliedChgEn = false;
    uint8_t m_appliedApsdRes = 0u;
    struct bq_pack_sample m_lastM = {};
    struct bq_pack_sample m_lastS = {};
    bool m_hasLastM = false;
    bool m_hasLastS = false;
    bool m_latchedFull = false;
    bool m_pubAdapterValid = false;
    uint32_t m_pubAdapterWatts = 0u;
    uint32_t m_pubAdapterCurrMa = 0u;
    uint32_t m_pubAdapterVoltMv = 0u;
    uint32_t m_pendAdapterWatts = 0u;
    uint32_t m_pendAdapterCurrMa = 0u;
    uint32_t m_pendAdapterVoltMv = 0u;
    uint32_t m_pendAdapterStreak = 0u;
    bool m_hasPublishedState = false;
    bool m_pubExt = false;
    bool m_pubChg = false;
    uint32_t m_pubSocPct = 0xFFFFFFFFu;
    uint32_t m_screenOffSkipTicks = 0u;

    bool initPackBus(struct bq_pack_bus *pack, uint64_t phys, unsigned wrap, unsigned se);
    void releasePackBus(struct bq_pack_bus *pack);
    bool initChargePumps();
    void disablePpsPumps(bool clear_cap);
    bool pollPdphySourceCaps();
    bool sendPdphyRdo(uint32_t rdo);
    void updatePpsDiag(const struct enuma_pps_pm_output *out);
    void initSymbols();
    void releaseSymbols();
    void setPSNumber32(const OSSymbol *key, uint32_t value);
    void setPSNumberSigned32(const OSSymbol *key, int32_t value);
    bool mapSpmiWriteChnl(int apid, bool ee0, struct spmi_write_chnl *out);
    void releaseSpmiWriteChnl(struct spmi_write_chnl *ch);
    bool initSpmiUsbin();
    void releaseSpmiUsbin();
    bool spmiReadByte(int apid, uint8_t reg, uint8_t *out);
    bool spmiWriteByte(void *chnl, uint8_t reg, uint8_t val);
    bool spmiRmwByte(int apid, void *chnl, uint8_t reg, uint8_t mask, uint8_t val);
    bool readUsbinPresent(struct usbin_spmi_sample *out);
    void updateFastCharging(bool ext, const struct usbin_spmi_sample &spmi,
                            bool both_packs_ok, uint32_t soc_pct,
                            int32_t max_temp_c, int32_t min_temp_c,
                            int32_t max_temp_dc,
                            uint32_t max_volt_mv, uint32_t volt_diff_mv,
                            uint32_t *out_icl_ma, uint32_t *out_volt_mv,
                            bool *out_spmi_ok);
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

void EnumaBattery::updatePpsDiag(const struct enuma_pps_pm_output *out)
{
    const uint32_t flags =
        (out ? (out->fault_reason & 0xFFFFu) : (m_ppsPm.fault_reason & 0xFFFFu)) |
        ((m_pumpMasterReady && m_pumpMaster.enabled) ? (1u << 16) : 0u) |
        ((m_pumpSlaveReady && m_pumpSlave.enabled) ? (1u << 17) : 0u) |
        (m_ppsCap.valid ? (1u << 18) : 0u) |
        (m_ppsPmReady ? (1u << 19) : 0u);
    enuma_pps_diag[0] = out ? static_cast<uint32_t>(out->state)
                            : static_cast<uint32_t>(m_ppsPm.state);
    enuma_pps_diag[1] = out ? out->req_vbus_mv : m_ppsPm.req_vbus_mv;
    enuma_pps_diag[2] = out ? out->req_ibus_ma : m_ppsPm.req_ibus_ma;
    enuma_pps_diag[3] = flags;
}

bool EnumaBattery::initChargePumps()
{
    m_pumpMasterReady = false;
    m_pumpSlaveReady = false;
    m_ppsPmReady = false;
    if (!initPackBus(&m_pumpBus, ENUMA_PUMP_I2C_PHYS, ENUMA_PUMP_I2C_WRAP, ENUMA_PUMP_I2C_SE))
        return false;

    struct bq25970_bus_ops ops = {};
    ops.ctx = &m_pumpBus.i2c;
    ops.i2c_read_reg = pump_i2c_read_reg;
    ops.i2c_write_reg = pump_i2c_write_reg;
    ops.delay_ms = pump_delay_ms;

    if (bq25970_init(&m_pumpMaster, &ops, BQ25970_ADDR_MASTER, 1) == BQ25970_OK)
        m_pumpMasterReady = true;
    if (bq25970_init(&m_pumpSlave, &ops, BQ25970_ADDR_SLAVE, 0) == BQ25970_OK)
        m_pumpSlaveReady = true;

    if (m_pumpMasterReady) {
        struct bq25970_dev *slave_ptr = m_pumpSlaveReady ? &m_pumpSlave : nullptr;
        if (enuma_pps_pm_init(&m_ppsPm, &m_pumpMaster, slave_ptr) == USBPD_OK)
            m_ppsPmReady = true;
    }
    updatePpsDiag(nullptr);
    return m_ppsPmReady;
}

void EnumaBattery::disablePpsPumps(bool clear_cap)
{
    if (m_ppsPmReady) {
        enuma_pps_pm_reset(&m_ppsPm);
    } else {
        if (m_pumpSlaveReady)
            (void)bq25970_set_enable(&m_pumpSlave, 0);
        if (m_pumpMasterReady)
            (void)bq25970_set_enable(&m_pumpMaster, 0);
    }
    if (m_ppsActive) {
        // Force PM8150B SMB5 registers to be re-applied cleanly on fallback.
        m_hasAppliedFastchg = false;
    }
    m_ppsActive = false;
    m_lastPpsRdo = 0u;
    if (clear_cap) {
        m_ppsCap = {};
        if (m_pdphyEnabled && m_pdphyChnl.va) {
            (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_EN_CONTROL_REG, 0x00u);
            m_pdphyEnabled = false;
        }
    }
    updatePpsDiag(nullptr);
}

bool EnumaBattery::pollPdphySourceCaps()
{
    if (m_pdphyApid < 0 || !m_pdphyChnl.va)
        return false;
    if (!m_pdphyEnabled) {
        // Configure PM8150B PDPHY as USB-PD 3.0 Sink/UFP (spec_rev=2 << 1 = 0x04) and enable.
        bool ok = spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_MSG_CONFIG_REG, 0x04u);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, 0xFFu);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_EN_CONTROL_REG, 0x01u);
        if (!ok)
            return false;
        m_pdphyEnabled = true;
    }

    uint8_t irq_sts = 0u;
    if (!spmiReadByte(m_pdphyApid, PMIC_PDPHY_INT_LATCHED_STS, &irq_sts))
        return false;
    if ((irq_sts & PMIC_PDPHY_INT_MSG_RX_BIT) == 0u)
        return false;

    uint8_t rx_size = 0u;
    bool ok = spmiReadByte(m_pdphyApid, PMIC_PDPHY_RX_SIZE_REG, &rx_size);
    // Hardware stores (num_bytes - 1) in bits [4:0] (or 0..31); clamp to max 30 bytes (2B hdr + 7*4B PDOs).
    uint32_t total_bytes = static_cast<uint32_t>(rx_size & 0x1Fu) + 1u;
    if (!ok || total_bytes < 6u || total_bytes > 30u) {
        (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_MSG_RX_BIT);
        return false;
    }

    uint8_t buf[30] = {};
    for (uint32_t i = 0; i < total_bytes; ++i) {
        if (!spmiReadByte(m_pdphyApid, static_cast<uint8_t>(PMIC_PDPHY_RX_BUF_REG + i), &buf[i])) {
            (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_MSG_RX_BIT);
            return false;
        }
    }
    (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_MSG_RX_BIT);

    const uint16_t hdr = static_cast<uint16_t>(buf[0]) | (static_cast<uint16_t>(buf[1]) << 8);
    const uint8_t msg_type = static_cast<uint8_t>(hdr & 0x1Fu);
    const uint8_t num_objs = static_cast<uint8_t>((hdr >> 12) & 0x07u);
    if (msg_type != USBPD_MSG_TYPE_SRC_CAPS || num_objs == 0u || num_objs > 7u)
        return false;
    if (total_bytes < static_cast<uint32_t>(2u + num_objs * 4u))
        return false;

    uint32_t pdos[7] = {};
    for (uint8_t i = 0; i < num_objs; ++i) {
        const uint32_t off = 2u + static_cast<uint32_t>(i) * 4u;
        pdos[i] = static_cast<uint32_t>(buf[off]) |
                  (static_cast<uint32_t>(buf[off + 1u]) << 8) |
                  (static_cast<uint32_t>(buf[off + 2u]) << 16) |
                  (static_cast<uint32_t>(buf[off + 3u]) << 24);
    }

    struct usbpd_pps_cap cap = {};
    if (usbpd_parse_source_caps(pdos, num_objs, &cap) == USBPD_OK && cap.valid) {
        m_ppsCap = cap;
        printf("enuma battery: USB-PD PPS APDO pos=%u %u-%umV %umA (%umW)\n",
               cap.obj_pos, cap.min_mv, cap.max_mv, cap.max_ma, cap.max_power_mw);
        return true;
    }
    return false;
}

bool EnumaBattery::sendPdphyRdo(uint32_t rdo)
{
    if (!m_pdphyEnabled || !m_pdphyChnl.va || rdo == 0u)
        return false;
    const uint16_t hdr = static_cast<uint16_t>((1u << 12) |
                                               ((static_cast<uint16_t>(m_pdMsgId++ & 0x07u)) << 9) |
                                               (2u << 6) |
                                               USBPD_MSG_TYPE_REQUEST);
    bool ok = spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_TX_BUF_HDR_REG, static_cast<uint8_t>(hdr & 0xFFu));
    ok = ok && spmiWriteByte(m_pdphyChnl.va, static_cast<uint8_t>(PMIC_PDPHY_TX_BUF_HDR_REG + 1u),
                             static_cast<uint8_t>((hdr >> 8) & 0xFFu));
    for (uint32_t i = 0; i < 4u && ok; ++i) {
        ok = spmiWriteByte(m_pdphyChnl.va, static_cast<uint8_t>(PMIC_PDPHY_TX_BUF_DATA_REG + i),
                           static_cast<uint8_t>((rdo >> (i * 8u)) & 0xFFu));
    }
    ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_TX_SIZE_REG, 5u);     // 6 bytes - 1
    ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x05u); // SEND_MSG | SOP
    return ok;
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

bool EnumaBattery::mapSpmiWriteChnl(int apid, bool ee0, struct spmi_write_chnl *out)
{
    if (apid < 0 || !ee0 || !out)
        return false;
    uint64_t phys = ENUMA_SPMI_CHNLS_PHYS + static_cast<uint64_t>(apid) * SPMI_CHNL_STRIDE;
    out->desc = IOMemoryDescriptor::withPhysicalAddress(phys, SPMI_CHNL_MAP_SIZE, kIODirectionInOut);
    out->map = out->desc ? out->desc->map(kIOMapInhibitCache) : nullptr;
    if (!out->map) {
        OSSafeReleaseNULL(out->desc);
        out->va = nullptr;
        return false;
    }
    out->va = reinterpret_cast<void *>(out->map->getVirtualAddress());
    return true;
}

void EnumaBattery::releaseSpmiWriteChnl(struct spmi_write_chnl *ch)
{
    if (!ch)
        return;
    ch->va = nullptr;
    OSSafeReleaseNULL(ch->map);
    OSSafeReleaseNULL(ch->desc);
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
        { ENUMA_PPID_PDPHY,  &m_pdphyApid, -1, false },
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

    mapSpmiWriteChnl(slots[0].found, slots[0].ee0, &m_chgrChnl);
    mapSpmiWriteChnl(slots[1].found, slots[1].ee0, &m_miscChnl);
    mapSpmiWriteChnl(slots[2].found, slots[2].ee0, &m_usbinChnl);
    mapSpmiWriteChnl(slots[4].found, slots[4].ee0, &m_pdphyChnl);
    return true;
}

void EnumaBattery::releaseSpmiUsbin()
{
    m_chgrApid = -1;
    m_miscApid = -1;
    m_usbinApid = -1;
    m_typecApid = -1;
    m_pdphyApid = -1;
    m_rtcApid = -1;
    releaseSpmiWriteChnl(&m_chgrChnl);
    releaseSpmiWriteChnl(&m_usbinChnl);
    releaseSpmiWriteChnl(&m_miscChnl);
    releaseSpmiWriteChnl(&m_pdphyChnl);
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

bool EnumaBattery::spmiWriteByte(void *chnl, uint8_t reg, uint8_t val)
{
    if (!chnl)
        return false;
    bat_mmio_wr(chnl, 0x10u, static_cast<uint32_t>(val));
    uint32_t cmd = (SPMI_OP_EXT_WRITEL << 27) | (static_cast<uint32_t>(reg) << 4);
    bat_mmio_wr(chnl, 0x00u, cmd);
    for (unsigned i = 0; i < 200u; ++i) {
        uint32_t st = bat_mmio_rd(chnl, 0x08u);
        if (st & 1u)
            return (st & 0x0Eu) == 0u;
        IODelay(5);
    }
    return false;
}

bool EnumaBattery::spmiRmwByte(int apid, void *chnl, uint8_t reg, uint8_t mask, uint8_t val)
{
    uint8_t cur = 0u;
    if (!spmiReadByte(apid, reg, &cur))
        return false;
    uint8_t next = static_cast<uint8_t>((cur & ~mask) | (val & mask));
    if (next == cur)
        return true;
    return spmiWriteByte(chnl, reg, next);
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

static inline int32_t dk_to_celsius_floor(uint16_t temp_dk)
{
    int32_t dc = static_cast<int32_t>(temp_dk) - 2731;
    return (dc >= 0) ? (dc / 10) : ((dc - 9) / 10);
}

void EnumaBattery::updateFastCharging(bool ext, const struct usbin_spmi_sample &spmi,
                                      bool both_packs_ok, uint32_t soc_pct,
                                      int32_t max_temp_c, int32_t min_temp_c,
                                      int32_t max_temp_dc,
                                      uint32_t max_volt_mv, uint32_t volt_diff_mv,
                                      uint32_t *out_icl_ma, uint32_t *out_volt_mv,
                                      bool *out_spmi_ok)
{
    uint32_t adapter_icl_ma = 500u;
    uint32_t adapter_volt_mv = 5000u;

    if (!ext) {
        disablePpsPumps(true);
        m_wdogEnabled = false;
        m_hasAppliedFastchg = false;
        if (out_icl_ma) *out_icl_ma = 0u;
        if (out_volt_mv) *out_volt_mv = 0u;
        if (out_spmi_ok) *out_spmi_ok = true;
        return;
    }

    uint8_t apsd_sts = 0u, apsd_res = 0u;
    bool apsd_sts_ok = (m_usbinApid >= 0) && spmiReadByte(m_usbinApid, PMIC_USBIN_APSD_STATUS, &apsd_sts);
    bool apsd_done = apsd_sts_ok && ((apsd_sts & PMIC_APSD_DONE_BIT) != 0u);
    bool apsd_res_ok = !apsd_done;
    if (apsd_done) {
        uint8_t raw_res = 0u;
        if (spmiReadByte(m_usbinApid, PMIC_USBIN_APSD_RESULT_STS, &raw_res)) {
            apsd_res = raw_res;
            apsd_res_ok = true;
        }
    }

    const bool is_hvdcp = (apsd_res & (PMIC_APSD_QC2_BIT | PMIC_APSD_QC3_BIT)) != 0u;
    const bool is_cdp   = (apsd_res & PMIC_APSD_CDP_BIT) != 0u;
    const bool is_dcp   = (apsd_res & PMIC_APSD_DCP_BIT) != 0u;
    const bool rp_3p0a  = spmi.snk_ok && ((spmi.snk & PMIC_TYPEC_SNK_RP_3P0A_BIT) != 0u);
    const bool rp_1p5a  = spmi.snk_ok && ((spmi.snk & PMIC_TYPEC_SNK_RP_1P5A_BIT) != 0u);
    // If USB CDC-ACM is enumerated on a PC host port (enuma_usb_diag[0] >= 4), cap ICL at 500mA
    // so we never trip PC USB VBUS overcurrent / brownout even if the host port advertises Rp 3.0A.
    const uint32_t usb_st = (&enuma_usb_diag != nullptr)
        ? __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_RELAXED)
        : 0u;
    const bool pc_usb_host = (usb_st == 4u || usb_st == 5u) &&
                             ((apsd_res & PMIC_APSD_SDP_BIT) != 0u);

    uint32_t target_icl_ma = 500u;
    uint32_t target_fcc_ma = 1500u;
    // Per USB Type-C spec & Qualcomm smb5-lib.c, Type-C CC Rp (3.0A / 1.5A) takes precedence
    // over BC1.2 SDP for pure chargers/power banks (like Cuktech 10), unless connected to a PC USB host.
    if (pc_usb_host) {
        target_icl_ma = 500u;
        target_fcc_ma = 1500u;
    } else if (apsd_done && is_hvdcp) {
        target_icl_ma = 1800u;
        target_fcc_ma = 3000u;
        adapter_volt_mv = 9000u;
    } else if (rp_3p0a) {
        target_icl_ma = 2800u;
        target_fcc_ma = 3000u;
    } else if (apsd_done && is_dcp) {
        target_icl_ma = 1800u;
        target_fcc_ma = 2800u;
    } else if (rp_1p5a || (apsd_done && is_cdp)) {
        target_icl_ma = 1500u;
        target_fcc_ma = 2000u;
    } else {
        target_icl_ma = 500u;
        target_fcc_ma = 1500u;
    }

    if (m_fastchgEnabled == 0u) {
        disablePpsPumps(true);
        uint8_t icl_reg = 0u;
        bool icl_ok = (m_usbinApid >= 0) && spmiReadByte(m_usbinApid, PMIC_USBIN_ICL_CFG, &icl_reg);
        if (icl_ok && icl_reg > 0u)
            adapter_icl_ma = static_cast<uint32_t>(icl_reg) * 50u;
        else
            adapter_icl_ma = 1500u;
        if (out_icl_ma) *out_icl_ma = adapter_icl_ma;
        if (out_volt_mv) *out_volt_mv = adapter_volt_mv;
        if (out_spmi_ok) *out_spmi_ok = (m_usbinApid < 0) || icl_ok;
        return;
    }

    // One-time HVDCP 5V-9V (NEVER 12V, disabled on PC USB host), disable suspend-on-collapse, & ICL override setup.
    if (m_usbinChnl.va && !m_hvdcpConfigured) {
        bool ok = true;
        ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_ADAPTER_ALLOW,
                               0x0Fu, PMIC_USBIN_ALLOW_5V_TO_9V);
        const uint8_t hvdcp_val = pc_usb_host
            ? PMIC_USBIN_AUTO_SRC_DET_BIT
            : static_cast<uint8_t>(PMIC_USBIN_HVDCP_EN_BIT | PMIC_USBIN_AUTO_SRC_DET_BIT | PMIC_USBIN_HVDCP_AUTO_BIT);
        ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_OPTIONS_1_CFG,
                               PMIC_USBIN_HVDCP_EN_BIT | PMIC_USBIN_AUTO_SRC_DET_BIT | PMIC_USBIN_HVDCP_AUTO_BIT,
                               hvdcp_val);
        ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_AICL_OPTIONS_CFG,
                               PMIC_USBIN_SUSP_ON_COLLAPSE, 0u);
        ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_LOAD_CFG,
                               PMIC_USBIN_ICL_OVRD_APSD, PMIC_USBIN_ICL_OVRD_APSD);
        ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_ICL_OPTIONS,
                               PMIC_USBIN_MODE_CHG_BIT, PMIC_USBIN_MODE_CHG_BIT);
        if (ok)
            m_hvdcpConfigured = true;
    }

    // Mandatory Dual-Pack JEITA & Voltage Safety Guards.
    uint32_t target_fv_mv = 4400u;
    bool target_chg_en = true;

    if (m_fgFailStreak > 3u) {
        if (target_icl_ma > 500u) target_icl_ma = 500u;
        if (target_fcc_ma > 1500u) target_fcc_ma = 1500u;
    }

    if (max_temp_c >= 50 || min_temp_c < 0) {
        target_chg_en = false;
        target_fcc_ma = 0u;
    } else {
        target_chg_en = true;
        if (max_temp_c >= 45) {
            if (target_fcc_ma > 1000u) target_fcc_ma = 1000u;
            target_fv_mv = 4100u;
        } else if (max_temp_c >= 42) {
            if (target_fcc_ma > 2000u) target_fcc_ma = 2000u;
            target_fv_mv = 4400u;
        }
        if (min_temp_c < 10) {
            if (target_fcc_ma > 1500u) target_fcc_ma = 1500u;
        }
        if (max_volt_mv >= 4450u || volt_diff_mv > 150u) {
            if (target_fcc_ma > 1000u) target_fcc_ma = 1000u;
        }
        if (&enuma_thermal_state != nullptr && enuma_thermal_state.active != 0u) {
            const uint32_t soc_fcc_cap = enuma_thermal_state.chg_max_fcc_ma;
            if (soc_fcc_cap > 0u && target_fcc_ma > soc_fcc_cap)
                target_fcc_ma = soc_fcc_cap;
        }
    }

    if (target_fv_mv > 4400u)
        target_fv_mv = 4400u;

    // Tier 3 (33W-65W USB-PD 3.0 PPS + Dual BQ25970 Charge Pumps) with strict hardware safety invariants.
    // NEVER activate when pc_usb_host == true (or USB CDC-ACM is enumerated on a PC host port).
    const bool any_pc_usb = pc_usb_host || (usb_st == 4u || usb_st == 5u);
    uint32_t thermal_active = 0u;
    uint32_t thermal_level = 0u;
    uint32_t thermal_fcc_cap = 0u;
    if (&enuma_thermal_state != nullptr && enuma_thermal_state.active != 0u) {
        thermal_active = 1u;
        thermal_level = enuma_thermal_state.level;
        thermal_fcc_cap = enuma_thermal_state.chg_max_fcc_ma;
    }

    bool pps_pumps_switching = false;
    uint32_t pps_report_vbus_mv = 0u;
    uint32_t pps_report_ibus_ma = 0u;

    if (any_pc_usb || m_ppsEnabled == 0u || !m_ppsPmReady) {
        if (m_ppsActive || m_ppsCap.valid || m_pdphyEnabled ||
            (m_pumpMasterReady && m_pumpMaster.enabled) ||
            (m_pumpSlaveReady && m_pumpSlave.enabled)) {
            disablePpsPumps(any_pc_usb || m_ppsEnabled == 0u);
        }
    } else {
        struct enuma_pps_gate_input gate = {};
        gate.ext_connected = 1u;
        gate.pc_usb_host = 0u;
        gate.pps_cap_valid = 1u; // pre-check before touching PDPHY
        gate.both_packs_ok = both_packs_ok ? 1u : 0u;
        gate.fg_fail_streak = m_fgFailStreak;
        gate.soc_pct = soc_pct;
        gate.min_temp_c = min_temp_c;
        gate.max_temp_c = max_temp_c;
        gate.max_volt_mv = max_volt_mv;
        gate.volt_diff_mv = volt_diff_mv;
        gate.thermal_active = thermal_active;
        gate.thermal_level = thermal_level;
        gate.thermal_chg_max_fcc_ma = thermal_fcc_cap;

        if (!m_ppsCap.valid && enuma_pps_check_safety_gate(&gate) == 1) {
            (void)pollPdphySourceCaps();
        }

        gate.pps_cap_valid = m_ppsCap.valid;
        if (enuma_pps_check_safety_gate(&gate) == 1) {
            struct enuma_pps_pm_input pps_in = {};
            pps_in.pd_connected = 1u;
            pps_in.vbat_mv = max_volt_mv;
            pps_in.vbatt_diff_mv = volt_diff_mv;
            pps_in.batt_temp_dc = max_temp_dc;
            pps_in.soc_thermal_level = thermal_level;
            pps_in.pps_cap = m_ppsCap;

            struct enuma_pps_pm_output pps_out = {};
            if (enuma_pps_pm_step(&m_ppsPm, &pps_in, &pps_out) == USBPD_OK) {
                updatePpsDiag(&pps_out);
                if (pps_out.rdo != 0u && pps_out.rdo != m_lastPpsRdo) {
                    if (sendPdphyRdo(pps_out.rdo))
                        m_lastPpsRdo = pps_out.rdo;
                }
                if (pps_out.state == PPS_PM_FAULT_EXIT) {
                    printf("enuma battery: PPS fault=0x%x -> disabling BQ25970 pumps, falling back to PM8150B\n",
                           pps_out.fault_reason);
                    disablePpsPumps(false);
                } else if (pps_out.state == PPS_PM_ENTRY ||
                           pps_out.state == PPS_PM_SINGLE_PUMP ||
                           pps_out.state == PPS_PM_DUAL_PUMP ||
                           pps_out.state == PPS_PM_TAPER) {
                    m_ppsActive = true;
                    if (pps_out.master_en || pps_out.slave_en) {
                        pps_pumps_switching = true;
                        pps_report_vbus_mv = pps_out.req_vbus_mv;
                        pps_report_ibus_ma = pps_out.req_ibus_ma;
                        // Hold PM8150B SMB5 buck in safe low-current standby while 2:1 pumps carry bulk current.
                        target_icl_ma = 500u;
                        target_fcc_ma = 500u;
                        target_chg_en = false;
                    }
                } else {
                    m_ppsActive = false;
                }
            } else {
                disablePpsPumps(false);
            }
        } else if (m_ppsActive ||
                   (m_pumpMasterReady && m_pumpMaster.enabled) ||
                   (m_pumpSlaveReady && m_pumpSlave.enabled)) {
            printf("enuma battery: PPS safety gate tripped (packs=%d fg=%u soc=%u t=%d..%d v=%u dv=%u th=%u/%u) -> PM8150B fallback\n",
                   both_packs_ok ? 1 : 0, m_fgFailStreak, soc_pct, min_temp_c, max_temp_c,
                   max_volt_mv, volt_diff_mv, thermal_level, thermal_fcc_cap);
            disablePpsPumps(false);
        }
    }

    // Hardware bark/bite watchdog on MISC (0x216): enable once per attach and pet every 3s tick.
    if (m_miscChnl.va) {
        if (!m_wdogEnabled) {
            bool bite_ok = spmiRmwByte(m_miscApid, m_miscChnl.va,
                                       PMIC_MISC_SNARL_BARK_BITE_CFG,
                                       PMIC_MISC_BITE_DIS_CHG_BIT,
                                       PMIC_MISC_BITE_DIS_CHG_BIT);
            bool en_ok = spmiRmwByte(m_miscApid, m_miscChnl.va,
                                     PMIC_MISC_WD_CFG,
                                     PMIC_MISC_WDOG_TIMER_EN_BIT,
                                     PMIC_MISC_WDOG_TIMER_EN_BIT);
            if (bite_ok && en_ok)
                m_wdogEnabled = true;
        }
        spmiWriteByte(m_miscChnl.va, PMIC_MISC_WDOG_PET_CMD, 0x01u);
    }

    // Only write SMB5 registers when target values change.
    const bool need_icl = m_usbinChnl.va && (!m_hasAppliedFastchg || target_icl_ma != m_appliedIclMa);
    const bool need_fv  = m_chgrChnl.va  && (!m_hasAppliedFastchg || target_fv_mv != m_appliedFvMv);
    const bool need_fcc = m_chgrChnl.va  && (!m_hasAppliedFastchg || target_fcc_ma != m_appliedFccMa);
    const bool need_en  = m_chgrChnl.va  && (!m_hasAppliedFastchg || target_chg_en != m_appliedChgEn);
    const bool changed  = !m_hasAppliedFastchg ||
                          target_icl_ma != m_appliedIclMa ||
                          target_fcc_ma != m_appliedFccMa ||
                          target_fv_mv  != m_appliedFvMv  ||
                          target_chg_en != m_appliedChgEn ||
                          apsd_res      != m_appliedApsdRes;

    bool all_ok = true;
    if (need_en && !target_chg_en) {
        if (spmiWriteByte(m_chgrChnl.va, PMIC_CHGR_ENABLE_CMD, 0x00u))
            m_appliedChgEn = false;
        else
            all_ok = false;
    }
    if (need_fv) {
        uint8_t fv_reg = static_cast<uint8_t>((target_fv_mv - 3600u) / 10u);
        if (spmiWriteByte(m_chgrChnl.va, PMIC_CHGR_FV_CFG, fv_reg))
            m_appliedFvMv = target_fv_mv;
        else
            all_ok = false;
    }
    if (need_fcc) {
        const uint32_t clamped_fcc = (target_fcc_ma > 3000u) ? 3000u : target_fcc_ma;
        uint8_t fcc_reg = static_cast<uint8_t>(clamped_fcc / 50u);
        if (spmiWriteByte(m_chgrChnl.va, PMIC_CHGR_FCC_CFG, fcc_reg))
            m_appliedFccMa = target_fcc_ma;
        else
            all_ok = false;
    }
    if (!need_icl && m_usbinChnl.va && spmi.usbin_ok && (spmi.usbin_rt & PMIC_USBIN_COLLAPSE_BIT)) {
        (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_IL, PMIC_USBIN_SUSPEND_BIT, 0u);
    }
    if (need_icl) {
        // Clear USBIN_SUSPEND, enable HC mode + ICL override after APSD, write ICL, then latch CMD_ICL_OVERRIDE.
        (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_IL, PMIC_USBIN_SUSPEND_BIT, 0u);
        if (target_icl_ma > 500u || pc_usb_host) {
            (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_LOAD_CFG,
                              PMIC_USBIN_ICL_OVRD_APSD, PMIC_USBIN_ICL_OVRD_APSD);
            (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_ICL_OPTIONS,
                              PMIC_USBIN_MODE_CHG_BIT, PMIC_USBIN_MODE_CHG_BIT);
        }
        uint8_t icl_reg = static_cast<uint8_t>(target_icl_ma / 50u);
        if (spmiWriteByte(m_usbinChnl.va, PMIC_USBIN_ICL_CFG, icl_reg)) {
            const uint8_t ovrd = (target_icl_ma > 500u || pc_usb_host) ? PMIC_USBIN_ICL_OVERRIDE_BIT : 0u;
            (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_ICL_OVERRIDE,
                              PMIC_USBIN_ICL_OVERRIDE_BIT, ovrd);
            m_appliedIclMa = target_icl_ma;
        } else {
            all_ok = false;
        }
    }
    if (need_en && target_chg_en) {
        if (spmiWriteByte(m_chgrChnl.va, PMIC_CHGR_ENABLE_CMD, 0x01u))
            m_appliedChgEn = true;
        else
            all_ok = false;
    }

    if (changed) {
        printf("enuma battery: fastchg apsd=0x%02x icl=%u fcc=%u fv=%u chg_en=%d tmax=%d vmax=%u\n",
               apsd_res, target_icl_ma, target_fcc_ma, target_fv_mv,
               target_chg_en ? 1 : 0, max_temp_c, max_volt_mv);
        m_appliedApsdRes = apsd_res;
    }
    if (all_ok && (m_usbinChnl.va || m_chgrChnl.va)) {
        m_appliedIclMa = target_icl_ma;
        m_appliedFccMa = target_fcc_ma;
        m_appliedFvMv  = target_fv_mv;
        m_appliedChgEn = target_chg_en;
        m_hasAppliedFastchg = true;
    }

    adapter_icl_ma = pps_pumps_switching ? pps_report_ibus_ma : target_icl_ma;
    if (pps_pumps_switching && pps_report_vbus_mv > 0u)
        adapter_volt_mv = pps_report_vbus_mv;
    {
        uint8_t icl_rb = 0u;
        if (m_usbinApid >= 0)
            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_ICL_CFG, &icl_rb);
        enuma_batt_diag[0] = (static_cast<uint32_t>(max_temp_c & 0xFFFF) << 16) | (max_volt_mv & 0xFFFFu);
        enuma_batt_diag[1] = target_icl_ma;
        enuma_batt_diag[2] = target_fcc_ma;
        enuma_batt_diag[3] = (static_cast<uint32_t>(spmi.snk) << 24) |
                             (static_cast<uint32_t>(apsd_sts) << 16) |
                             (static_cast<uint32_t>(apsd_res) << 8) |
                             (all_ok ? 1u : 0u);
        enuma_batt_diag[4] = (m_usbinChnl.va ? 1u : 0u) |
                             (m_chgrChnl.va ? 2u : 0u) |
                             (m_miscChnl.va ? 4u : 0u) |
                             (m_hasAppliedFastchg ? 8u : 0u) |
                             (m_hasLastM ? 16u : 0u) |
                             (m_hasLastS ? 32u : 0u);
        enuma_batt_diag[5] = static_cast<uint32_t>(icl_rb) * 50u;
    }
    if (out_icl_ma) *out_icl_ma = adapter_icl_ma;
    if (out_volt_mv) *out_volt_mv = adapter_volt_mv;
    if (out_spmi_ok) {
        *out_spmi_ok = ((m_usbinApid < 0) || (apsd_sts_ok && apsd_res_ok)) &&
                       ((m_typecApid < 0) || spmi.snk_ok);
    }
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
    bool rawOkM = readPack(&m_master, &m);
    bool rawOkS = readPack(&m_slave, &s);

    if (rawOkM || rawOkS) {
        m_fgFailStreak = 0u;
    } else if (m_fgFailStreak < 0xFFFFFFFFu) {
        ++m_fgFailStreak;
    }

    bool okM = rawOkM;
    bool okS = rawOkS;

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
    int32_t max_temp_c = 25;
    int32_t min_temp_c = 25;
    int32_t max_temp_dc = 250;
    uint32_t max_volt_mv = 0u;
    uint32_t volt_diff_mv = 0u;

    if (okM && okS) {
        volt_mv = (static_cast<uint32_t>(m.volt_mv) + static_cast<uint32_t>(s.volt_mv)) / 2u;
        curr_ma = static_cast<int32_t>(m.curr_ma) + static_cast<int32_t>(s.curr_ma);
        rem_mah = static_cast<uint32_t>(m.rem_mah) + static_cast<uint32_t>(s.rem_mah);
        full_mah = static_cast<uint32_t>(m.full_mah) + static_cast<uint32_t>(s.full_mah);
        soc_pct = (static_cast<uint32_t>(m.rsoc_pct) + static_cast<uint32_t>(s.rsoc_pct)) / 2u;
        temp_dk = (static_cast<uint32_t>(m.temp_dk) + static_cast<uint32_t>(s.temp_dk)) / 2u;
        int32_t tm = dk_to_celsius_floor(m.temp_dk);
        int32_t ts = dk_to_celsius_floor(s.temp_dk);
        max_temp_c = (tm > ts) ? tm : ts;
        min_temp_c = (tm < ts) ? tm : ts;
        uint16_t max_tdk = (m.temp_dk > s.temp_dk) ? m.temp_dk : s.temp_dk;
        max_temp_dc = static_cast<int32_t>(max_tdk) - 2731;
        max_volt_mv = (m.volt_mv > s.volt_mv) ? m.volt_mv : s.volt_mv;
        volt_diff_mv = (m.volt_mv > s.volt_mv)
            ? static_cast<uint32_t>(m.volt_mv - s.volt_mv)
            : static_cast<uint32_t>(s.volt_mv - m.volt_mv);
    } else if (okM) {
        volt_mv = m.volt_mv;
        curr_ma = m.curr_ma;
        rem_mah = m.rem_mah;
        full_mah = m.full_mah ? m.full_mah : ENUMA_BAT_DESIGN_EACH_MAH;
        soc_pct = m.rsoc_pct;
        temp_dk = m.temp_dk;
        max_temp_c = min_temp_c = dk_to_celsius_floor(m.temp_dk);
        max_temp_dc = static_cast<int32_t>(m.temp_dk) - 2731;
        max_volt_mv = m.volt_mv;
        volt_diff_mv = 0u;
    } else {
        volt_mv = s.volt_mv;
        curr_ma = s.curr_ma;
        rem_mah = s.rem_mah;
        full_mah = s.full_mah ? s.full_mah : ENUMA_BAT_DESIGN_EACH_MAH;
        soc_pct = s.rsoc_pct;
        temp_dk = s.temp_dk;
        max_temp_c = min_temp_c = dk_to_celsius_floor(s.temp_dk);
        max_temp_dc = static_cast<int32_t>(s.temp_dk) - 2731;
        max_volt_mv = s.volt_mv;
        volt_diff_mv = 0u;
    }

    if (soc_pct > 100u) soc_pct = 100u;
    if (full_mah == 0u) full_mah = ENUMA_BAT_DESIGN_TOTAL_MAH;

    struct usbin_spmi_sample spmi = {};
    bool usb_in = readUsbinPresent(&spmi);
    if (usb_in) {
        m_extDropStreak = 0u;
        m_debouncedExt = true;
    } else if (m_debouncedExt && (spmi.usbin_ok || spmi.misc_ok)) {
        if (++m_extDropStreak >= 2u) {
            m_debouncedExt = false;
        }
    }
    bool ext = m_debouncedExt;
    uint32_t adapter_icl_ma = 500u;
    uint32_t adapter_volt_mv = 5000u;
    bool adapter_spmi_ok = true;
    const bool both_packs_ok = rawOkM && rawOkS && (m_fgFailStreak == 0u);
    updateFastCharging(ext, spmi, both_packs_ok, soc_pct, max_temp_c, min_temp_c,
                       max_temp_dc, max_volt_mv, volt_diff_mv,
                       &adapter_icl_ma, &adapter_volt_mv, &adapter_spmi_ok);
    if (soc_pct >= 100u)
        m_latchedFull = true;
    else if (soc_pct <= 98u)
        m_latchedFull = false;
    bool full = m_latchedFull;
    uint8_t chgr_sts = 0u;
    bool chgr_ok = (m_chgrApid >= 0) && spmiReadByte(m_chgrApid, PMIC_CHGR_STATUS, &chgr_sts);
    bool raw_charging = false;
    if (ext && !full) {
        uint8_t stage = chgr_sts & 0x07u;
        bool stage_active = (stage >= 1u && stage <= 4u) || (stage == 0u && volt_mv < 3200u);
        bool usbin_healthy = spmi.usbin_ok
            ? ((spmi.usbin_rt & (PMIC_USBIN_UV_BIT | PMIC_USBIN_OV_BIT)) == 0u)
            : true;
        raw_charging = (chgr_ok && stage_active && usbin_healthy) || (curr_ma > 50);
    }
    // Debounce IsCharging true->false for 3 ticks (9s) while ext && !full so brief 500mA load
    // dips never flap IsCharging and spuriously wake the display.
    if (!ext || full) {
        m_chgDropStreak = 0u;
        m_debouncedChg = false;
    } else if (raw_charging) {
        m_chgDropStreak = 0u;
        m_debouncedChg = true;
    } else if (m_debouncedChg) {
        if (++m_chgDropStreak >= 3u) {
            m_debouncedChg = false;
        }
    }
    bool charging = m_debouncedChg;

    const bool state_changed = !m_hasLogged || m_lastLoggedExt != ext || m_lastLoggedChg != charging;
    if (state_changed || (m_pollCount % 10u) == 0u) {
#if !defined(ENUMA_DIAG_LEVEL) || ENUMA_DIAG_LEVEL >= 2
        printf("enuma battery: poll ext=%d chg=%d usbin=0x%02x(%d) snk=0x%02x(%d) misc=0x%02x(%d) chgr=0x%02x(%d) curr=%d soc=%u\n",
               ext ? 1 : 0, charging ? 1 : 0,
               spmi.usbin_rt, spmi.usbin_ok ? 1 : 0,
               spmi.snk, spmi.snk_ok ? 1 : 0,
               spmi.misc, spmi.misc_ok ? 1 : 0,
               chgr_sts, chgr_ok ? 1 : 0,
               curr_ma, soc_pct);
#endif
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

    const bool ext_changed = !m_hasPublishedState || (ext != m_pubExt);
    const bool chg_changed = !m_hasPublishedState || (charging != m_pubChg);
    const bool soc_changed = !m_hasPublishedState || (soc_pct != m_pubSocPct);
    bool adapter_changed = false;

    setBatteryInstalled(true);
    setExternalConnected(ext);
    setExternalChargeCapable(ext);
    setIsCharging(charging);
    setAtWarnLevel(soc_pct <= 20u);
    setAtCriticalLevel(soc_pct <= 5u);
    setTimeRemaining(time_rem);
    if (ext) {
        uint32_t cand_curr = adapter_icl_ma;
        uint32_t cand_volt = adapter_volt_mv;
        uint32_t cand_watts = (cand_volt * cand_curr + 500000u) / 1000000u;
        if (cand_watts == 0u && cand_curr > 0u)
            cand_watts = 1u;
        if (!adapter_spmi_ok && m_pubAdapterValid) {
            m_pendAdapterStreak = 0u;
        } else if (!m_pubAdapterValid || ext_changed) {
            m_pubAdapterValid = true;
            m_pubAdapterWatts = cand_watts;
            m_pubAdapterCurrMa = cand_curr;
            m_pubAdapterVoltMv = cand_volt;
            m_pendAdapterStreak = 0u;
            adapter_changed = true;
        } else if (cand_watts == m_pubAdapterWatts &&
                   cand_curr == m_pubAdapterCurrMa &&
                   cand_volt == m_pubAdapterVoltMv) {
            m_pendAdapterStreak = 0u;
        } else {
            if (m_pendAdapterStreak > 0u &&
                cand_watts == m_pendAdapterWatts &&
                cand_curr == m_pendAdapterCurrMa &&
                cand_volt == m_pendAdapterVoltMv) {
                ++m_pendAdapterStreak;
            } else {
                m_pendAdapterWatts = cand_watts;
                m_pendAdapterCurrMa = cand_curr;
                m_pendAdapterVoltMv = cand_volt;
                m_pendAdapterStreak = 1u;
            }
            if (m_pendAdapterStreak >= ENUMA_BAT_ADAPTER_DEBOUNCE) {
                m_pubAdapterWatts = cand_watts;
                m_pubAdapterCurrMa = cand_curr;
                m_pubAdapterVoltMv = cand_volt;
                m_pendAdapterStreak = 0u;
                adapter_changed = true;
            }
        }
        if (adapter_changed) {
            OSDictionary *adapter = OSDictionary::withCapacity(5);
            if (adapter) {
                OSNumber *nWatts = OSNumber::withNumber(m_pubAdapterWatts, 32);
                OSNumber *nCurr = OSNumber::withNumber(m_pubAdapterCurrMa, 32);
                OSNumber *nVolt = OSNumber::withNumber(m_pubAdapterVoltMv, 32);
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
        }
    } else {
        m_pendAdapterStreak = 0u;
        if (m_pubAdapterValid) {
            m_pubAdapterValid = false;
            m_pubAdapterWatts = 0u;
            m_pubAdapterCurrMa = 0u;
            m_pubAdapterVoltMv = 0u;
            adapter_changed = true;
        }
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

    if (m_hasPublishedState) {
        bool any_wake_chg = false;
        if (ext != m_pubExt) {
            __atomic_fetch_add(&enuma_batt_wake_diag[0], 1u, __ATOMIC_RELAXED);
            any_wake_chg = true;
        }
        if (charging != m_pubChg) {
            __atomic_fetch_add(&enuma_batt_wake_diag[1], 1u, __ATOMIC_RELAXED);
            any_wake_chg = true;
        }
        if (adapter_changed) {
            __atomic_fetch_add(&enuma_batt_wake_diag[2], 1u, __ATOMIC_RELAXED);
            any_wake_chg = true;
        }
        if (any_wake_chg) {
            __atomic_store_n(&enuma_batt_wake_diag[3], batt_uptime_ms(), __ATOMIC_RELAXED);
        }
    }

    const bool screen_off = (&enuma_bl_diag != nullptr) &&
                            (__atomic_load_n(&enuma_bl_diag[3], __ATOMIC_RELAXED) == 0u);
    const bool important_changed = ext_changed || chg_changed || soc_changed || adapter_changed;
    bool should_update = true;
    if (screen_off && !important_changed) {
        if (++m_screenOffSkipTicks < ENUMA_BAT_SCREENOFF_TICKS) {
            should_update = false;
        } else {
            m_screenOffSkipTicks = 0u;
        }
    } else {
        m_screenOffSkipTicks = 0u;
    }

    m_hasPublishedState = true;
    m_pubExt = ext;
    m_pubChg = charging;
    m_pubSocPct = soc_pct;

    if (should_update)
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

    m_fastchgEnabled = 1u;
    PE_parse_boot_argn("enuma-fastchg", &m_fastchgEnabled, sizeof(m_fastchgEnabled));
    m_ppsEnabled = 1u;
    PE_parse_boot_argn("enuma-pps", &m_ppsEnabled, sizeof(m_ppsEnabled));

    initSymbols();
    bool mOk = initPackBus(&m_master, ENUMA_BAT_MASTER_I2C_PHYS,
                           ENUMA_BAT_MASTER_WRAP, ENUMA_BAT_MASTER_SE);
    bool sOk = initPackBus(&m_slave, ENUMA_BAT_SLAVE_I2C_PHYS,
                           ENUMA_BAT_SLAVE_WRAP, ENUMA_BAT_SLAVE_SE);
    bool uOk = initSpmiUsbin();
    (void)initChargePumps();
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

    printf("enuma battery: EnumaBattery started master=%d slave=%d chgr=%d misc=%d usbin=%d typec=%d pdphy=%d fastchg=%u pps=%u pump=%d/%d chnl=%d/%d/%d/%d\n",
           mOk ? 1 : 0, sOk ? 1 : 0, m_chgrApid, m_miscApid, m_usbinApid, m_typecApid, m_pdphyApid,
           m_fastchgEnabled, m_ppsEnabled, m_pumpMasterReady ? 1 : 0, m_pumpSlaveReady ? 1 : 0,
           m_chgrChnl.va ? 1 : 0, m_usbinChnl.va ? 1 : 0, m_miscChnl.va ? 1 : 0, m_pdphyChnl.va ? 1 : 0);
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
    disablePpsPumps(true);
    releasePackBus(&m_pumpBus);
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
