# 2027-01-02 4K `enuma` 日用交互与系统流畅度专项攻坚观测报告

## 摘要
- **目标设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）
- **基线镜像**：`e4bc195`（`enuma-baseband=1 enuma-bb-cc=1`，`Mav16 / J121AP / iPad7,2`）
- **核心收益（R0 基线 → Wave 3 实机同口径 A/B）**：
  - **`A1` 桌面连滑（×6）**：`avg` **`62.5 → 98.6 fps (+57.8%)`**，`p50` **`14.46 → 8.43 ms (-41.7%，达 120 Hz)`**，`p95` **`28.87 → 17.28 ms (-40.1%)`**，`p99` **`37.95 → 30.01 ms (-20.9%)`**（Wave 2 最优 `19.37 ms`），`jank16` **`92 → 29 (-68.5%)`**，`jank33` **`5 → 2 (-60.0%)`**；
  - **`A2` 控制中心（×2）**：`avg` **`76.4 → 101.6 fps (+33.0%)`**，`p50` **`12.11 → 8.37 ms (-30.9%，达 120 Hz)`**，`p95` **`25.93 → 15.08 ms (-41.8%)`**，`p99` **`31.33 → 22.10 ms (-29.5%)`**，`low1` **`20.1 → 43.1 fps (+114.4%)`**，`jank16` **`35 → 7 (-80.0%)`**，**`jank33: 1 → 0`**；
  - **GPU 长帧率**：`GPU_JOB long` **`152/1914 (7.94%) → 39/1397 (2.79%, -65%)`**；
  - **静置功耗与温控（`C0` 10s）**：`m_ma` **`-307 → +49 mA`（`+356 mA` 净改善，PC USB 下转正充）**，`T` **`75/58/30°C → 70/54/32°C (th=0)`**，`PROF_IDLE u` **`1000/1000/494 → 267/125/0 (max=142)`**；
  - **全外设零回归**：`BB st=8 rc=0`、`nas=1/12`、`rat=12/3`（`5G` 状态栏正常）、`GPU_SMMU fsr=0x0`、`GPU_REC n=0`、`BO_RECLAIM sync=0`、`UFS sense=0x0`、`USB rec=0/0`。
- **隐私与红线**：严格零 PII（无 IMEI/ICCID/IMSI/手机号/IP/DNS/MAC/SSID/BSSID/坐标），无物理基带分区写入，未改动 Wave 4h 音频与 `#22` 相机主链路，默认 `M1=NO`、`ls_opt=0`、`enuma-cs35-halo=0`、`gpu-bo-contig=0` 保持不变。

---

## 1. 阶段 1：实机全栈剖析与前 5 大卡顿根因定罪

在 `e4bc195` 基线上抓取 `FRAMETIME`、`klog`、`status`、`gpu`、`prof`、`batt`、`vm` 与新增 `COM4 top`（含 `KTHR` 非空闲内核线程）：
1. **同步串口风暴（最高优先）**：`EnumaCommCenterBridge.cpp` 默认 `BB_TRACE_BUDGET=6000u` 且 `UIM/VINYL/WDS` 全量同步打印 `COACHZ qmi:`，叠加 `boot_args.json` 含 `-v` 与 `serial=3`（115200 波特物理 UART 轮询每行 90 字符阻塞 `~8–10 ms`），直接打穿 120 Hz 帧预算（`A1 p50=14.46 ms, GPU busy=9%`）。
2. **后台零星 UFS 读反复误续期 `launch_boost` 烤机**：`EnumaFreqOptPolicy.h` 中 `enuma_cpufreq_should_renew_launch()` 阈值仅为 `ufs_read_delta >= 4ULL`（16 KiB/8ms），任意触摸后 3 秒内后台 `trustd`/`cloudd`/`accountsd` 的零星块读反复触发 `launch_boost -> full_boost`，将全核与 `L3=1612` 钉死（`u=1000/1000/494`，`T=75°C th=1`，`m_ma=-307 mA`）。
3. **触摸起步帧预算不足**：`ENUMA_CPU_TOUCH_DOWN_START_MS=48u`、`Silver/Gold 55%`（无 Prime 预热）与 `ENUMA_GPU_DCVS_TOUCH_START_PERF=4u` 使滑动与控制中心起手前几帧易落出 `8.33 ms` 窗口。
4. **缺少进程级 CPU 热点剖析工具**：此前 `COM4` 无 `top` 命令，难以区分真实用户态后台热点与 `kernel_task` 8 个 per-CPU idle 线程。
5. **待人工/后续专题项**：`klog` 仍见周期性 `disk1s1 filter_purgeable_flags_for_vol / mark_ino_purgeable (80000)` 与 `akd/homed/absd` 沙盒拒写日志；多 App（Safari / 设置 / B站 HD / 抖音 / 微信）并行驻留压测因锁屏误触相机且缺少无视觉坐标自动化入口，保留待人工复核确认。

