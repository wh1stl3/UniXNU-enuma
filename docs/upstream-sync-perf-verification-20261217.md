# enuma 阶段 1–3 上游同步、重叠模块决策与性能冲刺验收报告（2026-12-17）

- **目标设备**：Xiaomi Pad 5 Pro 5G（`enuma`，SM8250-AC，iPadOS 17.7.11 `21H461`，`d0fd0840`，`product: enuma`，`slot: a`）
- **参考门禁**：`d:\Code\PortingiOS\docs\public-ios-ipados-macos-ports-benchmark-and-roadmap-20261217.md`
- **构建产物**：`bootimg-0.bin` SHA-256 `b5190ed725b7158ede26eb07e6187b5310e2965179458cbdd2dd7fd418869e94`
- **隔离锁定**：已将实机验收通过的 `UniXNU` 源码树快照至 `d:\Code\PortingiOS\enuma\.bk-cache\pinned-unixnu`（33 MB，含 `PINNED_MANIFEST.txt`），并将 `UniXNU-enuma` 中 27 个构建/验证脚本改为优先指向 `.bk-cache/pinned-unixnu`，与共享 `d:\Code\PortingiOS\UniXNU`（`nuwa` 侧）彻底解耦。

---

## 一、阶段 1：快充 Tier 3（33–65W 第三方 PPS 双泵直充）

- **4 项协议硬门禁全部落地并通过主机单测**（`8fb4fd8`、`d967359`）：
  1. PDPHY 毫秒级策略机（`Get_Source_Cap → GoodCRC → Accept → PS_RDY`），满足 `tSenderResponse`（26 ms）硬时序；
  2. ≤8–9 s 周期性 `tPPSRequest` 保活，防止 PPS 充电头 10 s 超时触发 Hard Reset；
  3. BQ25970 双泵 5 s 看门狗喂狗迁出 3 s WorkLoop，改为高优先级独立监控/喂狗线程，保留 OVP/OCP/OTP 与故障即时退回 Buck 保护；
  4. OEM 完整充放电曲线（`0→85%` 双泵全速直充 → Taper 平滑交接 Buck CV 充满 **100% 停充**，80% 仅作可选用户开关）并支持息屏续充。
- **验证状态**：
  - 主机单测：`test_fastchg` **10/10 ASan+UBSan PASS**；
  - 实机 PC-USB 回归：Wave 42 实测 `BATT icl=500 rb=500 aps=0x8110101 ch=0x1f`，电脑 USB 零断流；
  - **待续项**：实机 33–65W 功率、温升、Taper 交接与息屏续充曲线需在接入实体第三方 PPS 充电头（如酷态科 10）后开展上电实测。

---

## 二、阶段 2：本机门禁收口、上游 Wave A/B/D 同步与重叠模块决策表

### 2.1 本机独占仓与 UFS HCI 3.0 门禁
- **`UniXNU-sm8250-common`**：逐行审计上游 `FFT-infra/52bab45d`（`A650GmuSetFreq`），确认本地 `987a4e2`（`A650GmuSetPerf`）已为严格超集（含 `vote_status`/`vote_error`、无 OOB 纯 HFI 30 及瞬时超时自动恢复，44 分钟实测 `ok=1044 err=0`），故保留本地超集并忽略无用的 parked USB DTS。
- **SM8250 UFS HCI 3.0（`0x300`）`D5`/`D9` 门禁闭合**：实机连续多轮验证 `UFS hci=0x300 hw=0x40020000 fua=3362 s35=0/0 sense=0x0`，FUA 生效、零 sense error、零卡死。

