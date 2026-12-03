# enuma 全量内核构建尝试（2026-12-03）

下方 r1 记录状态：`self-checked`。指定的干净输出目录构建在 XNU 头文件安装阶段失败，未编译目标内核对象，不能据此判定新旧内核对象或镜像等价。该轮未接设备、未重试构建、未修改 pin、官方基座或已有历史产物；独立 verifier 尚未复跑。后续 r2 另见文末。

## 输入和命令

WSL root，设备仓起始 HEAD 为 `66fb6130accbb5a13dd7e28a74e74b754810d74d`。开始与构建后均核对 UniXNU HEAD `693f5d9cae8a408dd18b39f3f9fdc4228c934241`、SoC HEAD `166235ec2480ff0992627b7aafa15c65ce6b4efa`；两次只读查询的上游 HEAD 分别为 `137740473de6ce9026484f69eb3c5d1703cf77ee` 和 `a67a9bf33e44b29c275d13225633ec3475c38461`，均未切换。XNU 准备日志显示固定 `d8b80295118ef25ac3a784134bcf95cd8e88109f` 及全部所选 series 的应用。

输出目录事先不存在。以下在 `/mnt/d/Code/PortingiOS/UniXNU` 中依次执行；另外设置 `PYTHONDONTWRITEBYTECODE=1` 和 `GIT_TERMINAL_PROMPT=0`，其余继承 WSL 环境。耗时为单条命令的单调时钟时间：

```sh
export PYTHONDONTWRITEBYTECODE=1 GIT_TERMINAL_PROMPT=0
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
S=/mnt/d/Code/PortingiOS/enuma/UniXNU-sm8250-common
O="$D/out/live-fullbuild-20261203"
./unixnu defconfig enuma_defconfig -D "$D" --out "$O" \
  --local-module "soc:sm8250=$S"
./unixnu build kernel -D "$D" --out "$O" -j 8 \
  --local-module "soc:sm8250=$S"
```

| 命令 | 退出码 | 耗时 |
|---|---:|---:|
| `defconfig` | 0 | 0.250 s |
| `build kernel` | 1 | 155.334 s |

完整 argv、时间和状态保存在 `out/live-fullbuild-20261203/run-results.json`；两条外层日志分别为同目录的 `defconfig.log`、`build-kernel.log`，内层完整日志为 `enuma/ipados-17.7.11-21H461/enuma/logs/kernel-bootstrap.log`。

## 首个阻塞

`kernel-bootstrap.log:1-2` 首先报告 `bsd/net/pfvar.h` 解析失败，`makedefs/MakeInc.rule:281` 的头文件安装规则退出。该规则在 `MakeInc.rule:89-92` 把 `unifdef` 返回码 2 解释为解析失败。实际执行器为 `/usr/bin/unifdef`，版本 `unifdef-2.10`。

从失败树 `build/xnu/obj/DEVELOPMENT_ARM64_BCM2837/bsd/net/spincmidir/.UNIFDEF_FLAGS` 取出原参数后，单独只读调用该工具处理同一文件，返回 2：

```text
unifdef: .../tree/.cache/xnu-work/bsd/net/pfvar.h: 2448: Premature EOF (#if line 63 depth 1)
unifdef: output may be truncated
```

`pfvar.h:146-150` 含嵌套条件和无消息的 `#error`。`unifdef -d` 把第 149 行 `#endif` 识别为 `PLAIN` 而不是 `ENDIF`。最小 stdin 样本 `#if FOO\n#error\n#endif\n` 同样返回 2；把 `#error` 改成 `#error diagnostic` 或在其后加入空行则返回 0。这定位了本机该版本的解析不兼容；没有修改源文件、替换工具或重新构建。

外层日志末尾为：

```text
make[1]: *** [.../tree/.cache/xnu-work/makedefs/MakeInc.top:472: build_installhdrs_mi_bootstrap_DEVELOPMENT^ARM64^BCM2837] Error 2
make[1]: Leaving directory '.../tree/.cache/xnu-work'
make: *** [Makefile:234: installhdrs] Error 2
make: Leaving directory '.../tree/.cache/xnu-work'
build-xnu-4k-baseline.sh: line 138: make -C .cache/xnu-work installhdrs ... failed
unixnu: bash failed (2); full log: .../enuma/logs/kernel-bootstrap.log
```

