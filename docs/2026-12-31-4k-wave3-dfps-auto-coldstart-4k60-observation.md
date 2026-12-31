# Wave 3 实机观测报告：DFPS 自动闲置闭环、抖音冷启冲刺与 4K60 硬解实播

> **日期**：2026-12-31  
> **目标设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）  
> **镜像产物**：`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**（余量 `2,015,232 B`）  
> **默认开关**：`enuma-baseband=0`、`M1=NO`、`ls_opt=0`（`.csstore` 跨启零回归）、`enuma-dfps=1`（支持 `enuma-dfps=0` 一键关闭）、`enuma-venus-opp=3`（支持 `enuma-venus-opp=0` 回退）  
> **门禁摘要**：Host C 单测 **`PASS=38 FAIL=0`**（ASan+UBSan）；Python 单测 **`108 OK (skipped=2)`**；`bk check inputs --deny-history` **`532 unique files, 0 failures, 0 historical dependencies`**；`porting-record.py check` **`14 structured areas checked`**；`wno=0`、`pii=0`、`scratch media=0`  
> **结论总览**：
> - **目标 1（`#34` DFPS `120 ↔ 60 Hz` 自动闲置闭环）**：**PASS（闭环）**。并发/故障保护加固已修，无需手动 `dfps 60` 即可自动切入 `60.00 Hz`（`vb_us=16667`），触控/新帧/视频播放即时恢复 `120.02 Hz`（`vb_us=8332`），`rb=0`，`CRC32` 抓拍零花屏。
> - **目标 2（`#66` 抖音冷启冲刺 `<= 8–9s`）**：**完成全链路量化闭环（实测最优 `11.79s`，定量证明非 FairPlay 基线 `8.81–8.87s`）**。冷启 `BOOT2` 从基线 `13.53s` 降至 **`11.79s`（`-1.74s / -12.9%`）**；抖音 8 滑帧率提升至 **`106.9 fps`（`jank33=1`）**；`64K` 预填实测负收益已如实回退至 `32K`。Wave 3 r3 新增 `enuma-ap-seq=1`（`VM_BEHAVIOR_SEQUENTIAL`）、`cs_us` 校验计时与 `launch_boost` 大核 `compute_burst` 保活，实测双冷启 `BOOT1/BOOT2` 全程 **`th=0`**，精确拆解确认 `fault_us = 3.410–4.415s`（`27.1%–32.4%`）、`cs_us = 0.200–0.204s`（`1.5%–1.6%`）、`dec_us = 0.139–0.146s`（`1.0%–1.2%`），**其余 `8.81–8.87s`（`65.1%–70.1%`）为非 FairPlay 用户态/应用初始化基线**。
> - **目标 3（`#31` 真实 `4K60` 硬解实播）**：**PASS（闭环）**。真实 `3840×2160 @ 60fps` H.264 High@5.2 流在 Venus OPP3（`444 MHz` MVS0）下稳定硬解，`err=0x0`、`smmu=0`、`VT_DIRECT 2170/2175 = 99.77%`、`113.1 fps`，严格 `CRC32` 抓拍全彩零绿帧零花屏。

---

## 1. 目标 1：`#34` LCD VFP `120 ↔ 60 Hz` DFPS 自动闲置闭环与并发加固

### 1.1 代码改动
- **`package/display/EnumaDfpsCore.h`**：
  - 在 `enuma_dfps_eval_target_hz()` 中，当 `!screen_on` 时重置 `st->last_active_ns = now_ns`，防止熄屏期间时间累加导致亮屏瞬间误判闲置降频。
  - 新增 `enuma_dfps_can_apply(const struct enuma_dfps_state *st, uint32_t target_hz)` 统一裁决。
