# enuma 第三方 `.ipa` 侧载与本机免电脑安装闭环验证报告（2026-12-19）

## 1. 概述与目标
- **目标设备**：`enuma`（`d0fd0840`，Xiaomi Pad 5 Pro 5G，SM8250-AC / Adreno 650，iPadOS 17.7.11 `21H461`，XNU `10063`，210 GiB Data 卷，`1536×2458` 120Hz，`slot=a`）。
- **实现目标**：在不修改只读基座 `UniXNU/`、不跨用 `nuwa` 资产、保留工作树既有 `NativeMetal` A650 改动的前提下，落地**内核运行期 AppSync + 用户态 AppSync 套件 + 机内 4 KiB 自动重签 + 本机原生 `IPAInstaller.app`**，实现完全脱离电脑的 `.ipa` 下载、重签、安装、冷启动与跨重启持久化闭环。

## 2. 上游参考与许可登记
| 组件 / 路径 | 参考来源 | 许可证 |
| --- | --- | --- |
| `profiles/enuma/kern-trustcache-object.py` | `UniXNU-sheng/patches/xnu-12377/sheng-appsync-user-trust.patch` | `APSL-2.0` |
| `scripts/appsync/{AppSync.m,Signing.h,Signing.m,appinst.m,macho.py,signer.py}` | `UniXNU-upstream/scripts/appsync/` | `GPL-3.0-or-later` |
| `scripts/appsync/{ldid-library.cpp,ldid-adhoc.patch}` | `UniXNU-upstream/scripts/appsync/` (`ldid` `af86971`) | `AGPL-3.0-or-later` |
| `libunixnu-ldid.dylib` 内嵌依赖 | `libplist` `2.7.0` / `OpenSSL` `3.5.5` | `LGPL-2.1+` / `Apache-2.0` |

## 3. 落地架构与文件清单

### 3.1 内核运行期 AppSync（XNU 10063）
- [kern-trustcache-object.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/kern-trustcache-object.py)：实现可变 `trust_cache_rt_storage`、`appsync_enabled()`（默认开启，boot-arg `appsync=0` 一键禁用）、`appsync_is_user_code()` 与 `appsync_trust_user_code()`（仅对 `/private/var/.../*.app/...` 下经 `cs_blob_init_validated` 校验通过的 4 KiB 签名 CDHash 动态注册入 v2 trust cache，互斥锁去重、单次启动上限 `65536`，保留 VM 代码页哈希校验），导出 `enuma_appsync_count`。
- [ubc-object.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/ubc-object.py)：在 `ubc_cs_blob_add()` AMFI 查表前调用 `appsync_trust_user_code(vp, tmp_blob.csb_cdhash, cd ? cd->hashType : 0)`。
- [arkv-objects.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/arkv-objects.py)：在 `kern_exec.c` 清除用户 `.app` 主程序的 `load_result.platform_binary` 标志；通过 `native_gpu_addon_mount()` 叠加 `appsync-lib -> /usr/lib`（探测 `/usr/lib/libmis.dylib`）、`wifi-bin -> /usr/libexec`、`appsync-helper -> MobileInstallationHelperService.xpc`、`appsync-coreservices -> /System/Library/CoreServices/SpringBoard.app`。
- 构建接线：[link-support.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/link-support.py)、[merge-filelist.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/merge-filelist.py)、[bootstrap-link.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/bootstrap-link.py)、[final-link.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/final-link.py)、[profile.json](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/profile.json)。
- 诊断与持久化辅助：
  - [EnumaUsbCdc.cpp](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/package/usb/EnumaUsbCdc.cpp)：`COM4 status` 输出 `| appsync=%u`；同时修复了 GMU IFPC 折叠 GX 域后 `COM4 reboot-fastboot` 裸读 GX MMIO 挂死总线的问题，并将 `SCM_HALT_PMIC_ARB`（`0xC2000901`）传参修正为 `x1=1, x2=0`（同步修正 [pe-init-object.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/pe-init-object.py)）。
  - [EnumaAutotestCore.c](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/package/usb/EnumaAutotestCore.c)：白名单放行 `/private/var/installd` 只读检查。
  - [EnumaFirstBootPrefs.c](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/package/EnumaFirstBootPrefs.c)：预置 `/private/var/installd/Library/{Caches/com.apple.mobile.installd.staging,MobileInstallation}`（`64:64`）；并在 `launchd` 启动前将解包且 4 KiB 签名的 `IPAInstaller.app` 复制到 `/private/var/staged_system_apps/IPAInstaller.app`（`enuma_stage_ipainstaller_app`）。