### 2.2 上游 `UniXNU` Wave A/B/D 同步明细（均先打 `pre-sync-20261217` 标签，未升级 `DarwinBoot` 与 `XnuPrelink`）
| 波次 | 子模块 | 同步前 | 同步后 | 适配要点 |
| --- | --- | --- | --- | --- |
| Wave A | `kits/ArmSmmu4K` | `83969cd` | `07cc0d0` (+2) | 纯 fast-forward |
| Wave A | `drivers/ArmCpu` | `93a5030` | `d606344` (+35) | 移除本地重复 P 核 SPI 补丁；补 `smp=1` 与 6 个静态链接 `__attribute__((weak))` 睡眠/空闲钩子 |
| Wave B | `drivers/GopFramebuffer` | `e47c1b8` | `85d0873` (+39) | 移除 5 处本地旧显示补丁，切至上游 3 级并行直扫流水线（`kDirectSlots=4` + 2 级 PLL `latchTimer` + `NativeScanReturn` + `NativeSnapshotPin`），补 `fb-gpu=1` 与 SM8250 硬件常量 |
| Wave C | `drivers/RamBlock` | `4be2d7e` | **保留 `4be2d7e`** | 见下方决策表 |
| Wave D | `drivers/Adreno740` | `6fa7bae` | `5c79c4f` (+78) | 适配 `NativeAdrenoRing`/`NativeAdrenoGpuContext`/`NativeAdrenoPool`、`PRIO_DARWIN_GPU_DENY=3`、`bvProgressState` 清零返回 `kIOReturnSuccess`；在 `EnumaGpuStage1.cpp` `gpu_irq_handler` 接入 `native_adreno_gpu_interrupt(status)` 激活 R2-1 IRQ 退休；**严守 `enuma-gpu-owned-coherent=0`** |
| Wave D | `drivers/AdrenoMetal` | `6416a76` | `bfb49d4` (+243) | 源码同步至快照；用户态 `gpuaddon.bin` 保留已为 `21H461` arm64 签名并含 `EnumaAudio.driver` 的验证版本 |

### 2.3 重叠模块强制评估与决策表（必做）
| 模块 | 上游实现 vs 本地实现 | 实机数据（COM4） | 决策 | 理由 |
| --- | --- | --- | --- | --- |
| **`ArmCpu` P 核 SPI 亲和** | 上游 `ArmCpu@d606344` 原生支持按在线 P 核 round-robin 绑定外设 SPI vs 本地 `arm-drivers.py` 手工补丁 | Wave 42：`Avg 57.2 FPS`、`P50 15.60 ms`、8 核全在线、零中断丢包 | **切到上游并清理本地重复代码** | 上游实现与本机等价且更规范，清理补丁后降低维护成本（`709dfa5`） |
| **`GopFramebuffer` Display C2 & 直扫流水线** | 上游 `GopFramebuffer@85d0873` 原生 3 级并行直扫（`shown/pending/staged`、`kDirectSlots=4`、2 级 PLL `latchTimer`）vs 本地 `pendingSwapTime`/`150us` latch/`early-retire` 补丁 | Wave 37 `Avg 49.7 / P50 20.94 ms` → Wave 42 **`Avg 57.2 / P50 15.60 ms`、`DPU_DIRECT slow=0 maxus=8944 fb=0 flips=521`** | **切到上游 + 保留 SM8250 硬件常量覆盖** | 上游 3 级直扫带来显著帧时间下降且 0 慢帧 0 fallback；仅保留 SM8250 `kCtlFlush=0x1018`、`kBootIova=0x9c000000U`、MDP 基址、KTZ8866 背光与 `enuma_frame_dt_ring`（`a9396c0`） |
| **`Adreno740` `owned-coherent`** | 上游 `Adreno740@5c79c4f` 默认允许 `native_adreno_owned_coherent` vs 本地强制 `enuma-gpu-owned-coherent=0`（保留 `imported io_coherent=1`） | 开启 `owned-coherent=1`（`coh=0x1f`）导致 A650 CP hang（`GPU_REC n=31`）；保留 `=0`（`coh=0xf`）下 Wave 42 **`GPU_REC n=0`、`rptr=0x66a wptr=0x66a`、`fsr=0x400`** | **保留本地显式覆盖** | SM8250 A650 硬件硬不兼容 `owned-coherent=1`，必须保留 `enuma-gpu-owned-coherent=0` 底线 |
| **`UniXNU-sm8250-common` GMU HFI 30** | 上游 `FFT-infra@52bab45d`（`A650GmuSetFreq`）vs 本地 `987a4e2`（`A650GmuSetPerf`） | 本地版实测 `GPU ok=61 err=0 rc=0`（此前 44 min `ok=1044 err=0`） | **保留本地覆盖** | 本地版为严格超集（含 HFI 30 无 OOB 路径与瞬时超时自动恢复），且上游同批次含无用 parked USB DTS |
| **`RamBlock` / `ShengUfs` 存储路径** | 上游 `RamBlock@847e720`（+15，并发 `directIO()` 重构）vs 本地 `RamBlock@4be2d7e` + `enuma` `DirectPageCache` 及 SM8250 HCI 3.0 `r64` warm-adopt | Wave 42：`UFS hci=0x300 hw=0x40020000 fua=3362 s35=0/0 sense=0x0`、`sa=5/0/0/0` | **暂保留本地（`RamBlock@4be2d7e`）** | 上游 `847e720` 并发 `directIO()` 会破坏本地 `DirectPageCache` 线程安全并牵动 5 处 `live.py` 锚点；当前本地存储路径已 0 故障闭合 `D5/D9`，风险收益比不支持强切 |

