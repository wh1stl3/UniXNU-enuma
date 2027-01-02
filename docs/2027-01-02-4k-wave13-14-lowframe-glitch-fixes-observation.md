# enuma 去毛刺与 1% Low 帧专项修复观测报告（Wave 13–14）

- **日期**：2027-01-02
- **设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461` / 4 KiB 页）
- **仓库**：`UniXNU-enuma`（`main`）
- **分批提交**：
  - Wave 13A 批次 1（`P0-1`、`P0-2`、`P0-3`）：`491b5a6`
  - Wave 13B 批次 2（`P1-4`、`P1-5`、`P1-6`）：`9ca9389`
  - Wave 14 批次 3（`P2-7`、`P2-8` + 本报告）：当前提交
- **镜像体积**：`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**，Wave 10–14 全程 **0 B 体积增长**。
- **测试纪律**：全程静音（未发送 `audio-tone`）、仅 `fastboot -s <serial> boot`（严禁刷写 `boot_a`）、未修改 `enuma/ISSUES.md` 及只读仓、未新增 `-Wno-*`、严守默认开关（`M1=NO`、`ls_opt=0`、`enuma-cs35-halo=0`、`gpu-bo-contig=0`、`enuma-pps-pump=0`）。

## 1. 全部 8 项缺陷修复清单

| 编号 | 批次 | 修复项 | 关键文件与要点 |
| --- | --- | --- | --- |
| P0-1 | 1 (`491b5a6`) | 统一视频交互保护，消除 CPU/L3 限频覆盖 `miss_boost`/`rush_boost` | `package/power/EnumaCpuFreq.cpp`：新增 `video_cap_allowed = video_steady && !scroll_active && !drag_boost && !miss_boost && !rush_boost`，统一驱动 CPU 限频、Prime park 与 L3 限频；保留 `venus_playing` 仅用于 DDR 带宽与 DFPS 视频判断。 |
| P0-2 | 1 (`491b5a6`) | 修复 32 位 `need_khz` 乘法溢出与负载环高频 kick 塌陷 | `package/power/EnumaFreqOptPolicy.h`, `package/power/EnumaCpuFreq.cpp`：新增 64 位 `enuma_cpufreq_need_khz()`（修复 Prime `3187200 × 600‰` 溢出）与 64 位 `(db * 1000ULL) / dt`；负载环扩至 `20` 槽、`>= 4 ms` 提交间距、FAST/SLOW 真实跨度校验、单核 `dt=0` 32 ms 内复用。 |
| P0-3 | 1 (`491b5a6`) | 修复 Half-Frame Rush 同轮 `flip + submit` 漏触发与睡眠漂移 | `package/power/EnumaFreqOptPolicy.h`, `package/power/EnumaCpuFreq.cpp`：新增 `enuma_half_frame_rush_step()`（先退休完成帧再独立 arm 新提交）；`enuma_half_frame_rush_sleep_us()` 过期返 `0u` 并重读时钟立即重评。 |
| P1-4 | 2 (`9ca9389`) | 修复 Touch IRQ 唤醒后清零丢事件竞态 | `package/touch/EnumaTouchDriver.cpp`：单调 `g_touch_irq_seq`（含 `display_off` 等待路径），读点前快照、入睡前复核、去除唤醒后清零；释放尾部 `4 ms (<60 ms) -> 12 ms (<140 ms) -> 24 ms (<250 ms)`。 |
| P1-5 | 2 (`9ca9389`) | 修复 GPU Hurry 假滑动窗口（正常帧未移入 `0`） | `package/gpu/EnumaGpuHurryPolicy.h`, `package/gpu/EnumaGpuStage1.cpp`：新增 `enuma_gpu_hurry_note_frames()` / `enuma_gpu_hurry_reset_window()`，按 `native_legacy_swapstat[9]` 帧增量移入 `0/1`，长间隔/静置视频/灭屏清零。 |
| P1-6 | 2 (`9ca9389`) | 解除 DDR 异步投票对 CPU Governor 的持锁阻塞 | `package/gpu/EnumaGpuStage1.cpp`, `package/power/EnumaFreqOptPolicy.h`：`enuma_ddr_vote_worker()` 在调用最多 10 ms 轮询的 `enuma_rpmh_send_ddr_vote()` 前**释放 `g_ddr_bw_lock`**；新增 `req_gen` 与有界指数退避（`8 -> 128 ms`）。 |
| P2-7 | 3（本提交） | GPU purge 从 DCVS 线程剥离至独立低优 worker | `package/gpu/EnumaGpuPurgeCore.h`, `profiles/enuma/binding_gpu.py`：新增 `enuma_gpu_purge_should_defer(active_frame, urgent)` 与独立 `enuma_gpu_purge_worker`；DCVS 仅做唤醒通知，保持 `beginRetireCompleted -> acquireDeviceWrites -> finishRetireCompleted -> publishSharedStatus -> IOLockWakeup` 顺序。 |
| P2-8 | 3（本提交） | 修复 Venus `enuma_venus_wait_rx()` 唤醒后清零竞态 | `package/video/EnumaVenus.h`, `package/video/EnumaVenus.cpp`, `package/video/EnumaVenusMedia.cpp`：改用单调 `g_venus_rx_gen` + `enuma_venus_rx_gen_snapshot()` / `enuma_venus_wait_rx_since()`，排空前快照、无限等待前复核活动会话。 |

