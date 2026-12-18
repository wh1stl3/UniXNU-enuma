# `enuma` 并行收口与 `NativeMetal` A650 阶段 3 实机验证报告（2026-12-18）

## 1. 基线与保护纪律
- **目标设备**：`d0fd0840`（Xiaomi Pad 5 Pro 5G `enuma`，SM8250-AC / Adreno 650 / iPadOS 17.7.11 `21H461` / XNU `10063`）。
- **常驻 `boot_a` 基线（已全部实机验收通过并刷入）**：
  - `UniXNU-enuma@ad83784`（`AdrenoMetal@bfb49d4`，100% 保护原 `.cache/firmware/adreno/gpuaddon.bin` 与 `owner-trust.bundle` 不被覆盖，通过 `ENUMA_METAL_BACKEND=native|adreno` 切换）。
  - 包含本轮已实机验收并刷入 `boot_a` 的三项关键修复：`728a901`（原厂 `qcom,k81` 4500 mV JEITA 对齐）、`57ac033`（Wi-Fi 1024B TLV 边界截断 + CN 信道表）、`ad83784`（PM8150B `TERMINATE` 60s 节流自动续充踢醒）及 `33dd7d3`（无锁 `ramoops` `0xB03E0000` 快照与 `!!!FB` 带外秒切 `fastboot`）。

---

## 2. 轨道 1：Wi-Fi `Ciallo～(∠・ω< )⌒☆` 消失问题诊断与实机验收（`57ac033`，PASS & 已刷入 `boot_a`）
### 根因实证
- 修复前通过 `COM4 wifi` 实测确认内核 `ath11k` 已收到 `Ciallo` 5G（`5240 MHz -37 dBm`）与 2.4G（`2442 MHz -18 dBm`）Beacon，但 `nw_bss_info.ie[384]` 硬截断 >384B 的 Wi-Fi 6 160 MHz Beacon，导致末尾 TLV 被拦腰截断、iOS `wifid` 丢弃该 BSS。
### 修复与单测
- `scripts/build-enuma-ath11k-wifi.py`：将隔离工作区 `nw_abi.h` 的 `ie[384]` 扩至 `ie[1024]` + `raw_ie_len`，`nw_mainline.c` 按完整 TLV 边界截断，重编 `libEnumaAth11kWifi.a`（113 objs，`1,949,680 B`）。
- `package/wifi/WifiScanResult.h`：新增 `sheng_wifi_tlv_fit_len()` 并在 `sheng_wifi_scan_result_stamp()` 强制 TLV 边界截断；新增 `package/wifi/test_wifi_tlv.c`（gcc ASan+UBSan 5/5 PASS）。
- `package/wifi/EnumaAth11kNet.cpp`：补齐 CN 2.4 GHz 信道 12/13（`2467, 2472`）与 5 GHz 信道 52–144（`5260..5720`）。
- `package/wifi/EnumaAth11kStack.cpp`：`WCN_WIFI_BSS` 输出追加 `ssid_len=%u ie=%u/%u`。
### 实机对比（`d0fd0840` `COM4 wifi`）
- 修复前：所有 >384B Wi-Fi 6 Beacon 均被硬截断在 384B，末尾 TLV 畸形。
- 修复后（`bootimg-0.bin` `8cf30ebd…`，已刷入 `boot_a`）：
  - `WCN_WIFI_BSS[9]: 5240MHz -36dBm 80:2d:1a:59:85:2b caps=0x1831 WPA/2 ssid_len=27 ie=506/506 "Ciallo..."`
  - `WCN_WIFI_BSS[11]: 2442MHz -18dBm 80:2d:1a:59:85:2a caps=0x1c31 WPA/2 ssid_len=27 ie=532/532 "Ciallo..."`
  - 同时 `CU-5JFK-5G` (`389/389`)、`CU-5JFK` (`400/400`)、`Redmi_9078` (`416/416`) 全部 0 字节截断完整透传；`msi=819(att=1,rc=0)`、`dma=42558K(fail=0)`、`en0=1`、`ctl=sess:1/conn:1`、`bss=15`、0 崩溃。

---

## 3. 轨道 2：PM8150B `TERMINATE` 自动续充踢醒（`ad83784`，PASS & 已刷入 `boot_a`）
- 在 `package/power/{Pm8150bPdPhy.h,Pm8150bPdPhy.c}` 新增 `enuma_buck_should_kick_terminate()`，当 `ext=1`、`target_chg_en=1`、`latched_full=0`、`usbin_healthy=1`、`stage == TERMINATE(5)`、`soc_pct < 100` 且 `max_volt_mv + 40 < target_fv_mv` 时允许触发踢醒（60s 冷却节流）。
- 在 `package/power/EnumaBattery.cpp` 的 `updateFastCharging()` 接入 `PMIC_CHGR_ENABLE_CMD` `0x00 -> IOSleep(20) -> 0x01` 脉冲，拔线时重置冷却时间戳。
- 主机单测：`test_fastchg`（gcc ASan+UBSan）**14/14 PASS**（含 `test_terminate_auto_kick_recharge`）；`test_enuma_arkv_package` + `test_enuma_memory_adoption` **17/17 PASS**。
- 实机 `COM4 batt` 验收：`BATT_SMB5 chgr=0x03 icl=1500 rb=1500 fcc=2000 fv=4500`，电芯 `m_mv=4476 m_ma=+360 m_soc=99 m_t=23`（随后 `m_mv=4492 m_ma=+332 chgr=0x04` 恒压尾段正常续充）。

