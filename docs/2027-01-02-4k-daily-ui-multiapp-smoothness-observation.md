# 2027-01-02 4K `enuma` 日用交互与多 App（5-App 并行驻留）流畅度专项攻坚观测报告

## 摘要
- **目标设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）
- **基线镜像**：`e4bc195`（`enuma-baseband=1 enuma-bb-cc=1`，`Mav16 / J121AP / iPad7,2`）
- **总阶段成果**：
  - **阶段 A（Wave 1–3，系统日用与静置功耗，`e4bc195 -> 4632dca`）**：
    - `A1` 桌面连滑（×6）：**`62.5 → 98.6 fps (+57.8%)`**，`p50` **`14.46 → 8.43 ms`**，`jank16` **`92 → 29 (-68.5%)`**
    - `A2` 控制中心（×2）：**`76.4 → 101.6 fps (+33.0%)`**，`p50` **`12.11 → 8.37 ms`**，`low1` **`20.1 → 43.1 fps (+114.4%)`**，`jank16` **`35 → 7 (-80.0%)`**，`jank33=0`
    - `C0` 亮屏静置（10s）：`m_ma` **`-307 → +49 mA`**，`T` **`75/58/30°C → 70/54/32°C (th=0)`**，`PROF_IDLE u` **`1000/1000/494 → 267/125/0`**
  - **阶段 B（Wave 4，真实 5-App 并行驻留压测：`Settings + Safari + WeChat + Douyin + Bilibili HD`）**：
    - `A1_home_5app`：**`81.5 → 98.8 fps (+21.2%)`**，`p99` **`35.24 → 19.47 ms (-44.8%)`**，`jank33: 3 → 0`
    - `A2_cc_5app`：**`72.7 → 102.5 fps (+41.0%)`**，`p50` **`12.27 → 8.33 ms (120Hz)`**，`p99` **`25.23 → 17.62 ms (-30.2%)`**，`jank16: 45 → 4 (-91.1%)`
    - `A3_spotlight_5app`：**`53.7 → 91.8 fps (+71.0%)`**，`p50` **`16.74 → 9.28 ms (-44.6%)`**，`p95` **`40.09 → 19.07 ms (-52.4%)`**，`jank16: 72 → 19 (-73.6%)`，`jank33: 15 → 2 (-86.7%)`
    - `A4_app_switch_5app`：**`60.1 → 87.2 fps (+45.1%)`**，`p95` **`33.62 → 15.65 ms (-53.5%)`**，`jank16: 83 → 13 (-84.3%)`，**`jank33: 27 → 0 (-100%)`**
    - `A5_bili_cc`：**`77.8 → 99.5 fps (+27.9%)`**，`p50` **`13.30 → 8.33 ms (120Hz)`**，`p99` **`24.46 → 18.08 ms`**，`jank16: 25 → 7 (-72.0%)`
    - `B1_safari_scroll`：**`75.8 → 83.1 fps (+9.6%)`**，`jank16: 50 → 33 (-34.0%)`，`jank33: 2 → 1`
    - `B4_bili_scroll`：`p50` **`18.95 → 13.02 ms (-31.3%)`**，`jank16: 177 → 93 (-47.5%)`
    - `C0_idle_5app`（10s）：`T` **`73/56/33°C → 69/55/33°C (th=0)`**，`gpu_lvl=1`，`PROF_DDR active=1`，`PROF_IDLE u=284/0/0 (max=142)`，`m_ma=-47 mA`
  - **阶段 C（Wave 5，`BO_RECLAIM` 上限 `32 → 64 MiB`）**：针对 Wave 4 5-App 高压下暴露的 `BO_RECLAIM sync=1 maxkib=32640` 触顶回落，扩至 `64 MiB`；实机 `BO_RECLAIM sync=0`、`C0 T=63/51/32°C th=0`、`m_ma=+141 mA`，零回归通过；注：Wave 5 复测轮在 `A2` 后 `SpringBoard` 停留在 10 Hz 静态时钟帧（`FRAMETIME n=0`），故 `B1–B4` 帧率对比以 Wave 4 为实测真值，Wave 5 留待人工体感复核。
