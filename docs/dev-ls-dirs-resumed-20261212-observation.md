# `enuma` `dev` 无 reset 刷写重启与离线 `installd`/`lsd` 调查（2026-12-12）

**状态**：`CONDITIONAL`（Store `ovl=resumed rd=ok`、`PC n=1`、`ARKV` 一致性、`mobileactivationd` 零崩溃均 **ACCEPT**；Fork-gate / 用户态推进 **REJECT**；本轮为 `fastboot flash boot_a` + `fastboot reboot` 软件重启，**非彻底断电冷启**，阶段不提升）。

---

## 1. 上机记录与消耗的 Claim

- **目标镜像**：`out/dev/out/current/bootimg-0.bin`（`169,951,232` B，SHA-256 `3c066dc9d8f9dc4fbb50900e589b0473d86f0d8adbd4ec010c7c09c82910e50e`，同源无 `sheng-data-reset=1`）
- **上机过程**：
  1. 前轮尝试 `fastboot -s d0fd0840 flash boot_a ...`（claim `.cache/enuma-dev-ls-dirs-noreset-flash-boot-a-20261212.claimed` 已消耗）遭遇 `Sending 'boot_a' (165968 KB) FAILED (remote: 'unknown command')` 后停止。
  2. 用户手工回到 fastboot 并重新授权刷入重启：原子创建并消耗 `.cache/enuma-dev-ls-dirs-noreset-flash-20261212.claimed`，执行 `fastboot -s d0fd0840 flash boot_a out/dev/out/current/bootimg-0.bin`（`Sending 'boot_a' OKAY [3.894s]`、`Writing 'boot_a' OKAY [0.382s]`，总计 `4.365s`，exit 0）+ `fastboot -s d0fd0840 reboot`（`OKAY`，exit 0）；随后按用户指令再次执行 `fastboot -s d0fd0840 reboot`（`OKAY`，exit 0）。
  3. 另一台设备 `fe5ed56e`（`nuwa`）未发任何命令。
- **录像与抽帧**：`C:\Users\Administrator\Downloads\VID_20261212_002737.mp4`（`259.711 s`，`663,966,495` B），经 `ffmpeg` 按 `0.5 fps` 抽帧 130 张（`frame_001.jpg`–`frame_130.jpg`）交由 `vision`（`4cab7b15-8b48-4d2f-a687-4f0905636f07`）逐帧转录，再交由 `reviewer`（`1b03f17e-e9e2-4057-b4d3-34abab6087ca`）判读。

---

## 2. `vision` 逐帧转录摘要（`VID_20261212_002737.mp4`）

- **Store（`DS`）**：
  - `frame_001`: `DS mode=2 bound=1 ovl=resumed wr=ok rsn=NONE gen=1 pg=41838/41839 rd=ok`
  - `frame_050`（`up=127.462s`）→ `frame_130`（`up=287.474s`）：`pg=41838/42015` → `pg=41838/42061`，全程 `ovl=resumed wr=ok rd=ok`。
- **Persistent Counter（`PC`）**：全程 `PC n=1 rd=ok wr=ok`。
- **ARKV**：全程 `ARKV uuid=51B4D734-C74E-48A1-B0FD-698A8A5B7479 md=0927015153f1e466 vol=ok`（与首装一致）。
- **`mobileactivationd`**：`frame_035`–`frame_130` 全程 `mobileactivationd p=78 r=0 s=0 n=none pc=n/a lr=n/a e=1 x=0 c=0`（全程零崩溃）。
- **Display / `backboardd`**：`backboardd p=37 ... e=1 x=0 c=0`；`BB2: in=1 out=1 | BB6: in=1 out=1`、`BB seq(last16): D1 D2 DD DE`；`DISPLAY VALIDATE enter=1 accept=1 reject=0`、`DISPLAY PREPARE enter=1 false=0`。
- **LSW / `lsd` / `installd`**：
  - `LSW g=7..57 reg=0 inst=0 seed=0 other=2 total=2 ild=no ildw=na`
  - `LS lsd g=8..58 fresh ... no-hit checked=2 fail=0 tr8=1 tr24=0`（`no selected thread`）。
