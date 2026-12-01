# enuma 构建重构逐步实施与验证（2026-12-01）

状态：执行计划，`self-checked`；本轮未实施、未构建、未接设备。本文细化 `docs/build-refactor-plan-20261201.md` 与 `docs/build-system-design-20261201.md`，不改变其闭包、安全或设备授权门禁。下面的步骤编号只表示构建重构，不是设备 bring-up 阶段。

## 总原则

1. 先搬家、不改命令及行为；再逐条改变依赖或启用缓存。每步一个独立提交，变更与对应 `porting.toml` findings/evidence 同提交；每次断一条历史依赖也算单独一步、单独提交。
2. 每步重建受影响目标并对照步骤 0 的同目标金标准；下文没有例外的步骤同样适用通用门禁。先保留原始哈希和差异，再判定逐字节一致或经证明的语义一致；不得把语义一致称为字节一致。
3. 不改 `scripts/package.sh` 和官方 `unixnu release` 的通用语义，不改只读 `UniXNU/`；设备侧入口不是官方 release 的替代。调用官方工具前核实固定 revision 的真实接口。
4. 不删除历史脚本、产物或缓存，不访问、修改、删除或重放 claim；现有旧 `out/` 仅在迁移初期按当前脚本原样使用，最终不得作为新构建的源码、对象、链接清单、prelink、payload 或 boot 输入。
5. 步骤开始及长构建后检查上游 HEAD，记录实际 pin，不自动切换；记录工作树状态、工具及影响输出的环境。所有新构建目录必须事先确认不存在，不覆盖任何既有产物。
6. 触及启动链、驱动初始化、DMA/IOMMU、锁或并发的**实质代码行为变化**需另有明确 brief 和 `deep_reviewer`；文本搬迁也须核对完整 diff 和调用点，不能凭“重构”排除风险。构建或比较成功不授权部署。

**产物布局决定**：交付目录为 `out/<target>-<时间戳>/`，每次新建、不覆盖；如需指针，在 `out/<target>/latest.json` 记录本次目录名。缓存使用 `out/build-cache/objects/sha256/<digest>` 和 `out/build-cache/actions/<action-key>/manifest.json`，跨 target 共享。历史放在 `out/_archive/`，只读、不参与构建、不被配方引用。交付目录不复制中间件文件，只以 `intermediates.json` 记录各节点输出的哈希，便于按 target 追溯。不采用 Soong 式每个 target 独立 out 树且中间件在树内的形态，因为跨 target 的共同节点会白算一遍。

### 统一判据与回退

- **字节一致**：目标输出 boot、payload、ADT、prelink 原始大小及 SHA-256 均相同，boot header 和完整 FAT 路径/类型/大小/逐成员 SHA-256 相同；相关符号、实际链接调用点、trust、policy、boot-args、根匹配和预算检查相同。
- **有条件语义一致**：原始哈希不同，但只存在下方事先声明的可定位随机 seed 或无安全影响的时间戳差异，逐一给出来源、位置、原始摘要、精确归一化方法和差异如何传播到容器的证据；其余全部字节、身份及调用点一致。保留原始输出、原始 hash 和完整报告；无法证明传播闭合即失败。固定 seed 的 UUID 不得归一化。
- **失败**：构建、比较、检查任一非零，或无完整差异证据；保留日志和产物，停止进入下一步。未提交的变更由实施者在确认无他人改动后定点撤销；已提交步骤使用 `git revert <该步提交>`，检查状态和 diff，不用 reset/clean，不动产物。回退后重跑受影响目标与同一比较，不能只凭 revert 成功声称恢复。
- 本文未来命令中 `$REPO` 为 WSL 下本设备仓绝对路径，`$CORE` 为固定 `UniXNU` 检出，`$RUN` 为 `out/` 下**本次不存在的唯一目录名**。每次先检查目录不存在；命令里带 `<...>` 的内容必须按步骤 0 的实际清单填写，绝不是可直接运行的字面参数。Apple 派生文件仅留本机 `out/`。

## 步骤 0：建立金标准（不写代码）

**选择并冻结三条路径。** `restore-baseline` 目前只是未来目标名，不是现有脚本：先用当前 `board.toml` 的 restore 配置和 `scripts/package.sh` 作为候选，记录完整实际选项、输入身份及产生的实际路径；它包含 `native-ufs-observe-reuse=1` 和 r64 archive，不能冒称纯净新入口。第二条选 `candidates/ufs-media-panel-20261130/build.py` 的既有 native UFS 诊断候选；第三条选 `candidates/data-ark-20261201/build.py` 的 on=1，off=0 另存对照以便后续检验开关。任一当前命令缺依赖、无法在不覆盖旧产物下构建，记录首个错误并停止该目标，不用历史成品假装新金标准。

