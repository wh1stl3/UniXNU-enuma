# buildkit 全量内核节点阻塞（2026-12-03）

状态：`self-checked`。完整 `definition` 节点、内核归档和真实缓存命中尚未完成；未接设备，也未修改 UniXNU、SoC 或其 pin。

## 现有构建

`out/live-fullbuild-20261203/run-results.json` 记录 `defconfig` exit 0、0.250 s，`build kernel -j 8` exit 1、155.334 s。WSL 与 Windows 进程检查未发现该构建仍在运行，因此没有终止进程。失败于 bootstrap 头文件安装，未生成目标对象。

该记录的 `kernel-bootstrap.log:1-2` 首报 `bsd/net/pfvar.h` 解析失败。复用当次 `.UNIFDEF_FLAGS` 原参数只读测试：`/usr/bin/unifdef` 2.10 返回 2 并报告 `Premature EOF (#if line 63 depth 1)`；`/home/wh1stl3/.local/bin/unifdef` 2.12 返回 1，无错误输出，符合原 `MakeInc.rule:89-92` 的成功分支。2.12 的 SHA-256 为 `e1fb72e41d56a51890f44c8d3972d0499ce251ab36e01dade9c3d8b45869da35`。没有替换系统工具，也没有据此声称完整构建成功。

## 未闭合输入

- `board.toml:44` 的 PMGR 构建器要求新树内 `build/sheng-platform-power/inputs.json`；`scripts/build-enuma-platform-power.py:192-200` 要求该文件提供全部显式输入。新构建树不包含该文件，原配方也没有生成它的步骤。既有历史文件引用旧候选、旧编译记录与旧构建树，不能直接视为本轮输入闭包。
- `board.toml:45` 调用的 `scripts/rebuild-sheng-ufs-r64.py:43-51,116-132` 使用冻结的编译命令和外部依赖。其 `candidates/shengufs-r64-source-20261129/input-pins.json` 中有 419 项外部依赖，其中 401 项位于 `/root/enuma-step10/UniXNU/out/`；编译工作目录也在该历史树。不能只把板级文件和工具链加入键，就将本配方安全缓存。
- `unixnu build kernel` 不只编译对象：`UniXNU/scripts/unixnu/cli.py:171-173` 随后执行 prelink，还需其实际 donor 输入。只记录 `native.macho` 和对象清单不能代替对象归档，否则后续无法从缓存恢复对象。

因此本轮未创建可错误命中的真实 `definition` 节点，未尝试第二次全量构建、缓存命中或真实输入变更测试。缓存策略是完整保存 `objects.tar` 和 `native.macho`，因为仅缓存原生内核及对象清单无法恢复对象。归档大小尚未知；如果实测超出空间预算，需要实现仍可恢复全部对象的存储方案，不能以清单摘要代替对象。

## 独立完成的机制

本地 buildkit 工作树新增可变 `source` / `patched-source` 文件或目录声明：每次按实际内容计算动作键并把实际摘要写入交付清单，固定摘要输入仍校验。`python3 -B -m unittest discover -s tests -t . -p 'test*.py'` 在 WSL root 下对当前含并行改动的工作树运行 21 项、exit 0；fixture 覆盖冷构建、热复用、单个源码和目录变化仅重算受影响节点，以及固定输入变化拒绝。现有 `enuma-core` 的声明检查也返回 126 个唯一输入、0 内容错误、0 按声明路径识别的历史依赖；不证明其完整闭包。真实内核输入闭包尚未证明，未更新设备仓现有 buildkit pin；独立 verifier 尚未复跑。

建议独立 verifier 在 buildkit 仓复跑上述单测，再在真实节点接入后核验输入闭包、执行冷/热构建和单输入变更，并校验对象归档与原生内核摘要。

## 双产物 definition 尝试（2026-12-03）

