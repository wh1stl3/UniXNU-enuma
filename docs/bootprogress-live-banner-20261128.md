# r2 交接后 live diagnostics 横幅（2026-11-28）

用户转述 `deep_reviewer` 对 r8 判定 **FAIL**。用户决定转向「alioth 离线
对照 + block 6 标记/超时 panic」，横幅候选暂停；r9 仅完成换代和 update
等待的部分修复。**非 waitable free/stop 拆分未完成，没有 r9 完整构建、
复现结果或可部署候选，不得部署**；未接设备、未提升阶段。

## r9 部分修复、暂停与恢复条件

- `startHardware` 的 `UPDATE` 换代将横幅置 `DISABLED`，不再把换代当作
  设备 `STOP`。同一次主机交错检查旧代已 pin 的晚到 copy 被槽身份检查
  拒绝、新代 copy 准入并完成、旧横幅不再获得写行；单独检查真正
  `STOP` 后旧代和新代均拒绝。模拟映射，不证明内核运行时寿命。
- `startHardware` 在创建新映射前检查可等待上下文；update admission 对
  非 waitable 直接拒绝且不调用等待，waitable 时使用现有的 scheduler
  等待，不再复用 `yield` 自旋。现有 `enuma_live_retire()` 的非 waitable
  自旋 **尚未修复**。
- 阻塞依据：固定 XNU `libkern/c++/OSObject.cpp:203–229` 在虚调用 `free`
  前将引用计数标为 `0xffff`；`libkern/libkern/c++/OSObject.h:273–285`
  要求 `free` 返回时释放资源、最后调用父类。不能在 `free()` 里临时
  retain `this` 并将整个对象排队。`iokit/Kernel/IOService.cpp:3139–3145`
  在 `stop()` 返回后立即 close/detach；将整个 stop 延后也不能保持原有
  同步顺序。当前 `EnumaLiveCopy` 在 pin lease 结束后仍持有指向对象
  `bootMapping` 成员的引用，异步释放对象前还须解决这段生命周期。
- 恢复时按用户转述的 `deep_reviewer` 设计完成：`free()` 只幂等关闭
  准入、不等待且父类最后调用；真正 `stop()` 修改队列或释放映射前完成
  排空，并证明整个同步调用与 stop 串行；为 `kickSwapQueue()` 和
  `startHardware()` 的全部同步调用建立有效强引用。必要时仅按
  `IOService::didTerminate` 契约延后终止，不把同步 copy 改为异步作业。
  不得以超时释放、裸指针 worker 或返回后补做 `super::stop/free`
  冒充修复。
- 恢复验证还须覆盖五个对象生命周期冻结窗口、部分初始化且未 stop 的
  free、终止时在途行/copy 的 barrier 顺序及 UPDATE 准入后未提交的交错；
  保留本次换代三断言。完成后重新完整构建并在同一路径 `--pass2`，
  再送 deep 复审和独立 verifier；本次暂停不授权恢复或设备操作。
- 本次 `self-checked`：ASan/UBSan 两个主机 fixture（包括上述三断言及
  非 waitable update 拒绝）；受影响的 `video_console.c` 与
  `NativeLegacyDisplay.cpp` ARM64 编译单元各 exit 0。只做单对象编译，
  没有链接、打包、`--pass2` 或独立 verifier 复跑。

## r8 历史设计与构建（deep FAIL，不可部署）

用户转述
`deep_reviewer` 对 r5 判定 **FAIL / CHANGES REQUIRED**：退役未排空已准入
copy，panic 与仅禁用横幅的路径未区分。下列 r8 设计与构建是历史快照，
不得把其主机测试误作 r8 审查通过。

## 目标与边界

以 `out/bb-kdebug-trace-20261128-r2/boot.img` 为基线；保留原 SYS 179
D1/D2/DD/DE 观察、原 trace 配置和
`text-fixup0=backboardd,23bcc,03cd0114,c0035fd6`。本候选只在 GUI
实际完成至少一次 CPU scanout 后启用单独的横幅刷新路径，不清除
`BP_STOP`、不重启旧整页 renderer，不改变默认 recipe 或 `patches/xnu/series`。
不加入 SHOT/T0/T1 stackshot。

横幅定期读取现有 BB 和 display sticky 快照、crash 表和 `msgbuf` 最近
4 KiB。只有首次成功 scanout 会提交即时刷新，后续由 worker 每秒重新
调度；后续 scanout 不再逐帧触发即时刷新。连续 GUI 帧可在两次刷新间
覆盖横幅，不能据此保证动态画面上持续可见。`PROC census` 是已存在的
单次 `enuma-ps: n=` 行，仅在其仍在
该尾部且完整时显示；`EXIT` 是尾部完整的既有 `enuma-exit:` 行，最多三条，
按日志顺序新到旧排列。不存在、被覆盖或锁忙时显示 unavailable，不能用
缺失推断进程不存在。`mobileactivationd` 为现有按名称的 exec/exit 聚合行，
不是实时存活状态；同名新 exec 可更新 PID 而保留先前 exit 细节，不能
将该行所有字段绑定同一实例。`CRASH ovf` 沿用原面板动态项截断计数，
另列 `table-drop`；快照非跨采样事务。

