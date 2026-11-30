# enuma TWRP 只读 GPT 采集：审验与设备记录

## 授权与审验

用户授权启动 TWRP 并进行一次只读 GPT 采集，不写介质、不安装、
分区编辑、格式化、刷写或重启到系统。主控提供 `deep_reviewer`
`ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对提交
`3a6236b45ac8dfd1714a5e7e3686eb30abc2149b` 的 **PASS WITH
CONDITIONS**：仅一次获授权的 TWRP 只读采集，`--authorized-twrp`
是前提，不包含启动或刷写授权。退出 0 表示摘要一致，2 表示结构
有效但摘要不同，1 表示采集或校验未完成；不补 `mediaIDHash` 或
owner，不签发 ENUSTOR1、`storeBound` 或 mode 准入。

主控提供 `verifier` `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：
9 项采集测试、28 项主机测试及 48 区域记录检查；本记录作者未
复跑其测试。脚本和收据语义见 `docs/twrp-gpt-capture-20261130.md`。

## 只读识别后在镜像门禁停止

`2026-11-30 20:42:33.8567817–20:42:33.9884071 +08:00` 的
fastboot 只读枚举仅列一台，定向 `product=enuma`、exit 0，确认
唯一目标在 fastboot；未枚举 adb、未向 nuwa 发命令。序列号不入库。

在仓内 `out/` 未找到以 TWRP、recovery 或历史 `boot_enuma.img`
命名的可识别镜像；未逐一验证其他名称的镜像内容。历史记录提到
仓外的 `D:/Download/ChromeDownload/boot_enuma.img`，本轮未由用户
提供，也未检查或使用该路径。按镜像门禁停止。

未执行 `fastboot boot`，没有 boot 输出、退出码或时间；未执行
采集脚本，故没有采集退出码、结构或几何结果，未创建采集目录，
未读取 GPT、写介质、刷写或重启。目标最后一次只读确认在 fastboot；
后续需要用户提供符合范围的 TWRP 镜像并按当轮授权确认后再执行。
正式阶段及存储准入不变。

## 另行授权后的单次临时启动

用户授权对唯一 enuma 执行一次 TWRP 临时启动和一次只读 GPT 采集；
不刷写、不安装、编辑分区、格式化或重启到系统。启动前只读识别
唯一 fastboot enuma，镜像大小与既有记录一致，新采集子目录不存在。
本机为采集准备受限父目录；WSL 使用的 ADB 转接至 Windows ADB。

`2026-11-30 21:00:01.4736695–21:00:04.8739059 +08:00`，
单次 `fastboot -s <enuma> boot boot_enuma.img` 的输出为：

```text
Sending 'boot.img' (131072 KB)                     OKAY [  3.254s]
Booting                                            FAILED (remote: 'Failed to load/authenticate boot image: Not Found')
fastboot: error: Command failed
```

退出码 1；未重试。失败原因为 bootloader 返回的加载或认证失败，
不能从该消息确定具体缺失项。未进行后续 ADB 枚举、TWRP 身份、
root、自动挂载或 boot ID 检查；设备当前状态未确认。

未运行 GPT 采集脚本，故无采集退出码、结构、几何或摘要比较；
未创建采集子目录或报告，未读取 GPT。未刷写、安装、编辑分区、
格式化或重启到系统。正式阶段及存储准入不变（`self-checked`）。

## 双槽写入请求：只读预检后停止

用户授权向 `boot_b` 写 TWRP、向 `vendor_boot_b` 写历史备份，
再重启进入 TWRP 并只读采集 GPT。`2026-11-30
21:06:04.8855972–21:06:05.2994737 +08:00` 的只读 fastboot
枚举只有一台设备，型号 `enuma`，活动槽 `b`、槽位数 2、
`unlocked=yes`；`boot_b` 容量 201,326,592 B，`vendor_boot_b`
容量 100,663,296 B，各查询 exit 0。

本机重新核对指定 TWRP 和历史备份的大小及 SHA-256 均与用户
指定值一致；已记录的 XNU 回刷候选文件也存在且校验一致。
采集父目录的受限权限保持有效，指定的新采集子目录不存在。

本次两个启动槽写入缺少适用于该操作的写前独立审查结论；
上文 deep 审查仅覆盖获授权的只读 GPT 采集，不能用于放行刷写。
因此在审查门禁停止：未创建 claim、未刷写任一分区、未重启、
未启动采集脚本。无 flash 输出或退出码、TWRP 识别或 GPT 结果；
不声明任一槽位当前内容已回读。正式阶段及存储准入不变
（`self-checked`）。

## 实机分区查询与 fetch（2026-11-30）