状态：`self-checked`，首次真实构建失败，缓存命中与输入变更测试未执行，独立 verifier 尚未复跑。`profiles/enuma-full/profile.json` 声明单个 `definition` 节点，调用 `scripts/build-enuma-definition.py`：创建独立设备 overlay、复制既有 feed 检出、从 `profiles/enuma-full/pmgr-inputs.json` 生成本次私有构建树的 PMGR `inputs.json`，再运行 `./unixnu defconfig` 和 `./unixnu build kernel -j 8 --local-module soc:sm8250=... --kernelcache ...`。默认 `board.toml` 和所有 pin 未更改；构建前检查本地基座和 SoC revision，并拒绝可能触发基座子模块更新的状态。

节点只声明 `mach.development.bcm2837.unstripped.noctf` 和 `kernel/kernel.macho` 两个输出。对象和构建树留在本次 `.bk-work`，不进入动作缓存；下游只需两个镜像时，这是有意的空间换时间选择，命中后不能从缓存直接重链，清理工作目录或在其他机器上重链必须重编对象。相较上文要求归档对象的旧判断，本次是显式选择双产物实验，不证明对象级增量、完整候选或 R4 验收。

使用本机 buildkit `5b74f100ffde5a274515b5b9f06c586b6a9b9212` 工作树（该版本支持未固定内容的源码输入；设备记录原有 buildkit pin 未改），在新目录 `out/bk-definition-20261203/` 运行一次 `python3 -B -m bk build --profile=profiles/enuma-full/profile.json --to=definition --json`；绝对 profile 路径和构建结果见日志所在工作目录。总耗时 **333.584 秒**、exit **1**。`defconfig.log:2` 记录配置成功；`build-kernel.log:118-142` 首个实际错误来自固定基座 `scripts/prepare-xnu-source.py:52`，获取 DriverKit 清单的 HTTPS 连接在 TLS 握手时被重置。适配器使用固定环境且未传代理；本轮没有重试或改用其他网络通道。未进入内核对象编译、链接或 prelink，没有生成两件节点产物，缓存目录无条目；因而没有第二次 `executed`/`reused` 或输入变更结果。

该源码准备步骤的网络返回内容没有进入动作键，现已在适配器入口加入阻断，避免以后网络恢复时产生不安全的缓存条目；先将相关清单和所有实际读取的头文件固定并纳入键，再移除阻断和重新进行首次构建。现有 `enuma-core` 使用本地 Git blob 校验材料可供后续调查，但本轮没有接入或据此声称闭包完成。

第一次运行前的声明检查为 50 个唯一输入、0 个内容错误、7 个按路径或类型识别的历史依赖；还包括 `.cache` 下的历史 ABI 文件，声明检查不追踪间接读取。当前配方仍依赖历史 r64 编译记录及其头，且未证明所有工具或网络输入已声明，因此不是可交付的安全缓存，也不满足 R1。此前成功的增量构建输出仍分别为 native `28779cf9a4e4d7af9a9c50e7e647021d3fcd655194955cfdaaebadddf2bbf3ca`、prelink `83671180b98e8567bf263fe0a9b99c225f2d7dc16cc69ef8ef5e2cf3efd63726`；本轮只读重新核对了这两项，它们不是本次节点输出。原配置 SHA-256 分别为 `board.toml` `15e18f8023c60d4f99b62370b9bde6e88e61e4cda3477ae2637e0cdb9b57c1f5`、observation `1e43efcad10d3b51c0056fb65f80c15876a53dd4487c7c8ceb9dfbe629940b65`，核对未变。

最终版显式增加 observation 文件及 device series 两项声明，输入检查为 52 个唯一输入、0 个内容错误、7 个按路径或类型识别的历史依赖。新增适配器单测 4 项、buildkit 单测 21 项和设备记录检查 62 areas 均为 `self-checked`；最终代码含入口阻断，未再次启动 `bk build`。首次构建之前实时检查上游 UniXNU HEAD `137740473de6ce9026484f69eb3c5d1703cf77ee`、SoC HEAD `a67a9bf33e44b29c275d13225633ec3475c38461`；失败后只核对本地 pin，未再请求网络。

