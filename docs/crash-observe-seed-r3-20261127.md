# 崩溃观测探针内核 + seed r3：主机侧候选（2026-11-27）

`self-checked`，仅主机侧。未接设备、未建 claim、未刷写、未 push；
没有设备启动、Data 挂载、`mobileactivationd` 退出原因或持久化证据。
本文件只记录候选构建、成员替换和构建可复现性，不提升阶段。

## 基线与变化

- 基线：`out/crash-observe-20261127-r1/boot.img`，169,951,232 B，
  SHA-256 `5af3a277ebdd60063e230a0f3d9e159996dcbd0b111c433a58b223d7e2a45262`；
  payload `2139d1839202cc3616c68dd987c749e0cef06a81b0e0d70fabab43686f3dc32a`。
  主控本轮给出：设备当前运行的就是这个镜像；本仓没有该次启动的
  observation 文档，故设备侧状态只按主控口述记录。
- 基准内核成员：`Payloads/kernel.macho`，124,796,928 B，
  `672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec`。
- 新 seed 来源：`out/seedfix-systemgroup-20261127-r3/boot.img`
  （`a37ca084bb00647d6fd80f80c168320e59863876868ffe53d6ad7f2e71b3e3a9`）内
  `Payloads/scratch-data.img`，2,211,984 B，
  `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2`。
  seed 内容与生成过程见 `docs/seed-systemgroup-r3-20261127.md`；本轮没有
  重新生成、编辑或 APFS 复核，只从该 boot 镜像的 ramdisk 中取出并核对哈希。
- 唯一替换的成员是 `Payloads/scratch-data.img`。内核、ADT、trustcache、
  `unixnu.toml`（全部 boot arguments）、FD、DTB 逐字节保留；没有内核编译、
  链接、prelink 或固件构建。

## 构建

新配方 `candidates/crash-observe-20261127/build-seed-r3.py`（仅主机）：

```sh
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/crash-observe-20261127/build-seed-r3.py out/crash-observe-20261127-r2'
```

配方先核对 r1 的 boot/payload 哈希与五个成员哈希，从 r3 boot 的 ramdisk
取出 seed 成员，再用 `MTOOLS_SKIP_CHECK=1 TZ=UTC mcopy -o -m` 写回
payload 副本，最后用 r1 同一条官方 `unixnu` `bootimg.build` 链重打包
（同一 board 目录、local build config、`soc:sm8250` module、FD 与 DTB）。
`commands.json`、`seed-swap-manifest.json`、逐成员 before/after 提取和
`boot.json` 留在该忽略目录。

## 成员对照

| 成员 | r1（上次实机镜像） | 本候选 |
| --- | --- | --- |
| `unixnu.toml` | `f02c3300…9578` | `f02c3300…9578` |
| `Payloads/kernel.macho` | `672f5342…9eec` | `672f5342…9eec` |
| `Payloads/kernel.macho.adt` | `1fb896cf…7457` | `1fb896cf…7457` |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…23a7` | `7416ca4f…23a7` |
| `Payloads/scratch-data.img` | `5df2cc5e…756a`（2,080,944 B） | `2cf7601d…35e2`（2,211,984 B） |

`build-seed-r3.py` 对替换前后各五个成员逐一重新提取取哈希，断言变化集合
恰为 `["Payloads/scratch-data.img"]`；`unixnu.toml` 从 payload 和从 boot
ramdisk 读回都与 r1 逐字节相同。内核成员与 r1 逐字节相同，因此其全部函数
指令也与 r1 相同，不需要再做反汇编对照。

## 镜像

| 产物 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `df216ffe2f2d75f744fb366ca0805d2f206a614f7768aaa8551128fc308dabc8` |
| `payload.img` / `embedded-payload.img` | 167,772,160 | `6bf14a5b993c011b7947e444396822a692cc3e84a811565afe9103cf09f1f4b0` |
| `Payloads/scratch-data.img` / `embedded-seed.img` | 2,211,984 | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` |

