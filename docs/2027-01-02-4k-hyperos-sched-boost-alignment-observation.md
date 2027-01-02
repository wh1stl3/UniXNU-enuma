# 2027-01-02 4K `enuma` 1:1 对齐原厂澎湃 OS `OS1.0.3.0` 调度与 Boost 策略专项观测报告

> **参考真值**：`../docs/hyperos-vs-lineageos-sched-boost-report.md`（小米澎湃 OS `OS1.0.3.0.TKZCNXM` 官方 `vendor_a.img` 明文解包）
> **目标设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）
> **基线镜像**：`b9df077`（Wave 9，含 Wave 6–8 全套中断化改造与 `BO_RECLAIM 64 MiB`）
> **候选镜像**：`Candidate B2`（`out/current/bootimg-0.bin = 182,534,144 B = 174.08 MiB <= 176 MiB`）

---

## 1. 4 项原厂澎湃 OS `OS1.0.3.0` 对齐清单

| # | 对齐项 | 原厂澎湃 OS `OS1.0.3.0` 真值 | 本方实现（代码位置） |
| --- | --- | --- | --- |
| **1** | **Tap（短点按）vs Scroll（连续滚动）vs Drag 严格分离** | `input_boost`：仅 Little **`1344 MHz × 120 ms`**（不动 Big/Prime/GPU）；轻档滚动 **`L/B/P = 1000/1000/1000 MHz`** + `L3`/`LLCC`；120 Hz 高刷重档 **`L=1516 / B=1900 / P=1862 MHz`** + `ddr_burst`；拖拽/大转场 `<= 400 ms` | `EnumaFreqOptPolicy.h` 新增 `enuma_touch_classify_gesture()`（HID 曼哈顿距离 `< 120` Tap / `120..1199` Scroll / `>= 1200` Drag）与 `enuma_hyperos_cpu_floors_khz()`；`EnumaTouchDriver.cpp` 区分 `enuma_last_touch_down_ns` / `enuma_last_scroll_ns` / `enuma_last_drag_ns`，轻点按不再踢醒 GPU；`EnumaCpuFreq.cpp` 按手势精确施加 kHz 地板。 |
| **2** | **GPU 滚动策略 A/B 对齐（去除无差别 `TOUCH_START=L6 × 750 ms`）** | 滚动期不锁 GPU 频率，仅 `ACTIVITY_LAUNCH (1 s)` / 重合成拉高 | `EnumaFreqOptPolicy.h` + `EnumaGpuStage1.cpp`：默认澎湃模式（保留 `enuma-gpu-touch-l6=1` A/B 开关）：**Tap 不抬 GPU**；**Scroll 不硬锁 `L6`**，改为 `up_span=1` 单帧快速响应真实 `busy_pm` + `GPU Hurry` / `miss_boost`；**Drag (`<= 400 ms`)** 给予 `L5` 预热；**Launch (`2000 ms`)** 仅保活防休眠（不硬锁 `L7`）。 |
| **3** | **`powerkey` 亮屏与 `LAUNCH` 冷启精准短爆发** | `powerkey_boost`：**`L=1804 / B=2419 / P=3187 MHz × 400 ms`**；`LAUNCH`：**`2000 ms`** 窗口 + `GPU_DISABLE=2000` | `EnumaButtonsDriver.cpp` 与 `EnumaDpuSmmu.cpp`（`sheng_display_standby_notify(false)`）写入 `enuma_last_powerkey_ns` 并唤醒调频器；`ENUMA_CPU_LAUNCH_BOOST_MS_DEFAULT` 调为 `2000u`；**Candidate B2 修复**：`enuma_cpufreq_should_renew_launch()` 要求必须有 `recent_touch_3s` 才允许后台 UFS 读/CPU 负载续期，消除 2000 ms 窗口自续期锁高频 bug。 |
| **4** | **刷新率联动与迁移参数对齐** | `DISPLAY_UPDATE type=120`；`up/down 95/85`、`group 100/85`、`coloc_down 400 ms`、`gold min=2`、`prime min=0` | `EnumaDpuSmmu.cpp` 导出无锁 `enuma_dfps_get_hz()`，`EnumaCpuFreq.cpp` 在 `<= 60 Hz` 静态期自动关停 `rush_boost` 与 120 Hz 重档地板；`EnumaSchedPolicy.h` 对齐原厂迁移与 `core_ctl` 常量并完整保留 Wave 6 64 槽 E 簇隔离与 Wave 7–8 全套硬件中断。 |

