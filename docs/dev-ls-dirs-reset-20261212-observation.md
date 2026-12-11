# enuma `dev` 新 seed（`data.ls-dirs-20261201.dbr`）`sheng-data-reset=1` 首装观察记录（2026-12-12）

状态：`self-checked` / `CONDITIONAL`（增量 3 文件与同源双产物经 `reviewer` `bd365573-44f2-4914-89c1-b7135c86305f` `ACCEPT`；`bootimg-ls-dirs-reset.bin` 首装录像 `VID_20261212_000944.mp4` 由 `vision` `2c645c21-105a-4f8c-ba7b-55239d36caf6` 核读并经 `reviewer` `cd1548bf-bace-4aa5-ba19-09c16b833de2` 判为 **CONDITIONAL**：Store 首装初始化子判据 **ACCEPT**，但「仅补空父目录 + reset 即可解开 `SpringBoard` `ULOCK op=02`」分叉门假设被 **REJECT**；bring-up 正式阶段与持久化验收均不提升）。

## 同源双产物与输入登记

1. **新 seed**：`out/apple-inputs/data.ls-dirs-20261201.dbr`
   - 大小：`2,302,096` B，packed SHA-256：`3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5`
   - 展开 logical 大小：`2,146,996,224` B，SHA-256：`396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67`
   - 来源：与 `docs/seed-ls-directories-20261201.md` 一致（macOS 15.8.3 VM 于 r3 seed 上新增 `mobile/Library/MobileInstallation` 与 `mobile/Library/FrontBoard` `501:501 0755`）；已在 `profiles/enuma/profile.json` 显式更新 `sha256` 与 `provenance`。
2. **首装 reset 版**：`out/dev/bootimg-ls-dirs-reset.bin`
   - 大小：`169,951,232` B，SHA-256：`e66f22fa46dbfa7c61c668a45ab05a1821c74d2185c34b5c18c3ff982148bed7`
   - `unixnu.toml` 含 `sheng-data-reset=1`，内嵌 seed `3e3778d5…aeab5`（仅限单次首装）。
3. **同源无 reset 冷启版**：`out/dev/out/current/bootimg-0.bin`
   - 大小：`169,951,232` B，SHA-256：`3c066dc9d8f9dc4fbb50900e589b0473d86f0d8adbd4ec010c7c09c82910e50e`
   - `unixnu.toml` 不含 `sheng-data-reset=1`，内嵌 seed `3e3778d5…aeab5`（供后续真断电冷启验证）。

## 上机前审查留痕

- **增量审查**：`reviewer`（`bd365573-44f2-4914-89c1-b7135c86305f`）对 3 文件增量改动（`profiles/enuma/package.py`、`profiles/enuma/profile.json`、`scripts/tests/test_enuma_arkv_package.py`）给出 **ACCEPT**；`bk check inputs --deny-history`（`294 unique files, 0 failures`）、`test_enuma_arkv_package.py`（13/13）与 `porting-record.py check`（81 areas）全通过。

## 实机结果（2026-12-12，首装 `sheng-data-reset=1`）

