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

### 两帧转录与主机原始字节交叉验证

**`self-checked`，主机侧，记录当次读数，不进入签发。** 用户报告两帧的 `MAINT
status=complete` 与采集终态；这只记录采集报告，不是签发条件通过。
未独立复读两帧，也未将主机重算值填入转录。只读重算使用活动
UniXNU `693f5d9c` 和以下已存在输入：

| 字段 | 主机复核 | 与本次转录 |
| --- | --- | --- |
| LUN / 容量 / 块大小 | 11-14 Android 历史原始 GPT 所在 LUN 0 与记录几何为 61,880,320 × 4,096 B；末 LBA 61,880,319 | 一致；不是新设备回读 |
| `gpt` | `.cache/android-ufs-identity-gpt-20261114-201917/gpt-*.bin` 生成的 `54eeb802…` 是过期参考；`gpt.snapshot()` 与按探针四段格式独立重算结果一致 | **当次设备 GPT 记录以收据 `a696d2c2…` 为准**；历史参考不同不判收据失败 |
| `shnroot` | `out/userdata-prepare-20261112-b/run-1/userdata/userdata-root.img` 从偏移 0 读完整 4096 B；`placement.root_layout()` 校验，整块 SHA-256 | 完全一致 |
| `os-policy` / `sysos-policy` | 从固定面板候选实际嵌入的 FAT `kernel.macho` 按 `_verified_root_policies` 指针与长度取 envelope；按 SHNGROOT 窗口大小唯一匹配并与 `out/owner-sign-20261113/` 的原签名文件比对，分别取完整 envelope 的 SHA-384 | 两项完全一致 |
| `seed-packed` / `seed-logical` | `mtype` 提取的候选及 r13 的 `Payloads/scratch-data.img` 与 `data.systemgroup-r3.dbr` 字节相同；`packed_ramdisk.regions/logical_hash` 计算 2,211,984 B 的 packed SHA-256 和 2,146,996,224 B 的展开 SHA-256，后者也与 `data.raw.r3` 文件重算一致 | 两项长度及摘要完全一致 |
| `data-uuid` | 对同一 DBR 的 NXSB 及 18 个 APSB 核对 Fletcher64；所有 APSB 仅见一个名为 `Data` 的卷，UUID 与 [r3 记录](seed-systemgroup-r3-20261127.md#seed-identity)及[既有 Data UUID 设置](enuma-r69c-typed-data-20261125.md)一致，不是 NXSB 的容器 UUID | 现场 `na` 正常；离线读到卷 UUID，但 APSB role 为 `0x0000`，不满足 `offline_seed.data_uuid()` 要求的唯一 Data role（`0x0040`） |

`record_maintenance_gpt()` 记录收据里格式有效的摘要；历史比较标志只用于
诊断，不替换当次值，也不证明当次原表已回读或重新验证。`MEDIA` 完整摘要
未随本次字段提供，未做同次介质摘要绑定检查。逐段 GPT 面板任务已停止。

剩余推进阻塞：① 当前 seed 的 APFS role `0x0000` 不满足 `0x0040`；
② 正常启动缺本次备 GPT、media ID 和实际容量证据，另案 deep，不用维护
收据代替。签发仍须原有同次 GPT 与其他签发输入硬校验。**不签发 ENUSTOR1、
不置 `storeBound`、不开 mode 1/2**。未构建新诊断镜像、未操作设备；完整
收据摘要与影像均不入 Git。
