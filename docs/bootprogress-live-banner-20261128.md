# r2 交接后 live diagnostics 横幅（2026-11-28）

## LS 全线程快照候选（2026-11-30，仅主机）

相对 r13 的候选源码 `f50391d63a747910c36effc0d9e8eb37b07e9ec2`，只将 LS 的 selector 命中选择改为逐线程有界快照，并替换 LS owner/chain 显示；SB 和其他页格式不改。复用既有 `UniXNU/UniXNU-sheng@da9fab96aea0b5dcdb3bef730b10397276514dac` 回溯器（MIT）。固定 UniXNU 输入 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；构建后官方 main HEAD 为 `47657585ad2b357de7d544e7bd94057d0cef6c13`，没有更换输入。

### 字段、分页与失效

- roster 最多 64 个 TID，各保留最后一次尝试，包括失败结果；重排按 TID 保留，同名单内不因分页丢弃。新一轮的 `sample_up` 数值与扫描轮次相同；`s` 是该样本的采样代次，`up` 是该次采样 uptime，二者不是同一字段。进程/slide 换代清空表，`h1` 标明换代；同实例新轮次时旧槽保留但标 `STALE`。采样超过 6 秒、时间倒退、尚未采样也标 `STALE`；若采样 worker 超时、全局快照超时或冻结期间实例/slide 改变，则本窗口不可用。
- 画面每页三线程、每线程四行，页头 `page=x/y N=总线程 stale=过期或换代样本数 p=PID id=task_uniqueid snap=L发布代 round=当前轮`。页码随既有 40 秒周期递增，LS 的 owner/chain 窗口共享同一冻结页；64 线程需要 22 页，固定名单下完整展示需 880 秒，名单变化时页序和覆盖时间可能变化。对退出的槽重新建名单时 `d` 累计丢弃数；实例换代表整体清空以 `h` 标记而非计入 `d`。
- 每行带 `g=冻结发布代 s=采样代 t=TID`，只配对三者一致的行并核对页头实例；屏幕逐行刷新并非原子，撕裂或标签不全即弃。首行 `CURRENT/STALE`、`WAIT/RUNNABLE/ONCPU/OTHER/NA`、采样状态和 `up`；第二行 wait hint（数值/名称）、syscall 和 `cs` 上下文切换数，不可用显示 `na`；第三行 `k`、`cont`、`K0`；第四行 `P` 为用户 PC、`B` 为用户 FP、`F` 为首个用户返回地址、`e` 为回溯错误。`F` 或 `K0` 后的 `+` 表示有后续帧未展示；并非完整链。无保存态不读取运行中线程 PCB，syscall 和用户地址显示不可用。
- 第 9 行摘要 `L g=… 状态 c… h… r… n已尝试/名单数 f… a… b… d… z…`：`c` roster 超 64；`h` 进程/slide 换代；`f` 保存态不可用、状态复核失败或回溯错误次数（因此运行中线程也会计入）；`a/b` 为 8/24 帧仍有后续帧次数；`d` 上述丢弃槽数；`z` 名单 task-lock 忙次数。缺失、锁忙和失败均不代表无 handler。

### 预算、验证和限制

- 每 2 秒工作周期最多尝试 4 TID；每个 TID 最多沿原回溯器读取 24 个用户 FP 帧（每帧 16 字节），内核栈采集最多 12 项，槽内保留用户帧 2 项与内核帧 3 项，屏上各显示第一项。新名单重排最多 64×64 次 TID 比较；无新增跨锁域线程引用或有意改变锁序，线程状态和上下文切换数仍在短 scheduler 锁内读取并在用户读后复核。新读取可能缺页，影响采样线程及 I/O 时序。
- 发布及读取使用原 try-lock，单次快照编译期上限 16,384 字节，主机 fixture 实测结构大小 13,016 字节；包括 SB 的同类型快照复制量也增大。**这只限制锁内复制量，不保证绝对持锁时间，也不能证明不影响正常启动时序**。worker 的用户读可阻塞，既有超时标记不取消读操作；尚无实机影响证据，需 deep 审查。
- `out/bootprogress-live-wait-lsd-roster-20261130-i/boot.img` 与 `...-j/boot.img` 均为 169,951,232 B，SHA-256 `5d62158307ed0f3b21b27187601e5c2bbad15f0acd4c8fc22ca50208b523d45a`；两目录各自 pass2 的 `identical=true`、跨目录 `cmp` exit 0。四组 ASan/UBSan fixture、Legacy ABI 31 项/358 槽、与 r13 的 `sys_ulock.o` 和三个显示对象逐字节比较均为 `self-checked`。包成员比较记录表明非内核成员与 r13 相同，seed、ADT 和启动参数未改；无新增 UFS 命令或设备操作。
- 快照仅是采样时刻，不保证冻结期间线程仍存在或持续处于该状态；用户虚拟栈并非原子快照。deep_reviewer 应检查锁与线程引用、内存与复制预算、采样状态复核、用户读的副作用，以及代次/溢出/截断语义；verifier 需复跑最终源码构建与测试。未授权部署。

