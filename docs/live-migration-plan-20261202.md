# enuma `live.py` 全量候选迁移方案（2026-12-02）

状态：`self-checked`，本文记录离线分析和后续验收规格；完整候选尚未迁移。2026-12-03 调整全量迁移判据：功能等价加一次另获授权的上机验证，不要求历史对象或镜像逐字节相同。此前的中断构建和已完成的局部字节对照仍是历史事实，不代表全量构建成功；未接设备。

## 结论与基线

推荐以 `--enable --arkv` 为首个完整迁移目标：其历史 `boot.img` SHA-256 为 `1d804bd9100b07ba69908e46615ec2f8758109479b871a7ae5e6d7f1bf718194`，是 `docs/enuma-data-store-20261201.md` 记录的两轮跨断电观察所用镜像；观察范围不等于 GUI 或正式阶段通过。历史参考为本地 `out/data-arkv-rebuild-20261201-on1/`，`result.json` 记有关键对象、归档和镜像摘要，并非完整链接输入清单；构建过程不得读取该目录，离线审计可只读参考。旧对象编译后源码已经演进，旧哈希不是新产物验收门禁。保留关闭、启用但无 ARKV、启用并 reset 三种合法模式，不把它们混同为同一产物。

设备仓分析基线 `a01b7bbcbf86e3156c850b0469b06ff392312c9e`；活动 UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本轮只读远程 HEAD 为 `137740473de6ce9026484f69eb3c5d1703cf77ee`，不升级活动 pin；buildkit `86e4c556f74648a5b6f9a63ea8d2a95db6834950`（MIT）；XNU `d8b80295118ef25ac3a784134bcf95cd8e88109f`。core 五节点独立 verifier PASS 由主控提供，范围见 `docs/build-refactor-status-20261202.md`；不外推至全内核。

三个事实决定工作量：

1. core 的 `kern_exec.o`、`video_console.o`、`libShengUfs.a`、`libRamBlock.a` 对应关闭版或启用前态，不是 ARKV 开启版最终对象；后者须对同一固定前态应用候选变换再重编。
2. 实际 ARKV `link.filelist` 有 **1,008** 条：990 条旧 XNU 构建树对象、13 条其他旧候选对象、5 条本轮新对象。除此之外命令还直接读取多个库、链接元数据和 donor。core 的 `headers.tar` 经过过滤，并不包含这 990 个对象。
3. 现有 433 条仅是旧完整 profile 按声明路径去重的历史输入，不含上述完整链接闭包。`docs/build-space-preview-20261202.md` 的 322.7 GiB `other` 是**未分类**空间，不代表全部为 `live.py` 所用或可删。

## 现有构建链

入口 `candidates/enuma-data-store-20261201/build.py:290-306` 调 `live.py:323-364`；仅允许 off、`--enable`、`--enable --reset`、`--enable --arkv`，reset 需 enable，ARKV 与 reset 互斥。以下 `B` 为 `candidates/bootprogress-live-banner-20261128/build.py`。

| 顺序 | 实际动作及输出 | 主要读取 |
|---|---|---|
| 1 | `B:604-610,138-153` 检查 UniXNU pin、历史文件 pin，暂存 panel、renderer、video、display 和 `sys_ulock`；`trace-stage.py:16-77` 抽取 sheng 五个固定 blob 并生成 trace/proc/pixels | `out/bb-kdebug-trace-20261128-r1/` 的源码、`.inc`、命令、filelist 和 `prelink.macho`；`out/bootprogress-display-events-20261126-r4/` 的源码、记录、字体和归档；XNU 工作树 `sys_ulock.c`；`.cache/bootprogress-sheng-c8f92b.git`；设备候选源码 |
| 2 | enable 时 `live.py:269-320` 暂存并修改 `kern_exec.c`；编译 `kern_exec.o`；ARKV 另编 `EnumaDataArkv.o`、`EnumaDataArkMetadata.o`（`candidates/data-arkv-20261201/build.py:12-24`） | `out/keystore-panel-20261127-r1/` 的源码、全部 `*.h`/`*.inc`、旧对象及 `commands.json`；候选 `persist-count.inc`、`store-report.h` 和 `package/` 源码；历史 XNU 头与工具链 |
| 3 | enable 时 `live.py:236-267,288-307` 对冻结 r64 UFS 源应用 `build.py` 的 `stage`/`stage_commands` 和 `stage_ufs`，编译 `NativeUfs.o`、`llvm-ar rcsD` 建 `libShengUfs.a`；对 RamBlock 执行 `stage_ram`、编译对象并替换旧归档成员 | `candidates/shengufs-r64-source-20261129/Source`、`input-pins.json`、`compile-command.json`，`scripts/rebuild-sheng-ufs-r64.py`，其 pin 指向的旧头、工具和 cwd；旧 UFS 归档；`out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/ram-merged/` 五文件及 `result.json`；旧 `libRamBlock.a` |
| 4 | enable 时改 panel/raster、编译运行 store report 测试；所有模式运行 live、copy、wait-chain、trace 四组 host 测试（ASan/UBSan） | 设备候选、步骤 1–3 的暂存源码、XNU 头、字体、host C/C++ 编译器和 sanitizer |
| 5 | `B:390-439` 编译 `video_console.o`、`sys_ulock.o`、`NativeLegacyDisplay.o`、`EnumaLegacyDisplay.o`；`llvm-objcopy` 和 Mach-O 符号编辑生成 late 对象，检查 358 个 vtable 槽；与 `display/original-bindings.o` 组成 `libEnumaGopLegacy.a` | R1 和 display 的 `commands.json`；R1、display、`out/bootprogress-full-link-20261125-r6/display/` 的源、绑定对象及 ABI `result.json`；XNU 源、头、字体和设备候选 |
| 6 | 以 R1 `link.filelist` 按原顺序替换 video、sys_ulock、可选 exec/ARKV，对旧 link 命令替换三个归档参数；链接 `native.macho`，以 donor 和 root 列表 prelink 为 `prelink.macho`；检查零 undefined 和最终调用边 | 1,008 个有序对象及直接归档、`all-alias.exp`、`symbolsets.plist`、`version.o`、`lastkerneldataconst.o`、`lastkernelconstructor.o`、`libcc_kext.a`、firehose、corecrypto 等；固定 XnuPrelink、21H461 `kernelcache.decompressed`、slide/early-security-init/root 列表；见 `out/data-arkv-rebuild-20261201-on1/commands.json:4227-4404` |
| 7 | `B:458-534` 从 `out/bb-kdebug-trace-20261128-r3-presenter-skip/boot.img` 提取 FAT ramdisk 和 shim/FD/DTB 内核；替换 FAT 的 `Payloads/kernel.macho`，enable 时还改 `unixnu.toml`，逐成员回读 | 旧 boot；同一 boot 内 ADT、trustcache、scratch seed、unixnu.toml；`mcopy`/`mdir`、`TZ=UTC` 和 `EPOCH=315532800` |
| 8 | 调固定 UniXNU `bootimg.settings` 与 `uefi-enuma/Resources/Scripts/mkbootimg.py` 生成 `boot.img`；回读 header、shim、ramdisk、五成员、参数及 201,326,592 B 槽位预算 | 上步 payload 和旧 boot kernel；`out/ufs-sm8250-fp-20261124-r65/device/`、`out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml`、SoC 本地模块、UEFI 脚本；`base=0`、`kernel_offset=32768`、`tags_offset=31457280`、`pagesize=4096`、header v1 |
| 9 | off 还对旧参考 boot 的固定摘要、旧 object 和 r64 UFS 重建结果做对照；所有模式执行 `check_link`，保存 commands、manifest、result；`--pass2` 比较完整 result | `live.py` 内的 `REF_BOOT` 常量、`out/bootprogress-lsw-exact-20261201-c/video_console.o` 和可选第一轮 `result.json`；该处不读取参考 `boot.img` 本体。比较或 pin 门禁需从构建路径分离 |

