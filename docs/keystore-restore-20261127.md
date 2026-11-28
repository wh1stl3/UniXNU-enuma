# 恢复 `XNU_ENUMA_KEYSTORE=1` 的 bsd_init.o 编译回归（2026-11-27）

> 下方「仅主机」是构建当时的范围；后续实机观察和审查见
> [崩溃与 AppleKeyStore 观察](crash-keystore-observation-20261128.md)。

`self-checked`，仅主机侧。未接设备、未建 claim、未刷写、未 push。没有设备启动、
`enuma-aks` 运行期输出、AppleKeyStore 注册/发布或持久化证据。本文件只记录候选
构建、接线核对和静态差异，不提升阶段。

## 回归

- 设备当前镜像：`out/crash-observe-20261127-r2/boot.img`，169,951,232 B，
  `df216ffe2f2d75f744fb366ca0805d2f206a614f7768aaa8551128fc308dabc8`；内核成员
  `Payloads/kernel.macho` 124,796,928 B `672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec`；
  seed r3 `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2`。
  见 `docs/crash-observe-seed-r3-20261127.md`。
- 该内核的链接列表指向 `out/bootprogress-full-link-20261125-r6/bsd_init.o`
  （`7163cc0e…5eb1f`）。r6 的 `compile-bsd_init.o` 命令**不含**
  `-D XNU_ENUMA_KEYSTORE=1`；同一条命令在 r40（`out/ufs-sm8250-storegeom-20261123-r40`
  的 `compile-bsd`）和 r64（`out/ufs-sm8250-ustack-20261124-r64` 的
  `compile-bsd_init.o`）里都带该宏，写法为独立的 `-D` + `XNU_ENUMA_KEYSTORE=1`。
- `bsd_init.c:1345-1350` 的宏门内只有一处 `enuma_keystore_probe()` 调用：

  ```c
  #if (DEVELOPMENT || DEBUG) && defined(XNU_ENUMA_KEYSTORE) && XNU_ENUMA_KEYSTORE
      if (result == KERN_SUCCESS) {
          extern void enuma_keystore_probe(void);
          enuma_keystore_probe();
      }
  #endif
  ```

  宏未定义时调用被编译掉，而 `libAppleKeyStoreState.a` 仍被 `-force_load`，
  所以 `_enuma_keystore_probe`、`_native_aks_device_id` 只作为死符号存在。
  基线 `_bsd_init` 反汇编对该探针的调用计数为 **0**；boot arguments 里
  `sheng-aks=1` 因此空转。
- 这是**恢复既有功能**（r11 引入、r40/r64 使用），不是新设计：探针源码、
  宏语义、boot argument 和组件选择均未改动。

## 变更

只重编一个编译单元并重链：

1. 取 r6 的 `bsd_init.c`（`652a1121…3efb`）和 r6 `compile-bsd_init.o` 命令，
   只把源/输出路径换到本轮目录，并在末尾追加 `-D` `XNU_ENUMA_KEYSTORE=1`。
   其余宏（`-DXNU_NATIVE_LEGACY_DISPLAY=1`、`XNU_SHENG_PMGR=0`、
   `XNU_OWNER_ROOT_TRUST=1` 等）逐项保持原样。
2. 用 crash-observe r1 的 `link.filelist` 和 `link` 参数重链，仅把
   `bootprogress-full-link-20261125-r6/bsd_init.o` 一行换成本轮对象；prelink
   参数不变。
3. 以 `out/crash-observe-20261127-r2/boot.img` 的 ramdisk 为底，仅用
   `mcopy -o -m` 替换 `Payloads/kernel.macho`，再用同一官方 `unixnu bootimg`
   链（同一 board 目录、local build config、`soc:sm8250` module、FD、DTB）
   重打包。

配方：`candidates/keystore-restore-20261127/build.py`。

```sh
wsl -u root -e bash -lc 'cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && \
  /home/wh1stl3/.local/bin/python3.11 -B \
  candidates/keystore-restore-20261127/build.py out/keystore-restore-20261127-r1'
# 同路径二次构建：
... candidates/keystore-restore-20261127/build.py out/keystore-restore-20261127-r1 --pass2
```

`commands.json` / `commands-pass2.json`、逐项重建 log、`keystore-restore-manifest.json`、
`pass1.json`、`reproduce.json` 留在该忽略目录。

## 产物

| 产物 | 字节 | SHA-256 |
| --- | ---: | --- |
| `boot.img` | 169,951,232 | `1390197051b08b42473d8751cbb9ae245e448323aa1ff311faa43a987a4dd97c` |
| `Payloads/kernel.macho` / `prelink.macho` | 124,796,928 | `648227f98f336f4dca73526ea47c94ad7e27c0a72d05071e07ea06ba428d771f` |
| `native.macho` | — | `e0199331b9d43c33cf357d7ee4c93644a317f748254aa8d656b81c4cf29572e8` |
| `payload.img` | 167,772,160 | `eaf8095e80c8828b46cfd623886c69d29e663b06f688a8c052642bfdb500fc1d` |
| `bsd_init.o` | 177,856 | `510a83801821da31b6684465ae44bc301820b574cc075345646351728b67efc4` |
| 同命令无宏对照对象 | 177,656 | `0adbd30d2661188ac929755690fca227fc69a73f829d15f312759602f234d075` |

`boot.json` 的 `kernel_sha256`（boot header shim）`4c7586e0…`、`fd_sha256`
`e524988b…`、`dtb_sha256` `42d36a00…`、`shim_bytes` 192、header v1、
kernel address `0x8000`、tags address `0x1e00000`、ramdisk 167,772,160 B
与 r2 相同。槽位余量 = 201,326,592 - 169,951,232 = **31,375,360 B**。

