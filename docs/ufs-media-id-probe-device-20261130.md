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
  终态当时尚待用户提供；`denied/poison/timeout` 即停止，持续
  `pending/na`、无行或摘要不全按未取得结果。后续单帧判读见下。

### 固定 MEDIA 行首样本：用户提供的 vision 单帧判读

用户提供 `vision` 对本地 `enuma/media/media.jpg` 的单帧判读；本记录
作者未独立视觉复核。用户报告该帧完整可辨、无撕裂：

- `MEDIA complete`，`vid=01ce`、`sn=24`、`spec=0310`；
  **摘要已本地留存**，不将完整摘要或影像写入 Git。`sn` 是 serial
  内容字节数，不是原始串号；所提供原图的本地 ACL 已收紧至当前账户
  和 SYSTEM，图像内容未改变。
- 这是早期诊断页单帧：`BB2/BB6=0`、`CRASH=0`；该帧未观察到
  launchd、backboardd、SpringBoard、USTACK、SR 或 HID。这不是对
  后续画面或进程是否存在的判定。

一次 warm 会话只取得一个样本，未证明跨启动稳定；不因此签发
ENUSTOR1、设置 `storeBound` 或开启 mode 1/2。本记录轮未接设备或
重启；默认准入和正式阶段不变。

### 固定 MEDIA 行第二样本：另行授权的单次重启

- 用户授权不重刷、仅重启一次，以取得同一候选的第二个独立样本；不
  刷写、不改分区、不重试。`2026-11-30 12:01:57.8166767–12:01:57.9634252
  +08:00` fastboot 只读枚举列出两台；逐台 `getvar product` 返回目标
  `enuma`、另一台 `nuwa`，均 exit 0，当时恰好一台 enuma。目标
  `current-slot=b`、exit 0；除只读型号查询外未向 nuwa 发命令，该轮
  未枚举 adb。序列号不入库。
- 一次 `fastboot -s <enuma> reboot`，从
  `2026-11-30 12:02:27.4444243` 到 `12:02:27.5578830 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0。本轮无刷写、切槽、临时 boot、重试、设备回读、claim 访问或
  重启后设备命令；复用先前写入的候选，未回读设备，主机返回码不
  证明实际启动的镜像内容或探针已成功运行。
- 已提示用户拍摄诊断页第 43 行 `MEDIA ...`，完整摘要与影像仅留
  本地受限证据、不入 Git。`denied/poison/timeout` 即停止不重试；
  持续 `pending/na`、无行或摘要不全按未取得结果。当时第二样本及其
  与首样本的比较尚待提供；后续单帧判读见下。

### 固定 MEDIA 行第二样本：用户提供的 vision 单帧判读

用户提供 `vision` 对本地 `enuma/media/media1.jpg` 的单帧判读；本记录
作者未独立视觉复核。用户报告 `MEDIA complete`，`vid=01ce`、
`sn=24`、`spec=0310`，完整 MEDIA 行及其摘要与首样本逐字符一致；
**摘要已本地留存**，不将完整摘要或影像写入 Git。所提供第二张原图
的本地 ACL 已收紧至当前账户和 SYSTEM，图像内容未改变。

用户报告画面顶部可见 `Failed to mount root device` / `MACH Reboot`，
与探针终止后不发布 root 的预期相符；整屏有 panic/残片，单帧不能
证明这些内容与 MEDIA 行来自同一刷新。照片与第二次启动的关联依赖
`12:02:27` 的 reboot 记录及用户提供的关联，未独立核实时间对应。

这是用户报告的两次 warm 启动样本一致，仍缺冷启动样本；不因此签发
ENUSTOR1、设置 `storeBound` 或开启 mode 1/2。本记录轮未接设备或
重启；默认准入和正式阶段不变。

### 第三样本请求后的 fastboot 重启（非第三样本启动事件）

- 用户要求冷启动后取得第三样本，授权复用同一候选、仅重启一次，
  不刷写、不改分区、不重试。用户随后明确：第三样本来自断电冷启动，
  **不是下述 `fastboot reboot`**；冷断电与该命令的先后关系未提供，
  `fastboot reboot` 自身不证明冷启动。
- `2026-11-30 12:35:37.1570482–12:35:37.2971036 +08:00`
  首次 fastboot 只读枚举仅列目标，定向 `product=enuma`、exit 0；
  `12:47:53 +08:00` 定向 `current-slot=b`、exit 0。由于间隔较长，
  `12:51:42.8544115–12:51:42.9796998 +08:00` 重启前再次只读
  枚举和查询，仍仅列目标、`product=enuma`、exit 0。该轮未枚举
  adb、未向 nuwa 发命令；序列号不入库。
- 一次 `fastboot -s <enuma> reboot`，从
  `2026-11-30 12:55:02.7972747` 到 `12:55:02.9275781 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0。本轮无刷写、切槽、临时 boot、失败后重试、设备回读、
  claim 访问或重启后设备命令；未回读设备，主机返回码不证明实际
  启动的镜像内容或探针已成功运行。
- 已提示用户拍摄诊断页第 43 行 `MEDIA ...`；完整摘要与影像只留
  本地受限证据、不入 Git。重启后未查询设备，当前 fastboot/adb 状态
  与 product 未确认；第三样本由用户澄清为另一断电冷启动事件，见下。

### 固定 MEDIA 行第三样本：用户确认的断电冷启动

用户确认本地 `enuma/media/media2.jpg` 是断电冷启动后的第三样本，
不是上述 12:55 fastboot reboot 的结果；并提供 `vision` 单帧判读。
本记录作者未独立视觉复核或核实断电过程。用户报告 `MEDIA complete`，
`vid=01ce`、`sn=24`、`spec=0310`，与前两次的完整 MEDIA 行和摘要
逐字符一致；**摘要已本地留存**，完整摘要和影像不入 Git。第三张
原图的本地 ACL 已收紧至当前账户和 SYSTEM，图像内容未改变。

用户报告顶部仍有 `Failed to mount root device` / `MACH Reboot` /
panic，MEDIA 行完整；整屏有残片，单帧不能证明这些内容来自同一
刷新。照片与各启动事件的关联依赖用户口述和既有 reboot 记录；
第三样本的断电冷启动归属为用户确认，未独立核实其时间及与 12:55
命令的先后关系。

用户报告的三次样本分别为首次启动、第二次 fastboot reboot 和第三次
断电冷启动，VID、`sn`、spec 与摘要一致；这是有限的单设备样本，
不因此签发 ENUSTOR1、设置 `storeBound` 或开启 mode 1/2。本记录轮
未接设备或重启，正式阶段不提升。
