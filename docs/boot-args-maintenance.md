# `enuma` Boot Arguments 维护指南 (`#73`)

> 适用于 `UniXNU-enuma`（`main` 分支，Xiaomi Pad 5 Pro 5G / SM8250-AC，iPadOS 17.7.11 `21H461`，`4 KiB` 页）。

## 为什么要瘦身 `BOOT_ARGS`

`#73` 之前，`profiles/enuma/boot_args.json` 命令行包含 53 项（约 `966–978 B`），既臃肿又难区分用户态可见项、构建门禁项与纯内核开关。

XNU `pexpert/gen/bootargs.c`（经 `patches/xnu/enuma-builtin-boot-args.patch` 扩展）里：
- **`PE_parse_boot_argn()` / `PE_parse_boot_arg_str()`** 查询 **命令行 (`PE_boot_args()`)**，未命中时回退至 **`PE_builtin_boot_args[]`**，**不会**查询 ADT `/defaults`。
- **ADT `/defaults`**（`configs/enuma_ufs_boot.toml` `[adt.defaults.u32]`）仅服务于 **`PE_get_default()` / `IODTGetDefault()`**。

将纯 `PE_parse_boot_argn()` 开关迁入 **`package/power/EnumaBuiltinBootArgs.c` 的 `PE_builtin_boot_args[]`** 后，命令行长度压至 **`<= 300 B`**（perf 实测 **`164 B`**，含 `-v serial=3` 为 **`177 B`**），且**零修改只读上游仓**。

## 四层解析优先级

1. **Tier 1 — 命令行**（`profiles/enuma/boot_args.json` → `unixnu.toml` `args`）：最高优先级，可随时覆盖以下所有层；同时是用户态 `sysctlbyname("kern.bootargs")` 唯一可见层。
2. **Tier 2 — 内核内建默认**（`package/power/EnumaBuiltinBootArgs.c` `PE_builtin_boot_args[]`）：仅 `PE_parse_boot_argn()` / `PE_parse_boot_arg_str()` 在命令行未给出时回退读取。
3. **Tier 3 — ADT `/defaults`**（`configs/enuma_ufs_boot.toml` `[adt.defaults.u32]`，写入 `kernel.macho.adt`）：仅 `PE_get_default()` / `IODTGetDefault()` 读取。
4. **Tier 4 — 驱动/内核代码默认值**：新建 `package/` 开关优先采用 `opt-out` 默认开启。

> 临时覆盖示例：若要单次将 `vm_compressor` 切回 `2` 或关闭 `enuma-cpufreq`，只需在命令行追加 `vm_compressor=2` 或 `enuma-cpufreq=0`，即可覆盖 `PE_builtin_boot_args[]`。

## Tier 1：必须保留在命令行的参数（`perf = 164 B`，硬预算 `<= 300 B`）

| 参数 | 值 | 消费方 | 必须保留原因 |
| --- | --- | --- | --- |
| `-v` | flag | XNU 早启（perf 构建自动剔除） | 调试串口日志开关 |
| `serial` | `3` | XNU 早启（perf 构建自动剔除） | 调试串口输出路由 |
| `native-ufs-root` | `1` | XNU / `unixnu/payload.py` | 打包脚本根挂载守卫 |
| `sheng-pmgr` | `2` | `unixnu/payload.py` | 打包脚本硬检查（`values.get('sheng-pmgr') == ['2']`） |
| `amfi_get_out_of_my_way` | `1` | AMFI | 极早签名旁路标志 |
| `sheng-lite` | `1` | `BootProgress` / 单测守卫 | 精简守护进程策略（`test_enuma_arkv_package.py` 硬查） |
| `-no_corpses` | flag | XNU 崩溃处理 | 极早裸布尔标志 |
| `-no_slto_panic` | flag | XNU 自旋锁超时 | 极早裸布尔标志 |
| `enuma-gpu` | `1` | GPU 驱动 / 单测守卫 | Adreno 650 启用（`test_enuma_arkv_package.py` 硬查） |
| `sheng-data-persist` | `2` | Data 卷持久化 / 单测守卫 | `test_enuma_arkv_package.py` 硬查 |
| `wallpaper-freeze` | `1` | 用户态 `kern.bootargs` | 冻结壁纸降低空闲开销 |
| `ca-free-wakeup` | `1` | 用户态 `NativeAdrenoMetalV2` | `nextWakeupTime` 早唤醒 hook |