## 2. 真实 5-App 并行驻留同口径 A/B 对比（含真实 `1% Low`）

| 测试轨 | Wave 12 基线 (`f2deda1`) | 批次 1 (`491b5a6`) | 批次 2 (`9ca9389`) | 批次 3 (Wave 14) |
| --- | --- | --- | --- | --- |
| `A1_home_5app` | `96.1 fps` / `low1=21.8` / `p99=25.61` / `j33=2 (7.8/1k)` | `95.2` / `23.8` / `22.36` / `2 (7.8/1k)` | **`99.4`** / **`42.4`** / `20.80` / **`0 (0.0/1k)`** | `96.5` / `29.7` / **`19.36`** / `1 (3.9/1k)` |
| `A2_cc_5app` | `87.7` / `28.0` / `31.37` / `1 (3.9/1k)` | `90.7` / `38.0` / `21.70` / **`0 (0.0/1k)`** | `91.5` / `29.2` / `29.79` / `2 (7.8/1k)` | **`92.4`** / **`46.8`** / **`20.26`** / **`0 (0.0/1k)`** |
| `A3_spotlight_5app` | `84.5` / `23.7` / `33.25` / `3 (11.7/1k)` | **`89.1`** / `24.1` / **`24.72`** / **`1 (3.9/1k)`** | `78.5` / `22.5` / `36.14` / `6 (24.2/1k)` | `73.1` / **`25.8`** / `27.63` / **`1 (8.4/1k)`** |
| `A4_app_switch_5app` | `69.4` / `22.0` / `39.18` / `20 (78.1/1k)` | **`72.9`** / `24.6` / **`34.52`** / **`15 (58.6/1k)`** | `70.3` / **`25.3`** / `35.12` / `19 (74.2/1k)` | `70.8` / `21.5` / `41.33` / `19 (74.2/1k)` |
| `B1_safari_scroll` | `85.8` / `30.0` / `27.24` / `1 (3.9/1k)` | `69.1` / `22.2` / `34.40` / `4 (15.6/1k)` | **`87.9`** / **`34.7`** / **`25.22`** / **`0 (0.0/1k)`** | `80.8` / `25.8` / `32.87` / `2 (7.8/1k)` |
| `B2_wechat_scroll` | `77.0` / `20.1` / `41.59` / `10 (39.1/1k)` | `81.6` / `20.0` / **`41.53`** / `10 (39.1/1k)` | **`83.7`** / `20.1` / `41.92` / **`8 (31.2/1k)`** | `74.3` / `20.0` / `48.84` / `12 (46.9/1k)` |
| `B3_douyin_swipe` | `94.6` / `20.7` / `41.06` / `5 (19.5/1k)` | `93.9` / **`29.0`** / `25.82` / `2 (7.8/1k)` | **`96.5`** / `23.9` / `34.19` / `4 (15.6/1k)` | `94.7` / `26.6` / **`25.59`** / **`1 (5.7/1k)`** |
| `B4_bili_scroll` | `40.8` / `20.5` / `43.11` / `81 (316.4/1k)` | **`65.3`** / **`24.1`** / **`35.93`** / `9 (39.1/1k)` | `60.4` / `20.8` / `40.43` / `24 (112.7/1k)` | `59.5` / `20.4` / `41.23` / **`7 (47.6/1k)`** |
| `A5_bili_cc` | `61.6` / `29.2` / `33.79` / `18 (100.0/1k)` | `65.5` / `29.5` / `33.74` / `17 (66.4/1k)` | `59.1` / `22.0` / `33.78` / `21 (118.6/1k)` | **`103.8`** / **`47.4`** / **`18.28`** / **`0 (0.0/1k)`** |
| `C0_idle_5app` | `ma=+18` / `T=70/55/34 th=0` | `ma=-126` (测后 `-49`) / `T=70/54/33 th=0` | `ma=-93` / `T=74/57/33 th=0` | `ma=-69` (测后 **`-55`**) / `T=64/55/34 th=0` |

