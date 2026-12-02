# enuma VerifiedRoot provider 增量链接（2026-12-03）

状态：`self-checked`。真实 owner policy 的 provider 已构建并接入本轮 ShengUfs 归档，但本轮 native 重链在另一个存储归档符号冲突处失败；没有 native 或 prelink 产物，独立 verifier 尚未复跑。未接设备、未改 pin 或官方基座。

## 缺席原因

`board.toml` 的 `[components].include` 选择 `ShengUfs`，固定基座 `components.toml:135,436-453` 将 `VerifiedRoot` 自动纳入依赖，但该 kit 的 `build_stage = "embedded"`、`build = []`、`outputs = []`，因此组件选择本身不生成 provider。原 `[kernel].archives` 未声明 provider 构建器。r2 的 `enuma/ipados-17.7.11-21H461/enuma/logs/` 和 `first-run-archive-logs-20261203/` 均无 `archive-*-build-enuma-verified-root-provider`；并非该步骤执行后被跳过。

`scripts/build-enuma-verified-root-provider.py` 是对象审计器而非归档构建器：`production` 要求显式 anchor、OS 和 SystemOS policy，以及编译记录和候选对象；它生成三个对象但不生成 `.a`，也不执行最终链接或签名验证。基座 `scripts/unixnu/kernel.py:141-163` 只执行 `[kernel].archives` 项，不自动把其输出传给链接器；只添加这个脚本名不足以修复链接。`CONFIG_XNU_VERIFIED_ROOT_PROBE` 默认关闭，不能为取得 provider 而擅自启用 probe。

## 本轮接入与输入

`board.toml` 在 r64 ShengUfs 重建后增加 `build-enuma-verified-root-archive.py`。新脚本以两个环境变量显式接收 OS 和 SystemOS 的全块验证报告，核对报告中的输入哈希，并用固定 VerifiedRoot 的 `vr_host_open` 重新检查两份当前签名 policy。然后复用原 production 对象审计器，以本轮 `bsd_init.o.json` 和从当前归档提取、对照 r64 pin 的 `NativeUfs.o` 构建三个对象，原子替换本轮 `libShengUfs.a`。原始归档先保存在本轮输出目录中；失败不替换归档。OS/SystemOS 的全块检查沿用报告记录，本轮未重读整块镜像。

将对象合入 ShengUfs 是为了复用基座现有 `-force_load` 及 `XNU_EXTERNAL_KERNEL_ARCHIVES` 依赖追踪；不能只向 `[kernel].archives` 加一条构建指令就声称该 provider 已链接，也不借用 `XNU_EXTRA_LD_ARCHIVES` 绕过其独立归档变更未进入依赖戳的问题。该接入不改变 UFS 源码、运行开关或 policy 数据，最终安全及运行行为仍待审查和验证。

| 输入 | 相对设备仓的路径 | SHA-256 |
|---|---|---|
| 公钥 anchor，395 B | `out/owner-keys/anchor.bin` | `44a5f2f40f4102fd20c2d8f855a662e87acb5c760f2f12d79e6e21e746375f3d` |
| OS policy | `out/owner-sign-20261113/os/manifest.bin` | `c76939057540e3eddb9a41064a074fa7356998420745130e73d7ff1ea60cc81a` |
| SystemOS policy | `out/owner-sign-20261113/systemos/manifest.bin` | `bfb863f37feda15162b3ff871c3115964b9316b642b5362ef4779843d323ad1b` |

报告分别为 `out/verify-fresh-20261113/{os,systemos}/result.json`。没有生成或使用新私钥、虚构 anchor 或 policy；签名文件和 Apple 内容均未入库。

本轮在 WSL root 的 r2 `tree` 中直接调用归档步骤，没有重跑全量构建：