`B:95-135` 只借 `candidates/keystore-restore-20261127/build.py` 的 `linux_env`、`members`、`extract_boot` 和经覆盖的 `run`；helper 自己的 `build()` / `gates()` 不是这条调用链。`linux_env` 又导入 `candidates/bootprogress-20261125/build-full.py` 和固定 UniXNU 的 `unixnu.kernel.linux_env`。不可把 helper 中全部旧输入误算为已读取，也不能漏掉被调用函数的间接输入。

## 目标节点映射

先复用五个 core 节点的源码准备和已验前态，新增候选变体与完整基础构建；下列新增节点名为**计划接口**，现有 profile 尚无这些节点。

| 节点 | 依赖与输出 | 与现有 core 的关系 |
|---|---|---|
| `headers` | 固定源码/series/外部源和工具 → `headers.tar` | 原节点；只复用头及配置，补齐首次准备来源、间接依赖 |
| `shengufs` | headers + 冻结 r64 源 → disabled `libShengUfs.a` | 原节点；enabled 需 `stage` + `stage_commands` + `stage_ufs` 和 `XNU_ENUMA_DATA_STORE=1`，另产开启版对象/归档；历史哈希只用于审计，不作为全量迁移门禁 |
| `ramblock` → `ramblock-bindings` | 固定组件、隔离补丁、头和绑定审核 → 基线对象、bindings、基线归档 | 原节点；enabled 再按 `stage_ram` 重编并使用新生成的 bindings 重归档，保留原成员顺序，不能原样使用基线库 |
| `kernel-objects` | 固定 XNU 和候选补丁 → 基线 `kern_exec.o`、关闭版 `video_console.o` | 原节点；enabled 再应用 `stage_exec`、panel/raster 改动并按原 flags 重编；ARKV 另编两个 package 对象，不能把关闭版对象直接送入开启链接 |
| `live-objects`、`live-storage`、`display` | 上述前态、候选 transforms/flags、头、绑定审核 → 本轮启用对象/库、`sys_ulock.o`、late display 及 GOP 库；host fixtures 为门禁 | 新增；可按真正输入变更拆节点，但不复制机制或改变候选源码语义 |
| `xnu-base`、`link-support` | 固定 XNU 源、全部有序 series、配置和完整工具链 → **本轮新生成**的基础 XNU 对象、13 个候选替换对象、所有直接库与链接生成文件；`link-support` 依次输出完整输入 manifest 和输入 bundle | 新增；这是 `definition` 的前置，而不是由五节点隐含提供。旧 filelist/commands 用于离线核对与导出配方，不作为最终运行输入 |
| `definition` | 上述节点 + 固定 donor/prelink 配置 → 依次输出 `native.macho`、`prelink.macho` | 新增；保持对象及 `-force_load` 顺序、flags、可选对象插入位置、prelink root 列表和现有校验 |
| `payload` | `definition` + 显式取得/生成的 unixnu.toml、ADT、trustcache、scratch seed、FAT 参数 → `payload.img` | 新增；不得继续读取历史 boot/FAT 作为模板。重建不等于把旧 FAT 改名为外部输入 |
| `bootimg` | `payload` + 独立构建或合法固定的 shim、FD、DTB、打包参数/工具 → `boot.img` | 新增；校验 header、实际嵌入物和预算 |

buildkit 此 pin 的 `{node:name}` **只能作为整个参数并展开该节点的全部输出**（`bk/pipeline.py:109-119`），没有输出索引语法。建议 `definition` 按上表固定两输出顺序，`payload` 的设备适配器以例如 `--definition-outputs {node:definition}` 接收两项并明确选第二项；每个多输出前驱同样显式约定顺序。profile 顶层 `parameters` 会进入每个节点 action key（`bk/pipeline.py:100-105`），变体值应只进入实际受影响节点的命令或声明输入，以免无关 core 节点全被失效。仅用节点引用的内容键不等于为隐含源码、shell、动态库及环境完成声明。

## 剩余历史输入逐项处置

估时是单人工程小时，不含完整构建耗时、审查等待或未知的授权材料获取；同一组任务不能按每个文件重复相加。下表中的“转补丁”指相对固定前态保存并逐字节比对已有行为，**不是许可更改锁、DMA、启动链或默认策略**。

### 433 条声明基线