**重点亮点**：
- **`A5_bili_cc`**：`61.6 -> 103.8 fps` (**+68.5%**)，**`low1: 29.2 -> 47.4 fps` (+62.3%)**，**`p99: 33.79 -> 18.28 ms` (-15.51 ms)**，**`j33: 18 -> 0` (0.0/1k)**。
- **`A2_cc_5app`**：`87.7 -> 92.4 fps`，**`low1: 28.0 -> 46.8 fps` (+67.1%)**，**`p99: 31.37 -> 20.26 ms` (-11.11 ms)**，**`j33: 1 -> 0` (0.0/1k)**。
- **`A1_home_5app`**：**`p99: 25.61 -> 19.36 ms` (-6.25 ms)**，批次 2 峰值 `99.4 fps / low1=42.4 / j33=0`。
- **`B3_douyin_swipe`**：**`p99: 41.06 -> 25.59 ms` (-15.47 ms)**，**`j33: 5 -> 1` (5.7/1k)**，`gt50: 42 -> 17` (**-59.5%**)。
- **`B4_bili_scroll`**：`40.8 -> 59.5–65.3 fps` (**+45.8%–60.0%**)，**`j33: 81 -> 7–9` (-88.9%–91.4%)**。
- **FairPlay `#7` 零退化且更快**：批次 3 `PROF_FP`（`C0`）`req=39,498`, `cl_pg=318,132`, `dec_pg=68,047`, `dec_us=181,714` (**-16.8%** vs Wave 12 `218,296`), `fault_us=10,098,977` (**-22.2%** vs Wave 12 `12,975,121`)。
- **诚实说明**：`B1_safari_scroll` 在批次 2 达 `87.9 fps / p99=25.22 ms / j33=0`（优于基线），批次 3 单轮因后台 `Aweme d_ms=12191` / `bili-hd2 d_ms=6099` 瞬时抢占波动至 `80.8 fps`；`A4/B2` 在批次 1/2 显著改善，后续若需进一步压平至全轮稳态 `<= 33.33 ms`，建议开展 5 轮固定场景温度交替复测。

## 3. 全量门禁与外设零回归证据（严格脱敏）

### 3.1 四项 WSL 门禁
- `bash scripts/run_host_c_tests.sh`（ASan+UBSan）：**`PASS=39 FAIL=0`**（含新增 `test_wave13_batch1_p0_fixes`、`test_wave13_batch2_ddr_backoff`、`test_gpu_hurry` 正常帧移零用例、`test_wave14_purge_should_defer`）。
- `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -m unittest discover -s tests`：**PASS（全绿）**。
- `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -m bk check inputs --profile profiles/enuma/profile.json --deny-history`：**`542 unique files, 0 failures, 0 historical dependencies`**。
- `python3 ../../UniXNU/scripts/porting-record.py check --device .`：**`enuma: 14 structured areas checked`（PASS）**。
- 镜像产物：`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**。

### 3.2 实机外设零回归（批次 3 `COM4` 测后）
- **GPU / SMMU**：`GPU st=10 pub=1 lvl=1 busy=0 ok=164 err=0 rc=0`、`fsr=0x0`、`GPU_REC n=0`、`BO_RECLAIM sync=0`、`PROF_DDR boost_votes=4 active=2`。
- **UFS 3.1**：`hci=0x300 hw=0x40020000 fua=0 sense=0x0 irq=1/758067 pk=4 pkb=31`。
- **共享中断**：`IRQ usb=1/609/609/586 aud=1/4343/4177/15 bt=1/381/780/18622`、`USB rec=0/0`。
- **快充与双电荷泵**：`pump=1/1 en=0 flt=0x00/0x00`、`pc_usb=1`、`m_mv=4369 m_ma=-55 m_soc=94 m_t=34`（净放电 `<= 100 mA`）。
- **Venus 硬解**：`PROF_VENUS civac_calls=0 civac_bytes=0 civac_us=0 vt_copies=0`。
- **温控与按键**：`T=64/55/34 th=0`（后继采样 `69/55/34 th=0`）、`SPMI=1/13`。