- **设备识别与 claim**：`fastboot -s d0fd0840 getvar product` 确认唯一 `enuma`（未操作 `nuwa`）；claim `.cache/enuma-dev-ls-dirs-reset-20261212.claimed` 已以 `CreateNew` 原子创建并消耗，禁止访问、删除或重放。
- **`fastboot boot`**：`fastboot -s <enuma> boot out/dev/bootimg-ls-dirs-reset.bin`（`169,951,232` B，SHA-256 `e66f22fa…148bed7`），`OKAY`，耗时 `4.120 s`，exit `0`（不刷 `userdata`）。
- **录像与 `vision`（`2c645c21`）转录**：
  - 录像文件：`VID_20261212_000944.mp4`（`653,669,688` B，SHA-256 `19cf3b3f078c7a479ac229115f5888bea209503b629f5c48bdd4e53d2c8b7e6b`，时长 `255.77 s`，不入 Git）；抽取 `fps=0.2` 共 51 帧（`frame_001.jpg`–`frame_051.jpg`），全程无 panic 或重启（`up=8019.230s -> 8199.324s`）。
  - **Store 初始化**：`frame_001`–`frame_051` 全程 `DS mode=2 bound=1 ovl=reset wr=ok rsn=NONE gen=1 pg=0/2 -> 0/41771 rd=na`、`PC n=0 rd=missing wr=ok`、`ARKV uuid=51B4D734-C74E-48A1-B0FD-698A8A5B7479 md=0927015153f1e466 vol=ok`（`frame_010` 起稳定）。
  - **显示与 `mobileactivationd`**：`BB seq(last16): D1 D2 DD DE`，`DISPLAY VALIDATE enter=1 accept=1 reject=0`，`DISPLAY PREPARE enter=1 false=0`；`mobileactivationd` 于 `frame_010`（`p=72 e=1 x=1 c=1`）崩溃 1 次后，自 `frame_014` 起稳定为 `p=77 r=5 s=5 n=2:5 pc=10113bac0 lr=10113bac0 e=2 x=1 c=1` 至 `frame_051`（不再增长）。
  - **`LSW` / `lsd` / `SpringBoard`**：`com.apple.datamigrator`（`frame_017` `st=0 sig=0`）与 `corecaptured`（`frame_025` `st=0 sig=0`）正常退出；`LSW g=5b reg=0 inst=0 seed=0 other=2 total=2 ild=no ildw=na`，`LS lsd g=5d fresh r=93 no-hit checked=2 fail=0 tr8=1 tr24=0`（`LS/chain` 与 `LS/owner` 均为 `STK0 lsd p98 id=158 no selected thread`）；`SpringBoard` `gen=5 -> 93`，`tid=10e` 仍停在 `ULOCK op=02 obj=1fa324878`（owner `tid=367`，`slide=05aa0000`，`PC=1d1220b58`、`LR=1d1224224`、`F1:18d72d228 18d72ceb8 18d72cac8 18d74fd10`、`F9:18c98c7cc 18d773c44 18d72d2d4 18d72ceb8`、`F17:195055c9c 195056cc0 1950328f8 195033374`）。
- **`reviewer`（`cd1548bf`）判读结论**：
  1. **Store 首装初始化子判据 ACCEPT**：`ovl=reset wr=ok`、`pg=0/41771`、`PC wr=ok`、`ARKV vol=ok` 成立；因 `rd=na` 且未做断电冷启，暂不证明跨断电持久化闭环。
  2. **分叉决策门 REJECT**：补齐 `MobileInstallation` / `FrontBoard` 空父目录并 `reset` 落盘后，`SpringBoard` 仍停在同构的 `ULOCK op=02`、`LSW` 仍为 `total=2`、`ild=no`，排除“仅缺这两个空父目录”的单一假设；当前亦不能反推必须预置特定文件。
  3. **阶段不提升**：bring-up 正式阶段与持久化验收均不提升。

## 下一步

1. **Store 持久化冷启收尾（须当轮授权）**：彻底断电后用同源无 reset 版 `out/dev/out/current/bootimg-0.bin`（`3c066dc9…2910e50e`）做单次 `fastboot boot`，验证 `DS ovl=resumed rd=ok`、`PC n=1`、`ARKV uuid=51B4D734-…` 一致性及 `mobileactivationd` 冷启零崩溃（`e=1 x=0 c=0`）。
2. **`lsd` / `installd` 卡点定位（先离线、后最小诊断面）**：离线核对 `installd`（`ild=no`）启动配置与 `SpringBoard` `tid=367` 完整等待目标；必要时将 `installd` 纳入退出/崩溃观测，明确其从未被拉起、启动即退出还是阻塞于前置依赖。
