# 崩溃观测探针 v4：停止三组周期打印（2026-11-27）

`self-checked`，仅主机侧。未接设备、未建 claim、未刷写、未 push；没有设备
启动、console 输出、Data 挂载、`mobileactivationd` 退出原因或持久化证据。
本文件只记录候选构建、成员替换、提取内核/字符串核对和两次构建一致性，
不提升阶段。

## 候选与基线

- 候选源码：`candidates/crash-observe-probe4-20261127/`。
- 基线：设备当前运行的 `out/crash-observe-20261127-r2/boot.img`，
  169,951,232 B，SHA-256
  `df216ffe2f2d75f744fb366ca0805d2f206a614f7768aaa8551128fc308dabc8`；
  payload `6bf14a5b993c011b7947e444396822a692cc3e84a811565afe9103cf09f1f4b0`；
  内核成员 `672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec`
  （124,796,928 B）；seed r3
  `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2`
  （2,211,984 B）。
- 做法：以 r2 `boot.img` 的 ramdisk 为底，只替换
  `Payloads/kernel.macho`，再用 r2 同一条官方 `unixnu` `bootimg.build`
  链（同 board 目录、local build config、`soc:sm8250` module、同一 FD/DTB）
  重打包。seed、ADT、trustcache、`unixnu.toml` 与 boot arguments 未动。

## 唯一改动

审计依据：`docs/instrumentation-audit-20261124.md:26` 指出 `enuma-ipc` 四行
与 `enuma-att`、`enuma-ctl`、`enuma-bb` 属 `EnumaBbScan.inc` 的
framebuffer 定时报告。当前 display-chain r2 内核的实际调用点已核对为
`out/bootprogress-display-chain-20261126-r2/EnumaBbScan.inc:174-176`，
位于 `enuma_fb_dump()` 的**周期**分支内：

```c
	enuma_ctl_dump();
	enuma_att_dump();
	enuma_ipc_dump();
```

候选只在这三个产生点删除调用，并留三行注释说明原因；三组打印的
`printf` 全部位于各自的 `*_dump()` 函数内，没有与其它输出共用产生函数，
因此不需要动 `EnumaControl.inc` / `EnumaAttempt.inc` / `EnumaIpc.inc`。

| 文件 | 位置 | 改动 |
| --- | --- | --- |
| `candidates/crash-observe-probe4-20261127/EnumaBbScan.inc` | 原 `:174-176` | 删除三行 `*_dump()` 调用，加三行注释 |

候选文件 SHA-256：
`d28bc63774557f86354c2a93ca76e3b4257fa933d1bfd72a62de17f1514f0273`。

保留：

- 计数/状态更新逻辑：`enuma_ctl_record()`（仍在 `enuma_bb_record()` 内调用
  一次）、`enuma_att_record()`、`enuma_ipc_record()` 及全部计数变量。三个
  stock include 与 r2 链接时逐字节相同（`EnumaControl.inc`
  `34c4272f…`、`EnumaAttempt.inc` `9cf4fb23…`、`EnumaIpc.inc`
  `df1a0d2b…`），候选没有覆盖它们。
- 一次性输出与其余周期输出：`enuma-exit:`、`enuma-exec:`、`enuma-ps:`、
  `enuma-ex:`、`enuma-fb:`、`enuma-bb:`、`enuma-mt:`、`enuma-fx:`、
  `enuma-bp` 等全部保留；`_enuma_fb_dump` 中
  `_enuma_matchcnt_dump` / `_enuma_fixup_report` / `_enuma_ps_dump` /
  `_enuma_ex_dump` / `_enuma_bp_run_once` 仍各 1 次调用。
- 面板、固定槽/动态槽、采集点、双守卫、锁协议、seed、ADT、trustcache、
  boot arguments：除上述三行外，所有参与重编的源文件与 r1/r2 探针内核
  对应文件逐字节相同（见下表）。

