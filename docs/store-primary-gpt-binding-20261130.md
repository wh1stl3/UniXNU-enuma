# 主 GPT store 绑定规格草案（2026-11-30）

`self-checked`：仅设计，未实现、未接设备、未改变准入；提交 deep 审查前，`storeBound=false` 和 mode 2 的拒绝保持不变。11-30 数值由受限 TWRP 四段 raw 经 `scripts/store_placement_v1/gpt.py:66-96` 校验后读取；本轮用户允许下列 GUID 入库，raw 不入库。分区末 LBA 为闭区间，块长 4096 B。

| 绑定字段 | 来源 | 11-30 实测值 | 比对 |
| --- | --- | --- | --- |
| disk GUID | 主 header +56 | `377ea5ea-fae7-baa2-7f83-b4f7610cd422` | 规范 GPT GUID 字节序，精确相等 |
| userdata unique GUID | 唯一 userdata entry +16 | `7261f683-f0ac-4be1-2f21-efe5d2d480f1` | 同上 |
| userdata type GUID | 同一 entry +0 | `1b81e7e6-f50d-419b-a739-2aeef8da3335` | 同上 |
| 首 / 末 LBA | 同一 entry +32 / +40 | `2686976` / `61880314` | u64 数值精确相等 |
| 分区长度 | 同一 entry 首末推导 | `59193339` 块，`242455916544` B | 有界计算 `last-first+1`，与签名值相等 |

**既有路径与比对点。** r64 `candidates/shengufs-r64-source-20261129/Source/headers/RootLayout.h:59-143` 正常读取 LUN 0 主 header 和 entries，验证 header/entries CRC、范围、不重叠及唯一 userdata；`RootLayout.h:12-22,78-85,130-137` 只保存首末 LBA、entries 地址/数量/CRC 和 header CRC，三个 GUID 未保存；`gScratch` 在 `:147-148` 随后被 root manifest 覆盖。若将来实现，须在 header 与匹配 entry 各自仍在 scratch 时提取 GUID、与首末一起保存进同一 `RootLayout`；不加备表或身份读取。`NativeUfs.cpp:2898-2917` 的 `findRootLayout` 返回后、任何 root 窗口发布及挂载前可比较；建议在 `:2958-2974` 已验 root owner 后、填入待发布的 `gPendingStoreGeometry` 前，使用**同一份 layout**比较可信 owner 签名预期值，保证存入计算几何的是被比较的首末。这个位置和可信签名载体仅为设计，尚无实现或证明。

**拒绝与范围。** 任一字段缺失、无效、溢出或不符，保持 `storeBound=false`、不开写窗口、不写 store；日志只给字段级不一致，不回显原始 GPT。mode 2 的 `native_ufs_store_open()` 先查绑定，再以同一 `gStoreGeometry` 计算末尾窗口和 root guard（`NativeUfs.cpp:1745-1773`）；`native_ufs_store_write()` 再检查绑定与窗口（`:1809-1826`）。首次写不一定等待 Data 挂载：`UniXNU/drivers/RamBlock/NativeRamBlock.cpp:76-105` 的 `overlay.open()` 在 reset 且可写时可立即写 bitmap（`PersistOverlay.h:82-106`）。绑定必须先于窗口开放和任何 overlay 初始化写；保留现有签名、范围及设备写授权门禁。

**放弃的保证与 TOCTOU。** 克隆了相同绑定字段的另一介质无法识别；仅当目标保持稳定、按本次解析结果计算区间并已证明 root guard、全部其他使用者与残余布局不冲突时，这不改变所选 LBA 区间的算术；不能据此保证克隆盘的既有数据安全。11-14 与 11-30 的 GPT 摘要分别为 `54eeb802…` / `a696d2c2…`，证明表内容可变化；**所列绑定字段一旦变化即拒绝，不静默沿用**。只比较这些字段不能拒绝其他字段变化；未对两次 raw 的绑定字段逐项比较，不能断言上述摘要变化必然触发拒绝。`gStartRootClaim` 只限制一次 root 启动，`gHost.lock` 只串行单次 host 命令，epoch 仅对软件撤销生效；均不证明比较到写入期间其他域不能换目标或改表（`NativeUfs.cpp:1666-1701,2862-2868`，`RootCommands.h:243-259,299-312`）。现有 `native_ufs_store_gpt_check()` 的前后结果在 RamBlock 仅作诊断，不能当写门禁（`NativeUfs.cpp:1930-1945`，`NativeRamBlock.cpp:94-104,151`）。

**交 deep 的开放项。** ① 主 GPT 其他字段变化但绑定字段不变是否安全；若要求拒绝任意表变化须另绑定更宽内容，与本字段规格不是同一保证。② 从采集、比较、发布到每次写入的 TOCTOU、host/外部写者、poison/reset 与失效机制。③ 放弃同一介质后 D2 的用户数据可弃、区间排他及逐次设备写授权是否仍满足。

**停止项。** 不再补 MEDIA descriptor 原文、不再为其运行维护启动；不做运行时备表或介质 ID 读取、不做固件 EFI handle 交接、不做 11 块落盘导出、不做 EGO1。
