# enuma Data store 候选（2026-12-01）

## 实机观察所用候选：live bootprogress + 固定 DS 行

状态：`self-checked`，仅主机。基线是
`candidates/bootprogress-live-banner-20261128/build.py`（r13 血统、现有 LSW 精确分类修订 `041753c`），
不再从 r64 链接或打包。r64 仍是该面板基线本来就用的 **ShengUfs 组件输入**。
开启 `--enable` 才传 `XNU_ENUMA_DATA_STORE=1`，在这个归档的源副本上重放既有锁修复和
`storeBound` 初始化补丁。`live.py` 只替换 live-banner 链接命令中的 ShengUfs/RamBlock
归档参数，并在 live-banner 的 FAT 打包步骤追加 `sheng-data-persist=2`；`--enable --reset`
再追加 `sheng-data-reset=1`，单独 `--reset` 拒绝且不创建输出。不叠用旧 r64 的
链接、配置或整包。两边没有重叠的源 hunk。RamBlock 复用此基线的
`UniXNU/RamBlock@4be2d7eb05ef5a98126c91e0302c149140c0e3e1` 及既有本地派生源
（BSD-2-Clause-Patent），只替换 `NativeRamBlock.o`，其 `original-bindings.o` 字节不变。
ADT、trustcache、scratch seed、trace/fixup 参数及 shim 不变；只改内核与 `unixnu.toml`。
构建从最终 `boot.img` 提取 `boot-unixnu.toml` 并核查 `xnu` 项实含预期 store/reset 参数。

`live.py` 在暂存的 `live-banner.inc` 的 `panel_sample()` 写 `main[43]`，
在 `enuma_live_sample()` 写固定栏 `live_rows[10]`，分页区从 `LIVE_DIAG_ROWS=11` 开始。
DS 不依赖滚动日志或 LS 页选择；基线保留 LS/LSW，不含独立 DataArk 候选的 ARK 行，
本候选不移植 ARK 的行为。显示仍受既有 boot panel/live handoff、刷新及停止条件约束。

```
DS pending
DS mode=2 bound=1 ovl=reset wr=ok rsn=NONE gen=1 pg=0/17 rd=na
DS mode=2 bound=1 ovl=resumed wr=na rsn=NONE gen=1 pg=17/17 rd=ok
```

- `mode`：首次进入 root 路径或 RamBlock store attach 后，取 `native_ufs_store_mode()`；
  此前显示 `DS pending`。`bound` 是已发布 geometry 中的 `storeBound`，撤销清零；
  不是 owner placement 已认证，也不等于开窗或挂载成功。
- `ovl`：`none` 为未得可应用 overlay（包括只读 Blank）；`kept` 为 `PersistOverlay::Kept`
  且非损坏 header，未修改旧窗口；`resumed` 为 `Resumed`；`reset` 为 `Fresh`；
  `bad` 为损坏 header 或 `Failed`。`bad` 不意味着执行 reset，`resumed` 也不证明
  APFS 后续挂载成功。
- `wr`：首次 `native_ufs_store_write()` 请求，`na` 表示尚未尝试或尚未返回，
  `ok`/`fail` 为整个调用的结果；不会被后续写覆盖。`fail` 不能排除已完成的前缀或超时后
  未知的介质结果；`ok` 不证明断电持久。此行不会主动探写。
- `rsn`：当前观测到的拒绝类别。`CRC` 含主 GPT header CRC/revision 合并分支；
  `CAPACITY` 是已有 `size` 窗口拒绝，不代表实测 LUN 容量；`RANGE` 是 GPT/窗口范围，
  `GEOMETRY` 是 GPT 格式/布局或绑定拒绝。另有 `NOT_READY`、`OFF`、`OWNER`、
  `MANIFEST`、`UNSUPPORTED`（大 seed 的 mode 1）和 `NONE`。`ALLOC` 是 attach 的 bitmap/stage
  或只读恢复的页分配失败；`FMT` 是 header 损坏或 bitmap 越界位等非 I/O 格式拒绝；
  `IO` 是下层 store 读、写、同步返回失败（含传输前拒绝，不表示已提交硬件命令）。
  这条基线没有独立 GUID 或 `NXSB_UNIMPLEMENTED` 准入分支，不伪造对应原因码；
  RamBlock 的前后 GPT 复核仍只是原有诊断，不变成新门禁。

