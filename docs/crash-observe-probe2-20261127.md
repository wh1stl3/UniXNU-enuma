# 崩溃观测探针 v2：固定四槽改名单（2026-11-27）

`self-checked`，仅主机侧。未接设备、未建 claim、未刷写、未 push；没有设备启动、
运行期 Data、`mobileactivationd` 退出原因或持久化证据。本文件只记录候选构建、
成员替换、主机 fixture、提取内核反汇编和两次构建一致性，不提升阶段。

## 候选与基线

- 基线：`out/crash-observe-20261127-r1/boot.img`，169,951,232 B，
  SHA-256 `5af3a277ebdd60063e230a0f3d9e159996dcbd0b111c433a58b223d7e2a45262`；
  payload `2139d1839202cc3616c68dd987c749e0cef06a81b0e0d70fabab43686f3dc32a`；
  内核成员 `672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec`；
  seed r2 `5df2cc5ee9a1bf01f67a12864bf30793d85917b527c7bd31ad96f22a76fe756a`。
  主控当轮说明设备上运行的就是这个镜像；本仓没有该次启动的 observation 文档。
- 新候选：`candidates/crash-observe-probe2-20261127/`。r1 候选目录与
  `out/crash-observe-20261127-r1/` 未改动，旧 r2（seed r3）输出未触碰。
- 做法：以 r1 `boot.img` 的 ramdisk 为底，只替换 `Payloads/kernel.macho`，
  再用 r1 同一条官方 `unixnu` `bootimg.build` 链（同 board 目录、local build
  config、`soc:sm8250` module、FD 与 DTB）重打包。seed 保持 r2，**未使用 r3**。

## 唯一改动

固定四槽由 `mobileactivationd`、`launchd`、`backboardd`、`SpringBoard` 改为
`mobileactivationd`、`containermanagerd`、`securityd`、`lsd`。涉及三处码表和
主机 fixture：

| 文件 | 位置 | 改动 |
| --- | --- | --- |
| `proc-events.h` | `enuma_bp_fixed_slot`、`enuma_bp_fixed_classify()` | 三个枚举名与三条字符串比较 |
| `proc-recorder.inc` | `enuma_bp_is_fixed_name()` | 三条固定名（淘汰保留规则） |
| `proc-page.inc` | `enuma_bp_fixed_names[]` | 第 23-26 行四个行标签 |
| `test-crash.c` | fixture | 常量、行名和整表淘汰断言 |

与 r1 候选的 `diff -u` 只有上述名单行和 fixture 断言；`enuma_bp_classify()`
（既有三槽 display/run-state ABI）保持 `launchd`/`backboardd`/`SpringBoard`
不变，因此 display-chain 与 run-state 读取路径不受影响。

未改动：采集点（仍在 `proc_prepareexit()` 既有非 shadow 块）、双守卫
（`p == current_proc()` + `find_user_regs(current_thread()) != NULL`）、
`proc_best_name()`、表结构与字段、锁协议、动态槽逻辑、行数预算与行位置
（仍写 `main[22..29]`，`main[21]`/`main[30]` 不写）、诊断页其它行、内核其它
部分、seed、ADT、trustcache、boot args。

源码哈希（本候选）：

| 文件 | SHA-256 |
| --- | --- |
| `proc-events.h` | `9dde2d3885f06d3a7eaf6f31d62b543b5aa0f25034fbfef74d1842619500c3cf` |
| `proc-recorder.inc` | `13070e6d5856a07065cfbe281315977180be807d30fa3b102aae2a43ab58720a` |
| `proc-page.inc` | `72880213f82c2bce16db16b327998ba2cc8b46aee1d2fcd1203d7db31c1687c8` |
| `test-crash.c` | `a1e484e46fe85248fad47baeb159a1d795f88c691f555c1f6b8a722483f64b6a` |
| `build.py` | `7db10c915cb6109b5613e923efb3e27979962fb41408d802be7478f1a91948a0` |

## 构建产物

`out/crash-observe-probe2-20261127-r1/`（忽略目录）：

| 产物 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `457a957a8af95cd88bc8961ebd0f598983964b1c157f7c10491298c3d24b8b3b` |
| `payload.img` | 167,772,160 | `77010025b9e99cc9bd5105d8163ef72ccd0e47c488c61e9a712914dfba935d38` |
| `Payloads/kernel.macho` / `prelink.macho` | 124,796,928 | `1f365ca2be63a3e26d73a0ee48c25998ffe1a8bfb41844c88462d68bc045449c` |
| `boot.json` `kernel_sha256`（boot header shim） | — | `4c7586e0346ae29aff334fc49426df923623a878a64ef0e382abf3351bce0d31` |

`boot.img` 槽位余量 = 201,326,592 - 169,951,232 = **31,375,360 B**（与 r1 相同）。

### 成员对照