上面路径和过长 make 命令使用省略号；完整原文见日志。make 还报告时钟偏差警告，未证实其导致本次失败。

## 对象清单和比对

对本次输出树递归枚举常规文件 `.o`/`.cpo` 并计算 SHA-256，得到 **14 个**，均为 `tree/build/xnu/obj/SETUP/` 下的宿主构建工具对象；`tree/build/xnu/ios-obj/` 的目标对象为 **0 个**。逐项清单在 `out/live-fullbuild-20261203/object-sha256.tsv`。

历史 `out/data-arkv-rebuild-20261201-on1/link.filelist` 的 SHA-256 是 `bd9aa3ea59093fa7da7da6620bf76fe4460524093f7074f85758ce7a253b663a`。1,008 条历史路径全部可读取并实际计算 SHA-256：990 条按 `ios-obj/` 后的相对路径映射新树；另 18 条历史候选对象按基名在本次全部对象中搜索。本次均没有候选命中，因此不存在同名歧义。逐项路径、摘要和状态在 `out/live-fullbuild-20261203/link-comparison.tsv` 与 `link-comparison.json`。

| 分类 | 数量 |
|---|---:|
| 同路径或同名且同哈希 | 0 |
| 同路径或同名但哈希不同 | 0 |
| 历史对象存在、本次未生成 | 1,008（990 基础对象 + 18 候选对象） |
| 历史对象不可读取 | 0 |
| 本次输出的其他对象 | 14（宿主工具，非以上历史内核输入） |

零个不同项只表示没有可比较的对象，不表示没有差异。没有新旧同名目标对象，故未运行所要求的 5–10 个新旧对象反汇编抽样；旧中断实验的结果不能替代本次构建。

## 配置、参数和源码边界

- 本次生成的 `.config` 与历史基础构建树现存 `.config` 逐字节相同，SHA-256 均为 `1ddf5c75d8a93df9c5131511c456853ee778421e0c80f6a0ab1a111ccd3e8875`。这是对现存配置文件的比较，不证明所有历史对象当时的实际编译参数。
- 两份配置均选 `CONFIG_XNU_NATIVE_PAN=y`。历史 `copyio.o.json` 的参数有 `-DXNU_NATIVE_PAN=1` 和 `-march=armv8.1-a`；历史 `copyio.o.json`、`arm_init.o.json` 均有 `-mllvm -disable-atexit-based-global-dtor-lowering`。当前 wrapper 静态上也按 PAN 开关传入宏及 `copyio.o` 的 `-march`，Linux 环境配置该 `-mllvm` 选项；但本次失败早于实际目标编译，不能称这些新对象编译参数已经执行。
- 当前 defconfig 为 `CONFIG_XNU_NATIVE_LEGACY_DISPLAY=n`，历史 ARKV 候选的 `commands.json` 中 `compile-video_console.o` 显式传入 `-DXNU_NATIVE_LEGACY_DISPLAY=1` 和 `-DXNU_ENUMA_DATA_STORE=1`；`compile-persist-kern_exec.o` 也显式传入 `-DXNU_ENUMA_DATA_STORE=1`。后者不在当前 `.config` 中。这些是候选的逐对象参数，不能直接把它们视为基础构建的全局配置。
- 本次 `copyio.c` 和 `arm_init.c` 分别与历史对应编译记录当前指向的源码字节相同；本次 `bsd/kern/kern_exec.c` SHA-256 为 `fc8f44b55f5c1d886458e64f14df37cb9f9a26acbaee7343bc477284710e50c3`，历史 ARKV 暂存的 `exec/kern_exec.c` 为 `653f54ab2d0796d54ced650b62996f323ca8db4852ba52fe718296983dc276de`，源码并不相同。现存文件可能在历史编译之后变化，不能单凭当前文件哈希证明当时的全部输入。
- 当前 `/opt/unixnu-linux/llvm/bin/clang-24` 的 SHA-256 `ef33ad671b357e1542747fd6776e32c36b01c8ad08aa29fe9f95ff7804cca8f0` 与冻结 r64 的工具 pin 相同；其版本输出为 clang `24.0.0git`、LLVM revision `58c46bae21181fb4240cf964461bea738d96d50e`。这不能证明历史全部 1,008 个对象都由同一编译器字节生成。
- 构建日志把基座所有子模块标为有本地改动并跳过更新。只读抽查 `ArmCpu.cpp`、`ArmDTPlatform.cpp`、`DirectDisk.h`：工作树是 CRLF、相应 HEAD blob 是 LF，三者统一换行后分别相同；不能由三项推断所有子模块改动都只有换行差异。此状态没有被本轮修改。