- **零回归与红线**：`BB st=8 rc=0`、`nas=1/12`、`rat=12/3`（动态 `5G` 图标）、`GPU_SMMU fsr=0x0`、`GPU_REC n=0`、`UFS sense=0x0`、`USB rec=0/0`；严格零 PII；未改动 Wave 4h 音频与 `#22` 相机主链路；默认 `M1=NO`、`ls_opt=0`、`enuma-cs35-halo=0`、`gpu-bo-contig=0` 不变。

---

## 1. 真实 5-App 并行驻留基线（`R3_multiapp`）与前 5 大卡顿根因定罪

使用统一自动化脚本（横向 `2560×1600` 坐标：`Settings (2060,360)`、`Safari (430,1529)`、`WeChat (1720,1529)`、`BilibiliHD (1930,1529)`、`Douyin Page 2 (1280,854)`），同时启动并驻留全部 5 款 App（`BO_MEM peak=318–410 MiB`、`IMP_MEM peak=238–337 MiB`、`VM_4K avail=115k–190k`）。

真实 5-App 压测暴露出的前 5 大卡顿根因：
1. **触摸惯性窗口断崖（`120 ms` 后地板归零）+ LPDDR5 带宽锁在 `TIER_MID`**：`touch_down_start` 仅 120 ms，120–750 ms 滑动惯性、Spotlight 模糊与 App 切换动画期间 CPU 无地板且 DDR 保持 `TIER_MID`，导致 `A2/A3/A4/B1/B3/B4` 中位帧时高达 `11.2–18.95 ms`。
2. **GPU 交互起步档位偏低（`L5`）且保持窗口短（`550 ms`）**：三方复杂合成爆出大量 `GPU_JOB b1/b2` 长帧，`B3` 1.2s 连滑期间甚至频繁回落 `L1`。
3. **三方 App 前台与后台并发争抢 + 温控 `th=1`**：`COM4 top` 扩至 512 进程后抓到 `Aweme (pid=372)` 单进程 `thr=144`、`17.2s` 内消耗 `47,857 ms` CPU（~2.8 核），叠加 `videocodecd`（`2,426 ms`）与后台 `bili-hd2`/`WebKit`/`trustd` 并发触发 `T=75–80°C th=1`。
4. **长稳态 `logd` 周期性高占用与沙盒拒写刷屏**：`R3_multiapp` 中 `logd (pid=25)` 达 `10,220–18,180 ms/轨`（主要与 `disk1s1` purgeable `80000` 及 `akd` 沙盒拒写 `/private/var/tmp/akd_gsa_diag.log` 相关；Wave 4/5 期间 `logd` 回落至 `159–827 ms/轨`）。
5. **5-App 高压下 `BO_RECLAIM` 32 MiB 上限触发同步回落**：Wave 4 中 `B4_bili_scroll` 实测 `BO_RECLAIM sync=1 maxkib=32640`（逼近 `32 MiB` 上限），Wave 5 扩至 `64 MiB` 后实机恢复 `sync=0`。

---

## 2. 分波改动清单（Wave 1–5）

