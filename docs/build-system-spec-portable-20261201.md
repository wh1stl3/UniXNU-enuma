# UniXNU 可移植构建系统规格

状态：规格，`self-checked`；未实现、未构建、未进行设备操作。
**本规格不绑定 enuma**；目标、硬件数据、工具接口及外部输入均由接入项目明确提供。
本规格定义目标行为，不声称现有 UniXNU 已提供文中的入口、节点或比较器。

## 1. 目标与不变量

1. 仓库源码、固定上游 revision、有序补丁与配置是构建行为的唯一真相。
2. 每个外部输入必须声明来源、用途、完整 SHA-256 和身份，使用前逐项校验。
3. 禁止读取历史构建的对象、生成头、链接清单、prelink、payload 或 boot 作为新构建输入。
4. 本轮生成的中间件允许传递；固定外部原件及派生件可从明确列出的路径读取。
5. 缺失、哈希不符、补丁失败、工具不符或验证失败必须立即停止，不搜索替代、不静默回退。
6. 新鲜随机值及包含它们的输出禁止进入缓存；随机性污染必须传递到实际消费它的下游节点。
7. 私钥、密钥材料和设备标识禁止进入 Git、缓存、日志、manifest 或比较报告。
8. 固定工具链及影响输出的环境；未证明输入闭包的节点禁止跨运行缓存。
9. 实际读取的依赖决定图；官方工具若不可拆分，必须合并动作为一个原子节点。
10. 产物构建成功不代表发布、设备写入、运行或硬件验收获授权。

## 2. 目录与数据边界

- `out/<target>-<时间戳>/`：每次运行的新目录，存交付产物、日志、检查和 `manifest.json`。
- 时间戳采用 UTC `YYYYMMDDTHHMMSSZ`；重名时失败，用户须指定另一个新目录。
- 比较和绑定所需中间件保留在本次交付目录 `intermediates/`，manifest 记录相对路径、长度及哈希；其余临时工作区成功后可释放。
- `out/build-cache/objects/sha256/<sha256>`：本机受控、不可变的输出内容对象。
- `out/build-cache/actions/<action-key>/manifest.json`：动作键到完整输出对象列表的不可变索引。
- `out/_archive/`：历史产物及脚本的只读归档，不允许新配方读取；保留原始引用和校验记录。
- 交付目录、缓存和归档均不得在构建期间自动删除或覆盖；删除前遵守项目保留策略及授权。
- 缓存可重建但不是交付物；归档可否删除须按证据保留策略决定，不以可重建为由推定可删。
- Apple 组件及含其内容的镜像仅留本机受控 `out/`；禁止上传 Git、远程缓存、CI artifact 或 Release。
- OEM 私有二进制、受限 seed、私钥、设备标识及含敏感路径的日志按来源和项目权限限制，不得外发。
- 清单、哈希或日志也可能泄露敏感信息；分享前必须审查，随机种子明文绝不记录。

## 3. 入口 CLI

统一入口规格为 `build --target TARGET [--out PATH] [--reproduce MANIFEST] [--cache MODE] [--jobs N] [--log PATH]`。
命令名是规格占位；实现可以使用项目现有语言和脚本路径，不修改官方入口语义。

| 参数 | 必填与默认 | 契约 |
| --- | --- | --- |
| `--target TARGET` | 必填 | 选择项目明确支持的目标；未知目标立即失败，不猜测。 |
| `--out PATH` | 默认 `out/<target>-<时间戳>/` | 只接受 `out/` 内不存在的新目录；必须原子创建，禁止覆盖。 |
| `--reproduce MANIFEST` | 默认不比较 | 参考 manifest 只作只读比较，不提供构建输入；先检查输入身份再比较新输出。 |
| `--cache {off,shadow,on}` | 默认 `off` | 分别为不使用缓存、仅观测、校验后复用；资格及错误规则见第 7 节。 |
| `--jobs N` | 默认 `1` | 正整数，并行上限；不得改变依赖顺序、输出或失败判定。 |
| `--log PATH` | 默认 `<out>/build.log` | UTF-8 日志，只允许新路径；记录命令结果及首错，禁止输出密钥、标识及随机明文。 |

- 目标具体输入经既有官方配置和明确本地输入路径指定；禁止从参考 manifest 自动取输入。
- 命令执行前验证路径、目标、输入、版本和 pin；失败不得写成功 manifest。
- `0` 成功；`2` 对照不一致；`3` 必需输入缺失、参数或 pin 不符；`4` 缓存损坏或同键冲突；`5` 构建、工具、输出检查或报告写入失败。
- 多个错误并发出现时记录首个已观察错误，停止调度依赖节点；已运行任务收尾后返回该错误码。

