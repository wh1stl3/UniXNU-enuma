# enuma 阶段 1–3 无人值守闭环实机验收记录（2026-12-17）

- **设备**：Xiaomi Pad 5 Pro 5G（`enuma`，SM8250-AC，iPadOS 17.7.11 `21H461`，`fastboot` 序列号 `d0fd0840`，`product: enuma`，`current-slot: a`）
- **基线提交**：
  - `uefi-enuma@6be6bc2`（SMMU CB8 `0x1801` 1:1 旁路，`SILICIUM_UEFI.fd` `67e3263f…`）
  - `UniXNU-enuma@1c9c1b5`（含 Wave 35–39 全套提交：`6d39243`, `81999ce`, `daf1945`, `4226fc1`, `8fb4fd8`, `d967359`, `46ea57d`, `eebe15f`, `4a07be0`, `c4c0dc0`, `69f6b9b`, `e1b747c`, `4887fc7`, `234bb4e`, `ff93832`, `d396da6`, `4a19e0e`, `1c9c1b5`）
  - 最新备刷镜像：`out/current/bootimg-0.bin`（Wave 39 SHA-256 `6ef2b8f7fd2975e9193e0b76c6cbe7364b5a5ce934282f5b2adce686fc8f8c14`）
  - 设备收尾状态：`d0fd0840` 已通过 `COM4 reboot-fastboot` 安全停在 `fastboot`。

## 1. 阶段 1：外放音频（8×CS35L41 + Q6ASM）与 Wi-Fi（QCA6390）

### 1.1 外放音频 — 实机声学验证通过（Wave 35 `d0304b6c…`）
- **根因**：SM8250 ADSP Q6ASM DMA 访问需同时满足高 32 位 SMMU SID 标记 `(1ULL << 32)`（`c4c0dc0`，对照 Linux 6.18.54 `q6asm-dai.c` + `sm8250.dtsi`）与 `apps_smmu` SID `0x1801` 绑定至 CB8 `SCTLR.M=0` 1:1 旁路（`uefi-enuma@6be6bc2`）。
- **实机证据**：
  - `SMMU[81] smr=0x80001801 s2cr=0x00000008 cb=8 sctlr=0xe0`
  - `AUDIO_AMP_ON rc=0`（8/8 CS35L41 锁相 12.288 MHz Q6AFE BCLK & `PUP_DONE` 通过）
  - `AUDIO_PCM_ONLY rc=0 done=10`（×2 = 20/20 `ASM_DATA_EVENT_WRITE_DONE_V2 (0x10d99)` `st=0x0`，零 ADSP crash）
  - DJI Osmo Action 5 Pro 麦克风实录 FFT（`wave35_audio.wav`）：第 1 声 `rms=1169.6 / peak=3769 / g440=109.24`（对比静音底噪 `0.10`，>1000× SNR），第 2 声 `g440=11.38`（>12× SNR）；确认出声后常规运行不再自动触发测试音。

### 1.2 Wi-Fi（QCA6390）— Settings UI 真实周边 SSID 列表上屏 + OFF→ON 开关循环实机通过（Wave 41D `3379530a…`）
- **实机证据（Wave 35–41D）**：
  - `4a19e0e` + `1c9c1b5` 逐字节对齐同版本 iPadOS 17.7.11 `FuxiWifiNet.cpp`（`kev_class=6 / subclass=1`、active 信道位 `0x80`、1164B `apple80211_scan_result`、592B `apple80211_assoc_data`、`key_cipher==6` 预派生 PMK、`ASSOCIATE_RESULT=1`、移除 GET `207` 与 SET `383/470/471` 假成功桩，`test_wifi` 13/13 PASS + C++17 `static_assert` 通过）；
  - Wave 41D 全自动事件驱动 DPU `snap` 实机闭环：
    - ① 打开「设置 → Wi-Fi」，`scan=3`、`WIFI_BSS cnt=13`，DPU PNG（`wave41d_wifi_ssids.png`）清晰展示周边全部真实路由器列表（含 WPA2 锁图标与信号强度）；
    - ② 点击 Wi-Fi 开关 **关闭**（`wave41d_wifi_off.png`：`WIFI_NET att=1 pwr=0`，开关变灰、列表清空、零 panic/零挂死）；
    - ③ 再次点击 **重新打开**（`wave41d_wifi_on.png`：`WIFI_NET att=1 pwr=1 scan=6`、`WMI rx=67`、`mgmt=58`，13 个周边热点立即恢复上屏）。
- **待续**：用户输入密码连 AP / DHCP / Safari 页面加载留待人工直点验证（虚拟键盘自动化按用户指示结束）。

## 2. 阶段 2：快充 Tier 3（33–65W 第三方 PPS 双泵直充）
- **已完成代码与硬门禁（`8fb4fd8`, `d967359`）**：
  1. PDPHY 4 项硬件寄存器修复 + ≤26 ms `tSenderResponse` 毫秒级策略机；
  2. ≤8 s 周期性 `tPPSRequest` 保活防 10 s Hard Reset；
  3. BQ25970 双泵 5 s 看门狗迁至独立高优先级（prio 92）安全线程，故障即时退回 Buck；
  4. OEM 曲线 `0→85%` 双泵直充 → Taper 平滑交接 Buck CV 充满 **100% 停充**（80% 仅作可选开关）。
