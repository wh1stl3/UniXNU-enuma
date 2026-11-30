# TWRP 启动镜像离线审查

状态：`self-checked`，仅主机取证；**写入方案 NO-GO**。未连接设备、
探测设备命令、修改镜像、创建 claim、刷写、重启或采集 GPT。以下
方案是待 `deep_reviewer` 复审的候选，不是执行授权。

## 镜像与依赖

直接读取 `D:/Download/ChromeDownload/boot_enuma.img`，大小
134,217,728 B，SHA-256
`69a4dd4379c1834fb51524cf2cf0587a3ba93aa1ca1771dd5903dfc2b82ff0e0`。
Android boot v3：header 1,580 B、页 4,096 B、kernel 54,839,312 B、
ramdisk 50,009,594 B、OS 15.0.0、编码的 patch level 2099-12，
cmdline `twrpfastboot=1`。patch level 是头部编码值，不是实际日期。
v3 没有独立 recovery 段或 bootconfig 字段；这不是在 boot 中另加
recovery 分区段，而是 **boot 的普通 ramdisk 自身是 TWRP recovery
环境**。其 gzip/newc 解出 3,697 条记录，包含 `/init` 指向
`/system/bin/init`、`/system/bin/recovery`、`init.recovery*.rc`、
`system/etc/recovery.fstab` 和 `system/etc/twrp.flags`。

ramdisk 从 54,845,440 B 开始，到 104,855,034 B 结束，后接
2,566 B 全零对齐；AVB footer 指明 original image size 与 vbmeta
offset 均为 104,857,600 B，vbmeta 大小 768 B，算法字段为 0。
vbmeta 后至 128 MiB 末尾的 footer 前有 29,359,296 B 全零；
有 footer/vbmeta 不代表设备会接受该镜像。boot 分区为 192 MiB，
若仅写 128 MiB 输入，footer 位于输入末尾而非分区末尾；尾部
64 MiB 是否被擦除、保留或处理，及 ABL 如何寻找验证数据均未知。
不能比较 128 MiB 输入哈希与 192 MiB 分区全盘哈希。

10-21 备份的 `boot_b.img` 经本次复算为 201,326,592 B，
SHA-256 `ac3bd652fe29440b2b9d78aa92195eb7890e9ccd65b7b468553ef16fd33b327f`；
其 v3 kernel 54,839,312 B、ramdisk 50,066,679 B、OS 13.0.0、
patch 2024-02、cmdline 空。两个 kernel 长度相等但 SHA-256 不同
（TWRP `2b6f267ab0c3e3b262871cb44d2b0a621c10efcddf4454e427b53cbc8292d07d`；
历史 `acc6391772af9966f8cc87389429991d20da7da108d4d50479de0f6a42bd898b`）。
历史 boot 的分区末尾不是 AVB footer。

10-21 `vendor_boot_b.img` 本次复算为 100,663,296 B，SHA-256
`6e733d43ea7dea407ac953971973b37f5c74450c0bca6b8c927aaccc6951172b`。
其 `VNDRBOOT` v3、页 4,096 B、header 2,112 B、vendor ramdisk
2,230 B、DTB 1,613,832 B；vendor ramdisk 解出
`first_stage_ramdisk/fstab.qcom`。footer 存在。当前设备上的
`vendor_boot_b` 内容未回读，不可假定等于该备份。

TWRP ramdisk 已内含 qseecomd、keymaster 4.1 service、recovery
fstab 和 `vendor/lib/modules/1.1/exfat.ko`；`init.recovery.qcom.rc`
仍启动 qseecomd、boot HAL、keymaster 和 gatekeeper，并引用
`/vendor/lib64`。**这些存在与引用不证明动态依赖闭合，也不证明
不需要 ABL 从现存 vendor_boot 获取 DTB。** 2026-11-18 的成功
临时启动可证明当时组合能启动，不证明本次 b 槽当前组合能启动；
11-22 b 槽曾进入 recovery，但当时 vendor_boot 内容未知。
结论：**未证明必须另写 vendor_boot，也未证明 boot 文件脱离
现有 vendor_boot 就能启动**；现有证据不足以授权第二笔写入。