- **`SpringBoard`**：
  - `SB SpringBoard first gen=8..87 ... cache_slide=044e4000`
  - `STK0 SpringBoard p27 id=3d tid=10f ULOCK op=02 obj=1f8d68878` → `owner=resolved tid=1c8`（`PC=1cfc64b58 LR=1cfc68224`，`F9`、`F17`、`F21` 按 `slide=044e4000` 还原后仍为 `FrontBoard` → `LSContextInitCommon` → `__LSCopyServerStore` → `getServerStoreNonBlockingWithCompletionHandler:` → `mach_msg2_trap`）。
- **其他**：全程未见 `panic`、`Error` 或 `FrontBoard` 推进；仅早期退出 `MSUEarlyBootTask x=2`、`IOMFB_FDR_Loader x=1`、`launchd x=1 c=1`（`gen=302` 后未再增长）。

---

## 3. `reviewer` 判读（`1b03f17e-e9e2-4057-b4d3-34abab6087ca`）

- `Store resumed`（限 `fastboot reboot` 场景）：**ACCEPT**
- `PC n=1`：**ACCEPT**
- `ARKV` 一致性：**ACCEPT**
- `mobileactivationd` 零崩溃：**ACCEPT**
- Fork-gate / 用户态推进：**REJECT**
- **总体**：**CONDITIONAL**，阶段不提升。缺失项：`lsd` 仍停 `total=2`、`installd` 未介入（`ild=no`）、`SpringBoard` 仍卡 `ULOCK op=02` 未进 GUI、且仍缺**彻底断电冷启**持久化验证。

---

## 4. 离线 `installd` / `lsd` / `SpringBoard` 调查摘要（`scout` + 只读镜像核查）

1. **无禁用列表屏蔽 `installd`**：[BootWatchdogPolicy.c](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/package/BootWatchdogPolicy.c#L17-L157)、[package.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/package.py#L21-L38) 及各仓 XNU 补丁均未屏蔽或跳过 `com.apple.mobile.installd`。
2. **`OS.raw`（`out/userdata-root/044-76040-038.dmg`）只读挂载核实**：
   - `com.apple.mobile.installd.plist`：`MachServices={'com.apple.mobile.installd': True}`、`EnablePressuredExit=True`、`EnableTransactions=True`、`UserName='_installd'`、`GroupName='_installd'`（按需触发，无 `KeepAlive`）。
   - `/usr/libexec/installd`（`680,288` B，CDHash `5c13caa5f44c42056562f51948f38025344ff069`）与 `/usr/libexec/lsd`（`57,680` B，CDHash `ac94a8fe699b2a550b65baccc30e63d90de5215b`）均位于 `out/apple-inputs/original-static-system.bundle` 内。
3. **SystemOS（`044-76034-038.dmg`）`dyld_shared_cache_arm64` 核实**：
   - `/usr/libexec/lsd` 仅为跳转 `CoreServices` 中 `__LSServerMain`（`0x187da4064`）的入口。
   - `SpringBoard` `tid=10f`/`tid=367` 等待的 `lsd` 仅停在 `total=2` 且未命中 `wait-chain.h` 的 3 个 LS 等待返回地址，说明 `lsd` 在 `__LSServerMain` 更早期阶段即已阻塞，尚未触发向 `MobileInstallation`/`installd` 的注册请求。

---

## 5. 下一步

1. 在设备彻底断电后执行一次授权冷启，闭环 Store 跨断电持久化验证。
2. 针对 `lsd` `total=2` 盲区：离线梳理 `__LSServerMain`（`0x187da4064`）在 `createAndSeedLocalDatabase:` 前的初始化依赖，或在诊断面板中输出 `lsd` 全部线程 `F1..F8`（即使未命中 3 个 LS 目标地址），直接定位 `lsd` 两个线程实际卡在哪个函数。