| 源文件 | SHA-256（与 r1 探针内核相同） |
| --- | --- |
| `kern_exec.c`（生成） | `2fef02c0dd2629119d9767537d73017087ac9d83c4005607e3b933b86826e34c` |
| `kern_exit.c`（生成） | `e994a3cabfc72c65e8246b5c5c9c7f91f0a4d13de87f777f95183f9f4a731dee` |
| `EnumaProcExecReport.inc`（生成） | `f16f584ca8e3e1ff8f75985411db06abb99ae279ff4099a8680403df5f3815ee` |
| `EnumaBootProgress2.inc` | `665f4e9b910a4fc2ac2324a9460ad59008fa3a78feb57e5d6faa81ae3148d2d2` |
| `proc-events.h` | `4fc2f0387b14cc77e13e2b93ba102981db4b132958e8f4002bdcba8ebea855e4` |
| `proc-recorder.inc` | `b5158184464827603d08726f11d772ae91bc5426471aaba643b3d82ee96e0a04` |
| `proc-page.inc` | `ddf776936a8c013f1d1ecc577c712ce598eaea62e099133d3d5eef6cfe226c6f` |
| `sample.inc` | `605133446a096bf9cb691870b2fa2cb5e480f531e4fc05ce111dfc7ae0e379ba` |
| `display-page.inc` | `e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774` |
| `renderer.inc` | `4b688510bb15108460ba5c6d7a1a5bdc1d99537ff75657b40569102538766191` |
| `refresh.inc` | `86d9f88022ba30eb3c1fe41ce00577d741ff790bacf55f013f65a350d0bd2479` |
| `page.h` | `d7201acc2329721eb7cd2f67e4b08ab1a3b107b62239f59990ac3846c68071e6` |
| `video_console.c` | `81b4fe597a6ac4b1ace16be18e2e3d8934882bdb8aa6578324d25f747c419dc5` |

## 构建产物

`out/crash-observe-probe4-20261127-r1/`（忽略目录）：

| 产物 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `c18f9bf907bd926ed179aa791e577c43582b1352e946b0cc097017f5caccd232` |
| `payload.img` | 167,772,160 | `dab607d9b4248ef74a0eacf1478f47b8347e3d28f805a7a7d4c4d4e166beed6d` |
| `Payloads/kernel.macho` / `prelink.macho` | 124,796,928 | `02eaea2412f6737121949a64b73f930bf8c1fe16b5eda95d0c2905f00c539440` |
| `boot.json` `kernel_sha256`（boot header shim） | — | `4c7586e0346ae29aff334fc49426df923623a878a64ef0e382abf3351bce0d31`（与 r2 相同） |

`boot.img` 槽位余量 = 201,326,592 - 169,951,232 = **31,375,360 B**。

### 成员对照

