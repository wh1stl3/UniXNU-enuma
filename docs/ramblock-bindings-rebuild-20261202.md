# RamBlock 绑定和完整归档重建（2026-12-02）

状态：`self-checked`；没有设备操作、内核链接或镜像构建。

## 输入和方法

RamBlock 的 `original-bindings.o` 不是 PMGR 对象。设备配置 `board.toml` 先以 `scripts/prepare-ram-block-audit.py` 安装 `scripts/data/ram-block-interface-audit.json`，再运行 UniXNU 固定版本 `693f5d9cae8a408dd18b39f3f9fdc4228c934241` 的 `scripts/build-virtio-mmio-bindings.py --component RamBlock --directory build/ram-block`。该脚本读取已编译的 `NativeRamBlock.o` 和静态审核记录，校验 190 个类槽，再对所需原始 IOBlockStorageDevice 符号生成排序的 `.globl` / `.set` 汇编并调用 clang。`scripts/build-enuma-platform-power.py` 生成的同名对象属于 PMGR，不用于此归档；`scripts/build-enuma-ram-block-store.py` 只向已绑定归档追加 backend，不生成绑定。

本轮使用 `docs/ramblock-generated-patch-20261202.md` 所述当前组件、隔离补丁、生成头、历史 ABI 头及 debug 路径映射重建的 `out/ramblock-patched-20261202/r3/NativeRamBlock-debug-mapped.o`。设备仓审核记录 SHA-256 为 `04300ff385c249b3c18d4fc4faa407e8997d14e1d818634637689e61a1601500`，其 `candidate_sha256` 为空，部分 live 字段沿用既有记录，不是本轮实时证据。

WSL Ubuntu-22.04 root 使用 Python 3.11.18、`/opt/unixnu-linux/llvm/bin/clang-24`（LLVM clang revision `58c46bae21181fb4240cf964461bea738d96d50e`）及 Ubuntu LLVM 14 的 `llvm-ar` 和 `llvm-cxxfilt`。隔离脚本将官方脚本与 `kernel_target.py` 原样复制到输出树；仅在该树用 `xcrun` 适配器转发至 Linux 工具，复用官方槽位及符号检查，不修改官方脚本。官方脚本自带的 `ar` 生成另一顺序的中间归档，随后用 `llvm-ar rcs` 按快照顺序生成最终归档。

```sh
python3 -B scripts/rebuild-ramblock-bindings-20261202.py \
  --output-dir out/ramblock-patched-20261202/bindings-r1
```

官方生成命令在隔离树内运行，适配后的汇编命令等价于：

```sh
/opt/unixnu-linux/llvm/bin/clang-24 -target arm64-apple-ios17.0 \
  -Werror -Wno-incompatible-sysroot -c tree/build/ram-block/original-bindings.S \
  -o tree/build/ram-block/original-bindings.o
llvm-ar rcs libRamBlock.a tree/build/ram-block/original-bindings.o \
  tree/build/ram-block/NativeRamBlock.o
```

上述相对路径以输出目录为基准。生成器含槽位检查、汇编及中间归档共耗时 0.264 秒；另一次加 `-fdebug-prefix-map=<输出目录>=/historical-ramblock` 的汇编耗时 0.023 秒。生成器记录 190 槽、24 个 override、11 个原始 storage imports；汇编为 1500 B、SHA-256 `3836daa743cfb82cd54a40eda3f29a6f1d29b199a3d08e95f65c82bc86735780`，与历史构建树保存的汇编 `cmp` 相同。

## 对照结果

| 项目 | 大小（B） | SHA-256 | 与快照 |
|---|---:|---|---|
| `original-bindings.o` 不映射 | 1088 | `de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603` | 相同 |
| `original-bindings.o` 映射 | 1088 | `de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603` | 相同 |
| 快照 `original-bindings.o` | 1088 | `de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603` | 基准 |
| 重建及快照 `NativeRamBlock.o` | 302096 | `6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a` | 相同 |
| 重建及快照 `libRamBlock.a` | 305832 | `6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395` | 相同 |

成员清单两边均为 `original-bindings.o`、`NativeRamBlock.o`，顺序一致。`result.json` 中对成员及归档逐字节比较均为 true；映射和不映射的汇编对象亦逐字节相同。该对象无 debug-info 节，故此命令无需路径映射；这不改变 `NativeRamBlock.o` 必须映射的结果。

完整归档在上述固定输入下可逐字节复现，没有剩余字节差异；这不是无历史依赖的干净构建，也不证明实际存储 I/O、运行时行为或完整镜像可复现。快照未修改。

## 独立复核

在新输出目录重跑本页命令，检查 `result.json` 的 `archive_equal`、两个成员的 `equal` 和 `plain_mapped_equal`，并对快照及新归档执行 `cmp`、`sha256sum`、`llvm-ar t`。在 UniXNU 仓执行 `python3 scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/main`。最终独立 verifier 尚未运行。