| 条目 | 判断、处置与估时 |
|---|---|
| 345 个 `ios-obj` 头 | **需重建**：迁移调用者使用 `headers.tar`，逐条对原 pin；core 已证明这 345 条在该配置下匹配，但旧 `live.py` 仍读取原路径。适配 2–4h |
| 54 个 `.cache/xnu-work` 源码头 | **声明输入/重建**：用固定 XNU、按序 series 和准备步骤取代历史树，逐文件比较；3–6h |
| fakeroot 头 1 个 | **需重建**：由固定准备流程生成并 pin 所需源码/工具；1–2h |
| `kasan-blacklist-arm64` 1 个 | **需重建**：复用 core 生成及路径规范化；0.5–1h |
| `out/keystore-panel-20261127-r1/kern_exec.c` | **转补丁**：原始 XNU + 已有 `kern-exec-keystore` 补丁是前态；开启后叠 `stage_exec`，复现各模式；2–4h |
| 同目录 `EnumaBootProgress2.inc`、`EnumaProcExecReport.inc` | **转补丁**：复用 `enuma-core-exec-includes`，核对包含顺序及历史字节；1–2h |
| 同目录 `EnumaAksReport.h`、`EnumaBbScan.inc`、`display-events.h`、`display-page.inc`、`open.h`、`page.h`、`page.inc`、`proc-events.h`、`proc-page.inc`、`proc-recorder.inc`、`record.inc`、`refresh.inc`、`renderer.inc`、`run-state-page.inc`、`run-state-result.h`、`run-state.inc`、`sample.inc` | **声明输入/转补丁**：停止 wildcard 复制，按实际 include 各选固定候选源或生成器，逐项核对哈希，不同者先还原差异；`sample.inc` 涉原来源许可，不能因有本地副本就入 Git。共 6–12h |
| `ram-merged/NativeRamBlock.cpp` | **转补丁**：固定 RamBlock `4be2d7eb05ef5a98126c91e0302c149140c0e3e1` + 已有 big-seed 补丁，再叠 `stage_ram`；2–4h |
| `ram-merged/DirectDisk.h`、`PersistOverlay.h`、`SeedDisk.h`、`SparseDisk.h` | **声明输入**：对应固定 RamBlock 源，LF 字节已有逐项前态记录；1–2h |
| `out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a` | **需重建**：core 前态已有，开启版另重编并归档；2–4h |
| `out/ufs-sm8250-launchd-data-20261119-r1/self-check/libRamBlock.a` | **需重建**：core bindings 加开启版 `NativeRamBlock.o`，验证成员顺序和字节；2–4h |
| `out/keystore-panel-20261127-r1/kern_exec.o` | **需重建**：core 前态供 off；enable/ARKV 用候选变换重编；并入上方 exec 估时 |
| `out/bootprogress-lsw-exact-20261201-c/video_console.o` | **需重建**：core 为 off 前态，enable/ARKV 需 panel/raster 变换及 flags；2–4h |
| `out/keystore-panel-20261127-r1/commands.json` | **声明参数/需重建**：由固定配置生成命令；旧记录只作审计，不得编译时解析；2–4h |
| `out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/result.json` | **声明参数/需重建**：同上，移除哈希门禁及编译时解析；1–2h |
| `out/bootprogress-lsw-exact-20261201-c/boot.img` | **改为比较证据**：off 的结果与记录摘要比较；不是 payload 原材料，也不因比较成功自动许可删除；0.5–1h |

此表的 25 个源码副本为 `kern_exec.c` + 2 + 17 + 5；旧 inventory 的原路径和 SHA-256 是逐文件清单。下面的只读命令在 WSL 设备仓逐行打印 **所有 433 条**的路径、判断和估时组，不读取这些历史文件，也不把未声明的间接依赖加入 433：

```sh
python3 -B - <<'PY'
import collections, json, os
from pathlib import Path
r = Path.cwd()
inv = json.loads((r / "inputs/enuma-legacy/inventory.json").read_text())
profile = json.loads((r / "profiles/enuma/profile.json").read_text())
items = {}
for item in inv["inputs"] + [x for x in profile["inputs"] if "path" in x]:
    items.setdefault(Path(os.path.abspath(r / item["path"])), item)
rows, counts = [], collections.Counter()
for path, item in items.items():
    parts, p = path.parts, path.as_posix()
    if not any(x == "out" and i + 1 < len(parts) and parts[i+1] != "current"
               for i, x in enumerate(parts)):
        continue
    if item.get("kind") == "source-copy":
        kind, action = "source-copy", "固定源码/转补丁；见本节各文件估时"
    elif "/tree/build/xnu/ios-obj/" in p and p.endswith(".h"):
        kind, action = "generated-header", "重建；345项共2-4h"
    elif p.endswith((".o", ".a")):
        kind, action = "object/archive", "重建；见本节各对象估时"
    elif p.endswith(("commands.json", "result.json", "link.filelist", "compile-command.json")):
        kind, action = "compile-record", "参数显式化；见本节各记录估时"
    elif p.endswith((".img", ".macho")):
        kind, action = "reference-image", "仅比较证据；0.5-1h"
    else:
        kind, action = "other", "固定XNU或重建fakeroot/ignorelist；56项共4.5-9h"
    counts[kind] += 1
    rows.append((kind, item["path"], action))
assert counts == {"source-copy": 25, "generated-header": 345,
                  "object/archive": 4, "compile-record": 2,
                  "reference-image": 1, "other": 56}
for row in sorted(rows):
    print("\t".join(row))
PY
```

这只列旧 inventory 的声明项；其内容与当前实际执行可能不同。core 的外部头实体已移出 `out/`，但首次准备仍依赖旧缓存，必须另补固定公开来源与许可、验证首次准备（`docs/enuma-core-profile-20261202.md:122-128,207-211`）。

### 旧清单以外的链接与编译输入

下面 13 行是 ARKV 实际 filelist 中**仍由其他旧候选提供**的全部对象；每项均 **需重建**，其私有差异先按固定源码**转补丁**，核对实际编译 flags、include、源并记录新对象摘要。每项 2–6h，具体前态或许可缺失时停下，不以同名文件替换。行号为 `out/data-arkv-rebuild-20261201-on1/link.filelist`：

| 行 | 相对 `out/` 的输入 |
|---:|---|
| 27 | `ufs-sm8250-rxpid-20261123-r58/objects/ipc_kmsg.o` |
| 40 | `ufs-sm8250-ustack-20261124-r64/objects/mach_msg.o` |
| 53 | `bootprogress-full-link-20261125-r6/debug.o` |
| 199 | `ufs-sm8250-ustack-20261124-r64/objects/vm_fault.o` |
| 565 | `keystore-panel-20261127-r1/bsd_init.o` |
| 569 | `bb-kdebug-trace-20261128-r1/kdebug.o` |
| 588 | `ustack-symbolize-20261128-r1/kern_exit.o` |
| 648 | `ufs-sm8250-fxdiag-20261123-r47/objects/ubc_subr.o` |
| 680 | `once-panel-20261128-r1/vm_unix.o` |
| 809 | `ufs-sm8250-ustack-20261124-r64/objects/OSKext.cpo` |
| 937 | `bootprogress-display-chain-20261126-r2/IOUserClient.cpo` |
| 958 | `ufs-sm8250-ustack-20261124-r64/objects/IOKitBSDInit.cpo` |
| 978 | `bootprogress-full-link-20261125-r6/pe_init.o` |

