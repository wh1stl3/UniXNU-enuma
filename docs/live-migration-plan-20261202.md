# enuma `live.py` 全量候选迁移方案（2026-12-02）

状态：`self-checked`，本文记录离线分析和后续验收规格；完整候选尚未迁移。2026-12-03 调整全量迁移判据：功能等价加一次另获授权的上机验证，不要求历史对象或镜像逐字节相同。此前的中断构建和已完成的局部字节对照仍是历史事实，不代表全量构建成功；未接设备。

## ARKV 目标与输入门禁（2026-12-06）

用户确定目标为 `candidates/enuma-data-store-20261201/build.py --enable --arkv`，并保留 25 个历史 source-copy。历史 `out/data-arkv-rebuild-20261201-on1/boot.img` 实测 SHA-256 为 `1d804bd9100b07ba69908e46615ec2f8758109479b871a7ae5e6d7f1bf718194`；从 boot header 定位的 ramdisk SHA-256 为 `1d0033f0d48515d5b7b35c635198198fe952a3d9282000f9dde05a164a3718c7`，与对应 payload 文件相同。从该 payload 读取的 `unixnu.toml` 与该目录暂存配置逐字节一致，SHA-256 `17bd4c371a9c3204f4868fc62a8493fca02f5dbb7d905144fa92efccf8e26afa`。

此历史构建不是根目录 `board.toml` 的 stub 默认配方。`candidates/bootprogress-live-banner-20261128/build.py:458-516` 从 presenter-skip 历史镜像复用 FAT、ADT、trustcache、seed 和 boot kernel，以 `out/ufs-sm8250-fp-20261124-r65/device/board.toml` 获取 bootimg 设置；旧 FAT 中既有配置为启动参数基线。`live.py:269-320,323-340` 在开启版替换真实 ShengUfs 与 RamBlock 归档并暂存开启版对象，`build.py:270-287,290-306` 追加 `sheng-data-persist=2`，ARKV 禁止 reset。实际 FAT 配置还保留原 trace 与两个 fixup；当前根目录 `board.toml` 的 `store_provider = "stub"` 和 restore 根 UUID 不能作为该候选的有效运行配置。

根目录 `board.toml` 内容未改；其原 inventory pin `ff9d1bec8c75f91c510845500b2110ed1c7790a4fec660a6bb067db6afa5540b` / 9189 B 已在 profile 和 inventory 两处刷新为 `15e18f8023c60d4f99b62370b9bde6e88e61e4cda3477ae2637e0cdb9b57c1f5` / 9601 B，并重算 inventory 自身 pin。该 pin 仅约束当前文件，不改变历史候选配置。

25 个 source-copy 的原路径、SHA-256 和大小仍在 `inputs/enuma-legacy/inventory.json` 中，逐项复核均匹配：20 个是 `live.py:271-278` 的 keystore 源码及复制的 19 个 `.h`/`.inc`，另外 5 个是 `live.py:289-302` 的 RamBlock 源码和头。当前 wildcard 的 19 项与 inventory 集合完全一致。它们由现有 inventory 检查声明，**尚未接入可执行节点图**，不能将声明检查说成编译或链接。

在临时目录用 core 的前态和 `patches/isolated/kern-exec-keystore-20261202.patch`、`patches/isolated/ramblock-big-seed-mode1-20261202.patch` 以 `--fuzz=0` 应用，生成的两个源文件分别与历史输入逐字节一致，SHA-256 为 `2fef02c0dd2629119d9767537d73017087ac9d83c4005607e3b933b86826e34c` 和 `d8fc8fc54d382fca49a6ee05c01e702032b1c8bd88b906701258f25c031f12b9`。开启版仍须运行 `stage_exec(..., arkv=True)` 和 `stage_ram`；本轮在内存运行两者，与历史开启版暂存源逐字节一致，SHA-256 分别为 `653f54ab2d0796d54ced650b62996f323ca8db4852ba52fe718296983dc276de` 和 `ca3c3ab52267c8e567268dc9e6446845636b41f2d118c84caab8bd4f54957317`。这不是对象或完整内核重建。

使用 buildkit `df4682173d687f517e044175ec01008fb12c7408` 重跑 `bk check inputs --profile=profiles/enuma/profile.json --cache=empty`，首个剩余失败是 `inputs/enuma-legacy/inventory.json:6186` 的 `scripts/replace-sheng-ufs-r64.sh`：历史 pin 为 `3b9a392ccf97e9171754706799fcaacc672a4fa3951845fedb1c3b4c8baa8222` / 295 B，对应设备仓 `7241641`；当前文件为 `d8f96836aedf4afec62a3d7ff269ada8607d63703b715662701f794805f47a36` / 770 B，包含后续 provider 选择。共 532 个唯一声明、1 个内容失败、433 个历史依赖，exit 1；`--deny-history` 也退出 1。该脚本属于 inventory 标注的 board archive recipe，不是上述 live overlay 直接使用的重建器；未擅自刷新或移除该 pin。根据首个阻塞停止，未迁移链接、预链接或打包节点，也未生成新产物；需先明确该脚本的 pin 和消费关系如何处理。

`test_enuma_data_store.py DataStoreCandidate.test_boot_arguments -v` 的 1 项和 `test_enuma_data_ark_metadata.py -v` 的 5 项均为 `self-checked`。按历史文档使用 `origin/feat/step10-ramblock-probe` 的记录检查因本地已无该远端引用而退出 1；确认当前 `origin/HEAD` 指向 `origin/main` 后，以 `--base origin/main` 重跑，65 个 area 检查通过；该工具的差异检查比较 `origin/main..HEAD`，不覆盖未提交工作树。未运行最终完整构建或独立 verifier。

### Board archive 与目标候选的清单分域（2026-12-06）

`inputs/enuma-legacy/inventory-board-archive.json` 保存 `scripts/replace-sheng-ufs-r64.sh` 原路径、`board.toml archive recipe` 消费者、历史来源、295 B 和 SHA-256 `3b9a392ccf97e9171754706799fcaacc672a4fa3951845fedb1c3b4c8baa8222`，标为设备仓 `7241641` 的历史版本；未把旧 pin 换成当前摘要。旧版直接执行 `rebuild-sheng-ufs-r64.py`；当前脚本为 770 B、SHA-256 `d8f96836aedf4afec62a3d7ff269ada8607d63703b715662701f794805f47a36`，先选择 provider，stub 分支检查归档后退出，非 stub 分支检查 RamBlock 后执行 `build-enuma-r64-observation.py --mode default`，属于后续 provider 选择改动。

`profiles/enuma-full/profile.json` 的 `definition` 节点声明该 archive 清单作为来源记录，并单独声明当前脚本作为实际源码输入；buildkit 对有节点的 profile 只检查清单文件本身，不展开其中的历史脚本 pin。目标 `profiles/enuma/profile.json` 仍引用更新摘要后的 `inputs/enuma-legacy/inventory.json`，不引用 board archive 清单或被移出的脚本；`live.py:230-267` 直接加载并调用 `rebuild-sheng-ufs-r64.py`。25 个 source-copy 保留。

WSL root 下使用 buildkit `df4682173d687f517e044175ec01008fb12c7408`，`bk check inputs --profile=profiles/enuma/profile.json --cache=empty` 为 **531 个唯一声明、0 内容失败、433 个历史依赖，exit 0**（`self-checked`）。比先前 532 少一项是因为移出 board archive 脚本，不代表历史依赖或实际读取闭包已消除。definition 测试 22 项为 `self-checked`，包括清单分域回归。

在新目录 `out/live-migration-check-20261206-r1/` 按本方案执行 `bk build --profile=profiles/enuma --to=link-support --cache=off`，exit 2：`bk: error: unknown node: link-support`。目标 profile 当前没有 `nodes`，只有输入清单和非构建适配器的工具描述；`link-support`、候选变体对象及基础对象闭包尚未接入，链接、预链接和打包均未执行，未生成新镜像。未将其他 profile 或历史产物作为替代输入。

另行对 `enuma-full` 运行 `bk check inputs --deny-history`，首个失败为 `profiles/enuma-full/profile.json:135` 的 `/usr/bin/git`：声明 SHA-256 `07997209f4513fdee3e1eb151b1c37d56cfe37f9915d331ec37d688c6b9d3ce9`，本机 git 2.34.1 为 `458b56843576f70acf9c846d54098fdb64979a45b51921e952bcb38b8c8f013b`。本轮未修改该独立工具 pin，也未完整检查该 profile 的其余声明。

### ARKV 组件节点及首个下游阻塞（2026-12-06/07，`self-checked`）

`profiles/enuma/profile.json` 仍为 `blocked`。复用 buildkit `df4682173d687f517e044175ec01008fb12c7408`（MIT）与 core 的头生成及编译前态，新增的节点和实际输出如下；`link-support` 仅汇总组件，**不是完整 XNU 链接闭包**：

| 节点 | 输入 | 输出 |
|---|---|---|
| `headers` | 与 core 相同的固定 XNU/series、工具、外部头生成输入 | `headers.tar` |
| `store-ufs` | `headers`、r64 源、候选 `stage` / `stage_commands` / `stage_ufs`、store 报告头、编译工具及 ABI 头 | 启用版 `NativeUfs.o`、`libShengUfs.a` |
| `store-ramblock` | `headers`、固定 RamBlock 源与 big-seed 补丁、`stage_ram`、固定 bindings 生成器和接口审核输入 | 启用版 `NativeRamBlock.o`、原始 bindings、`libRamBlock.a` |
| `keystore` | `headers`、core C++ 编译前态、`UniXNU/AppleKeyStoreState@8c70daf814aafdf4a3d35e40dde0322655fd0a83`（BSD-2-Clause-Patent）、本板 probe 和既有 late 处理 | late 对象、probe 对象、`libAppleKeyStoreState.a` |
| `arkv-objects` | `headers`、core 内核对象前态、`stage_exec(..., arkv=True)`、panel/raster 变换、两个 package 源和报告头 | `kern_exec.o`、`video_console.o`、`EnumaDataArkv.o`、`EnumaDataArkMetadata.o`；探针导入检查包含只读/worker 符号且禁止原候选列出的 VFS 写符号 |
| `link-support` | 以上四个组件节点的 12 个实际输出 | 12 个组件文件和含逐项摘要的 `components.json`；`link_closure_complete=false` |

新增图启用后，buildkit 的输入检查转而只检查节点输入，**不再展开原 531 项顶层 inventory**。`bk check inputs --profile=profiles/enuma/profile.json --deny-history` 实测 146 个唯一节点声明、0 失败、0 个按声明路径识别的历史依赖；此计数不是历史 inventory 或间接读取闭包的结论。原 25 个 source-copy 和 inventory 均未删除。buildkit 将最后一个已声明节点当成完整目标，故其交付 manifest 的 `partial=false` 只描述当前组件图，并不表示 boot 配方完整；组件清单有显式 false 标记且 profile 仍为 blocked。

逐阶段无缓存构建依次执行 `headers`、`store-ufs`、`arkv-objects`、`store-ramblock`、`keystore`；最后在 `out/arkv-node-selfcheck-20261206-TrFXSH51/` 运行 `bk build --profile=profiles/enuma --to=link-support --cache=off --json`，六个节点实际执行、无复用、exit 0。单独构建和合并图构建各自产出的同名组件摘要一致。最初 `store-ramblock` 构建在 `profiles/enuma/profile.json` 的 `ram-block-interface-audit.json` 声明被拒绝：抄录摘要多一个 `e`，长度 65；已按实物和 core 的 64 位摘要修正并重跑成功。

| 输出 | 本次 SHA-256 | 与历史 ARKV 候选的对照 |
|---|---|---|
| `headers.tar` | `7b2201d7577aa638aa94c7ad35b81d5fea2e501f5f863e6592dbc3c2d1a231ed` | 与已验证 core 归档一致 |
| `NativeUfs.o` | `cb59015fc4a1b74ea8c68074a811694abd617d3a461c664351069db7f46e39d4` | 相同 |
| `libShengUfs.a` | `928bda98c27fd7bd409ac697f5178af09b5c0f56a1e0372aac8008b7f1dc045e` | 相同 |
| `NativeRamBlock.o` | `6e344e319a6868d7c1e212d6ee8e9326fd4ce7a39e4e65797f84cf6b5430f316` | 不同，非调试 section 内容相同 |
| `ramblock-bindings.o` | `de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603` | 与 core 对应 bindings 一致 |
| `libRamBlock.a` | `b7f34ac84a83b1d942d6f13380f9c8c59628422219dcd4141eb1d4f6a56d8ec4` | 不同，成员 `NativeRamBlock.o` 不同 |
| `NativeKeyStoreEvents.late.o` | `fbfed298aac9610b688bccafd0d360ffe4136826c63b8a34f8784464c4e8906d` | 不同，非调试 section 内容相同 |
| `EnumaKeyStoreProbe.o` | `f0d4e52908f20923315022ff020e9d24ce81a420c4a9b9853525f685599d7677` | 不同，非调试 section 内容相同 |
| `libAppleKeyStoreState.a` | `a195c9345c343f2d93d514c573f41b216d6af6cac016d06d40573bb5b46cc58e` | 不同，两个成员不同 |
| `kern_exec.o` | `a3974a46301af4c6f0a763814fd05ada355f324c38f36b6c145227764b79f95f` | 不同，非调试 section 内容相同 |
| `video_console.o` | `5d5a261b962343f40da931e2e3d34cfc9e3ae7cf4b00e229018cc129e0e2fd20` | 不同，非调试 section 内容相同 |
| `EnumaDataArkv.o` | `137dcd187bffa19cb9fd215f2cbeb3a180423cf20b8b649d0a4a8b4a7b234be7` | 相同 |
| `EnumaDataArkMetadata.o` | `0dcc7e1ae14fe8d0dbecd957ffefcec9da0c71bfd0281e7ce21da3710a0a8ae3` | 相同 |
| `components.json` | `46bedcfd2da39a9159ee77d3b7c05cb8102866949d43af670d29ee3d22845272` | 新增清单，无历史对应 |

比较所列五个不同对象的非 `__DWARF`、非 zero-fill section，内容均一致；未比较全部重定位和符号语义。`kern_exec.o`、`video_console.o`、`NativeRamBlock.o` 的 DWARF 源路径和构建目录与历史对象不同，构成已观察到的差异；`llvm-objcopy --strip-debug` 后五个对象仍不相同，其他元数据差异未定位，不能声称只差调试信息或运行时等价。

继续执行 `bk build --profile=profiles/enuma --to=definition --cache=off --json` 时 exit 1，首个下游阻塞为 `unknown node: definition`。本轮尚未重建剩余 XNU 基础对象、13 个候选替换对象和直接链接库，未实现或执行 native link、prelink、payload、ramdisk 或 bootimg，故没有可与目标 `1d804bd9100b07ba69908e46615ec2f8758109479b871a7ae5e6d7f1bf718194` 比较的新镜像。没有用旧 boot/FAT 或 observation 内核代替。

`enuma-full` 的 `/usr/bin/git` pin 已由 `07997209…` 更新至当前 WSL git 2.34.1 的 `458b56843576f70acf9c846d54098fdb64979a45b51921e952bcb38b8c8f013b`；其 `--deny-history` 声明检查为 152 项、0 失败、0 词法历史依赖。固定宿主二进制摘要对系统升级脆弱，升级后须重新核对并更新；这不是 full profile 实际构建。候选 Data store 测试 9 项、core kernel-input 测试 11 项、Data Ark metadata 测试 5 项 exit 0。UniXNU 本地 HEAD 构建前后为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，远程 HEAD 为 `f383c9fad229bee0e9b2161fd05c6eaf78bc858e`；固定基座未更新。均为 `self-checked`，没有设备操作，boot/UFS/并发接线的 deep review 和独立 verifier 尚未执行。

