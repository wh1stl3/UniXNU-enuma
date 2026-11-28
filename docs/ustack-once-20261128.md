# mobileactivationd 一次有界用户回溯（2026-11-28）

> 下方「仅主机」是构建当时的范围；后续观察见文末。

`self-checked`，仅主机；最终 diff 尚待 `deep_reviewer` 审查，构建及 fixture
尚待独立 `verifier` 复跑。没有设备访问、claim、刷写、push 或阶段提升。

## 实现与边界

- 指定基线为 `out/keystore-panel-20261127-r1/boot.img`，
  SHA-256 `0925a3249304b5f99fcb7ea21ffa471608e05f946629085ed9647bb56f8d2a7c`。
  只从原有非 shadow 的 `proc_prepareexit` 探针块增加一处 helper 调用；先走原
  `enuma_bp_capture_exit`、`enuma_bp_record_exit` 和原样的 `enuma-exit` 输出，
  再执行新增 helper。`event.name` 是前者从 `proc_best_name(p)` 复制的标量名称。
- 当且仅当 `p == current_proc()`、完整名称等于 `mobileactivationd`、
  `WIFSIGNALED(rv)` 且 `WTERMSIG(rv) == SIGTRAP`，原子交换一次性门禁；
  首个满足者置位后调用一次 `backtrace_user(bt, 12, NULL, &info)`，失败
  （`info.btui_error != 0`，包括已有部分帧）或零帧输出 `n=0`，无重试。
  对成功结果只输出返回的最多 12 个十六进制地址，先拼为一个字符串，再一次
  `printf` 输出 `enuma-ustack: n=<n> 0x<f0> ...`。没有输出用户栈数据内容。
  有效进程名以 `proc_best_name` 的完整 32 字符缓冲为准，而不是截断的 `p_comm`。
- **这是新增的一次有界回溯，不是复用现成数组。** 基线普通退出路径原有的
  `kern_exit.c:2000-2003` 两帧 `backtrace_user` 调用点不变，仍受原有分支条件
  控制；`_proc_prepareexit` 内保留一处原调用，新增 helper 内另有恰一处新调用。
- `printf` 的 XNU 路径经 `os_log_with_args` 写入 msgbuf：固定 XNU 源
  `osfmk/kern/printf.c:873-904`、`libkern/os/log.c:620-637,703-720,768-790`。
  msgbuf 可加标准时间戳；在不安全上下文锁尝试失败时 XNU 可丢弃消息，缓冲也可
  被后续日志覆盖，本次没有设备证据证明最终消息保留。
- 上游复用：Apple XNU `d8b80295118ef25ac3a784134bcf95cd8e88109f`
  的 `osfmk/kern/backtrace.c` / `backtrace.h`，Apple Public Source License 2.0；
  调用本来已链接的 API，不引入第三方依赖。`backtrace.c` SHA-256
  `48745d26054536cb2e71e7743c97fcf9aefad0ade9a22a2c1f66c4324c90f2b3`。
- 构建使用固定 UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；
  构建前后查询其 origin HEAD 均为 `e7bddb9a7eecdcf81f36da9fa38bd9d4d3f155c2`，
  未更改固定版本。

## 锁与缺页

基线 `exit1` 在 `kern_exit.c:1620-1623` 结束进程转换并释放 `proc_lock` 后进入
`proc_prepareexit`；另一入口 `proc_exit` 也在调用前释放该锁，且传入 `rv=0`。
`enuma_bp_record_exit` 在返回前释放其叶子自旋锁；新增 helper 中既不获取也不
持有该锁。提取内核核对到 recorder 的 lock/unlock 各一处，helper 的两者各零处。
默认 `backtrace_user` 通过 `_backtrace_copyin` 调用 `copyin`
（`backtrace.c:361-364,375-415,512-516`），头文件要求 faultable context
（`backtrace.h:46`）。直接源码路径未发现该探针自旋锁或已知锁序冲突。

**最坏情况是退出线程在此等待用户页缺页完成；12 帧限制不限制等待时间。**
`sig_lock_to_exit` 可在此之前 `task_hold_and_wait` 同任务线程
（`kern_sig.c:3554-3563`）；缺页依赖及完整 VM 锁序不是本机 fixture 能证明的。
这项用户栈读取的最终 diff 必须交 `deep_reviewer`；不能将上述静态核对当作深审。

## 主机产物

`out/ustack-once-20261128-r1/`，仅本地忽略目录：

