# r64 observation/external-provider 重编阻塞（2026-12-03）

状态：`self-checked`，仅主机。本次在首个编译错误停止：没有产生 ShengUfs 对象或归档，没有替换 r2 归档、重链、prelink 或接设备；独立 verifier 尚未复跑。没有修改 r64 源码、pin、默认配方或既有构建产物。

## 宏与输入

`scripts/build-enuma-ufs-observe.py:13` 指定 `NATIVE_UFS_REUSE_DIAGNOSTIC=1`、`NATIVE_UFS_EXTERNAL_STORE_PROVIDER=1`、`NATIVE_UFS_OBSERVATION_ONLY=1`。r64 的 `candidates/shengufs-r64-source-20261129/compile-command.json:430-432` 三者均为 0；源码 `NativeUfs.cpp:96-97` 要求 observation 开启时另两个宏也为 1。脚本内默认定义为 0，本次在其后对三个宏分别传入 `-U` 和 `-D...=1`，避免宏重定义警告。

实验输入是仓内 r64 源快照，不是 r2 原本实际构建的 `ShengUfs@99d8bcd3e43dd24fc3c8437c67b5d4cc71ab94d0` 源；两者的区别见 `docs/shengufs-r64-rebuild-20261129.md` 和 `docs/ufs-store-provider-selection-20261203.md`。快照 `Source/native/NativeUfs.cpp` SHA-256 为 `7ec57752896a57621ba02a14449a8b81fd15a79a8e0b5a92576c8b2548dfab6b`，`Source/device/EnumaStoreGeometry.inc` 为 `769981c7b24c9d298adcb9e0022dc013158e4ec785b906eee0d06d44220f6a09`。

## 重编命令与首个错误

在 WSL root、设备仓下执行一次，以下为实际 argv 的 shell 表达：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
B=/mnt/d/Code/PortingiOS/UniXNU
C="$D/out/clean-xnu-20261202"
O="$D/out/shengufs-observation-external-20261203/discover"
/usr/local/bin/python3 -B "$D/scripts/rebuild-sheng-ufs-generated-20261202.py" \
  --xnu-source "$C/source" --headers "$C" \
  --source "$D/candidates/shengufs-r64-source-20261129/Source" \
  --toolchain /opt/unixnu-linux/llvm/bin/clang-24 --ar /usr/bin/llvm-ar \
  --storage-headers "$C/storage-declared-r1" \
  --include "$B/kits/VerifiedRoot/include" \
  --include "$B/drivers/VirtioMmioBlock" \
  --cflags='-UNATIVE_UFS_REUSE_DIAGNOSTIC -DNATIVE_UFS_REUSE_DIAGNOSTIC=1 -UNATIVE_UFS_EXTERNAL_STORE_PROVIDER -DNATIVE_UFS_EXTERNAL_STORE_PROVIDER=1 -UNATIVE_UFS_OBSERVATION_ONLY -DNATIVE_UFS_OBSERVATION_ONLY=1' \
  --output-dir "$O"
```

退出码 **1**，单调计时 **1.809 秒**，首个编译错误：

```text
Source/device/EnumaStoreGeometry.inc:19:45: error: unknown type name 'RootLayout'
```

`NativeUfs.cpp:1633-1645` 仅在 `!NATIVE_UFS_OBSERVATION_ONLY` 时包含定义 `RootLayout` 的 `RootLayout.h`，但 `NativeUfs.cpp:1740` 无条件包含 `EnumaStoreGeometry.inc`；该文件第 19 行以 `const RootLayout &` 定义函数。编译器未输出 `NativeUfs.o` 或 `libShengUfs.a`。脚本的默认预期归档哈希属于原 r64；本次在到达哈希检查之前已停止。

将实际编译 argv 去掉 `-c`、输出和依赖文件参数后运行 `-E` 与 `-E -dM`，两者均退出 0；摘录：

```text
#define NATIVE_UFS_EXTERNAL_STORE_PROVIDER 1
#define NATIVE_UFS_OBSERVATION_ONLY 1
#define NATIVE_UFS_REUSE_DIAGNOSTIC 1
static void enumaStoreGeometryCapture(const RootLayout &layout)
```

本次预处理输出没有 `struct RootLayout {` 定义。执行参数、计时与预处理检查分别保存在忽略目录 `out/shengufs-observation-external-20261203/` 的 `rebuild-results.json`、`discover/command.txt`、`discover.log` 和 `preprocess-evidence.json`；上面的命令及错误不依赖保留该忽略目录。

## 未完成事项

- 新归档不存在，未运行该归档的 `llvm-nm`，不能声称六符号已消除。
- r2 的 `tree/build/sheng-ufs/libShengUfs.a` 未替换，仍为 `5bfacf10cc9a273c344bce9fd2837187c11fdd45affbda45ad004c3ff07c2e2b`；因未替换而没有创建新备份。未运行本轮 `./unixnu build kernel`，最终实际链接输入、符号唯一性、`native.macho` 和 prelink 均未验证。
- 仅预先复制归档也不足以接入增量构建：固定基座 `scripts/unixnu/kernel.py:141-163,205-212` 每次按顺序重建组件及辅助归档，`board.toml:44-45` 包含 ShengUfs 组件与 observation 构建步骤。后续需要明确接线并复核实际链接输入，而不是假设复制后仍被链接。
- r64 的 observation 路径在命中诊断后会进入 `ufsReuseFinish` 的 `wfe` 停车循环（`NativeUfs.cpp:601-604,644-674,2549`）；这不是持久存储或正常运行验收。

独立 verifier 应使用上述命令但把 `O` 指向新目录，确认相同首个错误；再从该目录的 `command.txt` 移除 `-c`、`-o`、`-MD` 和 `-MF` 及对应参数，分别运行 `-E` 和 `-E -dM` 核对上述片段。另在固定基座运行 `python3 scripts/porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma --base origin/main`。只有提供兼容 observation 的已审查源码与明确归档接线后，才能重跑完整构建和最终符号验收。
