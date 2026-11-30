# ENUSTOR1：终止式维护候选与正常启动证据分离

`self-checked`，基于冻结 r64 ShengUfs 和 r13 包。只在候选构建启用；默认构建、固件、`storeBound`、mode 1/2、root 发布和普通 root I/O 不改。构建时未接设备、刷写、重启或签发实机政策。

## A. 终止式维护

`enuma-media-id=1` 仍经原参数门禁、`startRoot()` 单次 claim 和 `hostBringUp()`；原 READ DESCRIPTOR 成功后，从同一个 host、同一调用取得 LUN 0 RC10、主 GPT header/entries、完整 SHNGROOT 块、容量末址上的备 GPT header 及备 entries。RC10 饱和、非 4K、不符实际容量的范围、备表校验/一致性失败均停止；没有提交重试、写、SYNC、reset 或 root/Data 发布。维护代码调用原 `findRootLayout()`（读范围以 RC10 约束）及临时、未 attach 的 `NativeUfsBlock::configure()`；在原 `vr_open()` 接受后，按 OS/SystemOS 角色对接受的 envelope 取 SHA-384，释放临时对象。

`StoreEvidence.inc` 从 `/chosen/memory-map/PackedRAMDisk` 量测实际加载的 DBR 字节、逻辑长度及展开后的 seed SHA-256，拒绝第二个 `RAMDisk` 属性，不运行 RamBlock 挂载/attachStore 或内核 APFS 解析。本候选只支持 packed、逻辑大小不超过 2 GiB（V1 kind 1）。`ENUSTOR1_MAINT` 九行固定记录只输出几何和摘要，最后一行是 acquisition-complete，不是校验或授权；失败以 `denied` 标记（身份或进入失败沿用 `ENUMA_MEDIA_ID TERMINAL denied`）。同一 `startRoot()` 栈采集，host 不可用或 poison 时不输出成功；没有跨调用缓存。未改变既有终止探针返回 false 后的 root-wait 行为。

`MEDIA complete` 只说明描述符查询成功，不代表维护完成；必须取得同一次的完整九行 `ENUSTOR1_MAINT`，以 `terminal acquisition-complete` 结束。当前探针要求备 GPT entry array 到备 header 至少保留 4 个 4 KiB 块；不支持占用空间更小的紧凑布局，即使该表在其它实现中可接受。

维护签发统一走 `sign_maintenance()`：`maintenance_body()` 要求同次完整记录，按原 `gpt.snapshot()` 校验两套原始 GPT、比较规范摘要，并校验完整 SHNGROOT、双策略签名与窗口角色/镜像绑定；解析的 `media` 必须与待签正文的 `mediaIDHash` 逐字节相等，不匹配时不调用签名器。目标端不导出 GPT/SHNGROOT 原始数据；签发方必须另有可逐字节匹配的本地原始块副本，否则不能完成离线复核。`offline_seed.inspect_data_uuid()` 按相同 packed 内容展开后，在 macOS 只读、无挂载 attach，按确切 physical store 找唯一 APFS Data 角色卷 UUID；不使用 container UUID 或启动参数。DBR 字节和逻辑摘要均已绑定才执行 APFS 检查。主机 fixture 覆盖 plist 选择，未在 macOS 实跑新 adapter，未签发实机政策。转录不是已认证载体，不能把多次日志拼作同次记录。

复用：本仓 `67a5b57` 的 `RootMediaIdentity`/终止入口、`04dc22a` 的 r13 重包和冻结 r64 的 RootLayout/VerifiedRoot 调用；`UniXNU@693f5d9c` 的 `SparseDisk.h`、`packed_ramdisk.py`、`seed-data-grow.py` 中 raw attach/PhysicalStores 匹配（BSD-2-Clause-Patent）。V1 媒体编码和旧格式拒绝见 [V1 记录](store-owner-binding-v1-host-20261129.md)。

