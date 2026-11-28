# backboardd CoreAccessories 绕过候选 r2（2026-11-28）

> 本文为上机前主机快照；后续单次 boot 与审验状态见
> [设备记录](bb-kdebug-trace-r2-device-20261128.md)。

`self-checked`，仅主机；r2 未上机，最终 diff 待 `reviewer`、最终构建待独立
`verifier`。不提升阶段。r1 设备观察见
[独立记录](bb-kdebug-trace-device-20261128.md)。

## 选择与作用范围

主控转述 `reviewer` 对绕过方案给出 **PASS WITH CONDITIONS**（方案 B 审查，
未经 `deep_reviewer`）。该结论不是对本 r2 最终字节的审查。主控提供 block
invoke 经 `0x100023bcc → 0x100096fd8` 跳到导入的
`_CoreAccessoriesInitForHID`，其内部有 XPC 恢复及触控认证 `dispatch_sync`
等待路径；这些不是对实机等待栈的证明。

优先提议的 `0x100022cac` 实际是对**共用包装器** `0x1000226ac` 的 `bl`，
不是直接调用 CoreAccessories：该包装器在 `0x10002276c` 发进入 trace，
`0x100022778` 间接调用 block，`0x100022790` 发退出 trace；NOP 此 `bl`
会把 D1/D2 一起跳过。采用允许的次选：跳过整个 block 业务体而保留包装器。
在本供体中该业务体只有一条尾跳转：

| donor 地址 | 文件偏移 | 原字节 | 替换字节 | 含义 |
| --- | --- | --- | --- | --- |
| `0x100023bcc` | `0x23bcc` | `03 cd 01 14` | `c0 03 5f d6` | `b 0x100096fd8` → `ret` |

`ret` 回到包装器的 `blr` 后续代码；不重定向共用包装器。`0x100022c84` 的
oscard block 指向 `0x100023bd0`，`0x100022ca0` 的目标 block 指向
`0x100023bcc`；两个 block literal、oscard 代码、D1/D2 和其他 donor 字节在
内存模拟的整文件逐字节比较中均未改。此静态结论不证明运行时进入相同文件、
trace 必然被发出、补丁应用或其他路径的执行情况。

## 现有用户态修补机制

r1 的 boot ramdisk 包含内核、ADT、trustcache、scratch seed 和 `unixnu.toml`；
它不内嵌 `backboardd` 可执行文件。r1 内核已有 UniXNU 固定基座
`693f5d9cae8a408dd18b39f3f9fdc4228c934241` 的
`patches/xnu/native-text-fixup.patch`：内核先读 ADT `/chosen/text-fixups`，
再读 `text-fixup0..7`；按 vnode basename、文件偏移和原字节匹配，在代码签名页
验证成功且未 tainted 后替换映射页并同步指令缓存。r1 提取内核中
`_vm_page_validate_cs_mapped_slow` 确有 `_cs_text_fixup_page` 调用，且含
`text-fixup0` tunable；机制限制详见 [既有调查](text-fixup-20261123.md)。
这不是写磁盘上的 donor 文件，也不证明运行时满足修补前提。

本候选只在 r1 `unixnu.toml` 的 XNU `args` 末尾追加：

```text
text-fixup0=backboardd,23bcc,03cd0114,c0035fd6
```

原 trace 参数、内核、ADT 表、trustcache、seed、shim 均保留。额外配置复用
UniXNU 原实现（同上固定 commit，BSD-2-Clause-Patent；XNU 源码依其 Apple
许可头），构建辅助函数复用 UniXNU-enuma `8f072d8e1a4dd25c861443e9d45a366e862b5dbc`
的 `candidates/keystore-restore-20261127/build.py`（BSD-2-Clause-Patent）；
无第三方新依赖。若设备文件 basename/内容不同，或签名页未走到成功验证的
slow 路径，修补可不生效；命中本身也不证明之后的流程正确。

## 主机产物和差异

| 项 | 字节 | SHA-256 |
| --- | ---: | --- |
| `out/bb-kdebug-trace-20261128-r2/boot.img` | 169,951,232 | `8f1cf5aae9fe4dfffceb02de15d328dd56bfc124c9d80c3f2d4eaa0f83e9b4cc` |
| `payload.img` | 167,772,160 | `d1de1fc21a557ef662c19be8a4aaf30a62aa659c9681738af3a1f1782cde2db5` |
| `unixnu.toml` | 976 | `0ab547ad99bd27c9485518af41b71acdde42682f81f3a082ee1fe064cfe5b7ea` |

对照 r1 boot `62d0aee13ca86815db0123367bf6f8999bc2cceb79860a8e7f78c863bd1cec4e`，
完整五个 FAT 文件中仅 `unixnu.toml` 变化（原 SHA-256
`031bed117b2b879a41c86dca1addf759e98f6d0f4add907896d7310d5ce24d8f`）；
解析比较确认只追加上述一个参数。内核成员仍为
`bb7f0e0fb46440e440690e378ef722084864fc962433fde0d37947667f337e7b`；
ADT、trustcache、seed 与 r1 提取哈希相同。

boot 整体有 1,015 个不同字节，以下为半开文件偏移范围，**不是**用户态指令
在 boot 中的物理偏移：

- `0x240..0x254`：Android header image ID；
- `0x2143ec..0x2143ed`：FAT FSInfo；`0x24a7c8..0x24a7d0`、
  `0x29a3c8..0x29a3d0`：两份 FAT；
- `0x2b88ba..0x2b88bb`、`0x2b88bc..0x2b88bd`：目录项；
- `0x67b0000..0x67b03d0`：新配置文件数据。

ramdisk 从 `0x214000` 开始，其外除 header ID 外逐字节相同；镜像余量
31,375,360 B。候选配方还对供体两个调用点、block literal、包装器 trace
调用、目标分支及导入 stub 做门禁，模拟替换后检查全文件只有上述四个字节变化。

## 判据、代价与复跑

本轮假设是跳过附件初始化后，同一运行中的 block 2 能返回并继续后续路径。
若正向见 D1、D2，支持该 wrapper 曾返回；若再见 DD，仅证明进入第 6 包装，
不证明 WindowServer 启动。D1/D2 缺失无法区分过滤、未抵达、补丁未命中等；
不同实例的累计计数也不能配对。应另取精确 `text-fixup: backboardd+0x23bcc`
应用证据；单有 D2 不证明修补命中。代价是跳过 CoreAccessories HID 认证初始
化，触控与附件能力未证；真实服务、等待及认证路径有运行证据后撤除绕过。
这不是设备操作授权。

主机同路径第二次构建输出 `"identical": true`，boot、payload、成员和差异
manifest 一致；本轮未运行独立 verifier。复跑（WSL root）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bb-kdebug-trace-r2-20261128/build.py out/bb-kdebug-trace-r2-verify
/home/wh1stl3/.local/bin/python3.11 -B \
  candidates/bb-kdebug-trace-r2-20261128/build.py out/bb-kdebug-trace-r2-verify --pass2
cd /mnt/d/Code/PortingiOS/UniXNU
/home/wh1stl3/.local/bin/python3.11 -B scripts/porting-record.py check \
  --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma \
  --base origin/feat/step10-ramblock-probe
```