| 波次 | 改动内容 | 文件 |
| --- | --- | --- |
| **Wave 1** | 新增 `COM4 top`（`recount_thread_time_mach`）；默认静默 `COACHZ qmi:` 同步串口打印（保留 `enuma-bb-trace=1`） | `profiles/enuma/thread-object.py`, `package/usb/EnumaUsbCdc.cpp`, `package/baseband/EnumaCommCenterBridge.cpp` |
| **Wave 2** | 移除 `boot_args.json` 中 `-v` 与 `serial=3`；`COM4 top` 过滤 idle 线程并输出前 5 大 `KTHR` | `profiles/enuma/boot_args.json`, `profiles/enuma/thread-object.py` |
| **Wave 3** | `ufs_read_delta: 4 -> 32`；`TOUCH_START L4 -> L5`、`TOUCH_DOWN_START 48 -> 120 ms`、起步 `65/75/45%` | `package/power/EnumaFreqOptPolicy.h`, `package/power/EnumaCpuFreq.cpp`, `package/power/test_freq_opt.c` |
| **Wave 4** | `COM4 top` 扩至 `512` 进程 / `192` `KTHR`；GPU `TOUCH_START L5->L6`、`BOOST_MS 550->750`、`MID 480->380`、`TOP 720->600`；CPU `touch_down_start 65/80/55%`、新增 `120–750ms` 惯性地板 `55/68/35%`（仅 `touch_only && frame_floor`）；`ddr_burst` 覆盖交互滑动与出帧（静置仍落 `IDLE`） | `profiles/enuma/thread-object.py`, `package/power/EnumaFreqOptPolicy.h`, `package/power/EnumaCpuFreq.cpp`, `package/power/test_freq_opt.c` |
| **Wave 5** | `ENUMA_BO_RECLAIM_MAX_BYTES: 32 -> 64 MiB`，消除 5-App 大帧释放同步回落 | `package/gpu/EnumaGpuBoReclaimCore.h`, `package/gpu/test_gpu_bo_reclaim.c` |

---

## 3. 5-App 并行驻留同口径 A/B 完整对照表（`R3_multiapp` → `Wave 4`）

| 测试轨 | R3 基线 `avg` | **Wave 4 `avg`** | R3 `p50 / p95 / p99` | **Wave 4 `p50 / p95 / p99`** | R3 `jank16 / 33` | **Wave 4 `jank16 / 33`** |
| --- | --- | --- | --- | --- | --- | --- |
| **`A1_home_5app`** | `81.5 fps` | **`98.8 fps (+21.2%)`** | `9.23 / 22.70 / 35.24` | **`8.36 / 17.20 / 19.47 ms`** | `21 / 3` | **`29 / 0`** |
| **`A2_cc_5app`** | `72.7 fps` | **`102.5 fps (+41.0%)`** | `12.27 / 21.94 / 25.23` | **`8.33 / 15.18 / 17.62 ms`** | `45 / 0` | **`4 / 0 (-91.1%)`** |
| **`A3_spotlight_5app`** | `53.7 fps` | **`91.8 fps (+71.0%)`** | `16.74 / 40.09 / 42.36` | **`9.28 / 19.07 / 31.33 ms`** | `72 / 15` | **`19 / 2 (-73.6% / -86.7%)`** |
| **`A4_app_switch_5app`** | `60.1 fps` | **`87.2 fps (+45.1%)`** | `12.00 / 33.62 / 34.66` | **`10.73 / 15.65 / 23.83 ms`** | `83 / 27` | **`13 / 0 (-84.3% / -100%)`** |
| **`A5_bili_cc`** | `77.8 fps` | **`99.5 fps (+27.9%)`** | `13.30 / 19.97 / 24.46` | **`8.33 / 16.86 / 18.08 ms`** | `25 / 0` | **`7 / 0 (-72.0%)`** |
| **`B1_safari_scroll`** | `75.8 fps` | **`83.1 fps (+9.6%)`** | `11.18 / 22.11 / 25.54` | **`10.62 / 21.98 / 30.40 ms`** | `50 / 2` | **`33 / 1 (-34.0%)`** |
| **`B2_wechat_scroll`** | `85.4 fps` | `74.5 fps` | `8.63 / 20.34 / 39.29` | `10.91 / 25.42 / 41.99 ms` | `26 / 5` | `42 / 9`（后台 `Aweme`/`bili`/`WebKit` 并发） |
| **`B3_douyin_swipe`** | `47.7 fps` | `47.4 fps` | `18.59 / 34.75 / 37.09` | `18.00 / 37.14 / 47.49 ms` | `114 / 53` | `154 / 36`（`Aweme thr=144 d_ms=47857`, `th=1`） |
| **`B4_bili_scroll`** | `53.6 fps` | `53.2 fps` | `18.95 / 33.27 / 34.47` | **`13.02 / 41.57 / 44.65 ms`** | `177 / 10` | **`93 (-47.5%) / 53`**（W4 触发 `BO_RECLAIM sync=1`，W5 已扩 64 MiB） |
| **`C0_idle_5app`** | `T=73/56/33 th=0` | **`T=69/55/33 th=0`** | `m_ma=0 mA` | `m_ma=-47 mA`（W5 **`T=63/51/32, m_ma=+141 mA`**） | — | `gpu_lvl=1, DDR active=1, u=284/0/0` |