下一步先闭合输入并处理入口阻断，再在新目录按本任务要求完整执行冷构建、热命中和单输入变化；之后由独立 verifier 对最终版本复跑。未接设备，不提升阶段。

## 本地头文件绑定和 LLVM 阻塞（2026-12-03）

状态：`self-checked`。DriverKit/TrustCache 输入已绑定并在本次构建中越过原下载失败点；本次完整构建仍失败，最终代码重新封闭节点入口，未产出内核或预链接镜像，也未测试缓存命中。未接设备、未修改基座或任何 pin，独立 verifier 尚未复跑。

固定基座 `scripts/prepare-xnu-source.py:12-16,47-73` 在构建树下使用 `.cache/sources/`，默认 DriverKit tag 为 `xnu-10063.121.3`、TrustCache tag 为 `xnu-8796.101.5`；`UNIXNU_DRIVERKIT_TAG` 和 `UNIXNU_TRUSTCACHE_TAG` 只能改变 tag，`GITHUB_TOKEN`/`GH_TOKEN` 用于认证，没有本地清单路径参数。缺清单时分别访问：

- `https://api.github.com/repos/apple-oss-distributions/xnu/contents/iokit/DriverKit?ref=xnu-10063.121.3`
- `https://api.github.com/repos/apple-oss-distributions/xnu/contents/iokit/DriverKit/crypto?ref=xnu-10063.121.3`
- `https://api.github.com/repos/apple-oss-distributions/xnu/contents/EXTERNAL_HEADERS/TrustCache?ref=xnu-8796.101.5`

头文件使用清单内 `download_url`，获取后按清单 `sha` 校验 Git blob SHA-1。脚本对已存在目标直接跳过下载和校验。本地三份清单是先前保存的输入，其头文件 `download_url` 已含旧工作树的 `file://` 地址，并非未经改写的 GitHub API 原文；本次按既有 SHA-256 原样复制，不再修改清单。输入溯源为 `apple-oss-distributions/xnu` 的上述两个 tag（APSL 2.0；各文件许可见原文件）。

`profiles/enuma-full/profile.json` 对三份清单与其全部 26 个头文件 blob 逐一声明 SHA-256，沿用已验证的 `inputs/enuma-core-ext` 外部输入。适配器先将清单复制到节点私有树的 `.cache/sources/`。由于官方 `patches.prepare` 每次新建并打补丁的 XNU 源码树后立即运行准备脚本，预先放入树内的头会被删，故节点私有 `bin/python3` 仅在两种官方脚本调用形式执行前恢复对应头；每个 blob 按清单 SHA-1 校验，缺失或不符即停止，原有文件保持官方跳过行为。包装器随后执行未改动的官方脚本，不改全局缓存或基座。测试将官方脚本的 `urlopen` 设为报错，确认预置后不调用它；缺失和损坏 blob 测试也拒绝继续。输入检查报告 81 项、0 不匹配、7 项历史依赖，不证明完整闭包。

在 `out/bk-definition-offline-20261203-r1/`，使用本地 buildkit `df4682173d687f517e044175ec01008fb12c7408`，一次运行 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit /home/wh1stl3/.local/bin/python3 -B -m bk build --profile=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma-full/profile.json --to=definition --json`，总耗时 **356.162 秒**、exit **1**。`defconfig.log:2` 成功；`build-kernel.log:90-93` 中头文件准备完成并进入 bootstrap，`kernel-bootstrap.log:66` 显示后续脚本再次完成头文件准备。

首个实际错误是 `fatal: transport 'https' not allowed`：`build-xnu-4k-baseline.sh:150` → `scripts/linux/prepare-xnu.py:138` → `build_cc_kext:115` → `fetch:103`，尝试 `git fetch --depth 1 --filter=blob:none https://github.com/llvm/llvm-project 58c46bae21181fb4240cf964461bea738d96d50e`。`GIT_ALLOW_PROTOCOL=file` 在本机拒绝 HTTPS，不表述为服务器已收到请求；调用栈保留在 `build-kernel.log:112-124` 和 `kernel-bootstrap.log:5390-5401`。本次没有改协议限制、绕过校验或重试。