用户决定停止 EGO1 光学路线，转向参考 nuwa 的刷槽后 TWRP 只读
采集；本轮仅查询，不刷写、不切槽、不重启。`21:44:31 +08:00`
fastboot 枚举一台，定向查询 `product=enuma`，`devices`、
`getvar product` 和 `getvar all` 均 exit 0。

本次 bootloader 报告的分区列表中没有 `recovery`、`recovery_a`、
`recovery_b`；有 `rescue`，但没有证据表明它等同 recovery。
`boot_a/b` 各 201,326,592 B，`vendor_boot_a/b` 各 100,663,296 B，
`dtbo_a/b` 各 33,554,432 B，`vbmeta_a/b` 各 131,072 B。
这不是六个 LU 的 GPT raw 或 GPT CRC 校验。

本次报告 `current-slot=b`、`slot-count=2`、`unlocked=yes`、
`secure=yes`、`is-userspace=no`、`battery-voltage=4402`；
`slot-successful:a/b=no`、`slot-unbootable:a=yes`、
`slot-unbootable:b=no`、`slot-retry-count:a=7`、
`slot-retry-count:b=6`。槽 a 标记为不可启动，不能将其当作已
确认可启动；切槽对这些状态的效果也未验证。

新建 `out/fastboot-fetch-20261130-r1/`，ACL 限当前账户与 SYSTEM。
`21:45:42 +08:00` 一次 `fetch boot_b`、`21:46:05 +08:00`
一次 `fetch vendor_boot_b` 均 exit 1，客户端均报
`Unable to get max-fetch-size. Device does not support fetch command.`；
各产生 0 B 文件，未作备份使用，未重复读取。没有当前两分区的
全长回读，因此无法精确回滚；历史原厂备份和既有 XNU 候选均
不能证明当前分区逐字节内容。

11-18 日志记录 TWRP 自动将 `/data`、`/sdcard` 和 `/metadata`
以 rw 挂载，没有 `/persist` 写入证据。用户已确认 enuma Android
数据可弃并接受该类未证的启动副作用；`/persist` 红线不变。
本轮未创建写入 claim、刷写、切槽、重启或运行 GPT 采集；
原始输出中的 token、序列号和 GPT 摘要不入库（`self-checked`）。

## 单次 boot_b 刷写后主机等待异常（2026-11-30）

用户提供 `deep_reviewer` 对本次方案的 **PASS WITH CONDITIONS**，
未提供会话标识。用户接受覆盖此前唯一报告可启动的 b 槽、没有
设备侧精确备份、TWRP 仍可能被拒、回刷目标仅为维护 XNU，以及
recovery 在 adb 前可能自动挂载或写入的风险。授权仅写 `boot_b`，
禁止写其他分区、切槽或改变槽成功标志；一次启动，采集结束后
才可回刷并停在 fastboot。

`21:58:58.8962711–21:58:59.0067355 +08:00` 一次 fastboot
枚举、`21:58:59.0515075–21:58:59.0863856` 定向型号查询，
均 exit 0，唯一设备为 enuma。其后各一次查询均 exit 0：

| 查询 | 开始–结束（+08:00） | 结果 |
| --- | --- | --- |
| `current-slot` | 21:58:59.0944370–21:58:59.1281363 | `b` |
| `slot-unbootable:b` | 21:58:59.1305428–21:58:59.1649838 | `no` |
| `slot-retry-count:b` | 21:58:59.1655611–21:58:59.1998580 | `6` |

`21:59:32.3299394–21:59:37.3191376` 主机核验 TWRP 和维护 XNU
文件的大小及 SHA-256 与授权值一致，采集目录不存在且父目录
受限。`21:59:55.5923499–21:59:55.6039130` 指定 claim 以
`CreateNew` 创建，exit 0；该 claim 已消耗，禁止访问、删除或重放。

`22:00:17.3461049–22:00:22.9246937` 一次
`fastboot -s <enuma> flash boot_b <TWRP>`，exit 0：

```text
Sending 'boot_b' (196608 KB)                       OKAY [  4.861s]
Writing 'boot_b'                                   OKAY [  0.448s]
Finished. Total time: 5.476s
```

客户端报告发送 196,608 KB，而主机输入文件为 134,217,728 B；
实际传输内容及分区尾部未回读，不推断填充方式。
`22:01:16.6464754–22:01:16.7511357` 一次
`fastboot -s <enuma> reboot` 返回 `Rebooting OKAY`、exit 0。

