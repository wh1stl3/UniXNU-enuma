# Bootprogress Legacy open r4 boot_b flash — 2026-11-26

- 用户本轮明确授权该指定包的 D2 诊断例外：一次 boot_b 写入，成功并确认同一设备后一次普通重启。主控提供最终 reviewer `ses_de7f2b79cffec4HOdtgVMW0e3e` PASS，实施 `5bc4cd9`、记录修复 `8e506d8`；deep 仅审设计，未审最终 diff。
- 首次只读枚举中 PowerShell `$matches` 与自动变量冲突，脚本退出；未完成门禁、未创建 claim、未写入。用户明确授权修复后从零继续；离线单目标、多目标、空、其他机型混合四例 selection 检查通过。
- 重新枚举 fastboot 一台，显式查询唯一 `product: enuma`、`current-slot: b`、`unlocked: yes`、`partition-size:boot_b: 0xC000000`（201326592 B），均 exit 0。
- 镜像 `out/bootprogress-legacy-open-20261126-r4/boot.img`，169951232 B，SHA-256 `cd76efaa275bd07f834938d79d833e1d3d8e74eb84eaae1361134c6267a3dbf5`；临写前重新核对大小与完整哈希。
- 写前原子 CreateNew `.cache/bootprogress-legacy-open-r4-flash-20261126.claimed` 成功，已消耗，禁止访问、删除或重放；未访问旧 claim。
- 21:36:37.629 至 21:36:42.000 +08:00 一次 `fastboot -s SERIAL flash boot_b IMAGE`，exit 0：`Sending 'boot_b' (165968 KB) OKAY [  3.832s]`，`Writing 'boot_b' OKAY [  0.415s]`，`Finished. Total time: 4.333s`。
- 写后重新枚举确认同一 serial，显式 product 为 enuma；21:36:42.103 至 21:36:42.133 +08:00 一次 `fastboot -s SERIAL reboot`，exit 0，`Rebooting OKAY [  0.000s]`。
- 无实际写入或重启重试、切槽、临时 boot、continue 或其他写入；重启后无设备命令。无设备回读或真实启动观察，阶段不提升。`self-checked`，独立 verifier 未复核。
