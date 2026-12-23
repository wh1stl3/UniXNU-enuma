# `enuma` 跨仓开机耗时对比与优化记录（2026-12-23）

## 1. 实测里程碑对比

| 机型 / 版本 | 系统 / 芯片 | `COM4_OPEN` | `FLIPS >= 4` | 锁屏就绪（`FLIPS >= 48`） | 内核/说明 |
| --- | --- | ---: | ---: | ---: | --- |
| `nuwa`（参考） | iOS 16 / SM8550 | — | — | **~61.6 s** | `armcpu-edge=1`、4 槽并发 `readv`、`FUA=0` 缓存写 |
| `enuma` `v84` | iPadOS `21H461` / SM8250-AC | — | — | ~265–275 s（`kernel 382.6 s`） | `Stage A` 前基线，无提前 `cpufreq` |
| `enuma` `v85`（`76e1297`） | `21H461` / SM8250-AC | `+24.8 s` | `+84.2 s` | **`+198.9 s`**（`kernel 306.5 s`） | `250 µs` UFS 轮询 + 早启 `cpufreq`（`-67~76 s`） |
| `enuma` `v91`（无 edge） | `21H461` / SM8250-AC | `+30.0 s` | `+89.2 s` | **`+203.9 s`**（`flips=106`） | 扩展 `lite_jobs` + `flips>=48` 门控 + `drop_sys=0` |
| `enuma` `v92`（Patch `0013`） | `21H461` / SM8250-AC | `+21.0 s` | `+191.8 s`（`flips=40`） | **`+194.9 s`**（`flips=77`） | `Patch 0013` + `A650GmuDdrVote=1`；发现空闲 `225/s` `UFS FUA=1` |
| `enuma` `v96`（稳态） | `21H461` / SM8250-AC | `+28.5 s` | `+199.3 s` | **`+202.4 s`**（`flips=79`） | `FUA=0`（`fua=0`）、`QCA6390 BT` 首启成功、`CRASH=0`、`hw-wdog=1` |
| `enuma` `v99`（键盘修复） | `21H461` / SM8250-AC | `+26.1 s` | `+196.9 s` | **`+196.9 s`**（`flips=65`） | `UIKB_TRAITS` + 4×MG/键盘缓存清理；`1620×2592` 下仍右移/`.?123` 失效 |
| `enuma` `v101`（`d2e7261`） | `21H461` / SM8250-AC | `+22.0 s` | `+81.2~88.4 s` | **`+192.8~196.8 s`** | 仅 A55 小核基线：`535 enuma_torch` + `1536×2458` + `BT` + `FUA=0` + `Patch 0013` + `hw-wdog=1` |
| **`enuma` `v107`（当前在线）** | **`21H461` / SM8250-AC** | **`+32.2 s`** | **`+66.7 s`**（Boot 1） | **`+116.3 s`**（双启一致） | **A77 大核解锁（`armcpu-edge=1` + `sched init completed=1`）+ `GPU st=10`（GMU `WriteCombineCache`）+ `slot 345 cancelSwapsAfterTimeout` + `appsync` 快查；较 `v101` 提速 `-76.5~80.5 s`（`-40%`）** |

### A77 大核（`cpu4..7`）与 `GPU st=5` 排查矩阵