## 4. 节点契约

所有节点共同要求：输入先验 pin 和身份，输出经检查后才交下游；键含第 5 节公共字段。
以下仅列目标实际使用的边；任何失败都阻止依赖节点和成功 manifest。

| 节点 | 输入类型 | 必须输出 | 键的节点特有部分 | 失败与缓存 |
| --- | --- | --- | --- | --- |
| `kernel` | 固定源码及头闭包、配置、组件、patch、宏、工具 | native kernel、链接/符号检查 | 源码与生成器、patch 顺序、配置、宏、链接参数及实际依赖身份 | 补丁/编译/链接/调用点失败即停；闭包和确定性证明后可缓存。 |
| `prelink` | kernel 输出、固定 kernelcache、工具及 prelink 参数 | prelink 镜像、组成和符号报告 | kernel 实际摘要、kernelcache 摘要、roots、地址及全部参数 | 身份/预链接/符号检查失败即停；满足共同资格可缓存。 |
| `adt` | DTS 及递归 include、目标 OS 身份、boot-args、root matching、生成器、熵 | ADT、属性与身份检查 | DTS/配置/生成器及精确参数 | 身份或生成失败即停；新鲜随机 ADT 禁止缓存，确定性且无秘密时可缓存。 |
| `payload` | prelink、ADT、trust、可选 seed、菜单及打包参数 | payload、完整成员清单 | 实际上游摘要、各成员路径/摘要、容量和格式参数 | 成员/身份/容量失败即停；含随机或秘密污染时禁止缓存，否则可缓存。 |
| `bootimg` | payload、固件 FD、固件 DTB、shim、header 和工具 | boot 镜像、header/预算报告 | 实际输入摘要、格式/布局/压缩参数 | 打包/header/分区预算失败即停；随机或秘密污染时禁止缓存，否则可缓存。 |
| `seed` | 固定外部 seed、回执、编码/逻辑摘要及 UUID，或明确生成配方 | 已验证 seed 及身份/生成回执 | 编码和逻辑摘要、UUID、生成参数与工具 | 缺失或身份不符即停，不得自动新建；仅确定性、非敏感输入输出可缓存。 |
| `firmware` | 固定固件源码/submodule、OEM 输入、patch、目标配置及工具 | FD；仅实际生成时包含 DTB；验证报告 | 源码和 OEM 摘要、patch 顺序、defines、目标及工具 | preflight/构建/FD 或 DTB 检查失败即停；非敏感且确定时可缓存。 |
| `trust_policy` | 固定 trust、OS 身份、policy、公钥及验证工具；签名时另有私钥 | 已验证 trust/policy、公开身份和校验报告 | 公开输入摘要、OS 与公钥身份、验证参数 | 身份/签名失败即停；私钥参与的动作一律不缓存，纯公开确定性验证可缓存。 |

- `kernel` 仅在实际使用时依赖 seed UUID 或 policy；`payload`、`bootimg` 同理只消费显式输入。
- 若节点处理设备标识或产生包含该标识的内容，该动作及其污染下游禁止缓存。
- 上述可缓存均以完整闭包、受控环境、可重复性和敏感内容许可已证明为前提。
- 不可拆分的合并动作取所有成员输入与输出的并集；任一成员不可缓存则整体不可缓存。

## 5. Action key 与序列化

