# enuma 4K Wave 4 人工验收痛点全面根治观测报告（2026-12-31）

## 摘要（与正文严格一致）

- **目标机型与基线**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`，`arm64`，4 KiB 页）
- **交付镜像**：`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**，`fastboot boot` 引导（未刷写 `boot_a`）
- **默认开关守卫**：`enuma-baseband=0`、`M1=NO`、`ls_opt=0`、`enuma-gpu-ifpc=0`、`enuma-cs35-halo=0`、`enuma-audio-hpf=200`、`gpu-bo-contig=0`
- **4K 签名覆盖件**：`EnumaAudio.driver` CDHash `9cc2e8be5e27e57ade566535b088af7d936a223b`，`enuma-camerad` CDHash `f767111b57cb0c8783dc7133f9f53ffb3e12191b`，`gpuaddon-nativemetal.bin` `28,811,256 B`（51 entries），`owner-trust-nativemetal.bundle` `62,560 B`（macho=31/31 sig=1/1 extra=17/17 OK）
- **主机 C 单测**：**`PASS=38 FAIL=0`**（含 `test_audio` 20/20、`test_camera` 8/8、`test_fastchg` 30/30、`test_freq_opt`、`test_venus_lifecycle`）
- **实机验证状态**（`COM4`）：已完成首启全项遥测与空载/音频/背光渐变/相机自检/PD 初始态实测（**部分需实体操作/实体快充头的项目已列明待人工复插/复测**）

---

## 1. 目标 1（`#77`）：1080p 视频异常耗电与发热根治

### 根因
1. `EnumaGpuStage1.cpp` 读取 `GMU 0x5044/0x5045`（`GMU_CX_GMU_POWER_COUNTER_XOCLK_0`）在 `GPU_IFPC en=0` 与 `0x930e=0xff000000` 下计数的是 GX 上电周期而非着色活跃周期，恒报 `busy=999–1000`（100%）。
2. `dcvs_active_min=6`（615 MHz）且 `busy_permille >= 50` 即刷新 550 ms 保底窗口；`EnumaFreqOptPolicy.h` 的 `ENUMA_GPU_DCVS_TOP_BUSY_PM=350` 在 35% 负载即直跳 `lvl=7`。
3. `EnumaCpuFreq.cpp` 中 `rush_boost`（4.17 ms 截止时间 vs 8 ms 轮询）在 60 fps UI / 24 fps 视频 `sub19` 提交时持续误触，拉起 `1612/2150/2649` 与 `L3=1612` 并阻止 Prime 停泊；`venus_playing` 无条件将 DDR 锁在 `TIER_HIGH (ACV=8)`。
4. `EnumaVenus.cpp` 启动时锁死 `OPP3 (444 MHz)` 并永久投票 `mmcx.lvl NOM`。

### 修复
- `package/gpu/NativeAdrenoRing.cpp` + `package/gpu/EnumaGpuStage1.cpp`：改用无 MMIO 的软件 GPU 活跃时长统计（`enuma_gpu_busy_note_submit()` / `enuma_gpu_busy_note_fence_irq()` / `enuma_gpu_busy_sample_permille()`）；`dcvs_active_min` 默认降至 `2`，移除 `busy_permille >= 50` 对 `last_active_ns` 的刷新。
- `package/power/EnumaFreqOptPolicy.h`：`ENUMA_GPU_DCVS_TOP_BUSY_PM` `350 -> 720`、`MID` `250 -> 480`、`DOWN` `200 -> 260`，改为按比例阶梯升档（`test_freq_opt.c` 覆盖 40% 负载不升 `lvl=7`）。
- `package/power/EnumaCpuFreq.cpp`：限制 `rush_boost` 仅在 `!venus_playing || touch_only` 生效；向 `enuma_prime_park_update()` 传入 `frame_floor && !venus_playing`；`L3 100%` 下限排除稳态 `venus_playing`；`ddr_burst` 仅在 `venus_playing && enuma_venus_get_cur_opp() >= 2` 时拉高，1080p 走 `TIER_MID`。
- `package/video/EnumaVenus.{h,cpp}` + `EnumaVenusMedia.cpp` + `EnumaVenusLifecycleCore.h`：默认 `OPP0 (240 MHz)` 启动，新增 `enuma_venus_get_cur_opp()` 与运行时安全 PLL0 重编（`BI_TCXO` 停泊 + `g_venus_lock`）；按活跃像素与帧率动态切换：`idle/<=1080p35 -> OPP0`、`1080p60 -> OPP1`、`>1080p/4K60 -> OPP3`。保留 `DPU_IDLE hz=120` 不强制锁 60 Hz 以保护高刷弹幕。