- **实机验证**：`test_fastchg` 10/10 ASan+UBSan PASS；Wave 35–39 电脑 USB 零断流（`BATT icl=500 rb=500`）；待插入实体第三方 PPS 充电头（酷态科 10）验收 33–65W 功率、温升、Taper 交接与息屏续充。

## 3. 阶段 3：上游同步评估、UFS `D5/D9` 闭环、开机提速与帧率冲刺

### 3.1 上游同步与 UFS HCI 3.0 `D5/D9` 实机门禁闭环
- `d:\Code\PortingiOS\UniXNU` 已在最新 HEAD `693f5d9`（`ArmCpu@93a5030c` / `GopFramebuffer@e47c1b8d` / `Adreno740@6fa7bae2` / `RamBlock@4be2d7eb`）；保留 `enuma` SM8250 warm-adopt UFS 栈，在 `UfsReuseAdmission.h` 接纳 HCI `0x300` 并接入 `COM4 ufs` 遥测。
- **Wave 36–39 实机证据**：**`UFS hci=0x300 hw=0x40020000 fua=3216 s35=0/0 sense=0x0`**（3,216 次 FUA 写全部零错误，关闭 `D5/D9` 阻塞）。

### 3.2 Stage 3 量化前后对比（完全同口径：10× 自动滑动压测）
| 指标 | Wave 35（Stage 3 前基线） | Wave 37（Stage 3 后） | 变化 |
| --- | --- | --- | --- |
| **Avg FPS** | `44.0 FPS`（`22.71 ms`） | **`49.7 FPS`（`20.11 ms`）** | **`+13.0%`（+5.7 FPS）** |
| **1% Low FPS** | `10.7 FPS`（`92.92 ms`） | **`11.8 FPS`（`84.33 ms`）** | **`+10.3%`（-8.6 ms）** |
| **0.1% Low FPS** | `10.1 FPS`（`98.85 ms`） | **`11.5 FPS`（`86.67 ms`）** | **`+13.9%`（-12.2 ms）** |
| **P99 帧耗时** | `69.29 ms` | **`66.45 ms`** | **`-2.84 ms`** |
| **10 次滑动总帧数** | `211` 帧 | **`256` 帧** | **`+21.3%`** |
| **GPU 故障/恢复** | `GPU_REC n=0` | **`GPU_REC n=0`（`coh=0xf`）** | **零挂死/零故障** |
| **`COM4 key home` 解锁** | 被 `& 0xe` 屏蔽 | **`KEY_OK` 直接进桌面** | **全自动解锁打通** |

- **已落地关键项**：ARMv8 硬件 SHA-256（`e1b747c`, `234bb4e`，`+crypto` + `BUILDKERNEL=1` + 保留 `-mno-implicit-float`/`-fno-vectorize`）、UFS 50 µs `yield` 紧旋、`DIAG_LEVEL_NODES` 修复、`ArmCpu` P 核 SPI 轮询、Display C2 `pendingSwapTime`、`/product/udid-version = 2`、`ir3` 持久缓存目录、`NativeHidInput` `& 0xf`。
- **实机硬件边界记录（Wave 36 → Wave 37，`ff93832`）**：SM8250 A650 开启 `native_adreno_owned_coherent=1`（`coh=0x1f`）会导致 CP 环挂死（`rptr!=wptr`, `GPU_REC n=31`），已回退默认 `enuma-gpu-owned-coherent=0`（保持 imported `native_adreno_io_coherent=1` / `coh=0xf` 零故障）。

## 4. 并行项（小组件与 SDX55M 基带）及全量主机单测
- **并行项（小组件与 SDX55M 基带）及全量主机单测**
  - **桌面小组件**：`eebe15f` + `4a07be0` 移植 `UniXNU-uke` `bindfs` 联合挂载 `/Applications`（`sa=5/0/0/0`，29 个系统 App 全部可见），`d396da6` 完成一次性 `.csstore`/`chronod`/`IconsCache`/`PosterBoard` 缓存刷新与 `ClockWidgetExtension` GPU 授权，`6a20047` 新增独立单目标 `kern-descrip-object` 实现非 `MNT_CPROTECT` APFS `F_GET/SETPROTECTIONCLASS` 兼容垫片；Wave 40 DPU `snap` PNG（`wave40_home.png`）证实图标完好、小组件仍白框，待后续排查 `setattrlist(ATTR_CMN_DATA_PROTECT_FLAGS)` / `WidgetRenderer`。
  - **COM4 全自动测试基础设施闭环**：`4887fc7` 打通 `key home` 解锁，`dbdd7ec` 修复 `enuma_touch_inject_point` 1-based `id=1` 后 Wave 41 成功点击桌面 Settings 图标并经 `COM4 snap preview` 直采 400×640 CRC32 校验 DPU PNG。
  - **SDX55M 基带 Phase 2B（`daf1945`）**：已实现 BHI、只读 VFS Sahara 流与纯内存 `Sdx55Rmtfs`（严禁写真实 UFS `modemst1/2/fsg`），`test_baseband` 7/7 PASS，待只读投放 `sbl1.mbn`/Sahara 固件测试。
  - **全量主机单测**：9/9 组 C ASan+UBSan（66/66 PASS：`test_wifi` 13、`test_audio` 14、`test_fastchg` 10、`test_thermal` 2、`test_rtc` 4、`test_baseband` 7、`test_autotest` 8、`test_nvt36523` 3、`test_camera` 5）+ `test_enuma_adt_gate.py` 8/8 PASS + `test_enuma_kern_descrip_object`/`link_support` PASS + `porting-record.py check` 88/88 PASS。