| 构建 | 关键变量 | `COM4_OPEN` / `IPI` | 结果 |
| --- | --- | --- | --- |
| `v89`/`v90`/`v93` | `edge=1`, `cpufreq=2` | `26K–40K` | 死锁（无 `hw-wdog`） |
| `v95` | `edge=0`, `pcore=0xf0`, `psci=0` | `32,380` | 死锁 `t=147` |
| `v97` | `edge=0`, `pcore=0x70`（排除 `cpu7`） | `+10.0 s` / `25,800` | 死锁 → **`hw-wdog` 自动回落 `fastboot`（`+122.9 s`）** |
| `v98` | `edge=0`, `pcore=0x70`, `spi-cpu=0` | `+28.1 s` / `26,279` | 死锁 `t=234`（已补 `flips<4` 260s 超时） |
| `v100` | `edge=0`, `pcore=0`, 移除 `reassertWriteCombined` 短路 | `+24.1 s` / `1,848` | 死锁 → **`hw-wdog` 自动回落 `fastboot`（`+163.1 s`）** |
| `v102` | `edge=0`, `pcore=0x70`, `owned-coherent=1` | `+24.0 s` / `25,277`, `GPU st=5 coh=0x0` | 死锁 → **`hw-wdog` 自动回落 `fastboot`（`+137.0 s`）** |
| `v103` | `edge=1`, `cpufreq=0`, `psci=0` | 未到 `COM4_OPEN`（`LAST_HANG none`） | 死锁/硬复位 → **自动回落 `fastboot`（`+22.0 s`）** |
| `v104` | `edge=1` + `enuma-edge-ui-p-steal.patch` + `LH_CPU`/`CNTVOFF_DELTA` | 跑到 `amsengagementd[175]` | `118.236s` `CPU6` panic：并非 `pmap`/`tlbi` 死锁，而是 `IOMFB` 5s 超时调用未实现 vtable **slot `345`（`cancelSwapsAfterTimeout()`）** 触发 guard panic |
| `v105` | `v104` + `binding_display.py` slot `345` + `-DNATIVE_LEGACY_CANCEL_SWAPS=1` | `CNTVOFF_DELTA=0` | **0 panic、0 死锁**；停在 `GPU st=5` 超时 → `hw-wdog` 回落 `fastboot` |
| `v106` | `v105` + `GPU_DIAG d=0..5` | `d=0x5,0x10006,0xdead0000,0x6060000,0x540004,0x80010100` | 锁定 `AdrenoHfiStageCoreStart (msg 14)` 超时（`FW_INIT_RESULT=0x0100`、`cb1/g/ao_fault=0`、`Performance`/`Bandwidth` 已 ACK） |
| **`v107`** | **`v106` + `EnumaGpuStage1.cpp` GMU `WriteCombineCache` / `dsb sy` / `IODelay` / post-`PowerGx` DDR vote + `EnumaCpuFreq` 多核域跳过单核 turbo** | **`sched init completed=1`, `CNTVOFF_DELTA=0`, `GPU st=10`** | **双启稳过！`LOCKSCREEN_READY +116.3 s`，`CRASH=2`（仅 `launchd`/`MSUEarlyBootTask` exit=1），`0` panic，`0` 死锁** |

### 根因沉淀（事实核查）
1. **`v104` `armcpu-edge=1` panic 根因**：`LH_CPU[0,1,3,4,7]` 位于 `tlbi *e1is; dsb ish; isb` 仅为 panic 触发瞬间的在途工作；真正触发者是 `IOMFB: swap_wait_gated: CommandWake didn't happen even after 5 seconds`（`118.181s`）调用了 `binding_display.py` 缺失的 vtable slot `345`（`cancelSwapsAfterTimeout()`），对齐 `pdx203` `f6de04f` / `UniXNU-sheng` / `nuwa` 补齐 `-DNATIVE_LEGACY_CANCEL_SWAPS=1` 后 0 panic。
2. **`v105`/`v106` `GPU st=5`（A77 时序下 `CoreStart` 超时）根因**：`EnumaGpuStage1.cpp` 原先将 `icache`/`dummy`/`log`/`hfi` 映射为 `kIOMapInhibitCache`（与 GMU SMMU `MAIR0[0]=0x44` Normal-NC 不一致），在 `CoreStart` 门铃后执行 23,296 次 `dc civac`，且在 `A650GmuColdStart` 前无锁调用 `enuma_rpmh_vote_ddr()`。对齐 `j716f`/`gts7xlwifi`/`pdx203` 改为 `kIOMapWriteCombineCache`、`dsb sy`、`IODelay`、`PowerGx` 后投 DDR 票，首启即通 `GPU st=10`。
3. **关于 `armcpu-spi-ipi=1` 与 `CNTVOFF_EL2` 的事实核查**：`enuma`（`ArmCpu@d6063448`）无需 `armcpu-spi-ipi=1`（`j716f` 实测 `GICD_TYPER=0x7b041d` 仅 960 INTID < 1008）；`v105`/`v107` 实测 `CNTVOFF_DELTA ticks=0,0,0,0,0,0,0,0`，8 核虚拟计时器零偏移（`attrlistbulk_iterator (18446744073709)s` 为无符号 µs 下溢 `UINT64_MAX/1e6`）。
4. **关于 `ShengUfs r64` `readv`**：核查确认 `enuma` 钉死的 `ShengUfs r64`（`RootCommands.h` / `NativeUfs.cpp`）为单槽 `512 KiB` 轮询实现，不存在 `native_ufs_store_readv` 符号；若直接解开 `live.py` 会链接失败，需后续独立升级传输层。

