# enuma 参考 nx789j-hakios-ios26 的 App Store / FairPlay 适配流程（21H461 / arm64）

状态：`self-checked`（静态核对与构建已完成；App Store 登录与安装待设备端点按验证）
参考仓：`GIT-LINCC/nx789j-hakios-ios26`（本地 `D:\Code\PortingiOS\nx789j-hakios-ios26`，HEAD `2399474`）
目标：小米平板 5 Pro 5G（enuma / SM8250-AC），iPadOS 17.7.11 `21H461`，XNU 10063，**arm64**，4 KiB 页

## 1. 参考仓链路到 enuma 的映射

| nx789j（iOS 26 / 23G90 / arm64e） | enuma（iPadOS 17.7.11 / 21H461 / arm64） | 状态 |
| --- | --- | --- |
| `redwood_anisetted`（设备本地 127.0.0.1:6969，ADI/Store AMD/kbsync） | 同一份源码交叉编译为 arm64（`out/stage2-staging/out/bin/redwood_anisetted`），已由 launchd 运行并持久化 `/private/var/hakios_sapd/adi/{state.json,profile.bin,store_profile.bin}` | 已验证运行 |
| `redwood_anisetted` 的 `/store`（Store AMD ADI + `guid`） | 本地 `/store` 返回并持久化 12 hex `store_guid`；`AMSAnisetteProvisionTask` 原生使用 `guid=AMSDevice.deviceGUID`，故 hook 必须让登录 body 的 `guid` 与该 `store_guid` 一致 | v48 已实现 |
| `AMSVerifyCredentialsTask`（Store 登录发包） | 21H461 `AppleMediaServices` 内同名类；URL 来自 bag `authenticateAccount` | 已反汇编确认 |
| `inject_store26.m` 的 `AppInstallDownloadTask` / `AppInstallInstallTask` | `appstored` 21H461：`AppInstallDownloadTask` 只有 `-main`（不是 `-mainWithCompletionHandler:`）；`AppInstallInstallTask -main` 一致 | 已反汇编并适配 |
| `ASDPurchaseManager startPurchase:withResultHandler:` | 21H461 `AppStoreDaemon.framework` 中 `ASDPurchaseManager` 仍有 `startPurchase:withResultHandler:` | 已确认无需改 |
| `inject_fp26.c`（installd 80% 同步解密/重签触发） | `MIInstallableBundle finalizeInstallationWithError:`、`MIExecutableBundle validateSinfWithError:` 均存在；`MIFileManager copyVolumeInfo:forURL:error:` 与 `MIInstallOptions performAPFSClone` 不存在 | 已适配缺方法，并加 `/private/var/tmp/fp26_diag.log` |
| `redwood_fpdec` + `libunixnu-ldid.dylib` 4 KiB 重签 | 已编译 arm64 并接入 `redwood_anisetted` `/v1/fairplay/*`；凭据目录 `/private/var/hakios/fairplay` | 已打包，待 `credential.bin` |
| `fairplayd`/`CoreFP` arm64e 一次性 relay（Intel VM Music 4-HWBP → `SC Info.sidb` → `unfairplay`） | enuma 为 **arm64**（A10X 无 PAC），21H461 无独立 `CoreFP.framework`，`fairplayd.A2` 为静态 arm64；VM 的 CoreFP/fairplayd 只有 x86_64+arm64e | **需专门适配，见第 5 节** |

## 2. 21H461 二进制核对（反汇编/ObjC 元数据证据）

### 2.1 Store 登录链路

提取自 `044-76034-038.dmg`（SystemCryptex）的 21H461 dyld cache 与 root 卷：

- `AppleMediaServices`（arm64，提取文件 `/tmp/ams_ios/AppleMediaServices`）：
  - `-[AMSAuthenticateTask _performAuthenticationUsingAccount:credentialSource:]` `0x191e42224` 调用 `ACAccountStore verifyCredentialsForAccount:options:completion:`；
  - `+[AMSDevice deviceGUID]` `0x191e97ae0` 尾调 `+[AMSDevice uniqueDeviceId]` `0x191e989d8`（读 MobileGestalt `UniqueDeviceID` 并转大写）；
  - `-[AMSAnisetteProvisionTask _createFinishProvisioningRequestWithClientData:error:]` `0x191e394a4` 在 `0x191e395b0` 调 `deviceGUID` 并写入 finish provisioning 的 `guid`（证明 Store AMD ADI 与登录 body 应使用同一 GUID）。
