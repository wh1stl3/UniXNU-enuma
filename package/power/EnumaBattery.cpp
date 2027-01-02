// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dual TI bq27z561 battery driver (IOPMPowerSource) for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Hardware:
//   Master pack: bq27z561 @ 0x55 on i2c@a94000 (QUPv3 wrap1 SE5 / qup13, GPIO 36-37), 4300 mAh
//   Slave  pack: bq27z561 @ 0x55 on i2c@980000 (QUPv3 wrap0 SE0 / qup0,  GPIO 28-29), 4300 mAh
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" kern_return_t kernel_thread_start_priority(
    thread_continue_t continuation,
    void *parameter,
    integer_t priority,
    thread_t *new_thread);

extern "C" {
#include "Bq25970Pump.h"
#include "EnumaGeniI2c.h"
#include "EnumaThermal.h"
#include "Pm8150bPdPhy.h"
}
#include "EnumaI2c884Lock.h"
#include "EnumaSpmiLock.h"

extern "C" struct enuma_thermal_state enuma_thermal_state __attribute__((weak));
extern "C" volatile uint32_t enuma_usb_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
extern "C" void enuma_usb_cdc_set_vbus(uint32_t present) __attribute__((weak_import));

extern "C" {
volatile uint32_t enuma_bcl_gpu_cap = 7u;
volatile uint32_t enuma_bcl_allow_boost = 1u;
struct enuma_bcl_state enuma_bcl_state = {
    0u, 0u, 0u, 0u, 100u, 0u, { 0u, 0u, 0u }, 7u, 1u
};
}

static void
updateBclState(uint32_t min_volt_mv, uint32_t soc_pct, bool ext_connected)
{
    static bool bcl_inited = false;
    static uint32_t bcl_en = 1u;
    static uint32_t cur_lvl = 0u;
    if (!bcl_inited) {
        PE_parse_boot_argn("enuma-bcl", &bcl_en, sizeof(bcl_en));
        bcl_inited = true;
    }

    uint32_t next_lvl = 0u;
    if (bcl_en != 0u && !ext_connected) {
        next_lvl = cur_lvl;
        if ((min_volt_mv > 0u && min_volt_mv < 3450u) || soc_pct <= 5u) {
            next_lvl = 2u;
        } else if (cur_lvl == 2u) {
            if ((min_volt_mv == 0u || min_volt_mv >= 3700u) && soc_pct > 18u) {
                next_lvl = 0u;
            } else if ((min_volt_mv == 0u || min_volt_mv >= 3550u) && soc_pct > 8u) {
                next_lvl = 1u;
            }
        } else if (cur_lvl == 1u) {
            if ((min_volt_mv == 0u || min_volt_mv >= 3700u) && soc_pct > 18u) {
                next_lvl = 0u;
            }
        } else {
            if ((min_volt_mv > 0u && min_volt_mv < 3600u) || soc_pct <= 15u) {
                next_lvl = 1u;
            }
        }
    }

    uint32_t cpu_max[3] = { 0u, 0u, 0u };
    uint32_t gpu_max = 7u;
    uint32_t allow_boost = 1u;
    if (next_lvl == 1u) {
        cpu_max[1] = 1900000u;
        cpu_max[2] = 2400000u;
        gpu_max = 4u;
        allow_boost = 0u;
    } else if (next_lvl >= 2u) {
        cpu_max[0] = 1300000u;
        cpu_max[1] = 1400000u;
        cpu_max[2] = 1500000u;
        gpu_max = 2u;
        allow_boost = 0u;
    }

    __atomic_store_n(&enuma_bcl_state.min_volt_mv, min_volt_mv, __ATOMIC_RELAXED);
    __atomic_store_n(&enuma_bcl_state.soc_pct, soc_pct, __ATOMIC_RELAXED);
    __atomic_store_n(&enuma_bcl_state.ext_connected, ext_connected ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&enuma_bcl_state.cpu_max_khz[0], cpu_max[0], __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_bcl_state.cpu_max_khz[1], cpu_max[1], __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_bcl_state.cpu_max_khz[2], cpu_max[2], __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_bcl_state.gpu_max_perf, gpu_max, __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_bcl_state.allow_boost, allow_boost, __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_bcl_state.level, next_lvl, __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_bcl_gpu_cap, gpu_max, __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_bcl_allow_boost, allow_boost, __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_bcl_state.active, (bcl_en != 0u) ? 1u : 0u, __ATOMIC_RELEASE);

    if (next_lvl != cur_lvl) {
        const uint32_t old_lvl = cur_lvl;
        cur_lvl = next_lvl;
        __atomic_fetch_add(&enuma_bcl_state.transitions, 1u, __ATOMIC_RELAXED);
        printf("enuma bcl: level %u -> %u (ext=%u min_v=%umV soc=%u%% boost=%u)\n",
               old_lvl, next_lvl, ext_connected ? 1u : 0u, min_volt_mv, soc_pct, allow_boost);
    }
}

struct enuma_batt_full_diag {
    uint32_t ext_connected;
    uint32_t raw_usbin;
    uint32_t pc_usb_host;
    uint32_t hotplug_unplug_cnt;
    uint32_t hotplug_plug_cnt;
    uint32_t apsd_rerun_cnt;
    uint32_t m_ok;
    uint32_t m_volt_mv;
    int32_t  m_curr_ma;
    uint32_t m_soc_pct;
    int32_t  m_temp_c;
    uint32_t s_ok;
    uint32_t s_volt_mv;
    int32_t  s_curr_ma;
    uint32_t s_soc_pct;
    int32_t  s_temp_c;
    uint32_t fg_fail_streak;
    uint32_t usbin_rt;
    uint32_t snk;
    uint32_t misc;
    uint32_t apsd_sts;
    uint32_t apsd_res;
    uint32_t chgr_sts;
    uint32_t icl_tgt_ma;
    uint32_t icl_rb_ma;
    uint32_t icl_ovrd_reg;
    uint32_t fcc_ma;
    uint32_t fv_mv;
    uint32_t pump_master_ready;
    uint32_t pump_slave_ready;
    uint32_t pdphy_enabled;
    uint32_t pps_valid;
    uint32_t aicl_cfg;
    uint32_t pc_icl_override_ma;
    int32_t  pd_apid;
    uint32_t pd_chnl_ok;
    int32_t  pd_disc_rc;
    uint32_t pd_tx_cnt;
    uint32_t pd_rx_cnt;
    uint32_t pd_irq_sts;
    uint32_t adapter_allow;
    uint32_t usbin_cmd_il;
    uint32_t usbin_opt1;
    uint32_t icl_settled_ma;
    int32_t  pd_last_rdo_rc;
    uint32_t pd_last_fail_stage;
    uint32_t pd_pe_state;
    uint32_t pd_rdo_fail_streak;
    uint32_t pd_9v_fail_streak;
    uint32_t pd_active_rdo;
    uint32_t pd_tx_err_sts;
    uint32_t pd_en_ctrl_rb;
    uint32_t usbin_irq_cnt;
    uint32_t pdphy_irq_cnt;
    int32_t  pump_bus_rc;
    int32_t  pump_master_rc;
    int32_t  pump_slave_rc;
    uint32_t pump_master_part;
    uint32_t pump_slave_part;
    uint32_t pump_master_en;
    uint32_t pump_slave_en;
    uint32_t pump_m_vbus_mv;
    uint32_t pump_m_ibus_ma;
    uint32_t pump_m_vbat_mv;
    int32_t  pump_m_ibat_ma;
    int32_t  pump_m_tdie_dc;
    uint32_t pump_m_flt_stat;
    uint32_t pump_m_flt_flag;
    uint32_t pump_s_vbus_mv;
    uint32_t pump_s_ibus_ma;
    uint32_t pump_s_vbat_mv;
    int32_t  pump_s_ibat_ma;
    int32_t  pump_s_tdie_dc;
    uint32_t pump_s_flt_stat;
    uint32_t pump_s_flt_flag;
    uint32_t uvdm_state;
    uint32_t uvdm_adapter_id;
    uint32_t uvdm_verified;
    uint32_t uvdm_attempts;
    int32_t  uvdm_last_rc;
    uint32_t pps_pump_mode;
};

static struct enuma_batt_full_diag g_enuma_batt_full_diag = {};
static volatile uint32_t g_fastchg_irq_cnt = 0u;
static volatile uint32_t g_pdphy_irq_cnt = 0u;
static void pdphy_wait_ms(bool pdphy_irq_mode, uint32_t ms);

// Exported battery / fast-charging telemetry for USB CDC-ACM `status` (zero hot-path overhead)
extern "C" volatile uint32_t enuma_batt_diag[6] = {0u, 0u, 0u, 0u, 0u, 0u};
// [0]=ext_chg, [1]=chg_chg, [2]=adapter_chg, [3]=last_chg_uptime_ms
extern "C" volatile uint32_t enuma_batt_wake_diag[4] = {0u, 0u, 0u, 0u};
// [0]=state, [1]=req_vbus_mv, [2]=req_ibus_ma, [3]=fault_reason|(master_en<<16)|(slave_en<<17)|(pps_valid<<18)|(pm_ready<<19)
extern "C" volatile uint32_t enuma_pps_diag[4] = {0u, 0u, 0u, 0u};

static uint64_t batt_uptime_ms64()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / NSEC_PER_MSEC;
}

static uint32_t batt_uptime_ms()
{
    return static_cast<uint32_t>(batt_uptime_ms64());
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
#define BQ27Z561_REG_CYCLE_COUNT    0x2Au  // cycle count (best-effort)
#define BQ27Z561_REG_RSOC           0x2Cu  // %

#define ENUMA_BAT_DESIGN_EACH_MAH   4300u
#define ENUMA_BAT_DESIGN_TOTAL_MAH  8600u
#define ENUMA_BAT_POLL_MS           10000u // Peer alignment (j716f/gts7xlwifi): 10s main poll; fastchgThread handles 500ms hotplug
#define ENUMA_BAT_FAST_RESTORE_MS   10u    // < 20 ms Buck restore after PPS fault/taper exit
#define ENUMA_FASTCHG_ACTIVE_MS     250u   // 250 ms WDT + safety monitor cadence while PPS active
#define ENUMA_FASTCHG_IDLE_MS       500u   // 500 ms idle cadence when PPS inactive
#define ENUMA_BAT_ADAPTER_DEBOUNCE  1u     // 1 tick (10s) before AdapterDetails update
#define ENUMA_BAT_SCREENOFF_TICKS   3u     // 3 * 10s = 30s updateStatus() interval when screen off & unchanged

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
#define ENUMA_PPID_FLASH            0x5D3u
#define PMIC_PDPHY_INT_SET_TYPE        0x11u
#define PMIC_PDPHY_INT_POLARITY_HIGH   0x12u
#define PMIC_PDPHY_INT_POLARITY_LOW    0x13u
#define PMIC_PDPHY_INT_LATCHED_CLR     0x14u
#define PMIC_PDPHY_INT_EN_SET          0x15u
#define PMIC_PDPHY_INT_EN_CLR          0x16u
#define PMIC_PDPHY_INT_LATCHED_STS     0x18u
#define PMIC_PDPHY_MSG_CONFIG_REG      0x40u
#define PMIC_PDPHY_MSG_CONFIG_SNK_3_0  0x02u  // SPEC_REV_3_0 (0x02) | SINK (0) | UFP (0)
#define PMIC_PDPHY_TX_SIZE_REG         0x42u
#define PMIC_PDPHY_TX_CONTROL_REG      0x44u
#define PMIC_PDPHY_TX_CTRL_SEND_SOP    0x41u  // (2u << 5) retry=2 | (0u << 2) SOP | 0x01u SEND_MSG
#define PMIC_PDPHY_EN_CONTROL_REG      0x46u
#define PMIC_PDPHY_RX_SIZE_REG         0x48u
#define PMIC_PDPHY_RX_STATUS_REG       0x4Au  // [2:0] RX_FRAME_TYPE (0 = SOP)
#define PMIC_PDPHY_RX_ACKNOWLEDGE_REG  0x4Bu  // BIT(0) RX_BUFFER_TOKEN; write 0x00 to release FIFO token
#define PMIC_INT_SET_TYPE              0x11u
#define PMIC_INT_POLARITY_HIGH         0x12u
#define PMIC_INT_POLARITY_LOW          0x13u
#define PMIC_INT_LATCHED_CLR           0x14u
#define PMIC_INT_EN_SET                0x15u
#define PMIC_PDPHY_FRAME_FILTER_REG    0x4Cu
#define PMIC_PDPHY_FRAME_FILTER_SOP_HR 0x21u  // FRAME_FILTER_EN_SOP (BIT0) | FRAME_FILTER_EN_HARD_RESET (BIT5)
#define PMIC_PDPHY_TX_BUF_HDR_REG      0x60u
#define PMIC_PDPHY_TX_BUF_DATA_REG     0x62u
#define PMIC_PDPHY_RX_BUF_REG          0x80u
#define PMIC_CHGR_STATUS            0x06u
#define PMIC_CHGR_ENABLE_CMD        0x42u
#define PMIC_CHGR_FCC_CFG           0x61u  // 50 mA/LSB on PM8150B (max 3000 mA)
#define PMIC_CHGR_FV_CFG            0x70u  // 3600 mV + 10 mV/LSB
#define PMIC_USBIN_APSD_STATUS      0x07u
#define PMIC_APSD_DONE_BIT          0x01u
#define PMIC_USBIN_APSD_RESULT_STS  0x08u
#define PMIC_USBIN_ICL_STATUS       0x0Au  // 50 mA/LSB settled ICL (read-only)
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
#define PMIC_USBIN_ALLOW_5V_TO_9V   ENUMA_SMB5_ALLOW_5V_TO_9V  // 0x08u (continuous 5V..9V, never 12V)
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
#define PMIC_USBIN_AICL_EN_BIT      (1u << 2)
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

static IOLock *g_i2c884_io_lock = nullptr;
static uint32_t g_i2c884_init_spin = 0u;

extern "C" bool enuma_i2c884_lock(void)
{
    IOLock *lk = __atomic_load_n(&g_i2c884_io_lock, __ATOMIC_ACQUIRE);
    if (!lk) {
        while (__atomic_exchange_n(&g_i2c884_init_spin, 1u, __ATOMIC_ACQUIRE) != 0u) {
            IODelay(1u);
        }
        lk = __atomic_load_n(&g_i2c884_io_lock, __ATOMIC_RELAXED);
        if (!lk) {
            lk = IOLockAlloc();
            if (lk) {
                __atomic_store_n(&g_i2c884_io_lock, lk, __ATOMIC_RELEASE);
            }
        }
        __atomic_store_n(&g_i2c884_init_spin, 0u, __ATOMIC_RELEASE);
    }
    if (!lk)
        return false;
    IOLockLock(lk);
    return true;
}

extern "C" void enuma_i2c884_unlock(void)
{
    IOLock *lk = __atomic_load_n(&g_i2c884_io_lock, __ATOMIC_ACQUIRE);
    if (lk)
        IOLockUnlock(lk);
}

static int pump_i2c_read_reg(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *val)
{
    auto *bus = static_cast<struct enuma_geni_i2c *>(ctx);
    if (!bus || !val)
        return -1;
    EnumaI2c884Lock lk;
    if (!lk.ready())
        return -1;
    return enuma_geni_i2c_reg_read(bus, addr7, reg, val, 1u);
}

static int pump_i2c_write_reg(void *ctx, uint8_t addr7, uint8_t reg, uint8_t val)
{
    auto *bus = static_cast<struct enuma_geni_i2c *>(ctx);
    if (!bus)
        return -1;
    EnumaI2c884Lock lk;
    if (!lk.ready())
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
    uint16_t cycle_count;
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

// Lightweight snapshot exchanged between 3s pollBattery() WorkLoop and dedicated high-priority
// 250ms WDT + safety monitor thread via m_fastchgLock.
struct enuma_fastchg_snap {
    // Written by pollBattery()
    bool     valid = false;
    bool     ext_connected = false;
    bool     pc_usb_host = false;
    bool     fastchg_enabled = true;
    bool     pps_enabled = true;
    bool     both_packs_ok = false;
    bool     latched_full = false;
    uint32_t fg_fail_streak = 0u;
    uint32_t soc_pct = 0u;
    uint32_t charge_limit_pct = 100u;
    int32_t  min_temp_c = 25;
    int32_t  max_temp_c = 25;
    int32_t  max_temp_dc = 250;
    uint32_t max_volt_mv = 0u;
    uint32_t volt_diff_mv = 0u;
    uint32_t thermal_active = 0u;
    uint32_t thermal_level = 0u;
    uint32_t thermal_chg_max_fcc_ma = 0u;

    // Written by dedicated fastchg monitor thread
    bool     pps_active = false;
    bool     pps_pumps_switching = false;
    bool     buck_restore_requested = false;
    uint32_t report_vbus_mv = 0u;
    uint32_t report_ibus_ma = 0u;
    uint32_t fault_reason = 0u;
};

class AppleSmartBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(AppleSmartBattery)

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
    struct spmi_write_chnl m_flashChnl = {};
    int m_chgrApid = -1;
    int m_miscApid = -1;
    int m_usbinApid = -1;
    int m_typecApid = -1;
    int m_pdphyApid = -1;
    int m_rtcApid = -1;
    int m_flashApid = -1;

    // Owned exclusively by the dedicated high-priority fastchg monitor thread after start():
    // m_pumpBus.i2c, m_pumpMaster, m_pumpSlave, m_ppsPm, m_pdPe, m_pdphyChnl, m_pdphyEnabled.
    struct bq25970_dev m_pumpMaster = {};
    struct bq25970_dev m_pumpSlave = {};
    struct enuma_pps_pm m_ppsPm = {};
    struct usbpd_pe m_pdPe = {};
    IOLock *m_fastchgLock = nullptr;
    IOLock *m_spmiLock = nullptr;
    struct enuma_fastchg_snap m_fastchgSnap = {};
    bool m_fastchgThreadRunning = false;
    volatile bool m_fastchgStop = false;
    volatile bool m_fastchgExited = false;
    uint32_t m_ppsEnabled = 1u;
    uint32_t m_ppsPumpMode = 0u;
    uint32_t m_chargeLimitPct = 100u;
    bool m_hasPcIclOverride = false;
    uint32_t m_pcIclOverrideMa = 0u;
    bool m_pumpMasterReady = false;
    bool m_pumpSlaveReady = false;
    int32_t m_pumpBusRc = 0;
    int32_t m_pumpMasterRc = 0;
    int32_t m_pumpSlaveRc = 0;
    bool m_ppsPmReady = false;
    bool m_uvdmDone = false;
    bool m_pdphyHwPowered = false;
    bool m_pdphyEnabled = false;
    bool m_pdphyIrqOk = false;
    bool m_ppsActive = false;
    int32_t m_pdLastDiscRc = 0;
    int32_t m_pdLastRdoRc = 0;
    uint32_t m_pdLastFailStage = 0u;
    uint32_t m_pdLastAttemptRdo = 0u;
    uint32_t m_pdRdoFailStreak = 0u;
    uint32_t m_pd9vFailStreak = 0u;
    uint32_t m_pdLastIrqSts = 0u;
    uint32_t m_pdTxErrSts = 0u;
    uint32_t m_pdEnCtrlRb = 0u;
    uint8_t m_pdTxSpecRev = 2u;
    const OSSymbol *m_symAdapterDetails = nullptr;
    const OSSymbol *m_symFullyCharged = nullptr;
    const OSSymbol *m_symRawCurrentCap = nullptr;
    const OSSymbol *m_symRawMaxCap = nullptr;
    const OSSymbol *m_symDesignCap = nullptr;
    const OSSymbol *m_symTemperature = nullptr;
    const OSSymbol *m_symRawExternalConnected = nullptr;
    const OSSymbol *m_symInstantAmperage = nullptr;
    const OSSymbol *m_symNominalChargeCapacity = nullptr;
    const OSSymbol *m_symAmperage = nullptr;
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
    bool m_adapterAllowConfigured = false;
    volatile uint32_t m_pdDiscoveryFinished = 0u;
    bool m_wdogEnabled = false;
    bool m_hasAppliedFastchg = false;
    uint32_t m_appliedIclMa = 0u;
    uint32_t m_appliedFccMa = 0u;
    uint32_t m_appliedFvMv = 0u;
    bool m_appliedChgEn = false;
    uint8_t m_appliedApsdRes = 0u;
    uint64_t m_lastTerminateKickMs = 0u;
    struct bq_pack_sample m_lastM = {};
    struct bq_pack_sample m_lastS = {};
    bool m_hasLastM = false;
    bool m_hasLastS = false;
    uint8_t m_latchedFull = 0u;
    uint8_t m_lastChgrSts = 0u;
    bool m_hasLastChgrSts = false;
    uint32_t m_chgrFailStreak = 0u;
    uint32_t m_plugSettlePolls = 0u;
    bool m_pubFull = false;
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
    volatile uint32_t m_rawUsbinPresent = 0u;
    volatile uint32_t m_needUnplugReset = 0u;
    volatile uint32_t m_needApsdRerun = 0u;
    volatile uint32_t m_hotplugUnplugCnt = 0u;
    volatile uint32_t m_hotplugPlugCnt = 0u;
    volatile uint32_t m_apsdRerunCnt = 0u;

    bool initPackBus(struct bq_pack_bus *pack, uint64_t phys, unsigned wrap, unsigned se);
    void releasePackBus(struct bq_pack_bus *pack);
    bool initChargePumps();
    bool enablePdphyHw();
    void disablePdphyHw();
    void syncPdDiag();
    bool ensureSmb5Allow5vTo9v(bool for_pd_contract, uint32_t pre_icl_ma = 0u);
    void shutdownPpsOnThread(bool send_5v_fixed, bool disable_pdphy, uint32_t fault_reason);
    void requestImmediateBuckRestore();
    void updatePpsDiag(const struct enuma_pps_pm_output *out);
    void startFastchgThread();
    void stopFastchgThread();
    void fastchgThreadLoop();
    static void fastchgThreadEntry(void *param, wait_result_t wait_result);
    static int pdphyTxMsgCb(void *ctx, uint8_t msg_type, const uint32_t *objs, uint8_t num_objs, uint8_t msg_id);
    static int pdphyRxPollCb(void *ctx, struct usbpd_rx_msg *out);
    static uint64_t pdphyGetTimeMsCb(void *ctx);
    static void pdphySleepMsCb(void *ctx, uint32_t ms);
    void initSymbols();
    void releaseSymbols();
    void setPSNumber32(const OSSymbol *key, uint32_t value);
    void setPSNumberSigned32(const OSSymbol *key, int32_t value);
    bool mapSpmiWriteChnl(int apid, bool ee0, struct spmi_write_chnl *out);
    void releaseSpmiWriteChnl(struct spmi_write_chnl *ch);
    bool initSpmiUsbin();
    void releaseSpmiUsbin();
    bool spmiLookupPpid(uint32_t ppid, int *out_apid, void **out_chnl) const;
    bool spmiReadByteLocked(int apid, uint8_t reg, uint8_t *out);
    bool spmiWriteByteLocked(void *chnl, uint8_t reg, uint8_t val);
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
    int spmiReadPpid(uint32_t ppid, uint8_t addr, uint8_t *val);
    int spmiWritePpid(uint32_t ppid, uint8_t addr, uint8_t val);
    int spmiWritablePpid(uint32_t ppid);
};

static AppleSmartBattery *g_bat = nullptr;
static volatile uint32_t g_spmiInFlight = 0u;

OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource)

