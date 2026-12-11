# enuma `dev`（Step 1+2：DataArk + `sheng-lite=2` + CoreUI fixup + ADT 修正）上机前准备记录（2026-12-11）

状态：`self-checked` / `CONDITIONAL`（代码与构建经 `deep_reviewer` `e0e08582-ef10-480c-a641-e66bd8d83ac6` `ACCEPT`；r1 因 `/compatible` 前置 `"J120AP"` 触发 `IOFindBSDRoot` 300s 超时 panic；r2 修复后 120.77s 录像由 `vision` `013d4e57-40ea-4d27-9bd4-8ed92f81d9d3` 抽帧转录并经 `reviewer` `9a0b90a2-4f8e-4312-84ed-bcbe3f841d7b` 判为 **CONDITIONAL**：`mobileactivationd` 崩溃归零且 `LSW` 推进至 `other=3 total=3`，但未换新 seed 且未 `sheng-data-reset=1` 下 `SpringBoard` 仍停在 `ULOCK op=02`；不提升 bring-up 正式阶段）。

## 待上机产物

1. **启动镜像**：`out/dev/out/current/bootimg-0.bin`
   - 大小：`169,951,232` B
   - SHA-256：`46954871bc1d187d2096050781fe385fcee4b4de24e9b31396e96c607de31490`
2. **本次修改要点（相对 `742bcc2` / `latest-6`）**：
   - `package/BootWatchdogPolicy.c` + `profiles/enuma/package.py`：`sheng-lite=2`（追加禁用 `com.apple.iconservices.iconservicesagent`）+ `COREUI_TEXT_FIXUP`（`dyld_shared_cache_arm64.11,34f3b84,979701944914d794,e0031faa4914d794`，出处 `UniXNU/docs/zh/devices/sirius-huajifruit.md#L69,L388-L389`）；
   - `package/EnumaDataArk.c` + `candidates/enuma-data-store-20261201/live.py` + `profiles/enuma/*`：接入可写 `enuma_data_ark`（保留 `enuma_data_arkv`），放开 `native_ufs_store_mode() == 2`（`0 || 2`）以在唯一匹配 `com.apple.mobileactivationd` 容器写入 6 键 `data_ark.plist`；
   - `profiles/enuma/adt-arkv.toml` + `profiles/enuma/package.py`：恢复 `/compatible` 中的 `"J120AP"`，新增 `artwork-display-gamut = "sRGB"`，移除 `rd=md0-ramblock` 与 `armcpu-spi-ipi=1`；保持 `XNU_SHENG_PMGR=0`（依赖 `vmm-present = 1`）。

## 上机前审查与构建审计留痕

- **最终 diff 审查**：由 `deep_reviewer`（`e0e08582-ef10-480c-a641-e66bd8d83ac6`，方案 C `inherit`）对工作树 15 文件改动及 `out/dev/out/current/bootimg-0.bin` 完成深度审查，结论为 **ACCEPT**：
  - `XNU_SHENG_PMGR=0` 不变，无未认证 PMGR 启动钩子；`armcpu-spi-ipi=1` 已移出；
  - `BootWatchdogPolicy.c` 缓冲区边界安全（1141 B < 2048 B），`EnumaDataArk.c` 原子写入与 vnode 生命周期及错误释放路径完备；
  - `final-native-0.bin` 含 `_enuma_data_ark`、`_enuma_data_arkv`、`_sheng_boot_watchdog_policy`，`0` undefined、`.bk-work` `0` 字节；
  - `payload-0.bin` `args` 长 `600` B，`/chosen/text-fixups` 5 条，`/compatible` 含 `J120AP`，`/product/artwork-display-gamut` 为 `sRGB`。
- **主机检查**：
  - `bk check inputs --profile=profiles/enuma/profile.json --deny-history`：`exit 0`（`294 unique files, 0 failures, 0 historical dependencies`）；
  - `profiles/enuma/abi-audit.py`（针对 `out/dev/out/current/`）：`exit 0`，`pmgr_startup_hook_enabled: false`，`display 358/358`、`hid 207/207`、`pmgr 340/340`；
  - 核心 37 项单测通过（`test_enuma_data_store.py` 8/9 与 `test_enuma_abi_audit.py` 2/3 为 `profile.json` 既有结构差异导致的既有失败，非本轮引入）；
  - `porting-record.py check --base origin/main`：`exit 0`（80 areas checked）。

## 上机目的、操作顺序、判据与边界

- **目的**：在不重刷 `userdata` 的前提下，验证 `sheng-lite=2` + CoreUI `0x34f3b84` fixup + `EnumaDataArk` 写入 + ADT 修正能否打通用户态三级联锁死结（`LSW` 建库、`mobileactivationd` 止崩、`SpringBoard` 离开 `ULOCK op=02`）。
- **预定操作顺序**（须用户当轮授权后执行；本记录不包含设备写入、引导或 claim 创建）：
  1. 核对唯一 `enuma` 设备连接（`fastboot getvar product` 必须返回 `enuma`）；
  2. 执行一次 `fastboot -s <serial> boot out/dev/out/current/bootimg-0.bin`（不刷 `userdata`）。