在确认 WSL 环境、输入、运行权限和空目录后，参考以下**现有接口**各运行一次；`package.sh` 的 `--out` 布局以固定版本实际结果确认，并以官方 verify 成功为前提。它可能执行的 deps/preflight 带网络或工作树副作用，先核对所有脚本、输入及写入位置；只在固定依赖已满足时使用 `--no-deps`，不能因此跳过其他检查：

```sh
# 工作目录：设备仓根；下面四个 out 名均为新目录，先逐个 test。
set -e
test ! -e out/refactor-gold-restore &&
test ! -e out/refactor-gold-ufs &&
test ! -e out/refactor-gold-ark-on &&
test ! -e out/refactor-gold-ark-off
scripts/package.sh --no-deps --os ipados-17.7.11-21H461 --out "$REPO/out/refactor-gold-restore"
python3.11 -B candidates/ufs-media-panel-20261130/build.py "$REPO/out/refactor-gold-ufs"
python3.11 -B candidates/data-ark-20261201/build.py "$REPO/out/refactor-gold-ark-on" 1
python3.11 -B candidates/data-ark-20261201/build.py "$REPO/out/refactor-gold-ark-off" 0
python3.11 -B scripts/tests/test_enuma_data_ark_writer.py
python3.11 -B scripts/tests/test_enuma_data_ark_metadata.py
```

把各命令的 exit、耗时、完整 argv/cwd、设备仓与各上游 commit/脏状态、工具版本/hash、固定输入与环境记入 `docs/build-refactor-gold-20261201.md`；只提交公开的完整 hash、大小、清单及无敏感数据的报告，不提交镜像、Apple 派生物、私钥或设备标识。标明可能敏感的本机路径只留本地。每个目标记录：

- boot 的完整 SHA-256、字节数、header 版本及所有字段、组件位置/长度及分区预算；prelink、payload、ADT 各自完整 SHA-256 和大小，最终嵌入副本与独立输出交叉验证。ADT 种子只记录安全摘要及长度、位置，不公开原随机字节。
- 完整 FAT 递归路径、目录/文件类型、每文件大小与 SHA-256（包括 `unixnu.toml`、kernel、ADT、trust、seed 和其他所有成员），不依赖候选脚本内固定的五成员列表；记录 boot-args、root matching、trust/policy 及固定 seed 的编码/逻辑 hash 和 UUID。
- native/prelink 组成、关键符号/实际调用点及 undefined imports；DataArk on=1/off=0 的 `_load_init_program` 调用数分别 1/0 和面板调用点。记录 r64/祖先链、补丁、宏、生成头和 link 输入清单。

取证应复用固定基座 Android boot 解析及现有 `scripts/build-enuma-r22-memory-window.py` 的 `fat_tree`/`read_member`，先检查其接口、递归覆盖与边界，再用 `sha256sum`/`stat` 和 `mtools` 交叉核验；header 不能只用文件前若干字节的散列替代字段解析。步骤 0 不新增比较代码：如果现有工具无法完整提取/解析，记录缺口，先完成下面步骤 1 的比较器，再**只用已保存的步骤 0 产物**补齐金标准，未补齐前不得声称金标准完成或进入迁移。金标准各目标若只构建一次，不能据此断言可复现；有非确定差异时，额外用不同的新目录重复一次并记录原因。

**金标准保存 schema**：每个目标在对应 `out/refactor-gold-{restore,ufs,ark-on,ark-off}/gold.json` 保存 UTF-8 JSON；完整本机日志为同目录 `build.log`，只读原件及其他证据路径记录在该 JSON。`docs/build-refactor-gold-20261201.md` 是经脱敏、可提交的汇总和该 schema 版本说明；JSON 和日志留在本机 `out/`，先确认输出目录和日志写入方式不会干扰构建。每份 JSON 均包含以下必填字段，数组保留实际顺序，SHA-256 均为 64 位小写十六进制：

```json
{
  "schema_version": 1, "target": "ark-on",
  "build": {"argv": ["实际参数"], "cwd": "本机路径", "exit_code": 0, "elapsed_seconds": 0},
  "revisions": [{"repository": "名称", "commit": "完整提交号", "dirty": false}],
  "tools": [{"name": "名称", "version": "版本", "sha256": "完整摘要"}],
  "environment": {"记录项": "实际值"},
  "inputs": [{"name": "名称", "path": "本机路径", "size": 0, "sha256": "完整摘要"}],
  "artifacts": {"boot": {"path": "本机路径", "size": 0, "sha256": "完整摘要"},
    "payload": {"path": "本机路径", "size": 0, "sha256": "完整摘要"},
    "adt": {"path": "本机路径", "size": 0, "sha256": "完整摘要"},
    "prelink": {"path": "本机路径", "size": 0, "sha256": "完整摘要"}},
  "boot_header": {"version": 0, "fields": {}, "components": [], "partition_budget_bytes": 0},
  "fat_members": [{"path": "完整路径", "type": "file", "size": 0, "sha256": "完整摘要"}],
  "identity": {"boot_args": "实际值", "root_matching": {}, "trust": {}, "policy": {},
    "fixed_seed": {}, "adt_random_seed": {"offset": 0, "length": 0, "sha256": "完整摘要"}},
  "link": {"inputs": [], "patches": [], "macros": [], "symbols": [], "call_sites": [], "undefined_imports": []},
  "evidence": {"build_log": "本机路径", "verification_logs": [], "nondeterminism": []}
}
```