因此当前只能确认上述配置快照及候选逐对象参数和源码差异；还无法给出完整配置差异清单，也无法断定仅靠配置能否对齐历史对象。下一次完整对照应先在不修改官方基座的前提下，验证可处理该头文件的 `unifdef` 工具，再使用新的输出目录和相同 pin 重跑；还须处理候选源码/参数、路径及完整链接输入。

## 复核命令

可在 WSL root 只读重核已有清单、历史对象和新对象摘要；下列命令不重试内核构建：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
python3 -B - <<'PY'
import hashlib, json
from pathlib import Path

out = Path("out/live-fullbuild-20261203")
ref = Path("out/data-arkv-rebuild-20261201-on1/link.filelist")
data = json.loads((out / "link-comparison.json").read_text())
lines = ref.read_text().splitlines()
assert len(lines) == len(data["rows"]) == 1008
with ref.open("rb") as f:
    assert hashlib.file_digest(f, "sha256").hexdigest() == data["reference_filelist_sha256"]
for line, row in zip(lines, data["rows"]):
    assert line == row["historical_path"] and row["status"] == "new_missing"
    with Path(line).open("rb") as f:
        assert hashlib.file_digest(f, "sha256").hexdigest() == row["historical_sha256"]
objects = [p for p in out.rglob("*") if p.is_file() and not p.is_symlink()
           and p.suffix in (".o", ".cpo")]
assert len(objects) == data["generated_object_count"] == 14
assert not any("/ios-obj/" in p.as_posix() for p in objects)
table = (out / "object-sha256.tsv").read_text().splitlines()
assert table[0] == "relative_to_output\tsha256"
expected = dict(line.split("\t") for line in table[1:])
assert set(expected) == {p.relative_to(out).as_posix() for p in objects}
for p in objects:
    with p.open("rb") as f:
        assert hashlib.file_digest(f, "sha256").hexdigest() == expected[p.relative_to(out).as_posix()]
