# 崩溃观测探针（2026-11-27）

> 下方「仅主机」是构建当时的范围；后续实机观察和审查见
> [崩溃与 AppleKeyStore 观察](crash-keystore-observation-20261128.md)。

`self-checked`，仅主机侧。未接设备、未建 claim、未刷写、未 push；没有设备启动、
运行期 Data 挂载、`mobileactivationd` 退出原因或持久化证据。本文件只记录候选
构建、主机测试和静态反汇编核对，不提升阶段。

## 候选与基线

- 候选源码：`candidates/crash-observe-20261127/`。
- 输出：`out/crash-observe-20261127-r1/`（忽略目录，仅作本地证据）。
- 相对 r2：以 `out/seedfix-systemgroup-20261127-r2/boot.img`
  （`e3f86704…12bc`，169,951,232 B）的成员为底，**只替换
  `Payloads/kernel.macho`**。R2 的 `Payloads/scratch-data.img`
  （`5df2cc5e…756a`，2,080,944 B）、ADT（`1fb896cf…`）、trustcache
  （`7416ca4f…`）和 `unixnu.toml`（`f02c3300…`）逐字节保留。
- 相对上次实机启动的 r1（`out/seedfix-systemgroup-20261127-r1/boot.img`，
  `7ba51e3e…`）：r1 -> 本候选**同时**改变了 Data seed（`bba9e4f5…1008`
  -> `5df2cc5e…756a`）和内核观测代码。**这不是相对 r1 的单变量候选**；
  只有相对 r2 才是单变量（仅内核成员）。
- 内核底：display-chain r2 的 `prelink.macho`
  `bc6d2d39…`（该内核已包含 r5 proc-events、display-chain、HID 和
  run-state 对象）；本候选只重编 `kern_exec.o`、`kern_exit.o`、
  `video_console.o`，其余对象、link filelist 顺序和 prelink 参数不变。

## 构建产物

| 产物 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `5af3a277ebdd60063e230a0f3d9e159996dcbd0b111c433a58b223d7e2a45262` |
| `payload.img` / `embedded-payload.img` | 167,772,160 | `2139d1839202cc3616c68dd987c749e0cef06a81b0e0d70fabab43686f3dc32a` |
| `Payloads/kernel.macho` / `prelink.macho` | 124,796,928 | `672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec` |
| `boot.json` `kernel_sha256`（boot header shim） | — | `4c7586e0346ae29aff334fc49426df923623a878a64ef0e382abf3351bce0d31`（与 r1/r2 相同） |
| `kern_exec.c` | 290,537 | `2fef02c0dd2629119d9767537d73017087ac9d83c4005607e3b933b86826e34c` |
| `kern_exit.c` | 116,458 | `e994a3cabfc72c65e8246b5c5c9c7f91f0a4d13de87f777f95183f9f4a731dee` |

`boot.img` 槽位余量 = 201,326,592 - 169,951,232 = **31,375,360 B**。
内核 FAT 成员比 r2 的 `bc6d2d39…`（124,780,544 B）增加 16,384 B；payload
仍为 160 MiB，重打包和成员读取均通过。

### 成员对照