## 2. `v107` 实机量化验收（vs `v101` 基线）

| 指标 | `v101`（仅 A55，`d2e7261`） | **`v107`（8 核 A77 解锁）** | 变化 |
| --- | ---: | ---: | ---: |
| `LOCKSCREEN_READY (flips>=48)` | `+192.8~196.8 s` | **`+116.3 s`**（Boot 1 & Boot 2 双启一致） | **`-76.5~80.5 s`（`-40%`）** |
| `FLIPS>=4` | `+81.2~88.4 s` | **`+66.7 s`**（Boot 1） | **`-14.5~21.7 s`** |
| `App Store` 冷启（空壳 / 完整图文 Feed） | `7.00 s` / `24.77 s`（无图 `28 KB`） | **`<=5.06 s`** / **`<=8.03 s`（全图 `95 KB`）** | **Feed `3.1×` 提速** |
| `Music` 冷启（进主页） | `4.16 s` | **`<=4.08 s`**（`+1.59s` 峰值 `2457MHz`，`+4.08s` 已回落空闲） | **稳态更快** |
| `WeChat` 冷启 | `32.6 s+` 仍滞留桌面 | **`+2.09 s` 拉起并入 Dock、`appsync=0→1`**（随后因延后提取 `credential.bin` 退出） | **拉起阻塞消除** |
| 10× 自动滑动帧率 | `80~85 fps` 级 | **`avg=81.2 fps (12.31ms) / p50=8.33ms / p95=17.41ms / 1% Low=10.0fps / jank8/16/33=141/30/8 / slow=0`** | **120Hz VSync 锁帧** |
| 温度（空闲 / 10× 滑动后） | — | **`36~39/33~35/27°C`** / **`51/43/27°C`** | **低温无降频（`th=0`）** |
| `BT` / `Wi-Fi` / `UFS` / `GPU` | 正常 | `BT st=2 stg=10 err=0` / `Wi-Fi 1200.9 Mbps` / `fua=0 sense=0x0` / `GPU st=10 ok=316 err=0 GPU_REC n=0` | **零回归** |

- **镜像信息**：`out/boot-v107-edge-a77-gmu-wc.img`（`199,323,648 B`，余 `2,002,944 B` / `1.91 MiB`，`SHA256 c3510a94856b41e2d4b5621f8870cc18ffec22fb478a496cc818e6d63c9b8984`）。
- **待跟进已知项**：
  1. `设置 → 隐私与安全性` 仍以 `跟踪` 置顶、暂无 `定位服务` 行（`locationd[63]` 存活 0 崩溃，但 `enuma` 代码与 ADT 尚未显式声明 `location-services` 能力位，待下轮专项定位）。
  2. `boot_a` 槽未刷写（仅 `fastboot -s d0fd0840 boot` 实机双启验证并在线运行）。
  3. 第三方 App FairPlay `credential.bin` 按用户要求暂缓提取。

## 3. 跨仓关键差异（`enuma` vs `nuwa` / `j716f` / `fuxi` / `pdx203`）