- **判据**：
  - `fastboot boot` `OKAY`、exit 0；
  - **Step 1（`lsd` 突破）**：`LSW total > 2`（且出现 `reg`/`inst`/`seed` 变化）；
  - **Step 2（`mobileactivationd` 与 `SpringBoard`）**：控制台/日志见 `ENUDATAARK: ... write=ok`（或 `data_ark.plist` 已写入），`mobileactivationd` 崩溃计数停止增长或归零，`SpringBoard` 离开 `ULOCK op=02`（`DISPLAY VALIDATE/PREPARE` 计数持续推进）。
- **边界**：
  - 本次仅 `fastboot boot`，不刷分区；但 `sheng-data-persist=2` 挂载 UFS OwnerData 后会对 `/private/var` 写入 `disabled.plist` 与 `data_ark.plist`；
  - 当前仍走现有 `data.systemgroup-r3.dbr` seed（未在 macOS VM 重建含 `db/lsd` 的 8 GiB seed）；若 `lsd` 在解开 IconServices 与 `MadGate` 后仍受 seed 目录或容量限制，实机观测将直接暴露该下一跳边界；
  - 本记录尚未包含最终提交（待修复并重测后再行收尾）。

## 实机结果 r1（2026-12-11，失败归因）

- **设备识别与 claim**：`fastboot devices` 命中两台设备，只读 `getvar product` 确认唯一 `enuma`（另一台为 `nuwa`，未操作）；claim `.cache/enuma-dev-ark-lite2-20261211.claimed` 已创建并消耗，禁止访问、删除或重放。
- **`fastboot boot`**：`fastboot -s <enuma> boot out/dev/out/current/bootimg-0.bin`（`169,951,232` B，SHA-256 `46954871…31490`），`OKAY`，耗时 `4.151 s`，exit 0。
- **屏上照片观测（用户提供静帧，未入 Git）**：
  - `panic(cpu 0 caller 0xfffffff00bf90954): Failed to mount root device @IOKitBSDInit.cpp:984`、`MACH Reboot`；
  - `up 318.862s diag+63.438s`（等满 `IOFindBSDRoot` 300 s 超时）；
  - `boot checkpoint=1`、`BB exec: not observed`、`DISPLAY Legacy service sticky: registered=1`、`VALIDATE enter=0`、`PREPARE enter=0`（尚未到达 `load_init_program` / 用户态）。
- **离线归因（已实锤）**：
  - `0xfffffff00bf90954` 经反汇编确认为 `_IOFindBSDRoot+0xc88`（`IOKitBSDInit.cpp:984`，`IOService::waitForService(matching, &t)` 超时未匹配到根卷）；
  - 核对 `IOKitBSDInit.cpp:726-736`：`/chosen/root-matching` 优先于 `rd=`，故移除 `rd=md0-ramblock` 并非成因；
  - 核对 `store-ufs-0.bin`（`libShengUfs.a`）：内含 `compatible` / `platform policy unsupported` / `board controller binding` 校验；本轮从 `profiles/enuma/adt-arkv.toml` 删除 `remove = ["adt.root.string.compatible"]` 使 `/compatible` 首项前置 `"J120AP"`，导致 `ShengUfs` 拒绝绑定、未发布 UFS 根卷 `04769D26-2CA0-4825-B443-E2E5F88300F2`，最终 `IOFindBSDRoot` 300 s 超时 panic。
- **修复方向**：在 `profiles/enuma/adt-arkv.toml` 恢复 `remove = ["adt.root.string.compatible"]`（仅影响 `payload`/`ramdisk`/`bootimg` 节点，可命中 `.bk-cache` 快速重打包）。

## 待上机产物 r2（2026-12-11，恢复 `remove = ["adt.root.string.compatible"]` 重打包）

- **启动镜像**：`out/dev/out/current/bootimg-0.bin`
  - 大小：`169,951,232` B
  - SHA-256：`0664786d2b6e661bb0cba0a93236f58c7026b5b3c6cc2859beea3851444fbb9b`
- **变更内容**：恢复 [profiles/enuma/adt-arkv.toml](profiles/enuma/adt-arkv.toml) 的 `remove = ["adt.root.string.compatible"]` 并保留 `artwork-display-gamut = "sRGB"`；增量 `build.py`（1m55s，exit 0）复用全部内核/链接节点，仅重编 `payload`/`ramdisk`/`bootimg`。
- **主机核查**：
  - `bk check inputs --profile=profiles/enuma/profile.json --deny-history`：`exit 0`（`294 unique files, 0 failures, 0 historical dependencies`）；
  - `test_enuma_arkv_package.py`：13 项全部通过；
  - `payload-0.bin` 内 `kernel.macho.adt`（14,204 B）：不含 `J120AP`，包含 `xiaomi,enuma`、`sRGB`、`04769D26` 与 `dyld_shared_cache_arm64.11,34f3b84`；
  - 本记录尚不包含 r2 设备操作或新 claim 创建，待用户当轮授权后执行单次 `fastboot boot`。

