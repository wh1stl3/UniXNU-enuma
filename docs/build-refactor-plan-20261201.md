# enuma 构建重构方案（2026-12-01）

状态：方案，`self-checked`；尚未实施、构建或独立验证。本文阶段是构建重构阶段，不是设备 bring-up 阶段；不授权设备操作。

## 现状与目标

`scripts/package.sh` 是通用入口，通过固定基座的 `unixnu release` 执行官方流程；`board.toml:45` 的默认 archive 仍调用 `scripts/replace-sheng-ufs-r64.sh`，其 `candidates/shengufs-r64-source-20261129/input-pins.json` 依赖 `/root/enuma-step10/...` 旧构建树的生成文件和头文件。日常脚本又依赖先前 `out/` 的编译命令、对象、链接清单、payload 或 boot，输入闭包不能仅从当前仓库推导。

目标是从固定版本源码和明确、验 hash 的外部输入，在新工作目录中生成内核、prelink、ADT、payload 和 boot；不是改变官方 `release` 的通用语义，也不主张恢复镜像等于持久 UFS 根。

不变量：

1. 仓库源码、固定上游 commit、明确的源码补丁及配置是构建行为的唯一真相；源码改动不能只留在历史 `out/`。允许当前构建内的中间产物，不允许把历史 `out/` 的 boot、payload、prelink、对象、链接清单、生成头或源码快照作为新构建输入。
2. 每个外部输入逐个声明路径、用途、完整 SHA-256 和来源；仓库输入记录 commit 和补丁哈希。输入不存在、哈希不符、补丁无法干净应用、工具或版本不匹配即停止，不搜索替代、不静默回退。独立环境不可用时报告缺项，不用旧构建树补洞。
3. 固定基座、共享仓和固件仓 revision，记录工具二进制哈希及版本、依赖版本和影响输出的环境、命令、工作目录映射、locale、时区与时间基准。阶段开始及长构建后检查上游 HEAD，记录 HEAD 与实际 pin；不自动更新 pin。`UniXNU/` 保持只读。
4. 有权限或保密约束的外部材料仍是显式输入，不因无法入库就复制进源码仓。私钥与设备标识不进 manifest 或 Git；manifest 若含本地敏感路径，只留本地并在分享前审查。
5. 源码、编译宏及实际链接调用点必须一致；关掉某宏不等于源文件未参与编译。构建结果不自动授权上机、发布、UFS 接管或提升阶段。

## 阶段 0：先清点并提交仍使用的源码差异

**性质：后续阶段的前提；此阶段不改构建行为。** 以机型记录及主控确认的当前使用候选为范围，沿每条链递归核对 source、include、宏、脚本内字符串替换、生成文件来源和旧 link 命令；逐项建立「候选 / 基座 commit / 改动 / 当前路径 / 入库路径或生成方法 / 状态 / 责任人」清单。实际新增或变更的源码差异按许可归属转成设备仓内源码或补丁并提交；禁止把 Apple 派生产物或编译输出提交进去。无法重建的源码明确标阻塞，不能以固定旧对象或把旧 `out/` 改名为输入绕过。

**先核对清单（已观察到历史输出依赖，不等于已证明下面每个文件只有一份或都是未入库差异）：**

| 使用链 | 历史树中的待核对项 | 已知仓内部分与边界 |
| --- | --- | --- |
| DataArk `candidates/data-ark-20261201/build.py:16-24,57-65,111-159` | `out/keystore-panel-20261127-r1/kern_exec.c` 及其 `*.h`/`*.inc`；`out/bootprogress-live-wait-lsd-r13/video_console.c`、`live-banner.inc`、`live-raster.h` 及依赖；旧链接清单和命令 | `patches/xnu/enuma-data-ark.patch` 只在已有 `native_owner_data_prepare` 代码上加 hook；`package/EnumaDataArk*.c` 不是其完整祖先闭包。脚本还在内存中修改面板两个调用点及行数；需将每个祖先差异与对应仓内源码逐项比对后列出真正仅存 `out/` 的部分。 |
| live wait / 面板 `candidates/bootprogress-live-banner-20261128/build.py:23-26,144-166` | 祖先 `video_console.c`、`renderer.inc`、display events 和生成的 `sys_ulock.c` 等 | 候选目录包含部分 `.inc` 与头文件；核对所有祖先变换及生成 include 链，不能仅保存最终局部片段。冻结的 live-banner 候选仍不得部署。 |
| MEDIA / store evidence `candidates/ufs-media-panel-20261130/build.py:22-24,83-100,105-119`、`candidates/ufs-store-evidence-20261130/build.py:24-105` | r13 面板源码和链接计划，r64 archive 对应源码及头；构建脚本内的 `NativeUfs.cpp`、`RootLayout.h` 定点变换 | r64 的 `candidates/shengufs-r64-source-20261129/Source/` 已有固定源码快照；MEDIA/evidence 自身也有仓内头和脚本变换。逐项核对源码闭包，不把快照和生成头一律判为缺失。涉及驱动初始化、DMA 或并发的实质迁移另须明确 brief 和 `deep_reviewer`，本方案不放行行为变更。 |
| Data store `candidates/enuma-data-store-20261201/build.py:21-40,94-145` | r64 源码及链接闭包；脚本内 store、锁和 transport 变换 | 当前工作树已有未提交的候选脚本、测试、记录及 `porting.toml` 改动；保留原状，由其所有者核对后提交。该链涉及 DMA/锁/并发，不在本方案中改动或批准。 |
| seed migration / LS `candidates/seed-ls-directories-20261201/build.py:10-18,21-47` | guest 产出的 seed、回执及其生成步骤，继承的旧 payload/boot 链 | 这些镜像是外部私有输入，不是可提交源码；应还原可公开的生成步骤和差异，单独记录原始及打包 seed hash 和身份。 |