| 成员 | r2（设备基线） | 本候选 |
| --- | --- | --- |
| `unixnu.toml` | `f02c3300…9578` | `f02c3300…9578` |
| `Payloads/kernel.macho` | `672f5342…9eec` | `02eaea24…9440` |
| `Payloads/kernel.macho.adt` | `1fb896cf…7457` | `1fb896cf…7457` |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…23a7` | `7416ca4f…23a7` |
| `Payloads/scratch-data.img` | `2cf7601d…35e2` | `2cf7601d…35e2` |

配方对替换前后各五个成员逐一重新提取并核对哈希，断言变化集合恰为
`["Payloads/kernel.macho"]`。boot header 的 kernel/ramdisk/FD/DTB 字段与
r2 逐项相同；除 ramdisk 整段和 32 字节 header `id`（ramdisk 改变导致
SHA-1 变化）外，boot 字节与 r2 相同；内嵌 ramdisk 等于新 `payload.img`。

## 二次构建一致性

透明记录：第一次构建在 post-link 字符串检查处中止，原因是我把本内核并不
存在的 `enuma-fbfill` 误列为必需保留项；当时尚未打包 `boot.img`，该目录
保留为 `out/crash-observe-probe4-20261127-r1-aborted-gate/`。修正检查项后
才做下面两次完整构建。

- 同一输出路径 `out/crash-observe-probe4-20261127-r1` 两次完整空目录构建
  （第一次目录已改名保留为 `…-r1-run1`）产物逐字节相同：`boot.img`
  `c18f9bf9…`、`payload.img` `dab607d9…`、`prelink.macho` `02eaea24…`。
  三个重编目标文件也逐字节相同。
- 另一次构建到不同输出路径 `out/crash-observe-probe4-20261127-r1-verify/`
  得到 `boot.img` `6c0d86f7…`、`payload.img` `106b9717…`、
  `prelink 95f1420c…`。逐 segment 比较：18 个 segment 中仅
  `__TEXT`、`__LINKEDIT`、`__PRELINK_INFO` 不同，其余 15 个
  （含 `__TEXT_EXEC`、`__DATA`、`__PRELINK_TEXT`、`__PLK_TEXT_EXEC`、
  `__PLK_DATA_CONST` 等全部可加载内容）逐字节相同。`__TEXT` 的差异只有
  2 字节，位于 Mach-O load command 元数据；`__LINKEDIT` 为调试信息，
  `__PRELINK_INFO` 为 KCID。即不同输出路径没有改变任何指令或数据；因此
  “二次一致”以同一输出路径的两次构建为准。

## 提取内核与字符串核对

`kernel-check.json` 记录实际值；对应 `probe4-*.log`。

- `llvm-nm -u` 对 `native.macho` 和 `prelink.macho` 均为空：**零 undefined**。
- 以 r2 内核成员为基线提取 `__TEXT,__cstring` 的 `enuma-` 格式串：
  候选恰少 10 行，且**只有**这 10 行：
  `enuma-ctl:` 三行、`enuma-att:` 三行、`enuma-ipc:` 四行；其余 69 行
  逐项相同。对整个内核做 `strings -a` 复核：三组前缀各 0 次（基线分别
  为 3/3/4 次）。因此三组打印的任何一行（含 `[com]`）都不会再从内核产生。
- `_enuma_fb_dump` 中 `_enuma_ctl_dump`/`_enuma_att_dump`/
  `_enuma_ipc_dump` 调用各 0 次；`_enuma_matchcnt_dump`、
  `_enuma_fixup_report`、`_enuma_ps_dump`、`_enuma_ex_dump`、
  `_enuma_bp_run_once` 各仍 1 次。
- 固定槽/动态槽：`_enuma_bp_refresh` 仍有 7 个 `_enuma_bp_entry_line`
  调用点，前四个解析为 `mobileactivationd`、`launchd`、`backboardd`、
  `SpringBoard`（与 r2 相同）；行数预算与动态槽逻辑所在源文件未变。
- 崩溃探针：`_proc_prepareexit` 中 `_enuma_bp_capture_exit` 与
  `_enuma_bp_record_exit` 各恰 1 条调用；`_enuma_bp_capture_exit` 中
  `_current_proc`/`_current_thread`/`_find_user_regs` 各 1 条，
  `_machine_thread_pc`/`_get_useraddr`/`_backtrace_user`/`_copyin`
  各 **0** 条；`_enuma_bp_record_exit` 仍 1 锁 1 解锁，
  `_enuma_bp_proc_snapshot` 仍 1 次 `_lck_spin_try_lock`。
- 计数函数仍在：`_enuma_att_record`、`_enuma_ipc_record`、
  `_enuma_bb_record` 在 `llvm-nm` 中为已定义符号；`mach_msg.o` 仍有 2 条
  到 `_enuma_ipc_record` 的 branch relocation。此链接的
  display-chain `IOUserClient.cpo` 对 `_enuma_att_record` 无调用点，
  与 r2 基线相同（历史 `enuma-att` 全 0）；本候选没有改变这一点。
- 编译日志新增三条 `-Wunused-function`（三个 `*_dump` 变为未被引用），
  不是错误；优化后这些函数与格式串均未进入内核，字符串核对为证。

## 未验证

- 没有设备启动：三组打印在真机 console 上“不再出现”只有静态证据，
  未经屏上观察；其它输出的实际次序、面板像素、GUI 接管停刷也未验证。
- 没有证明去掉周期打印后时序变化（console 输出本身耗时）对后续
  launchd/service 行为无影响；没有 Data、SIGTRAP、SpringBoard 或持久化
  证据。
- 不同输出路径的构建会因 load command/调试/KCID 元数据改变内核成员哈希；
  本候选的 `boot.img` 相对 r2 不是“内核成员仅差 12 字节”的镜像，而是
  重新链接的探针内核（逻辑差异仅三组打印）。
- 本候选与最终 diff 未经独立 `reviewer`/`verifier` 复跑；设计依据仍是
  r1 文档所述的既有 deep 审查，不自动覆盖本最终镜像。
- 没有 claim、刷写、push、阶段提升。

## 复跑命令

```
# 完整构建（WSL root）
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-probe4-20261127/build.py \
  out/crash-observe-probe4-20261127-r1'

# 只重跑 fixture（对已有输出目录）
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-probe4-20261127/build.py \
  out/crash-observe-probe4-20261127-r1 --tests-only'

# 设备记录门禁
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/UniXNU && \
  /home/wh1stl3/.local/bin/python3.11 scripts/porting-record.py check \
  --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe'
```