## 历史差异与失败

- 11-18 本地 `.cache/ufs-userdata-twrp-write-20261118/STOPPED-gate1-dm-mapping.log`
  记载槽 a、同镜像 `fastboot boot` 的 Sending 和 Booting 均 OKAY，
  TWRP/root adb 启动；日志称使用同一 platform-tools 目录，但未
  记录客户端版本、vbmeta 内容或 AVB 标志。
- 11-22 `docs/touch-evidence-inventory-20261122.md` §6 记载
  Sending OKAY、Booting 的 USB read failed、exit 1，随后设备
  自行进入 recovery；cmdline 中 `_b`、`verifiedbootstate=orange`。
  不能说 fastboot 返回成功，也不能确定当时 b 槽内容或 vbmeta flags。
- 11-30 本轮记录 Sending OKAY、ABL 返回
  `Failed to load/authenticate boot image: Not Found`，exit 1；
  后续只读识别为 b 槽、unlocked=yes。当前主机
  `fastboot --version` 为 `37.0.1-15733141`，未证明历史版本相同。
  日志所列三个命令均未记录 `--disable-verity`；该选项在现有
  fastboot 帮助中用于 flash vbmeta，不证明历史 vbmeta 的状态。

候选解释均为未证实假设：当前 b 槽所需的 vendor_boot/DTB、
AVB 链或其他加载资源与历史不同；ABL 的 RAM boot 与分区 boot
处理不同；客户端/设备状态变化。报文不能区分缺资源与认证失败，
不能将 11-22 USB 断链等同这次 Not Found。**flash 并不保证绕过
启动时加载或 AVB 检查**：写入 OKAY 仅是写入操作结果，启动验证
可能另行发生；本机没有该 ABL 的行为证据。

## 恢复与只读回读

当前客户端帮助为 `fetch PARTITION OUT_FILE`，不是
`fetch PARTITION OFFSET SIZE`；`get_staged` 取回上一 stage 的数据，
不是通用分区回读；`oem` 具体读能力无证据。设备端 fetch 支持、
允许读取的分区及其字节完整性均未知。仅在主控取得只读查询授权、
重新确认唯一 enuma 与固定 serial、输出文件不存在之后，候选命令：

```powershell
fastboot -s <serial> getvar current-slot
fastboot -s <serial> getvar partition-size:boot_b
fastboot -s <serial> fetch boot_b "<new-private-dir>\boot_b.raw"
```

保留退出码与原始输出；只有完整大小 201,326,592 B、独立重复
读取逐字节一致及 SHA-256 一致，才可把该文件列为候选全分区备份
并供审查，仍不等于回刷可启动。若考虑修改 vendor_boot，必须先
另外以 `fetch vendor_boot_b "<new-private-dir>\vendor_boot_b.raw"`
取完整 100,663,296 B 并同样复核；不能拿历史备份代替现状。
禁止在未知设备能力下重复尝试其它 OEM 命令或猜测偏移接口。
如 fetch 不支持或不完整，**无法精确回滚当前分区**。

本机 `out/ufs-store-evidence-order-a/boot.img` 已核为 169,951,232 B、
SHA-256 `9d87eb92d6942b802c05dd103f7c2c477472de462e184470eb8c5acd9696eaa6`，
记录显示同哈希 b 候选曾报 flash 成功，但没有设备回读。若只动
`boot_b`，回刷这个文件是恢复 XNU 启动功能的最小候选，**不是
精确回滚，也未证明下次一定启动**；应保留现有 vendor_boot 不变，
不能证明它必需或不必需。若改 vendor_boot 而无当前完整备份，
历史副本也不能证明恢复到现状或与 XNU 兼容。任何回刷本身需要
另行当轮授权与审查。

## TWRP 自启动副作用

