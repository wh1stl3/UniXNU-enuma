# enuma core 输入基线（2026-12-02）

状态：`self-checked`；没有设备操作、完整内核或镜像构建。此 profile 复现历史候选，不是默认生产 recipe；现有启动链及并发补丁仍待 deep review。

以下 46 项为迁移前基线；30 项头输入与其余 16 项内核输入的处置及声明计数见文末。

## 节点和检查口径

`profiles/enuma-core/profile.json` 有五个节点，均使用 WSL root 环境：

| 节点 | 输入及命令 | 声明输出 |
|---|---|---|
| `headers` | 固定 XNU 源、arch/SoC/OS/device series、生成 fakeroot 所需源码、工具和下面列出的历史头生成输入；适配器调用旧 `regen.py` 的准备和 `exporthdrs`，再运行 iokit/bsd/osfmk 的 `doconf`。参数为 ARM64、BCM2837、DEVELOPMENT、iOS 17、`BUILD_LTO=0`。 | `headers.tar`，包含 source、fakeroot、ios-obj 的头，以及下游需要的 KASAN ignorelist |
| `shengufs` | `headers`、固定 r64 组件源码、IOStorageFamily 源头、固定 UniXNU 头、工具和 `rebuild-sheng-ufs-generated-20261202.py`。 | `libShengUfs.a` |
| `ramblock` | `headers`、固定 RamBlock 源、隔离补丁、IOStorageFamily 源头、工具和 `rebuild-ramblock-patched-20261202.py`。 | `NativeRamBlock.o` |
| `ramblock-bindings` | `headers`、`ramblock`、官方绑定脚本、静态审核输入和工具；调用 `rebuild-ramblock-bindings-20261202.py`。 | `original-bindings.o`、`libRamBlock.a` |
| `kernel-objects` | `headers`、固定 XNU 原始源、两个主源隔离补丁、辅助文件源码及其隔离补丁和生成器、工具；调用 `rebuild-kernel-objects-20261202.py`。 | `kern_exec.o`、`video_console.o` |

buildkit 固定本地仓 `86e4c556f74648a5b6f9a63ea8d2a95db6834950`（MIT），XNU 固定 `d8b80295118ef25ac3a784134bcf95cd8e88109f`，UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，RamBlock `4be2d7eb05ef5a98126c91e0302c149140c0e3e1`；六个 IOStorageFamily 头来自 `apple-oss-distributions/IOStorageFamily@e45fbe30a7879e0b16e26dddb78538f1b00e0bff`（APSL 2.0）。各输入的 `kind`、完整路径和 SHA-256 以 profile 为准；目录摘要覆盖相对路径、文件内容、权限和符号链接文本，不追踪链接指向的外部内容。

以上是当时的历史 pin；活动 buildkit 当前为 `1df977b297a368251b31d46f60a1b60fcf67faa0`，验证边界见[状态记录](build-refactor-status-20261202.md)。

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

## 头生成输入受控副本（2026-12-02）

状态 `self-checked`。30 个固定输入的声明路径为 `inputs/enuma-core-ext/` 下的相对路径；当时本地将其链接到 `out/enuma-core-ext/`，实体和链接均不入 Git。后续实体位置见文末迁移记录。准备器 `python3 -B scripts/prepare-enuma-core-ext-20261202.py` 从上面的旧路径复制、逐项检查 profile 的 SHA-256 和 26 个 Git blob SHA-1，拒绝覆盖已有的不同文件；它不联网、也不修改旧源。首次准备仍依赖所列旧缓存，并未证明这些来源可以在没有旧缓存时重建。

`headers` 适配器实际从新入口加载 `regen.py`，并在调用其 `prepare()` 前覆盖其旧缓存根目录。这里 `external` 也用于本地生成脚本以遵从该批输入的分类约定；脚本本身是本项目实验工作流产物，并非 Apple 组件。其 SHA-256 为 `080f19c3e013d33189b24300bad2b2a8261bace8573776e66700c36ed562f453`，来源是 `docs/build-headers-regen-20261202.md` 记录的本地头生成工作流。

以下清单和 blob 来源为本地缓存中记录的 `apple-oss-distributions/xnu` 标签：DriverKit 与 crypto 是 `xnu-10063.121.3`，TrustCache 是 `xnu-8796.101.5`。三份 JSON 是历史工作流缓存的 GitHub Contents 元数据，部分 `download_url` 已指向本地 blob，并非声称原始 API 响应逐字节未改；当前生成器不访问这些 URL。blob 的 SHA-1 已按 Git blob 规则重算并匹配清单，SHA-256 均匹配 profile；未独立认证远程标签到 blob 的关联。部分文件含 APSL 2.0 声明，未逐项确认所有文件的再分发许可，故三份清单及 26 个 Apple 头均不入 Git 或上传。

路径相对 `inputs/enuma-core-ext/`；每项完整 SHA-256：

| 文件 | SHA-256 | 来源 |
|---|---|---|
| `headers-20261202/regen.py` | `080f19c3e013d33189b24300bad2b2a8261bace8573776e66700c36ed562f453` | 本地头生成工作流 |
| `.cache/sources/xnu-driverkit-10063.121.3.json` | `2ccb2705ea689165d1bc93cfc5b08be705f0b0cd740bf44caf45416489fe7aa1` | DriverKit 缓存清单 |
| `.cache/sources/xnu-driverkit-crypto-10063.121.3.json` | `993573f2d25772d3200237e2755525b5e0c7b721294028546cafdf7e54a242e1` | crypto 缓存清单 |
| `.cache/sources/xnu-trustcache-8796.101.5.json` | `e2f64e0ab0110a4db00be63640017baaea7b20c191d6cbc672dd50db9f230a62` | TrustCache 缓存清单 |

其余路径均以 `.cache/sources/verified-git-blobs/` 为前缀；表中的来源名及上方版本对应清单的原始文件路径：