- `gen` 是 `SHNGDATA` header 的 32 位 generation。`pg=<打开时>/<当前>` 是 bitmap 的置位
  页数，不是写请求数。打开时计数在后续 Data I/O 前固定；当前计数只在完整成功的
  mode 2 Data 写请求后更新，不会将失败请求修改的内存 bitmap 当作持久证据。
  `rd=ok` 表示本次启动首次 Data 写入之前，曾完成一个至少读取了一个 overlay 页的 Data 读请求。

### 首装与冷启动验收

`NativeRamBlock.cpp:79-82` 的 `discardRequested()` 用 32 位值解析 `sheng-data-reset`
并接受 1/2；候选使用 1，不请求 Setup。实际编译的是 `live.py` 固定哈希的 RamBlock 派生源；
该副本 `:101-111` 在 store 开窗成功并分配后，才把 reset 和 mode 1 的只读标志交给
`PersistOverlay.h:82-108`。空白/外来、不匹配或损坏的 overlay 在无 reset 时不写；
mode 2 显式 reset 也可以丢弃有效旧 overlay，顺序为清零 bitmap → sync → 写带 seed、代数与 CRC
的 `SHNGDATA` header → sync → `Fresh`。重建不具备事务原子性，尤其旧 header 可能还在；
**reset 候选每次引导都会重置，只允许用于另获授权且明确可丢弃的首装窗口**。

1. 首装用 `--enable --reset`。记录 `mode=2 bound=1 ovl=reset wr=ok rsn=NONE`、
   `gen=G pg=0/N` 且 `N>0`。`wr=ok` 也可能仅是 reset 的首个 bitmap 写；必须有
   `N>0` 才算启动期间真实 Data 写入了页与位图。没有正计数时不宣称已留下标记。
2. 真正断电后只用 `--enable` 镜像，记录 `mode=2 bound=1 ovl=resumed rsn=NONE`、
   同一 `gen=G` 与 `pg=M/...` 且 `M>=N`。首装面板取样后可能还有 Data 写入，所以
   `M` 不强制等于 `N`；冷启的新写入不会增加打开时的 `M`。`kept`、`bad`、代数不匹配或
   `M<N` 不通过。再观察 `rd=ok` 才有旧 overlay 数据页读成功的证据；没有它只确认 header/bitmap 恢复。

不新增 VFS marker 或主动探写；该判据确认同 seed 的 header/bitmap 跨断电恢复和至少一页
底层读成功，不做 payload 内容逐字节核对，也不证明特定文件、APFS 挂载或用户态里程碑。

### 主机构建

关闭版 `boot.img`、`native.macho`、`video_console.o` 对 live-banner 基线 `cmp` 一致；
关闭版 ShengUfs 对象/归档与 r64 输入 `cmp` 一致。两种开启版各自 pass1/pass2 的
`boot.img` 和 `result.json` 均 `cmp` 一致；两种开启版的 prelink 相同，FAT 项仅配置有差别。
记录位于 `out/enuma-data-store-first-install-20261201-{off,on1,on2,reset1,reset2}/`。

| 构建 | `boot.img` 大小（B） | SHA-256 |
| --- | ---: | --- |
| 关闭 | 169,951,232 | `de489be86efa6e8e385a07d33c1ea8198efd6e40f492651058fba0051d69936e` |
| 开启，无 reset，pass1 / pass2 | 169,951,232 | `f29fa49c65f112c549c97c00272dfa87e0261a72d1d4cdb476fef05d387009ac` |
| 开启，带 reset，pass1 / pass2 | 169,951,232 | `07087d303166d3572e9f56ec478be8642898b97b2a095d458a6009513ccca466` |

复跑 DS-only 镜像（设备仓检出 `1e8d18e`，WSL root，五个全新 `out/` 子目录）：

