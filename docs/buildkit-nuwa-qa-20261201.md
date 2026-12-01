# buildkit 与 nuwa 接入问答（2026-12-01）

buildkit 已迁移至独立仓，本文为迁移前记录。

状态：`self-checked`，静态核对；未构建、未接设备，未独立复核。设备仓核对基线 `585f6700b34d3ab66daa008911a124421970003a`，共享实现引入于 `43a0ebf8`；固定 UniXNU 检出 HEAD 为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，该检出有既有子模块工作树改动。

以下 buildkit 和三份设计文档均实际读取。nuwa 自有脚本不在本机型工作范围内，本次未直接核读；问题中关于单脚本、CHMH、固定 ADT、head/tail 断言及字节稳定的描述均作为待 nuwa 项目验证的前提，不当作已经证明的事实。本仓历史交叉记录 `docs/root-uuid-alignment.md:179-180,186-188` 只支持 nuwa 曾有自有 ADT packer 和 CHMH digest 链，不能证明当前脚本或可复现性。

## Q1：bootimg 与 vendor_boot

**结论：可以在现有 `bootimg` 注册槽接入不同打包工具，但文档契约需最小扩展并评审；不必新增共享逻辑名。** `tools/buildkit/pipeline.py:10-11,37-39` 固定五个槽，`tools/buildkit/steps/bootimg.py:1-5` 只按 `bootimg` 查询并调用；`tools/buildkit/adapter.py:13-19,22-26,36-46` 未限定镜像格式，项目可在该槽注册实际的 `vendor_boot` 命令或 Python 函数，参数由项目适配器提供，不是现成的共享 `--format` 参数。`docs/build-system-design-20261201.md:27,88` 仅描述 enuma 的 `boot.img`/FD/DTB/shim，不能冒充现有 portable 格式契约已覆盖 vendor_boot。

固定基座 `UniXNU/scripts/unixnu/cli.py:65-76` 的确提供独立的 `bootimg` 和 `vendor_boot --stock` 命令；`UniXNU/scripts/unixnu/vendor_boot.py:43-52,87-115,121-155` 限定 v4，重建时会改 header 的 ramdisk size/address、表项和 AVB footer，因此不能普遍声称完整 head/tail 字节不变。项目应按实际工具、实际模板逐段检查规定不变区域、所有允许变更及预算。此提案仅扩展 `bootimg` 槽的格式契约，不改变 boot 链；**共享契约及具体打包验证需评审**。若实际改变启动链行为，还须专项 brief 与 deep review。

## Q2：是否必须每节点调用独立程序

**结论：可以同一可执行文件多次注册；不可强拆不可分割的原子动作。** `tools/buildkit/pipeline.py:10-11,47-56` 当前依次调用每个槽一次，而 `adapter.py:36-46` 对 CLI 每次都调用 `subprocess.run`；两套 `ToolSpec` 可各有不同逻辑名及 argv 子命令，指向同一可执行文件。`tools/buildkit/README.md:9-18,24-35` 要求五槽，不限制可执行文件唯一归属；CLI 输出映射按各自 `spec.name` 指定。对同一 Python callable 也没有唯一归属限制，但每槽仍单独调用。

`docs/build-system-design-20261201.md:30-34` 和 `docs/build-refactor-steps-20261201.md:151-155,183-187` 明确不可为了节点图拆官方不可分割动作。若 nuwa 真实命令不能单独完成 payload 与 vendor_boot，不应虚构空操作或多跑整个动作：可用 `tools/buildkit/README.md:37-48` 现有通用 target 接口包装为一个原子动作，单独记录所有真实输出与依赖；缺点是当前 `Pipeline` 五槽粒度及节点缓存均不可用。未来让固定 Pipeline 支持按实际图选择/合并槽是**最小接口扩展，需评审**，不是新增逻辑名。另一个实际限制是 `pipeline.py:10-11` 将 firmware 排在 bootimg 后，不能假定该固定顺序满足所有真实依赖。

## Q3：模板片段的输入边