bool AppleSmartBattery::initPackBus(struct bq_pack_bus *pack, uint64_t phys, unsigned wrap, unsigned se)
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

void AppleSmartBattery::releasePackBus(struct bq_pack_bus *pack)
{
    pack->ready = false;
    OSSafeReleaseNULL(pack->map);
    OSSafeReleaseNULL(pack->desc);
}

void AppleSmartBattery::updatePpsDiag(const struct enuma_pps_pm_output *out)
{
    const uint32_t flags =
        (out ? (out->fault_reason & 0xFFFFu) : (m_ppsPm.fault_reason & 0xFFFFu)) |
        ((m_pumpMasterReady && m_pumpMaster.enabled) ? (1u << 16) : 0u) |
        ((m_pumpSlaveReady && m_pumpSlave.enabled) ? (1u << 17) : 0u) |
        (m_pdPe.pps_cap.valid ? (1u << 18) : 0u) |
        (m_ppsPmReady ? (1u << 19) : 0u) |
        (m_pdPe.in_pps_contract ? (1u << 20) : 0u);
    enuma_pps_diag[0] = out ? static_cast<uint32_t>(out->state)
                            : static_cast<uint32_t>(m_ppsPm.state);
    enuma_pps_diag[1] = out ? out->req_vbus_mv : m_ppsPm.req_vbus_mv;
    enuma_pps_diag[2] = out ? out->req_ibus_ma : m_ppsPm.req_ibus_ma;
    enuma_pps_diag[3] = flags;
}

static void ensureQup15I2cPins(void)
{
    static const uint64_t kTiles[3] = { 0x0F100000ULL, 0x0F500000ULL, 0x0F900000ULL };
    static const uint32_t kPins[2] = { 44u, 45u }; // GPIO44=SDA, GPIO45=SCL, func=1 (qup15)
    for (unsigned t = 0u; t < 3u; ++t) {
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
            kTiles[t], 0x00100000ULL, kIODirectionInOut);
        IOMemoryMap *map = desc ? desc->map(kIOMapInhibitCache) : nullptr;
        if (map) {
            volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
            for (unsigned p = 0u; p < 2u; ++p) {
                const uint32_t id_word = (kPins[p] * 0x1000u + 0x10u) / 4u;
                if ((base[id_word] & 1u) != 0u) {
                    const uint32_t cfg_word = (kPins[p] * 0x1000u) / 4u;
                    const uint32_t cur_func = (base[cfg_word] >> 2) & 0xFu;
                    if (cur_func != 1u) {
                        // func=1 (qup15), pull=none (0), drv=2mA (0), oe=0 (matching EnumaCameraDriver).
                        base[cfg_word] = (1u << 2);
                        __asm__ volatile("dsb sy" ::: "memory");
                    }
                }
            }
            map->release();
        }
        OSSafeReleaseNULL(desc);
    }
}

bool AppleSmartBattery::initChargePumps()
{
    m_pumpMasterReady = false;
    m_pumpSlaveReady = false;
    m_ppsPmReady = false;
    m_pumpBusRc = -1;
    m_pumpMasterRc = -1;
    m_pumpSlaveRc = -1;

    ensureQup15I2cPins();

    {
        EnumaI2c884Lock bus_lk;
        if (!initPackBus(&m_pumpBus, ENUMA_PUMP_I2C_PHYS, ENUMA_PUMP_I2C_WRAP, ENUMA_PUMP_I2C_SE)) {
            g_enuma_batt_full_diag.pump_bus_rc = m_pumpBusRc;
            return false;
        }
        m_pumpBusRc = enuma_geni_i2c_set_bus_freq(&m_pumpBus.i2c, GENI_I2C_FREQ_FAST_HZ);
    }
    g_enuma_batt_full_diag.pump_bus_rc = m_pumpBusRc;
    if (m_pumpBusRc != 0)
        return false;

    struct bq25970_bus_ops ops = {};
    ops.ctx = &m_pumpBus.i2c;
    ops.i2c_read_reg = pump_i2c_read_reg;
    ops.i2c_write_reg = pump_i2c_write_reg;
    ops.delay_ms = pump_delay_ms;

    // Step 1: init enforces CHG_EN=0, configures HW OVP/OCP/WDT=5s, enables read-only ADC.
    m_pumpMasterRc = bq25970_init(&m_pumpMaster, &ops, BQ25970_ADDR_MASTER, 1);
    if (m_pumpMasterRc != BQ25970_OK) {
        IOSleep(5u);
        m_pumpMasterRc = bq25970_init(&m_pumpMaster, &ops, BQ25970_ADDR_MASTER, 1);
    }
    if (m_pumpMasterRc == BQ25970_OK)
        m_pumpMasterReady = true;

    m_pumpSlaveRc = bq25970_init(&m_pumpSlave, &ops, BQ25970_ADDR_SLAVE, 0);
    if (m_pumpSlaveRc != BQ25970_OK) {
        IOSleep(5u);
        m_pumpSlaveRc = bq25970_init(&m_pumpSlave, &ops, BQ25970_ADDR_SLAVE, 0);
    }
    if (m_pumpSlaveRc == BQ25970_OK)
        m_pumpSlaveReady = true;

    g_enuma_batt_full_diag.pump_master_rc = m_pumpMasterRc;
    g_enuma_batt_full_diag.pump_slave_rc = m_pumpSlaveRc;
    g_enuma_batt_full_diag.pump_master_ready = m_pumpMasterReady ? 1u : 0u;
    g_enuma_batt_full_diag.pump_slave_ready = m_pumpSlaveReady ? 1u : 0u;
    g_enuma_batt_full_diag.pump_master_part = m_pumpMasterReady ? (m_pumpMaster.part_info & BQ25970_PART_NUM_MASK) : 0u;
    g_enuma_batt_full_diag.pump_slave_part = m_pumpSlaveReady ? (m_pumpSlave.part_info & BQ25970_PART_NUM_MASK) : 0u;
    g_enuma_batt_full_diag.pump_master_en = m_pumpMasterReady ? m_pumpMaster.enabled : 0u;
    g_enuma_batt_full_diag.pump_slave_en = m_pumpSlaveReady ? m_pumpSlave.enabled : 0u;

    if (m_pumpMasterReady) {
        struct bq25970_dev *slave_ptr = m_pumpSlaveReady ? &m_pumpSlave : nullptr;
        if (enuma_pps_pm_init(&m_ppsPm, &m_pumpMaster, slave_ptr) == USBPD_OK)
            m_ppsPmReady = true;
    }

    struct usbpd_phy_ops pd_ops = {};
    pd_ops.ctx = this;
    pd_ops.tx_msg = &AppleSmartBattery::pdphyTxMsgCb;
    pd_ops.rx_poll = &AppleSmartBattery::pdphyRxPollCb;
    pd_ops.get_time_ms = &AppleSmartBattery::pdphyGetTimeMsCb;
    pd_ops.sleep_ms = &AppleSmartBattery::pdphySleepMsCb;
    (void)usbpd_pe_init(&m_pdPe, &pd_ops);

    updatePpsDiag(nullptr);
    return m_ppsPmReady;
}

bool AppleSmartBattery::enablePdphyHw()
{
    if (m_pdphyApid < 0 || !m_pdphyChnl.va)
        return false;
    if (m_pdphyEnabled)
        return true;
    // PM8150B PDPHY hardware init sequence (aligned to qcom_pmic_typec_pdphy.c):
    // 1) MSG_CONFIG (0x40) = 0x02 (SPEC_REV_3_0 | SINK | UFP)
    // 2) FRAME_FILTER (0x4C) = 0x21 (FRAME_FILTER_EN_SOP | FRAME_FILTER_EN_HARD_RESET) BEFORE EN_CONTROL
    // 3) Configure edge-triggered rising-polarity SPMI interrupts and unmask INT_EN_SET (0x15) = 0x1F
    //    (without INT_EN_SET, INT_LATCHED_STS (0x18) stays 0 and RX/TX/GoodCRC are never observed)
    // 4) Clear latched interrupts, then EN_CONTROL (0x46) = 0x01
    // #20: Release any stale RX FIFO token BEFORE enabling EN_CONTROL, and write exact
    // SPEC_REV [1:0] without masking against 0x02 (which corrupted PD 2.0 to PD 1.0).
    bool ok = true;
    if (!m_pdphyHwPowered) {
        // First cold-boot start (aligned to qcom_pmic_typec_pdphy.c start()):
        // configure MSG_CONFIG, FRAME_FILTER, RX_ACK, IRQ mask, then power EN_CONTROL=0x01 once.
        ok = spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_MSG_CONFIG_REG,
                           pm8150b_pdphy_msg_config(m_pdTxSpecRev));
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_FRAME_FILTER_REG, PMIC_PDPHY_FRAME_FILTER_SOP_HR);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, 0x00u);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_SET_TYPE, PMIC_PDPHY_INT_MASK_ALL);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_POLARITY_HIGH, PMIC_PDPHY_INT_MASK_ALL);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_POLARITY_LOW, 0x00u);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, 0xFFu);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_EN_SET, PMIC_PDPHY_INT_MASK_ALL);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_EN_CONTROL_REG, 0x01u);
        if (ok)
            m_pdphyHwPowered = true;
    } else {
        // Subsequent replugs (aligned to qcom_pmic_typec_pdphy.c set_pd_rx(true)):
        // NEVER toggle EN_CONTROL (0x46) 0->1 across replugs; gate RX & auto-GoodCRC via FRAME_FILTER (0x4C).
        ok = spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_FRAME_FILTER_REG, 0x00u);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, 0x00u);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, 0xFFu);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_MSG_CONFIG_REG,
                                pm8150b_pdphy_msg_config(m_pdTxSpecRev));
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_EN_SET, PMIC_PDPHY_INT_MASK_ALL);
        ok = ok && spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_FRAME_FILTER_REG, PMIC_PDPHY_FRAME_FILTER_SOP_HR);
    }
    if (ok) {
        m_pdPe.tx_msg_id = 0u;
        m_pdphyEnabled = true;
    }
    return ok;
}