`system/etc/init/hw/init.rc` 在 early-init 到 fs 期间执行 init、
ueventd、伪文件系统挂载与 `/proc`、USB configfs 写；`/tmp` 是
tmpfs。`init.recovery.qcom.rc` 在 init 启动 qseecomd/boot HAL，
在服务属性满足时启动 keymaster/gatekeeper，fs 设定库路径，
boot 设 adb 配置；这些发生在或可能早于 root adb 可操作时。
这些 rc 的伪文件系统写不能当作持久分区写。

recovery fstab 的 `/metadata` 为 ext4 `check,formattable`，`/data`
为 f2fs、`check`、file/metadata encryption，`/cache` 指 rescue，
`/persist` 为 ext4 `wait,check`；并列 `/cust` 与 rw `/spunvm`。
`twrp.flags` 将 `/storage` 指向 `/data/media/0`，列出 metadata、
data、cache、persist 等。fstab/flags 是能力和配置，**并非所有
分区必然自动挂载或被写**。11-18 曾需要卸载 `/data` 和 `/sdcard`，
且 userdata 的 dm holder 保留，说明历史启动后确有挂载/映射；
不证明本次状态或挂载时是否有持久写。

recovery 二进制含默认密码自动解密、`/metadata/vold/checkpoint`、
`/cache/recovery`、`/tmp/recovery.log`、`/persist/TWRP`、
`/persist/time/`、`/data/media/0`、keystore 等字符串；这些是
路径/功能存在的证据，不单凭字符串断言已执行或发生在 adb 前。
文件系统检查、journal replay、加密元数据、settings 和日志落盘、
recovery/bootloader 控制信息以及供应商服务的副作用均不能排除，
包括 `/persist` 红线；启动前无法在不修改镜像的前提下用 adb
阻止这些行为。事后不触摸 UI、只读采集和检查 mount 只能限制
后续操作，不能撤销更早副作用；用户必须明确知悉该边界，不能
把启动本身宣传为零写。

## 最小候选流程（禁止直接执行）

1. 先闭合以上未知项，尤其是当前全分区可回读/可恢复性、ABL 验证、
   vendor_boot 依赖、TWRP 早期写入范围及 `/persist` 红线；提交
   最终动作清单给 deep 复审，再取得用户当轮授权。任一项未闭合
   即停止，不能把候选流程视为授权。
2. 唯一 enuma 身份、槽 b、分区容量和 unlocked 状态重新只读核对；
   校验 TWRP 文件全长与上述 SHA-256、恢复候选和备份的长度/哈希，
   确认备份安全存放、输出路径不存在、设备电量与连接稳定。
   备份必须覆盖所改整个分区；失败则停，不建写入 claim。
3. 如获放行，先原子 `CreateNew` 建全新单次 claim，随后仅一次
   `fastboot -s <serial> flash boot_b "D:\Download\ChromeDownload\boot_enuma.img"`。
   不写 vendor_boot，不加 verity/verification 选项；成功返回不
   等于内容或启动已验证。新 claim 不访问、删除或重放。
4. 若设备允许只读完整 fetch，读回全 192 MiB；比较前 134,217,728 B
   与输入逐字节相等并分别记全分区哈希与尾部 67,108,864 B 哈希；
   尾部无预定语义，不得以全盘哈希冒充输入哈希。回读不支持、
   长度不对或前缀不等即停，不能宣称回读通过。
5. 写失败、传输中断、半写、断电或状态不明时，视分区为不可信，
   不重试、不自动 reboot、set_active 或回刷；保留输出与 claim，
   在确认设备状态后交主控及用户另行决定恢复。刷写成功后重启
   亦须在审核和授权范围内；若未进入 recovery/root adb，停。
   唯一 enuma、recovery、root 身份和脚本门禁均满足才运行一次已
   审的 `maint-gpt-check --authorized-twrp`，不得追加写命令。

禁止格式化、wipe、安装、修改分区表、切槽、刷 vbmeta 或红线分区，
禁止为绕过验证加 `--force`、禁用 AVB 或自动重试。无 GPT 收据、
无设备端回读、无阶段提升；本文件不能替代审查或设备授权。
