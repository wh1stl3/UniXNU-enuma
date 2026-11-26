# Bootprogress HID event r2 boot_b flash — 2026-11-26

- 当轮授权本指定包的 D2 诊断例外：一次 boot_b 写入，成功并确认同一设备后一次普通重启。主控提供 Astra reviewer `ses_de827b7f0ffe7wEEJUblqFoRrN` 对指定件最终 PASS，且确认本次 D2 例外授权充足；未提供 deep_reviewer 最终审查。
- fastboot 唯一设备显式查询 `product: enuma`、`current-slot: b`、`unlocked: yes`、`partition-size:boot_b: 0xC000000`（201326592 B），均 exit 0；adb 另见 nuwa recovery，未向其发送设备命令。
- 镜像 `out/bootprogress-hid-event-20261126-r2/boot.img`，169951232 B，SHA-256 `e278d568b7c59fb9dafffbfe3617159d6f062421ebbad5e4447703c9732f13eb`；来源 `local/bootprogress-hid-event-20261126@cf29ecd`（主控提供），临写前重新核对大小与完整哈希。
- 20:35:35.613 +08:00 原子 CreateNew `.cache/bootprogress-hid-event-r2-flash-20261126.claimed` 成功，已消耗，禁止访问、删除或重放；未访问旧 claim。
- 20:35:35.619 至 20:35:40.009 +08:00 一次 `fastboot -s SERIAL flash boot_b IMAGE`，exit 0：`Sending 'boot_b' (165968 KB) OKAY [  3.835s]`，`Writing 'boot_b' OKAY [  0.327s]`，`Finished. Total time: 4.264s`。
- 写后再次枚举确认同一设备、显式 product 为 enuma；20:35:40.100 至 20:35:40.138 +08:00 一次 `fastboot -s SERIAL reboot`，exit 0，`Rebooting OKAY [  0.000s]`，`Finished. Total time: 0.000s`。
- 无重试、切槽、临时 boot、continue 或其他写入；重启后无设备命令。无设备回读、启动画面或 HID 运行证据，不提升阶段。`self-checked`，独立 verifier 未复核。