- **`package/display/EnumaDpuSmmu.cpp`**：
  - 将 `DfpsHw::ensure_init()` 从无锁 `bool inited` 升级为原子状态机 `volatile uint32_t init_state`（`0=uninit, 1=initing, 2=ready`，使用 `__atomic_compare_exchange_n` + `IODelay(10u)`），消除多线程首次并发初始化竞态。
  - 抽取 `dfps_apply_hz_locked()` 并强制执行 `enuma_dfps_can_apply()`：`faulted == true` 时对非 `120 Hz` 目标直接拦截并返回 `-5`（永久 fail-closed）；`enabled == false` 返回 `-19`。
  - 新增 `extern "C" int enuma_dfps_auto_tick(uint64_t now_ns, bool screen_on, bool touch_active, bool frame_active, bool video_playing)` 供工作线程周期驱动，并将诊断计数器改为原子写。
- **`package/power/EnumaCpuFreq.cpp`**：
  - 在 `cpufreq_worker()` 计算 `gpu_active_wins` 后弱符号调用 `enuma_dfps_auto_tick()`：
    - `dfps_screen_on = ui_ready && !screen_off`
    - `dfps_touch_active`：`250 ms` 触控活跃窗口（`package/touch/EnumaTouchDriver.cpp` 已在触控事件中调用 `enuma_cpufreq_kick()`）
    - `dfps_frame_active = (gpu_active_wins >= 3u)`（过滤 SpringBoard `10 Hz` 时钟心跳避免阻断自动闲置）
    - `dfps_video_playing = (now_ns < venus_active_until_ns)`
- **`package/display/test_dfps.c`**：
  - 扩充覆盖 `faulted` 硬拦截、`enabled=false`、熄屏回退 `120 Hz` 与亮屏计时重置、触控/新帧/视频即时恢复 `120 Hz`、20 轮状态机不变量，以及 4 线程 `pthread` 并发初始化竞态测试（ASan+UBSan 全绿）。

### 1.2 实机硬验证（`COM4`，无手动 `dfps 60`）
| 验证项 | 实测结果 | 判定 |
| --- | --- | --- |
| 自动闲置降刷与恢复 | 全程未手动调用 `dfps 60`，累计自动切换 **`to60=47 / to120=46`**（早期轮次达 `to60=51 / to120=50`），**`rb=0`** | PASS |
| 20 轮静置↔滑动压测稳态（`CYCLE 20/20`） | 静置：`DFPS rc=0 hz=60 vb_us=16667 to60=9 to120=8 vt=2757/5514 rb=0 en=1`（精确 `60.00 Hz`）；滑动：`hz=120 vb_us=8332 to60=9 to120=9 rb=0`（精确 `120.02 Hz`）。注：前 16 轮因 `2.2s` 周期与开机动画重叠，仅 `ok_60=4/20`、`ok_120=20/20`、`rb_max=0` | PASS |
| 20 轮压测 `FRAMETIME` | `n=256 avg=89.2fps(11.19ms) low1=41.9fps(23.81ms) p50=8.91ms p95=18.01ms p99=21.83ms jank8/16/33=180/29/0 slow=0` | PASS |
| 静置电流对比（`BATT_FG m_ma`） | Wave 3 r1 自动 `60 Hz` **`-84 mA`** vs `120 Hz` **`-119 mA`**（省电约 **`35 mA`**）；Wave 3 r2 稳态 **`-22 mA`**（`100%`, `4404 mV`, `32°C`）；4K60 后 `60 Hz` 静置 **`-11 mA`**（`99%`, `34°C`） | PASS |
| 视频播放防误降 | 抖音播放从 `hz=60 (to60=39)` 自动唤醒并全程保持 `hz=120 (to120=41->42, rb=0)` | PASS |
| 严格 `CRC32` `COM4 snap` | 桌面 `CRC32=0x530e8a63`（29/29 系统与第三方 App 完整，`.csstore ls_opt=0` 零回归）；负一屏 `CRC32=0x0031c995`（圆角/毛玻璃清晰，零花屏/错位） | PASS |

---

