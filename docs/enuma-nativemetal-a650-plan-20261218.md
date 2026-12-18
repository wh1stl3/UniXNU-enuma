# enuma (`SM8250-AC` / Adreno 650 / iPadOS 17.7.11 `21H461`) `AdrenoMetal` → `UniXNU/NativeMetal` 迁移架构与差距审计（Stage 0）

- **日期**：2026-12-18
- **基线**：`UniXNU-enuma@52fa176`（`AdrenoMetal@bfb49d4` + Turnip，常驻 `boot_a` 稳定 100 FPS 基线；内核 GPU 驱动 `Adreno740@5c79c4f` Method 19 + R2-1，`enuma-gpu-owned-coherent=0` / `coh=0xf`）
- **参考源（全部只读克隆至 `enuma/.bk-cache/nativemetal-work/`）**：
  - `UniXNU/NativeMetal@677cdbb`（主线，已含 iPhoneOS SDK 守卫、`air-to-nir` v115、`pm4-a740`、`backend-xnu-adreno` Method 19/21）
  - `cyjin-yl/NativeMetal@29d42d6`（分支 `codex/a650-offline-compiler-20261211`，`NM_AIR_CHIP_ADRENO_650 = 0x06050002` 离线 Gen6 编译器）
  - `FoXLinne/NativeMetal@4462109`（分支 `port/marble-a725-ios18`，iOS/iPadOS `metallib`/GLES/IOSurface 适配参考）
  - Mesa Freedreno pinned `85fda3b36405bcaea8bffc64aa4f2651dc90770d`（与 `NativeMetal/manifests/mesa_pin.json` **逐比特一致**，`macos-vm:~/enuma-gpu-p1/.cache/mesa-work` 与 `build/mesa-tu-ios` 已就绪 iOS `arm64` `libnir.a` + `libfreedreno_ir3.a`）

---

## 1. A650（Gen6）权威硬件规格（Mesa `freedreno_devices.py` `GPUId(650)` + `a6xx_gen3`）

| 参数 | A740（Gen7，上游默认） | **A650（Gen6，enuma 目标）** | 影响 |
| --- | --- | --- | --- |
| `chip_id` | `0x43050a01` | **`0x06050002`** | `schema/rust/src/resource.rs`、`air_to_nir_cabi.h`、`pm4-a650` |
| 架构代数 | `CHIP.A7XX`（双线程 BV + BR） | **`CHIP.A6XX`（`a6xx_gen3`，单线程 BR-only）** | 严禁发 `CP_THREAD_CONTROL` / `CP_BV_BR_COUNT_OPS` |
| GMEM 容量 / 基址 | 3 MiB (`0x300000`) @ `0x01000000` | **1 MiB (`0x100000`)** @ `0x01000000` | `RB_CCU_CNTL`、`gmem` tile 布局、`tile_align_w=96, h=16` |
| `num_ccu` / `num_vsc_pipes` | 4 / 32 | **3 / 32** | `RB_CCU_CNTL` 偏移计算 |
| 寄存器 / 共享内存 / 常量 | 64 vec4 / 32 KiB / CS 512 vec4 | **64 vec4 / 32 KiB / CS 256 vec4** | `ir3_compiler` 与 `nm_air_link_vs_fs` 预算门禁 |
| `instr_cache_size` | 128 | **127**（128 会 hang） | `fd_dev_info_raw` 原生保留 |
| UBWC 版本 / bank / swizzle | UBWC 4.0 / hbb=16 / swizzle=6 | **UBWC 3.0** / hbb=16 / `has_8bpp_ubwc=false` | 初期优先线性/非 UBWC 或严格 UBWC3 编码 |
| 内存一致性铁律 | `OWNED_COHERENT=1` | **`enuma-gpu-owned-coherent=0` (`coh=0xf`)** | Owned BO 必须走非一致缓存维护；imported BO 一致 |
| Quirks | Gen7 无 | `lrz_track_quirk`, `prede_nop_quirk`, `round_robin_errata` | `ir3` 与 `pm4-a650` 遵守 Mesa `a6xx_gen3` |