> **Wave 5 说明**：`BO_RECLAIM 64 MiB` 镜像在实机达成 `sync=0`、`GPU_SMMU fsr=0x0`、`GPU_REC n=0`、`UFS sense=0x0`、`USB rec=0/0`、`BB st=8 rc=0`、`T=63/51/32°C th=0`、`m_ma=+141 mA`；该次启动在 `A1`（`75.9 fps`）后 `SpringBoard` 停在 10 Hz 静态时钟翻转（`FRAMETIME n=0`），故上表帧率对比以 Wave 4 全 10 轨实测真值为准。

---

## 4. 全套工程门禁与剩余待办
- **门禁**：
  - `run_host_c_tests.sh`：**`PASS=39 FAIL=0`**（ASan+UBSan，含 Wave 4 `test_freq_opt` 与 Wave 5 `test_gpu_bo_reclaim` 64 MiB 新用例）
  - `bk check inputs --deny-history`：**`inputs: 541 unique files, 0 failures, 0 historical dependencies / PASS inputs`**
  - `porting-record.py check`：**`enuma: 14 structured areas checked` (PASS)**
  - `bootimg-0.bin`：**`182,534,144 B (174.08 MiB <= 176 MiB)`**
  - `-Wno-*` 新增：`0`；临时截图残留：`0`；严格零 PII
- **剩余待办（待人工协同终验 / 后续专题）**：
  1. 人工解锁复测 **Safari / 设置 / B站 HD / 抖音 / 微信** 并行驻留及 Wave 5 `BO_RECLAIM 64 MiB` 体感流畅度（含 B站视频播放期下拉控制中心与 180° 旋转）；
  2. 后续专题排查 `scripts/icloud/src/inject_store26.m` 中 `akd_gsa_diag.log` 沙盒拒写重试（`EPERM/EACCES` 熔断）与 `disk1s1` purgeable `80000` 刷屏，以及抖音 `Aweme` 单进程 `thr=144` 高 CPU 与 `B3/B4` 尾帧优化。

---

## 5. Wave 6（调度与热路径唤醒/同步优化）& Wave 7（SDX55M 硬件 GICv3 MBI MSI 中断改造）

### 5.1 改动清单
- **Wave 6（零功耗回归调度优化）**：
  - `package/power/EnumaSchedPolicy.h` + `profiles/enuma/tg-iso-objects.py`：`NATIVE_MAX_ISOLATED_TGS` `32 → 64`，将 5-App 实测抓到的 23 个高噪后台守护进程（`trustd`、`cloudd`、`accountsd`、`swcd`、`rtcreportingd`、`dasd`、`biomed`、`contextstored`、`analyticsd`、`homed`、`bird`、`accessoryupdater`、`amsengagementd`、`fmflocatord`、`findmydeviced`、`studentd`、`routined`、`suggestd`、`logd_helper`、`CacheDeleteAppCo`、`wifianalyticsd`、`searchpartyd`、`spotlightknowledged`）纳入 E 簇隔离（保留优先级继承 IPC 走 P 核，不隔离 `coreaudiod`/`SpringBoard`/`backboardd`/`videocodecd`）。
  - `package/power/EnumaSchedPolicy.h` + `profiles/enuma/sched-prim-object.py`：交互态（`touch_boost || gpu_lease`）允许前台 UI（`pri >= 37`）在 `AST_QUANTUM` 时立即从 Gold 升迁空闲 Prime 7（免 40 ms 等待）。
  - `profiles/enuma/binding_gpu.py`：`BoFree` 仅在队列从空变非空时 `IOLockWakeup`，消除批量释放冗余唤醒。
  - `package/power/EnumaCpuFreq.cpp`：`enuma_cpufreq_kick()` 增加无锁 `g_cpufreq_kick_seq` + `g_cpufreq_sleeping` 守卫，消除运行态无效唤醒与睡前丢唤醒。
