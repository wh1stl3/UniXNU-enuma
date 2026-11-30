# enuma ENUSTOR1 维护取证：审验与设备记录

## 写前审验与授权

用户授权唯一确认的 enuma 单次刷写 `boot_b`、单次重启采集；不刷
其他分区、不重试、不对 nuwa 写入或改变其状态，不开启介质写或
flush。审验对象为提交 `86fff6769cbbaf0b400521039e346d9654a55fe4`
及 `out/ufs-store-evidence-20261130-f/boot.img`，169,951,232 B，
SHA-256 `77b2bd9af854fc9aab04db8e847da9ba903b2006dbc88e1afc20e2b603930d58`。

主控提供 `deep_reviewer` `ses_dddca4b8fffeCn2TCH4w8gNqoZ`
**PASS WITH CONDITIONS**，仅限该哈希、原维护参数、唯一 enuma 与
当轮授权；`verifier` `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：
两目录镜像同哈希、23 项及 3 种媒体配置测试、调用图、宏关闭对照和
48 区域记录检查通过。High 修复 `7d6c73d7` 只改主机签发路径及
其测试、文档和记录，不改目标端镜像；源码涉及 `sign_maintenance()`、
`maintenance_body()` 和 `_validate_terminal()`，未提供该修复的
独立复审结论。细节见 `docs/store-evidence-isolation-20261130.md`。

采集完成必须在同一次启动取得完整九行 `ENUSTOR1_MAINT`：一行
geometry、七项完整摘要及
`terminal acquisition-complete; offline validation required; no grant`。
`MEDIA complete` 单独不算完成；`denied`、timeout、poison、缺行、
摘要截断、只有 MEDIA 或 root-wait 即停、不重试，意外发布 UFS 根
窗口亦停止。root-wait 本身不是采集完成证据。完整摘要和影像只留
本地受限证据，不入 Git；不得拼接不同启动的记录。

九行只是采集完成，不是离线验证、签发、介质写/flush、`storeBound`
或 mode 1/2 准入；不证明持久 Data 或正式阶段通过。写前登记时自检
指定镜像大小与哈希匹配，尚未识别设备、创建本轮 claim、刷写或重启。

## 单次刷写及重启

- `2026-11-30 18:31:31.0759998–18:31:31.2317210 +08:00` 的
  fastboot 只读枚举仅列一台；定向 `product=enuma`、
  `current-slot=b` 均 exit 0。该轮为 fastboot-only，未枚举 adb、
  未向 nuwa 发命令；设备序列号不入库。
- 写前再次自检镜像为 169,951,232 B，SHA-256
  `77b2bd9af854fc9aab04db8e847da9ba903b2006dbc88e1afc20e2b603930d58`。
  新 claim `.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed`
  于 `18:31:31.6117963 +08:00` 以 `CreateNew` 创建；已消耗，禁止
  访问、删除或重放。旧 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/ufs-store-evidence-20261130-f/boot.img`，从
  `2026-11-30 18:31:31.6173008` 到 `18:31:36.1856753 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.071s]
  Writing 'boot_b'                                   OKAY [  0.386s]
  Finished. Total time: 4.541s
  ```

  exit 0。随后一次 `fastboot -s <enuma> reboot`，从
  `18:31:36.1861432` 到 `18:31:36.2161023 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0。无其他分区刷写、切槽、重试、设备回读或重启后设备命令；
  未发维护介质写或 flush 命令。主机返回成功不证明设备侧镜像内容、
  运行命令轨迹或采集成功。
- 已提示用户连续拍摄同次九行及 terminal 行，按上节失败判据停止、
  不重试；当时九行读数和运行画面待提供，后续单帧判读见下。

### 用户提供的 vision 单帧判读

用户提供 `vision` 对本地 `enuma/media/media_panic.jpg` 的判读；
本记录作者未独立视觉复核。用户报告画面有
`panic(cpu 0 ...): Failed to mount root device @IOKitBSDInit.cpp:984`
及 `MACH Reboot`，与终止探针不发布 root 后的预期路径相符，不是
取证代码崩溃证据；照片中无可读调用栈。

该帧仅见 `MEDIA complete`、`vid=01ce`、`sn=24`、`spec=0310`；
摘要与影像仅留本地，不入 Git。`sn` 是 serial 内容字节数，不是
原始串号。所提供原图的本地 ACL 已收紧至当前账户和 SYSTEM，
图像内容未改变。该帧未见 `ENUSTOR1_MAINT`、geometry、七项摘要
或 terminal 行，同次九行未观察，采集完成条件未满足。

单张照片不能判定九行从未输出：它们可能已滚出或被 panic 覆盖；
维护取证是否执行未定。照片与本次启动的关联由用户提供，未独立
核实。本记录轮未接设备或重启，不签发准入，正式阶段不提升。

## 固定 MAINT 面板候选最终审验与写前状态

用户授权对唯一确认的 enuma 单次刷写 `boot_b`、单次重启采集；
不刷其他分区、不重试、不对 nuwa 写入或改变其状态，不开启介质
写或 flush。审验对象为提交 `ed960f3b7d55109a4984a15475272ef42610cf2c`
与 `out/ufs-store-evidence-order-b/boot.img`，169,951,232 B，
SHA-256 `9d87eb92d6942b802c05dd103f7c2c477472de462e184470eb8c5acd9696eaa6`。
它不是上述旧终止式取证镜像。

主控提供 `deep_reviewer` `ses_dddca4b8fffeCn2TCH4w8gNqoZ`
**PASS WITH CONDITIONS**，仅限该哈希、原参数、唯一 enuma 和当轮
授权；`verifier` `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：
两目录镜像同哈希，固定行完整合成 fixture、24 项及 3 种媒体配置
测试、调用边和 48 区域记录检查通过；UFS 单元与上一固定面板候选
字节相同。以上审验为主控提供，本记录作者未复跑审查或构建。

