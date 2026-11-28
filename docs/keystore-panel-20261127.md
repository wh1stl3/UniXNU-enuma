# AKS 一次性输出改为诊断页固定行、停三组周期打印（2026-11-27）

> 下方「仅主机」是构建当时的范围；后续实机观察和审查见
> [崩溃与 AppleKeyStore 观察](crash-keystore-observation-20261128.md)。
> 本地 `candidates/keystore-panel-20261127/sample.inc` 含与冻结的 sheng
> 派生采样文件相同的上游页面文本；依据
> [来源记录](bootprogress-source-provenance-20261126.md) 的版权通知边界，
> 该文件未纳入本次提交。仓内候选源码因此不完整。

`self-checked`，仅主机侧。未接设备、未建 claim、未刷写、未 push。没有启动、
屏上像素、`AKS` 行动作或 AppleKeyStore 运行期证据。本文件只记录候选构建、
提取内核的字符串/引用/调用核对与同路径二次构建一致性，不提升阶段。

## 基线

- `out/keystore-restore-20261127-r1/boot.img`，169,951,232 B
  `1390197051b08b42473d8751cbb9ae245e448323aa1ff311faa43a987a4dd97c`；
  内核成员 `Payloads/kernel.macho` 124,796,928 B
  `648227f98f336f4dca73526ea47c94ad7e27c0a72d05071e07ea06ba428d771f`；
  `native.macho` `e0199331…72e8`；`payload.img` `eaf8095e…fc1d`；
  seed r3 `2cf7601d…35e2`。见 `docs/keystore-restore-20261127.md`。
- 该内核的 `libAppleKeyStoreState.a` 由 r64 的
  `EnumaKeyStoreProbe.o` `0536cd23…8390` 与
  `NativeKeyStoreEvents.late.o` `5959cb2f…ed4e` 组成（档案 `dfb7eacc…4149`）。
  改动前用 r64 记录的 `compile-EnumaUfsOwnerQuery.o` 命令重编
  `package/EnumaKeyStoreProbe.cpp`，得到 145,680 B `0536cd23…8390`，与档案
  成员逐字节一致，确认本轮源码改动是唯一变量。

## 变更（只动观测）

| 文件 | 改动 |
| --- | --- |
| `package/EnumaAksReport.h`（新） | `struct enuma_aks_report`：`observed`、`reg`、`published`、`matched`、`klass[32]`、`id[17]`，C/C++ 共用声明 |
| `package/EnumaKeyStoreProbe.cpp` | 删除四条一次性 `printf("enuma-aks: …")`，在一个结构里填完所有字段后以 release 存 `observed=1` |
| `candidates/keystore-panel-20261127/sample.inc` | `panel_aks_report()` 只读渲染 `main[21]`；`panel_sample()` 在 crash 面板后调用一次 |
| `candidates/keystore-panel-20261127/EnumaBbScan.inc` | 采用已审查的 probe4 文本：`enuma_fb_dump()` 周期分支不再调用 `enuma_ctl_dump()`/`enuma_att_dump()`/`enuma_ipc_dump()` |

- 写入侧只有 `enuma_keystore_probe()` 一处：注册/启动/匹配/身份读取的顺序与
  条件逐条保持原样，`reg` 是 `OSKextRegisterBoardClasses` 的返回值，
  `published` 是 `start()` 结果，`matched` 仍要求 `matched == service`，
  `klass` 是该匹配对象的 meta class 名，`id` 仍是 `native_aks_device_id`
  读到的前 8 字节十六进制（无字节时为 `0`）。结构在 `__DATA,__common`，
  启动时为零，`observed==0` 表示探针没跑。
- 渲染侧只有 `panel_aks_report()` 一处，`__atomic_load_n(observed, acquire)`
  为 0 时显示 `AKS: not observed`，否则显示
  `AKS reg=%d pub=%d match=%d %s aksid=%s`。
- 行位置 `main[21]`：`proc-page.inc` 只写 22–29，`page.inc` /
  `run-state-page.inc` / `display-page.inc` 不写 21 或 30；`PANEL_ROWS`、
  `DISPLAY_ROWS`、`panel_logs` 与 `page.h`/`refresh.inc`/`renderer.inc`/
  `display-page.inc`/`proc-page.inc` 均与基线逐字节相同，没有页几何改动。

候选文件 SHA-256：`sample.inc` `9ed0ddeb…eebe`、
`EnumaBbScan.inc` `d28bc637…0273`、`EnumaKeyStoreProbe.cpp` `fe5381ec…e859`、
`EnumaAksReport.h` `ebee20a5…414c`。配方用锚点从基线文本推导并断言候选
文件逐字符相同（`sample.inc` 相对 crash-observe r1 仅新增 include、函数和
一行调用；`EnumaBbScan.inc` 与 probe4 逐字节相同）。