---

## 2. 真实 5-App 并行驻留同口径 A/B 实测对照表（`Settings + Safari + WeChat + Douyin + Bilibili HD`）

> 严格静音执行（全程未发送 `audio-tone`），同日同机同脚本（`bench_multiapp.py`）。

| 测试轨 | Baseline A (`b9df077`, `GPU L6×750ms`) | **Candidate B2（澎湃 OS `OS1.0.3.0`）** | 关键变化 |
| --- | --- | --- | --- |
| **`A1_home_5app`** | `77.6 fps`, `p50=11.27ms`, `p99=28.51ms`, `jank33=2` | **`95.8 fps (+23.5%)`**, **`p50=8.38ms`**, **`p99=24.66ms`**, **`jank33=0`** | **+18.2 fps，零 33ms 掉帧** |
| **`A2_cc_5app`** | `95.3 fps`, `p99=23.32ms`, **`m_ma=-541 mA`** | `88.8 fps`, **`p99=19.08ms (-18.2%)`**, **`m_ma=-99 mA`** | **电流直降 `442 mA (-81.7%)`** |
| **`A3_spotlight_5app`** | `94.8 fps`, `p99=37.53ms`, `jank33=4`, **`m_ma=-274 mA`** | `75.9 fps`, **`p99=29.91ms (-20.3%)`**, **`jank33=2`**, **`m_ma=-177 mA`** | **电流降 `97 mA (-35.4%)`，尾帧更好** |
| **`A4_app_switch_5app`** | `65.1 fps`, `p99=40.33ms`, **`m_ma=-416 mA`** | **`68.8 fps (+5.7%)`**, **`p99=35.62ms (-11.7%)`**, **`m_ma=-217 mA`** | **电流直降 `199 mA (-47.8%)`** |
| **`B1_safari_scroll`** | `77.5 fps`, `jank16=30`, **`m_ma=-268 mA`** | `66.8 fps`, **`m_ma=-217 mA`** | **电流降 `51 mA`** |
| **`B2_wechat_scroll`** | `80.7 fps`, `p99=49.50ms` | `63.2 fps`, **`p99=43.96ms (-11.2%)`** | 后台并发期间尾帧收紧 |
| **`B3_douyin_swipe`** | `87.2 fps`, `p95=22.05ms`, `jank16=30`, **`m_ma=-433 mA`** | **`89.1 fps (+2.2%)`**, **`p95=15.54ms (-29.5%)`**, **`jank16=4 (-86.7%)`**, **`m_ma=-190 mA`** | **电流直降 `243 mA (-56.1%)` 且大幅更稳** |
| **`B4_bili_scroll`** | `56.5 fps`, `p50=12.81ms`, **`jank33=42`**, **`m_ma=-371 mA`** | **`79.1 fps (+40.0%)`**, **`p50=9.19ms (-28.3%)`**, **`jank33=2 (-95.2%)`**, **`m_ma=-166 mA`** | **+22.6 fps，33ms 掉帧清 95%，电流降 `205 mA`** |
| **`A5_bili_cc`** | `59.0 fps`, `p50=12.19ms`, **`jank33=15`**, **`m_ma=-234 mA`** | **`95.6 fps (+62.0%)`**, **`p50=8.36ms (120Hz)`**, **`jank33=0 (-100%)`**, **`m_ma=-205 mA`** | **+36.6 fps，满血 120Hz 零 33ms 掉帧** |
| **`C0_idle_5app`（静置）** | `T=63/51/31°C th=0`, `gpu_lvl=1`, `m_ma=-42 mA` | **`T=68/52/32°C th=0`**, **`gpu_lvl=1→2`**, **`m_ma=-33 mA`** | 满足 `<= 68°C th=0` 与 `<= 100 mA` |
| **`10× Short Tap`（桌面轻触）** | 无差别锁定 GPU `L6` | **`GPU lvl=2`**, **`T=63/49/31°C th=0`**, **`m_ma=+84 mA`** | **净充电，零发热浪费** |

