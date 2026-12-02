# r64 observation/external-provider 重编阻塞（2026-12-03）

状态：`self-checked`，仅主机。下文首先保留原始失败记录；同日后续的隔离条件编译修复和重建结果见末节。未修改冻结 r64 快照、pin、默认配方或既有构建产物；未重链、prelink 或接设备，独立 verifier 尚未复跑。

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

## 隔离条件编译修复（2026-12-03）

`RootLayout.h` 和唯一采集调用 `enumaStoreGeometryCapture` 都在 `!NATIVE_UFS_OBSERVATION_ONLY` 下；observation 不能产生 root layout，但 `enuma_storegeom_report` 仍供启动代码引用，故 `package/EnumaStoreGeometry.inc` 只条件化采集函数，保留报告函数。observation 下报告没有采集数据；不将其解释为真实设备几何。`#line` 保留默认构建的调试坐标。

冻结快照和 `input-pins.json` 均未修改。`patches/isolated/enuma-r64-observation-guard.patch` 只为派生副本添加条件与 `#line`，排除 observation 中无调用的 root 诊断和几何发布/撤销辅助项；对 SM8550 legacy 的诊断调用保留原函数。最初只修 include 后，编译在 `NativeUfs.cpp:2019` 的未使用 `rootDiagnosticFailure` 被 `-Werror` 拒绝；补该保护后首次错误为 `NativeUfs.cpp:1307` 的未使用 `gActiveRootProvider`，相关无调用辅助项的保护完成后才得到归档。第一次默认 overlay 对照因两行缩进被意外更改得到 `308fe224…f418a7cc`，恢复原缩进后得到下表结果。

`scripts/build-enuma-r64-observation.py` 重用原 r64 工具、命令和所有输入 pin 校验，在新输出目录复制并打补丁，优先包含受保护的设备 include；默认宏需匹配原归档哈希，observation 显式设置三个宏并检查六个 store 定义不存在。它不修改原脚本、快照或 pin。

| 自检项 | 结果 |
| --- | --- |
| 原始冻结快照默认重编 | `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89` |
| 含条件保护的派生源码及 include，默认宏重编 | `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`，与原始归档字节相同 |
| observation 归档 | `a0ec29ba15078517c78a699774181bf65f7727c153fd0654b1454b6c989e6b83`；`llvm-nm -A -g --defined-only` 确认六个 `_native_ufs_store_*` 定义均不存在，`_enuma_storegeom_report` 存在 |
| observation 宏 | 对实际编译 argv 重跑 `-E -dM`，`NATIVE_UFS_REUSE_DIAGNOSTIC`、`NATIVE_UFS_EXTERNAL_STORE_PROVIDER`、`NATIVE_UFS_OBSERVATION_ONLY` 均为 1 |
| 两归档审计 | 用 r2 的 `libRamBlock.a`（`8994f711…43419`）和新 observation 归档运行 `check-enuma-ufs-store-symbols.py`，六符号各由 `EnumaRamBlockStore.o` 定义一次、两归档无重复强符号 |
| 隔离安装及后续步骤 | 在新临时目录的占位归档上执行 `--install-to`，再实际运行 stub 分支的 `replace-sheng-ufs-r64.sh` 和 `build-enuma-verified-root-archive.py`；审计通过，两步骤均跳过 r64 覆盖，最终归档与 observation 归档逐字节相同。未替换 r2 文件 |
| 测试 | `test_rebuild_sheng_ufs_r64.py` 17 项、`test_enuma_store_provider.py` 5 项、`test_enuma_data_store.py` 5 项均 exit 0 |

最终自检归档及实际命令、依赖、nm 输出保存在忽略目录 `out/ufs-observation-final-20261203-w4VZHVJo/`；更早的构建和失败隔离输出也保留。仅检查了两份归档，未检查全部最终链接输入、link map、native 或 prelink。该重建仍依赖冻结 r64 命令记录中的历史头、cwd 及工具路径；它不证明与新内核的 ABI 相容，也不证明设备行为。

### Opt-in 接线与复跑

`unixnu build kernel` 每次依 `kernel.py:141-163,205-212` 重跑组件及归档步骤，提前手工复制的归档会被重建覆盖。保持默认 `board.toml` 不变；经适用审查后，在独立的 observation 配置副本中，将 `component:ShengUfs` **之后**的 `build-enuma-ufs-observe.py` 条目替换为：

```toml
"/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/scripts/build-enuma-r64-observation.py --mode observation --install-to build/sheng-ufs/libShengUfs.a",
```

必须保留 `store_provider = "stub"`，使后续 `replace-sheng-ufs-r64.sh` 审计 RamBlock 与新 ShengUfs 后跳过 r64 替换，且 r64 专用 VerifiedRoot 附加步骤跳过。该入口先在目标目录旁构建并验符号，成功后才原子替换；失败保留旧归档。脚本是设备仓绝对路径，因为相对脚本名由固定基座解析为构建树的 `scripts/`。这是明确的 opt-in 接线方法，不是本轮已执行的全量构建；最终还须审计全部实际归档、native/prelink 与 link map。条件化包围了含原子操作的辅助函数，最终接线及其并发边界需 `deep_reviewer` 审查。

独立 verifier 可在 WSL root 使用新的不存在目录复跑：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
T=$(mktemp -d "$D/out/ufs-observation-verifier-XXXXXXXX")
python3 -B "$D/scripts/build-enuma-r64-observation.py" --mode default --output-dir "$T/default"
python3 -B "$D/scripts/build-enuma-r64-observation.py" --mode observation --output-dir "$T/observation"
llvm-nm -A -g --defined-only "$T/observation/libShengUfs.a"
python3 -B -m unittest discover -s "$D/scripts/tests" -p test_rebuild_sheng_ufs_r64.py -v
python3 -B -m unittest discover -s "$D/scripts/tests" -p test_enuma_store_provider.py -v
python3 -B -m unittest discover -s "$D/scripts/tests" -p test_enuma_data_store.py -v
```