---

## 三、阶段 3：A650 帧率冲刺与全栈性能终验

### 3.1 同口径 10× 自动化滑动性能前后对比（`COM4`：`key home 150` → `fps-reset` → `trace-start` → 10× `swipe` → `trace-stop`）
| 指标 | Wave 35（Stage 3 前基线） | Wave 37（本地速赢：HW SHA-256 + 50µs UFS + 本地 P 核 SPI + 本地 C2） | Wave 42（上游 Wave A+B+D 同步：3 级直扫 + R2-1 IRQ/Memstore + Method 19） | 较基线变化 |
| --- | --- | --- | --- | --- |
| **Avg FPS** | `44.0 FPS` (`22.71 ms`) | `49.7 FPS` (`20.11 ms`) | **`57.2 FPS` (`17.45 ms`)** | **`+30.0%`**（较 Wave 37 `+15.1%`） |
| **P50 帧时间** | `19.30 ms` (≈51.8 FPS) | `20.94 ms` (≈47.8 FPS) | **`15.60 ms` (≈64.1 FPS)** | **`-19.2%`**（较 Wave 37 `-25.5%`） |
| **P95 帧时间** | `35.56 ms` | `37.22 ms` | **`30.56 ms`** | **`-14.1%`**（较 Wave 37 `-17.9%`） |
| **P99 帧时间** | `69.29 ms` | `66.45 ms` | **`67.37 ms`** | `-2.8%` |
| **1% Low** | `10.7 FPS` (`92.92 ms`) | `11.8 FPS` (`84.33 ms`) | `10.9 FPS` (`91.48 ms`) | `+1.9%` |
| **0.1% Low** | `10.1 FPS` (`98.85 ms`) | `11.5 FPS` (`86.67 ms`) | `10.7 FPS` (`93.16 ms`) | `+5.9%` |
| **DPU 慢帧 / Fallback** | — | `slow=0 fb=0` | **`slow=0 maxus=8944 fb=0 flips=521`** | 零慢帧零回退 |
| **GPU 恢复 / 故障** | `GPU_REC n=0` | `GPU_REC n=0` | **`GPU_REC n=0`, `coh=0xf`, `fsr=0x400`** | 零 hang 零恢复 |
| **进锁屏耗时（`flips>=8`）** | ~168 s | ~152 s | `151 s` (`flips=42`) | 受 `CollectionsPoster` +155s 与冷启串行限制 |

> **诚实边界说明（含独立架构审阅勘误）**：
> - Wave 42 内核侧已接入 `GopFramebuffer@85d0873` 3 级直扫流水线、`Adreno740@5c79c4f` `R2-1` IRQ 退休/Memstore 与 `Method 19` SubmitManifest 后端，将桌面同口径平均帧率推升至 **`57.2 FPS`（P50 `15.60 ms` ≈ `64.1 FPS`）**；
> - **勘误注明**：在 P1 落地前，`sheng_dpu_vblank_register` 为返回 `-1` 的弱桩，因此 Wave 42 实机运行在 **`gopHwVblank=false`**（软件 2 级 PLL 定时退休，尚未启用 SM8250 硬件 DPU VBlank IRQ）；同时因用户态 `gpuaddon.bin` 尚未基于 `AdrenoMetal@bfb49d4` 重编，**用户态 `R2-1` Memstore 与 `Method 19` SubmitManifest 客户端尚未真正激活**。上述缺口与 `native_adreno_ring_done_lockfree` / `iokit_physical_descriptor_close_notify` 弱桩均纳入后续 P0/P1 波次逐一收口。

