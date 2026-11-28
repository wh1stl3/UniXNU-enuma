# 同次 USTACK 的 PC 与完整帧（2026-11-28）

> 下方「尚待审查」是构建当时的范围；后续审查状态见文末。

`self-checked`，仅主机；最终 diff 尚待 `deep_reviewer` 审查，最终构建和
fixture 尚待独立 `verifier` 复跑。未接设备、未建 claim、未刷写、未 push，
不提升阶段。

## 范围

主控提供的已有实机结果为 `USTACK: n=4 00995ac0 007fd3bc bb87e228
00000000`；它只保留帧地址低 32 位。崩溃面板的 PC 是最近一次退出，而
USTACK 是一次性样本，两者不是同一实例、slide 不同，不能配对符号化。
此处没有重新读取设备或声称该旧结果可符号化。

指定基线 `out/once-panel-20261128-r1/boot.img` SHA-256
`d36f7cd515921517948b8f1a1c910257c0eb9dcb363431fefd119e927563866c`。
派生的 `kern_exit.c` 只把同一个 `proc_prepareexit` 调用的局部
`event.pc` 和 `event.pc_valid` 传给现有 USTACK helper。基线
`enuma_bp_capture_exit` 已在此调用内、当前进程与保存的用户寄存器均可用时
采集 PC；同一退出线程稍后执行该 helper 的 `backtrace_user`。不读随后的崩溃
面板，不再次读取寄存器，不更改原退出事件的捕获与记录。

现有目标/current-proc/信号门禁、一次性原子交换、单次
`backtrace_user(bt, 12, NULL, &info)`、失败归零和 release/acquire 顺序不变。
只把该事件的 PC 与有效标志加入原有不可变发布载荷。PC 不可用时明确追加
` (pc unavailable)`，此时打印的零不是有效 PC。`n=0` 仍可表示零帧或错误，
且不会重试；缺页等待时间仍无上界。

| 逻辑 main 行 | 内容 |
| --- | --- |
| 21 | 原 AKS，不变 |
| 22–29 | 原崩溃面板，不变 |
| 30 | `USTACK: n=<N> pc=<16hex>`；零帧为 `USTACK: n=0 pc=<16hex> (attempt returned)`；未发布为 `USTACK: not observed` |
| 31–32 | 原 SR/HID，不变 |
| 33–36 | `USTACK[00]:`、`USTACK[03]:`、`USTACK[06]:`、`USTACK[09]:`，每行至多 3 个完整 16 位小写十六进制帧 |

基线 `sample.inc`、`page.inc`、`proc-page.inc`、`display-page.inc`、
`run-state-page.inc` 和 `panel.inc` 的占用经核对，33–36 空闲；`page.h`
固定 `PANEL_ROWS=48`，`main[33..36]` 映射到插入 console 扩展后的物理
零基行 50–53。原页面几何、console、显示实现及其他行不变；基线每次采样先
清空 page，故未使用的帧行为空。最长帧行 62 列，小于 119 列；实际屏幕可见性
仍取决于运行时帧缓冲尺寸与刷新，未上机验证。

这些是未经 slide 调整的原始数值，不保证 PC 有效、栈完整或自动解析成功；
符号化仍需该进程相应映像及加载地址/slide，必要时还需处理架构相关地址位。
不从其他崩溃实例借用 PC 或 slide。XNU 的 `snprintf` 路径
`bsd/kern/subr_prf.c:469-477,497-505` 使用 `__doprnt(..., FALSE)`；
固定 XNU `osfmk/kern/printf.c:312-321,345-353,617-620,677-681,708-718`
支持零填充和 64 位十六进制。`_doprnt_truncates` 默认 FALSE，固定源码搜索
未见其他写入；运行时输出本轮未观察。

## 主机产物及成员

输出 `out/ustack-symbolize-20261128-r1/`，仅本地忽略目录：

| 项 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `09dfc4b7acb92a877b42a8c37d75544cc747c3ee1fcc428b77ce46a69f81af5a` |
| `Payloads/kernel.macho` | 124,796,928 | `fd837b18947f46ac9085f969fd94c58ce9051dc52eb90582f68022b43c3caa0c` |
| `native.macho` | — | `d6b87631583e705e19296c55d0cd9eefe2319474143848b4bf39150747d5080f` |
| `payload.img` | 167,772,160 | `024bb99591c626d9ecf2b27fb15d8e4f87c2ab117e8c5eb1a6a1dee9e358816e` |

逐项提取两个 boot ramdisk 内全部五个成员：