- `Accounts/ServiceOwners/AMSAccountAuthenticationPlugin.bundle/AMSAccountAuthenticationPlugin`（root 卷，arm64）：
  - `-[AMSVerifyCredentialsTask performTask]` `0x6570`：`bag URLForKey:AMSBagKeyAuthenticateURL account:`；
  - `_createAuthenticateRequestEncoder` `0x6fd8`：`mescalType=1`、`requestEncoding=2`，未设置 `includeMMeClientInfoAndDeviceHeaders`（默认 NO）；
  - `_createAuthenticateRequestParametersForAccount:` `0x76ec`：`createSession=true`、`credentialSource`、`guid=AMSDevice.deviceGUID`、`isSilentAuthentication=(credSource==5||6)`、`password`/`homeToken`、`rmp="0"`、`passwordSettings`、`appleId`；
  - `-[AMSMediaServiceOwner _configureAuthenticateTaskWithContext:mediaType:]` `0x3d84`：`setPassword:` 的值来自 `AIDAServiceContext._authenticationResults[AKPassword]`（GrandSlam `com.apple.gs.idms.pet` token，约 480–545 字节），不是 `AKRawPassword`。
- 公开 bag 探测（`bag.itunes.apple.com/bag.xml`，同一请求）：
  - `os=iOS&osVersion=17.7.11&deviceClass=iPad&...product=AppleMediaServices...&profile=Accounts&profileVersion=1` → `authenticateAccount = https://auth.itunes.apple.com/auth/v1/native`；
  - `os=OS X...product=TestFlight...` → `authenticateAccount = https://auth.itunes.apple.com/auth/v1/native/fast`。
  - 对 `/native` 发空 plist 实测 `HTTP 200`、`content-length: 0`、`x-responding-instance: MZAuth:9020...`；`/native/fast` 空请求 `400`；`/native/fast/` 为 nginx `500`。
- 结论：参考仓 `apple-auth` 的 `login_with_pet` 证明 MZAuth 接受“Store GUID 匹配的 AMD ADI + PET token + credentialSource=5”；参考的 `StoreProtocol::macos_accounts` 用 `bag.at("authenticateAccount")`，并且 `guid` 与 ADI finish provisioning 的 `guid` 是同一个 6 字节 Store GUID。enuma 的 `redwood_anisetted` 已为 Store AMD 做 provisioning 并返回 12 hex `store_guid`，所以 v48 在 `guidfix` 模式只把 body `guid` 改成该 `store_guid` 并 `rw_sapd_sign` 重签，其余字段保持原样（native `/auth/v1/native`，不注入 `attempt/why`，不替换明文密码）。
- 参考流中的 `X-Apple-I-MD-LU` 由 anisetted `/` 返回；`hdrs` 模式补齐 MD/MD-LU/Client-Time/TimeZone/Locale，且**不**加 `X-MMe-Client-Info`/`X-Mme-Device-Id`（原生 encoder 默认不带）；同时修复了 `native` 分支 `req = mr` 未回写导致 `hdrs`/`guidfix` 丢失的 bug。

### 2.2 App Store 下载/安装钩子

在 macOS VM 上对 `~/enuma-stage2/21H461-bins/appstored`、`AppStore`、`installd`（均来自 21H461 root 卷，薄 arm64）运行：

```bash
~/bin/ipsw macho info -o ~/enuma-stage2/21H461-bins/appstored | sed -n '/@interface AppInstallDownloadTask/,/@end/p'
~/bin/ipsw macho info -o ~/enuma-stage2/21H461-bins/appstored | sed -n '/@interface AppInstallInstallTask/,/@end/p'
nm -m /tmp/ios17fw/AppStoreDaemon | grep -E '\[ASDPurchaseManager '
```

得到：
- `@interface AppInstallDownloadTask : Task { _coordinator, _didLoadAssetSize, _installID, _install, _installInfo, _package, _downloadResponse }`，唯一实例方法 **`-[AppInstallDownloadTask main]`**；参考代码的 `mainWithCompletionHandler:` 在 21H461 不存在，原 hook 永远不会安装。
- `@interface AppInstallInstallTask : Task { _coordinator, _install, _logKey, _package, _installResponse }`，方法 `-[AppInstallInstallTask main]`（与参考相同）。
- `AppPackage`/`AppInstall` 均继承 `SQLiteMemoryEntity`（ivar `_propertyValues`），hook 内的属性重写逻辑可直接复用。
- 21H461 `AppStoreDaemon.framework` 的 `ASDPurchaseManager` 仍有 `-[ASDPurchaseManager startPurchase:withResultHandler:]`（另有 `processPurchase:withResponseHandler:` 等）。