### A650 静态初始化 `raw_magic_regs`（源自 Mesa `freedreno_devices.py:533-548`）
- `RB_DBG_ECO_CNTL = 0x04100000`, `RB_RBP_CNTL = 0x0`
- `PC_MODE_CNTL = 0x1f`, `PC_POWER_CNTL = 2`, `VFD_POWER_CNTL = 2`
- `TPL1_DBG_ECO_CNTL = 0x00108000`（修复 cubic filtering）
- `GRAS_DBG_ECO_CNTL = 0`, `SP_CHICKEN_BITS = 0x00001400`, `SP_DBG_ECO_CNTL = 0x01000000`
- `HLSQ_DBG_ECO_CNTL = 0`, `VPC_DBG_ECO_CNTL = 0x02000000`, `UCHE_UNKNOWN_0E12 = 0x1`

---

## 2. `ir3` 编译器链（`gpu_id=650`）现状与缺口

1. **已就绪（`cyjin-yl/NativeMetal@29d42d6`）**：
   - `NM_AIR_CHIP_ADRENO_650 (0x06050002)` 注册在 `air_to_nir_cabi.h/.cpp`；
   - 通过 `fd_dev_info_raw(&dev_id)` 验证 `fd_dev_gen == 6`，保留原生 A650 `reg_size_vec4=64`、`cs_shared_mem_size=32 KiB`、`max_const_compute=256`、`instr_cache_size=127`、Gen6 delay slot（3/6/2）与 `push_ubo_with_preamble=true`；
   - 已配 `nm_air_precompile --chip a650` 与缓存头 chip_id 隔离。
2. **Stage 1 必须补齐的缺口**：
   - **合并 `29d42d6` 至最新 `upstream@677cdbb`**（含 `air-to-nir` v115 优化与 `b182a7f` 弱符号回退）；
   - **实现 A650 `nm_air_link_vs_fs()`**：`cyjin-a650` 显式拒绝 `NM_AIR_CHIP_ADRENO_650`。A650 需：
     - 放开 `NM_AIR_CHIP_ADRENO_650` 入口；
     - 保持 `max_const_pipeline = 512`（Gen6 图形管线总常量仍为 512 vec4，单个 CS 为 256）；
     - 核查 VPC varying 排布与 `pos`/`psize`/`layer`/`viewport`/`clip_dist` sysval 槽位与 Mesa `a6xx` `tu_pipeline.cc` 对齐；
   - **真实 `21H461` 系统 `.metallib` 离线门禁**：从 `ipados17-21H461.primelist` 抽取 `QuartzCore` / `CoreUI` / `RenderBox` / `SpringBoard` 等核心 `.metallib`，用 `nm_air_precompile --chip a650` 批量编译并用 `ir3_disasm -c 06050002` 校验，补齐阻断系统合成器的 AIR/NIR op（如 `FoxLinne` `34db8df` 修复的 device writes / texture presence / branch stack）。

---

## 3. A650（Gen6）vs A740（Gen7）PM4 差异清单（精确代码审计结果）

基于对 `cpp/pm4-a740/src/*.cpp`（25,587 行）与 `a6xx.xml` / `a6xx-pack.xml.h` 的自动化扫描，差异精确收束为以下 5 类：

### 3.1 CP 数据包差异（A7xx 专属包在 A650 必须剔除或替换）
| 数据包 | `pm4-a740` 出现次数 | A650（Gen6）处理 |
| --- | --- | --- |
| `CP_EVENT_WRITE7` | 73 处（`emitter`/`gmem`/`ib_writer`/`sysmem_3d`） | **替换为 `CP_EVENT_WRITE`（opcode `0x46`）**；不含 `INC_BR_COUNT`/`INC_BV_COUNT` |
| `CP_THREAD_CONTROL` | 36 处 | **完全剔除**（A650 为单线程 BR-only，发该包直接 CP hang） |
| `CP_BV_BR_COUNT_OPS` | 6 处 | **完全剔除**（无 BV/BR 双线程计数器） |
| `CP_CCHE_INVALIDATE` | 6 处 | **完全剔除**（A650 无 CCHE，改用 `PC_CCU_INVALIDATE_COLOR`/`DEPTH` + `UCHE_INVALIDATE`） |
| `CP_SET_MARKER` | 31 处 | 保留，仅发 Gen6 合法模式（`RM6_DIRECT_RENDER`、`RM6_BIN_VISIBILITY`、`RM6_BIN_RENDER_START`、`RM6_BIN_RESOLVE`、`RM6_BIN_END_OF_DRAWS`、`RM6_BLIT2DSCALE`），禁用 A7xx 并发 binning 标记 |
| `CP_SET_DRAW_STATE` | 16 处 | 使用 A6xx `BINNING` / `GMEM` / `SYSMEM` 位，禁用 A750 并发 binning 与 `COALESCE_SDS` 特化 |
| `CP_LOAD_STATE6` / `_FRAG` / `_GEOM` | 共用 | A650 与 A740 同为 Type-7 `CP_LOAD_STATE6*`，需校验 `ST6_CONSTANTS`/`ST6_SHADER`/`ST6_IBO`/`ST6_TEX` 单位粒度 |