其余 990 条旧 XNU 对象是覆盖审计的参考：从当前固定 XNU、配置和完整 patch series 生成私有 XNU 树，再核查历史对象缺失、路径映射和宏生效；同名不同哈希只统计数量，不作为异常。不能只编 345 头或五个 core 节点。估 16–40h 加构建时间，前提是所有源和工具可用。五个当轮新对象是 `video_console.o`、`kern_exec.o`、`EnumaDataArkv.o`、`EnumaDataArkMetadata.o`、`sys_ulock.o`。在 WSL 可只读核对历史 1,008 项：

```sh
nl -ba out/data-arkv-rebuild-20261201-on1/link.filelist
```

### 新链接清单的组成

以**本次 XNU 构建**在目标构建目录生成的 `link.filelist` 为基础，不读历史 `link.filelist`。当前固定 XNU 的 `makedefs/MakeInc.kernel:193,235-238` 将本次各组件 `*.filelist` 按 `COMPONENT_LIST` 拼成该清单；`makedefs/MakeInc.def:55` 的顺序是 `osfmk bsd libkern iokit pexpert libsa security san`。如构建未走到生成总清单的步骤，应先取得本次各组件生成的清单及其真实配置，再按该构建实际使用的顺序组合，不以扫描目录或文件名排序代替链接器输入。

对基础清单以**组件相对路径**定位并原位替换上表的 13 个新编候选补丁对象，各项必须恰好命中一次；再原位替换本轮 `video_console.o`、`kern_exec.o` 和 `sys_ulock.o`。ARKV 变体按 `candidates/enuma-data-store-20261201/live.py:284-287` 将 `EnumaDataArkv.o`、`EnumaDataArkMetadata.o` 依次插在 `kern_exec.o` 后。五个对象亦须从声明的当前输入生成；重复、缺项或映射不唯一即停止。保留生成清单的对象顺序，记录每个替换的源路径、目标路径和摘要用于完整性核验；新清单的实际数量以本次构建和变体为准，不假定等于历史 1,008。

现有 `DEVELOPMENT` 配置的映射键为 `osfmk/DEVELOPMENT/` 下的 `ipc_kmsg.o`、`mach_msg.o`、`debug.o`、`vm_fault.o`，`bsd/DEVELOPMENT/` 下的 `bsd_init.o`、`kdebug.o`、`kern_exit.o`、`ubc_subr.o`、`vm_unix.o`，以及 `libkern/DEVELOPMENT/OSKext.cpo`、`iokit/DEVELOPMENT/IOUserClient.cpo`、`iokit/DEVELOPMENT/IOKitBSDInit.cpo`、`pexpert/DEVELOPMENT/pe_init.o`。另三个替换键是 `osfmk/DEVELOPMENT/video_console.o`、`bsd/DEVELOPMENT/kern_exec.o` 和 `bsd/DEVELOPMENT/sys_ulock.o`。这些键须与本次构建生成的清单核对；若路径发生变化，先查明并显式更新映射，不按基名猜测。

清单之外还需分别提供新生成的 `version.o`、`lastkerneldataconst.o`、`lastkernelconstructor.o`、`all-alias.exp`、`symbolsets.plist`、直接对象、所有链接库及 prelink 输入，并保留正确的链接选项和 `-force_load` 次序。新 XNU 原生链接规则还列有 `nonlto.o`；目标候选是否需单独传入应按实际链接命令核对，不应凭历史 filelist 推断。仅文件齐全不等于链接通过；需执行链接、预链接、符号及调用边检查。

`B:390-434` 与最终命令另有以下逐项依赖，均不在上面的 13 对象中：

| 输入 | 判断及估时 |
|---|---|
| R1 `commands.json`、`link.filelist` | **声明参数/需重建**：生成有序新 filelist、保留链接器选项与原顺序；旧文件只作迁移审计；4–8h |
| display `commands.json`、`NativeLegacyDisplay.cpp`、`EnumaLegacyDisplay.cpp`、`display-events.inc` | **转补丁/重建**：逐层还原 display 候选源及两个对象，late 处理保持完全相同；4–8h |
| display `reference/Font.h` | **声明输入**：core 已 pin UEFI 同字节字体，检查原版本与许可；0.5–1h |
| `bootprogress-full-link-20261125-r6/display/original-bindings.o`、`result.json` 358 槽 | **需重建**：分别重建 GOP bindings 和 ABI 审核输入，不与 RamBlock 同名 bindings 混用；4–8h |
| `libVerifiedRootDependencies.a` | **需重建**：固定 `UniXNU/VerifiedRoot@974f043d0c71ba2e60331483a41c6c6d35274ee3`（BSD-2-Clause-Patent）和本板签名 policy/provider 的合法输入；不得新建或泄露私钥，现有生成与来源仍须闭合；6–16h，密钥/输入不可用则阻塞 |
| `EnumaUfsOwnerQuery.o` | **需重建**：固定 `package/EnumaUfsOwnerQuery.cpp` 及许可、编译参数；2–4h |
| `libAppleKeyStoreState.a` | **需重建**：固定 `UniXNU/AppleKeyStoreState@8c70daf814aafdf4a3d35e40dde0322655fd0a83` 与 `package/EnumaKeyStoreProbe.cpp`，复现 late 与面板变体；4–8h |
| `libEnumaBootWatchdogPolicy.a` | **需重建**：固定 `package/BootWatchdogPolicy.c`、头、owner 配置与参数；2–4h |
| `libShengHidInputStandin.a` | **需重建**：固定 `UniXNU/ShengHidInput@71a40e76daeae1bb4127546f96ffa7339c7a06ff`、设备 stand-in 和 bindings/late；4–8h |
| `libArmDTPlatform.a`、`libArmCpu.a`、`libSoftwareAES.a` | **需重建**：固定各组件、SoftwareAES bindings 和配置；来源及许可见 `docs/reproducible-build-20261124.md:31-35`；6–12h |
| `libpthread_kernel.a`、`libfirehose_kernel.a`、`libcc_kext.a`、`libcorecrypto_kernel_noasm-namespaced.a`、`libmockfs_fixture.a`、`libShengPlatformPower.a` | **声明来源/需重建**：按该文 `:40-44` 固定源、工具和生成 recipe，解析 `-lfirehose_kernel` 的真实库；10–20h |
| `all-alias.exp`、`symbolsets.plist`、`version.o`、`lastkerneldataconst.o`、`lastkernelconstructor.o` | **需重建**：跟随 XNU 配置/版本生成，固定有序参数和内容，核对时间、路径与哈希；4–8h |
| `kernelcache.decompressed`、prelink 的 slide、AMFI 地址和 31 个 `--root` 参数 | **声明输入**：从固定 21H461 donor 和固定 XnuPrelink 生成/固定解压件，参数及顺序从记录转为显式配置；donor 只留本地，核其来源与摘要；3–6h |
| `.cache/bootprogress-sheng-c8f92b.git` 五 blob | **声明输入**：复用 core 已 pin 的五个文件及 `enuma-core-trace-stage` 适配，不在构建中访问旧 Git cache；首次取得来源/许可另核；1–3h |
| XNU 工作树 `sys_ulock.c` 与 `wait-owner.inc`、renderer 和 panel 临时文件 | **转补丁/重建**：固定 XNU 源与设备候选、生成的 trace 和 panel，移除旧工作树/cwd；3–6h |
| 编译器、链接器、`llvm-ar`、`llvm-objcopy`、`llvm-nm`、`llvm-objdump`、Python、host C/C++、ASan/UBSan、shell、动态库及环境 | **声明输入**：固定真实可执行文件、版本和传递依赖；记录 PATH、locale、TZ、SOURCE_DATE_EPOCH、prefix-map、实际 cwd，结合追踪补齐；4–8h |