print("reference inputs 1008; missing new 1008; host objects 14")
PY
```

独立 verifier 还应在解决首个阻塞后，从新的不存在的输出目录重跑上方两条 `unixnu` 命令，并重新逐项比对实际生成的目标对象及 5–10 个不同对象的指令、源码和编译参数；本次记录不替代该复跑。

## r2 宿主 unifdef 兼容性（2026-12-03）

状态：`self-checked`。以下工具定位独立于 r2 构建结果；独立 verifier 尚未复跑。

- 固定基座的 `scripts/linux/setup-toolchain.py:35-36` 将 `unifdef` 列为系统包，但未指定版本；`kernel.py:95-97` 将工具链目录及宿主 `PATH` 传入 XNU 构建。`scripts/linux/xcrun:33-40` 先查工具链目录，再查 `PATH`；XNU 的 `makedefs/MakeInc.cmd:250-251` 以 `xcrun` 选择 `UNIFDEF`，`MakeInc.rule:89-92` 将返回码 2 视为解析失败。`/opt/unixnu-linux` 中没有 `unifdef`；Ubuntu 22.04 已配置的 apt 源候选为 `2.10-1.1build0.2`。
- 原版 2.10 把无消息的 `#error` 后一行 `#endif` 误判，实际头文件最后报告 `Premature EOF (#if line 63 depth 1)`；对最小输入加 `-k`、`-n` 或二者仍返回 2。上游 2.12 自带 `tests/error.c` 回归样本正覆盖这一结构；上游 Changelog 记录 2014-10-20 修复跳过非条件指令时的换行状态。使用该样本的 `-DFOO=1` 参数，2.10 返回 2 且输出不符，2.12 返回预期的 1，标准输出与错误输出均符合上游预期。
- 从上游 `fanf2/unifdef` 的 2.12 发行包构建，来源 `https://dotat.at/prog/unifdef/unifdef-2.12.tar.gz`，SHA-256 `fba564a24db7b97ebe9329713ac970627b902e5e9e8b14e19e024eb6e278d10b`；上游对应版本标签 `unifdef-2.12` 指向 commit `99d17074b9ba66cc9da2ce60fb29c6b1beb0370a`，许可 BSD-2-Clause（手册与 FreeBSD 兼容代码为 BSD-3-Clause，见发行包 `COPYING`）。用 `gcc -O2 -o unifdef unifdef.c` 构建；`/usr/local/bin/unifdef` SHA-256 `e1fb72e41d56a51890f44c8d3972d0499ce251ab36e01dade9c3d8b45869da35`，原 `/usr/bin/unifdef` 未替换。源码与发行包保存在忽略目录 `.cache/host-unifdef-2.12-20261203/`。
- 用 r1 `.UNIFDEF_FLAGS` 中原有参数直接处理同一 `pfvar.h`，2.10 返回 2，2.12 返回 1 且无错误输出；按基座 Linux 环境设置 `XNU_TOOLCHAIN_BIN` 和 `PATH` 后，`xcrun -sdk macosx -find unifdef` 选择 `/usr/local/bin/unifdef`。未设置 `UNIFDEF`、未增加预处理参数、未屏蔽源代码行。

本轮对象对照只统计路径，不比对象哈希或反汇编：1,008 条历史清单中 990 条按 `ios-obj/` 后相对路径精确匹配，18 条为候选外置对象；找不到精确路径时仅报告同名候选或缺失，不把同名视为内容相同。所有历史基名唯一；符号链接不计作生成对象。忽略目录中的 `compare-objects.py` 已在 r1 输出上复现 1,008 条缺失、14 个宿主对象和零个目标对象。

指定的 `out/live-fullbuild-20261203-r2/` 在运行前不存在。本节记录时 `defconfig` 已退出 0、耗时 0.244 秒，`build kernel -j 8` 尚未完成；最终结果见下节。

## r2 PMGR 输入补齐与增量构建（2026-12-03）

状态：`self-checked`，独立 verifier 尚未复跑。r2 首次 `build kernel -j 8` 耗时 9591.292 秒、exit 1；`board.toml:44` 的归档调用在 `scripts/build-enuma-platform-power.py:193` 读取不存在的 `build/sheng-platform-power/inputs.json` 时失败。首轮外层日志和结果保留在 r2 输出根目录；17 个会被增量构建覆盖的日志另存于 `first-run-archive-logs-20261203/`，bootstrap 日志未覆盖。

生成者是忽略目录里的历史主机 runner `.cache/build-pmgr.py:61-69`：它先组装 `tree`、`base`、`source`、`compile_record` 及带 SHA-256 的 `donor`、`candidate`、`manifest`，再写入构建树的 `build/sheng-platform-power/inputs.json`。不能直接执行整个历史 runner：它还会复制文件到旧检出、改旧 `.config` 并运行旧树构建。固定基座 `scripts/unixnu/cli.py:50-64` 没有 `preflight` 子命令；`[firmware].preflight` 由 `scripts/unixnu/firmware.py:33-37` 在固件构建时执行，与此内核清单无关。`board.toml` 的 `[kernel].archives` 只声明该清单为构建器的命令行输入，不生成它。