| 项 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `23a863cecb3d5e0433406d7b02328cfceacee17adff6b50fe80b04157a2d2434` |
| `Payloads/kernel.macho` | 124,796,928 | `ff7b0c41f0825ce26ba671b1c4835f221efe52a3c49c7b096bc6b3a52b06c5f3` |
| `native.macho` | — | `3e4ad7f5caa4fc55ad7797b0713c57e1bca1b659dbef977f2989dad174533ee8` |
| `kern_exit.o` | — | `db828d5a142d9e49b7de8ae218946f3816e3d4c6b7011a45505d56170b243741` |
| `payload.img` | 167,772,160 | `485cb56c4fa9e10e4a16ad20be519445ba1654b7e90521b75c11db92fcd718a7` |

逐成员从两个 boot ramdisk 提取并比较：

| 成员 | 基线 SHA-256 | 新候选 SHA-256 |
| --- | --- | --- |
| `unixnu.toml` | `f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578` | 相同 |
| `Payloads/kernel.macho` | `b532b430a002c3b58b4344ad60c1175d995bc9a8676e3fe726b1587e578e45a8` | `ff7b0c41f0825ce26ba671b1c4835f221efe52a3c49c7b096bc6b3a52b06c5f3` |
| `Payloads/kernel.macho.adt` | `1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457` | 相同 |
| `Payloads/kernel.macho.trustcache` | `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` | 相同 |
| `Payloads/scratch-data.img` | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` | 相同 |

仅内核成员变化；boot header 字段与 shim 相同，ramdisk 外字节除 header id
外相同。槽位余量 `201326592 - 169951232 = 31375360` B。对象 mtime 固定
`315532800`，同路径第二次完整构建所得 boot、内核、native、对象、payload 和
成员哈希全部一致；见 `reproduce.json`。面板布局、AKS、显示、seed、ADT、
trustcache、boot-args 及原 `enuma-exit` 源码均未修改。

## 主机检查

- ASan/UBSan fixture 直接包含生产 `ustack.inc`，覆盖非目标名、不同 `proc`、
  非 SIGTRAP/正常退出/stopped status、第二次不触发、零帧、部分帧加错误时
  `n=0`、超过 12 个源帧只取前 12 个、32 个并发触发只执行一次；exit 0。
  这只验证 mock，不验证 XNU 中断、页故障或任务生命周期。
- 对**从最终 boot.img 提取的内核成员** `llvm-objdump`：
  `_proc_prepareexit` 的 `proc_is_shadow` 真分支跳过整个探针；非 shadow 分支先
  record，再原 `printf`，再一次 `_enuma_ustack_observe`。
  helper 依次检查 current proc、信号 5、目标名，`ldxr/stxr` 设置 once 并在旧值
  非零时跳走；然后 `w1=12`、`x2=0`，仅一处 `bl _backtrace_user`，随后
  `btui_error` 非零选 n=0，最终一处 `bl _printf`。原
  `_proc_prepareexit` 的两帧 `bl _backtrace_user` 另保留一处。
- `llvm-nm -u` 对 native 和 boot 内核均为空。重编使用基线记录的 clang 命令，
  exit 0：292 条警告，其中新增 helper 的两条是静态数组访问/指针算术
  `-Wunsafe-buffer-usage`；基线日志为 290 条，详情见编译日志。
- 指定 WSL Python 3.11 正式门禁输出 `enuma: 34 structured areas checked`，
  exit 0；它的 `--base` 只比较 base 与 HEAD，不检查未提交的代码路径。
  另用其 `check_changes` 对本候选三个未提交代码路径核对 area 归属及
  findings/evidence，exit 0。两项均仅 `self-checked`。
- 工作树原有的 `EnumaKeyStoreProbe.cpp`、`porting.toml` 等未提交修改保留；
  本候选不改变它们既有内容，只在 `porting.toml` 追加独立 area。

## 复跑

```sh
# WSL root，第一次使用一个尚未构建的输出目录；第二次路径保持相同。
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/ustack-once-20261128/build.py out/ustack-once-20261128-r1
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/ustack-once-20261128/build.py out/ustack-once-20261128-r1 --pass2

# 正式设备记录门禁
cd /mnt/d/Code/PortingiOS/UniXNU
/home/wh1stl3/.local/bin/python3.11 scripts/porting-record.py check \
  --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

第一次运行会拒绝覆盖已有 `boot.img`；独立复跑应选择自己的新输出目录，再以
同一新路径运行 `--pass2`。不同输出路径可能改变 Mach-O 路径/调试元数据，
不以不同路径的整包哈希相同作为判据。目标线程、消息内容与等待时长均未实测。

## 后续实机观察

主控提供：2026-11-28 00:39 刷写本候选 `23a863ce…7a2d2434`，00:50
重启；录像抽帧未见 `enuma-ustack:`，屏上约 87 秒首次出现崩溃
（`c` 0→1）。未见输出不证明探针未执行。相对 keystore-panel r1 为新增一次
用户回溯的单项观测增量。该候选未经独立审查；本次整理未访问设备或重新核读
录像，`self-checked`，阶段不提升。
