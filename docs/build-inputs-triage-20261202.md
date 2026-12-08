# enuma 历史构建输入分诊（2026-12-02）

状态：`self-checked`，仅清单与源码静态分析；未构建、未接设备、未变更历史产物。设备仓基线 `f1e8f030dd22b1e69df5d20f10c7e86cbbb3f33c`；检查实现为本地 buildkit `2798002d651d2072a694da7fd17ff6f7901baca8`；UniXNU 工作区 HEAD `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本地 `origin/HEAD` 为 `47657585ad2b357de7d544e7bd94057d0cef6c13`，本次不升级活动 pin。

2026-12-08 补充（`self-checked`）：当前节点图的 `store-ufs` 和 `store-ramblock` 分别重新构建归档；本表的旧归档和 `boot.img` 保留作历史对照。旧 `live.py` 用旧 boot 摘要对照，但仍实际读取旧 RamBlock 归档和 `commands.json`，不能声称旧流程不再依赖历史输入。buildkit 对节点图只检查节点输入，不展开顶层历史 inventory，故节点声明检查的历史路径计数不覆盖旧流程或未声明的间接读取。

## 口径与六类分诊

以 `profiles/enuma/profile.json` 和其 pin 的 `inputs/enuma-legacy/inventory.json` 为输入，按 buildkit `bk/checks.py:62-103` 将声明路径相对 profile root 归一化、按绝对路径去重，凡路径任一 `out` 分量的下一分量不是 `current` 则计入。清单 520 条，profile 另声明的文件有重复；共 433 个历史文件、179,649,101 字节。字节数是清单记录值，不是本次重新读取各文件的大小。清单自身及非历史文件不计入；已有盘点只覆盖 r64 捕获闭包与 live.py 部分直接输入，不是完整构建闭包。

| 类别 | 条数 | 字节 | 主要消费者 | 建议及理由 |
|---|---:|---:|---|---|
| source-copy | 25 | 407,130 | `candidates/enuma-data-store-20261201/live.py` | 对 20 个 keystore 面板源码和 5 个 RamBlock 变体，与固定源码比对后转为补丁或引用固定源码；若确认该候选已不再使用，可退役其整个候选。历史副本不能直接充当新构建输入，不能仅以路径相同认定语义相同。 |
| generated-header | 345 | 3,696,979 | `scripts/rebuild-sheng-ufs-r64.py:validate_inputs` | 在本次隔离构建生成或导出 XNU `ios-obj` 头。该类按构建输出路径归类，包括复制导出的源头，不宣称 345 个都由代码生成器生成。 |
| object/archive | 4 | 1,912,160 | `live.py` | 重编及重新归档；不能把旧目标或库当源码输入。`video_console.o` 当前还用作比较基准，只有重建并拆分比较阶段后才能降为证据。 |
| compile-record | 2 | 200,793 | `live.py` | 先用新构建计划生成命令和文件清单，再把旧记录降为证据；旧脚本实际解析这两个记录，单纯从 profile 删除并不能消除运行依赖。 |
| reference-image | 1 | 169,951,232 | `live.py` | 把旧 boot 的摘要、大小和观察结果保留为本地证据；新镜像由固定原始输入组装。当前 disabled 比较仍读旧镜像，不可在替换比较机制前宣称它不是运行输入。Apple 派生产物不得入库。 |
| other | 56 | 3,480,807 | `scripts/rebuild-sheng-ufs-r64.py:validate_inputs` | 54 个 `.cache/xnu-work` 源码头从固定 XNU 源及补丁准备；1 个 fakeroot 头从正确的准备步骤生成或供应；1 个 `kasan-blacklist-arm64` 编译配置从固定配置准备。逐项核对来源与哈希，不应统称生成头。 |
| **合计** | **433** | **179,649,101** | | 按路径去重，不代表全量运行时闭包。 |

345 个头分布：`EXPORT_HDRS/osfmk` 152、`bsd` 129、`libkern` 42、`pexpert` 8、`san` 1，另有 `DEVELOPMENT_ARM64_BCM2837/iokit` 13。上述目录表示 `build/xnu/ios-obj/` 下的相对路径。

### 逐条分类复算

以下只读命令从固定清单逐行输出全部 433 项的类别、字节、原声明路径和消费者；不读取历史产物、不创建文件。分类使用 inventory 的 `kind`，并保留最早的 inventory 条目元数据，profile 中重复声明不覆盖消费者。路径、哈希、来源仍以 inventory 为准；此规则对每条路径确定唯一类别，并检查六类数量和总字节，避免在第二份清单手抄 433 个路径造成漂移。

在设备仓 WSL 目录运行：

```sh
python3 -B - <<'PY'
import collections, json, os
from pathlib import Path