`rebuild-sheng-ufs-generated-20261202.py` 新增显式 `--no-expect-sha256` 仅供启用版使用，默认仍检查关闭版历史归档。同步 core 脚本 pin 后，在 `out/arkv-core-regression-20261206-yG4GBk6t/` 以 `bk build --profile=profiles/enuma-core --to=shengufs --cache=off --json` 重建，`headers`、`shengufs` 均实际执行、exit 0；头归档为 `7b2201d7577aa638aa94c7ad35b81d5fea2e501f5f863e6592dbc3c2d1a231ed`，关闭版归档为 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`，与 core 基线一致，`self-checked`。

最后自检：组件清单 12/12 摘要匹配；三个归档的成员顺序分别为 `NativeUfs.o`、`original-bindings.o`/`NativeRamBlock.o`、`NativeKeyStoreEvents.late.o`/`EnumaKeyStoreProbe.o`。buildkit 测试 21 项、definition 测试 22 项 exit 0；`porting-record.py check --device ... --base origin/main` 输出 65 个结构区，差异检查仍只比较提交而非未提交工作树。上述均为 `self-checked`。

### IPC 对象首个阻塞及五对象差异（2026-12-07，`self-checked`）

新增独立 `ipc-object` 节点，复用 r58 的源码变换、固定 XNU 源和 `package/EnumaTxPeer58.inc`，不读取历史对象或历史构建清单。生成的 `ipc_kmsg.c` 与历史 r58 源逐字节一致，均为 `dfab6a4ee89e935b94a9051eb4b796c48bfa29715ebe3eaa0c0a3775706badd4`；这不是目标对象或运行时等价性结论。节点与原 `link-support` 保持独立，后者仍是 12 文件的不完整组件闭包。变换与参数的 3 项单元测试 exit 0；node-only 输入检查为 149 个唯一声明、0 内容失败、0 个词法历史依赖，不证明实际读取闭包。

空缓存执行 `bk build --profile=profiles/enuma --to=ipc-object --cache=off --json`，`headers` 产物 SHA-256 `7b2201d7577aa638aa94c7ad35b81d5fea2e501f5f863e6592dbc3c2d1a231ed`；`ipc-object` exit 1，首个错误为 `headers/source/osfmk/kern/policy_internal.h:374:10: fatal error: 'mach/resource_notify.h' file not found`。本次 `headers.tar` 中无该文件；`headers-20261202/regen.py:97-108` 执行的是 `exporthdrs`，源码树有 `osfmk/mach/resource_notify.defs`。本轮未从历史构建树复制该头或进行临时绕行，未重试。失败目录为 `out/arkv-ipc-node-20261207-ard8t8sg/`；没有 IPC 对象、definition、native、prelink、payload、ramdisk 或新 boot 镜像。该依赖先应从固定源码与 MIG 工具的实际规则重建，并重新检查完整头闭包。

对上一轮 26 个已交付组件文件重新核对 manifest，全部摘要匹配。12 个组件逐项与 ARKV 历史候选对照：`NativeUfs.o`、`libShengUfs.a`、`ramblock-bindings.o`（与历史归档成员）、`EnumaDataArkv.o` 和 `EnumaDataArkMetadata.o` 哈希相同；`NativeRamBlock.o`、`libRamBlock.a`、两个 keystore 对象、`libAppleKeyStoreState.a`、`kern_exec.o` 和 `video_console.o` 不同。当前全部摘要见上表，历史 `libAppleKeyStoreState.a` 为 `a7fa01136b803512f1c4d46f175cfe2a9cb7205b8db651d909180134c39e21e2`。

不同项的历史 SHA-256 分别为：

| 历史产物 | SHA-256 |
|---|---|
| `NativeRamBlock.o` | `347dbc6f2eeaf0c061cadd0d44dc7dfd372e1e96a5b9d652620db2b6a6a1b918` |
| `libRamBlock.a` | `c57aee61c85e742ae13e05ecdc0ead2cb83c2f76022a6e6f816cdb834933e85e` |
| `NativeKeyStoreEvents.late.o` | `5959cb2f2cadbe3e81177725ca886a885702c4b7cf7afaeb4e4deba2502ded4e` |
| `EnumaKeyStoreProbe.o` | `0a97ae81d71c18b520d5c0fcfecc6f8cb7582747ef05858ce71ca35dcd2108b2` |
| `libAppleKeyStoreState.a` | `a7fa01136b803512f1c4d46f175cfe2a9cb7205b8db651d909180134c39e21e2` |
| `kern_exec.o` | `47a65c1959625f6856b88047f5bc1e2f2e70d9e999cd8467a3d3d0669d551e77` |
| `video_console.o` | `a6c77e524cfb305f429afe72b6a749b4e797f9fb8a8afb8caa83751d438a27a1` |

五个不同对象逐 section 的完整只读比较如下。`__TEXT`、`__DATA` 等全部非 DWARF 的有内容 section 字节、重定位原始字节、大小、flags 和 alignment 相同；zero-fill 的大小、flags、alignment 相同但地址不同。Mach-O `MH_OBJECT` 没有独立的 `__LINKEDIT` 段；其符号表字符串、条目顺序及类型、描述字段相同，定义符号值相对各自 section 地址归一化后全部相同。`LC_BUILD_VERSION`、`LC_DYSYMTAB` 相同，`LC_LINKER_OPTIMIZATION_HINT` 的数据相同但偏移不同；`LC_SEGMENT_64` 和 `LC_SYMTAB` 的布局/偏移不同。五个对象 `DW_AT_producer` 都是相同的 clang 24 / LLVM `58c46bae21181fb4240cf964461bea738d96d50e`；DWARF 编译目录和源路径不同，五组解码后的行记录逐行相同，但目录表不同。

| 对象 | 内容不同的 DWARF section | zero-fill 地址偏移差（历史减新） | 剥离调试后不同字节 |
|---|---|---:|---:|
| `kern_exec.o` | `__debug_info`、`__debug_str`、`__apple_names`、`__apple_types`、`__debug_line` | `__bss`、`__common` 均 3328 B | 148 |
| `video_console.o` | `__debug_info`、`__debug_str`、`__apple_names`、`__apple_types`、`__debug_line` | `__bss`、`__common` 均 2048 B | 105 |
| `NativeRamBlock.o` | `__debug_info`、`__debug_str`、`__apple_names`、`__apple_namespac`、`__apple_types`、`__debug_line` | `__common` 1328 B | 40 |
| `NativeKeyStoreEvents.late.o` | `__debug_info`、`__debug_str`、`__apple_names`、`__apple_namespac`、`__apple_types`、`__debug_line` | `__common`、`__bss` 均 1584 B | 18 |
| `EnumaKeyStoreProbe.o` | `__debug_info`、`__debug_str`、`__apple_names`、`__apple_types`、`__debug_line` | `__common` 1124 B | 8 |

五项均有 `__debug_line` 重定位字节差异；其余 section 的重定位字节相同。对已有剥离版本逐字节分类，全部不同字节都落在 `LC_SEGMENT_64` 的虚拟大小、zero-fill section 地址或这些 section 中定义符号的 `n_value`；没有未归类字节。这解释了剥离后仍不同：剥离工具保留原对象中排在 DWARF 之后的 zero-fill 地址。该差异属于可解释的对象布局与调试元数据差异，不是已发现的代码字节差异；仍未证明最终链接布局或设备行为相同。

### MIG 头重建与 IPC 对象（2026-12-07，`self-checked`）

固定 `apple-oss-distributions/xnu@d8b80295118ef25ac3a784134bcf95cd8e88109f`（APSL 2.0）由 `osfmk/mach/resource_notify.defs` 生成 `mach/resource_notify.h`；另一个实际缺头 `device/device_server.h` 来自 `osfmk/device/device.defs`。复用同一 XNU 的 `osfmk/mach/Makefile:438-456`、`osfmk/device/Makefile:52-65` 和 doconf 生成的配置 Makefile，从 `/opt/unixnu-linux/CommandLineTools/usr/bin/mig`（`bootstrap_cmds-138`）及同目录下的 `../libexec/migcom` 生成，不复制历史构建头。工具的 SHA-256 分别为 `72210518ef314ef0517869283f6fe1cf990844eefaa15e76c007f9b97d4abcdd`、`2e02246b111cd5be58828fa69120fa29c188d8510e4368f76b2ab617aa912987`。XNU 原规则使用 ARM64/iOS 17 的配置及 `-novouchers`；KernelUser 用 `-DMACH_KERNEL_PRIVATE -DKERNEL_USER=1 -maxonstack 1024 -user <name>_user.c -header <name>.h -server /dev/null -sheader /dev/null`，KernelServer 用 `-DMACH_KERNEL_PRIVATE -DKERNEL_SERVER=1 -mach_msg2 -user /dev/null -header /dev/null -server <name>_server.c -sheader <name>_server.h`。`-arch arm64` 和预处理器由配置及工具链传入。

旧 `7b2201d7…` 归档含 XNU Mach Makefile 的 19 个用户侧导出头和 14 个用户侧 server 导出头，但没有 `osfmk/DEVELOPMENT/mach`、`device` 内核构建目录；同名用户导出头不是内核侧替代。新归档新增两个目录和 41 个内核头：

- `mach/` 的 20 个 KernelUser 头：`arcade_upcall.h`、`audit_triggers.h`、`clock_reply.h`、`coalition_notification.h`、`exc.h`、`fairplayd_notification.h`、`host_notify_reply.h`、`iocompressionstats_notification.h`、`ktrace_background.h`、`mach_exc.h`、`mach_notify.h`、`mach_test_upcall.h`、`memory_error_notification.h`、`resource_notify.h`、`sysdiagnose_notification.h`、`task_access.h`、`telemetry_notification.h`、`upl.h`、`vfs_nspace.h`、`vm_map.h`。
- `mach/` 的 20 个 KernelServer 头：`arcade_register_server.h`、`clock_server.h`、`mach_eventlink_server.h`、`exc_server.h`、`host_priv_server.h`、`mach_exc_server.h`、`mach_host_server.h`、`mach_notify_server.h`、`mach_port_server.h`、`mach_vm_server.h`、`mach_voucher_server.h`、`memory_entry_server.h`、`processor_server.h`、`processor_set_server.h`、`restartable_server.h`、`task_server.h`、`thread_act_server.h`、`upl_server.h`、`vm_map_server.h`、`vm32_map_server.h`；另有 `device/device_server.h`。

空缓存 `bk build --profile=profiles/enuma --to=ipc-object --cache=off --json` 实际执行 `headers` 和 `ipc-object`，exit 0，目录 `out/arkv-mig-20261207-tpdcokpp/`。第一次只生成 Mach 头后在 `ipc_kmsg.c:129` 缺 `device/device_server.h`；补固定 XNU 的 device 规则后重建成功。新归档 3,766 个成员 / 3,183 个头（原为 3,723 / 3,142），SHA-256 `e42358b2f03d3807dcb59b1b2dfa05991c24d1e6d55f0bcdc3f62fbc100276cc`；旧成员无删除、已有文件内容无变化。41 个新增头逐字节与先前独立完整构建的生成头相同，仅用于只读对照。`ipc_kmsg.o` 为 312,528 B，SHA-256 `87400f170fcf1b182470d5a31c38a743210ed86d6655bcdbb9205954b12f0979`；尚未与历史 IPC 对象或最终链接比较。

core 空缓存 `--to=kernel-objects` 与目标 profile 的新头归档同为 `e42358b2…`，因此**不再等于**之前独立 verifier 验证的 core `7b2201d7…`；两个 core 对象仍分别为 `f1de13e3…`、`9feb21a9…`。目标 profile 空缓存 `--to=link-support` 的 12 个组件和组件清单均与前次摘要相同。`--to=definition` 实际 exit 1，`FAIL build: unknown node: definition`；该目标 profile 尚无 `definition`、`prelink` 或 `package` 节点，后两者未运行，也没有新 boot 镜像与 `1d804bd9…` 对照。新头输入单测 12 项、IPC 单测 3 项、节点输入声明检查 149 项均 exit 0；输入检查不证明实际读取闭包。新归档和对象未由独立 verifier 复跑。

### 13 个替换对象与组件汇总扩展（2026-12-07，`self-checked`）

从固定 XNU 源、已声明补丁及既有候选变换分别无缓存重建了下表 13 个历史 filelist 替换对象和另需替换的 `sys_ulock.o`。`prepared-sources` 按原四份 series 的顺序用 `git apply --include` 生成 `bsd_init.c` 和 `IOUserClient.cpp` 前态；两项与同轮完整源码准备树分别逐字节一致，SHA-256 为 `93710166fec70433446ff6f6edfef5bdc89afb82d047ac75727d66ec1269e7ef` 和 `58e6266180a5443af42e10e85f7554a9b28728332c20ec4713eea2cf721c277b`。`headers-extended` 重新执行固定 XNU 的 libkern/pexpert `doconf`；组件 `meta_features.h` 与历史对应配置逐字节一致，扩展归档 SHA-256 `4316a1d32fa4abdd466d5316b7b439db0d5fe174599ca544e0f9da2dded15dd9`。原 `headers` 归档仍为 `e42358b2f03d3807dcb59b1b2dfa05991c24d1e6d55f0bcdc3f62fbc100276cc`。

| 单独构建对象 | SHA-256 |
|---|---|
| `ipc_kmsg.o` | `87400f170fcf1b182470d5a31c38a743210ed86d6655bcdbb9205954b12f0979` |
| `mach_msg.o` | `15e6efad21dee5aa3cdf8c6c32779fd1bc66a298ced07ab4fe0f8ecb66fab8d1` |
| `debug.o` | `0f9057e5b40e894f169c28df0c7b2810d8a4d0f7dbf62489d6f3d554dd780bc3` |
| `vm_fault.o` | `dd5b6bb71d065f7ba8634d8c76cf784cf6f5a909559428ac9d1586aeba5fb27a` |
| `bsd_init.o` | `6cae67d1034ec9c25224e7318cf5013eed8e16238e1b7936d237e9c411572b36` |
| `kdebug.o` | `be78567d3d2c39cdd2d740278083f31285bd05da6845b195d9de6e0f3443725a` |
| `kern_exit.o` | `2ef251c990cb1721b15d303f9dd922be153226327601228d23be0029c28a3607` |
| `ubc_subr.o` | `39f402090e35fabe1902b83e02163900cf624294b783e06e0c040d679b3212ad` |
| `vm_unix.o` | `26c9f316ba3d0c83a05a3e113a9d856872de12fbfd085c60b2ea9028b315c906` |
| `OSKext.cpo` | `c6eef8649df3725106fdde986a2e90c9b113931ee152118c8fe935617614687a` |
| `IOUserClient.cpo` | `1bbaf95f62cee99390dbd6ef6846299ab82b5dfea9997029d5be5b60e218dffd` |
| `IOKitBSDInit.cpo` | `98fa4d3bf9d9e0813281d4886735f25e6e04d56fed46ed720e16fb9ea6c735ce` |
| `pe_init.o` | `95d5b2662f0cf47ab1bfc093c9968e0ea023c8da33350c0f48e5144abdb33cca` |
| `sys_ulock.o` | `d70119d49aded12426604efbbb37cc26ce361582c24123d31a61bdc19358c2ad` |

只读 Mach-O 审计中，除 `vm_unix.o` 的 `__TEXT/__cstring` 包含不同的暂存路径外，各对象的非 DWARF section 内容和原始重定位与对应历史对象一致；该结论不包括全部符号、对象布局或最终链接。`bsd_init.c`、`IOUserClient.cpp` 的候选暂存源码分别与历史对应源码哈希一致。首次 `ubc-object` 的 patch 抽取带入下一条 `diff --git`，修正边界并补测试后重建；首次 `OSKext.cpo` 漏掉 XnuPrelink security-init 补丁，补齐并重建后才得到上述结果；`prepared-sources` 首次单测因本机 Git 2.34.1 不支持 `git apply --allow-empty` 失败，移除该选项并测试不涉及目标文件的补丁后重建。

`link-support` 的输入图已扩展为上述替换对象及先前 12 个组件，清单仍明确 `link_closure_complete=false`；单独对象构建不能代替联合图的最终结果。只读历史 `KernelConfigTables.cpo.json` 显示其参数启用 `XNU_NATIVE_AES=1`、`XNU_NATIVE_RAM_BLOCK=1`、`XNU_NATIVE_UFS=1`，没有启用 Virtio block 的参数；当前 `enuma_ufs_boot_defconfig` 则声明 `CONFIG_XNU_NATIVE_VIRTIO_BLOCK=y`，所以不能将 `enuma-full` 配置产生的同名基础对象作为目标候选。新目录 `out/arkv-definition-attempt-20261207-UKWMGbR1/` 中 `bk build --profile=profiles/enuma --to=definition --cache=off --json` 实际 exit 1，首个错误是 `unknown node: definition`。基础 XNU 有序对象、直接库、链接元数据和 display 绑定仍未闭合，未运行 prelink 或 package，未生成新 boot 镜像；旧 boot SHA-256 `1d804bd9100b07ba69908e46615ec2f8758109479b871a7ae5e6d7f1bf718194` 只能作为只读对照。以上没有设备操作或独立 verifier；启动链、UFS 与锁并发接线仍待 deep review。

对象单测 28 项、扩展头和源码前态测试各 1 项、组件汇总测试 3 项、共享头测试 12 项和 `enuma-full` definition 单测 22 项均 exit 0。Data-store 测试首次因 `test_enuma_data_store.py:26` 仍断言旧的 4 个汇总前驱失败；同步对象节点与组件数断言后 9 项重跑 exit 0。`porting-record.py check --device ... --base origin/main` 首次由 `/usr/bin/python3` 因缺 `tomllib` 失败，改用项目声明的 `/home/wh1stl3/.local/bin/python3` 后输出 65 个结构区；其差异检查不覆盖未提交工作树。以上仅为 `self-checked`。

### definition 前置检查及 vm_unix 路径（2026-12-07，`self-checked`）

此前启动的无缓存 `link-support` 联合图在 `out/arkv-link-support-20261207-mx1n772Z/` 正常结束，22 个节点全部执行、没有缓存复用，57 个交付文件与 manifest 的摘要一致；其中 26 个组件也各自与 `components.json` 一致，组件清单 SHA-256 `073203f3001de7696142ae19d3df7b3aca922c688e2c218bae1285dc4fec1411`。该构建发生在本节路径修复之前，`vm_unix.o` 为 `473f8f6329e3af712d7873beddb21e1264494b4022cfa1a4b4044e4c335fe043`；其 `partial=false` 是当时的组件图终点，不表示链接闭包完整。

`vm_unix.c:1946,1948,1952` 的 `ASSERT` 经 `bsd/sys/mcache.h:54-57` 将 `__FILE__` 传给 `assfail`。节点现在给该单元传入 `-fmacro-prefix-map=<本次暂存源码根>=/__enuma_xnu_source__`，不改 XNU 字符串。两个私有目录的试编译分别生成 SHA-256 `28085231dbbde23d41a6ff369c6d1643c96dc2731c321554732ca2702709d82d` 和 `672ab8e2a9282cc433c1bfaffe7729cbc11da3a3a7fb176d9f8b2bbd23ed2942`；两者的非 DWARF section 内容和原始重定位相同，完整对象仍因构建路径等元数据不同。首次手动试编译使用 WSL `/usr/bin/python3` 3.10，在 `enuma-core-node-20261202.py:185` 的 `tarfile` data filter 错误地将有效相对 symlink 当成从归档根出发而拒绝；改用项目现有 Python 3.11 后正常解包，没有绕过过滤器或修改归档代码。

目标 profile 新增的 `definition` 是**仅检查组件、必然失败关闭的前置入口**，不是已实现的链接器。它核对 `link-support` 各文件和 manifest 摘要后，明确报告基础对象 filelist、直接库、链接元数据及 display binding 缺失；即使将 incomplete 标记篡改为 complete 也不能产生输出。`bk.nodes.load_profile` 快速解析通过后，在 `out/arkv-definition-preflight-20261207-0R9FrF7d/` 执行一次 `bk build --profile=profiles/enuma --to=definition --cache=off --json`，exit 1，首个错误为 `definition unavailable: XNU base object filelist, direct libraries, link metadata and display binding are not built`。没有 native、prelink、payload 或新 boot 镜像；没有指定 `enuma-full` 或历史 `out` 产物作为构建输入，未做实际文件访问跟踪。

该次失败构建实际重建了 `vm-unix-object` 与 `link-support`。新 `vm_unix.o` 为 385,208 B、SHA-256 `08e01c9403e853b3a05331f60af1e8722be9e31ec80ebb572f7b2e0c685c1587`；与两个试编译的 10 个非 DWARF section 内容和原始重定位一致。对历史对象的只读审计中，10 个非 DWARF section 的原始重定位全部相同，只有 `__TEXT/__cstring` 内容不同；旧、新段分别为 9,955 / 9,915 B，路径字符串分别位于偏移 1,194 / 7,937，删除各自唯一的路径字符串后其余内容逐字节相同。简单替换路径字符串仍不相等，因为其位置改变。新运行时字符串使用 `/__enuma_xnu_source__/bsd/vm/vm_unix.c`，但 DWARF 等完整对象仍包含本次工作目录；这不是完整对象、最终链接或运行时等价结论。失败构建留下的 26 个组件均匹配其清单，清单 SHA-256 `0ebfc34778bd5ada1b555c53545854304e17fb5169e16eb16c413228632f08f3`，仍标记 `link_closure_complete=false`。

快速解析、路径参数与失败关闭等 19 项相关测试及 `enuma-full` 的 22 项 definition 测试为 `self-checked`。长构建后只读核对活动 UniXNU / SoC HEAD 仍为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241` / `166235ec2480ff0992627b7aafa15c65ce6b4efa`；远端 UniXNU HEAD 为 `f383c9fad229bee0e9b2161fd05c6eaf78bc858e`，未更改活动 pin。没有设备操作，最终链接、deep review 和独立 verifier 尚未执行。