| 成员 | r1（设备基线） | 本候选 |
| --- | --- | --- |
| `unixnu.toml` | `f02c3300…9578` | `f02c3300…9578` |
| `Payloads/kernel.macho` | `672f5342…9eec` | `1f365ca2…449c` |
| `Payloads/kernel.macho.adt` | `1fb896cf…7457` | `1fb896cf…7457` |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…23a7` | `7416ca4f…23a7` |
| `Payloads/scratch-data.img` | `5df2cc5e…756a` | `5df2cc5e…756a` |

配方对替换前后各五个成员逐一重新提取并核对哈希，断言变化集合恰为
`["Payloads/kernel.macho"]`。boot header 的 kernel/ramdisk/FD/DTB 字段与 r1
逐项相同；非 ramdisk 的 boot 字节除 32 字节 header id（ramdisk 改变导致
SHA-1 变化）外与 r1 相同。

## 二次构建一致性

修好配方后两次**完整**构建（各自从空的输出目录开始）产物逐字节相同：
`boot.img`、`payload.img`、`prelink.macho` 三者两次都是上表哈希；三个重编
目标文件 `kern_exec.o`/`kern_exit.o`/`video_console.o` 四次构建也全部逐字节
相同。

透明记录第一轮不一致及原因：

- 未做 mtime 固定时，两次构建的 `boot.img` 分别是
  `228d9558…7e02` 与 `71c1aac2…833a`，`prelink.macho` 分别是
  `3b97c19c…9511` 与 `d2dd6184…a87c`；目标文件本身相同。
- 差异只在调试元数据：`LC_SYMTAB` 中 `video_console.o`、`kern_exec.o`、
  `kern_exit.o` 三条 `N_OSO` 的 `n_value`（记录 `.o` 的 mtime）不同（共 4 字节），
  由此 `__LINKEDIT` 变化，prelink 再派生出的 `_PrelinkKCID` 变化（`__PRELINK_INFO`
  内 21 字节）。18 个 segment 中其余 16 个（含 `__TEXT`、`__TEXT_EXEC`、
  `__DATA`、`__PLK_TEXT_EXEC` 等全部可加载内容）逐字节相同。
- 因此配方在 link 前把这三个 `.o` 的 mtime 固定到 `315532800`
  （1980-01-01T00:00:00Z）。这是构建配方行为，不改变任何指令、数据或探针逻辑。

## 主机测试（ASan/UBSan）

```
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-probe2-20261127/build.py \
  out/crash-observe-probe2-20261127-r1'
```

`compile-test-crash.log` 为空（`-Wall -Wextra -Werror` 无告警），
`test-crash.log` 为 `crash observe: name, guards, aggregation, dynamic ovf,
saturation and 119-column checks pass`，exit 0。fixture 覆盖原有八项，并新增：

1. `enuma_bp_fixed_classify` 对新四个名字返回对应枚举，对
   `launchd`/`backboardd`/`SpringBoard` 返回 `-1`；
2. `enuma_bp_is_fixed_name` 对新四个为真、对旧三个为假；
3. 空表时 `main[23..26]` 依次出现新四个名字且为 `not observed`；
4. 32 项表满淘汰后，`mobileactivationd` 与
   `containermanagerd`/`securityd`/`lsd` 都仍在表中。

`enuma_bp_classify` 到既有三槽的映射（对 `junk` 名字）仍在 fixture 中断言，
证明 display/run-state ABI 未变。

## 提取内核反汇编核对

`kernel-check.json` 记录实际值；对应 `probe2-*.log`。

- `llvm-nm -u` 对 `native.macho` 与 `prelink.macho` 均为空：**零 undefined**。
- `_proc_prepareexit` 中 `_enuma_bp_capture_exit` 与 `_enuma_bp_record_exit`
  各恰 1 条 `bl`。
- `_enuma_bp_capture_exit` 中 `_current_proc`/`_current_thread`/`_find_user_regs`
  各 1 条；`_machine_thread_pc`/`_get_useraddr`/`_backtrace_user`/`_copyin`
  各 **0** 条。
- `_enuma_bp_record_exit` 仍是 1 条 `_lck_spin_lock` + 1 条 `_lck_spin_unlock`；
  `_enuma_bp_proc_snapshot` 仍是 1 条 `_lck_spin_try_lock`。
- 从 `_enuma_bp_refresh` 反汇编中，`_enuma_bp_entry_line` 的 7 个调用点前四个
  名字参数按顺序解析为 `mobileactivationd`、`containermanagerd`、`securityd`、
  `lsd`；三个 cstring 字面量都在 `__TEXT,__cstring` 中。
- `_enuma_bp_classify` 的 3 个 cstring 引用仍解析为
  `launchd`、`backboardd`、`SpringBoard`（既有三槽 ABI 未变）。

## 未验证

- 没有设备启动：`containermanagerd` 是否 exec、`securityd`/`lsd` 是否起得来、
  `mobileactivationd` 的退出原因、PC/LR、`st=5 sig=5` 成因均无运行期数据。
- 没有证明第 23-26 行在真机上的实际像素内容、GUI 接管停刷、锁在真实中断/抢占
  上下文中的行为，或 `find_user_regs` 返回的保存状态是否对目标线程最新。
- 主机测试是 host fixture，不是 XNU 锁语义或运行期生命周期测试。
- 本候选与最终 diff 未经独立 `reviewer`/`verifier` 复跑；设计依据仍是 r1
  文档所述的既有 deep 审查，不自动覆盖本最终镜像。
- 没有 claim、刷写、push、阶段提升。

## 复跑命令

```
# 只重跑 fixture（对已有输出目录）
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-probe2-20261127/build.py \
  out/crash-observe-probe2-20261127-r1 --tests-only'

# 设备记录门禁
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/UniXNU && \
  /home/wh1stl3/.local/bin/python3.11 scripts/porting-record.py check \
  --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe'
```