示例中的零和文字均为占位；目录成员的 `size`/`sha256` 为 `null`，文件成员必须填写。`boot_header.fields` 保存实际版本的全部字段，`components` 保存名称、偏移、长度及摘要；各嵌套身份对象须含实际路径/值及摘要，绝不含随机种子明文。`link` 须能表达 DataArk on/off 调用点数、生成头、祖先源码和许可；不存在的字段记 `null` 并说明原因，不用空对象掩盖未采集。命令或解析失败不能写成成功 JSON；先保留错误日志并依停止条件处置。

**通过**：四次构建及相关测试成功，各字段与全部成员记录齐全，gold 原件保留只读对照；`porting-record` 适用检查成功。**失败/回退**：缺输入、无完整清单或失败即停，保留记录，不改代码或覆盖旧树。**工作量**：约 0.5–1.5 天，完整构建耗时和缺口另计。

## 步骤 1：先建比较基础设施

新增 `scripts/build/compare_boot.py` 和 `scripts/tests/test_compare_boot.py`；不触及构建入口或产物。具体规格见下节。保留步骤 0 产物只读，补全 gold 文档并用独立测试样本检查解析器；比较器不得将不支持的格式或未解释差异当成功。提交该工具和 gold 清单前先跑：

```sh
python3 -B -m unittest discover -s scripts/tests -p 'test_compare_boot.py'
# 以下是本步骤将实现的接口，不是当前现有命令。
python3 -B scripts/build/compare_boot.py --baseline "$GOLD_BOOT" --candidate "$GOLD_BOOT" --report "$REPORT"
python3 -B scripts/build/compare_boot.py --baseline "$GOLD_BOOT" --candidate "$CHANGED_BOOT" --report "$DIFF_REPORT"
```

对三个 gold 分别自比；`$CHANGED_BOOT` 为测试夹具中已知成员内容被改变的镜像，自比必须 exit 0、变更必须非零且报告准确。完整构建与对比使用下述 `G`、`C`，从步骤 2 起执行。**行为保持依据**：工具只读输入，仅写报告，不进入构建链。**通过**：测试覆盖缺成员、内容变更、header 改变、截断/无效格式及白名单传播；gold 记录完成且自比成功。**失败/回退**：按统一规则，保留 gold 不删。**工作量**：0.5–1.5 天。

## 共用构建与比较命令

以下是每步执行的具体框架，不是声称当前已有新接口。实施者先从步骤 0 记录填入同目标的路径和实际 release 参数；每次 `$RUN` 为新目录，三条目标分别执行，保留三份原始日志和报告。后续步骤新增的 CLI 参数以其完成的实现及 `--help` 核实；不存在则停下，不自行把占位命令当成功。

```sh
# G：当前脚本参照，分别使用步骤 0 的三个现有命令和全新输出目录。
scripts/package.sh --no-deps --os ipados-17.7.11-21H461 --out "$REPO/out/$RUN-restore"
python3.11 -B candidates/ufs-media-panel-20261130/build.py "$REPO/out/$RUN-ufs"
python3.11 -B candidates/data-ark-20261201/build.py "$REPO/out/$RUN-ark" 1

# C：对每个受影响目标各执行一次；GOLD_BOOT/CANDIDATE_BOOT 必须是同目标。
python3 -B scripts/build/compare_boot.py \
  --baseline "$GOLD_BOOT" --candidate "$CANDIDATE_BOOT" --report "$REPORT"
sha256sum "$GOLD_BOOT" "$CANDIDATE_BOOT" "$GOLD_PRELINK" "$CANDIDATE_PRELINK" \
  "$GOLD_PAYLOAD" "$CANDIDATE_PAYLOAD" "$GOLD_ADT" "$CANDIDATE_ADT"
```

`G` 用于尚未迁移的目标及新入口的基准重跑；迁移后应同时运行受影响新入口和仍保留的当前脚本，不能只测旧脚本。`C` 报告存在允许差异时，须按白名单要求附额外传播证据，不得把非零结果无条件转成成功。复用只适用于同 revision、输入及范围均未变的已通过检查；有变化重跑。

## 步骤 2：显式编排，原命令不变