## 结论与基线

推荐以 `--enable --arkv` 为首个完整迁移目标：其历史 `boot.img` SHA-256 为 `1d804bd9100b07ba69908e46615ec2f8758109479b871a7ae5e6d7f1bf718194`，是 `docs/enuma-data-store-20261201.md` 记录的两轮跨断电观察所用镜像；观察范围不等于 GUI 或正式阶段通过。历史参考为本地 `out/data-arkv-rebuild-20261201-on1/`，`result.json` 记有关键对象、归档和镜像摘要，并非完整链接输入清单；构建过程不得读取该目录，离线审计可只读参考。旧对象编译后源码已经演进，旧哈希不是新产物验收门禁。保留关闭、启用但无 ARKV、启用并 reset 三种合法模式，不把它们混同为同一产物。

设备仓分析基线 `a01b7bbcbf86e3156c850b0469b06ff392312c9e`；活动 UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本轮只读远程 HEAD 为 `137740473de6ce9026484f69eb3c5d1703cf77ee`，不升级活动 pin；buildkit `86e4c556f74648a5b6f9a63ea8d2a95db6834950`（MIT）；XNU `d8b80295118ef25ac3a784134bcf95cd8e88109f`。core 五节点独立 verifier PASS 由主控提供，范围见 `docs/build-refactor-status-20261202.md`；不外推至全内核。

以上为当时的分析和验证基线；活动 buildkit 当前为 `1df977b297a368251b31d46f60a1b60fcf67faa0`，旧版验证不自动适用于新 pin，详见状态记录。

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

2026-12-08 两遍链接诊断（`self-checked`，不供交付）：复用阶段 2 对象和
分别生成的归档，以 `out/arkv-bootstrap-stage2-diagnostic-20261208-r2/`
的首遍 native `c1c6ff4f…` 和 prelink `8cc8edb4…` 生成真实绑定并作第二遍
链接。第二遍 native SHA-256
`8dcd8e9506a42ec43d57f898d9c2c89f2095498a18961cec1c3eb0be914c02f2`，
prelink SHA-256
`510df8637c650f33020d35908cfac8b9b19074e8971f24a0a77938c4942d0fd5`；
两遍四件均记录零 undefined（含 weak）。第二遍的 `__TEXT_EXEC` 与 `__start`
各漂移 `+0x4000`，未导致下列复核失败。

诊断报告 `out/arkv-bootstrap-real-bindings-20261208/abi-audit.json`
记录 display 358/358 槽、181/181 私有目标、159/159 native exports、
193/193 绝对绑定和 31 项指令检查；HID 207/207 槽和 52/52 绝对绑定；
PMGR 340/340 槽、165/165 父类槽和 8/8 绝对绑定。`XNU_SHENG_PMGR=0`
使 `_bsd_init` 不调用 `_sheng_pmgr_run`；这不证明 PMGR 生命周期。
该诊断不是最终声明图产物；完整构建、deep review、独立 verifier、设备行为
及历史镜像功能等价仍未成立。donor 与 trustcache 的实体目前位于 `out/`
之外，存放位置冲突仍须解决。

2026-12-08 首遍链接前置增量（`self-checked`，未完成）：历史链接命令还以
`-force_load` 加载 `libpthread_kernel.a`，此前目标 profile 没有该归档节点。
新增 `pthread-kernel`，使用本轮生成的头、SDK、XNU 对象和编译记录，复用
`UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241`
的 `build-libpthread-kernel.py`（BSD-2-Clause-Patent）及固定补丁，
源码为 `apple-oss-distributions/libpthread@c0e60fb5ecfc54cf379c261d3f9572cc22ded891`
（各文件原许可）；没有改 pthread、锁或启动链源码。节点检查工具报告、命名空间
隔离和四个归档成员，尚未接入 `definition`。阶段 2 输入的独立诊断构建
exit 0，`libpthread_kernel.a` SHA-256
`c8b3c084e4f51186294023d1b1491554aea728a7a98a47779a30c99479413a23`，
成员按顺序为 `kern_init.o`、`kern_support.o`、`kern_synch.o` 和
`source_pthread_bootstrap.o`，报告的 `missing_kernel_names` 为空；这不是
最终 native 链接或运行时通过。九项 pthread、corecrypto 和 PMGR 节点测试
以及 11 项 definition preflight 和 filelist 测试 exit 0；独立 verifier
和最终归档构建尚未执行。

再次读取已生成的 PMGR 占位对象，SHA-256
`4da41cf41eda1fd631150bf7cf35ffb3b4a0dc3bfb0ec6bcf8d2c53a65c614ca`，
仅定义 `_sheng_pmgr_run`、无未定义导入，反汇编为 `brk #0x1`。固定 donor
`kernelcache.decompressed` 的 SHA-256 为
`f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7`，
与固定 OS profile 一致。历史 prelink 命令中的 31 个 root、slide `-0x1000000`
及 early-security-init `com.apple.driver.AppleMobileFileIntegrity=0xfffffff005ab4ae0`
与固定 OS profile 的显式配置逐项相同。检查时另一任务的 XNU 对象构建仍在运行；
没有并行重启该构建。以阶段 2 已生成对象和 SDK 分别启动 corecrypto、pthread
独立诊断，启动前 Windows/WSL 时钟偏差上界分别为 163 ms、144 ms。corecrypto
首试在 `work/plain.log:1` 因手动诊断命令遗漏私有副本的 Git safe.directory
而失败；该目录已由 profile 环境声明。仅修正该进程参数后在新目录启动第二次诊断，
其启动前偏差上界为 185 ms，结果 exit 0。plain 和 namespaced 的 529 个源文件
分别编译成功，报告的 `missing_kernel_names` 和 namespaced
`duplicate_kernel_names` 为空；SHA-256 分别为
`aa151a43242de797f257075f950dc2f25c8060e58ef1d3ccc3a49383208897c1` 和
`8935585a6bf929e106eda545120c64f763de2a66a7a4610ef9eba140b62d23ea`。
这是复用阶段 2 对象的独立诊断，不是本轮 `--to=corecrypto` 节点运行或完整
内核零未定义符号证明。节点声明检查首次在
`profiles/enuma/profile.json` 的 corecrypto 源树摘要停止：原 pin
`bb14eaa6…`，本机当前为 `c61a3e8b…`。本轮只读 Git 状态检查刷新了外部
检出的 `.git/index`；当前目录与保留的同 commit 原副本逐路径比较，源码及许可
文件没有差异，唯一差异是 `.git/index`，HEAD 仍为 `11fba65b…`，工作树及
ignored/untracked 状态为空。已据此更新目录 pin，不改源码或 Git 配置。
修正 pin 后的节点声明检查为 275 个唯一输入、0 失败、0 个词法历史路径；该次
检查早于下述新占位节点，不证明全部间接读取闭包。这些诊断不等于本轮最终节点
构建。现有候选 `bsd_init.o` 和 `kern_exec.o` 分别引用 display probe 和 HID
start，对阶段 2 的 1,008 个有序对象逐个检查，均不定义这三个入口。新增仅供
首遍使用的 `deferred-bootstrap-stub`，其初版三个入口被调用时均 trap；
独立编译和无缓存节点构建的初版对象摘要均为 `6704bc1d…ef126bc`。

为排查链接，在 `out/arkv-bootstrap-stage2-diagnostic-20261208/` 使用阶段 2
对象及此前独立生成的归档做了明确标记的非交付诊断。首个错误是该目录
`native-link.log:4-5`：`video_console.o` 引用 `_enuma_bp_display_sample`，
但诊断按首遍规则省略了 display 归档。实际声明见
`candidates/bootprogress-display-events-20261126/display-events.h:26`。
同次日志还给出 HID 观测引用；按源码声明扩展临时对象，两个新增函数调用时
trap，另有一个 4 字节零填充 HID 计数器。最终占位对象无未定义导入，五个函数
各为单条 `brk #0x1`，计数器为 `__DATA,__common` 的 4 字节 BSS；该数据读取
不会 trap。独立编译与 `bk build --to=deferred-bootstrap-stub --cache=off`
的对象摘要均为
`c060f773813e38e56c40b79a4e0714bf9eacc88b7e31d7d1f83a297ab46b4d0f`。
相关单元测试 13 项 exit 0；节点构建前 Windows/WSL 偏差上界为 146 ms。

仅替换该对象后，在 `out/arkv-bootstrap-stage2-diagnostic-20261208-r2/`
重试诊断：native 链接 exit 0，SHA-256
`c1c6ff4f4bb4ccaac8d83157f737481f52da0124b505acc0a0972f823576acf6`；
固定 donor/OS profile 的 prelink exit 0，SHA-256
`8cc8edb494fb190e7db11eeaa7f149edee58f7e3d23ccde7dda5ef8a47b8dddf`；
两者各自 `llvm-nm -u` 均为空。prelink 报告的 `candidate_sha256` 与实物
一致，含 119 个 `extents` 和 30 项 `original_executable_sha256`。诊断
`bootstrap-abi.json` 及两份 `*-addresses.json` 记录段布局和符号：native
`__TEXT` 为 `0xfffffff007004000+0x4744000`、`__TEXT_EXEC` 为
`0xfffffff00b828000+0x7dc000`，prelink 的 `__PRELINK_TEXT` 为
`0xfffffff00427c000+0x6a4000`；`__start`、`_bsd_init`、
`_kernel_bootstrap_thread` 分别为 `0xfffffff00ba17488`、
`0xfffffff00bce7854`、`0xfffffff00b8bafe8`，后两项为本地符号。
链接和 prelink 启动前偏差上界分别为 163 ms、161 ms。
诊断命令及日志留在该目录，归档来自不同独立构建，并非当前声明图的一次构建；
链接使用显式 firehose 归档，未复现历史 `-oso_prefix` 调试选项。这不是当前
图的首遍产物或可供最终绑定的地址基线，禁止部署、打包或进入最终链接。
当前 XNU 构建的完成通知尚未收到；无当前图 native/prelink 或最终地址基线。
本次更改后的 `bk check inputs --deny-history` 为 277 个唯一声明、0 失败、
0 个词法历史路径；不证明全部间接读取闭包。六组单元测试共 24 项 exit 0；
`porting-record.py check --base origin/main` 检查 70 个结构区，但其 Git 差异
比较只覆盖提交范围，不覆盖未提交工作树。

2026-12-08 PMGR / corecrypto 增量（`self-checked`，未完成）：
`corecrypto` 节点声明由本轮 `sdk-headers` 和 `xnu-objects` 生成的输入、
`ONLYA/corecrypto-2023@11fba65b12d8830630e248dfa8344caf8b065f26`
（Apple source terms，第三方快照未证实为 Apple 原始归档）及固定 UniXNU
`build-corecrypto-14.py`（BSD-2-Clause-Patent）。先构建 plain noasm 归档，再从
本轮 XNU 对象和 alias 生成命名空间并重编；显式声明两个归档、namespace 头和报告。
`commands.json:4304` 是历史链接输入，不包含编译参数；只读对照的历史
`compile-command-namespaced.json` 与固定 recipe 的 noasm / iOS 17 / `-include`
选项一致。该节点尚未执行或接入最终链接，尚无当前节点的归档摘要。

首遍拟省略真正的 PMGR 归档，只链接 `pmgr-bootstrap-stub` 节点输出的占位对象；
该对象唯一外部定义为 `_sheng_pmgr_run`，没有未定义导入，调用时无条件 trap。
首遍链接仍须拒绝所有未解析符号，不得把占位对象带入最终链接或镜像；第二遍必须
加入以首遍新 prelink 和报告为输入构造的真实归档，并复核最终 prelink 的 340 槽。
当前候选 `bsd_init` 的 `XNU_SHENG_PMGR=0` 已编译掉该 hook，不得因此宣称 PMGR
已启用。现有 `definition.py:23-24` 无条件失败关闭，profile 没有 bootstrap
native/prelink、display/HID 绑定或正式 PMGR 归档节点；占位节点只用于上述诊断链接。
占位对象只证明若被调用会 fail-stop，不证明首遍地址、完整链接或最终 ABI 安全。

最终代码无缓存执行 `bk build --to=pmgr-bootstrap-stub --cache=off`，启动前
Windows/WSL 时钟偏差上界 147 ms；该唯一节点执行成功，ARM64/iOS 17 对象
SHA-256 `4da41cf41eda1fd631150bf7cf35ffb3b4a0dc3bfb0ec6bcf8d2c53a65c614ca`，
节点本身要求 `llvm-objdump` 显示 `_sheng_pmgr_run` 仅包含 `brk #0x1`。
节点测试及关联回归共 16 项 exit 0；`bk check inputs --deny-history` 检查 270
个唯一声明、0 内容失败、0 个词法历史路径，不能证明实际间接读取闭包。
`porting-record.py check --base origin/main` 输出 69 个结构区，差异检查不覆盖
未提交工作树。没有首遍 native/prelink、地址漂移、正式 PMGR 归档、三组最终 ABI
复核或新 boot.img；另一个已启动的 XNU 构建仍在运行，未并行重复启动。
没有设备或 claim 操作；启动链接线须 deep review，最终构建须独立 verifier。

2026-12-08 增量（`self-checked`，未完成）：新增独立 `verified-root` 节点，
输入是已声明的 `headers`、`xnu-objects`、启用版 `store-ufs`、固定
`UniXNU/VerifiedRoot@974f043d0c71ba2e60331483a41c6c6d35274ee3`
（BSD-2-Clause-Patent）以及本地 anchor、两份 policy 和报告。适配器复用既有
provider 生成器和 XNU 编译记录，先以 host consumer 重新执行两份
`vr_host_open`，再计划按 `verified_root.o`、`xnu_crypto.o`、`provider.o`
顺序构造 `libVerifiedRootDependencies.a`；不重读整卷，报告中的历史 image
路径不作为输入。本节点输出用于后续链接，但不能单独证明链接闭包。

`ENUMA_VERIFY_OWNER_POLICIES=1 python3 -B -m unittest
scripts.tests.test_enuma_verified_root_node -v` 实际运行 5 项，OS 和 SystemOS
签名检查均返回 0；`bk check inputs --profile=profiles/enuma/profile.json
--deny-history` 为 262 个唯一声明、0 内容错误和 0 个词法历史路径。声明
检查不证明运行时全部间接读取。`out/arkv-verified-root-node-20261208-bVI3tEyd/`
的节点构建执行 `headers`、`xnu-objects`、`store-ufs`、`verified-root`，
无复用，exit 0；启动时 Windows/WSL 偏差上界 156 ms。归档 SHA-256 为
`6db30104f454ba9096ccf92772f73c29114bdd5f9697c44015f109996a1c3a2a`，
归档成员顺序与上面一致，manifest 自报两项签名验证均为 0。宿主编译器头和
间接工具声明在启动后补充，故此构建仅作诊断，最终声明仍需重跑。