按用户后续要求复用旧 bootprogress 页实际的 `GLYPH_FONT`、
`panel_scale` 和 `panel_cells`；字形为 5×12，字格 6×14，enuma
1600×2560 选择 2× 后为 **12×28 像素**，与旧页字形、列宽及行高一致。
横幅 119 列 × 10 行，写入 x=[8,1436)、y=[2264,2544)；旧 r5 的 16×32
`iso_font`、99 列和矩形已被替代。实际 logo 位置及横幅是否避开它尚无
运行证据；写入按宽、高、pitch 和映射长度限界，不触及 pitch padding。

## 同步设计及待审查点

独立原子 gate 区分 `STOP`（设备退役）、`PANIC`、`DISABLED`（仅横幅）
与 `UPDATE`（映射槽发布）。`kickOnce` 在首次读取 `bootMapping` 前短暂
准入并 retain 映射，随后退出该短 lease，再做源映射、布局/视频校验及
`native_legacy_prepare_scanout`。blank/half/BGRA 真正写入前重新准入，
比较槽与 retained 指针仍是同一代；等待已准入横幅行退出，直到最后一次
store 的 `dsb sy` 后才释放 copy lease。失败路径也在释放 lease 前执行
barrier，随后才释放 source 或进入原 completion/重入路径。首次成功 copy
可启动横幅，后续仍按一秒周期刷新。

`startHardware` 初次发布和替换在 `UPDATE` 下关闭新准入并排空既有行和
copy；已有映射的替换另置永久 `STOP`。`stop/free` 先置 `STOP`，等待行、
copy 计数及在途 `UPDATE` 全部退出后才继续；等待未设置强制释放超时。
panic hook 只置 `PANIC`、不 drain；prepare 后才遇 panic 的 copy 直接拒绝，
等待行时遇 panic 则退出 copy lease 而不等行。若只是横幅 VC 映射校验
不符，则置 `DISABLED` 并等已在途的行退出，正常 scanout 仍可准入。
横幅只以单行 lease 写像素，关中断、`dsb st` 后释放。

worker 使用 `THREAD_CALL_OPTIONS_ONCE`；固定 XNU 源
`osfmk/kern/thread_call.h:77–78` 注明运行中的同一 call 被重提交时要等
本次返回。`BP_GUI` 后既有 `bp_transition_begin` 拒绝普通 VC 转换；
这与 mapping retain、stop/free 的调用域都仍是待复审的静态依据。

**待 deep 复审**：① 逐路覆盖首发/替换/stop/free、其他潜在映射失效和
写者，及 `IOMemoryMap` retain 对实际 backing 的寿命契约；② 外层锁、工作
循环、更新与非 waitable 调用的反向依赖、永久等待和对象生命周期，尤其
stop/free 彼此及 `startHardware` 后续回调是否串行；③ panic 与 copy、
update、在途行/teardown 的所有交错；④ VC 映射与 worker 生命周期。
固定矩形不是 GUI 帧缓冲的排他所有权，可能闪烁；主机测试不建立真实
映射寿命、运行时安全或像素可见性。

## 主机产物及复现

| 项 | 字节 | SHA-256 |
| --- | ---: | --- |
| r2 基线 boot | 169,951,232 | `8f1cf5aae9fe4dfffceb02de15d328dd56bfc124c9d80c3f2d4eaa0f83e9b4cc` |
| `out/bootprogress-live-banner-20261128-r8/boot.img` | 169,951,232 | `1374fe407f21e5cc5fd4ee97d7f481db9948461ebc54c80863b00031e494d08a` |
| r8 内核成员 | 124,801,024 | `953d304ed5095803f64a16b17f31bdca5ca75b9486924f96dc62157a2107c8db` |
| r8 payload | 167,772,160 | `f1caca8a7ca821e2dad3aaa6584708a9e75ac7d3a23deccc015d192afa201a21` |

相对 r2，五个 FAT 文件中仅 `Payloads/kernel.macho` 不同；`unixnu.toml`、
ADT、trustcache、scratch seed 不变。Android header 与 shim/FD/DTB 不变，
ramdisk 之外仅 header image ID 变化；槽余量 31,375,360 B。
重编 `video_console.o` 和 CPU Legacy 的 `NativeLegacyDisplay` 对象并重链；
其他 filelist 与对象沿用 r1，包底使用 r2。编译对象 358 个 Legacy 虚表槽
和基线符号序一致；native/prelink 无 undefined；最终 kick 有三个 prepare
和三个 copy wrapper 调用、一个 pin begin/end，wrapper 调入 copy admission
并包含身份不匹配释放；startHardware 包含三个 update 钩子，stop/free
调用 retire，copy release 包含 barrier。
另对最终 prelink 实际运行既有 `build-enuma-gop-legacy.py --inspect
--check-vtable`，检查 31 项、重核 358 个槽；反汇编确认 panic 入口有一次
原 `enuma_bp_panic` 调用。这些是主机静态核查，不证明运行时调用顺序。

