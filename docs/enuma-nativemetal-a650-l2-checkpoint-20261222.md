# `enuma` 零 Vulkan `NativeMetal`（Adreno 650）L2/L3 进展与回退记录（2026-12-22）

## 结论
- **按门禁保留 `AdrenoMetal` 为默认后端**（`python3 scripts/repack_nativemetal_addon.py --mode adreno` 一键回退，`gpuaddon.bin.v63-adreno.bak` + `owner-trust.bundle.v63-adreno.bak` 完整保留）。
- 本轮完成 `0007`、`0008`、`0009` 三轮 A650 硬件对齐补丁及 **`air-cache.nmpack` 462 着色器离线预热包**（`0.81 MiB`，`NMAIRPK1` 只读共享 `mmap`），将画面从 `v64/v65` **几乎全黑**推进至 `v66/v67` **Dock + 红色设置角标 + Home 条 + 蓝色 Wi-Fi 磁贴 + 白色 Wi-Fi 图标 + 太阳图标 + 4 个连接底板 + 全部暗色控制中心模块点亮**，但仍未通过 L2 门禁（圆角退化为直角方块、壁纸/App 图标/文字仍黑/缺失）。

## 版本演进与实机数据（`d0fd0840`，`fastboot boot`）

| 镜像 | 变更 | L2 画面 | FPS / 延迟 | 稳定性 |
| --- | --- | --- | --- | --- |
| `v63`（`AdrenoMetal` 基线） | Turnip Vulkan + `AdrenoMetal@bfb49d4` | 锁屏/桌面/控制中心完整 | `avg=73.1 fps`, `p50=10.75 ms`, `p95=34.01 ms`, `low1=16.6 fps`, `jank16/33=32/16` | `GPU_REC n=0` |
| `v64`（`NativeMetal` `6db8f76e`） | 零 Vulkan + `0005` + `0006` + UBWC 禁用 | 仅 CC 白色矢量图标/蓝色媒体胶囊，其余全黑 | `avg=97.8 fps`, `p50=8.34 ms`, `p95=16.16 ms`, `jank33=1`（`gpu_lvl=1`） | `GPU_REC n=0`, `fsr=0x400`, `crashes=0` |
| `v65`（`NativeMetal` `7e3fcf08`） | `+ 0007`（A650 `!has_isam_v` 禁 SSBO `isam`、`ldib` 1→372、非法 `isam (u32)` 474→0；`RB_CCU_CNTL` 三态切换；`GRAS_MODE_CNTL=0` + 9 A6xx 寄存器；禁用未对齐 B2T A2D） | 与 `v64` 基本一致 | `avg=83.8 fps`, `p50=8.48 ms`, `p95=17.09 ms`, `jank33=7`（`gpu_lvl=1`） | `GPU_REC n=0`, `fsr=0x400`, `crashes=0` |
| `v66`（`NativeMetal` `835efa53`） | `+ 0008`（A650 `CACHE_FLUSH_TS (0x04)` 替换 `A2XX-A4XX` NO-OP `0x06`；2D UI 4 KiB 尾页 scratch VA；`bit 30` HW timestamp 修复；`TILE_MAX=1024×1024`；`HLSQ_CS_BINDLESS_BASE` 镜像）+ `air-cache.nmpack`（462 shader / `0.81 MiB`） | **重大跃进**：Dock 底板/分隔线、2 个红色设置角标、Home 条、蓝色 Wi-Fi 磁贴+白图标、太阳图标、4 个连接方块、全部暗色 CC 模块底板亮起；**但圆角全变直角方块，壁纸/图标/文字仍黑** | `avg=81.6 fps`, `p50=9.47 ms`, `p95=18.64 ms`, `jank33=5`（`gpu_lvl=1`） | `GPU_REC n=0`, `fsr=0x400` |
| `v67`（`NativeMetal` `01e9f8ef`） | `+ 0009`（`CP_LOAD_STATE6(ST6_SHADER, SS6_INDIRECT)` VS/FS/CS 预加载；`VPC_UNKNOWN_9210/9211/9107` + `RB_UNKNOWN_8819..881E/88F0`；`RB_RENDER_CNTL.ccusinglecachelinesize=2`；禁用 A650 `fast_prologue`） | 与 `v66` 像素一致 | `avg=83.0 fps`, `p50=9.33 ms`, `p95=17.29 ms`, `jank33=4`（`gpu_lvl=6`） | `GPU_REC n=0`, `fsr=0x400`, `crashes=0` |

## 剩余精确症状与下轮切入点
- **精确症状**：纯色 `CALayer` 填充与 `CAShapeLayer` 矢量路径锐利清晰，但所有依赖 `bary.f` 的圆角/抗锯齿蒙版退化为**直角实心方块**（红角标、3 个专注模式白块、Wi-Fi 蓝块、Dock、媒体条），且所有纹理贴图/文字（壁纸、App 图标、角标数字 `"1"`、CC 文字与滑块）全黑/缺失。
- **已排除**：`a650_reg_guard.hpp` 误拦、UBWC 4.0、`TEX_MEMOBJ`/`TEX_SAMP` 位域、`SP_GFX/HLSQ_BINDLESS_BASE`、`SP_PS_INITIAL_TEX_LOAD_CMD`、`isam (u32)`、`CACHE_FLUSH (0x06)`、`ST6_SHADER` 预加载、`VPC_UNKNOWN_9210/9211/9107`、`fast_prologue`。
- **下轮最小 A/B 二分动作**（无需反复重编）：
  1. `NATIVE_METAL_DISABLE_PER_DRAW_SDS=1` / `NATIVE_METAL_DISABLE_FAST_SYNC=1`（排除 `CP_SET_DRAW_STATE` 执行顺序与 fast-sync 跳过）；
  2. `NATIVE_METAL_DISABLE_SS6_INDIRECT_CONSTS=1`（或对 A650 开 `load_shader_consts_via_preamble=true`，排除 345 个 FS 的 `SS6_INDIRECT` 常量上传）；
  3. 抓 1 个 `backboardd` 圆角/贴图 draw 的 `VPC_VARYING_*`、`SP_FS_CTRL_REG0` 与 `ST6_SHADER` / `bary.f` 输入寄存器实值。

## 沉淀资产
- `patches/native-metal/0005-pm4-a650-ccu-gmem-sysmem.diff`
- `patches/native-metal/0006-pm4-a650-cs-interp-inittex.diff`
- `patches/native-metal/0007-a650-isam-ccu-init-b2t.diff`
- `patches/native-metal/0008-a650-event-flush-ts-tilemax-hlsq.diff`
- `patches/native-metal/0009-a650-st6shader-vpc-rb-prologue.diff`
- `scripts/repack_nativemetal_addon.py`（支持 `--mode native|adreno` 与自动打包 `air-cache.nmpack`）
