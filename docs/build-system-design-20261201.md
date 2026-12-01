# enuma 构建系统设计（2026-12-01）

状态：设计，`self-checked`；未实施、未构建、未独立验证。本文的「阶段」是构建重构阶段，不改变设备 bring-up 状态，不授权设备操作。现状和阶段定义以 `docs/build-refactor-plan-20261201.md` 为准；本设计补充模块图与缓存，不取代该方案的闭包、复现及安全判据。

## 结论

保留官方 `scripts/package.sh` → 固定 UniXNU `unixnu release` 作为通用发布入口，使用官方 format 2 的 `board.toml`、`feeds.toml` 和配置解析；另在设备侧以普通 Python 函数显式组织日常候选图。先完成干净源码闭包和 `restore-baseline` 单入口，再按节点逐步引入经验证的本地缓存；不要把历史 `out/` 产物改名为缓存输入。现在的 `board.toml:45` 仍调用 r64 重建脚本，其旧构建树依赖必须先按阶段 0 清点解决。

用户提供的现状是 `out/` 348 GiB、`.cache/` 1.24 GiB，全量约 2 小时 23 分、旧增量约 30–40 秒；本设计不保证实现后达到任何耗时或节省量。尤其需要新鲜熵的 ADT 及其下游默认每次重建，不能以缓存命中率换取安全属性。

## 官方 release 阶段与产物节点的映射

### 两种粒度

- **官方 `unixnu release` 是阶段粒度**：`deps → preflight → patches → build → pack → verify`，按流水线顺序一次跑完，阶段内部不可分割，也不能作为缓存单元；改一个宏就要全跑 `build`。
- **本设计是产物粒度**：按依赖图分节点，每个节点有独立输入、输出和 action key，可以精确复用。
- 节点仅有 `prepare`（seed + trust + addon）、`definition`（kernel + prelink）、`payload`（含 ADT 生成）、`bootimg`、`firmware`；只对目标实际需要的节点执行。

### 映射表

| 官方阶段 | 对应产物节点 | 说明 |
| --- | --- | --- |
| `deps` | （无独立节点） | 折叠为工具注册和输入 sha256 校验，不单独成节点；目标所需 seed、trust、addon 的准备由设备侧 `prepare` 承担，不假定它等同于官方 `deps`。 |
| `preflight` | （无独立节点） | 折叠为各节点开头的输入校验；固件 preflight 归 `firmware`。 |
| `patches` | `definition` 的输入 | 有序补丁列表及其内容摘要进入 action key，不单独成节点。 |
| `build` | `definition` | 一次调用同时产出 `native.macho` 与预链接内核；官方工具不拆，本设计**不拆**。 |
| `pack` | `payload` + `bootimg` | 拆成两个节点：前者产出 `payload.img` 与 FAT 成员（ADT 在此内部生成），后者产出 `boot.img` 与 header。 |
| `verify` | 各节点内检查 + `compare.py` | 不做独立节点；每节点失败即停，跨产物一致性由比较器判定。 |

### 约束

1. **不得为凑节点图而拆官方动作**：官方工具内部合并的动作，如 kernel+prelink、payload 内生成 ADT，保持为一个节点。
2. **缓存只按产物节点**，不按官方阶段；阶段名仅用于与官方文档对照和向外部解释。
3. `kernel`、`prelink`、`adt` 是概念子步骤，不是可注册节点，不单独缓存；仅当未来官方工具支持拆分时才升级为节点，并同步更新本文与 `build-system-spec-portable-20261201.md`。
4. 接入方在方案中须同时给出「官方阶段 → 节点」的映射，缺失映射视为未完成接入。

## Soong 与 Ninja 概念对照