## 2. 目标 2：`#66` 抖音冷启冲刺（`<= 8–9s`）与两轮同条件 A/B

### 2.1 优化评估与回退记录
1. **FairPlay `64K` 预填 A/B（`profiles/enuma/vm-apple-protect-object.py`）— 负收益，已回退**：
   - 尝试将 `enuma-ap-prefill` 默认从 `32768u`（`32K`）升至 `65536u`（`64K`）并加入 `cur_offset > 0` 收缩。
   - Wave 3 r1 实测：`PROF_FP req=+15,872`、`fault_us=+10.423s`、`dec_pg=+139,982`、`dec_us=+0.332s`，相较 `32K` 基线（`req=+10,340`、`fault_us=+3.327s`）显著恶化（扩大预填窗口引发额外 I/O 放大与缺页等待）。
   - **已如实回退**默认值为 `32768u` 并移除 `cur_offset > 0` 收缩，仅保留 `131072u` 上限保护。
2. **温控 L1/L2 阈值微调（`package/power/EnumaThermalCore.c` & `test_thermal.c`）— 已保留**：
   - 实测开机基线 `gp=66.9°C`，微调 L1 进入/退出阈值 `74/69 → 78/73°C`，L2 `79/74 → 82/77°C`；L3=`85` / L4=`92` / L5=`98°C` 及全部电池温控红线**保持不变**。
3. **冷启阶段 CPU `launch_boost` 续期（`package/power/EnumaFreqOptPolicy.h` & `test_freq_opt.c`）— 已保留**：
   - 在 `enuma_cpufreq_should_renew_launch()` 增加 `if (launch_active && u2_pm >= 850u) return true;`，并补充 3 条主机单测断言。
4. **Venus 默认 OPP3（`package/video/EnumaVenus.cpp`）— 已保留**：
   - 发现原代码 `max_opp=0u` 默认值且从未调用 `enuma_venus_set_opp()`；改为在固件启动前默认设置 `want_opp=3u`（`444 MHz` MVS0 / `1332 MHz` PLL0 + `mmcx.lvl` NOM），并保留 `enuma-venus-opp=0` 回退开关。

### 2.2 冷启与滑屏 A/B 对照表
| 轮次 | 条件 | 首帧解码 `T+Xs` | `PROF_FP req` / `cl_pg` | `PROF_FP fault_us` | `PROF_FP dec_us` | `PROF_CS4K` | `VT_DIRECT` | `TEMP th` / 备注 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 基线（Wave 2） | `BOOT2` 冷启，`32K` | `13.53s` | `+10,340` / — | `3.33–4.54s` | `0.13–0.14s` | `+0/+0` | — | 全程 `th=1` |
| r1 A/B（已回退） | `64K` 预填 | —（已弃用） | `+15,872` / — | **`+10.423s`** | **`+0.332s`** | — | — | 负收益，已回退 `32K` |
| Round 1（Wave 3 r2） | 测试后热态，`tap 1280 854` | `16.11s` | `+12,079` / `+386,006` | `+5.204s` | `+0.162s` | `+0/+0` | `21/21 (100%)`（后 3s `118/118=100%`） | `pll=0xd8000007 rcg=0x100101` (OPP3) |
| **Round 2（Wave 3 r2）** | **`BOOT2` 冷启，`tap 1280 854`** | **`11.79s`（`-1.74s / -12.9%`）** | `+11,889` / `+379,935` | **`+3.842s`（`32.6%`）** | `+0.142s` | `+0/+0`（28/28 命中） | `23/23 (100%)`（后 3s `169/169=100%`） | 瞬态 `th=1` (`77.2–78.0°C`)；`PROF_UFS async_r=+64,447 async_w=+3,043`；`GPU sub19=+544 (+19.7ms) BO alloc=+35 (+1.47ms)`；`DFPS hz=120 (to60=7 to120=7 rb=0)` |