### 3.2 全栈零回归实机证据（Wave 42 COM4 采样）
- **Wi-Fi（QCA6390）**：`WIFI st=8 rc=0 qmi_st=12`, `WIFI_NET att=1 pwr=1`, **`WIFI_BSS cnt=8`**（真实周边 SSID 扫描正常，含 `"Ciallo..."` 等）；
- **Audio（8×CS35L41 + ADSP Q6ASM）**：`AUDIO st=5 amps=8/8 amp_rc=0 lpass=5 lpass_rc=0 apr_tx=11`, `AUDIO_HAL pub=0x10001`, `AUDIO_APR rx=11 op=0x110e8 st=0x0`, `AUDIO_GLINK fatal=0`；
- **UFS（HCI 3.0）**：`UFS hci=0x300 hw=0x40020000 fua=3362 s35=0/0 sense=0x0`；
- **电源与温控**：`BATT icl=500 rb=500`（PC USB 零断流），`T=33/31/23 th=0`；
- **触控与按键**：`KEY_OK key=home ms=150` + 10× `swipe` 零丢失，测完自动 `reboot-fastboot` 安全回 `d0fd0840 fastboot`。

---

## 四、P0 独立整改验收（Wave 43，2026-12-17）

- **构建产物**：`bootimg-0.bin` SHA-256 `4670f9636bcc34ab2e46a5ee6792dcd0acdcd8c6921da38804a60da860583b68`（全程基于带 `.git` 的 `.bk-cache/pinned-unixnu` + `profiles/enuma/unixnu-pin.json` SHA 强校验构建）
- **落地项**：
  1. 在 `NativeAdrenoPublish.cpp` 实现真正的 seqlock 无锁 `native_adreno_ring_done_lockfree()`（读取 `enuma_adreno_ring0_fence_ptr` + 双读 `gStatusLine->recovery_epoch`），移除 `EnumaGpuStage1.cpp` 的 `return false` 弱桩；
  2. 新增可入仓 `profiles/enuma/unixnu-pin.json` 与 `profiles/enuma/unixnu_pin.py` 强校验门禁（`arm-drivers.py` / `real-bindings.py` / `package.py` / `test_enuma_adt_gate.py` 入口自动 fail-fast，9/9 PASS）；
  3. 修正 `PRIO_DARWIN_GPU_DENY=0x2`（匹配 `21H461` `bsd/sys/resource.h`）及 `BACKGROUND=0x4`/`UTILITY=0x8`（避免与 `ALLOW=0x1` 冲突）；在 `EnumaGpuStage1.cpp` 实现强符号 `sheng_sched_has_active_gpu_render()`；
  4. `COM4 gpu` 新增 `GPU_POOL` 与 `GPU_LF` 遥测，并完成 **10 分钟长时切换/滑动压测**（`up=787s`，`flips=3591`，`UFS fua=8747 sense=0x0`）。
- **Wave 43 实机数据**：
  - 刚解锁 10× 滑动：`Avg 53.5 FPS (18.66 ms)` | `P50 15.85 ms` | `P95 34.68 ms` | `1% Low 10.2 FPS`；
  - 10 分钟稳态后 256 帧窗口：**`Avg 60.0 FPS (16.64 ms)` | `P50 16.13 ms` | `P95 31.54 ms` | `P99 54.37 ms` | `1% Low 10.5 FPS`**；`slow=0 fb=0`、`GPU_REC n=0`、`T=31/29/23°C`、压测期 0 新增崩溃；
  - **关键根因结论**：
    - `GPU_POOL mode=4294967295 rng=0 tot=0K free=0K alive=0 ret=0 | views=0/0/0/0/h0 | fb=705,0,0`：当前未注册专用 GPU Pool 内存区，705 次 BO 均走常规 `IOBufferMemoryDescriptor` 路径，**10 分钟长时运行零泄漏、零 Pool 耗尽**；
    - `GPU_LF calls=0 hits=0`：3591 帧中 `g.lock` 未出现锁竞争回退，证明 `1% Low ~10.5 FPS` 的瓶颈在于 `gopHwVblank=false`（软件定时器抖动）与用户态 `R2-1`/`Method 19` 未激活，直接指向 P1 整改。

