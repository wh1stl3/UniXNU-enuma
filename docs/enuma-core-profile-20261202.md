# enuma core 输入基线（2026-12-02）

状态：`self-checked`；没有设备操作、完整内核或镜像构建。此 profile 复现历史候选，不是默认生产 recipe；现有启动链及并发补丁仍待 deep review。

## 节点和检查口径

`profiles/enuma-core/profile.json` 有五个节点，均使用 WSL root 环境：

| 节点 | 输入及命令 | 声明输出 |
|---|---|---|
| `headers` | 固定 XNU 源、arch/SoC/OS/device series、生成 fakeroot 所需源码、工具和下面列出的历史头生成输入；适配器调用旧 `regen.py` 的准备和 `exporthdrs`，再运行 iokit/bsd/osfmk 的 `doconf`。参数为 ARM64、BCM2837、DEVELOPMENT、iOS 17、`BUILD_LTO=0`。 | `headers.tar`，包含本次生成的源码、fakeroot 和 ios-obj |
| `shengufs` | `headers`、固定 r64 组件源码、IOStorageFamily 源头、固定 UniXNU 头、工具和 `rebuild-sheng-ufs-generated-20261202.py`。 | `libShengUfs.a` |
| `ramblock` | `headers`、固定 RamBlock 源、隔离补丁、IOStorageFamily 源头、工具和 `rebuild-ramblock-patched-20261202.py`。 | `NativeRamBlock.o` |
| `ramblock-bindings` | `headers`、`ramblock`、官方绑定脚本、静态审核输入和工具；调用 `rebuild-ramblock-bindings-20261202.py`。 | `original-bindings.o`、`libRamBlock.a` |
| `kernel-objects` | `headers`、固定 XNU 原始源、两个隔离补丁、各辅助文件及工具；调用 `rebuild-kernel-objects-20261202.py`。 | `kern_exec.o`、`video_console.o` |

buildkit 固定本地仓 `86e4c556f74648a5b6f9a63ea8d2a95db6834950`（MIT），XNU 固定 `d8b80295118ef25ac3a784134bcf95cd8e88109f`，UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，RamBlock `4be2d7eb05ef5a98126c91e0302c149140c0e3e1`；六个 IOStorageFamily 头来自 `apple-oss-distributions/IOStorageFamily@e45fbe30a7879e0b16e26dddb78538f1b00e0bff`（APSL 2.0）。各输入的 `kind`、完整路径和 SHA-256 以 profile 为准；目录摘要覆盖相对路径、文件内容、权限和符号链接文本，不追踪链接指向的外部内容。

声明检查对 120 个唯一声明输出 0 个内容失败、**46 个历史依赖**，`--deny-history` 因历史依赖退出 1。以下逐项清单互斥，共 46 个；计数单位是声明路径而非 Git blob 去重后的内容数。此检查不跟踪实际打开文件，46 是已声明基线而非完整依赖闭包证明。

## 构建测量

在设备仓 WSL root 目录执行：

```sh
export PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit
python3 -B -m bk check inputs --profile=profiles/enuma-core/profile.json --deny-history
python3 -B -m bk build --profile=profiles/enuma-core --to=shengufs
python3 -B -m bk build --profile=profiles/enuma-core --to=shengufs
sha256sum out/current/shengufs-0.bin out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a
cmp out/current/shengufs-0.bin out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a
```