## 构建

只重编三个对象，其余复用基线：

- `kern_exec.o`（新 `EnumaBbScan.inc`）、`video_console.o`（新 `sample.inc`）
  使用 crash-observe r1 记录的同一编译命令，只替换输出目录。
- `EnumaKeyStoreProbe.o` 使用 r64 记录的 `compile-EnumaUfsOwnerQuery.o` 命令，
  只替换源/输出路径；`llvm-ar rcsD` 与 r64 的 late 对象重建
  `libAppleKeyStoreState.a`。
- 链接用 `out/keystore-restore-20261127-r1/link.filelist` 与链接/预链接参数，
  仅替换 `bsd_init.o`（复制基线对象）、`kern_exec.o`、`video_console.o`
  与 `-force_load` 的 keystore 档案；`kern_exit.o` 仍用 crash-observe r1
  的既有对象。三个重编对象 mtime 固定为 `315532800`。
- 以基线 `boot.img` 的 ramdisk 为底，仅 `mcopy` 替换
  `Payloads/kernel.macho`，再用同一条官方 `unixnu bootimg` 链（同一 board
  目录、local build config、`soc:sm8250` module、同一 FD/DTB）重打包。

配方：`candidates/keystore-panel-20261127/build.py`。

```sh
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/keystore-panel-20261127/build.py out/keystore-panel-20261127-r1'
# 同路径二次构建：
... candidates/keystore-panel-20261127/build.py out/keystore-panel-20261127-r1 --pass2
```

`commands.json` / `commands-pass2.json`、逐项 log、`kernel-check.json`、
`keystore-panel-manifest.json`、`pass1.json`、`reproduce.json` 留在该忽略目录。
二次构建时配方会先删掉自建的档案与 `native.macho`/`prelink.macho`（两者都
拒绝覆盖），因此同路径可重复；本轮记录的失败尝试没有产出 `boot.img`。

## 产物

`out/keystore-panel-20261127-r1/`（忽略目录）：

| 产物 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `0925a3249304b5f99fcb7ea21ffa471608e05f946629085ed9647bb56f8d2a7c` |
| `Payloads/kernel.macho` / `prelink.macho` | 124,796,928 | `b532b430a002c3b58b4344ad60c1175d995bc9a8676e3fe726b1587e578e45a8` |
| `native.macho` | — | `d91306b23648fdf11645381537a05c4e7614bb3df68855e77553914c36768afd` |
| `payload.img` | 167,772,160 | `399f5a40f96b96f65c5b7f24b46365bc5454dad43a10b29adff2d4f803e3ff24` |
| `kern_exec.o` | — | `f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de` |
| `video_console.o` | — | `89b5592cb2a19901e2f6eaf10c26d2bb1fd2451374c57669fb970bdb229125eb` |
| `EnumaKeyStoreProbe.o` | 145,912 | `0a97ae81d71c18b520d5c0fcfecc6f8cb7582747ef05858ce71ca35dcd2108b2` |
| `libAppleKeyStoreState.a` | — | `a7fa01136b803512f1c4d46f175cfe2a9cb7205b8db651d909180134c39e21e2` |
| `bsd_init.o`（复制基线） | 177,856 | `510a83801821da31b6684465ae44bc301820b574cc075345646351728b67efc4` |

`boot.json` 的 `kernel_sha256`（boot header shim）`4c7586e0…0d31`、`fd_sha256`
`e524988b…bf1e`、`dtb_sha256` `42d36a00…8698`、`shim_bytes` 192、header v1、
kernel address `0x8000`、tags address `0x1e00000`、ramdisk 167,772,160 B
与基线相同。槽位余量 = 201,326,592 - 169,951,232 = **31,375,360 B**。

### 成员对照

