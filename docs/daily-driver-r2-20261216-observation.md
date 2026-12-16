# enuma 日用化实机收敛记录 r2（2026-12-16）

- **目标设备**：`d0fd0840`（`product: enuma`，SM8250-AC，iPadOS 17.7.11 `21H461`，串口 `VID_1209&PID_316D\ENUMA-SM8250`）
- **状态标签**：`self-checked`（阶段不提升；最终候选镜像 `05733a0731661675ed54b2ba19e891520288e68b5029a6229f966e83a6280d42` 已上机验证并切回 `d0fd0840 fastboot`）

## 1. 本轮核心修复与实机验证结论

1. **GPU DCVS `rc=8`（`A650GmuPoisoned`）永久锁死 305 MHz 彻底根治**：
   - 根因：单次 `AdrenoHfiExchange` 超时置位 `d->hfi.poisoned = 1` 且保留 `pending_header`，导致随后 4 次 `A650GmuSetPerf` 直接返回 `rc=8` 并触发 `EnumaGpuStage1.cpp` 的 `err_streak >= 5 → dcvs_faulted = true`，把 GPU 永久锁在 `lvl=1`（305 MHz），实机 `1% Low` 跌至 `10.7 FPS (92.7ms)`。
   - 修复：`UniXNU-sm8250-common/kits/Sm8250Platform/A650Gmu.c` 将 poll 预算提至 250ms 并增加非硬件 fault 时的安全 Q1 排空/重试恢复；`package/gpu/EnumaGpuStage1.cpp` 对瞬时错误改为 64ms–2000ms 指数退避，仅致命故障熔断。
   - 实机证据：`9e93607d` 连续运行 44 分钟 **`ok=1044 err=0 rc=0`**；`05733a07` `ok=136 err=0 rc=0`，中位帧时间 `P50=10.17ms`、`Avg=55.7 FPS`、`P95=35.79ms`。
2. **`boot-progress` 与 post-GUI `banner` 彻底拆分（零运行时开销）**：
   - `ENUMA_DIAG_LEVEL=0` 保持 post-GUI `enuma-live-banner` 与热路径 Hook 全关；`candidates/bootprogress-live-banner-20261128/live-banner.inc` 在早启 `BP_STOP` 前的 `panel_sample()` 中提供完整早启页（标题、`t=`、校准后 15%→35%→45%..95% 36 格进度条、无锁只读子系统状态与底部 24 行 `msgbuf` 尾巴），`NativeLegacyDisplay` 接管后永久停绘。实机确认 92% 切入 Apple logo。
3. **外放 Audio HAL（Item #9）首次打通 `audiomxd` 连接 + ADSP 诊断/重试**：
   - `package/audio/EnumaAudioHal.cpp` 补齐 `NativeSandboxGrantProcess = "audiomxd,mediaserverd,coreaudiod"`、将 `sample rate` / `min` / `max` 修正为 Q32.32 固定点（`48000ULL << 32`）、`terminal type` 改为 `'spkr'`、并按上游 `sheng`/`evb10` 结论将 `transport type` 改为 `'thun'`（`0x7468756e`）。
   - 实机证据：`05733a07` `COM4 audio` 首次出现 **`AUDIO_HAL pub=0x10001`**（`newUserClient` 调用 1 次、失败 0 次），`AUDIO st=3 amps=8/8 amp_rc=0 lpass=0 lpass_rc=-2`（已精确透传 `LPASS_ERR_NOENT`，区别于原 `-5`）；控制中心音量条仍灰（`sio=0 ctrl=0`，待激活为默认外放路由并接入 `.cache/firmware/adsp/adsp.mbn`）。