修改：
- `inject_store26.m`（经 `build_store.sh` 生成）：`orig_app_install_dl_main` 改为 `(id, SEL)`，`hook_app_install_dl_main(id, SEL)`，hook `AppInstallDownloadTask main`；加类未就绪/失败日志与 500ms 有界重试（最多 10 次）。
- `inject_fp26.c`：
  - `rw_fp_mi_try_install()` 对 21H461 缺失的 `copyVolumeInfo:forURL:error:` 与 `performAPFSClone` 标记“已探测”，避免 `rw_fp_mi_all_hooked()` 永远为 false；
  - `MIInstallableBundle finalizeInstallationWithError:` 与 `MIExecutableBundle validateSinfWithError:` 仍按原逻辑安装；
  - 新增 `/private/var/tmp/fp26_diag.log`，记录 `fp26[installd] hooks vol=... copy=... stagecopy=... stageurl=... dp=... apfs=... sinf=... fin=... installd=1` 与 `finalize_fire path=...`。
- `build_store.sh` 的 `rw_fp_daemon_files_present()` 增加 21H461 的 `/System/Library/LaunchDaemons/com.apple.fairplayd.A2.plist`（21H461 实际为 `/usr/sbin/fairplayd.A2`，MachServices 为 `com.apple.fairplayd{,.versioned,.xpc}`，与 23G90 的 H2 plist 名称不同）。
- `build_store.sh` 增加 `AMSKeybag importDiversityBagWithData:` / `importKeybagWithData:` 数据落盘：`/private/var/tmp/server_div.bin`、`/private/var/tmp/server_kb.bin`（0600，长度上限 2 MiB），供后续 arm64 FairPlay relay 复用。
- `redwood_store.log`（appstored）路径：`/private/var/mobile/Library/Caches/com.apple.appstored/redwood_store.log`；`installd` 侧日志在 `/private/var/tmp/fp26_diag.log`；公共诊断在 `/private/var/tmp/store_diag.log`。

### 2.3 FairPlay 相关 21H461 事实

```bash
lipo -info /System/Library/PrivateFrameworks/CoreFP.framework/Versions/A/CoreFP   # x86_64 arm64e
lipo -info /System/Library/PrivateFrameworks/CoreFP.framework/Versions/A/fairplayd # x86_64 arm64e
file "<21H461 root>/usr/sbin/fairplayd.A2"                                       # Mach-O 64-bit executable arm64
plutil -p "<21H461 root>/System/Library/LaunchDaemons/com.apple.fairplayd.A2.plist"
```

- 21H461 root 卷只有 `/usr/sbin/fairplayd.A2`（17 MB，静态链接、仅导出 `_main`），**没有独立 `CoreFP.framework` 镜像**；
- Intel macOS 15.8.3 VM 的 `CoreFP`/`fairplayd` 仅有 `x86_64` 与 `arm64e` 切片，而 iPad7,1（A10X）为 arm64（无 PAC），参考的 `prepare_arm64e_relay.py`（`-arch arm64e` + `ptrauth` + 针对 macOS 15.8.3 `storedownloadd`/`AMPLibraryAgent` 的硬编码偏移）**不能原样在 enuma 上运行**；
- 设备端 `redwood_anisetted` 已实际运行（`/private/var/log/redwood_anisetted.log` 显示监听 `127.0.0.1:6969`，已持久化 `636 B` ADI 与 `508 B` Store AMD profile，`rinfo=84215040`），`/private/var/db/fpsd` 目前为空；`redwood_fpdec.log` 目前为空。

## 3. 可执行的构建与启动流程（本机/VM/设备）

约定：设备 serial 以 `fastboot -s d0fd0840 getvar product` 确认为 `enuma`；`nuwa`（`fe5ed56e`）绝不触碰。设备写操作（`flash`）仍需单独授权；本流程只用 `fastboot boot`。

### 3.1 VM 侧重建（macos-vm）