| Git blob 文件名 | SHA-256 | 来源文件 |
|---|---|---|
| `71c98a84650a7da3c66618d4306852d3df1c4d60` | `8dd82930c349cde7023a05281ffb4d76823f20617bc5c45e7733a5688bc3d02d` | DriverKit/IOKernelReportStructs.h |
| `f4c43e837eab552e6e308896775dd3b96656fe29` | `0b322a2b4d81de7346c121c66512828aa3e8a9d9c3a8bc910ab29f548020f958` | DriverKit/IOKitKeys.h |
| `7ffc6b73e32ba98616e35c999945d367d2b8751d` | `3463c83ffccead1f69c474d0d0ffcb5389cdcff923236d35600e31bcdbd229ce` | DriverKit/IORPC.h |
| `dd81759a416ba5cc3b5f6b79f843554765053c22` | `d6b1a66d6e5933416e025efada06367fe15e642b9120eb0c24c13196a76e705f` | DriverKit/IOReportTypes.h |
| `e36d37b374d1443c7721ade372a92ccc60d1d129` | `4767dd8a847d4b7dcff0b74c7a67013f0462f3ea6313e5a483f49fe046f93ab1` | DriverKit/IOReturn.h |
| `661b05e764addaf97bee13e5f935b85aac3855da` | `f79e7bf7b97a1afbcb9023a2bc97d4ec3a969182f0dc36d4b9ccc841196266ad` | DriverKit/IOTypes.h |
| `e413229b982880b91350e82520e4aaa6dfd18124` | `69c9ba2a35afe782a6de410698ff23d70c11a466b6278fd201153a9c0470f157` | DriverKit/OSBoundedArray.h |
| `4467f6b6ff2ff3e50f495bcfce751adb82bd72a4` | `d716a3328942cc179f58c92768e9358e9a90b5a31049a6f4a78ce1f96e0b4f62` | DriverKit/OSBoundedArrayRef.h |
| `6ea9b1340603fbb5edf7072a276650aed2223f58` | `9ac2ff2dd2700bde779b1eac359bc3ad252c1743b0b2a51bff8666c4601238df` | DriverKit/OSBoundedPtr.h |
| `04c4df48c508f6c9c1a3f53fbb613130ede06b2f` | `fa359f42f2ee59354d571fdf9901faaaff9ebd23a34a87386d1cfdd390c24db6` | DriverKit/OSBoundedPtrFwd.h |
| `57e102743d6f6039a27a6ff8310e9ce63d878d0e` | `2941818ae1b1456aed888f6cf420aadd7da7aca3b3c3506f34913b113cc60292` | DriverKit/bounded_array.h |
| `fe060a6d72a9f6930071a701caf162d9bf275fff` | `4354d784f1ebbd393d83df839d21def8329a34a9641d12ad4763843510c8d4e9` | DriverKit/bounded_array_ref.h |
| `4c7de13f1a5bfe6d130413bde4c9c3de444a93ad` | `29339515720513ba48414eae0869e80ae1d82bfec28d6b9692dc029d4e9f4255` | DriverKit/bounded_ptr.h |
| `9613279e9841fef46f10398d4d5ac0d2c44a589a` | `40c619ee9a64a23e6a7ba662c83348ab6d7b5cd1199a8a8271db43970491750f` | DriverKit/bounded_ptr_fwd.h |
| `02fff0602846c259670822c9766424c106ea6a2b` | `6bf35433d7fab3ea45dd0e19dd0998f59974bf87b2cf2b661be9d45ab3789d24` | DriverKit/macro_help.h |
| `1d14efdeb7370869d2360a100ff07125c3055119` | `c7b422e473562a7ecf5345bd4f739f7cfbfbcf4c7906fe7d6092675f4c12a5fd` | DriverKit/queue_implementation.h |
| `1d4759b1ab36d76e7604adce3939ef5b6a56d12f` | `24fd13492d10747f8b4f00a7cb5b8973fcf3e3aa780e8c4ce3bf3a4bbc897d7b` | DriverKit/safe_allocation.h |
| `9e962a873c50d4bb5d37fb8e333c77985bbe532e` | `e217855801b7232726d8e877bd74d07b626b0007193c697d7d976ed949dd6049` | DriverKit/crypto/aes.h |
| `4ecd947d7a61464543059eb6265ec4cc548c84f6` | `1f33a28ac6fb819ae949ac90d93652e1aa85d76cb149b7d264613d8eea981f1e` | DriverKit/crypto/md5.h |
| `706d10f88a499090bbd9fe2b03b4028a6069f7ca` | `d84151b54492a1988c68d9a220bd8eccdbc9040bc0498521bfafe90facc8f3ac` | DriverKit/crypto/sha1.h |
| `2e93f35d7cc6766f0996014362a7b6c57fa14f19` | `bf0d9f345cc763fe926d7b9394585df445df146d2f4bc1a844727c8033d2fb94` | DriverKit/crypto/sha2.h |
| `d13cddf36560638696223559c210797fa0442f5d` | `a8e2994a5b6ec61e3aaab6516d82041f629322a76bb4ee1339a172aaea14417a` | TrustCache/API.h |
| `16b684e219975b21f954813cad13bc243d2f6fe0` | `03e945ba48a3b3400012d42fc1b97fb70bc59835985c2921e8173369e40301bf` | TrustCache/RawTypes.h |
| `440a53c4f85a025155a9ac408b4f31acf04089d8` | `d15cae97bb0c7cfa690b6ffa71805c7aa0c774e7c0bd23095d6684f564674b44` | TrustCache/Return.h |
| `f3412f3869c69d1d2e40a0f8883aa9e3f5b3c7ae` | `68f179189fb0f5e37f6898c8a0daa80e44b4a05c5a7834e4ae68e05f1ef99c4a` | TrustCache/Types.h |
| `d93e8b09336ea508a968c563f2b2483e074e3cd4` | `bb46daeff6efe7a7bc701741cbc73690b3ee5036aeac7096cbf269b751f0d1d3` | TrustCache/TypesConfig.h |

WSL root 下的声明检查为 120 项、0 内容失败、16 个历史依赖；`--deny-history` 仍以 exit 1 拒绝。buildkit 按声明路径分类而不解析此链接；上述实体实际上在 `out/`，所以 46→16 是声明计数变化，不代表输入来源或整个构建闭包不再依赖历史。其余 16 项仍是上面的九个辅助文件与七个临时文件。

在新的隔离工作目录 `out/enuma-core-ext-verification-20261202/`，以 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B -m bk build --profile=../../profiles/enuma-core --to=shengufs --cache=off` 实际执行 `headers` 和 `shengufs`，未复用节点、exit 0。归档 SHA-256 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`，与旧归档 `cmp` exit 0。`strace -f -e trace=open,openat,openat2` 显示 30 个新入口均被打开，未发现旧生成器或旧 `.cache/sources/` 的打开调用；仅覆盖本次追踪范围，不等于完整输入闭包。此隔离目录避免替换仓根 `out/current`。准备器单测 7 项和 ShengUfs 重建单测 13 项 exit 0。构建前后 UniXNU HEAD 均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本地 `origin/main` 为 `47657585ad2b357de7d544e7bd94057d0cef6c13`，未更新网络。

## 内核对象辅助输入迁移（2026-12-02）

固定的旧目标 SHA-256 列于上面的九项表、profile 旧版和 `scripts/enuma-core-node-20261202.py` 的生成结果闸门。`package/` 或 `candidates/` 中同名文件只有哈希一致时才直接替代；不同的内容明确保留为从固定源重建的候选差异。

| 原历史文件 | 处置 |
|---|---|
| `EnumaProcExecReport.inc` | `package/` 副本不同（`12c24d55…`）；`enuma-core-exec-includes` 补丁重建历史值（`f16f584c…`）。 |
| `EnumaBootProgress2.inc` | `package/` 副本不同（`f67b60bd…`）；同一补丁及历史制表符重建（`665f4e9b…`）。 |
| `renderer.inc` | `candidates/bootprogress-20261125/` 副本不同（`266388ce…`）；`enuma-core-renderer` 补丁重建（`8a7017e4…`）。 |
| `sheng-pixels.inc` | 现有 `trace-stage.py` 从固定的 `BootProgress.c` 生成。 |
| `display-page.inc` | `candidates/bootprogress-display-events-20261126/` 副本不同（`f3f57d2c…`）；现有 `display_page()` 生成（`e42afdb7…`）。 |
| `BootUiTraceCore.h` | 现有 `trace-stage.py` 从固定的同名上游头截取生成。 |
| `BootUiTraceDetails.h` | 同上。 |
| `sheng-proc.inc` | 现有 `trace-stage.py` 从固定的 `BootProcessProbe.c` 生成。 |
| `sheng-trace.inc` | 现有 `trace-stage.py` 从固定的 `BootUiTraceProbe.c` 生成。 |
| `kern_exec_internal.h` | 固定 XNU `d8b80295118ef25ac3a784134bcf95cd8e88109f` 源文件，SHA-256 `d045528a…` 与旧文件相同。 |
| `EnumaMatchCount2.inc` | `package/` 同名文件 SHA-256 相同。 |
| `EnumaBootProgress62Cpu.inc` | `package/` 同名文件 SHA-256 相同。 |
| `EnumaControl.inc` | `package/` 同名文件 SHA-256 相同。 |
| `EnumaAttempt.inc` | `package/` 同名文件 SHA-256 相同。 |
| `EnumaIpc.inc` | 当前 `package/` 副本不同（`bb2e4707…`），同一 exec 补丁恢复旧版本（`df1a0d2b…`）；该值也等于仓库 `2d8080e9593c78a711bef4df037b323c7e7450e8` 的同名文件。 |
| `owner-data-volume.h` | 使用固定 UniXNU 官方生成器和候选三个 UUID 在私有工作目录生成；目标 SHA-256 `eb84a4f9…`。 |

五个上游源文件暂为本地受控外部输入，置于 `inputs/enuma-core-ext/sheng-21H461/`（当时实体位于忽略的 `out/enuma-core-ext/`），不入 Git。来源为 `UniXNU/UniXNU-sheng@da9fab96aea0b5dcdb3bef730b10397276514dac`：`BootProcessProbe.c` 为 BSD-2-Clause-Patent，`BootUiTraceProbe.c`、两个 `BootUiTrace*.h` 和 `BootProgress.c` 为 MIT；文件 SHA-256 见 profile，Git blob ID 见 `trace-stage.py`。`scripts/prepare-enuma-core-kernel-inputs-20261202.py` 从固定本地 Git 对象库准备，先校验 revision、Git blob SHA-1 和声明的 SHA-256，拒绝覆盖不匹配文件；已准备好后可脱离该对象库复用，不代表首次准备摆脱该历史来源。构建时对生成片段再核对历史 SHA-256。固定上游源与原始 `trace-stage.py` 的适配仅在私有目录应用隔离补丁，不改历史候选或默认 series。