后续候选绑定有具体依赖：现有 Legacy display 和 HID 的 ABI 生成器分别读取
已预链接候选及其报告，核验原始 family 与 native 基类绑定；见
`candidates/bootprogress-20261125/build-enuma-gop-legacy.py:119-153` 和
`scripts/build-enuma-r23-hid-standin.py:96-124,165-189`。不能以历史 `out/`
或改名副本代替新生成且经核验的输入。最终声明重跑前加载共享 profile 时，
`profiles/enuma/profile.json` 的 payload seed 条目被 buildkit `bk/nodes.py:98-108`
拒绝：`origin` 和 `provenance` 不在允许的输入字段集合内；该条目还直接指向
历史 `out/data-seed-systemgroup-r3-20261127/`，不符合本次构建输入边界。
本节点未绕过或修改该并行改动；最终声明下的构建、目标镜像和分层等价性尚未验证。
没有设备、claim、提交或独立 verifier。

2026-12-07 增量（`self-checked`，未完成）：新增 `xnu-objects`、
`ordered-xnu-filelist` 和 `direct-board` 节点。初次可运行的空缓存 XNU 构建
`out/arkv-xnu-objects-20261207-vqpOOxWM/` 生成 1,006 个对象、六项元数据，
使用本轮新生成的 `link-support` 组件单独运行合并脚本得到 1,008 行，16 个
组件相对路径唯一替换、两个 ARKV 对象紧随 `kern_exec.o`；实际顺序与历史清单
只读审计一致。990 个旧基线对象的编译参数在归一化路径、排除新增 prefix-map
后逐项一致。该构建随后发现存在工具 pin 竞态，只保留为诊断，不作最终输入。

首次构建在 `git checkout` 因 WSL 目录 dubious ownership 失败；仅以进程级
safe.directory 放行本次私有检出，未改全局配置。系统在本轮将 `perl-base`
从 `5.34.0-3ubuntu1.10` 升到 `.11`，之前的 manifest 记录旧摘要，而后续新构建
输入检查在 `/usr/bin/perl` 停止。已核对 `.11` 的 `dpkg --verify`，将新摘要
显式写入 profile，并在 XNU 构建前后检查该摘要；旧构建不得当成严格 pin 的
最终产物。原 `version.o` 的运行时日期随时钟变化，现将候选日期与对象根描述
声明为固定参数；XNU 自带 `newvers.pl` 的覆盖行为已单独自检，最终空缓存重建
仍待完成。

后续 `out/arkv-ordered-pinned-20261207-lc9dVDmp/` 的外层命令在 10,800 秒超时，
退出码 143；一次只读进程检查发现同一 WSL `bk` 构建及 `bsd-init-object` 子进程
仍在运行，不应并行重复启动或终止。它此前已完成 XNU 基础对象节点，生成 1,006
条清单，manifest 的 Perl SHA-256 为
`101f714a771a6ba955c80870da1804e583656910682b3b8c2e8968536492c6d1`；
只读核验了 136,468,480 B 归档内 1,006 个对象及六项元数据的清单摘要。
新 `version.o` 的非调试 section 与原始重定位与历史参考一致，完整对象不同。
XNU 日志中未找到 `fatal error:`、`: error:` 或行首 `fatal:`；超时不是编译错误
证明。该构建启动早于下述 `/usr/local/bin/unifdef` 等实际工具声明修订，其输出
仍只作诊断，不能代替修订后完整节点复跑；外层超时也不是 WSL 构建的完成结果。

`direct-board` 利用本轮生成的 XNU 编译记录和头归档重建
`EnumaUfsOwnerQuery.o` 与 `libEnumaBootWatchdogPolicy.a`；两个对象的归一化
编译参数、运行时 section 和原始重定位与历史只读参考一致，完整文件因调试
信息不同。该单独运行使用前述诊断构建输出，待最终节点复跑。合成输入及受影响
测试共 35 项在 Python 3.11 下自检，合并节点另有 7 项 Python 3.10 自检。
`definition` 仍为失败关闭的组件 preflight；其余直接库、display binding、
native link、prelink 和打包尚未闭合或运行。

`mockfs` 单独重建时，固定 XNU 源上的五条有序补丁产生的三个源文件与本轮
XNU 补丁树一致；三个对象的非调试 section 和原始重定位与历史参考一致。
`arm-drivers` 在私有暂存树调用
`UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241`
的 `scripts/build-arm-driver.py`（BSD-2-Clause-Patent），重建
`UniXNU/ArmDTPlatform@417ff95d6a6e8607ddea9309ec45c3bfd4a67c60`、
`UniXNU/ArmCpu@93a5030c5d983d0ef90f0fca93879d6e36ad1ba8` 和
`UniXNU/SoftwareAES@4a45326da5c2cd6fe6813d79ee43db20805628af`
（均为 BSD-2-Clause-Patent）。三份对象的非调试 section 和原始重定位与历史
参考一致，完整文件不相同；官方固定的 21H461 AES 绑定对象逐字节一致。
这两次独立运行均使用受 Perl 竞态影响的诊断 XNU，须使用最终节点重新运行，
不能据此认定链接闭包或运行时行为成立。

现有 `headers.tar` 未安装 `Kernel.framework/Headers`。新增 `sdk-headers`
节点，按固定 XNU 和相同补丁执行官方 `installhdrs`，供后续直接库使用；其真实
节点无缓存构建已执行，SDK 归档摘要为
`1481eb84a818e113e755d722326bc16c52c23953f4a1d99d55b42879eb294922`；
manifest 中 Perl 摘要与前后检查一致，framework 相对链接与 `sys/types.h` 存在。
后续 `cc-kext` 节点采用固定 LLVM/Libc 及此 SDK 调用官方 `prepare-xnu.py libs`，
独立运行已生成六个 ARM64/iOS 17 对象，六个成员与历史只读参考逐字节一致，
整个归档不相同。首次完整无缓存节点构建在 LLVM 目录摘要检查停止，未进入
节点编译；LLVM 的 `.git/index` 和新增 pack、Libc 的 `.git/index` 相对原目录
pin 改变，两份当前检出在 `.git` 之外与原记录同版本参考逐项一致、HEAD 和工作树
状态未变。本 profile 将两项目录摘要更新为
`03efaf8994adc7b62d6f7ef96c869ca47bc3ba3aa99acfee3004cad533c5bb59`
和 `d0b82fa202f7270ac7304d21df3d8f6e5f71f0dd161b9910da2bfb1bcdbeef81`，
不改变源码 commit。更新后 `bk build --to=cc-kext --cache=off` 执行 SDK 和
`cc-kext` 两个节点、无缓存复用；新归档 SHA-256
`72981cde5b335fcece8c6d46bd9f3519380e2e90689a13e375de8e44a432009d`，
六个成员仍逐字节等于历史参考，整个归档不等。
`firehose` 节点复用固定
`apple-oss-distributions/libdispatch@30fe6a7d945340ce69cef121132f049e810089a5`
（保留原文件许可）与 `UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241`
的 `build-firehose.sh`（BSD-2-Clause-Patent）。独立运行中的首次 clone 因私有
符号链接仓库的 Git ownership 检查失败；改为将同一已核版本复制到脚本预期的
私有工作目录，不改全局配置。其对象的非调试 section 和原始重定位及安装头
与历史参考一致，完整对象和归档不等；独立运行使用此前诊断头归档。首次无缓存
完整节点也执行了 `headers`、`sdk-headers` 和 `firehose`，其产物对照结果相同，
但受下述工具声明遗漏影响，仍只作为诊断。

工具路径核查发现，实际 PATH 先命中 `/usr/local/bin/unifdef`
（SHA-256 `e1fb72e41d56a51890f44c8d3972d0499ce251ab36e01dade9c3d8b45869da35`），
而此前节点只声明 `/usr/bin/unifdef`。上述 SDK、cc-kext 和 firehose 构建因此
仅保留为诊断，不能作为完整声明后的最终节点结果。现已为相关节点声明实际
`unifdef`、Python 和 `xcrun`，并给 `headers` 节点增加固定环境和 Perl 前后检查；
修订后的 `headers` 无缓存节点已执行，归档 SHA-256
`e42358b2f03d3807dcb59b1b2dfa05991c24d1e6d55f0bcdc3f62fbc100276cc`，
与此前头归档逐字节一致。

在新建的私有空缓存目录
`out/arkv-direct-libs-node-20261207-xJURKtfH/`，先执行
`bk build --to=firehose --cache=on --json`，实际执行 `headers`、`sdk-headers`
和 `firehose`，无缓存复用；再执行 `bk build --to=cc-kext --cache=on --json`，
实际执行 `cc-kext` 并复用**本轮刚生成的** SDK。SDK 归档 SHA-256 仍为
`1481eb84a818e113e755d722326bc16c52c23953f4a1d99d55b42879eb294922`；
`libfirehose_kernel.a` 为
`99e8535b4b02fa6f06e899eac5666450dfc10cfd1defaa07a78c4cf39b0a3586`，
`libcc_kext.a` 为
`2bc981f80b55abcdd1da6748fae28c0488cd86b7de2c6be3524d8954475fd3a8`。
两份节点清单与实际文件摘要一致；对历史参考的只读核对中，cc-kext 六个成员
逐字节一致但整个归档不同，firehose 对象的非调试 section、原始重定位及安装头
一致，完整对象不同。仅是节点 `self-checked`：尚未运行最终链接、独立 verifier
或文件读取跟踪，不宣称其余间接工具和依赖已闭合。
既有组件图测试最初要求 enuma 和 core 的 headers 节点完全相同，加入包装器后
该断言失败；现改为验证 core 原有输入和输出仍被保留并要求新包装器。
修正后 Data store、definition preflight 与 headers 共 17 项测试、另有 22 项
definition 测试均为 `self-checked`。

VerifiedRoot 另用新 headers、同任务诊断 XNU 的编译记录、已生成的候选 UFS
对象及上表固定 anchor/policy，调用现有 `build-enuma-verified-root-provider.py`
生产模式试编译并归档。首试在 `:38` 因隔离环境不信任 UniXNU 检出而停止；
只给子进程添加该固定基座的 `safe.directory` 后重跑成功，未改 Git 全局配置。
新归档的 `provider.o` 与历史逐字节一致，`verified_root.o` 和 `xnu_crypto.o`
的非调试 section 与原始重定位一致，完整归档不同；provider 符号集合检查没有
未解析的 provider 符号。脚本明确报告 `signature_checked=false`、
`kernel_linked=false`；这是诊断，不是签名验证。需要将已验证的报告、签名检查、
新 XNU 记录及组件归档接成显式节点，并经适用审查。

随后单独编译项目现有 VerifiedRoot C/OpenSSL host consumer，对两份固定 policy
各调用一次 `vr_host_open`，返回值均为 0；输入摘要以及报告中的块数、长度、
generation、卷 UUID 和签名镜像摘要与 consumer 结果一致。此次没有读取整卷或
重新验证逐块数据；上述 provider 脚本自身的 `signature_checked=false` 不变。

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
| `libVerifiedRootDependencies.a` | **诊断重建及独立于 provider 的 host 签名检查完成，最终节点待接线**：固定 `UniXNU/VerifiedRoot@974f043d0c71ba2e60331483a41c6c6d35274ee3`（BSD-2-Clause-Patent）和本板签名 policy/provider 的合法输入。只读核对发现 `external/enuma-full-ext/owner-verified-block-20261203/` 的 anchor、OS 与 SystemOS policy 各自完整字节均存在于历史 `provider.o`；本次未重新读取整卷，也未验证运行时。不得新建或泄露私钥；6–16h。 |
| `EnumaUfsOwnerQuery.o` | **已重建候选对象，待最终节点复跑**：固定 `package/EnumaUfsOwnerQuery.cpp` 及许可、编译参数。 |
| `libAppleKeyStoreState.a` | **需重建**：固定 `UniXNU/AppleKeyStoreState@8c70daf814aafdf4a3d35e40dde0322655fd0a83` 与 `package/EnumaKeyStoreProbe.cpp`，复现 late 与面板变体；4–8h |
| `libEnumaBootWatchdogPolicy.a` | **已重建候选归档，待最终节点复跑**：固定 `package/BootWatchdogPolicy.c`、头、owner 配置与参数。 |
| `libShengHidInputStandin.a` | **需重建**：固定 `UniXNU/ShengHidInput@71a40e76daeae1bb4127546f96ffa7339c7a06ff`、设备 stand-in 和 bindings/late；4–8h |
| `libArmDTPlatform.a`、`libArmCpu.a`、`libSoftwareAES.a` | **诊断重建完成，待最终节点复跑**：固定各组件、SoftwareAES bindings 和配置；来源及许可见 `docs/reproducible-build-20261124.md:31-35`。 |
| `libmockfs_fixture.a` | **诊断重建完成，待最终节点复跑**：固定 XNU 源及有序补丁；来源及许可见 `docs/reproducible-build-20261124.md:44`。 |
| `libfirehose_kernel.a`、`libcc_kext.a` | **节点重建完成，待集成及独立验证**：固定 SDK、各自源码和官方 recipe；原 `-lfirehose_kernel` 的历史搜索目录中只有对应 `.a`，无同名 dylib/tbd。 |
| `libpthread_kernel.a`、`libcorecrypto_kernel_noasm-namespaced.a`、`libShengPlatformPower.a` | **声明来源/需重建**：按该文 `:40-43` 固定源、工具和生成 recipe；10–20h |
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
- **随机 ADT**：用户决定三个节点均使用默认缓存。官方生成器在 `payload` 缓存未命中时生成 256 B 随机种子，缓存命中后固定；在相同输入且缓存保留的情况下，`payload` 与 `bootimg` 哈希应保持稳定。缓存清除或失效后的重新构建仍会生成新种子，不能把这一跨冷构建的哈希相等当作保证。两个打包节点的后续接线与实建见下文。
- **等价判定**：主机检查及适用审查完成后，还须在另获当轮授权后进行一次上机验证并记录实际观察；未经上机不得声称运行时功能等价。本方案不操作设备。
- **高风险边界**：UFS/store 源中存在 DMA、传输锁和窗口语义，live display 有并发与启动钩子。迁移应保持既有候选的目标行为，不扩大开关、owner binding 或持久化主张；实际触及相关代码/接线须有具体任务 brief 和 `deep_reviewer` 审查。core PASS、旧设备观察及本方案均不能替代最终候选审查。

建议独立 `verifier` 在实现完成后复跑步骤 1–6、检查实际文件访问和三个 fixture，再核验完整 profile 的真实 R1–R4；此前状态仍为 `self-checked`。

## full profile 打包输入核查（2026-12-03）

状态：`self-checked`，未接设备或修改共享机制。最初 `bk check inputs --deny-history` 为 83 项、9 个历史依赖、exit 1。下表的 `R` 是 `/root/enuma-step10/UniXNU/out`，`T` 是 `R/enuma/ipados-17.7.11-21H461/enuma/tree`；“已有替代”表示有现成生成方案，尚未接入 full profile。

| 历史输入 | 分类及依据 |
|---|---|
| `out/live-observation-20261203/feeds` | 八个干净检出的完整副本先逐树校验后分开：七个检出位于 `external/enuma-full-ext/feeds`，整树 SHA-256 `a2ad36d3b73fd65025b0ed56758d12cf149edb3a9081eea5e6d9e8a739395d04`；`ONLYA/corecrypto-2023@11fba65b12d8830630e248dfa8344caf8b065f26` 受 Apple Corecrypto Internal Use License 约束，原副本留在 `out/enuma-full-corecrypto-20261203`，整树 SHA-256 `3971f4c6aea4f5a0a56e348382a82864421f08603281ec2d1a719cdd3153a398`；后续复制及引用见下文。两个目录会在私有构建中组合；原目录未改。 |
| `T/build/xnu/ios-obj` | `enuma_observation.toml` 现将本次构建的私有树传给 observation 重建器；345 个头逐项比对原 pin。KASAN ignorelist 将私有源码路径归一化后比对原 pin，实际编译使用私有副本。 |
| `T/.cache/xnu-work` | 同上，54 个源头逐项比对原 pin；使用本次私有树，而非读取历史树。 |
| `T/.cache/fakeroot` | 同上，一个依赖头逐项比对原 pin；使用本次私有树。 |
| `T/.cache/linux/llvm-project` | 已复制到 `external/enuma-full-ext/llvm-project`，原树与副本均为 `fe8bf0dbeba2a4d59d8bed7ce6fb36871adf4b95c87097f5cd2b0317e6530a3b`；30,004,158 B。来源 `llvm/llvm-project@58c46bae21181fb4240cf964461bea738d96d50e`，Apache-2.0 WITH LLVM-exception，由 `prepare-xnu.py` 构建 `libcc_kext.a` 消费。 |
| `T/.cache/linux/Libc` | 已复制到 `external/enuma-full-ext/Libc`，原树与副本均为 `33d587f2b33e718fba904273ae1d7a2b50814dcfd58dde3f85c2adf58c5ee7f9`；1,020,579 B。来源 `apple-oss-distributions/Libc@899a3b2d52d95d75e05fb286a5e64975ec3de757`，保留文件内原许可，由 `prepare-xnu.py` 提供 `libcc_kext.a` 的头。 |
| `R/ipsw/21H461/kernelcache.decompressed` | IPSW donor，`unixnu.kernel.prelink` 与 PMGR 审核消费，SHA-256 `f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7`；后续本地复制见下文。 |
| `R/enuma/pmgr-selfcheck/reference-22r.macho` | 已预链接的 PMGR 参考内核，由 PMGR 审核与 `build-enuma-platform-power.py` 消费，SHA-256 `48da518122894ba21344c016f09cbc62238848d83dd0ac32f97246c76795cb4d`；后续本地复制见下文。 |
| `R/enuma/pmgr-selfcheck/reference-22r.json` | PMGR 审核用的参考内核报告，核验 donor 关联与组件列表；已复制到 `external/enuma-full-ext/reference-22r.json`，原件与副本 SHA-256 均为 `de2dfc7da3ebb7d7f1f82304d8ded0b5360c4063baad1baf2e2a490f378b0253`。 |