```sh
D=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
T="$D/out/live-fullbuild-20261203-r2/enuma/ipados-17.7.11-21H461/enuma/tree"
cd "$T"
export UNIXNU_DEVICE="$D"
export ENUMA_VERIFIED_ROOT_OS_REPORT="$D/out/verify-fresh-20261113/os/result.json"
export ENUMA_VERIFIED_ROOT_SYSTEMOS_REPORT="$D/out/verify-fresh-20261113/systemos/result.json"
export PATH="/opt/unixnu-linux/CommandLineTools/usr/bin:/opt/unixnu-linux/bin:/home/wh1stl3/.local/bin:$PATH"
python3 -B "$D/scripts/build-enuma-verified-root-archive.py"
```

成功一轮耗时 4.24 秒、exit 0。前两次分别因 `cc` 和随后 `as` 从目标工具链目录选中而失败，均在替换归档之前；脚本现对宿主验签库使用 `/usr/bin/cc` 和宿主 PATH。三次日志分别为 r2 输出根目录的 `build-verified-root-archive-20261203.log`、`build-verified-root-archive-20261203-r2.log`、`build-verified-root-archive-20261203-r3.log`。

成功的工作目录为 `tree/build/verified-root-provider/run-4s9mdk2p/`：`archive-result.json` 保存两份报告与输入摘要，`provider/result.json` 保存各条编译命令、对象哈希和符号集；`libShengUfs.input.a` 为原始 r64 归档（SHA-256 `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`）。合并后的 `tree/build/sheng-ufs/libShengUfs.a` SHA-256 为 `4b2023973443748b97347808e4d365497d621e00ea7acf922aec9f62ee7b9bbb`；成员按序为 `NativeUfs.o`、`verified_root.o`、`xnu_crypto.o`、`provider.o`。`llvm-nm` 显示 `_verified_root_key`、`_verified_root_policies`、`_verified_root_policy_count` 位于 `provider.o`；`_vr_open`、`_vr_verify_block` 位于 `verified_root.o`，`_vr_xnu_crypto` 位于 `xnu_crypto.o`。这只是归档定义，不是最终链接归属证明。

## 重链结果

只重放一次链接，未重编对象。根据本轮 `.LDFLAGS`、1,006 条 `link.filelist`、XNU `MakeInc.kernel:190-193,235-238` 的非 LTO 对象顺序，以及固定基座 `build-xnu-4k-baseline.sh:591-778` 按本轮配置选出的归档次序构造 `clang++` argv；另加 `-Wl,-map,...`。精确 argv、cwd、退出码和单调时钟耗时位于 `out/live-fullbuild-20261203-r2/verified-root-relink-20261203.json`，实际命令日志为同名 `.log`。这是按规则重构的链接命令，不是原失败链接命令的执行跟踪。

重链耗时 **1.799 秒**、exit **1**；首个错误是 `verified-root-relink-20261203.log:4-6` 的 `_native_ufs_store_open` 重复定义：`libShengUfs.a(NativeUfs.o)` 和 `libRamBlock.a(EnumaRamBlockStore.o)` 都提供该符号。源码位置分别为 `candidates/shengufs-r64-source-20261129/Source/native/NativeUfs.cpp:1746` 和 `package/EnumaRamBlockStore.cpp:6`。本轮停止于该新阻塞，没有删除成员或修改存储行为。`mach.development.bcm2837.unstripped.noctf` / `native.macho`、`kernel/kernel.macho` / prelink 均未生成，故无这些产物哈希，也不声明完整链接、功能等价或可部署。

独立 verifier 如需复跑，应先在隔离副本准备同一 r2 树和真实报告，执行上方 provider 命令及 `llvm-ar t`、`llvm-nm --defined-only`；然后用记录的 JSON argv、同一 `unixnu.kernel.linux_env`、原 cwd 重放链接，核对首个错误；在基座目录执行 `python3 scripts/porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma --base origin/main`。不得对共享 r2 树覆盖原证据或将本次失败写成完整构建通过。