4. **`COM4 crash`（16 帧冷路径抓栈）+ `COM4 gpu` 上线，定位两项用户态根因**：
   - `profiles/enuma/kern-exit-object.py` + `package/usb/EnumaUsbCdc.cpp` 实现零热路径开销的 `enuma_crash_ring[8]`（16 帧回溯、过滤 `sig=9 ns=15` `launchd` 级联清杀）与 `COM4 gpu`（`cb0_fsr`/`rbbm`/`GPU_TBL`/`GPU_REC`）。
   - **控制中心亮度条松手黑屏重拉**：已实锤为 `backboardd` 在 GCD 串行队列内抛出未捕获 `NSException` 触发 `SIGABRT`（`#3 +239s backboardd pid=56 sig=6`；`KTZ8866 sp=56 goal=1577 ms=0 ctrl=0` 排除硬件背光故障）。
   - **Apple logo ~60s 额外等待**：实锤为 `CollectionsPoster` 卡死在 `+[UIScreen initialize] → _loadInitializationContext → __dispatch_once_wait`，~60s 后被 `OS_REASON_LIBXPC (ns=7 code=0x3)` 强杀才放行 `SpringBoard`。
   - **多进程 Metal 边界**：验证 `PosterBoard`/`WidgetRenderer` 暂不宜加入 `NativeSandboxGrantProcess`（会卡锁屏首帧）；保留 `"backboardd,iconservicesagent,Preferences"` 实机 `GPU_TBL cpu=11 mk=11 rm=9 live=2 err=0` 零错。
5. **Wi-Fi QCA6390（Item #8）推进至 ER0 稳定收包**：
   - 修复 `MHICTRL`/`MHIDATA` 窗口错位、`MHICFG` 清零 `NHWER`、4 KiB 对齐 Ring、`MME=MMC`、`MHI_CMD_RESET_CHAN` 重试、恢复 `kIOMapDefaultCache` 对齐 SMMU CB6 `MAIR0[0]=0xFF (WB-IS)` + `PARF_NO_SNOOP_OVERRIDE`。
   - 实机证据：`05733a07` `iatu0=0x00010400 rc_cmd=0x02010201`（确认 `ee_ev_seen=1, er_rp_idx[0]=4` 已通过 ER0 收到 `EE=AMSS` 等 4 条事件；当前卡在 `START_CHAN(20)` 未被固件消费 `rc=-110`）。
6. **电源/触控稳态与离线源码路径规范化**：
   - `EnumaBattery.cpp`：电脑 USB `pc_usb_host` 锁 `ICL_OVERRIDE` 稳住 `BATT icl=500 rb=500`（插支持 BC1.2 CDP 的独立供电 Hub 自动拉至 `1500 mA`），新增 `ext` 6s 与 `IsCharging` 9s 降落去抖；`EnumaTouchDriver.cpp` 熄屏（`enuma_bl_diag[3]==0`）抑制触控上报。
   - `EnumaFirstBootPrefs.c`：修正 `systemgroup.com.apple.lsd.iconscache` 三级目录属主为 `501:501`。
   - 离线源码树由 `/root/enuma-step10/offline-sources` 原子迁至 `/opt/unixnu-sources`（保留软链，`git grep` 0 残留，`bk check inputs --deny-history` 0 报错）。

## 2. 主机单测与构建验证
- `test_wifi`（WSL clang ASan+UBSan）：**11/11 PASS**
- `test_audio`（WSL gcc + clang ASan+UBSan）：**8/8 PASS**
- GMU `A650GmuSetPerf` 恢复行为单测（clang ASan+UBSan）：**5/5 PASS** + AArch64 交叉编译零警告
- `bk build --to bootimg`（`/opt/unixnu-sources` + ext4 `.bk-cache`/`.bk-work`）：通过，ADT 门禁通过，`bootimg-0.bin` SHA256 `05733a0731661675ed54b2ba19e891520288e68b5029a6229f966e83a6280d42`。

## 3. 已知遗留现象（下一阶段收口）
- **熄屏后仍会偶发短时亮屏再熄屏**：即使加上 `ext` 6s / `IsCharging` 9s 去抖与熄屏触控抑制后仍复现，需排查电源键 GPIO/SPMI 中断或 `backboardd`/`SpringBoard` 定时唤醒事件。
- **从桌面熄屏后仍能看到极暗桌面图标**：当前只关 KTZ8866 LED 背光（`lvl=0`），未发 DSI `DCS_SET_DISPLAY_OFF (0x28)` 或将扫描帧清黑。
- **`backboardd` 亮度条松手 `NSException` 具体原因**：需在 `enuma_crash_record_cold()` 增补 `copyin` 读取 `libc++abi` `abort_message` 字符串。
- **Audio 音量条解灰 + `adsp.mbn` 出声**、**Wi-Fi `START_CHAN(20)` `rc=-110`**、以及已审计完备的 **性能优化 Top 5**（CP SMMU `table_mode=2`、Display Early-Retire、GPU/CPU 事件唤醒、触控 250Hz）。
