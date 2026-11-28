# USTACK / SR / HID 固定面板行（2026-11-28）

> 下方「仅主机」是构建当时的范围；后续观察和审查见文末。

`self-checked`，仅主机候选；最终 diff 的 `deep_reviewer` 审查和独立
`verifier` 复跑均未完成。未接设备、未建 claim、未刷写、未 push，不提升阶段。

## 范围与解释

- 指定基线 `out/ustack-once-20261128-r1/boot.img`，
  SHA-256 `23a863cecb3d5e0433406d7b02328cfceacee17adff6b50fe80b04157a2d2434`。
  基线提取内核字符串确认有 `enuma-sr: check ret=%d first=%u`、
  `enuma HID stand-in: digitizer properties=%d`、`enuma-exit:` 及周期组；
  AKS 原一次性 `enuma-aks:` 已在更早候选改为 `main[21]`，不再有该打印串。
- 仅更改观测：原 USTACK helper 的 current-proc、名称、信号、一次性原子门禁、
  `backtrace_user(bt, 12, NULL, &info)` 和错误归零逻辑不变；删其单次
  `enuma-ustack` printf，改为填充内核静态结果并 release 发布。面板读取 acquire；
  未完成发布前显示未观察，不在绘制路径回溯。
- 原 SR、HID 和 `enuma-exit` printf 保留。SR/HID 在各自原 printf 返回后额外
  发布快照；各自用原子门禁选一个写者、填充后 release 发布，读者 acquire 后
  只读。所有数据在发布后保持不变。SR/HID 原始产出条件、HID 既有成功 sticky
  状态、周期日志不变。已领取而尚未完成的发布仍显示 not observed。
- **SR 不是每次启动仅打印一次**：原 `enuma_sr_check` 在
  `(ret, first)` 变化时打印（`patches/xnu/enuma-r15-shared-region-probe.patch:9-16`；
  历史记录见 `docs/enuma-r15-device-20261122.md:10-21`）。按本候选一次性发布
  要求，固定行保留**首个成功领取并完成发布**的样本；并发时不能断言它是时间上
  最早的调用或最新状态，更不能以它取代后续 SR 日志。`first` 是原日志字段，
  不是此新快照的采样次序。
- HID `props=0` 是实际进入 checkpoint 且属性设置失败；未找到 driver、尚未调用
  或尚未完成发布均显示 `not observed`。它不证明触摸或用户态消费。
- 基线 `sample.inc`、`page.inc`、`proc-page.inc`、`display-page.inc`、
  `run-state-page.inc` 逐项核对 `main[30..32]` 未被写入。这里的 main 索引不是
  插入 console 扩展行之后的物理行号；原 `PANEL_ROWS`、`DISPLAY_ROWS` 和
  `panel_logs` 不变。记录只在该次启动内存中保留，依赖现有面板继续 refresh，
  不表示断电后仍保留或显示刷新一定成功。

| main 行 | 值 | 渲染格式串或未触发文本 |
| --- | --- | --- |
| 21 | AKS（基线不变） | `AKS reg=%d pub=%d match=%d %s aksid=%s` / `AKS: not observed` |
| 22–29 | 崩溃面板（基线不变） | 原有格式 |
| 30 | USTACK | `USTACK: n=%u` + 每帧空格和八位小写十六进制 / `USTACK: n=0 (attempt returned)` / `USTACK: not observed` |
| 31 | SR | `SR: ret=%d first=%u` / `SR: not observed` |
| 32 | HID | `HID: props=%u` / `HID: not observed` |

USTACK 显示原始地址**低 32 位**，固定八个十六进制字符、不带 `0x`，没有做
slide 变换或符号化；高位不可由面板复原。每行最多 119 列，不折行。12 帧时
`n=12` 保留真实帧数，显示前 11 帧并以 ASCII ` ...` 标明剩余帧截断。0 帧同时
包含无帧返回和 `btui_error != 0`；首次回溯若缺页，等待时间仍无上界。

## 出包及成员对照

输出 `out/once-panel-20261128-r1/`；同路径重编比较完整 manifest 相同
（含 boot、native、内核、payload、重编对象、成员与检查结果）。最终源码的
首遍在该已有临时输出路径调用同一 `build.py` 的 `build()` 并写入 `pass1.json`，
第二遍运行 `--pass2`；新路径的普通首次命令见下方。

| 项 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `d36f7cd515921517948b8f1a1c910257c0eb9dcb363431fefd119e927563866c` |
| `Payloads/kernel.macho` | 124,796,928 | `b86d16d18492aa5aa56f8449ebffe008e37005db3c1b6f4a3d2bcd5f7156eb23` |
| `native.macho` | — | `e4c5dc5e8c7b5e8ddaef941c19605dcdffd8fc0b2ff6a0826960c25e9ea27e74` |
| `payload.img` | 167,772,160 | `ccafd71b7225073b5b92c49d8c7780170c6648dcadf7c5301cb0f40f1d3454a5` |