新增 `scripts/build/build.py` 和入口测试；最小 `restore-baseline` 编排先仅封装实际 gold 命令，提取 `build_kernel()`、`build_prelink()`、`build_adt()`、`pack_boot()` 中**真实可分割**的动作。若官方 `release` 将某几项合并，先作为整体函数调用，不虚构拆分接口。保留 argv、顺序、工作目录、环境、输入和错误码；旧入口仍可用。此时允许逐项记录旧树依赖，**不宣称闭包已干净**。

```sh
python3 -B -m unittest discover -s scripts/tests -p 'test_build_entry.py'
python3 -B scripts/build/build.py --target restore-baseline --out "$REPO/out/$RUN-new"
# 对 restore 新产物运行 C；同时运行 G 的 UFS 与 DataArk 及各自 C。
```

新 CLI 为拟实现接口；若原 release 不能指定所需输入，先核对真实 CLI 并记录显式参数，不发明参数。测试断言调用顺序、argv/cwd/env 和失败传播。**行为保持依据**：只把已存在动作搬进函数，不改变命令或输入。**通过**：各目标满足统一判据，命令记录逐项一致；**失败/回退**：统一规则，尤其任一调用变化不得直接解释为无影响。**工作量**：0.5–1.5 天。

拟实现的类型示例（仅在动作实际可分割时采用；不是现有 API）：

```python
@dataclass(frozen=True)
class KernelResult:
    path: Path
    sha256: str
    size: int
    link_inputs: tuple[Path, ...]

def build_kernel(config: BuildConfig, work_dir: Path) -> KernelResult: ...
def build_prelink(config: BuildConfig, kernel: KernelResult, work_dir: Path) -> PrelinkResult: ...
def build_adt(config: BuildConfig, work_dir: Path) -> AdtResult: ...
def pack_boot(config: BuildConfig, prelink: PrelinkResult, adt: AdtResult, out_dir: Path) -> BootResult: ...
```

其他结果类型同样记录输出 `path`、`sha256`、`size`；命令失败直接传播非零错误，不返回成功结果。实际不可拆分时以组合结果记录全部产物，不强行实现上述签名。

## 步骤 3：单独拆出 pack_boot

仅改 `scripts/build/build.py` 与入口测试，将实际可单独调用的 boot 打包动作搬进 `pack_boot()`；若固定官方工具不支持独立调用，就保留合并节点并标阻塞，不改官方语义或伪造边。针对步骤 0 保留的相同打包输入，在新目录调用该函数，再跑步骤 2 的新入口、G 和各目标 C；用 `sha256sum` 与 `cmp "$OLD_PACK_BOOT" "$NEW_PACK_BOOT"` 对固定输入的打包输出逐字节比较。补充模拟打包失败、参数和顺序测试。

**行为保持依据**：相同工具、输入字节及参数，只变函数边界。**通过**：固定输入的 boot 必须逐字节相同，完整构建符合统一判据；**失败/回退**：统一规则，不以随机 ADT 解释固定打包输入的变化。**工作量**：0.5 天。

## 步骤 4：只写 manifest

在 `scripts/build/build.py` 构建成功及既有验证之后增加 `manifest.json` 写出，测试写入失败要非零且无成功标记；manifest 位于产物旁，不进入 payload/boot，不改变参数或工具调用。记录目标、revision、输入/工具/补丁及顺序、环境、宏、输出原始 hash/大小、完整成员、header、链接检查与非确定性说明；私钥、设备标识和敏感路径不入可共享文件。

执行步骤 2 的单元测试、新入口、G 和各目标 C；另对新输出运行 `python3 -m json.tool "$REPO/out/$RUN-new/manifest.json"`，逐项人工核对 `sha256sum` 与 C 报告。**行为保持依据**：只增加外部记录，不读取 manifest 驱动流程。**通过**：固定相同输入下 boot 等产物逐字节相同；实际重建含随机 ADT 时适用统一语义判据；清单与实物一致。**失败/回退**：统一规则，错报或成功标记早于检查同样失败。**工作量**：0.5–1 天。

## 步骤 5：缓存影子模式

仅在 `scripts/build/build.py` 增加 key 计算和本地命中/未命中诊断，增加对应测试；不读取缓存输出、不发布可复用 action、不更改节点执行。为后续选定的单一候选节点记录实际输入闭包、顺序敏感项、工具及运行时、环境、路径映射与上游实际输出 hash；无法确认完整闭包时只报告不可缓存。

```sh
python3 -B -m unittest discover -s scripts/tests -p 'test_build_cache.py'
python3 -B scripts/build/build.py --target restore-baseline --out "$REPO/out/$RUN-shadow" --cache shadow
# 同一输入另建无 shadow 的新目录；对两份及 gold 分别运行 C，并运行 G。
```