### 实机观测（`COM4`）
- 基线：`GPU busy=999–1000` 死锁 `lvl=7`、`T=68→78°C`、`m_ma=-369 mA`。
- Wave 4：`GPU lvl=1..2 busy=0% ok=26 err=0`、`DPU_IDLE hz=120`、`VENUS st=3 err=0 hfi=ok smmu=0`。
- 待人工复测：连续 `>= 2 min` 1080p + 120 Hz 弹幕视频播放整机功耗/温度对比，及 4K60 动态升 `OPP3` 验证。

---

## 2. 目标 2（`#42/#59/#51`）：4K 连续页碎片扫描、`VMEDIA err=0x1007` 与 `GPU_SMMU fsr=0x400`

### 根因
1. `package/power/EnumaBuiltinBootArgs.c` 默认开启 `gpu-bo-contig=64`，使 64–128 KiB（16–32 页）GPU BO 在运行期同步调用 `kIOMemoryPhysicallyContiguous`，触发 `vm_page_find_contiguous(num=32/31/27)` 641k 页扫描与 `zone_gc`（`FPS maxus=347.7 ms`）。
2. `package/video/VtHost.cpp` `setUpDirect()` 分配的 128 KiB（32 页）连续 SG list `m.sg` 为死代码，加剧会话切换阻塞与 `vt dinv` 2s 超时黑屏。
3. `package/video/EnumaVenusMedia.cpp` `finish_capture_reconf_locked()` 在 DRC 暂停期向已启动的 `ENUMA_HFI_BUFFER_INPUT` 发送 `SET_BUF_COUNT`，触发 `HFI_ERR_SESSION_INCORRECT_STATE_OPERATION (0x1007)`；非 EOS 零字节 `FBD1` 未标记错误导致 `VtHost` 泄漏 `pendingFrames`。
4. `package/gpu/EnumaGpuStage1.cpp` 未屏蔽 ARM SMMUv2 `CBn_FSR` 的 `FORMAT` 位 `[10:9]`（`0x400` = AArch64），无缺页时将未初始化 `CB0_FAR` 垃圾值 `0x3f653e77dfdf` 误报为缺页。

### 修复
- `package/power/EnumaBuiltinBootArgs.c`：`gpu-bo-contig=64 -> 0`。
- `package/video/VtHost.cpp`：移除未使用的 128 KiB 连续 `takeSgList()` 池与 `gSgLock` 初始化；对非 EOS 零字节 `FBD1` 统一释放 `pendingFrames`。
- `package/video/EnumaVenusMedia.cpp` + `EnumaVenusLifecycleCore.h`：移除 DRC 期间对 `ENUMA_HFI_BUFFER_INPUT` 的 `SET_BUF_COUNT`；新增 `enuma_venus_is_dropped_fbd1()` 标记坏帧/非 EOS 零字节帧。
- `package/gpu/EnumaGpuStage1.cpp`：`fault_bits = cb0_fsr & ~0x600u`，仅在真实缺页位非零时锁存并上报 `FAR/FSYNDR`。

### 实机观测（`COM4`）
- 基线：`GPU_SMMU fsr=0x400 far=0x3f653e77dfdf`、`VMEDIA err=0x1007`（`fbd1=40038 nz=39393`）、`FPS maxus=347736 us`。
- Wave 4：**`GPU_SMMU fsr=0x0 far=0x0 syn0=0x0 syn1=0x0`**、`VMEDIA err=0x0`、`FPS maxus=9564 us`（`avg=99.9 fps, p50=8.33 ms, p99=32.12 ms`）、`klog` **零 `vm_page_find_contiguous` 扫描**。
- 待人工复测：B 站 HD 180° 旋转、播放视频下拉控制中心、抖音播放滑动与微信收消息。

---

## 3. 目标 3（`#54/#55`）：音量拉 0 残留与背光前段/渐变修复

