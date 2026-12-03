# enuma observation 隔离链接尝试（2026-12-03）

状态：`self-checked`。首次最终链接失败；同一输出目录去掉额外链接参数后的增量构建已完成，结果见文末。独立 verifier 尚未复跑；没有设备操作、pin 变更或 r64 `NativeUfs.cpp` 语义变更。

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

首次 `pre-relink-logs-20261203/kernel.log:1435259-1435260` 首个链接错误为 `duplicate symbol '_IOMallocData'`，列出的目标是新树的 `iokit/DEVELOPMENT/IOLib.cpo`；最终 `ld` 报告 85 个重复符号。`MakeInc.def:880-884` 对环境继承的 `LDFLAGS_KERNEL_ONLY` 追加 alias 和 LINKINFO 参数；首次最终 `.LDFLAGS` 中相同 `-Wl,-alias_list,.../all-alias.exp` 和相同 LINKINFO 参数各出现两次，r2 原 `.LDFLAGS` 中各一次。`all-alias.exp:1` 的 alias 目标恰为 `_IOMallocData`，首次 85 个重复符号全部与该文件的 alias 目标相符。首次 `.LDFLAGS` 未另行备份，重链时已被更新，首次数量为原记录；去掉注入后的结果见文末。

首次日志尾部摘要如下，完整原文为 `out/live-observation-20261203/build-kernel.log:83-94` 和 `out/live-observation-20261203/pre-relink-logs-20261203/kernel.log:1435429-1435439`：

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

首次没有生成 `native.link.map`、`mach.development.bcm2837.unstripped.noctf` 或 `kernel/kernel.macho`，prelink 未运行。重链前已把当时的 `logs/` 备份到 `out/live-observation-20261203/pre-relink-logs-20261203/`；下文记录后续增量构建，不改变首次失败的事实。

## 自检与独立复核

以下自检命令本轮已执行，均 exit 0：store provider 单元测试 5 项、设备记录检查 61 areas，以及 TOML 解析和配置仅一项差异检查。独立 verifier 可先重跑：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
git diff --no-index -- board.toml configs/enuma_observation.toml  # 存在预期差异时 exit 1
python3.11 -B -m unittest discover -s scripts/tests -p test_enuma_store_provider.py -v
cd /mnt/d/Code/PortingiOS/UniXNU
python3.11 -B scripts/porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma --base origin/main
```

后续实际增量构建和复核方式如下；这不替代独立 verifier 的最终复跑。

## 去除额外链接参数后的增量构建（2026-12-03）

状态：`self-checked`。使用同一个 `out/live-observation-20261203/` 和其中指向 `configs/enuma_observation.toml` 的隔离设备目录，未重跑 `defconfig`。构建前有 1,999 个常规 `.o` 和 123 个 `.cpo`，其中 `ios-obj` 有 902 个 `.o`。构建前后比较这 2,122 个文件的时间戳及大小：1,044 个不变、1,078 个有变化；另新建一个 `.o`，没有原对象消失。不变仅指这两个元数据相同，并非哈希逐项相同。变化的 1,078 个中有 1,058 个位于 `corecrypto-2023`；XNU 目录只有一个 `.cpo` 变化，`logs/kernel.log:527` 记录重编了 `KernelConfigTables.cpo`。因此多数 XNU 对象复用，但整个构建不仅是链接。

WSL root 下从 `/mnt/d/Code/PortingiOS/UniXNU` 执行一次以下命令，沿用上次 donor kernelcache；进程环境未含 `LDFLAGS*`，也未添加任何额外链接参数。另排除 `UNIFDEF`，将 `/home/wh1stl3/.local/bin` 加到 `PATH` 首位，并设置 `PYTHONDONTWRITEBYTECODE=1`、`GIT_TERMINAL_PROMPT=0` 和 `GIT_ALLOW_PROTOCOL=file`：

```bash
unset UNIFDEF "${!LDFLAGS@}"
export PATH="/home/wh1stl3/.local/bin:$PATH"
export PYTHONDONTWRITEBYTECODE=1 GIT_TERMINAL_PROMPT=0 GIT_ALLOW_PROTOCOL=file
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
S=/mnt/d/Code/PortingiOS/enuma/UniXNU-sm8250-common
O="$D/out/live-observation-20261203"
./unixnu build kernel -D "$O/device" --out "$O" -j 8 \
  --local-module "soc:sm8250=$S" \
  --kernelcache /root/enuma-step10/UniXNU/out/ipsw/21H461/kernelcache.decompressed
