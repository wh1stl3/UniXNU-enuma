# 对象与归档重建调查（2026-12-02）

状态：`self-checked`，部分完成；未接设备，未构建镜像。分诊的四项是两个归档和两个对象，不是四个归档。本次未重建完整 RamBlock 库，也未重建后两个对象；不可把未尝试或未完成计为不可复现。

## 已有 ShengUfs

`scripts/rebuild-sheng-ufs-generated-20261202.py` 的先前运行和来源、450 项依赖以及仍使用的九个旧头详见 `docs/shengufs-generated-rebuild-20261202.md`。该次用时 3.931 秒，生成 `out/shengufs-rebuild-20261202/libShengUfs.a`。本次重新执行 `cmp -s` 与 `llvm-ar t`：与 `out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a` 的 `cmp` 退出 0，两者成员均仅为 `NativeUfs.o`，大小均为 526528，SHA-256 均为 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`。指定输入下字节可复现；不是消除全部历史输入。

## RamBlock：对象已编译，归档未完成

11 月 19 日的 `self-check/build_kernel.py:270-278` 从 `out/ufs-sm8250-launchd-cache-20261119-r1/self-check/libRamBlock.a` 原样复制归档；后者由该轮 `run_self_check.py:185-193` 从 11 月 18 日 startroot 候选复制。11 月 18 日 `run_self_check.py:640-674` 从更早构建树库移除和替换成员，复用既有绑定；原 11 月 18 日 `result.json` 的 `compile-ramblock-arm64` 记录以 `ram-merged/NativeRamBlock.cpp` 编译。当前上游 `UniXNU/drivers/RamBlock/NativeRamBlock.cpp` 与该 11 月 18 日源码不同：后者含 big-seed + mode 1 拒绝路径，不能将当前源码冒称同一源码。该差异也不单独证明它是对象字节差异的唯一原因。

本次从只读基座 `693f5d9cae8a408dd18b39f3f9fdc4228c934241` 的当前 `drivers/RamBlock/NativeRamBlock.cpp`、其同目录头和实验生成头编译，重放上述历史编译参数和宏，不使用历史 RamBlock 源码。首轮在生成的 `EXPORT_HDRS/osfmk/vm/vm_kern.h:629` 遇到 `-Werror=missing-designated-field-initializers`，0.952 秒退出 1，日志在 `out/archives-rebuild-20261202/ram/`。第二轮采用 ShengUfs 同样的 `-Wno-error=missing-designated-field-initializers`，命令为：

```sh
python3 -B scripts/rebuild-ramblock-generated-20261202.py \
  --output-dir out/archives-rebuild-20261202/ram-warning
```

WSL root 编译退出 0，1.193 秒。完整命令和编译器 `-MD` 依赖见该目录 `command.txt` 和 `NativeRamBlock.d`。生成对象 301032 B，SHA-256 `d7a9096eb482fdd94ebcf0e86b8cea168deb99ad53a58988a4ccc8af1fb48c46`。快照 `libRamBlock.a` 为 305832 B，SHA-256 `6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395`，顺序为 `original-bindings.o`、`NativeRamBlock.o`。其中提取的 `NativeRamBlock.o` 为 302096 B，SHA-256 `6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a`，与新对象 `cmp -s` 退出 1。路径和 debug 信息也未经归一化，故不能将差异全部归因于源码。

依赖文件实际列出七个 `/root/enuma-step10/.../build/storage-abi/include/` 下的历史 storage ABI 头；实验树本身的源与 fakeroot 也来自历史树，见 `docs/xnu-headers-20261202.md`。旧 `result.json` 是本次命令输入，不是新生成的构建计划。当前脚本只编译对象，不生成绑定或归档。

原 `original-bindings.o` 是必需的独立成员。官方 `UniXNU/scripts/build-virtio-mmio-bindings.py:21-30,47-92` 要求审核记录、190 个真实类槽及 kernel 绑定值，脚本还通过 `xcrun` 编译；要在本隔离树重现这一合格流程，需要明确对应的原审核输入、Linux 工具适配及其输出验证。本次未复制旧对象、未伪造绑定，因此没有新归档、成员比较或归档 `cmp` 结果。

## 两个尚未重建的对象

| 快照 | 字节 | SHA-256 | 已确认的构建链与未闭合项 |
|---|---:|---|---|
| `out/keystore-panel-20261127-r1/kern_exec.o` | 607816 | `f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de` | `candidates/keystore-panel-20261127/build.py:329-359` 从较早候选复制源码及 `.inc`，重放历史 `commands.json`，还读取 owner-data-volume 生成头及多个旧候选 `-iquote`。须先从当前源码和受控候选变化重建实际输入；本次未编译。 |
| `out/bootprogress-lsw-exact-20261201-c/video_console.o` | 471984 | `9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a` | `candidates/bootprogress-live-banner-20261128/build.py:138-183,390-396` 基于旧候选生成源码和面板 `.inc` 并重放编译命令；其额外头和更上游候选差异须独立还原。本次未编译。 |

## 统计与复核

四项中 1 项在其记录的输入条件下逐字节复现（ShengUfs），另外 3 项尚未完成归档或对象重建，不能统计为不可复现；四项均未证明彻底摆脱历史输入。RamBlock 的对象比较只说明本次当前源码构建与旧成员不同。未验证完整内核、链接、设备或任何运行行为。

供独立 verifier 在新目录重跑上面的 RamBlock 命令，检查 `NativeRamBlock.d` 中历史路径；对两份 ShengUfs 库分别运行 `sha256sum`、`cmp`、`llvm-ar t`；并按设备记录规则在 UniXNU 仓运行 `python3 scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/main`。独立 verifier 尚未执行。