WSL root 下 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B -m bk check inputs --profile=profiles/enuma-core/profile.json --deny-history` 为 125 个唯一声明、0 个内容错误、0 个按声明路径识别的历史依赖，exit 0（`self-checked`）。这仍是词法计数，不追踪实际文件打开；当时本地受控输入的实体位于 `out/`，头输入首次准备还依赖旧缓存，不能据此宣称整个构建闭包没有历史来源。

迁移前基线、仓库源码及补丁一类、控制台生成一类分别在 `out/enuma-core-deps-baseline-20261202/`、`out/enuma-core-deps-source-20261202/`、`out/enuma-core-deps-generated-20261202/` 以 `--to=kernel-objects --cache=off` 执行，均实际运行 `headers` 与 `kernel-objects`、exit 0。三个 `kern_exec.o` SHA-256 均为 `f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de`，三个 `video_console.o` 均为 `9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a`。**中间 `headers.tar` 不同**：基线与源码类 SHA-256 分别为 `3862e715d9522219f209425e48fed32ca548c976520e387b58fc85d639f91152` 和 `d36245a475100c2581fefa6d39f722a113bee9d414094eeb3ac440506cb3b4d4`；两者均有 7173 个成员，首个成员 `source` 的 mtime 不同。未逐项比较 tar 内容，不能把全部差异归因于时间戳。结果均为 `self-checked`，不代表独立复核。

最终 profile 另在新目录 `out/enuma-core-deps-final-20261202/` 以同一命令无缓存执行了 `headers` 和 `kernel-objects`，exit 0；两个最终对象分别与基线 `cmp` exit 0，SHA-256 与上一段相同。最终 `headers.tar` SHA-256 为 `ce9238a4f015218da53b878f25a60a3a14a88f7c2f32d87432ffa31ba616164b`，不是基线归档。新增输入及生成器单测 11 项、原头输入单测 7 项、重建脚本单测 13 项和 buildkit 单测 14 项 exit 0；两种本地输入准备器重复执行 exit 0。构建前后 UniXNU HEAD 均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本地 `origin/HEAD` 为 `47657585ad2b357de7d544e7bd94057d0cef6c13`；没有联网刷新。没有执行内核链接、打包或设备操作。

独立 verifier 应在 WSL root 下重新准备两类输入，运行上述 `--deny-history` 检查和 `python3 -B -m unittest discover -s scripts/tests -p 'test_enuma_core_kernel_inputs.py' -v`，并在新目录运行 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B -m bk build --profile=../../profiles/enuma-core --to=kernel-objects --cache=off`，对 `out/current/kernel-objects-{0,1}.bin` 与上述基线逐个 `cmp`。独立 verifier 与启动链/并发内容的 deep review 均尚未执行；此记录不授权部署。

## 仓外实体与归档时间归一化（2026-12-02）

按本轮对这组输入的明确授权，将原 `out/enuma-core-ext/` 的 35 个文件整体移至 `D:/Code/PortingiOS/enuma/external/enuma-core-ext/`；逐文件 SHA-256 在移动前后相同。`inputs/enuma-core-ext` 现以 `../../external/enuma-core-ext` 指向该仓外实体。原 `out/enuma-core-ext/` 已不存在；两个准备器改用新位置并重复运行各两次，均 exit 0。设备仓 `.gitignore` 排除链接与仓内同名目录；仓外 `external/.gitignore` 提供通配排除规则，该目录目前不在 Git 仓库中，此文件也不属于本次 Git 提交。

实际 `--deny-history` 为 125 个唯一声明、0 内容错误、0 条历史声明，exit 0。另解析这 125 条声明的顶层真实路径，0 条位于任何 `out` 路径中，其中 35 条位于上述仓外实体；该检查不追踪目录内链接或构建时的间接读取。保留的历史准备源和构建产物仍在其他 `out/` 路径，例如 `out/headers-20261202/regen.py`，未修改快照；首次准备仍依赖旧来源，不能声称完整构建闭包无历史依赖。

`headers` 归档各成员的 mtime、uid、gid 归零，所有者名称置空；Python `tarfile` 的目录遍历按名称排序，source 仍排除 `.git`。归一化前最终归档 SHA-256 为 `ce9238a4f015218da53b878f25a60a3a14a88f7c2f32d87432ffa31ba616164b`。从本次第一次构建的同一生成树连续归档两次，两个 `sha256sum` 均为 `e785d74e9c4896e3c26fb252df0777be265f261cd7b39197ef92ce6c87d532bb`，且与第一次构建归档 `cmp` 相同。不同 mtime 的小样本归档单测也相同。

**独立头生成仍不满足归档哈希相等**：在两个新目录分别无缓存生成的 tar 为 `e785d74e9c4896e3c26fb252df0777be265f261cd7b39197ef92ce6c87d532bb` 和 `82a86a86b44db9c2dda660c56b68a2b801c5cd51f3739513b4f876bde43c63af`。两者均有 7,173 个同名成员，所有 mtime、所有者元数据相同，但 36 个成员内容不同；第一个是 `build/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/Makefile`。历史归档比较显示这些差异还包括私有构建路径和宿主工具二进制。仅归一化 tar 元数据不消除这些内容差异；跨独立头生成的可复现性尚未闭合。

第一次在 `out/enuma-core-outside-normalize-20261202-r1/` 运行 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B -m bk build --profile=../../profiles/enuma-core --to=kernel-objects --cache=off`，执行 `headers` 和 `kernel-objects`，无复用、exit 0。两个对象与 `out/enuma-core-deps-baseline-20261202/out/current/` 对应对象 `cmp` 相同：`kern_exec.o` SHA-256 `f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de`，`video_console.o` SHA-256 `9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a`。第二次在同级 `out/enuma-core-outside-normalize-20261202-r2/` 执行 `--to=headers --cache=off`，执行 `headers`、无复用、exit 0。两类准备器、头输入与内核输入单测均为 `self-checked`。

构建前后固定 UniXNU HEAD 均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；两次网络查询上游 HEAD 均为 `137740473de6ce9026484f69eb3c5d1703cf77ee`，未更新基座。未接设备；独立 verifier 尚未复跑。

## 头归档过滤与独立生成（2026-12-02）

状态 `self-checked`。归档只保留 `.h`、`.hpp`、`.hh`、`.hxx`、`.inc`、`.inl`、`.ipp`、`.tcc` 文件及同名符号链接、目录结构；排除 `.git`、`build/ios-obj/SETUP` 和 `cscope.genhdrs`，以及 Makefile、`.d`、`.o` 和其他非头文件。`ios-obj` 的生成头仍按原路径保留。唯一非头文件例外是三个编译节点共用的 `build/ios-obj/san/kasan-blacklist-arm64`：归档前将其中 `src:` 的生成源码根换成 `/__enuma_xnu_source__`，解包时沿用已有逻辑换回实际解包源码根；36 个 `src:` 路径均保留。各目录遍历按名称排序，归档成员 mtime、uid、gid 为 0，用户名和组名为空。

首次过滤构建在 `video_console.c:111` 失败，因该编译单元以 `#include "iso_font.c"` 引用非头文件。当前固定生成树中的此文件与固定 XNU 源的 `osfmk/console/iso_font.c` 字节相同，SHA-256 `48e6340485eaeb2c2a283927f374a511d5e016de69e6ef87377f35fab7370500`。现由 `kernel-objects` 节点直接从已声明的固定源码复制到解包工作树，并在 profile 中单独 pin；不将其加入头归档。此限定不推断其他配置的全部文本包含依赖。