**结论：可以作为普通显式外部输入，不需要新专用字段。** `docs/build-system-spec-portable-20261201.md:9-10,81-86,119-128` 要求每个外部输入的来源、用途、身份及完整 SHA-256，键覆盖实际输入、参数和上游输出；`tools/buildkit/manifest.py:55-69` 当前骨架只强制输入 `path`、`sha256`、`kind`，并不验证文件内容或强制记录完整来源/大小，须由项目 `validate` 补齐实际核验。

项目应对实际读取的完整 stock 模板声明来源、大小、哈希及身份；如果脚本确实分别读取 head/tail，也分别声明和校验，并记录生成它们的模板、偏移、长度和提取参数。不得把历史构建输出伪装成外部原件。`Pipeline.validate()` 仅返回传入 inputs（`pipeline.py:37-42`），不能代替项目校验。**无共享接口扩展；具体打包及模板校验需评审。**

## Q4：ADT 的确定性

**结论：规格按真实动作的可重复、安全复用语义判断；不只是检查是否调用随机源。** `docs/build-system-spec-portable-20261201.md:14-17,60-63,70-72,148-159` 区分新鲜随机污染与确定、无秘密且闭包已证明的动作；时间、环境、工具、未声明输入等也可能导致非确定。不得因为输出碰巧相同就把规定的新鲜熵固定或复用（同文 `:150-151`）。

若 nuwa 经过源码核验和独立重建证明固定父 ADT、CHMH 重绑及所有输入/工具/环境均受控，且未违反该目标的新鲜熵要求，可将其实际动作标为 deterministic；但现成 `Pipeline.node()` 在 `tools/buildkit/pipeline.py:52-56` 无条件写入 `["adt.random-seed"]`，无法正确表达这一事实。项目可用现有通用 target 返回准确的 `NodeResult.nondeterministic`，或等待支持项目声明及传播的**最小接口扩展，需评审**；不得仅为命中缓存覆盖安全策略。若沿用当前 Pipeline，保守标记会阻止发布缓存，未来修通节点缓存后其污染消费者也须重建，代价为性能而非语义变化；是否接受由项目决定，目前它根本没有节点级缓存。

## Q5：action key 接线

**结论：未接线；可以做独立 key 等价性自测，不能声称 Pipeline 已启用节点 action key。** `tools/buildkit/pipeline.py:44-45` 恒返回 `None`；`tools/buildkit/actionkey.py:40-59` 存在序列化与哈希函数，`tools/buildkit/conformance.py:8-12` 可比较显式 key 输入及计算结果；`tools/buildkit/cli.py:47-53` 只对 target 的非空 key 查缓存。`tools/buildkit/tests/test_pipeline.py:43-55` 的测试代码也断言该 Pipeline 不创建缓存；这里仅核读测试源码，未执行。

项目可用相同完整输入数据分别调用 `action_key` / `assert_key_parity`，测试相同输入同键、实际影响输出的变化异键，结果只能证明样本的序列化一致，不证明闭包、安全性或流水线接线。后续须先按真实节点收集已验证的配方、输入、工具、环境及上游实际输出（`actionkey.py:7-9`），逐节点先判资格再调用函数，传播随机/秘密污染，再接查找、输出核验及发布；这是**共享缓存机制的最小接口和逻辑扩展，需评审**，非新增逻辑名。

## Q6：equivalent 缺失

**结论：当前不可以由共享比较器输出语义等价。** `tools/buildkit/compare.py:10-20` 仅比较若干 manifest 字段并返回 `identical` 或 `different`，`allow` 只回显、不处理；`:52-54,67-70` 虽有 `equivalent` 输出/退出分支，但现有比较函数不可达。构建入口 `tools/buildkit/cli.py:78-79` 对 `--reproduce` 仅接受 `identical`。manifest 比较的 `identical` 也不能替代镜像结构完整验证。