### 成员对照

| 成员 | r2（设备基线） | 本候选 |
| --- | --- | --- |
| `unixnu.toml` | `f02c3300…9578` | `f02c3300…9578` |
| `Payloads/kernel.macho` | `672f5342…9eec` | `648227f9…771f` |
| `Payloads/kernel.macho.adt` | `1fb896cf…7457` | `1fb896cf…7457` |
| `Payloads/kernel.macho.trustcache` | `7416ca4f…23a7` | `7416ca4f…23a7` |
| `Payloads/scratch-data.img` | `2cf7601d…35e2` | `2cf7601d…35e2` |

配方对替换前后五个成员逐一重新提取取哈希，断言变化集合恰为
`["Payloads/kernel.macho"]`。从 `boot.img` 的 ramdisk 直接读回的内核成员等于
`648227f9…771f`，seed 读回等于 `2cf7601d…35e2`。boot 的 kernel 字段（shim +
固件卷）与 r2 逐字节相同；除去 ramdisk 整段后两个 `boot.img` 只有 header
`id` 的 20 字节不同。

## 接线核对

均以从最终 `boot.img` 的 ramdisk 取出的内核成员为对象（`verify-readback/`）：

- `_bsd_init` 对 `_enuma_keystore_probe` 的 `bl` 计数 = **1**（基线 0）；
  `_native_legacy_display_late_probe` 仍为 1。
- `_bsd_autoconf` 对同一探针的计数 = **1**（基线 0）。`bsd_autoconf` 在
  `bsd_init.o` 里既被内联进 `_bsd_init`，也单独发出，所以一个源码调用点产生
  两个 `BR26` 重定位（r11 记录同样为 2）；基线 `_bsd_init`/`_bsdinit_task`
  都没有 `bl _bsd_autoconf`，启动路径只执行内联的那一份。
- `_enuma_keystore_probe` 与 `_native_aks_device_id` 均为已定义符号
  （`fffffff00bfee5fc S` / `fffffff00bfee4a4 S`）；`llvm-nm -u` 为空，零
  undefined。基线中两符号即已存在，因此“符号存在”不作为通过依据。
- 内核符号名集合与基线完全相同；无新增/删除符号。
- 对象级：`bsd_init.o` 中变化函数恰为 `_bsd_autoconf` 与 `_bsd_init`，各自
  只插入两条指令 `cbnz w0, …`（`result == KERN_SUCCESS` 守卫）和
  `bl _enuma_keystore_probe`；其余函数归一化指令序列逐条相同。对照对象
  （同命令去掉宏）中探针重定位为 0。
- 内核级：`_bsd_init` 与 `_bsd_autoconf` 的归一化差异同样恰为该守卫加该
  调用，无其它指令变化。

## 内核差异摘要

- 内核成员字节数不变（124,796,928 B）；`__TEXT_EXEC` 只增加两处各 8 字节的
  守卫+调用，页对齐后文件大小未变。
- Mach-O 18 个段中 9 个逐字节相同（`__KLD`、`__KLDDATA`、`__LAST`、
  `__LASTDATA_CONST`、`__LINKINFO`、`__PLK_LINKEDIT`、`__PLK_LLVM_COV`、
  `__PLK_TEXT_EXEC`、`__PRELINK_TEXT`）；9 个不同（`__BOOTDATA`、`__DATA`、
  `__DATA_CONST`、`__LINKEDIT`、`__PLK_DATA_CONST`、`__PRELINK_DATA`、
  `__PRELINK_INFO`、`__TEXT`、`__TEXT_EXEC`）。差异来自新增调用/符号表与
  代码位移后的指针重定位；不据此声称逐字节等价。
- 诊断页、崩溃观测、显示、HID、UFS、boot arguments、ADT、trustcache 的源码
  与成员均未进入本轮变更；`bsd_init.c` 中其它宏区域（`XNU_SHENG_PMGR`、
  `XNU_ENUMA_TIMEBASE_PROBE`、`XNU_OWNER_ROOT_TRUST` 等）的取值与基线相同，
  本轮未改。

## 可复现性

同路径第二次全新构建（`--pass2`）得到逐字节相同的 `boot.img`
（`1390197051…d97c`）、内核成员（`648227f9…771f`）和 `payload.img`
（`eaf8095e…fc1d`），见 `reproduce.json`。重编对象的 mtime 固定为
`315532800`，避免 `N_OSO` 时间戳把二次构建变成不同内核。

## 未验证

- 无设备启动、刷写或 claim：`enuma-aks: reg/pub/match/aksid` 是否出现、
  AppleKeyStore 是否真正注册/发布、`sheng-aks=1` 的端到端效果均未观察。
- `_bsd_autoconf` 单独副本的运行期调用者未逐一反汇编核实；本轮只证明启动
  路径使用的 `_bsd_init` 内联副本恰调用一次。
- 本候选与最终 diff 未经独立 `reviewer`/`verifier` 复跑；同路径可复现性只是
  本机第二次构建的结果。
- 没有 claim、刷写、push、阶段提升。

## 记录门禁

`WSL Ubuntu-22.04 Python 3.11.18, from UniXNU/`：

```sh
/home/wh1stl3/.local/bin/python3.11 -B scripts/porting-record.py check \
  --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

结果：exit 0，`enuma: 32 structured areas checked`（本轮新增 `enuma-keystore-restore`
区域；提交后按同一命令复跑）。