复跑命令（WSL root，两个输出目录须为新目录）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/bootprogress-live-banner-20261128/build.py
a=out/bootprogress-live-wait-lsd-roster-verifier-a
z=out/bootprogress-live-wait-lsd-roster-verifier-b
"$p" -B "$b" "$a"
"$p" -B "$b" "$z"
"$p" -B "$b" "$a" --pass2
"$p" -B "$b" "$z" --pass2
cmp "$a/boot.img" "$z/boot.img"
sha256sum "$a/boot.img" "$z/boot.img"
export PATH=/home/wh1stl3/.local/bin:/opt/unixnu-linux/llvm/bin:/usr/bin:/bin
"$p" -B candidates/bootprogress-20261125/build-enuma-gop-legacy.py \
  --candidate "$a/prelink.macho" --plan "$a/prelink.json" \
  --source out/bootprogress-display-source-20261125 \
  --tree /mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree \
  --inspect "$a/final-abi.json" --check-vtable out/bootprogress-full-link-20261125-r6/display/result.json
cd /mnt/d/Code/PortingiOS/UniXNU
"$p" -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

### 判读边界

- 多轮所有已采样线程均为 idle receive 且无接收证据，只说明采样时刻未见活动 handler，不等于请求未送达。
- 同一线程持续 RUNNABLE 而上下文切换计数不推进，指向调度问题；须按实例、TID 和采样时间关联。
- 持续文件系统等待或具体锁链指向服务端 I/O 或锁；服务端同步 XPC 或队列依赖提供 IPC 语义线索。
- 线程缺失、采样失败、截断或实例换代时判为不确定，不能将 no-hit 当成请求未送达。

## r13：LS 截断栈的 24 帧匹配（仅主机）

基于 r12 rowtag `2fe6d964fdc43a3ee9b6d024d69da2cc10999f62`；
本次修改前设备仓 HEAD 为 `0dc5317e9cce1ddf0ca4564e337ac231ecac096b`，
候选源码与 r12 相同。固定 UniXNU 输入仍为
`693f5d9cae8a408dd18b39f3f9fdc4228c934241`；构建前后官方 main
查询均为 `47657585ad2b357de7d544e7bd94057d0cef6c13`，未切换输入。
复用既有 `UniXNU/UniXNU-sheng@da9fab96aea0b5dcdb3bef730b10397276514dac`
的 `BootUiTraceCore.h` 回溯器（MIT），未引入新依赖。

- LS 对有效保存态先走原来的 8 个 FP 帧；仅第 8 帧有有效下一 FP、
  且浅层回溯无错时，在同一个 map/线程引用和同一缓冲区内续读最多
  16 帧。浅层已命中时仍续读，与 r12 的命中深页行为一致；浅层未命中
  但截断时也续读。PC 优先，其次按 F1–F24 顺序选首个命中，并保存
  实际地址、帧号、TID 和时间。
- `tr8` 是 8 帧后仍有下一 FP 的样本数；`tr24` 是续读 24 帧后仍有
  下一 FP 的样本数，两者可重叠。`checked` 仍是尝试过的名单项；
  `fail` 包含保存态不可用、读栈错误或采样失效。名单扫描结束但
  `fail>0` 或 `tr24>0` 且本轮无命中时显示 `incomplete-no-hit`；
  仅名单超限时显示 `partial-no-hit`。24 帧链恰好结束、无错误且
  无目标仍显示 `no-hit`。命中优先显示 `hit`，同时保留失败计数；
  上述结果都不证明请求是否送达。
- LS chain 页复用 hop 1 原来的空白行输出
  `MATCH s=L<gen> PC=<addr> tid=...` 或 `MATCH s=L<gen> F<n>=<addr>
  tid=...`；其他深页占位不变。地址行、MATCH 行、命中时间/TID 行
  和页眉须同代，撕裂或不一致即弃。历史命中不证明线程当前状态，
  冻结样本也不是地址空间原子快照。
- 名单仍最多 64 个 TID、每次发布最多 4 项；无新增跨锁域线程引用、
  锁序或采样时序改动。续读仍位于 task/scheduler/ulock 锁外，
  沿用读栈后的线程、slide 与进程身份复核。新增深层命中可进入原有
  owner 查询路径；续读可增加该 worker 的缺页和耗时，既有超时显示
  不是取消用户读操作的时间上限。SB/LS 根、22 行布局、轮换时间、
  framebuffer、copy 与终止生命周期未改。

主机结果（`self-checked`，无设备操作）：两个全新目录
`out/bootprogress-live-wait-lsd-r13/` 和
`out/bootprogress-live-wait-lsd-r13-cross/` 的 pass1 和各自同路径
pass2 均构建完成，两个 `reproduce.json` 均为 `identical: true`，
跨目录 `cmp` exit 0。`boot.img` 均为 169,951,232 B，SHA-256
`b1296b5cd59019dbec3a1cb2fff2278660d51c825b3b2742be12d3fff3fe84ce`。
四组 ASan/UBSan fixture 包含 F9/F24 唯一命中、恰好 24 帧 no-hit、
24 后仍截断、F9/F16 续读失败、PC 优先、失效与跨页代次；Legacy ABI
检查 31 项 / 358 槽。`sys_ulock.o` 及三个 Legacy 显示对象与 r12
逐字节相同；打包相对 presenter-sync-skip r3 仅变内核成员。
构建命令组末尾的 `wc` 因管道末行尾随 CR 将第二个文件名误判为不存在，
该命令组最终 exit 1；之后独立 `stat` 与 SHA-256 均核对了两个文件，
不将 `wc` 的失败计作构建失败或隐藏该错误。