组件版本与许可来源见 `docs/reproducible-build-20261124.md:21-45`。那是 r63 来源盘点，不证明当前 ARKV 差异均已复原；各归档要以当前候选记录重核。

### 打包材料

| 输入 | 判断及估时 |
|---|---|
| 旧 presenter-skip `boot.img` 中的 FAT、FAT 目录次序、空闲簇与时间戳 | **需重建**：按所需大小、FAT 类型、目录和文件内容及 mtools 参数新建；旧镜像仅供离线审计，不能复制重命名当原始输入；4–12h，新 FAT 的功能尚未验证 |
| `unixnu.toml` | **声明输入/生成**：从受控配置及现有 `stage_args` 生成；固定 trace/fixup、各模式参数；2–4h |
| `kernel.macho.adt` | **需重建**：固定 board/ADT 输入及生成器；先追踪 256 B random-seed 的来源并物化为明确输入、入 action key。不得把不同 seed 的 ADT 直接当字节相等；4–8h |
| `kernel.macho.trustcache` | **声明输入/生成**：固定本地 donor 的原始 trust-cache 来源、版本及合成方式；只留本地；2–4h |
| `scratch-data.img` | **声明输入/生成**：固定对应 seed 来源、生成过程和 SHA-256；Apple 派生物只留本地，不借另一设备资产；2–6h |
| shim、FD、DTB 及 mkbootimg 参数 | **声明输入/需重建**：从固定 UEFI 源、固件、板级 DTB 和官方 `bootimg` 配置复现，记录每件来源、许可、哈希及拼接；不复用旧 boot 内核片段；4–12h |
| `out/ufs-sm8250-fp-20261124-r65/device/` 与 `.../packaging/local-build.toml` | **声明配置输入**：提取真正生效的已审字段到新 profile/受控本地配置；不得提交密钥或设备标识；2–4h |

## 分步实施及验收

每步先完成对应真实输入闭包；以下具体文件名和新增节点是实施时应提供的接口。耗时粗估共 **15–36 人日**，不含构建时间、deep review、独立 verifier、外部材料及故障修复；全量 XNU/链接闭包是最大未知。所有命令在 WSL、设备仓内，下面仅创建私有验证目录，不替换仓根当前交付。历史参考只用于离线审计，不传给 buildkit 或被构建的进程。

```sh
export D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
export PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit
export RUN="$(mktemp -d "$D/out/live-migration-verify.XXXXXX")"
mkdir "$RUN/objects" "$RUN/definition" "$RUN/payload" "$RUN/bootimg"
```

1. **候选对象与基础闭包（8–20 人日）**。以 core 前态构建 enable/ARKV 变体，重建 13 个替换对象、基础 XNU 对象及每个直接库/绑定。记录每个输入的摘要和实际命令用于完整性核验，关闭 wildcard 与历史记录读取，保留所有 host fixture。计划 `live-objects` 依次输出 ARKV `kern_exec.o` 和 `video_console.o`；`link-support` 依赖这些节点，按上节方法输出本次有序对象、直接库和链接元数据的 manifest 与 bundle。验收器尚待实现：检查本次清单的替换唯一性、每项存在、manifest 摘要与实物一致、直接库和参数齐全；不得要求同名历史对象哈希一致。

   ```sh
   (cd "$RUN/objects" && python3 -B -m bk build --profile="$D/profiles/enuma" --to=link-support --cache=off)
   ```

2. **`definition`（2–5 人日）**。把完整基础对象、候选对象、直接库和 donor 接成显式节点；一次产出 native、prelink，按原顺序与参数链接并执行现有 358 槽、零 undefined、符号和调用边检查。`native.macho` 是链接输出，**不是** boot 内嵌内核；FAT 中的是 `prelink.macho`。

   ```sh
   (cd "$RUN/definition" && python3 -B -m bk build --profile="$D/profiles/enuma" --to=definition --cache=off)
   ```

3. **`payload`（1–3 人日）**。固定真实原始输入与 FAT 生成参数，从头生成五成员；逐项回读内容、目录树和 `unixnu.toml`，核对预期运行配置和所嵌入的新 prelink，不以历史 payload 字节相等为门禁。

   ```sh
   (cd "$RUN/payload" && python3 -B -m bk build --profile="$D/profiles/enuma" --to=payload --cache=off)
   ```

4. **`bootimg`（1–2 人日）**。从受控 shim、FD、DTB、参数和新 payload 组装；检查 Android v1 header、shim/DTB/FD、ramdisk 内容和预算，不以历史镜像字节相等为门禁。

   ```sh
   (cd "$RUN/bootimg" && python3 -B -m bk build --profile="$D/profiles/enuma" --to=bootimg --cache=off)
   ```