`external/enuma-core-ext` 的 TrustCache 内容是源码头和清单，不是启动 trustcache。生产 OS bundle 已在 `out/production-os-trust-20261113/original-static-system.bundle`，61,356 B，SHA-256 `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7`，命中 board allow-list。此值、两个原始 IM4P、两个模块和 BuildManifest 的哈希均与同目录 provenance 一致；两个模块与 bundle 内对应偏移的字节相同。provenance 的 manifest Digest 算法及对象仍未核实，且此检查不证明运行时信任覆盖。此前 restore 根使用的是 `/root/enuma-step10/UniXNU/out/ipsw/21H461/restore-trust.bundle`，6,440 B，SHA-256 `750b5d8ac5f5b52b8fd02d261caf96dd318db0904b3651ca05d9ae4939de488a`；该值与 `docs/ramblock-host-build.md` 及 board allow-list 一致。生产 OS bundle 不因此证明覆盖 restore 根。

Android `boot.img` 的 ramdisk 是 FAT payload；当前 `rd=md0-ramblock` 的根是 payload 内 `scratch-data.img` 文件中承载的 restore ramdisk，而不是另一个独立的 scratch Data seed。现有 `/root/enuma-step10/UniXNU/out/ipsw/21H461/044-75545-038.restore.dbr` 为 137,445,888 B，SHA-256 `fab7639b00c9683403c0e4a0a3641b04d04d4fcffadb38319d3e237c7d96c841`，与 `docs/ramblock-host-build.md` 的 donor 提取及打包记录一致；其记录的 UUID 证据是原始 APFS 中含该字节序列，未独立遍历 APFS。`out/data-seed-macos-20261119/data.dbr` 是另一用途的 Data seed，不能替代 restore 根。

已构建的 prelink 为 51,351,552 B，仅加上述 restore 根与 restore trustcache 即为 188,803,880 B，超过当前 160 MiB payload 的 95% 门槛 159,383,552 B 达 29,420,328 B，不含 ADT 和配置。按已记录的 2,179,072 B boot 开销估算，189 MiB payload 仍比 95% 门槛至少超 532,060 B，190 MiB 的 boot.img 又比 201,326,592 B 分区超 81,920 B；新构建开销未实测。

固件 FD 已在 `uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd`，板级 DTB 已在 `.cache/firmware/dtb/sm8250-xiaomi-enuma.dtb`，其 SHA-256 分别为 `e524988b8a05f15847ffc991170de8a5e0ead607400421e0835084497a71bf1e` 和 `42d36a005024e1a7c55cb5da077a13bb17e9fb9a79dc9dfac8a61cf1e182f698`；两者不是缺失项。

`bk/pipeline.py` 的动作键包含输入路径、摘要和调用脚本；迁移输入后不可能命中旧的 `definition` 键，须重新构建并建立新缓存。不能通过删除真实依赖或伪造缓存来宣称历史输入清零和旧缓存命中。

私有头树接线的局部验证使用前一次成功的 `definition` 私有构建树，不是新全量构建：400 个头的 SHA-256 逐项匹配，KASAN 路径归一化后匹配；`build-enuma-r64-observation.py --mode observation --tree TREE --output-dir OUT` exit 0，产生的 `libShengUfs.a` SHA-256 `a0ec29ba15078517c78a699774181bf65f7727c153fd0654b1454b6c989e6b83`，与前次同配置归档 `cmp` exit 0。编译依赖文件没有旧树路径，旧路径仅留在调试前缀映射。18 项重建脚本单测 exit 0。新 profile 的完整冷构建及独立 verifier 尚未运行。

其余七个 feeds 的仓库和 commit 以固定 UniXNU `feeds.toml`、`components.toml` 与设备 `unixnu.lock` 为准：`apple-oss-distributions/xnu@d8b80295118ef25ac3a784134bcf95cd8e88109f`（APSL 2.0）、`IOStorageFamily@e45fbe30a7879e0b16e26dddb78538f1b00e0bff`（APSL 2.0）、`AvailabilityVersions@933f9360f1b70dfbda5548386a3d65e0358b4f7d`（文件内许可）、`libdispatch@30fe6a7d945340ce69cef121132f049e810089a5`（Apache 2.0）、`libplatform@a00a4cc36da2110578bcf3b8eeeeb93dcc7f4e11`（Apache 2.0）、`libpthread@c0e60fb5ecfc54cf379c261d3f9572cc22ded891`（文件内许可），以及 `UniXNU/ShengUfs@99d8bcd3e43dd24fc3c8437c67b5d4cc71ab94d0`（BSD 2-Clause）。保留各源文件和原许可，不把这些源码放进设备仓。

按 buildkit 的目录摘要规则虚拟组合上述七个 feeds 与受限 corecrypto，得到原始整树 SHA-256 `04297b9f2be55ef48fbfe06044b68fe7d649edd078e7bfca94eccd2ccb561381`。当时 `bk check inputs --deny-history` 为 81 个唯一声明、0 内容失败、3 个历史依赖、exit 1：`out/enuma-full-corecrypto-20261203`（受限源）、`R/ipsw/21H461/kernelcache.decompressed`（donor）、`R/enuma/pmgr-selfcheck/reference-22r.macho`（参考内核）；后续迁移与重测见下文。两个打包节点、最终 payload 和 boot.img 未生成；没有绕过 95% 门槛或修改共享构建器。

`definition` 构建输出必须位于设备仓 `out/`，以免 Apple 组件复制到仓库根的 `.bk-work`。`test_enuma_definition.py` 的 9 项检查和 `porting-record.py check` 均为 `self-checked`；新 profile 的完整构建与独立复跑仍未执行。

## r4 UFS 根与 Data seed 行为基线（2026-12-03）

状态 `self-checked`：依据 `docs/ufs-launchd-data-20261119-observation.md` 的单次设备观察和 `out/ufs-sm8250-launchd-data-20261119-r1/` 已有候选；本轮没有设备操作或构建。设备观察是主控转录，不证明持久 Data 或交互目标完成。

| 项 | r4 基线 |
|---|---|
| UFS OS 根卷 UUID | `04769D26-2CA0-4825-B443-E2E5F88300F2`；ADT `/chosen/root-matching` 指向此 UUID |
| 临时 Data 卷 UUID | `62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`；内核启用 `XNU_OWNER_DATA_MOUNT=1` 并绑定此卷 |
| Data / store 模式 | Data seed 是 RAM 临时卷；store mode 0，无 `sheng-data-persist` |
| boot-args | `-v serial=3 rd=md0-ramblock pmgr=2 native-ufs-root=1 sheng-pmgr=2` |
| trust 输入 | `out/production-os-trust-20261113/original-static-system.bundle`，61,356 B，SHA-256 `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` |
| Data seed 输入 | `out/data-seed-macos-20261119/data.dbr`，1,142,976 B，SHA-256 `c89592f808326f7c7c831e23238050efd2f92cdb73d24c78e62190053d8e0470` |

本轮用 `mdir -i PAYLOAD -/ ::/EFI/UniXNU` 和 `mtype -i PAYLOAD MEMBER` 只读枚举并计算每个成员的 SHA-256，结果与输入及候选记录一致；`PAYLOAD` 是上述 r4 目录的 `payload.img`。用候选 `check-r4.py` 的 `parse_adt` 只读解析现存 ADT，核得上述根 UUID、`ephemeral-storage=1`、16 B `PackedRAMDisk` 属性和 `vmm-present=1`。文件大小合计 **125,843,769 B**，FAT payload 为 167,772,160 B，`boot.img` 为 169,951,232 B。

| `EFI/UniXNU/` 下成员 | B | SHA-256 |
|---|---:|---|
| `Payloads/kernel.macho` | 124,624,896 | `3ba758425282ff99777b66baf6f283f811c6b0a9d327bdefe5aacc27d9179746` |
| `Payloads/kernel.macho.adt` | 14,048 | `91c0815d8a0bfb6ac03f4dbd6270f244407f2c2ff15aea48af99135f071afdf6` |
| `Payloads/kernel.macho.trustcache` | 61,356 | `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` |
| `Payloads/scratch-data.img` | 1,142,976 | `c89592f808326f7c7c831e23238050efd2f92cdb73d24c78e62190053d8e0470` |
| `unixnu.toml` | 493 | `9ca3084af44555ff8c129aac196613b0b62f2427e58fae97803302d3d01e3e6a` |

现有 full `definition` 不满足此基线：`configs/enuma_observation.toml:45` 选择 observation 归档，`scripts/build-enuma-r64-observation.py:22-23,83-85` 开启 `NATIVE_UFS_OBSERVATION_ONLY=1`；该模式下 `NativeUfs.cpp:2534-2555,2857-2861` 不进入正常 root 且 `startRoot` 返回 false。上次已构建的 `out/bk-definition-all-sources-20261203-r1/out/current/definition-1.bin` 中，`llvm-nm --defined-only` 找到 `__ZN9NativeUfs9startRootEP9IOService` 地址 `fffffff0079e0210`；其机器字节 `00008052c0035fd6` 经 `llvm-mc --disassemble --triple=arm64-apple-ios` 解码为 `mov w0, #0; ret`。同一 prelink 的 `_native_owner_data_` 定义为 0，r4 为 8；该对照不是新 profile 的完整构建结果。仅更换 boot-args、ADT 或 seed 不能恢复 UFS 根和 Data 挂载，不能据此交付 r4 等价镜像。

纠正此前对本地路径限制的解释：用户明确指定本机仓外 `external/` 可保存这些受限输入，仍不得上传。目标不在设备仓或其父目录的 Git 工作树内；`external/.gitignore` 为 `*`，以 `git --git-dir=<设备仓.git> --work-tree=<external> check-ignore --no-index -v` 验证三个目标均匹配该规则。这是对该规则的模拟 worktree 检查，不把仓外目录声称为某个现有工作树的 ignored 路径。三个副本的原件保留：

| 来源 | `external/enuma-full-ext/` 下副本 | SHA-256 |
|---|---|---|
| `out/enuma-full-corecrypto-20261203`，`ONLYA/corecrypto-2023@11fba65b12d8830630e248dfa8344caf8b065f26`，Apple Corecrypto Internal Use License | `corecrypto/` | `3971f4c6aea4f5a0a56e348382a82864421f08603281ec2d1a719cdd3153a398`（buildkit 树摘要） |
| `/root/enuma-step10/UniXNU/out/ipsw/21H461/kernelcache.decompressed` | `kernelcache.decompressed` | `f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7` |
| `/root/enuma-step10/UniXNU/out/enuma/pmgr-selfcheck/reference-22r.macho` | `reference-22r.macho` | `48da518122894ba21344c016f09cbc62238848d83dd0ac32f97246c76795cb4d` |

副本与原件均逐项校验上述摘要，复制时无 EIO 重试；`profile.json`、`pmgr-inputs.json` 和 definition 适配器均已改用副本。本轮 `bk check inputs --deny-history`：81 项、0 内容失败、0 声明历史依赖、exit 0（`self-checked`；不证明所有未声明的传递依赖均已迁移）。

按 `bk/pipeline.py:81-107` 对迁移前 profile 和已校验输入重算的 definition action key 为 `0326ea63c285c4faf7fbe235fbbf14ff019a025a8a617db45ef95e4dd439c2f3`，不在此前 `out/bk-definition-all-sources-20261203-r1/.bk-cache/profile-nodes/`；原键 `278bc5bfa8fd936ff4b14d7b789335841133eea330e20722707e9b86623de95f` 仍在。迁移输入后旧键已失效；调整 UFS 根接线还会再次改变 action key。后者涉及启动链和 DMA，须 `deep_reviewer` 审查。

### r4 编译开关与静态验证（2026-12-03）

`configs/enuma_ufs_boot.toml` 是已证实开关的**取证清单，不是可执行的 UniXNU board 配置**；definition profile 现已显式传入和声明该路径，但适配器会在构建前拒绝该非 board 文件。其他被复用 XNU 对象的完整有效开关未逐一证实。r4 的 `KernelConfigTables.cpo` 配方有 `XNU_NATIVE_UFS=1`、`XNU_NATIVE_RAM_BLOCK=1`；UFS 采用 WIP r11 真实 ARM64 命令，owner 单元采用 r4 的 `kernel-build-result.json:macros` 与 `-dM` 输出。下表中的差异不是声称现有适配器能表达这些值：

| 项 | observation → r4 | 原因 / 控制范围 |
|---|---|---|
| `CONFIG_XNU_NATIVE_UFS` / `XNU_NATIVE_UFS` | `y` / 1 → `y` / 1 | 编入 UFS personality；不决定 observation 归档是否允许根路径 |
| `NATIVE_UFS_OBSERVATION_ONLY` | 1 → 0 | 去掉 `startRoot` 的直接拒绝分支 |
| `NATIVE_UFS_EXTERNAL_STORE_PROVIDER` | 1 → 0 | store 六符号由 `NativeUfs.o` 提供，而不是 RamBlock stub |
| `NATIVE_UFS_REUSE_DIAGNOSTIC` | 1 → 0 | 关闭 observation/reuse 诊断分支 |
| `NATIVE_VERIFIED_BLOCK` / `NATIVE_VERIFIED_BLOCK_MULTI_POLICY` | 1 / 1 → 1 / 1 | 保留签名多 policy 的块验证支持 |
| `XNU_OWNER_ROOT_AUDIT` / `XNU_OWNER_ROOT_TRUST` / `XNU_VERIFIED_ROOT_PROBE` | 0 / 0 / 0 → 1 / 0 / 0 | `bsd_init.o` 单元的 root 审计、root trust、probe 开关；不是 store 模式 |
| `XNU_OWNER_CACHE_MOUNT` / `XNU_OWNER_CACHE_STARTUP` / `XNU_OWNER_UNION_SYSTEMOS` | 0 / 0 / 0 → 1 / 1 / 1 | `kern_exec.o` 中 SystemOS 挂载、启动和 union 路径 |
| `XNU_OWNER_BOOT_MANIFEST` / `XNU_OWNER_DATA_MOUNT` | 0 / 0 → 1 / 1 | 分别启用 manifest 发布和 RAM Data 挂载；manifest 同时需重编 `IOKitBSDInit.cpo` |
| Data / SystemOS / OS UUID | Data 未定义 → `62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F`；后两项在两者的生成头均为 `8846FE78-2910-4297-AF97-D59BB6F8FC16` / `04769D26-2CA0-4825-B443-E2E5F88300F2` | `kern_exec.o` 使用生成头，UUID 必须对应 seed 和签名窗口；observation 的 ADT 根仍是 restore UUID |
| store provider / policy | `stub`、跳过 VerifiedRoot → WIP r11 内建 store、链接原签名 owner-policy 归档 | r4 没有使用当前新配置中名为 `r64` 的选择器；mode 仍为 0 |
| `native-ufs-observe-reuse` | boot-arg `=1` → 未传 | 运行时参数，r4 改用 `native-ufs-root=1`；不是编译宏 |

其余相关取值见 TOML。原 r4 先有准备树，再对 `bsd_init.o`、`IOKitBSDInit.cpo`、`kern_exec.o` 分别重编并链接三个历史归档，不是从单一 defconfig 冷构建。definition 此前固定选择 observation board，现由 profile 传参；官方 `scripts/build-xnu-4k-baseline.sh:389-391` 仍拒绝 r4 的 `ROOT_TRUST=0` + `CACHE_MOUNT=1` 全局组合。不能通过标记 profile 输入或改变已知宏假装重现；需要另做分单元构建接线并经审查。

本轮在临时目录以 `resume-20261118-r11/result.json` 的 `compile-target-arm64` 原 argv、cwd 和官方 `linux_env` 重编历史 `NativeUfs.cpp`，只替换 `-o`；编译 exit 0，`llvm-objdump -d --demangle` 显示 `NativeUfs::startRoot` 有 591 条指令。`llvm-nm -A -g --defined-only` 检查该临时对象及 r4 原 RamBlock、VerifiedRoot 归档，六个 `_native_ufs_store_*` 各唯一归属于临时 `NativeUfs.o`；另检查 r4 最终链接记录的全部 9 个 force-loaded 归档，六者均唯一归属历史 `libShengUfs.a:NativeUfs.o`。历史 r4 `kern_exec.o` 有 8 个 Data 全局符号。该检查只证明历史单元组合可编，不验证新清单的构建接线或新最终链接；静态门禁未通过，未启动后台 definition 构建。

