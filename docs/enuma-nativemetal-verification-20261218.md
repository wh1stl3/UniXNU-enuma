# enuma (`SM8250-AC` / Adreno 650 / iPadOS 17.7.11 `21H461`) `NativeMetal` 迁移里程碑报告（Stage 0–2 完成，Stage 3 待实机回 `fastboot`）

- **日期**：2026-12-18
- **稳定常驻基线（未覆盖）**：`UniXNU-enuma@52fa176`（`AdrenoMetal@bfb49d4` + Turnip，`.cache/firmware/adreno/gpuaddon.bin` 保持只读不动，`boot_a` 保持 `52fa176`）
- **独立测试产物（`ENUMA_METAL_BACKEND=native`）**：
  - `.cache/firmware/adreno/gpuaddon-nativemetal.bin`（`21,618,504 B`，较原 `gpuaddon.bin` 27,247,504 B 瘦身 **5.63 MiB**，零 Vulkan / 零 Turnip / 零 `metal2vulkan` / 零 `libLLVM`）
  - `.cache/firmware/adreno/owner-trust-nativemetal.bundle`（`61,608 B`，追加 4 KiB 页签名 `CDHash=051c195aebe8fca875885431e4bc6df875ddefdc`）
  - 完整保留 `EnumaAudio.driver`、`adsp.mbn`、`unixnu-wpa_supplicant 2.12`、`launchd.plist` 叠加层、`ipados17-21H461.primelist` 与全部既有 CDHash
  - 全部补丁与测试沉淀至 `patches/native-metal/`

---

## Stage 0：架构与差距审计（PASS）
- 详见 [enuma-nativemetal-a650-plan-20261218.md](enuma-nativemetal-a650-plan-20261218.md)。
- 锁定来源：
  - `UniXNU/NativeMetal@677cdbb`（`BSD-2-Clause-Patent`）
  - `cyjin-yl/NativeMetal@29d42d6`（`codex/a650-offline-compiler-20261211`）
  - `FoXLinne/NativeMetal@4462109`（`port/marble-a725-ios18`，复用 `f3cfc3e` / `05b23e9` iOS 适配）
  - Mesa Freedreno pinned `85fda3b36405bcaea8bffc64aa4f2651dc90770d`（`freedreno_devices.py` `GPUId(650)` + `a6xx_gen3`、`a6xx.xml`）
- 自动化扫描精确锁定 A650（Gen6 BR-only）vs A740（Gen7）全部差异：121 个可自动切 `A6XX` 偏移的宏、232 个 `a6xx.xml` A7XX 专属寄存器偏移（`a650_reg_guard.hpp`）、5 个 A7XX 专属 CP 包与 7 个 A7XX `vgt_event_type` 映射（特别捕获 `LRZ_CACHE_INVALIDATE=40` 在 A6xx 上是 `BLIT_OP_COPY_2D` 的致命陷阱，以及 `SP_UPDATE_CNTL` 5-bit `0x1F` vs 8-bit `0xFF` 掩码差异）。

---

## Stage 1：A650 `ir3` 编译器 + `21H461` 真实系统 `.metallib` 离线门禁（PASS）
- 在 `macos-vm` 基于 pinned Mesa `85fda3b3` 构建 host `libnir.a` + `libfreedreno_ir3.a` + `ir3-disasm`（40s），合入 `cyjin-a650@29d42d6` 并放开 A650 `nm_air_link_vs_fs`。
- 离线合成单测 `test_a650_offline` + 独立 Mesa `ir3-disasm -c 06050002` 解码：**4/4 PASS**（`a650_compute`、`a650_half_fma` 含 `mad.f16`、`a650_subgroup` 含 `shfl.xor.u32`、`a650_fragment`）。
- 从 `21H461` 真实镜像（`out/userdata-root/shngroot/root-components.img`）直出 **7 个核心系统 `.metallib`** 批量运行 `nm_air_precompile --chip a650`：

| `21H461` 系统 `.metallib` | 入口数 | A650 IR3 PASS | Fail | 通过率 | 说明 |
| --- | ---: | ---: | ---: | ---: | --- |
| `AppleMetalGLRenderer.bundle/default.metallib` | 274 | **274** | 0 | **100.0%** | 62,464 B IR3 |
| `CoreImage.framework/coreui_archive.metallib` | 10 | **10** | 0 | **100.0%** | 17,152 B IR3 |
| `MediaCoreUI.framework/default.metallib` | 12 | **12** | 0 | **100.0%** | 6,656 B IR3 |
| `QuartzCore.framework/default.metallib`（9.2 MB fat） | 167 | **156** | 11 | **93.4%** | 110,208 B IR3；11 例全为 Apple TBDR `imageblock`（非 Apple GPU 不走该路径） |
| `RenderBox.framework/default.metallib` | 55 | **51** | 4 | **92.7%** | 80,768 B IR3；4 例全为运行期 `linkedFunctions` 引用（非缺失 AIR 算子） |
| `CoreImage.framework/CoreImage.metallib` | 0 (73 vis) | — | 0 | **100%** | 仅 visible library 函数 |
| `CoreUI.framework/default.metallib` | 0 (17 vis) | — | 0 | **100%** | 仅 visible library 函数 |
| **有效系统入口合计** | **503** | **503** | **0** | **100.0%** | 462 个 `.nmir3` 缓存项全带 `chip_id=0x06050002` |

