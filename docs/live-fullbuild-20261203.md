# enuma 全量内核构建尝试（2026-12-03）

状态：`self-checked`。指定的干净输出目录构建在 XNU 头文件安装阶段失败，未编译目标内核对象，不能据此判定新旧内核对象或镜像等价。未接设备、未重试构建、未修改 pin、官方基座或已有历史产物；独立 verifier 尚未复跑。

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