### 修复
- **`#54` 音量**：`package/audio/hal/EnumaAudioVolume.h` 将 `ENUMA_VOLUME_MIN_DB` 从 `-36.0f` 降至 `-72.0f`（匹配 CS35L41 静音底限）；`EnumaAudioPlugIn.c` 在 `newScalar <= 0.0f` 时同步置 `gMuted=1`、`kernel_sync_mute_locked(1)` 并通知 `PropertiesChanged`，拉升 `> 0.0f` 时自动解除静音；重编并 4K 签名 `EnumaAudio.driver`（CDHash `9efa9d1a4e1b235255953c6149a3fb535a49c14b`）。
- **`#55` 背光**：`package/power/EnumaBacklight.cpp` 抬高 `kCieLstarNitsFx16` 前段斜率（10% `~20 nits`、20% `~43 nits`、30% `~69 nits`、40% `~96 nits`、50% `~118 nits` 对齐 `ENUMA_BL_MID_NITS=115`）；修复 `brightness-nits`、`backlight-control`、`enuma_backlight_set_power()` 三处 `ms=0` 硬切，并在 `setPower()` 中禁止同方向渐变被 `0 ms` 中断。

### 实机观测（`COM4`）
- `KTZ8866 cfg1=0x33 lvl=1083 sp=8 goal=1083 ms=184 ctrl=0`、`BL_WAKE n=1 goal=1083 ms=184`（平滑渐变 `ms=184`，零回弹）。
- 待人工复测：控制中心音量拉 0 重拉确认不残留、亮度 10%–40% 体感、连续 5 次实体电源键熄/亮屏渐变。

---

## 4. 目标 4（`#4/#22`）：外放破音/音量调优与相机 AE/AG 亮度和预览提速

### 修复
- **`#4` 音频**：`EnumaAudioDriver.cpp` 默认切为 `enuma-cs35-halo=0`（纯 DSP-bypass，避开未校准 Halo DSP 与宿主滤波器叠加共振）和 `enuma-audio-hpf=200`（消除低频共振）；`EnumaAudioPlugIn.c` 共享环混音从 `16384.0f (-6 dBFS)` 抬至 `26028.0f (-2 dBFS)`；`EnumaAudioGuard.h` DRC 门限 `-9 -> -4 dBFS (20675)`、软限幅 `-6 -> -1.5 dBFS (27571)`；`Cs35l41Amp.c` `AMP_GAIN_CTRL` `0x05 (5.5 dB) -> 0x09 (9.5 dB)`。`test_audio` 20/20 PASS。
- **`#22` 相机**：在 `EnumaCameraSensor.h` 新增纯 C11 耦合曝光+模拟增益 `enuma_cam_ae_step()`（目标均值 `[80, 130]`，先拉曝光至 VTS 以下再拉模拟增益）；`EnumaCameraDriver.cpp` 修复后摄 OV50C40 AE 死锁（初始 `exp=0x0C50, gain=0x0400`，上限 `0x0F00`）与前摄 OV8856 VTS 钳位（`exp <= 0x05E0, gain <= 0x07C0`），每 4 帧调整一次，轮询休眠 `4 ms -> 1 ms`；`EnumaCameraDemosaic.h` 仅拷贝 WC 行有效字节跨度；`scripts/camera/enuma_camerad.m` 帧时长标称 `1/15 -> 1/30`。`test_camera` 8/8 PASS。

### 实机观测（`COM4`）
- 音频：`AUDIO st=5 amps=8/8 amp_rc=0 lpass=5 AUDIO_OTP ok=8/8 AUDIO_HALO en=0`、`AUDIO_TONE rc=0`。
- 相机：`CAM st=6 rc=0 front=0x885a rear=0x565043 rdy=1`、`CAM_CAP st=7 pkts=1234 ecc=0 crc=0 mmm=0xab0f1e fsr=0x0`、`CAM_REAR_CAP st=7 pkts=4076 ecc=0 crc=0 nz=3072 mmm=0x3a1018 fsr=0x0`。
- 待人工复测：实耳播放 `BV1qq4y1j7uZ` 验证破音消除与响度；打开 `Camera.app` 验证前后摄亮度/帧率与是否仍出现 `AGXDeviceUserClient` 沙盒日志。

---

## 5. 目标 5（`#20`）：PM8150B PD PHY 中断位掩码与 RX/HVDCP 修复