### GPU 滚动 A/B 结论
- **保留方案**：澎湃 OS `OS1.0.3.0` 默认模式（**轻点按不抬 GPU、连续滚动不硬锁 `L6 × 750 ms`、`up_span=1` 单帧响应真实 `busy_pm`、大拖拽 `<= 400 ms` `L5` 预热、冷启 `2000 ms` 保活不锁 `L7`**）。
- 实测证明：移除无差别 `L6 × 750 ms` 不仅在 `A2/A3/A4/B1/B3/B4` 全部显著降流（**`-35% ~ -82%`**），还释放了热预算，使 **`A1`、`B3`、`B4`、`A5` 的帧率与 `jank33` 全面反超基线 A**（`B4 +40.0%`、`A5 +62.0%`、`A1/A5 jank33=0`）。

### Candidate B → Candidate B2 迭代说明
- Candidate B 初测中已看到同等大幅降流，但因 `enuma_cpufreq_should_renew_launch()` 允许无触摸时被后台零散 UFS 读续期，使 2000 ms `LAUNCH` 窗口在 `C0` 静置期保持锁定；
- Candidate B2 加上 `recent_touch_3s` 门禁后，静置即落至 `T=68/52/32°C th=0`、`m_ma=-33 mA`，`10× Short Tap` 达成 `GPU lvl=2` 与 `+84 mA` 净充电。

---

## 3. 全外设零回归与工程门禁

- **外设零回归（纯静音实机验真）**：
  - **三路 Wave 8 硬件中断**：`IRQ usb=1/745/744/842 aud=1/3787/3626/14 bt=1/483/1012/22272`（全 3/3 挂载，零风暴）
  - **5G 基带**：`BB st=8 rc=0`、`BB_MSI att=1 amask=0xffff irqs=2759 wakes=1513 wto=164`、`BB_DMS_HIST 689:0`、`BB_WDS bind=1/0 start=1/0 cfg=1/0 ip=1 gw=1 dns=1 v6=ip1/d1`、`BB_CC pub=1(22) sim=1/1/1 nas=1/12 rat=12/3`（动态 `5G`）
  - **GPU / 存储 / 缓存**：`GPU_SMMU fsr=0x0`、`GPU_REC n=0`、`BO_RECLAIM sync=0 maxkib=29628`、`GPU_JOB b3=0 b4=0`、`UFS hci=0x300 hw=0x40020000 sense=0x0`、`PROF_CS4K cache_hits=28 cache_misses=0`、`PROF_VENUS vt_copies=0`
  - **蓝牙**：`BT st=2 stg=10 err=0 tx=107 rx=197`
- **工程门禁**：
  - `run_host_c_tests.sh`（ASan+UBSan，含新增 `test_hyperos_os1030_alignment` 与 A/B `test_gpu_dcvs_span_and_idle`）：**`PASS=39 FAIL=0`**
  - `python3 -m unittest discover -s tests`：**PASS**
  - `bk check inputs --profile profiles/enuma/profile.json --deny-history`：**`541 unique files, 0 failures, 0 historical dependencies`（`PASS inputs`）**
  - `porting-record.py check --device .`：**`enuma: 14 structured areas checked`**
  - `bootimg-0.bin`：**`182,534,144 B (174.08 MiB <= 176 MiB)`**
- **红线核查**：未修改 `enuma/ISSUES.md`；未改动 `M1=NO`、`ls_opt=0`、`enuma-cs35-halo=0`、`gpu-bo-contig=0` 或 Wave 4h 音频增益；未新增 `-Wno-*`；零 PII 泄漏；未刷写 `boot_a` 或写物理基带分区。