- 槽位余量 = 201,326,592 - 169,951,232 = **31,375,360 B**（与 r1 相同）。
- `boot.json` 与 r1 只有 `image_sha256` 不同；`kernel_sha256`
  `4c7586e0…`、`fd_sha256` `e524988b…`、`dtb_sha256` `42d36a00…`、
  `shim_bytes` 192 相同。header v1、page 4096、kernel address `0x8000`、
  tags address `0x1e00000`、ramdisk 167,772,160 B 不变。
- boot 的 kernel 字段与 r1 逐字节相同；ramdisk 等于新 `payload.img`。
  除去 ramdisk 整段后，两个 `boot.img` 只有 header `id` 内 20 字节不同
  （576–607 区间，SHA-1 派生字段）。
- 从 `boot.img` 读回的 `Payloads/kernel.macho` 等于 `672f5342…`，
  `Payloads/scratch-data.img` 等于 `2cf7601d…35e2`。

### 可复现性

第二次全新构建到 `out/crash-observe-20261127-r2-verify/` 得到逐字节相同的
`boot.img`（`df216ffe…dabc8`）和 `payload.img`（`6bf14a5b…f4b0`）。
本轮 boot 哈希可复现；成员逐项哈希、内核成员同一性也另有独立断言，
不依赖这一条。

## 归因

相对**上次实机启动镜像**（探针内核 `672f5342…` + seed r2
`5df2cc5e…`）本候选只变了一个成员：`Payloads/scratch-data.img`
`5df2cc5e…756a` → `2cf7601d…35e2`。内核观测代码、诊断页布局、boot
arguments、ADT（因此 store/Data UUID 绑定）和 trustcache 全部不动，
下一次上机若 Data/`mobileactivationd` 表现变化，候选解释只有 seed 内容
这一个自变量。

相对更早的版本，叠加关系是（按 seed 线，均已记录）：

| 版本 | 内核成员 | seed | 相对上一版 |
| --- | --- | --- | --- |
| `out/seedfix-systemgroup-20261127-r1` | `bc6d2d39…`（display-chain r2） | `bba9e4f5…1008` | +34 个 group 容器及 `Library` 子项（104 项目录项） |
| `out/seedfix-systemgroup-20261127-r2` | `bc6d2d39…` | `5df2cc5e…756a` | +37 目录、keybags 0700、SpringBoard plist |
| `out/crash-observe-20261127-r1` | `672f5342…`（探针内核） | `5df2cc5e…756a` | 内核换成崩溃观测探针 |
| 本候选 `out/crash-observe-20261127-r2` | `672f5342…` | `2cf7601d…35e2` | +16 个 `SystemGroup` 目录（8 group + 8 `Library`） |

即：相对 `out/crash-observe-20261127-r1` 只加 seed r3 的 16 个目录；相对
seed 线 r1/r2 则同时叠了探针内核与后续 seed 增量。r3 的 8 个目录名来自
上一轮主控转述的 21H461 引用集合，本仓未复现逐名引用，也没有设备侧
“确需这些目录”的证据。

## 未验证

- 无设备启动、刷写、claim 或回读：Data 挂载、seed 属主/权限、launchd、
  `mobileactivationd` SIGTRAP、SpringBoard 和持久化都未观察。
- seed r3 新增的 16 个目录是否被运行期需要、APFS 挂载副作用（例如 journal
  字节）是否只限于上一轮记录的两条 `.fseventsd`，本轮未重新测量。
- 本候选与最终 diff 未经独立 `reviewer`/`verifier` 复跑；构建可复现性只是
  同一主机第二次全新构建的结果。
- 没有 claim、刷写、push、阶段提升。

## 记录门禁

`WSL Ubuntu-22.04 Python 3.11.18, from UniXNU/`：
`/home/wh1stl3/.local/bin/python3.11 -B scripts/porting-record.py check
--device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe` —
exit 0，"enuma: 31 structured areas checked"（本区域证据已加入后执行）。