| 维度 | `enuma` 原先状态 | 对标仓做法 | 当前状态 |
| --- | --- | --- | --- |
| **大核调度** | `sched init completed=0`，UI/启动线程留在 A55 小核 | `j716f` `native-smp-type-clusters.patch`（`sched_edge_ui_bucket_stays_on_p()` + `E->P .sce_steal_allowed=1`）；`pdx203`/`j716f` 关 `psci-idle` | **`v107` 已打通**：`armcpu-edge=1` + `armcpu-psci-idle=0` + `enuma-edge-ui-p-steal.patch` |
| **GMU DMA 缓存属性** | `kIOMapInhibitCache` + 23K 次 `dc civac` + `ColdStart` 前 DDR 票 | `j716f`/`gts7xlwifi`/`pdx203` 使用 `kIOMapWriteCombineCache` + `dsb sy` + `IODelay` + `PowerGx` 后 DDR 票 | **`v107` 已修复**：`GPU st=10` |
| **IOMFB 超时取消** | `binding_display.py` slot `345` 为 guard panic | `pdx203` `f6de04f` / `UniXNU-sheng` / `nuwa` 实现 `cancelSwapsAfterTimeout()` | **`v107` 已修复** |
| **UFS 写入模式** | `live.py` 硬编码 `FUA=1` | `RamBlock@847e720` 默认 `write_cached`（`FUA=0`） | **`v95+` 已落地** |
| **UFS 并发读 (`readv`)** | `ShengUfs r64` 单槽 `512 KiB` 无 `native_ufs_store_readv` | `nuwa` 4 槽 `readv`（省 `~21 s`）；`fuxi` 多槽 IRQ | 需独立升级 UFS 传输层 |
| **后台守护进程 (`lite_jobs`)** | 仅禁用 19 个 job | `j716f`/`nuwa`/`fuxi` 禁用 40+ 重负载 job | **已落地**（`v107` 新增 `com.apple.gpsd`） |
| **LaunchServices `.csstore`** | 每次开机全删 | `j716f`/`fuxi` 保留系统 `.csstore` | **已落地**（`drop_sys=0`） |

## 4. 硬件看门狗与死锁现场留存

- `sm8250-xiaomi-enuma.dtb` 启用 `/soc/qcom,wdt@17c10000`（`enuma-hw-wdog=1`），硬死锁自动热复位回 `fastboot`。
- `EnumaLastHangCore.h` v2（`0xB03E0000`，`0xF000 B`）+ `EnumaCpuTraceCore.h`（`0xB03EF000`，`4 KiB` 无锁每核 `PC/LR/thread/IPI` 快照）+ `debug-object.py` panic 字符串快照，杜绝缓存属性别名并支持 `COM4` 读回上一轮死锁/panic 现场。

## 5. `v107`/`v108b` 同底座 `NativeMetal` vs `AdrenoMetal` A/B 与 Patch `0014` 二分

相同 `v107` A77 内核（`armcpu-edge=1`、`1536×2458`、`wallpaper-freeze=1`、`ab_fps.py` 三场景各 11.4 s）：

| 场景 | 指标 | `v107 Native P0013` | `v108 Native (P1+P2+P3)` | **`v108b Native (P1+P2)`** | `v107 AdrenoMetal` |
| --- | --- | ---: | ---: | ---: | ---: |
| **桌面第 1↔2 页 10×** | `avg / p50 / p95` | `76.2 fps / 8.58 / 18.42 ms` | `81.1 fps / 8.34 / 19.69 ms` | **`80.6 fps / 8.50 / 18.24 ms`** | `83.9 fps / 8.42 / 17.16 ms` |
| | `jank8 / 16 / 33` | `149 / 50 / 10` | `151 / 37 / 7` | **`153 / 41 / 7`（`jank33 -30%`）** | `155 / 39 / 4` |
| | `sub19 / wait6` | `602 / 602` | `675 / 675` | **`594 / 594`（少 4.9× `wait6`）** | `598 / 2944` |
| **设置左侧栏 10×** | `avg / p50 / p95 / p99` | `103.4 fps / 9.04 / 14.70 / 17.32 ms` | `92.1–93.8 fps / 9.69–9.93 / 16.86 / 23.75 ms` | **`102.7 fps / 9.10 / 16.13 / 17.26 ms`** | `109.7 fps / 8.33 / 16.44 / 17.49 ms` |
| | `low1 / jank8/16/33` | `29.1 fps / 246 / 9 / 1` | `29.8–32.9 / 255 / 16 / 1` | **`39.9 fps (+37%) / 242 / 9 / 0`** | `23.6 fps / 125 / 10 / 2` |
| **设置右侧详情 10×** | `avg / p50 / p99 / low1` | `86.8 fps / 8.78 / 49.50 / 18.3` | `72.9–83.2 / 8.92 / 50.05 / 14.0` | **`85.1 fps / 8.58 / 42.08 / 19.9`** | `84.4 fps / 8.34 / 49.81 / 13.8` |