`22:02:36.2383395–22:02:36.4604590` 主机等待并识别 adb 的
临时 PowerShell 命令异常，exit 1；局部 `$matches` 与自动变量
`$Matches` 同名，被正则操作替换为哈希表，追加数组时触发
`AddHashTableToNonHashTable`。该错误在主机单独复现；没有获得
可记录的 recovery、root、TWRP 版本、boot ID 或几何结果。

按异常即停，不重试、不发其他设备命令。GPT 脚本和回刷均未运行，
没有采集退出码或结果，也没有恢复写入结果；重启后设备模式、
最终槽状态和当前 boot 内容未回读。仅有 `boot_b` 一次写入被
主机报告成功，未写其他分区、未切槽（`self-checked`）。

## 继续只读采集及回刷维护 XNU（2026-11-30）

用户授权不再启动设备，先只读确认状态；若为 root TWRP，采集
结束后一次返回 bootloader、回刷维护 XNU，停在 fastboot。
本轮延续上节用户提供的 `deep_reviewer` **PASS WITH CONDITIONS**；
未访问或重放已消耗 claim。

`22:08:34.4875330–22:08:34.6098380 +08:00` 的 `adb devices -l`
exit 0，列一台 `recovery`；`22:08:34.6283687–22:08:34.6574761`
的 fastboot 枚举 exit 0，列表为空。`22:09:29.2464285–22:09:29.7294594`
逐项只读查询均 exit 0：唯一 enuma，`ro.build.version.release=15`、
TWRP `3.7.1_12-15.0`、TWRP 型号 enuma、硬件 qcom、shell UID 0；
cmdline 报告 `androidboot.slot_suffix=_b`。

`22:10:06.6052747–22:10:06.9144902` 几何前置检查 exit 0：
boot ID `806922a1-0cb6-4014-a6f1-8c8523ccf48b`，userdata 解析为
`/dev/block/sda34`、父盘 `/dev/block/sda`，父设备为
`1d84000.ufshc` 的 SCSI LUN 0，逻辑块 4096 B。

`22:11:07.9406383–22:11:13.3857761` 唯一一次
`python3 -B scripts/enuma_twrp_gpt.py maint-gpt-check --authorized-twrp`
exit 0，输出 `MAINT receipt MATCH (digest only)`。脚本核验主备
GPT 结构、CRC、互指、数组一致及 userdata 与 sysfs 对齐，
前后 boot ID 和几何一致。四段为主头 LBA 1（4096 B）、备头
LBA 61880319（4096 B）、主表 LBA 2（8192 B）、备表 LBA
61880315（8192 B）；总容量 253,461,790,720 B，userdata 的
半开 LBA 区间为 `[2686976, 61880315)`。

报告和四段 raw 留在 ignored `.cache/twrp-gpt/maint-gpt-check/`，
ACL 限当前账户与 SYSTEM；报告中保留两份摘要值和设备标识，均不
入库。匹配只关闭本次 GPT 内容对照子门禁，不证明两次启动是
同一原子捕获、设备身份绑定、ENUSTOR1 签发、`storeBound` 或 mode。

`22:11:31.6868191–22:11:32.1640996` 一次
`adb -s <enuma-recovery> reboot bootloader` exit 0，无输出。
`22:12:16.0182612–22:12:16.1293131` fastboot 枚举 exit 0，
列两台；随后逐台只读查询型号，唯一 enuma，查询均 exit 0。
回刷前 `current-slot=b`、`slot-unbootable:b=no`、
`slot-retry-count:b=6`，查询 exit 0；维护 XNU 镜像大小和 SHA-256
重新匹配授权值。

`22:12:56.1909275–22:13:00.8002642` 一次
`fastboot -s <enuma> flash boot_b <maintenance-XNU>`，exit 0：

```text
Sending 'boot_b' (165968 KB)                       OKAY [  4.033s]
Writing 'boot_b'                                   OKAY [  0.375s]
Finished. Total time: 4.500s
```

未回读 `boot_b`，不能声称设备侧逐字节一致或启动成功。
`22:13:34.4889069–22:13:35.0102324` 只读复查均 exit 0：
fastboot 列两台、唯一 enuma；活动槽 b、槽数 2；a 的
`successful=no`、`unbootable=yes`、retry 7，b 的
`successful=no`、`unbootable=no`、retry 7。b 的 retry 从回刷前 6
变为 7，原因未定；未发送 `set_active` 或修改槽成功标志的命令。
回刷后停在 fastboot，未重启、未刷其他分区、未重试；正式阶段
及存储准入不变（`self-checked`）。

## 主机独立重算（2026-11-30）