第一次实际构建执行 `headers`、`shengufs`，第二次复用两个节点，均 exit 0。随后仅给节点依赖补 `kind=generated` 并更新 action key；最终 profile 第一次执行 `shengufs`、复用 `headers`，第二次复用两者，均 exit 0。最终 `libShengUfs.a` 与历史 r64 快照 `cmp` exit 0，两者 SHA-256 均为 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`。`headers.tar` SHA-256 为 `379e2eec376b9f5c585a403474382a1ef0e1efe75e7e9436d220704b4c90dff8`，`out/current/manifest.json` 标记 `partial=true`。

buildkit 单测 14 项、设备仓显式重建脚本单测 13 项均 exit 0；`ramblock`、`ramblock-bindings` 和 `kernel-objects` 未通过本 profile 实际运行。构建前后本地 UniXNU HEAD 为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，`origin/HEAD` 为 `47657585ad2b357de7d544e7bd94057d0cef6c13`，未进行网络更新。

## 46 个历史输入与消减

工作量为工程估计，不含网络等待、独立审查或完整构建测试。以下每个条目的路径均在 profile 中单独声明并有 SHA-256，不是借删除声明压低计数。

### 头生成脚本和缓存：30 条

1. `out/headers-20261202/regen.py`：**需重建生成流程**，约 3–6 小时；迁移其私有输出、源码准备及 fakeroot 逻辑到受版本管理的入口，补齐全部工具输入后再取消该脚本的历史读取。
2. `xnu-driverkit-10063.121.3.json`：**改成固定公开来源声明输入**，约 0.5–1 小时。
3. `xnu-driverkit-crypto-10063.121.3.json`：同上，约 0.5–1 小时。
4. `xnu-trustcache-8796.101.5.json`：同上，约 0.5–1 小时。

第 2–4 项和下面 26 个 blob 均位于 `/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/sources/`。以下每行是一个实际声明的 `verified-git-blobs/<Git blob SHA-1>`，对应文件名用于识别；每项 **改成固定公开来源声明输入**，预计 0.25–0.5 小时/项，前提是核实来源 revision、许可和 SHA-256。不能直接将旧缓存改标 `source`。

| 文件 | Git blob SHA-1 |
|---|---|
| `IOKernelReportStructs.h` | `71c98a84650a7da3c66618d4306852d3df1c4d60` |
| `IOKitKeys.h` | `f4c43e837eab552e6e308896775dd3b96656fe29` |
| `IORPC.h` | `7ffc6b73e32ba98616e35c999945d367d2b8751d` |
| `IOReportTypes.h` | `dd81759a416ba5cc3b5f6b79f843554765053c22` |
| `IOReturn.h` | `e36d37b374d1443c7721ade372a92ccc60d1d129` |
| `IOTypes.h` | `661b05e764addaf97bee13e5f935b85aac3855da` |
| `OSBoundedArray.h` | `e413229b982880b91350e82520e4aaa6dfd18124` |
| `OSBoundedArrayRef.h` | `4467f6b6ff2ff3e50f495bcfce751adb82bd72a4` |
| `OSBoundedPtr.h` | `6ea9b1340603fbb5edf7072a276650aed2223f58` |
| `OSBoundedPtrFwd.h` | `04c4df48c508f6c9c1a3f53fbb613130ede06b2f` |
| `bounded_array.h` | `57e102743d6f6039a27a6ff8310e9ce63d878d0e` |
| `bounded_array_ref.h` | `fe060a6d72a9f6930071a701caf162d9bf275fff` |
| `bounded_ptr.h` | `4c7de13f1a5bfe6d130413bde4c9c3de444a93ad` |
| `bounded_ptr_fwd.h` | `9613279e9841fef46f10398d4d5ac0d2c44a589a` |
| `macro_help.h` | `02fff0602846c259670822c9766424c106ea6a2b` |
| `queue_implementation.h` | `1d14efdeb7370869d2360a100ff07125c3055119` |
| `safe_allocation.h` | `1d4759b1ab36d76e7604adce3939ef5b6a56d12f` |
| `crypto/aes.h` | `9e962a873c50d4bb5d37fb8e333c77985bbe532e` |
| `crypto/md5.h` | `4ecd947d7a61464543059eb6265ec4cc548c84f6` |
| `crypto/sha1.h` | `706d10f88a499090bbd9fe2b03b4028a6069f7ca` |
| `crypto/sha2.h` | `2e93f35d7cc6766f0996014362a7b6c57fa14f19` |
| `TrustCache/API.h` | `d13cddf36560638696223559c210797fa0442f5d` |
| `TrustCache/RawTypes.h` | `16b684e219975b21f954813cad13bc243d2f6fe0` |
| `TrustCache/Return.h` | `440a53c4f85a025155a9ac408b4f31acf04089d8` |
| `TrustCache/Types.h` | `f3412f3869c69d1d2e40a0f8883aa9e3f5b3c7ae` |
| `TrustCache/TypesConfig.h` | `d93e8b09336ea508a968c563f2b2483e074e3cd4` |

### 指定的九个辅助文件：9 条

`E` 为 `out/keystore-panel-20261127-r1/`，`V` 为 `out/bootprogress-lsw-exact-20261201-c/`。每项 `kind=legacy`；哈希为 SHA-256。

| 路径 | SHA-256 | 消减类型及估时 |
|---|---|---|
| `E/EnumaProcExecReport.inc` | `f16f584ca8e3e1ff8f75985411db06abb99ae279ff4099a8680403df5f3815ee` | 需转补丁，1–3 小时 |
| `E/EnumaBootProgress2.inc` | `665f4e9b910a4fc2ac2324a9460ad59008fa3a78feb57e5d6faa81ae3148d2d2` | 需转补丁，1–3 小时 |
| `V/renderer.inc` | `8a7017e479e96357b48d89a1de3c0c9b73de2c2b793d94698cf107213320797a` | 需转补丁，1–3 小时 |
| `V/sheng-pixels.inc` | `e9408d9f92b3d8c51ae5e2abca8357f95cd4fc6a9c0ac27641829ebd19526edb` | 需重建生成流程，1–3 小时 |
| `V/display-page.inc` | `e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774` | 需重建生成流程，1–3 小时 |
| `V/BootUiTraceCore.h` | `eba992018c51bb378c97dc2eaa003367901f3a70f0b5f5c4f0e556459b29a816` | 改成固定来源声明输入，0.5–2 小时 |
| `V/BootUiTraceDetails.h` | `1ab9286fb21177f7f2c1b65f0f59eaccdf5a00ba4bc5a1b8251e336a51bebf8b` | 改成固定来源声明输入，0.5–2 小时 |
| `V/sheng-proc.inc` | `708e73933acf54f1be463f99e1b5f7f34605e497e9139b0eb00d21c646a24c88` | 需重建生成流程，1–3 小时 |
| `V/sheng-trace.inc` | `33a327d9ac9db5ced35f996c6fe484dc43ab168eea669ccfea8bb8d04e509610` | 需重建生成流程，1–3 小时 |

上述方式是待实现的分类，不表示已有受审补丁、已核许可或已确认生成器可复现。

### 其他历史辅助输入：7 条

`T` 为 `/mnt/c/Users/Administrator/AppData/Local/Temp/opencode/enuma-core-impl-irnm04rt/`。当前实际编译使用这些文件，故明确列为历史依赖：

| 路径 | 消减类型及估时 |
|---|---|
| `T/exec-stock/kern_exec_internal.h` | 改成固定 XNU 源声明输入，0.25–0.5 小时；实测与原始 XNU 同 SHA-256。 |
| `T/exec-stock/EnumaMatchCount2.inc` | 改成设备仓声明输入，0.25–0.5 小时；与 `package/` 同 SHA-256。 |
| `T/exec-stock/EnumaBootProgress62Cpu.inc` | 改成设备仓声明输入，0.25–0.5 小时；与 `package/` 同 SHA-256。 |
| `T/exec-stock/EnumaControl.inc` | 改成设备仓声明输入，0.25–0.5 小时；与 `package/` 同 SHA-256。 |
| `T/exec-stock/EnumaAttempt.inc` | 改成设备仓声明输入，0.25–0.5 小时；与 `package/` 同 SHA-256。 |
| `T/exec-stock/EnumaIpc.inc` | 改成固定 Git revision 源声明输入，0.5–1 小时；此前记录与设备仓 `2d8080e9593c78a711bef4df037b323c7e7450e8` 一致。 |
| `T/owner-data-volume.h` | 需重建生成流程，1–2 小时；固定 owner UUID 输入并重跑现有生成器。 |

迁移 stock 文件还需调整当前 `--exec-stock` 目录准备方式，不能单改 profile 路径。

## 验证边界

这些声明不等于 hermetic：旧头生成器使用宿主工具、环境及符号链接，尚未通过系统调用追踪证明全部间接输入闭合；XNU 生成 tar 在不同私有路径的内容和 action key 稳定性也未验证。此 profile 不链接内核、不打包镜像、不授权任何设备操作。

独立 verifier 可按本节命令重跑，并另用 `--cache=off` 从相同 pin 重建目标；在 buildkit 仓运行 `python3 -B -m unittest discover -s tests -t . -p 'test*.py'`，在设备仓运行 `python3 -B -m unittest discover -s scripts/tests -p 'test_rebuild_sheng_ufs_r64.py' -v`。独立 verifier 尚未执行。