以上不是完整活动候选名单：阶段 0 必须以实际使用范围补齐，逐文件核对后形成确切「仅存 `out/`」清单；单凭脚本读取路径不能断言源码只存在该处。

- **拟改文件：** `candidates/**`、`package/**`、`patches/xnu/**` 中被确认需保留的源码/补丁；`porting.toml` 同步对应 findings/evidence；现有相关记录中填写清点结论。具体文件以清点结果为准，不改 `UniXNU/`。
- **工作量：** 大，取决于活动候选数和祖先链长度。
- **验证：** 清单覆盖每个活动候选及其传递源码依赖；对照固定上游逐项检查 diff、宏和生成步骤；每项已有可追溯提交或明确不可恢复阻塞，仓内工作树按既有流程提交。代码改动同次更新记录并运行适用的 porting-record 检查；不因文件已提交就声称行为等价。
- **风险：** 遗漏脚本内变换或误把历史生成头当手写源码；高风险代码迁移改变调用或运行行为。
- **失败：** 任一仍使用候选的源码差异、上游基座或许可归属不明；有未解决差异只在 `out/`，或高风险变更未经要求的审查。停止后续阶段，不删历史材料。

## 阶段 1：最小单入口，先做 restore-baseline

- **拟改文件：** 新增 `scripts/build/build.py`；新增针对该入口的 `scripts/tests/` 测试；如需记录代码变更，同步 `porting.toml`。若确定 `board.toml:45` 的旧路径会被实际执行，在设备侧为本目标建立可追溯的干净构建配置或经审查修改设备配置，使其不调用该旧 archive；不修改 `scripts/package.sh` 或只读基座。具体配置文件以阶段 0 的闭包为准。
- **接口：** `python3 scripts/build/build.py --target restore-baseline --out <新目录> [--reproduce <参考manifest路径>]`；其余必要路径、哈希、固定 revision 和工具参数由该配方的显式 CLI 参数给出。`--reproduce` 接受参考 manifest，指定比较对象；不从参考 manifest 隐式提取构建输入、也不把参考产物当构建输入。只接受新的输出目录，失败时不产生成功 manifest。
- **实现：** 本文件内明确调用 `build_kernel()`、`build_prelink()`、`build_adt()`、`pack_boot()` 等普通 Python 函数；`restore-baseline` 自己逐个列明并验证源码树、补丁、配置、工具、固件、Apple 输入等具体依赖的哈希及 revision，不引入通用 `resolve()` 或输入模型。复用固定基座内官方构建、prelink、ADT 和打包工具，实际调用前核对该 revision 的接口；构建工具及生成头从固定源码在本轮新工作目录生成，不读历史 `out/`。不得改写固定基座仓库，构建工作树放新输出目录下。
- **目标：** 仅 `restore-baseline`，保留 `rd=md0-ramblock`，明确匹配所选 restore ramdisk 的 root UUID；其余 boot-args、trust、组件和宏以该配方显式声明并记录，不把 DataArk 或 UFS 持久根混入。生成 `manifest.json`，字段及比较规则见下。
- **工作量：** 中至大；闭包或官方工具依赖旧树时需先解决，不能假设单入口即已可用。
- **验证：** 两个干净目录、同一固定输入及环境，执行完整构建和 `--reproduce`；验证解析后的 boot header、FAT 全部成员、ADT root matching 和 boot-args、trust、预链接/符号及尺寸预算。以访问记录或隔离挂载证明没有读取历史构建产物，仅允许访问阶段 3 所述明确固定的外部输入；分别移除、篡改一个必需输入和工具 pin，确认首个错误非零退出且不产生成功 manifest。
- **风险：** 默认 archive 传递依赖旧树；工具链、随机 ADT 和 FAT 元数据使二进制不一致；restore 根 UUID 错配使镜像等待错误根设备。
- **失败：** 任何未经声明的输入、旧产物回退、散列/版本不符、语义字段不一致、未解释的字节差异、缺失链接调用点或尺寸超限，均不得标记复现成功。

