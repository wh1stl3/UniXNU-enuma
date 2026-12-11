# SESSION-HANDOFF 2026-12-11

## 现状
构建系统重构已验收完成并合入 `main`；当前在做用户态卡点修复第一批，代码已改、已出包，**未审未上机**。

## 仓库
- `buildkit`：`main` @ `9c71bd7`，干净，无 remote。
- `UniXNU-enuma`：`main` @ `742bcc2`（已 push）；工作树 7 文件未提交（第一批修复）。

## 基线产物
- `out/latest-6/out/current/bootimg-0.bin`：169,951,232 B，`fad376c5…8207`（静态 + 实机通过）。
- `out/userdata-root/userdata.sparse.img`：8,811,031,268 B，`ee3bb0eb…f7095ae`（raw `fd43ee70…cbe03093`），已加入 `clean-out.ps1` 豁免。
- `out/dev/out/current/bootimg-0.bin`：169,951,232 B，`10dd909a…9df8`（第一批修复产物，待审）。

## 第一批修复（未提交、未审、未上机）
`sheng-lite=2` 禁用 `iconservicesagent`（`BootWatchdogPolicy.c` + `package.py:32`）；CoreUI `text-fixup` 第 5 条（`package.py:26,118-122`）；`armcpu-spi-ipi=1`（`package.py:34`）；`XNU_SHENG_PMGR=1`（`bsd-init-object.py:46` + `abi-audit.py`）。19 单测过，`abi-audit` 358/207/340 全过。

## 阻塞
`google-ai-plan` 额度耗尽，`coder`/`coder_hard`/`reviewer`/`deep_reviewer`/`decider`/`analyzer`/`vision` 不可用；仅 `main`/`scout`/`verifier`（deepseek）可用。处置由用户定：换 API key、等重置、或临时指定其他模型（结论标「未经原配置模型审查」）。

## 下一步
1. 审 7 文件 diff（启动链，必要时升 `deep_reviewer`）。
2. 补 `porting.toml` / observation / 指针，过 `porting-record.py check` 后单次提交。
3. 授权一次 `fastboot boot out/dev/...bootimg-0.bin`（不刷 `userdata`），判据：`LSW total > 2` 或 `SpringBoard` 离开 `ULOCK op=02`、无 `No PMGR?` panic、副核 `ipi > 0`。
4. 第二批：接入 `EnumaDataArk.c` 写 `data_ark.plist`（放开 `:432` 的 `store_mode != 0`）、换含 `MobileInstallation`/`FrontBoard` 的新 seed、授权一次 `sheng-data-reset=1` 首装后冷启。

## 边界
- 设备操作须当轮授权，`-s <serial>`，按型号 `enuma` 识别；上次 serial `d0fd0840`。
- `.cache/enuma-latest-6-userdata-flash-boot-20261211.claimed` 已消耗，禁止访问/删除/重放。
- 构建纪律：缓存 `enuma/.bk-cache`、工作根 `.bk-work`、试错统一 `out/dev`、成功自动清 `.bk-work/build-*`；禁止囤积轮次目录。