```sh
set -e
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/enuma-data-store-20261201/build.py
o=out/verify-data-store-first-install
"$p" -B scripts/tests/test_enuma_data_store.py -v
"$p" -B "$b" "$o-off"
"$p" -B "$b" "$o-on1" --enable
"$p" -B "$b" "$o-on2" --enable --pass2 "$o-on1"
"$p" -B "$b" "$o-reset1" --enable --reset
"$p" -B "$b" "$o-reset2" --enable --reset --pass2 "$o-reset1"
cmp "$o-off/boot.img" out/bootprogress-lsw-exact-20261201-c/boot.img
cmp "$o-off/video_console.o" out/bootprogress-lsw-exact-20261201-c/video_console.o
cmp "$o-off/native.macho" out/bootprogress-lsw-exact-20261201-c/native.macho
cmp "$o-off/NativeUfs.o" out/ufs-sm8250-ustack-20261124-r64/objects/NativeUfs.o
cmp "$o-off/libShengUfs.a" out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a
cmp "$o-on1/boot.img" "$o-on2/boot.img"
cmp "$o-on1/result.json" "$o-on2/result.json"
cmp "$o-reset1/boot.img" "$o-reset2/boot.img"
cmp "$o-reset1/result.json" "$o-reset2/result.json"
cmp "$o-on1/prelink.macho" "$o-reset1/prelink.macho"
sha256sum "$o"-{off,on1,on2,reset1,reset2}/boot.img
cd ../../UniXNU
"$p" -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

全量 5 个 host 测试通过。ASan/UBSan 组合 fixture 连续运行实际 DS 填行与 live trace
页格式化，断言零基 `[10]` 的 DS 不被覆盖，`[11]` 与 `[22]` 仍属于等待链；
构建中的 live-banner fixture、358 槽和 native/prelink 零未定义符号检查通过。
最终整合待 deep review 和独立 verifier；未接设备、未刷写，未验证面板实显或持久 Data。

## 跨断电 overlay 恢复单次观察

`self-checked`，两帧均为用户转录的单帧照片，无录像，未独立核读：

- 首装 reset：`DS mode=2 bound=1 ovl=reset wr=ok rsn=NONE gen=1 pg=0/41081 rd=na`
- 真断电冷启（无 reset）：`DS mode=2 bound=1 ovl=resumed wr=ok rsn=NONE gen=1 pg=41089/41143 rd=ok`
- 两帧相同：`LSW reg=0 inst=0 seed=0 other=2 total=2 ild=no ildw=na`

冷启代数相同，打开时已有 41089 页（不少于首装帧的 41081 页），且 `rd=ok`。
这是跨断电 overlay 恢复单次观察，包含至少一个旧 overlay 数据页读成功；未证明 APFS
挂载、内容正确或界面可交互，不提升阶段。

## 跨断电视察（2026-12-01）

`self-checked`：每次启动各一帧用户提供的照片，以下由主控转录，未独立核读；无录像。

首装在 23:18 前一次启动，镜像 SHA-256
`07087d303166d3572e9f56ec478be8642898b97b2a095d458a6009513ccca466`，
含 `sheng-data-persist=2` 和 `sheng-data-reset=1`。同帧另有 `mobileactivationd p=9a …`。

```text
DS mode=2 bound=1 ovl=reset wr=ok rsn=NONE gen=1 pg=0/41081 rd=na
LSW g=34 reg=0 inst=0 seed=0 other=2 total=2 ild=no ildw=na
```

真断电后换无 reset 镜像冷启，镜像 SHA-256
`f29fa49c65f112c549c97c00272dfa87e0261a72d1d4cdb476fef05d387009ac`，
同帧另有 `PROC census: enuma-ps n=110`。

```text
DS mode=2 bound=1 ovl=resumed wr=ok rsn=NONE gen=1 pg=41089/41143 rd=ok
LSW g=8 reg=0 inst=0 seed=0 other=2 total=2 ild=no ildw=na
```

判据对照：首装 `N=41081>0`；冷启 `gen=1` 与首装相同，
打开时 `M=41089 ≥ N`，且 `rd=ok`。按面板定义，这一单次观察仅支持同 seed、
同代 overlay 的 header/bitmap 跨断电恢复，以及首次新写前读回至少一个已置位页。
不证明 APFS 从 UFS 窗口挂载成功、页内容逐字节正确、用户态数据跨重启保留或界面可交互；
阶段不提升。

两帧 `LSW` 均为 `reg=inst=seed=0`、`ild=no`（采样时 `installd` 不在进程表）；
这是待查线索，不是原因或运行状态的结论。

## Data 文件持久计数探针

开启 `XNU_ENUMA_DATA_STORE=1` 的构建在 `load_init_program()` 完成 Data 挂载校验后、
PID 1 exec 前调用 `enuma_persist_count()`；关闭版不暂存或重编 `kern_exec`，也没有 `PC` 行。
VFS 操作沿用本仓 `package/EnumaDataArk.c` 的 vnode / rename 用法
（`UniXNU-enuma@8aa3ad8f8e461782458db808a345d098a617125a`，BSD-2-Clause-Patent），不启用 DataArk。

探针校验挂载设备、APFS、可写性与 `db` 目录的同卷归属。不创建目录；只读目标文件，只写该文件
在同一目录下的独占临时文件并 rename 替换。已有目标须为同卷普通文件且属性正确，持有原 vnode
到 rename 查名阶段并再次核对身份；新文件为 `501:501/0644`。计数以十进制和换行存储，
先同步临时文件、原子 rename，再同步目录。失败只记录；写入中断可能留下本次的临时文件，
下次不读取或清理它。未改 store 门禁、锁修复或默认配方。

面板始终与 DS 相邻：初始面板零基 `[44]`，live 固定栏 `[11]`，等待链从 `[12]` 开始；
结果发布前显示 `PC pending`，之后显示本次读到的旧值和本次写入结果。

1. 使用已初始化且不含计数文件的同一 Data 窗口，启动不带 reset 的开启版，预期
   `PC n=0 rd=missing wr=ok`。这表示缺项后已成功走完写回，不单凭它判定断电持久。
2. 不 reset、不换 seed 或窗口，真断电后再启动同一镜像，预期 `PC n=1 rd=ok wr=ok`，
   并同帧确认 `DS mode=2 bound=1 ovl=resumed`。该判据验证这个 APFS 文件的内容跨断电保留，
   不是整卷内容或交互通过。
3. 两次均为 `n=0 rd=missing wr=ok` 则计数内容没有在冷启的 UFS 窗口中恢复；
   不能凭这一行区分写入没落盘、挂载回退或读回不可见。若首轮 `wr=fail`，先处理写入失败，
   不能据此判断跨断电。

主机 `self-checked`：五项测试通过；关闭版与 DS-only 关闭版 `cmp` 相同且无 `PC` 符号。
开启无 reset 的两轮 `boot.img` 与 `result.json` 分别 `cmp` 相同，ShengUfs、RamBlock 对象与
DS-only 开启版逐字节相同。两种 `boot.img` 均为 169,951,232 B：

| 构建目录（`out/`） | SHA-256 |
| --- | --- |
| `enuma-pc-20261201-off` | `de489be86efa6e8e385a07d33c1ea8198efd6e40f492651058fba0051d69936e` |
| `enuma-pc-20261201-r3-on1` / `-r3-on2` | `a3594990f4ab077737b56d5cadbb5b7b30d1e6ba012ecfad76a16cad7ef3020a` |

未接设备、未刷写；实际 VFS 行为、面板可见性及断电持久性待实机；交付前待 deep review
与独立 verifier 复跑，阶段不提升。

复跑（WSL root，三个全新 `out/` 子目录，随后在 UniXNU 仓运行记录检查）：
需要同时启用 ARKV 时使用 `--enable --arkv`；关闭版一次及开启版两次的完整命令、
新入口构建结果和三份哈希见 `docs/data-arkv-20261201.md`。下列命令不启用 ARKV。

```sh
set -e
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/enuma-data-store-20261201/build.py
o=out/verify-enuma-pc
"$p" -B scripts/tests/test_enuma_data_store.py -v
"$p" -B "$b" "$o-off"
"$p" -B "$b" "$o-on1" --enable
"$p" -B "$b" "$o-on2" --enable --pass2 "$o-on1"
cmp "$o-off/boot.img" out/enuma-data-store-first-install-20261201-off/boot.img
cmp "$o-on1/boot.img" "$o-on2/boot.img"
cmp "$o-on1/result.json" "$o-on2/result.json"
sha256sum "$o"-{off,on1,on2}/boot.img
cd ../../UniXNU
"$p" -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

