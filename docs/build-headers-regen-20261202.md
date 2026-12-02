# enuma 构建头重新生成尝试（2026-12-02）

状态：`self-checked`；345 项头文件已逐项比较，340 项原路径相同、5 项异路径相同。完整构建和最终镜像等价尚未验证。没有设备操作或修改旧产物。

## 输入与入口

设备仓起始 HEAD `1b36abcac8ee4b9e60017ff638bbab75d91dc2ea`；只读 UniXNU HEAD `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本地 `origin/HEAD` `47657585ad2b357de7d544e7bd94057d0cef6c13`；SoC `166235ec2480ff0992627b7aafa15c65ce6b4efa`；XNU `d8b80295118ef25ac3a784134bcf95cd8e88109f`。基座若干组件子模块有既存改动，不宣称整个工作区干净。

`board.toml` 的 `[kernel]` 选择 arch、SoC、device OS、device 四组补丁。官方 `scripts/unixnu/patches.py:33-65` 先在工作树应用补丁，`scripts/unixnu/kernel.py:170-212` 再执行内核构建；`scripts/build-xnu-4k-baseline.sh:137-143` 的 `installhdrs` 生成 SDK 头，而 `:820-829` 的 kernel make 使用另一 `ios-obj`。XNU `makedefs/MakeInc.top:414-438` 暴露 `exporthdrs`，自动依赖 `setup`；该目标单独运行不足以在快照原路径产生全部 345 项。

在 `out/headers-20261202/` 内调用官方 `unixnu defconfig` 并用 SoC 本地路径覆盖；私有 `tree/.cache/xnu-work` 从本地 XNU 源 git 克隆固定提交，按当前四组 series 顺序应用补丁，不访问原有 `.cache/xnu-work`。初次尝试脚本与原始输出保留于忽略目录 `out/headers-20261202/regen.py`、`regen.log`。修复后复用该脚本，在独立目录从既有公开源码缓存按 git blob 校验补回缺省的 DriverKit/TrustCache 源头。私有脚本不是官方完整 kernel build。

## 实际结果

准备用时 **25.303 秒**，退出码 1；这不是完整内核构建耗时。依次应用 arch、SoC、device OS 补丁及前两个 device 补丁后，最后一个 `patches/xnu/enuma-data-ark.patch:3` 失败：

```text
error: patch failed: bsd/kern/kern_exec.c:7389
error: bsd/kern/kern_exec.c: patch does not apply
```

补丁只有删除和新增行，没有未修改的上下文行；私有树中对应行位于 `bsd/kern/kern_exec.c:8189-8190`。官方 `patches.py:59` 使用普通 `git apply`；在失败后的私有树对该文件单独运行只读 `git apply --check --unidiff-zero` 返回 0，表明零上下文检查选项可以接受此处文本，但它不是官方默认执行方式，且没有据此实际应用或修改补丁。如何在保持所需审查边界下修复此构建阻塞留待后续任务。

## 修复后重跑

设备仓 `baaa96b6cf9e0372609ddd620be9ace090729efc` 修复补丁上下文后，在 `out/headers-20261202/experiment/repaired/tree/` 重新克隆 XNU 并依次普通 `git apply` 全部四组 series，包含三个 device 补丁。`regen.py` 的 `prepare()` 和 `generate()` 共用时 44.112 秒、exit 0；`exporthdrs` 配置为 `ARM64`、`BCM2837`、`DEVELOPMENT`、`BUILD_LTO=0`。make 报源文件时间戳领先约 23 秒的 clock skew 警告；以下对照是实际读取输出，不是凭 make exit code 推断。

独立对快照 `/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/build/xnu/ios-obj/` 中 345 个文件逐字节比较，另外检查旧 `comparison.json` 中快照 SHA-256 未变。初始 `exporthdrs` 是 332 项原路径相同、13 项原路径未生成；对私有树单独运行 XNU `iokit/conf/Makefile:23-25` 的 `doconf` 配置步骤后，结果如下，分类互斥：

| 分类 | 数量 |
|---|---:|
| 原路径内容相同 | 340 |
| 原路径内容不同 | 0 |
| 其他路径内容相同 | 5 |
| 仅特定配置才有且本次未覆盖 | 0 |
| 快照独有、非生成物 | 0 |
| 未解决 | 0 |

13 项均为生成或导出结果，而非快照独有。以下路径均相对 `ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/`：

| 快照中 `DEVELOPMENT/` 下的文件 | 本次结果及来源 |
|---|---|
| `DriverKit/IOBufferMemoryDescriptor.h` | `DriverKit/IOBufferMemoryDescriptor.h`，也有 `EXPORT_HDRS/iokit/DriverKit/IOBufferMemoryDescriptor.h` |
| `DriverKit/IOMemoryDescriptor.h` | `DriverKit/IOMemoryDescriptor.h`，也有 `EXPORT_HDRS/iokit/DriverKit/IOMemoryDescriptor.h` |
| `DriverKit/IOMemoryMap.h` | `DriverKit/IOMemoryMap.h`，也有 `EXPORT_HDRS/iokit/DriverKit/IOMemoryMap.h` |
| `DriverKit/IOService.h` | `DriverKit/IOService.h`，也有 `EXPORT_HDRS/iokit/DriverKit/IOService.h` |
| `DriverKit/OSObject.h` | `DriverKit/OSObject.h`，也有 `EXPORT_HDRS/iokit/DriverKit/OSObject.h` |
| `config_dtrace.h` | `doconf` 原路径生成，内容相同 |
| `crypto.h` | `doconf` 原路径生成，内容相同 |
| `hibernation.h` | `doconf` 原路径生成，内容相同 |
| `iokitcpp.h` | `doconf` 原路径生成，内容相同 |
| `kdebug.h` | `doconf` 原路径生成，内容相同 |
| `mach_assert.h` | `doconf` 原路径生成，内容相同 |
| `meta_features.h` | `doconf` 原路径生成，内容相同 |
| `networking.h` | `doconf` 原路径生成，内容相同 |

表中 `EXPORT_HDRS` 路径相对 `ios-obj/`，其余路径相对表头。8 个配置头由 XNU `SETUP/config/mkheaders.c:70-78,108-138` 根据配置生成；它们是本次 `exporthdrs` 未执行配置步骤，而非已证实必须更换 `MACHINE_CONFIGS` 或 `BUILD_LTO`。未测试其他配置。手工 `doconf` 首次缺少 `SOURCE` 和 `SRCROOT` 环境变量而 exit 1；补齐后 exit 0，用时 0.293 秒。

**结论**：对于这 345 项的字节内容，在本次固定输入和配置下可由 `exporthdrs`、同配置 `doconf` 以及 5 条显式路径映射替代快照；若消费者必须按旧路径读取，仍需把那 5 个生成头放置或映射到旧路径。尚未在实际消费者中实施或验证此映射，也不证明其他对象、完整构建或镜像可替代。

旧实验全量构建在重跑期间仍在运行，未起第二个全量构建；此前观察已运行至少 26 分钟，`full-build-time.txt` 尚为空。随后以 root 终止过时的 `make` PID 177816，退出后 `ps -ef | grep headers-20261202 | grep -v grep` 无输出。终止前 `pstree -ap 177816` 显示 `make 177816 → make 177867 → sh 178800 → make 178801`，其四支递归 make 分别到达 `make 178925`、`179007`、`180369`、`180169`，当时各有 clang 子进程 `186098`、`186206`、`186057`、`186215`。输出重定向到 `experiment/full-build.log`；终止后末尾包括 `bsd/conf/Makefile:29: do_all Hangup`、`security/conf/Makefile:29: do_all Error 2`、`iokit/conf/Makefile:28: do_all Error 2` 以及 `build_all_recurse_into_bsd/iokit/osfmk Hangup`，并有 `wait: No child processes. Stop.`。这些是终止期间日志，不是完整构建成功；不声明最终耗时。原快照保留；未修改官方 `package.sh`、UniXNU 基座或设备。

比较可复用 `experiment/comparison.json` 的 345 个相对路径，直接读取上列原快照和 `experiment/repaired/tree/build/xnu/ios-obj/`；5 个缺失旧路径按 `EXPORT_HDRS/iokit/DriverKit/<文件名>` 比较。重新生成时调用现有 `regen.py` 的 `prepare()`/`generate()` 并将 `ROOT`、`TREE`、`XNU`、`SDK` 指向新的空私有目录；配置头命令的 `OBJROOT`、`SRCROOT`、`SOURCE` 分别指向私有 `ios-obj`、`xnu-work`、`xnu-work/iokit/conf`，随后调用 `SETUP/config/doconf -c -cpu arm64 -soc bcm2837 -platform iPhoneOS -d <ios-obj>/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT -s <xnu-work>/iokit/conf -m <xnu-work>/config DEVELOPMENT`。