---

## Stage 2：独立 `pm4-a650` 后端 + `21H461` 前端 ABI + 4 KiB 签名打包（PASS）
1. **Schema / Rust 侧**（`patches/native-metal/0001-enuma-a650-air-schema-rust.patch`）：
   - 注册 `ADRENO650_CHIP_ID = 0x0605_0002`、`ADRENO650_GMEM_BYTES = 1 MiB`、`ADRENO650_UBWC_VERSION = 3`；
   - A650 默认关闭 `UBWC_APPROVED_BY_BACKEND`（避免 UBWC3/4 失配），保留 `enuma-gpu-owned-coherent=0`（`owned_is_coherent() == false`）与 Method 19 自动回退；
   - 主机 `cargo test`: `native-metal-schema` **4/4 PASS**、`backend-xnu-adreno` **22/22 PASS**。
2. **独立 `cpp/pm4-a650/`（Gen6 BR-only）后端**：
   - 121 个共享寄存器宏切换 `A6XX`（`SP_UPDATE_CNTL=0xbb08` 5-bit `0x1F` 掩码、`SP_CS_NDRANGE_0=0xb990`）；
   - `emit_pkt7` 强制剔除 `CP_THREAD_CONTROL` / `CP_BV_BR_COUNT_OPS` / `CP_CCHE_INVALIDATE` / `CP_WAIT_TIMESTAMP` / `CP_MODIFY_TIMESTAMP`，并将 `CP_EVENT_WRITE7` 精确翻译为 Gen6 `CP_EVENT_WRITE` + A650 `vgt_event_type`；
   - `emit_pkt4` / `emit_reg32` / `emit_reg64` 接入 `a650_reg_guard.hpp` 拦截全部 232 个 A7XX 专属寄存器；
   - `ensure_a740_3d_static_init` 注入 Mesa `GPUId(650)` 精确 `raw_magic_regs` 与 1 MiB / 3-CCU `RB_CCU_CNTL`；
   - 主机 ASan+UBSan 单测 `pm4_a650_test`：**PASS**（`words=238 pkt4=107 pkt7=10 forbidden_pkt7=0 forbidden_regs=0 forbidden_events=0`）。
3. **`macos-vm` 交叉编译与 4 KiB 签名**：
   - `libnative_metal_v2_ffi.a`（`aarch64-apple-ios` release, 21 MB）+ `libpm4_a650.a`（4.0 MB）+ `libair_to_nir.a`（27 MB）+ `NativeAdrenoMetalV2.mm`（含 `FoXLinne` `f3cfc3e`/`05b23e9` 与 `ios165_metal_compat.h`）链接为 `NativeAdrenoMetal.bundle`（15 MB，`Page size=4096`，`CDHash=051c195aebe8fca875885431e4bc6df875ddefdc`）；
   - `profiles/enuma/package.py` 新增 `ENUMA_METAL_BACKEND=native|adreno`（默认 `adreno`），生成独立 `out/boot-nativemetal-a650.img`（`179 MiB`，SHA-256 `23352df12f6362810c55896f7876ad8e6b0d84ef18de0a881ad3c92517af61bf`）。

---

## Stage 3：实机 `fastboot boot` L1–L3 验收状态（PENDING — 等待 `d0fd0840` 回到 `fastboot`）
- 当前 `d0fd0840` 停留在上一轮有值守关机测试的旧内核静默转圈态（`COM4` 与 `fastboot -s d0fd0840` 均离线；`boot_a` 仍完整保持 `52fa176` 稳定基线）。
- **用户将 `d0fd0840` 长按电源键强制重启回 `fastboot` 后，立刻执行**：
  1. `fastboot -s d0fd0840 getvar product`（确认 `enuma`）
  2. `fastboot -s d0fd0840 boot out/boot-nativemetal-a650.img`（仅临时启动，**绝不先刷 `boot_a`**）
  3. 逐级采集 COM4 门禁：
     - **L1**：`GPU_REC n=0`、`fsr=0x400`、`coh=0xf`、无 CP hang / 无 SMMU fault
     - **L2**：`backboardd` + `SpringBoard` 进锁屏、`flips >= 15`、DPU `snap` PNG 检查无花屏/黑斑/色偏
     - **L3**：10× 自动化滑动 A/B（`Avg >= 95 FPS / P50 <= 9.5 ms / jank33=0`）、Wired/BO 显存对比、Wi-Fi/Audio/UFS/`MEM 7166 MiB`/`PSCI mode=2`/120Hz `standby` 全栈零回归