静态复跑命令（只在本机临时目录写重编对象，不改旧候选或设备）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3 -B - <<'PY'
import json, os, re, subprocess, sys, tempfile
from pathlib import Path
from types import SimpleNamespace
D = Path.cwd()
sys.path.insert(0, "/mnt/d/Code/PortingiOS/UniXNU/scripts")
from unixnu.kernel import linux_env
tree = Path("/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree")
env = dict(os.environ, **linux_env(SimpleNamespace(tree=tree)))
env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]
env["PYTHONDONTWRITEBYTECODE"] = "1"
r = json.loads((D / "out/ufs-sm8250-startroot-wip-20261118/self-check/resume-20261118-r11/result.json").read_text())
c = next(x for x in r["commands"] if x["tag"] == "compile-target-arm64")
final = D / "out/ufs-sm8250-launchd-data-20261119-r1/self-check"
link = json.loads((final / "kernel-build-result.json").read_text())
argv = next(x["argv"] for x in link["commands"] if x["tag"] == "link-native-macho")
archives = [Path(x.split(",", 2)[-1]) for x in argv if x.startswith("-Wl,-force_load,")]
names = ["_native_ufs_store_" + x for x in ("mode", "open", "read", "write", "sync", "gpt_check")]
with tempfile.TemporaryDirectory(prefix="r4-ufs-static-", dir="/mnt/c/Users/Administrator/AppData/Local/Temp/opencode") as tmp:
    obj = Path(tmp) / "NativeUfs.o"
    cmd = c["argv"][:]
    cmd[cmd.index("-o") + 1] = str(obj)
    subprocess.run(cmd, cwd=c["cwd"], env=env, check=True)
    text = subprocess.check_output(["/usr/bin/llvm-objdump", "-d", "--demangle", str(obj)], text=True)
    body = re.search(r"(?m)^[0-9a-f]+ <(?:_+)?(?:NativeUfs::startRoot\(IOService\*\)|_?ZN9NativeUfs9startRootEP9IOService)>:\n(.*?)(?=^[0-9a-f]+ <|\Z)", text, re.S)
    assert body
    instructions = [x for x in body[1].splitlines() if re.match(r"^\s*[0-9a-f]+:", x)]
    assert len(instructions) > 2
    print("startRoot instructions:", len(instructions))
    for inputs in ([obj, final / "libRamBlock.a", final / "libVerifiedRootDependencies.a"], archives):
        owners = {name: [] for name in names}
        for path in inputs:
            text = subprocess.check_output(["/usr/bin/llvm-nm", "-A", "-g", "--defined-only", str(path)], text=True)
            for line in text.splitlines():
                parts = line.split()
                if parts and parts[-1] in owners:
                    owners[parts[-1]].append(parts[0])
        assert all(len(v) == 1 and "NativeUfs.o:" in v[0] for v in owners.values()), owners
        print("unique store owners:", owners)
    text = subprocess.check_output(["/usr/bin/llvm-nm", "-g", "--defined-only", str(final / "objects/kern_exec.o")], text=True)
    data = {x.split()[-1] for x in text.splitlines() if x.split() and x.split()[-1].startswith("_native_owner_data_")}
    assert len(data) == 8, data
    print("historical Data symbols:", len(data))
PY
```

### owner-root 门禁与当前 UFS 单元（2026-12-03）

`UniXNU/scripts/build-xnu-4k-baseline.sh:389-391` 原文：

```sh
if [ "$OWNER_CACHE_MOUNT" = 1 ] && [ "$OWNER_ROOT_TRUST" != 1 ]; then
  echo 'The offline SystemOS mount requires real independent owner root enforcement' >&2
  exit 1
fi
```

`git blame -L 384,392` 和 `git log --all -S` 均追到仓库根提交 `dec4c7b5b64f35c8a95a828fb0f8375d91eae6a5`（2026-10-19，提交信息 `Initial import`）；该提交无父提交，无法据此确定最初编写时间或关联 issue。`docs/zh/concepts/security.md:40-57` 描述 owner root 和 signed verified block，但本地未找到该门禁的专项 issue 记录。门禁要求在启用 SystemOS mount 前启用独立 owner root 接受路径，不是已证明该宏组合必然不能启动的证据。

`offline-owner-root-binding-audit.patch:9-33` 中 audit 只记录 owner 判定；`ROOT_TRUST=1` 才把它用于接受，否则 Apple rootauth 失败会 panic。r4 重放准备树的编译记录，分别编译 `bsd_init.o`（audit/trust/probe = 1/0/0）和 `kern_exec.o`（cache/startup/manifest/union/Data = 1），再替换 filelist 并链接 UFS、RamBlock、VerifiedRoot 和 owner query；没有重新调用顶层门禁（`out/ufs-sm8250-launchd-data-20261119-r1/self-check/build_kernel.py:280-355,410-454`）。此外 r4 传 `rd=md0-ramblock`；XNU `bsd_rooted_ramdisk()` 仅检查 `rd` 的 `md0` 前缀，而 `bsd_init` 以其结果跳过整个 rootauth 分支，不能把它当作早期独立根接受已执行的证据。后续 `native_owner_cache_prepare` 另检查实际只读 root 和 SystemOS 的 verified-block 授权，失败返回错误并走 panic；这不等于早期 rootauth。

供主控选择，均未实施：

1. 使用官方允许的 `ROOT_TRUST=1`、`ROOT_AUDIT=1`、`VERIFIED_ROOT_PROBE=1`、`NATIVE_VIRTIO_BLOCK=1`，并满足 AES、crypto prelink 和实际 provider/归档依赖，同时启用 cache/manifest/Data。代价是 root trust 和额外 Virtio/crypto 接线与 r4 不同，须检查重复符号和实际 owner provider；官方 guard 可接受不等于本板可构建或可启动。`SOURCE_STORAGE=1` 是 guard 的另一条件，但当前官方 source-storage 构建器限定 arm64e/iPadOS 26+，不是本板 arm64/iPadOS 17 的现成替代。
2. 在设备侧编排中按 r4 重放分单元编译及最终链接，不修改官方脚本。这实际绕过了官方全局门禁，须审查编译输入、依赖、owner policy 和最终调用链；若 `rd` 仍保持 r4 值，早期 Apple rootauth 仍被跳过，错误或失效的 provider 可能失去该早期保护，后续校验拒绝则会 panic。当前没有官方允许的跳过环境变量；给官方脚本新增覆盖开关会改变其语义，本轮不做。

当前 r64 候选源码 `candidates/shengufs-r64-source-20261129/Source/native/NativeUfs.cpp` 的 SHA-256 为 `7ec57752896a57621ba02a14449a8b81fd15a79a8e0b5a92576c8b2548dfab6b`；上轮 591 条指令来自历史 r11 `out/ufs-sm8250-startroot-wip-20261118/self-check/resume-20261118-r11/merged-source/NativeUfs.cpp`，SHA-256 `6ee5fb866c9bcdc5b1c50268ede8dc86f3eef1526c3784b3e8f0664da27ccb69`。两条记录的 10 个显式 `native_ufs` 宏与新 TOML 完全一致，两个源码预处理所得 `NATIVE_UFS_*` / `NATIVE_VERIFIED_BLOCK*` 宏也无差异；其他历史内核单元的完整宏仍未知。

用当前 r64 源码和 TOML 的 10 个宏单独编译 exit 0（12 条 `missing-designated-field-initializers` 警告，该现有构建器将此警告降级），`NativeUfs::startRoot` 有 **615 条指令**，新对象与 r4 其余 8 个 force-loaded 归档合查时六个 store 符号各唯一归属该新对象。此为单元级 `self-checked`，不是新配置的最终链接或设备验证。复跑：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3 -B - <<'PY'
import importlib.util, json, re, subprocess, tempfile, tomllib
from pathlib import Path
D = Path.cwd()
S = D / "candidates/shengufs-r64-source-20261129"
pins = json.loads((S / "input-pins.json").read_text())
rec = json.loads((S / "compile-command.json").read_text())
config = tomllib.loads((D / "configs/enuma_ufs_boot.toml").read_text())
assert not any("claim" in x["path"].lower() for x in pins["dependencies"])
spec = importlib.util.spec_from_file_location("rebuild", D / "scripts/rebuild-sheng-ufs-r64.py")
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)
builder.validate_inputs(S, pins)
final = D / "out/ufs-sm8250-launchd-data-20261119-r1/self-check"
result = json.loads((final / "kernel-build-result.json").read_text())
link = next(x["argv"] for x in result["commands"] if x["tag"] == "link-native-macho")
archives = [Path(x.split(",", 2)[-1]) for x in link if x.startswith("-Wl,-force_load,") and not x.endswith("/libShengUfs.a")]
assert len(archives) == 8
names = ["_native_ufs_store_" + x for x in ("mode", "open", "read", "write", "sync", "gpt_check")]
with tempfile.TemporaryDirectory(prefix="current-ufs-config-", dir="/mnt/c/Users/Administrator/AppData/Local/Temp/opencode") as tmp:
    obj, dep = Path(tmp) / "NativeUfs.o", Path(tmp) / "NativeUfs.d"
    cmd = builder.compiler_command(rec, pins, S / "Source", obj, dep)
    for name, value in config["native_ufs"].items():
        prefix = "-D" + name + "="
        matches = [i for i, arg in enumerate(cmd) if arg.startswith(prefix)]
        assert len(matches) == 1
        cmd[matches[0]] = prefix + str(value)
    subprocess.run(cmd, cwd=rec["cwd"], env=builder.clean_environment(), check=True)
    builder.check_dependencies(dep, rec["cwd"], pins, S / "Source")
    text = subprocess.check_output(["/usr/bin/llvm-objdump", "-d", "--demangle", str(obj)], text=True)
    body = re.search(r"(?m)^[0-9a-f]+ <(?:_+)?(?:NativeUfs::startRoot\(IOService\*\)|_?ZN9NativeUfs9startRootEP9IOService)>:\n(.*?)(?=^[0-9a-f]+ <|\Z)", text, re.S)
    assert body
    count = sum(bool(re.match(r"^\s*[0-9a-f]+:", line)) for line in body[1].splitlines())
    assert count > 2
    print("startRoot instructions:", count)
    owners = {name: [] for name in names}
    for path in [obj, *archives]:
        text = subprocess.check_output(["/usr/bin/llvm-nm", "-A", "-g", "--defined-only", str(path)], text=True)
        for line in text.splitlines():
            parts = line.split()
            if parts and parts[-1] in owners:
                owners[parts[-1]].append(parts[0])
    assert all(len(v) == 1 and "NativeUfs.o:" in v[0] for v in owners.values()), owners
    print("unique store owners:", owners)
PY
```

definition 现由 profile 的 `--config` 参数选择 board，适配器同时读取该 board 的 `[kernel].defconfig`；所选路径也单独声明为 source 输入，buildkit 的 action key 包含命令和文件摘要。当前 profile 指向证据 TOML，适配器因其缺少 `schema_version = 2` 而在准备构建树前明确拒绝；切换参数为已声明的 `configs/enuma_observation.toml` 可选择原诊断路径。本轮对 observation 只实际运行了 `unixnu defconfig`（exit 0），未重建整颗内核；单测还用隔离缓存验证配置内容变化导致新 action key 和重执行。

独立 verifier 可先只读复跑以下检查；`--deny-history` 的当前预期结果为 0 项、exit 0。完整构建和两次缓存测试须待上述阻塞解除后再执行。

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit /home/wh1stl3/.local/bin/python3 -B -m bk check inputs --profile="$D/profiles/enuma-full/profile.json" --deny-history
llvm-nm --defined-only "$D/out/bk-definition-all-sources-20261203-r1/out/current/definition-1.bin"
mdir -i "$D/out/ufs-sm8250-launchd-data-20261119-r1/payload.img" -/ ::/EFI/UniXNU
```

### owner query 头文件初始化告警（2026-12-03）

本轮未改 XNU、官方构建器或 patch。`EnumaUfsOwnerQuery.cpp` 用 observation 树的 `NativeVirtioBlock` 编译记录、移除 `CCC_OVERRIDE_OPTIONS` 后，首个完整诊断为：

```text
.../build/xnu/ios-obj/EXPORT_HDRS/osfmk/vm/vm_kern.h:629:2: error: missing field 'kmg_type_hash' initializer [-Werror,-Wmissing-designated-field-initializers]
  629 |         };
      |         ^
```

该记录的告警选项为 `-Wall -Wextra -Werror -Wno-unused-parameter -Wno-c99-designator -Wno-reorder-init-list -Wno-deprecated-enum-enum-conversion -Wno-unnecessary-virtual-specifier`。同一记录编译 observation 原 `NativeVirtioBlock.cpp`，不设 verified 宏时也出现相同首错；分别开启两个 verified 宏再编译 Virtio 和 query，首错不变。两个源单元分别有 11、10 个同类错误，不是初始化顺序告警或本轮宏引入。

官方 `scripts/unixnu/kernel.py:79-102,170-185` 的 `linux_env()` 在 Linux 构建时用 `CCC_OVERRIDE_OPTIONS` 追加 `-Wno-missing-designated-field-initializers` 和 `-Wno-unused-but-set-global`；保留这一原环境时 observation Virtio 与 query 均编译 exit 0、无告警。之前的单元实验清除了这一环境变量；`scripts/rebuild-sheng-ufs-r64.py:97-104` 的 `clean_environment()` 也明确移除它，并在该 r64 编译命令里对缺字段告警局部降级。这不是已经完成的 definition 构建丢失环境的证据。XNU 聚合初始化未列字段按 C++ 规则零初始化；直接修复需改多个上游 XNU 头文件及宏，超出本轮禁止修改内核与 patch 的边界。此前 query 头文件上的局部 pragma 已按用户决定撤销；撤销后按 observation 编译记录和官方 `linux_env()` 重编 observation Virtio 与 query 均 exit 0、无告警（`self-checked`）。后续板级 query 和 Virtio 包装编译须透传官方环境，不新增全局抑制项或覆盖其值；最终接线尚未验证。

`native_verified_block_wrong_uuid_refused = 1` 沿用官方 VirtioMmioBlock 根提交 `5f5881dd58ba039edaff5b1d850dd308bd93f89a` 的 UFS hook 分支；该数值不是一次错误 UUID 调用的结果，不能作为 UFS 负测证据。真实负测应以错误 UUID 调用认证并检查拒绝，本轮不改变该诊断值。

### verified-block 分派器主机子阶段（2026-12-03）

本板替代的性质是：用 ShengUfs verified-block 链履行官方以 Virtio 为代表的存储契约，非官方脚本原组合。设备侧包装单元通过预处理重命名官方 Virtio 三个查询入口，板级 UFS 查询在该构建中重命名为独立入口；三个原公开名称只由分派器定义。分派器先按实际 IOMedia 匹配及最近的已识别 provider 分类，再调用对应查询；双方的过滤器在重新查询期间遇到另一类 provider 时拒绝。共享诊断全局变量仅在新构建中引用官方定义，UFS-only 原构建仍保留自己的定义；`wrong_uuid_refused = 1` 没有改。

实际分派源码配 IOKit host 模型测试了三类 provider、最近祖先、嵌套链拒绝、重复媒体和错误 UUID；原板级 query/UFS 实际函数体另以真实已签名 policy 和 host IOKit 模型测试了错误预期 UUID、错误签名 UUID、非 UFS、重复媒体和 SHA-384，返回值与拒绝后的零 digest 均检查（`out/owner-query-dispatch-negative-20261203-r2/result.json`）。这不是设备 I/O 或真实 IOKit 并发验证。私有临时树使用官方 `linux_env()` 编译三个 ARM64 单元，调用官方绑定器检查 190 个 storage ABI 槽，并用 `llvm-nm -m` 确认归档内三个公开名称各有一个分派器强定义；无最终内核链接或调用方归属证据。源码分派要经历分类及后端再次查找，provider 注册变化与共享诊断并发语义须 deep review；不得以 host 模型放行设备。

已从原有独立验证报告指定的 OS/SystemOS policy 和公共 anchor 在 ignored `external/enuma-full-ext/owner-verified-block-20261203/` 创建本机副本。四个 OS probe 块在原始镜像中读取后，使用官方 `vr_host_open` 和 `vr_host_block` 实际验证；索引为 `0,1,741892,1483784`，长度为 `4096,4096,4096,1536`，补零样本 SHA-256 为 `854713cdd9059822d0c9541d579677696b39c1f5c99378919ee8b63f3b544b7b`。当轮样本存于 `out/owner-verified-block-20261203/os-probe-samples.bin`；2026-12-04 的裁定和迁移见下文。完整块验证沿用原报告，不声称本轮重新验证全部块。设备侧 provider 构建器可选编译未修改的官方 probe，并让现有 UFS provider 一次提供 policy/crypto 和 probe 所需输入；target 对象及 UFS/probe 两归档构建自检 exit 0，尚未验证最终链接。

当前私有 observation 树以官方 `CCC_OVERRIDE_OPTIONS` 重编 r64 `NativeUfs.o`，与原编译对象均为 SHA-256 `c7acc3659d54138c6eb2a2fec3f421b165fc2909a612ade0bbebee4ae7f4ee32`，反汇编与重定位一致；当前树 default archive 为 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`（`self-checked`）。r64 安装入口已改用当前树和官方编译环境，仍须完整构建接线。

### UFS definition 接线与门禁（2026-12-03）

设备侧新增 format-2 UFS 配置及独立 defconfig，选择 r64、真实 OS/SystemOS policy 和 anchor、probe、audit/trust/cache 及所需的原始 crypto 配置；OS 和 SystemOS 的 UUID 对照签名报告，payload 不设 `rd`，指定的 OS root UUID 与报告一致。原 observation 配置及默认 board 未改。官方 defconfig、archive 计划顺序和 16 个 definition 测试、2 个 dispatcher 测试均 `self-checked`。官方双存储 gate 根据归档名读取 `VirtioMmioBlock.o`/`RamBlock.o`，设备侧在私有树创建与 `NativeVirtioBlock.o`/`NativeRamBlock.o` 字节相同的副本；使用新编 dispatcher 和旧私有树的 RamBlock 对象运行该原始 gate 成功，不能据此证明未来最终链接。以旧私有树的源码、头和编译记录重新编译 `bsd_init.c`（audit/trust/probe 为 1）后，观察到 `VNOP_IOCTL`、root 授权和 probe 的未定义引用；编译产生 549 个 warning。源码显示非 macOS 且 `rd` 非 `md0` 时走该检查，这不证明设备可到达它或最终链接的调用边正确。