## 阶段 2：DataArk 改为源码补丁加开关

以现有 DataArk 为首条候选：在阶段 0 收齐 `kern_exec`、面板及其祖先差异后，从阶段 1 的固定源码入口按明确配方编译，应用入库的有序补丁并使用 `XNU_ENUMA_DATA_ARK=0/1`；清楚列出额外功能源码、面板增量和 scratch seed 的固定输入，不复制旧 boot 或旧 `link.filelist`。`restore-baseline` 与 DataArk 历史 r13 的功能组合并不必然相同；只有补齐所有必要祖先补丁、配置和 seed 身份后，才可比较旧候选并声称闭包等价，不通过静默带入其他候选实现。

- **拟改文件：** `scripts/build/build.py` 增加明确的 DataArk 配方；`patches/xnu/enuma-data-ark.patch` 及阶段 0 确认的祖先/面板补丁；`package/EnumaDataArk*.c` 和相关头文件仅在闭包核对证明需要时调整；`scripts/tests/test_enuma_data_ark_*.py`、构建入口测试及 `porting.toml`。不默认开启或修改持久 store。
- **闭包判据：** 固定旧候选版本及其 manifest/hash 作为**只读对照**，不作构建输入。分别构建 off/on，从新旧 boot 解析并比较完整 header、FAT 成员名称/路径/大小及每一成员 hash；未声明变化的成员必须逐字节一致。对确有不同的 kernel，核对 prelink 的组成、Mach-O 符号、实际指令和 `_load_init_program` 中 `_enuma_data_ark` 的调用数（off 0、on 1）、面板调用点、undefined imports、启用宏及 patch 序列；差异逐条映射到声明的补丁、开关或已审的非确定性字段。新旧 seed 的压缩和逻辑 hash、UUID 必须一致；ADT、boot-args、trust、policy 不得意外改变。需要时对不同构建目录下可证明仅为路径的调试信息作精确归一化，保留原始 hash 和差异报告。
- **验证：** 先运行 DataArk 实际 writer/metadata 测试及 off/on 构建；两次 on 输出按复现规则比较，再逐成员对照历史包。只对能够举证闭合的旧版本报告等价；主机测试不证明设备 VFS 行为。现有 DataArk 文档标明的启动顺序、并发及 rename/VFS 契约仍须 `deep_reviewer`；最终构建和测试由独立 `verifier` 复跑后才算独立验证。
- **工作量：** 大，取决于 r13 前序差异及 seed 可追溯性。
- **风险：** 补丁遗漏造成表面启用但实际无调用；误迁移锁、启动链或现有诊断行为；把历史包视为新基座。
- **失败：** 祖先链不完整、patch 无法干净应用、未声明成员改变、调用数不符、seed/UUID/trust/policy 不同，或待审高风险契约被当作已批准。停止等价声明及部署。

## 阶段 3：seed、固件、Apple 派生件标准化

- **拟改文件：** `scripts/build/build.py` 各具体配方中的显式参数和逐项检查；相应 `scripts/tests/`；必要的设备输入说明与 `porting.toml`。沿用官方 schema 配置级 pin，不引入另一个配方 DSL。
- **输入清单：** seed 明确生成来源、编码文件与逻辑内容各自的 SHA-256/字节数、容器和卷 UUID、生成工具与回执；固件明确源码仓 commit/submodule、外部厂商文件 hash、构建工具及 FD hash；Apple 材料明确 IPSW 产品/build、原件及所需派生物的完整 hash、提取步骤和 trust 身份。每条配方只列实际需要的项；阶段 1 需用的这些输入从一开始就必须显式 pin，阶段 3 是扩充和规范，不是允许前两阶段使用无 pin 输入。
- **私有边界：** Apple 组件和镜像只留本地 `out/`，厂商二进制经 `.cache/firmware/` 导入不入库；允许这些目录中**明确指定且哈希固定的外部原始/派生输入**，但禁止把旧构建的 boot、payload、prelink、对象或生成源码伪装成外部输入。seed 含私有数据时只留本地受控位置；密钥、ECID、序列号不入库。必要时私有路径和 manifest 留本地。
- **工作量：** 中至大，取决于可重建性及材料可获取性。
- **验证：** 从清晰的输入清单在干净环境验全量 hash、身份及派生关系；seed 编码/逻辑读回一致，固件输出与 pin/配方一致，trust 与所选 OS 一致；缺项、错误 hash、错误 UUID 均拒绝。
- **风险：** 固件输入与生成 FD 混淆、seed 误用 restore/production 身份、泄露私有材料。
- **失败：** 来源/许可不明、原件或派生 hash 缺失、身份不匹配、敏感材料进入 Git 或未经授权的外部存储。

