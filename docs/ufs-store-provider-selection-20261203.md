# enuma store provider 二选一（2026-12-03）

状态：`self-checked`，未接设备。主控提供的 deep 判定是 RAM-root + observation 使用 `EnumaRamBlockStore`，持久 Data 使用 r64，六个 store 强符号必须唯一归属同一 provider。本轮已实现选择和失败门禁，但当前 observation 输入不满足该判定，r2 构建没有到达链接；独立 verifier 尚未复跑。

## 选择与限制

`board.toml` 的 `[kernel].store_provider` 默认 `stub`，与 `rd=md0-ramblock` 配置一致。`stub` 追加 `EnumaRamBlockStore.o`，r64 替换及 r64 专用 VerifiedRoot 归档步骤均跳过；替换步骤前复用 `check-enuma-ufs-store-symbols.py` 检查两个归档，重复强定义即停止。stub 的 mode 恒为 0，不提供持久 store。

`r64` 不追加 stub，重建原有 r64 ShengUfs 归档及其原有 VerifiedRoot provider。切换本身不配置持久根或 Data，不放行 mode 1/2 或设备操作。现有 `build-enuma-owner-data.py` 的隔离生产候选将开关设为 `r64`。组件构建后、追加 stub 前检查 `libRamBlock.a` 不含旧 `EnumaRamBlockStore.o`；r64 替换前也检查，避免不同模式复用归档时留下旧成员。无效选择停止。

两种模式的选择、旧成员拒绝、r64 替换分支及 stub 审计失败后的停止已用隔离 mock 测试；r64 的实际归档构建及最终链接本轮未运行。默认 stub 真实构建的失败如下，不能称为 provider 唯一或 observation 可用。

## r2 增量构建

保留 `out/live-fullbuild-20261203-r2/store-provider-previous-20261203/` 内的原日志和两个归档后，在 WSL root、固定 UniXNU 树执行一次：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
S=/mnt/d/Code/PortingiOS/enuma/UniXNU-sm8250-common
O="$D/out/live-fullbuild-20261203-r2"
env -u UNIFDEF PATH="/home/wh1stl3/.local/bin:$PATH" \
  PYTHONDONTWRITEBYTECODE=1 GIT_TERMINAL_PROMPT=0 \
  ./unixnu build kernel -D "$D" --out "$O" -j 8 \
  --local-module "soc:sm8250=$S" \
  --kernelcache /root/enuma-step10/UniXNU/out/ipsw/21H461/kernelcache.decompressed
```

耗时 **485.663 秒**，exit **1**；完整命令、计时和日志在 `build-kernel-store-provider-20261203.json` / `.log`。`component-RamBlock` 重建完成，stub 构建步骤的旧成员检查成功，随后追加本轮对象；最终 RamBlock 成员为 `NativeRamBlock.o`、`original-bindings.o`、`EnumaRamBlockStore.o`。检查运行后拒绝的是另外一个归档提供者，不是旧 stub 残留。

首个错误为 `scripts/check-enuma-ufs-store-symbols.py:35`：`_native_ufs_store_gpt_check` 同时由 `libRamBlock.a:EnumaRamBlockStore.o` 和 `libShengUfs.a:NativeUfs.o` 强定义；同一 `llvm-nm -A -g --defined-only` 检查还列出其余五个 store 符号的同类重复。明细见 `enuma/ipados-17.7.11-21H461/enuma/logs/archive-17-replace-sheng-ufs-r64.log`。r64 替换没有执行，VerifiedRoot 步骤、native 最终链接及 prelink 未运行；没有本轮 `native.macho` / prelink 哈希或最终 link map。

原因是本次 r2 实际输入 `feeds/ShengUfs-38c19c2b` 的 HEAD 为 `99d8bcd3e43dd24fc3c8437c67b5d4cc71ab94d0`：其 `NativeUfs.cpp:1275-1336,1534` 无条件定义六个 store 符号，整个检出没有 `NATIVE_UFS_OBSERVATION_ONLY`、`NATIVE_UFS_EXTERNAL_STORE_PROVIDER` 或 `NATIVE_UFS_REUSE_DIAGNOSTIC` 标识。`build-enuma-ufs-observe.py` 的确把三个宏传给编译器，但该输入不消费它们；编译成功不证明 observation 行为。既有 observation-only 变体和其证据边界见 `docs/ufs-24r-diagnostic.md:61-123`，不能把该历史变体假称为当前输入。

本轮两个归档 SHA-256 分别为 RamBlock `8994f711822ac68903bdd9373208ebcb16c6de065b0ece4f43879c5f67243419`、ShengUfs `5bfacf10cc9a273c344bce9fd2837187c11fdd45affbda45ad004c3ff07c2e2b`。构建前后 UniXNU HEAD 为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`、SoC HEAD 为 `166235ec2480ff0992627b7aafa15c65ce6b4efa`；只读上游 HEAD 分别为 `137740473de6ce9026484f69eb3c5d1703cf77ee`、`a67a9bf33e44b29c275d13225633ec3475c38461`。没有改 pin、驱动源码或设备。

## 复核与后续

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
python3.11 -B -m unittest discover -s scripts/tests -p test_enuma_store_provider.py -v
git diff --check
```

上述五项测试本轮 exit 0，`porting-record.py check --device "$D" --base origin/main` exit 0（60 areas），均为 `self-checked`。额外运行 `test_enuma_production_recipe.py` exit 1：其历史 fixture 缺少 `out/production-recipe-r3/device/configs/enuma_production_defconfig`，因此不能据此验证旧离线生产方案；没有补造该文件。

父级需先确定并审查与当前 pin/授权边界相容的 observation-capable ShengUfs 输入；不能用忽略重复符号、关闭验证或伪造 provider 绕过。之后独立 verifier 应在最终源码和输入上复跑上面的单元测试、同一构建及 `porting-record.py check`；成功后对**全部实际链接输入**执行 `llvm-nm -A`，并核对 native、prelink 和实际 link map 中六符号均仅属于 stub。此前不声称最终构建、功能等价或硬件验收。
