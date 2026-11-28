# 会话状态（2026-11-28）

实机状态由主控提供，本次整理未接设备；`self-checked`，阶段不提升。

## 设备

- 最新主控转述为 SYS 179 r1 单次上机，见 [观察](bb-kdebug-trace-device-20261128.md)；当前 live 状态未核验。

## 观察与判读

- `mobileactivationd` 崩溃定位至 `_main.cold.5+0x60`，对应 `main:354` 的 `Migration failed.`；具体失败原因未定。见 [记录](crash-keystore-observation-20261128.md)。
- AKS 行显示 `reg=0 pub=1 match=1 aksid=998bcde4175b1d7a`，证明探针报告的注册、发布和自匹配状态。见 [记录](crash-keystore-observation-20261128.md)。
- MCM 使用随机 v4 UUID 目录；预补同名 SystemGroup seed 目录路线已证伪。见 [记录](crash-keystore-observation-20261128.md)。
- once-panel 的一次性用户栈显示 `USTACK n=4`，低 32 位无法单独符号化。见 [观察](once-panel-20261128.md)。
- 11-27 20:39/20:40 刷写观察的路径与哈希不一致，镜像身份未绑定。见 [记录](crash-keystore-observation-20261128.md)。

## 候选状态

- keystore-panel 的本地 `sample.inc` 因既有 sheng 派生文本版权通知边界未纳入提交；仓内候选源码不完整。见 [记录](keystore-panel-20261127.md)。
- 完整地址版 `09dfc4b7acb92a877b42a8c37d75544cc747c3ee1fcc428b77ce46a69f81af5a`：已构建，Astra `deep_reviewer` PASS WITH CONDITIONS，`verifier` PASS，未刷写、未上机。见 [记录](ustack-symbolize-20261128.md)。
- SYS 180 草案已阻塞；SYS 179 r1 已单次上机、r2 已主机构建但待最终审查和独立复跑。见 [r1 观察](bb-kdebug-trace-device-20261128.md)及 [r2 记录](bb-kdebug-trace-r2-20261128.md)（`self-checked`）。

## claim 状态

主控提供：以下各轮均以 `CreateNew` 建立且已消耗，不得访问、删除或重放：
`bootprogress-...`（早期）、`seedfix-display-chain-r1-flash-20261127`、
`crash-observe-r1-flash-20261127`、`crash-observe-r3-flash-20261127`、
`keystore-restore-r1-flash-20261127`、`keystore-panel-r1-flash-20261127`、
`ustack-once-r1-flash-20261128`、`once-panel-r1-flash-20261128`。

新会话不要自动恢复实现或设备操作。
