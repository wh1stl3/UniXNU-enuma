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
