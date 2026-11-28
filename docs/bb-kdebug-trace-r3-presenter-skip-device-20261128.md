# presenter sync skip r3 单次 boot_b 刷写（2026-11-28）

`self-checked`：主机报告一次刷写及随后一次重启成功；屏幕观察等待用户录像。
未回读设备内容，正式阶段不提升。

## 授权与写前门禁

- 用户本轮明确授权唯一 `enuma` 的一次 `flash boot_b`，成功并确认同设备后
  一次普通重启；禁止刷其他分区、改分区或重试。先前临时 `fastboot boot`
  指令已取消，本轮未执行该命令。
- 最终审验由主控提供并已在写前提交
  `2be11bff87493854be15192c38065a30d4debccb` 登记：`deep_reviewer`
  `ses_dde423c64ffeGtKNCX3X9864D2` **PASS WITH CONDITIONS**；
  `verifier` `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**。同实例、
  同次 block 6、无换代等条件及首次主机 ASan 抖动见
  [审验记录](bb-kdebug-trace-r3-presenter-skip-20261128.md#最终审验主控提供)。
- 写前 `adb -s <enuma> devices -l` 无设备，`fastboot -s <enuma> devices`
  仅列目标；定向 `product=enuma`、`current-slot=b`、`unlocked=yes`、
  `partition-size:boot_b=0xC000000` 均 exit 0。序列号不入库。
- `out/bb-kdebug-trace-20261128-r3-presenter-skip/boot.img` 为
  169,951,232 B，SHA-256
  `21f272465f646a6df6023cf83df3539394ace63e9a3d7ed9ee6f22957dbfea02`；
  写前再次核对大小、哈希及目标 product。
- 新 claim
  `.cache/bb-kdebug-trace-r3-presenter-skip-boot-b-20261128-a362a9b8c6454da582115588c61cb167.claimed`
  于 `2026-11-28 23:23:56.9654272 +08:00` 以 `CreateNew` 排他创建，
  已消耗，禁止访问、删除或重放；未访问既有 claim。

## 刷写及写后停止

一次 `fastboot -s <enuma> flash boot_b
out/bb-kdebug-trace-20261128-r3-presenter-skip/boot.img`，从
`2026-11-28 23:23:56.9683899` 到 `23:24:01.5422607 +08:00`：

```text
Sending 'boot_b' (165968 KB)                       OKAY [  4.069s]
Writing 'boot_b'                                   OKAY [  0.381s]
Finished. Total time: 4.537s
```

exit 0；无重试、其他分区刷写、切槽、临时 boot 或设备回读。

写后 `fastboot -s <enuma> devices` 列出目标和另一台设备，exit 0。本次
操作脚本使用了**仅一台 fastboot 设备**的写后门禁，比项目要求的「唯一
enuma」更严格，因此输出 `STOP: postflash unique target gate` 并停止，
当时未执行写后的目标 product 复核，也**未执行 reboot**。另一台此前经只读
查询为 `nuwa`，用户亦明确指认；当时用户禁止对其发命令，故该次写后门禁
没有向其定向查询或操作。该次枚举中目标仍列为 fastboot。

当时已提示用户录像，但 r3 尚未重启，观察窗未开始；随后由用户另行授权
型号复核和单次重启，不重刷本次镜像。

## 后续单次重启

- 用户随后明确要求逐台只读确认型号，仅对唯一 `enuma` 执行一次 reboot；
  不刷写任何分区。序列号按项目规则不入库。
- `2026-11-28 23:29:10 +08:00` 主机枚举：adb 无设备，fastboot 两台。
  逐台执行 `fastboot -s <serial> getvar product`：目标为 `enuma`，另一台
  为 `nuwa`，两次均 exit 0；仅目标一台为 enuma。nuwa 只做型号只读查询，
  未对其发 reboot 或刷写命令。
- 一次 `fastboot -s <enuma> reboot`，从
  `2026-11-28 23:29:51.3134920` 到 `23:29:51.4330509 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0；无重试、额外刷写或重启后设备命令。此结果仅为主机报告命令成功，
  不是启动画面或运行时通过证据。
- 已提示用户从启动开始录像；按授权观察最多约 15 分钟，或见 logo/panic
  提前停止，并遵守 deep 审查的崩溃或换代停止条件。是否开始录像及屏幕读数
  待主控提供；本记录未观察视频、串口、fixup 命中或 `DD → DE`。