- 算法固定 `SHA-256`；键为 `SHA256(UTF8("unixnu-action-v1\n") || canonical_json)` 的 64 位小写十六进制。
- `canonical_json` 为 UTF-8、无 BOM、无尾换行、无多余空白的 JSON；禁止浮点数、NaN 和重复键。
- 字符串按原 Unicode 码点编码，不做 Unicode 归一化；引号、反斜杠分别转义为 `\"`、`\\`。
- U+0000–U+001F 一律转义为小写 `\u00xx`；其余字符直接 UTF-8 编码，不转义斜杠，拒绝孤立代理项。
- 对象键按 Unicode 码点升序；数组保序；整数用十进制最短表示，布尔和 null 用 JSON 标准字面值。
- 根对象必须使用 `key_version,node,target,variant,recipe_version,recipe_files,repositories,inputs,upstream,patches,config,macros,argv,tools,environment,path_mapping`，无项用空数组或对象。
- 记录 `key_version`、节点名、目标/variant、配方版本，以及实现和依赖脚本的内容摘要。
- 配方语义、序列化或依赖闭包规则变化必须提升相应版本，从而使旧键失效。
- 记录所有仓的 revision、脏树实际内容摘要、submodule、配置、宏及所有影响输出的环境。
- 记录有序 argv、补丁/series、配置片段、archive 及上游实际输出的路径、类型、长度、内容 SHA-256。
- 记录工具可执行文件、解释器、运行时、SDK 和相关动态依赖的版本及内容摘要。
- 记录 locale、时区、时间基准、工作目录映射及影响结果的并发/工具参数；不得以 mtime 代替内容。
- 文件输入包括逻辑路径、类型、长度、内容摘要和规范化权限模式 `mode & 0777`。
- 路径使用已声明根名加相对路径、`/` 分隔；去除 `.`，拒绝绝对路径、`..` 和规范化后碰撞。
- 实际宿主路径若影响输出，必须固定映射；不能固定时将实际值加入键且不对外暴露敏感路径。
- 目录须递归记录完整成员列表及模式，按规范路径码点排序；顺序有语义的输入列表仍保序。
- 符号链接记录类型、链接文本及解析目标的完整输入闭包；拒绝逃出声明根、悬空和循环。
- 权限、链接文本或目录成员变化均改变键；非普通文件、目录、符号链接输入必须拒绝。
- 生成头先由受控生成动作产生，其实际内容摘要进入消费节点键；未闭合隐式 include 禁止缓存。
- 私钥、设备标识和随机值不得写入键材料；涉及它们的动作不缓存，不以公开指纹代替私钥依赖。

## 6. Manifest schema

成功后在本轮输出原子发布 `manifest.json`；以下示例中的摘要为结构占位，不是有效 pin。

```json
{
  "schema_version": 1,
  "target": "example-target",
  "recipe_version": "1",
  "inputs": [{"path":"source/kernelcache","sha256":"<64-lowercase-hex>","kind":"kernelcache","bytes":123,"source":"pinned-release"}],
  "tools": [{"name":"compiler","version":"pinned-version","sha256":"<64-lowercase-hex>"}],
  "macros": {"FEATURE":"0"},
  "patches": [{"path":"patches/01.patch","sha256":"<64-lowercase-hex>"}],
  "outputs": [{"path":"boot.img","sha256":"<64-lowercase-hex>","bytes":456}],
  "nondeterministic": [{"path":"adt:/chosen/random-seed","kind":"random","length":32,"comparison":"exact-field","propagates":["payload.img","boot.img"]}],
  "repositories": [{"name":"core","commit":"<full-commit>","dirty":false}],
  "environment": {"locale":"C","timezone":"UTC","epoch":"<declared-value>"},
  "inspection": {"boot_header":{},"fat_members":[]},
  "checks": {"boot_header":"pass","members":"pass","identity":"pass","link_calls":"pass"}
}
```

- 顶层所有示例字段均必填；不适用的 `inputs`、`patches`、`macros`、`nondeterministic` 使用空数组或对象。
- `schema_version` 是整数 `1`；未知版本或必填字段缺失必须拒绝，`target` 和 `recipe_version` 非空。
- `inputs` 每项必须含逻辑 `path`、完整小写 `sha256`、`kind`、`bytes`、`source`；列表覆盖实际输入。
- `tools` 列出每项实际工具及版本和摘要；运行时、SDK 与动态依赖按同样结构列出。
- `macros` 是实际宏值 map；`patches` 数组按应用顺序记录路径和摘要。
- `outputs` 每项含本轮相对路径、原始 SHA-256 和字节数；必须覆盖交付文件及独立节点产物。
- `nondeterministic` 每项标注精确结构位置、类别、长度、比较规则和实际传播输出；不得记录随机明文。
- `repositories` 记录全部源码 revision、脏状态及脏内容摘要；`environment` 包含所有影响输出的受控值。
- `checks` 必须记录实际适用的 header、完整成员、身份、链接调用点及预算结果和报告位置。
- `inspection` 记录 boot header 全字段及递归 FAT 成员的路径、类型、大小和逐成员摘要；检查器机器校验必填字段、文件实际大小和摘要、嵌入与独立输出绑定及适用的调用数。
- seed 另记录编码与逻辑摘要、容器和卷 UUID；缺少必要身份时失败，不能填写推测值。
- manifest 可含敏感本机路径或受限摘要，必须留本地；可分享副本须先脱敏且不能改变原始证据。

## 7. 缓存模式与并发