- **负一屏模糊页单测（`v107 AdrenoMetal`）**：`119.6 fps / p50=8.33 ms / p95=8.76 ms / p99=9.08 ms / jank16/33=0/0`（注：`AdrenoMetal` 使用旧版 `v84` addon，缺少 `bt-sbin`/`locationd` shim，期间存在 `CRASH=75`）。
- **Patch `0014`（`patches/native-metal/0014-a650-perf-ws-offload-inline-sched-fast-prologue.diff`，`v108b` 在线运行，`SHA256 7DA120C9…`）**：
  - **保留 P1**：`nm_v2_init_ca_pacing_from_bootargs` 放开 `backboardd`（`nextWakeupTime` 仍由 `ca-free-wakeup=1` 控制），记录实际渲染线程 ID 解锁 `_rtSubmitExecutor` 双核提交；`isWs && completionQueue==nil` 时内联执行 `scheduledHandlers`。
  - **保留 P2**：A650 第 0 段恢复 `fast_prologue`；`emit_a740_safe_uche_invalidate()` 移除 `is_a6xx()`（省掉 4-dword `CACHE_FLUSH_TS` + `CP_WAIT_MEM_WRITES`）。
  - **已舍弃 P3**：二分实证修改 Rust `metal-plan` A650 GMEM（`896 KiB / 1024×1024`）会让设置侧边栏退化 `-9.6 fps`（`103.4→93.8 fps`、`FENCE b[2..5]` 从 `128` 暴增至 `3721`）。
- **剩余与 `AdrenoMetal` `p50=8.33 ms / jank8=125` 的差距来源**：`NativeMetal` 尚未实现 A650 **UBWC 4.0** Stage 2 直扫 `IOSurface` 压缩、以及 `air-cache.nmpack` 仍仅含 `462` 个启动 shader（可扩展至 `750+`）。

## 6. `v109`（A650 UBWC 4.0 Stage 1）与 `v110`（`wallpaper-freeze=1`）实机验收

- **硬件事实纠正**：经 `enuma` `.dts`、`a6xx_gpu.c`、`freedreno_devices.py` 与 `EnumaA650HwInit.c` 交叉验证，**SM8250-AC Adreno 650（`0x06050002`, `a6xx_gen3`）是硬件 `UBWC 4.0`**（`ubwc_version=4`, `highest_bank_bit=16`, `macrotile_mode=1`, `ubwc_swizzle=0x6`），并非 UBWC 3.0；内核 `EnumaGpuStage1.cpp:1541-1544` 与 `EnumaA650HwInit.c` 无需修改。
- **`Patch 0015`（[0015-a650-ubwc4-stage1-rb-render-cntl-tileall-fche.diff](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/patches/native-metal/0015-a650-ubwc4-stage1-rb-render-cntl-tileall-fche.diff)）**：修复 3 项 Gen6 vs Gen7 必炸差异（`RB_RENDER_CNTL` `FLAG_MRTS/FLAG_DEPTH`、`A6XX_TEX_MEMOBJ_3_TILE_ALL`、`allow_a740_ubwc_uche` 非相干 `TEX_FCHE` 失效），**`v109` 首启 100% 锐利零花屏（`GPU_REC n=0`, `fsr=0x400`, `rbbm=0x1`, `CRASH=2`）**。
- **`Patch 0016`（[0016-a650-wallpaper-freeze-ubwc-optin.diff](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/patches/native-metal/0016-a650-wallpaper-freeze-ubwc-optin.diff)）**：完整保留 UBWC 4.0 代码并改为 `NATIVE_METAL_ENABLE_A650_UBWC=1` opt-in，同时补齐 `wallpaper-freeze=1`（`*Poster*` 首 8 帧后停止后台 GPU 提交，对齐 `AdrenoMetal`）。