在 `out/enuma-core-headers-filter-20261202-r1/` 运行 `bk build --profile=../../profiles/enuma-core --to=kernel-objects --cache=off`，在同级 `...-r2/` 运行 `--to=headers --cache=off`，各自独立生成、均未复用节点。两份 tar 均为 36,526,080 B，SHA-256 **`7b2201d7577aa638aa94c7ad35b81d5fea2e501f5f863e6592dbc3c2d1a231ed`**，逐字节相同。3,723 个成员含 580 个目录、3,142 个头（3,139 `.h`、2 `.inc`、1 `.hpp`，计入 8 个符号链接）和一个 KASAN ignorelist。按 `candidates/shengufs-r64-source-20261129/input-pins.json` 对照，原 345 个 ios-obj 头全部存在、路径和 SHA-256 均匹配；3,142 个保留的头与此前未过滤归档逐项内容及链接目标相同。扫描所有普通头内容中的 `/mnt/d/Code/PortingiOS/`、`/root/enuma-step10/`、`headers-work` 未见命中，不需对这些头做路径归一化；这不是对任意路径字符串的穷尽性检查。

`kern_exec.o` 为 607,816 B，SHA-256 `f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de`；`video_console.o` 为 471,984 B，SHA-256 `9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a`。另以第一份归档直接运行其余节点，`libShengUfs.a` 为 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`，`NativeRamBlock.o` 为 `6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a`，bindings 为 `de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603`，`libRamBlock.a` 为 `6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395`，均匹配对应脚本 pin。首次直接调用 ShengUfs 时使用相对 `--output`，现有映射使用相对路径而编译器使用绝对路径，导致归档得到 `d7b0e3854282dfa961a45cfd52c8d050a76d2080a71bd044f29420a3731478b2` 并被 pin 拒绝；换新的绝对输出路径后得到上述匹配值，原失败输出保留。

头输入、内核输入和重建脚本单测分别为 11、11、13 项，均 exit 0。`bk check inputs --deny-history` 检查 126 个唯一声明、0 失败、0 个按声明路径识别的历史依赖，exit 0；这仍不等于整个构建闭包无历史来源。

独立 verifier 可在 WSL root 从两个全新目录复跑（目录不得已有 `out/current`），并运行以下成员及对象检查：

```sh
DEVICE=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
RUN1="$DEVICE/out/enuma-core-headers-verifier-20261202-r1"
RUN2="$DEVICE/out/enuma-core-headers-verifier-20261202-r2"
mkdir "$RUN1" "$RUN2"
(cd "$RUN1" && PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B -m bk build --profile="$DEVICE/profiles/enuma-core" --to=kernel-objects --cache=off)
(cd "$RUN2" && PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B -m bk build --profile="$DEVICE/profiles/enuma-core" --to=headers --cache=off)
python3 -B - "$DEVICE" "$RUN1/out/current" "$RUN2/out/current" <<'PY'
import hashlib, json, pathlib, sys, tarfile
device, first, second = map(pathlib.Path, sys.argv[1:])
sha = lambda data: hashlib.sha256(data).hexdigest()
a, b = (first / "headers-0.bin").read_bytes(), (second / "headers-0.bin").read_bytes()
assert a == b and sha(a) == "7b2201d7577aa638aa94c7ad35b81d5fea2e501f5f863e6592dbc3c2d1a231ed"
for name, expected in (("kernel-objects-0.bin", "f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de"),
                       ("kernel-objects-1.bin", "9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a")):
    assert sha((first / name).read_bytes()) == expected
prefix = "/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/build/xnu/ios-obj/"
pins = json.loads((device / "candidates/shengufs-r64-source-20261129/input-pins.json").read_text())
needed = [item for item in pins["dependencies"] if item.get("path", "").startswith(prefix) and item["path"].endswith(".h")]
suffixes = {".h", ".hpp", ".hh", ".hxx", ".inc", ".inl", ".ipp", ".tcc"}
with tarfile.open(first / "headers-0.bin") as archive:
    members = archive.getmembers()
    headers = [m for m in members if not m.isdir() and pathlib.PurePosixPath(m.name).suffix.lower() in suffixes]
    other = [m.name for m in members if not m.isdir() and m not in headers]
    assert len(headers) == 3142 and other == ["build/ios-obj/san/kasan-blacklist-arm64"]
    assert all((m.mtime, m.uid, m.gid, m.uname, m.gname) == (0, 0, 0, "", "") for m in members)
    assert len(needed) == 345
    for item in needed:
        member = archive.getmember("build/ios-obj/" + item["path"][len(prefix):])
        assert sha(archive.extractfile(member).read()) == item["sha256"], member.name
