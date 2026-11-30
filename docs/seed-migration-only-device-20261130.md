# enuma migration plist 候选：审验与设备记录

## 写前审验与授权

用户本轮授权对唯一确认的 enuma 单次刷写 `boot_b`，不重启、不刷
其他分区、不重试、不操作 nuwa。审验对象为提交
`7c911d1a48e40f6fad693c56d2d9c6ec216c7129` 与
`out/seed-migration-only-20261130-pass2/boot.img`，169,951,232 B，
SHA-256 `bd86c7608ff7a564403afc65f39fecb49d486d2fe5c019f40369ca0d81352200`。
此前 `boot_b` 的固定 MEDIA 行候选为 `729e8bd7…8a9867d`，设备侧
内容未回读；不能把它当作本次候选。

主控提供的最终审验：普通 `reviewer`
`ses_dd4e92ba3ffeG9KUZAoctATgvq` **PASS**，FAT 唯一内容变化为
`Payloads/scratch-data.img`；seed 394 → 393 仅删 migration plist，
`.fseventsd` 和 Data UUID 不变，fsck 通过，未混入持久 Data、
ENUSTOR1、reset 或 media probe。`verifier`
`ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**，两目录镜像大小和哈希
一致、仅 seed 成员变化、记录检查 48 区域；APFS 编辑本体为 VM
一次性记录，未独立重跑。未提供 deep_reviewer 结论，不将普通审查
记作 deep 审查；细节见 `docs/seed-migration-only-20261130.md`。

写前登记时自检指定镜像大小与哈希匹配，尚未识别设备、创建本轮
claim、刷写或重启。以后是否启动须另行授权；本轮不能证明迁移、
显示进度或持久 Data 成功，正式阶段不提升。

## 只读枚举停止

`2026-11-30 14:24:49.7077276–14:24:49.9137159 +08:00` 执行一次
`fastboot -s <requested-enuma> devices`，exit 0、设备列表为空。
未发现目标，因而停止；未查询任何设备的 product、槽位或其他变量，
未枚举 adb，当时设备连接状态及 product 未知。未向 nuwa 发命令。

该次未创建 claim、未发 flash、未刷其他分区、未重启、未重试；因此
没有 flash 输出或返回码，不能声称已部署该候选。后续设备操作须另行
确认目标和授权；正式阶段不提升。

## 重新授权后的单次刷写，不重启

- 用户确认 enuma 已进入 fastboot，并重新授权仅刷 `boot_b` 一次，
  不重启、不刷其他分区、不重试。`2026-11-30
  14:35:19.9074083–14:35:20.0346543 +08:00` 只读枚举仅列一台；
  定向 `product=enuma`、exit 0，确认目标唯一。未向 nuwa 发命令，
  未枚举 adb；设备序列号不入库。
- 写前自检镜像为 169,951,232 B，SHA-256
  `bd86c7608ff7a564403afc65f39fecb49d486d2fe5c019f40369ca0d81352200`。
  新 claim `.cache/seed-migration-only-boot-b-20261130-attempt2.claimed`
  于 `14:35:20.3596284 +08:00` 以 `CreateNew` 创建；已消耗，禁止
  访问、删除或重放。旧 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/seed-migration-only-20261130-pass2/boot.img`，从
  `2026-11-30 14:35:20.3651535` 到 `14:35:24.9829251 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.115s]
  Writing 'boot_b'                                   OKAY [  0.384s]
  Finished. Total time: 4.586s
  ```

  exit 0。`14:35:24.9831732–14:35:25.0223022 +08:00` 写后仅对目标
  做一次只读 `getvar product`，返回 `product: enuma`、exit 0；
  目标当时仍在 fastboot。
- 无重启、其他分区刷写、切槽、临时 boot、continue、重试或设备
  回读。主机返回成功不证明设备侧镜像内容或候选运行；迁移、进度条
  和持久 Data 均未验证，正式阶段不提升。当时后续启动须另行授权。

## 另行授权的单次重启，画面待提供

- 用户另行授权不重刷、仅重启一次，观察已刷写的 migration plist
  候选；不刷写、不改分区、不重试。`2026-11-30
  15:06:29.7021313–15:06:29.8277397 +08:00` 只读枚举仅列一台，
  定向 `product=enuma`、`current-slot=b` 均 exit 0；未向 nuwa
  发命令，未枚举 adb，设备序列号不入库。
- 一次 `fastboot -s <enuma> reboot`，从
  `2026-11-30 15:06:29.9370668` 到 `15:06:29.9636441 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0；无刷写、切槽、重试、claim 访问或重启后设备命令。
  此前设备侧未回读，重启返回成功不证明候选实际运行。
- 已提示用户录像或拍照：Apple logo 下是否出现进度条、banner 或
  等待链是否继续、是否进入锁屏或桌面，或出现 `MACH Reboot`。
  画面与运行结果待用户提供；正式阶段不提升。

## 重新部署及单次重启

- 用户重新授权单次刷写 `boot_b` 并重启一次，不刷其他分区、不
  重试。`2026-11-30 18:03:18.0241252–18:03:18.4150602 +08:00`
  只读枚举 fastboot 两台、adb 零台；逐台 `getvar product` 返回
  唯一目标 `enuma` 与另一台 `nuwa`，均 exit 0。nuwa 仅接收该只读
  型号查询，未接收其他命令；目标已在 fastboot，未执行 adb 切换。
  写前目标 `current-slot=b`、exit 0；设备序列号不入库。
- 写前自检镜像为 169,951,232 B，SHA-256
  `bd86c7608ff7a564403afc65f39fecb49d486d2fe5c019f40369ca0d81352200`。
  新 claim `.cache/seed-migration-only-boot-b-20261130-attempt3.claimed`
  于 `18:04:59.0488685 +08:00` 以 `CreateNew` 创建；已消耗，禁止
  访问、删除或重放。旧 claim 未访问；审验来源见本记录写前审验。
- 一次 `fastboot -s <enuma> flash boot_b
  out/seed-migration-only-20261130-pass2/boot.img`，从
  `2026-11-30 18:04:59.0558534` 到 `18:05:03.5556264 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.026s]
  Writing 'boot_b'                                   OKAY [  0.361s]
  Finished. Total time: 4.468s
  ```

  exit 0。随后一次 `fastboot -s <enuma> reboot`，从
  `18:05:03.5567157` 到 `18:05:03.5887032 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0。无其他分区刷写、切槽、重试、设备回读或重启后设备命令；
  主机返回成功不证明设备侧镜像内容或候选实际运行。
- 已提示用户录像或拍照，观察进度条、banner/等待链、锁屏或桌面
  以及 `MACH Reboot`；当时画面与运行结果待提供，后续口述见下。

### 用户口述，主控转述

用户报告上述重新部署和重启后的观察中无进度条，banner 正常显示
（r13 等待链）。本记录作者未独立观察；照片或录像尚待提供。

对照边界：主控转述 nuwa 的效果还包含 `sheng-data-reset=1`，会清
持久 Data overlay 位图并重建 header；enuma 本候选使用 scratch Data，
没有相同的持久 overlay 状态。本次 enuma 观察中，仅删除 migration
plist 的单变量未复现进度条；不能据此确定缺少进度条的原因，或证明
reset 与进度条的因果关系。本记录轮未接设备或重启，正式阶段不提升。