void AppleSmartBattery::syncPdDiag()
{
    g_enuma_batt_full_diag.pdphy_enabled = m_pdphyEnabled ? 1u : 0u;
    g_enuma_batt_full_diag.pps_valid = m_pdPe.pps_cap.valid ? 1u : 0u;
    g_enuma_batt_full_diag.pd_apid = m_pdphyApid;
    g_enuma_batt_full_diag.pd_chnl_ok = m_pdphyChnl.va ? 1u : 0u;
    g_enuma_batt_full_diag.pd_disc_rc = m_pdLastDiscRc;
    g_enuma_batt_full_diag.pd_tx_cnt = m_pdPe.tx_count;
    g_enuma_batt_full_diag.pd_rx_cnt = m_pdPe.rx_count;
    g_enuma_batt_full_diag.pd_irq_sts = m_pdLastIrqSts;
    g_enuma_batt_full_diag.pd_last_rdo_rc = m_pdLastRdoRc;
    g_enuma_batt_full_diag.pd_last_fail_stage = m_pdLastFailStage;
    g_enuma_batt_full_diag.pd_pe_state = static_cast<uint32_t>(m_pdPe.state);
    g_enuma_batt_full_diag.pd_rdo_fail_streak = m_pdRdoFailStreak;
    g_enuma_batt_full_diag.pd_9v_fail_streak = m_pd9vFailStreak;
    g_enuma_batt_full_diag.pd_active_rdo = m_pdPe.active_rdo ? m_pdPe.active_rdo : m_pdLastAttemptRdo;
    g_enuma_batt_full_diag.pd_tx_err_sts = m_pdTxErrSts;
    g_enuma_batt_full_diag.pd_en_ctrl_rb = m_pdEnCtrlRb;
    g_enuma_batt_full_diag.usbin_irq_cnt = __atomic_load_n(&g_fastchg_irq_cnt, __ATOMIC_RELAXED);
    g_enuma_batt_full_diag.pdphy_irq_cnt = __atomic_load_n(&g_pdphy_irq_cnt, __ATOMIC_RELAXED);
    g_enuma_batt_full_diag.uvdm_state = m_pdPe.uvdm_state;
    g_enuma_batt_full_diag.uvdm_adapter_id = m_pdPe.uvdm_adapter_id;
    g_enuma_batt_full_diag.uvdm_verified = m_pdPe.uvdm_verified;
    g_enuma_batt_full_diag.uvdm_attempts = m_pdPe.uvdm_attempts;
    g_enuma_batt_full_diag.uvdm_last_rc = m_pdPe.uvdm_last_rc;
    g_enuma_batt_full_diag.pps_pump_mode = m_ppsPumpMode;
}

void AppleSmartBattery::disablePdphyHw()
{
    if (m_pdphyChnl.va) {
        // #20: Aligned to qcom_pmic_typec_pdphy.c set_pd_rx(false): clear FRAME_FILTER (0x4C)
        // to stop RX/auto-GoodCRC without toggling EN_CONTROL (0x46) off (which broke 2nd+ TX).
        (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_FRAME_FILTER_REG, 0x00u);
        (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x00u);
        (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, 0x00u);
        (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_EN_CLR, 0xFFu);
        (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, 0xFFu);
    }
    m_pdphyEnabled = false;
    usbpd_pe_reset(&m_pdPe);
}

bool AppleSmartBattery::ensureSmb5Allow5vTo9v(bool for_pd_contract, uint32_t pre_icl_ma)
{
    if (m_usbinApid < 0 || !m_usbinChnl.va)
        return false;
    // #20: NEVER enable 12V! Strictly allow only 5V..9V (0x03) and read back before any >5V PD RDO.
    bool ok = spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_ADAPTER_ALLOW,
                          0x0Fu, PMIC_USBIN_ALLOW_5V_TO_9V);
    uint8_t allow_rb = 0u;
    ok = ok && spmiReadByte(m_usbinApid, PMIC_USBIN_ADAPTER_ALLOW, &allow_rb) &&
         ((allow_rb & 0x0Fu) == PMIC_USBIN_ALLOW_5V_TO_9V);
    ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_IL,
                           PMIC_USBIN_SUSPEND_BIT, 0u);
    ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_AICL_OPTIONS_CFG,
                           PMIC_USBIN_SUSP_ON_COLLAPSE | PMIC_USBIN_AICL_EN_BIT,
                           PMIC_USBIN_AICL_EN_BIT);
    ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_LOAD_CFG,
                           PMIC_USBIN_ICL_OVRD_APSD, PMIC_USBIN_ICL_OVRD_APSD);
    ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_ICL_OPTIONS,
                           PMIC_USBIN_MODE_CHG_BIT, PMIC_USBIN_MODE_CHG_BIT);
    if (for_pd_contract) {
        (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_OPTIONS_1_CFG,
                          PMIC_USBIN_HVDCP_EN_BIT | PMIC_USBIN_HVDCP_AUTO_BIT, 0x00u);
        if (pre_icl_ma >= 500u) {
            const uint32_t clamped = (pre_icl_ma > 2000u) ? 2000u : pre_icl_ma;
            const uint8_t icl_reg = static_cast<uint8_t>(clamped / 50u);
            ok = ok && spmiWriteByte(m_usbinChnl.va, PMIC_USBIN_ICL_CFG, icl_reg);
            ok = ok && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_ICL_OVERRIDE,
                                   PMIC_USBIN_ICL_OVERRIDE_BIT, PMIC_USBIN_ICL_OVERRIDE_BIT);
        }
    }
    if (ok)
        m_adapterAllowConfigured = true;
    return ok;
}

int AppleSmartBattery::pdphyTxMsgCb(void *ctx, uint8_t msg_type, const uint32_t *objs, uint8_t num_objs, uint8_t msg_id)
{
    auto *self = static_cast<AppleSmartBattery *>(ctx);
    if (!self || !self->m_pdphyEnabled || !self->m_pdphyChnl.va || self->m_pdphyApid < 0 || num_objs > 7u)
        return USBPD_ERR_PARAM;

    // Upstream alignment #1: check RX_ACKNOWLEDGE_REG (0x4B) RX_BUFFER_TOKEN before TX
    // so an unread incoming frame is not collided with.
    uint8_t rx_ack = 0u;
    if (self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, &rx_ack) &&
        pm8150b_pdphy_rx_token_busy(rx_ack)) {
        pdphy_wait_ms(self->m_pdphyIrqOk, 1u);
        if (self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, &rx_ack) &&
            pm8150b_pdphy_rx_token_busy(rx_ack)) {
            uint8_t pre_sts = 0u;
            if (self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_INT_LATCHED_STS, &pre_sts) &&
                (pre_sts & PMIC_PDPHY_INT_MSG_RX_BIT) != 0u) {
                return USBPD_ERR_IO;
            }
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, 0x00u);
        }
    }

    const uint8_t eff_rev = (self->m_pdPe.spec_rev == 1u || self->m_pdPe.spec_rev == 2u)
                                ? self->m_pdPe.spec_rev
                                : self->m_pdTxSpecRev;
    const uint16_t hdr = static_cast<uint16_t>((static_cast<uint16_t>(num_objs & 0x07u) << 12) |
                                               (static_cast<uint16_t>(msg_id & 0x07u) << 9) |
                                               (static_cast<uint16_t>(eff_rev & 0x03u) << 6) |
                                               static_cast<uint16_t>(msg_type & 0x1Fu));
    bool ok = self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_BUF_HDR_REG, static_cast<uint8_t>(hdr & 0xFFu));
    ok = ok && self->spmiWriteByte(self->m_pdphyChnl.va, static_cast<uint8_t>(PMIC_PDPHY_TX_BUF_HDR_REG + 1u),
                                   static_cast<uint8_t>((hdr >> 8) & 0xFFu));
    for (uint8_t n = 0; n < num_objs && ok; ++n) {
        const uint32_t w = objs[n];
        const uint8_t base = static_cast<uint8_t>(PMIC_PDPHY_TX_BUF_DATA_REG + n * 4u);
        for (uint8_t b = 0; b < 4u && ok; ++b) {
            ok = self->spmiWriteByte(self->m_pdphyChnl.va, static_cast<uint8_t>(base + b),
                                     static_cast<uint8_t>((w >> (b * 8u)) & 0xFFu));
        }
    }
    const uint8_t tx_size = static_cast<uint8_t>((2u + static_cast<uint32_t>(num_objs) * 4u) - 1u);
    ok = ok && self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_SIZE_REG, tx_size);
    ok = ok && self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR,
                                   static_cast<uint8_t>(PMIC_PDPHY_INT_MSG_TX_BIT |
                                                        PMIC_PDPHY_INT_MSG_TX_DISCARD |
                                                        PMIC_PDPHY_INT_MSG_TX_FAIL));
    // TX_CONTROL (0x44) = 0x41: (2u << 5) retry=2 | (0u << 2) SOP | 0x01u SEND_MSG.
    // Upstream qcom_pmic_typec_pdphy.c clears USB_PDPHY_TX_CONTROL_REG to 0 so SEND_MSG
    // always gets a fresh 0->1 edge on every TX (incl. 2nd+ plug).
    self->m_pdTxErrSts = 0u;
    ok = ok && self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x00u);
    ok = ok && self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, PMIC_PDPHY_TX_CTRL_SEND_SOP);
    if (!ok) {
        uint8_t en_rb = 0u;
        (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x00u);
        (void)self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_EN_CONTROL_REG, &en_rb);
        self->m_pdEnCtrlRb = en_rb;
        return USBPD_ERR_IO;
    }

    // Wait for hardware GoodCRC confirmation (MSG_TX_BIT) at 1 ms cadence within tSenderResponse (26 ms).
    const uint64_t start_ms = batt_uptime_ms64();
    uint8_t last_sts = 0u;
    for (;;) {
        uint8_t sts = 0u;
        if (!self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_INT_LATCHED_STS, &sts)) {
            uint8_t en_rb = 0u;
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x00u);
            (void)self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_EN_CONTROL_REG, &en_rb);
            self->m_pdTxErrSts = last_sts;
            self->m_pdEnCtrlRb = en_rb;
            return USBPD_ERR_IO;
        }
        if (sts != 0u) {
            self->m_pdLastIrqSts = sts;
            last_sts = sts;
        }
        if ((sts & PMIC_PDPHY_INT_SIG_RX_BIT) != 0u) {
            uint8_t en_rb = 0u;
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x00u);
            (void)self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_EN_CONTROL_REG, &en_rb);
            self->m_pdTxErrSts = sts;
            self->m_pdEnCtrlRb = en_rb;
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_SIG_RX_BIT);
            return USBPD_ERR_HARD_RESET;
        }
        if ((sts & PMIC_PDPHY_INT_MSG_TX_BIT) != 0u) {
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x00u);
            self->m_pdTxErrSts = sts;
            self->m_pdEnCtrlRb = 1u;
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_MSG_TX_BIT);
            return USBPD_OK;
        }
        if ((sts & (PMIC_PDPHY_INT_MSG_TX_FAIL | PMIC_PDPHY_INT_MSG_TX_DISCARD)) != 0u) {
            uint8_t en_rb = 0u;
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x00u);
            (void)self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_EN_CONTROL_REG, &en_rb);
            self->m_pdTxErrSts = sts;
            self->m_pdEnCtrlRb = en_rb;
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR,
                                      static_cast<uint8_t>(PMIC_PDPHY_INT_MSG_TX_FAIL |
                                                           PMIC_PDPHY_INT_MSG_TX_DISCARD));
            return USBPD_ERR_IO;
        }
        if ((batt_uptime_ms64() - start_ms) >= USBPD_T_SENDER_RESPONSE_MS) {
            uint8_t en_rb = 0u;
            (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_TX_CONTROL_REG, 0x00u);
            (void)self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_EN_CONTROL_REG, &en_rb);
            self->m_pdTxErrSts = last_sts;
            self->m_pdEnCtrlRb = en_rb;
            return USBPD_ERR_TIMEOUT;
        }
        pdphy_wait_ms(self->m_pdphyIrqOk, USBPD_PE_POLL_INTERVAL_MS);
    }
}

int AppleSmartBattery::pdphyRxPollCb(void *ctx, struct usbpd_rx_msg *out)
{
    auto *self = static_cast<AppleSmartBattery *>(ctx);
    if (!self || !out || !self->m_pdphyEnabled || !self->m_pdphyChnl.va || self->m_pdphyApid < 0)
        return USBPD_ERR_PARAM;

    uint8_t irq_sts = 0u;
    if (!self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_INT_LATCHED_STS, &irq_sts))
        return USBPD_ERR_IO;
    if (irq_sts != 0u)
        self->m_pdLastIrqSts = irq_sts;

    if ((irq_sts & PMIC_PDPHY_INT_SIG_RX_BIT) != 0u) {
        (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_SIG_RX_BIT);
        out->hard_reset = 1u;
        return 1;
    }
    if ((irq_sts & PMIC_PDPHY_INT_MSG_RX_DISCARD) != 0u) {
        (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, 0x00u);
        (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_MSG_RX_DISCARD);
    }
    if ((irq_sts & PMIC_PDPHY_INT_MSG_RX_BIT) == 0u)
        return 0;

    // Upstream alignment #2: verify RX_STATUS_REG (0x4A) RX_FRAME_TYPE == SOP (0).
    uint8_t rx_sts = 0u;
    if (self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_RX_STATUS_REG, &rx_sts) &&
        !pm8150b_pdphy_rx_is_sop(rx_sts)) {
        (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, 0x00u);
        (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_MSG_RX_BIT);
        return 0;
    }

    uint8_t rx_size = 0u;
    bool ok = self->spmiReadByte(self->m_pdphyApid, PMIC_PDPHY_RX_SIZE_REG, &rx_size);
    const uint32_t total_bytes = static_cast<uint32_t>(rx_size & 0x1Fu) + 1u;
    uint8_t buf[30] = {};
    if (ok && total_bytes >= 2u && total_bytes <= 30u) {
        for (uint32_t i = 0; i < total_bytes && ok; ++i) {
            ok = self->spmiReadByte(self->m_pdphyApid, static_cast<uint8_t>(PMIC_PDPHY_RX_BUF_REG + i), &buf[i]);
        }
    } else {
        ok = false;
    }

    // Immediately write RX_ACKNOWLEDGE (0x4B) = 0x00 to release RX FIFO token, THEN clear INT_LATCHED_CLR (0x14).
    (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_RX_ACKNOWLEDGE_REG, 0x00u);
    (void)self->spmiWriteByte(self->m_pdphyChnl.va, PMIC_PDPHY_INT_LATCHED_CLR, PMIC_PDPHY_INT_MSG_RX_BIT);

    if (!ok)
        return 0;

    const uint16_t hdr = static_cast<uint16_t>(buf[0]) | (static_cast<uint16_t>(buf[1]) << 8);
    const uint8_t msg_type = static_cast<uint8_t>(hdr & 0x1Fu);
    const uint8_t num_objs = static_cast<uint8_t>((hdr >> 12) & 0x07u);
    if (num_objs > 7u || total_bytes < static_cast<uint32_t>(2u + static_cast<uint32_t>(num_objs) * 4u))
        return 0;

    out->header = hdr;
    out->msg_type = msg_type;
    out->num_objs = num_objs;
    out->hard_reset = 0u;
    for (uint8_t i = 0; i < num_objs; ++i) {
        const uint32_t off = 2u + static_cast<uint32_t>(i) * 4u;
        out->objs[i] = static_cast<uint32_t>(buf[off]) |
                       (static_cast<uint32_t>(buf[off + 1u]) << 8) |
                       (static_cast<uint32_t>(buf[off + 2u]) << 16) |
                       (static_cast<uint32_t>(buf[off + 3u]) << 24);
    }
    return 1;
}

uint64_t AppleSmartBattery::pdphyGetTimeMsCb(void *)
{
    return batt_uptime_ms64();
}

void AppleSmartBattery::pdphySleepMsCb(void *, uint32_t ms)
{
    if (ms > 0u)
        IOSleep(ms);
}

void AppleSmartBattery::requestImmediateBuckRestore()
{
    if (m_fastchgLock) {
        IOLockLock(m_fastchgLock);
        m_fastchgSnap.buck_restore_requested = true;
        IOLockUnlock(m_fastchgLock);
    }
    if (m_timer && !m_fastchgStop)
        m_timer->setTimeoutMS(ENUMA_BAT_FAST_RESTORE_MS);
}

void AppleSmartBattery::shutdownPpsOnThread(bool send_5v_fixed, bool disable_pdphy, uint32_t fault_reason)
{
    // 1. Immediately disable slave BEFORE master with bounded retry and error checking.
    const int pump_off_rc = enuma_pps_disable_pumps_checked(
        &m_pumpSlave, m_pumpSlaveReady ? 1 : 0,
        &m_pumpMaster, m_pumpMasterReady ? 1 : 0, 2u);
    const bool pumps_off_ok = (pump_off_rc == 0);
    if (m_ppsPmReady) {
        enuma_pps_pm_reset(&m_ppsPm);
        m_ppsPm.fault_reason = pumps_off_ok
            ? fault_reason
            : (fault_reason | PPS_FAULT_IO);
    }

    // 2. Cleanly return adapter to 5V/3A Fixed PDO1 if requested and not on PC USB.
    if (send_5v_fixed && m_pdphyEnabled && m_pdPe.in_pps_contract) {
        const uint32_t fixed_rdo = usbpd_build_fixed_rdo(1u, ENUMA_PPS_SAFE_IBUS_MA, ENUMA_PPS_SAFE_IBUS_MA);
        if (fixed_rdo != 0u)
            (void)usbpd_pe_request_rdo(&m_pdPe, fixed_rdo);
    }

    // 3. Optionally disable PDPHY hardware (unplug, PC USB, or stop). Never send Hard Reset on PC USB.
    if (disable_pdphy)
        disablePdphyHw();

    bool was_active = false;
    if (m_fastchgLock) {
        IOLockLock(m_fastchgLock);
        was_active = m_fastchgSnap.pps_active || m_fastchgSnap.pps_pumps_switching;
        if (pumps_off_ok) {
            m_fastchgSnap.pps_active = false;
            m_fastchgSnap.pps_pumps_switching = false;
            m_fastchgSnap.report_vbus_mv = 0u;
            m_fastchgSnap.report_ibus_ma = 0u;
            m_fastchgSnap.fault_reason = fault_reason;
        } else {
            // Keep active/switching latched so supervisor retries charge-pump shutdown on next tick.
            m_fastchgSnap.fault_reason = fault_reason | PPS_FAULT_IO;
        }
        if (was_active)
            m_fastchgSnap.buck_restore_requested = true;
        IOLockUnlock(m_fastchgLock);
    }
    updatePpsDiag(nullptr);
    if (was_active)
        requestImmediateBuckRestore();
}

