# r2 交接后 live diagnostics 横幅（2026-11-28）

主机候选，`self-checked`；未部署、未接设备、未提升阶段。最终启动链与并发
改动须 `deep_reviewer` 审查，最终构建与测试须 `verifier` 独立复跑；
审查和单独设备授权之前不得部署。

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

采用 XNU 编译单元原有 `iso_font`，不复制外部字模。用户确认字号只需足够大；
所记录的 1600×2560 几何选择 2× 8×16 字格，即 16×32 像素。r2 旧诊断页
实际上用的是 `GLYPH_FONT` 6×14、2×，故本横幅不是旧页相同字形或行高。
该几何下写入固定矩形 x=[8,1592)、y=[2224,2544)，位于屏幕下部；实际
logo 的位置及横幅是否避开它尚无运行证据。所有写入按经过验证的宽、
高、pitch 和映射长度限界，不触及 pitch padding。

## 同步设计及待审查点

独立原子 gate 保留 permanent STOP。每次实际 blank/half/BGRA CPU copy
在 `native_legacy_prepare_scanout` 成功后预留 copy lease，等已准入的横幅
行退出，copy 成功且 barrier 后才释放并允许横幅；多个在途 copy 不准入
横幅。横幅只以单行 lease 写像素，行内关中断、写后 `dsb st` 再释放。
worker 使用 `THREAD_CALL_OPTIONS_ONCE`；固定 XNU 源 `osfmk/kern/thread_call.h:77–78`
注明运行中的同一 call 被重提交时要等本次返回，故其静态行/日志缓冲不由
同一 call 的两个实例同时使用。
`stop`、`free` 与旧 `bootMapping` 替换前置永久停止并排空横幅写行；
panic 只置停止位、不等待，已准入的一行仍可完成。初次及后续 copy 前
检查初始 VC 映射地址/几何与当前 `vinfo` 和 Legacy 视频参数一致，不一致
则永久拒绝横幅，原 scanout 继续。旧映射绑定、上游 `BP_GUI`/转换门、
display ABI 和 panic 路径均为既有实现。

**待 deep 审查**：全部映射失效/其他写者是否确实经过上述钩子；stop/free
在非 waitable 上下文忙等行退出的可达性和界限；panic 与已准入的一行、
scanout、teardown 的交错；以及 worker 自身的数据快照和线程生命周期。
固定矩形不是 GUI 帧缓冲的排他所有权，刷新会遮盖该区域，屏幕可能闪烁。
编译和主机测试不建立设备映射寿命、logo 输出或运行时安全。

## 主机产物及复现

| 项 | 字节 | SHA-256 |
| --- | ---: | --- |
| r2 基线 boot | 169,951,232 | `8f1cf5aae9fe4dfffceb02de15d328dd56bfc124c9d80c3f2d4eaa0f83e9b4cc` |
| `out/bootprogress-live-banner-20261128-r5/boot.img` | 169,951,232 | `38f5aa55251ff69d573249db85fe8534afb02f917adabb312e6656978b143398` |
| r5 内核成员 | 124,801,024 | `08d002e0650201ac273719af01fcb2d62f79ec75d29ddd1ffd8d048a411805b5` |
| r5 payload | 167,772,160 | `c048fc964c430800b961c20932b4f707a4f9507ddded0cefcfac974655fb6dee` |

相对 r2，五个 FAT 文件中仅 `Payloads/kernel.macho` 不同；`unixnu.toml`、
ADT、trustcache、scratch seed 不变。Android header 与 shim/FD/DTB 不变，
ramdisk 之外仅 header image ID 变化；槽余量 31,375,360 B。
重编 `video_console.o` 和 CPU Legacy 的 `NativeLegacyDisplay` 对象并重链；
其他 filelist 与对象沿用 r1，包底使用 r2。编译对象 358 个 Legacy 虚表槽
和基线符号序一致；native/prelink 无 undefined；最终 kick 中 prepare 和
live-copy-begin 各三个调用点、live BB 读取及 copy 完成调用点存在。
另对最终 prelink 实际运行既有 `build-enuma-gop-legacy.py --inspect
--check-vtable`，检查 31 项、重核 358 个槽；反汇编确认 `stop`、`free`、
`startHardware` 各有一次 live-retire 调用、panic 入口有一次原
`enuma_bp_panic` 调用。这些是主机静态核查，不证明运行时调用顺序。

主机 ASan/UBSan 测试运行生产 gate/raster：并发 copy/行互斥压力、停止、
copy 失败、映射长度拒绝、1600×2560 有 pitch padding 的完整矩形及前后
guard；并检查失败 copy 不激活、首次成功 copy 激活、后续成功 copy
不重复激活以及 STOP 后不能激活。测试不能代替最终内核上下文或实机
调度验证。

同一路径 r5 以 `--pass2` 重建，`reproduce.json` 记录 `"same_path": true`
和 `"identical": true`，两遍 boot、内核、payload、FAT 成员及检查结果一致。
两遍均运行了在已有本地输出上 `mcopy -o` 的无控制终端覆盖测试；
提取目录分别独立生成，`mcopy`/`mdir` 超时为 120 秒。日志和 manifest
留在忽略的 r5 输出目录，尚无独立 verifier 结果。

历史 r4 第二遍因 `mcopy` 提示覆盖而等待终端，用户授权停止，结果为
`read-before-unixnu.toml exit -9`；保留 r4 输出但不作为复现或部署候选。

## 来源与复跑

沿用本仓 `candidates/bootprogress-20261125/framebuffer.h` 的 gate/映射
契约和 `candidates/bb-kdebug-trace-r2-20261128/build.py` 的基线与成员
检查思路（本仓 `c69ba5046e4b292c6a7edff6a6751df57006b07e`，
BSD-2-Clause-Patent）；CPU display 源为既有 enuma 隔离配方所固定的
`UniXNU/GopFramebuffer@e47c1b8de169cd2bd0b885c7d85e433010e3cdf2`
（BSD-2-Clause-Patent），XNU `iso_font` 来自
`apple-oss-distributions/xnu@d8b80295118ef25ac3a784134bcf95cd8e88109f`
（APSL-2.0，原文件内有字体使用许可说明）。旧页面派生文本仍只从本机
忽略的既有输出读取，不复制入候选源码；其许可证边界见
[来源审计](bootprogress-source-provenance-20261126.md)。

独立 verifier 使用新的输出目录，在 WSL root：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bootprogress-live-banner-20261128/build.py out/bootprogress-live-banner-verify
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bootprogress-live-banner-20261128/build.py out/bootprogress-live-banner-verify --pass2
cd /mnt/d/Code/PortingiOS/UniXNU
/home/wh1stl3/.local/bin/python3.11 -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```

同路径第二遍把第一遍 prelink 和归档移至输出目录的
`pass2-retained-*/` 后在原路径重建；每遍各用新的 `tmp/pass1-*` 或
`tmp/pass2-*` 提取目录，子进程不继承控制终端。不会删除输入或旧失败输出。