print("tar equality, 3142 headers, 345 pinned headers and both objects: self-check complete")
PY
cd "$DEVICE"
python3 -B -m unittest discover -s scripts/tests -p 'test_enuma_core_header_inputs.py' -v
PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 -B -m bk check inputs --profile=profiles/enuma-core/profile.json --deny-history
```

固定 UniXNU HEAD 在构建前后均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，远程 HEAD 均为 `137740473de6ce9026484f69eb3c5d1703cf77ee`；未更新基座、未修改快照、未接设备。独立 verifier 尚未复跑；既有启动链和并发补丁的 deep review 不因本次归档改动而完成。

## WSL 三轮无缓存重建（2026-12-05）

本次使用 buildkit `df4682173d687f517e044175ec01008fb12c7408`。`python3` 在本次 WSL PATH 解析到 `/usr/local/bin/python3`（3.11.18，SHA-256 `c5f068f0e33aa5ef0d8b2fccdc8cb91c78484ea15887937bd8c7b4585c3484a1`），而 profile 另声明的 `/usr/bin/python3` 是 3.10.12；buildkit 将实际执行的解释器摘要计入 action key，但 profile 并未单独 pin `/usr/local/bin/python3`。

三轮分别对 `shengufs`、`ramblock-bindings`、`kernel-objects` 在独立工作目录以 `--cache=off` 构建，共九次，均 exit 0、`reused=[]`；各轮的每个头归档均重新生成。结果在 `out/enuma-core-git-pin-20261205-xQ61AISd/r{1,2,3}-<target>/out/current/`，下表每行的 SHA-256 在三轮均相同；`headers.tar` 在九次构建中均为该值。与本文和 [状态记录](build-refactor-status-20261202.md#core-产物已验证) 的旧摘要对照，全部分类为**相同**，没有「等价但字节不同」或「实质不同」项：

| 产物 | 第 1、2、3 轮共同 SHA-256 |
|---|---|
| `headers.tar` | `7b2201d7577aa638aa94c7ad35b81d5fea2e501f5f863e6592dbc3c2d1a231ed` |
| `libShengUfs.a` | `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89` |
| `NativeRamBlock.o` | `6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a` |
| `original-bindings.o` | `de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603` |
| `libRamBlock.a` | `6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395` |
| `kern_exec.o` | `f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de` |
| `video_console.o` | `9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a` |

五项指定产物的第一轮结果还与旧实物逐字节 `cmp`，均 exit 0；后两轮与第一轮的摘要一致。

`bk check inputs --deny-history` 为 126 个唯一声明、0 失败、0 个按声明路径识别的历史依赖；`delivery --fixture=two-rounds`、`reuse --fixture=two-boards-one-pin`、`cache --cases=warm-hit,leaf-change,corrupt-hit,clear-rebuild` 均 exit 0。后三项是 fixture 检查，不证明真实完整候选满足同一验收。以上构建与检查均为 `self-checked`，独立 verifier 尚未复跑。构建前后 UniXNU HEAD 均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，远程 HEAD 均为 `f383c9fad229bee0e9b2161fd05c6eaf78bc858e`；未更新固定基座。

独立 verifier 可在 WSL root 下执行：

```sh
set -eu
DEVICE=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
export PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit
BK=/usr/local/bin/python3
"$BK" -B -m bk check inputs --profile="$DEVICE/profiles/enuma-core/profile.json" --deny-history
"$BK" -B -m bk check delivery --fixture=two-rounds
"$BK" -B -m bk check reuse --fixture=two-boards-one-pin
"$BK" -B -m bk check cache --cases=warm-hit,leaf-change,corrupt-hit,clear-rebuild
RUN=$(mktemp -d "$DEVICE/out/enuma-core-git-pin-verifier-XXXXXXXX")
for round in 1 2 3; do
  for target in shengufs ramblock-bindings kernel-objects; do
    dir="$RUN/r$round-$target"
    mkdir "$dir"
    (cd "$dir" && "$BK" -B -m bk build --profile="$DEVICE/profiles/enuma-core" --to="$target" --cache=off)
    sha256sum "$dir"/out/current/*.bin
  done
done
```

## 阶段 0 双目录复跑命令（2026-12-07）

以下命令在两个新工作目录复跑六对象比较；MIG 源和 `alternate_debugger` 来自各自本次生成树，未读取历史对象：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
export PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit
BK=/usr/local/bin/python3
cd "$D"
"$BK" -B - "$D" <<'PY'
import importlib.util, json, os, pathlib, subprocess, sys, tempfile
from unittest import mock
from bk.pipeline import build_nodes, node_environment

d = pathlib.Path(sys.argv[1])
profile = d / "profiles/enuma/profile.json"
config = json.loads(profile.read_text())
environment = json.loads((d / "profiles/enuma/environment.json").read_text())
names = ["vm-unix-object", "ipc-object", "mach-msg-object", "iokit-bsd-init-object"]
config["nodes"]["selection"] = {
    "command": [sys.executable, "-c", "import pathlib,sys;pathlib.Path(sys.argv[1]).write_bytes(b'ok')", "{out}/complete"],
    "inputs": [{"node": name, "kind": "generated"} for name in names],
    "outputs": ["{out}/complete"],
}
spec = importlib.util.spec_from_file_location("enuma_xnu", d / "profiles/enuma/xnu-objects.py")
xnu = importlib.util.module_from_spec(spec)
spec.loader.exec_module(xnu)
root = pathlib.Path(tempfile.mkdtemp(prefix="stage0-objects-verifier-", dir=d / "out"))
print("comparison root:", root, flush=True)
rounds = []
for side in ("a", "b"):
    run = root / side
    run.mkdir()
    work = run / "work"
    done, executed, _ = build_nodes(profile, config, work, run / "cache",
                                     to="selection", cache_enabled=False, environment=environment)
    print(side, "executed:", executed, flush=True)
    tar = done["headers"][0]
    tree = tar.parent / "headers-work/tree"
    obj = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT"
    assert (obj / "mach/mach_vm_server.c").is_file()
    parent, _ = node_environment(work, d, "headers", [], tar.parent, environment)
    with mock.patch.dict(os.environ, parent, clear=True):
        menv = xnu.make_environment(tree)
    menv.update(SOURCE=str(tree / ".cache/xnu-work/osfmk") + "/",
                RELATIVE_SOURCE_PATH="./osfmk", TARGET=str(obj) + "/")
    command = ["/usr/bin/make", "-j8", "-f", str(obj / "Makefile"),
               "mach_vm_server.o", "alternate_debugger.o", *xnu.make_arguments(tree)]
    subprocess.run(command, cwd=obj, env=menv, check=True)
    paths = {name: done[name][0] for name in names}
    paths.update({"mach_vm_server.o": obj / "mach_vm_server.o",
                  "alternate_debugger.o": obj / "alternate_debugger.o"})
    stripped = {}
    for name, path in paths.items():
        target = run / (name + ".stripped.o")
        subprocess.run(["/usr/bin/llvm-objcopy", "--strip-debug", str(path), str(target)], check=True)
        stripped[name] = target
    rounds.append((paths, stripped))
for name in rounds[0][0]:
    assert rounds[0][0][name].read_bytes() == rounds[1][0][name].read_bytes(), name + " raw"
    assert rounds[0][1][name].read_bytes() == rounds[1][1][name].read_bytes(), name + " stripped"
    print(name, "raw and stripped identical")
PY
```

## WSL 工具摘要更新（2026-12-05）

core profile 的主机工具 SHA-256 固定当前 WSL 环境的实际文件；环境升级后若文件变化，输入门禁会失败，须核对工具后逐项更新 pin。本次 `/usr/bin/git --version` 为 `git version 2.34.1`，SHA-256 由 `07997209f4513fdee3e1eb151b1c37d56cfe37f9915d331ec37d688c6b9d3ce9` 更新为 `458b56843576f70acf9c846d54098fdb64979a45b51921e952bcb38b8c8f013b`；`python3`、`make`、`cmake`、`ninja`、`unifdef`、`llvm-ar`、`llvm-cxxfilt`、`patch` 的实际摘要仍与 profile 一致。以上为 `self-checked`。

2026-12-09 完整 enuma profile 的 `/usr/bin/python3` 3.10.12 实际 SHA-256 已从旧 pin `a2f33a6e006989270f4340528eb61f8f97366e00a5d1b602ac8672ea44fc56ae` 变为 `badbe6a9bedb0a7c3ac0effa50119a7b55c20437fb921c67f871052f5d6467b9`；按字节 pin 的解释器与 Git 一样会在环境变化时触发输入拒绝，须先核对实际路径、版本和摘要，再更新受影响 profile。构建节点默认 PATH 中的 `python3` 是 `/usr/local/bin/python3` 3.11.18，bootimg 打包器内部固定 PATH 则使用 `/usr/bin/python3`；两者不能视为同一个解释器。以上为 `self-checked`。

## 阶段 0：路径、归档和双目录比较（2026-12-07）

本节为 `self-checked`，未接设备；独立 verifier 尚未复跑。构建使用设备仓 `26feea0dc9194105a84f7227905b6c05583d55d3` 加本轮工作树、XNU `d8b80295118ef25ac3a784134bcf95cd8e88109f`、UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；构建开始时 UniXNU 上游 HEAD 为 `f383c9fad229bee0e9b2161fd05c6eaf78bc858e`，最终检查为 `3014db88f04d6a4c8cb58220264a900eb068f51a`；本地固定基座未变。buildkit 是 `df4682173d687f517e044175ec01008fb12c7408` 加主控提供的未提交改动；`bk/pipeline.py` SHA-256 `81c4cd9fd749225c1c75262dc3d1a33bd8445bca9914b0319127fb7d41e9ad98`，`bk/cli.py` 为 `6fce368bce4c607c74332e89487cda4fc663a0d1b58175b074f8feb9e23d939c`，`bk/checks.py` 为 `0cd942ffd573e678c569e830ef89c65d126fab3f2b5b925ce3284691fbd5288b`。clang 24 的 SHA-256 为 `ef33ad671b357e1542747fd6776e32c36b01c8ad08aa29fe9f95ff7804cca8f0`；两侧均使用 LLVM 14 的 `/usr/bin/llvm-objcopy`，SHA-256 `b130d3059c778edbbdbc8933ccb55a35096f1419606ddde8f179a556c4530384`。

构建时显式传入 `profiles/enuma/environment.json`，由 buildkit 生成唯一的 `GIT_CONFIG_GLOBAL`；本板包装器继承它，配置 `ZERO_AR_DATE=1`。本板 core 和独立对象以实际临时工作根映射到 `/__enuma_build__`，并传入 `-fdebug-compilation-dir=/__enuma_build__`；XNU 基础对象另保留 `/__enuma_xnu_source__` 的源码宏映射。core 输出使用本轮三次实测相同的摘要作门禁，单独重建脚本的历史默认摘要门禁未关闭。已有 `llvm-ar` 调用继续使用 `D` 模式。

在 `out/stage0-compare-final2-20261207-0p02yzhv/{a,b}`，以同一 enuma profile 的 `headers`、`vm-unix-object`、`ipc-object`、`mach-msg-object`、`iokit-bsd-init-object` 节点分别构建两次，缓存关闭。比较驱动只增加依赖这四个节点的合成终点，不更改真实节点；两次实际执行节点及终点均 exit 0。每侧另在该轮 `headers` 生成的私有 XNU 树中调用同一 XNU make 规则构建 `mach_vm_server.o` 和 `alternate_debugger.o`，各 exit 0；前者来自该轮 MIG 生成源，后者源代码直接使用 `__FILE__`，对象中有 `/__enuma_xnu_source__/osfmk/arm64/alternate_debugger.c`。这两个对象是直接从生成树编译的自检，并非 `headers.tar` 的声明输出。

| 对象 | 大小（字节，两侧相同） | 两侧原始 SHA-256 | 两侧 `--strip-debug` SHA-256 |
|---|---:|---|---|
| `vm_unix.o` | 381992 | `d4e51efb095ec9eed7ba0f20bbede52c6077799a5c95682ba645182216f37c6f` | `2c5ff5ac940bef141e94611cf44dba3b0ec75f21cdd0a13f21ac5fc524dc9979` |
| `ipc_kmsg.o` | 310304 | `249f12994e4685d2893cf9d114efa43ccfe16a6bd5658fd8cdde16bd81bc376e` | `0ffcd62164f48151de4253b52fb2f395024c0f901188a0644bbd75c5619fe993` |
| `mach_msg.o` | 103536 | `a999caa123f3ce7fb9c7702b93c1b1d71dea318619e523cf3b8e8abd60a50891` | `557f59978cb5d49d0bb28ccb8f3b75a827ec95c7d6ad15c388014df2693dcd3f` |
| `IOKitBSDInit.cpo` | 322984 | `fd4e11ff4271bdd731a9d7f40bf7d76d998599f5095778c1fd07a1d650606da4` | `2e52ca1d743b32ab546ef78bdd8ce60d7de41df5339be975d8de4ddd288099e7` |
| `mach_vm_server.o` | 141496 | `e962be9915edf846c68fd54fe80f1201c73783cbc3aec83daf07160b72426f99` | `6942fa9ab49740232129dc7e98b467c498a3706e05edaafe15fc826ff3c4b11d` |
| `alternate_debugger.o` | 20464 | `dc85f687df4c88b94296afae15613cbb866bb99e7bba7e7c8d379a8803a93a21` | `404aa266a0eb168be0e403a5f64f812a7def583bac6b47f001528e9f2186fc6c` |

六对原始对象和剥离副本均逐字节相同，无 section 差异或白名单例外。比较只作用于副本，没有改动原对象。

在 `out/stage0-core-final2-20261207-m2l_6a7v/r{1,2,3}`，三轮各以 buildkit `build_nodes` 添加只依赖 `shengufs`、`ramblock-bindings`、`kernel-objects` 的合成终点，缓存关闭；每轮实际执行 `headers`、`shengufs`、`ramblock`、`ramblock-bindings`、`kernel-objects` 和终点，均 exit 0，不调用 CLI 交付。三轮摘要相同：

| 产物 | 本轮 SHA-256 | 与 2026-12-05 基线 |
|---|---|---|
| `headers.tar` | `e42358b2f03d3807dcb59b1b2dfa05991c24d1e6d55f0bcdc3f62fbc100276cc` | 不同；先前 MIG 头扩展已改变 |
| `libShengUfs.a` | `17b1d5727340b3bbd71f1928f906bc67afe184cc2275ea82662a8a18b5c15cdd` | 不同 |
| `NativeRamBlock.o` | `01524ff5137e46a0df72dc0b70870698ecda304d5d76b9828cef68103cbdd38d` | 不同 |
| `original-bindings.o` | `de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603` | 相同 |
| `libRamBlock.a` | `34f6e62271a7ebda671468b9b59c9286ae086b6738a25be2f5eb7b41d94fde70` | 不同 |
| `kern_exec.o` | `f406ff0ff0aadd1d7df3505ec5e4147701f03ff27d549e9a38d08802194014f2` | 不同 |
| `video_console.o` | `597851b06cb9333bfc70d1f09e3d8a670582e8db7faa952f665a21343d7d2f58` | 不同 |

两归档的整个字节、成员名称、顺序和成员内容在三轮中均相同：`libShengUfs.a` 为 `NativeUfs.o`；`libRamBlock.a` 为 `original-bindings.o`、`NativeRamBlock.o`。新旧产物不同不自动证明行为等价。另一次无缓存运行执行了 `headers`、`store-ufs`、`store-ramblock`、`keystore` 和 `arkv-objects`；`cc-kext` 与 `firehose` 独立节点也各构建一次，均为 `self-checked`。

四项检查的退出码均为 0：core `inputs --deny-history`（126 个唯一声明、0 错误、0 个按路径识别的历史依赖）、`delivery --fixture=two-rounds`、`reuse --fixture=two-boards-one-pin`、`cache --cases=warm-hit,leaf-change,corrupt-hit,clear-rebuild`；后三项为 fixture。受影响单测 96 项 exit 0。

**尚未完成的第一处接线缺口**：只读 UniXNU 的 `scripts/unixnu/kernel.py:102` 会覆盖 `CCC_OVERRIDE_OPTIONS`，而完整 `enuma-full` 的 `build-firehose.sh:34` 和 `linux/prepare-xnu.py:123` 直接调用编译器。`XNU_EXTRA_CFLAGS` 已接入 full 的 XNU make，但不能据此声称上述独立库收到相同 flags；full 定义、最终链接和预链接均未构建或比较。本轮没有修改交付物的 `LC_UUID`，也没有最终内核的 UUID 字段比较；其仅比较副本可归零的规则仍以 [等价判据](build-equivalence-criteria-20261207.md) 为准。

独立 verifier 可在 WSL root 运行以下四项检查，再按相同输入与环境从全新目录重建三轮 core；不要把保留的 `out/` 产物当构建输入：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
export PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit
BK=/usr/local/bin/python3
"$BK" -B -m bk check inputs --profile="$D/profiles/enuma-core/profile.json" --deny-history
"$BK" -B -m bk check delivery --fixture=two-rounds
"$BK" -B -m bk check reuse --fixture=two-boards-one-pin
"$BK" -B -m bk check cache --cases=warm-hit,leaf-change,corrupt-hit,clear-rebuild
RUN=$(mktemp -d "$D/out/stage0-verifier-XXXXXXXX")
for round in 1 2 3; do
  for target in shengufs ramblock-bindings kernel-objects; do
    dir="$RUN/r$round-$target"
    mkdir "$dir"
    (cd "$dir" && "$BK" -B -m bk build --profile="$D/profiles/enuma-core" --to="$target" --cache=off --environment="$D/profiles/enuma/environment.json")
    sha256sum "$dir"/out/current/*.bin
  done
done
```

## 阶段 1：声明输入隔离尝试（2026-12-07）

状态 `self-checked`，未完成；未接设备、未创建 claim、未 push。阶段 0 提交为 `a08b7e7955c391d415bfee0eb6cc62259ca140e8`，提交后 `porting-record.py check --device ../enuma/UniXNU-enuma --base origin/main` exit 0，检查 66 个区域。

WSL 无 `bwrap`；`unshare --map-root-user --mount` 可创建命名空间并挂载 tmpfs，`chroot` 也可用。但 user namespace 的 root 无法穿过仅属主可访问的 `/home/wh1stl3`；测试性包装器因此使用 WSL root 的私有 mount 和 network 命名空间，进入 chroot 后移除全部 capability。`scripts/enuma-sandbox-20261207.py` 只挂节点声明的路径、生成输入、节点私有输出及 buildkit 生成的 Git 配置；目录声明中的内容仍整体可见。`profiles/enuma/sandbox-runtime.json` 显式补充运行时并遮蔽 Python `site-packages`，未挂整个 `/usr` 或 `/lib`。缓存复用已关闭；这个包装器没有接入默认 profile。

原 `profiles/enuma/profile.json` 的 `headers` 节点声明了 Python 可执行文件，但没有声明 ELF 加载器 `/lib64/ld-linux-x86-64.so.2`；不补充时在启动解释器处报 `ENOENT`。`ldd /usr/local/bin/python3` 还列出 `/lib/x86_64-linux-gnu/` 下的 `libpthread.so.0`、`libdl.so.2`、`libutil.so.1`、`librt.so.1`、`libm.so.6` 和 `libc.so.6`；Python `sys.path` 包含 `/home/wh1stl3/.local/opt/python3.11/lib/python3.11`。这些原 profile 未声明的运行时被分别 pin 到上述补充声明中，不代表其余输入闭合。第一次补充后还发现沙盒投影不能压平解释器符号链接：平铺会使 Python 找不到标准库；现保留解释器别名并投影其真实文件。

选取 `keystore`、`store-ramblock`、`iokit-bsd-init-object`、`ipc-object`、`mach-msg-object` 和 `vm-unix-object` 时，前置 `headers` 实际进入 `inputs/enuma-core-ext/headers-20261202/regen.py:29`，在复制已声明的 `UniXNU/scripts/add-gpu-plugin-data.py` 到私有输出时返回 `EPERM`。源和目标在 DrvFS 的 `stat` 均显示 UID/GID `1000:1000`；节点已清除 capability，具体失败 syscall 尚未追踪。这不是预期的「缺少声明输入」失败，因此停止而未绕过访问拒绝。当前对象编译成功 0、失败 0、未开始；一个前置节点失败，尚未定义或构建要求的 30–50 对象子集，也没有进行第二轮同等构建。随后仅关闭未验证的缓存选项并修正测试，最终包装器未再次运行真实构建。

`python3 -B -m unittest discover -s scripts/tests -p test_enuma_sandbox_20261207.py -v` 在 WSL root 执行 4 项、exit 0；合成 fixture 检查未声明文件不可见、声明文件不可写、遮蔽目录不可见、私有输出可写及解释器别名。没有证明全部节点、运行时依赖或缓存闭包；独立 verifier 尚未复跑。

解决上述输出权限阻塞后，再定义覆盖 MIG 生成对象、C++、`__FILE__`、keystore 和 RamBlock 的 30–50 对象子集，并在完全相同的声明下无缓存构建两次。独立 verifier 应先重跑上述单测，再复跑实际选定的最终隔离构建；当前没有成功的完整子集构建命令可交付。

## 阶段 1：ext4 隔离子集（2026-12-07）

状态 `self-checked`；本节更新上一节的未完成状态，未接设备、未创建 claim、未提交或 push。`strace` 配合 `setpriv --bounding-set=-all` 复现了旧失败：`shutil.copy2` 对 `/mnt/d` 输出调用 `utimensat` 设置源文件时间，返回 `EPERM`；同一源文件复制到 `/var/tmp` 的同一调用成功。`/mnt/d` 为 WSL DrvFS/9p，目标显示属主 UID 1000；去掉 capability 的进程为 UID 0，在该目标上不能设置显式时间。保留 root capability 时 DrvFS 对照成功，ext4 新文件属主为 UID 0。没有修改源文件或放宽节点 capability。

`scripts/enuma-sandbox-20261207.py` 要求 buildkit 工作目录在 ext4；每个节点将其 `/mnt/d` 声明输入复制到工作目录旁的独立 ext4 staging，再按原绝对路径逐项只读 bind 到 tmpfs chroot。其他声明路径和节点生成输入也只读 bind，节点输出在 ext4 上可写；只额外挂载明确声明的 `/dev/null` 和 buildkit 生成的 Git 配置，不挂整个宿主 `/usr`、`/lib` 或 `/proc`。实际动作使用 `unshare --mount --net --fork`，`chroot` 后清空 capability 并设置 no-new-privileges；节点环境来自 `profiles/enuma/environment.json` 和 buildkit 的受控环境，Python `site-packages` 被遮蔽。驱动自身在沙盒外读取 profile、核对输入摘要和复制导出产物；缓存关闭。staging 和失败工作树保留在各 `/var/tmp/enuma-sandbox-20261207-*/work/` 下。

原 profile 的未声明文件输入累计清单及 SHA-256 见 `profiles/enuma/sandbox-runtime.json`：129 个独立路径，加单独列出的 `/dev/null`。其中 `/usr/local/bin/python3` 已是原 `headers` 输入，但原 `keystore` 和 `store-ramblock` 未声明；其余 128 个路径不是原 `headers` 声明。这份清单包括前述 Python 加载器、六个动态库及标准库，以及 Git 的 `libpcre2-8`/`libz`、`git-upload-pack`、shell、CMake 动态依赖与 `/usr/share/cmake-3.22`、宿主 Clang 14 与头/链接资源、Perl 运行库、MIG/IIG 及 XNU make 使用的宿主工具。部分路径是在失败中实际观察到，另一些依 `ldd` 或现有 make 规则补齐；不能声称 129 项均已逐一动态读取。`/usr/include`、CMake/Perl/LLVM 资源等以目录整体 pin 和暴露，目录内文件并未逐个缩小。

初次完整子集尝试中，33 个 XNU 对象完成后，`keystore` 因实际解析到的 `/usr/local/bin/python3` 未声明而被包装器拒绝；补 pin 后重新从空工作目录进行两轮。`scripts/enuma-sandbox-subset-20261207.py` 从当轮源码独立生成头和 MIG 源，逐个构建固定的 33 个 XNU 对象，含 `mach_vm_server.o` 与使用 `__FILE__` 的 `alternate_debugger.o`；另外通过原节点生成两个 keystore C++ 对象、`NativeRamBlock.o` 和 `original-bindings.o`。两轮各 **37/37 对象、0 失败**，另生成两个归档；在隔离环境下，仅凭所列声明文件输入即可构建这一子集。两轮均重新执行 `sandbox-xnu-subset`、`headers`、`keystore`、`store-ramblock` 和选择终点，无缓存复用；39 件导出产物逐字节相同，`alternate_debugger.o` 含 `/__enuma_xnu_source__/osfmk/arm64/alternate_debugger.c`。逐目标退出状态及产物分别在 `out/enuma-sandbox-subset-20261207-r2/`、`out/enuma-sandbox-subset-20261207-r3/` 的 `xnu-results.json` 和同目录对象中。

五项单测 exit 0：测试包括 DrvFS 输入确实复制到 ext4、声明输入只读、未声明文件不可见且不可打开、缺失的声明输入失败、遮蔽目录不可见、`/dev/null` 可用、宿主 loopback 监听可从宿主连接而不能从沙盒连接，以及私有输出可写。两轮成功只表明本次可见文件集合足以完成所选动作，不证明未尝试打开其他不存在的路径，也不证明输入集合最小或完整构建闭包。`regen.py:96,105-106` 仍从内核读取物理内存与 CPU 数量，进程还可读取时钟；它们不是上述文件声明，故此结果不宣称整个构建具有无条件 hermetic 性。早期诊断构建曾出现约 49 秒的 make 时钟偏斜告警，成因未查。

开始时 UniXNU 固定 HEAD 为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`、远程 HEAD 为 `3014db88f04d6a4c8cb58220264a900eb068f51a`；两轮后固定 HEAD 不变，远程 HEAD 为 `0ae5817064e64896e2bdb1b73ec5bbce6d7d68ff`，未更新固定基座。独立 verifier 尚未复跑。

