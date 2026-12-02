# 补丁格式审计（2026-12-02）

状态：`self-checked`，仅主机补丁检查；未构建内核、生成头或访问设备。

XNU 基线为 `d8b80295118ef25ac3a784134bcf95cd8e88109f`，私有副本依次应用固定 UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241` 的 arch、SoC `166235ec2480ff0992627b7aafa15c65ce6b4efa`、设备 OS series。除另注外，下表为各补丁单独在该共同基线上运行默认 `git apply --check` 的结果，不等同于全部历史候选的原始前态。

| `patches/xnu/` 补丁 | 原检查结果及原因 |
|---|---|
| `enuma-data-ark.patch` | 失败：无上下文；`--unidiff-zero` 成功；已修复 |
| `enuma-pid1-observer.patch` | 通过 |
| `enuma-pmgr-publisher.patch` | 通过 |
| `enuma-r10-vnode-space-probe.patch` | 通过 |
| `enuma-r11-board-classes.patch` | 通过 |
| `enuma-r11-keystore-probe.patch` | 通过 |
| `enuma-r13-console-throughput.patch` | 共同基线缺历史上下文；原始前态重建并校验 SHA 后通过 |
| `enuma-r14-arm64-cache-probe.patch` | 共同基线缺历史上下文；r13 前态 SHA 校验后通过 |
| `enuma-r15-shared-region-probe.patch` | 通过 |
| `enuma-r16-cpu-calibration.patch` | 共同基线缺历史上下文；r14 前态 SHA 校验后通过 |
| `enuma-r17-exit-probe.patch` | 通过 |
| `enuma-r25-census.patch` | 共同基线缺 r23 exec/exit 上下文；原始前态未就绪，保留原样 |
| `enuma-r26-fbcount.patch` | 共同基线缺 r23 exec 上下文和 `display/NativeLegacyDisplay.cpp`；原始前态未就绪，保留原样 |
| `enuma-r27-fbcount.patch` | 共同基线缺 r23 exec 上下文；原始前态未就绪，保留原样 |
| `enuma-r9-vnode-space-probe.patch` | 通过 |
| `enuma-timebase-probe.patch` | 通过 |

其他补丁使用各自交付记录指定的原始源码（只复制补丁涉及的旧文件到独立检查目录；ArmSmmu4K 按其 runner 先删除 CR），每项均运行 `git apply --check`：

| `patches/isolated/` 补丁 | 原检查结果 |
|---|---|
| `sheng-ufs-boot-progress-guard.patch` | 失败：上下文不足，`--unidiff-zero` 成功；已修复 |
| `enuma-smmu-three-id-20261113.patch` | 通过 |
| `enuma-smmu-route-contexts-20261114-r1.patch` | 通过 |
| `enuma-smmu-route-contexts-issuer-20261114-r2.patch` | 通过 |
| `arm-smmu4k-prepare-range.patch` | 通过 |
| `allocation-facts-20261114-r1/provider.patch` | 通过 |
| `allocation-facts-20261114-r1/table.patch` | 通过 |
| `allocation-facts-20261114-r1/darwinboot.patch` | 通过 |
| `allocation-facts-20261114-r1/xnu.patch` | 通过 |

六项 XNU 共同基线失败项在 `--unidiff-zero` 下也失败，因此不能仅将失败归因为零上下文或行号偏移。r13/r14/r16 的前态由 r13 存档源和反向应用重建，并分别校验原构建脚本内的 SHA-256。

## 补丁与应用后文件 SHA-256

| 补丁 | 旧 SHA-256 | 新 SHA-256 |
|---|---|---|
| `enuma-data-ark.patch` | `e1e3b2c747e6d4636890417e5485cdef2c30a4e04316c2e3f29afb86832a59e0` | `6782c8cb46e47fc1d42de2764b27410c829d25574c5b892ceefff9a3a181f2ab` |
| `sheng-ufs-boot-progress-guard.patch` | `31f5e2c2dba7f803b9ba71ebaa5de86ad1992e2749bcf63e4853b8b097838eb5` | `4c89e6b1e4e78eed4ace1c1bd477f09d331423de47493e301c9fc3282b657cff` |

DataArk 旧补丁以 `--unidiff-zero`、新补丁以默认 `git apply` 分别应用于同一 series 前态，`bsd/kern/kern_exec.c` 逐字节相同，SHA-256 均为 `fc8f44b55f5c1d886458e64f14df37cb9f9a26acbaee7343bc477284710e50c3`。历史 `candidates/data-ark-20261201/build.py` 使用的 `keystore-panel` 输入上，两者均用 GNU `patch --fuzz=0` 成功，结果逐字节相同，SHA-256 均为 `13f50db3d2c3e325883518d1af0a05591945b7056746be6f84e564f97896d351`。为兼容该历史前态，仅保留变更前后一行共同上下文；对两前态的偏移分别为 0 和 150 行。

UFS guard 的旧、新补丁应用后 `NativeUfs.cpp` 逐字节相同，SHA-256 均为 `6b939ccbe27989f70738826edd290e5b7c98e78f01e9fa83121a9beb7ac8bba3`；默认 `git apply --check` 及构建脚本所用 GNU `patch --fuzz=0` 均成功。构建脚本的补丁哈希同步更新；先前 deep 审查绑定旧补丁，**最终新 diff 的 deep review 尚未完成**。

## series 重试

新私有 XNU 树从固定 commit 克隆，按生成头准备任务的四组 series 顺序以普通 `git apply` 重跑：arch、SoC、OS 和三个设备补丁均成功，DataArk 应用后文件 SHA 与旧补丁结果一致。`patches/xnu/series` 的名称和顺序未变。只重跑了补丁准备步骤，未运行头文件生成或比较 345 项。

受跟踪补丁中的 unified diff 上下文行由一个空格前缀加原始制表符构成，`git diff --check` 将这两行视为 space-before-tab；该空格是补丁格式必需的上下文标记，不是源代码缩进修改。
