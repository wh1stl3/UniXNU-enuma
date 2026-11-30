# TWRP 只读 GPT 采集与 MAINT 摘要对照

主机脚本：`scripts/enuma_twrp_gpt.py`。不构建或修改 UEFI；不启动 TWRP、不重启、不提权、不挂载，不执行介质写入。TWRP 启动须另获用户当轮授权；仅在获授权的 enuma 已进入 TWRP、root adbd 已可用时执行。采集期间不执行分区编辑、安装、格式化或其他可能修改 GPT 的操作。

## 在授权轮执行

从 `UniXNU-enuma` 根目录，使用可访问已授权设备的 adb：

```sh
python3 -B scripts/enuma_twrp_gpt.py maint-gpt-check --authorized-twrp
```

命令使用本次基准收据的完整值 `a696d2c2cd4cd43e06166a3eae000f10c79abc15d54e446e85c05d958e3c642c`；不同收据须明确传 `--receipt <完整小写SHA-256>`。名称必须新建，不能覆盖前一次目录。只有 `adb devices -l` 用于枚举；脚本逐台用 `adb -s SERIAL shell -T 'getprop ro.product.device'` 识别型号，对未知或不可识别设备停下。唯一 `enuma` 后固定 `-s SERIAL`；对其他型号仅查这一项属性。

前置读命令见脚本 `PROBE`：检查 `id -u`、`ro.twrp.version`、`ro.product.device`、`ro.boot.hardware` 和 boot ID；解 `/dev/block/by-name/userdata` 与 `/sys/class/block/<子分区>`；校验整盘与分区的实际节点号和 sysfs `dev` 一致，并由 sysfs 父路径检查 `1d84000.ufshc` 和 Linux SCSI LUN 0。整盘名不硬编码为 `sda`，不使用 DM 别名。`queue/logical_block_size` 必须为 4096，sysfs `size`/`start` 为 512 B 单位，严格换算为 4 KiB LBA；`last = disk_size_512 / 8 - 1`。只读块节点，无需卸载或改 DM。缺属性、路径不符或工具不可用立即停止，不降级猜测。

四条实际 `exec-out` 的等价模板如下；变量由脚本核验后生成。两张表的起点和读块数取自两份已验证的头，**不固定备表为 `last-2`**。历史盘的两张表有效读取均为 2 块，备表却从 `last-4` 开始，因为表为至少 16 KiB 预留区的开头。

```sh
adb -s "$SERIAL" exec-out "dd if=$DISK bs=4096 skip=1 count=1 2>/dev/null && printf '\nENUMA_GPT_OK\n'"
adb -s "$SERIAL" exec-out "dd if=$DISK bs=4096 skip=$LAST count=1 2>/dev/null && printf '\nENUMA_GPT_OK\n'"
adb -s "$SERIAL" exec-out "dd if=$DISK bs=4096 skip=$PRIMARY_TABLE count=$PRIMARY_BLOCKS 2>/dev/null && printf '\nENUMA_GPT_OK\n'"
adb -s "$SERIAL" exec-out "dd if=$DISK bs=4096 skip=$BACKUP_TABLE count=$BACKUP_BLOCKS 2>/dev/null && printf '\nENUMA_GPT_OK\n'"
```

请运行脚本而不是单独运行模板：它要求 adb 返回成功、`dd` 成功标记且二进制长度精确，仅保存不含标记的 raw；任何失败即停，不重试。`report.json` 记录实际 argv、几何、每段长度和 SHA-256，及结果或首个错误。目录 `.cache/twrp-gpt/<名称>/` 是 ignored 本地证据，含真实命令与设备标识符，不提交、不公开。

## 验证与边界

复用 `store_placement_v1/gpt.py`（来源及许可见文件头）：与 ENUGPTR1 相同的 `gpt.snapshot()` 校验主备 CRC、互指、几何、数组内容及边界、唯一 `userdata` 并重算有效字节摘要。另要求 GPT `userdata` 半开区间与内核 sysfs 一致，采后重跑前置检查并对比 boot ID、拓扑和几何。两次前置检查不是 GPT 原子快照，也不证明期间无其他写者。