## ARKV 两轮跨断电（2026-12-01）

`self-checked`：两轮各一帧用户提供的照片，以下由主控转录，未独立核读；无录像。
两轮使用同一开启镜像 SHA-256
`1d804bd9100b07ba69908e46615ec2f8758109479b871a7ae5e6d7f1bf718194`，
含 `sheng-data-persist=2`、ARKV 和 PC；两轮之间真断电由用户确认。

第一轮：

```text
DS   mode=2 bound=1 ovl=resumed wr=ok rsn=NONE gen=1 pg=41336/41426 rd=ok
PC   n=0 rd=missing wr=ok
ARKV uuid=7F4E5680-F9D4-40DF-AA10-101E9E417C9C md=12084c302ecde74d vol=ok
```

第二轮：

```text
DS   mode=2 bound=1 ovl=resumed wr=ok rsn=NONE gen=1 pg=41494/41494 rd=ok
PC   n=1 rd=ok wr=ok
ARKV uuid=7F4E5680-F9D4-40DF-AA10-101E9E417C9C md=12084c302ecde74d vol=ok
```

| 对照项 | 第一轮 | 第二轮 | 结果 |
| --- | --- | --- | --- |
| MCM 容器 UUID | `7F4E5680-F9D4-40DF-AA10-101E9E417C9C` | `7F4E5680-F9D4-40DF-AA10-101E9E417C9C` | 相同 |
| 元数据摘要 `md` | `12084c302ecde74d` | `12084c302ecde74d` | 相同 |
| Data 卷检查 `vol` | `ok` | `ok` | 两轮均为 `ok` |
| 持久计数 `PC n` | `0` | `1` | 递增 |