| 成员 | r1（上次实机） | r2（本轮底） | 本候选 |
| --- | --- | --- | --- |
| `unixnu.toml` | `f02c3300…` | `f02c3300…` | `f02c3300…` |
| `Payloads/kernel.macho` | `bc6d2d39…` | `bc6d2d39…` | `672f5342…` |
| `Payloads/kernel.macho.adt` | `1fb896cf…` | `1fb896cf…` | `1fb896cf…` |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…` | `7416ca4f…` | `7416ca4f…` |
| `Payloads/scratch-data.img` | `bba9e4f5…1008` | `5df2cc5e…756a` | `5df2cc5e…756a` |

相对 r2 仅 `Payloads/kernel.macho` 变化；相对 r1 还包含 seed 变化。非
ramdisk 的 boot 字节除 32 字节 header `id` 外与 r2 相同，boot report 的
FD/DTB/kernel/ramdisk/header/address 字段与 r2 全部相同。

## 设计实现

### 采集点与双守卫

- 采集点在现有 `proc_prepareexit()` 的既有非 shadow 插桩块内，没有下沉到
  `psignal`、`sleh.c` 或异常向量。
- 名称统一通过 `proc_best_name(p)`：优先 32 字节 `p_name`，为空才回退
  17 字节 `p_comm`。因此 17 字符的 `mobileactivationd` 不会再被截成
  `mobileactivation`；exec 与 exit 两处都已改。
- PC/LR 只在**两个守卫同时成立**时读取：
  1. `p == current_proc()`；
  2. `find_user_regs(current_thread()) != NULL`。
  然后调用 `get_saved_state_pc()` / `get_saved_state_lr()`；否则该事件
  `pc_valid=0`，面板显示 `pc=n/a lr=n/a`。探针不调用
  `machine_thread_pc`、`get_useraddr`、`backtrace_user` 或 `copyin`。
- `p_exit_reason` 仅在该非 shadow 块内读取；为 `OS_REASON_NULL` 时
  `reason_valid=0`，面板显示 `n= none`。

### 记录结构

`struct enuma_bp_proc_events` 保留原有 3 槽 launchd/backboardd/SpringBoard
结构供 display-chain/run-state 读取，并新增固定 32 项崩溃表：

- `entry[32]` 按 NUL 结尾的 `p_name` 索引；
- 每项含 `exec_cnt`、`exit_cnt`、`crash_cnt`（WIFSIGNALED）、最新
  `pid`、`rv`、`sig`、`p_exit_reason` 的 `ns`/`code`、`pc`、`lr`、
  `pc_valid`、`uniqueid`、`gen`；
- 全局 `exit_total`、`crash_total`、`table_ovf`、`gen`；
- 所有 32 位计数在 `UINT32_MAX` 饱和；`gen` 是最近一次成功记录的事件序号。
- 固定四个名字（`mobileactivationd`、`launchd`、`backboardd`、
  `SpringBoard`）不会被淘汰；新名字优先淘汰最旧的、无 crash 记录的非固定
  项，否则淘汰最旧的非固定项，避免新证据被静默丢弃。

### 锁协议

- 单个叶级 `lck_spin_lock(&enuma_bp_proc_lock)`；
- 锁内只做整数更新、固定长度名字比较/拷贝和固定大小结构拷贝；没有
  `printf`、分配、进程遍历或其它锁；
- 快照侧只用 `lck_spin_try_lock`；忙时本帧返回 busy，不等待；
- `enuma_bp_run_snapshot` 只复制旧的 3 槽和 sidecar，避免把 32 项表放进
  run-state 的栈帧。

### 面板

- 仅写 `main[22..29]`，`main[21]`、`main[30]` 不写；不改
  `PANEL_ROWS`/`DISPLAY_ROWS`/`panel_logs`，不新增定时器或 `thread_call`。
- 由既有 `panel_sample()` 组装，经既有 `enuma_bp_refresh()` 驱动，继承
  既有 GUI 接管停刷；exit/exec 路径不碰帧缓冲。
- 第 22 行：`CRASH exit=… crash=… ovf=… gen=… | pc/lr raw EL0 VA, no slide`。
  `ovf` 是动态候选中未进入 27-29 三行的数量；`pc/lr` 是原始 EL0 VA，
  没有 slide 和符号化。
- 第 23-26 行四个固定槽：
  - `mobileactivationd`：当前每约 10 秒 `st=5 sig=5` 的阻塞服务；
  - `launchd`：PID 1/bootstrap；
  - `backboardd`：显示/render server；
  - `SpringBoard`：GUI。
- 第 27-29 行动态槽：白名单外的 `WIFSIGNALED` 或正常非零退出，按
  `crash_cnt` 降序、同频按 `gen` 降序取前 3 个；其余计入 `ovf`。
- 单行由 `snprintf` 限长到 119 可见列，超长尾部截断，不折行；主机测试覆盖
  最长字段组合。

## 主机测试（ASan/UBSan）

构建输出目录内：

```
/home/wh1stl3/.local/bin/python3.11 candidates/crash-observe-20261127/build.py \
  out/crash-observe-20261127-r1 --tests-only
