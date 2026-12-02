# enuma UFS store provider 重复定义（2026-12-03）

状态：`self-checked`，只读调查；未修改 provider、未重链、未接设备。当前缺少本次 provider/ABI 接线的 `deep_reviewer` 决定，native 和 prelink 尚未生成。

## 两种 provider

`candidates/shengufs-r64-source-20261129/Source/native/NativeUfs.cpp:1746` 和 `package/EnumaRamBlockStore.cpp:6` 同为 `extern "C" int native_ufs_store_open(uint64_t, uint64_t *, const char **)`，但不是等价实现：

- RAM-only provider 的 `mode` 恒为 0；`open` 给出无持久 store 的原因并返回 0，`read`、`write`、`sync` 和 `gpt_check` 均返回 0。它不访问硬件。
- r64 provider 的 `mode` 读取 `sheng-data-persist`，默认 0，接受 1 和 2。`open` 检查 root 几何、host 状态、owner 验证、mode 2 的 `storeBound` 及窗口范围；`read`、`write` 和 `sync` 包含真实 UFS 路径。r64 的 pending 几何把 `storeBound` 设为 false，不能据此声称 mode 2 被放行。两者在默认 mode 0 下的拒绝不证明其他输入或调用方行为等价。

两者不止重复 `open`：原失败日志 `out/live-fullbuild-20261203-r2/verified-root-relink-20261203.log:4-22` 和本轮 `llvm-nm` 都显示 `mode/open/read/write/sync/gpt_check` 六个强符号分别由 `libShengUfs.a(NativeUfs.o)` 和 `libRamBlock.a(EnumaRamBlockStore.o)` 定义。`board.toml:40` 仍调用 `build-enuma-ram-block-store.py`，后者向 RamBlock 归档追加 RAM-only 对象；实际重链参数同时 `-force_load` 两个归档。首个链接错误是 `_native_ufs_store_open` 重复定义；原重链 1.799 秒、exit 1，见 `docs/verified-root-provider-20261203.md`，不是本轮新执行的结果。

`package/EnumaRamBlockStore.cpp`、构建脚本和对应归档项于 2026-11-09 的 `8ff7f821348637b97f5b7184c889ddb0dc33da11` 引入，提交说明明确为 RAM-root 提供恒关闭、无硬件访问的 callback；当时的归档列表未包含 ShengUfs。`board.toml` 随后于 `d86678690f8a0e5c4e4b7758219d585f7196c70d` 加入 r64 重建步骤。不能仅凭时间推断当时 ShengUfs 源码是否已有该函数。

## 选择边界

当前默认 board 是 `rd=md0-ramblock`，其 RAM-only provider 的恒拒策略与可按参数启用的 r64 provider 不同；`UniXNU/drivers/RamBlock/NativeRamBlock.cpp:83-105` 实际按 provider 的 mode 决定是否 attach，而 `package/EnumaDataArk.c:432` 也调用该 mode。仅删除 RAM 归档、忽略重复定义，或只重命名部分调用方，不能证明全部消费者仍遵守原策略。

`board.toml:42,45` 先运行 observation 构建器，再用冻结 r64 替换 ShengUfs 归档。前者设置 `NATIVE_UFS_REUSE_DIAGNOSTIC=1`、`NATIVE_UFS_EXTERNAL_STORE_PROVIDER=1`；后者的固定编译命令将二者均设为 0，并由 `scripts/rebuild-sheng-ufs-r64.py:123-137` 核对固定对象与归档哈希后替换。该树的 `archive-17-replace-sheng-ufs-r64.log:1` 记录 r64 替换成功。源码 `UfsPlatformResources.h:13-23` 表明诊断未编译时，现有 `native-ufs-observe-reuse=1` 请求被拒绝；这是对当前链接输入的静态判读，不是设备观察。调整归档顺序也不是直接修复：`scripts/build-enuma-verified-root-archive.py:81-89` 要求实际对象匹配冻结 r64 哈希。

既有 `docs/ufs-reuse-diagnostic-implementation.md:281-287` 要求先决定 provider 绑定，不通过删除成员、抑制重复符号或改变受审 UFS 导出来强行链接；`docs/store-owner-binding-design-20261129.md:47-54` 区分 RAM-only 和真实 provider 的审计。应由 `deep_reviewer` 在不改 r64 源码与 pin 的边界内审定六符号及全部调用方的接线和各 profile 的语义，再实现、审计并重链；本轮不选定替代实现。

## 本轮核对

在设备仓执行 `git show 8ff7f821348637b97f5b7184c889ddb0dc33da11 -- package/EnumaRamBlockStore.cpp scripts/build-enuma-ram-block-store.py board.toml` 和 `git show d86678690f8a0e5c4e4b7758219d585f7196c70d -- board.toml`；在 WSL 对实际 r2 两个归档执行 `llvm-nm -A -g --defined-only`。本轮未产生 native、prelink 或对应新哈希；重链及独立 `verifier` 复跑等待审定后的实际修改。
