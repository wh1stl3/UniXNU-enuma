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
| **`enuma` `v101`（当前在线）** | `21H461` / SM8250-AC | **`+22.0 s`** | **`+81.2~88.4 s`** | **`+192.8~196.8 s`** | **`535 enuma_torch` + `FigFlashlight` + `1536×2458` + `BT` + `FUA=0` + `Patch 0013` + `hw-wdog=1`** |

### A77 大核（`cpu4..7`）与 `reassertWriteCombined` 二分矩阵

| 构建 | 关键变量 | `COM4_OPEN` / `IPI` | 结果 |
| --- | --- | --- | --- |
| `v89`/`v90`/`v93` | `edge=1`, `cpufreq=2` | `26K–40K` | 死锁（无 `hw-wdog`） |
| `v95` | `edge=0`, `pcore=0xf0`, `psci=0` | `32,380` | 死锁 `t=147` |
| `v97` | `edge=0`, `pcore=0x70`（排除 `cpu7`） | `+10.0 s` / `25,800` | 死锁 → **`hw-wdog` 自动回落 `fastboot`（`+122.9 s`）** |
| `v98` | `edge=0`, `pcore=0x70`, `spi-cpu=0` | `+28.1 s` / `26,279` | 死锁 `t=234`（已补 `flips<4` 260s 超时） |
| `v100` | `edge=0`, `pcore=0`, 移除 `reassertWriteCombined` 短路 | `+24.1 s` / `1,848` | 死锁 → **`hw-wdog` 自动回落 `fastboot`（`+163.1 s`）** |
| `v102` | `edge=0`, `pcore=0x70`, `owned-coherent=1` | `+24.0 s` / `25,277`, `GPU st=5 coh=0x0` | 死锁 → **`hw-wdog` 自动回落 `fastboot`（`+137.0 s`）** |
| `v103` | `edge=1`, `cpufreq=0`, `psci=0` | 未到 `COM4_OPEN`（`LAST_HANG none`） | 死锁/硬复位 → **自动回落 `fastboot`（`+22.0 s`）** |

结论：`enuma` 上 `cpu4..6` 在 `GPU st=5` / `COM4_OPEN` 前即死锁，且 `enuma` 仍缺 `j716f` 的 `native-smp-type-clusters.patch` 两处 hunk（`.sce_steal_allowed=1`、`sched_edge_ui_bucket_stays_on_p()`）；后续提速建议优先验证 **UFS 4 槽并发 `readv`**（零 CPU 风险，参考 `nuwa` 省 `~21 s`）与同步 `j716f` 的 `sched_clutch` 补丁。

## 2. 跨仓关键差异（`enuma` vs `nuwa` / `j716f` / `fuxi` / `pdx203`）

| 维度 | `enuma` 原先状态 | 对标仓做法 | 已落地/计划 |
| --- | --- | --- | --- |
| **大核调度** | `sched init completed=0`，UI/启动线程留在 A55 小核；强开 `armcpu-edge=1` 在 `enuma` 触发 `40,153` IPI/15s 活锁死锁（`v89`/`v90`/`v93`） | `pdx203/package/CpuFreqProbe.cpp:284-289,371` 用 `sched_perfcontrol_update_recommended_cores(0xf0)` 将线程导向 A77 大核；`j716f`/`pdx203` 均不开 `armcpu-psci-idle` | **`v95` 已落地**：`recommended_cores(0xf0)` + `armcpu-psci-idle=0` + 忽略 `brightness-nits<=0`（避免虚假 `panel_off=1`） |
| **PSCI / `cpufreq` 门控** | `EnumaPowerControl` 在 `flips=4`（早于锁屏 115s）升 `mode=2`；`EnumaCpuFreq` 在 `flips=15` 关 `boot_boost` | `nuwa` 仅在真正进入锁屏后降频/休眠 | **已落地**：均抬升至 `flips >= 48`，并加 `max_util_pm < 200` 保护 |
| **UFS 写入模式** | `live.py:174` 硬编码 `false &&` 屏蔽 `native_ufs_store_write_cached`，每笔 Data/位图写强制 `WRITE(10) FUA=1`；`v92` 实测空闲持续 **`145~225 次/秒 FUA 同步写`**（`50,915 -> 353,107`） | `RamBlock@847e720` 默认 `write_cached`（`FUA=0`），`doSynchronizeCache()` 统一落盘 | **`v95` 已落地**：恢复 `native_ufs_store_write_cached`（`data && fua`） |
| **UFS 并发读 (`readv`)** | `live.py:129-131,161-164` 屏蔽 `native_ufs_store_readv`，单槽串行读 | `nuwa` 4 槽 `readv`（省 `~21 s`）；`fuxi` 多槽 IRQ | 待 `v95` 验收后按需跟进 |
| **后台守护进程 (`lite_jobs`)** | 仅禁用 19 个 job | `j716f`/`nuwa`/`fuxi` 禁用 `coreduetd`、`PerfPowerServices*`、`siri*`、`passd`、`backupd`、`mobileassetd` 等 40+ 重负载 job | **已落地**：`BootWatchdogPolicy.c` 已扩展至对标列表（`enuma-bt=1` 时放行 `bluetoothd`） |
| **LaunchServices `.csstore`** | 每次开机连 `/private/var/db/lsd` 与 `SystemDataOnly-*` 一并删除 | `j716f`/`fuxi` 保留系统 `.csstore`（仅清用户侧，后续配合 `ATTR_VOL_UUID` 实现全持久） | **已落地**：`drop_sys=0` 并跳过 `/private/var/db/lsd` |

## 3. 硬件看门狗核查（防硬死锁）

- `sm8250-xiaomi-enuma.dtb` 已核实存在 `/soc/qcom,wdt@17c10000`（`qcom,msm-watchdog`，默认 `bark=20000 ms` / `pet=15000 ms`）。
- 后续可在 `enuma-hw-wdog=1` 下复用现有 `enuma_panic_spmi_premap` 预埋 `PON_SOFT_RB_SPARE (0x8F) = 0x04`，实现全核硬死锁后自动硬件复位进入 `fastboot`。
