# backboardd presenter sync skip r3（2026-11-28）

`self-checked`，仅主机候选；最终候选 diff 待 `deep_reviewer`、最终构建待
独立 `verifier`。未接设备、未刷写、未重启、未访问 claim；不提升阶段。
主控提供单变量方案已获 `reviewer PASS WITH CONDITIONS` 及 deep 方案审查，
但具体条件和会话未提供；这不是最终 r3 字节的审查，也不是设备操作授权。

## 变量与代价

r2 单次抽帧观察的 `BB6: in=1 out=0` 与 `D1 D2 DD` 见
[设备记录](bb-kdebug-trace-r2-device-20261128.md)；计数不绑定实例/线程，
也不单独证明实际等待点。主控给定的候选是在 `BKBootUIPresenter` 冷初始化
中跳过一处同步调用；本记录独立核对了供体字节和导入目标，未证明运行时
到达该调用或加载了该供体文件。

| 项 | 文件偏移 | 供体虚拟地址 | 原字节 | 替换字节 |
| --- | --- | --- | --- | --- |
| r2 保留的 CoreAccessories fixup | `0x23bcc` | `0x100023bcc` | `03 cd 01 14` | `c0 03 5f d6` |
| r3 新增的 presenter fixup | `0x8ba08` | `0x10008ba08` | `45 2f 00 94` | `1f 20 03 d5` |

供体 `backboardd` SHA-256
`6e362a46a2b46eb2741ecc6fcb50ffecb2fbc299641159045475361e62b34634`；
`__TEXT,__text` 的 VA 与文件偏移映射经检查。`0x10008ba08` 为 `bl`，
目标 `0x10009771c` 的间接符号为 `_dispatch_sync`；替换是 AArch64 `nop`。
对供体内存副本先模拟 r2 修补、再模拟 r3，增量恰为 `0x8ba08..0x8ba0c`
四字节；磁盘上的供体文件未修改。**NOP 会跳过该同步提交及其 block 的执行，
不只是跳过等待**；被省略初始化的后果未验证。

从最终 boot 提取的 `unixnu.toml` 中，XNU `args` 严格等于 r2 原参数追加：

```text
text-fixup1=backboardd,8ba08,452f0094,1f2003d5
```

原 `text-fixup0=backboardd,23bcc,03cd0114,c0035fd6` 和三个 trace 参数
均各保留一次，完整参数 595 字节。只追加该项；其他配置、ADT、trustcache、
seed 与内核均保持 r2 字节。实际 fixup 仍受文件名、原始字节和签名页验证
门禁约束；静态配置不证明运行时命中。

## 产物和差异

| 项 | 字节 | SHA-256 |
| --- | ---: | --- |
| `out/bb-kdebug-trace-20261128-r3-presenter-skip/boot.img` | 169,951,232 | `21f272465f646a6df6023cf83df3539394ace63e9a3d7ed9ee6f22957dbfea02` |
| `payload.img` | 167,772,160 | `085ce9c9375d70f8c4bb94abdd67c8eb2a4c44960527811fac2a90a9e5c9dca3` |
| boot 内 `unixnu.toml` | 1,023 | `2b163491cf242cfcffc1428d23d4f15d31bb9f1df11a13485f061e6a48c04b07` |

基线 r2 `boot.img` 为 169,951,232 B、
`8f1cf5aae9fe4dfffceb02de15d328dd56bfc124c9d80c3f2d4eaa0f83e9b4cc`。
从两个 boot 的 FAT 中逐项提取五个文件，仅 `unixnu.toml` 不同；内核、
ADT、trustcache、seed 的哈希均相等。boot 解出 ramdisk 与新 payload
逐字节一致，ramdisk 以外除 Android header image ID 外逐字节相同。
相对 r2 共 1,062 个字节不同，半开 boot 文件偏移范围：

- `0x240..0x254`：header image ID；
- `0x2143ec..0x2143ed`：FAT FSInfo；
- `0x24a7cc..0x24a7d4`、`0x29a3cc..0x29a3d4`：两份 FAT；
- `0x2b88ba..0x2b88bb`、`0x2b88bc..0x2b88bd`：目录项；
- `0x67b0800..0x67b0bff`：配置文件数据。

这些是包内差异，不是供体指令在 boot 中的物理位置。槽容量
201,326,592 B，候选剩余 31,375,360 B。

## 校验、判据和复跑

- 配方复用 `UniXNU-enuma@eaa0e2535d29ec4120c0831d5af5d54be07088ce` 的
  `candidates/bb-kdebug-trace-r2-20261128/build.py`（BSD-2-Clause-Patent，
  SHA-256 `26016f7d4c7196fa0aedf44c748420ffc5d6fec4193b5cb514320d3a37670652`），
  通过该配方复用其已钉哈希的现有打包 helper；无第三方新增依赖。
  UniXNU 固定 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；构建前后
  origin HEAD 均为 `fdf81eaa832ce5c850d3c53c698407aa722a4653`。
- 两条配置均按上述 UniXNU 版本 `scripts/unixnu/payload.py` 中的原语法正则
  校验；从其 `patches/xnu/native-text-fixup.patch` 原样抽出 4K 内核解析器
  编译 ASan/UBSan 主机 fixture，2 条通过、3 条错误配置被拒。该语法检查的
  原用途是 ADT 输入，r3 实际走 boot-args；内核最终镜像同时含
  `text-fixup0`、`text-fixup1` tunable。不是设备端应用证据。
- 同一路径第二次构建输出 `"identical": true`，详见本地
  `reproduce.json`；最终配置从 boot 回读并逐项校验。
- 正判据为同一轮观察见 `DD → DE`；因计数按进程名累计、不绑定实例/线程，
  事件不自动证明 fixup 命中或等待根因。应另记录精确 fixup 应用证据。

独立复跑（WSL root，使用新输出目录）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bb-kdebug-trace-r3-presenter-skip-20261128/build.py out/bb-kdebug-trace-r3-presenter-skip-verify
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bb-kdebug-trace-r3-presenter-skip-20261128/build.py out/bb-kdebug-trace-r3-presenter-skip-verify --pass2
cd /mnt/d/Code/PortingiOS/UniXNU
/home/wh1stl3/.local/bin/python3.11 -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```