| 成员 | 基线 keystore-restore r1 | 本候选 |
| --- | --- | --- |
| `unixnu.toml` | `f02c3300…9578` | `f02c3300…9578` |
| `Payloads/kernel.macho` | `648227f9…771f` | `b532b430…45a8` |
| `Payloads/kernel.macho.adt` | `1fb896cf…7457` | `1fb896cf…7457` |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…23a7` | `7416ca4f…23a7` |
| `Payloads/scratch-data.img` | `2cf7601d…35e2` | `2cf7601d…35e2` |

配方对替换前后五个成员逐一重新提取取哈希，断言变化集合恰为
`["Payloads/kernel.macho"]`；从 `boot.img` 读回的内核等于 `b532b430…45a8`，
seed 等于 `2cf7601d…35e2`。boot header 的 kernel/ramdisk/FD/DTB 字段与基线
逐项相同；除去 ramdisk 整段后两个 `boot.img` 只有 header `id` 的 20 字节不同。

## 核对

均以最终 `boot.img` 的 ramdisk 取出的内核成员为对象（`prelink.macho`）。

- **三组周期前缀 0 次**：`__TEXT,__cstring` 中 `enuma-ctl:`/`enuma-att:`/
  `enuma-ipc:` 各 0 行（基线 3/3/4）；对整个内核 `strings -a` 复核同样 0 次。
  `_enuma_fb_dump` 对 `_enuma_ctl_dump`/`_enuma_att_dump`/`_enuma_ipc_dump`
  的调用各 0 次；`_enuma_matchcnt_dump`、`_enuma_fixup_report`、
  `_enuma_ps_dump`、`_enuma_ex_dump`、`_enuma_bp_run_once` 各仍 1 次。
- **AKS 固定行格式串只被 panel 引用**：`AKS reg=%d pub=%d match=%d %s aksid=%s`
  在 `__TEXT,__cstring` 恰 1 次；把其区间地址与 `adrp`+`add` 对解析比对，
  全内核只有 `_enuma_bp_refresh` 中 1 处引用。`AKS: not observed` 同样 1 次、
  1 处引用、在 `_enuma_bp_refresh`。`EnumaKeyStoreProbe.o` 的 `__cstring`
  不含这两个串；该对象原有四条 `enuma-aks:` 格式串已全部消失（对象内 0 条）。
- **一次性 AKS 输出**：最终内核 `__TEXT,__cstring` 中 `enuma-aks:` 条目 0 条
  （基线 4 条）；整个内核的 `enuma-` 串集合相对基线恰少 14 行（4 条 AKS +
  10 条 ctl/att/ipc），没有新增 `enuma-` 行。
- **接线**：`_bsd_init` 对 `_enuma_keystore_probe` 的 branch 计数 = **1**，
  对 `_native_legacy_display_late_probe` 仍为 1；`_bsd_autoconf` 对探针 1。
- **符号**：`llvm-nm -u` 对 `native.macho` 与 `prelink.macho` 均为空（零
  undefined）。外部符号集合相对基线只多 `_enuma_aks_report`，无删除。该结构
  位于 `__DATA,__common`，启动时为零。
- **对象级**：`EnumaKeyStoreProbe.o` 的函数集合与基线相同，归一化指令只有
  `_enuma_keystore_probe` 变化（248 → 243 条）；`_native_aks_device_id`、
  `_native_aks_call`、`_native_aks_lock_state` 等逐条相同。r64 基线对象
  用同一命令一字不差地复现（见「基线」）。
- **面板预算**：`_enuma_bp_refresh` 仍有 7 处 `_enuma_bp_entry_line`，前四个
  row-name 解析为 `mobileactivationd`、`launchd`、`backboardd`、`SpringBoard`
  （与基线相同）；崩溃采集边 `proc_prepareexit→capture_exit/record_exit`、
  `capture_exit→current_proc/current_thread/find_user_regs`、
  `record_exit→lck_spin_lock/unlock`、`proc_snapshot→lck_spin_try_lock` 各 1，
  与基线一致。行几何源文件（`page.h`、`refresh.inc`、`renderer.inc`、
  `display-page.inc`、`proc-page.inc`）逐字节未变。

## 可复现性

同一输出路径用 `--pass2` 再完整构建一次：`boot.img`、`prelink.macho`、
`payload.img` 与五个重编/复制对象的哈希全部相同（`reproduce.json`）。
三个重编对象的 mtime 固定为 `315532800`，避免 `N_OSO` 时间戳改变内核。

## 未验证

- 无设备启动、刷写或 claim：`main[21]` 是否显示、`AKS: not observed` 与
  `AKS reg=…` 的实际取值、探针是否真正注册/发布 AppleKeyStore、
  `sheng-aks=1` 的端到端效果均未观察。
- 三组周期打印在真机 console 上“不再出现”只有静态证据；其它输出的实际
  次序、时序副作用、面板像素与 GUI 接管未验证。
- 本候选与最终 diff 未经独立 `reviewer`/`verifier` 复跑；同路径可复现性只是
  本机第二次构建的结果。没有 claim、刷写、push、阶段提升。

## 复跑命令

```
# 完整构建（WSL root）
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/keystore-panel-20261127/build.py out/keystore-panel-20261127-r1'

# 同路径二次构建
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/keystore-panel-20261127/build.py out/keystore-panel-20261127-r1 --pass2'

# 设备记录门禁
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/UniXNU && \
  /home/wh1stl3/.local/bin/python3.11 scripts/porting-record.py check \
  --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe'
```