| 机制 | Soong / Ninja 的做法 | enuma 等价物或不采用 |
| --- | --- | --- |
| 模块图与显式依赖 | Soong 把 `Android.bp` 模块及其引用解析为图，并生成 Ninja 构建规则；Ninja 根据依赖调度。 | Python 中对每个目标明确调用节点函数、传入上游输出；仅声明实际读取的边，包含生成头、工具和有序补丁。缺依赖拒绝缓存。 |
| variant | 同名模块可有 host/device、架构等变体；构建配置选择不同属性。 | 明确区分 host 工具与 ARM64 目标、固件 `DEBUG`/`RELEASE`、OS profile、defconfig 和候选开关；所有实际影响输出的值进入节点键。只创建实际需要的组合，不引入自动变体矩阵。 |
| 工具链与环境 | Android 构建使用预置工具；所引 Soong 版本限制 Ninja 环境，并配置 nsjail sandbox。具体隔离能力依平台与配置而异。 | 固定可执行文件及必要运行时/SDK/依赖的版本和摘要，记录允许环境、工作目录映射、locale、时区及时间基准。先隔离工作目录并审计访问；能使用可验证的只读挂载和禁网 sandbox 时再启用，不能满足时标记未 hermetic 且禁止对依赖闭包未证明的节点启用跨运行缓存。 |
| Ninja 增量与 `.ninja_log` | **Ninja 默认不是内容寻址输出或内容缓存。** 它主要按文件 mtime 判断，并通过 `.ninja_log` 识别命令变化；depfile / `.ninja_deps` 可补充头文件依赖。 | 不依赖 mtime 或 `.ninja_log` 证明输入相同；另算完整输入的 SHA-256 和节点 action key、核对输出 manifest。首版不要求引入 Ninja，若官方内部工具使用它，仍需遵守节点闭包验证。 |
| 内容摘要与可复现 | Ninja 命令变化触发重建不等于输入内容哈希或完整 hermetic；Soong 某些配置跟踪能对配置生成 hash，不能等同整个构建自动 CAS。 | 设备侧 action cache 将输入内容、工具、宏、配置、补丁及上游实际输出摘要纳入键；真实输出按内容摘要保存；逐节点证明可缓存性。 |
| `Android.bp` 声明式 | Blueprint 解析声明式模块；复杂逻辑位于 Soong 的 Go 代码。 | **不采用 Blueprint 及新 DSL**。已有官方 `board.toml` 表达官方配置；目标差异用少量普通 Python 配方与显式 CLI 输入表达，不新建通用输入解析器或配置解释器。 |
| 输出与失败 | Ninja 对缺失必需依赖报错；命令变化会触发重建。 | 每节点逐项验证输入、失败即非零退出并报告首个错误；不静默回退旧产物；成功标记只在所有输出及下游必需检查完成后发布。 |

