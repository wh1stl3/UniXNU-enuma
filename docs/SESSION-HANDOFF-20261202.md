# 构建重构交接（2026-12-02）

完整状态、哈希及验证边界见 [build-refactor-status-20261202.md](build-refactor-status-20261202.md)。本次仅整理记录，未构建、未接设备；既有 claim 状态遵循机型 `AGENTS.md` 和各轮记录，不访问、删除或重放已消耗 claim。

## 当前 pin 与产物索引

- 独立 buildkit：`D:/Code/PortingiOS/buildkit`，`86e4c556f74648a5b6f9a63ea8d2a95db6834950`（MIT）；以设备仓 `porting.toml` 为 pin 来源。
- core profile 的独立 verifier PASS（三次构建，主控提供）：`headers.tar` `7b2201d7…`、`kern_exec.o` `f1de13e3…`、`video_console.o` `9feb21a9…`、`libShengUfs.a` `cef82e0a…`、`libRamBlock.a` `6f4fda37…`；完整 SHA-256 见[状态记录](build-refactor-status-20261202.md#core-产物已验证)。
- core 外部输入实体在 `D:/Code/PortingiOS/enuma/external/enuma-core-ext/`；当前构建仍依赖本机 `/root/enuma-step10/offline-sources` 等环境。

## 未完成及下一步

1. `live.py` 完整候选迁移尚未开始：先梳理其实际输入及间接依赖，再基于已复现的 core 节点迁移源码、构建命令、链接、预链接和组包。
2. 补齐外部输入的可获取性与版本固定，刷新完整候选 profile/inventory；按四条要求验证完整闭包，并对照既有镜像及已声明的非确定项。
3. 空间回收尚未执行：先只读预览并排除证据、唯一输入和已消耗 claim，再按现行授权边界处理。

完整候选验收、跨机准备、镜像等价和设备运行均未验证；新设备操作须另获当轮授权。