| 场景（11.4 s） | 指标 | `v108b (P14 P1+P2)` | `v111 (+P17)` | `v112 (DPU 6.0 UBWC 4.0 + P18)` | **`v114 (+P19 RenderBox/LUN4 ADSP/Audio/Loc/TZ)`** | `v107 AdrenoMetal` |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| **桌面第 1↔2 页 10×** | `avg / p50 / p95` | `80.6 / 8.50 / 18.24` | `66.7 / 9.73 / 32.21` | `71.8 / 8.72 / 24.82` | **`76.5 / 8.66 / 24.84`**（`dFlips=740`, `jank16/33=33/10`） | `83.9 / 8.42 / 17.16` |
| **设置左侧栏 10×** | `avg / p50 / low1 / jank33` | `102.7 / 9.10 / 39.9 / 0` | `95.1 / 9.51 / 33.2 / 1` | **`111.7 / 8.35 / 51.0 / 0`**（`dFlips=1289`） | **`110.1 / 8.34 / 29.8 / 1`**（`p95=16.35ms`, **`dFlips=1312`**, `jank8/16=131/8`） | `109.7 / 8.33 / 23.6 / 2` |
| **设置右侧详情 10×** | `avg / p50 / p99` | `85.1 / 8.58 / 42.08` | `77.2 / 8.77 / 49.96` | **`86.9 / 8.41 / 49.30`** | **`86.6 / 8.41 / 49.30`**（`jank8/16/33=153/35/7`） | `84.4 / 8.34 / 49.81` |

- **实测结论与 `v114` 汇总**：
  1. **体积瘦身（Task 1）**：移除 `firmware/adsp/adsp.mbn`（改为从 UFS LUN 4 `modem_a`/`modem_b` 只读加载 `adsp.mdt`+`.bNN`，`J716fFat16` 单测 PASS）并保留无损 `J120{,-Dark}.png` 壁纸（`v113` 曾试 JPEG 致壁纸偏色已回退），`gpuaddon-nativemetal.bin` **`37.84 → 29.12 MiB`（`-8.72 MiB`）**，`boot-v114-wave2.img` **`182,546,432 B`（`174.09 MiB`，`-16.00 MiB` vs `v112`，`17.91 MiB` 余量）**。
  2. **定位入口与自动时区（Task 2）**：合入 `PUI_LOCATION_AVAIL_TEXT_FIXUP`（`dyld_shared_cache_arm64.27,50ece5c`）绕过 `CommCenter` XPC 错误对「定位服务」行的隐藏；补齐 `/private/var/db/timed` (`266:266`)、`/private/var/db/timezone` 与 `/private/var/root/Library/Preferences/com.apple.locationd.plist` (`0:0`)。
  3. **负一屏小组件（Task 4）**：合入 `Patch 0019`（[0019-renderbox-withhold-apple3.diff](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/patches/native-metal/0019-renderbox-withhold-apple3.diff)，对 `RenderBox.framework` 隐藏 `MTLGPUFamilyApple3` 与 `iOS_GPUFamily3_v1..v4`），升级 `.enuma-widgets-v3`（仅轮转 `com.apple.chronod`），放开 `com.apple.siriactionsd`；实机 `WidgetRenderer`/`chronod` 0 崩溃。
  4. **Safari Bing（Task 5）**：`v113` 实机点击 Safari 静置 15s 确认 `WebKit`/`Safari` **0 崩溃**、`GPU st=10 / GPU_REC n=0 / fsr=0x400`。
  5. **8×CS35L41 音频破音（Task 6）**：数字上限降为 `-4.0 dBFS`（`20675`），接入 Q14 2 阶 Butterworth 分频（低音 200 Hz HPF + 2.8 kHz LPF；高音 2.4 kHz HPF `-3 dB`），Q6ASM 扩至 `16×8 KiB`（`170.7 ms`），`Cs35l41Amp.c` 补写 `8.0V` 升压、`VPBR` 与 `DIG_VOL` 软斜坡；主机单测 `wf_clip=0 tw_clip=0` PASS，实机 ADSP `LUN4` 加载与 `8/8` 功放全绿。
  6. **性能对比**：`v114` 设置左侧栏全段 **`dFlips=1312`（`≈114.7 fps`，历史新高）**、`FRAMETIME 110.1 fps / p50=8.34 ms / jank16/33=8/1`（超越 `v107 AdrenoMetal`），设置右侧详情 **`86.6 fps / p50=8.41 ms`**，`LOCKSCREEN_READY +116.2 s`，`GPU_REC n=0`，`CRASH=2`。
