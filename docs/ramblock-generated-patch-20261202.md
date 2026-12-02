# RamBlock 历史对象的隔离补丁重建（2026-12-02）

状态：`self-checked`；未接设备，未链接内核或构建镜像，未改变默认 recipe 或 XNU patch series。mode 1 / mode 2 的既有放行状态不变。

## 输入与差异

历史构建 `out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/result.json` 的 `compile-ramblock-arm64` 指向同目录 `ram-merged/NativeRamBlock.cpp`，`run_self_check.py:655-670` 记录了编译并替换归档成员。11 月 19 日链条如何复制该归档见 `docs/archives-generated-rebuild-20261202.md:11`。该成员是 **`NativeRamBlock.o`**，不是 `EnumaRamBlockStore.o`。

固定组件 `UniXNU/drivers/RamBlock` 为 `4be2d7eb05ef5a98126c91e0302c149140c0e3e1`，外层 UniXNU 为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`。实验先核对组件 checkout 的五个编译源和头的 LF 归一化字节与组件 Git 对象一致，再复制 Git 对象；不修改原 checkout。组件带 SPDX `BSD-2-Clause-Patent`，沿用其原始文件与许可。

| 文件 | 基准 LF SHA-256 | 历史 LF SHA-256 | 内容差异 |
|---|---|---|---|
| `NativeRamBlock.cpp` | `17dcb4bac69e46346d5b100ac64a9371ec61281a4f84504e4d2f74f9e123a2e1` | `d8fc8fc54d382fca49a6ee05c01e702032b1c8bd88b906701258f25c031f12b9` | +8/-2；大 seed 且 mode 1 时在打开 store 之前置 state 4 并拒绝 |
| `DirectDisk.h` | `5ff2dd31787553182dc02ff7b8ff3478c8a268c2979763b52b72ca206a9d3f8c` | 同左 | 无 |
| `PersistOverlay.h` | `d3de39a34bfeae5b2235a7bdde8653b658b395cd869300190c690e8b4f13616b` | 同左 | 无 |
| `SeedDisk.h` | `d8a654529b5d56703bcf491c3834b407590995eebcb7a26004448990c200e4a0` | 同左 | 无 |
| `SparseDisk.h` | `5ab6516488b7daaef88e788fffef17195e7d2f74746da2206c6d9ed3a63c8c74` | 同左 | 无 |

以上基准工作树文件实际为 CRLF，哈希不同；例如当前 `NativeRamBlock.cpp` 原始字节 SHA-256 为 `b8be57091a0657c41fb12d22c70e4821096209e84533e1602e69e9faadbd8d59`。历史目录另多 `Test/attachstore-mode1.cpp`，235 行、SHA-256 `dc8504b719e287a60daaa79dcc48a3a80c9d7c343b322a7bd94cd19072e7302a`；它是历史主机测试而不是该对象的编译输入，本轮没有复制或执行它。目录差异还包括组件工作树的 `.git` 指针；这不是源代码。

补丁 `patches/isolated/ramblock-big-seed-mode1-20261202.patch`，SHA-256 `dbdb426bbec86396f51ada549c62e176eed28495bb31451b55b4f482c240e3da`，只包含上述一个生产文件的带上下文变更。它是历史隔离候选的复现输入，**未登记到默认构建 series**；大 seed 支持本来就在基准中，此补丁不是新增大 seed 实现。

## 重建与比对

WSL Ubuntu-22.04 root，命令：

```sh
python3.11 -B scripts/rebuild-ramblock-patched-20261202.py \
  --output-dir out/ramblock-patched-20261202/r3
```

脚本重放历史 `compile-ramblock-arm64`，使用 `out/headers-20261202/experiment` 中先前生成的头、历史 storage ABI 头和 `/opt/unixnu-linux/llvm/bin/clang-24`，追加与前一轮相同的 warning 调整及依赖文件选项。实验源码与历史候选 SHA-256 完全一致；命令、编译日志、依赖文件、比较结果保存在输出目录。

| 对象 | 字节 | SHA-256 | 与快照成员比较 |
|---|---:|---|---|
| 不映射路径 | 301816 | `e5ad7bfc628e6919cb0fe471d8faf17bc30bdb4c48887e45568fb54f14a32a1e` | 不同 |
| `-fdebug-prefix-map` 映射实验源码及头目录到历史路径 | 302096 | `6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a` | **逐字节相同** |
| 快照成员 | 302096 | `6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a` | 基准 |

路径映射改变对象哈希。首次映射 `r2` 不匹配（302152 B，`db370a8082e3caf373b0b28d645392af36e28cfaa47be33be4e46a7e39208dc5`）：两个旧路径映射到同一实验目录，后者覆盖了历史编译使用的第一个根；`llvm-dwarfdump --debug-line` 显示其头目录落入第二个根。修正映射后 `r3` 字节相等。普通 `r2` 与 `r3` 的哈希也不同，因为其源码目录本身不同。首次 `git apply` 在被忽略的实验子目录未应用任何文件，源码哈希检查拦截；脚本改用在源码目录执行的 `patch -p1`，保留失败输出。

结论：在上述固定组件、隔离补丁、生成头、历史 ABI 头、记录的编译器和历史路径映射下，**`NativeRamBlock.o` 可逐字节复现**。这不是已摆脱历史依赖的干净重建：编译记录、七个 storage ABI 头和生成头依赖仍见 `docs/archives-generated-rebuild-20261202.md:22`。快照 `libRamBlock.a` 为 305832 B、SHA-256 `6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395`；本轮未重建 `original-bindings.o`，因此未生成或比较完整归档。未独立验证运行时行为。

## 独立复核

在 WSL 同一环境以一个此前不存在的输出目录重跑上述命令，并检查 `result.json`、`cmp` 两个对象及依赖文件；在 UniXNU 仓执行 `python3 scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/main`。最终独立 verifier 尚未运行。