独立 verifier 可在 WSL root 下使用新目录复跑：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
export PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit
BK=/usr/local/bin/python3
"$BK" -B -m unittest discover -s "$D/scripts/tests" -p test_enuma_sandbox_20261207.py -v
RUN=$(mktemp -d /var/tmp/enuma-sandbox-verifier-XXXXXXXX)
DEST=$(mktemp -d "$D/out/enuma-sandbox-verifier-XXXXXXXX")
for n in 1 2; do
  "$BK" -B "$D/scripts/enuma-sandbox-20261207.py" build \
    --profile "$D/profiles/enuma/profile.json" \
    --environment "$D/profiles/enuma/environment.json" \
    --runtime "$D/profiles/enuma/sandbox-runtime.json" \
    --work "$RUN/$n/work" --subset --export "$DEST/$n"
done
diff -r "$DEST/1" "$DEST/2"
```

## buildkit 91b906e 三轮 core 重建（2026-12-08）

状态 `self-checked`；本节补足此前状态记录中当前 pin 缺少真实 core 构建的证据，不继承旧版 core 的独立验证。2026-12-08 08:36:50–09:04:40 UTC 在 WSL root 构建；buildkit HEAD 为 `91b906ec6d45742f7ade7777e012697db68b4a2f`，构建前、各轮前后和构建后 `git status --porcelain=v1 --untracked-files=normal` 均为空。构建前 Windows/WSL 时钟比较：Windows 两次采样为 Unix 毫秒 `1796718966458`、`1796718966690`，中间 WSL 为纳秒 `1796718966624976037`，往返 232 ms、偏差保守上界 166.977 ms。

设备仓 HEAD 为 `93cd766261dc9ce627b8b619be80ece627c1978f`，工作树已有未提交改动；实际 `profiles/enuma-core/profile.json` SHA-256 为 `891def271168f70c7351141b8efe7648bdb969197297ec8f6272a1d8ea14f23d`，所用 `profiles/enuma/environment.json` 含既有未提交改动，SHA-256 为 `1641fac95e180fa8c4ac0c02b3dcbe41293fd7e38a2dcc3f4c1736c348b27c69`，构建前后均相同。未填固定摘要的 `profiles/enuma/regen.py` 实际 SHA-256 为 `998acbe59f39f9a9056c7b4a7d068163ae8b4fb2b3aed31ce26d0e6b2402a71d`，声明的 XNU 源树内容摘要为 `dabfe2001bb7a3ce4dd33f9f1706f3e31b214994a924f90bc53daffab9966e43`；使用 `/usr/local/bin/python3` 3.11.18，SHA-256 `c5f068f0e33aa5ef0d8b2fccdc8cb91c78484ea15887937bd8c7b4585c3484a1`。UniXNU 固定 HEAD 构建前后均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，上游远程 HEAD 均为 `0ae5817064e64896e2bdb1b73ec5bbce6d7d68ff`，未更新基座。

每轮在独立新工作目录中用 `build_nodes` 和仅依赖 `shengufs`、`ramblock-bindings`、`kernel-objects` 的内存合成终点执行，`cache_enabled=False`；各轮实际执行 `headers`、`shengufs`、`ramblock`、`ramblock-bindings`、`kernel-objects` 和合成终点，exit 0、复用节点为 0。三轮的 150 条节点输入记录相同。三次为各轮共用头节点的图构建，**不是九次独立 CLI 构建，也未执行 CLI 交付**。

| 产物 | 第 1、2、3 轮 SHA-256 | 与本文件阶段 0 基线比较 |
|---|---|---|
| `headers.tar` | `e42358b2f03d3807dcb59b1b2dfa05991c24d1e6d55f0bcdc3f62fbc100276cc` | 相同；每轮 3,766 成员 |
| `libShengUfs.a` | `17b1d5727340b3bbd71f1928f906bc67afe184cc2275ea82662a8a18b5c15cdd` | 相同 |
| `NativeRamBlock.o` | `01524ff5137e46a0df72dc0b70870698ecda304d5d76b9828cef68103cbdd38d` | 相同 |
| `original-bindings.o` | `de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603` | 相同 |
| `libRamBlock.a` | `34f6e62271a7ebda671468b9b59c9286ae086b6738a25be2f5eb7b41d94fde70` | 相同 |
| `kern_exec.o` | `f406ff0ff0aadd1d7df3505ec5e4147701f03ff27d549e9a38d08802194014f2` | 相同 |
| `video_console.o` | `597851b06cb9333bfc70d1f09e3d8a670582e8db7faa952f665a21343d7d2f58` | 相同 |

对 21 个实际文件重新计算哈希，七项产物各自在三轮间逐字节相同；与阶段 0 记录的七个 SHA-256 全部相同，故没有需要归因的新差异。与更早 2026-12-05 基线的差异仍见阶段 0 表，不将其归因于本次 buildkit pin。

同一 pin 下四项检查的退出码：`inputs --deny-history` 0（127 个唯一声明、0 失败、0 个按路径识别的历史依赖）、`delivery --fixture=two-rounds` 0、`reuse --fixture=two-boards-one-pin` 0、`cache --cases=warm-hit,leaf-change,corrupt-hit,clear-rebuild` 0。后三项为 fixture，不能外推为完整候选的真实交付或缓存验收。

本机证据位于 `out/core-pin-91b906e-20261208-xdfifu_f/`：`summary.json` SHA-256 `009c71ce8f88b9acdf0123394e9d1c2d17163bdb4b2388255245e7aa4ae2f7ea`，含每轮输入摘要、action key、执行节点、实际产物路径及摘要；`checks.json` SHA-256 `ff958121fe28f2cd92d66cab363bea0ad6db4c34bec77a57c2c4baffdf78acc9`，索引四项检查的命令、退出码与各自日志摘要。`build_nodes` 成功时捕获子进程输出，所留为执行结果和产物证据而非完整编译日志。独立 verifier 尚未复跑；不证明完整构建闭包、最终镜像或设备行为，也不改变既有启动链及并发审查边界。

在 UniXNU 工作目录执行 `GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma /usr/local/bin/python3 -B /mnt/d/Code/PortingiOS/UniXNU/scripts/porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma --base origin/main`，exit 0、检查 70 个区域；该脚本读取当前记录，但差异覆盖只比较 `origin/main..HEAD`，不覆盖工作树未提交或未跟踪的文件。

独立 verifier 可先从 Windows PowerShell 比较两侧时钟：

```powershell
$a = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
$linux = wsl.exe -u root -- date +%s%N
if ($LASTEXITCODE -ne 0 -or $linux -notmatch '^\d{19}$') { throw "WSL time unavailable" }
$b = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
$l = [double]::Parse($linux) / 1000000
$bound = [Math]::Max([Math]::Abs($l - $a), [Math]::Abs($l - $b))
"clock bound: $bound ms"
if ($bound -ge 1000) { throw "clock skew bound exceeds one second" }
```

之后在 WSL root 检查 buildkit pin、干净工作树和配置摘要，并用全新目录复跑同一节点图和四项检查：

```sh
set -eu
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
export PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit
BK=/usr/local/bin/python3
test "$(git -c safe.directory="$PYTHONPATH" -C "$PYTHONPATH" rev-parse HEAD)" = 91b906ec6d45742f7ade7777e012697db68b4a2f
test -z "$(git -c safe.directory="$PYTHONPATH" -C "$PYTHONPATH" status --porcelain=v1 --untracked-files=normal)"
printf '%s  %s\n' \
  891def271168f70c7351141b8efe7648bdb969197297ec8f6272a1d8ea14f23d "$D/profiles/enuma-core/profile.json" \
  1641fac95e180fa8c4ac0c02b3dcbe41293fd7e38a2dcc3f4c1736c348b27c69 "$D/profiles/enuma/environment.json" | sha256sum -c -