5. **全量 profile 和 R1–R4（2–4 人日）**。在 `profiles/enuma/profile.json` 的 `nodes` 中逐节点声明实际输入、工具、参数及其摘要，最后节点为 `bootimg`；更新或退役旧 inventory，并确保读取已实际迁移而非只删声明。以下是**声明层**验收：

   ```sh
   cd "$D" && python3 -B -m bk check inputs --profile=profiles/enuma/profile.json --cache=empty --deny-history
   ```

   `bk/checks.py:54-81` 在有 `nodes` 时只检查节点输入；因此不能把仍有旧路径的顶层 inventory 当作已检查闭包。按 `docs/build-system-requirements-20261202.md` 再实施两个不同绝对路径、私有 HOME、空缓存的完整构建：一次用挂载命名空间使历史位置不可见，另一次仅在**私有隔离副本**的旧路径放置可识别污染件；追踪 `open/openat/openat2`、路径查询及 `execve`，解析符号链接和工具/动态库，确认成功读取只来自声明输入、当前工作区或明确列出的运行时系统依赖，且未读取污染件。不得污染或改名真实历史目录；隔离不可用则此门禁未通过。

   buildkit 自带的以下三个检查当前只跑 fixture，不能代替真实 profile 的交付/缓存验收：

   ```sh
   python3 -B -m bk check delivery --fixture=two-rounds &&
   python3 -B -m bk check reuse --fixture=two-boards-one-pin &&
   python3 -B -m bk check cache --cases=warm-hit,leaf-change,corrupt-hit,clear-rebuild
   ```

   实施时另增加受版本管理的真实 profile 验收器：A/B 成功、C 故障后 current 仍为 B 且逐项摘要匹配；无改动 warm run 检查 `--json` 的 executed/reused；叶子输入变化只重建其后继；私有 cache 故障注入不得交付坏条目；空缓存可整编。不要在真实共享缓存中做破坏性注入。

6. **变体与空间回收门禁（1–2 人日）**。保持同一机制，通过分别固定的 profile 数据表达 off、PC-only、reset、ARKV 四种合法输入；不能假定现有 `bk` 有运行时参数切换。分别核对各变体的配置、符号、调用边及实际打包内容；历史 off、PC-only、ARKV 结果只供离线审计。当前找到的 reset 参考是较早的 DS-only 构建 `out/enuma-data-store-first-install-20261201-reset1/`，它不含后加的 PC，**不是当前 reset 代码的等价基线**；应按当前 reset 语义检查，不以旧件替代。参数规则的现有测试也需保留：

   ```sh
   cd "$D" && python3 -B scripts/tests/test_enuma_data_store.py -v && python3 -B scripts/tests/test_enuma_data_ark_metadata.py -v
   ```

   `--deny-history=0`、真实隔离、等价性、R1–R4 及独立复跑全部满足后，才可重新盘点可能不再被消费的历史文件；证据、唯一源码、当前交付和已消耗 claim 仍需保留。另行出只读清单，删除须符合授权；超过 50 文件由用户手动执行。不能把 322.7 GiB 直接当释放量。

## 等价性与风险判据

- **功能目标**：历史对象由较早源码编出，源码已演进；不要求新旧对象、native、prelink、payload 或 boot 哈希一致。新产物仍须记录摘要并与其 manifest 对上，作为自身完整性检查。
- **链接顺序/配置**：审计历史 990 个基础对象的缺失、路径映射及明显未生效的宏；同名不同哈希只统计数量。核对 13 个候选替换、当前变体对象、真实编译参数、链接器选项、直接库和 force-load 顺序；链接和预链接必须真实成功，不能仅凭对象名或符号名相同宣称等价。donor、root、slide、AMFI 地址及最终可加载内容须核对。
- **FAT/boot**：核对完整五成员、文件树、大小、boot header、shim/FD/DTB、嵌入 payload 与参数；新 FAT 的布局或时间戳不同无需逐字节解释，但不得忽略运行时消费的内容。
- **随机 ADT**：真实生成如需新随机值，必须纳入缓存键或禁用该节点缓存；不得擅自固定生产随机种子。
- **等价判定**：主机检查及适用审查完成后，还须在另获当轮授权后进行一次上机验证并记录实际观察；未经上机不得声称运行时功能等价。本方案不操作设备。
- **高风险边界**：UFS/store 源中存在 DMA、传输锁和窗口语义，live display 有并发与启动钩子。迁移应保持既有候选的目标行为，不扩大开关、owner binding 或持久化主张；实际触及相关代码/接线须有具体任务 brief 和 `deep_reviewer` 审查。core PASS、旧设备观察及本方案均不能替代最终候选审查。

建议独立 `verifier` 在实现完成后复跑步骤 1–6、检查实际文件访问和三个 fixture，再核验完整 profile 的真实 R1–R4；此前状态仍为 `self-checked`。

## 990 个旧 XNU 对象的复核（2026-12-02）

状态：`self-checked`。本轮只读已有源码、Makefile 和对象，未构建、未接设备。**990 项都是历史 XNU 构建树内的对象，且现存历史 Makefile 对 990 项均有对应生成规则；这不等于已证明干净 `make build` 能重建相同字节，也不等于只剩 13 个对象和三个节点需要迁移。** XNU pin 为 `d8b80295118ef25ac3a784134bcf95cd8e88109f`。本次核对的 `out/data-arkv-rebuild-20261201-on1/link.filelist` 有 1,008 行、SHA-256 为 `bd9aa3ea59093fa7da7da6620bf76fe4460524093f7074f85758ce7a253b663a`；按 `/tree/build/xnu/ios-obj/` 分出 990 行，其原始路径目前均可读取。其余 18 行是上文 13 个旧候选替换对象和 5 个本轮对象；13 项及行号以“旧清单以外的链接与编译输入”表为准。

### 随机样本与来源

按 filelist 顺序组成 990 项，用 Python `random.Random(20261202).sample(items, 30)` 无放回抽样，再按原行号排序。30 项均有历史 Makefile 的对象生成规则；中断构建生成的 Makefile 对这 30 项也有相同规则。下表中的路径是规则依赖，源路径相对 XNU 根；`生成`表示先由构建过程产生的源码，并非候选对象。**这 30 项在两棵对照输出树中均未生成，因此没有同名同哈希样本。**