## Tier 2：`package/power/EnumaBuiltinBootArgs.c` `PE_builtin_boot_args[]`

| 分组 | 键与默认值 | 说明 |
| --- | --- | --- |
| PMGR / 离线显示 | `pmgr=2`、`offline-mobile-graphics-load=1`、`offline-legacy-register=1`、`offline-legacy-phase=4`、`offline-legacy-gop=1`、`offline-legacy-pm=1`、`offline-legacy-validate=1`、`offline-legacy-transfer=1`、`offline-legacy-cpu-present=1` | `ShengPlatformPower.cpp:85` 仍读取 `pmgr=`；离线显示 8 项已长期稳定 |
| DPU / VSync / 安全 | `sheng-vsync=120`、`sheng-vsync-fixed=1`、`sheng-fb-gpu=1`、`sheng-dpu-scanout=2`、`sheng-aks=1`、`sheng-disable-watchdogd=1` | DPU 直扫与系统策略 |
| 内核 / CPU / 调度 | `ml-timeout-lock-panic-scale=40`、`kt_fixed_zones=120`、`use_contiguous_hint=0`、`sheng-no-lc=1`、`enuma-cpufreq=2`、`sheng-staged-apps=1`、`sheng-touch-hid=1`、`dk=0`、`sheng-smp=1`、`armcpu-self-ipi=1`、`armcpu-edge=1`、`armcpu-psci-idle=1`、`boot-progress=2` | 8 核调度、DVFS、触控与 PSCI |
| 外设 / 内存 / 调试 | `gpu-bo-contig=64`、`enuma-usb-cdc=1`、`enuma-usb-pc-icl-ma=1500`、`enuma-wifi=1`、`enuma-bt=1`、`enuma-camera=2`、`sheng-data-auto-init=1`、`sched_preemption_disable_debug_mode=0`、`interrupt-masked-debug-mode=0`、`validation_disables=0x11060`、`vm_compressor=4` | `enuma-baseband` 严禁在此设为 `1`（主线默认 `0`） |

## 已直接删除的冗余项

- `armcpu-spi-ipi=0`（与代码默认一致，且单测禁止 `armcpu-spi-ipi=1`）
- `dpu-ubwc=1`（与代码默认一致）

## Tier 3：`configs/enuma_ufs_boot.toml` `[adt.defaults.u32]`

仅放 `PE_get_default()` 真正消费的平台键（不放 `PE_parse_boot_argn()` 开关）。

## 新增参数准入规则

1. 稳定本方驱动优先采用 **代码默认 (`opt-out`)**，不新增 boot-arg。
2. 仅内核态 `PE_parse_boot_argn()` 消费的默认开关：放 `package/power/EnumaBuiltinBootArgs.c` `PE_builtin_boot_args[]`（严禁重复键，严禁默认启用 `enuma-baseband=1`）。
3. 仅 `PE_get_default()` 消费的平台键：放 `configs/enuma_ufs_boot.toml` `[adt.defaults.u32]`。
4. 仅满足用户态 `kern.bootargs` 读取、极早裸标志或打包硬门禁之一才可进入 `profiles/enuma/boot_args.json`，并须通过 `scripts/tests/test_enuma_boot_args_budget.py`（`<= 300 B`）。
5. 严禁将序列号、凭证、MAC/SSID 或隐私数据写入启动参数。
