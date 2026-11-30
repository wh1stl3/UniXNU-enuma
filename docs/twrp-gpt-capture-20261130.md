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
