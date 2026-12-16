# enuma 夜间全自动日用化适配实机观察（2026-12-17）

- **设备**：小米平板 5 Pro 5G（`enuma`，SM8250-AC，iPadOS 17.7.11 `21H461`，`fastboot` 序列号 `d0fd0840`，`COM4 VID_1209&PID_316D`）
- **状态标签**：`self-checked`（bring-up 正式阶段不提升；各项按实机可观测证据诚实标注阶段，未完成用户端到端功能验收者不标“已完成”）
- **最终提交**：`UniXNU-enuma@2eb4715` / `uefi-enuma@83b8a3f`（含 `Binaries/enuma/RawFiles/uefipil.cfg` 修正） / `UniXNU-sm8250-common@987a4e2`
- **最终实机验证镜像**：`out/current/bootimg-0.bin`（SHA-256 `3c358d7fcfac02c2d0b1e11c81866e0ef3a593c2e45312d1c8e3a3f529a988ae`），验证结束后设备已安全停在 `d0fd0840 fastboot`。

## 实机核心突破（`3c358d7f…`）

1. **Wi-Fi QCA6390（Item #8）— `QMI READY (qmi_st=12)` + `HTC READY` + `en0` 挂载上电（待值守连网验收）**：
   - 修复 4 项根因：(a) 32 MiB CB6 IOVA arena 支持跨 chunk 连续 IOVA 分配，首次 `REQUEST_MEM_IND` 即通过；(b) 内嵌真实 `m3.bin`（266,684 B）并修复 `qca6390_qmi_wlfw_init()` 遗漏赋值 `qmi->m3_addr`/`qmi->m3_size` 及 `HOST_CAP` `m3_support`/`m3_cache_support` TLV；(c) 补齐 QRTR 流控 `QRTR_TYPE_RESUME_TX (7)` 自动回包 + 4 槽轮转 TX DMA 缓冲（跨过第 10 包流控窗口，29 片 `bd_k81.elf` 全通）；(d) 修正 `kQca6390TgtCeCfg` CE7 与 `CE_ATTR_FLAGS=2`。
   - `COM4 wifi` 实机证据：
     ```text
     WIFI st=8 rc=0 vid=0x110117cb bar0=0x100000 mhi=0x01000000 ee=2 mst=2 rdy=1
     WIFI BAR0 [0]=0x00000100 [8]=0x00000101 [28]=0x00220000 [48]=0x02030001 [100]=0x00290001 [108]=0x0000000c
     WIFI QMI qrtr_rx=41 wlfw_port=1 qmi_st=12
     WIFI_NET att=1 pwr=1 st=0 ioctl=0 last=0 scan=0 rx=0 tx=0
     ```
   - 结论：`WLAN_MODE_RESP (0x0022) err=0x0000`、`htc.ready=1`、`en0` 挂载且上电（`att=1 pwr=1`），全程零 `SYS_ERR`、零 SMMU 故障；仍待用户值守执行 AP 扫描/连接/上网实测后方可标“最终完成”。

2. **外放与麦克风（Item #9 & Item #20）— 彻底消除 ADSP PIL Panic，TZ `PAS_AUTH_AND_RESET r0=0`（`lpass=1`，待 GLINK 握手与真出声验收）**：
   - 跨仓比对 `uefi-enuma`、`NuwaAdsp.cpp`、`nuwa_systemos.c` 与 `fdt-live.dts` 定位并修复 6 项问题：(a) `uefi-enuma/Binaries/enuma/RawFiles/uefipil.cfg` 旧版 `[SPSS]`（`0x8BE00000`）落在 `adsp_region`（`0x8BB00000..0x8E000000`）内部导致 XPU SError panic，已迁至 `0x8E000000` 并重编 `SILICIUM_UEFI.fd`；(b) `EnumaAudioDriver.cpp` `vnode_open/close` → `vnode_lookup/put`（消除内核线程 `vnode_rele_ext` panic）；(c) `getPhysicalAddress()` → `getPhysicalSegment(0, &segLen, kIOMemoryMapperNone)`；(d) 补齐 SM8250 独立 LPASS ARC 电源轨 `lcx.lvl` + `lmx.lvl`（`0x180 TURBO`）RPMh AMC 投票；(e) 修正 AOSS QMP 偏移、SMP2P `OUT=443/IN=429` (`"slave-kernel"`)、SMEM `pad_hdr` 步长与 GLINK 5 处握手逻辑（含 `glink_sleep_us`）；(f) 落地 Item #20 4 麦 DMIC `BoleroTxMacro.{h,c}` 与 `OPEN_READ_V3`/`READ_V2`。
   - `COM4 audio-retry` 实机证据：零 panic，`AUDIO st=3 amps=8/8 amp_rc=0 lpass=1`，`AUDIO_PIL sub=11 r0=0x0`（TZ 验签与复位全部通过，停在 GLINK `apr_audio_svc` 握手 `lpass_rc=-16`，待继续排查 ADSP GLINK 唤醒并验证真出声）。