"$BK" -B -m bk check inputs --profile="$D/profiles/enuma-core/profile.json" --deny-history
"$BK" -B -m bk check delivery --fixture=two-rounds
"$BK" -B -m bk check reuse --fixture=two-boards-one-pin
"$BK" -B -m bk check cache --cases=warm-hit,leaf-change,corrupt-hit,clear-rebuild
"$BK" -B - "$D" <<'PY'
import hashlib, json, pathlib, sys, tarfile, tempfile
from bk.pipeline import build_nodes

d = pathlib.Path(sys.argv[1])
profile = d / "profiles/enuma-core/profile.json"
config = json.loads(profile.read_text())
environment = json.loads((d / "profiles/enuma/environment.json").read_text())
names = ("shengufs", "ramblock-bindings", "kernel-objects")
config["nodes"]["__core_selection"] = {
    "command": [sys.executable, "-c", "import pathlib,sys;pathlib.Path(sys.argv[1]).write_bytes(b'ok')", "{out}/complete"],
    "inputs": [{"node": name, "kind": "generated"} for name in names],
    "outputs": ["{out}/complete"],
}
root = pathlib.Path(tempfile.mkdtemp(prefix="core-pin-verifier-", dir=d / "out"))
for n in range(1, 4):
    run = root / ("r" + str(n))
    run.mkdir()
    records = []
    done, executed, _ = build_nodes(profile, config, run / "work", run / "empty-cache",
                                     to="__core_selection", cache_enabled=False,
                                     input_records=records, environment=environment)
    assert executed == ["headers", "shengufs", "ramblock", "ramblock-bindings",
                        "kernel-objects", "__core_selection"]
    print("round", n, "root", run, "executed", executed)
    for name in ("headers", "shengufs", "ramblock", "ramblock-bindings", "kernel-objects"):
        for path in done[name]:
            print(name, path.name, hashlib.sha256(path.read_bytes()).hexdigest())
    with tarfile.open(done["headers"][0]) as archive:
        print("headers members", len(archive.getmembers()))
PY
```