```

耗时 **515.401 秒**，exit **0**。外层日志和单调计时、对象变化列表在 `relink-no-extra-ldflags-20261203.log` / `.json`；`logs/kernel.log:549-555` 记录实际链接和编译器警告，`logs/prelink.log:1` 标记生成物为 experimental、运行时未验证。构建前后默认 `board.toml` SHA-256 均为 `15e18f8023c60d4f99b62370b9bde6e88e61e4cda3477ae2637e0cdb9b57c1f5`，observation 配置均为 `1e43efcad10d3b51c0056fb65f80c15876a53dd4487c7c8ceb9dfbe629940b65`。

以下路径均相对于 `out/live-observation-20261203/enuma/ipados-17.7.11-21H461/enuma/`；构建系统没有生成名为 `native.macho` 的文件，首行是实际送入 prelink 的未剥离 native：

| 产物 | 字节 | SHA-256 |
| --- | ---: | --- |
| `tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf` | 18,415,544 | `28779cf9a4e4d7af9a9c50e7e647021d3fcd655194955cfdaaebadddf2bbf3ca` |
| `kernel/kernel.macho`（prelink） | 51,257,344 | `83671180b98e8567bf263fe0a9b99c225f2d7dc16cc69ef8ef5e2cf3efd63726` |

`/usr/bin/llvm-nm`（Ubuntu LLVM 14）对 `link.filelist` 的 1,006 个对象、`MakeInc.kernel:193,238` 的四个附加对象，以及 `mach.development.bcm2837.linkarchives` / `.linkarguments` 所列的 11 个归档执行 `-A -g --defined-only`。`_native_ufs_store_{mode,open,read,write,sync,gpt_check}` 各有且仅有一个 `T` 强定义，均为 `libRamBlock.a:EnumaRamBlockStore.o`；该归档被 `-force_load`。native 和 prelink 中六个符号也各有一个非弱定义。输入唯一性加 force-load 支持该归属，但没有实际 linker map，不能把归属称为 map 直接证实。stub 的 mode 为 0，其他回调拒绝持久 store。

最终 `.LDFLAGS` 的 `-alias_list` 出现一次，`-map` 为零；去掉注入后链接成功，与首次重复 alias 判断一致。检查本板 `board.toml`、XNU `makedefs/MakeInc*` 和固定基座 kernel CLI，未发现生成 native linker map 的内建开关。`kernel.py:286-308` 的 `.map.json` 属于 prelink 记录，不能当作 native linker map。本轮没有尝试添加任何 map 链接参数。符号检查首次误指定不存在的 `/opt/unixnu-linux/llvm/bin/llvm-nm`，随后使用实际存在的 `/usr/bin/llvm-nm` 完成。

本次开始前及结束后本地 UniXNU HEAD 为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，SoC HEAD 为 `166235ec2480ff0992627b7aafa15c65ce6b4efa`。开始前查询两仓远端 HEAD 均因 TLS 失败，未重试；本地 remote-tracking refs 分别为 `47657585ad2b357de7d544e7bd94057d0cef6c13` 和 `a67a9bf33e44b29c275d13225633ec3475c38461`，不能视为本次实时上游 HEAD。

独立 verifier 可在保全当前输出和日志后，以相同环境重跑上述单条构建，再重核产物和全部最终输入；不要添加 map 标志。以下只读符号/哈希检查复现本轮扫描（独立重建后如哈希变化应记录而非覆盖本轮结论）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
python3 -B - <<'PY'
from collections import defaultdict
from pathlib import Path
import hashlib, re, shlex, subprocess

root = Path("out/live-observation-20261203/enuma/ipados-17.7.11-21H461/enuma").resolve()
target = root / "tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
linkdir = target / "mach.development.bcm2837.link"
args = shlex.split((linkdir / "mach.development.bcm2837.linkarchives").read_text())
args += shlex.split((linkdir / "mach.development.bcm2837.linkarguments").read_text())
paths = [Path(s) for s in (target / "link.filelist").read_text().splitlines() if s]
assert len(paths) == 1006
paths += [target / s for s in ("lastkerneldataconst.o", "lastkernelconstructor.o", "nonlto.o", "version.o")]
search = [Path(s[2:]) for s in args if s.startswith("-L")]
for arg in args:
    if arg.startswith("-Wl,-force_load,"):
        paths.append(Path(arg[len("-Wl,-force_load,"):]))
    elif arg.startswith("-l") and len(arg) > 2:
        paths.append(next(d / ("lib" + arg[2:] + ".a") for d in search
                          if (d / ("lib" + arg[2:] + ".a")).is_file()))
    elif not arg.startswith("-") and arg.endswith(".a"):
        paths.append(Path(arg))
paths = list(dict.fromkeys(paths))
assert len(paths) == 1021 and all(p.is_file() for p in paths)
names = {"_native_ufs_store_" + s for s in ("mode", "open", "read", "write", "sync", "gpt_check")}
pattern = re.compile(r"^(.+):\s*(?:[0-9A-Fa-f]+\s+)?([A-Za-z])\s+(\S+)$")

def scan(files):
    found = defaultdict(list)
    for offset in range(0, len(files), 35):
        run = subprocess.run(["/usr/bin/llvm-nm", "-A", "-g", "--defined-only",
                              *(str(p) for p in files[offset:offset + 35])],
                             capture_output=True, text=True, check=True)
        for line in run.stdout.splitlines():
            match = pattern.fullmatch(line)
            if match and match.group(3) in names:
                found[match.group(3)].append((match.group(1), match.group(2)))
    return found

found = scan(paths)
for name in sorted(names):
    print(name, found[name])
    assert len(found[name]) == 1 and found[name][0][1] == "T"
    assert found[name][0][0].endswith("libRamBlock.a:EnumaRamBlockStore.o")
for image in (target / "mach.development.bcm2837.unstripped.noctf", root / "kernel/kernel.macho"):
    symbols = scan([image])
    assert all(len(symbols[s]) == 1 and symbols[s][0][1] not in ("U", "V", "W") for s in names)
    with image.open("rb") as f:
        print(image, hashlib.file_digest(f, "sha256").hexdigest())
flags = (target / ".LDFLAGS").read_bytes()
assert flags.count(b"-alias_list") == 1 and flags.count(b"-map") == 0
PY
python3 -B -m unittest discover -s scripts/tests -p test_enuma_store_provider.py -v
cd /mnt/d/Code/PortingiOS/UniXNU
python3 -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma --base origin/main
```

上述符号/哈希扫描、五项单元测试及 61 areas 的设备记录检查均已执行，exit 0；首次调用 `python3.11` 时不在默认 PATH，现改为本机 3.11.18 的 `python3`。

没有设备访问、刷写或阶段提升；对象复用及成功链接不证明历史镜像等价、持续运行、持久化或可部署。
