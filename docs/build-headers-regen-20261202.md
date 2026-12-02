# enuma 构建头重新生成尝试（2026-12-02）

状态：`self-checked`；生成头尚未执行，不能替代 r64 快照。没有设备操作或修改旧产物。

## 输入与入口

设备仓起始 HEAD `1b36abcac8ee4b9e60017ff638bbab75d91dc2ea`；只读 UniXNU HEAD `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本地 `origin/HEAD` `47657585ad2b357de7d544e7bd94057d0cef6c13`；SoC `166235ec2480ff0992627b7aafa15c65ce6b4efa`；XNU `d8b80295118ef25ac3a784134bcf95cd8e88109f`。基座若干组件子模块有既存改动，不宣称整个工作区干净。

`board.toml` 的 `[kernel]` 选择 arch、SoC、device OS、device 四组补丁。官方 `scripts/unixnu/patches.py:33-65` 先在工作树应用补丁，`scripts/unixnu/kernel.py:170-212` 再执行内核构建；`scripts/build-xnu-4k-baseline.sh:137-143` 的 `installhdrs` 生成 SDK 头，而 `:820-829` 的 kernel make 使用另一 `ios-obj`。XNU `makedefs/MakeInc.top:414-438` 暴露 `exporthdrs`，自动依赖 `setup`，是轻量候选，但本轮未执行，不能据静态分析推断它产出全部 345 项，特别是 13 项 IOKit 构建目录头。

在 `out/headers-20261202/` 内调用官方 `unixnu defconfig` 并用 SoC 本地路径覆盖；私有 `tree/.cache/xnu-work` 从本地 XNU 源 git 克隆固定提交，按当前四组 series 顺序应用补丁，不访问原有 `.cache/xnu-work`。尝试脚本与原始输出分别保留于忽略目录 `out/headers-20261202/regen.py`、`regen.log`；脚本计划使用既有公开源码缓存的 git blob 校验后补回缺省的 DriverKit/TrustCache 源头，但尚未到该步骤。私有脚本不是官方完整 kernel build。

## 实际结果

准备用时 **25.303 秒**，退出码 1；这不是完整内核构建耗时。依次应用 arch、SoC、device OS 补丁及前两个 device 补丁后，最后一个 `patches/xnu/enuma-data-ark.patch:3` 失败：

```text
error: patch failed: bsd/kern/kern_exec.c:7389
error: bsd/kern/kern_exec.c: patch does not apply
```

补丁只有删除和新增行，没有未修改的上下文行；私有树中对应行位于 `bsd/kern/kern_exec.c:8189-8190`。官方 `patches.py:59` 使用普通 `git apply`；在失败后的私有树对该文件单独运行只读 `git apply --check --unidiff-zero` 返回 0，表明零上下文检查选项可以接受此处文本，但它不是官方默认执行方式，且没有据此实际应用或修改补丁。如何在保持所需审查边界下修复此构建阻塞留待后续任务。

| 345 项对照 | 数量 |
|---|---:|
| 内容相同 | 未比对 |
| 内容不同 | 未比对 |
| 未生成 | 未逐项统计；生成阶段未开始 |
| 只在快照里 | 未比对 |

没有差异样例、覆盖率或差异原因结论；当前配置与工具版本能否重现快照尚未验证。原快照保留；未修改官方 `package.sh`、UniXNU 基座、已存在的工作树及设备。