本次复用上述 runner 的清单生成逻辑，但把 `tree`、`source` 和 `IOPlatformExpert.cpo.json` 指向 r2 当前树，`base` 指向固定基座 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`。donor 和参考内核/清单均来自历史 host checkpoint，并在写入前重新计算 SHA-256、核对清单的 donor 和 PMGR 组件约束：

| 输入 | 本地路径 | SHA-256 |
|---|---|---|
| donor | `/root/enuma-step10/UniXNU/out/ipsw/21H461/kernelcache.decompressed` | `f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7` |
| 冻结参考内核 | `/root/enuma-step10/UniXNU/out/enuma/pmgr-selfcheck/reference-22r.macho` | `48da518122894ba21344c016f09cbc62238848d83dd0ac32f97246c76795cb4d` |
| 冻结参考清单 | `/root/enuma-step10/UniXNU/out/enuma/pmgr-selfcheck/reference-22r.json` | `de2dfc7da3ebb7d7f1f82304d8ded0b5360c4063baad1baf2e2a490f378b0253` |

生成文件为 `out/live-fullbuild-20261203-r2/enuma/ipados-17.7.11-21H461/enuma/tree/build/sheng-platform-power/inputs.json`，SHA-256 `0fe9a5056c571494758fad3cc55706c7c9e273262c78f77683d76c98edae7554`。参考内核是归档审计输入，不是本轮最终内核，也不证明本轮全量构建不依赖历史产物。

本次用 WSL Python 执行了上述 runner 的清单片段，而不是直接调用旧 runner。以下是等价的显式构造命令；`open("x")` 拒绝覆盖已存在的文件，复现时须把 `t` 改为新的对应构建树：

```sh
/home/wh1stl3/.local/bin/python3.11 -B - <<'PY'
import hashlib, json
from pathlib import Path

d = Path("/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma")
t = d / "out/live-fullbuild-20261203-r2/enuma/ipados-17.7.11-21H461/enuma/tree"
r = json.loads((d / ".cache/pmgr-contract/report.json").read_text())["enuma_dependency"]["inputs"]
r["candidate"]["path"] = "/root/enuma-step10/UniXNU/out/enuma/pmgr-selfcheck/reference-22r.macho"
r["manifest"]["path"] = "/root/enuma-step10/UniXNU/out/enuma/pmgr-selfcheck/reference-22r.json"
pins = {
    "donor": "f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7",
    "candidate": "48da518122894ba21344c016f09cbc62238848d83dd0ac32f97246c76795cb4d",
    "manifest": "de2dfc7da3ebb7d7f1f82304d8ded0b5360c4063baad1baf2e2a490f378b0253",
}
for name, pin in pins.items():
    with Path(r[name]["path"]).open("rb") as f:
        assert r[name]["sha256"] == pin == hashlib.file_digest(f, "sha256").hexdigest()
