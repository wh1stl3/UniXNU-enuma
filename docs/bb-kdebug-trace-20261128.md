# backboardd SYS 179 / boot kdebug 探针（2026-11-28）

构建时快照；后续 r1 上机见 [观察](bb-kdebug-trace-device-20261128.md)，
r2 候选见 [记录](bb-kdebug-trace-r2-20261128.md)。

`self-checked`，仅主机；最终启动参数和并发 diff 待 `deep_reviewer`，最终构建
及 fixture 待独立 `verifier`。未接设备、未建 claim、未刷写、未 push；正式
阶段不提升。此候选不同于 `bb-kdebug-20261128` 的 SYS 180 阻塞草稿。

## 范围与判读

基于 `out/ustack-symbolize-20261128-r1/boot.img`，在该包的 XNU entry `args`
末尾增加 `trace=1 trace_wrap=1 trace_typefilter=S0x2b8a`，不修改内核源码来
开启 kdebug。原启动参数不变。单独重编 `kdebug.o` 与 `video_console.o`；
在 `bsd/kern/kdebug.c` 的 `kdebug_trace64`（SYS 179）入口、
`kdebug_enable` 检查前调用探针。源码中 SYS 180 转发到 64 位实现；
最终内核将该实现内联进 SYS 180，因此 SYS 180 也会调用此 observer，
并非机器指令上先跳入 SYS 179 的函数体。

探针依次用 `current_proc()` / `proc_best_name()` 精确匹配 `backboardd`，
再匹配四个 code：

| block | 开始 | 结束 |
| --- | --- | --- |
| 2 | `0x2B8A00D1` | `0x2B8A00D2` |
| 6 | `0x2B8A00DD` | `0x2B8A00DE` |

按给定供体的代码，`DD` 仅证明第 6 个同步包装发出进入事件，**不证明
`StartWindowServer` 执行**：其弱符号 guard 可跳过调用。进程名过滤不识别主线程、
PID 或进程实例，也不阻止同名进程或其其他线程发出相同 code；因此这些行不能
独立证明主线程身份，也不能把不同时刻的 in/out 归为同一实例。供体 dyld cache
与设备实际运行 cache 的 UUID 一致仍是未验证假设。供体 wrapper 会先检查
commpage enable/typefilter，不放行就不发 syscall；零值不证明 block 未执行。
详细供体依据见 `docs/bb-kdebug-20261128.md`。

`trace` 是事件数而不是布尔值：固定 XNU `bsd/kern/kdebug_common.c:46-66`
将 `trace=1` 传入启动 tracing。`bsd/kern/kdebug.c:456-481,2839-2853`
按照 CPU 数、额外 32 个 coprocessor 槽、每槽最少 4 个 2048-event storage
unit 提高配置，**不是只分配一个事件**。按两个 CPU 且无额外已注册 coprocessor
估算，记录区约 17 MiB，加上拷贝缓冲及元数据约 20 MiB 量级；实际依运行时
CPU/coprocessor 数和内存分配而定。分配失败时 tracing 不启动。`trace_wrap=1`
允许已满缓冲覆盖；`trace_typefilter=S0x2b8a` 放行 class/subclass `2b/8a`
并保留内核固定允许的 `DBG_TRACE`，限制全局 tracing 流量但不只限定
`backboardd` 或四个 code。后续其他 tracing 配置也可能改变 enable/filter 状态。
本机最终基线内核含 `_kdebug_startup`、`_kdebug_trace_start`、
`_commpage_update_kdebug_state` 与 tunable；未见需要新增符号。启动期内存、
性能及实际 commpage/filter 状态未在设备上测量。

每个 code 用原子最小时间和原子计数分别累计（自启动起、不按实例重置）。
16 个槽各以一个 64 位原子字保存 `(ticket + 1, code index)`，无分配、
无阻塞锁；较旧的延迟写者不能覆盖同一槽的较新代。读取时按 ticket
升序显示当前窗口中已发布的记录。ticket 是写者预约顺序，不保证跨核的时间戳
顺序；并发采样可暂时漏掉正在发布或已被覆盖的槽，count/first/序列也不是
同一时刻的整体快照。此表示在 ticket 达到 2^62 前有效。运行时没有读取远端
线程状态、停止线程或发送 IPI。非目标 syscall 仍需执行进程名获取/比较及
函数调用开销，并非零额外指令。

逻辑 main 行 37 显示 `BB2: in=0 out=0 | BB6: in=0 out=0`，行 38 显示
`BB seq(last16): D1 D2 DD DE ...`；无事件显示 `-`。原行和页面几何不变。
它们映射至零基物理行 54–55；屏幕尺寸、缩放及刷新决定能否实际看到。
两行最多 63 个字符，低于 119 列。行 30–36 原 USTACK、SR/HID 内容保留。

## 主机产物与逐成员对照

本地产物 `out/bb-kdebug-trace-20261128-r1/`：