应按 `docs/build-system-spec-portable-20261201.md:148-175` 与 `docs/build-refactor-steps-20261201.md:16-20,291-304`，仅在已定位且事先获准的字段差异、所有容器层传播及剩余字节均有完整证据，且身份、boot-args、trust/policy、链接及调用点等不变时，判 `semantic_equal`；保留两侧原始哈希，未知差异失败。实现前项目可另附经评审的格式感知外部报告，表述「独立报告证明语义一致、非逐字节一致」，同时保留共享比较器 `different` 原结果，不能把 `--allow` 或 `--reproduce` 当成功。增加格式解析和传播证明是**比较器新逻辑及可能的最小接口扩展，需评审**。

## Q7：缓存资格缺口

**结论：本阶段所有真实项目应使用 `--cache off`；隔离的 shadow 只能作有限观测，不能声称有效命中预测。** `tools/buildkit/cache.py:35-54` 校验键、简化 manifest 和 blob 大小/hash，路径集合仅在调用方传 `expected_paths` 才检查；`cli.py:47-49` 调用时未传。`cache.py:56-60` 只在发布时拒绝非空 nondeterministic，查询时不核验污染或资格；`cli.py:56-60,76-77` 可以在执行检查之前物化命中。具体缺口：

- 无逐节点输入闭包与真实访问、工具/解释器/SDK/动态依赖、环境及路径映射的资格证明，也无构建前后输入快照一致性检查；`Pipeline.key()` 当前仍为空。
- 无随机、秘密、设备标识及其下游传播的查找前资格判断；无敏感输出许可、缓存来源与权限可信性判断。
- 无完整期望输出集合强制传递、输出类型及权限/符号链接校验；简化 manifest 也未承载规格所需完整 provenance、检查报告及结构身份（`manifest.py:34-70`，规格 `:121-128,134-145`）。
- 命中后的身份、安全、官方 verify 等检查未由共享 CLI 强制执行；publish 不证明节点检查或输入快照已完成；当前缓存是一整个 target，不是五个独立节点。

当前 `Pipeline` 的 shadow 因 key 固定为空，只记录单条 `ineligible` 然后仍执行（`cli.py:47-60`），不能观测节点级 key/hit；通用 target 若自行返回 key，shadow 会只读 lookup 且实际执行，但上述缺口使其只能在受控隔离测试缓存下作未认证诊断，不能证明符合规格。`--cache on` 对现成 Pipeline 因 key 为 None 实际不复用，也不得将此误认为全局安全：其他 target 可返回非空 key。补齐为**缓存资格及校验的新逻辑与最小接口扩展，需评审**；无新增逻辑名。

## Q8：节点表与不拆原则

**结论：design 文档当前已一致，不需要重修该表；另两份文档有待统一。** `docs/build-system-design-20261201.md:15-17,25-34,81-89` 把 kernel+prelink 放在 `definition`，ADT 放在 `payload`，只将它们列为概念子步骤；此前提交 `585f6700` 的统一在本次核对基线中仍在。权威执行计划同样规定实际不可拆时合并（`docs/build-refactor-steps-20261201.md:151-155,181-187`），以不拆不可分割的真实动作为准。

真实残留是 `docs/build-system-spec-portable-20261201.md:53-72` 的表仍以 `kernel`、`prelink`、`adt`、`seed`、`trust_policy` 为节点列名，虽在 `:72` 允许合并，仍与 design 的固定可注册节点命名不一致；`docs/build-refactor-steps-20261201.md:217-229,233-239` 仍用独立 `kernel`/`prelink` 和 `adt` 举节点缓存示例。后续应将这些表述明确改成概念子动作或具体可拆工具的条件示例，并以实际已注册槽与真实原子边为准；此处只记录待修，不在本轮擅自改变 portable 规格。**文档澄清需普通评审；若要实际新增可注册逻辑名则是共享接口变更，须另行评审。**

## 本次未实施的共享层工作

1. 格式无关 `bootimg` 槽契约、真实依赖排序/合并动作及按需槽选择。
2. 实际节点级 action key、确定性/敏感性传播和完整缓存资格与命中验证。
3. 格式感知比较器、精确白名单和容器差异传播证明。
4. portable 节点表及步骤 5–6 独立节点示例的粒度统一。

以上均为待修项，不代表已获接口或启动链行为变更授权。
