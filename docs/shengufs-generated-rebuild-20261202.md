# ShengUfs 使用生成头重建（2026-12-02）

状态：`self-checked`；没有设备操作、完整内核构建或镜像验证。

## 路径和输入

原 `scripts/rebuild-sheng-ufs-r64.py` 只有 `--device`、`--output`；源码固定在设备仓 `candidates/shengufs-r64-source-20261129/Source`，工具路径来自 `input-pins.json`，编译参数和工作目录来自 `compile-command.json`，依赖路径来自 `input-pins.json`。它没有生成头、XNU 树或工具链的路径参数，且要求历史对象和归档哈希一致才替换已有输出；编译环境主动清除 include 路径环境变量。仅改环境变量不能切换输入。

本次独立入口复用原脚本的哈希、编译参数、环境清理和依赖闭包检查；不修改原脚本及快照。将旧 XNU tree 下 `build/xnu/ios-obj/`、`.cache/xnu-work/`、`.cache/fakeroot/` 分别映射到 `out/headers-20261202/experiment/build/ios-obj/`、`source/`、`fakeroot/`，包括 compiler 的 `-fsanitize-ignorelist`、include 路径及工作目录。编译器 `/opt/unixnu-linux/llvm/bin/clang-24` 和 `/usr/bin/llvm-ar` 按旧 pin 校验。源文件和全部 450 项依赖按旧 pin 校验；新生成的 ignorelist 包含新源码根，将其内容的源码根替换为原根后才与旧 pin 比较，实际编译读取的是未修改的新 ignorelist。其余依赖直接校验 SHA-256。编译器生成的依赖文件须与映射后的 450 项闭包完全相同。

401 项旧 `/root/...` 输入映射到实验树：346 项在 `ios-obj`（含 ignorelist）、54 项在 `source`、1 项在 `fakeroot`；除了上述路径差异的 ignorelist，其余 400 项内容与 pin 相同。实验树来源和 345 项头文件比较边界见 `docs/xnu-headers-20261202.md`：源码是带已有修改的历史树副本，fakeroot 也来自历史树，并非干净源和全新工具输入。

编译仍使用设备仓 `.cache/ufs-observation-output-20261112/target2/tree/` 内 9 项历史头文件（7 项 storage ABI、`verified_root.h`、`VerifiedBlockPolicy.h`），另用固定工具链 9 项头文件；不是完全消除历史输入。编译实际依赖文件不含 `/root/`，但原始记录仍含旧路径，且为字节复现使用 `-ffile-prefix-map` 将新目录映射成旧路径；归档本身仍含 3 处 `/root/enuma-step10` 字符串。这些是路径标识，不是本次打开旧 `/root` 输入的证据；整体干净闭包和可移植性未证明。

## 构建与比较

WSL root 运行（输出目录必须不存在）：

```sh
python3 -B /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/scripts/rebuild-sheng-ufs-generated-20261202.py \
  --experiment /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/out/headers-20261202/experiment \
  --output-dir /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/out/shengufs-rebuild-20261202
```

退出 0，用时 3.931 秒（包括输入哈希检查及编译、归档）。实际编译命令和依赖分别保存在新输出目录 `command.txt`、`NativeUfs.d`，对象 `NativeUfs.o` 为 523392 B，SHA-256 `c7acc3659d54138c6eb2a2fec3f421b165fc2909a612ade0bbebee4ae7f4ee32`。

新 `libShengUfs.a` 和 `out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a` 均为 526528 B，SHA-256 均为 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`；`cmp` 退出 0，`llvm-ar t` 显示新归档唯一成员为 `NativeUfs.o`。即本次指定源码加新头和所列其他输入可逐字节复现快照归档，不等于完整内核或设备行为已复现。

构建前后 UniXNU HEAD 均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本地 `origin/HEAD` 均为 `47657585ad2b357de7d544e7bd94057d0cef6c13`，未网络更新。供独立 verifier 在不同的新空输出目录重跑上述命令，再对两个归档执行 `sha256sum`、`cmp` 和 `llvm-ar t`；还应运行 `python3 scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/main`（在 UniXNU 工作目录，基准分支按实际远端确认）。独立 verifier 尚未执行。
