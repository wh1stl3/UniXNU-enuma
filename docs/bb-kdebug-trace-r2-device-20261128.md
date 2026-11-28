# SYS 179 CoreAccessories 绕过 r2 单次 boot（2026-11-28）

`self-checked`：本记录作者执行设备识别、镜像校验和单次 boot；屏幕观察来自
用户口述、主控转述，非 vision 判读。正式阶段不提升。

## 授权、门禁与操作

- 用户当轮明确授权唯一 `enuma` 执行一次 `fastboot boot`；不授权刷写、
  重启、改分区或访问既有 claim。失败不重试。
- `adb devices -l` 无设备；`fastboot devices` 列出两台，逐一查询
  `getvar product`，恰好一台为 `enuma`，另一台为 `nuwa`，后者仅查询型号。
  序列号不入库。
- 镜像 `out/bb-kdebug-trace-20261128-r2/boot.img`：169,951,232 B，
  SHA-256 `8f1cf5aae9fe4dfffceb02de15d328dd56bfc124c9d80c3f2d4eaa0f83e9b4cc`；
  大小与哈希在操作前核对，创建 claim 前再次核对。
- 主控提供最终候选审验结论：`deep_reviewer PASS WITH CONDITIONS + verifier
  PASS`；具体审查条件、会话及独立复跑命令未提供，本记录作者未独立核对。
  上机前主机快照见 [r2 记录](bb-kdebug-trace-r2-20261128.md)。
- 新 claim `.cache/bb-kdebug-trace-r2-device-20261128-525a9da6cb914cf8af25c000a1d4841a.claimed`
  于 `2026-11-28 18:44:45.1358310 +08:00` 以 `CreateNew` 排他创建；
  已消耗，禁止访问、删除或重放。未访问既有 claim。
- 一次 `fastboot -s <enuma> boot out/bb-kdebug-trace-20261128-r2/boot.img`，
  `2026-11-28 18:44:45.1437883` 至 `18:44:49.3561544 +08:00`：

  ```text
  Sending 'boot.img' (165968 KB)                     OKAY [  3.930s]
  Booting                                            OKAY [  0.131s]
  Finished. Total time: 4.100s
  ```

  exit 0；无重试、刷写、重启或分区操作。该结果仅证明 fastboot 客户端
  报告发送及 boot 命令成功，不证明系统启动到诊断页。

## 屏幕观察与边界

启动后请求用户在约 `18:48:16 +08:00`（距 boot 起点约 211 秒，与 r1 观测
时间对齐）拍摄完整诊断页；主机等待至 `18:48:16.1777969 +08:00`，其间未再
访问设备，也未验证屏幕是否稳定。主机只枚举到 `COM1`，未确认该端口属于
目标设备，因此未打开串口；除上列 fastboot 输出外，无目标串口输出。

随后主控转述用户对本次 r2 上机的直接口述（`self-checked`，非 vision 判读，
本记录作者未独立核读照片）：

- boot 一段时间后出现 Apple logo，诊断文本页消失。
- logo 下方**没有进度条**；屏幕只有 logo，没有任何进度指示。
- 画面在 Apple logo 停留至少 8 分钟，始终静止；无重启、无闪烁。

logo 出现、诊断文本消失说明显示路径已产出画面并接管屏幕；内核控制台文本
不再显示，具体释放机制未独立观测。无进度条且画面静止表明可见启动进度停留
在 logo 画面至少 8 分钟，不证明内部所有服务停止。仅凭此不能归因到具体
block 或服务，也不能证明补丁命中或 D1/D2 的运行时结果。下一步需要 live
diagnostics 横幅或串口证据；这不是新的设备操作授权。GUI 交互、触控和
持久化仍未验证。