当轮输入门禁 `bk check inputs --profile=profiles/enuma-full/profile.json --deny-history`：88 个声明内容均匹配，但样本位于 `out/` 被 buildkit 判为 1 项历史依赖，命令 exit 1。此规则也适用于实际已验证的原始 OS 数据块；未改 buildkit 或通过路径伪装绕过。无当轮最终完整链接、prelink、调用方解析和设备证据；deep reviewer 此前调用失败，按用户决定不重试或换通道。所有结果仅 `self-checked`，当轮后台 definition 构建未启动。

### 历史路径扫描与当前处理（2026-12-04）

扫描 `profiles/enuma-full/profile.json`、`pmgr-inputs.json`、4 个配置文件及全部 49 个 `scripts/build-enuma-*.py`。profile 原有 88 条声明，其中 `target2/tree` 的 3 条是真实使用的旧 ABI 头输入，现改从本次私有树生成/选取并删除冗余声明；7 个 storage ABI 头及两个组件头与旧输入的 SHA-256 全部相同。r64 的 401 个旧 XNU 路径原已重定位，另外 9 个旧 ABI 文件现一并重定位；旧路径仅保留为 debug 前缀映射，不作为读取路径。用上轮私有树为前态重编，depfile 不含旧 `target2` 或旧 `/root/enuma-step10/UniXNU/out`，归档 SHA-256 仍为 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`；这不是新完整构建证据。

9 个已对齐输入依次为 `IOBlockStorageDevice.h` `afe6609327355c84a70f764c55291d41931e47dedbfb49dc9a2b3601902cdd9c`、`IOStorageDeviceCharacteristics.h` `eb054c1ac78d6d893b1c60221aeedad4edddec735836a76924aef722469b2be4`、`TargetConditionals.h` `2dbd9a6885bd6ece5195c2f67c75e29c63bd7519cbbe8b6bcc6ebd279de118b2`、`IOStorageProtocolCharacteristics.h` `704a61da21588227bda6e0fdacadf24e763fe36ff2e215da47b7d922cd619649`、`IOStorageControllerCharacteristics.h` `5a187d3e33b5a45d1a55b798d80b2973ea5da1b55735f7a6bef5acec024fc844`、`IOMedia.h` `f8d96b002ec37bdc32e8b715394b8324e399f73ede88ac5d2d9770780e7a3bab`、`IOStorage.h` `9f8125d6b4fc3915185960f571ba5007ff59bbad362199dddd67c005b294f540`、`verified_root.h` `fef4bdbd541734041c1bd6456cb5aeccb1a1b1fa5912eecf1b8f61bf03d954d4`、`VerifiedBlockPolicy.h` `61788332a5548eb32c9b6f78a30c2a52ac9ea1c2763e979cfd8d9c82f73fc9bf`。

此前唯一仍声明的历史输入是 `out/owner-verified-block-20261203/os-probe-samples.bin`。它是 iPadOS 17.7.11 / 21H461 签名 OS 卷 `04769D26-2CA0-4825-B443-E2E5F88300F2` 的四块数据，由 `build-enuma-verified-root-provider.py` 检查并嵌入，官方 `verified-root-probe.c` 对其执行四次真实 `vr_verify_block`；`offline-owner-root-check=1` 使该 probe 在启动时有调用条件。逐块核对原始镜像偏移及 `vr_host_open`/`vr_host_block`，文件 hash 为 `854713cdd9059822d0c9541d579677696b39c1f5c99378919ee8b63f3b544b7b`。迁移前 `--deny-history` 对 85 条声明返回 1 项历史依赖、exit 1。

用户 2026-12-04 裁定：四块离散样本可放在设备 Git 仓之外的本地 `external/`，核心是不进 Git、不上传；撤回先前要求这些样本必须物理留在 `out/` 的解释。检查目标不在 Git 仓内、D 盘可用 197,794,082,816 B 后，将样本复制至 `/mnt/d/Code/PortingiOS/enuma/external/enuma-full-ext/os-probe/os-probe-samples.bin`，原文件保留；迁移后完整 SHA-256 不变，profile 与构建环境均引用新路径。禁止将样本上传 GitHub、CI artifact 或 Release。

迁移后 `bk check inputs --profile=profiles/enuma-full/profile.json --deny-history` 为 85 个声明、0 内容失败、0 历史依赖、exit 0；16 项 definition 测试 `self-checked`。开始前检查 UniXNU `origin HEAD` 为 `137740473de6ce9026484f69eb3c5d1703cf77ee`，活动基座仍固定于 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`。

2026-12-04 10:02:10 +08:00 从设备仓的 `out/bk-definition-full-20261204-r1/` 以 `nohup` 启动 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit /home/wh1stl3/.local/bin/python3 -B -m bk build --profile=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma-full/profile.json --to=definition --cache=off --json`；PID `533757`，日志 `out/bk-definition-full-20261204-r1/nohup.log`。启动时进程存在；实际构建完成状态、最终链接和 prelink 尚未验证，不据此证明可上机。

2026-12-04 后续更正：上述 PID 已消失，原目录仅有空日志；第二次 systemd 构建在日志转发器读取日志时报 `ENODATA`、单元 exit 1。`out/bk-definition-restart-20261204-r1/` 为本轮失败遗留，保留未删除，待后续统一清理；旧启动命令副本位于 `out/bk-definition-direct-20261204-r1/previous-start-commands.txt`。两次均无已确认的最终构建结果。

2026-12-04 11:27:56 +08:00 以 systemd 直接启动无缓存 definition 构建，单元 `bk-definition-live-20261204-r1.service`，`bk` PID `570064`，完整命令及输出位于 `out/bk-definition-live-20261204-r1/`。约 430 秒时 bootstrap 日志 2,185,346 B、`.o` 45 个；约 619 秒时日志 7,927,967 B、`.o` 69 个，单元仍为 `active/running`（`self-checked`）。systemd 外层日志启动时为 0 B，增长检查使用真实内层日志；最终构建及设备行为尚未验证。

该构建的 bootstrap 缺符号被官方驱动容忍，随后 mockfs、Virtio 分派器等归档已生成；真正停止点为 `archive-17-replace-sheng-ufs-r64.log:1` 的 r64 归档哈希不匹配，最终链接未执行。当前树内暂存的源码路径同时匹配通用树映射与源码映射，Clang 采用后者声明的通用映射，导致调试路径偏离固定对象；将更具体的源码映射放最后后，实测单个单元和归档重建分别恢复固定 SHA-256 `c7acc3659d54138c6eb2a2fec3f421b165fc2909a612ade0bbebee4ae7f4ee32` 与 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`，未放宽校验。最终链接和 prelink 仍待验证。

修复后的脚本在现有树内单独构建也重现上述两个哈希，21 项回归测试 exit 0（`self-checked`）。归档级 `llvm-nm` 确认 mockfs 三符号和分派器三符号各有定义，`bsd_init`、`kern_exec`、`IOKitBSDInit` 对应未定义引用存在；这不证明最终链接。用户澄清禁删范围仅为 `out/bk-definition-full-20261204-r1/` 和 `out/bk-definition-restart-20261204-r1/`，测试与构建系统清理自身临时目录不违规，授权重建 `build/storage-abi/include`。16:00:29 以 `systemd-run --service-type=exec` 直接启动官方 `unixnu build kernel` 增量续构，单元 `bk-definition-resume-20261204-r1.service`，最终链接与 prelink 待结果。

续构于 16:37:40 正常结束，耗时 37 分 11 秒；10 分钟快照为 `active/running`，主日志 2,231→6,804 B、归档 01 日志 0→227 B，两个 corecrypto 归档各重编译 529 个对象。结束后 XNU 对象目录 1,011 个文件中 97 个修改时间不早于本次启动，未重新编译全部对象。官方驱动重做归档并使用已有编译树；这是失败的 buildkit 节点内单独续构，不是 buildkit 节点或缓存测试成功。

native `mach.development.bcm2837.unstripped.noctf` 为 91,918,856 B，SHA-256 `af2f77099a3508da9dcb1a63d288ada80367f2cba6e6e29e684f41020b1e0048`；prelink `kernel/kernel.macho` 为 124,764,160 B，SHA-256 `506edc73a43801ec4cad0ba405d200b8d772f591fb1327151e12112e55fe2fbc`。二者 `__TEXT_EXEC,__text` 地址、8,148,788 B 大小及 SHA-256 `6f1b65ebe64bf39b7ed3523fcf79fd8c2f86a29824108580c68abce759e89c5d` 一致（`self-checked`）。

`_mockfs_mountroot` 定义在 XNU `bsd/miscfs/mockfs/mockfs_vfsops.c`；`vfs_conf.c` 的引用受 `MOCKFS` 保护，此板继承 `CONFIG_XNU_SOURCE_MOCKFS=y`。bootstrap 按设计省略外部归档，所以没有该定义；本次未修改 mockfs，正式链接由官方脚本 `-force_load` 已构建的 `libmockfs_fixture.a`。三项 `native_verified_block_*` 同样仅在 bootstrap 因缺归档报未定义；设备侧构建器编译双后端及分派器、放入 Virtio 归档，官方正式链接 `-force_load` 该归档，存储别名对象供官方绑定哈希校验。前缀映射修复只恢复 r64 哈希，与两组缺符号无直接因果。

对 native 和 prelink 分别运行 `llvm-nm -m -g`，`_mockfs_mountroot` 与三项分派符号各只有一个非弱外部定义；最终 native 的反汇编在 `_bsd_init`、`_load_init_program`、`_native_owner_publish_boot_manifest` 分别调用对应分派符号。`_kernel_bootstrap_thread` 调用 `_bsd_init`；后者对非 ramdisk 分支加载 `0x80046833` 并调用 `_VNOP_IOCTL`，随后执行只读设备的 owner 判断及失败分支。`_load_init_program` 保留根授权、SystemOS 设备查询、复验及失败分支；`_native_ufs_block_authenticates` 调用 `safeMetaCast` 和实际 `authenticatesVolume`，后者含 `strcmp` 与 SHA-384 调用，非固定返回 stub。以上为静态机器码检查，不证明运行时路径或设备行为；独立 verifier 尚未复跑。

2026-12-04 16:48:11→19:58:18，`bk-definition-cached-20261204-r1.service` 直接执行 `bk build --to=definition --cache=on` 并正常结束，耗时 3 小时 10 分 7 秒；`build.log` 报 `executed=["definition"]`、`reused=[]`。约 10 分钟时单元 `active/running`，真实 bootstrap 日志由 0 增至 9,332,215 B、对象由 0 增至 88 个。新目录的冷缓存写入一个 definition 条目，缓存和发布副本均重算匹配；暖缓存和后续打包结果见下文。

本次 native 为 91,921,016 B、SHA-256 `86f33aee3ddf672c2f06f09713bdd48f9381563650f731ab09212d180832ab8b`，prelink 为 124,764,160 B、SHA-256 `23b209a19cab5505843083343b6eeeae45908397421e1cb2cd5c14bc579b6563`，与上述续构两份哈希均不同。两次 `.config` SHA-256 均为 `ab4ae42ae7515bc970fc76f4f98e8432ea34295adeade790cb95a235c657a0fa`，r64 归档均恢复原固定哈希；但续构由官方驱动器复用既有对象，bk 使用新私有工作树，且两次实际内核分别嵌入 `14:00:51` 与 `19:20:11` 的生成时间及各自的工作路径。代码节 8,148,788 B 中有 132,385 字节不同，抽查 `_kdp_unknown` 为相同字符串引用地址改变；不据此断言其他差异均等价。这两次驱动器和全量/增量方式不同，不能据此断言同条件构建非确定性；早前观察到构建时间与工作路径影响产物，尚未以两次 bk 冷构建证实。均为 `self-checked`，未上机。

四块有效数据总计 13,824 B，文件含补零共 16,384 B；对有效字节逐块取 SHA-256 的结果为：

| 卷块索引 | 字节数 | SHA-256 |
| --- | ---: | --- |
| 0 | 4096 | `9952a0411f72b72a46f1cb396742dd10b9ccaa6307f2bff22d970fcb0f1bf97c` |
| 1 | 4096 | `ad7facb2586fc6e966c004d7d1d16b024f5805ff7cb47c7a85dabd8b48892ca7` |
| 741892 | 4096 | `3addfc38cb1c3997b9161f93228b525bed6681ea494df2cefd2bdd00606d79e7` |
| 1483784 | 1536 | `9e8f051bd3f94e354a2338b459c38befce0184a0c1df0e331df33be60a243558` |

静态扫描 49 个脚本中的字符串常量，发现 156 次、76 个不同的 `out/` 或 `/root/enuma-step10/` 路径片段；其中 `out/`、`out/.` 是提示或输出边界，样本是当前真实输入，其余为旧重放/诊断脚本中的历史输入、输出或内嵌重写模板，未全部迁移。部分脚本还从历史 `link.filelist`、JSON 和其他脚本动态取路径，以下是字面片段清单而非动态闭包；不把旧脚本说成当前 definition 的实际消费，也不把输出路径当输入删除。配置文件另有 2 处历史路径注释，`pmgr-inputs.json` 无旧路径。

已确认的运行期动态历史输入包括：`build-enuma-r23-hid-standin.py:23,328` 从 r21 名称拼出 r19 归档；`build-enuma-r25-census.py:23,147-160` 从旧输出的 filelist 和链接参数解析对象及库；`build-enuma-owner-data.py:407-409` 从旧 recipe JSON 取旧 `out/userdata-prepare-20261112-b/` 的报告和镜像路径；`build-enuma-production-final-link.py:220-232` 从旧 filelist 和链接 map 解析输入。这些脚本在各自运行时确实读取历史输入，但不在当前 definition 的 `enuma_ufs_boot.toml` 执行列表；profile 把整个 `scripts/` 声明为输入并不等于执行它们。`build-enuma-definition.py` 动态生成的私有工作树属于本次构建输出，不是历史输入；probe 样本原来的 `out/` 引用现已迁移。

在设备仓运行以下只读命令可重新列出每个脚本的源文件与行号；它不打开所列的历史文件或 claim。

```sh
python3 -B - <<'PY'
import ast, re
from pathlib import Path
pattern = re.compile(r"""/root/enuma-step10/[^\s"'<>]*|(?<![A-Za-z0-9_./])out/[^\s"'<>]*""")
for file in sorted(Path("scripts").glob("build-enuma-*.py")):
    for node in ast.walk(ast.parse(file.read_text(), filename=str(file))):
        if isinstance(node, ast.Constant) and isinstance(node.value, str):
            for path in pattern.findall(node.value):
                print(f"{file}:{node.lineno}\t{path}")
PY
```

```text
/root/enuma-step10/UniXNU-enuma
/root/enuma-step10/UniXNU-enuma/.cache/sheng-ufs-reuse-diagnostic-fix1-20261111
/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311
/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree
/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree
/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/xnu-work
/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json
/root/enuma-step10/UniXNU/out/ipsw/21H461/kernelcache.decompressed
/root/enuma-step10/inputs/enuma.dtb
out/
out/.
out/data-seed-transfer-20261113/received-43379610501
out/enuma-gop-production-20261114-r5/display
out/enuma/ipados-17.7.11-21H461/enuma/device-tree/hardware.dtb
out/enuma/ipados-17.7.11-21H461/enuma/tree
out/owner-verified-block-20261203/os-probe-samples.bin
out/production-final-link-guard-20261113-r4
out/production-os-trust-20261113/original-static-system.bundle
out/production-recipe-r3/inputs.json
out/provider-rebuild-20261113
out/r23-upstream/ShengHidInput
out/ufs-sm8250-bp-20261123-r46
out/ufs-sm8250-bp-20261123-r46-initial/source/iokit/Kernel/IOUserClient.cpp
out/ufs-sm8250-bp2-20261123-r49
out/ufs-sm8250-dk0-20261123-r55
out/ufs-sm8250-fbfill-20261123-r52
out/ufs-sm8250-fbfill2-20261123-r53
out/ufs-sm8250-fbfill3-20261123-r54
out/ufs-sm8250-fp-20261124-r65
out/ufs-sm8250-fxdiag-20261123-r47
out/ufs-sm8250-fxdiag-20261123-r47/boot.json
out/ufs-sm8250-fxdiagbp-20261123-r48
out/ufs-sm8250-launchd-aksid-20261123-r39
out/ufs-sm8250-launchd-attempt-20261123-r32/link.filelist
out/ufs-sm8250-launchd-data-20261119-r1/self-check
out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml
out/ufs-sm8250-launchd-display-20261119-r6/self-check/extracted/kernel.macho.adt
out/ufs-sm8250-launchd-display-20261121-r10
out/ufs-sm8250-launchd-display-20261121-r10/self-check/build-final
out/ufs-sm8250-launchd-display-20261121-r10/self-check/build-final/display/libEnumaGopLegacy.a
out/ufs-sm8250-launchd-display-20261121-r10/self-check/build-final/objects
out/ufs-sm8250-launchd-hid-20261122-r23/objects/libShengHidInputStandin.a
out/ufs-sm8250-launchd-ipc-20261123-r34
out/ufs-sm8250-launchd-ipc-20261123-r34/candidate-manifest.json
out/ufs-sm8250-launchd-ipc-20261123-r34/source/osfmk/ipc/mach_msg.c
out/ufs-sm8250-launchd-keystore-20261121-r11
out/ufs-sm8250-launchd-keystore-20261121-r11/self-check/build-final
out/ufs-sm8250-launchd-keystore-20261122-r13
out/ufs-sm8250-launchd-keystore-20261122-r13-audit-first
out/ufs-sm8250-launchd-keystore-20261122-r21
out/ufs-sm8250-launchd-keystore-20261122-r21/self-check-package/packaging
out/ufs-sm8250-launchd-keystore-20261122-r21/self-check-package/packaging/local-build.toml
out/ufs-sm8250-launchd-keystore-20261122-r21/self-check/build-final
out/ufs-sm8250-launchd-keystore-20261122-r22
out/ufs-sm8250-launchd-scale-20261123-r35
out/ufs-sm8250-lite4-20261123-r50
out/ufs-sm8250-matchcnt-20261123-r42
out/ufs-sm8250-matchcnt2-20261123-r43
out/ufs-sm8250-matchcnt2fx-20261123-r44
out/ufs-sm8250-ps-20261123-r45
out/ufs-sm8250-rx-20261123-r51
out/ufs-sm8250-rxpid-20261123-r58
out/ufs-sm8250-smp2-20261124-r61
out/ufs-sm8250-smp3-20261124-r63
out/ufs-sm8250-smpobs-20261124-r62
out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/ram-merged
out/ufs-sm8250-startroot-wip-20261118/self-check
out/ufs-sm8250-startroot-wip-20261118/self-check/resume-20261118-r11
out/ufs-sm8250-storegeom-20261123-r40
out/ufs-sm8250-th7-20261123-r60
out/ufs-sm8250-thsnap-20261123-r56
out/ufs-sm8250-txpeer-20261123-r57
out/ufs-sm8250-ustack-20261124-r64
out/verify-data-seed-receipt-20261113/result.json
out/verify-fresh-20261113/
out/verify-fresh-20261113/systemos/result.json
```

