# `enuma` `dev` CoreServices `fde9a4` `text-fixup` 上机观察（2026-12-13）

**状态**：`self-checked`（`vision` 抽帧转录完成；`lsd` 成功绕过 `Loading handler preferences` 卡点，首次拉起 `installd`（`ild=yes ildw=mach`）、进入应用注册（`reg=1`）、`SpringBoard` 越过 `ULOCK op=02` 进入 `MACH-RECV`、UFS 持久 Data Store 写入 `+9,454` 页；当前新卡点为 `lsd tid=247` `reg=1` `wait=SEMA`，阶段不提升）。

---

## 1. 本轮改动、审查留痕与临时绕行登记

- **核心改动**：
  - `profiles/enuma/package.py`：在 `/chosen/text-fixups` 中新增 4 字节 `CoreServices` `text-fixup`：`dyld_shared_cache_arm64.03,fde9a4,1b0b0094,1f2003d5`（将 `CoreServices` `0x187d8a9a4` 的 `bl 0x187d8d610` 替换为 `nop`，使 `Loading handler preferences` 走内置 NULL 回退 `"Handler prefs NOT found, will use empty array"`）。
  - 恢复已验证双核显示基线：`configs/enuma_ufs_boot.toml`（`vmm-present = 1`）、`profiles/enuma/xnu-objects.py` / `bsd-init-object.py`（`XNU_SHENG_PMGR=0`）、`profiles/enuma/package.py`（`sheng-smp=1 cpus=2 armcpu-self-ipi=1`）。
  - 完成新版 `buildkit`（`ee6beb2`）适配：`expected_outputs`、`--why-rebuild`、`object_cache`（`ccache 4.5.1` + `-MJ` 5 项白名单 shim）、`xnu-objects.py` 固定工作目录 `family / "work"` + `script_digest` 校验 + `preserve_generated_times` 元数据短路优化，以及 `candidates/bootprogress-live-banner-20261128/` `lsd` 三线程全量采样。
- **审查留痕**：
  - `reviewer`（`f12dbf4e-6efa-4226-b179-225fb66b43b9`）对 `profiles/enuma/package.py` `LS_PREFS_TEXT_FIXUP` diff 给出 **ACCEPT**；
  - `reviewer`（`c7be7f35-519d-46c2-9b21-ba7fed05a7d9`）对 `profiles/enuma/xnu-objects.py` 固定工作目录与 `preserve_generated_times` 优化给出 **ACCEPT**；
  - `reviewer`（`f56b06af-847d-4fcb-be06-3a3ffdb2b694`、`a3bb084c-318a-4233-b7ca-4621953401c8`、`8217ec76-f687-4650-b0e9-42d68d43d2d1`）对 `lsd` 诊断探针与 `buildkit`/`ccache` shim 适配均给出 **ACCEPT**。
- **临时绕行登记（`LS_PREFS_TEXT_FIXUP`）**：
  - **现象**：`lsd` 主线程在 `CoreServices` `Loading handler preferences`（`0x187d8a938` → `0x187d8d610` → `0x187d8def8`）处死等 `ULOCK op=01`，其余两线程停在 XNU `workqueue` 空闲态，导致 `installd` 永不拉起、`SpringBoard` 死卡 `ULOCK op=02`。
  - **绕过方式**：`/chosen/text-fixups` 注入 `dyld_shared_cache_arm64.03,fde9a4,1b0b0094,1f2003d5`（`nop` 跳过 `bl 0x187d8d610`），走苹果内置空数组回退。
  - **代价**：跳过 `lsd` 既有 handler preferences 读取（首装/诊断阶段为空数组，不影响系统应用注册）。
  - **解除条件**：定位并修复 `com.apple.launchservices.prefs-%p` `workqueue` 队列未唤醒根因后移除。

---

## 2. 上机记录与消耗的 Claim