### 3.2 寄存器偏移重定位（181 个 `FOO(A7XX, ...)` 宏）
- Mesa 固定头文件 `a6xx-pack.xml.h` **已内置全部 `FOO(A6XX, ...)` 偏移与位域**：
  - 例如 `SP_CS_NDRANGE_0(A6XX, ...)` 自动生成 `0xb990`（原 HLSQ 地址，A7XX 为 `0xa9d4`）；
  - `SP_UPDATE_CNTL(A6XX, ...)` 自动生成 `0xbb08`（A7XX 为 `0xab1f`）；
  - `SP_PS_CONST_CONFIG`、`SP_VS_CONST_CONFIG`、`SP_BINDLESS_BASE`、`VPC_*`、`PC_*`、`GRAS_*`、`RB_*`、`TPL1_*` 均通过 `A6XX` 模板/宏参数自动映射。

### 3.3 A7xx 专属寄存器（A650 不存在，必须剔除或映射到 Gen6 等价寄存器）
- **明确无 A6XX 定义（须在 `pm4-a650` 中删除/替换）**：
  - `REG_A7XX_SP_UNKNOWN_0CE2`、`REG_A7XX_UCHE_UNKNOWN_0E10`、`REG_A7XX_VSC_UNKNOWN_0D08`
  - `A7XX_PC_PERFCTR_PC_SEL` / `A7XX_VFD_PERFCTR_VFD_SEL` / `A7XX_VPC_PERFCTR_VPC_SEL`
  - `VPC_PC_CNTL`（A650 仅写 `PC_CNTL`）
  - `VPC_VS_SIV_CNTL_V2` / `VPC_RAST_STREAM_CNTL_V2` / `VPC_VS_CLIP_CULL_CNTL_V2`（A650 仅写非 `_V2` 版本）
  - `GRAS_LRZ_CNTL2` / `RB_LRZ_CNTL2` / `GRAS_LRZ_QUALITY_LOOKUP_TABLE_REG` / `GRAS_QUALITY_BUFFER_*`
  - `GRAS_VRS_CONFIG` / `SP_VRS_CONFIG` / `GRAS_BIN_FOVEAT` / `RB_BIN_FOVEAT`
  - `RB_CCU_CACHE_CNTL`（A650 使用 `RB_CCU_CNTL` 按 1 MiB GMEM + `num_ccu=3` 配置）
  - `SP_CS_HYSTERESIS` / `SP_CS_VGS_CNTL` / `SP_PS_VGS_CNTL` / `SP_VS_VGS_CNTL` / `SP_HLSQ_TIMEOUT_THRESHOLD_DP`
  - `SP_UNKNOWN_AB01/AB22/AE6A/B310`、`RB_UNKNOWN_8E09/8E79`、`PC_UNKNOWN_9E24`、`VPC_UNKNOWN_CNTL`
- **A650 额外需要的 Gen6 寄存器**：
  - 上述 `freedreno_devices.py` `GPUId(650)` `raw_magic_regs`（含 `HLSQ_DBG_ECO_CNTL`、`SP_CHICKEN_BITS`、`SP_DBG_ECO_CNTL`、`UCHE_UNKNOWN_0E12`）。

### 3.4 GMEM / Sysmem 路径策略
- **L1/L2 优先走 Sysmem（Direct Render）闭环**：`CP_SET_MARKER(RM6_DIRECT_RENDER)` + `RB_RENDER_CNTL` / `GRAS_SC_CNTL` 直接渲染到系统内存（`sysmem_3d`），避开 GMEM VSC binning 复杂性，快速拿到 L1 清屏与 L2 `backboardd` 锁屏点亮；
- **L3 再按需打开 A650 1 MiB GMEM**（`tile_align_w=96, tile_align_h=16`, `num_ccu=3`, 非并发 BR-only binning）。