采信须同次启动取得完整稳定画面：第 33–42 行含
`MAINT status=complete`、几何、六项完整摘要和第 42 行
`acquisition-complete … no grant`，第 43 行含完整 MEDIA 摘要；
`Data UUID=na` 须对同一 seed 离线核验。MAINT/MEDIA 不是同一原子
快照，12 秒是等待请求而非画完确认。`denied/poison/timeout/panic`
或意外根窗口即停；缺行、截断或只有 MEDIA 记为未取得完整收据，
不重试。完整摘要与影像只留本地受限证据，不入 Git，不拼接不同
启动记录；画面完整不等于离线验证、签发或存储准入。

写前登记时自检指定镜像大小与哈希匹配；尚未识别设备、创建本轮
claim、刷写或重启，正式阶段不提升。

## 固定 MAINT 面板：单次刷写与重启

- `2026-11-30 19:01:03.7890868–19:01:03.9314737 +08:00` 的
  fastboot 只读枚举仅列一台；定向 `product=enuma`、
  `current-slot=b` 均 exit 0。该轮为 fastboot-only，未枚举 adb、
  未向 nuwa 发命令；设备序列号不入库。
- 写前再次自检镜像为 169,951,232 B，SHA-256
  `9d87eb92d6942b802c05dd103f7c2c477472de462e184470eb8c5acd9696eaa6`。
  新 claim `.cache/ufs-store-maint-panel-boot-b-20261130-attempt1.claimed`
  于 `19:01:04.3153537 +08:00` 以 `CreateNew` 创建；已消耗，禁止
  访问、删除或重放。旧 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/ufs-store-evidence-order-b/boot.img`，从
  `2026-11-30 19:01:04.3217383` 到 `19:01:08.8365428 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.030s]
  Writing 'boot_b'                                   OKAY [  0.371s]
  Finished. Total time: 4.487s
  ```

  exit 0。随后一次 `fastboot -s <enuma> reboot`，从
  `19:01:08.8373136` 到 `19:01:08.8685849 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0。无其他分区刷写、切槽、重试、设备回读或重启后设备命令；
  未发维护介质写或 flush 命令。主机返回成功不证明设备侧镜像内容、
  运行命令轨迹或收据完整。
- 已提示用户立即连续拍摄同次第 33–43 行；当时画面与固定行读数
  待提供，后续用户提供的单帧判读见下。

### 用户提供的 vision 单帧判读

用户提供 `vision` 对本地 `enuma/media/MAINT.jpg` 的单帧目读；
本记录作者未独立视觉复核。用户报告：

- `MAINT status=complete`，`lun=0 last=61880319 blocks=61880320
  block=4096 seed_bytes=2211984 seed_logical=2146996224`。
- 显示 `gpt/shnroot/os-policy/sysos-policy/seed-packed/seed-logical`
  六项摘要，`data-uuid=na (offline from exact seed)`；第 42 行为
  `MAINT terminal acquisition-complete; offline validation required; no grant`。
- `MEDIA complete vid=01ce sn=24 spec=0310`；该帧未见
  `denied/poison/timeout/incomplete`。`sn` 是 serial 内容字节数，
  不是原始串号。

摘要已本地留存，摘要值和影像不入 Git；长摘要逐字符仍待近拍核对。
原图 ACL 已收紧至当前账户和 SYSTEM，图像内容未改变。照片与本次
启动的关联由用户提供，未独立核实；MAINT/MEDIA 非同一原子快照。
面板报告采集完成不等于离线验证通过，`data-uuid=na` 仍须对同一
seed 离线核验；长摘要未核对前不能将其作为完整可用收据。本记录轮
未接设备或重启，不签发 ENUSTOR1、不开 mode 1/2，正式阶段不提升。