1. `off` 不查、不读、不发布缓存；全部节点执行。
2. `shadow` 算键并只读核验已有索引和对象，记录 hit/miss/ineligible；全部节点仍执行，不发布缓存。
3. `on` 先核验资格，再按键查本机受控索引；仅 action 路径不存在才是 miss。
4. 命中必须逐项核对 schema、精确键、期望路径集合、类型、长度、权限及每个对象 SHA-256。
5. 对象必须复制或安全物化到本轮工作区，禁止通过可写硬链接修改缓存；身份及最终 verify 仍须执行。
6. miss 在独立临时区执行，构建前后校验只读输入快照；全部输出与节点检查成功才可发布。
7. 先在同一文件系统暂存并校验所有对象，再用原子、不覆盖方式发布对象及完整 action manifest。
8. 同键发布竞争中，输者逐项比对已发布记录及实际对象；完全相同才接受，否则退出 `4` 并保留证据。
9. 缺对象、摘要或权限不符、记录不完整/损坏、键冲突均退出 `4`；禁止当 miss、覆盖或自动删除。
10. 中断留下的临时文件不是 action；不能识别为完整已发布记录，且不得自动清理历史证据。
11. SHA-256 只检出内容损坏，不认证来源；缓存目录权限或来源不可信时禁止使用。
12. 日志必须区分 shadow 的预测 hit 与实际复用；缓存命中不能称为独立重建。
13. 并发测试各用新建隔离测试缓存及同步屏障：同键同内容两进程均成功且仅发布一个 action；同键不同内容一方退出 `4` 并保留双方证据；中断不得产生可命中条目。另测同名新交付目录恰好一个创建者，其余失败且不覆盖。

## 8. 确定性与差异传播

- 正式构建必须使用规定的新鲜随机源，不得为复现固定熵或复用随机 ADT。
- 随机种子只记录位置、长度和安全摘要；新鲜随机输出及实际依赖下游每次重建、不缓存。
- 时间戳尽量固定；仅事先声明且可定位、与身份和执行无关的元数据时间可获比较例外。
- 非确定性必须逐项记录来源、位置、规则及下游传播；原始文件摘要必须保留。
- 仅当精确结构定位且证明全部差异由允许项及其容器传播产生，才可判为语义一致。
- 不允许把整个 ADT、payload、boot 或任意未解析区域作为差异白名单。
- UUID（包括卷、根匹配及生成 UUID）、boot-args、trust、policy、链接成员和实际调用点绝不当随机差异。
- 固定 seed 的编码/逻辑内容及 UUID 必须一致；生成新 UUID 即身份变化，按不一致报告。
- 签名、安全时间、宏、补丁、固件身份及未解释的机器码差异同样必须失败。
- 原始输出全部逐字节相同才叫逐字节复现；允许项解释完全时只叫语义一致。

## 9. 比较器与金标准

唯一公开比较器 CLI：`compare --baseline MANIFEST --candidate MANIFEST --json NEW_PATH [--allowlist W]`；boot 比较是内部子模式，不另设公开退出码契约。
两个 manifest 和关联文件只读；报告必须写新路径，禁止覆盖；目标与输入身份先比较。
返回 `0` 表示逐字节一致或证明的语义一致，`2` 表示产物差异，`3` 表示必需输入缺失，`5` 表示工具、参数、解析、校验或报告写入失败；存在但损坏的 JSON、缺必填字段及文件与自身 manifest 不符均为 `5`。
stdout 逐项输出 `PASS|ALLOW|DIFF|ERROR <路径或字段> <说明>`，末行输出 `RESULT byte_identical|semantic_equal|different|error`。
JSON 必含 `schema_version`、`baseline`、`candidate`、`comparison`、`differences`、`unexplained_ranges`、`verdict`；两侧含 boot/payload/ADT/trust/prelink 原始大小、摘要、header 全字段及 FAT 清单；`differences` 含路径、字段、偏移、两侧摘要、分类、规则及传播证据。报告无法写入时 stderr 报错并退出 `5`。
自比必须 `0/byte_identical`；自洽的已知产物差异 `2/different`；缺输入 `3/error`；解析失败 `5/error`。每种情况均断言退出码及 JSON verdict（报告本身无法写入时除外）。

- 比较 boot header 全字段、组件偏移/大小/摘要、padding 和尾部；拒绝不支持的版本及越界。
- 递归比较 payload 全部文件及目录、路径、类型、大小、摘要、属性、布局和未分配区域。
- 比较 ADT 全部属性及 root matching、完整 boot-args、trust/policy、seed 编码/逻辑摘要及 UUID。
- 结合独立的 native/prelink 报告比较符号、链接组成、实际调用点、undefined imports 和预算。
- 必须解析差异并证明传播；压缩或校验变化无法完整解释时返回 `2`，未知格式返回 `5`。
- 报告禁止包含镜像内容、随机明文、私钥或设备标识；原始摘要及例外说明均须保留。
- 金标准先对每个活动目标采集实际命令、版本、输入、产物及上述检查；旧产物只作只读对照。
- 先对金标准自比并验证比较器负样本，再每次只迁移一项并与同目标金标准比较。
- 构建两次必须使用不同新目录；失败保留首错和报告，未证明差异不得宣布等价。

