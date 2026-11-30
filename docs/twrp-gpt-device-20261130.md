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