`--cache shadow` 是本步骤拟实现接口。检查动作执行日志证明所有节点确实运行，修改一个真实输入/宏后 key 应改变；同内容不同 mtime 不应改变 key。**行为保持依据**：只计算、记录，不复用结果。**通过**：执行序列一致、产物满足统一判据，随机 ADT 仍每次新鲜生成。**失败/回退**：发现隐式依赖或输出变化即停；不进入真实缓存。**工作量**：1–2 天。

影子日志保存于本次输出目录 `cache-shadow.jsonl`，每行一个 UTF-8 JSON 对象，字段及序列固定为 `schema_version`、`target`、`node`、`action_key`、`lookup`、`executed`、`reason`，例如：

```json
{"schema_version":1,"target":"restore-baseline","node":"prelink","action_key":"完整sha256","lookup":"miss","executed":true,"reason":"no_action"}
```

`lookup` 仅为 `hit`、`miss`、`uncacheable`；不可缓存时 `action_key` 为 `null`，`reason` 写明缺失闭包项，其他情况记录命中或未命中原因。无论 lookup 如何，`executed` 必须为 `true`，不得含敏感路径或密钥。

## 步骤 6：单一节点真实缓存

只选一个已证明输入闭包、隔离及安全复用的确定性节点，例如经实测合格的 `prelink`；若无法证明则本步 blocked，不为达进度降门槛。改设备侧缓存实现及测试；本地内容 blob 和 action manifest 独立，命中后校验 key、各输出 hash/大小/类型；损坏或缺失即报错，不静默回退。不得缓存私钥参与动作或新鲜随机 ADT、其 payload 和 boot 下游。

```sh
python3 -B -m unittest discover -s scripts/tests -p 'test_build_cache.py'
python3 -B scripts/build/build.py --target restore-baseline --out "$REPO/out/$RUN-cold" --cache on
python3 -B scripts/build/build.py --target restore-baseline --out "$REPO/out/$RUN-hit" --cache on
cmp "$REPO/out/$RUN-cold/<prelink-path>" "$REPO/out/$RUN-hit/<prelink-path>"
# cold、hit 各对 gold 执行 C；执行 G 和其他目标 C。
```

这些 `--cache on` 参数为拟实现接口。测试内容同 mtime 变化、宏/补丁/工具变化、污染或缺 blob、失败中断与同 key 冲突；验证命中节点实际跳过、其他节点和最终 verify 照常运行，ADT 新鲜、payload/boot 重新生成。**行为变化**：仅用已验证缓存替代此节点执行；不是纯搬家。**通过**：缓存命中 prelink 与无缓存同输入的 prelink 必须逐字节一致，cold/hit 最终产物分别满足金标准；任何错误命中或不完整 key 为失败。**回退**：禁用该节点缓存并按统一规则回退提交，保留缓存证据。**工作量**：1–3 天。

## 步骤 7：先补 DataArk 祖先源码闭包

逐项清点 `candidates/data-ark-20261201/build.py` 的 `EXEC`、`R13` 源码、头文件、脚本内面板替换、生成头、宏、link 列表和许可，对照固定源码与仓内 `patches/xnu/enuma-data-ark.patch`、`package/EnumaDataArk*.c`；仅将确认为必要的源码差异转成可追溯源码/有序补丁，不借旧对象或改名旧 `out/` 伪装闭包。每个独立差异以独立小步提交并重新执行 G、DataArk on/off 构建和 C；原候选构建路线暂不变。

```sh
python3.11 -B candidates/data-ark-20261201/build.py "$REPO/out/$RUN-ark-off" 0
python3.11 -B candidates/data-ark-20261201/build.py "$REPO/out/$RUN-ark-on" 1
python3.11 -B scripts/tests/test_enuma_data_ark_writer.py
python3.11 -B scripts/tests/test_enuma_data_ark_metadata.py
# off/on 分别与步骤 0 对应版本执行 C；另执行 G 的 restore 与 UFS、各自 C。
```

**行为保持依据**：先保存现有差异，不改变旧入口执行。**通过**：清单逐项映射上游基座、旧差异、补丁顺序及许可；原路线符合统一判据，on/off 的实际调用点仍 1/0。无法恢复或高风险迁移未经要求审查即停止步骤 8。**回退**：仅回退该次差异提交，保留历史产物。**工作量**：大，约 2–5 天起，取决于祖先链。

## 步骤 8：DataArk 从旧 boot 复制改为补丁加开关

闭包齐全后，在 `scripts/build/build.py` 中增加 DataArk 配方；显式应用步骤 7 已审有序补丁和 `XNU_ENUMA_DATA_ARK=0/1`，从源码及固定外部 seed 重建，不复制旧 boot、payload 或 link.filelist。现有 DataArk 候选旧包仅作只读对照，restore 与 r13 功能差异不得省略。涉及启动链、并发及 rename/VFS 契约按要求另交 `deep_reviewer`。

