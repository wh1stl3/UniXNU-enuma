# SYS 179 CoreAccessories 绕过 r2 单次 boot（2026-11-28）

`self-checked`：本记录作者执行设备识别、镜像校验和单次 boot；屏幕观察分别
来自用户口述和主控提供的 vision 抽帧核读。正式阶段不提升。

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

随后主控转述用户对本次 r2 上机的直接口述（`self-checked`，不是 vision 对
8 分钟画面的核读）：

- boot 一段时间后出现 Apple logo，诊断文本页消失。
- logo 下方**没有进度条**；屏幕只有 logo，没有任何进度指示。
- 画面在 Apple logo 停留至少 8 分钟，始终静止；无重启、无闪烁。

## vision 抽帧核读

主控提供的 vision 结果来自
`C:\Users\Administrator\AppData\Local\Temp\opencode\enuma-boot-video-20261128\`：
119 张抽帧、1 fps、1080×1920；**不是逐帧全量核读，画面未覆盖完整屏幕**。
本记录作者另行查看了 `frame_0090`、`0100`、`0105`、`0109`–`0111`、
`0119`，并核对以下所列帧的 SHA-256；未重新调用 vision，也未访问设备。
视频和帧不入 Git。

- `frame_0090`、`0100`、`0105`、`0110` 均见
  `BB2: in=1 out=1 | BB6: in=1 out=0` 和
  `BB seq(last16): D1 D2 DD`。
- `frame_0110` 面板读数：

  ```text
  CRASH exit=10 crash=5 ovf=0 gen=258
  mobileactivationd p=7c r=5 s=5 n=2:5 pc=100e16ac0 lr=100e16ac0 e=4 x=4 c=4
  backboardd p=22 r=0 s=0
  SpringBoard p=5 r=0 s=0
  SR: ret=12 first=0
  USTACK: n=4 pc=00000001009bdac0
  USTACK[00]: 00000001009bdac0 00000001008253bc 00000001c0d0e228
  USTACK[03]: 0000000000000000
  ```

  另见 `HID: props=1`、`TOUCH HID reports=0 | digitizer properties: observed`
  和 `XNU msgbuf dropped chars=0`。`p` 为面板十六进制字段，PC/LR 和 USTACK
  地址为未做 slide 调整的原始值；一次性 USTACK 不能直接与最新崩溃行配对。
  `frame_0100` 的 `mobileactivationd` 行为 `p=6c`、`e=3 x=3 c=3`，
  `frame_0105` 已为 `p=7c`、`e=4 x=4 c=4`：采样窗口内有多次同名
  exec/exit/信号型崩溃记录，与反复崩溃重启一致，但不证明此循环持续了
  logo 后的全部 8 分钟。
- `frame_0110` 仍为诊断页；vision 报告 `frame_0111` 起切为白色 Apple
  logo，至 `frame_0119` 的抽帧可见画幅内没有进度条或文字叠加。由于画幅
  截断，画面外内容不能由视频排除；完整屏幕无进度条及静止至少 8 分钟是
  上述用户口述，而非这段抽帧单独证明。
- 顶部背景日志的可见片段（`frame_0090`，右侧有截断）：
  `enuma-exec: pid=99 comm=CircleJoinRequested`、
  `enuma-exit: pid=99 st=0 sig=0 comm=CircleJoinRequested`、
  `enuma-exec: pid=100 comm=xpcproxy`、
  `Sandbox: no system group container path found for group "systemgroup.com...`
  （末尾为截断提示，不补全组名）。`frame_0110` 顶部另见
  `enuma-ex: ok=248 fail=2` 和 `enuma-ex: rnoent=2`。这些仅作背景，不作归因。

抽查帧的 SHA-256：

| 帧 | SHA-256 |
| --- | --- |
| `frame_0090.png` | `f0a9deaa0f1163725eb68c4eafe2cfa796b0d01ac236c6d69737ba1ac303462c` |
| `frame_0100.png` | `0f5c002b1dc2f9f283b024740a54052d6339101b535ca3ef3b83c6a2374224e4` |
| `frame_0105.png` | `a8e31cd04d3461f1c6423d326e7588d03174ce17e7b42d790d33b9df13a10d76` |
| `frame_0110.png` | `3cc11059798a479fa159cc9690745d535dd3a83ec5cf40cbe6e61fc55c3b07ae` |
| `frame_0111.png` | `0d0bc8d24e4ec17d0bf758a8be23edcda39c9c2fc0428cb7e266f17d30b2c88b` |
| `frame_0119.png` | `190434876b6e11ae7b488f10be92b0ea3f21ff5ffb86a43f663ae01497b704e5` |

## 判读与边界

相比 r1 的单次 D1 样本，r2 的 D1、D2 和 DD 计数支持 block 2 包装器曾有
返回事件、block 6 包装器曾有进入事件；至最后诊断页样本未记录 DE。它们
与「绕过生效，进入 `StartWindowServer` 后在 block 6 内绘制 logo 并等待」
的主控判断一致，可作为下一步调查假设。

不过，[探针范围](bb-kdebug-trace-20261128.md#范围与判读)按进程名累计，
不区分 PID、线程或实例；DD 只表示第 6 包装器的进入事件，弱符号 guard
可能跳过 `StartWindowServer`。未提供精确
`text-fixup: backboardd+0x23bcc` 应用日志，D2 不能单独证明 fixup 命中；
抽帧也没有证明 logo 的绘制者、后续是否产生 DE，或确定等待对象。因此不能
把样本计数直接写成「同一线程仍停在 block 6」的已证结论。logo 出现和
诊断文本消失说明显示路径已产出画面并接管屏幕；可见画面静止不证明内部
所有服务停止。`mobileactivationd` 的多次崩溃也不能等同于 logo 停滞根因。

下一步需要 fixup 应用日志及能绑定实例、线程和调用点的 live diagnostics
或串口证据；这不是新的设备操作授权。GUI 交互、触控和持久化仍未验证。