离线登记与签发分开：`record_maintenance_gpt()` 保留当次收据的 GPT 摘要；历史副本可选、仅作对照，不一致不判收据失败，也不提供签发证据。同次签发输入的原始 GPT 校验保持不变。该轮取值与阻塞见[设备记录](ufs-store-evidence-device-20261130.md#两帧转录与主机原始字节交叉验证)。

### 仅限 enuma r3 的无角色 seed

`offline_seed.py` 从 [r3 封存记录](seed-systemgroup-r3-20261127.md#seed-identity)钉住 packed SHA-256、展开 SHA-256、逻辑长度 2,146,996,224 B 和非零 Data 卷 UUID，不从待验镜像或签发声明取期望值。仅 packed 命中时才检查 r3 的独立逻辑长度与摘要门禁；不匹配即拒绝。其余 seed 仍必须唯一具备显式 Data role。`inspect_seed_volume()` 只读无挂载 attach，以本次实际 physical store 找唯一容器，再遍历该容器全部卷比对 UUID；r3 目标必须唯一、`Roles` 键必须是空 list，任何显式 Data-role 卷都会使 r3 例外拒绝。不以卷名或容器 UUID 识别。返回审计路径 `explicit-data-role` 或 `pinned-r3-roleless-uuid`；`inspect_data_uuid()` 仍只返回 UUID 字节。

真实适配器 `self-checked`：macOS 15.8.3 / Python 3.9.6，未改动 DBR 副本设只读，使用同一份适配器和 `UniXNU@693f5d9c` packer。`hdiutil attach -readonly -nomount -nobrowse` 后实际 physical store `disk6`，`diskutil apfs list -plist` 选出卷 `62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`、`Roles=[]`、路径 `pinned-r3-roleless-uuid`；`hdiutil detach /dev/disk6` 成功。DBR 前后 SHA-256 均等于 r3 packed pin；展开 raw 在 attach 前、detach 后的 SHA-256 均等于 r3 logical pin。未用合成 plist 代替 VM；VM 未跑普通 Data-role 正例。

复跑：设备仓执行 `python3 -B scripts/tests/test_enuma_store_v1.py -q`（26 项）；在 macOS 用 `offline_seed.inspect_seed_volume(r3_bytes, packed_ramdisk)` 对只读 DBR 副本走完整入口，打印 store、UUID、roles、selection；在真实 attach 前和 detach 后从同一临时 raw 计算 SHA-256，并比较源 DBR 前后 SHA-256。deep 复审 pin 来源、同一 physical store、全部卷 UUID 去重、空角色语义及显式 Data-role 冲突；verifier 独立复跑。只关闭 r3 的离线 role 阻塞，不改签发生效条件或正常启动证据缺口。

## B. 正常启动与开放阻塞

目标候选只在原三次 root layout 读取完成处旁路采样主 GPT 与 SHNGROOT，在 root validation 阶段从已经过 `vr_open` 的窗口取策略摘要。正常分支的 capture 没有 RC10 数据，且不读备表或介质 ID；正常 RamBlock 唯一选卷也尚未发生。一次性局部采样随 root 准备结束销毁，未增加 write 窗或供下一代 host 重用的状态。`ENUSTOR1_NORMAL incomplete` 标记拒绝；不是目标端签名声明比较已接入。目标端仍缺可信 ENUSTOR1 envelope/pin 输入与同次所选 seed 证据，不造未审的 handoff ABI。

主机 `compare_normal()` 复用签名、完整 pin 和 V1 逐字节比对，仅接受本次启动内存快照或返回 `MISSING`/`STALE`/`MISMATCH`；即使全匹配也只返回 `MATCH_NO_GRANT`。维护收据不能补齐正常启动证据。另案 deep 需确定正常启动的备 GPT、媒体 ID、实际容量来源（固件交接或独立 host）、排他和 reset/poison/布局变化失效机制；不把查询搬到固件就宣称隔离。

## 固定 MAINT 面板候选

旧镜像 `77b2bd9a…3930d58` 的 [panic 单帧](ufs-store-evidence-device-20261130.md) 未见九行，不证明它们没有输出。`--fixed-panel` 保留原采集和日志，只增加固定行与停留窗口。早期 48 行面板在维护模式借用第 33–42 行：状态、几何、六项完整摘要、Data UUID 状态、终态。MEDIA 仍在第 43 行，提供同次介质摘要；两项 SHA-384 最长 115 列，不切分、不轮换。前 22 行、关闭维护模式时的旧页、live banner、字体和 48×119／12×28 光栅不变。状态分别为 `complete/denied/timeout/poison/na`；从未发布或发布尚未完成显示 `na` 与 `acquisition incomplete; missing fields; no grant`，不读取未发布字段。`MEDIA complete` 与 `MAINT status=complete` 仍独立。

Data UUID 显示 `na (offline from exact seed)`，不是第七项内核摘要。离线签发仍要求同次完整证据。按原九行格式转录时，介质来自 MEDIA 行，`shnroot/os-policy/sysos-policy/seed-packed/seed-logical` 对应 `root/os/systemos/packed/seed`，几何行去掉派生的 `blocks`；Data UUID 从与 `seed-packed` 和 `seed-logical` 同时匹配的 DBR 只读取得。

UFS 终止结果发布后，现有单次 `startRoot()` 诊断分支请求已有 early refresh thread call，然后 `IOSleep(12000)`，结束后按原来 `return false`，不改 root-wait/panic 语义。不增加读写、SYNC、flush 或 reset，不在持有 UFS 命令锁时等待。只有可等待且未 panic 的上下文进入窗口；面板线程尚未初始化或已停时不强画，可等待分支仍留出 12 秒。参数/平台早期拒绝只发布并请求刷新，不阻塞匹配路径。12 秒是调度睡眠请求，不是刷屏确认；面板映射、调度和实机可读窗口待深审与实测。异步请求不直接写 framebuffer，已有每行 admission、panic、handoff 与周期刷新机制保持不变。

`self-checked`：固定行 ASan/UBSan fixture 检查完整摘要最后一个字符的像素、不越 119 列、全部状态、无原始 serial、前 22 行与维护关闭时的整页不变，以及先请求刷新、后 12000 ms 睡眠的顺序。既有四项 live/wait fixture、MEDIA fixture、24 项主机签发测试和 3 种描述符配置通过。link map 验证 MAINT 状态与刷新符号归属；native/prelink 验证刷新仅挂早期面板、等待仅由 `startRoot` 终止分支调用、刷新使用原 thread call、原有 transport 边不变；宏关闭指令/重定位同 r64。

旧固定行 `bb55d296…33f4038` 深审 FAIL：`panel_sample()` 在 MAINT 写完后无条件写入 TOUCH，覆盖第 42 行终态；孤立 helper fixture 未检测到。修复将 MAINT 挪到整个早期 `panel_sample()` 的末尾，保留模式门禁，MEDIA 仍在第 43 行。新 fixture 编译实际生成的完整 `panel_sample()`，用 stub 提供无关采样输入，执行实际 MAINT、MEDIA、TOUCH 三处写入；旧顺序在第 42 行成功终态断言失败，新顺序下成功、失败和模式关闭三例全部通过。

修正版 `out/ufs-store-evidence-order-{a,b}/boot.img` 跨目录复建 `cmp` 一致：169,951,232 B，SHA-256 `9d87eb92d6942b802c05dd103f7c2c477472de462e184470eb8c5acd9696eaa6`。相对 `bb55d296` 仅 FAT 的 `Payloads/kernel.macho` 内容变化；`NativeUfs.o` 和 `libShengUfs.a` 字节相同，12 秒等待和 transport 不变。独立 verifier 按下方命令给两次构建都加 `--fixed-panel`；deep 用新哈希复审最后写者、完整合成 fixture 和原有刷新、休眠与终止边界。

### 固定面板最终审验（主控提供）

`deep_reviewer` `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对提交
`ed960f3b7d55109a4984a15475272ef42610cf2c` 和上述镜像给出
**PASS WITH CONDITIONS**，仅限该哈希、原参数、唯一 enuma 及当轮
授权。采信范围、停止条件、`Data UUID=na` 离线核验及非原子快照
边界见 `docs/ufs-store-evidence-device-20261130.md`。

`verifier` `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：两目录镜像
哈希一致，固定行完整合成 fixture、24 项及 3 种媒体配置测试、
调用边和 48 区域记录检查通过；UFS 单元与上一固定面板候选
字节相同。本记录作者未复跑其审验或构建。

## 自检与复跑

- 24 项 placement/evidence fixture、3 种媒体配置通过。只改 `media` 行一个有效十六进制字符时签名器零调用；原始记录可由测试密钥签发同一 envelope。只换介质、只改备表并重算 CRC、整组旧代或旧代备表、缺字段均拒绝；正常比较和对照组的合成 root 轨迹相同：`READ(1,1), READ(2,4), READ(256,1)`、只读 root 发布、`READ(257,1)`，最后读取同一页。没有 write/sync/reset/open。
- native 和 prelink 反汇编检查：`startRoot` 只有一处原 layout 入口，layout 包装三个读点，每次走原 `hostRead4k()`；root 不直接调用维护收集器、RC10 或额外 READ。两条互斥读取边对应有/无 capture；原普通读数据路径未改。仅终止分支有两次描述符读、RC10 和两次备表读；检查了限制的直接调用边，不是实机命令轨迹。宏关闭的指令/重定位与冻结 r64 相同。
- `out/ufs-store-evidence-20261130-{d,f}/boot.img` 跨目录复建后 `cmp` 一致；169,951,232 B，SHA-256 `77b2bd9af854fc9aab04db8e847da9ba903b2006dbc88e1afc20e2b603930d58`。相对 r13 FAT 只替换内核和参数成员，seed、ADT 和 trustcache 不变。

设备仓运行测试及重包（独立 verifier 使用两个新目录）：

```sh
python3 -B scripts/tests/test_enuma_store_v1.py -q
python3 -B scripts/tests/test_enuma_ufs_media_identity.py -q
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/ufs-store-evidence-20261130/build.py
a=out/ufs-store-evidence-verifier-a
z=out/ufs-store-evidence-verifier-b
"$p" -B "$b" "$a"
"$p" -B "$b" "$z" --pass2 "$a"
cmp "$a/boot.img" "$z/boot.img"
```

同时复跑 `porting-record`。后续审验及设备记录见下和
`docs/ufs-store-evidence-device-20261130.md`。

## 最终审验（主控提供）

- `deep_reviewer` `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对提交
  `86fff6769cbbaf0b400521039e346d9654a55fe4` 与上述镜像给出
  **PASS WITH CONDITIONS**，仅限该哈希、原维护参数、唯一 enuma
  和当轮授权；九行完成判据及停止条件见设备记录。
- `verifier` `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：两目录
  镜像哈希一致，23 项及 3 种媒体配置测试、调用图、宏关闭对照和
  48 区域记录检查通过；本记录作者未复跑其审验或构建。
- High 修复提交 `7d6c73d7e934db0d2b71e6fd97f0f02131cb18b6` 的源码
  差异仅在主机签发路径，但不只 `sign_maintenance()`：还修改
  `maintenance_body()` 和 `_validate_terminal()`，并更新测试和
  文档；未修改目标端镜像。本轮自检指定镜像仍为上述大小与哈希；
  未提供该修复的独立复审结论。