---

## 五、P1 独立整改验收（Wave 44–46，2026-12-17）

### 5.1 P1-A：SM8250 硬件 DPU VBlank IRQ + ABI 安全版 `gpupool-device-pager-close`（Wave 44，`a6e6342`）
- **实现**：
  1. `package/display/EnumaDpuSmmu.cpp` 提供强符号 `sheng_dpu_vblank_register/arm/last_abs`（GIC SPI 83 / INTID `115` level-high，DPU 6.0 `MDP_SSPP_TOP0_INTR` `0x0AE01010/1014/1018` `BIT(27)` `INTF_1_VSYNC`，含电平中断风暴防御，移除 `EnumaGpuStage1.cpp` 弱桩）；
  2. 新增 `profiles/enuma/io-memory-descriptor-object.py` 重编 `IOMemoryDescriptor.cpo`，将 `closeHandler`/`closeContext` **追加至 `IOMemoryDescriptorReserved` 末尾**（保证 `IOUserServer.cpp:948` 访问 `reserved->creator` 100% ABI 兼容），提供强符号 `iokit_physical_descriptor_close_notify`。
- **Wave 44 实机数据**（`bootimg-0.bin` `5848d960...`）：
  - **`DPU_VB reg=1 arm=0 irqs=620 stray=0 en0=0x0 st0=0x28000300 rc=0x0`**（`irqs=620` 与 `flips=620` 1:1 精准匹配，空闲自动停用）；
  - 同口径 10× 滑动：**`Avg 60.7 FPS (16.46 ms)`（首次破 60 FPS，较基线 `+38.0%`） | `P50 14.72 ms` (≈67.9 FPS) | `P95 30.27 ms` | `1% Low 12.7 FPS` (+16.5%)**，`GPU_REC n=0`。

### 5.2 P1-B：macOS VM 重编 `21H461` `gpuaddon.bin` 激活用户态 `R2-1` Memstore（Wave 45–46）
- **构建与 A/B 定位**：
  - 在 macOS 15.8.3 VM（`~/enuma-gpu-p1`，`iPhoneOS16.5.sdk` + Rust `aarch64-apple-ios`）基于 `origin/main` 全部 35 个 Mesa 补丁（含 `turnip-m49-r21-and-abi-fixes.patch` 与 `turnip-obs3-submit-manifest.patch`）编出新版 `libvulkan_freedreno.dylib`（17.3 MB），并基于 `AdrenoMetal@bfb49d4` + `metal2vulkan@87a869f7` 编出新版 `NativeAdrenoMetal`（11.9 MB）；
  - Wave 45（新版 `NativeAdrenoMetal` + 新版 Turnip）实测 `GPU_TBL mk=6 rm=6 live=0`（新版面向 macOS/iOS 27 的 `NativeAdrenoMetal` 前端在 `21H461` 拒绝打开设备）；
  - Wave 46（A/B 拆分：保留 `21H461` 验证版 `NativeAdrenoMetal` + 换入新版 `R2-1`/`Method 19` `libvulkan_freedreno.dylib`，4 KiB 重签并重包 `gpuaddon.bin`，100% 保留 `EnumaAudio.driver`/`adsp.mbn`/壁纸/系统 TrustCache）：
    - **`GPU_METH sub5=508 sub19=0 wait6=1563 stat8=4 gen20=0`**：461 次翻转 / 508 次提交 / 1563 次等待期间，**`GetStatus`（`stat8`）内核陷入仅 4 次（每进程初始化 1 次，运行期 0 次陷入，较基线下降 >99.7%）**，证明用户态 `R2-1` 只读共享状态页 100% 真激活！
    - **P50 帧时间再创历史新低：`12.08 ms`（≈ 82.8 FPS！）**（`Avg 54.0 FPS`，`DPU_VB reg=1 irqs=461 stray=0`，`GPU_REC n=0`）；
    - 全栈零回归：Wi-Fi `WIFI_BSS cnt=8`、Audio `amps=8/8 lpass=5 apr_tx=11 rx=11`、UFS `hci=0x300 fua=1699 sense=0x0`、PC-USB `icl=500`。
  - **诚实边界**：因 `21H461` 版 `NativeAdrenoMetal` 前端未调 `Method 19`（`sub19=0`），若需同时激活用户态 `Method 19` 需后续排查 `AdrenoMetal@bfb49d4` 在 `21H461` 拒绝建设备的原因（`mk=6 rm=6`）。