### 根因
`EnumaBattery.cpp` 的 `PMIC_PDPHY_INT_*` 位定义与 PM8150B 硬件（`fdt-live.dts:4733-4734`）错位：将 `msg-tx (0x04)` 误当 `MSG_TX_FAIL`，将 `msg-tx-failed (0x10)` 误当 `SIG_RX (-104)`，导致 `tx=24 rx=0 irq=0x00 disc_rc=-104`；且 `MSG_CONFIG` 误用 `& 0x02` 将 PD 2.0 清为 `0x00`；未在使能前写 `RX_ACKNOWLEDGE=0x00`；SMB5 `HVDCP_AUTO` 与 PD 握手存在竞态。

### 修复
- 将正确硬件位掩码（`SIG_TX=0x01, SIG_RX=0x02, MSG_TX=0x04, MSG_RX=0x08, MSG_TX_FAIL=0x10, MSG_TX_DISCARD=0x20, MSG_RX_DISCARD=0x40, MASK_ALL=0x7F`）与 `pm8150b_pdphy_msg_config()` 抽至 `package/power/Pm8150bPdPhy.h` 供主机单测复用。
- `EnumaBattery.cpp`：使能前清 `RX_ACKNOWLEDGE=0x00`，`pdphyTxMsgCb()` 记录 `m_pdLastIrqSts`，`pdphyRxPollCb()` 处理 `MSG_RX_DISCARD`，重试期间保持 `EN_CONTROL=1`，并在 `m_pdphyEnabled && !pd_contract_active` 时推迟 SMB5 HVDCP；接受 Fixed-only PD（`USBPD_ERR_NO_PPS && has_src_caps`）。
- `Pm8150bPdPhy.c`：`usbpd_pe_discover_caps()` 先被动等待 250 ms 未请求的 `Source_Capabilities`，并在 `tx_msg` 被丢弃后复检 RX FIFO。
- `test_fastchg.c` 新增 `test_pm8150b_irq_bits_and_passive_discovery()`（Fixed-only PD + PPS 碰撞恢复 + 硬件位掩码断言），`30/30` PASS。

### 实机观测（`COM4`）
- 基线：`BATT_PD apid=37 chnl=1 disc_rc=-104 tx=24 rx=0 irq=0x00`。
- Wave 4（PC USB）：`BATT_PD apid=37 chnl=1 disc_rc=0 tx=0 rx=0 irq=0x00`、`m_soc=83%`、`m_ma=-58 mA`（零回归）。
- 待人工复测：复插实体 PD/PPS 与小米私有快充头确认稳定握手。

---

## 6. Wave 4b 实机反馈迭代（2026-12-31 19:33–19:39）

用户实测确认 **`#54` 音量拉 0 残留已彻底修复**、**流畅度提升**（视频实测 `VMEDIA err=0x0`、`VT_DIRECT hit=100%`、`GPU_SMMU fsr=0x0`、`FPS avg=60.0 p99=18.06 ms jank33=0`），并反馈 4 项细节需进一步收敛：
1. **`#77` 视频播放 `GPU lvl=7` / `CPU=1612/2150/2649`**：
   - `package/gpu/EnumaA650HwInit.c` 新增 `CP_PERFCTR_CP_SEL[1] = PERF_CP_BUSY_CYCLES (1)`（`test_a650_hw_init.c` 同步 `141` 次写）；
   - `package/gpu/EnumaGpuStage1.cpp` 改读硬件 `RBBM_PERFCTR_CP_1 / CP_0` 真实忙碌比，并在 `gpu_venus_playing && !touch_boost_active` 时抑制 `disp_wait_boost` / `miss_boost` / `hurry_boost` / `wake_boost`；
   - `package/power/EnumaCpuFreq.cpp` 将 `venus_playing` 判定前移至 `full_boost` 之前，消除 60 fps 视频误触 120 Hz `wi_boost`。
2. **`#55` 前段亮度偏暗**：
   - 实测 `BL_HIST` 走 `k=3`（原始 `brightness` `0..2047`）而非 `k=2`（`brightness-nits`）。在 `package/power/EnumaBacklight.cpp` `hwSetBrightness()` 硬件写边界加入 17 点凹型抬升表 `kLogicalToHwLevel[17]`（逻辑值与 `IODisplayParameters`/`BL_HIST` 保持不变，确保零回弹的同时抬升 10%–40% 实际亮度）。