两个节点输出均不存在，故没有本次 SHA-256，也未运行命中测试；原有 `28779cf9…` / `83671180…` 只是先前增量构建产物，不是本次输出。由于 LLVM 输入仍未绑定，本次尝试后重新在适配器入口阻断节点，防止形成未声明输入的缓存；**最终加回阻断的代码没有重跑完整构建**。下一步须先闭合实际需要的 LLVM 输入及其后续依赖，再单独进行冷构建、输出对照和热命中；七项历史输入、全部工具及其余间接读取仍未证明闭合。构建前后实时 HEAD 分别保持 UniXNU `137740473de6ce9026484f69eb3c5d1703cf77ee`、SoC `a67a9bf33e44b29c275d13225633ec3475c38461`；活动 pin 不变。

最终代码的 `python3 -B -m unittest discover -s scripts/tests -p test_enuma_definition.py -v` 为 7 项、exit 0；`bk check inputs --profile=profiles/enuma-full/profile.json` exit 0；`python3 -B scripts/porting-record.py check --device <device> --base origin/main` 为 62 areas、exit 0，均为 `self-checked`。请独立 verifier 在相同 WSL 依赖与本地输入上复跑这些检查；完整构建须等解除阻断后另行复跑。

## 本地 LLVM 绑定和 Libc 阻塞（2026-12-03）

状态：`self-checked`。本轮只绑定 LLVM，不绑定后续 Libc；未接设备、未改官方基座或既有 pin，也未放宽 `GIT_ALLOW_PROTOCOL=file`。

本地副本为 `/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/linux/llvm-project`，Git HEAD 为 `58c46bae21181fb4240cf964461bea738d96d50e`；含忽略文件的 `git status --porcelain=v1 --ignored --untracked-files=all` 无输出。此浅层部分克隆含 `.git` 的 `du -sb` 为 30,004,158 B，不含 `.git` 为 402,186 B；两个指定稀疏路径的 35 个 Git 跟踪文件均存在，整棵检出没有符号链接。来源：`llvm/llvm-project@58c46bae21181fb4240cf964461bea738d96d50e`，Apache-2.0 WITH LLVM-exception。另有四份 enuma 历史构建树中的副本经 `rev-parse` 和 `git status` 核对为相同 HEAD、干净；本轮使用上述路径。

官方 `scripts/linux/prepare-xnu.py:94-103,114-117` 仅要求源码位于私有树 `.cache/linux/llvm-project`，以 `git rev-parse HEAD` 匹配 commit 后直接返回；没有指定本地路径的环境变量，也不检查文件内容或工作树脏状态。`profiles/enuma-full/profile.json` 新增上述目录的 buildkit 整树 SHA-256 `fe8bf0dbeba2a4d59d8bed7ce6fb36871adf4b95c87097f5cd2b0317e6530a3b`，包括源码和 `.git`；它是 buildkit `input_digest` 对目录项类型、模式和文件内容的摘要，不是 commit 字符串。该目录被输入检查计为历史依赖。适配器检查 HEAD 及包含忽略文件的状态后复制到节点私有树，使用 `GIT_NO_LAZY_FETCH=1` 防止检查触发惰性获取；不改源树。实际构建后核对私有副本 HEAD，35 个跟踪源码文件逐字节 SHA-256 均与源相同。