退出码 `0` 表示这次 TWRP 取得的 raw 内容与指定 MAINT GPT 摘要相等，关闭 **GPT 内容比对**子门禁；`2` 表示字节有效而摘要不同，保留两值和采集证据，不以本次值覆盖 MAINT 记录；`1` 表示采集或校验未完成。摘要匹配不证明两次启动为同一捕获、也不替代 `mediaIDHash` 或同一采集的签发门禁。脚本不生成 ENUGPTR1 维护包、签名或 `storeBound`，不开放 mode 1/2。差异首先核对原画面转录、块设备/几何和两次运行间 GPT 变动。

## 主机复跑

`python3 -B scripts/tests/test_enuma_twrp_gpt.py -v`、`python3 -B scripts/tests/test_enuma_store_v1.py -q`。`self-checked`：9 项新测试和 28 项现有测试通过；历史 11-14 raw 在模拟 adb 读取中重算得到 `54eeb802…`，不是 `a696d2c2…`。另测多台/未识别、非 root 或 TWRP、DM/错误 LU、错误块大小/节点号、短读、坏备头/备表、GPT 与 sysfs 不符及采集期间 boot ID 变化。未运行真实 adb；TWRP 属性、命令实现与实际拓扑仍待独立审查和授权后的观察。

## 审验与设备记录