void AppleSmartBattery::fastchgThreadEntry(void *param, wait_result_t)
{
    auto *self = static_cast<AppleSmartBattery *>(param);
    if (self)
        self->fastchgThreadLoop();
    thread_terminate(current_thread());
}

void AppleSmartBattery::startFastchgThread()
{
    if (m_fastchgThreadRunning || !m_fastchgLock)
        return;
    m_fastchgStop = false;
    m_fastchgExited = false;

#ifdef BASEPRI_PREEMPT
    constexpr integer_t kFastchgThreadPri = BASEPRI_PREEMPT;  // 92
#elif defined(MAXPRI_KERNEL)
    constexpr integer_t kFastchgThreadPri = MAXPRI_KERNEL - 3; // 92
#else
    constexpr integer_t kFastchgThreadPri = 92;
#endif

    thread_t thread = THREAD_NULL;
    kern_return_t kr = KERN_FAILURE;
#if defined(XNU_KERNEL_PRIVATE)
    kr = kernel_thread_start_priority(&AppleSmartBattery::fastchgThreadEntry, this, kFastchgThreadPri, &thread);
#else
    if (&kernel_thread_start_priority != nullptr)
        kr = kernel_thread_start_priority(&AppleSmartBattery::fastchgThreadEntry, this, kFastchgThreadPri, &thread);
#endif
    if (kr != KERN_SUCCESS)
        kr = kernel_thread_start(&AppleSmartBattery::fastchgThreadEntry, this, &thread);

    if (kr == KERN_SUCCESS && thread != THREAD_NULL) {
        m_fastchgThreadRunning = true;
        thread_deallocate(thread);
    } else {
        m_fastchgExited = true;
        printf("enuma battery: failed to start dedicated fastchg monitor thread (kr=%d)\n", kr);
    }
}

void AppleSmartBattery::stopFastchgThread()
{
    if (!m_fastchgThreadRunning)
        return;
    m_fastchgStop = true;
    for (unsigned i = 0; i < 60u && !m_fastchgExited; ++i)
        IOSleep(20);
    m_fastchgThreadRunning = false;
}

extern "C" int enuma_spmi_irq_register(uint32_t apid, void (*cb)(uint32_t st)) __attribute__((weak_import));
extern "C" volatile uint32_t enuma_spmi_irq_diag[4] __attribute__((weak_import));
static volatile uint32_t g_fastchg_wake = 0u;
static volatile uint32_t g_pdphy_wake = 0u;
static void fastchg_spmi_irq_cb(uint32_t)
{
    __atomic_fetch_add(&g_fastchg_irq_cnt, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_fastchg_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_fastchg_wake)));
}
static void pdphy_spmi_irq_cb(uint32_t)
{
    __atomic_fetch_add(&g_pdphy_irq_cnt, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_pdphy_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_pdphy_wake)));
}
static void fastchg_wait_idle(bool irq_mode, uint32_t unplug_streak)
{
    if (!irq_mode || unplug_streak > 0u) {
        IOSleep(150u);
        return;
    }
    assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_fastchg_wake)),
                        THREAD_UNINT, 2000u, NSEC_PER_MSEC);
    if (__atomic_exchange_n(&g_fastchg_wake, 0u, __ATOMIC_ACQ_REL) != 0u) {
        clear_wait(current_thread(), THREAD_AWAKENED);
    } else {
        thread_block(THREAD_CONTINUE_NULL);
        __atomic_store_n(&g_fastchg_wake, 0u, __ATOMIC_RELEASE);
    }
}
static void pdphy_wait_ms(bool pdphy_irq_mode, uint32_t ms)
{
    if (!pdphy_irq_mode || ms == 0u) {
        if (ms > 0u)
            IOSleep(ms);
        return;
    }
    assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_pdphy_wake)),
                        THREAD_UNINT, ms, NSEC_PER_MSEC);
    if (__atomic_exchange_n(&g_pdphy_wake, 0u, __ATOMIC_ACQ_REL) != 0u) {
        clear_wait(current_thread(), THREAD_AWAKENED);
    } else {
        thread_block(THREAD_CONTINUE_NULL);
        __atomic_store_n(&g_pdphy_wake, 0u, __ATOMIC_RELEASE);
    }
}