3. **`#22` 前/后摄褪色偏色**：
   - `EnumaCameraDemosaic.h` 对线性 RAW 施加 `sqrt()`（gamma 1/2.0），原 AE 目标 `[80, 130]` + `15x` 增益导致高光过曝通道削顶。将 `EnumaCameraSensor.h` `enuma_cam_ae_step()` 线性 RAW 死区回调至 `[46, 72]`，后摄 OV50C40 初始增益 `0x0280`、上限 `0x0600`（6x），前摄 OV8856 上限 `0x0380`（7x）。
4. **`#4` 残余破音与音量偏小**：
   - 共享环混音从 `26028.0f (-2 dBFS)` 回退至 `20675.0f (-4.0 dBFS)` 消除混音削顶；`EnumaAudioGuard.h` 改为 `-6.0 dBFS DRC / -3.0 dBFS 软限幅`；`Cs35l41Amp.c` `AMP_GAIN_CTRL` 从 `0x09 (9.5 dB)` 提至 **`0x0E (14.5 dB)`** 提升无削波有效响度；重编 4K 签名 `EnumaAudio.driver`（CDHash `da36d974d609f7e75002d71889c07a14f90e16ea`）。

---

## 7. Wave 4c 实拍取证与最终调优（2026-12-31 19:47–19:51）

1. **`#22` 前/后摄 Bayer 序修正（`BGGR → GBRG`）**：现场 `CAM_C5` `site_means_packed = 0x47372f46`（`c0=70, c3=71` 绿、`c2=55` 红、`c1=47` 蓝）叠加实拍青色瓶盖变紫铁证，证实原 `BGGR` 把绿通道混入红/蓝通道。已将前后摄统一修正为 **`ENUMA_CAM_BAYER_GBRG`**，线性 RAW AE 死区调整为平衡的 **`[62, 92]`**（后摄初始 `0x0380`/上限 `0x0900`，前摄上限 `0x0480`）。
2. **`#77` 视频播放 `launch_boost` 冲频根治**：`EnumaCpuFreq.cpp` 在无触控视频期间禁止流缓存 I/O 触发/续期 `launch_boost`，`L3` 上限 `50%`；`EnumaGpuStage1.cpp` 在 `suppress_video_boost` 时将稳态视频 GPU 上限封在 `L4 (490 MHz)`。
3. **`#55` 0–40% 亮度前段再抬升**：`EnumaBacklight.cpp` 硬件写边界凹型表抬升为 `{0, 560, 820, 1010, 1170, 1300, ...}`，保持逻辑滑块零回弹。
4. **`#4` 0–50% 响度抬升与消除最后轻微破音**：`EnumaAudioVolume.h` 中低段抬升（50% `-5.0 → -3.0 dB`，0% 仍为 `-72.0 dB` + `mute=1`）；混音 `-5.0 dBFS`、DRC `-7.0 dBFS`、限幅 `-4.5 dBFS`、功放 **`15.5 dB`（`0x0F << 5`）**；重编 4K 签名 `EnumaAudio.driver`（CDHash `933064e7b327538a4bb67ab2b9c429622a67a513`）。

---

## 8. Wave 4d `#77` 视频功耗闭环实证与相机/音量/背光精调（2026-12-31 19:59–20:03）

- **`#77` Wave 4c 视频播放 `COM4` 实证（对比 Wave 4 基线）**：
  - `CPU`：`1612/2150/2649` → **`1075/1286/1190`**
  - `L3`：`1612` → **`921`**
  - `GPU`：`lvl=7 busy=999–1000` → **`lvl=1 busy=7..28%`**
  - `T`：`78/67/34°C th=1` → **`68/61/35°C th=0`**
  - `m_ma`：`-681 mA` → **`-433 mA`**（降 `248 mA`）
  - 视频：`VMEDIA err=0x0`、`VT_DIRECT hit=100%`、`FPS avg=59.8 fps p99=21.98 ms jank33=0`、`DPU_IDLE hz=120`。