`self-checked`，不调用采集脚本、不接设备。对受限目录
`.cache/twrp-gpt/maint-gpt-check/` 中的 `report.json` 与原始块重新
读取；报告两份摘要分别是 TWRP 重算值和预期 MAINT 值，均与另行
提供的 MAINT 值一致。各 raw 长度和 SHA-256 均与报告相应段一致：

| 文件 | LBA | 长度 |
| --- | ---: | ---: |
| `primary-header.bin` | 1 | 4,096 B |
| `primary-entries.bin` | 2 | 8,192 B |
| `backup-header.bin` | 61,880,319 | 4,096 B |
| `backup-entries.bin` | 61,880,315 | 8,192 B |

原始 GPT 含设备唯一磁盘和分区 GUID，报告还含设备标识；raw、
报告、GUID 和各项完整摘要仅保留受限本地，不入 Git。四段的文件
摘要在本轮均重算并与报告匹配，Git 仅记录匹配结论和长度。

调用 `scripts/store_placement_v1/gpt.py` 的 `snapshot()`，四段
通过主备 header CRC 与互指、表区和可用区边界、非零磁盘 GUID、
两份 entries 逐字节一致及 CRC、分区范围与不重叠、GUID 唯一和
唯一 `userdata` 校验。按该实现规范重新计算的 GPT 摘要与本次
MAINT 收据相等。这是 TWRP 所采 LUN 0 的结构与内容对照，不是
对当前运行中设备的再次读取。

块大小 4,096 B；整盘 61,880,320 块、253,461,790,720 B；
非空分区 34 个。`userdata` 半开 LBA 区间
`[2686976, 61880315)`，半开字节区间
`[11005853696, 253461770240)`，长度 242,455,916,544 B，
与用户给出的先前 `fastboot getvar all` 值 `0x38737FB000`
一致。磁盘 GUID 可由下述本地命令输出，不写入 Git。

**ENUGPTR1 未组包，`verify()` 未运行。** 现有 `gpt_bundle.py`
要求同包介质标识和全部七项收据、以及包外介质标识、SHNGROOT
原始块、OS/SystemOS policy、packed seed、anchor 和签名验证器。
采集报告只有 GPT 收据；此前记录虽然列有本地 root/policy/seed
对照，完整 MEDIA 摘要未随该次字段提供，亦未证明与这次 TWRP
采集同轮绑定。不能用其他启动的摘要、合成值或假 run tag 补齐。
因此也未从 ENUGPTR1 包中读取几何；上面的数字直接来自 raw。

边界：未证明 TWRP 采集与 MAINT 同一次启动；未绑定 TWRP 同轮
`mediaIDHash`；未建立 owner 授权；未证明 store 区间可写。GPT
自洽和摘要相等均不授予写权限，不签发 ENUSTOR1、不置
`storeBound`、不开 mode 1/2，不提升阶段。

复跑（收据完整值由核验人从受限报告或当轮授权输入提供，不写
入 Git；输出含磁盘 GUID，须留在受限环境）：

```sh
python3 -B scripts/check-enuma-twrp-gpt-offline.py \
  .cache/twrp-gpt/maint-gpt-check --receipt "$MAINT_GPT_SHA256"
```

本轮同样以错误收据运行新检查器，确认拒绝；既有 TWRP 模拟测试
8 项（不含历史 raw 用例）通过。完整 9 项运行在
`scripts/tests/test_enuma_twrp_gpt.py:67` 失败：历史目录存在但
`gpt-primary-lba0-1.bin` 不存在；未补造历史输入或声称整套通过。

### 历史 fixture 缺失处理

历史测试始终指向 `.cache/android-ufs-identity-gpt-20261114-201917/`；
本地目录仅余 `record.md` 和 `gpt-inspect.ps1`，四个 raw 均缺失。
11 月 23 日的清理清单将该目录标为保留，现有记录未说明 raw 的
移除时间或执行者；上轮提交未修改该测试或历史路径。
历史 raw 含磁盘和分区 GUID，不纳入 Git，也不能用新一轮 GPT 或
合成内容冒充旧快照。

TWRP 与 store 两套历史 raw 测试现在逐一检查四个文件；任何一个
缺失时明确 skip 并列出缺项，四个存在时仍执行原有验证，损坏
不会作为缺失跳过。另有合成测试覆盖目录不存在、空目录、部分及
全部文件存在的检查。跳过只表示历史正例未运行，不改变 GPT
验证规则或设备证据。

`self-checked`（WSL Python 3.11）：`test_enuma_twrp_gpt.py -q`
10 项、1 skip；`test_enuma_store_v1.py -q` 28 项、1 skip；
`test_enuma_ufs_media_identity.py -q` 3 项、无 skip，三项命令均
exit 0。两个 skip 均为历史 raw 正例；未接设备。