在新目录 `out/bk-definition-llvm-20261203-r1/` 运行 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit /home/wh1stl3/.local/bin/python3 -B -m bk build --profile=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma-full/profile.json --to=definition --cache=off --json`，总耗时 **358.462 秒**，exit **1**。`defconfig.log:2` 显示配置完成；首个实际错误为 `build-kernel.log:112` 的 `fatal: transport 'https' not allowed`，调用点是 `prepare-xnu.py:117` 对 `apple-oss-distributions/Libc@899a3b2d52d95d75e05fb286a5e64975ec3de757` 的获取，而非 LLVM；完整调用栈见该日志 `:112-124`。未尝试其他协议或网络通道。

该 Libc 本机候选位于所选 LLVM 的同级 `Libc`，HEAD 恰为上述 commit、`git status --porcelain=v1 --untracked-files=all` 无输出；含 `.git` 为 1,020,579 B，不含 `.git` 为 597,543 B。本轮未将它加入输入或复制到节点。构建后适配器入口重新阻断未绑定 Libc 的执行，避免日后产生遗漏输入的缓存；**最终加回阻断后的版本未重跑完整构建**。

两个节点输出均不存在，没有本轮产物 SHA-256，亦未运行命中测试；先前的 `28779cf9…` / `83671180…` 不是本轮产物。`--cache=off` 不读取或写入节点缓存。输入检查为 82 项、0 不匹配、8 项历史依赖，不证明全部间接输入闭合。构建后本地 UniXNU/SoC HEAD 仍为 `693f5d9c…` / `166235ec…`；按本轮网络限制未检查实时上游 HEAD。下一步先将 Libc 内容及其实际读取路径绑定，再由独立 verifier 对最终版本复跑适用检查与构建。

最终入口阻断版的自检为 9 项单测、82 项声明检查及 62 个 porting areas，exit 均为 0（`self-checked`）。独立 verifier 可在 WSL 使用 `python3 -B -m unittest discover -s scripts/tests -p test_enuma_definition.py -v`、`PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B -m bk check inputs --profile=profiles/enuma-full/profile.json`，以及在 UniXNU 基座运行 `python3 -B scripts/porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma --base origin/main` 复跑；真实构建及热缓存须待 Libc 绑定后复跑。

## prepare-xnu.py 全量源码绑定（2026-12-03）

状态：`self-checked`。完整读取固定基座 `scripts/linux/prepare-xnu.py` 的 140 行：`source` 模式没有网络获取，`libs` 模式在 `libcc_kext.a` 不存在时恰有下列两次 `fetch`；这不代表其他构建脚本的输入已闭合。DriverKit/TrustCache 由另一个准备脚本获取，不计入此表。

| 源 | 固定 commit | 构建树相对目标 | 稀疏路径 |
| --- | --- | --- | --- |
| `https://github.com/llvm/llvm-project` | `58c46bae21181fb4240cf964461bea738d96d50e` | `.cache/linux/llvm-project` | `compiler-rt/lib/profile`、`compiler-rt/include/profile` |
| `https://github.com/apple-oss-distributions/Libc.git` | `899a3b2d52d95d75e05fb286a5e64975ec3de757` | `.cache/linux/Libc` | `include` |

官方 `fetch` 对已有检出只比较 `git rev-parse HEAD`，不校验工作树内容；不匹配时会移除目标并执行浅层、无 blob 的稀疏获取。设备侧适配器额外拒绝包含未跟踪及忽略文件的脏检出，禁止惰性获取，并将包含 `.git` 的完整检出作为独立内容摘要输入，复制到本次私有构建树。buildkit 目录摘要覆盖相对路径、目录和文件模式、文件内容及符号链接目标，随 `.git` 内容一起固定；不是 Git tree 对象的 SHA-1。无网络、无 pin 修改。

| 本机源（前缀 `/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/linux/`） | HEAD / 状态 | `du -sb` 含 `.git` / 不含 `.git` | buildkit 整树 SHA-256 |
| --- | --- | --- | --- |
| `llvm-project` | `58c46bae21181fb4240cf964461bea738d96d50e` / 干净 | 30,004,158 / 402,186 B | `fe8bf0dbeba2a4d59d8bed7ce6fb36871adf4b95c87097f5cd2b0317e6530a3b` |
| `Libc` | `899a3b2d52d95d75e05fb286a5e64975ec3de757` / 干净 | 1,020,579 / 597,543 B | `33d587f2b33e718fba904273ae1d7a2b50814dcfd58dde3f85c2adf58c5ee7f9` |

