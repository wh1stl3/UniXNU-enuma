# enuma #20 小米 67 W 私有快充观测报告（Step 1 `pump=1/1` + Step 2 `UVDM 0x2717` 与安全 PPS 状态机）

- **日期**：2027-01-02
- **目标设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`）
- **基线提交**：`2ffcfa1`（HyperOS `OS1.0.3.0` 调度与 Boost 对齐）
- **主线镜像**：`out/current/bootimg-0.bin` = `182,534,144 B`（`174.08 MiB <= 176.00 MiB`）

## 1. `pump=0/0` 根因与修复（Step 1）

### 根因
`bq25970-master@65` 与 `bq25970-slave@66` 挂载在 `i2c@0x00884000`（`QUPv3_2 SE1` / `qup15`），与相机 `pm8008@08/09` 共用同一条 I2C 总线。此前 `AppleSmartBattery::initChargePumps()` 存在三个问题导致 `pump=0/0`：
1. **缺少 TLMM 引脚复用**：`initChargePumps()` 在开机早期执行，比 `EnumaCameraDriver`（20 s 延迟）早 20 秒；而 `initPackBus()` 未将 `GPIO 44`（SDA）/`GPIO 45`（SCL）配置为 `func=1 (qup15)`。
2. **未设置 GENI I2C 总线频率**：`initChargePumps()` 调用 `enuma_geni_i2c_init()` 后未调用 `enuma_geni_i2c_set_bus_freq(..., GENI_I2C_FREQ_FAST_HZ)`（400 kHz）。
3. **缺少共享总线互斥锁**：`EnumaBattery.cpp` 与 `EnumaCameraDriver.cpp` 并发访问 `i2c@0x00884000` 无统一互斥锁。

### 修复方案
- 新增 `package/power/EnumaI2c884Lock.h`（RAII `weak_import` 模式，对齐 `AppsSmmuLock.h`），在 `EnumaBattery.cpp` 中以原子自旋锁保护一次性 `IOLockAlloc()` 实现 `enuma_i2c884_lock()` / `enuma_i2c884_unlock()`。
- 在 `EnumaBattery.cpp` 与 `EnumaCameraDriver.cpp` 的全部 `i2c@0x00884000` 初始化与读写路径统一加锁 `EnumaI2c884Lock`。
- 新增 `ensureQup15I2cPins()`：定位 `GPIO 44`/`45` 所属 TLMM tile，若 `func != 1` 则配置 `func=1 (qup15), pull=none, drv=2mA, oe=0`。
- `initChargePumps()` 在持锁下完成总线初始化与 `400 kHz` 频率配置，对 `0x65`/`0x66` 执行只读探测（含 1 次 5 ms 瞬态重试），严格保持 **`CHG_EN=0`**。
- 在 `pollBattery()` 非主动 PPS 切换期间周期读取只读 ADC 与喂狗（WDT=5 s），并扩展 `struct enuma_batt_full_diag`（`EnumaBattery.cpp` 与 `EnumaUsbCdc.cpp` 严格同构）及 `COM4 batt` 输出。

## 2. 真机实测数据（`fastboot boot`，全程静音未触发 `audio-tone`）

### 双电荷泵 `pump=1/1` 与只读 ADC
```text
BATT_HW ext=1 raw_usbin=1 pc_usb=1 usb_st=5 unplug=0 plug=0 apsd_rerun=0
BATT_FG m_ok=1 m_mv=4408 m_ma=-42 m_soc=100 m_t=30 | s_ok=0 s_mv=0 s_ma=0 s_soc=0 s_t=0 | fail=0
BATT_SMB5 usbin_rt=0x10 snk=0x08 misc=0x29 apsd_sts=0x11 apsd_res=0x01 chgr=0x47 icl=1500 rb=1500 ovrd=0x01 aicl=0x54 pc_ovr=1500 fcc=0 fv=4500 allow=0x08 il=0x00 opt1=0x18 settled=0 ov=0 uv=0 susp=0
BATT_PPS st=0 vbus=5000 ibus=3000 m_en=0 s_en=0 pps_valid=0 pm_ready=1 fault=0x0 pdphy=0 pump=1/1
BATT_PD apid=37 chnl=1 disc_rc=0 rdo_rc=0 fstg=0 st=0 rfail=0 f9v=0 rdo=0x00000000 tx=0 rx=0 irq=0x00 tx_err=0x00 en=0x00 irqs=0/0
BATT_PUMP_M part=0x0 bus_rc=0 rc=0 en=0 vbus=1277 ibus=2 vbat=3526 ibat=0 tdie=0 flt=0x00/0x00
BATT_PUMP_S part=0x0 rc=0 en=0 vbus=1266 ibus=2 vbat=6 ibat=0 tdie=0 flt=0x00/0x00
BATT_UVDM st=0 ver=0x00000000 ok=0 att=0 rc=0 pump_mode=0
```
- **芯片识别**：主泵（`0x65`）与从泵（`0x66`）均返回 `part=0x0`（**TI BQ25970**），`bus_rc=0`、`rc=0`、`en=0`、`flt=0x00/0x00`、`pm_ready=1`。
- **ADC 读数备注**：在 PC USB（仅 SMB5 Buck 供电、电荷泵 `CHG_EN=0`）状态下，两颗 BQ25970 均可正常周期刷新读数（主泵 `vbus: 1262 -> 1277 mV`, `vbat: 3511 -> 3526 mV`；从泵 `vbus: 1261 -> 1266 mV`, `vbat: 6..7 mV`；`tdie=0`）。在后续插入小米 67 W 充电头进入主动直充前，建议优先核对 `BQ25970` 实测 `VBUS`/`VBAT`/`TDIE` 寄存器缩放与 ADC 通道使能位。

### 全外设零回归
- **相机 `pm8008`（共享 `i2c@0x00884000`）**：
  - `CAM st=6 rc=0 pm8008=0x512c0000 front=0x885a rear=0x565043 camss=0x00040800 ldo=0x53 rdy=1`
  - `CAM_CAP st=7 ... crc=0 ... fsr=0x0`
  - `CAM_REAR_CAP st=7 ... crc=0 ... fsr=0x0`
- **PC USB**：`pc_usb=1`、`icl=1500 rb=1500`、`USB rec=0/0`、静置 `m_ma=-42 mA`（`<= 100 mA` 保电门槛）。
- **5G 基带**：`BB st=8 rc=0 ... rdy=1`、`BB_MSI att=1`、`sim=1/1/1`、`nas=1/12`。
- **共享中断**：`IRQ usb=1 aud=1 bt=1`。
- **温控与 GPU**：`T=62/49/30 th=0`、`GPU st=10 pub=1 lvl=1 err=0`。

## 3. Xiaomi `UVDM (VID=0x2717)` 认证与单/双泵安全策略（Step 2）

### 协议与密码学实现（`package/power/Pm8150bPdPhy.{h,c}`）
- 新增零动态分配、纯 C11 的 **FIPS 180-4 SHA-256**（`enuma_sha256`）与 **RFC 2104 HMAC-SHA256**（`enuma_hmac_sha256`）。
- 实现完整 Xiaomi `UVDM (VID=0x2717)` 认证状态机 `usbpd_pe_run_xiaomi_uvdm_auth()`：
  1. `GET_CHARGER_VERSION (0x01)`：获取适配器 ID/版本；
  2. `SESSION_SEED (0x04)`：经 `enuma_xiaomi_vdm_words()` 字节序转换发送 16 字节会话种子；
  3. `SEND_AUTHENTICATION (0x05)`：发送 16 字节随机挑战并恒定时间校验 `HMAC-SHA256(adapter_key, challenge || adapter_id_be32)` 前 16 字节；
  4. `REVERSE_AUTH (0x06)`：回传摘要后 16 字节完成双向确认。
- 最多 `XIAOMI_UVDM_MAX_RETRIES=3` 次退避重试；遇 `Hard Reset` 立即中止；超时/非小米充电器优雅回退至标准 PD 3.0 9 V / 标准 PPS（`MI_UVDM_FALLBACK_STD`）；敏感栈缓冲使用后清零。
- 兼容 67 W MiPPS APDO（`5–11 V / 6.1 A`）、标准 PPS APDO 与 PD 3.0 9 V Fixed PDO 共存。

### 安全分层与 `enuma-pps-pump` boot-arg
- **默认 `enuma-pps-pump=0`（安全默认）**：标准 PD 3.0 9 V Fixed Buck + 双泵只读 `pump=1/1` ADC/WDT（严格强制 `CHG_EN=0`）+ 墙充插入时执行 `UVDM 0x2717` 探测；未插 67 W 头时零副作用。
- **`enuma-pps-pump=1`**：仅启用主泵单泵 PPS 直充（`force_single_pump=1`, `slave_en=0`, `<= 33 W`）。
- **`enuma-pps-pump=2`**：允许双泵均流 PPS 直充（`force_single_pump=0`, `<= 67 W`）。
- 全部硬件保护（`BAT_OVP=4550 mV`, `BUS_OVP=12000 mV`, `BUS_OCP_MASTER=3800 mA`, `SLAVE=3500 mA`, `WDT=5 s`）与软件早停保护（`SW_BUS_OVP=11500 mV`, `SW_BUS_OCP=3700/3400 mA`, `TDIE OTP`, JEITA `>58°C` 切断, 任意 I2C/OVP/OCP/WDT/OTP/拔出立即按**从先主后**关断 `CHG_EN=0` 并退回 SMB5 Buck）均已闭环并通过 ASan+UBSan 单测。

## 4. 工程门禁结果
- `bash scripts/run_host_c_tests.sh`（ASan+UBSan）：**`PASS=39 FAIL=0`**
  - `test_fastchg`：**38/38 PASS**（新增 `test_sha256_and_hmac_rfc4231`、`test_xiaomi_uvdm_auth_lifecycle`、`test_pps_force_single_pump_cap`）
  - `test_geni_i2c`：**PASS**（新增 `test_i2c884_wrap2_se1_shared_bus` 多从机交错与 NACK 恢复测试）
- `python3 -m unittest discover -s tests`：**`Ran 53 tests — OK`**
- `bk check inputs --profile profiles/enuma/profile.json --deny-history`：**`542 unique files, 0 failures, 0 historical dependencies — PASS`**
- `porting-record.py check --device .`：**`14 structured areas checked — PASS`**
- `bootimg-0.bin`：**`182,534,144 B`（`174.08 MiB <= 176.00 MiB`）**

## 5. 下一步人工验收指引（插入小米原厂 67 W 充电头）
1. **第一阶段（默认 `enuma-pps-pump=0`，只读鉴权验真）**：
   - 插入小米原厂 67 W 充电头与 6A 数据线，通过 `COM4 batt` 确认：
     - `BATT_PD` 识别到 `pps_valid=1` 与 `11000 mV / 6100 mA` APDO；
     - `BATT_UVDM` 显示 `st=1 (MI_UVDM_VERIFIED)`、`ok=1`、`ver!=0`、`rc=0`；
     - `BATT_PUMP_M` / `BATT_PUMP_S` 的 `vbus`/`vbat`/`tdie` 随真实 VBUS 抬升而变化，且 `en=0`、`flt=0x00/0x00`。
2. **第二阶段（需核准 `BQ25970` ADC 缩放后再试）**：
   - 电量控制在 `40%–75%`、电池温度 `20–35°C`，先以 `enuma-pps-pump=1` 验证单泵切入与 Taper 退回 Buck；
   - 稳定无故障后再以 `enuma-pps-pump=2` 验证双泵均流、电流/温升与拔出瞬时 `CHG_EN=0`。