void AppleSmartBattery::fastchgThreadLoop()
{
    bool discover_done = false;
    uint32_t discover_retries = 0u;
    uint64_t next_discover_ms = 0u;
    bool fault_latched = false;
    uint32_t pd_9v_fail_streak = 0u;
    uint32_t pd_rdo_fail_streak = 0u;
    uint64_t last_9v_req_ms = 0u;
    uint64_t detached_since_ms = 0u;
    struct enuma_pd_replug_fsm replug_fsm;
    enuma_pd_replug_init(&replug_fsm);
    bool usbin_irq_ok = false;
    bool pdphy_irq_ok = false;
    if (&enuma_spmi_irq_register && &enuma_spmi_irq_diag != nullptr) {
        for (unsigned wait = 0u; wait < 80u; ++wait) {
            if (__atomic_load_n(&enuma_spmi_irq_diag[0], __ATOMIC_ACQUIRE) != 0u) break;
            IOSleep(100u);
        }
        if (__atomic_load_n(&enuma_spmi_irq_diag[0], __ATOMIC_ACQUIRE) == 1u) {
            if (m_usbinApid >= 0 && m_usbinChnl.va) {
                bool icfg = spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_INT_SET_TYPE,
                                        PMIC_USBIN_PLUGIN_BIT, PMIC_USBIN_PLUGIN_BIT);
                icfg = icfg && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_INT_POLARITY_HIGH,
                                           PMIC_USBIN_PLUGIN_BIT, PMIC_USBIN_PLUGIN_BIT);
                icfg = icfg && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_INT_POLARITY_LOW,
                                           PMIC_USBIN_PLUGIN_BIT, PMIC_USBIN_PLUGIN_BIT);
                icfg = icfg && spmiWriteByte(m_usbinChnl.va, PMIC_INT_LATCHED_CLR, PMIC_USBIN_PLUGIN_BIT);
                icfg = icfg && spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_INT_EN_SET,
                                           PMIC_USBIN_PLUGIN_BIT, PMIC_USBIN_PLUGIN_BIT);
                if (icfg && enuma_spmi_irq_register(static_cast<uint32_t>(m_usbinApid), fastchg_spmi_irq_cb) == 0)
                    usbin_irq_ok = true;
            }
            if (m_pdphyApid >= 0 && enuma_spmi_irq_register(static_cast<uint32_t>(m_pdphyApid), pdphy_spmi_irq_cb) == 0) {
                pdphy_irq_ok = true;
                m_pdphyIrqOk = true;
            }
        }
    }
    const bool irq_mode = usbin_irq_ok;
    printf("enuma battery: fastchg usbin_irq=%d pdphy_irq=%d\n", usbin_irq_ok ? 1 : 0, pdphy_irq_ok ? 1 : 0);

    while (!m_fastchgStop) {
        if (usbin_irq_ok && m_usbinChnl.va) {
            (void)spmiWriteByte(m_usbinChnl.va, PMIC_INT_LATCHED_CLR, PMIC_USBIN_PLUGIN_BIT);
        }
        // Fast 500 ms raw PM8150B USBIN edge detector (2-tick / ~1s unplug debounce,
        // decoupled from 6s UI debounce, serialized via m_spmiLock).
        // Immediately releases DWC3 PC-USB latch on genuine physical unplug so swapping from
        // PC USB to a wall charger (e.g. Cuktech 10) never stays stuck at 500 mA / 2W.
        if (m_usbinApid >= 0 || m_typecApid >= 0) {
            struct usbin_spmi_sample raw_spmi = {};
            const bool raw_usbin = readUsbinPresent(&raw_spmi);
            const bool cc_attached = raw_spmi.misc_ok &&
                                     ((raw_spmi.misc & PMIC_TYPEC_CC_ATTACHED_BIT) != 0u);
            const uint32_t usb_st_edge = (&enuma_usb_diag != nullptr)
                ? __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_RELAXED)
                : 0u;
            const bool edge_pc_usb = (usb_st_edge == 4u || usb_st_edge == 5u);
            const bool spmi_both_ok = raw_spmi.usbin_ok && raw_spmi.misc_ok;
            if (raw_spmi.usbin_ok || raw_spmi.misc_ok) {
                __atomic_store_n(&m_rawUsbinPresent, raw_usbin ? 1u : 0u, __ATOMIC_RELAXED);
                const bool was_init = (replug_fsm.initialized != 0u);
                const enum enuma_replug_action act = enuma_pd_replug_step(
                    &replug_fsm, raw_usbin ? 1u : 0u, cc_attached ? 1u : 0u,
                    edge_pc_usb ? 1u : 0u, spmi_both_ok ? 1u : 0u);
                if (!was_init) {
                    if (act == ENUMA_REPLUG_ACT_UNPLUG && &enuma_usb_cdc_set_vbus != nullptr) {
                        enuma_usb_cdc_set_vbus(0u);
                    }
                } else if (act == ENUMA_REPLUG_ACT_PLUG) {
                    // Physical cable replug detected (including <3s fast wall-adapter replug)!
                    const uint64_t now_plug_ms = batt_uptime_ms64();
                    if (detached_since_ms != 0u && now_plug_ms >= detached_since_ms &&
                        (now_plug_ms - detached_since_ms) >= 5000u) {
                        pd_9v_fail_streak = 0u;
                        pd_rdo_fail_streak = 0u;
                        last_9v_req_ms = 0u;
                        m_pd9vFailStreak = 0u;
                        m_pdRdoFailStreak = 0u;
                    }
                    detached_since_ms = 0u;
                    __atomic_store_n(&m_needUnplugReset, 0u, __ATOMIC_RELEASE);
                    __atomic_fetch_add(&m_hotplugPlugCnt, 1u, __ATOMIC_RELAXED);
                    __atomic_store_n(&m_needApsdRerun, 1u, __ATOMIC_RELEASE);
                    if (!edge_pc_usb && m_fastchgLock) {
                        IOLockLock(m_fastchgLock);
                        m_fastchgSnap.ext_connected = true;
                        m_fastchgSnap.pc_usb_host = false;
                        IOLockUnlock(m_fastchgLock);
                    }
                    if (enuma_pd_should_restart_on_plug(pd_rdo_fail_streak)) {
                        discover_done = false;
                        discover_retries = 0u;
                        next_discover_ms = now_plug_ms + 50u; /* Catch unsolicited Source_Capabilities quickly */
                        fault_latched = false;
                        m_uvdmDone = false;
                        m_hvdcpConfigured = false;
                        m_adapterAllowConfigured = false;
                        __atomic_store_n(&m_pdDiscoveryFinished, 0u, __ATOMIC_RELEASE);
                    } else {
                        // Circuit breaker latched: keep PDPHY off across ErrorRecovery drop/replug.
                        discover_done = true;
                        __atomic_store_n(&m_pdDiscoveryFinished, 1u, __ATOMIC_RELEASE);
                    }
                    syncPdDiag();
                    if (&enuma_usb_cdc_set_vbus != nullptr) {
                        enuma_usb_cdc_set_vbus(1u);
                    }
                    if (m_timer && !m_fastchgStop) {
                        m_timer->setTimeoutMS(100u);
                    }
                } else if (act == ENUMA_REPLUG_ACT_UNPLUG) {
                    const uint64_t now_unplug_ms = batt_uptime_ms64();
                    if (detached_since_ms == 0u)
                        detached_since_ms = now_unplug_ms;
                    if (enuma_pd_is_9v_brownout_unplug(last_9v_req_ms, now_unplug_ms)) {
                        ++pd_9v_fail_streak;
                        m_pd9vFailStreak = pd_9v_fail_streak;
                    }
                    last_9v_req_ms = 0u;
                    if (m_fastchgLock) {
                        IOLockLock(m_fastchgLock);
                        m_fastchgSnap.ext_connected = false;
                        IOLockUnlock(m_fastchgLock);
                    }
                    __atomic_fetch_add(&m_hotplugUnplugCnt, 1u, __ATOMIC_RELAXED);
                    __atomic_store_n(&m_needUnplugReset, 1u, __ATOMIC_RELEASE);
                    discover_done = false;
                    discover_retries = 0u;
                    next_discover_ms = 0u;
                    fault_latched = false;
                    m_uvdmDone = false;
                    m_hvdcpConfigured = false;
                    m_adapterAllowConfigured = false;
                    __atomic_store_n(&m_pdDiscoveryFinished, 0u, __ATOMIC_RELEASE);
                    if (&enuma_usb_cdc_set_vbus != nullptr) {
                        enuma_usb_cdc_set_vbus(0u);
                    }
                    if (m_pdphyEnabled || (m_pumpMasterReady && m_pumpMaster.enabled) ||
                        (m_pumpSlaveReady && m_pumpSlave.enabled)) {
                        shutdownPpsOnThread(false, true, PPS_FAULT_NONE);
                    }
                    syncPdDiag();
                    if (m_timer && !m_fastchgStop) {
                        m_timer->setTimeoutMS(50u);
                    }
                }
            }
        }

        struct enuma_fastchg_snap snap = {};
        if (m_fastchgLock) {
            IOLockLock(m_fastchgLock);
            snap = m_fastchgSnap;
            IOLockUnlock(m_fastchgLock);
        }

        // Direct atomic check of USB CDC-ACM state every 250 ms so mid-session PC USB attach
        // immediately disables pumps & PDPHY without waiting for the 3s pollBattery() tick.
        const uint32_t live_usb_st = (&enuma_usb_diag != nullptr)
            ? __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_RELAXED)
            : 0u;
        const bool live_pc_usb = snap.pc_usb_host || (live_usb_st == 4u || live_usb_st == 5u);

        if (!snap.valid || !snap.ext_connected || live_pc_usb ||
            !snap.fastchg_enabled || !snap.pps_enabled) {
            if (live_pc_usb) {
                pd_9v_fail_streak = 0u;
                pd_rdo_fail_streak = 0u;
                m_pd9vFailStreak = 0u;
                m_pdRdoFailStreak = 0u;
                last_9v_req_ms = 0u;
            }
            if (live_pc_usb || enuma_pd_should_restart_on_plug(pd_rdo_fail_streak)) {
                discover_done = false;
                discover_retries = 0u;
                next_discover_ms = 0u;
                fault_latched = false;
                __atomic_store_n(&m_pdDiscoveryFinished, 0u, __ATOMIC_RELEASE);
            }
            const bool need_shutdown =
                snap.pps_active || snap.pps_pumps_switching ||
                (m_pumpMasterReady && m_pumpMaster.enabled) ||
                (m_pumpSlaveReady && m_pumpSlave.enabled) ||
                m_pdphyEnabled;
            if (need_shutdown) {
                // Never send 5V Fixed RDO or Hard Reset on PC USB; only disable PDPHY cleanly.
                shutdownPpsOnThread(false, true, PPS_FAULT_NONE);
            }
            syncPdDiag();
            fastchg_wait_idle(irq_mode, replug_fsm.unplug_streak);
            continue;
        }

        // Phase A: USB-PD Explicit Contract negotiation on wall adapters runs independently of
        // m_ppsPmReady (pump=0/0), latched_full, and SOC <= 85%, so Xiaomi/PD chargers enter
        // USB-PD mode instead of falling back to Apple 2.4A. Retry up to 3 times with PD 2.0
        // fallback if PD 3.0 Get_Source_Cap times out.
        if (!discover_done && !fault_latched) {
            const uint64_t now_disc_ms = batt_uptime_ms64();
            if (now_disc_ms >= next_discover_ms) {
                m_pdTxSpecRev = (discover_retries == 1u) ? 1u : 2u;
                // #20: Pre-configure SMB5 USBIN_ADAPTER_ALLOW=0x08 (5V_TO_9V) and safe ICL cap BEFORE
                // enabling PDPHY so Request is transmitted in <1 ms after Source_Capabilities (within 24 ms tSenderResponse)!
                const bool allow_9v_hw = ensureSmb5Allow5vTo9v(true, 1900u);
                if (enablePdphyHw()) {
                    int disc_rc = usbpd_pe_discover_caps(&m_pdPe);
                    m_pdLastDiscRc = disc_rc;
                    const bool caps_ok = (disc_rc == USBPD_OK || disc_rc == USBPD_ERR_NO_PPS) &&
                                         (m_pdPe.has_src_caps || m_pdPe.pps_cap.valid);
                    if (caps_ok) {
                        discover_done = true;
                        __atomic_store_n(&m_pdDiscoveryFinished, 1u, __ATOMIC_RELEASE);
                        discover_retries = 0u;
                        const int allow_9v = enuma_pd_should_allow_9v(
                            snap.latched_full ? 1u : 0u,
                            snap.soc_pct,
                            m_pdPe.pps_cap.fixed_9v_obj_pos,
                            pd_9v_fail_streak);
                        const uint32_t safe_9v_icl = allow_9v
                            ? enuma_pd_9v_safe_icl_ma(m_pdPe.pps_cap.fixed_9v_ma)
                            : 0u;
                        uint32_t init_rdo = usbpd_pe_select_initial_rdo_checked(
                            &m_pdPe.pps_cap, allow_9v, allow_9v_hw ? 1 : 0);
                        if (init_rdo == 0u) {
                            init_rdo = usbpd_build_fixed_rdo(1u, ENUMA_PPS_SAFE_IBUS_MA, ENUMA_PPS_SAFE_IBUS_MA);
                        }
                        int rdo_rc = USBPD_ERR_PARAM;
                        bool need_disable_pd = false;
                        if (init_rdo != 0u) {
                            if (allow_9v && allow_9v_hw)
                                last_9v_req_ms = batt_uptime_ms64();
                            rdo_rc = usbpd_pe_request_rdo(&m_pdPe, init_rdo);
                            m_pdLastRdoRc = rdo_rc;
                            m_pdLastFailStage = m_pdPe.last_fail_stage;
                            m_pdLastAttemptRdo = init_rdo;
                            if (rdo_rc == USBPD_OK) {
                                pd_rdo_fail_streak = 0u;
                                m_pdRdoFailStreak = 0u;
                            } else {
                                ++pd_rdo_fail_streak;
                                m_pdRdoFailStreak = pd_rdo_fail_streak;
                                if (allow_9v && allow_9v_hw) {
                                    ++pd_9v_fail_streak;
                                    m_pd9vFailStreak = pd_9v_fail_streak;
                                    last_9v_req_ms = 0u;
                                }
                                // Immediate circuit breaker on any RDO failure: disable PDPHY
                                // right after logging so HW never auto-GoodCRCs into a 2.5s loop.
                                need_disable_pd = true;
                            }
                        }
                        uint8_t post_usbin = 0u, post_chgr = 0u, post_allow = 0u, post_il = 0u;
                        if (m_usbinApid >= 0) {
                            (void)spmiReadByte(m_usbinApid, PMIC_INT_RT_STS, &post_usbin);
                            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_ADAPTER_ALLOW, &post_allow);
                            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_CMD_IL, &post_il);
                        }
                        if (m_chgrApid >= 0) {
                            (void)spmiReadByte(m_chgrApid, PMIC_CHGR_STATUS, &post_chgr);
                        }
                        printf("enuma battery: USB-PD contract rev=%u has_caps=%u pps=%u %u-%umV %umA 9v_pos=%u 9v_ma=%u icl9v=%u allow9v=%d hw5to9=%d fail9v=%u rfail=%u rdo_rc=%d fstg=%u irq=0x%02x st=%u usbin=0x%02x chgr=0x%02x allow=0x%02x il=0x%02x\n",
                               m_pdPe.spec_rev, m_pdPe.has_src_caps, m_pdPe.pps_cap.valid,
                               m_pdPe.pps_cap.min_mv, m_pdPe.pps_cap.max_mv,
                               m_pdPe.pps_cap.max_ma,
                               m_pdPe.pps_cap.fixed_9v_obj_pos, m_pdPe.pps_cap.fixed_9v_ma,
                               safe_9v_icl, allow_9v, allow_9v_hw ? 1 : 0,
                               pd_9v_fail_streak, pd_rdo_fail_streak, rdo_rc,
                               m_pdPe.last_fail_stage, m_pdLastIrqSts,
                               static_cast<unsigned>(m_pdPe.state),
                               post_usbin, post_chgr, post_allow, post_il);
                        syncPdDiag();
                        if (need_disable_pd) {
                            disablePdphyHw();
                            syncPdDiag();
                        }
                    } else {
                        ++discover_retries;
                        syncPdDiag();
                        if (discover_retries >= 3u) {
                            disablePdphyHw();
                            discover_done = true;
                            __atomic_store_n(&m_pdDiscoveryFinished, 1u, __ATOMIC_RELEASE);
                            m_pdTxSpecRev = 2u;
                            syncPdDiag();
                        } else {
                            /* #20: Keep EN_CONTROL=1 across retries so HW auto-GoodCRC stays active. */
                            (void)spmiWriteByte(m_pdphyChnl.va, PMIC_PDPHY_MSG_CONFIG_REG,
                                                pm8150b_pdphy_msg_config((discover_retries == 1u) ? 1u : 2u));
                            next_discover_ms = now_disc_ms + 300u;
                        }
                    }
                } else {
                    m_pdLastDiscRc = -100;
                    discover_done = true;
                    __atomic_store_n(&m_pdDiscoveryFinished, 1u, __ATOMIC_RELEASE);
                    syncPdDiag();
                }
            } else {
                IOSleep(50u);
                continue;
            }
        }

        // Service non-blocking PD RX (Get_Sink_Cap, VDM Discover Identity, Xiaomi UVDM temp/OTP)
        // continuously while in PD_PE_READY, even if pumps are unavailable or SOC is 99%.
        if (m_pdphyEnabled && m_pdPe.state == PD_PE_READY) {
            if (last_9v_req_ms != 0u && !enuma_pd_is_9v_brownout_unplug(last_9v_req_ms, batt_uptime_ms64())) {
                last_9v_req_ms = 0u;
            }
            int rx_svc_rc = usbpd_pe_service_rx(&m_pdPe);
            if (rx_svc_rc == USBPD_ERR_HARD_RESET) {
                if (last_9v_req_ms != 0u) {
                    ++pd_9v_fail_streak;
                    m_pd9vFailStreak = pd_9v_fail_streak;
                    last_9v_req_ms = 0u;
                }
                printf("enuma battery: PD Hard Reset RX (fail9v=%u) -> re-negotiate\n", pd_9v_fail_streak);
                discover_done = false;
                m_adapterAllowConfigured = false;
                shutdownPpsOnThread(false, false, PPS_FAULT_NONE);
                syncPdDiag();
                IOSleep(ENUMA_FASTCHG_IDLE_MS);
                continue;
            }
            if (m_pdPe.adapter_otp) {
                printf("enuma battery: PD adapter OTP (temp=%dC) -> immediate fault exit\n",
                       m_pdPe.adapter_temp_c);
                fault_latched = true;
                shutdownPpsOnThread(true, false, PPS_FAULT_ADAPTER_OTP);
                IOSleep(ENUMA_FASTCHG_IDLE_MS);
                continue;
            }
        }

        // Run Xiaomi UVDM 0x2717 auth probe once per plug after Explicit Contract on wall adapters
        // with a valid PPS APDO (zero side effects on PC USB or non-Xiaomi chargers).
        if (m_pdphyEnabled && m_pdPe.state == PD_PE_READY && m_pdPe.pps_cap.valid && !m_uvdmDone) {
            m_uvdmDone = true;
            uint64_t ent = mach_absolute_time();
            uint8_t seed_idx = static_cast<uint8_t>(ent % XIAOMI_UVDM_SEED_COUNT);
            uint8_t chal[16];
            for (unsigned i = 0u; i < 16u; ++i) {
                ent = ent * 6364136223846793005ULL + 1442695040888963407ULL;
                chal[i] = static_cast<uint8_t>((ent >> 32) & 0xFFu);
            }
            (void)usbpd_pe_run_xiaomi_uvdm_auth(&m_pdPe, seed_idx, chal);
            syncPdDiag();
        }

        // Phase B: 2:1 BQ25970 PPS charge pump stays strictly gated behind m_ppsPumpMode >= 1,
        // m_ppsPmReady, !latched_full, !fault_latched, valid PPS APDO, and all Tier 3 safety invariants.
        if (m_ppsPumpMode == 0u || !m_ppsPmReady || snap.latched_full || fault_latched || !m_pdPe.pps_cap.valid) {
            if (snap.pps_active || snap.pps_pumps_switching ||
                (m_pumpMasterReady && m_pumpMaster.enabled) ||
                (m_pumpSlaveReady && m_pumpSlave.enabled)) {
                shutdownPpsOnThread(true, false, PPS_FAULT_NONE);
            }
            IOSleep(ENUMA_FASTCHG_IDLE_MS);
            continue;
        }

        struct enuma_pps_gate_input gate = {};
        gate.ext_connected = 1u;
        gate.pc_usb_host = 0u;
        gate.pps_cap_valid = m_pdPe.pps_cap.valid;
        gate.both_packs_ok = snap.both_packs_ok ? 1u : 0u;
        gate.fg_fail_streak = snap.fg_fail_streak;
        gate.soc_pct = snap.soc_pct;
        gate.min_temp_c = snap.min_temp_c;
        gate.max_temp_c = snap.max_temp_c;
        gate.max_volt_mv = snap.max_volt_mv;
        gate.volt_diff_mv = snap.volt_diff_mv;
        gate.thermal_active = snap.thermal_active;
        gate.thermal_level = snap.thermal_level;
        gate.thermal_chg_max_fcc_ma = snap.thermal_chg_max_fcc_ma;
        gate.pps_active = snap.pps_active ? 1u : 0u;
        gate.charge_limit_pct = snap.charge_limit_pct;

        if (enuma_pps_check_safety_gate(&gate) != 1) {
            if (snap.pps_active || snap.pps_pumps_switching ||
                (m_pumpMasterReady && m_pumpMaster.enabled) ||
                (m_pumpSlaveReady && m_pumpSlave.enabled)) {
                printf("enuma battery: PPS safety gate tripped (packs=%d fg=%u soc=%u t=%d..%d v=%u dv=%u th=%u/%u) -> Buck restore\n",
                       snap.both_packs_ok ? 1 : 0, snap.fg_fail_streak, snap.soc_pct,
                       snap.min_temp_c, snap.max_temp_c, snap.max_volt_mv, snap.volt_diff_mv,
                       snap.thermal_level, snap.thermal_chg_max_fcc_ma);
                shutdownPpsOnThread(true, false, PPS_FAULT_NONE);
            }
            IOSleep(ENUMA_FASTCHG_IDLE_MS);
            continue;
        }

        // Gate 2: <= 8s tPPSRequest keepalive while in PPS contract.
        const uint64_t now_ms = batt_uptime_ms64();
        int ka_rc = usbpd_pe_service_keepalive(&m_pdPe, now_ms);
        if (ka_rc != USBPD_OK) {
            printf("enuma battery: PPS keepalive failed (rc=%d) -> immediate fault exit\n", ka_rc);
            fault_latched = true;
            shutdownPpsOnThread(true, false, PPS_FAULT_PD_KEEPALIVE);
            IOSleep(ENUMA_FASTCHG_IDLE_MS);
            continue;
        }

        // Gate 3: step dual-pump policy (reads both ADCs, pets BOTH 5s WDTs every 250ms, checks HW+SW OVP/OCP/OTP).
        struct enuma_pps_pm_input pps_in = {};
        pps_in.pd_connected = 1u;
        pps_in.force_single_pump = (m_ppsPumpMode < 2u) ? 1u : 0u;
        pps_in.vbat_mv = snap.max_volt_mv;
        pps_in.vbatt_diff_mv = snap.volt_diff_mv;
        pps_in.batt_temp_dc = snap.max_temp_dc;
        pps_in.soc_thermal_level = snap.thermal_level;
        pps_in.pps_cap = m_pdPe.pps_cap;

        struct enuma_pps_pm_output pps_out = {};
        if (enuma_pps_pm_step(&m_ppsPm, &pps_in, &pps_out) != USBPD_OK) {
            fault_latched = true;
            shutdownPpsOnThread(true, false, PPS_FAULT_IO);
            IOSleep(ENUMA_FASTCHG_IDLE_MS);
            continue;
        }
        updatePpsDiag(&pps_out);

        if (pps_out.state == PPS_PM_FAULT_EXIT) {
            printf("enuma battery: PPS fault=0x%x -> immediate slave/master disable & Buck restore\n",
                   pps_out.fault_reason);
            fault_latched = true;
            shutdownPpsOnThread(true, false, pps_out.fault_reason);
            IOSleep(ENUMA_FASTCHG_IDLE_MS);
            continue;
        }

        if (pps_out.state == PPS_PM_ENTRY ||
            pps_out.state == PPS_PM_SINGLE_PUMP ||
            pps_out.state == PPS_PM_DUAL_PUMP ||
            pps_out.state == PPS_PM_TAPER) {
            if (pps_out.rdo != 0u && pps_out.rdo != m_pdPe.active_rdo) {
                if (pps_out.req_vbus_mv > 5000u && !ensureSmb5Allow5vTo9v(true)) {
                    printf("enuma battery: SMB5 5V-9V allow failed before PPS RDO -> safe exit\n");
                    fault_latched = true;
                    shutdownPpsOnThread(true, false, PPS_FAULT_IO);
                    IOSleep(ENUMA_FASTCHG_IDLE_MS);
                    continue;
                }
                int rdo_rc = usbpd_pe_request_rdo(&m_pdPe, pps_out.rdo);
                if (rdo_rc != USBPD_OK) {
                    printf("enuma battery: PPS RDO handshake failed (rc=%d) -> immediate fault exit\n", rdo_rc);
                    fault_latched = true;
                    shutdownPpsOnThread(true, false, PPS_FAULT_PD_KEEPALIVE);
                    IOSleep(ENUMA_FASTCHG_IDLE_MS);
                    continue;
                }
            }
            const bool switching_now = (pps_out.master_en != 0u) || (pps_out.slave_en != 0u);
            bool need_buck_standby_notify = false;
            if (m_fastchgLock) {
                IOLockLock(m_fastchgLock);
                need_buck_standby_notify = (!m_fastchgSnap.pps_pumps_switching && switching_now);
                m_fastchgSnap.pps_active = true;
                m_fastchgSnap.pps_pumps_switching = switching_now;
                m_fastchgSnap.report_vbus_mv = pps_out.req_vbus_mv;
                m_fastchgSnap.report_ibus_ma = pps_out.req_ibus_ma;
                m_fastchgSnap.fault_reason = pps_out.fault_reason;
                IOLockUnlock(m_fastchgLock);
            }
            if (need_buck_standby_notify && m_timer && !m_fastchgStop)
                m_timer->setTimeoutMS(ENUMA_BAT_FAST_RESTORE_MS);

            IOSleep(ENUMA_FASTCHG_ACTIVE_MS);
            continue;
        }

        // Clean taper exit to PPS_PM_IDLE -> restore 5V Fixed PDO1 and hand off to PM8150B Buck CV.
        if (snap.pps_active || snap.pps_pumps_switching || m_pdPe.in_pps_contract) {
            shutdownPpsOnThread(true, false, PPS_FAULT_NONE);
        }
        fastchg_wait_idle(irq_mode, replug_fsm.unplug_streak);
    }

    // Thread teardown: always ensure pumps and PDPHY are safely disabled.
    shutdownPpsOnThread(false, true, PPS_FAULT_NONE);
    m_fastchgExited = true;
}

void AppleSmartBattery::initSymbols()
{
    m_symAdapterDetails = OSSymbol::withCString("AdapterDetails");
    m_symFullyCharged = OSSymbol::withCString("FullyCharged");
    m_symRawCurrentCap = OSSymbol::withCString("AppleRawCurrentCapacity");
    m_symRawMaxCap = OSSymbol::withCString("AppleRawMaxCapacity");
    m_symDesignCap = OSSymbol::withCString("DesignCapacity");
    m_symTemperature = OSSymbol::withCString("Temperature");
    m_symRawExternalConnected = OSSymbol::withCString("AppleRawExternalConnected");
    m_symInstantAmperage = OSSymbol::withCString("InstantAmperage");
    m_symNominalChargeCapacity = OSSymbol::withCString("NominalChargeCapacity");
    m_symAmperage = OSSymbol::withCString("Amperage");
}

void AppleSmartBattery::releaseSymbols()
{
    OSSafeReleaseNULL(m_symAdapterDetails);
    OSSafeReleaseNULL(m_symFullyCharged);
    OSSafeReleaseNULL(m_symRawCurrentCap);
    OSSafeReleaseNULL(m_symRawMaxCap);
    OSSafeReleaseNULL(m_symDesignCap);
    OSSafeReleaseNULL(m_symTemperature);
    OSSafeReleaseNULL(m_symRawExternalConnected);
    OSSafeReleaseNULL(m_symInstantAmperage);
    OSSafeReleaseNULL(m_symNominalChargeCapacity);
    OSSafeReleaseNULL(m_symAmperage);
}

void AppleSmartBattery::setPSNumber32(const OSSymbol *key, uint32_t value)
{
    if (!key)
        return;
    if (OSNumber *num = OSNumber::withNumber(value, 32)) {
        setPSProperty(key, num);
        num->release();
    }
}

void AppleSmartBattery::setPSNumberSigned32(const OSSymbol *key, int32_t value)
{
    if (!key)
        return;
    if (OSNumber *num = OSNumber::withNumber(static_cast<unsigned long long>(static_cast<int64_t>(value)), 32)) {
        setPSProperty(key, num);
        num->release();
    }
}

bool AppleSmartBattery::mapSpmiWriteChnl(int apid, bool ee0, struct spmi_write_chnl *out)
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

void AppleSmartBattery::releaseSpmiWriteChnl(struct spmi_write_chnl *ch)
{
    if (!ch)
        return;
    ch->va = nullptr;
    OSSafeReleaseNULL(ch->map);
    OSSafeReleaseNULL(ch->desc);
}