### 3.5 内核协议与内存一致性（`Adreno740@5c79c4f` + `enuma`）
- `rust/backend-xnu-adreno` **已原生支持 Method 19 (`SubmitManifest`, 4080 B)** 自动回退（当内核未宣告 Method 21 时自动走 Method 19）以及 `owned_is_coherent()` 检测；
- `enuma` 内核 `enuma-gpu-owned-coherent=0`（`coh=0xf`）下：`OWNED_COHERENT` 为 0，`backend-xnu-adreno` 自动走非一致缓存同步，imported IOSurface 保持硬件一致；
- 仅需在 `schema/rust/src/resource.rs`、`rust/backend-xnu-adreno`、`rust/metal-plan`、`rust/native-metal-v2-ffi` 注册 `ADRENO650_CHIP_ID = 0x0605_0002` 与 A650 硬件参数（1 MiB GMEM、UBWC3 / 线性优先）。

---

## 4. `21H461`（iPadOS 17.7.11, `arm64` 非 PAC）前端 ABI 与打包策略

1. **SDK 与架构差异**：
   - `enuma` 目标为 `-target arm64-apple-ios17.0`（非 PAC `arm64`，**无需** `RustPacBoundary.c` 或 `rust-pac-rewrite.py`）；
   - `UniXNU/NativeMetal@677cdbb` 已合入 `TARGET_OS_OSX` 守卫与 iPhoneOS SDK fallback（`d5da411`/`1a57de7`/`677cdbb`）；
   - 借鉴 `FoXLinne/NativeMetal@4462109` 的 iOS 关键修复：`f3cfc3e`（无 scheme 绝对路径 `metallib` 加载）、`e907ca7`（indirect texture heap 初始化）、`05b23e9`（`kNMV2BarrierScopeRenderTargets`）、`3ecd503`（GLES IOSurface 同步）。
   - 保持 `enuma` 现有插件入口契约：`NativeAdrenoMetal.bundle`、`CFBundleIdentifier=org.blu-sharky.NativeAdrenoMetal`、`NSPrincipalClass=NativeAdrenoMetalDevice`、`codesign --pagesize 4096`。
2. **双后端零破坏打包（`ENUMA_METAL_BACKEND=native|adreno`）**：
   - 保留 `.cache/firmware/adreno/gpuaddon.bin` 与 `owner-trust.bundle`（`AdrenoMetal@bfb49d4` 100 FPS 基线）**绝对不覆盖**；
   - 新增独立测试产物 `.cache/firmware/adreno/gpuaddon-nativemetal.bin` 与 `owner-trust-nativemetal.bundle`，完整保留 `EnumaAudio.driver`、`adsp.mbn`、`unixnu-wpa_supplicant 2.12`、`launchd.plist` 叠加层、`ipados17-21H461.primelist` 与全部有效 CDHash；
   - 在 `profiles/enuma/package.py` 通过环境变量 `ENUMA_METAL_BACKEND=native` 切换输入，默认保持 `adreno`。

---

## 5. 分阶段里程碑门禁

- **Stage 0（本文件）**：架构与差距锁定完成。
- **Stage 1**：合并 `cyjin-a650@29d42d6` 至 `upstream@677cdbb`，在 WSL/macOS 编译 `nm_air_precompile --chip a650`，对 `21H461` 真实核心 `.metallib`（`QuartzCore`/`CoreUI`/`RenderBox`/`SpringBoard`）跑离线编译 + `ir3_disasm -c 06050002` 校验，补齐 A650 `nm_air_link_vs_fs` 与阻断算子。
- **Stage 2**：新增独立 `cpp/pm4-a650` 后端（严格 BR-only、Mesa `a6xx` 校验、主机单测/快照门禁）+ `21H461` 前端 ABI + `macos-vm` 交叉编译 4 KiB 签名并打包 `gpuaddon-nativemetal.bin`，全部补丁沉淀到 `patches/native-metal/`。
- **Stage 3**：仅 `fastboot -s d0fd0840 boot` 逐级验收 L1（最小提交 `GPU_REC n=0, fsr=0x400, coh=0xf`）→ L2（锁屏 `flips>=15` + DPU `snap` PNG）→ L3（10× 滑动 A/B `Avg>=95 FPS, P50<=9.5ms, jank33=0` + 全栈零回归）；全 PASS 才刷 `boot_a`，否则保持 `boot_a` 为 `52fa176`。
