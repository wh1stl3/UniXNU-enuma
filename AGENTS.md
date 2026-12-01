# AGENTS.md — UniXNU-enuma

长期规则见 `D:/Code/PortingiOS/docs/context-brief.md`；路由见 `docs/routing.md`，决策见 `docs/decisions.md`。本文件只写 enuma 专属约定。

## 目标
小米平板 5 Pro 5G（enuma / **SM8250-AC**，骁龙 870）通过 UniXNU 运行 iPadOS 17.7.11（donor: iPad7,1 / 21H461，xnu-10063，4K）——D-002 既定路线。
官方设备索引把 enuma 归档为 `SM8250`（系列名）；本仓与 board.toml 一律写 `SM8250-AC`。

## 基线
- 2026-12-01 用户刷回 Android 的记录及旧设备状态边界见 `docs/android-restore-20261201.md`（`self-checked`）。
- 2026-12-01 ARKV 两轮跨断电见 `docs/enuma-data-store-20261201.md`「ARKV 两轮跨断电（2026-12-01）」（`self-checked`，阶段不提升）。
- 2026-12-01 Data store 跨断电单次观察见 `docs/enuma-data-store-20261201.md`「跨断电视察（2026-12-01）」（`self-checked`，阶段不提升）。
- 2026-12-01 DataArk 用户提供的单帧转录见 `docs/data-ark-feasibility-20261201.md`（`self-checked`，阶段不提升）。
- 2026-11-30 TWRP 四段 GPT 主机重算及 ENUGPTR1 缺项见 `docs/twrp-gpt-device-20261130.md`（`self-checked`）。
- 2026-11-30 TWRP GPT 与 MAINT 摘要一致，维护 XNU 回刷后停在 fastboot；设备端未回读，见 `docs/twrp-gpt-device-20261130.md`（`self-checked`）。
- 2026-11-30 固定 MAINT 面板用户提供的单帧判读见 `docs/ufs-store-evidence-device-20261130.md`；长摘要待逐字符核对（`self-checked`）。
- 2026-11-30 ENUSTOR1 维护取证用户提供的 panic 单帧判读见 `docs/ufs-store-evidence-device-20261130.md`；九行未观察（`self-checked`）。
- 2026-11-30 migration plist 候选重新部署后的用户口述见 `docs/seed-migration-only-device-20261130.md`；照片或录像待提供（`self-checked`）。
- 2026-11-30 固定 MEDIA 行候选两次 warm 与一次用户确认断电冷启动样本的 `vision` 判读见 `docs/ufs-media-id-probe-device-20261130.md`（`self-checked`）。
- 2026-11-30 旧版 media-id 探针当轮单次 `boot_b` 刷写、未重启，见 `docs/ufs-media-id-probe-device-20261130.md`（`self-checked`）。
- 2026-11-29 live 等待链 r12 rowtag 单次刷写、重启及用户提供的 `vision` 关键帧判读见 `docs/bootprogress-live-wait-device-20261129.md`（`self-checked`）。
- 2026-11-29 live 等待链 r11 单次刷写、重启及用户提供的 `vision` 判读见 `docs/bootprogress-live-wait-device-20261129.md`（`self-checked`）。
- 2026-11-29 live 等待链 r10 单次刷写、重启及主控提供的离线符号化与录像转述见 `docs/bootprogress-live-wait-device-20261129.md`（`self-checked`）。
- 2026-11-29 live 等待链 r9 单次刷写、重启及主控提供的 `vision` owner 页判读见 `docs/bootprogress-live-wait-device-20261129.md`（`self-checked`）。
- 2026-11-29 live 等待链 r8 单次刷写、重启及主控提供的 `vision` 关键帧判读见 `docs/bootprogress-live-wait-device-20261129.md`（`self-checked`）。
- 2026-11-28 presenter sync skip r3 单次刷写、重启及更新后的用户口述见 `docs/bb-kdebug-trace-r3-presenter-skip-device-20261128.md`；等待录像和后续画面（`self-checked`，阶段不提升）。
- 2026-11-28 SYS 179 r1 单次观察与 r2 口述、vision 抽帧观察见 `docs/bb-kdebug-trace-device-20261128.md`、`docs/bb-kdebug-trace-r2-device-20261128.md`（`self-checked`，阶段不提升）。
- 活动基座：`D:/Code/PortingiOS/UniXNU`，固定 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；只读，不随上游HEAD自动换pin。
- **已是官方 format 2**：`schema_version = 2`、`feeds.toml`（钉 `FFT-infra/UniXNU-sm8250-common@166235ec…`）、`dts/enuma.dts`、`configs/enuma_defconfig`、`patches/xnu/series`、`porting.toml`、`scripts/package.sh`、`.github/workflows/*`。
- SoC 共享仓 `../UniXNU-sm8250-common` 是社区 `FFT-infra/UniXNU-sm8250-common`（kona：DTSI + 两条 SMP/拓扑补丁 + A650 GMU kit）的检出；origin 指本仓 fork，upstream 指 FFT-infra。同 SoC 的 alioth 已用它跑到桌面；**AC 特有的 CPU/GPU 频率档、电源票与热区仍须本板提供**。
- 当前状态和阻塞见 `../AGENTS.md`、`README.md` 顶部进度块；21r–24r claim 已消耗，禁止访问/删除/重放。23r 单次观察及其静态门禁见 `docs/pmgr-23r-diagnostic.md`、`docs/pmgr-23r-package.md`；24r 历史过程见 `docs/ufs-24r-diagnostic.md`。这些历史门禁不是当前运行时或阶段验收。
- 2026-11-16 GOP 生产整包 r5 主机侧封存完成：`seal.py` + manifest 重建 + `audit.py --verify` 均 exit 0（429 项，五件产物哈希未变），`self-checked`、`release_allowed=false`，未部署未实机验证；证据 `out/enuma-gop-production-20261114-r5/`（`HANDOFF.md` 2026-11-16 更新块）与 `out/enuma-gop-r5-preseal-manifest-20261116/`，细节见 `README.md` 顶部。
- 2026-11-16 UFS warm capacity r2 单次实机观察完成（`self-checked`，仅记录）：授权一次 `fastboot boot` exit 0，claim 已消耗、不得访问/删除/重放；末屏十行命中 `DELIVERY.md:135-137` 全部判据（`IS/PREIS=0x400` 为正常 UCCS、`last` 61880319 与 61880320 差 1 为标准 0 基最大 LBA、停在预期 rootwait），三源一致（两次转录 + `vision` 独立核读裁图，无录像、图像未入库）；不证明持久根卷/Data/LU0 分区身份/SMMU 所有权/vendor DMA 退役，阶段不提升。细节见 `docs/ufs-warm-capacity-r2-diagnostic.md`。
- 2026-11-16 GOP r5 首次上机观察 + **立即冻结**（`self-checked`，仅记录）：授权一次 `fastboot boot`（23:35:20，exit 0，无刷写/continue/重试），四条显示失败判据全部未命中（无 `EnumaLegacyDisplay:` 行、无 `refused stage=`、无 `unqualified backend slot` panic、无 `panic`），`enuma_legacy_stage==4` 为**静态推断**，屏上 `provider was not AppleARMIODDevice.` 是原版 `start` 对本板 `IOPlatformDevice` 的预期非 IOD 分支；`Waiting on` 的 UUID 与包内 `device/board.toml:70` 逐字符一致；无 render server ⇒ 无 swap ⇒ 控制台未释放、**无像素输出**。按 deep reviewer 决定：GOP 保留在 r5 封存包并冻结，显示代码不进默认 recipe/series，像素验证等 UFS 根卷 + 用户态；不证明显示输出/持久根卷/SMMU 所有权，阶段不提升。细节见 `docs/enuma-gop-r5-device-observation.md`。
- 2026-11-17 SM8250 warm UFS policy r2 只读 probe 单次实机观察完成（`self-checked`，仅记录）：确认机型后授权一次 `fastboot boot`（23:15:33，exit 0，无刷写/continue/重试；另一台 nuwa 未发命令），`out/ufs-sm8250-policy-20261117-r2/boot.img` 203505664 B `c756ef82…20a595`；claim `.cache/ufs-sm8250-policy-r2-probe-device-attempt.claimed` 已消耗、禁止访问/删除/重放。判据全中（`NATIVE_UFS root check`、`dma/len/contig/owned/usable check=PASS`、`old_utrl/old_utmrl excl=4`、`userdata first=290000 last=3b037fa`、`block0 magic …`、`manifest status=1 windows=0`、设计内 `panic @NativeUfs.cpp:2597` + `MACH Reboot`），未命中 `bring-up failed:`/SError/无 panic 的重启；`owned=0xc007c000+0x20000000` 与 2026-11-09 阶段 4 记录一致，`ext4magic/ext4blocks` 为密文解读、无文件系统含义。不证明持久根卷/Data/store、`startRoot` 路径、跨 EBS DMA ownership 与 `UfsDxe` 退役完整性；阶段不提升、NoAccessPolicy/NoContract 不变。细节见 `docs/ufs-sm8250-policy-r2-device-observation.md`。
- 2026-11-18 SM8250 mode 0 `startRoot` 诊断单次实机观察完成（`self-checked`，仅记录）：19:44:09 授权一次 `fastboot boot`（`out/ufs-sm8250-startroot-mode0-20261118-r1/boot.img`，169,951,232 B `28746ac9…2654bf4`，exit 0，无重试/刷写/continue；nuwa 未出现在任何清单），claim `.cache/ufs-sm8250-startroot-mode0-probe-device-attempt.claimed` 于 boot 前 5.3 秒创建并已消耗、禁止访问/删除/重放；boot-args 含 `native-ufs-root=1`（store mode 0），本系列首次真正进入 `startRoot`。末屏：`warm bring-up ready (dma=0xc8a10000 … owned=0xc007c000+0x20000000 usable=0xc8700000 check=PASS … excl=4)` + `no valid root manifest in userdata (first=0x290000 last=0x3b037fa status 1, magic 2d3bcf96 0b0631bb)` + `Still waiting for root device`；`dma` 变化属基址不固定，`status 1` 是未刷 manifest 的预期输入，`startRoot` 拒绝后不发窗口、rootwait 为预期终点。**两条纠正**：mode 2 的 store 窗口在 `userdata` 尾部，不能写首块 manifest（下一步不是开 mode 2）；本次 `9071148B…` rootwait 不能主张 OS root 匹配（该 UUID 是 restore ramdisk，OS window UUID 为 `04769D26-…`，须与签名 OS UUID 对齐）。不证明 OS/SystemOS 发布、根挂载、持久根/Data/store、写能力、备份 GPT、跨 EBS DMA ownership；**候选与观察均未经独立审查**，证据仅主控单次转录（无 vision/录像/图像入库）。mode 1/2 仍未放行，阶段不提升，默认 NoAccessPolicy/NoContract 不变。细节见 `docs/ufs-sm8250-startroot-mode0-observation.md`。
- 2026-11-18 首次 UFS 根卷挂载（`self-checked`，仅记录；OS 根挂载子判据**有条件成立**、**阶段 6 不通过**）：授权先 `fastboot flash userdata <sparse>`（8,811,031,268 B `ee3bb0eb…f7095ae`，展开 9,382,658,048 B 内容哈希 `fd43ee70…cbe03093`），22:42:50→22:46:41，12/12 段 `OKAY`、exit 0、230.396 s，**只写 `userdata`、无回读**；claim `.cache/ufs-userdata-sparse-flash-20261118.claimed` 已消耗、禁止访问/删除/重放，旧两个污染 claim 未动、`…-retry2-sparse` 未创建；写入范围只覆盖分区起点，尾部 233,073,258,496 B（mode 2 store 窗口所在）未写。随后一次 `fastboot boot` r2（169,951,232 B `7819c2ab…ff4ee66`，exit 0，`native-ufs-root=1` + store mode 0）。末屏首次出现两窗口发布与**真实根挂载**：`published SystemOS` → `disk0 806400`（= 3,303,014,400 B，与该镜像 SystemOS 窗口相等）→ `system-volume-auth-blob` ENOENT → `published OS` → `disk3 1483776` → `disk3s1 mount-complete` + `vol-uuid 04769D26-2CA0-4825-B443-E2E5F88300F2` → `Load_init_program` → `failed to lookup preboot: 2` / `ignition failed: 2` → `Library not loaded: /usr/lib/libSystem.B.dylib` → panic。判读：OS 根挂载**有条件成立**（`mount-complete` + UUID 与签名 OS policy 逐字符一致 + 两窗口 ready），**阶段 6 不通过**（launchd 未启动）；**SystemOS 未挂载**（`volume … ready` 非挂载，无 `disk0s1 mount-complete`）；`vol-uuid` 第 3 组 `4825` 由**用户放大屏上确认**，**缺独立图像核读**（`vision` 不可用，早前 `8443` 已退回）。此前 TWRP 路线在硬门禁停止（`dm-7` name=`userdata` 仍为 `sda34` holder、无 `dmsetup`，未写入、未建 claim），两次 raw `fastboot flash` 在客户端 `std::bad_alloc`、**从未开始传输**。不证明持久化/Data/store/写能力/备份 GPT/跨 EBS DMA ownership/重复性/设备侧内容；阶段不提升、mode 1/2 未放行。细节见 `docs/ufs-root-mount-20261118-observation.md`。
- 2026-11-19 ADT `vmm-present = 1` 单次实机观察（`self-checked`，仅记录，口述无影像）：一次 `fastboot boot` r3（`83987131…0fbe58d`，exit 0，claim `.cache/ufs-launchd-cache-r3-20261119.claimed` 已消耗、禁止访问/删除/重放）；r3 相对 r2 只加 ADT `/defaults: vmm-present = 1`（内核与 boot-args 逐字节相同），用户口述 `launchd[1]` 持续输出、超过两分半未 panic，**尚未判读是推进还是 respawn 循环**（可能见 `Read-only file system`）。不证明 launchd 完成初始化、Data、显示或持久化；阶段不提升。细节见 `docs/launchd-vmm-present-20261119-observation.md`。
- 2026-11-19 电源键长按落 fastboot 的成因（`self-checked`，纯离线静态核对，未上机、未构建）：是我方固件 PON 配置（`RamoopsLogLib.c:4-5,324,329,334-342`，经 `Sec.c:136` 每次运行执行），**与 r3 的 `vmm-present` 改动无关**；`misc`/槽位/`slot-retry` 均未写，XNU `PE_halt_restart` 未被赋值（父级核查，未复跑）。同文档披露 `package/ShengPlatformPower.cpp:127-131` 的 PMGR 写（`pmgr` boot-arg 门控、目标不可推导、效果未验证）。机制、排除项与 `decisions.md:15` 冲突处理见 `docs/enuma-fastboot-entry-and-pmgr-write.md`。
- 2026-11-19 r4 单次实机观察（`self-checked`，仅记录）：`out/ufs-sm8250-launchd-data-20261119-r1/boot.img` 169,951,232 B `202597ce…1e6900`，22:09:26 一次 `fastboot boot`、exit 0、无重试/刷写，claim `.cache/ufs-launchd-data-r4-20261119.claimed` 已消耗、禁止访问/删除/重放。r4 = r3 + `XNU_OWNER_DATA_MOUNT=1` + 内核 Data UUID 绑 seed 卷 UUID `62F1BC9E-…` + initrd `Payloads/scratch-data.img`，boot-args/store mode 0 不变。屏上（主控转录，无 `vision`、无影像）无 `offline scratch Data mount failed`，有 `Early boot complete`、`entering bootstrap mode`、两域服务 `SOURCE_ATTACH, code = 0`（pid 31→61）、`exiting bootstrap mode`，数分钟无 panic。**Data 挂载只是强推断**（失败按设计 panic、本次无该 panic，但无正向行/无 I/O）；launchd 早期启动成立；服务稳定、初始化完成、显示、持久化均未成立；**不归因**到 vmm-present/DATA_MOUNT/seed。见 `docs/ufs-launchd-data-20261119-observation.md`。
- 2026-11-19 Data seed 生成（`self-checked`，主机 macOS 15 VM，无构建/无上机）：`--gib` 只有 3..1024，先建 3 GiB 再 `diskutil apfs resizeContainer … 2147m` → 2,146,996,224 B（524,169 块）；`out/data-seed-macos-20261119/data.dbr` 1,142,976 B `c89592f8…0470`，卷 UUID `62F1BC9E-…4B4F` 缩容前后不变，容器 UUID `1BB8501A-…8224`。**临时 seed**（initrd + ADT `ephemeral-storage = 1` + 无 store 窗口），不是持久 Data。见 `docs/data-seed-20261119-generation.md`。
- 2026-11-27 崩溃观测探针候选（仅主机，`self-checked`）：`candidates/crash-observe-20261127/`，基于 r2 seed + display-chain 内核，仅替换 `Payloads/kernel.macho`；`boot.img` `5af3a277…7e2a45262`；未接设备、未审查。见 `docs/crash-observe-20261127.md`。
- 2026-11-27 崩溃观测探针 v2（仅主机，`self-checked`）：`candidates/crash-observe-probe2-20261127/`，固定四槽改为 `mobileactivationd`/`containermanagerd`/`securityd`/`lsd`，其余与 r1 相同；以 r1 `boot.img` 为底只换内核、seed 保持 r2，`boot.img` `457a957a…d24b8b3b`；未接设备、未审查。见 `docs/crash-observe-probe2-20261127.md`。
- 2026-11-27 keystore 接线恢复候选（仅主机，`self-checked`）：`candidates/keystore-restore-20261127/`，只给 `bsd_init.o` 补 `-D XNU_ENUMA_KEYSTORE=1`（恢复 r40/r64 既有写法），`_bsd_init` 对探针调用 1 次（基线 0）；`boot.img` `1390197051…a4dd97c`，seed r3 `2cf7601d…` 不变；未接设备、未审查。见 `docs/keystore-restore-20261127.md`。
- 下一步：查 r44 共享缓存 fixup 未命中原因；受测入口与证据边界见 `docs/enuma-r44-device-20261123.md`，新设备操作须另获授权，阶段不提升（`self-checked`）。
- 按 `docs/enuma-r40-device-20261123.md` 的只读几何边界继续核实备份 GPT、LUN 容量及 store gate（`self-checked`）。
- 触摸只读采集结果与未解轴位图见 `docs/touch-evidence-inventory-20261122.md` §6；后续需确认轴范围、触点数和固件本体（`self-checked`）。
- 真实等待时长、日志迟缓层、tccd 是否循环重启、失败路径、GUI swap、用户态稳定性与持久化仍未知；新设备操作须另获授权。
- 旧交接 `docs/SESSION-HANDOFF-20261120.md` 是历史快照，不自动恢复其中的实现或设备操作。