```

`host-tests.json` 记录实际 argv 和 exit；`test-crash.log` 为
`crash observe: name, guards, aggregation, dynamic ovf, saturation and
119-column checks pass`，exit 0。覆盖：

1. 17 字节 `mobileactivationd` 与 32 字节名字、`p_name` 优先和 NUL 结尾；
2. 同名高频崩溃聚合（5 次不同 pid 的同一名字，`crash_cnt=5`，最新 pid）；
3. 动态槽 5 个候选只显示 3 个，`ovf=2`，同时覆盖 WIFSIGNALED 和正常
   非零退出；
4. `UINT32_MAX` 饱和与 `SAT` 显示；
5. `p != current_proc()` 和 `find_user_regs()==NULL` 两种降级均为
   `pc=n/a`；
6. 32 项表满时的淘汰：固定项保留、被淘汰项被正确重命名，不再保留旧名字；
7. `lck_spin_try_lock` 忙时 snapshot 返回 false，只改第 22 行，23-29 不动；
8. 第 21/30 行不被写、22-29 每行 `< PANEL_COLS`（119 列边界）。

## 提取内核反汇编核对

`kernel-check.json` 记录实际值；对应 `edge-*.log`、`final-symbols.log`、
`native-undefined.log`、`prelink-undefined.log`。

- `llvm-nm -u native.macho` 和 `prelink.macho` 均为空；零未定义符号。
- `final-symbols.log` 中 `_find_user_regs` 为
  `fffffff00ba21304 S _find_user_regs`（已解析）。
- `_proc_prepareexit` 中 `_enuma_bp_capture_exit` 和
  `_enuma_bp_record_exit` 各 1 条 `bl`。
- `_enuma_bp_capture_exit` 中 `_current_proc`、`_current_thread`、
  `_find_user_regs` 各 1 条；`machine_thread_pc`、`get_useraddr`、
  `backtrace_user`、`copyin` 各 0 条。
- 与 display-chain r2 的 `_proc_prepareexit` 外部调用计数比较：base 86、
  new 85；差异仅为 `_proc_ident`（旧 hook -> capture）、`_strlcpy`
  （旧 hook -> capture）和新增 `_enuma_bp_capture_exit`。其余
  `_proc_handle_critical_exit`、`_task_exception_notify`、`_panic`、
  `_proc_unlock`、`_revalidate_text_page` 等计数未变。原函数后段的
  `backtrace_user` 是既有代码，不是本探针新增。
- `_enuma_bp_record_exit` 只调用 `_lck_spin_lock`、
  `_enuma_bp_slot_locked` 和尾跳 `_lck_spin_unlock`（无 printf/分配）；
  `_enuma_bp_proc_snapshot` 只调用 `_lck_spin_try_lock`/`_lck_spin_unlock`。

## 未验证

- 没有设备启动：`mobileactivationd` 的实际退出原因、`p_exit_reason` 的
  `ns/code`、PC/LR 和 `st=5 sig=5` 的成因均未获得运行期数据；本候选不是
  SIGTRAP 修复。
- 没有证明 GUI 接管停刷在真机上的行为、锁在真实中断/抢占上下文中的
  行为、或 `find_user_regs` 返回的保存状态是否对目标线程最新。
- 主机测试是 host fixture，不是 XNU 锁语义或运行期生命周期测试。
- 本候选与最终 diff 未经独立 `reviewer`/`verifier` 复跑；设计（本文件
  “设计实现”部分）依据已有的 Neon 深审 PASS WITH CONDITIONS，但该审查
  不自动覆盖本最终镜像。
- 没有 claim、刷写、push、阶段提升；`main[22..29]` 的实际像素输出、
  Data 挂载、SpringBoard 和持久化仍未验证。