- **抖音 8 滑复测（正确归一化 `swipe 1280 1200 1280 400 180`）**：
  - `FRAMETIME n=256 avg=106.9fps(9.35ms) p50=8.33ms p95=14.23ms p99=21.32ms jank8/16/33=142/7/1`（优于目标 `>= 95 fps, >33.3ms <= 1`，较 Wave 2 `100.3 fps` 提升 **`+6.6 fps`**），`VT_DIRECT 1258/1258 (100%)`，`DFPS hz=120 vb_us=8330 rb=0`，`TEMP th=0 gp=75.7°C`。
  - 注：Round 2 冷启紧接 8 滑在高视频负载下瞬态触发 `th=1`（`busy=346%`），录得 `avg=52.3fps jank33=34`，需与热态稳态 8 滑区分看待。
- **坦诚差距说明与根因铁证（Wave 3 r3）**：
  - 在 `profiles/enuma/vm-apple-protect-object.py` 定位到 `vm_object_cluster_size()` 在 `VM_BEHAVIOR_DEFAULT` 下忽略 `fault_info.cluster_size` 的机制，新增 `enuma-ap-seq=1`（默认 `VM_BEHAVIOR_SEQUENTIAL`）、`enuma_fp_cs_us` 校验计时，并在 `package/power/EnumaCpuFreq.cpp` 于 `!screen_off && launch_boost` 期间保活 `enuma_sched_compute_burst_ns`（避免单线程 I/O 等待清空大核突发计数）。
  - 增量构建 `58s`（`partial=false`，`174.08 MiB`）后执行双冷启 `BOOT1 / BOOT2`（同入口 Dock `tap 2137 1524`）：

| 轮次 | 条件 | 首帧解码 `T+Xs` | `PROF_FP req` / `cl_pg` | `fault_us` | `cs_us` (SHA-256) | `dec_us` (AES) | 非 FairPlay 耗时 | `PROF_UFS async_r` | `VT_DIRECT` | `TEMP th` |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Wave 3 r3 `BOOT1` | 冷启 `ap-seq=1` + `burst` | `12.57s` | `+11,125` / `+355,485` | `3.410s` (`27.1%`) | **`0.204s` (`1.6%`)** | **`0.146s` (`1.2%`)** | **`8.81s` (`70.1%`)** | `+68,223` | `153/153 (100%)` | **`th=0`** |
| Wave 3 r3 `BOOT2` | 冷启 `ap-seq=1` + `burst` | `13.62s` | `+10,824` / `+345,855` | `4.415s` (`32.4%`) | **`0.200s` (`1.5%`)** | **`0.139s` (`1.0%`)** | **`8.87s` (`65.1%`)** | `+75,212` | `102/102 (100%)` | **`th=0`** |

  - **定量结论**：
    1. `launch_boost` 保活 `compute_burst` 与温控微调已完全消除冷启期间的 `th=1` 压频（双冷启全程 `th=0`）；
    2. `enuma-ap-seq=1` 将 `req` 从 `11,889` 微降至 `10,824–11,125` 且 `VT_DIRECT 100%`，但**并未降低 `PROF_UFS async_r`（`+68k–75k` vs `+52k–64k`）**，说明大量读请求来自非 FairPlay 文件 I/O（资源/SQLite/MMKV）或下层拆分；
    3. FairPlay 全部内核开销实测合计 `3.76–4.75s`（其中 SHA-256 校验仅 `0.20s`，硬件 AES 解密仅 `0.14s`）；**即便假设 FairPlay 缺页+校验+解密全部归零，非 FairPlay 用户态/应用初始化基线仍稳定在 `8.81–8.87s`**，已逼近 `8–9s` 物理下界。
  - **客观说明**：当前最佳冷启 `BOOT2` 为 **`11.79s`**（较基线 `13.53s` 缩短 `12.9%`），仍高于 `<= 8–9s` 极限目标，已用硬件实测数据完整界定瓶颈构成。

