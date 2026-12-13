# `enuma` `dev` CoreServices `f5ea30` `LS_CONTAINER_WAIT_TEXT_FIXUP` 上机观察（2026-12-13）

**状态**：`self-checked`（`vision` 抽帧转录完成；`lsd` 彻底完成 LaunchServices 全量扫描与建库并回到空闲正常服务态（`reg=0 total=2 ild=yes ildw=mach`）、`com.apple.datamigrator` 正常退出（`st=0 sig=0`）、UFS `DS` 持久卷再增 `+4,809` 页至 `pg=53843/58652`、`SpringBoard` 全程停在 `MACH-RECV`；画面仍停留在初始帧 `DISPLAY PREPARE enter=1`，阶段不提升）。

---

## 1. 本轮改动、审查留痕与临时绕行登记

- **核心改动**：
  - `profiles/enuma/package.py`：在 `/chosen/text-fixups` 中新增 4 字节 `CoreServices` `text-fixup`：`LS_CONTAINER_WAIT_TEXT_FIXUP = "dyld_shared_cache_arm64.03,f5ea30,0a470394,1f2003d5"`（跳过 `____LSServer_LSEnumerateAndRegisterAllBundles_block_invoke.752` `0x187d0aa30` 处的 `bl dispatch_semaphore_wait(DISPATCH_TIME_FOREVER)`，其返回值不被检查）。
  - 同步更新 `profiles/enuma/profile.json` 中 `package.py` 的 3 处 SHA-256 pin（`626b4046...`）。
- **审查留痕**：
  - `reviewer`（`4d6f3448-4e66-4889-bc93-8fee358c0a94`）对 `LS_CONTAINER_WAIT_TEXT_FIXUP` diff 给出 **ACCEPT**；
  - `bk check inputs --deny-history`（297/297）与 `test_enuma_arkv_package.py`（13/13）全部通过。
- **临时绕行登记（`LS_CONTAINER_WAIT_TEXT_FIXUP`）**：
  - **现象**：`lsd` 在 `LSEnumerateAndRegisterAllBundles` 完成系统内建应用注册后，调用 `-[ICLWorkspace triggerRegistrationForContainerizedContentWithOptions:completion:]` 并在 `0x187d0aa30` 以 `DISPATCH_TIME_FOREVER` 死等 `dispatch_semaphore_wait`，而 `installd` 处于 `ildw=mach` 空闲态未回 completion。
  - **绕过方式**：`/chosen/text-fixups` 注入 `dyld_shared_cache_arm64.03,f5ea30,0a470394,1f2003d5`（`nop` 跳过 `dispatch_semaphore_wait`）。
  - **代价**：跳过容器化用户应用注册的同步等待（当前 seed 无容器化用户应用，且后续不检查返回值）。
  - **解除条件**：定位并修复 `ICLWorkspace` → `installd` completion 回调未触发根因后移除。

---

## 2. 上机记录与消耗的 Claim

- **目标镜像**：`out/current/bootimg-0.bin`（`169,951,232` B / `165,968` KB，SHA-256 `bc0c6e2ba7326a0dccefb3dd79a4efa3720bcc9651a11e8274db66b54029bd77`）
- **设备门禁**：`fastboot -s d0fd0840 getvar product` → `product: enuma`；未触碰红线分区及其他设备。
- **刷写与重启**：原子创建并消耗 `.cache/enuma-dev-ls-container-wait-fixup-flash-20261213.claimed`；`fastboot -s d0fd0840 flash boot_a out/current/bootimg-0.bin`（`4.284s`，`OKAY`）+ `fastboot -s d0fd0840 reboot`（`OKAY`）。
- **录像与抽帧**：`C:\Users\Administrator\Downloads\VID_20261213_163037.mp4`（`245.05 s`），按 `1/4 fps` 抽帧 61 张（`f_001.jpg`–`f_061.jpg`），交由 `vision`（`cc2e7410-224f-4c9c-aa9b-66850a67cadb`）转录。

---

## 3. `vision` 逐帧转录摘要（`VID_20261213_163037.mp4`）

- **`lsd` 彻底完成建库并待机**：
  - `f_023`–`f_045`：`LS lsd ... scanning`，`DS` 由 `pg=53843/53843` 持续增长至 `53843/58652`（`+4,809` 页，`ovl=resumed wr=ok rd=ok`，`PC n=8`）。
  - `f_055`：`EXIT (msgbuf): enuma-exit: pid=150 st=0 sig=0 comm=com.apple.datamigrator`。
  - `f_059`–`f_061`：`LSW g=49 reg=0 inst=0 seed=0 other=2 total=2 ild=yes ildw=mach`；`STK0 lsd tid=25b` 进入正常 `wait=MACH-RECV`（`sys=-47`），`STK1 tid=2de` 在 `sys=368` 空闲态。
- **`SpringBoard` 与显示状态**：
  - `BB seq(last16): D1 D2 DD DE`，`DISPLAY VALIDATE enter=1 accept=1 reject=0`，`DISPLAY PREPARE enter=1 false=0`（未再新增 swap）。
  - `mobileactivationd p=6f e=1 x=0 c=0`、`backboardd p=37 e=1 x=0 c=0`、`SpringBoard p=1b e=1 x=0 c=0`、`ARKV uuid=51B4D734-C74E-48A1-B0FD-698A8A5B7479 vol=ok`。
  - `STK0 SpringBoard p27 id=39` 全程停在 `wait=MACH-RECV state=WAIT/1 tid=10d hint=2 sys=-47 ev=0`（`cache_slide=008cc000`，`PC=1cc04cb58 LR=1cc050224 F1:1cc0501b0 1cc04ffb8 18fe55538 18fe558d4`）。