---

## 2. 阶段 2：分步单变量修复与同口径 A/B 数据

| 波次 | 改动内容 | 文件 |
| --- | --- | --- |
| **Wave 1** | 新增 `COM4 top`（`recount_thread_time_mach`）；默认关闭 `COACHZ qmi:` 同步串口打印（保留 `enuma-bb-trace=1` 按需开启） | `profiles/enuma/thread-object.py`, `package/usb/EnumaUsbCdc.cpp`, `package/baseband/EnumaCommCenterBridge.cpp` |
| **Wave 2** | 移除 `boot_args.json` 中 `-v` 与 `serial=3`（`COM4 klog` 读 `msgbufp` 零影响）；`COM4 top` 过滤 `TH_OPT_IDLE_THREAD | TH_IDLE` 并输出 `KTHR` 前 5 大内核热点线程 | `profiles/enuma/boot_args.json`, `profiles/enuma/thread-object.py` |
| **Wave 3** | `ufs_read_delta: 4 -> 32` 防后台零星读误续期 `launch_boost`；`TOUCH_START: L4 -> L5`、`TOUCH_DOWN_START: 48 -> 120 ms`、起步 `Silver/Gold/Prime: 65/75/45%`；同步更新 ASan+UBSan 单测 | `package/power/EnumaFreqOptPolicy.h`, `package/power/EnumaCpuFreq.cpp`, `package/power/test_freq_opt.c` |

### 2.1 同口径 A/B 完整对照表

| 指标 | R0 基线 | Wave 1（静默 QMI） | Wave 2（去 `-v/serial=3` 稳态） | **Wave 3（调频/起步优化稳态）** |
| --- | --- | --- | --- | --- |
| **`A1` 桌面连滑 `avg`** | `62.5 fps (15.97 ms)` | `73.4 fps (13.61 ms)` | `96.4 fps (10.36 ms)` | **`98.6 fps (10.13 ms)`** |
| **`A1` `p50 / p95 / p99`** | `14.46 / 28.87 / 37.95 ms` | `12.60 / 22.49 / 33.54 ms` | `8.39 / 17.09 / 19.37 ms` | **`8.43 / 17.28 / 30.01 ms`** |
| **`A1` `jank16 / jank33`** | `92 / 5` | `34 / 4` | `33 / 1` | **`29 / 2`** |
| **`A2` 控制中心 `avg`** | `76.4 fps (13.07 ms)` | `97.1 fps (10.29 ms)` | `100.1 fps (9.98 ms)` | **`101.6 fps (9.84 ms)`** |
| **`A2` `p50 / p95 / p99`** | `12.11 / 25.93 / 31.33 ms` | `8.34 / 19.18 / 22.43 ms` | `8.47 / 17.12 / 19.97 ms` | **`8.37 / 15.08 / 22.10 ms`** |
| **`A2` `low1` / `jank16 / jank33`** | `20.1 fps` / `35 / 1` | `29.3 fps` / `32 / 1` | `30.6 fps` / `14 / 1` | **`43.1 fps` / `7 / 0`** |
| **`A3` Spotlight `avg / p50 / p99`** | — | — | — | `79.0 fps / 11.59 ms / 40.21 ms` |
| **`GPU_JOB long / total`** | `152/1914 (7.94%)` | `110/919 (12.0%)` | `151/1753 (8.61%)` | **`39/1397 (2.79%)`** |
| **`C0` 静置 `u[0]/u[1]/u[2]`** | `1000/1000/494` | `1000/0/0` | `1000/1000/1000` | **`267/125/0 (max=142)`** |
| **`C0` `T` / `m_ma`** | `75/58/30°C` / `-307 mA` | `71/54/32°C` / `+40 mA` | `74/57/32°C` / `-111 mA` | **`70/54/32°C (th=0)` / `+49 mA`** |

---

## 3. 门禁校验与剩余待办
- **门禁**：`run_host_c_tests.sh` **`PASS=39 FAIL=0`**（含新增 Wave 3 `test_freq_opt` 用例）；`porting-record.py check` PASS；`bk check inputs --deny-history` PASS；`bootimg-0.bin = 182,534,144 B (174.08 MiB <= 176 MiB)`；`-Wno-*` 新增 `0`；零 PII。
- **剩余待办（待人工协同终验）**：
  1. 人工解锁并同时打开 **Safari / 设置 / B站 HD / 抖音 / 微信** 进行多 App 并行驻留体感复测（含 B站视频播放期下拉控制中心与 180° 旋转）；
  2. 后续可按需清理 `akd/homed/absd` 沙盒拒写日志与 `disk1s1` purgeable `80000` 刷屏，以及压低 `A3` Spotlight `p99=40.21ms`；
  3. 5G 基带联调阶段完成后，按主线默认恢复 `enuma-baseband=0`。