---

## 4. 轨道 3：`NativeMetal` A650 Gen6 阶段 3 实机点亮与里程碑（L1 硬件闭环首通，L2 待复测；`boot_a` 保持 `AdrenoMetal` 基线）

### 逐级攻破的 3 个 A650 硬件/协议卡点
1. **卡点 1：`CP_PROTECT_STATUS (0x0824) = 0x0060b608`（`ACCESS_VIOLATION | CP_HALTED`）**
   - **定位**：`EnumaA650HwInit.c` 已在内核侧写入 `0xb608..0xb60c`（`TPL1_BICUBIC_WEIGHTS_TABLE`）并通过 `A6XX_PROTECT_NORDWR(0x0b608, 0x0007)` 锁为内核保护区；用户态 `pm4-a650/src/ib_writer.cpp` 初始化 IB1 再次写入导致 A650 CP 停机（`IB1_REM=0x1d4`）。
   - **修复**：在 `a650_reg_guard.hpp` 嵌入全部 **39 条 `enuma_a650_protect[]` 硬件保护区间**，所有用户态 `emit_pkt4`/`emit_reg32`/`emit_context_reg_bunch` 自动跳过受保护寄存器。
   - **实机验证（CDHash `da720c3a`）**：`CP_PROTECT_STATUS` 归零，整条 IB1 首次 **100% 执行完毕**（`CP_IB1_REM_SIZE=0`，`rptr=wptr=0x5c`）。
2. **卡点 2：`SMMU Translation Fault (fsr = 0x80000402)`**
   - **定位**：A650（Gen6）上 `PC_CCU_FLUSH_COLOR_TS (29)` / `PC_CCU_FLUSH_DEPTH_TS (28)` / `PC_CCU_RESOLVE_TS (26)` 强制要求 4-dword 合法 GPU 地址，但此前按 A7XX 发射了 1-dword（及 `EV_DST_ONCHIP` 片上写入）。
   - **修复**：在 `ib_writer.hpp`/`ib_writer.cpp` 跳过 `EV_DST_ONCHIP` 与 `emit_a750_bv_wait_for_br()`；对 1-dword `*_TS` 事件自动补齐已映射 scratch VA 为 4-dword，无 scratch 时降级为安全 1-dword `CACHE_FLUSH (6)`。
   - **实机验证（CDHash `0738a0eb`）—— L1 硬件闭环 100% 首通！**：
     - 首帧闭环：`sub19=3, wait6=3, flips=4, GPU_REC n=0, fsr=0x400, rbbm=0x1, coh=0xf`；
     - 连续渲染压测：**`sub19=472, wait6=472, flips=439, GPU_REC n=0, rbbm=0x1, rptr=wptr=0x1f3b`**，系统完整启动至锁屏（充电音触发）。
3. **卡点 3：屏幕黑屏 / `backboardd` 报错 `ubwc_implicit`（`Emit(UnsupportedFeature)`）**
   - **定位**：诊断探针捕获 `NMV2_COMMIT_ERR crc=-3 (ubwc_implicit tok=22 allow=1 cap=0x7 fmt=80 1600x2560 stride=6400)` — `NativeAdrenoMetalV2` 仍按 A740 规则分配 UBWC 4.0 纹理，在 `batch_builder.rs` 校验拒帧，导致主屏缓冲未渲染输出。
   - **修复**：在 `pm4-a650/src/ubwc_a740.cpp` 关闭 A650 上的 A740 UBWC 4.0（回退至 A650 原生 `TILE6_3` / `LINEAR`），主机 `pm4_a650_test` PASS（`words=195 pkt4=87 pkt7=11 forbidden_pkt7=0 forbidden_regs=0 forbidden_events=0`）。
   - **当前产物**：已于 `macos-vm` 完成编译与 4 KiB 签名（CDHash `a9cb8205f04e7e57a5401f166516bd1c18bdbe2d`），打包为 `out/boot-nativemetal-a650.img`（`179 MiB`），补丁已全部沉淀至 `patches/native-metal/`。

### 下一步（恢复 `NativeMetal` 测试时直接接续）
1. 将 `d0fd0840` 切入 `fastboot`，直接执行 `fastboot -s d0fd0840 boot out/boot-nativemetal-a650.img` 验证 `a9cb8205` 锁屏点亮（L2 `snap preview` 画面检查）。
2. L2 通过后移除 `macos-vm` `NativeAdrenoMetalV2.mm` 中临时诊断探针 `nm_v2_diag_abort_commit_err`，重编干净版完成 L3 10× 滑动 A/B 基准（门禁：`Avg >= 95 FPS / P50 <= 9.5 ms / jank33=0 / GPU_REC n=0`）后再决定是否刷入 `boot_a`。