```sh
python3 -B scripts/build/build.py --target data-ark --data-ark 0 --out "$REPO/out/$RUN-off"
python3 -B scripts/build/build.py --target data-ark --data-ark 1 --out "$REPO/out/$RUN-on"
python3.11 -B scripts/tests/test_enuma_data_ark_writer.py
python3.11 -B scripts/tests/test_enuma_data_ark_metadata.py
# 新 off/on 分别对步骤 0 同版本运行 C；再运行 G 的三目标与各自 C。
```

新 CLI 为拟实现接口。逐项核对完整 FAT 和 header：未声明的成员必须同 hash；seed 编码/逻辑 hash 和 UUID、ADT/root matching、boot-args、trust、policy 均不变；若 kernel 不同，逐条以补丁、宏、链接组成及实际指令解释，检查 native/prelink 符号、undefined imports、`_load_init_program` on=1/off=0 调用数及面板调用点。**行为变化**：构建来源改变，目标运行行为应保持，不自动假设与 restore 功能等价。**通过**：符合统一判据及以上调用点/身份检查；未知 kernel 差异即失败。**回退**：回退新配方提交，恢复原路线，保留新旧产物。**工作量**：2–5 天，闭包未齐则更长。

## 步骤 9：逐条断开历史 out 依赖

对 restore、UFS 诊断、DataArk 逐一枚举真实访问；每次只替换**一条**历史源码/生成头/对象/链接清单/产物依赖，以固定源码和本次工作区重建或明确、验 hash 的外部原始输入替换，记录新旧来源与影响，再提交。`board.toml:45` 的 r64 重建脚本及其旧树生成头属于实际依赖；涉及 UFS 初始化/DMA/锁的实质迁移须专项 brief 和 deep 审查。不得把旧构建输出改名成外部输入；明确 pin 的 Apple 原始/派生输入可在本地 `out/`。

每断一条执行步骤 2 的 restore、步骤 8 的 DataArk on/off、步骤 0 的 UFS 构建或其迁移后的新入口，再分别运行 C；UFS 新入口仅在对应配方已实现后使用，不假设现成 CLI。对新入口在限制旧 `out/` 可见性或采集实际文件访问的环境重建，允许精确列出的外部输入，不开放整个历史输出目录；无法做到则报告未证明 hermetic，不得启用该节点跨运行缓存。分别测试缺失输入与篡改 hash 均首错非零、无成功 manifest。

**行为变化**：输入来源改变，预期产物语义不变。**通过**：每次单边变更三条目标均满足统一判据；迁移完成的目标无历史构建产物读取，且闭包和失败测试成立。**失败/回退**：立即停，回退该单边提交、保留日志，不继续断下一条。**工作量**：每条 0.5–2 天，全部取决于闭包。

## 步骤 10：归档与目录清理只列后续，不在本轮执行

在全部活动配方完成隔离重建和独立核对后，另提计划，仅考虑标注历史脚本为只读及证据索引；先核对引用、权限和保留策略。**本轮不移动、不删除任何历史产物、脚本或 claim**，不运行清理命令。未来若改变归档状态，仍需重跑各已迁移目标的隔离构建、C 和记录检查；清理另需明确授权。**通过**：本轮无文件归档或删除；**失败**：有历史证据受损即停。**工作量**：未估，待另行立项。

## 比较脚本规格与白名单

拟新增的 CLI 为 `scripts/build/compare_boot.py --baseline A --candidate B --report R [--allowlist W] [--baseline-prelink P --candidate-prelink Q]`，只读输入，报告写入新路径；拒绝覆盖输入和已有报告。prelink 若能从镜像确定提取则使用嵌入副本，否则须成对传入外部 prelink 并验证其与嵌入内容的绑定；无法证明绑定即失败。识别并校验实际 Android boot header 版本、长度、组件偏移/边界及 shim，提取 ramdisk/FAT 到本地受控临时空间；递归枚举全部目录和文件，比较路径、类型、大小及逐文件 SHA-256。解析 `unixnu.toml` 的 boot-args，解析 ADT 的属性、根匹配及随机字段；核对 trust/policy 成员与身份。

退出码：`0` 为逐字节一致，或仅有经显式白名单及完整传播证明的语义一致；`1` 为不允许或未证明的差异；`2` 为参数、输入、解析、I/O 或报告写入错误。默认无白名单，仅逐字节一致可返回 0。报告为 UTF-8 JSON，固定顶层 `schema_version`、`baseline`、`candidate`、`comparison`、`differences`、`verdict`：两侧对象各含原始 boot/payload/ADT/trust/prelink 的 `size`、`sha256`、header 全字段与 FAT 清单；`comparison` 含 boot-args、root matching、trust/policy 身份和检查结果；`differences` 每项含 `path`、`field`、`offset`、`baseline_sha256`、`candidate_sha256`、`classification`、`rule_id`、`propagation_evidence`；`verdict` 为 `byte_identical`、`semantic_equal`、`different` 或 `error`。遇无法写报告时以 stderr 与 exit 2 报告，不制造成功报告。不得向报告输出 seed 明文、Apple 文件内容、私钥或设备标识。