```bash
# 1) 21H461 stage2 组件（libredwood_fp.dylib / redwood_fpdec / redwood_anisetted / patched installd、AppStore、appstored）
scp <repo>/UniXNU-enuma/out/stage2-staging/src/inject_fp26.c macos-vm:~/enuma-stage2/src/inject_fp26.c
scp <repo>/UniXNU-enuma/out/stage2-staging/build_stage2.sh macos-vm:~/enuma-stage2/build_stage2.sh
ssh macos-vm 'bash ~/enuma-stage2/build_stage2.sh'

# 2) libredwood_store.dylib（v48 的 native/hdrs/guidfix + 21H461 AppInstallDownloadTask main + fairplayd.A2 + kbcapture）
scp <repo>/UniXNU-enuma/out/icloud-staging/build_store.sh macos-vm:~/enuma-icloud/build_store.sh
ssh macos-vm 'bash ~/enuma-icloud/build_store.sh'
```

> 说明：`build_stage2.sh` 第 4 步会重新 patch 21H461 `appstored`/`AppStore`/`installd` 的 Foundation 依赖为 `/usr/lib/libredwood_store.dylib` 或 `/usr/lib/libredwood_fp.dylib`（4 KiB ad-hoc 签名并保留 entitlements）。`amsaccountsd`/`itunesstored`/`amsengagementd` 由 `out/stage2-staging/patch_ams_itunes.sh`（及既有 stage2 产物）维护，保持不变。

### 3.2 Windows/WSL 侧组装镜像

```bash
# 从 VM 回传（路径同前一轮）
# ~/enuma-icloud/out/libredwood_store.dylib        -> out/icloud-staging/out/lib/libredwood_store.dylib
# ~/enuma-stage2/out/lib/libredwood_fp.dylib       -> out/stage2-staging/out/lib/libredwood_fp.dylib
# ~/enuma-stage2/out/bin/redwood_fpdec             -> out/stage2-staging/out/bin/redwood_fpdec
# ~/enuma-stage2/out/bin/redwood_anisetted         -> out/stage2-staging/out/bin/redwood_anisetted
# ~/enuma-stage2/out/daemons/{appstored,AppStore,installd} -> out/stage2-staging/out/daemons/

cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
python3 scripts/icloud/repack_icloud_addon.py \
  --icloud-out out/icloud-staging/out \
  --stage2-out out/stage2-staging/out
PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B profiles/enuma/build.py \
  --cache-root /mnt/d/Code/PortingiOS/enuma/.bk-cache \
  --work-root /mnt/d/Code/PortingiOS/enuma/.bk-work --json
cp -f out/current/bootimg-0.bin out/boot-appstore-stage2-v51.img
```

### 3.3 设备启动与模式

```powershell
. C:\Users\Administrator\AppData\Local\Temp\opencode\com.ps1
Send-ComCmd "fastboot" 800
Start-Sleep -Seconds 10
fastboot -s d0fd0840 getvar product     # 必须为 product: enuma
fastboot -s d0fd0840 boot "D:\Code\PortingiOS\enuma\UniXNU-enuma\out\boot-appstore-stage2-v51.img"
```

启动后通过 COM4 写入模式（`/private/var/ngpu/firmware/ams_mode.txt`）：

```powershell
Send-ComCmd "fw-open /private/var/ngpu/firmware/ams_mode.txt" 800
Send-ComCmd "fw-hex 6e61746976652c686472732c67756964666978" 800   # native,hdrs,guidfix (19 B)
Send-ComCmd "fw-close" 800
```

保持 `/private/var/hakios_sapd/anisette_url.txt` 指向设备本地 `http://127.0.0.1:6969`（loopback 门控的 Path B / FairPlay 依赖该判定）；`SAPD_SIGN_URL` 仍为宿主机 `http://192.168.1.2:8099/sign`（macos-vm 上 `sapd_relay`，PID 8657 类别；重启后需确认存活）。

## 4. 设备端验收步骤（按顺序）

1. **Store 登录（一次点按）**：设置 → 媒体与购买项目 → 继续（弹密码框则输入一次密码）。随后读日志：
   - `/private/var/tmp/store_diag.log`：应出现 `AUTHREQ auth.itunes.apple.com/auth/v1/native ... guid_len=33 ... guid_match_store=...`、`GUIDFIX old_len=33 new=12 ... sig=...`、`AUTHRX auth.itunes.apple.com/auth/v1/native status=200 ...`；
   - `auth200X` 应含 `dsPersonId`/`passwordToken`（`has_dsid=1`），不再是 `failureType=-5000/5020` 或 200 空 body。