| 成员 | 基线 SHA-256 | 新 SHA-256 |
| --- | --- | --- |
| `unixnu.toml` | `f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578` | 相同 |
| `Payloads/kernel.macho` | `b86d16d18492aa5aa56f8449ebffe008e37005db3c1b6f4a3d2bcd5f7156eb23` | `fd837b18947f46ac9085f969fd94c58ce9051dc52eb90582f68022b43c3caa0c` |
| `Payloads/kernel.macho.adt` | `1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457` | 相同 |
| `Payloads/kernel.macho.trustcache` | `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` | 相同 |
| `Payloads/scratch-data.img` | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` | 相同 |

仅内核成员变化；boot header 字段与 shim 相同，ramdisk 以外除 header id
外字节相同。槽位余量 `201326592 - 169951232 = 31375360` B。仅重编
`kern_exit.o` 和 `video_console.o`，SR 原对象和 HID 原归档按哈希复用。
seed、ADT、trustcache、boot-args、崩溃面板、AKS、SR、HID 和页面几何未改。
同一路径完整第二次构建的 manifest（含成员、对象、镜像及检查结果）一致，
见 `reproduce.json`。生成源码相对基线的差异见输出目录内五个 `*.diff`。

## 自检

- ASan/UBSan fixture 直接包含候选发布、捕获 helper 和渲染源码：n=0、1、4、
  12；错误归零、PC 不可用、目标/信号/current-proc 过滤、后续实例不能覆盖、
  每帧完整高低 32 位、每行 ≤119 列、原行不被写入。并发 fixture 用 32 写者
  和 8 读者，为每个写者提供不同 PC 与由该 PC 派生的帧，检查已发布结果的
  PC/帧属于同一写者；首次回溯阻塞时仍显示未观察。mock 不证明内核运行时。
- 从最终 `boot.img` 提取内核反汇编：`_proc_prepareexit` 中该次
  `event` 的栈地址传给 `_enuma_bp_capture_exit`；`event.pc` 和有效标志从
  同一栈对象装入 `x3`/`w4` 后传给 `_enuma_ustack_observe`。helper 的
  current-proc、SIGTRAP、名称和 `ldxr/stxr` 一次性门禁位于唯一一处
  `bl _backtrace_user` 之前，成功旧值非零时绕过调用；PC 和帧在 `stlr`
  发布前保存。`_proc_prepareexit` 基线自有的另一处两帧回溯保留，不计入
  helper 的单次调用。
- 对整个 `__TEXT_EXEC,__text` 的 ADR 与近邻 ADRP+ADD 扫描：
  三个新格式串 `USTACK: n=0 pc=%016llx (attempt returned)%s`、
  `USTACK: n=%u pc=%016llx%s`、`USTACK[%02u]:` 各一次引用且均在
  `_enuma_bp_refresh`；未观察和 PC 不可用文本及原 AKS/SR/HID 字符串也各
  一处引用。详见 `format-references.json`；帧数值由逐字符生成而非格式串。
  native 与最终 boot 内核 `llvm-nm -u` 均为空。
- 指定 WSL Python 3.11 正式门禁 exit 0，输出 `enuma: 36 structured areas
  checked`。该 `--base` 只比较 base 与 HEAD；另用同一 checker 的
  `check_changes` 核对尚未提交的六个候选代码路径和本文档，共七项，
  无报错。两项均仅 `self-checked`。
- 固定 UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；构建前后
  UniXNU origin HEAD 为 `fdf81eaa832ce5c850d3c53c698407aa722a4653`，
  设备分支远端 HEAD 为 `1e0af4e589bfad6c558830532eec6923d7bfe1d1`，
  均未改变固定版本。
- 复用已有 `once-panel`、`ustack-once` 和 `keystore-restore` 本机配方及其
  ADR/ADRP 检查，不引入依赖。`backtrace_user` 为 Apple XNU
  `d8b80295118ef25ac3a784134bcf95cd8e88109f`，APSL 2.0；面板机制来自
  UniXNU/UniXNU-sheng `c8f92b208068eeaa4cd2b0f592671f04ee70076e`，MIT；
  本候选 BSD-2-Clause-Patent。

## 复跑

```sh
# WSL root；第一次选择尚无 boot.img 的新输出目录，第二次路径不变。
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/ustack-symbolize-20261128/build.py out/ustack-symbolize-verify
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/ustack-symbolize-20261128/build.py out/ustack-symbolize-verify --pass2

cd /mnt/d/Code/PortingiOS/UniXNU
/home/wh1stl3/.local/bin/python3.11 -B scripts/porting-record.py check \
  --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe

# --base 比较 base 与 HEAD；另核对尚未提交的七个本候选路径。
/home/wh1stl3/.local/bin/python3.11 -B - <<'PY'
import importlib.util, subprocess, tomllib
from pathlib import Path
spec = importlib.util.spec_from_file_location("record", "scripts/porting-record.py")
record = importlib.util.module_from_spec(spec)
spec.loader.exec_module(record)
device = Path("../enuma/UniXNU-enuma")
before = tomllib.loads(subprocess.check_output([
    "git", "-C", str(device), "show",
    "origin/feat/step10-ramblock-probe:porting.toml"], text=True))
after = tomllib.loads((device / "porting.toml").read_text())
paths = [str(p.relative_to(device)) for p in
         sorted((device / "candidates/ustack-symbolize-20261128").glob("*"))
         if p.is_file()]
paths.append("docs/ustack-symbolize-20261128.md")
assert len(paths) == 7
record.check_changes({a["id"]: a for a in before["area"]},
                     {a["id"]: a for a in after["area"]}, paths)
print("uncommitted candidate ownership checked:", len(paths))
PY
```

不同路径可能改变 Mach-O 路径/调试元数据；可重复性只比较同一路径两次构建。
最终并发发布载荷与继承的 faultable 回溯须由 `deep_reviewer` 审查；本自检不是
独立验证，也不授权设备操作。

## 后续审查与部署状态

主控提供：Astra 以 `deep_reviewer` 角色审查对应 diff 或设计，结论 PASS
WITH CONDITIONS；`verifier` 独立复跑对应发布物。具体条件和复跑命令未在
本次转述中提供。完整地址候选 `09dfc4b7…9f81af5a` 已构建、已审、已验，
未刷写、未上机；相对 once-panel 同时扩展同次 PC 载荷与多行完整地址显示，
属复合观测变更。旧 `USTACK n=4` 实机记录见
[once-panel](once-panel-20261128.md)，不是本候选运行结果；阶段不提升。