白名单为显式传入的 UTF-8 JSON，例如 `{"schema_version":1,"rules":[{"id":"adt-random","kind":"adt_random_seed","path":"/defaults/random-seed","length":256},{"id":"fat-time","kind":"timestamp","path":"具体FAT成员路径","field":"精确时间字段"}]}`；路径和长度须先依据实际 gold 取证，示例不是实测值。每条规则只允许命名的精确属性或字段，必须唯一且有取证说明；未知字段、重复规则、未匹配或过宽规则均报错，传播证据单独列出，不能因规则存在而自动忽略容器差异。

- 默认严格逐字节比较。ADT `random-seed` 仅限已定位属性的随机字节不同且长度与其余属性一致；时间戳仅限事先声明、确认不影响执行或身份的具体 FAT/容器元数据字段。必须精确比较两侧内容及剩余字段，并证明 boot/header、FAT 分配、校验值等所有容器层差异均由允许项传播。不能只屏蔽整个 ADT、payload、boot 或任意区间，也不能只比较解析出的语义而漏掉未解析字节。报告原始 hash；只有传播完整证明才能标记“语义一致、非逐字节复现”，否则退出非零。
- 不允许成员增删、非白名单字段变化、boot-args、trust、policy/签名、固定 seed 内容或 UUID、root matching、固件/DTB 身份、宏、补丁顺序、链接成员/实际调用点或未解释机器代码变化。boot 内部 `kernel.macho` 的符号/调用点须结合 native/prelink、link map、`llvm-nm`、`llvm-objdump` 单独审计；不能声称仅凭 boot FAT 比较器证实所有编译宏或调用点。
- 测试覆盖：相同、每类 header 差异、添加/删除/改名成员、单字节变化、随机 seed 及其传播、合法和非法时间字段、未知差异、异常/截断/非法偏移、嵌套 FAT 目录、损坏镜像、目标文件已存在。对于不支持的格式或无法证明的容器传播一律失败。ADT 随机值不能因测试归一化而用于实际构建，也不得缓存 ADT。

## 每日及每步提交前清单

1. 核对 pin/上游 HEAD、工作树和同一目标的 gold；确认新输出目录不存在，记录工具、环境、输入 hash 和预计耗时。长构建后再检查上游 HEAD，不自动更新 pin。
2. 跑当步受影响单元/负向测试、完整构建、对每条受影响目标的 gold 比较，逐项解释白名单差异；步骤指定三目标时不省略。记录各构建实际耗时、首个错误和日志路径，Apple 产物只保存在本地。
3. 设备仓代码改动同提交更新 `porting.toml` 的 findings/evidence。在固定 `UniXNU` 工作目录运行 `python3 scripts/porting-record.py check --device "$REPO" --base origin/<实际分支>`；确认目标分支真实存在，不能把占位符原样运行或更换检查范围来掩盖失败。
4. `git diff --check`、`git diff --stat`、`git status --short`，审查实际文件清单和无敏感/Apple 内容后仅提交本步文件；保留上一提交与全部产物，不提交失败步骤。纯文档步骤若需提交，也按设备仓规则检查适用的记录。
5. 实施者结果标 `self-checked`；独立 `verifier` 按主控和用户授权复跑最终受影响构建/测试及比较后才标独立验证。刷 `userdata` 前按项目规则必须独立复跑；这里不授权任何设备动作。

**提交模板**（每步单独提交；仅提交本步文件）：

```text
build(enuma): <步骤号> <实际变更>

验证: <命令及退出码；各目标与 gold 的 byte_identical/semantic_equal 结果>
证据: <脱敏报告或日志路径；白名单及传播证明>
状态: self-checked；独立 verifier <结果或尚未复跑>
```

### 逐步执行补充表

所有命令从设备仓根执行，先按步骤 0 设置 `$REPO`、各目标 gold 和本次唯一 `$RUN`；`G`、`C` 为上文命令块，按各步骤指定目标逐条粘贴并填实际路径，不是 shell 命令。预期的构建、测试和比较成功退出码均为 0；明确的负向测试除外。回退均执行「统一判据与回退」，不删除产物。以下时间是该步骤工作量估计，不是实测构建时长。