独立复跑（WSL root，`a`、`z` 须为不存在的新目录；不访问设备）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/bootprogress-live-banner-20261128/build.py
a=out/bootprogress-live-wait-lsd-r13-verify-a
z=out/bootprogress-live-wait-lsd-r13-verify-b
"$p" -B "$b" "$a"
"$p" -B "$b" "$z"
"$p" -B "$b" "$a" --pass2
"$p" -B "$b" "$z" --pass2
cmp "$a/boot.img" "$z/boot.img"
sha256sum "$a/boot.img" "$z/boot.img"
export PATH=/home/wh1stl3/.local/bin:/opt/unixnu-linux/llvm/bin:/usr/bin:/bin
"$p" -B candidates/bootprogress-20261125/build-enuma-gop-legacy.py \
  --candidate "$a/prelink.macho" --plan "$a/prelink.json" \
  --source out/bootprogress-display-source-20261125 \
  --tree /mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree \
  --inspect "$a/final-abi.json" \
  --check-vtable out/bootprogress-full-link-20261125-r6/display/result.json
cd /mnt/d/Code/PortingiOS/UniXNU
"$p" -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```

待普通 reviewer、deep_reviewer 和独立 verifier 对最终提交及镜像复审；
既有 r12 审验不延伸至本候选。未接设备、刷写或重启。

## r12：LS 实例内有界 selector 扫描（仅主机）

### deep 必修：LS chain 地址行自带样本标记

初版 `08ee6de9151b64c6659b94381831dda48aa0d99c` 的 LS chain 帧行
没有代次。逐像素行刷新可以在页眉更新后退出，留下新页眉配旧地址，
因此初版不能用作修正后的候选。

修正版只在有效 LS chain 命中（冻结 hop 有效、有保存态且 TID 与命中
记录一致）时生成 `LS0 s=L<gen> PC=… LR=… e=… F…`。六个切片的
地址行与 `last-hit`/TID 行使用同一个 `s=L<gen>`，并和页眉
`snap=L<gen>` 核对。失效不出地址行；换窗只使用新窗口快照，不补旧行。
这不使整屏刷新原子化：实机仍须丢弃撕裂字形、标签不全、页码或标记
不一致的画面。SB、owner 页及 framebuffer/copy/终止 gate 不变。

修正版主机结果（`self-checked`）：`out/bootprogress-live-wait-lsd-r12-rowtag/`
与 `out/bootprogress-live-wait-lsd-r12-rowtag-cross/` 的 `boot.img`
均为 169,951,232 B，SHA-256
`ab68c5bb44792fa8bf8c4639953a6ce61bb7e8e9589bc25b1b4ca79d72304e7a`。
跨目录 `cmp` 退出 0，同路径 `--pass2` 返回 `identical: true`。
四组 ASan/UBSan 测试通过；新增覆盖六切片完整地址与同代标记、
TID 换代清空、离开和进入新窗口、无有效命中。最终 ABI 31 项 /
358 槽通过。提交候选时 deep 复审与独立 verifier 待办、无设备操作；
后续用户提供的最终审验和限制见
[r12 设备记录](bootprogress-live-wait-device-20261129.md#r12-rowtag-最终审验与写前状态)。

### 初版 r12 实现及历史构建记录

- `SB` 仍取 SpringBoard 首线程和原有 Mach 等待链。`LS` 精确匹配
  进程名 `lsd`（本 donor 的 `/usr/libexec/lsd`，不是路径认证），
  不再默认首线程，不从命中线程新增 IPC 跟随。
- 每轮在 task 锁下记最多 64 个 TID，每次发布最多尝试 4 个。
  命中则先发布，再从游标继续。超限标 `cap`；未命中报告
  `partial-no-hit`，不算全覆盖。新线程下轮纳入。仅在实例与 slide
  相同且最后命中 TID 仍列在任务中、未终止时保留历史样本；验证锁忙
  也撤下样本。没有跨 tick 持有的线程引用。
- 匹配限当前 PC 或前 8 个用户 FP 帧，以同实例 cached slide 去滑动。
  仅接受 21H461 CoreServices `[0x187cc6a68,0x187cc6bb4)` 和专属
  adapter `[0x187cc7048,0x187cc7060)`；共享处理、recovery、blocking
  fetch、队列名与 msgid 都不算。slide 未知不扫描。命中后沿同一
  FP 链续读至 24 帧上限，再复核线程状态、slide 和进程身份。
  FP 读取仍在 task、scheduler 和 ulock 锁外。
- 摘要的 `r` 是扫描轮；`checked` 计已尝试 roster 项，`fail` 计无
  有效保存态或回溯错误，`trunc` 计浅栈到 8 帧后仍有下一帧。
  LS 摘要的 `g` 为十六进制发布代次，`@` 为本次扫描开始的 uptime。
  两计数可以重叠。`no-hit checked=N` 不代表请求未送达。
  历史命中时间与 TID 随 LS 冻结详情显示，不当作线程当前状态，
  重发同一历史样本也不会增加 owner 的 `same`。
  运行中的线程不读 PCB，计入尝试失败。LS 线程读缺页会影响本根，
  不占 SpringBoard 的发布槽。
- `LS/chain` 六页展示同一冻结样本的 F1–F24；SB chain、两根 owner
  格式和深页占位保留。轮换 40 秒，22 行 / 119 列 / 12×28 与
  framebuffer/copy/终止不改。`req=uncorrelated` 表示 selector 栈
  不关联 SpringBoard 的具体请求。completion 调用、回复提交和
  客户端返回是三个不同事件，均未观测或推断。

主机结果（`self-checked`）：`out/bootprogress-live-wait-lsd-r12-final/`
和 `out/bootprogress-live-wait-lsd-r12-final-cross/` 的 `boot.img`
均为 169,951,232 B，SHA-256
`8ac9e1a33bf378fda53377f98a55e3a8c62d251a10df7507adeb38d501325efe`。
跨目录 `cmp` 退出 0；同路径 `--pass2` 返回 `identical: true`。
四组 ASan/UBSan 测试通过，Legacy ABI 检查 31 项 / 358 槽，
`sys_ulock.o` 和三个显示 C++ 对象与 r11 字节一致。未接设备。

复跑使用下列 r11 主机命令，换成两个全新 r12 输出目录。普通 deep
重点审查 roster 上限、退出/exec/slide 撤销、既有 task→sched
try-lock 与引用生命周期、续读边界和历史样本展示。未新增跨锁域
线程引用或改变锁序。

## r11：SpringBoard / lsd 双根与深页占位（仅主机）

以 r10 的源码和打包流程为基线；本轮源码基底为
`d7f4327f2ec4bc903047ce5b29d6edc222fe0ccc`，活动 UniXNU 基座仍固定
`693f5d9cae8a408dd18b39f3f9fdc4228c934241`，不随上游 HEAD 换 pin。

- 第二根由 `backboardd/BB` 换为 `lsd/LS`，第一根保持
  `SpringBoard/SB`。进程筛选和回调绑定仍按进程名精确比较；owner
  快照根码来自标签首字母，第二根由 `B` 变为 `L`。`BB seq(last16)`
  是独立的 backboardd trace 字段，保留不变。采样 lsd 不代表已证明
  SpringBoard 的 XPC 对端就是 lsd。
- 对新鲜、绑定仍有效但 `owner.applicable=false` 的 owner F9–F24
  页，用冻结快照的普通栈第 0 切片格式化 `STK`、wait、rel 三行，
  第四行显示 `OWNER<n> s=<根码><hex-gen> deep-stack=not-applicable`。
  深页索引不传给普通栈 formatter。F1–F8、已解析 owner、失效及超时
  分支均沿用 r10；必须按页眉 `snap=` 配对，不把占位当 owner 栈。
- 22 行、119 显示列、12×28 字元、时间、24 帧 owner 上限和 wait
  参数解码不变；未更改 framebuffer、copy、显示生命周期或终止 gate。
  此结果未证明设备进程存在、界面运行、实时等待关系或持久化。

主机结果（`self-checked`）：`out/bootprogress-live-wait-owner-r11/`
与 `out/bootprogress-live-wait-owner-r11-cross/` 的 `boot.img` 均为
169,951,232 B，SHA-256 均为
`411119bf8dd10aa3471a2b052cc8b796875f508c57cb24c4c77fd1fa7f6a33f0`；
跨目录 `cmp` 退出 0，主目录 `--pass2` 的 `identical` 为 `true`。
四组 ASan/UBSan 主机测试覆盖既有身份、缺页隔离、显示 gate/copy，
以及从实际源码提取的根选择、浅页与 F9–F24 占位、resolved、身份
失效、timeout 和 stale。保留 `BB seq(last16)` 的源字符串检查；
打包成员相对 presenter-sync-skip r3 仅替换 `Payloads/kernel.macho`。
最终 Legacy ABI 检查 31 项、358 槽；`sys_ulock.o` 与三个 Legacy
显示 C++ 对象的哈希均与 r10 相同。未接设备、未部署。

提交候选时待送 `deep_reviewer`；后续用户提供的 deep 分流结论是
本提交无需 deep 审查，**不是 deep PASS 或镜像放行**。分流理由、
普通 `reviewer` 与独立 `verifier` 结论和条件见
[r11 设备记录](bootprogress-live-wait-device-20261129.md#r11-审验登记与上机判据)；
不得将 r10 的审验套用于 r11。

独立复跑（WSL root，两个输出目录须不存在）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/bootprogress-live-banner-20261128/build.py
a=out/bootprogress-live-wait-owner-r11-verify-a
z=out/bootprogress-live-wait-owner-r11-verify-b
"$p" -B "$b" "$a"
"$p" -B "$b" "$z"
"$p" -B "$b" "$a" --pass2
sha256sum "$a/boot.img" "$z/boot.img"
cmp "$a/boot.img" "$z/boot.img"
export PATH=/home/wh1stl3/.local/bin:/opt/unixnu-linux/llvm/bin:/usr/bin:/bin
"$p" -B candidates/bootprogress-20261125/build-enuma-gop-legacy.py \
  --candidate "$a/prelink.macho" --plan "$a/prelink.json" \
  --source out/bootprogress-display-source-20261125 \
  --tree /mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree \
  --inspect "$a/final-abi.json" \
  --check-vtable out/bootprogress-full-link-20261125-r6/display/result.json
cd /mnt/d/Code/PortingiOS/UniXNU
"$p" -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```