- **目标镜像**：`out/current/bootimg-0.bin`（`169,951,232` B / `165,968` KB，SHA-256 `8a575195d1cb6140916345653fd3cbcffa1c82fb6718a7f90187ffe3bd7532d5`）
- **设备门禁**：`fastboot -s d0fd0840 getvar product` → `product: enuma`；未触碰 `fe5ed56e`（`nuwa`）及红线分区。
- **刷写与重启**：原子创建并消耗 `.cache/enuma-dev-ls-prefs-fixup-flash-20261213-r2.claimed`；`fastboot -s d0fd0840 flash boot_a out/current/bootimg-0.bin`（`Sending 'boot_a' OKAY [3.860s]`、`Writing 'boot_a' OKAY [0.400s]`，总计 `4.346s`），随后用户指令执行 `fastboot -s d0fd0840 reboot`（`OKAY`）。
- **录像与抽帧**：`C:\Users\Administrator\Downloads\VID_20261213_155027.mp4`（`241.84 s`），按 `1/3 fps` 抽帧 81 张（`f_001.jpg`–`f_081.jpg`），交由 `vision`（`39dc15e8-d9e9-4e31-b483-cef5bf94fcb4`）转录。

---

## 3. `vision` 逐帧转录摘要（`VID_20261213_155027.mp4`）

- **Apple Logo 与显示主链**：
  - `f_016.jpg`：`BB2: in=1 out=1 | BB6: in=1 out=0`、`BB seq(last16): D1 D2 DD`。
  - `f_017.jpg`：出现清晰白色 Apple logo。
  - `f_020.jpg`–`f_081.jpg`：`BB seq(last16): D1 D2 DD DE`、`DISPLAY VALIDATE enter=1 accept=1 reject=0`、`DISPLAY PREPARE enter=1 false=0`。
- **`lsd` 与 `installd` 突破**：
  - `f_020.jpg`（`up=127.205s`）：`LSW g=3 reg=0 inst=0 seed=0 other=8 total=8 ild=no`（已越过 `total=2`）。
  - `f_060.jpg`（`up=247.601s`）：`LSW g=3d reg=1 inst=0 seed=0 other=6 total=7 ild=yes ildw=mach`；`LS lsd g=3f fresh r=31 hit checked=7 fail=0`；`MATCH s=L3d F2=1a482ea34 tid=247 reg=000004`。
  - `f_081.jpg`（`up=310.941s`）：`LSW g=5c reg=1 inst=0 seed=0 other=2 total=3 ild=yes ildw=mach`；`LS lsd g=5d fresh r=46 hit checked=5 fail=0`。
- **`SpringBoard` 推进**：
  - `f_025.jpg`、`f_040.jpg`：`STK0 SpringBoard p27 id=3b` 已越过 `ULOCK op=02`，进入 `wait=MACH-RECV state=WAIT/1 tid=10d hint=2 sys=-47 ev=0`。
- **UFS 持久 Data Store（`DS`）与 `ARKV`**：
  - `DS mode=2 bound=1 ovl=resumed wr=ok rsn=NONE gen=1 rd=ok`，页数从 `pg=44121/44143`（`f_016`/`f_020`）持续增长至 `pg=44121/49654`（`f_040`）→ `pg=44121/53562`（`f_060`）→ `pg=44121/53597`（`f_081`，累计 `+9,454` 页）。
  - `PC n=7 rd=ok wr=ok`；`ARKV uuid=51B4D734-C74E-48A1-B0FD-698A8A5B7479 md=0927015153f1e466 vol=ok`；`mobileactivationd p=73 e=1 x=0 c=0`。
- **新卡点（`f_060.jpg`–`f_081.jpg`）**：
  - `STK0 lsd p100 id=130`：`wait=SEMA state=WAIT/41 tid=247 hint=6 sys=-36 ev=fffffff00700a0c4`，`cache_slide=1cb24000`。
  - 原始 EL0 VA：`F2=1a482ea34`、`F5: 1a482e32c 1a482d420 1a4833010 1a482d350`（去滑移：`0x187d0aa34`、`0x187d0a32c`、`0x187d09420`、`0x187d0f010`、`0x187d09350`）。