LLVM 两个路径下 35 个跟踪文件与 Libc `include` 下 132 个跟踪文件均有本地副本，逐文件计算 Git blob SHA-1 与 index 一致；两个检出均无符号链接。LLVM 来源 `llvm/llvm-project@58c46bae21181fb4240cf964461bea738d96d50e`（Apache-2.0 WITH LLVM-exception）；Libc 来源 `apple-oss-distributions/Libc@899a3b2d52d95d75e05fb286a5e64975ec3de757`（各文件原许可声明，`include/stdio.h` 包含 APSL 2.0 与 Berkeley 许可）。两项均可本地取得，无需下载；`out/*/feeds` 与 `/home/wh1stl3/.cache` 的相关 `Libc/include/stdio.h` 搜索没有命中。适配器和 profile 均已绑定这两项；没有把 Apple 源码加入 Git。

此外搜索到各四个 LLVM 和 Libc 副本，均位于 `/root/enuma-step10/UniXNU/out/<名称>/out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/linux/<源码>`：`enuma-ufs-version-diagnostic-20261111`、`enuma-24r-ufs-observe-only-resume2`、`enuma-24r-ufs-observe-build-resume1`、`enuma-ufs-version-diagnostic-20261112-python311`。逐一核对 HEAD、含忽略文件的干净状态、大小和整树摘要均与上表各自主选一致；LLVM 状态检查警告禁用惰性获取时部分对象可能不可用。实际只绑定上表中的主选路径。

对两份真实检出直接调用官方 `fetch` 并跟踪其子进程，每项均仅执行一次 `rev-parse HEAD` 后返回，没有执行获取或 checkout。适配器测试 8 项、profile 声明检查 83 项、0 项不匹配、9 项按声明路径或类型识别的历史依赖，均为 `self-checked`。`--cache=off` 禁止读取和写入缓存；因此一次无缓存成功不能自动预热下一次缓存。

唯一一次无缓存构建在 `out/bk-definition-all-sources-20261203-r1/` 执行，命令为 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit /home/wh1stl3/.local/bin/python3 -B -m bk build --profile=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma-full/profile.json --to=definition --cache=off --json`。外层工具等待 **3600 秒**后报告超时、exit **143**（SIGTERM）；这不是 `bk` 的退出码：随后检查发现同一次 WSL `bk` 进程 PID 421581 与其构建子进程仍在运行，没有另起构建或终止它们。由于外层结束前 `bk` 尚未返回，`run.log` 尚未创建，最终耗时与退出码未知。

本次私有目录为 `.bk-work/build-804zpqjg/definition-ni3_d3h7/`。其中 `defconfig.log:2` 已生成配置；`build-kernel.log:90-93` 已完成本地头文件准备并进入 bootstrap；`kernel-bootstrap.log:5508` 记录生成 `libcc_kext.a`（SHA-256 `d2b6efb83657cd32619b86355dcdfcac79f894847b0e9f9b113e3be93acd18a1`），之后已进入内核对象编译。构建树内两份源码的 HEAD 与上表一致，整树摘要亦与输入 pin 一致，因此前两次所见的 LLVM/Libc 获取阻塞已越过。当前首个阻断是**外层等待超时，不是遗漏的 `prepare-xnu.py` 获取项**；本次观察未发现导致停止的编译错误。

截至该观察，两份最终节点输出尚不存在，不能报告其本次哈希，也没有运行缓存命中测试。流程仍依赖九项按声明路径或类型识别的历史输入及其他未闭合的间接输入，不能据此宣称缓存安全、镜像等价或设备通过。构建后本地 UniXNU、SoC 与 buildkit HEAD 分别仍为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`、`166235ec2480ff0992627b7aafa15c65ce6b4efa`、`df4682173d687f517e044175ec01008fb12c7408`；按本轮禁止联网的要求未检查远端 HEAD。