来源：Android `platform/build/soong` 的 [README，固定 commit 587c40f2165dc69830f46a07b6baf5d833a53dca](https://android.googlesource.com/platform/build/soong/+/587c40f2165dc69830f46a07b6baf5d833a53dca/README.md) 中 Android.bp、Modules、Build logic 和 variants；同 commit 的 [ui/build/ninja.go](https://android.googlesource.com/platform/build/soong/+/587c40f2165dc69830f46a07b6baf5d833a53dca/ui/build/ninja.go)；[Ninja 1.13.1 手册](https://ninja-build.org/manual.html) 的 Comparison to Make、The Ninja log、C/C++ header dependencies。仅参考设计，不引入其源码或依赖。

## 官方管线衔接与配置归属

固定基座为 `UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241`；阶段开始和长构建后按项目规则检查上游 HEAD，但不能自动改变 pin。官方依据均为该本地检出：

- `UniXNU/docs/zh/porting/steps.md` §2–5、§7：固定源码、配置解析及区分板级 DTS/ADT 与固件 DTB。
- `UniXNU/docs/zh/porting/packaging.md` §规则、§步骤、§接口、§board.toml 键、§验证：`package.sh` 通用文本不变，`release` 顺序为 deps、preflight、patches、build、pack、verify；构建启动镜像不等于上机验证。
- `UniXNU/docs/zh/reference/configuration.md` §配置字段、§board.toml、§feeds.toml、§unixnu.lock、§模块解析；`UniXNU/docs/zh/porting/device-repository.md` §配置层、§有序配置和补丁、§内核、§固件、§feeds.toml：层序 arch → SoC → OS → device、表按键合并而数组替换、组件与有序 archive/series、format 2 显式 commit 优先、本地覆盖优先级。

**推荐：使用并按需填写既有官方字段，不发明新字段，也不新增独立 target 描述文件。** 板级与标准构建输入仍由 `[package]`、`[kernel]`（包括 `archives`、`prelink`）、`[components]`、`[ipsw]`/`[ipsw.sha256]`、`[firmware]`、`[device_tree]`、`[payload]`/`[payload.adt]` 及 `feeds.toml`/lock 表达；官方配置参考当前列的是 `[kernel]` 而不是假定存在的 `[xnu]` 表，实际语义以固定 revision 的实现与 schema 为准。本机路径使用官方本地输入与显式 CLI 参数。对目标差异，Python 中写明确的 `restore-baseline`、后续 DataArk 函数和常量，不将执行流程塞入 TOML。对未被既有 schema 支持的内容不能擅加键或声称官方读取。

Python 单入口是**设备侧候选编排**，不是替代或改写官方 `package.sh`/`release`；调用固定基座已有工具前核实具体 revision 接口。阶段 1 若默认 archive 实际触及旧树，按已审设备侧配置消除该依赖，而不是改官方通用脚本。官方完整 release 与候选增量均必须分别跑适用的验证；缓存不能跳过 release 的 verify 或发布检查。

## 模块图：具体边与节点契约

以下是设计伪代码，不是已存在的 API；普通函数逐项检查具体输入，不是通用 `resolve()` 或通用输入模型。只对目标实际使用的节点和边执行；目标不需要 seed 或 policy 时不凭空创建。`seed` 可指固定外部 seed 的验收或经单独配方新建，二者不可混淆。

```python
def restore_baseline(inputs, options):
    prepared = prepare(inputs, options)  # 仅准备目标实际需要的 seed、trust、addon
    firmware = build_firmware(inputs.firmware, options.firmware_target)
    definition = build_definition(inputs, options, prepared.definition_inputs)
    payload = build_payload(definition, prepared, inputs, options)
    return build_bootimg(firmware, inputs.firmware_dtb, payload, options.bootimg)

def data_ark(inputs, options):
    prepared = prepare(inputs, options)
    # 仅当该具体内核配置编译绑定 seed UUID 时，definition 才依赖该身份。
    # 其余节点调用与实际需要的边在实施时逐项写明。
```

上图是最低结构，`prepared.definition_inputs` 仅包含实际被 definition 消费的准备结果。下表中 `definition` 内的 `kernel`/`prelink` 和 `payload` 内的 `adt` 是概念子步骤，不是可注册节点，不单独缓存；仅当未来官方工具支持拆分时才升级为节点，并须核实接口、真实文件访问和原子输出。构建应在新的可写工作目录内运行，固定源码/外部输入只读；不访问旧 `out/` 的 boot、payload、prelink、对象、链接清单、生成头或源码快照。允许 `out/` 内明确指定、固定哈希的 Apple 外部输入及新缓存，不能允许整个旧输出目录而宣称隔离。

| 节点 | 直接输入及真实依赖边 | 输出 | 缓存键额外重点；失败语义 |
| --- | --- | --- | --- |
| `prepare` | 目标所需的外部 seed、生成回执及编码/逻辑摘要和 UUID，或生成素材/参数；Apple trust 材料及身份、owner trust/policy 和公钥身份、addon 输入、生成/验证工具。 | 目标所需的验过身份的 seed、trust bundle / policy、addon 及相应回执或公开校验摘要。 | 整体键包含实际选用的原始/派生摘要、卷/容器 UUID、生成配方、OS/policy/公钥身份、addon 内容及工具；新建随机 UUID 或秘密参与签名时整体默认不缓存；私钥不进入 manifest、Git 或缓存。固定 seed 身份、签名或其他输入核验失败即停，不静默新建。 |
| `definition` | 固定 XNU、arch/SoC/OS/device 源码与实际头文件闭包、组件和 archive 源码、defconfig/片段、按序 patch/series、编译/链接工具、宏及参数；固定 kernelcache、prelink 工具/依赖、roots、slide、ABI 地址与参数；仅在实际使用时依赖 `prepare` 输出的 seed UUID 或 policy 身份。 | 本轮 `native.macho`、prelinked `kernel.macho` 及必要的组成、符号和链接检查材料。 | 一个整体键涵盖源码/生成器闭包、生成头、archive 顺序、宏、链接调用点、kernelcache 摘要及全部 prelink 参数；kernel 和 prelink 不单独缓存。patch、编译、链接、预链接或符号验证失败即停。 |
| `payload` | `definition` 的实际输出、`prepare` 中目标所需的 trust/policy、seed 和 addon，所选 ramdisk、板级 DTS 与递归 include、OS identity、最终合并的 ADT/boot-args/root matching、真实随机源、菜单、FAT 参数和工具。 | 内部生成的 `kernel.macho.adt`、不泄露随机字节的属性检查结果、`payload.img` 和完整 FAT 成员清单与摘要。 | 上游实际输出摘要、DTS/include 和全部 ADT 配置、成员路径/内容、尺寸及卷配置；新鲜随机 ADT 存在时本节点及下游默认不读取或发布可复用 action entry；属性、root 匹配、成员、身份、容量或内容检查失败即停。 |
| `bootimg` | `payload`、`firmware` 的 FD、固件 DTB、shim、header/偏移/压缩配置和工具。 | `boot.img`、解析的 header 和成员/大小摘要。 | 各实际内容摘要及 header 参数；继承随机 payload 的不可复用策略；打包、header 或分区预算失败即停。 |
| `firmware` | 固定 UEFI/edk2 及 submodule、设备源码、厂商固件输入、preflight、patches、DSC/FDF、defines、工具链与 target。 | FD；若实际 preflight 生成固件 DTB，则同时列其为显式输出，否则 DTB 为独立固定输入。 | 子模块、二进制输入、全部 defines/工具/构建目标及脚本闭包；缺 pin、preflight、构建或 FD/DTB 校验失败即停。 |

每个节点的完整键还包含下节共同字段。某节点是否消费 seed UUID、policy 或固件 DTB 要从实际目标及工具调用确定，不把上表解释成所有目标都有这些边；有闭包缺口即该节点不能缓存，更不能静默回退历史材料。

## 内容寻址缓存与污染控制

**布局是拟定方案，不是现存目录：** 私有、本机、Git 忽略的 `out/build-cache/` 下，`objects/sha256/<完整输出摘要>` 保存不可变内容 blob，`actions/<完整 action key>/manifest.json` 记录一组输出与对应 blob；活动工作目录和最终交付仍是各自新的 `out/<本次目标>/`。Apple 组件、含 Apple 数据的输出、seed 和其他镜像只留本地 `out/`，不上传远程缓存、Git、CI artifact 或 Release；厂商原始二进制仍按现行规则经 `.cache/firmware/` 导入，不因此复制进源码或外发。私有 seed 按其敏感级别设置本地访问控制；高敏感材料、私钥和设备标识不写共享缓存或 manifest。

1. **确定 action key。** 对有版本的、无歧义的规范序列化数据计算 `SHA-256`：节点名和配方实现/版本及依赖脚本摘要，target/variant，按相对逻辑路径排列的所有输入文件内容摘要、文件类型/权限及影响结果的符号链接目标与目录成员列表，有序的 patch/series、配置片段与 archive 列表和补丁内容摘要，全部宏、实参、工作目录映射，固定源码 commit/脏树内容，工具二进制及运行时/SDK/相关动态依赖的版本与摘要，受控环境、locale、时区和时间基准，以及每个上游**实际输出内容**摘要。顺序有语义的列表不得排序；map 的序列化键排序。路径若影响工具输出，固定映射或将实际值纳入键。目录发现、编译器隐式 include 和生成文件都须闭合；不能只 hash Git commit、命令或 mtime。
2. **先判资格再查找。** 仅已证明输入闭包、隔离边界、可重复安全复用语义的节点允许跨运行缓存。不可确定的隐式输入、时间、随机、宿主状态或外部访问未建模时不使用缓存；不能因为 hash 一份不完整清单就声称正确。密钥参与签名或秘密影响输出的动作默认不缓存，除非未来经专项设计和审查，不以公开 key 指纹代替私钥行为。
3. **命中。** 查 action key 后核对 manifest 版本、精确键、全部必需输出相对路径、文件类型、大小和每个 blob 的原始 SHA-256，再物化到本轮私有工作目录；目标依赖不能通过可写硬链接改写缓存对象。任何缺失、损坏、元数据冲突即报首个错误并停止，不静默使用旧结果；不自动删除已有记录。命中后仍跑节点应有的身份、安全和最终 verify 检查。
4. **未命中。** 使用只读输入快照和独立临时工作区执行，采集访问/依赖证据并检查所有预期输出；对每个输出计算原始摘要，仅可缓存节点在全部成功后才发布 objects 和 action manifest。不具资格的节点只执行和验证，不发布可复用 action entry。构建失败不得发布成功记录，既有缓存不可覆盖。构建前后验证输入快照未变，避免散列后被修改造成键与实际输入不一致。
5. **唯一与并发发布。** 同一 action key 对应一个不可变 manifest，blob 按输出内容去重；先在同一文件系统暂存并校验，再用原子、不覆盖的发布操作。两个构建竞争时，输者核验已发布内容与自身结果；相同则复用，不同则报告非确定性/键不完整并失败，保留证据，不覆盖。中断的临时内容不作为命中；不设计自动删除历史或缓存。

这是一层设备侧**action key → 输出摘要**索引与**输出摘要 → 内容 blob**的组合，不把 action key 误称为输出内容哈希。完整性 manifest + SHA-256 能发现意外损坏，不能单独证明缓存来源可信：缓存只能来自本机受控构建，来源/权限被破坏时不得信任。不得用 manifest 自身与其旁边的 hash 声称有签名认证。缓存目录占用和去重收益须实际测量，不能保证消除现有 348 GiB。

## 非确定性与不可忽略项

- **ADT `random-seed`：** 每次正式生成必须使用工具原有的新鲜熵，不固定随机数、不把随机属性归零后复用真实 ADT。包含 ADT 生成的 `payload` 和下游 `bootimg` 默认每次重新执行；符合缓存条件的上游 `definition` 可整体复用。原始二进制及产物 SHA-256 要保留，但随机值只记录安全摘要/长度与位置，避免将种子明文写进 manifest。若未来支持分离模板与最后注入，先证明安全性和整个输出链，再调整策略；本设计不假设现有工具支持。
- **APFS UUID：** 固定 seed 的卷/容器 UUID 和编码、逻辑内容均是身份，不允许改变或忽略。仅明确新建且 UUID 属生成值时，记录原始值并在独立语义比较中做一一映射；该构建内 kernel、ADT/root matching、policy 与所有引用必须一致。生成新 UUID 时 `prepare` 默认不复用整个动作；不把它当成同字节复现。
- **时间和容器元数据：** 尽量固定可安全固定的 epoch；只能对事先确定为非执行、非身份且可精确定位的时间字段做语义比较。必须保留原始 hash，证明 payload/boot 所有差异均由允许字段传播；未解释字节即失败。安全相关时间、签名有效期、真实内容不能忽略。
- **绝不忽略：** 真实输入及完整 hash、固定 seed 与根卷 UUID、boot-args、trust cache、签名 policy 与签名结果、补丁顺序、编译宏、链接成员与实际调用点、固件/DTB 身份、内核机器码中未解释的变化。私钥、设备标识不因审计需求而记录或公开。

两次完整输出 hash 全同才是逐字节复现；仅允许白名单字段不同并完整解释传播时标为「语义一致、非逐字节复现」。缓存命中只说明受控条件下重复使用已核验产物，不等于独立重建验证。

## 与阶段 0–4 对齐

| 阶段 | 工作与退出判据 |
| --- | --- |
| 0 源码闭包 | 清点实际活动候选与所有祖先变换、源码、生成头、宏、链接及许可；源码差异转为可追溯的设备仓源码/补丁并提交，不能保留仅在旧 `out/` 的必要差异。缺项、不可恢复或高风险迁移未经所需审查即阻塞；不改构建行为、不碰 claim。 |
| 1 单入口 | 只做 `restore-baseline`，用普通 Python 函数与明确 CLI 参数调用固定官方工具，消除 r64 旧树依赖；先不要求缓存。两个干净目录独立构建，验证 boot header、完整 FAT 成员、ADT 根匹配/boot-args、trust、prelink 符号及预算；移除/篡改输入和工具 pin 应失败且无成功 manifest；用隔离或访问记录证明无历史构建输入。 |
| 2 候选补丁 | 在闭合的祖先差异基础上，以有序源码补丁和 `XNU_ENUMA_DATA_ARK=0/1` 表达 DataArk；旧候选只读对照。核验 off/on 实际调用点、符号/指令、完整包成员、seed UUID/内容与 trust/policy；未闭合差异不得声称等价。需要审查的启动链、并发及 VFS 契约仍按既有路由。 |
| 3 输入标准化与缓存 | 从阶段 1 起就必须 pin 所需输入；本阶段扩展 seed 的编码/逻辑 hash、UUID 和回执，固件来源/工具、Apple IPSW/派生物及 trust 身份。仅在节点闭包和可复用性可证明后逐个启用缓存；测内容变化但 mtime 不变、宏/补丁/工具变化、缺失或损坏 blob、失败中断、同 key 冲突、随机 ADT 不命中及下游正确重建。每个样例检查实际重建边与产物；任何误命中或隐式输入均停用该节点缓存。 |
| 4 历史只读归档 | 已迁移活动目标在隔离历史构建输出及旧 r* 脚本的环境中完成构建、适用比较及失败测试；未迁移目标明确标 blocked/历史。保留路径、证据与历史内容，不删除、不接触 claim。 |

这些是未来实施的验收要求，不是本次已运行的测试。按项目规则，最终构建与受影响测试需独立 `verifier` 复跑才标独立验证；是否安排额外独立验证由主控依成本模式和用户授权决定。

## 不采用

- 不引入 Blueprint 解析器、`soong_build`、`Android.bp` 或新造 DSL；不引入通用输入解析器。
- 不修改官方 `scripts/package.sh` 通用语义，不修改只读 `UniXNU/`，不将设备侧候选入口冒充官方 `release`。
- 不把 Ninja/.ninja_log 冒充内容寻址；首版不强制引入 Ninja、远程执行或远程缓存。
- 不删除历史脚本、历史产物或 claim；不把旧 `out/` 构建产物当新构建输入。
- 不实施、不构建、不连接设备；本文不改变设备授权、UFS 接管、发布或阶段验收门禁。