| 步骤 | 前置及主要路径 | 可粘贴命令与预期输出 | 通过 / 失败回退 | 耗时 |
| --- | --- | --- | --- | --- |
| 0 | WSL、固定输入及四个空目录；`scripts/package.sh`、两个候选 `build.py`、`out/refactor-gold-*/gold.json` | 逐条执行步骤 0 代码块；四份产物、日志和完整 gold JSON | 四构建及测试成功且清单齐全；失败停止并保留日志 | 0.5–1.5 天，构建另计 |
| 1 | 步骤 0 已保存原件；`scripts/build/compare_boot.py`、`scripts/tests/test_compare_boot.py` | 执行步骤 1 代码块；自比报告 `byte_identical`、变更报告 `different` 且 exit 1 | 全测试成功并补齐 gold；失败回退工具提交，保留 gold | 0.5–1.5 天 |
| 2 | 完整 gold、步骤 1；`scripts/build/build.py`、`scripts/tests/test_build_entry.py` | 执行步骤 2 代码块及对应 G/C；生成新 restore 和三目标比较报告 | 调用顺序及三目标符合统一判据；失败回退本步 | 0.5–1.5 天 |
| 3 | 步骤 2、固定打包输入；同上两个文件 | `python3 -B -m unittest discover -s scripts/tests -p 'test_build_entry.py'`，再执行步骤 2 新入口及 G/C，`cmp "$OLD_PACK_BOOT" "$NEW_PACK_BOOT"`；`cmp` 无输出、exit 0 | 固定输入逐字节一致；工具不可拆分则阻塞，不伪造接口 | 0.5 天 |
| 4 | 步骤 3；`scripts/build/build.py`、入口测试、新输出 `manifest.json` | 执行步骤 2 测试及入口和 G/C，再执行 `python3 -m json.tool "$REPO/out/$RUN-new/manifest.json"`；输出合法 JSON | 清单与实物一致且满足统一判据；失败回退本步 | 0.5–1 天 |
| 5 | 步骤 4、候选节点闭包；`scripts/build/build.py`、`scripts/tests/test_build_cache.py`、`cache-shadow.jsonl` | 执行步骤 5 代码块及 G/C；影子记录 `executed=true` | key 测试和执行序列符合要求；失败回退本步，不启用缓存 | 1–2 天 |
| 6 | 步骤 5、已证明确定性节点；设备侧缓存实现及 `scripts/tests/test_build_cache.py` | 执行步骤 6 代码块及 G/C；`cmp` 无输出、exit 0，第二次日志显示命中 | 所有缓存与负向测试成功；失败禁用节点缓存并回退本步 | 1–3 天 |
| 7 | 步骤 0 的 on/off gold；`candidates/data-ark-20261201/build.py`、`patches/xnu/enuma-data-ark.patch`、`package/EnumaDataArk*.c` | 执行步骤 7 代码块及 G/C；on/off 调用点分别 1/0 | 祖先差异及许可逐项映射；失败回退当前单差异提交 | 2–5 天起 |
| 8 | 步骤 7 闭包及必要审查；`scripts/build/build.py`、步骤 7 的源码和补丁 | 执行步骤 8 代码块及 G/C；on/off 各有报告、调用点 1/0 | 身份、完整差异及调用点满足判据；失败回退新配方 | 2–5 天起 |
| 9 | 步骤 8；`board.toml`、各配方实际读取的历史依赖及其替代源码/补丁 | 执行步骤 2、8 和步骤 0 的 UFS 命令及各自 C；缺失/篡改测试非零且无成功 manifest | 每条替代均满足三目标判据；失败回退该单边提交 | 每条 0.5–2 天 |
| 10 | 独立核对后另行立项；`out/_archive/` 及历史索引，本轮均不修改 | `git status --short`；无本步移动或删除 | 保持历史证据；发现受损立即停止，不运行清理 | 未估，另行立项 |

## 停止条件

- 输入/工具/上游 pin 缺失或不符、旧树依赖未闭合、缺少实际可用入口或基线金标准不完整；不搜索替代或静默回退。
- 编译/链接/官方 verify 失败，任一成员缺失、身份/boot-args/trust/policy/调用点异常，或产物差异无法定位和完整解释；比较器不支持该格式也算失败。
- 缓存误命中、输入闭包/隔离不成立、随机 ADT 或其下游被复用、缓存损坏被忽略，或同 key 输出冲突。
- 每目标记录步骤 0 的实测耗时作基线；相同机器/输入/并发下超过基线 **50% 且至少多 10 分钟**时暂停后续步骤，先记录冷/热缓存、节点耗时及差异并定位；如因有意增加检查，记录原因和实际成本后由主控决定是否继续。该阈值是调查门槛，不是性能承诺。
- 为继续而必须改变官方 `package.sh`/`release` 通用语义、删除历史产物、访问 claim、改未经明确 brief 的启动链/DMA/锁并发代码，或缺所需 `deep_reviewer` 审查时立即停下；任何设备部署另需当轮授权。