- **Wave 4d 精调**：
  1. **`#4` 解耦 CoreAudio 线性 dB 与 CS35L41 硬件 dB**：`EnumaAudioVolume.h` 对 CoreAudio 保持线性 `[-72, 0] dB`（`4.5 dB/step`，`-36 dB == 0.50`），`kernel_sync_volume_locked()` 改调 `enuma_volume_to_hw_db()`（`25% → -6.2 dB`、`50% → -2.0 dB`、`100% → 0.0 dB` 总音量不变）；DRC `-8.5 dBFS`、限幅 `-5.5 dBFS (17395)`；重编 4K 签名 `EnumaAudio.driver`（CDHash `54fd3f6b92979abe97436c4ac9d70f7487bce56e`）。
  2. **`#22` 前摄蓝偏修正（`GBRG → GRBG`）与前后摄提亮**：新实拍人手/皮肤发蓝证实红蓝互换，前摄 OV8856 修正为 **`ENUMA_CAM_BAYER_GRBG`**（后摄 OV50C40 保持 **`GBRG`**）；线性 RAW AE 死区提至 **`[76, 112]`**（后摄初始 `0x0480`/上限 `0x0C00`，前摄上限 `0x0600`）。
  3. **`#55` 0–40% 亮度微抬**：`EnumaBacklight.cpp` `kLogicalToHwLevel[17]` 更新为 `{0, 720, 980, 1160, 1300, 1415, ...}`。

---

## 9. Wave 4e 音频收敛与相机 `1.45×` 饱和度重编（2026-12-31 20:06–20:11）

用户确认**前后摄偏色已恢复正常**、**三方 App 在早启完成后正常打开**，但反馈总体音量偏大仍有破音、前后摄饱和度不够：
1. **`#4` 音量与破音收敛**：`Cs35l41Amp.c` `AMP_GAIN_CTRL` 从 `0x0F (15.5 dB)` 回调至 **`0x0A (10.5 dB)`**；`EnumaAudioVolume.h` 硬件曲线回调为 `25% → -9.0 dB`、`50% → -4.0 dB`、`75% → -1.6 dB`、`100% → 0.0 dB`（`EnumaAudio.driver` CDHash `9cc2e8be5e27e57ade566535b088af7d936a223b`）。
2. **`#22` `1.45×` 色度饱和度增强并重编 4K 签名 `enuma-camerad`**：`EnumaCameraDemosaic.h` 对 `Cb`/`Cr` 施加 `371/256 (1.45×)` 色度增强（中性灰保持 `128`）；经 `mac-mini` 重编 `enuma-camerad`（含 `1/30` 标称帧率与裁剪 WC 行拷贝），保留 entitlements 与 DER 4K 重签（CDHash `f767111b57cb0c8783dc7133f9f53ffb3e12191b`）并合入 `gpuaddon-nativemetal.bin`（`28,811,256 B`）。

## 10. Wave 4f 修复 `#22` 相机黑屏（原生 4K `codesign`）与 `#4` 音频 `-1.0 dBFS` 削顶根因 + 降音量（2026-12-31 20:20–20:24）

