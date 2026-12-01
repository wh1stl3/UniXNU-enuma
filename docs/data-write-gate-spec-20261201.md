# enuma Data 写入门禁规格草案（2026-12-01）

状态：`self-checked` 的主机规格和合成模型；没有内核实现、构建、设备访问或写入授权。主控转述用户接受 analyzer 的 PARTIAL ROUTE SWITCH：Data 写门槛不再要求 ENUSTOR1 owner placement 签名或运行时全程排他；外部写者未证排除是用户接受的残余风险，类比 2026-11-14 warm UFS 决策。此决定不取消 root 镜像现有签名验证、DMA/host 安全约束、红线分区限制、逐次设备写授权或 deep 审查。

**2026-12-01 裁定：**运行时只读主 GPT，不读取备份头、不校验备表互指；11-30 的备表一致性仅为离线结果，不参与运行时门禁。主头自报的容量字段不是独立测量；该裁定不放行写入。

实现候选要求编译开关 `XNU_ENUMA_DATA_GATE=1`，默认关闭；沿用 sheng 方案，运行时不校验 NXSB 或 Data 卷 UUID，裸 APFS NXSB 不在本设计内。本文件不表示该候选已经实现。

## 身份、布局和拒绝

- 明确 boot-arg `enuma-data-write=1`，默认 0，只有恰为 1 才可进入写门禁；其他值、读取失败或任意检查失败禁止所有 Data 介质写并回退 scratch。若 scratch 不可用则报错停下，不能由此写介质。
- 使用 LU0、4096 B 逻辑块；必须验证主 GPT header 和 entries CRC、结构、位置、分区范围和分区间不重叠，且恰有一个 `userdata`。运行时不与编译期 GPT GUID 比对；克隆相同 GPT 的另一块介质无法由此识别。
- 主 GPT 一次解析结果用于同一次窗口计算与门禁，按溢出安全方式检验窗口完全处于 `userdata` 内，且不与 root、其 guard、其他占用区间及 GPT 自报尾部相交；GPT 自报尾部不是独立物理测量，实际 LU 容量未独立测量。红线分区永不写入。
- 为保护 root，保留 root manifest 已验证的完整镜像范围 `[userdataFirst, userdataFirst + imageBytes/4096)`，末尾再留至少 1024 块（4 MiB）；manifest 不可信、长度非 4 KiB 整数或加法溢出均拒绝。窗口也不得与任何另行占用的 userdata 区间相交；日志与 export 在本方案中保持关闭。
- `SHNGDATA` overlay 必须绑定当前 seed 的 SHA-256；header 内 seed 哈希不符时拒绝写入并回退 scratch。

## 窗口计算

逻辑块 4096 B，按 userdata 尾部锚定，不使用 nuwa 板值：

```
userdata.last = 61880314                 # GPT 末块，包含
reserveBlocks = 262144                   # 1 GiB / 4096
pages = 524169                           # seed 2146996224 B / 4096
windowBlocks = 1 + ceil(pages / 32768) + pages = 524186
end = userdata.last + 1 - reserveBlocks = 61618171
start = userdata.last + 1 - reserveBlocks - windowBlocks = 61093985
window = [61093985, 61618171)
```

这是上述 seed 和历史 `userdata` 几何下的示例，不是固定地址；窗口大小按 overlay 的 header、bitmap 和 seed 页数计算，userdata 尾部保留 1 GiB。旧值 `[59782912, 61880315)` 按 8 GiB 目标和 1 MiB 起点对齐、直抵 userdata 尾部，因此不同。GPT 自报尾部五块 `[61880315,61880320)` 在 userdata 和窗口之外，绝不可写；该范围不是独立物理末尾测量。对于历史 9,382,658,048 B root 镜像，末端为 4,977,664，guard 末端为 4,978,688，低于窗口起点；每次启动仍需检查实际 manifest，不以历史值代替。

**容量结论：**seed 逻辑大小为 524,169 块（2,146,996,224 B），窗口为 524,186 块（含 header 和 bitmap），二者均约 2 GiB。依据 `UniXNU/drivers/RamBlock/PersistOverlay.h:6-9,41-43,127-132`，每个 seed 页对应一个 overlay 页槽且越界写入被拒绝，因此 overlay 能承载的不同脏页上限约等于 seed 逻辑大小；真实 Data 若显著大于该值，超出 seed 逻辑范围的部分无法写入 overlay。这是当前 seed + overlay 模型的固有容量限制，不是参数没调好。若需要更大 Data，须加大 seed 并同步放大窗口，或改为直接在 UFS 窗口挂裸 APFS；后者需另行验证 NXSB 和卷 UUID，本文件不展开。

## 重定位与介质格式