2. **appstored 钩子确认**：读 `/private/var/mobile/Library/Caches/com.apple.appstored/redwood_store.log`，期望：
   - `AppInstallDownloadTask main plaintext IPA fallback armed (21H461)`
   - `AppInstallInstallTask SINF propagation armed`
   - 若出现 `class not ready` 或 `hook FAILED`，检查类加载时序并继续排查（v51 已带 500ms×10 重试）。
3. **installd 钩子确认**：读 `/private/var/tmp/fp26_diag.log`，期望 `fp26[installd] hooks ... sinf=1 fin=1 installd=1`（v49+ 自带日志）。
4. **App Store 下载 + 安装**：
   - 在 App Store 下载一个免费 App（建议小体积）；观察 `redwood_store.log` 是否出现 `plaintext IPA rewrite OK`、`AppInstallInstallTask injected rewritten SINF`，以及 kbsync/AMSKeybag 相关行；
   - 若 `AMSKeybag importDiversityBagWithData:` / `importKeybagWithData:` 收到服务器数据，会写出 `/private/var/tmp/server_div.bin`、`/private/var/tmp/server_kb.bin` 并记录 `kbcapture` 日志；
   - 安装到 80% 时 `fp26_diag.log` 应出现 `finalize_fire path=...`，`redwood_anisetted.log`/`redwood_fpdec.log` 出现解密触发记录；未导入 `credential.bin` 时 `redwood_fpdec` 会因无凭据跳过（`no_credentials`），这是预期。
5. **FairPlay 凭据导入后**（见第 5 节）安装才会在 80% 同步完成解密+重签，安装结束即可打开。

## 5. FairPlay `credential.bin`：macOS VM 提取仍是主方案，待适配的是 arm64 relay 执行层

**主方案不变**：与参考仓一致，`credential.bin` 仍由 macOS VM 上同一 Apple ID 的 Music.app 走一次 `FPGenerateKBSync`/服务器授权（4-HWBP 抓取 diversity-bag/keybag），再用 `DrWhax/unfairplay` 解码出 16 字节 `credential.bin`，最后导入 enuma 的 `/private/var/hakios/fairplay`。这里说的“arm64 适配”不是改用别的凭据来源，而是参考仓的 **`arm64e` relay 无法在 enuma（arm64 / A10X）上直接执行**，必须把 relay 的执行层换成 arm64；VM 提取这一环仍然是主线。

参考流程（NX789J 23G90 arm64e）：Intel macOS VM 的 arm64e `CoreFP`/`fairplayd` + `storedownloadd`/`AMPLibraryAgent` 在设备上运行 `e2e_arm64e_wait`，用 VM Music.app 4-HWBP 捕获 diversity-bag/keybag，回灌生成 `arm64e SC Info.sidb`，再用 `DrWhax/unfairplay` + VM `en0` MAC 解码 16 字节 `credential.bin`。enuma 不能照搬的原因见 2.3。

enuma 可执行的适配路线（均保留 macOS VM 提取主线）：

1. **先探测 21H461 原生 `fairplayd.A2` 能否完成 keybag 导入**：v50+ 已将 `com.apple.fairplayd.A2.plist` 纳入 `rw_fp_daemon_files_present()`，`AMSKeybag` 钩子在探测到原生 daemon 时先走 original。若登录/下载后 `/private/var/db/fpsd` 出现 `SC Info.sidb`/`SC Info.sidd`、且 `redwood_fpdec.log` 不报错，则可直接将该 `SC Info.sidb` 交给 `unfairplay`（需按设备实际网卡 MAC 传入 `--mac`，可先用 `scutil`/IOKit 或 Wi-Fi MAC 值确认 6 字节 hex）：
   ```bash
   # 在 Linux/Go>=1.26 主机（unfairplay 克隆后）：
   mkdir -p unfairplay/cmd/probe_arm64e
   cp scripts/fairplay/probe_export.go unfairplay/internal/recovery/probe_export.go
   cp scripts/fairplay/probe_arm64e_main.go unfairplay/cmd/probe_arm64e/main.go
   cd unfairplay && go run ./cmd/probe_arm64e --sinf <任意同账号 app 的 .sinf> --sidb <SC Info.sidb> --mac <device_mac_12hex> --out credential.bin
   ```
   若 `ProbeArm64eSIDB` 对 arm64 sidb 解析失败（格式/派生差异），再进入第 2 步。