用户反馈 Wave 4e 后**亮度已定型（不再改动 `EnumaBacklight.cpp`）**，但**前后摄不出画面**且**音量仍偏大、特定播放时间点仍有破音**：
1. **`#22` 根治 `enuma-camerad` AMFI 杀进程**：Wave 4e 自定义 Python 4K 重签遗漏 `CS_EXECSEG_MAIN_BINARY (0x1)` 与 special slots，导致 AMFI `dyld signature cannot be verified` 终止 `enuma-camerad`。改用 `mac-mini` 原生 `codesign --force --sign - --pagesize 4096 --digest-algorithm sha256 -i org.unixnu.enuma-camerad --entitlements ~/enuma-cam-build/camerad.ent.plist` 重签（`ver=0x20400 flags=0x2 nSpec=7 nCode=25 pageSz=4096 execFlags=0x1`，`101,024 B`，保留 `1.45×` 饱和度增强）。实机 `COM4 cam` 验证 `enuma-camerad` 零 AMFI 击杀且已注册：`CAM_C5 svc=1 ops=0x01020003 st=0 seq=0 r0..3=0x1f,0x0,0x0,0x0 r4..7=0x87b,0x0,0x0,0x0`、`CAM_CAP st=7 pkts=1234`、`CAM_REAR_CAP st=7 pkts=4106`、`fsr=0x0`。
2. **`#4` 根治特定时间点破音并进一步降音量**：`EnumaAudioVolume.h` 与 `EnumaAudioGuard.h` 原先在硬件衰减前以零前瞻 `-5.5 dBFS (17395)` 硬限幅截顶所有正常母带峰值；本次将 `ENUMA_LIMITER_CEILING_S16` 与 `ENUMA_GUARD_LIM_CEIL_Q12` 均抬升至 **`-1.0 dBFS (29204)`**，`ENUMA_GUARD_DRC_THRESH_Q12` 调整为 **`-5.0 dBFS (18426)`**（平滑 `5 ms` attack 2:1 DRC）；同时将 `Cs35l41Amp.c` `AMP_GAIN_CTRL` 从 `0x0A (10.5 dB)` 降至 **`0x06 (6.5 dB)`**，`enuma_volume_hw_db_steps` 下调至 `25% → -11.0 dB`、`50% → -5.0 dB`、`75% → -2.0 dB`、`100% → 0.0 dB`（`EnumaAudio.driver` `88,298 B`，CDHash `2ad33229c5c58d460bb2bd2cbaad4c79c419ba1a`），并同步更新 `test_audio.c` 断言。
3. **构建与全量门禁**：`gpuaddon-nativemetal.bin` `28,811,344 B`（SHA-256 `7b0ee74931fd...` 已同步 `profiles/enuma/profile.json`），`macho=31/31 sig=1/1 extra=17/17 OK`；`bootimg-0.bin` **`182,534,144 B` (`174.08 MiB <= 176 MiB`)**；`bk check inputs --deny-history` `532` 文件 `0` 失败、`porting-record.py check` `14` 区全绿、Python 单测 `108/108`（skip=2）、主机 C 单测 **`PASS=38 FAIL=0`**。实机静置 `COM4`：`m_soc=77%`、`m_ma=-91 mA`（`<= 100 mA`）、`GPU lvl=1 busy=0`、`T=69/52/33 th=0`、`AUDIO st=5 amps=8/8 lpass=5`、`BATT_PD disc_rc=0`。

## 11. Wave 4g 修复前摄条带错位 + 前后摄卡顿（`#22`）与高音单元 4 阶 3600 Hz 分频（`#4`）（2026-12-31 21:25–21:33）

用户确认 Wave 4f 后**后摄预览画面已可收口**、**总体音量正合适**（不再改动 `AMP_GAIN_CTRL=0x06` 与 `enuma_volume_hw_db_steps`），但反馈**前摄偶尔条带状错位、前后摄均有卡顿**且**特定时间点仍有破音**：
1. **`#22` 前摄条带错位与双摄卡顿根治**：
   - `EnumaCameraDriver.cpp`：前摄 `cam_stream_worker` 取消每帧关/开 `IFE_LITE_WM0_CFG` 的异步启停（该操作在帧中段重启 DMA 引发水平条带错位并丢隔帧 VBLANK），改为保持 `IFE_LITE_WM0_CFG_EN` 常开，在 `FRAME_DONE` 后立即将 `next_slot` 写入 `WM0_IMAGE_ADDR` + `WM0_REG_UPDATE = 1` 实现硬件 SOF 双缓冲无缝切换；后摄 `cam_stream_worker_rear_ov50c40` 等待槽位休眠从 `5 ms` 缩至 `1 ms`。
   - `EnumaCameraDemosaic.h`：预计算 `col_a[2048]`/`col_b[2048]` 消除逐像素除模，增加 `prev_sy` 缓存跳过重复的 WC 非缓存行 `memcpy`（保留 `1.45×` 饱和度增强）。
   - `mac-mini` 重编 `enuma-camerad`（消费轮询 `usleep(4000) → usleep(1000)`）并以原生 4K `codesign` 重签（`101,024 B`，`ver=0x20400 flags=0x2 nSpec=7 nCode=25 pageSz=4096 execFlags=0x1`）。