每次启动重新从主 GPT 推导窗口，不把绝对地址作为持久状态使用。沿用 sheng 方案，运行时不校验 NXSB 或 Data 卷 UUID：窗口承载 overlay，裸 APFS NXSB 不在本设计内。已有 overlay 的 `SHNGDATA` header 必须通过格式和 CRC 检查，且其 seed SHA-256 与当前 seed 一致；不符时拒绝写入并回退 scratch，不能静默重建。新建或重建需另设默认关闭的独立 create 开关及当轮设备写授权；创建流程、空介质判断、种子布局和掉电恢复均须另行规格化和 deep 审查，不能将 create 用作正常挂载的兜底。

现有 `UniXNU/drivers/RamBlock/PersistOverlay.h:6-16,41-64` 的窗口 block 0 是 `SHNGDATA`，header 已含 seed SHA-256，后跟 bitmap 与稀疏页面；该字段提供 overlay 与 seed 的绑定，不证明设备持久性。

## 唯一写入口与静态绕行检查

将来所有用于本 Data 的介质写都必须经过同一入口；在提交每个 WRITE(10) chunk 前强制所选 LU=0、`start <= lba < end`、`0 < count <= end-lba`，同时检查命令编码上限与授权仍有效；关闭/撤销后不再签发新命令，失败不能报告成功。禁止绕过入口直接发 Data 写，sync 必须受同一会话约束。锁、并发、TOCTOU、在途命令与故障时序必须 deep 审查，不能由本主机模型证明。

检查对象为 `candidates/shengufs-r64-source-20261129/Source/native/NativeUfs.cpp` 和固定基座 `UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241`：

| 路径 | 静态检查结论 |
| --- | --- |
| `startRoot` | `NativeUfs.cpp:2867-2907,2958-2977` 撤销后采集布局；`storeBound=false`，本候选不能打开 mode 2。root block `:1989,2218` 写保护。尚未接入新门禁。 |
| probe | `:2584-2600,2824-2850` 分支含只读探针及调用 `startRoot` 的模式；`:1317` 写明该 host 命令路径不写存储。寄存器写不等于介质写；未对所有条件编译变体证明无绕行。 |
| log/export/维护 | `:1848-1857` 在 Sm8250Warm 禁用 log；`:1895-1921` 仍存在直接调用 `hostWrite4k` 的 log/export 代码，不能声称单一全局写入口。其他维护候选及外部 store provider 需逐个复核、禁用或纳入入口，当前未完成。 |
| overlay reset 初始化 | `NativeRamBlock.cpp:82-105` reset 在 mount 前触发 `overlay.open`；`PersistOverlay.h:98-106` 会先写 bitmap，再写 header。此路径必须先完成完整准入，且不得绕过单一入口；新建或重建须独立授权。 |
| 普通 Data store | `NativeUfs.cpp:1809-1826` 经 `native_ufs_store_write` 调用 `hostWrite4k`，mode 2、owner 标志、相对区间及 epoch 检查现存；不是新方案的完整实现。 |

## 写入及持久性语义

每个 Data `WRITE(10)` 使用 FUA=1；APFS 提交点之后发 `SYNCHRONIZE CACHE(10)` opcode `0x35` 并等待成功后才上报对应持久化完成；命令错误、超时、设备不支持或语义无法证明均停止写并返回失败。该命令作用于 LU，不能当成窗口范围命令；外部写者残余风险仍在。APFS 提交点如何接到 block flush、UFS FUA/flush 是否受设备正确实现、以及掉电后持久性均未验证。题述 nuwa NODUR 不置 FUA、不发 0x35 的做法不得照抄，也不能据此证明 enuma 可持久化。

## 决策依据

共享 `docs/decisions.md` D9 撤出 ENUSTOR1 owner placement 签名和运行时全程排他作为 Data 写门槛，接受外部写者未证排除的残余风险；保留主 GPT CRC、范围与重叠检查、唯一 `userdata`、窗口边界和 overlay seed SHA-256 绑定，以及红线和写入口约束。运行时不读取备份头、不校验备表互指；GPT 自报尾部不是独立物理测量。失败拒绝并回退 scratch，创建需独立授权；deep 审查前不放行。此条不是设备操作授权，不改变 root 签名和其他安全门禁。

## 主机测试边界

`python3 -B scripts/tests/test_enuma_data_write_gate_spec.py -v` 运行合成主 GPT、窗口和已解析 UUID 的旧规格模型，复用项目 `store_placement_v1.gpt.header` 的 GPT 主头及 CRC 验证；该模型使用旧窗口、注入独立容量参数并假设 UUID 已解析，与 D9 的要求不等价，也不验证 overlay seed SHA-256 绑定。测试不接设备、不读取真实 GUID，也不运行内核、APFS 解析或模拟并发；不能证明这些路径已实现或设备持久性。
