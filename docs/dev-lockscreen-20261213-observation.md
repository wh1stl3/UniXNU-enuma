# `enuma` `dev` 首进 iPadOS 17.7.11 锁屏观察（2026-12-13）

**状态**：`self-checked`（真实 UFS 持久根卷 + 持久 Data Store 下**首次进入 iPadOS 17.7.11 锁屏**；当前 `hid-binding` 仍为 `EnumaHidStandin` 占位、无真实触控输入，阶段不提升）。

---

## 1. 本轮定位链路与改动（三步连推）

1. **`SB/chain` 24 帧扩展（`00525695…`）**：
   - `candidates/bootprogress-live-banner-20261128/{wait-probe.inc,wait-chain.h}` 将 `SB/chain` 采样与轮播扩展至 24 帧（`F1-4`–`F21-24`），`reviewer`（`6533d33a`）**ACCEPT**；刷入 `d0fd0840`（claim `.cache/enuma-dev-sb-chain-f24-flash-20261213.claimed`）后经 `vision`（`cc2e7410`）转录 `VID_20261213_165700.mp4` 完整 24 帧，精确符号化出 `SpringBoard` 卡在 `SBSetupManager` → `_Internal_BYSetupAssistantNeedsToRun` → `-[MCProfileConnection(CloudConfiguration) shouldShowCloudConfigurationUI]` → `waitForMigrationIncludingPostRestoreMigration:`（同步等待 `profiled`）。
   - 同时确认前轮建好的 LaunchServices 数据库已跨重启持久保留（`DS pg=58670/58676`，本轮 `lsd` 直接待机 `reg=0 total=2`）。
2. **`MC_CLOUD_UI_TEXT_FIXUP`（`1078fae5…`）**：
   - `profiles/enuma/package.py` 新增 8 字节 `dyld_shared_cache_arm64.11,360d2ec,ffc301d1f85f03a9,00008052c0035fd6`（`-[MCProfileConnection(CloudConfiguration) shouldShowCloudConfigurationUI]` → `mov w0, #0; ret`），`reviewer`（`3ea855f4`）**ACCEPT**；刷入 `d0fd0840`（claim `.cache/enuma-dev-mc-cloud-ui-fixup-flash-20261213.claimed`）后经 `vision`（`cc2e7410`）转录 `VID_20261213_171218.mp4` 完整 24 帧，确认 `SpringBoard` 已进入 `-[SpringBoard _completeStartupAfterMainSceneConnect:]` → `-[SBIconController init]` → `-[SBHIconManager init]`，卡在 `-[CHSWidgetExtensionProvider _lock_loadContentInitiallySynchronouslyIfNecessary]` 同步等待 `chronod`。
3. **`CHS_WIDGET_SYNC_TEXT_FIXUP`（`1c0c7af0…`）**：
   - `profiles/enuma/package.py` 新增 4 字节 `dyld_shared_cache_arm64.05,6ce374c,ff8301d1,c0035fd6`（`-[CHSWidgetExtensionProvider _lock_loadContentInitiallySynchronouslyIfNecessary]` → `ret`），`reviewer`（`ef06e88b`，方案 B 审查，未经 `deep_reviewer`）**ACCEPT**；刷入 `d0fd0840`（claim `.cache/enuma-dev-chs-widget-sync-fixup-flash-20261213.claimed`，`4.333s`）并 `fastboot reboot` 后，用户实机确认**已进入锁屏**。

---

## 2. 临时绕行登记

- **`MC_CLOUD_UI_TEXT_FIXUP`**（`dyld_shared_cache_arm64.11,360d2ec,ffc301d1f85f03a9,00008052c0035fd6`）：
  - **现象**：`SpringBoard` `SBSetupManager` 同步等待 `profiled` 云端配置迁移回复。
  - **绕过方式**：`shouldShowCloudConfigurationUI` 入口返回 `NO`。
  - **代价**：跳过 MDM/云端配置 UI 检查。
  - **解除条件**：在持久 Data 卷写入 `UniXNU/scripts/seed-data-skip-setup.py` 等价 5 个 plist（含 `MCForceShowCloudConfigurationUI=false`、`SetupDone=true`）后移除。
- **`CHS_WIDGET_SYNC_TEXT_FIXUP`**（`dyld_shared_cache_arm64.05,6ce374c,ff8301d1,c0035fd6`）：
  - **现象**：`SBHIconManager` 首次初始化同步等待 `chronod`（`sheng-lite=2` 下未回复，同类卡点见 `UniXNU/docs/zh/devices/venus.md:405`）。
  - **绕过方式**：`_lock_loadContentInitiallySynchronouslyIfNecessary`（`void`）入口直接 `ret`。
  - **代价**：跳过首次启动同步加载小组件扩展。
  - **解除条件**：放开 `chronod` 并确认其正常响应 `ChronoServices` XPC 后移除。

---

## 3. 遗留与下一步

- 当前 `hid-binding` 仍为 `EnumaHidStandin` 占位，锁屏尚不可触控操作；下一步对接 `enuma` 真实触控面板驱动，完成后执行断电重启持久交互验收。