## 10. 迁移阶段 0–4

**先行为保持，再改行为**；每阶段完成后才进入下一阶段，变化范围须能从差异报告追溯。

| 阶段 | 内容 | 退出判据 |
| --- | --- | --- |
| 0 源码闭包 | 盘点活动目标、历史变换、生成头、链接、许可和金标准。 | 每项有固定来源、仓内源码/补丁或明确 blocked；历史产物仅作对照。 |
| 1 单入口 | 普通函数封装真实官方动作；先保持 argv、顺序、环境及行为。 | 两个新目录重建、对金标准比较；缺输入/坏 pin 失败；访问证据排除历史构建输入。 |
| 2 补丁化 | 把已闭合的目标差异改为有序源码补丁和明确开关。 | on/off 实际调用点、符号、成员及身份符合配方；所有差异逐项解释。 |
| 3 输入标准化 | 规范 seed、固件、IPSW 派生件及工具身份；先 shadow，再逐节点启用缓存。 | 缺失/篡改、键变化、损坏、竞争、随机传播和命中重建均通过测试；不合格节点禁用缓存。 |
| 4 历史归档 | 已迁移目标切断旧链，标记历史为只读；不删除历史。 | 隔离旧产物及旧脚本重建并比较；未迁移目标明确 blocked，原证据可追溯。 |

- 输入 pin 从阶段 1 起即必需；阶段 3 是标准化扩展，不是前期免检许可。
- 实质改变启动链、DMA/IOMMU、锁或并发前须取得项目要求的明确 brief 和专项审查。

## 11. 新设备接入材料

- 采用固定 UniXNU revision 的官方 schema；`board.toml` 按实际支持填写 `[kernel]`、`[ipsw]`、
  `[ipsw.sha256]`、`[firmware]`、`[device_tree]`、`[payload]`、`[package]` 和组件选择。
- 另提供官方支持的 feeds/lock、设备 DTS、defconfig、补丁 series、组件与固件配置；不猜测硬件值。
- 提供 IPSW 来源、产品/build、原件及派生件 SHA-256 和身份；只用有权使用的本地材料。
- 提供 OEM 二进制来源和哈希、固件源码 revision/submodule、seed 来源/回执/编码与逻辑哈希及 UUID。
- 需要签名时提供本地受控私钥和公开验证身份；不将私钥、设备标识放入仓库、缓存或报告。
- 提供固定版本的构建工具链、依赖/SDK、locale、时区及工作目录映射；按实际配方准备 macOS 或 WSL。
- 在现有目标配方支持的配置范围内，仅更换上述板级配置、源码补丁和固定输入即可，无需改机制代码。
- 如官方 schema 或现有配方不支持所需动作，必须明确新增受审配方；不得伪称只靠配置即可完成。

## 12. 实现骨架与不做事项

```text
main(options):
    inputs = validate_explicit_inputs_and_pins(options.target)
    work = create_new_output_directory(options.out)
    results = execute_actual_dependency_graph(inputs, work, options.jobs, options.cache)
    verify_all_outputs_and_official_checks(results)
    if options.reproduce: compare_reference_without_importing_inputs(results, options.reproduce)
    publish_success_manifest_atomically(results)
```

```text
node(inputs, cache_mode):
    snapshot = validate_and_snapshot(inputs)
    key = action_key(snapshot) if eligible(snapshot) else none
    if cache_mode == shadow and key: record_validated_shadow_lookup(key)
    if cache_mode == on and key and hit(key): return validate_and_materialize(key)
    result = execute_in_private_workdir(snapshot)
    verify_outputs_and_unchanged_inputs(result, snapshot)
    if cache_mode == on and key: publish_immutable_or_compare_race(key, result)
    return result
```

- 不引入 Blueprint、DSL 或通用输入解析器；不编造官方工具或配置字段。
- 不改变官方 `package.sh` 或 `release` 的通用语义；仍运行适用的官方 verify。
- 不删除历史产物，不把历史产物改名为外部输入，不把缓存当交付物。
- 本规格不实现、不构建、不操作设备，也不以主机比较替代独立最终验证。