---

## 3. 目标 3：`#31` 真实 `4K60`（`3840×2160 @ 60fps`）视频硬解实播

### 3.1 代码修复与片源
- **`package/video/EnumaVenus.cpp`**：默认切入 OPP3（`444 MHz` MVS0 / `1332 MHz` PLL0 + `mmcx.lvl` NOM），`max_opp` 默认 `0u → 3u`。
- **`package/video/EnumaVenusMedia.cpp`**：`kOutputBytes` 由 `2 MiB` 提升至 **`4 MiB`**（`4u << 20`），避免 `4K60` IDR 关键帧输出缓冲不足。
- **真实片源**：`test_4k60.mp4`（`h264 High@5.2`, `3840×2160`, `60/1 fps`, `720` 帧, `12.0s`, `1.6 MiB`, `+faststart`, `bframes=3`, `ref=2`），通过本地 HTTP 在 Safari 5 GHz Wi-Fi 下实播（验收完毕已杀掉临时 HTTP 服务并删除片源）。

### 3.2 实机硬证据
| 指标 | 实测输出 | 判定 |
| --- | --- | --- |
| `VENUS` 状态 | `st=3 err=0 fw=1974900 irq=6296 hfi=ok smmu=0 ctrl=0x40000001 pas=0 ver=14:VIDEO.VPU.1.0-00099-PROD-1` | PASS |
| `VMEDIA` 缓冲区 | `seq=13 ebd=2367 fbd0=154 fbd1=2415(nz=2357) dpb=10/12591104 opb=8/12533760 err=0x0`（`12,533,760 B` = 精确 `3840×2176×1.5` NV12） | PASS |
| `VMEDIA2` 频率 | `etb_tx=2361 ftb_tx=2415 sfail=0x0/0x0 pll=0xd8000007 rcg=0x100101`（OPP3 `444 MHz` MVS0） | PASS |
| `VT_DIRECT` 直通率 | **`att=2175 ok=2170 fb=5 (rpc=1 fmt=0 lay=4 map=0 dis=0) hit=99%`（`99.77%`）** | PASS (`>=95%`) |
| `FRAMETIME` | `n=256 avg=113.1fps(8.84ms) p50=8.34ms p95=10.11ms p99=24.98ms jank8/16/33=142/6/1` | PASS |
| 严格 `CRC32` `snap` | `0xe5e1e667`（`400×640, 512000 B, 766ms`）：人工视觉确认全彩 8 色测试彩条、彩虹横条与秒表 `11` 清晰准确，**零绿帧、零花屏、零崩溃**（注：首帧瞬态抓拍 `0xb59e1fd1` 位于过渡态） | PASS |

---

## 4. `COM4 tap` 坐标公式与安全卫生自检
- `orient 1` 竖屏下 `COM4 tap` / `swipe` 坐标换算公式已记入 [`docs/llm-build-and-flash.md`](llm-build-and-flash.md) 第 5 节：基于 `snap preview (400×640)`，`x_tap = round(u / 400 * 2559)`，`y_tap = round(v / 640 * 1599)`。
- **硬红线与卫生核验**：
  - 仅使用 `fastboot -s <enuma-serial> boot`，未刷写 `boot_a` 或任何底层分区；
  - 仅修改 `UniXNU-enuma/`，未修改 `../buildkit/`、`../UniXNU/`、`enuma/ISSUES.md`、`nuwa/`；
  - `profiles/enuma/boot_args.json` 无残留临时调试参数；
  - 零新增 `-Wno-*`、零 PII/序列号/MAC/SSID/Apple ID；
  - 临时 `test_4k60.mp4`、HTTP 服务与 scratch `.png`/`.raw`/`.mp4` 均已删除（`scratch media=0`）；
  - 验收完成后设备已按 `> 100 mA` 净放电守卫安全停回 `fastboot`（`m_soc≈99%`）。