按探针定义和上述转录，这次观察证明内核经 VFS 写入 Data 的计数文件跨断电可读回且递增，
以及 MCM 容器 UUID 与元数据摘要跨断电一致。未取得完整 SHA-256 日志，摘要比较仅限面板
64 位前缀。不证明用户态进程读回、全卷正确、APFS 挂载无其他缺陷或界面可交互；阶段不提升。

## 历史基线：r64（已替代）

状态：`self-checked`，仅主机；主控报告生产改动深度复审 PASS WITH CONDITIONS。
本轮仅补超时隔离 fixture，待独立 verifier 复跑；上机仍 NO-GO，未接设备、未部署。
候选派生自冻结的 `candidates/shengufs-r64-source-20261129`，不改冻结源或默认 recipe。
构建脚本在 `out/` 的源副本上派生 `NativeUfs.cpp`、`RootCommands.h`，并输出两份源码 diff。
所有行为改动仅在 `XNU_ENUMA_DATA_STORE=1` 时编译；`storeBound` 启用时为 true，关闭时为 false。
该初始化之前仍须 `findRootLayout`、有效 root manifest 和已签名 root window 验证成功。
没有新增 seed 哈希、门禁、硬编码窗口或 overlay 改动；这个布尔值不表示 owner placement 已认证。

`RootLayout.h:59-143` 检查主 GPT header/entries CRC、几何、分区范围和重叠、
唯一 `userdata`；不检查所有分区 GUID 唯一性，不读取备表，也不独立测量 LU 容量。
`NativeUfs.cpp:1762-1773` 沿用 `last + 1 - reserve - blocks` 和已有 root guard。
历史 `userdata=[2686976,61880315)`、默认 reserve=262144、窗口=524186 块时，
窗口是 `[61093985,61618171)`；这是计算示例，不是新常量或运行时设备证据。
`PersistOverlay.h:82-106` 不变：不匹配且没有 reset 为 `Kept`，不重建、不写介质；
`sheng-data-reset=1/2` 才请求重建，且可在挂载前写 bitmap/header。
mode 2 的 `Kept` 拒绝使用旧 overlay、不会挂入旧内容；要求持久 Data 的验收中
`Kept` 判失败，不自动 reset。它仍可从 seed 单独运行，不能据此声称 Data 持久。
reset 非原子：首次安装只针对明确可丢弃的窗口；若需保留旧 Data 或保证中断后拒挂，
须另行实现失效标记或事务协议。

## 已实现：锁覆盖与请求语义

- 首次 `startRoot` 依赖静态未发布状态，不取尚未分配的锁。发布、撤销和 store/log 开窗均用已有传输锁；发布函数先解锁，才调用 `device->start`。撤销递增 epoch，清除已发布 geometry 和两类窗口；重复撤销不重复递增。
- 读写每个 chunk 在同一把锁内检查 epoch、geometry、ready/poison 和相对范围，计算绝对 LBA，再进入 `…Locked` 传输方法；在进入下一 chunk 前解锁。普通根卷读取使用取锁包装，GPT 复核、同步和 log/export 使用同一把锁，不递归取锁。
- WRITE 数据拷贝在 `hostClearUcd()` 通过之后。软件拒绝或首道控制器 busy/fatal 拒绝时不改 DMA backing、不做 cache 操作、不写 doorbell。原有提交前第二道寄存器检查保留：首次预检通过后、提交前才出现的控制器异常仍可能留下已填充的 CPU backing，但不会由该分支敲 doorbell。
- 获准并可信完成只表示该 chunk 完成。已提交却无可信完成时，介质结果未知；在解锁前置 poison、清 ready、保留 backing，不取消、不重试。撤销返回不证明 DMA 已停止。

