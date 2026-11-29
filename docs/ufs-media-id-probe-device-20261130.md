# enuma media-id 终止式探针：审验与设备记录

## 最终审验与写前状态

旧候选刷写当轮用户仅授权对唯一确认的 enuma 单次刷写 `boot_b`，**不重启、不
启动探针**；不刷其他分区、不重试、不对 nuwa 写入或改变其状态。
审验对象为提交 `67a5b57a86a9e81de1c3bf5ac5f571ee7380195b` 与镜像
`out/ufs-media-id-probe-20261130-a/boot.img`，169,951,232 B，
SHA-256 `4e30004fec2402e40a214617d2fb397999a15a30614982316f5c76b35d34e29e`。

### 最终审验（用户提供）

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对上述提交
  和镜像给出 **PASS WITH CONDITIONS**：放行单次终止式取样，仅限该
  哈希、包内参数、唯一 enuma 和当轮一次启动。本轮用户仅授权刷写，
  审验结论不是启动或重启授权。
- 后续观察成功须捕获 `ENUMA_MEDIA_ID TERMINAL complete` 及 VID、
  serial 内容字节数、spec 和 64 个十六进制字符的摘要；`TERMINAL denied`、
  poison、timeout、误入 root 或缺终态即停止，不重试。serial 字段是
  内容字节数，不是原始 serial。
- 一个 warm 会话只取一个样本，不能据此认定跨启动稳定；不签发
  ENUSTOR1、不置 `storeBound`、不开 mode 1/2，不改变默认准入。
- `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：
  两目录 boot 镜像均为上述大小和哈希；宏关闭的反汇编/重定位归一化
  后同 r64，`startRoot` 调用边正确，记录检查 48 区域通过。审验结果
  为用户提供，登记者未复跑构建或审查。

登记时主机自检指定镜像大小与 SHA-256 匹配；未枚举设备、未建新
claim、未刷写或重启；最终审验在写前以提交
`cd14a2be327d62b6986bd94b0653ce4a17a98e4e` 登记。

## 单次刷写，不重启

- `2026-11-30 00:15:27.6697136–00:15:27.8078923 +08:00`
  fastboot 只读枚举仅列目标；定向 `product=enuma`、`current-slot=b`、
  `unlocked=yes`、`partition-size:boot_b=0xC000000` 均 exit 0。该轮
  为 fastboot-only，未枚举 adb，也未向 nuwa 发命令；序列号不入库。
- 写前核对指定镜像为 169,951,232 B，SHA-256
  `4e30004fec2402e40a214617d2fb397999a15a30614982316f5c76b35d34e29e`。
  新 claim
  `.cache/ufs-media-id-probe-boot-b-20261130-9bae3ec374bd4e04a5ff4eb331b31fea.claimed`
  于 `2026-11-30 00:16:36.2228514 +08:00` 以 `CreateNew` 排他创建；
  已消耗，禁止访问、删除或重放。旧 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/ufs-media-id-probe-20261130-a/boot.img`，从
  `2026-11-30 00:16:36.2280727` 到 `00:16:40.7958143 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.080s]
  Writing 'boot_b'                                   OKAY [  0.370s]
  Finished. Total time: 4.536s
  ```

  exit 0。`00:16:53 +08:00` 写后仅对目标执行只读 `getvar product`，
  返回 `product: enuma`、exit 0；目标当时仍在 fastboot。
- 无重试、其他分区刷写、切槽、临时 boot、reboot、continue 或设备
  回读。该轮未启动探针、未观察任何 media-id 终态；刷写返回成功不
  证明设备侧镜像内容、介质身份或跨启动稳定。该轮没有自动重启；
  默认准入、`storeBound`、mode 1/2 和正式阶段不变。

## 固定 MEDIA 行候选最终审验与写前状态

用户本轮授权对唯一确认的 enuma 单次刷写 `boot_b`、成功后单次重启；
不刷其他分区、不重试、不对 nuwa 写入或改变其状态。审验对象为提交
`04dc22a879f3d247a4c50d495866bdff0759d7a4` 与镜像
`out/ufs-media-panel-20261130-second/boot.img`，169,951,232 B，
SHA-256 `729e8bd7371fead1350333627ca260ba3d06ee198a6bc83aa1207a14c8a9867d`。
此前只刷未启动的是旧镜像 `4e30004f…d34e29e`，不是本次镜像。

### 最终审验（用户提供）

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对上述提交
  和镜像给出 **PASS WITH CONDITIONS**，仅限该哈希/参数、唯一 enuma
  及当轮授权。成功须一帧完整可辨 `MEDIA complete`、VID、`sn`、
  spec 与 64 个十六进制字符摘要；`sn` 是 serial 内容字节数，不是
  原始串号。`denied/poison/timeout` 即停止，不重试；持续 `pending/na`、
  无行或摘要不全记为未取得结果；root-wait 符合设计。
- 一次 warm 会话一个样本，不能据此认定跨启动稳定；不置 `storeBound`、
  不签发 ENUSTOR1、不开 mode 1/2，不改变默认准入。
- `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：
  两目录 boot 镜像均为上述大小和哈希；MEDIA/r13 差分 fixture、
  宏关闭对照、链接边、ABI 358 槽及记录检查 48 区域通过。上述结果
  为用户提供，登记者未复跑构建或审查。

登记时主机自检指定新镜像大小与 SHA-256 匹配，尚未枚举设备、未建
本候选新 claim、未刷写或重启；最终审验在写前以提交
`cd658ccc7d084f0876959ea9b2d0cddb6d0cfb0d` 登记。

### 固定 MEDIA 行候选：单次刷写与重启

- `2026-11-30 00:46:01.9957479–00:46:02.1273597 +08:00`
  fastboot 只读枚举列出两台；逐台 `getvar product` 分别返回目标
  `enuma`、另一台 `nuwa`，均 exit 0，当时恰好一台 enuma。该轮为
  fastboot-only，未枚举 adb；除授权的只读型号查询外未向 nuwa 发
  定向命令。序列号不入库。
- 目标的 `current-slot=b`、`unlocked=yes`、
  `partition-size:boot_b=0xC000000` 均 exit 0；写前核对指定新镜像
  为 169,951,232 B、SHA-256
  `729e8bd7371fead1350333627ca260ba3d06ee198a6bc83aa1207a14c8a9867d`，
  不是此前只刷未启动的旧 `4e30004f…d34e29e`。
- 新 claim
  `.cache/ufs-media-panel-boot-b-20261130-d7f3a17db43f4c2cba515cbfa4ef4e4b.claimed`
  于 `2026-11-30 00:46:48.8757030 +08:00` 以 `CreateNew` 排他创建；
  已消耗，禁止访问、删除或重放。旧 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/ufs-media-panel-20261130-second/boot.img`，从
  `2026-11-30 00:46:48.8805211` 到 `00:46:53.4907170 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.132s]
  Writing 'boot_b'                                   OKAY [  0.360s]
  Finished. Total time: 4.579s
  ```

  exit 0。随后一次 `fastboot -s <enuma> reboot`，从
  `2026-11-30 00:47:07.1029205` 到 `00:47:07.2145511 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0；无重试、其他分区刷写、切槽、临时 boot、设备回读或重启后
  设备命令。主机返回码不证明设备侧镜像内容或探针已正常运行。
- 已提示用户录像或拍照诊断页第 43 行 `MEDIA ...`。录像、画面及
  终态尚待用户提供；`denied/poison/timeout` 即停止，持续 `pending/na`、
  无行或摘要不全按未取得结果。默认准入、`storeBound`、mode 1/2 和
  正式阶段不变。