### 3.2 用户态 AppSync 套件、机内 4 KiB 重签与 `IPAInstaller.app`
- `/usr/lib/libunixnu-ldid.dylib`：在 `macos-vm` 基于 `iPhoneOS16.5.sdk`（`arm64-apple-ios16.5`，4 KiB 签名）编译 OpenSSL 3.5.5 + libplist 2.7.0 + ldid `af86971`，供 `UniXNUAppSync.dylib` 在机内对任意未签/16 KiB 签名/过期 `.app` 执行 4 KiB Ad-hoc 重签。
- `/usr/lib/UniXNUAppSync.dylib`（[AppSync.m](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/AppSync.m)、[Signing.m](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/Signing.m)）：re-export `Foundation`（`300.0.0 / 2602.0.0`），hook `installd` / `MobileInstallationHelperService` 的 `MICodeSigningVerifier` 与 `SpringBoard` 的 `FBSSignatureValidationService trustStateForApplication:`（返回 `8`）。
- `21H461` 最小 Foundation re-export 叠加：[patch_21h461_bins.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/patch_21h461_bins.py) 为 `installd`、`com.apple.MobileInstallationHelperService` 与 `SpringBoard` 叠加最小 re-export 并保留原 Identifier 与 Entitlements（4 KiB 签名）。
- `/usr/libexec/unixnu-appinst`（[appinst.m](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/appinst.m)）：支持命令行安装及 `--boot-sync`（开机后等待 `15s` 自动扫描 `/private/var/containers/Bundle/Application` 中用户侧载的第三方 `.app` 并向 `LSApplicationWorkspace` 重新注册）。
- `IPAInstaller.app`（[main.m](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/IPAInstaller/main.m)、[Info.plist](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/IPAInstaller/Info.plist)、[entitlements.plist](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/IPAInstaller/entitlements.plist)）：原生 UIKit 安装器，支持从「文件」选择器或 Safari/「文件」「共享 → 用 IPAInstaller 打开」导入 `.ipa`（`zlib` 解析 `CFBundleIdentifier`，拷贝临时目录安装后自动清理），采用 `UIWindowSceneDelegate` + `UIDeviceFamily=[2]`。
- 打包与签名：
  - [sign_launchd_plist.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/sign_launchd_plist.py)：生成 3-slot `ver=0x20400` detached SuperBlob 签名（字节级自检通过，`7182 bytes`），挂载 [org.unixnu.ipainstaller-setup.plist](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/org.unixnu.ipainstaller-setup.plist)。
  - [repack_appsync_addon.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/repack_appsync_addon.py)：将上述组件与解包 `IPAInstaller.app` 重包入 `.cache/firmware/adreno/gpuaddon.bin`（`23 → 37` 项，100% 保留原有 `AdrenoMetal`/`Turnip`/`EnumaAudio.driver`/`adsp.mbn`/`unixnu-wpa_supplicant` 等成员）及 `owner-trust.bundle`（`+8` 条 4 KiB CDHash）。

## 4. 3 步使用说明

### 方式 A：完全脱离电脑的本机安装（推荐）
1. 在平板 Safari 下载任意已解密的 arm64 `.ipa` 到「文件」（或使用 AirDrop / 局域网网页下载）；
2. 点击桌面 **`IPAInstaller`** 选中该 `.ipa`（或在 Safari /「文件」中直接「共享 → 用 IPAInstaller 打开」）；
3. `IPAInstaller` 自动拷贝临时副本并触发 `installd` + `libunixnu-ldid.dylib` 在机内完成 **4 KiB 重签**与安装，图标随即出现在桌面。

### 方式 B：主机侧局域网辅助投递（[sideload_helper.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/scripts/appsync/sideload_helper.py)）
1. 主机运行 `python3 scripts/appsync/sideload_helper.py serve <app.ipa> --port 8088`（可选先用 `resign` 子命令做 4 KiB 预重签，或直接透传未重签 `.ipa` 验证机内重签）；
2. 平板 Safari 打开主机局域网页面下载 `.ipa` 到「文件」；
3. 用 **`IPAInstaller`** 选中安装即可。

### 一键禁用开关
- 在 boot-args 中添加 `appsync=0` 即可关闭内核运行期动态 trustcache 注册。

## 5. 实机端到端验收证据（`d0fd0840`，`boot-appsync-v10..v15.img`）
1. **脱离电脑下载 + 机内 4 KiB 重签安装 + 冷启动（`boot-appsync-v10.img`）**：
   - 使用仅带 16 KiB 签名的未预重签测试包 `EnumaAppSyncTest.ipa`，由平板 Safari 从 `http://192.168.1.2:8088/` 下载后经 `IPAInstaller` 纯本机安装成功并冷启动进界面；
   - `COM4` 实测：`appsync=2`，`CRASH total=2`（仅早启例行项，零 AMFI/FrontBoard 闪退），`/private/var/containers/Bundle/Application` 存在 `IPAInstaller`（`06435873-07B3-442E-9C8F-75C4ED11D2B7`）与 `AppSyncTest`（`8760203E-9B24-43AA-BE7A-CC25AA65478E`）。
2. **`COM4 reboot-fastboot` IFPC 修复实测（`v11..v15`）**：
   - 多次长时运行（>20 分钟）后执行 `COM4 reboot-fastboot` 均秒级切回 `d0fd0840 fastboot`。
3. **跨重启持久化与二次冷启动（`boot-appsync-v14.img` / `v15.img`）**：
   - 重启后 `AppSyncTest` 仍保留在 210 GiB Data 卷并由 `unixnu-appinst --boot-sync` 自动重注册上桌面，点击 **`AppSyncTest`** 再次冷启动正常（`appsync=1`，`CRASH total=3` 无 AMFI/FrontBoard 闪退）；
   - `v15` 将 `IPAInstaller.app` 预置进 `/private/var/staged_system_apps/` 并缩短 `--boot-sync` 延迟，实测可正常出现并完成安装。
4. **全栈零回归**：
   - 210 GiB Data 卷（`UFS hci=0x300 hw=0x40020000 sense=0x0`）、Wi-Fi 自动回连（`en0=1 ip=192.168.1.15` 5GHz `5240MHz` `1200.9 Mbps`）、`1536×2458` 120Hz、29 个原厂 App（`sa=5/0/0/0`）全部正常。
5. **已知现象记录**：
   - 在 `iPad7,1`（`artwork-device-subtype=2732`）伪装下，未声明全尺寸自适应的第三方/极简 UIKit App 会被 FrontBoard 按 `1024×1366` 场景非等比缩放到 `768×1229`（约 `0.833` 横向压缩）；后续如需统一修正，可在 `UniXNUAppSync.dylib` 的 `SpringBoard` hook 中补充经典模式场景尺寸覆盖。