主机 ASan/UBSan 测试运行生产 gate/raster：并发 copy/行互斥压力、停止、
copy 失败、映射长度拒绝、1600×2560 有 pitch padding 的完整矩形及前后
guard；95 个可打印字符的 14 个 glyph 行、两倍垂直缩放逐像素与旧页
`panel_cells` 比较。另以生产 gate 和 `EnumaLiveCopy` 包装、模拟
`IOMemoryMap`/内核等待与 barrier，定向交错：行写期间 copy 阻塞并
stop/replace，直到最后 store/barrier 前均保持同代有效；退役后拒绝新
copy；prepare 与 reserve 之间或等待行期间注入 panic；仅禁用横幅仍准入
copy；初次发布/替换、发布中 retire 及等待发布时 panic。模拟不是实际
内核调度或 IOMemoryMap 寿命证明。

同一路径 r8 以 `--pass2` 重建，`reproduce.json` 记录 `"same_path": true`
和 `"identical": true`，两遍 boot、内核、payload、FAT 成员及检查结果一致。
两遍均运行了在已有本地输出上 `mcopy -o` 的无控制终端覆盖测试；
提取目录分别独立生成，`mcopy`/`mdir` 超时为 120 秒。日志和 manifest
留在忽略的 r8 输出目录，尚无独立 verifier 结果。

历史 r4 第二遍因 `mcopy` 提示覆盖而等待终端，用户授权停止，结果为
`read-before-unixnu.toml exit -9`；保留 r4 输出但不作为复现或部署候选。
历史 r6 首遍在最终调用边检查失败：编译器把 copy admission 放在 C++
wrapper 内；r7 已按实际两级调用重建，之后又补首次映射发布同步，故 r6/r7
均为中间输出，不是最终候选。

## 来源与复跑

沿用本仓 `candidates/bootprogress-20261125/framebuffer.h` 的 gate/映射
契约和 `candidates/bb-kdebug-trace-r2-20261128/build.py` 的基线与成员
检查思路（本仓 `c69ba5046e4b292c6a7edff6a6751df57006b07e`，
BSD-2-Clause-Patent）；CPU display 源为既有 enuma 隔离配方所固定的
`UniXNU/GopFramebuffer@e47c1b8de169cd2bd0b885c7d85e433010e3cdf2`
（BSD-2-Clause-Patent）。旧页 painter 从本机忽略的固定 `page.h` 读取，
不复制到候选源码；`UniXNU/UniXNU-sheng@c8f92b208068eeaa4cd2b0f592671f04ee70076e`
的 painter/page MIT 权利人通知仍未闭合，见
[来源审计](bootprogress-source-provenance-20261126.md)，该问题不因本次复用而解除。
`GLYPH_FONT` 的 `Font.h` 来自
`wh1stl3/uefi-enuma@964dffaae931e4eaddc9b4229d509227c02d5969`，
SHA-256 `7749b211129f6f669f53fd9ee16b8e8dc9464aad41ba1bb6f7ce9b45c4eb2f1d`，
其原始版权和许可如下：

```text
Copyright (C) 2008, The Android Open Source Project, All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

- Redistributions of source code must retain the above copyright
  notice, this list of conditions and the following disclaimer.
- Redistributions in binary form must reproduce the above copyright
  notice, this list of conditions and the following disclaimer in the
  documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

独立 verifier 使用新的输出目录，在 WSL root：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bootprogress-live-banner-20261128/build.py out/bootprogress-live-banner-verify
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bootprogress-live-banner-20261128/build.py out/bootprogress-live-banner-verify --pass2
PATH=/home/wh1stl3/.local/bin:/opt/unixnu-linux/llvm/bin:/usr/bin:/bin \
  /home/wh1stl3/.local/bin/python3.11 -B candidates/bootprogress-20261125/build-enuma-gop-legacy.py \
  --candidate out/bootprogress-live-banner-verify/prelink.macho \
  --plan out/bootprogress-live-banner-verify/prelink.json \
  --source out/bootprogress-display-source-20261125 \
  --tree /mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree \
  --inspect out/bootprogress-live-banner-verify/final-abi.json \
  --check-vtable out/bootprogress-full-link-20261125-r6/display/result.json
cd /mnt/d/Code/PortingiOS/UniXNU
/home/wh1stl3/.local/bin/python3.11 -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```

同路径第二遍把第一遍 prelink 和归档移至输出目录的
`pass2-retained-*/` 后在原路径重建；每遍各用新的 `tmp/pass1-*` 或
`tmp/pass2-*` 提取目录，子进程不继承控制终端。不会删除输入或旧失败输出。