3. **完整桌面图标 + Fixup 清理（Item #7 & Item #11）**：
   - 对照已出图标的 `nuwa@2b081aa`，在 `EnumaFirstBootPrefs.c` 补齐全部 5 处 `0777` `com.apple.IconsCache` 路径并新增一次性旧缓存 `.stale` 清理（`/private/var/mobile/Library/SpringBoard/.enuma-icons-cleared`）；切换 `sheng-lite=1`、扩展 `NativeSandboxGrantProcess`（含 `iconservicesagent` 与 `CollectionsPoster` 等 11 进程）、移除 `BB_PRESENTER_TEXT_FIXUP`（`backboardd,8ba08`）。
   - 实机证据（修正锁屏判据为 `flips >= 8` 后复测 `3c358d7f…`）：`t=90s` 为 Apple logo/初始化首帧（`flips=4`），**`t=168s` 真正进入锁屏（`flips=22→24`）**，`GPU_AP mode=2`（`GPU_TBL cp=6 mk=7 live=3 peak=3 err=0`），`audiomxd` 已同步音量（`vol_q8=-9083`），`COM4 crash` 中 `backboardd`/`SpringBoard`/`iconservicesagent`/`CollectionsPoster` 全部零崩溃；`t=90s→168s` 的 ~70s 等待仍存在待后续优化。待用户值守目视确认桌面图标。

4. **基带 5G/4G + 短信（Item #14，SDX55M Phase 2）**：
   - 落地 `package/baseband/EnumaBasebandDriver.cpp` + `coachz_baseband.cpp` 编译链接、`/arm-io/baseband` + `/chosen/coachz-baseband=1` ADT、`enuma-baseband=1`、`COM4 bb` 诊断与纯内存/只读 `Sdx55Rmtfs`（严格零 UFS 分区写入）。
   - 实机证据：UEFI `CB7` Stage-1 SMMU 在 XNU 侧零故障开启（`SMMU[82/83] smr=0x80001d00/0x80001d01 cb=7 sctlr=0x167`），`COM4 bb` 输出 `BB st=3 rc=-2`（PCIe2 建链阶段，零 panic、零拖慢开机）。

5. **快充 Tier 3（Item #4）+ Settings 切 Tab 延迟优化（Item #13/#16）+ 摄像头 Phase 1（Items #21/#22）**：
   - `Pm8150bPdPhy` + 双 `Bq25970Pump` 接入 `EnumaBattery.cpp`（严格双电芯 JEITA/压差安全门禁，PC USB 强制关闭），实机 `BATT_WAKE ext=0 chg=0 adp=0` 零断流；
   - 移除 `sheng-gpu-bo-contig=64`（消除 163ms 物理连续内存扫描）、新增 `enuma_cpufreq_kick()` 并由触控瞬时唤醒 CPU+GPU DVFS、提升 `touch_boost` L3 地板 `85%→100%`、关闭常规提交的 112-word WC 环读回；
   - 落地 `package/camera/{Pm8008Regulator,Sm8250Camss,EnumaCameraSensor,test_camera}` 离线核心骨架。

## 全套主机验证（9/9 套件 100% PASS）

- `test_wifi` (gcc ASan+UBSan): **11/11 PASS**
- `test_audio` (gcc ASan+UBSan): **11/11 PASS**
- `test_thermal` (gcc ASan+UBSan): **2/2 PASS**
- `test_fastchg` (gcc ASan+UBSan): **5/5 PASS**
- `test_nvt36523` (gcc ASan+UBSan): **3/3 PASS**
- `test_baseband` (gcc & clang ASan+UBSan): **ALL PASS**
- `test_camera` (gcc & clang ASan+UBSan): **5/5 PASS**
- `scripts/test_enuma_adt_gate.py`: **6/6 PASS**
- `scripts/tests/test_enuma_arkv_package.py`: **13/13 PASS**