多 chunk 请求可以只有前缀完成，其余 chunk 被撤销拒绝；整体失败不代表介质未被修改。
当前 store 入口不接收调用者会话或 epoch；单次请求中的 epoch 快照可以阻止撤销后继续处理后续 chunk，但不能识别撤销后重新发起请求的旧调用者。

## 其他写入口

- r64 的 log/export 直接调用 `hostWrite4k`；开启候选改走同一锁内的 transport 方法。
  `Sm8250Warm` 仍固定返回 log mode 0；其他平台/构建不能据此认定关闭。
- overlay reset 写入发生在挂载之前，但通过 `StoreOps`、`native_ufs_store_write`
  和现有 store 窗口，不绕过该窗口；它可以绕过“先匹配旧 overlay seed 才写”的假设。
- probe：本冻结源码的只读 probe/host 读取路径不写存储；未证明所有条件编译变体
  和其他候选没有写路径。
- `package/EnumaRamBlockStore.cpp:5-13` 是可替代 provider，当前实现拒绝持久 store
  和所有写入；外部 provider 的其他实现不受本候选入口约束。

现有 `native_ufs_store_write` 调 `hostWrite4k(..., true)` 使用 FUA，
`RootCommands.h:316-320` 存在 `SYNCHRONIZE CACHE(10)` `0x35`；
设备是否正确执行 FUA/flush 和断电持久性未验证。新构建开启开关时在 r64
boot-args 追加 `sheng-data-persist=2`，关闭时不追加；`storeMode` 解析该值，
`native_ufs_store_open` 在 mode 2 的条件满足后调用 `hostStoreOpen`
（冻结基线 `NativeUfs.cpp:1727-1735,1746-1773`）。本轮未部署。

## 已实现验证（主机 `self-checked`）

关闭版一次、开启版 pass1/pass2 各一次；三份 `boot.img` 均为 169951232 B。
开启两轮的 `result.json` 内容比对一致，`cmp` 两份 `boot.img` exit 0。
关闭版 `NativeUfs.o` 和 `libShengUfs.a` 对 r64 分别 `cmp` exit 0；整包不声称与 r64 一致。

此处是已替代的 r64 历史验证，不是当前产物。当前哈希只见「主机构建」。

`scripts/tests/test_enuma_data_store.py -v` 4 项通过：参数接线、两档 GPT/layout
合成测试、窗口公式，以及在 ASan/UBSan 下编译运行派生源码的 transport fixture。
fixture 替换 MMIO、时钟、锁调度、DMA backing 和 IOKit 发布对象，覆盖：
初始撤销不取锁、最终窗口 `start` 不持锁且失败后撤销、相对越界拒绝、
65 块三 chunk 的绝对 LBA/FUA/数据与同步/读取、首块后撤销时 epoch 阻断下块
（合成重开隔离 epoch 判据）及预检 busy/fatal 早于 backing 修改。替身骨架复用本仓 r64 media fixture
`scripts/tests/enuma_ufs_media_identity_host.cpp`（BSD-2-Clause-Patent）。

超时隔离 fixture 用实际 `UfsWarmTarget::allocate()` 将堆分配的 descriptor 替身交给 `gHost.dma`。
A 敲一次 doorbell 后超时（OCS 保持 15，介质结果未知），在解锁前已 `poisoned=true`、`ready=false`。
在仍合法的同一 Data 块以不同数据发起 B 写入，另发起 sync 和普通根卷读（`ufsReadWindow` → `hostRead4k`）。
三者分别被拒绝；每次都检查整个 arena 字节、descriptor/VA/PA 身份不变，cache clean/invalidate、
MMIO 读写、doorbell 写和提交计数零增量。分配/释放计数从 A 提交前至各项断言均不变；
只有测试清理会调用释放替身，并断言计数实际增加。覆盖 DB 持续为 1、轮询期间归零但无可信完成、
以及 A 超时返回后才归零三种情况；DB=0 均不解除隔离。ASan/UBSan 复跑 4 项通过，退出 0。