| 项 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `62d0aee13ca86815db0123367bf6f8999bc2cceb79860a8e7f78c863bd1cec4e` |
| `Payloads/kernel.macho` | 124,801,024 | `bb7f0e0fb46440e440690e378ef722084864fc962433fde0d37947667f337e7b` |
| `native.macho` | — | `8e6674876c51b615e8b7faef5313fcea657d48fe3165d155f0ea2a5224ee945e` |
| `payload.img` | 167,772,160 | `55c20d9409945db961a2809f6b1e88698b6710f87d0818a9a0d94381d870ce94` |

从基线和最终 boot ramdisk 提取的完整五个成员（SHA-256）：

| 成员 | 基线 | 本候选 |
| --- | --- | --- |
| `unixnu.toml` | `f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578` | `031bed117b2b879a41c86dca1addf759e98f6d0f4add907896d7310d5ce24d8f` |
| `Payloads/kernel.macho` | `fd837b18947f46ac9085f969fd94c58ce9051dc52eb90582f68022b43c3caa0c` | `bb7f0e0fb46440e440690e378ef722084864fc962433fde0d37947667f337e7b` |
| `Payloads/kernel.macho.adt` | `1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457` | 相同 |
| `Payloads/kernel.macho.trustcache` | `7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7` | 相同 |
| `Payloads/scratch-data.img` | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` | 相同 |

仅内核与配置两个成员变化。配置解析比较确认除三个追加参数外相同。boot
header 字段与 shim 相同；ramdisk 以外除 header id 外字节相同。槽位剩余
`201326592 - 169951232 = 31375360` B。同路径第二次完整构建的 manifest
逐项一致，见 `reproduce.json`；跨路径不声明字节一致。

## 自检与复跑

- 从最终 boot 提取的 `unixnu.toml` 核对三个参数各一次；最终内核反汇编中
  `_kdebug_trace64` 的 observer 调用地址 `0xfffffff00bce91d8` 先于实际
  `_kdebug_enable` 加载 `0xfffffff00bce91e0`，原 kdebug 路径保留。
  同一提取内核 `_kdebug_trace`（SYS 180）在 `0xfffffff00bce9154`
  内联调用同一个 observer。
  四个完整 code 在提取内核中的表内；process 名称比较先于 clock。
- USTACK helper 内 `backtrace_user` 仍恰一处；基线 `proc_prepareexit`
  另有一处原有调用，未删除，不能误称全内核只有一处。native 和提取内核的
  `llvm-nm -u` 均为空。原 kdebug 控制重编的 text 和 text relocations 与
  基线对象一致；原 USTACK/SR/HID/AKS 格式串引用、零 undefined 及面板格式串
  引用由构建门禁检查。
- ASan/UBSan mock fixture 实测非目标进程、非目标 code、四码首时间和累计、
  21 条后仅保留最近 16 条、迟到写者、32 写者/4 读者、面板格式、其他行
  不变与 119 列。mock 不证明内核实时并发或设备显示行为。
- 指定 WSL Python 3.11 记录门禁 exit 0：`enuma: 38 structured areas
  checked`；另用同一 checker 的 `check_changes` 对照 base 与工作区候选的
  五个代码文件和本文，无报错（checker 本身跳过 Markdown）。
- 固定 UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；构建前后
  UniXNU origin HEAD `fdf81eaa832ce5c850d3c53c698407aa722a4653`，设备
  分支远端 HEAD `1e0af4e589bfad6c558830532eec6923d7bfe1d1`。
- 复用本机 `candidates/bb-kdebug-20261128/build.py` 的编译链、基线 source
  控制、原 USTACK 和 panel 检查（BSD-2-Clause-Patent）；面板原型来自
  UniXNU/UniXNU-sheng `c8f92b208068eeaa4cd2b0f592671f04ee70076e`，MIT；
  kdebug 原实现来自 Apple XNU `d8b80295118ef25ac3a784134bcf95cd8e88109f`，
  依各源码文件的 Apple 许可头。未引入第三方依赖。

独立 `verifier` 复跑（WSL root，Python 3.11；新输出路径的两次构建要相同）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bb-kdebug-trace-20261128/build.py out/bb-kdebug-trace-verify
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bb-kdebug-trace-20261128/build.py out/bb-kdebug-trace-verify --pass2
cd /mnt/d/Code/PortingiOS/UniXNU
/home/wh1stl3/.local/bin/python3.11 -B scripts/porting-record.py check \
  --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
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
paths = ["candidates/bb-kdebug-trace-20261128/" + name for name in
         ("build.py", "bb-trace.h", "bb-trace.inc", "panel-bb.inc", "test-bb.c")]
paths.append("docs/bb-kdebug-trace-20261128.md")
record.check_changes({a["id"]: a for a in before["area"]},
                     {a["id"]: a for a in after["area"]}, paths)
print("uncommitted candidate ownership checked:", len(paths),
      "(checker ignores markdown)")
PY
```

`--base` 对比 base 与 HEAD；尚未提交的候选由同一 checker 的 `check_changes`
额外检查。以上运行仅为主机自检，不是独立验证或设备操作授权。