bool AppleSmartBattery::initSpmiUsbin()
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
        { ENUMA_PPID_FLASH,  &m_flashApid, -1, false },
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
    (void)mapSpmiWriteChnl(slots[6].found, slots[6].ee0, &m_flashChnl);
    __atomic_store_n(&g_bat, this, __ATOMIC_RELEASE);
    return true;
}

void AppleSmartBattery::releaseSpmiUsbin()
{
    __atomic_store_n(&g_bat, nullptr, __ATOMIC_SEQ_CST);
    EnumaSpmiLock bus_lk;
    if (m_spmiLock)
        IOLockLock(m_spmiLock);
    m_chgrApid = -1;
    m_miscApid = -1;
    m_usbinApid = -1;
    m_typecApid = -1;
    m_pdphyApid = -1;
    m_rtcApid = -1;
    m_flashApid = -1;
    releaseSpmiWriteChnl(&m_chgrChnl);
    releaseSpmiWriteChnl(&m_usbinChnl);
    releaseSpmiWriteChnl(&m_miscChnl);
    releaseSpmiWriteChnl(&m_pdphyChnl);
    releaseSpmiWriteChnl(&m_flashChnl);
    OSSafeReleaseNULL(m_spmiObsMap);
    OSSafeReleaseNULL(m_spmiObsDesc);
    if (m_spmiLock)
        IOLockUnlock(m_spmiLock);
}

bool AppleSmartBattery::spmiLookupPpid(uint32_t ppid, int *out_apid, void **out_chnl) const
{
    int apid = -1;
    void *chnl = nullptr;
    switch (ppid) {
    case ENUMA_PPID_CHGR:
        apid = m_chgrApid;
        chnl = m_chgrChnl.va;
        break;
    case ENUMA_PPID_MISC:
        apid = m_miscApid;
        chnl = m_miscChnl.va;
        break;
    case ENUMA_PPID_USBIN:
        apid = m_usbinApid;
        chnl = m_usbinChnl.va;
        break;
    case ENUMA_PPID_TYPEC:
        apid = m_typecApid;
        break;
    case ENUMA_PPID_PDPHY:
        apid = m_pdphyApid;
        chnl = m_pdphyChnl.va;
        break;
    case ENUMA_PPID_RTC_RW:
        apid = m_rtcApid;
        break;
    case ENUMA_PPID_FLASH:
        apid = m_flashApid;
        chnl = m_flashChnl.va;
        break;
    default:
        return false;
    }
    if (out_apid)
        *out_apid = apid;
    if (out_chnl)
        *out_chnl = chnl;
    return true;
}

int AppleSmartBattery::spmiReadPpid(uint32_t ppid, uint8_t addr, uint8_t *val)
{
    if (!val)
        return -22;
    EnumaSpmiLock bus_lk;
    if (m_spmiLock)
        IOLockLock(m_spmiLock);
    int rc = -5;
    int apid = -1;
    if (!m_spmiObsMap) {
        rc = -1;
    } else if (!spmiLookupPpid(ppid, &apid, nullptr) || apid < 0) {
        rc = -2;
    } else {
        rc = spmiReadByteLocked(apid, addr, val) ? 0 : -5;
    }
    if (m_spmiLock)
        IOLockUnlock(m_spmiLock);
    return rc;
}

int AppleSmartBattery::spmiWritablePpid(uint32_t ppid)
{
    if (m_spmiLock)
        IOLockLock(m_spmiLock);
    int rc = -1;
    int apid = -1;
    void *chnl = nullptr;
    if (!m_spmiObsMap) {
        rc = -2;
    } else if (spmiLookupPpid(ppid, &apid, &chnl) && apid >= 0 && chnl) {
        rc = apid;
    }
    if (m_spmiLock)
        IOLockUnlock(m_spmiLock);
    return rc;
}

int AppleSmartBattery::spmiWritePpid(uint32_t ppid, uint8_t addr, uint8_t val)
{
    EnumaSpmiLock bus_lk;
    if (m_spmiLock)
        IOLockLock(m_spmiLock);
    int rc = -5;
    int apid = -1;
    void *chnl = nullptr;
    if (!m_spmiObsMap) {
        rc = -1;
    } else if (!spmiLookupPpid(ppid, &apid, &chnl) || apid < 0 || !chnl) {
        rc = -3;
    } else {
        rc = spmiWriteByteLocked(chnl, addr, val) ? 0 : -5;
    }
    if (m_spmiLock)
        IOLockUnlock(m_spmiLock);
    return rc;
}

bool AppleSmartBattery::spmiReadByteLocked(int apid, uint8_t reg, uint8_t *out)
{
    if (apid < 0 || !m_spmiObsMap || !out)
        return false;
    bool ok = false;
    void *obsrvr = reinterpret_cast<void *>(m_spmiObsMap->getVirtualAddress());
    uint32_t base = static_cast<uint32_t>(apid) * SPMI_OBSRVR_STRIDE;
    uint32_t cmd = (SPMI_OP_EXT_READL << 27) | (static_cast<uint32_t>(reg) << 4);
    bat_mmio_wr(obsrvr, base + 0x00u, cmd);
    IODelay(5);
    for (unsigned i = 0; i < 200u; ++i) {
        uint32_t st = bat_mmio_rd(obsrvr, base + 0x08u);
        if (st & 1u) {
            if ((st & 0x0Eu) == 0u) {
                *out = static_cast<uint8_t>(bat_mmio_rd(obsrvr, base + 0x18u) & 0xFFu);
                ok = true;
            }
            break;
        }
        IODelay(5);
    }
    return ok;
}

bool AppleSmartBattery::spmiWriteByteLocked(void *chnl, uint8_t reg, uint8_t val)
{
    if (!chnl)
        return false;
    bool ok = false;
    bat_mmio_wr(chnl, 0x10u, static_cast<uint32_t>(val));
    uint32_t cmd = (SPMI_OP_EXT_WRITEL << 27) | (static_cast<uint32_t>(reg) << 4);
    bat_mmio_wr(chnl, 0x00u, cmd);
    IODelay(5);
    for (unsigned i = 0; i < 200u; ++i) {
        uint32_t st = bat_mmio_rd(chnl, 0x08u);
        if (st & 1u) {
            ok = (st & 0x0Eu) == 0u;
            break;
        }
        IODelay(5);
    }
    return ok;
}

bool AppleSmartBattery::spmiReadByte(int apid, uint8_t reg, uint8_t *out)
{
    if (apid < 0 || !m_spmiObsMap || !out)
        return false;
    EnumaSpmiLock bus_lk;
    if (m_spmiLock)
        IOLockLock(m_spmiLock);
    const bool ok = spmiReadByteLocked(apid, reg, out);
    if (m_spmiLock)
        IOLockUnlock(m_spmiLock);
    return ok;
}

bool AppleSmartBattery::spmiWriteByte(void *chnl, uint8_t reg, uint8_t val)
{
    if (!chnl)
        return false;
    EnumaSpmiLock bus_lk;
    if (m_spmiLock)
        IOLockLock(m_spmiLock);
    const bool ok = spmiWriteByteLocked(chnl, reg, val);
    if (m_spmiLock)
        IOLockUnlock(m_spmiLock);
    return ok;
}

bool AppleSmartBattery::spmiRmwByte(int apid, void *chnl, uint8_t reg, uint8_t mask, uint8_t val)
{
    if (apid < 0 || !m_spmiObsMap || !chnl)
        return false;
    EnumaSpmiLock bus_lk;
    if (m_spmiLock)
        IOLockLock(m_spmiLock);
    uint8_t cur = 0u;
    bool ok = spmiReadByteLocked(apid, reg, &cur);
    if (ok) {
        uint8_t next = static_cast<uint8_t>((cur & ~mask) | (val & mask));
        if (next != cur)
            ok = spmiWriteByteLocked(chnl, reg, next);
    }
    if (m_spmiLock)
        IOLockUnlock(m_spmiLock);
    return ok;
}

bool AppleSmartBattery::readUsbinPresent(struct usbin_spmi_sample *out)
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