## 实机结果 r2（2026-12-11，`CONDITIONAL`）

- **设备识别与 claim**：`fastboot devices` 仅枚举到唯一 `enuma` 设备（`getvar product` = `enuma`）；claim `.cache/enuma-dev-ark-lite2-r2-20261211.claimed` 已以 `CreateNew` 原子创建并消耗，禁止访问、删除或重放。
- **`fastboot boot`**：`fastboot -s <enuma> boot out/dev/out/current/bootimg-0.bin`（`169,951,232` B，SHA-256 `0664786d2b6e661bb0cba0a93236f58c7026b5b3c6cc2859beea3851444fbb9b`），`OKAY`，耗时 `4.102 s`，exit `0`（未刷 `userdata`）。
- **实机录像转录（`vision` `013d4e57-40ea-4d27-9bd4-8ed92f81d9d3`）**：
  - 录像文件：`VID_20261211_200919.mp4`（`309,481,488` B，SHA-256 `e751bccfac40404ced52acb1f317a7a15265b8623c54ce2ae5ce50b34ef04815`，时长 `120.77 s`，视频不入 Git）；抽取 `fps=0.2` 共 24 帧（`frame_001.jpg`–`frame_024.jpg`）全部查验。
  - **覆盖范围与稳定性**：录像全程处于诊断横幅阶段（`up=1904.433s -> 2019.491s`、`diag+155.292s -> 270.350s`），约 `115.058 s` 窗内无 panic 或重启；`BB seq(last16): D1 D2 DD DE`，`DISPLAY VALIDATE enter=1 accept=1 reject=0`，`DISPLAY PREPARE enter=1 false=0`。
  - **Store / ARK**：`DS mode=2 bound=1 ovl=kept wr=na rsn=NONE`，`PC n=0 rd=missing wr=ok`，`ARKV uuid=B4F5BCB4-4A34-4354-A0C6-43728C70F73D md=5ebe59d1f8ffe205 vol=ok`（未做 `sheng-data-reset=1`，按设计走 `Kept` + RAM seed）。
  - **`mobileactivationd` 崩溃归零**：`CRASH exit=31 crash=2 ovf=0 gen=347 table-drop=0`（`frame_002`–`004` 见 `corecaptured` `st=0 sig=0` 退出）；`mobileactivationd p=7a r=0 s=0 n=none pc=n/a lr=n/a e=1 x=0 c=0`（对比 `latest-6` 为 `CRASH exit=23 crash=16`）。
  - **`LSW` 与 `lsd`**：`LSW g=4f reg=0 inst=0 seed=0 other=3 total=3 ild=no ildw=na`（对比 `latest-6` 为 `other=2 total=2`）；`LS lsd g=51 fresh r=81 no-hit checked=3 fail=0 tr8=1 tr24=0`，`LS/chain` 与 `LS/owner` 均为 `STK0 lsd p98 id=159 no selected thread`。
  - **`SpringBoard`**：`SB SpringBoard first gen=58 -> 81`；在 `SB/chain` 与 `SB/owner`（`snap=S42@1989.402s`）中，`tid=10e` 仍停在 `ULOCK op=02 obj=213e04878`，`owner=resolved` 为同进程 `tid=4bf`（`slide=1f580000`、`PC=1ead00b58`、`LR=1ead04224`、`F1:1ead041b0 1ead03fb8 1aeb09538 1aeb098d4`、`F9:1a646c7cc 1a7253c44 1a720d2d4 1a720ceb8`、`F21:1aeb1ca34 1aeb1c338 1fcba2534 1fcb9fccc`），仍在 `__LSCopyServerStore` / `FrontBoard` 同步 XPC 等待路径上。
- **`reviewer` 终审结论（`9a0b90a2-4f8e-4312-84ed-bcbe3f841d7b`，**CONDITIONAL**）**：
  - 仅接受作为「未换新 seed 且未执行 `sheng-data-reset=1` 条件下」的阶段性/部分实机效果验证：长时无 panic/重启、`mobileactivationd` 崩溃归零、`LSW` 推进至 `total=3` 成立；
  - `SpringBoard` 离开 `ULOCK op=02`、`LSW` `reg/inst/seed` 推进、`ild=yes`、持久 overlay 恢复、早期控制台 `ENUDATAARK:`/`enuma launch policy:` 实拍及单因子因果均未成立（录像未含前 ~155 s 控制台）；
  - bring-up 正式阶段、`userdata` 与持久化状态均不提升；下一步按 `docs/seed-ls-directories-20261201.md` 与 `docs/SESSION-HANDOFF-20261211.md` 接入含 `MobileInstallation`/`FrontBoard` 的新 seed 并进行单次 `sheng-data-reset=1` 首装 + 真断电冷启验证（从早期控制台起录像）。
