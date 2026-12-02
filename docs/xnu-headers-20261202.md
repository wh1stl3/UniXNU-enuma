# 历史 XNU 头文件隔离重建取证（2026-12-02）

状态：`self-checked`；全量构建被信号中断，不声明完整构建或镜像通过。未接设备。

## 输入与范围

- `D:/Code/PortingiOS/UniXNU/.cache/xnu-work` 不存在。另一棵历史目标树 `/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/xnu-work` 的 HEAD 为 `d8b80295118ef25ac3a784134bcf95cd8e88109f`，构建前 `git status --porcelain=v1` 有 95 项，包含修改及未跟踪文件，因此没有在该树运行生成或重置。构建后的状态与构建前逐字节相同；未证明忽略文件或所有文件元数据未变化。
- 在设备仓 `out/headers-20261202/experiment/` 新建 `source/`、`fakeroot/` 和 `build/`，分别复制该历史源码树、历史 fakeroot，并使用独立 `ios-obj`、`ios-sym`、`ios-dst`。这不是干净源码加完整有序补丁的重现，fakeroot 也不是从零生成。没有修改 UniXNU 基座或共享历史树，故无需恢复；不得为此实验运行清空或重置命令。
- UniXNU HEAD 构建前后均为 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，本地 `origin/HEAD` 均为 `47657585ad2b357de7d544e7bd94057d0cef6c13`；未执行网络更新。

## 执行与结果

以 ARM64、BCM2837、DEVELOPMENT、iOS 17 和 Linux 官方工具链环境运行 XNU `exporthdrs`。首轮漏设 `XNU_TOOLCHAIN_BIN`，`iokit/DriverKit/Makefile:62` 调用生成器时报 `/bin/sh: 1: def: not found`；补齐该变量后 make 返回 0。当时 345 项中 332 项原路径相同、13 项原路径未生成。

之后在同一独立输出中运行 `make build`。该进程以 SIGTERM 中断，shell 报 `make_exit=143`；`full-build-time.txt` 记录 1943.80 秒及 `Command terminated by signal 15`，不是成功完成耗时。日志中未发现编译器 `fatal error:` 或 ` error:`；终止原因未确定。不能将这一结果称为完整构建成功。

中断后重新读取 inventory 的 345 个头，与历史文件及新输出在相同相对路径逐个计算 SHA-256：

| 分类 | 项数 |
|---|---:|
| 原路径字节相同 | 345 |
| 原路径字节不同 | 0 |
| 原路径未生成、因此只在快照中 | 0 |
| 快照缺失或与 inventory pin 不符 | 0 |

输出树总计 1,279 个 `.h` 文件，其中 934 个不在该 345 项快照中。`out/headers-20261202/experiment/final-comparison.json` 逐项记录快照和输出的摘要、状态，以及全部输出头的 UTC 修改时间；其 SHA-256 为 `5f7d4e00ecf98719ef0287b55d2d2b3500692fc3a636cf17d11100a9f6ebdd50`。该文件只在本地输出目录保存，不含头文件内容。原路径中先前缺失的典型例子 `DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/config_dtrace.h` 和 `DriverKit/IOService.h` 在中断后的比较中均已生成且相同；没有内容不同的例子。

**结论**：本次保留下来的 345 项输出可以逐字节替代对应快照文件，限于这次比较的内容和路径；没有运行实际消费者验证替换，也未证明固定干净源码、补丁、工具链和新 fakeroot 能完整重建它们。另一项干净源码实验及五项异路径映射的边界见 `docs/build-headers-regen-20261202.md`。

供独立 verifier 复查：核对上述 JSON 的摘要，并对每项重新读取快照和 `experiment/build/ios-obj/<path>` 计算 SHA-256、检查 inventory pin 与 345 项计数；要验证完整构建，需在新的私有空目录按固定源码及有序补丁重建并记录最终退出状态。独立 verifier 尚未执行。