void AppleSmartBattery::updateFastCharging(bool ext, const struct usbin_spmi_sample &spmi,
                                      bool both_packs_ok, uint32_t soc_pct,
                                      int32_t max_temp_c, int32_t min_temp_c,
                                      int32_t max_temp_dc,
                                      uint32_t max_volt_mv, uint32_t volt_diff_mv,
                                      uint32_t *out_icl_ma, uint32_t *out_volt_mv,
                                      bool *out_spmi_ok)
{
    uint32_t adapter_icl_ma = 500u;
    uint32_t adapter_volt_mv = 5000u;

    // Process any raw hotplug unplug reset queued by the 250-500ms fastchg monitor thread
    // (executed here on the IOWorkLoop so m_usbinChnl SPMI writes are strictly single-threaded).
    if (__atomic_exchange_n(&m_needUnplugReset, 0u, __ATOMIC_ACQ_REL) != 0u) {
        if (m_usbinChnl.va) {
            (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_ICL_OVERRIDE,
                              PMIC_USBIN_ICL_OVERRIDE_BIT, 0u);
        }
        m_hvdcpConfigured = false;
        m_adapterAllowConfigured = false;
        m_hasAppliedFastchg = false;
        m_appliedApsdRes = 0u;
        m_lastTerminateKickMs = 0u;
        m_wdogEnabled = false;
    }

    if (!ext) {
        if (m_usbinChnl.va) {
            (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_ICL_OVERRIDE,
                              PMIC_USBIN_ICL_OVERRIDE_BIT, 0u);
        }
        if (m_fastchgLock) {
            IOLockLock(m_fastchgLock);
            m_fastchgSnap.valid = true;
            m_fastchgSnap.ext_connected = false;
            m_fastchgSnap.pc_usb_host = false;
            m_fastchgSnap.fastchg_enabled = (m_fastchgEnabled != 0u);
            m_fastchgSnap.pps_enabled = (m_ppsEnabled != 0u);
            m_fastchgSnap.latched_full = (m_latchedFull != 0u);
            m_fastchgSnap.buck_restore_requested = false;
            IOLockUnlock(m_fastchgLock);
        }
        m_ppsActive = false;
        m_hvdcpConfigured = false;
        m_adapterAllowConfigured = false;
        m_appliedApsdRes = 0u;
        m_wdogEnabled = false;
        m_hasAppliedFastchg = false;
        m_lastTerminateKickMs = 0u;
        if (out_icl_ma) *out_icl_ma = 0u;
        if (out_volt_mv) *out_volt_mv = 0u;
        if (out_spmi_ok) *out_spmi_ok = true;
        return;
    }

    // On cable replug, only trigger APSD_RERUN if hardware hasn't completed APSD and the port
    // is NOT a Type-C Rp 3.0A PD charger (avoids disturbing D+/D- and dropping charger protocol).
    const uint32_t usb_st_pre = (&enuma_usb_diag != nullptr)
        ? __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_RELAXED)
        : 0u;
    uint8_t pre_apsd_sts = 0u;
    const bool pre_apsd_done = (m_usbinApid >= 0) &&
                               spmiReadByte(m_usbinApid, PMIC_USBIN_APSD_STATUS, &pre_apsd_sts) &&
                               ((pre_apsd_sts & PMIC_APSD_DONE_BIT) != 0u);
    const bool pre_rp_3p0a = spmi.snk_ok && ((spmi.snk & PMIC_TYPEC_SNK_RP_3P0A_BIT) != 0u);
    const bool pre_pd_disc_pending = (m_ppsEnabled != 0u) &&
                                     (__atomic_load_n(&m_pdDiscoveryFinished, __ATOMIC_ACQUIRE) == 0u);
    if (__atomic_exchange_n(&m_needApsdRerun, 0u, __ATOMIC_ACQ_REL) != 0u) {
        m_hvdcpConfigured = false;
        m_adapterAllowConfigured = false;
        m_hasAppliedFastchg = false;
        m_appliedApsdRes = 0u;
        if (m_usbinChnl.va &&
            enuma_smb5_should_rerun_apsd(usb_st_pre,
                                         pre_apsd_done ? 1u : 0u,
                                         pre_rp_3p0a ? 1u : 0u,
                                         m_pdphyEnabled ? 1u : 0u,
                                         pre_pd_disc_pending ? 1u : 0u)) {
            (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_ICL_OVERRIDE,
                              PMIC_USBIN_ICL_OVERRIDE_BIT, 0u);
            (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_CMD_APSD, 0x01u, 0x01u);
            __atomic_fetch_add(&m_apsdRerunCnt, 1u, __ATOMIC_RELAXED);
        }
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
    // Strict PC USB host guard: USB CDC-ACM enumerated (state 4 or 5) OR BC1.2 SDP without Rp 3.0A.
    // Never enable PDPHY or draw > 500 mA on a PC USB host port.
    const uint32_t usb_st = (&enuma_usb_diag != nullptr)
        ? __atomic_load_n(&enuma_usb_diag[0], __ATOMIC_RELAXED)
        : 0u;
    const bool pc_usb_host = (enuma_is_pc_usb_host(usb_st, apsd_done ? 1u : 0u,
                                                   apsd_res, rp_3p0a ? 1u : 0u) != 0);

    uint32_t target_icl_ma = 500u;
    uint32_t target_fcc_ma = 1500u;
    // Per USB Type-C spec & Qualcomm smb5-lib.c, Type-C CC Rp (3.0A / 1.5A) takes precedence
    // over BC1.2 SDP for pure chargers/power banks (like Cuktech 10), unless connected to a PC USB host.
    // On a PC USB host, PDPHY/PPS remain strictly forbidden, while Buck ICL is decoupled:
    // CDP or Type-C Rp >= 1.5A (or explicit enuma-usb-pc-icl-ma boot-arg) allows up to 1500 mA.
    if (pc_usb_host) {
        enuma_compute_pc_usb_buck_limits(apsd_done ? 1u : 0u, apsd_res,
                                         rp_1p5a ? 1u : 0u, rp_3p0a ? 1u : 0u,
                                         m_hasPcIclOverride ? 1u : 0u, m_pcIclOverrideMa,
                                         &target_icl_ma, &target_fcc_ma);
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
        if (m_fastchgLock) {
            IOLockLock(m_fastchgLock);
            m_fastchgSnap.valid = true;
            m_fastchgSnap.ext_connected = true;
            m_fastchgSnap.pc_usb_host = pc_usb_host;
            m_fastchgSnap.fastchg_enabled = false;
            m_fastchgSnap.pps_enabled = false;
            m_fastchgSnap.latched_full = (m_latchedFull != 0u);
            IOLockUnlock(m_fastchgLock);
        }
        m_ppsActive = false;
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

    // #20: Decouple SMB5 USBIN_ADAPTER_ALLOW=5V_TO_9V (NEVER 12V) from HVDCP_AUTO!
    // Always configure 5V-9V allowance immediately on attach regardless of PD discovery state.
    const bool pd_contract_active = m_pdphyEnabled && m_pdPe.has_src_caps;
    const bool pd_discovery_pending = (m_ppsEnabled != 0u) && !pc_usb_host &&
                                      (__atomic_load_n(&m_pdDiscoveryFinished, __ATOMIC_ACQUIRE) == 0u);
    if (m_usbinChnl.va && !m_adapterAllowConfigured && enuma_smb5_should_config_adapter_allow(1u)) {
        (void)ensureSmb5Allow5vTo9v(pd_contract_active);
    }
    if (m_usbinChnl.va && !m_hvdcpConfigured &&
        enuma_smb5_should_enable_hvdcp(pc_usb_host ? 1u : 0u,
                                       m_pdphyEnabled ? 1u : 0u,
                                       pd_contract_active ? 1u : 0u,
                                       pd_discovery_pending ? 1u : 0u)) {
        const uint8_t hvdcp_val = static_cast<uint8_t>(
            PMIC_USBIN_HVDCP_EN_BIT | PMIC_USBIN_AUTO_SRC_DET_BIT | PMIC_USBIN_HVDCP_AUTO_BIT);
        if (spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_OPTIONS_1_CFG,
                        PMIC_USBIN_HVDCP_EN_BIT | PMIC_USBIN_AUTO_SRC_DET_BIT | PMIC_USBIN_HVDCP_AUTO_BIT,
                        hvdcp_val)) {
            m_hvdcpConfigured = true;
        }
    } else if (m_usbinChnl.va && (pd_contract_active || pc_usb_host)) {
        (void)spmiRmwByte(m_usbinApid, m_usbinChnl.va, PMIC_USBIN_OPTIONS_1_CFG,
                          PMIC_USBIN_HVDCP_EN_BIT | PMIC_USBIN_HVDCP_AUTO_BIT, 0x00u);
    }
    if (pd_contract_active && !pc_usb_host && m_pdPe.pps_cap.fixed_9v_obj_pos != 0u) {
        const uint8_t act_pos = static_cast<uint8_t>((m_pdPe.active_rdo >> USBPD_RDO_OBJ_POS_SHIFT) & USBPD_RDO_OBJ_POS_MASK);
        if (act_pos == m_pdPe.pps_cap.fixed_9v_obj_pos) {
            adapter_volt_mv = 9000u;
            target_icl_ma = enuma_pd_9v_safe_icl_ma(m_pdPe.pps_cap.fixed_9v_ma);
            target_fcc_ma = 3000u;
        }
    }

    // Mandatory Dual-Pack JEITA, Voltage & Full-Stop Safety Guards aligned to stock k81 DTS
    // (FV: <=15C 4450mV, 15..48C 4500mV, 48..58C 4100mV; stop >58C / <-10C; FCC: <=0C 810mA, <=5C 1680mA).
    uint32_t target_fv_mv = ENUMA_BUCK_FV_NORMAL_MV;
    uint8_t target_chg_en_u8 = 1u;

    if (m_fgFailStreak > 3u) {
        if (target_icl_ma > 500u) target_icl_ma = 500u;
        if (target_fcc_ma > 1500u) target_fcc_ma = 1500u;
    }

    const uint32_t soc_fcc_cap =
        (&enuma_thermal_state != nullptr && enuma_thermal_state.active != 0u)
            ? enuma_thermal_state.chg_max_fcc_ma : 0u;
    enuma_buck_apply_safety_guards(m_latchedFull, max_temp_c, min_temp_c,
                                   max_volt_mv, volt_diff_mv, soc_fcc_cap,
                                   &target_fcc_ma, &target_fv_mv, &target_chg_en_u8);
    bool target_chg_en = (target_chg_en_u8 != 0u);

    // Exchange lightweight snapshot with dedicated high-priority 250ms fastchg monitor thread.
    // ZERO PDPHY or BQ25970 I2C polling happens on this 3s WorkLoop!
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
    bool buck_restore_requested = false;

    if (m_fastchgLock) {
        IOLockLock(m_fastchgLock);
        m_fastchgSnap.valid = true;
        m_fastchgSnap.ext_connected = true;
        m_fastchgSnap.pc_usb_host = pc_usb_host;
        m_fastchgSnap.fastchg_enabled = true;
        m_fastchgSnap.pps_enabled = (m_ppsEnabled != 0u);
        m_fastchgSnap.both_packs_ok = both_packs_ok;
        m_fastchgSnap.latched_full = (m_latchedFull != 0u);
        m_fastchgSnap.fg_fail_streak = m_fgFailStreak;
        m_fastchgSnap.soc_pct = soc_pct;
        m_fastchgSnap.charge_limit_pct = m_chargeLimitPct;
        m_fastchgSnap.min_temp_c = min_temp_c;
        m_fastchgSnap.max_temp_c = max_temp_c;
        m_fastchgSnap.max_temp_dc = max_temp_dc;
        m_fastchgSnap.max_volt_mv = max_volt_mv;
        m_fastchgSnap.volt_diff_mv = volt_diff_mv;
        m_fastchgSnap.thermal_active = thermal_active;
        m_fastchgSnap.thermal_level = thermal_level;
        m_fastchgSnap.thermal_chg_max_fcc_ma = thermal_fcc_cap;

        m_ppsActive = m_fastchgSnap.pps_active;
        pps_pumps_switching = m_fastchgSnap.pps_pumps_switching;
        pps_report_vbus_mv = m_fastchgSnap.report_vbus_mv;
        pps_report_ibus_ma = m_fastchgSnap.report_ibus_ma;
        buck_restore_requested = m_fastchgSnap.buck_restore_requested;
        m_fastchgSnap.buck_restore_requested = false;
        IOLockUnlock(m_fastchgLock);
    }

    if (buck_restore_requested) {
        // Force immediate PM8150B SMB5 Buck register restoration on fault/taper/PC-USB transition.
        m_hasAppliedFastchg = false;
    }

    if (pps_pumps_switching && !pc_usb_host && m_latchedFull == 0u) {
        // Hold PM8150B SMB5 buck in safe low-current standby while 2:1 pumps carry bulk current.
        target_icl_ma = 500u;
        target_fcc_ma = 500u;
        target_chg_en = false;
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

    // Auto-kick PM8150B hardware TERMINATE latch (e.g. after boot/FV raise) by toggling
    // PMIC_CHGR_ENABLE_CMD 0->1 (max once per 60s) when cell voltage is still >40 mV below FV.
    if (target_chg_en && m_chgrChnl.va && m_chgrApid >= 0) {
        uint8_t chgr_sts = 0u;
        const bool chgr_ok = spmiReadByte(m_chgrApid, PMIC_CHGR_STATUS, &chgr_sts);
        const bool usbin_healthy = !spmi.usbin_ok ||
            ((spmi.usbin_rt & (PMIC_USBIN_UV_BIT | PMIC_USBIN_COLLAPSE_BIT)) == 0u);
        const uint64_t now_ms = pdphyGetTimeMsCb(this);
        if (enuma_buck_should_kick_terminate(1u, 1u, m_latchedFull,
                                             chgr_ok ? 1u : 0u, chgr_sts,
                                             usbin_healthy ? 1u : 0u,
                                             soc_pct, max_volt_mv, target_fv_mv,
                                             now_ms, m_lastTerminateKickMs)) {
            m_lastTerminateKickMs = now_ms ? now_ms : 1u;
            (void)spmiWriteByte(m_chgrChnl.va, PMIC_CHGR_ENABLE_CMD, 0x00u);
            IOSleep(20);
            if (spmiWriteByte(m_chgrChnl.va, PMIC_CHGR_ENABLE_CMD, 0x01u)) {
                m_appliedChgEn = true;
            }
            printf("enuma battery: terminate auto-kick soc=%u%% vmax=%u fv=%u chgr=0x%02x\n",
                   soc_pct, max_volt_mv, target_fv_mv, chgr_sts);
        }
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

    // Quantize PPS reported VBUS/IBUS to 500mV/500mA steps so 20mV closed-loop steps never
    // flap AdapterDetails and wake the display during screen-off charging.
    if (pps_pumps_switching && pps_report_vbus_mv > 0u) {
        adapter_icl_ma = ((pps_report_ibus_ma + 250u) / 500u) * 500u;
        if (adapter_icl_ma < 500u) adapter_icl_ma = 500u;
        adapter_volt_mv = ((pps_report_vbus_mv + 250u) / 500u) * 500u;
    } else {
        adapter_icl_ma = target_icl_ma;
    }
    {
        uint8_t icl_rb = 0u;
        uint8_t icl_ovrd_rb = 0u;
        uint8_t aicl_cfg_rb = 0u;
        uint8_t allow_rb = 0u;
        uint8_t cmd_il_rb = 0u;
        uint8_t opt1_rb = 0u;
        uint8_t icl_settled_rb = 0u;
        if (m_usbinApid >= 0) {
            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_ICL_CFG, &icl_rb);
            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_CMD_ICL_OVERRIDE, &icl_ovrd_rb);
            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_AICL_OPTIONS_CFG, &aicl_cfg_rb);
            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_ADAPTER_ALLOW, &allow_rb);
            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_CMD_IL, &cmd_il_rb);
            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_OPTIONS_1_CFG, &opt1_rb);
            (void)spmiReadByte(m_usbinApid, PMIC_USBIN_ICL_STATUS, &icl_settled_rb);
        }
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

        g_enuma_batt_full_diag.ext_connected = 1u;
        g_enuma_batt_full_diag.raw_usbin = __atomic_load_n(&m_rawUsbinPresent, __ATOMIC_RELAXED);
        g_enuma_batt_full_diag.pc_usb_host = pc_usb_host ? 1u : 0u;
        g_enuma_batt_full_diag.hotplug_unplug_cnt = __atomic_load_n(&m_hotplugUnplugCnt, __ATOMIC_RELAXED);
        g_enuma_batt_full_diag.hotplug_plug_cnt = __atomic_load_n(&m_hotplugPlugCnt, __ATOMIC_RELAXED);
        g_enuma_batt_full_diag.apsd_rerun_cnt = __atomic_load_n(&m_apsdRerunCnt, __ATOMIC_RELAXED);
        g_enuma_batt_full_diag.usbin_rt = spmi.usbin_rt;
        g_enuma_batt_full_diag.snk = spmi.snk;
        g_enuma_batt_full_diag.misc = spmi.misc;
        g_enuma_batt_full_diag.apsd_sts = apsd_sts;
        g_enuma_batt_full_diag.apsd_res = apsd_res;
        g_enuma_batt_full_diag.icl_tgt_ma = target_icl_ma;
        g_enuma_batt_full_diag.icl_rb_ma = static_cast<uint32_t>(icl_rb) * 50u;
        g_enuma_batt_full_diag.icl_ovrd_reg = icl_ovrd_rb;
        g_enuma_batt_full_diag.fcc_ma = target_fcc_ma;
        g_enuma_batt_full_diag.fv_mv = target_fv_mv;
        g_enuma_batt_full_diag.pump_master_ready = m_pumpMasterReady ? 1u : 0u;
        g_enuma_batt_full_diag.pump_slave_ready = m_pumpSlaveReady ? 1u : 0u;
        g_enuma_batt_full_diag.pdphy_enabled = m_pdphyEnabled ? 1u : 0u;
        g_enuma_batt_full_diag.pps_valid = m_pdPe.pps_cap.valid ? 1u : 0u;
        g_enuma_batt_full_diag.aicl_cfg = aicl_cfg_rb;
        g_enuma_batt_full_diag.pc_icl_override_ma = m_hasPcIclOverride ? m_pcIclOverrideMa : 0u;
        g_enuma_batt_full_diag.pd_apid = m_pdphyApid;
        g_enuma_batt_full_diag.pd_chnl_ok = m_pdphyChnl.va ? 1u : 0u;
        g_enuma_batt_full_diag.pd_disc_rc = m_pdLastDiscRc;
        g_enuma_batt_full_diag.pd_tx_cnt = m_pdPe.tx_count;
        g_enuma_batt_full_diag.pd_rx_cnt = m_pdPe.rx_count;
        g_enuma_batt_full_diag.pd_irq_sts = m_pdLastIrqSts;
        g_enuma_batt_full_diag.adapter_allow = allow_rb;
        g_enuma_batt_full_diag.usbin_cmd_il = cmd_il_rb;
        g_enuma_batt_full_diag.usbin_opt1 = opt1_rb;
        g_enuma_batt_full_diag.icl_settled_ma = static_cast<uint32_t>(icl_settled_rb) * 50u;
        g_enuma_batt_full_diag.pd_last_rdo_rc = m_pdLastRdoRc;
        g_enuma_batt_full_diag.pd_last_fail_stage = m_pdLastFailStage;
        g_enuma_batt_full_diag.pd_pe_state = static_cast<uint32_t>(m_pdPe.state);
        g_enuma_batt_full_diag.pd_rdo_fail_streak = m_pdRdoFailStreak;
        g_enuma_batt_full_diag.pd_9v_fail_streak = m_pd9vFailStreak;
        g_enuma_batt_full_diag.pd_active_rdo = m_pdPe.active_rdo ? m_pdPe.active_rdo : m_pdLastAttemptRdo;
        g_enuma_batt_full_diag.pd_tx_err_sts = m_pdTxErrSts;
        g_enuma_batt_full_diag.pd_en_ctrl_rb = m_pdEnCtrlRb;
        g_enuma_batt_full_diag.usbin_irq_cnt = __atomic_load_n(&g_fastchg_irq_cnt, __ATOMIC_RELAXED);
        g_enuma_batt_full_diag.pdphy_irq_cnt = __atomic_load_n(&g_pdphy_irq_cnt, __ATOMIC_RELAXED);
    }
    if (out_icl_ma) *out_icl_ma = adapter_icl_ma;
    if (out_volt_mv) *out_volt_mv = adapter_volt_mv;
    if (out_spmi_ok) {
        *out_spmi_ok = ((m_usbinApid < 0) || (apsd_sts_ok && apsd_res_ok)) &&
                       ((m_typecApid < 0) || spmi.snk_ok);
    }
}

void AppleSmartBattery::syncRtcFromPmic()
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

bool AppleSmartBattery::readPack(struct bq_pack_bus *pack, struct bq_pack_sample *out)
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
    uint16_t cyc = 0u;
    if (enuma_geni_i2c_reg_read16_le(&pack->i2c, BQ27Z561_I2C_ADDR, BQ27Z561_REG_CYCLE_COUNT, &cyc) == 0)
        out->cycle_count = cyc;
    else
        out->cycle_count = 0u;
    return true;
}

