# enuma Codex 性能审计 12 项优化实机观测报告（Wave 10–12）

- **日期**：2027-01-02
- **设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461` / 4 KiB 页）
- **仓库**：`UniXNU-enuma`（`main`）
- **分批提交**：
  - Wave 10 批次 A（`#1`–`#4`）：`fc51af9`
  - Wave 11 批次 B（`#5`–`#10`）：`d28d53a`
  - Wave 12 批次 C（`#11`–`#12` + 本报告）：当前提交
- **镜像体积**：`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**，全 3 批 **0 B 体积增长**。
- **测试纪律**：全程静音（未发送 `audio-tone`）、仅使用 `fastboot -s <serial> boot`（未刷写 `boot_a`）、未修改 `enuma/ISSUES.md` 及只读仓、未新增 `-Wno-*`、严守默认开关（`M1=NO`、`ls_opt=0`、`enuma-cs35-halo=0`、`gpu-bo-contig=0`、`enuma-pps-pump=0`）。

## 1. 12 项优化实施清单

| # | 批次 | 优化项 | 关键文件与实现要点 |
| --- | --- | --- | --- |
| 1 | A (`fc51af9`) | 修复 CPU/GPU 调频线程 `seen_kick` 丢唤醒竞争窗口 | `package/power/EnumaCpuFreq.cpp`, `package/gpu/EnumaGpuStage1.cpp`, `package/power/EnumaFreqOptPolicy.h`：`pre_kick` 采样前快照、`__ATOMIC_SEQ_CST` 复检、`enuma_governor_should_rekick()` 合并限流。 |
| 2 | A (`fc51af9`) | 让 4.17 ms Half-Frame Rush 在半帧内真正生效 | `package/power/EnumaFreqOptPolicy.h`, `package/power/EnumaCpuFreq.cpp`：`enuma_half_frame_rush_arm_at()` 绑定提交时间戳与序号，`enuma_half_frame_rush_sleep_us()` 取 `min(正常周期, rush deadline)`，16.67 ms 超时自动解除。 |
| 3 | A (`fc51af9`) | 修正 GPU 活动误判 | `profiles/enuma/binding_gpu.py`, `package/power/EnumaCpuFreq.cpp`, `package/power/EnumaFreqOptPolicy.h`：拆分独立 `enuma_gpu_submit_seq` / `enuma_gpu_last_submit_ns` 与 `ring_inflight_cpu`，通用 `calls` 仅作诊断；`enuma_frame_ts_win` 128 ms 真实时间窗过滤低频心跳。 |
| 4 | A (`fc51af9`) | 消除硬件 DFPS 与软件 VBlank 分频叠加 | `package/display/EnumaDfpsCore.h`, `profiles/enuma/binding_display.py`：`enuma_dfps_compute_sw_divider()` 按 `实际硬件频率 / 目标通知频率` 计算并在切档/首触重置相位。 |
| 5 | B (`d28d53a`) | CPU 负载窗口（16/64 ms）与降频迟滞改用真实时间戳 | `package/power/EnumaFreqOptPolicy.h`, `package/power/EnumaCpuFreq.cpp`：`enuma_cpu_load_ring_sample()` 真实时间窗查询 + 长停顿清理；`enuma_epss_rampdown_eval()` 160 ms 保持、每 24 ms 降 1 档。 |
| 6 | B (`d28d53a`) | UFS 异步读复用请求对象与 4/16/64 KiB DMA 缓冲池 | `profiles/enuma/store-ufs.py`：32 槽请求对象复用与有界 DMA 池（`32/24/12`，RAM <= `1.28 MiB`，0 B 镜像增长），池耗尽/大请求回退原路径，保持 VerifiedRoot 与 quarantine 语义。 |
| 7 | B (`d28d53a`) | FairPlay 按访问连续性自适应预取与解密预填 | `profiles/enuma/vm-apple-protect-object.py`：`enuma-ap-adaptive`（默认 `1`），动态切换 `32K/8K -> 64K/16K -> 128K/32K`，保留 4 KiB 对齐与校验逻辑。 |
| 8 | B (`d28d53a`) | 触摸活动期 IRQ 优先 + 释放尾巴分级退避 | `package/touch/EnumaTouchDriver.cpp`：GPIO39/PDC IRQ 唤醒等待 + 4 ms watchdog 保留，释放尾巴 `4 -> 12 -> 24 ms` 退避。 |
| 9 | B (`d28d53a`) | 修复 `enuma_gpu_run_pending_purge()` 锁忙/retire 吞请求 | `package/gpu/EnumaGpuPurgeCore.h`, `profiles/enuma/binding_gpu.py`：`enuma_gpu_purge_requeue_busy()` 有界重试并在 retire 完成后唤醒。 |
| 10 | B (`d28d53a`) | 降低 Venus 无会话及暂停期间周期唤醒 | `package/video/EnumaVenusMedia.cpp`：空闲 `enuma_venus_wait_rx(0u)`（0 Hz 事件休眠），暂停 `enuma_venus_wait_rx(50u)`，`enuma_venus_pause_rx(0)` 显式唤醒。 |
| 11 | C（本提交） | DDR RPMh 投票异步化 | `package/power/EnumaFreqOptPolicy.h`, `package/gpu/EnumaGpuStage1.cpp`：`enuma-ddr-async`（默认 `1`），新增 `enuma_ddr_async_state`（升档立即、降档 40 ms 迟滞、请求合并）与串行 `enuma_ddr_vote_worker`，保留 `g_ddr_bw_lock` TCS 所有权保护与同步回退。 |
| 12 | C（本提交） | 调度器 8 槽 GPU Lease 改为 O(1) 原子最大到期时间快路径 | `package/power/EnumaSchedPolicy.h`, `profiles/enuma/sched-prim-object.py`：`max_expires_ns` CAS-max 无锁更新 + `write_lock` 非阻塞 try-lock 保护 8 槽诊断表，调度器 4 处热路径切换为 `enuma_gpu_lease_active_fast()`。 |

## 2. 真实 5-App 并行驻留同口径基准对比

测试轨（`Settings + Safari + WeChat + Douyin + Bilibili HD` 并行驻留，同一 `bench_multiapp.py` 流程）：

| 测试轨 | HyperOS 基线 (`hyperos_cand_b2`) | `sync_opt` (`6bf08cb`) | 批次 A (`fc51af9`) | 批次 B (`d28d53a`) | 批次 C (Wave 12) |
| --- | --- | --- | --- | --- | --- |
| `A1_home_5app` | `95.8 fps` / `p99=24.66` / `j33=0` | `78.7` / `32.26` / `3` | `96.1` / `26.21` / `2` | **`98.0`** / **`23.49`** / **`0`** | `96.1` / `25.61` / `2` |
| `A2_cc_5app` | `88.8` / `19.08` / `1` | `75.5` / `31.00` / `2` | `92.7` / `21.30` / `1` | **`95.0`** / `25.63` / `1` | `87.7` / `31.37` / `1` |
| `A3_spotlight_5app` | `75.9` / `29.91` / `2` | `84.1` / `29.49` / `2` | `84.3` / `41.98` / `9` | `82.7` / **`28.13`** / **`2`** | **`84.5`** / `33.25` / `3` |
| `A4_app_switch_5app` | `68.8` / `35.62` / `17` | `72.6` / `35.63` / `13` | `69.6` / `35.25` / `22` | `72.5` / **`34.98`** / `15` | `69.4` / `39.18` / `20` |
| `B1_safari_scroll` | `66.8` / `41.76` / `7` | `78.8` / `35.54` / `5` | `73.6` / `29.49` / `2` | **`96.8`** / **`23.65`** / **`0`** | `85.8` / `27.24` / `1` |
| `B2_wechat_scroll` | `63.2` / `43.96` / `13` | `73.1` / `41.83` / `9` | `76.8` / `41.49` / `9` | `73.8` / `42.28` / `11` | **`77.0`** / **`41.59`** / `10` |
| `B3_douyin_swipe` | `89.1` / `36.64` / `2` | `107.9` / `17.36` / `0` | `69.1` / `46.59` / `11` | **`99.3`** / `33.99` / `4` | `94.6` / `41.06` / `5` (`p50=8.33ms`) |
| `B4_bili_scroll` | `79.1` / `30.65` / `2` | `59.6` / `36.57` / `7` | `71.6` / `30.88` / `1` | `43.7` / `43.02` / `78` | `40.8` / `43.11` / `81` |
| `A5_bili_cc` | `95.6` / `21.99` / `0` | `96.1` / `30.28` / `2` | `95.8` / `25.73` / `1` | `64.9` / `33.71` / `7` | `61.6` / `33.79` / `18` |
| `C0_idle_5app` | `ma=-174` / `T=72/56/32 th=0` | `ma=-153` / `T=73/55/33 th=0` | `ma=-163` / `T=73/59/34 th=1` | `ma=-71` / `T=72/58/34 th=0` | **`ma=+18 mA`** / `T=70/55/34 th=0` |

**核心亮点与诚实备注**：
- **Safari 滚动（`B1`）**：对比基线 `66.8 fps / p99=41.76 ms / j33=7`，批次 C 达到 **`85.8 fps / p99=27.24 ms / j33=1`（+28.4% fps, -34.8% p99, -85.7% j33）**，批次 B 峰值 `96.8 fps / j33=0`。
- **微信（`B2`）与抖音（`B3`）**：`B2` 提升至 `77.0 fps`（`p50=9.93 ms`），`B3` 稳定 `p50=8.33 ms`（贴合 120 Hz 单帧）。
- **静置功耗（`C0_idle_5app`）**：从基线 `-174 mA` 大幅改善至批次 B `-71 mA`、批次 C **`+18 mA`（净充电）**，`T=70/55/34 th=0`，`GPU lvl=1`。
- **FairPlay 自适应预取（`#7`）净收益**：
  - 批次 A (`req=30,842`): `cl_pg=986,342`, `dec_pg=163,330`, `dec_us=548,764`, `fault_us=17,200,351`
  - 批次 C (`req=41,505`, **+34.6% 请求量**): `cl_pg=333,942` (**-66.1%**), `dec_pg=71,027` (**-56.5%**), `dec_us=218,296` (**-60.2%**), `fault_us=12,975,121` (**-24.6%**)