## 阶段 4：历史链只读归档

- **拟改文件：** 历史 `scripts/build-enuma-r*.py`、`candidates/*` 的使用状态说明与相关记录；已迁移配方的调用点从构建入口移除旧链依赖。具体是否移动脚本由实施时确定，保留可追溯路径及 hash；不修改历史输出内容。
- **工作量：** 中，随候选数量变化。
- **验证：** 对所有被迁移的活动目标，在无历史构建产物和旧 r* 脚本访问权限的环境完成阶段 1/2 的构建和输入失败测试；仅开放阶段 3 所述明确固定的外部输入，检查依赖图、调用及文件访问记录。未迁移候选显式标为 blocked/历史，不宣称仍可由新入口重建。
- **风险：** 误归档仍在使用的配方或破坏证据引用。
- **失败：** 任一被宣布迁移的目标仍读取历史构建产物、归档损坏历史追溯，或误将冻结候选当成可部署目标。归档是标记只读记录，**不是删除**；所有 claim 均不得访问、修改、删除或重放。

## manifest 与 `--reproduce` 语义

`manifest.json` 是本次构建的记录，不是通用输入解析器；至少包含：

- `schema_version`、目标、配方版本及开关；设备仓、固定 UniXNU、共享仓、固件仓各 commit 和工作树清洁状态；补丁路径、应用顺序和 SHA-256；生成命令、显式编译宏/配置、工具路径/版本/哈希与受控环境。
- 逐项输入的用途、路径、SHA-256、大小、来源版本和必要身份；seed 同时记录编码与逻辑摘要及 UUID；不记录密钥、ECID、序列号。仅输出实际使用的输入，不把引用路径当哈希的替代。
- 每个输出的路径、原始 SHA-256、字节数：native/prelink、ADT、payload、boot；ADT 另记可解析的语义摘要和 root matching、boot-args；FAT **完整**成员清单及逐成员路径、长度、hash；boot header 的版本、各字段、组件偏移和尺寸；trust/policy 身份及其 hash；关键符号、调用点与 undefined-import 核验结果。
- 非确定项逐条记录字段位置、原始值或安全摘要、生成来源、比较方法；任何归一化结果和报告与原始哈希并存，不能用归一化覆盖真实摘要。

`--reproduce <参考manifest>` 对实际显式提供的相同输入、源码、宏、工具链和环境重新构建，并比较参考：先检查输入身份，再检查全部输出原始 hash。原始 hash 全部相同才是**逐字节复现**。若不同，只有以下事先声明且可按精确结构定位的项允许作语义比较，并验证其衍生容器差异可完全由这些字段解释；必须输出原始差异、归一化摘要和结论为**语义一致、非逐字节复现**。无法限定差异传播或有未知字节差异即失败，不按整个 payload/boot 文件忽略。

1. **ADT `random-seed`：** 只可忽略该属性随机字节；比较其长度、位置及其余全部 ADT 属性，并验证上层 FAT/payload/boot 的差异仅由该字段和可证明的元数据传播造成。生产构建不得为比较而固定或降低实际随机性。
2. **APFS 卷 UUID：** 仅当配方明确执行重新生成、UUID 确认为生成性差异时，允许在单独的语义比较中以一一映射比较该 UUID 及其明确关联引用；原值必须记录，根匹配、签名 policy 和全部引用必须在各自构建内完全一致。固定 seed 输入的 UUID 是身份，必须逐字节一致，绝不能笼统忽略所有 UUID；生成性 UUID 不同也不能声称相同输入获得相同字节。
3. **时间戳：** 仅可忽略已确定不影响执行或身份的具体容器/文件元数据时间戳；尽量用固定 epoch 消除。内容时间、签名有效期及任何安全相关时间不属于该例外。

绝不归为随机差异：固定输入/根匹配/卷身份 UUID、boot-args、trust cache、签名 policy、补丁、编译宏、链接成员与调用点、内核机器代码中未解释的变化。对照旧产物时也执行同一白名单；未能证明例外的即失败。此语义仅说明主机产物，不证明硬件运行或设备写入安全。

## 明确不做

- 不引入自定义 TOML 配方 DSL，也不引入 `build=true / file+sha` 式通用输入解析器。
- 不修改官方 `scripts/package.sh` 的通用语义，不修改只读 `UniXNU/`。
- 不在本方案中删除任何历史产物，不接触任何 claim。
- 本轮仅写方案，不实现、不构建、不连接设备；未来阶段的审查、独立验证及设备授权均需各自满足现有规则。