本轮在 `out/enuma-data-quarantine-fixture-20261201-{off,on1,on2}` 重建关闭版一次、开启版两次；
两次开启版 `boot.img` `cmp` 退出 0，关闭版对象/归档仍与冻结 r64 相同。
三个结果各自与 `out/enuma-data-lock-20261201-{off,on1,on2}` 的派生源、`result.json` 和 `boot.img`
逐字节相同。两份派生源的 SHA-256 在三个历史构建中都相同：

- `Source/native/NativeUfs.cpp`：`23a054bc366cd3a1825d003983a3fc5ebe22292fe9b58ed9f584fb1d3cf5f36e`
- `Source/headers/RootCommands.h`：`c9a5ffb38802679db0184bc8211ccad6b16e5fce97b705cb4de3897df74f0b8a`

## 未实现验证

- fixture 不运行完整 XNU `startRoot`、GPT 复核数据路径、IOKit 服务调度或真实多 CPU 锁；
  上述锁调度是单进程替身插入点，不是内核抢占/调度测量。enuma 禁用的 log/export 未执行正向 I/O。
- 无真实控制器提交测试，未验证内核实际 descriptor 生命周期、DMA 所有权、时序、cache、
  控制器完成、FUA/flush、断电持久性或 `SHNGDATA` 挂载结果。替身未释放且 CPU 未重用 backing，
  不证明设备已停止访问，也不表明超时写入未改变介质。
- 最终构建与新增 fixture 待独立 `verifier` 复跑。未接设备，阶段不提升。

## 历史主机结果（参数接线前）

| 构建 | boot.img SHA-256 |
| --- | --- |
| 关闭 | `888ca978a4aa7f5a9d8213247b8388d6299c670fcefa585d7a784e10f55f88db` |
| 开启 pass1 / pass2 | `36d41c0f2ccb4a8e793093eb4082ed314a692dcaa2dfa6c3a06cb1b77d609017` |

两者均为 169951232 B；开启版两份 `cmp` exit 0。关闭版 `NativeUfs.o`
`c7acc3659d54138c6eb2a2fec3f421b165fc2909a612ade0bbebee4ae7f4ee32` 和
`libShengUfs.a` `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`
与冻结 r64 完全相同；重链接的整包与原 r64 不同，不能称整包逐字节一致。

`scripts/tests/test_enuma_data_store.py -v`：两项测试通过。第 1 项把候选实际
initializer 嵌入现有 `RootLayout.cpp` 合成 fixture，开关分别编译运行 ASan/UBSan：
包括 header/entries CRC、范围、重叠、重复 userdata 拒绝及成功样本；这不是完整
`startRoot`、发布线程或设备测试。第 2 项检查源码公式并以历史输入计算窗口、
root guard 与 GPT 自报尾部范围；不是对当前设备几何的证明。

## 历史 r64 独立复跑

以下命令只对应 `981045b` 的旧 r64 构建脚本。在已准备的 WSL 主机，
设备仓目录下使用三个全新的 `out/` 子目录：

```sh
set -e
py=/home/wh1stl3/.local/bin/python3.11
prefix=out/verify-data-quarantine
"$py" -B scripts/tests/test_enuma_data_store.py -v
"$py" -B candidates/enuma-data-store-20261201/build.py "$prefix-off"
"$py" -B candidates/enuma-data-store-20261201/build.py "$prefix-on1" --enable
"$py" -B candidates/enuma-data-store-20261201/build.py "$prefix-on2" --enable --pass2 "$prefix-on1"
cmp "$prefix-off/NativeUfs.o" out/ufs-sm8250-ustack-20261124-r64/objects/NativeUfs.o
cmp "$prefix-off/libShengUfs.a" out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a
cmp "$prefix-on1/boot.img" "$prefix-on2/boot.img"
for mode in off on1 on2; do
  for name in Source/native/NativeUfs.cpp Source/headers/RootCommands.h boot.img result.json; do
    cmp "$prefix-$mode/$name" "out/enuma-data-lock-20261201-$mode/$name"
  done
done
"$py" -B /mnt/d/Code/PortingiOS/UniXNU/scripts/porting-record.py check --device . --base origin/feat/step10-ramblock-probe
```
