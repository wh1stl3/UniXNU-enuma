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