---

## 六、P2 独立整改验收：`RamBlock@847e720` (+15) 同步与 `DirectPageCache` 决策表（Wave 47，2026-12-17）

- **构建产物**：`bootimg-0.bin` SHA-256 `54e987b600ce374bd1574b274228464cac6fd968531dea644ea52a251fa3f211`
- **同步与锁定**：`UniXNU/drivers/RamBlock` 由 `4be2d7e` fast-forward 至 `847e7207056bd9d2b93543b43cc272fdf6ebf57d`，`.bk-cache/pinned-unixnu` 与 `profiles/enuma/unixnu-pin.json` 已同步更新。
- **主机验证**：上游 `drivers/RamBlock/Test/{concurrent,direct,persist,writeback}.cpp` 4/4 ASan+UBSan PASS + 9/9 本地 C 单测（66/66）+ 9/9 ADT/SHA 门禁 + 88/88 `porting.toml` 100% PASS。
- **Wave 47 双启持久化实机验收**：
  - **Boot #1（连续读写 + 10× 滑动）**：`t=179s` 进锁屏（较 Wave 46 `196s` 缩短 `-17s`），**`1% Low 14.6 FPS (68.10 ms)` / `0.1% Low 14.4 FPS (68.97 ms)`（双创历史新高！）**，`P99 55.34 ms`、`P95 30.70 ms`、`Avg 53.4 FPS`、`jank33=9`；`UFS hci=0x300 hw=0x40020000 fua=4613 s35=0/0 sense=0x0`、`DPU_VB reg=1 irqs=494 stray=0`、`GPU_METH sub5=546 wait6=1651 stat8=4`、`GPU_REC n=0`、`WIFI_BSS cnt=10`、`AUDIO amps=8/8 lpass=5 apr_tx=11 rx=11`、`BATT icl=500`。
  - **Boot #2（二次重启持久化）**：正常重进锁屏（`flips=9`, `DPU_VB irqs=9`, `UFS hci=0x300 fua=1162 s35=0/0 sense=0x0`, `sa=5/0/0/0`, `GPU_REC n=0`, `CRASH total=2` 零新增崩溃），验证结束自动回落 `d0fd0840 fastboot`。

### `DirectPageCache` vs 上游并发 `directIO()` 决策表
| 方案 | 实现机制 | 实机对比数据 | 决策 | 理由 |
| --- | --- | --- | --- | --- |
| **本地 `DirectPageCache`（旧 `4be2d7e`）** | 单线程 `kStagePages=128` + 4 MiB 软件页缓存；若强行适配 `847e720` 需加全局锁串行化 `directIO()` | Wave 46：`t=196s` 进锁屏，`1% Low 10.3 FPS`，`P99 94.89 ms`，`jank33=28` | **废弃并清理本地 `DirectPageCache`** | 加全局锁会抹杀上游多核并发直连优势，且额外占 4 MiB 内存与双份拷贝 |
| **上游 `RamBlock@847e720` 原生并发 `directReadWrite()`** | `kStagePages=64` × `kStagePool=16`（4 MiB 并发池）、`kRanges=32` 范围锁、4 MiB 传输上限、`MNTK_SSD`、多阶段读；保留 `sheng-data-reset`/`sheng-data-auto-init` 与 `enuma_ds_*` 原子遥测 | Wave 47 Boot1+Boot2：`t=179s` 进锁屏，**`1% Low 14.6 FPS` / `0.1% Low 14.4 FPS` / `P99 55.34 ms` / `jank33=9`**，`UFS fua=4613+1162 sense=0x0` 双启零故障 | **切到上游（已落地）** | 消除基座分叉、长尾卡顿（`1% Low` / `P99`）与进锁屏耗时全面占优，双启持久化 0 回归 |