2. **用 21H461 `fairplayd.A2` 做 in-process arm64 relay（替换参考的 macOS arm64e CoreFP 执行层；VM 提取主线不变）**：
   - 参考 `prepare_arm64e_relay.py` 的 `libinproc_fpd.dylib` 逻辑（fake IOKit `IOEthernetInterface`/`IOPlatformExpertDevice`/`FairPlay*`、`FP_MAC_HEX`/`FP_FPDS_ROOT`、`bootstrap_check_in` 替换），编译为 `-arch arm64`；
   - 需要从 `/usr/sbin/fairplayd.A2`（arm64，已 stripped，仅 `_main`）定位等价函数：`FPContextCreate`、`FPGenerateKBSync`（tx=2 212 B）、`FPImportDiversityBag`、`FPImportKeybag`；可用与 macOS 15.8.3 arm64e `CoreFP`/`storedownloadd`/`AMPLibraryAgent` 的符号/字符串/调用序列做静态匹配，或通过 `com.apple.fairplayd` MachServices 发送 XPC 请求；同时在 `fairplayd.A2` 中 patch FairPlayIOKit 初始化检查（参考 `prepare_arm64e_relay.py` 的 `text_fo + 0xc88760` 只适用于 23G90/macOS，21H461 需重新定位）。
   - 该路线尚未实现；可在 v50+ 的 `server_div.bin`/`server_kb.bin` 捕获数据基础上继续。
3. **（relay 执行层备选）在具备 arm64e 的 Apple 硬件或用户自有 Apple Silicon Mac 上运行参考 `scripts/fairplay/` 的 relay 部分**，VM 授权/抓包与 `credential.bin` 导入流程不变；仅当 enuma 上无法补齐 arm64 relay 时采用。

## 6. 凭据导入与最终验证（拿到 16 字节 `credential.bin` 后）

1. 将 `credential.bin` 送到设备 `/private/var/tmp/my_cred.bin`（当前 `fw-open` 白名单不含 `/private/var/tmp`；可扩白名单或通过 `redwood_anisetted` HTTP/现有 appinst 通道），执行：
   ```bash
   /usr/libexec/redwood_fpdec --import /private/var/tmp/my_cred.bin \
     --selector <8hex_user>:<8hex_key> --json
   ```
   生成 `/private/var/hakios/fairplay/<user>_<key>.cred`（0600）；删除临时明文；`redwood_anisetted` 通过 kqueue 自动维护 `/private/var/containers/Bundle/Application/.rw_fpdec_armed` 并补扫已安装应用。
2. 重新在 App Store 安装/更新目标 App，期望：下载阶段 `inject_store26: plaintext IPA rewrite OK` + `AppInstallInstallTask injected rewritten SINF`；安装 80% `fp26[installd] finalize_fire` → `redwood_fpdec --bundle ... --resign /usr/lib/libunixnu-ldid.dylib` → `redwood_fpdec.log` `errors=0`；安装动画结束即可点击打开，无 `cryptid=1` 闪退。
3. 若 `redwood_fpdec` 报 `key_mismatch`，说明 `.cred` 对应账号与下载账号不一致；若 `sig_binding_mismatch`，检查是否 `AppInstallInstallTask` 未注入重写 SINF（`redwood_store.log`）。

## 7. 当前阻塞与下一步

- **设备枚举异常**：v49 启动并读日志正常后，通过 COM4 发送 `fastboot` 触发 `reboot-fastboot`，主机侧未再枚举到 `d0fd0840`（仅 nuwa `fe5ed56e` 在 fastboot）；需人工长按电源重启/重新插 USB 后再 `fastboot boot out/boot-appstore-stage2-v51.img`。这是当前等待项。
- **Store 登录**：v48 的 `guidfix` 假设（body `guid` 对齐设备本地 Store ADI `store_guid`）已进入 v51，但尚未完成一次点按验收。
- **FairPlay arm64 relay**：第 5 节路线 1/2 尚未实机验证；这是 App 安装后立即打开的最后缺口。

## 8. 实机进展更新（2026-12-22，v68 → v73）