root = Path.cwd()
profile = json.loads((root / "profiles/enuma/profile.json").read_text())
inventory = json.loads((root / "inputs/enuma-legacy/inventory.json").read_text())
entries = {}
for item in inventory["inputs"] + [x for x in profile["inputs"] if "path" in x]:
    path = Path(os.path.abspath(root / item["path"]))
    entries.setdefault(path, item)

def category(path, item):
    p = path.as_posix()
    if item.get("kind") == "source-copy":
        return "source-copy"
    if "/tree/build/xnu/ios-obj/" in p and p.endswith(".h"):
        return "generated-header"
    if p.endswith((".o", ".a")):
        return "object/archive"
    if p.endswith(("commands.json", "result.json", "link.filelist", "compile-command.json")):
        return "compile-record"
    if p.endswith((".img", ".macho")):
        return "reference-image"
    return "other"

counts, total, rows = collections.Counter(), 0, []
for path, item in entries.items():
    parts = path.parts
    if not any(part == "out" and i + 1 < len(parts) and parts[i+1] != "current"
               for i, part in enumerate(parts)):
        continue
    kind = category(path, item)
    counts[kind] += 1
    total += item["bytes"]
    rows.append((kind, item["path"], item["bytes"], item.get("consumer", [])))
assert counts == {"source-copy": 25, "generated-header": 345,
                  "object/archive": 4, "compile-record": 2,
                  "reference-image": 1, "other": 56}
assert len(rows) == 433 and total == 179649101
for kind, path, size, consumers in sorted(rows):
    print(f"{kind}\t{size}\t{path}\t{', '.join(consumers)}")
