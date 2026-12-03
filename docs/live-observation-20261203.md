# enuma observation 隔离链接尝试（2026-12-03）

状态：`self-checked`，最终链接失败；未重试，独立 verifier 尚未复跑。没有设备操作、pin 变更或 r64 `NativeUfs.cpp` 语义变更。

## 配置与输入

`configs/enuma_observation.toml` 是 `board.toml` 副本，唯一差异是 `component:ShengUfs` 之后的归档条目：

```toml
store_provider = "stub"
# [kernel].archives 中相邻的两项：
"component:ShengUfs",
"/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/scripts/build-enuma-r64-observation.py --mode observation --install-to build/sheng-ufs/libShengUfs.a",
```

配置副本 SHA-256 `1e43efcad10d3b51c0056fb65f80c15876a53dd4487c7c8ceb9dfbe629940b65`；默认 `board.toml` 在本次前后均为 `15e18f8023c60d4f99b62370b9bde6e88e61e4cda3477ae2637e0cdb9b57c1f5`。固定基座只支持指定设备目录，不支持直接指定 board 文件，因此在输出目录建立隔离设备目录，以配置副本为其 `board.toml`，其余设备输入通过符号链接读取原仓。

本次复制 `out/live-fullbuild-20261203-r2/` 的 feeds 和构建树到新目录 `out/live-observation-20261203/`；复制后重定位 253 个指向 r2 的符号链接与 2064 个构建路径文本，并更新 XNU 输入戳。复制及重定位耗时 981.383 秒。这是复用旧对象的构建，不是干净构建或历史无关输入闭包；实际归档步骤均重新运行，内核也重新编译了对象。默认 board 和 r2 中两个归档、PMGR 输入、IOPlatformExpert 编译记录五个哨兵的前后哈希一致，不能据此声称整个 r2 已逐文件比较。准备脚本和执行记录保存在忽略目录 `out/run-live-observation-20261203.py` 与 `out/live-observation-20261203/run-results.json`。

开始及结束时 UniXNU HEAD 均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`、上游 HEAD 均为 `137740473de6ce9026484f69eb3c5d1703cf77ee`；SoC HEAD 均为 `166235ec2480ff0992627b7aafa15c65ce6b4efa`、上游 HEAD 均为 `a67a9bf33e44b29c275d13225633ec3475c38461`。设备仓起始 HEAD `e62286a2169394dc70d97f27fd8518e4fbc6573d`。

## 实际执行

WSL root，在 `/mnt/d/Code/PortingiOS/UniXNU` 中执行；`D`、`O` 和 `S` 分别指设备仓、指定新输出目录和 SoC 仓。运行环境排除 `UNIFDEF`，在 `PATH` 前加 `/home/wh1stl3/.local/bin`，设置 `PYTHONDONTWRITEBYTECODE=1`、`GIT_TERMINAL_PROMPT=0`、`GIT_ALLOW_PROTOCOL=file`。为请求 link map，本次**错误地**在 kernel 命令中设置了 `LDFLAGS_KERNEL_ONLY`：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
S=/mnt/d/Code/PortingiOS/enuma/UniXNU-sm8250-common
O="$D/out/live-observation-20261203"
./unixnu defconfig enuma_defconfig -D "$O/device" --out "$O" --local-module "soc:sm8250=$S"
./unixnu status --json -D "$O/device" --out "$O" --local-module "soc:sm8250=$S"
LDFLAGS_KERNEL_ONLY="-Wl,-map,$O/native.link.map" \
  ./unixnu build kernel -D "$O/device" --out "$O" -j 8 \
  --local-module "soc:sm8250=$S" \
  --kernelcache /root/enuma-step10/UniXNU/out/ipsw/21H461/kernelcache.decompressed
```

| 命令 | 耗时 | 退出码 |
| --- | ---: | ---: |
| `defconfig` | 0.254 s | 0 |
| `status --json` | 2.839 s | 0 |
| `build kernel` | 9170.540 s | 1 |