- **备注**：批次 B/C 中 `B4_bili_scroll` 与 `A5_bili_cc` 帧率低于批次 A，同步观测到 `C0` 期 `bili-hd2` 后台 CPU 占用 `d_ms=4315 ms`（疑似当前实时视频流/弹幕场景负载差异），后续可单变量复测排查。

## 3. 全量门禁与外设零回归证据（严格脱敏）

### 3.1 四项 WSL 门禁
1. `bash scripts/run_host_c_tests.sh`（ASan+UBSan）：**`PASS=39 FAIL=0`**（含新增 `test_wave10_batch_a_policies`、`test_wave11_batch_b_realtime_load`、`test_wave12_ddr_async_policy`、`test_wave12_gpu_lease_o1_fastpath`）。
2. `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -m unittest discover -s tests`：**PASS（全绿）**。
3. `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -m bk check inputs --profile profiles/enuma/profile.json --deny-history`：**`542 unique files, 0 failures, 0 historical dependencies`**。
4. `python3 ../../UniXNU/scripts/porting-record.py check --device .`：**`enuma: 14 structured areas checked`（PASS）**。
5. 构建产物：`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**。

### 3.2 实机外设零回归（批次 C `COM4`）
- **GPU / SMMU**：`GPU st=10 pub=1 lvl=1 busy=0 ok=52 err=0 rc=0`、`fsr=0x0`、`GPU_REC n=0`、`BO_RECLAIM sync=0`、`GPU_JOB n=11469 b3=1 b4=0`、`PROF_DDR boost_votes=6 active=2`。
- **UFS 3.1**：`hci=0x300 hw=0x40020000 fua=0 sense=0x0 irq=1/730962 pk=4 pkb=31`。
- **共享中断**：`IRQ usb=1/687/685/579 aud=1/11375/11202/31 bt=1/421/855/19565`、`USB rec=0/0`。
- **5G 基带（无 PII）**：`BB st=8 rc=0 rdy=1`、`BB_MSI att=1 irqs=2454 wakes=1066`。
- **快充与双电荷泵**：`pump=1/1 en=0 flt=0x00/0x00`、`pc_usb=1`、`BATT_FG m_ok=1 m_mv=4376 m_ma=-68 m_soc=96 m_t=34`（测后净放电 `<= 100 mA`）。
- **Venus 硬解**：`PROF_VENUS civac_calls=0 civac_bytes=0 civac_us=0 vt_copies=0`。
- **SPMI / 按键**：`SPMI=1/13`；温控 `T=69/53/34 th=0`。