| boot 内成员 | 基线 SHA-256 | 新 SHA-256 |
| --- | --- | --- |
| `unixnu.toml` | `f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578` | 相同 |
| `Payloads/kernel.macho` | `ff7b0c41f0825ce26ba671b1c4835f221efe52a3c49c7b096bc6b3a52b06c5f3` | `b86d16d18492aa5aa56f8449ebffe008e37005db3c1b6f4a3d2bcd5f7156eb23` |
| `Payloads/kernel.macho.adt` | `1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457` | 相同 |
| `Payloads/kernel.macho.trustcache` | `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` | 相同 |
| `Payloads/scratch-data.img` | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` | 相同 |

上述五项均从两个 boot 的 ramdisk 提取核对；仅内核变化。boot header 字段及
shim 相同，ramdisk 外字节除 header id 外相同。槽位余量：
`201326592 - 169951232 = 31375360` B。seed、ADT、boot-args、显示实现、
崩溃面板和 AKS 行未改。用基线原命令对恢复的未改 SR/HID 源码做控制重编，
对应原对象的 `__TEXT,__text` 字节及其 text 重定位相等；新派生的精确源码 diff
在输出目录 `kern_exit.c.diff`、`ustack.inc.diff`、`sample.inc.diff`、
`vm_unix.c.diff` 和 `EnumaHidStandin.cpp.diff`。

## 主机检查

- ASan/UBSan fixture 实际包含候选发布与渲染代码：未触发、0 帧、部分帧但有
  `btui_error`、非目标/进程/信号、帧数上限、有帧及低 32 位、长行截断、
  SR/HID 未触发与 0 值区分、重复发布不覆盖；32 写者与 8 读者并发，
  并让首次回溯在发布前阻塞，核对等待期间仍为未观察，release 后数据完整。
  这是 mock 和线程 fixture，不证明内核运行时行为。
- 对**最终 boot 提取内核**反汇编：`_enuma_ustack_observe` 内
  `_backtrace_user` 恰一处，current-proc、目标名、信号和一次性原子门禁在前，
  发布 `stlr` 在后；`_proc_prepareexit` 中**基线原有的另一处**两帧
  `_backtrace_user` 不变。原 capture → record → `enuma-exit` printf → helper
  顺序保留；SR/HID 调用原 printf 后再调用各自 publisher。三个 reader 的
  `ldar` 与三个 publisher 的 `stlr` 可见。
- 七个新行前缀/未观察字符串及两个保留的 AKS 字符串在 `__TEXT,__cstring`
  各出现一次；全内核
  `__TEXT_EXEC,__text` 的 ADR 与近邻 ADRP+ADD 扫描各找到一次引用，均在
  `_enuma_bp_refresh`；完整 Mach-O 不含对这些字符串的绝对 64 位指针。
  结果和地址见 `format-references.json`，指令见 `disasm-enuma_bp_refresh.log`。
  帧十六进制和截断标记逐字符生成，不引入额外格式串。
- `llvm-nm -u` 对 native 和 boot 提取内核均为空。
- WSL Python 3.11 设备记录正式门禁 exit 0，输出 `enuma: 35 structured areas
  checked`；它的 `--base` 比较 base 与 HEAD，
  不覆盖未提交候选，故另对本候选六个未提交代码路径调用同一
  `check_changes` 检查 area 归属与 findings/evidence，六项均无报错。两项仅
  `self-checked`。
- 固定 UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，构建前后其
  origin HEAD 均为 `e7bddb9a7eecdcf81f36da9fa38bd9d4d3f155c2`。复用现有
  ustack/AKS 构建与面板机制；`backtrace_user` 来自 Apple XNU
  `d8b80295118ef25ac3a784134bcf95cd8e88109f`，APSL 2.0，调用已链接 API；
  新增候选代码 BSD-2-Clause-Patent，未引入第三方依赖。

## 复跑

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
# 先选择一个尚无 boot.img 的独立输出目录；第二次使用同一目录。
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/once-panel-20261128/build.py out/once-panel-verify
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/once-panel-20261128/build.py out/once-panel-verify --pass2

cd /mnt/d/Code/PortingiOS/UniXNU
/home/wh1stl3/.local/bin/python3.11 scripts/porting-record.py check \
  --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe

# --base 比较 HEAD；另外核对尚未提交的候选六个代码路径。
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
         sorted((device / "candidates/once-panel-20261128").glob("*")) if p.is_file()]
assert len(paths) == 6
record.check_changes({a["id"]: a for a in before["area"]},
                     {a["id"]: a for a in after["area"]}, paths)
print("uncommitted candidate ownership checked:", len(paths))
PY
```

不同输出路径可改变 Mach-O 路径/调试元数据；只比较同一路径两次输出。
必须另由 `deep_reviewer` 审查并发发布及既有 user-backtrace 的 faultable 上下文；
独立 `verifier` 复跑后才可将其构建检查标为独立验证。

## 后续实机观察与审查

主控提供：2026-11-28 02:56 刷写本候选 `d36f7cd5…7563866c`，15:41
重启；诊断页显示 `USTACK: n=4 00995ac0 007fd3bc bb87e228 00000000`、
`SR: ret=12 first=0`、`HID: props=1`、AKS 行不变，以及累计 `exit=25
crash=18`。USTACK 只有地址低 32 位，不能据此符号化。相对 ustack-once
同时变更 USTACK、SR 和 HID 三项固定行，属复合观测变更。

主控提供：Astra 以 `deep_reviewer` 角色审查对应 diff 或设计，结论 PASS
WITH CONDITIONS；`verifier` 独立复跑对应发布物。具体条件和复跑命令未在
本次转述中提供。本次整理未访问设备或重新核读影像；观察 `self-checked`，
阶段不提升。