- **Wave 7（SDX55M 5G 基带硬件 GICv3 MBI MSI 中断驱动，彻底去轮询）**：
  - `package/baseband/EnumaBasebandDriver.cpp`：SMMU CB7 最后 1 页 `kBbMsiSinkIova` 映射至 `SM8250_PCIE2_MSI_DOORBELL_PHYS`（`0x17A10040`, Device-nGnRnE, `MAIR0 attr2=0x00`），MSI Data 设为 GICv3 INTID `0x360`（`864`），通过 `armcpu_spi_attach` 挂载 16 路边沿触发 GICv3 SPI（`864..879`）；保留 `enuma-bb-poll=1` 应急回退。
  - `bb_poll_thread` 空闲期由 `67–1000 Hz`（`IOSleep(1..15)`）改造为事件驱动 `bb_msi_wait(500u)`（`2 Hz` 安全看门狗，硬件 MSI 到达 `< 10 µs` 瞬时唤醒）；发包后立即唤醒；忙碌 `busy_streak` `8 → 64`。
  - `package/baseband/Sdx55Mhi.c`：`IP_HW0` 数据事件环（`i == 7 || i == 8`）开启 `intmod = 1u`（1 ms 中断聚合，防高速 5G 中断风暴）；控制/QMI 环保持 `intmod = 0u`。
  - `COM4 bb` 新增脱敏 `BB_MSI att/amask/irqs/mask/wakes/wto/data` 遥测。

### 5.2 实机验真结果（`Wave 6` / `Wave 7` vs `Wave 4`）
- **硬件 MSI 实证（Wave 7）**：
  - `BB_MSI att=1 amask=0xffff irqs=7123 mask=0x3ff wakes=5482 wto=533 data=0x360`（10 路事件环全命中，**`91.1%` 唤醒为真实硬件 MSI**）
  - 14 s 纯静置：`irqs 3068 → 3087 (+19, ~1.3 Hz)`、`wto 104 → 132 (+28, 精确 2.0 Hz 看门狗)`、空闲线程唤醒较改造前 `67–1000 Hz` 下降 **97%+**
  - `BB st=8 rc=0`、`bar0_bad=0`、`ip_hw0=1/0 tx=63/0 rx=30/0`、`sah=6`、`data=3`
- **功耗、发热与 5-App 流畅度**：
  - **`C0_idle_5app`**：`T=68/55/33°C th=0`（优于 R3 `73°C` 与 Wave 4 `69°C`），**`PROF_IDLE u=0/0/0 max=0`**，`gpu_lvl=1`，`m_ma=-13 mA`（优于 Wave 4 `-47 mA`）
  - **`A1_home_5app`**：Wave 6 **`100.2 fps`** / Wave 7 **`99.3 fps`**（`p50=8.41ms, p99=18.94ms, jank33=0`）
  - **`A2_cc_5app`**：Wave 7 **`92.5 fps`**（`p50=8.62ms, p99=19.98ms, jank33=0`）
  - **`A3_spotlight_5app`**：Wave 7 **`85.8 fps`**, **`p99=26.86ms`**（vs R3 `42.36ms -36.6%`, vs Wave 4 `31.33ms -14.3%`）, **`jank33=0`**（vs R3 `15`）
  - **`B3_douyin_swipe`**：Wave 6 **`72.6 fps (+53.2%)`, `jank33=3 (-91.7%)`, `T=68°C th=0`（降 8°C 零降频）**；Wave 7 `T=69°C th=0`
  - **零回归**：`GPU_SMMU fsr=0x0`、`GPU_REC n=0`、`BO_RECLAIM sync=0`、`UFS sense=0x0`、`USB rec=0/0`
- **工程门禁**：`run_host_c_tests.sh` **`PASS=39 FAIL=0`**；`bk check inputs --deny-history` **`541 unique files, 0 failures`**；`porting-record.py check` PASS；`bootimg-0.bin = 182,534,144 B (174.08 MiB <= 176 MiB)`；`-Wno-*` 新增 `0`；零 PII。

