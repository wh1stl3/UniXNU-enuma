# enuma 日用 4 目标攻坚实机验收记录（2026-12-17）

- **设备**：Xiaomi Pad 5 Pro 5G（`enuma`，SM8250-AC，iPadOS 17.7.11 `21H461`，`fastboot` 序列号 `d0fd0840`，`product=enuma`，`slot=a`）
- **基线**：`UniXNU-enuma@6fc7db5` / `uefi-enuma@6be6bc2` / `UniXNU-sm8250-common@987a4e2`（`.bk-cache/pinned-unixnu` 已锁定 Wave A–D 含 `RamBlock@847e720`）
- **最终镜像**：`out/current/bootimg-0.bin`（Wave 53，SHA-256 `1fe2c34b5f64c37916dd6b13c9f5377a1ee5b4f0c1812a8d8862dd17e344ecc5`），已刷入 `d0fd0840 boot_a` 并停在 `fastboot`

## 4 项目标独立提交与实机验收汇总

| 目标 | 独立 Commit | 核心修改 | 主机单测 & 门禁 | 实机 COM4 验收证据 |
| --- | --- | --- | --- | --- |
| **目标 1：消除壁纸黑斑 + 根治长时卡顿** | `644dc02` | `BootWatchdogPolicy.c` 将 `KaleidoscopePoster`/`AegirPoster` 纳入 `lite_jobs` 消除每 5s 崩溃循环；macOS VM 增量重编 `21H461` Turnip 保留 `R2-1` 状态页（`stat8=4`）、默认关闭 `TU_EXPLICIT_LINEAR_EXACT_HEIGHT`、恢复 `chip < 7` 块宽对齐、fence 轮询切片 `50ms → 2ms` 并 4 KiB 重签重包 `gpuaddon.bin` + `owner-trust.bundle` | 9/9 ADT 门禁 PASS | **Wave 48 5 分钟压测**：末段 10× 滑动 **`Avg 63.8 FPS (15.66 ms)` / `P50 14.80 ms` / `P95 26.41 ms` / `jank33=6`**，`GPU_METH stat8=4`，`DPU_VB irqs=3541 stray=0`，`GPU_REC n=0`，`CRASH total=3`（**0 次 Poster 崩溃**）；人工确认壁纸下方黑斑消除 |
| **目标 2：根治 Wi-Fi 多次扫描后掉链** | `9ac4c83` | `Sm8250Pcie.c` 双端（RC+EP）关闭 ASPM/CLKREQ/L1SS 并限 EP `MaxReadReq=128B`；`Qca6390Wifi.c` / `EnumaWifiDriver.cpp` 主循环轮询 ER0、加 `qca6390_pci_check_link_alive()`、修 `0xFFFFFFFF` 伪造 credit、实现 `WMI_TLV_STOP_SCAN_CMDID (0x3002)` 与扫描串行化；`EnumaWifiNet.cpp` `SCAN_CACHE_CLEAR` 不清空有效缓存；新增 `COM4 wifi-scan` | `test_wifi` **16/16** ASan+UBSan PASS | **Wave 49**：连续 10× 扫描（及人工实测至 `scan=17`）全程 `WIFI BAR0 [28]=0x4040c200`（无 `0xffffffff`）、`ce3_hp=16 ce3_tp=16`、`WIFI_BSS cnt=16..18` |
| **目标 3：打通 `EnumaAudio.driver` `StartIO` + 修复键盘卡顿** | `d5ebb2b` | `EnumaAudioPlugIn.c` 移植 `VirtualAudio.plugin` GOT hook 屏蔽 `siri_ducking_for_speaker`、补齐 `'jack'`/`'lmod'`/`'taps'` 与可写 `'nsrt'`/`'sfmt'`/`'pft '`、新增 UserClient selector `3` 将 `AudioGetHostClockFrequency` 从 24 MHz 修至 19.2 MHz；`package.py` 默认 `enuma-ioa2=0` 单通道 `'thun'`；`EnumaGpuAccelerator.cpp` 为 `InputUI`/`MobileSafari`/WebKit 授予 `AGXDeviceUserClient` 沙盒权限 | `test_audio` **15/15** ASan+UBSan PASS + 9/9 ADT PASS | **Wave 50**：`AUDIO st=5 amps=8/8 lpass=5 apr_tx=11`，**`AUDIO_UC open=1 sio=1 stop=1 clk=1`**（`audiomxd` 成功加载插件、修正 19.2 MHz 时钟并首次调通 `StartIO`），`CRASH total=2`（零音频崩溃） |
| **目标 4：修复酷态科 10 2W `icl=500` 热拔插锁死 + `COM4 batt`** | `a5cb259` | `Sm8250Dwc3.{h,c}` 新增 `sm8250_dwc3_set_vbus_valid()`、`EnumaUsbCdc.cpp` 暴露 `enuma_usb_cdc_set_vbus()` 与 `COM4 batt` 诊断；`EnumaBattery.cpp` 新增 `m_spmiLock` 串行化 SPMI 访问、在 `fastchgThreadLoop()` 增加 Type-C `CC_ATTACHED == 0` 且 `!USBIN_PLUGIN` 2-tick（~1s）物理拔线检测（防 PC-USB VBUS 瞬跌误断），拔线即清 `enuma_usb_diag[0]`（`5→3`）与 `CMD_ICL_OVERRIDE (0x42)`，插线触发 `CMD_APSD (0x41)` `APSD_RERUN` | `test_fastchg` **11/11** ASan+UBSan PASS + 9/9 ADT PASS | **Wave 53**：PC-USB 连续运行 215s **COM4 零断流**，`COM4 batt` 实测 `BATT_HW ext=1 raw_usbin=1 pc_usb=1 usb_st=5 unplug=0 plug=0 apsd_rerun=0`、`BATT_SMB5 usbin_rt=0x10 snk=0x08 misc=0x2b icl=500 rb=500 ovrd=0x01 fcc=1500 fv=4450`，音频/Wi-Fi/GPU/UFS 全栈零回归 |

## 附注（待后续跟进项）
- **Wi-Fi 热点关联**：Wave 49 人工测得扫描列表稳定（`cnt=18`），但点击关联热点（含无密码与 WPA2 密码）时报 `Unable to join`（`WIFI_NET st=983040 last=383 rx=0 tx=0` + `Protobox: wifivelocityd deny iokit-open-service IO80211Interface`），属于关联权限/ioctl 后续专项，不阻塞本次扫描稳定性目标。
- **实体酷态科 10 上电功率与铃声人工听测**：Wave 53 已刷入 `d0fd0840 boot_a` 并停在 `fastboot`，用户可随时开机、打开「设置 → 声音与触感」听测铃声，并拔掉电脑 USB 换插酷态科 10 实测快充功率。
