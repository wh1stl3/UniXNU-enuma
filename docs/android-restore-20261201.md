# enuma 刷回原厂 Android（2026-12-01）

状态：`self-checked`，依据主控转述的用户命令输出和用户确认；记录者未连接设备、未独立核读命令输出或回读分区。

## 目的、包与依据

用户自行将 enuma 临时刷回原厂 MIUI/HyperOS `OS1.0.3.0.TKZCNXM`（Android 13），供日常使用。解压目录为 `D:\AndroidPhoneStuff\enuma-fastboot-extracted-20261201\enuma_images_OS1.0.3.0.TKZCNXM_13.0\`。

历史记录的原始包核对值：5,411,798,301 B；MD5 `fc06cc99cc67649c61917638667ae67c`；SHA-256 `ba51e350c218b1440a9c6da0ea2d1c411e4ab6c24634fd218fafc4f583d3e999`。本次未重新计算，也未核对解压目录与原包的对应关系。

主控提供的依据是用户对本次刷回明确授权写入厂商固件分区，并称其为 `docs/context-brief.md` 的 2026-12-01 当轮例外；本次读取的该文件仍列有 `xbl*`、`abl*`、`tz`、`hyp`、`modem` 等红线，未见该例外条目。本记录不改变长期规则，也不授权后续设备操作。写前最终 diff 审查或 deep_reviewer 结论未提供，不能记为已审。

## 命令与结果

据用户提供的输出，用户手工逐条运行 fastboot 命令，未运行 `flash_all.bat`，命令序列与其一致；所列操作均返回 `OKAY`：

1. `erase boot_ab`，`boot_a`、`boot_b` 均报告 erase success。
2. 顺序写入 `crclist`、`sparsecrclist`、`xbl_ab`（`xbl_a/b`）、`xbl_config_ab`、`abl_ab`、`tz_ab`、`hyp_ab`、`devcfg_ab`、`storsec`、`bluetooth_ab`、`cmnlib_ab`、`cmnlib64_ab`、`modem_ab`（NON-HLOS，264732 KB）、`dsp_ab`、`keymaster_ab`、`featenabler_ab`、`aop_ab`、`qupfw_ab`、`uefisecapp_ab`、`multiimgoem_ab`。
3. 刷写 `super`，sparse 11/11 段均 `OKAY`，总计 398.294 s。
4. 写入 `misc`、`vbmeta_ab`、`dtbo_ab`、`vbmeta_system_ab`；擦除 `metadata`（提示 `Did you mean to fastboot format this ext4 partition?`）；写入 `userdata`（sparse，6508 KB）、`rescue`、`cust`（358960 KB）；擦除并刷写 `imagefv_ab`；再写入 `spunvm`、`vendor_boot_ab`、`logfs`、`boot_ab`（131072 KB）。
5. `set_active a` 与 `reboot` 均 `OKAY`。用户确认重启后进入 Android，且 adb 可用。

## 影响与证据边界

`boot`、`vendor_boot`、`super`、`userdata`、`dtbo`、`vbmeta` 和上述厂商固件分区已按原厂包刷写，`metadata` 已擦除；不能再将旧 UniXNU 启动和 Data 状态当作设备当前状态。enuma Data store overlay 与 ARKV/PC 观察数据应视为已丢失、不可依赖；此前 seed、policy、GPT 结论仍作为文档中的历史记录，不能作为刷回后的设备状态。旧 Data/store 是否有残余字节、完整物理覆盖范围和当前 GPT 内容均未回读；sparse 刷写 `OKAY` 本身不证明整个分区每个字节被覆盖，也不证明旧数据被安全擦除。

本次没有独立设备操作、照片核读、包哈希重算或设备侧回读；Android 可用性是用户确认，不提升 UniXNU 阶段。