主控提供 `deep_reviewer` `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对
提交 `3a6236b45ac8dfd1714a5e7e3686eb30abc2149b` 的 **PASS WITH
CONDITIONS**，限一次获授权的 TWRP 只读采集；`--authorized-twrp`
不授权启动或刷写。`verifier` `ses_ddd50b792ffe9IW9o89nAOTokv`
**PASS**：9 项采集测试、28 项主机测试及 48 区域记录检查。结果
由主控提供，本记录作者未复跑；本轮识别与停止见
`docs/twrp-gpt-device-20261130.md`。

## 刷槽候选清单（历史方案，仅供审查）

用户停止 EGO1，要求参考 nuwa 的刷槽方案。实机 `getvar all` 未列
`recovery` 分区；本板候选是刷 `boot` 中的 TWRP ramdisk，而非
照搬 nuwa 的 `flash recovery_a`。当前 a 槽 `unbootable=yes`、
两个 b 分区 fetch 均失败，无法精确回滚；当时两个候选均未放行。
用户随后提供候选 B 的 `deep_reviewer` 审查结论并当轮授权，实际
操作见 `docs/twrp-gpt-device-20261130.md`；该次授权不可重放。
后续设备写入仍须适用审查及当轮授权，候选 A 未获放行。

写前须重新枚举并唯一识别 enuma、确认目标与活动槽、解锁及容量；
重新校验以下文件的大小和 SHA-256。临时镜像 134,217,728 B、
SHA-256 `69a4dd4379c1834fb51524cf2cf0587a3ba93aa1ca1771dd5903dfc2b82ff0e0`；
原厂 `boot_a` 快照 201,326,592 B、
SHA-256 `759eaf09f35771bbdffa8b727dd17dce8a5eb2c608836a4c9d761c199a9a0ecb`；
XNU 候选 169,951,232 B、
SHA-256 `9d87eb92d6942b802c05dd103f7c2c477472de462e184470eb8c5acd9696eaa6`。
`boot_a/b` 各 201,326,592 B；不修改 `vendor_boot_a/b`，其各为
100,663,296 B。镜像匹配只证明主机文件，不证明设备槽当前内容。

以下 `$S` 是重新确认的唯一 enuma 序列号，`$TWRP` 是
`D:\Download\ChromeDownload\boot_enuma.img`。执行前须用 `CreateNew`
原子创建本方案独占的新 claim；claim 已存在即停止，不删除或重放。
各行只有前一步明确成功且设备身份仍匹配后才能进入下一行。

```powershell
$TWRP = "D:\Download\ChromeDownload\boot_enuma.img"
$STOCK_A = "C:\Users\Administrator\Documents\PortingBackup-20261106\legacy-enuma-backups\android-root\20261021T124813939334Z\boot_a.img"
$XNU = "D:\Code\PortingiOS\enuma\UniXNU-enuma\out\ufs-store-evidence-order-b\boot.img"
fastboot -s $S devices
fastboot -s $S getvar product
fastboot -s $S getvar all
Get-Item -LiteralPath $TWRP, $STOCK_A, $XNU | Select-Object FullName, Length
Get-FileHash -LiteralPath $TWRP, $STOCK_A, $XNU -Algorithm SHA256
```

如枚举多台，须逐台定向查询型号并确认只有一台 enuma。`$STOCK_A`
和 `$XNU` 的路径见下方恢复清单；槽 a 的不可启动状态在审查中
解决前，不得把后续命令当作可执行方案。

### A：候选槽 a

```powershell
$C = [System.IO.File]::Open("D:\Code\PortingiOS\enuma\UniXNU-enuma\.cache\twrp-gpt-slot-a-20261130.claimed", [System.IO.FileMode]::CreateNew, [System.IO.FileAccess]::Write, [System.IO.FileShare]::None); $C.Dispose()
fastboot -s $S flash boot_a $TWRP
fastboot -s $S set_active a
fastboot -s $S reboot
```

当前 a 槽 `unbootable=yes`；`set_active a` 对该状态及重试计数的
实际影响未证，不能仅凭该命令假定 a 可启动。方案覆盖 a 的现有
boot，保留 vendor_boot_a，不证明其当前内容仍为原厂。经另行授权，
若仍在 recovery，先执行以下 adb 命令；确认 fastboot 目标及 b 槽
可启动后，再执行其余命令。若已在 fastboot，跳过 adb 命令：

```powershell
adb -s $R reboot bootloader
fastboot -s $S set_active b
fastboot -s $S reboot
```

`$R` 为重新识别的 recovery 模式 enuma 序列号；切换模式后重新
枚举并确认 fastboot 目标，再使用 `$S`。

如另授权恢复 a 的历史原厂镜像，可在上述 `set_active b` 后、
重启前执行一次 `fastboot -s $S flash boot_a $STOCK_A`；`$STOCK_A`
是 `C:\Users\Administrator\Documents\PortingBackup-20261106\legacy-enuma-backups\android-root\20261021T124813939334Z\boot_a.img`。
历史原厂镜像不是已验证的当前 a 槽备份，也不恢复原槽元数据。

### B：候选槽 b

```powershell
$C = [System.IO.File]::Open("D:\Code\PortingiOS\enuma\UniXNU-enuma\.cache\twrp-gpt-slot-b-20261130.claimed", [System.IO.FileMode]::CreateNew, [System.IO.FileAccess]::Write, [System.IO.FileShare]::None); $C.Dispose()
fastboot -s $S flash boot_b $TWRP
fastboot -s $S reboot
```

方案不主动切槽，覆盖当前 b 的 boot，保留 vendor_boot_b。经另行
授权，若仍在 recovery，先执行以下 adb 命令；确认 fastboot 目标后
再执行其余命令。若已在 fastboot，跳过 adb 命令：

```powershell
adb -s $R reboot bootloader
fastboot -s $S flash boot_b $XNU
fastboot -s $S reboot
```

`$XNU` 是 `D:\Code\PortingiOS\enuma\UniXNU-enuma\out\ufs-store-evidence-order-b\boot.img`。
它是上次报告刷入的候选、不是全分区回读，不保证精确恢复或成功启动。

任一写入、切槽或重启失败、中断或断电时停止，不自动重试、
回刷、切槽或重启；保留输出和 claim，重新识别设备并另行决定。
成功重启后须重新识别唯一 enuma，确认 adb `recovery`、root UID、
TWRP 版本、型号、boot ID，再执行一次本文的 GPT 脚本；该脚本
只采集 userdata 所在 LUN 的四段，不是 nuwa 六个 LU 的 24 次读取。
11-18 槽 a 的成功记录是 `fastboot boot`，不是刷槽启动；现在
a 槽状态、vendor_boot、AVB 及启动行为未证，不能声称该配置已复现。