m = json.loads(Path(r["manifest"]["path"]).read_text())
assert m["original_sha256"] == pins["donor"]
assert "com.apple.driver.ApplePMGR" in m["components"]
assert "com.apple.driver.AppleT8011PMGR" not in m["components"]
v = {"tree": str(t), "base": "/mnt/d/Code/PortingiOS/UniXNU",
     "source": str(t / "kits/enuma/ShengPlatformPower.cpp"),
     "compile_record": str(t / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")}
assert Path(v["source"]).is_file() and Path(v["compile_record"]).is_file()
for name, item in r.items():
    v[name], v[name + "_sha256"] = item["path"], item["sha256"]
p = t / "build/sheng-platform-power/inputs.json"
p.parent.mkdir(parents=True, exist_ok=True)
with p.open("x") as f:
    json.dump(v, f, indent=2)
    f.write("\n")
PY
```

增量构建在 WSL root 的 `/mnt/d/Code/PortingiOS/UniXNU` 下执行一次，等价命令为：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
S=/mnt/d/Code/PortingiOS/enuma/UniXNU-sm8250-common
O="$D/out/live-fullbuild-20261203-r2"
env -u UNIFDEF PATH="/home/wh1stl3/.local/bin:$PATH" \
  PYTHONDONTWRITEBYTECODE=1 GIT_TERMINAL_PROMPT=0 \
  ./unixnu build kernel -D "$D" --out "$O" -j 8 --local-module "soc:sm8250=$S"
```

开始前确认 63 个补丁的源与哈希戳匹配，避免重建 XNU 工作树；开始和结束后的基座、SoC 上游 HEAD 分别为 `137740473de6ce9026484f69eb3c5d1703cf77ee`、`a67a9bf33e44b29c275d13225633ec3475c38461`，未改变 pin。增量使用 `/home/wh1stl3/.local/bin/unifdef`；它与首轮记录的 `/usr/local/bin/unifdef` 的 SHA-256 均为 `e1fb72e41d56a51890f44c8d3972d0499ce251ab36e01dade9c3d8b45869da35`。

增量构建耗时 **2256.377 秒**、exit **1**，没有继续重试；外层日志和单调计时结果分别为 `build-kernel-incremental-pmgr.log`、`build-kernel-incremental-pmgr.json`。PMGR 构建器与 r64 重建均返回成功，但最终 native 链接失败；`kernel.log` 还显示重新编译了 `mac_base.o` 等对象，不能声称全部对象被跳过。

首个新错误在 `enuma/ipados-17.7.11-21H461/enuma/logs/kernel.log:194539-194540`：`libShengUfs.a(NativeUfs.o)` 的 `NativeUfsBlock::configureVerification` 引用 `_verified_root_key`，而链接未找到定义。r64 源码 `candidates/shengufs-r64-source-20261129/Source/native/NativeUfs.cpp:11-17` 声明该外部符号；本次 `board.toml` 归档配方未提供相应 verified-root provider，且生成配置未设置 `CONFIG_XNU_VERIFIED_ROOT_PROBE`，基座 `scripts/build-xnu-4k-baseline.sh:274,755-759` 对该开关默认为 0 并条件链接其归档。这是链接输入缺失的观察，不证明单独打开开关就能闭合 provider 或允许任何设备操作。

失败日志尾部节录（长路径及其余未定义符号以 `...` 省略，完整原文在上述日志）：

```text
Undefined symbols for architecture arm64:
  "_verified_root_key", referenced from:
      __ZN14NativeUfsBlock21configureVerificationEv in libShengUfs.a(NativeUfs.o)
  ...
ld: symbol(s) not found for architecture arm64
clang: error: linker command failed with exit code 1 (use -v to see invocation)
make[3]: *** [.../makedefs/MakeInc.kernel:238: .../mach.development.bcm2837.unstripped.noctf] Error 1
...
make: *** [Makefile:234: build] Error 2
unixnu: bash failed (2); full log: .../enuma/logs/kernel.log
```

以构建树 `tree/build/` 中不含符号链接的常规文件统计，现有 **1994 个 `*.o`** 和 **123 个 `*.cpo`**；前者包含宿主、目标及归档中间对象，不等同于成功链接的目标对象数。现有 11 个常规归档如下，另有四个 `native-*` 兼容符号链接：

```text
build/armcpu/libArmCpu.a
build/armdt-platform/libArmDTPlatform.a
build/corecrypto-2023/libcorecrypto_kernel_noasm-namespaced.a
build/corecrypto-2023/libcorecrypto_kernel_noasm.a
build/libpthread-kernel/libpthread_kernel.a
build/mockfs-fixture/libmockfs_fixture.a
build/ram-block/libRamBlock.a
build/sheng-platform-power/libShengPlatformPower.a
build/sheng-ufs/libShengUfs.a
build/software-aes/libSoftwareAES.a
build/virtio-mmio-block/libVirtioMmioBlock.a
```

其中 PMGR 归档 SHA-256 `1bd9d01b9de623931fe4b1f827b22f71de0ab0335ad126b15f5fcda980f377b8`，r64 UFS 归档为 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`。本轮不存在 `mach.development.bcm2837.unstripped.noctf`、`native.macho` 或 `kernel/kernel.macho`；prelink 未运行，内核不完整，不声明本轮镜像等价或可部署。

独立 verifier 应先只读核对 `build-kernel-incremental-pmgr.json`、两个归档日志和 `kernel.log:194538-194562`。隔离复跑时先在新输出目录执行 `defconfig` 和首次 `build kernel` 以生成当前树的编译记录；若首次构建在其他错误处停止则报告，不补造记录。随后把上述 Python 命令的 `t` 设为新树生成清单，再把增量命令的 `O` 设为同一新输出目录执行一次。不得把失败复跑称为完整构建通过。