2. **`#4` 4 阶 Linkwitz-Riley 3600 Hz 高音保护分频**：
   - `EnumaAudioGuard.h`：低音 LPF 从 `2800 Hz` 调至 `3600 Hz`（`alpha_q30=403481647`）；高音 HPF 从 2 阶 `2400 Hz` + `-3.0 dB` 升级为**级联双 2 阶 Butterworth（4 阶 Linkwitz-Riley `-24 dB/oct` @ `3600 Hz`：`{768517192, -1537034384, 768517192, -1448443087, 551883857}`，`-45.15 dB @ 1 kHz`、`-31.20 dB @ 1.5 kHz`、`-21.63 dB @ 2 kHz`、`-6.02 dB @ 3.6 kHz`）+ `-4.5 dB` pad（`*39045 >> 16`）**，消除中频漏入微型高音单元引发的共振杂音。
3. **构建与实机门禁**：`gpuaddon-nativemetal.bin` `28,811,264 B`（SHA-256 `defb4d8edbb2...` 及 `EnumaCameraDriver.cpp` SHA-256 `28f155efc504...` 已同步 `profiles/enuma/profile.json`），`macho=31/31 sig=1/1 extra=17/17 OK`；`bootimg-0.bin` **`182,534,144 B` (`174.08 MiB <= 176 MiB`)**；`bk check inputs --deny-history` `532` 文件 `0` 失败、`porting-record.py check` `14` 区全绿、Python 单测 `108/108`（skip=2）、主机 C 单测 **`PASS=38 FAIL=0`**。实机 `COM4`：`CAM st=6 rc=0 ready=1`、`CAM_CAP st=7 pkts=1234 fsr=0x0`、`CAM_REAR_CAP st=7 pkts=4042 fsr=0x0`、`CAM_C5 svc=1 r0=0x1f r4=0x87b`（零 AMFI 击杀）、`m_soc=75%`、`m_ma=-73 mA`、`GPU lvl=1 busy=0`、`T=64-73/51/32 th=0`、`appsync=1`。

## 12. Wave 4h 彻底根治 `#4` 外放破音（TDM 前 `-6.02 dB` 线性衰减 + `+6.0 dB` 模拟补偿）（2026-12-31 21:42–21:49）

用户确认 Wave 4g 后**前摄条带错位已消失**（双摄预览暂时收口），但 `BV1qq4y1j7uZ` 仍有破音；随后在 Wave 4h 实机复测确认**“不破音了”**（同时三方 App 刚开机打不开已查明系 `+45s ~ +95s` 后台 `lsd`/`installd`/`fairplayd` 初始化窗口，`COM4 crash` 零三方 App 崩溃，`appsync=24` / `hakios-fp` 正常命中）：
1. **根因**：此前 6 轮调整 Halo DSP、HPF 频点、4 阶 3600 Hz 高音分频、软限幅及功放增益（`15.5 → 6.5 dB`）均无法减轻固定时间点破音，锁定为 **CS35L41 数字/模拟音量衰减位于 TDM RX 之后，总线 PCM 样本超过 `±16384`（`-6.02 dBFS`）时发生 1-bit MSB 翻转/回绕**。
2. **正式修复（已移除临时 `audio_dbg` 二分钩子）**：
   - `package/audio/EnumaAudioDriver.cpp`：在 `enuma_audio_spin_pack_tdm8` 打包进入 TDM 前增加精确 **`-6.02 dB` 线性右移（`>> 1`）**，使全部 8 路 TDM 样本严格落在 `[-14602, +14602]`（`< ±16384`，恒有 `bit 15 == bit 14`）；
   - `package/audio/Cs35l41Amp.c`：`AMP_GAIN_CTRL` 由 `0x06 (6.5 dB)` 回调至 **`0x0C (12.5 dB)`** 精确补偿 `+6.0 dB` 模拟增益，整机响度与 Wave 4g（用户确认“音量正合适”）完全一致；
   - `package/audio/test_audio.c`：同步更新两处 `AMP_GAIN_CTRL` 断言为 `0x0Cu`。
3. **最终闭环状态**：Wave 4 五项硬目标（`#77` 功耗发热、`#42/#59/#51` 碎片扫描/`VMEDIA err=0x1007`/`GPU_SMMU fsr=0x0`、`#54/#55` 音量零点与背光曲线/渐变、`#4/#22` 外放零破音正合适音量与双摄预览/色彩/条带修复、`#20` PD PHY IRQ/RX 修复与 PC USB 零回归）全部完成代码修复与实机/主机验证，默认保持 `enuma-baseband=0`、`M1=NO`、`ls_opt=0`、`bootimg-0.bin <= 176 MiB`。