void AppleSmartBattery::pollBattery()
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
    const bool fast_unplug_pending = (__atomic_load_n(&m_needUnplugReset, __ATOMIC_ACQUIRE) != 0u);
    const bool cc_sink_attached = spmi.misc_ok &&
                                  ((spmi.misc & PMIC_TYPEC_CC_ATTACHED_BIT) != 0u) &&
                                  ((spmi.misc & PMIC_TYPEC_SNK_SRC_MODE_BIT) == 0u);
    if ((usb_in || cc_sink_attached) && !fast_unplug_pending) {
        if (!m_debouncedExt)
            m_plugSettlePolls = 3u;
        m_extDropStreak = 0u;
        m_debouncedExt = true;
    } else if (fast_unplug_pending) {
        m_extDropStreak = 0u;
        m_debouncedExt = false;
        m_chgDropStreak = 0u;
        m_debouncedChg = false;
        m_latchedFull = 0u;
        m_hasLastChgrSts = false;
        m_chgrFailStreak = 0u;
        m_plugSettlePolls = 0u;
    } else if (m_debouncedExt && spmi.usbin_ok && spmi.misc_ok) {
        const bool cc_attached = ((spmi.misc & PMIC_TYPEC_CC_ATTACHED_BIT) != 0u);
        if (!cc_attached || ++m_extDropStreak >= 2u) {
            m_extDropStreak = 0u;
            m_debouncedExt = false;
            m_latchedFull = 0u;
            m_hasLastChgrSts = false;
            m_chgrFailStreak = 0u;
            m_plugSettlePolls = 0u;
        }
    } else if (m_debouncedExt && (spmi.usbin_ok || spmi.misc_ok)) {
        if (++m_extDropStreak >= 2u) {
            m_extDropStreak = 0u;
            m_debouncedExt = false;
            m_latchedFull = 0u;
            m_hasLastChgrSts = false;
            m_chgrFailStreak = 0u;
            m_plugSettlePolls = 0u;
        }
    }
    bool ext = m_debouncedExt;
    const uint32_t min_volt_mv = (okM && okS)
        ? ((m.volt_mv < s.volt_mv) ? static_cast<uint32_t>(m.volt_mv) : static_cast<uint32_t>(s.volt_mv))
        : (okM ? static_cast<uint32_t>(m.volt_mv) : static_cast<uint32_t>(s.volt_mv));
    updateBclState(min_volt_mv, soc_pct, ext);
    bool full = ext && (enuma_chg_update_full_latch(soc_pct, m_chargeLimitPct, &m_latchedFull) != 0);
    uint32_t adapter_icl_ma = 500u;
    uint32_t adapter_volt_mv = 5000u;
    bool adapter_spmi_ok = true;
    const bool both_packs_ok = rawOkM && rawOkS && (m_fgFailStreak == 0u);
    updateFastCharging(ext, spmi, both_packs_ok, soc_pct, max_temp_c, min_temp_c,
                       max_temp_dc, max_volt_mv, volt_diff_mv,
                       &adapter_icl_ma, &adapter_volt_mv, &adapter_spmi_ok);
    uint8_t chgr_sts = 0u;
    bool chgr_ok = false;
    if (m_chgrApid >= 0) {
        for (unsigned retry = 0u; retry < 2u; ++retry) {
            chgr_ok = spmiReadByte(m_chgrApid, PMIC_CHGR_STATUS, &chgr_sts);
            if (chgr_ok) break;
            IODelay(20);
        }
    }
    if (chgr_ok) {
        m_lastChgrSts = chgr_sts;
        m_hasLastChgrSts = true;
        m_chgrFailStreak = 0u;
    } else if (ext && m_hasLastChgrSts && m_chgrFailStreak < 2u) {
        chgr_sts = m_lastChgrSts;
        chgr_ok = true;
        ++m_chgrFailStreak;
    }
    g_enuma_batt_full_diag.m_ok = rawOkM ? 1u : 0u;
    g_enuma_batt_full_diag.m_volt_mv = okM ? m.volt_mv : 0u;
    g_enuma_batt_full_diag.m_curr_ma = okM ? m.curr_ma : 0;
    g_enuma_batt_full_diag.m_soc_pct = okM ? m.rsoc_pct : 0u;
    g_enuma_batt_full_diag.m_temp_c = okM ? dk_to_celsius_floor(m.temp_dk) : 0;
    g_enuma_batt_full_diag.s_ok = rawOkS ? 1u : 0u;
    g_enuma_batt_full_diag.s_volt_mv = okS ? s.volt_mv : 0u;
    g_enuma_batt_full_diag.s_curr_ma = okS ? s.curr_ma : 0;
    g_enuma_batt_full_diag.s_soc_pct = okS ? s.rsoc_pct : 0u;
    g_enuma_batt_full_diag.s_temp_c = okS ? dk_to_celsius_floor(s.temp_dk) : 0;
    g_enuma_batt_full_diag.fg_fail_streak = m_fgFailStreak;
    g_enuma_batt_full_diag.chgr_sts = chgr_sts;
    // Step 1: read-only ADC telemetry & WDT pet for ready charge pumps when not actively switching.
    if (!m_ppsActive) {
        if (m_pumpMasterReady) {
            struct bq25970_adc ma = {};
            if (bq25970_read_adc(&m_pumpMaster, &ma) == BQ25970_OK) {
                g_enuma_batt_full_diag.pump_m_vbus_mv = ma.vbus_mv;
                g_enuma_batt_full_diag.pump_m_ibus_ma = ma.ibus_ma;
                g_enuma_batt_full_diag.pump_m_vbat_mv = ma.vbat_mv;
                g_enuma_batt_full_diag.pump_m_ibat_ma = ma.ibat_ma;
                g_enuma_batt_full_diag.pump_m_tdie_dc = ma.tdie_dc;
                g_enuma_batt_full_diag.pump_m_flt_stat = ma.flt_stat;
                g_enuma_batt_full_diag.pump_m_flt_flag = ma.flt_flag;
            }
            g_enuma_batt_full_diag.pump_master_en = m_pumpMaster.enabled;
            (void)bq25970_pet_watchdog(&m_pumpMaster);
        }
        if (m_pumpSlaveReady) {
            struct bq25970_adc sa = {};
            if (bq25970_read_adc(&m_pumpSlave, &sa) == BQ25970_OK) {
                g_enuma_batt_full_diag.pump_s_vbus_mv = sa.vbus_mv;
                g_enuma_batt_full_diag.pump_s_ibus_ma = sa.ibus_ma;
                g_enuma_batt_full_diag.pump_s_vbat_mv = sa.vbat_mv;
                g_enuma_batt_full_diag.pump_s_ibat_ma = sa.ibat_ma;
                g_enuma_batt_full_diag.pump_s_tdie_dc = sa.tdie_dc;
                g_enuma_batt_full_diag.pump_s_flt_stat = sa.flt_stat;
                g_enuma_batt_full_diag.pump_s_flt_flag = sa.flt_flag;
            }
            g_enuma_batt_full_diag.pump_slave_en = m_pumpSlave.enabled;
            (void)bq25970_pet_watchdog(&m_pumpSlave);
        }
    }
    if (!ext) {
        g_enuma_batt_full_diag.ext_connected = 0u;
        g_enuma_batt_full_diag.raw_usbin = __atomic_load_n(&m_rawUsbinPresent, __ATOMIC_RELAXED);
        g_enuma_batt_full_diag.pc_usb_host = 0u;
        g_enuma_batt_full_diag.usbin_rt = spmi.usbin_rt;
        g_enuma_batt_full_diag.snk = spmi.snk;
        g_enuma_batt_full_diag.misc = spmi.misc;
        g_enuma_batt_full_diag.icl_tgt_ma = 0u;
        g_enuma_batt_full_diag.fcc_ma = 0u;
        g_enuma_batt_full_diag.hotplug_unplug_cnt = __atomic_load_n(&m_hotplugUnplugCnt, __ATOMIC_RELAXED);
        g_enuma_batt_full_diag.hotplug_plug_cnt = __atomic_load_n(&m_hotplugPlugCnt, __ATOMIC_RELAXED);
        g_enuma_batt_full_diag.apsd_rerun_cnt = __atomic_load_n(&m_apsdRerunCnt, __ATOMIC_RELAXED);
    }
    const bool usbin_healthy = spmi.usbin_ok
        ? ((spmi.usbin_rt & PMIC_USBIN_OV_BIT) == 0u &&
           ((spmi.usbin_rt & PMIC_USBIN_UV_BIT) == 0u || cc_sink_attached))
        : true;
    uint8_t resolved_full = full ? 1u : 0u;
    uint8_t resolved_raw_chg = 0u;
    enuma_chg_resolve_status(ext ? 1u : 0u, full ? 1u : 0u,
                             chgr_ok ? 1u : 0u, chgr_sts,
                             usbin_healthy ? 1u : 0u, m_ppsActive ? 1u : 0u,
                             volt_mv, curr_ma, soc_pct,
                             &resolved_full, &resolved_raw_chg);
    full = (resolved_full != 0u);
    bool raw_charging = (resolved_raw_chg != 0u);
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

    const uint32_t pub_soc = (full && m_chargeLimitPct >= 100u) ? 100u : soc_pct;
    const uint32_t pub_rem_mah = (full && m_chargeLimitPct >= 100u) ? full_mah : rem_mah;
    const bool ext_changed = !m_hasPublishedState || (ext != m_pubExt);
    const bool chg_changed = !m_hasPublishedState || (charging != m_pubChg);
    const bool full_changed = !m_hasPublishedState || (full != m_pubFull);
    const bool soc_changed = !m_hasPublishedState || (pub_soc != m_pubSocPct);
    bool adapter_changed = false;

    setBatteryInstalled(true);
    setExternalConnected(ext);
    setExternalChargeCapable(ext);
    if (m_symRawExternalConnected)
        setPSProperty(m_symRawExternalConnected, ext ? kOSBooleanTrue : kOSBooleanFalse);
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
                if (OSString *desc = OSString::withCString("usb host")) {
                    adapter->setObject("Description", desc);
                    desc->release();
                }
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
    setCurrentCapacity(pub_soc);
    setMaxCapacity(100u);
    setVoltage(volt_mv);
    setAmperage(curr_ma);
    if (m_symAmperage) {
        if (OSNumber *amp64 = OSNumber::withNumber(static_cast<unsigned long long>(static_cast<int64_t>(curr_ma)), 64)) {
            setPSProperty(m_symAmperage, amp64);
            amp64->release();
        }
    }
    if (m_symInstantAmperage) {
        if (OSNumber *iamp64 = OSNumber::withNumber(static_cast<unsigned long long>(static_cast<int64_t>(curr_ma)), 64)) {
            setPSProperty(m_symInstantAmperage, iamp64);
            iamp64->release();
        }
    }
    setPSNumber32(m_symRawCurrentCap, pub_rem_mah);
    setPSNumber32(m_symRawMaxCap, full_mah);
    setPSNumber32(m_symNominalChargeCapacity, full_mah);
    setPSNumber32(m_symDesignCap, ENUMA_BAT_DESIGN_TOTAL_MAH);
    setPSNumberSigned32(m_symTemperature, temp_centi_c);
    // Wave 2B (#33): native AppleSmartBattery properties for PerfPowerServices & Battery curves.
    {
        static uint32_t s_boot_mv = 0u;
        if (s_boot_mv == 0u && volt_mv > 0u) s_boot_mv = volt_mv;
        const uint32_t cyc_max = (m.cycle_count > s.cycle_count) ? m.cycle_count : s.cycle_count;
        setCycleCount(cyc_max);
        setProperty("AppleRawBatteryVoltage", static_cast<unsigned long long>(volt_mv), 32);
        setProperty("BootVoltage", static_cast<unsigned long long>(s_boot_mv), 32);
        setProperty("VirtualTemperature", static_cast<unsigned long long>(static_cast<int64_t>(temp_centi_c)), 32);
        uint32_t max_cap_pct = (full_mah * 100u + 4300u) / 8600u;
        if (max_cap_pct < 1u) max_cap_pct = 1u;
        if (max_cap_pct > 100u) max_cap_pct = 100u;
        setProperty("MaximumCapacityPercent", static_cast<unsigned long long>(max_cap_pct), 32);
        setProperty("BestAdapterIndex", static_cast<unsigned long long>(static_cast<int64_t>(ext ? 0 : -1)), 32);
        if (curr_ma < -10) {
            const uint32_t tte = (pub_rem_mah * 60u) / static_cast<uint32_t>(-curr_ma);
            setProperty("AvgTimeToEmpty", static_cast<unsigned long long>(tte > 65535u ? 65535u : tte), 32);
            setProperty("AvgTimeToFull", static_cast<unsigned long long>(65535u), 32);
        } else if (curr_ma > 10 && full_mah > pub_rem_mah) {
            const uint32_t ttf = ((full_mah - pub_rem_mah) * 60u) / static_cast<uint32_t>(curr_ma);
            setProperty("AvgTimeToFull", static_cast<unsigned long long>(ttf > 65535u ? 65535u : ttf), 32);
            setProperty("AvgTimeToEmpty", static_cast<unsigned long long>(65535u), 32);
        } else {
            setProperty("AvgTimeToEmpty", static_cast<unsigned long long>(65535u), 32);
            setProperty("AvgTimeToFull", static_cast<unsigned long long>(65535u), 32);
        }
        static bool s_static_set = false;
        if (!s_static_set) {
            s_static_set = true;
            setProperty("Serial", "ENUMABQ27Z561");
        }
        if (OSDictionary *bdata = OSDictionary::withCapacity(4)) {
            if (OSNumber *n = OSNumber::withNumber(cyc_max, 32)) { bdata->setObject("CycleCount", n); n->release(); }
            if (OSNumber *n = OSNumber::withNumber(ENUMA_BAT_DESIGN_TOTAL_MAH, 32)) { bdata->setObject("DesignCapacity", n); n->release(); }
            if (OSNumber *n = OSNumber::withNumber(full_mah, 32)) { bdata->setObject("NominalChargeCapacity", n); n->release(); }
            if (OSNumber *n = OSNumber::withNumber(full_mah, 32)) { bdata->setObject("MaxCapacity", n); n->release(); }
            setProperty("BatteryData", bdata);
            bdata->release();
        }
    }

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
    const bool important_changed = ext_changed || chg_changed || full_changed || soc_changed || adapter_changed;
    bool should_update = true;
    if (screen_off && !important_changed) {
        should_update = false;
    } else {
        m_screenOffSkipTicks = 0u;
    }

    m_hasPublishedState = true;
    m_pubExt = ext;
    m_pubChg = charging;
    m_pubFull = full;
    m_pubSocPct = pub_soc;
    if (charging || full)
        m_plugSettlePolls = 0u;
    else if (ext && m_plugSettlePolls > 0u)
        --m_plugSettlePolls;

    if (should_update) {
        clock_sec_t ut_sec = 0; clock_usec_t ut_usec = 0;
        clock_get_calendar_microtime(&ut_sec, &ut_usec);
        setProperty("UpdateTime", static_cast<unsigned long long>(ut_sec), 64);
        updateStatus();
    }
    if (!m_hasExternal || m_lastExternal != ext) {
        m_hasExternal = true;
        m_lastExternal = ext;
        if (IOPMrootDomain *domain = IOService::getPMRootDomain())
            domain->receivePowerNotification(kIOPMSetACAdaptorConnected | (ext ? kIOPMSetValue : 0u));
    }
}

void AppleSmartBattery::timerFired(OSObject *owner, IOTimerEventSource *sender)
{
    AppleSmartBattery *self = OSDynamicCast(AppleSmartBattery, owner);
    if (!self) return;
    self->pollBattery();
    if (sender) {
        const bool screen_off = (&enuma_bl_diag != nullptr) &&
                                (__atomic_load_n(&enuma_bl_diag[3], __ATOMIC_RELAXED) == 0u) &&
                                (__atomic_load_n(&enuma_bl_diag[5], __ATOMIC_RELAXED) == 0u);
        uint32_t next_ms = (self->m_plugSettlePolls > 0u) ? 1000u : ENUMA_BAT_POLL_MS;
        if (screen_off && self->m_plugSettlePolls == 0u && !self->m_pubChg && self->m_pubSocPct > 20u) {
            next_ms = 60000u;
        }
        sender->setTimeoutMS(next_ms);
    }
}

extern "C" void enuma_torch_service_start(IOService *provider) __attribute__((weak_import));

bool AppleSmartBattery::start(IOService *provider)
{
    if (!IOPMPowerSource::start(provider))
        return false;

    m_fastchgEnabled = 1u;
    PE_parse_boot_argn("enuma-fastchg", &m_fastchgEnabled, sizeof(m_fastchgEnabled));
    m_ppsEnabled = 1u;
    PE_parse_boot_argn("enuma-pps", &m_ppsEnabled, sizeof(m_ppsEnabled));
    m_ppsPumpMode = 0u;
    PE_parse_boot_argn("enuma-pps-pump", &m_ppsPumpMode, sizeof(m_ppsPumpMode));
    if (m_ppsPumpMode > 2u)
        m_ppsPumpMode = 0u;
    g_enuma_batt_full_diag.pps_pump_mode = m_ppsPumpMode;
    m_chargeLimitPct = 100u;
    PE_parse_boot_argn("enuma-chg-limit", &m_chargeLimitPct, sizeof(m_chargeLimitPct));
    if (m_chargeLimitPct < 50u || m_chargeLimitPct > 100u)
        m_chargeLimitPct = 100u;
    uint32_t pc_icl_arg = 0u;
    if (PE_parse_boot_argn("enuma-usb-pc-icl-ma", &pc_icl_arg, sizeof(pc_icl_arg))) {
        m_hasPcIclOverride = true;
        m_pcIclOverrideMa = (pc_icl_arg > 1500u) ? 1500u : pc_icl_arg;
    }

    m_fastchgLock = IOLockAlloc();
    m_spmiLock = IOLockAlloc();
    initSymbols();
    bool mOk = initPackBus(&m_master, ENUMA_BAT_MASTER_I2C_PHYS,
                           ENUMA_BAT_MASTER_WRAP, ENUMA_BAT_MASTER_SE);
    bool sOk = initPackBus(&m_slave, ENUMA_BAT_SLAVE_I2C_PHYS,
                           ENUMA_BAT_SLAVE_WRAP, ENUMA_BAT_SLAVE_SE);
    bool uOk = initSpmiUsbin();
    (void)initChargePumps();
    if (uOk)
        syncRtcFromPmic();
    if (&enuma_torch_service_start)
        enuma_torch_service_start(this);

    pollBattery();

    m_workLoop = IOWorkLoop::workLoop();
    if (!m_workLoop) {
        printf("enuma battery: failed to create IOWorkLoop, polling disabled\n");
    } else {
        m_timer = IOTimerEventSource::timerEventSource(this, &AppleSmartBattery::timerFired);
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

    startFastchgThread();

    printf("enuma battery: AppleSmartBattery started master=%d slave=%d chgr=%d misc=%d usbin=%d typec=%d pdphy=%d fastchg=%u pps=%u limit=%u pump=%d/%d chnl=%d/%d/%d/%d\n",
           mOk ? 1 : 0, sOk ? 1 : 0, m_chgrApid, m_miscApid, m_usbinApid, m_typecApid, m_pdphyApid,
           m_fastchgEnabled, m_ppsEnabled, m_chargeLimitPct, m_pumpMasterReady ? 1 : 0, m_pumpSlaveReady ? 1 : 0,
           m_chgrChnl.va ? 1 : 0, m_usbinChnl.va ? 1 : 0, m_miscChnl.va ? 1 : 0, m_pdphyChnl.va ? 1 : 0);
    return true;
}

void AppleSmartBattery::stop(IOService *provider)
{
    __atomic_store_n(&g_bat, nullptr, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&g_spmiInFlight, __ATOMIC_SEQ_CST) != 0u)
        IOSleep(1);
    stopFastchgThread();
    if (m_timer) {
        m_timer->cancelTimeout();
        if (m_workLoop)
            m_workLoop->removeEventSource(m_timer);
        OSSafeReleaseNULL(m_timer);
    }
    OSSafeReleaseNULL(m_workLoop);
    if (m_fastchgLock) {
        IOLockFree(m_fastchgLock);
        m_fastchgLock = nullptr;
    }
    releasePackBus(&m_pumpBus);
    releasePackBus(&m_master);
    releasePackBus(&m_slave);
    releaseSpmiUsbin();
    if (m_spmiLock) {
        IOLockFree(m_spmiLock);
        m_spmiLock = nullptr;
    }
    releaseSymbols();
    IOPMPowerSource::stop(provider);
}

struct SpmiInFlightGuard {
    AppleSmartBattery *bat;
    SpmiInFlightGuard()
    {
        __atomic_fetch_add(&g_spmiInFlight, 1u, __ATOMIC_SEQ_CST);
        bat = __atomic_load_n(&g_bat, __ATOMIC_ACQUIRE);
    }
    ~SpmiInFlightGuard()
    {
        __atomic_fetch_sub(&g_spmiInFlight, 1u, __ATOMIC_RELEASE);
    }
};

extern "C" int enuma_spmi_read(uint32_t ppid, uint8_t addr, uint8_t *val)
{
    SpmiInFlightGuard guard;
    if (!guard.bat)
        return -1;
    return guard.bat->spmiReadPpid(ppid, addr, val);
}

extern "C" int enuma_spmi_write(uint32_t ppid, uint8_t addr, uint8_t val)
{
    SpmiInFlightGuard guard;
    if (!guard.bat)
        return -1;
    return guard.bat->spmiWritePpid(ppid, addr, val);
}

extern "C" int enuma_spmi_writable(uint32_t ppid)
{
    SpmiInFlightGuard guard;
    if (!guard.bat)
        return -2;
    return guard.bat->spmiWritablePpid(ppid);
}

extern "C" void enuma_battery_get_full_diag(struct enuma_batt_full_diag *out)
{
    if (!out)
        return;
    *out = g_enuma_batt_full_diag;
}

static void battery_start_worker(void *, wait_result_t)
{
    IOService *provider = IOService::getPMRootDomain();
    if (!provider) provider = IOService::getResourceService();
    if (!provider) {
        printf("enuma battery: no PMRootDomain/ResourceService\n");
        return;
    }
    AppleSmartBattery *bat = OSTypeAlloc(AppleSmartBattery);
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

extern "C" void enuma_battery_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(battery_start_worker, nullptr, &thread) == KERN_SUCCESS && thread)
        thread_deallocate(thread);
}