## r10：同一 owner 快照的深栈与 Mach 入参（仅主机）

本轮只给 r9 观察到的 SpringBoard owner 路径补诊断证据，不把目标 TID
`1b6`、特定进程名或服务名硬编码。继续使用 r9 的 owner 保活、等待状态
复核、PID/task 代次与 cached slide 检查；不新增线程引用或 IPC port 跟随。

- `wait-probe.inc` 仅把已经选定的 owner 的 FP walk 上限从 8 提到
  **24**；普通根及 Mach hop 仍最多 8。用户读在已释放 ulock、task
  与 scheduler locks 后，使用同一次保存态的 FP、同一引用的 map；
  原 r9 的二次 waiter/owner 验证继续门控发布。`e` 是 FP walk 错误，
  零值也不保证完整栈；24 是上限，不是实际深度。
- `wait-chain.h` / `live-banner.inc` 以 2 秒为页，先连续显示
  `SB/owner F1–4 … F21–24`（12 秒），再是 BB 的同组，最后是 SB、BB
  各两页原来的 `chain`（总周期 32 秒）。进入一个 owner 窗口时拷贝
  一次已发布的新鲜快照，不冻结线程；每次刷新只用新发布快照验证身份、
  waiter/owner TID、锁与 wait 信息、cached slide 和输出用的 syscall
  参数。任一失配、过期或 worker timeout 清空该 hop，不在同一个窗口内
  重新绑定。最新根摘要仍独立推进；页眉 `snap=<根码><hex-gen>@<sample_up>`
  与 waiter、参数、owner、帧的 `s=<根码><hex-gen>` 一致才能配对
  （`S`/`B` 避免两根代次同号碰撞）。原行租约可中断
  刷新；实际帧遇到不匹配的标签，不拼接。