## 完整启动包输入与参数核查（2026-12-04）

状态 `self-checked`：`enuma-full` 新增 `payload` 与 `bootimg` 接线；最初核查时未构建、未接设备，也未读取当时运行中的 buildkit 单元中间目录。后续暖缓存和完整打包见下文。

| 输入 | 本轮核对的原件 | 字节 | SHA-256 |
|---|---|---:|---|
| production OS trust bundle | `UniXNU-enuma/out/production-os-trust-20261113/original-static-system.bundle` | 61,356 | `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` |
| 临时 Data seed | `UniXNU-enuma/out/data-seed-macos-20261119/data.dbr` | 1,142,976 | `c89592f808326f7c7c831e23238050efd2f92cdb73d24c78e62190053d8e0470` |
| enumaPkg FD | `uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd` | 3,145,728 | `e524988b8a05f15847ffc991170de8a5e0ead607400421e0835084497a71bf1e` |
| 板级 DTB | `UniXNU-enuma/.cache/firmware/dtb/sm8250-xiaomi-enuma.dtb` | 977,523 | `42d36a005024e1a7c55cb5da077a13bb17e9fb9a79dc9dfac8a61cf1e182f698` |

四项原件的字节数和 SHA-256 均已重新读取。按用户 2026-12-04 裁定，Apple 组件和镜像可以物理存放在仓外本地 `external/`，但不得进 Git 或上传；将 trust 与 seed 分别复制为 `external/enuma-full-ext/original-static-system.bundle` 和 `external/enuma-full-ext/data.dbr`，原件不动，两个副本的长度和摘要与上表一致。`external/` 不在设备仓内；以设备仓 `.git` 加 `--work-tree=external --no-index` 模拟检查，两个路径均匹配 `external/.gitignore:1`，不将模拟检查说成该目录本身是 Git 工作树。

FD 与 DTB 均已按上表直接声明及固定 SHA-256。FD 是 `uefi-enuma` 仓的 `enumaPkg` DEBUG/CLANGPDB 固件构建产物；旧记录的构建入口为 `./unixnu build firmware`，观测候选所用固件源码为 `4db39e8fac0e6d76a1f0e9968e51f06f9b81e271`，本 profile 没有固件生成节点。它仍位于固件的 `Build/` 输出目录，固件重建可能改变文件和哈希，须核实后更新声明。本轮未测重编成本。DTB 来源是 vendor_boot 的 blob0 与 `dtbo_a` 第 07 项叠加，不是单独从 `dtbo_a` 取出的完整树。两项都未由本轮重新生成。

与 r4 相比：

- 不传 `rd=md0-ramblock` 是有意的。固定 XNU 的 `bsd_rooted_ramdisk()` 根据 `rd` 是否以 `md0` 开头决定；非 ramdisk 的 iPadOS 路径才执行 `FSIOC_KERNEL_ROOTAUTH` 及 owner-root 分支。这是代码条件，不是设备运行证据。
- `XNU_OWNER_ROOT_TRUST=1` 为当前 `OWNER_CACHE_MOUNT=1` 满足官方构建门禁；`XNU_VERIFIED_ROOT_PROBE=1`、`offline-owner-root-check=1` 是当前启用的 crypto probe 接线，probe 由开关和参数共同触发，不能说 boot-arg 本身完成根认证。
- `XNU_NATIVE_VIRTIO_BLOCK=1` 是有意的当前双存储构建选择；官方 owner-trust 门禁接受 Virtio **或** source-storage，不应表述为 owner-root 必须使用 Virtio。分派及并发语义仍须专项审查。
- `vmm-present=1` 在 r4 的候选 board 副本中存在，上一轮独立配置的 `[adt.defaults.u32]` 只写了 `sleep-disabled`，是与 r4 的漏配；确切遗漏时间未记录。后续补齐和保留 PMGR 预检见下文。
- 窗口由 r4 的 `0x20000000` 调至 `0xaa000000` 是 r22 的有意扩窗，不因 r4 对照而改回；当前新候选的分配及 UFS 行为未验证。
- 当前 board 未包含 r4 的 OS override 移除项，合并后 OS profile 的 root compatible `J120AP` 仍在；这是另一处静态差异，本轮未改配置或判定运行效果。

设备侧 `profiles/enuma-full/package.py` 在独立节点目录建立 board overlay，调用固定 `UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241`（BSD-2-Clause-Patent）的 `payload.build`（内部调用 `devicetree.generate`、`payload.write_volume`）和 `bootimg.build`；未改或复制共享实现。前者声明 definition 两个输出、board/OS/SoC/DTS、trust、seed、私有平台身份配置及实际工具；后者声明 payload、FD、DTB、BootShim、enuma 固件配置、mkbootimg 和实际工具。私有身份配置参与缓存键，运行时清除继承的身份环境变量。按本轮既定裁定使用默认缓存：首次生成的 ADT 256 B 随机种子随 payload 缓存固定；这不表示两次禁缓存重建必然逐字节相同。

低优先级执行 `bk check inputs --profile=profiles/enuma-full/profile.json --deny-history`：100 个唯一声明、0 内容失败、0 声明历史依赖；实际解析节点顺序为 definition → payload → bootimg，6 项无构建的接线测试及 21 项 r64 测试通过（`self-checked`）。接线测试检查必要节点为子集、依赖链、profile 语法及每个声明输入的实际解析路径；新增节点不因节点数量而失败。先前 definition 测试 16 项中 1 项因旧断言失败，构建结束后的修复和复测见下文。`payload.check_args`、`bootimg.settings`、`devicetree.read_fdt` 的只读单步检查正常；声明路径检查不证明间接输入闭包。

### 暖缓存、完整打包与解包（2026-12-04）

按用户允许的顺序，先在 `out/bk-definition-cached-20261204-r1/` 以同一 `bk build --profile=... --to=definition --cache=on --json` 暖构建，再以 `--to=bootimg --cache=on --json` 打包，最后修测试。暖构建 63.049 秒，`executed=[]`、`reused=["definition"]`；未单独监控编译进程。打包 100.547 秒，`executed=["payload","bootimg"]`、`reused=["definition"]`。buildkit 按授权清理被替换的自身 `.suite`；未接设备。记录目录的 `out/current/` 下产物为：

| 文件 | 字节数 | SHA-256 |
| --- | ---: | --- |
| `definition-0.bin`（native） | 91921016 | `86f33aee3ddf672c2f06f09713bdd48f9381563650f731ab09212d180832ab8b` |
| `definition-1.bin`（prelink） | 124764160 | `23b209a19cab5505843083343b6eeeae45908397421e1cb2cd5c14bc579b6563` |
| `payload-0.bin` | 167772160 | `9297008e865330c9a6357cf95c4921c91bd41ec6c511a3ee471e183389bc8408` |
| `bootimg-0.bin` | 169951232 | `0a3b0226f621d03e3672d12e7ca04fb08cce0b3c45d5efd336865b23f63b6e49` |

相对 `[package] boot_partition_bytes = 201326592`，完整 boot 剩余 31375360 B。直接从 boot 镜像回读的 Android header 为 v1、page 4096；其 Android cmdline 为空。shim/FD gzip 加 vendor DTB 位于偏移 4096、大小 2171783 B，内附 vendor DTB 偏移 1198356、大小 977523 B；FAT payload 偏移 2179072、大小 167772160 B，完整摘要与 `payload-0.bin` 一致。以下偏移均从 boot 镜像起算；各 FAT 成员均为单一连续簇链，并以 `mtype` 回读及对应原始范围摘要相互核对。

| FAT 成员 | boot 偏移 | 字节数 | SHA-256 |
| --- | ---: | ---: | --- |
| `kernel.macho` | 2856960 | 124764160 | `23b209a19cab5505843083343b6eeeae45908397421e1cb2cd5c14bc579b6563` |
| `kernel.macho.adt` | 127621120 | 14052 | `25ee67ac59b79b23c096f85377e2ee63a63423972fbee229fd2bff16336fab13` |
| `kernel.macho.trustcache` | 127635456 | 61356 | `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` |
| `scratch-data.img`（initrd/seed） | 127696896 | 1142976 | `c89592f808326f7c7c831e23238050efd2f92cdb73d24c78e62190053d8e0470` |

FAT 内 `unixnu.toml` 的 XNU args 原文为 `-v serial=3 pmgr=2 native-ufs-root=1 sheng-pmgr=2 offline-owner-root-check=1`；这六项逐项均来自 `configs/enuma_ufs_boot.toml` 的 `[payload].kernel_args`，由官方 `scripts/unixnu/payload.py` 的模板拼入，`package.py` 未传额外 `--kernel-arg`。该 entry 的 `initrd` 指向上述 seed。ADT 的 `/chosen/root-matching` 解析为 IOMedia UUID `04769D26-2CA0-4825-B443-E2E5F88300F2`，`/defaults` 不含 `vmm-present`。FAT 文件树只有该配置和表中四个成员，没有 restore 根文件，XNU args 也无 `rd=`；不把 seed 说成 restore 根或持久 Data。内嵌内核与本次 definition prelink 完整 SHA-256 相同，seed 与 trustcache 分别匹配已固定原件。上述均为 `self-checked`，不是设备或功能等价验证。

测试修复保留 definition 的两个输出断言，检查必须节点为子集、依赖链、profile 语法及声明输入可解析且无历史路径。最终复测 definition 16/16、r64 21/21、packaging 6/6，`bk check inputs --deny-history` 100 项、0 失败、0 历史，均为 `self-checked`。修复测试会改变 definition 声明的 `scripts/` 摘要，实际 key 从 `edc5434771e266d03e0cf8719f5913076220871cf4835536326028e312d53270` 变为 `98000a6952fbb7b0fb88264c3e26c7d3cab38dd2870e1ea505fca5569749ae05`，后者不在当前缓存；因此以上完整打包先于该测试修改，不能声称最终提交输入再次命中缓存或已重建。未修改配置、官方源码或内核补丁；`vmm-present` 与保留 PMGR 预检待后续处理，独立 verifier 尚未复跑。

### 输入范围与 r4 差异复核

设备 `scripts/` 原作为整目录参与 definition 键；现按上次成功构建日志和当前脚本静态调用链声明 13 个设备脚本/数据文件及 definition 入口，并在私有 overlay 中仅链接这 13 个文件，防止未声明的新增脚本覆盖共享脚本。`configs/` 改为选中的 board 和 defconfig 文件，设备测试文件不再参与键。官方 `tree._copy_scripts` 对该 overlay 的复制和模拟缓存中“改测试命中、改脚本失效”已自检；该清单尚未经完整新构建的动态文件访问验证。

definition 的官方 `scripts/` 已改为逐文件声明，覆盖上次成功构建日志中的 16 个不同脚本、baseline 中的可执行调用和已查到的嵌套输入；官方 `scripts/unixnu/` 原整目录现改为 21 个实际导入模块。payload/bootimg 未声明整个设备 `configs/`，其官方 `scripts/unixnu/` 也按同一模块集合逐文件声明；三个节点的官方 `profiles/` 改为选中的 arm64 与 iPadOS 17 profile。适配器拒绝不在该清单内的 OS/架构选择；baseline 有一个本地不存在的 `build-boot-progress.py` 分支，当前 defconfig 显式禁用该分支，适配器在启动前验证这一条件。上次真实构建日志中的脚本来源和声明覆盖、官方模块实际导入集合、脚本复制以及拒绝分支均已自检；这不是完整新构建的动态访问闭包。`bk check inputs --deny-history` 为 151 项、0 失败、0 历史（`self-checked`），它只检查声明路径。

按 r4 保存的 board 和当前 board 分别与同一 arch/SoC/OS profile 合并，再比较 r4/上次新包的实际 ADT，已知差异如下；不输出本地平台种子值。

| 项 | 分类及处理 |
| --- | --- |
| `/defaults:vmm-present` | r4 为 1、上次新包缺失；漏配，现已在 `[adt.defaults.u32]` 补 1。 |
| PMGR 预检 | 不能随 vmm 提前返回而丢失；profile 包装器按官方参数覆盖规则合并 args，再显式调用官方 `payload.check_native_root`，检查 `native-ufs-root=1` 时恰有一个 `sheng-pmgr=2` 且 prelink 定义 `_sheng_pmgr_run`。 |
| `/defaults:sleep-disabled` 和 owned memory | r4 缺前者、窗口 `0x20000000`；当前为 1 和 `0xaa000000`，分别沿用 r22 的有意变更，运行效果未据此归因。 |
| `/device-tree:compatible` | r4 的 OS override 移除了 `J120AP`；按用户指定的主分支配置，保留当前从 OS profile 继承的 `J120AP`。 |
| `/chosen:unique-chip-id` | r4 和上次新包不同，且分别与各自本地配置一致；主分支仅要求提供种子，不保存其值，本轮沿用当前共享本地构建配置，不推断主分支历史值。它参与 `IOPlatformUUID`。 |
| `/chosen:random-seed` | 不同为每次新生成 payload 的随机数据；按既定缓存策略保留，不作为平台身份值。 |
| boot args | 去掉 `rd=md0-ramblock`，新增 `offline-owner-root-check=1`；前者选非 RAM 根授权分支，后者接通当前 crypto probe，均为有意变更。 |
| 组件、归档和内核选择 | 当前增加 Virtio/VerifiedRoot、多后端分派、r64 与 probe，使用独立 defconfig 和 store provider；r4 使用 WIP r11 及部分手工重编，变更有意但运行时等价未证。r4 `bsd_init.o` 的 ROOT_TRUST/probe 为 0/0，当前为 1/1。 |
| `XNU_NATIVE_AIR_INIT`、`XNU_OWNER_CRYPTEX_FILES` | r4 的 `.config` 缺键，但实际重编命令均为 0；当前显式设 n，已核对的实际宏无差异。 |
| SystemOS UUID、分区预算及 board 描述 | 当前显式填入签名 SystemOS UUID、201326592 B 分区预算及 offline 描述；分别为输入绑定、打包门禁和元数据，均有意保留。 |

修改前的 definition 输入哈希实测 54.256 秒：feeds 34.354 秒、corecrypto 10.443 秒、设备 `scripts/` 1.092 秒；两个缓存内核文件的摘要另耗 0.477/0.662 秒，缓存恢复与交付还要复制。收窄后同类输入哈希另测 57.738 秒，其中 feeds 38.255 秒、corecrypto 11.608 秒；两次测量受 I/O 波动影响，不说明变慢。暖命中预计仍约一分钟，实际新配置暖命中尚未测。

对上次真实 prelink 执行官方 `check_native_root` 通过；实际合并配置经官方 ADT 生成器在内存生成后，`/defaults:vmm-present` 和 `sleep-disabled` 均为 1。另在新的 `out/bk-input-preflight-20261204-r1/` 实例化包装器的真实 payload Context，确认 OS/架构选择、vmm 和该 prelink 的官方 PMGR 预检；没有运行 payload 节点。definition 21 项、r64 21 项、store-provider 5 项、packaging 8 项均为 `self-checked`；含负例的 PMGR 测试证明参数被覆盖或符号缺失时在 payload 构建前拒绝。完整构建、启动链接线 `deep_reviewer` 审查与独立 verifier 仍待完成。

2026-12-04 22:22:27 CST 在全新 `out/bk-final-enuma-20261204-r1/` 以 `systemd-run --service-type=exec` 直接启动 `/home/wh1stl3/.local/bin/python3 -B -m bk build --profile=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma-full/profile.json --to=bootimg --cache=on --json`，`PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit`，单元 `bk-final-enuma-20261204-r1.service`，初始 `active/running`、主 PID 668583；输出日志为该目录 `build.log`。启动后首次只读检查外层日志为 0 B、bootstrap 日志尚未出现，十分钟存活与日志增长尚待确认。构建期间不修改声明输入；上述不是构建完成或设备验证。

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