`status.log` 显示实际选中 `stub` 和上述 observation 条目。`logs/archive-15-build-enuma-r64-observation.log` 记录构建并安装 SHA-256 `a0ec29ba15078517c78a699774181bf65f7727c153fd0654b1454b6c989e6b83` 的归档；`archive-17-replace-sheng-ufs-r64.log` 记录仅对 RamBlock 与 ShengUfs 两归档的重复强定义和六 store 所属检查成功，并跳过 r64 替换；`archive-18-build-enuma-verified-root-archive.log` 显示 stub 分支跳过 VerifiedRoot 归档。该两归档检查不等于全部最终链接输入唯一性。

## 首个错误与原因

`logs/kernel.log:1435259-1435260` 首个链接错误为 `duplicate symbol '_IOMallocData'`，列出的目标是新树的 `iokit/DEVELOPMENT/IOLib.cpo`；最终 `ld` 报告 85 个重复符号。`MakeInc.def:880-884` 对环境继承的 `LDFLAGS_KERNEL_ONLY` 追加 alias 和 LINKINFO 参数；本次最终 `.LDFLAGS` 中相同 `-Wl,-alias_list,.../all-alias.exp` 和相同 LINKINFO 参数各出现两次，r2 原 `.LDFLAGS` 中各一次。`all-alias.exp:1` 的 alias 目标恰为 `_IOMallocData`，本次 85 个重复符号全部与该文件的 alias 目标相符。这个由本次 map 标志注入引出的重复 alias 是首个阻塞；没有去掉标志后的控制构建，因此不能据此声称其余链接问题已解决。

日志尾部摘要如下，完整原文为 `out/live-observation-20261203/build-kernel.log:83-94` 和 `enuma/ipados-17.7.11-21H461/enuma/logs/kernel.log:1435429-1435439`：

```text
ld: 85 duplicate symbols for architecture arm64
clang: error: linker command failed with exit code 1 (use -v to see invocation)
make[3]: *** [.../makedefs/MakeInc.kernel:238: .../mach.development.bcm2837.unstripped.noctf] Error 1
make[2]: *** [.../makedefs/MakeInc.dir:84: build_all] Error 2
make[1]: *** [.../makedefs/MakeInc.top:524: build_all_bootstrap_DEVELOPMENT^ARM64^BCM2837] Error 2
make: *** [Makefile:234: build] Error 2
build-xnu-4k-baseline.sh: line 820: make ... failed
unixnu: bash failed (2); full log: .../enuma/logs/kernel.log
```

实际没有生成 `native.link.map`、`mach.development.bcm2837.unstripped.noctf` 或 `kernel/kernel.macho`；没有最终产物哈希、最终六符号归属或 observation 进入最终 link map 的证据，prelink 未运行。独立 verifier 应先复核配置差异、上述日志与 `.LDFLAGS`；后续需改用不重复追加 alias 的 map 采集方式，在新输出目录重新执行最终构建，再检查全部实际链接输入和 map。不得将本次失败称为链接通过或设备验收。

## 自检与独立复核

以下自检命令本轮已执行，均 exit 0：store provider 单元测试 5 项、设备记录检查 61 areas，以及 TOML 解析和配置仅一项差异检查。独立 verifier 可先重跑：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
git diff --no-index -- board.toml configs/enuma_observation.toml  # 存在预期差异时 exit 1
python3.11 -B -m unittest discover -s scripts/tests -p test_enuma_store_provider.py -v
cd /mnt/d/Code/PortingiOS/UniXNU
python3.11 -B scripts/porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma --base origin/main
```

最终构建复跑须在修正 map 采集后另行安排；使用上节相同的 `defconfig` 和 `build kernel` 参数，设备目录及输出均改为新的隔离目录，不沿用本次 `LDFLAGS_KERNEL_ONLY` 环境设置。成功后再对最终实际输入用 `llvm-nm -A -g --defined-only` 核对六个 store 定义和 link map，并计算 native、prelink 哈希。
