# Bootprogress display-chain r2 boot_b flash — 2026-11-26

- 用户本轮授权指定镜像一次 `boot_b` 写入，成功并确认同一设备后一次普通重启。主控提供 reviewer `ses_de7b457baffeyZILshYeWacX1Q` 对下列 SHA 的最终 PASS WITH CONDITIONS；非 deep 最终镜像审查。主控提供 verifier 已独立复建并完成 33 区检查。
- 只读枚举后唯一目标为 fastboot `product: enuma`；临写门禁 `current-slot: b`、`unlocked: yes`、`partition-size:boot_b: 0xC000000`（201326592 B），查询均 exit 0。
- `out/bootprogress-display-chain-20261126-r2/boot.img` 临写大小 169951232 B，SHA-256 `6533f27e784037cd479d905dff5d732ad01e0398770b90a7ecf59006fe3533af`。
- 写前原子 CreateNew `.cache/bootprogress-display-chain-r2-flash-20261126.claimed` 成功；已消耗，禁止访问、删除或重放。
- 22:50:55.407 至 22:50:59.702 +08:00 一次 `fastboot -s SERIAL flash boot_b IMAGE`，exit 0：Sending OKAY 3.830s，Writing OKAY 0.332s，总 4.250s。
- 写后枚举确认同一 serial、定向 product 为 enuma；22:50:59.805 至 22:50:59.844 +08:00 一次 `fastboot -s SERIAL reboot`，Rebooting OKAY，exit 0。
- 无重试、切槽、临时 boot、continue、其他写入或设备回读；重启后无设备命令。启动见下方单帧观察，阶段不提升。`self-checked`；此次刷写和记录未独立复核。

## 单帧观察

- 原图 `media/display-chain-r2.jpg`（工作区本地，未入库），SHA-256 `403111745751ebcf8e1b1424db898b5bd4bbbe42d786159cb6fe2e3fdf2b024d`；以下仅为该帧屏上可见内容的转录。
- 屏上 `time=158s`；`stage: Starting userspace`；`LIVE: DEADLINE EXCEEDED`。
- `UFS requests=222143 verified4K=990109 failures=0 integrity=0 published=2`
- `BB latest exec (not attributed): pid=34 uid=34 ver=183 gen=1`
- `Legacy open: not attributed (absence unknown)`
- `DT inline gen=0: /arm-io=unknown enuma-gop-display=unknown | direct path only`
- `IOMobileFramebuffer first-match=unknown | board iterator return=unknown | pairing unknown`
- `Open early=unknown | iter object early/call=?/? | open lock loss (unowned)=none seen`
- `DISPLAY Legacy service sticky: registered=1`
- `VALIDATE enter=0 accept=0 reject=0`；`Legacy server final: unknown`；`Method: not tracked without successful object key`
- `backboardd run_state=3`、`SpringBoard run_state=3`
- `PREPARE enter=0 false=0`
- console 可见 `enuma-ctl all=0 bb=0`、`enuma-att` 全 0、`enuma-ipc send=31691 recv=21887, bb 25/25, sb 113/83`
- 边界：这是**单帧**、非连续观察；未见桌面或锁屏；`unknown` 不等于失败；`run_state=3` 是一次性缓存值，不是持续采样。该帧证明本次启动进入了用户态并完成了 `backboardd` exec；不证明持续运行、交互或显示输出，阶段不提升。`self-checked`。