PY
```

该命令在给定快照下分类，不能代替 buildkit 的 pin 校验；归一化方法与该快照的 `--deny-history` 一致，不解析 symlink。消费者为清单的声明，未声称已找齐脚本的间接消费者。

## 必须重建或重新准备的范围

如果保留当前候选功能并禁止引用旧输出，至少要重新准备 345 个构建树头，以及重建以下四个对象/归档；不是只重编 ShengUfs 一个文件：

| 历史路径 | 字节 | 本次构建所需工作 |
|---|---:|---|
| `out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a` | 526,528 | 固定 r64 源码及补丁，重编 NativeUfs 并以确定性 `llvm-ar` 建库。`scripts/rebuild-sheng-ufs-r64.py` 虽已重编，却仍依赖历史 cwd、头和 pin，不能直接作为隔离构建的证明。 |
| `out/ufs-sm8250-launchd-data-20261119-r1/self-check/libRamBlock.a` | 305,832 | 固定 RamBlock 源码与板级差异，重新编译及归档，并重新生成链接绑定；不能沿用旧库。 |
| `out/keystore-panel-20261127-r1/kern_exec.o` | 607,816 | 固定 XNU 源及候选补丁，按本次配置重编；`live.py` 当前还读取旧源码及编译命令。 |
| `out/bootprogress-lsw-exact-20261201-c/video_console.o` | 471,984 | 固定对应源码及候选差异重新编译；新构建输出应替代旧对象，旧哈希仅作对照。 |

先准备固定 UniXNU 基座 `693f5d9...`、实际 XNU 源 revision、所选组件及设备配置/补丁；执行 XNU 工作树准备、fakeroot 与头文件导出/配置生成，再编译各对象、生成库与链接清单、链接 native/prelink，最后由固定固件、DTB、配置及载荷原始输入重新组包。`scripts/build-kernel-local.sh:12` 是现有 `unixnu build kernel` 入口，不是证明此隔离流程已具备的适配器。还须闭合其他对象、旧 `prelink.macho`、原始 payload 内容、间接脚本与工具；当前清单不能估算完整编译单元数或构建耗时。

已观察的工具需求：WSL/Linux、Python 3、固定 clang-24 和 `llvm-ar`（路径及哈希见 `candidates/shengufs-r64-source-20261129/input-pins.json`）、XNU/UniXNU 构建工具链及链接/预链接工具；现有打包还调用 `mcopy`、`llvm-nm`、`llvm-objdump` 与 UEFI `mkbootimg.py`（`candidates/bootprogress-live-banner-20261128/build.py`）。具体 XNU 源 revision、全部工具版本/依赖、fakeroot 头来源和干净生成步骤仍须闭合，不能由当前清单推定已可复现。

## 可立即降级的声明与前置条件

目标是分离构建输入和验证证据，而不是隐藏实际依赖。下列三个路径可立即规划为证据，但必须先改写或退役相关候选，再从 profile **及其被 pin 的 inventory** 移除相应输入声明并重算 inventory pin；本轮只分析，不执行修改。

| 路径 | 当前作用 | 降级方式 |
|---|---|---|
| `out/bootprogress-lsw-exact-20261201-c/boot.img` | `live.py:345` 比较新 disabled boot 的哈希；下游 banner 脚本还会从另一历史 boot 提取载荷。 | 新组包不再读取旧 boot，比较单独使用已记录 SHA-256 和字节数；保留本地参考镜像，不能把哈希当可重建的镜像内容。 |
| `out/keystore-panel-20261127-r1/commands.json` | `live.py:279` 解析 `compile-kern_exec.o` 编译命令。 | 将实际命令由固定配置/本次工具链生成；旧命令 JSON 改为离线审计证据，不进入构建解析。 |
| `out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/result.json` | `live.py:293-301` 校验并解析 RamBlock 编译命令。 | 由新的 RamBlock 构建节点生成命令；旧结果保留为证据，不作为新构建输入。 |

下游 banner 还读取未列入这 433 项的 `commands.json`、`link.filelist`、`prelink.macho` 和历史 `boot.img`（见 `build.py:45-60,391-434,459`）。它们也要完成同类迁移，但不得计入本表；仅编辑当前 profile 即使使声明检查通过，也不证明实际构建隔离。

## 执行顺序

1. 明确保留的候选及行为，逐条追踪 live/banner/packaging 的间接依赖、XNU 源 revision、工具链与外部原始输入；不需要的候选才可另行决定退役，不删除历史证据。
2. 将候选源码变化整理成相对固定源的补丁；固定源码、配置和工具后，准备 XNU 工作树、fakeroot、导出头及 sanitizer 配置。
3. 在新输出目录生成编译命令、重建四类对象/归档并完成全部链接与预链接；由原始输入组装 payload/boot，取消历史产物与编译记录的实际读取，再将旧摘要和记录移至证据。
4. 重建 profile/inventory 的完整输入闭包并刷新 pin，运行 `bk check inputs --profile=profiles/enuma/profile.json --deny-history`；此检查只验证声明，不证明实际读取已隔离。再按 `docs/build-system-requirements-20261202.md` 做空缓存与污染旧件两轮隔离构建、对照既有镜像及已声明的非确定项；独立 verifier 复跑后才可提升验证状态。

本次未改变 profile 的 `blocked` 状态，也未将建议认定为已实现；未进行设备操作或镜像构建。