| 版本 | 关键修改 | 实机结果（`d0fd0840`，默认 `AdrenoMetal`） |
| --- | --- | --- |
| `v68` | `v63` `__DATA,__interpose` Keychain 降级 + 交互购测 | `cred=2 silent=0` 首次通过 `/auth/v1/native/fast`（`HTTP 200`，`3027 B`，`16 keys`，下发 `passwordToken` 104 B）；重放 `buyProduct` 携带 `xtok=104` 但因缺 `store_guid` 与 `X-Apple-ActionSignature` 返回 `ft=5002` |
| `v69r2` | `BUYRX` / `BUYBODY` / `BUYHDR imd=` / `done_ppt`+`done_xpc` 拆分 + `AMSAnisette _handleActionName` 类型编码保护（`reviewer` PASS） | 确认 `PURACCT secTokLen=104` 跨重启持久化；确认 21H461 无 `+[AMSMescal signaturePromiseFromRequest:type:bag:]`；确认 `buyProduct` 请求体 `guid_len=33`（32 hex，与 `kbsync` 12 hex `store_guid` 错配）且 `sig=0` |
| `v70`–`v71` | 全部 4 个 `AMSURLSession` 入口（`create`/`dt_sp`/`dt`/`dt_prom`）挂幂等 `rw_rewrite_appstored_buy_request` + `BUYRX200` 摘要 | 确认 `appstored` 沙盒挡住 `/private/var/ngpu/firmware/ams_mode.txt`（`BUYFIX mode=[none]`）；`BUYRX200` 完整抓到 3 轮往返（`5647 B authorization` → `5390 B dlg` → `309 B ft=5002`） |
| `v72` | `rw_ams_mode_read_ex` 增加 `appstored` 缓存回退；不可读时默认 `buyguid=1, buysig=1` | **`buyProduct` 打通**：新购免费 App `Bark`（`item=1403753865`）拿到 `HTTP 200 / 30730 B / status=0 / songList` → `DownloadDispatch` 明文 IPA 重写（38.37 MB，`sinf=1056`）→ `SINF` 注入 → 安装完成显示「打开」；已购重下哔哩哔哩（`item=736536022`）`buyProduct` 成功（`109136 B`）但卡在 `DownloadDispatch skip (kbsync/guid unavailable)` |
| `v73` | `keepWinBuySnap` 防止 `blen=0 stream=1` 覆盖有效快照；`DownloadDispatch` 多级回退 `winBuyBody`/`g_store_amd_guid`；`rw_kb_capture_file` 增加 `appstored` 缓存回退 | **已购重下打通**：哔哩哔哩（`item=736536022`）不再 `skip`，直通 `DownloadDispatch`（788 MB，`chunks=76`，`sinf=1056`）→ `AppInstallInstallTask injected rewritten SINF` → `songDownloadDone http=200` → 安装完成出现「打开」（点开同样因缺 `credential.bin` 闪退）；同时落盘 `.../com.apple.appstored/server_kb.bin`（680 B，`first_err=1`）与 `rw_sinf_736536022.bin` |

### 当前遗留与待办
- **第三方 App 图标开机恢复过慢**：重启到 `v73` 后，`Bark.app` 已确认持久化在 `/private/var/containers/Bundle/Application/817E8450-D237-4BC8-9C88-BD904D1F903C/Bark.app`，但桌面图标滞后很久才恢复显示；后续需排查 `lsd` / `SpringBoard` / `containermanagerd` 重启后扫描/重建图标缓存耗时。
- **App 启动闪退收尾（最后一步）**：下载安装链路已完全打通（新购 + 已购重下），但 `fp26_diag.log` 仍仅 93 B（`finalize_fire` 未触发），且设备尚未导入当前账号对应的 16 B `credential.bin`。待借用 Apple Silicon Mac（生成 `arm64e SC Info.sidb` + `DrWhax/unfairplay` 解码）或越狱 iOS 设备导出后，经 `COM4` `fw-open /private/var/hakios/fairplay/credential.bin`（`0600`）导入即可。
- **独立备查**：`appstored` 的 `kbsync/guid` 回退与 `buyguid/buysig` 均为 `v73` 产物（镜像 `out/boot-adrenometal-s2-v73.img`，SHA256 `a8cf39c04218f9739acce089feb181dbece1ca04264bd3736a60faa7aff20796`；修改位于被 ignore 的 `out/icloud-staging/build_store.sh`）。