## 目录约定（官方布局）
- 板级文件：`board.toml`、`porting.toml`、`feeds.toml`、`configs/`、`dts/`、`patches/xnu/series`、`package/`、`scripts/package.sh`、`proprietary-files.txt`、`local.toml.example`。
- `drivers/`、`kits/` 不是设备仓目录——驱动与库来自组件仓，共享资源来自 `UniXNU-sm8250-common`；设备 `package/` 在构建树内成为 `kits/enuma`。
- 历史脚本（`scripts/audit_*.py` 等）产生于 format 1 布局，部分引用不存在的 `firmware/`、`diagnostics/`、`out/boot-journal-tests`，复用前先核对，不要当作官方接口。
- 旧的 `[diagnostics.persistent_log]`（R-002）已不在官方 schema 内，数值保留在 `board.toml` 注释与 `porting.toml` 诊断区域。

## 硬边界
- 设备写入动作须用户当轮明确授权；ECID/序列号不入库；Apple 派生产物不上传 GitHub。
- 不照抄 sheng/nuwa 板值（MMIO/IRQ/面板/电源/chip_id 均须 enuma 证据）；组件一律用规范 ID。

## 记录纪律
`porting.toml` 是唯一权威记录：改代码同步对应区域的 findings/evidence，并跑 `python3 scripts/porting-record.py check --device .`。

## 关联文档
- AI 分工与路由：`../../docs/routing.md`。
- 双机通用治理：`../../docs/context-brief.md`。