| filelist 行 | 对象 | 规则的源或生成输入 |
|---:|---|---|
| 9 | `kdp_udp.o` | `osfmk/kdp/kdp_udp.c` |
| 12 | `out_buffer.o` | `osfmk/kdp/output_stages/out_buffer.c` |
| 38 | `mach_debug.o` | `osfmk/ipc/mach_debug.c` |
| 72 | `exclaves_upcalls.o` | `osfmk/kern/exclaves_upcalls.c` |
| 80 | `ipc_misc.o` | `osfmk/kern/ipc_misc.c` |
| 139 | `remote_time.o` | `osfmk/kern/remote_time.c` |
| 158 | `memory_entry_server.o` | 生成 `mach/memory_entry_server.c` |
| 163 | `corpse.o` | `osfmk/corpses/corpse.c` |
| 175 | `telemetry_notification_user.o` | 生成 `mach/telemetry_notification_user.c` |
| 247 | `ccdrbg_nisthmac.o` | `osfmk/corecrypto/ccdrbg_nisthmac.c` |
| 248 | `ccdigest_init.o` | `osfmk/corecrypto/ccdigest_init.c` |
| 314 | `pal_routines.o` | `osfmk/arm/pal_routines.c` |
| 323 | `status_shared.o` | `osfmk/arm/status_shared.c` |
| 324 | `commpage.o` | `osfmk/arm/commpage/commpage.c` |
| 347 | `dtrace_ptss.o` | `bsd/dev/dtrace/dtrace_ptss.c` |
| 386 | `vfs_xattr.o` | `bsd/vfs/vfs_xattr.c` |
| 491 | `tcp_sack.o` | `bsd/netinet/tcp_sack.c` |
| 524 | `esp_chachapoly.o` | `bsd/netinet6/esp_chachapoly.c` |
| 566 | `init_sysent.o` | 生成 `init_sysent.c` |
| 579 | `kern_debug.o` | `bsd/kern/kern_debug.c` |
| 583 | `kern_event.o` | `bsd/kern/kern_event.c` |
| 636 | `sys_persona.o` | `bsd/kern/sys_persona.c` |
| 683 | `kern_ecc.o` | `bsd/kern/kern_ecc.c` |
| 695 | `bind_vnops.o` | `bsd/miscfs/bindfs/bind_vnops.c` |
| 705 | `netns.o` | `bsd/skywalk/namespace/netns.c` |
| 717 | `cuckoo_hashtable_test.o` | `bsd/skywalk/lib/cuckoo_hashtable_test.c` |
| 762 | `nx_netif_filter_native.o` | `bsd/skywalk/nexus/netif/nx_netif_filter_native.c` |
| 890 | `IODMACommand.iig.cpo` | 生成 `DriverKit/IODMACommand.iig.cpp` |
| 913 | `IOCommandQueue.cpo` | `iokit/Kernel/IOCommandQueue.cpp` |
| 941 | `Tests.cpo` | `iokit/Tests/Tests.cpp` |

26 个直接源在当前干净 series 树和当前历史源码树中逐字节相同；其中 24 个与 pin 的 Git blob 相同，`commpage.c` 和 `bind_vnops.c` 与原始 pin 不同、两棵当前树相同。series 已修改源码，因此“标准 make 规则”不能理解为“未打补丁的原版 XNU”。当前历史源码树的文件可在对象构建后变化，上述源比较不单独证明历史对象当时的全部输入。其余四个样本使用构建生成源，规则可见于对应 `DEVELOPMENT/Makefile`。

### 现存对象逐项覆盖及差异

下表把 990 条逐项映射到各 `ios-obj`，同时按整个该目录树的 `.o`/`.cpo` 基名搜索；同名项比较 SHA-256。它是**现存不完整树的覆盖率，不是完整干净构建的成功率**。

| 输出树 | 同名且同哈希 | 同名但哈希不同 | 无同名对象 |
|---|---:|---:|---:|
| `out/clean-xnu-20261202/tree/build/xnu/ios-obj/` | 0 | 0 | 990 |
| `out/headers-20261202/experiment/build/ios-obj/` | 1 | 63 | 926 |

干净树仅做源码、fakeroot 与头准备，不是完整对象构建；中断树来自复制的历史源码和 fakeroot，并非干净 series 树。中断构建的 Makefile 当前覆盖 900 项规则，另外 90 项对应的 Makefile 当时未生成；历史树的 990 项规则均存在。唯一整对象相等的是行 301 `osfmk/DEVELOPMENT/iofilter.o`，SHA-256 `b33f76ece5cbfcc26e38488e977fe0ec0d93be3496055726db78be30c0d84819`。现存的 64 个同名项均在相同相对路径，没有在其他路径发现同名同哈希的额外匹配。

上述 63 个同名不同哈希仅作数量记录，不列为异常，也不据此推断差异的具体原因。

- `copyio.o` 和 `arm_init.o` 的旧中断实验对象均未见 PAN 指令，历史对象分别有 24 和 3 条（2026-12-03 使用 `/usr/bin/llvm-objdump -d --mattr=+pan` 自检）；实验中 `copyio.o.json`、`arm_init.o.json` 的参数均没有 `XNU_NATIVE_PAN`，`copyio.o.json` 也没有 `-march=armv8.1-a`。`configs/enuma_defconfig:8` 选中 `CONFIG_XNU_NATIVE_PAN=y`；固定 UniXNU 的 `scripts/build-xnu-4k-baseline.sh:573-585` 传入该宏及 `copyio.o` 的架构参数，而旧实验直接运行的 make 与正式 wrapper 并不等同。实验源码 `pexpert/pexpert/arm64/BCM2837.h:22-25` 按该宏定义 `__ARM_PAN_AVAILABLE__`，`copyio.c:90-105` 使用它控制 PAN 指令。此证据只证明旧实验的配置遗漏，不证明新一轮发生同样问题，也不单独证明历史对象编译时源码内容。
- `osfmk`、`bsd`、`iokit`、`security` 四份生成 Makefile 的 `CONFIG_DEFINES` 逐项相同，但它不包含全部命令行 `CFLAGS_EXTRA` 和单对象选项。其余不同对象的具体根因尚未逐项确认，不能推断优化级别、所有宏或代码均相同。

### 后续完整对照命令（未执行）