- owner 的第二行新增 `OWNn s=… hint=… sys=…`。只有已采样的 Mach
  端口 wait 且 `x16=-47` 才按固定 XNU 解码：
  `mach_msg.c:938–942,971–980,1021` 的 x1 options `S/R`、
  x3 的 `dst/local`，x5 高半的 `rcv`，x4 高半的 `msgid`。
  无 send/receive 对应字段时显示 `-`。这些是**保存的 syscall 入参和
  进程 IPC 名空间里的端口名**，不是实际接收者、服务身份或 XPC selector；不查
  port、reply 或 payload。若 F9+ 仍只有通用代理帧，只能停在
  「同步 XPC，对端未定」，不预设 lsd。
- 早期诊断页标题新增 `sample_up`，区分本次采集开始和组装标题时的
  `up`，保留 `diag+`。banner 22 行与 framebuffer、copy、终止均不改。

**提交时待 deep 复审**：24 帧边界、缺页后的 owner/exec/slide 复核、
冻结页面失效和跨页配对、参数 ABI，以及无 ulock/turnstile/sched
锁中用户回溯。r9 许可和一次性实机边界不变；当时此候选没有设备授权。
后续主控提供的最终审验及只刷不重启授权见
[设备记录](bootprogress-live-wait-device-20261129.md#r10-最终审验与写前状态)。

主机结果（`self-checked`）：`out/bootprogress-live-wait-owner-r10-tagged/`
与 `out/bootprogress-live-wait-owner-r10-tagged-cross/` 的 `boot.img`
均为 169,951,232 B，SHA-256 为
`e4eeaca9f8904a55ccf3e92a64a3bbbb04b6fb21c2186ef4a01607c6a8ff7ca1`；
跨目录 `cmp` 退出 0，主目录 `--pass2` 返回 `identical: true`。
三组主机测试通过，覆盖 24 帧上限、冻结样本失效、根码与代次标记、
Mach 参数解码和既有显示 gate/copy。最终 Legacy ABI 检查 31 项、
358 槽；`sys_ulock.o` 与三个 Legacy 显示 C++ 对象均与 r9 字节一致。

独立复跑（WSL root，使用两个新的输出目录）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/bootprogress-live-banner-20261128/build.py
a=out/bootprogress-live-wait-owner-r10-verify-a
z=out/bootprogress-live-wait-owner-r10-verify-b
"$p" -B "$b" "$a"
"$p" -B "$b" "$z"
"$p" -B "$b" "$a" --pass2
sha256sum "$a/boot.img" "$z/boot.img"
cmp "$a/boot.img" "$z/boot.img"
export PATH=/home/wh1stl3/.local/bin:/opt/unixnu-linux/llvm/bin:/usr/bin:/bin
"$p" -B candidates/bootprogress-20261125/build-enuma-gop-legacy.py \
  --candidate "$a/prelink.macho" --plan "$a/prelink.json" \
  --source out/bootprogress-display-source-20261125 \
  --tree /mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree \
  --inspect "$a/final-abi.json" \
  --check-vtable out/bootprogress-full-link-20261125-r6/display/result.json
cd /mnt/d/Code/PortingiOS/UniXNU
"$p" -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```

## r9：双根与 ulock owner（仅主机候选）

r8 实机首帧的 `state=1 hint=10 trap=544` 不是 Mach 对端等待：
XNU `thread.h:479`、`block_hint.h:43`、`syscalls.master:856` 分别对应
`TH_WAIT`、`kThreadWaitUserLock`、`sys_ulock_wait2(operation, addr, value,
timeout, value2)`。`opt` 与 `remote` 是 r8 的错误标签，不是 owner
证据；首帧 `x1=0x201914878` 是锁地址。`sys_ulock.c:505–546` 按
`x0` 低 8 位分 opcode（旧 syscall 515 转至 wait2）。

- 固定 `d8b80295` 的 `bsd/kern/sys_ulock.c:164–167,681–742`
  对私有 `UL_UNFAIR_LOCK`（02）维护 `ull_owner` 的 +1 thread 引用，
  这是该对象**最近一次内核确认**的 owner，不是保证仍持锁的证明。
  `:1048–1057` 可更新或清空它。compare-and-wait 类不建立 owner；
  共享 unfair opcode 04 不在本候选解析域。只在用户态锁类型与
  syscall 同时匹配时解码参数；非 Mach 不伪造 Mach 边。
- 构建只将 `wait-owner.inc` 附在生成目录的固定 `sys_ulock.c` 后。
  `ULL_MUST_EXIST` 以 `(waiter task, 用户地址)` 找既有对象，不分配、
  不用 event 还原指针，也不读取晚到的用户锁字。先对比对象 event
  和 opcode；持有 ull 锁期间由 Mach 编译单元 try-lock waiter，
  复核状态/hint/event/c_switch，再给 cached owner 增一引用。
  `ull_put` 后才按 owner 的实际 TID/任务代次取状态和用户帧；
  读完再查一次对象、waiter 和 owner 身份。所有 owner 引用在锁外释放。
  `owner=changed`/`unresolvable` 不保留旧 owner 栈。`ONCPU` 或
  `RUNNABLE` 不读运行中的 PCB，显示 `user-stack=unavailable`。
  `same` 是连续发布的相同身份/锁地址/操作/owner 组合次数，不是等待时长，
  不能排除采样间已获锁或再次等待。
- SpringBoard 和 backboardd 均标 `first`，不推断后者首线程是 render。
  两个固定 worker 分别持有 draft/快照/锁及两跳预算；一根缺页不会占住
  另一根的发布槽。超过 6 秒显示 `sample-timeout` 或 `stale`，不取消
  在途 VM 读取。诊断页与 banner 共用 `up`（Mach uptime）和
  `diag+`（首次诊断采样起的秒数，用于对齐录像）；每根保留自己的
  `gen`、`age`、`sample_up`（该次遍历开始时刻，不是每帧同时采集）。
- `cache_slide` 来自 XNU telemetry 所用的 task 字段：`task.c:1690` 的
  `UINT32_MAX` 表未缓存，`vm_shared_region.c:1043–1048` 成功设置，
  `0` 是有效值。前后核对 slide 及进程代次，缺同步采集的 cache UUID
  不输出。无内核栈时只显示经复核且 XNU 能去 slide 的 `continuation`，
  不显示参数或将其当作当前 PC；`k=ok` 表示取到至少首个合法内核帧，
  非完整 unwind。
- 矩形、22 行/119 列/12×28、row lease、copy、终止 gate 不改。
  两根摘要常驻（替代最旧两条 EXIT 行），详情每三秒轮换根/owner 或
  chain/帧组；每组最多四条完整地址，轮换可看到全部八个用户 FP 帧。

**提交时 deep 待审**：`ull_get` bucket→ull 与新增 ull→sched try-lock、
waitq/turnstile 的反向依赖、事件对象复用及 owner +1 引用、运行线程
PCB 禁读和 continuation/stack handoff、exec 与 slide 稳定性、双 worker
缺页隔离。主机测试不能建立这些内核契约；r8 的上机授权不延伸到 r9。
后续主控提供的最终审验判定及条件见
[设备记录](bootprogress-live-wait-device-20261129.md#r9-审验信息与写前状态)。

### r9 主机结果（`self-checked`）

`out/bootprogress-live-wait-owner-r9/boot.img` 与
`out/bootprogress-live-wait-owner-r9-cross/boot.img` 均为 169,951,232 B，
SHA-256 均为 `d06ab93d9859eb47abed6a33b3c745c768d150bf48980e2223e00937ddc605ef`；
跨路径 `cmp` 退出 0；主目录 `--pass2` 退出 0、`identical: true`。
交叉目录的初次组合命令用尽 120 秒，停在其 pass2；该轮不计为成功
复建，后续主目录单独重跑 pass2。相对 presenter-sync-skip r3 只变内核成员。
三个 Legacy C++ 对象与 r8 字节相同，ABI 检查 31 项和 358 槽；
native/prelink 无 undefined，成品中有 owner lookup → waiter 检查和
thread retain 边。ASan/UBSan wait fixture 核对四种 owner 标签、同组合
计数及换 owner 重置、ULOCK/psynch 解码、完整帧切片、exec 清空、
一根模拟 VM 缺页期间另一根八次发布；既有 gate/字体/并发 fixture 通过。

独立复跑（WSL root；两个输出均须新建，给三次构建各自足够超时）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/bootprogress-live-banner-20261128/build.py
a=out/bootprogress-live-wait-owner-r9-verify-a
z=out/bootprogress-live-wait-owner-r9-verify-b
"$p" -B "$b" "$a"
"$p" -B "$b" "$z"
"$p" -B "$b" "$a" --pass2
sha256sum "$a/boot.img" "$z/boot.img"
cmp "$a/boot.img" "$z/boot.img"
export PATH=/home/wh1stl3/.local/bin:/opt/unixnu-linux/llvm/bin:/usr/bin:/bin
"$p" -B candidates/bootprogress-20261125/build-enuma-gop-legacy.py \
  --candidate "$a/prelink.macho" --plan "$a/prelink.json" \
  --source out/bootprogress-display-source-20261125 \
  --tree /mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree \
  --inspect "$a/final-abi.json" \
  --check-vtable out/bootprogress-full-link-20261125-r6/display/result.json
cd /mnt/d/Code/PortingiOS/UniXNU
"$p" -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```

## 2026-11-29：同 donor 等待链候选

当时用户恢复候选并明确授权复制指定 sheng 原始源码；该轮只做主机候选。
后续审验与设备授权见[设备记录](bootprogress-live-wait-device-20261129.md)。
包底是 presenter-sync-skip r3；保留两个 backboardd fixup、SYS 179 trace、
ADT、trustcache 和 scratch seed。默认配方和 series 不变。

### 来源

`UniXNU/UniXNU-sheng` 的历史 `da9fab96aea0b5dcdb3bef730b10397276514dac`
和 `0c2046b84dbee545e7e3923eb74d7bb1ce020978` 的 `board.toml:9–15`
均默认 `iPad7,1 / iPadOS 17.7.11 / 21H461`。五个文件在这两次提交
逐字节相同，因此统一使用 `da9fab9`。比较点 `c8f92b208068eeaa4cd2b0f592671f04ee70076e`
是缓存镜像的 `main`，默认 `ipados-27.0.1-24A446`，另有 21H461
override；仅 `BootProcessProbe.c` 与同 donor 版本相同，其余四个不同。
未以 27 的参数或行为推断 21H461。

| `package/` 文件 | `da9fab9` Git blob | SPDX |
| --- | --- | --- |
| `BootProcessProbe.c` | `73a9ab327f7f7021a2679b3d02fda65b648cb428` | BSD-2-Clause-Patent |
| `BootUiTraceProbe.c` | `fc3b4cc5824cfb415989b5f4bd351d46cb4a5039` | MIT |
| `BootUiTraceCore.h` | `3ecf40ef79aa4e7ad7e0110d8b05301d2b805225` | MIT |
| `BootUiTraceDetails.h` | `70baf550d4c5721fc94fdf96baf7dcf1bbcc11a6` | MIT |
| `BootProgress.c` | `67d49e34bca6aa8dbe6d2875587ebfb52869b8cd` | MIT |

`trace-stage.py` 复核 blob 后原样复制到本地候选输出，再生成带 SPDX
标识的编译切片；保留进程遍历 ABI、寄存器提取、VM 读取和帧步进、
detail 布局与原版 `px_text` 字形位序。Git 仅存 enuma 适配与提取器。
用户授权仅作为本轮实施决定；四个 MIT 文件仍缺版权和许可正文，不宣称
许可闭合，也不以 BSD 根许可替代。BSD 根许可原通知见[来源审计](bootprogress-source-provenance-20261126.md)。
未使用此前扣留的 `page.h`/`sample.inc`；前置页保留 enuma 独立证据面板，
但旧的长 UFS/日志和活动时间布局不在该候选中。字体沿用下文钉住的 enuma
固件 `Font.h`。

### 实现和审查边界

- `wait-probe.inc` 用独立 kernel worker 按两秒周期采样目标（默认
  SpringBoard）首线程及最多两跳。`proc_iterate` filter 只预筛；持有
  实际到达的 proc 引用的 callout 再核对目标名称，才定位并引用 task。
  `mach_msg2` 以固定 xnu-10063 的 `-47`、x1 options 和 x3 低半部
  remote 解释，只在对应的 Mach 端口 wait 上尝试。每个 hop 复制当前
  receive-right owner 的 `(pid, task_uniqueid)`。后续 `proc_find`
  将上一跳的 expected 与本跳一次读取的 observed 分开，拒绝 PID 复用
  与环。send-right owner 是候选关系，不等于
  已确认等待者、消息匹配或因果栈。
- task/thread/map/space 生命周期分开；只在 sched try-lock 内检查
  TH 状态、保存态与有界 kernel frames，锁外读用户 map，复查线程
  状态与切换计数后才允许跟随。因固定 XNU `kern_exec.c` 会重设 task
  unique ID，采样前后重新持有 proc 引用，核对 task 指针、
  `proc_uniqueid`、`proc_pidversion` 和 task ID；变化整跳标
  `WAIT_CHANGED` 且清空寄存器、栈和后续 peer。renderer 只尝试复制完整快照，锁外格式化，
  新 generation 主动提交刷新；超过六秒丢弃旧帧/边并明确标示陈旧。
  缺页可阻塞 worker，但不阻塞扫描输出或退役。
- `live-banner.inc` 用 119 列 × 22 行，前三类原观察继续保留，并为目标和
  两跳各出 4 行 `STK`/`wait state`/`peer`/用户帧。1600×2560 上用 12×28
  字格，区域 x=[8,1436)、y=[1928,2544)。像素仍按行租约保护；
  真实首个 CPU scanout 才启用。本轮没有证明现场 logo 与横幅共存或连续可见。
- `build.py` 注入的 Legacy wrapper 在入口持有强引用，并在绑定的
  family workloop gate 内同步运行。`live-provider.h` 的私有 GOP nub
  在 attach 之前持有并返回同一个 workloop；无法绑定则拒绝启动，
  不回退到双 gate 或无 gate。`free` 幂等关闭，不等该 gate；`stop` 先关闭再
  排空行、copy、UPDATE 和完整 operation 后才触及队列和映射。非法
  非 waitable/递归 `stop` 不排空也不继续释放，故障停止而不返回给
  `actionStop`。非 waitable kick/start/update 直接拒绝。UPDATE 未经提交
  检查遇 STOP/PANIC 则不发布；通过检查后的在途发布由 stop 排空。
  换代置 `DISABLED`，不置 `STOP`；blank / half / BGRA 三路在第一次
  store 前复核保留映射与槽一致，`dsb` 后出租约。panic 只关准入。

### r5 拒绝与终止锁序修正

用户转述 `deep_reviewer` 对 `9157a603…5020eb` 判 FAIL：链头未在
callout 复核、task ID 可换代、`stop` 与 copy 在不同 workloop。r5 不部署。
修订版以相同 workloop 对象而不是等待超时处理第三项：

- 固定 21H461 原版 `IOMobileFramebufferLegacy::init` 入口
  `0xfffffff005786e20`，先调用分配再于 `0xfffffff005786f5c` 保存
  workloop；`getWorkLoop` 在 `0xfffffff00578cb84` 取同一字段。
  enuma 早期 probe 先成功执行 `object->init()`，晚期 probe 才调用
  `enuma_live_make_nub`，分别为 display 和新 nub retain 该对象后才 attach。
- 固定 XNU `IOService.cpp:2502–2516,3139,3356`：`_workLoopAction`
  对 **provider** 的虚 `getWorkLoop()` 做 `runAction`，随后同步
  `client->stop` 后才 close/detach。私有 nub 覆盖该 getter；kick/start
  也只在该绑定对象门内准入，后续 `finishTransfer → completeCurrentSwap`
  仍在门内。`IOWorkLoop.cpp:565–576` 的 `runAction` 同步持有该对象的
  递归 gate。实际 XNU 工作树对 `IOService.cpp` 的本地差异仅 `setRootMedia`，
  不改变上述终止路径。`stop` 排空时不持有另一把 provider gate；最后在途的横幅行
  不请求 workloop。代码没有替换 donor family vtable 槽。
- `kern_proc.c:3633–3712` 中 filter 结果只保留 PID；重新查到的 proc
  不必是同一实例。`kern_exec.c:6869–6870` 先更新 pidversion，再调用
  `task_set_uniqueid`；`osfmk/kern/task.c:2624–2627` 写入新的 task ID。
  修订版不把 port lock 当作阻止 exec 的锁，也不在用户 VM 读期间保留
  BSD proc 引用。
- 跨目录 r7 探测：`-ffile-prefix-map=<out>=.` 使三个编译单元及归档
  一致，但 ld64 `N_OSO` 仍记录 `video_console.o` 和归档两成员的绝对
  路径，造成 native/prelink/boot 不同。配方再用 `-oso_prefix <out>/`
  去掉这些路径前缀，并拒绝仍含输出绝对路径的两个 Mach-O。

当时须由 `deep_reviewer` 复核共享 gate 对象在失败启动、正常终止及 `free`
的引用与调用域、反向依赖和重入可达性、横幅 VC backing、
panic 交错、IPC port lock 对 receiver task ID 的保护、ABI、用户缺页
和两跳竞态。主机 fixture 不建立这些内核运行时契约；后续主控提供的审验
结论和条件见[设备记录](bootprogress-live-wait-device-20261129.md#最终审验主控提供)。

### r8 主机结果（`self-checked`）

`out/bootprogress-live-wait-20261129-r8/boot.img` 与
`out/bootprogress-live-wait-cross-path-r8/boot.img` 均为 169,951,232 B，
SHA-256 均为 `6f803d3be1270df291a8452148cc1baf7b4f35e9a77de66557d78a7d1237e1fe`，
`cmp` exit 0。第二目录同路径 `--pass2` exit 0，`identical: true`。
三遍 ASan/UBSan fixture 含同 PID 错名 callout 拒绝、单读 ID 比较后
换代、读用户帧时换代及清除数据/peer；既有 gate、字体、并发及三条
copy 路径检查通过。最终 prelink 中检查了 late probe 调用 nub factory
和 `EnumaLiveNub::getWorkLoop` 的实际 getter；ABI inspector exit 0，
复核 31 项和 358 槽。相对 presenter-sync-skip r3 仍仅更改内核成员。
当次构建无设备操作，且当时未独立复审或复跑。

### r5 历史主机结果（`self-checked`，deep FAIL）

`out/bootprogress-live-wait-20261129-r5/boot.img` 为 **169,951,232 B**，
SHA-256 `9157a603cc67480724bfb57cebd9c1541c228ef61dd70ca561c8759e4e5020eb`。
同路径 pass1 / `--pass2` 均退出 0，`reproduce.json` 中
`same_path: true`、`identical: true`。相对 presenter-sync-skip r3，
只有 FAT 中的 `Payloads/kernel.macho` 改变；槽余量 31,375,360 B。
两遍 ASan/UBSan 跑过 gate/有界像素、95 glyph 与同 donor 原版
`px_text` 像素对照、并发互斥、五个生命周期窗口、未提交 UPDATE、
换代及 panic、PID 身份和缺页/三跳角色行 fixture（目标加两跳）。
ARM64 重编两单元、native/prelink 无 undefined，最终三条 scanout
copy 边与 stop/free 分离通过；`--inspect --check-vtable` 退出 0，
复核 31 项原版 ABI 及 358 个 Legacy 槽。未接设备，未进行独立审验。

复跑（WSL root；两个 pass1 目录均须未存在，`--pass2` 用第二个路径）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/bootprogress-live-banner-20261128/build.py
o=out/bootprogress-live-wait-verifier-a
other=out/bootprogress-live-wait-verifier-b
"$p" -B "$b" "$o"
"$p" -B "$b" "$other"
"$p" -B "$b" "$other" --pass2
sha256sum "$o/boot.img" "$other/boot.img"
cmp "$o/boot.img" "$other/boot.img"
export PATH=/home/wh1stl3/.local/bin:/opt/unixnu-linux/llvm/bin:/usr/bin:/bin
"$p" -B candidates/bootprogress-20261125/build-enuma-gop-legacy.py \
  --candidate "$o/prelink.macho" --plan "$o/prelink.json" \
  --source out/bootprogress-display-source-20261125 \
  --tree /mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree \
  --inspect "$o/final-abi.json" \
  --check-vtable out/bootprogress-full-link-20261125-r6/display/result.json
cd /mnt/d/Code/PortingiOS/UniXNU
"$p" -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```

## 2026-11-28 历史记录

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

以下是 r8 历史复跑命令，需历史配方（不能用当前等待链版本代替）。在 WSL root：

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