此前的全量尝试在约 1,943.8 秒时被 SIGTERM 中断，并无成功的完整构建耗时。要取得完整覆盖率，需在 WSL root 使用新的私有输出目录，从固定输入重新跑完整构建并保留 exit status、编译命令和对象；不要复用或重写上述两棵实验树。下面是官方驱动入口，内部执行 `make build`，不是已经验证成功的免准备配方；先准备所需固定源码、组件归档、工具链和本地 donor，禁止将私有材料提交或上传：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
U=/mnt/d/Code/PortingiOS/UniXNU
S=/mnt/d/Code/PortingiOS/enuma/UniXNU-sm8250-common
O="$D/out/live-xnu-full-verify-20261202"
test ! -e "$O" &&
test "$(git -C "$U" rev-parse HEAD)" = 693f5d9cae8a408dd18b39f3f9fdc4228c934241 &&
test "$(git -C "$S" rev-parse HEAD)" = 166235ec2480ff0992627b7aafa15c65ce6b4efa &&
(
  cd "$U" &&
  ./unixnu defconfig enuma_defconfig -D "$D" --out "$O" \
    --local-module "soc:sm8250=$S" &&
  ./unixnu build kernel -D "$D" --out "$O" -j 8 \
    --local-module "soc:sm8250=$S"
)
```

若缺少固定输入或发生构建错误，停在首个阻塞；不要把已生成的部分对象称作完整成功。即使 `make build` 成功，也须逐项核对历史 990 项的覆盖与路径、对应配置和参数，另统计同路径但哈希不同的数量，再验证新生成的 13 个替换对象与全部直接链接输入。

2026-12-03 本轮干净输出 `out/live-fullbuild-20261203/` 的 `defconfig` 退出 0、`build kernel` 退出 1。首个阻塞是 `pfvar.h:148` 的无消息 `#error` 导致本机 `unifdef-2.10` 在头安装阶段解析失败；`kernel-bootstrap.log:1-2` 和 `makedefs/MakeInc.rule:89-92` 给出实际失败路径。本轮尚未开始目标对象编译，完整记录见 [live-fullbuild-20261203.md](live-fullbuild-20261203.md)。

按本轮输出审计，历史 1,008 个链接对象全部尚未生成：990 个基础对象、13 个旧候选替换对象及 5 个候选变体对象；完整缺失清单在 `out/live-fullbuild-20261203/link-comparison.tsv`，其中 990 个基础对象可用下方命令复核。未发现异路径同名候选，但因目标对象为 0，**路径映射尚无法判定**；同名不同哈希为 0 对亦只因为没有可比对象。输出中的 14 个对象仅是宿主工具，不是目标内核对象。当前 defconfig 选中 PAN，但本轮对象及实际目标编译参数不存在，**宏是否生效尚无法判定**；上文 PAN 缺失仅属于旧中断实验。链接、预链接及直接库尚未验证，因此当前构建不能支撑目标链接。以上为 `self-checked`，不将未生成归因于源码或规则缺失。

以下只读命令在取得本轮 `ios-obj` 路径后，打印无同名对象清单、异路径同名候选及同路径哈希数量。异路径同名只是候选，须核对组件、生成规则和编译输入，不能自动认定映射成功；改名对象也须人工查规则。它不运行构建、不检查宏、不验证 13 个替换对象或直接库。

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
export NEW_ROOT=/absolute/path/to/this/build/tree/build/xnu/ios-obj
python3 -B - <<'PY'
from collections import Counter, defaultdict
from pathlib import Path
import hashlib, os

marker = "/tree/build/xnu/ios-obj/"
lines = Path("out/data-arkv-rebuild-20261201-on1/link.filelist").read_text().splitlines()
old = [(i, Path(s), s.split(marker, 1)[1])
       for i, s in enumerate(lines, 1) if marker in s]
assert len(lines) == 1008 and len(old) == 990
root = Path(os.environ["NEW_ROOT"]).resolve(strict=True)
assert root.is_dir()
by_name = defaultdict(list)
for p in root.rglob("*"):
    if p.is_file() and p.suffix in (".o", ".cpo"):
        by_name[p.name].append(p.relative_to(root).as_posix())
def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.digest()
counts = Counter()
for number, original, relative in old:
    if not original.is_file():
        raise FileNotFoundError(f"historical audit input missing: {original}")
    target = root / relative
    if target.is_file():
        counts["same_hash" if digest(original) == digest(target) else "different_hash"] += 1
    elif by_name[original.name]:
        counts["path_candidates"] += 1
        print("PATH_CANDIDATE", number, relative, sorted(by_name[original.name]))
    else:
        counts["missing_same_name"] += 1
        print("MISSING", number, relative)
print("COUNTS", {k: counts[k] for k in
      ("missing_same_name", "path_candidates", "same_hash", "different_hash")})
PY
```

宏核对另读本轮 `configs/enuma_defconfig`、实际 `copyio.o.json` / `arm_init.o.json` 和 wrapper 参数，并用 `llvm-objdump -d --mattr=+pan` 对本轮两对象反汇编。若预期启用却无对应指令，先确认当前源码确有受宏控制的指令路径，再核查实际配置和编译参数；反汇编器不启用 PAN 解码不能作为缺失证据。

### 修正工时（有条件，单人工程日）

以下按每天 8 小时估算，均不含构建等待、审查等待或未知阻塞；以完整构建的对象覆盖、宏配置和 13 项前态可取得为条件。旧对象哈希不同不影响该条件。

| 工作 | 估计 |
|---|---:|
| 990 个参考对象：接入独立 XNU build，核对缺失、路径、配置与输入 | 2–6 日 |
| 13 个旧候选对象：固定前态、转补丁、重编及比较 | 3–10 日 |
| 从本次构建和候选对象生成有序清单及输入 manifest | 0.5–1 日 |
| native 链接及 `definition`/prelink 节点 | 2–4 日 |
| payload 节点与 FAT 重建 | 1–3 日 |
| bootimg 节点与回读 | 0.5–1.5 日 |
| 5 个本轮对象、直接库/绑定、输入闭包、变体及真实 R1–R4 验收 | 4–9 日 |
| 合计 | **13–34.5 日** |

若对象覆盖与输入闭包的前提成立，990 项应作为一次构建集成而非 990 次独立迁移；但 13 项并不包含 UFS/RamBlock 归档、display bindings、其他 force-load 库、ADT/FAT 及验收。旧中断构建的 PAN 证据表明实际宏配置仍须核对；完整构建结果和最终链接尚未取得，不能据此压缩估时或承诺功能等价。
