# enuma Data 写入门禁规格草案（2026-12-01）

状态：`self-checked` 的主机规格和合成模型；没有内核实现、构建、设备访问或写入授权。主控转述用户接受 analyzer 的 PARTIAL ROUTE SWITCH：Data 写门槛不再要求 ENUSTOR1 owner placement 签名或运行时全程排他；外部写者未证排除是用户接受的残余风险，类比 2026-11-14 warm UFS 决策。此决定不取消 root 镜像现有签名验证、DMA/host 安全约束、红线分区限制、逐次设备写授权或 deep 审查。

**待裁定冲突：**背景要求保留主备 GPT CRC，但本次详细要求明确只读主 GPT。以下草案按详细要求定义主 GPT 运行时门禁；11-30 的历史主备 CRC 通过不代表当前运行时备份 GPT 通过。主控须明确决定是否放弃运行时备份 CRC；在裁定和审查前本草案不放行写入。

## 身份、布局和拒绝

- 明确 boot-arg `enuma-data-write=1`，默认 0，只有恰为 1 才可进入写门禁；其他值、读取失败或任意检查失败禁止所有 Data 介质写并回退 scratch。若 scratch 不可用则报错停下，不能由此写介质。
- LU0 必须报告 4096 B 逻辑块和 61,880,320 块；主 GPT header 和 entry array 各自 CRC、结构、位置、可用范围、所有分区不相交与 unique GUID 唯一必须有效，恰有一个 `userdata`。主 header disk GUID 及该条 type/unique GUID 必须与编译期绑定值逐字节匹配；参见受限来源与已有值的 `docs/store-primary-gpt-binding-20261130.md`。构建时固定可信值，不能用当次读取值自认证；不增加设备标识到新提交。
- `userdata` 必须恰为半开 `[2686976, 61880315)`；任何容量、GUID、分区范围变化包括缩放均拒绝。主 GPT 一次解析结果用于同一次窗口计算与门禁，按溢出安全方式检验窗口完全处于 userdata/LU、与其他分区及 root 和其 guard 均不相交。红线分区永不写入。
- 为保护 root，保留 root manifest 已验证的完整镜像范围 `[userdataFirst, userdataFirst + imageBytes/4096)`，末尾再留至少 1024 块（4 MiB）；manifest 不可信、长度非 4 KiB 整数或加法溢出均拒绝。窗口也不得与任何另行占用的 userdata 区间相交；日志与 export 在本方案中保持关闭。

## 固定窗口

逻辑块 4096 B，按 userdata 尾部锚定，不使用 nuwa 板值：

```
end = 61880315
target = 2097152                         # 8 GiB / 4096
start = floor((end - target) / 256) * 256 = 59782912
blocks = end - start = 2097403
bytes = blocks * 4096 = 8590962688
window = [59782912, 61880315)
```

起点按 1 MiB（256 块）对齐，固定窗口多于 8 GiB 251 块；可容纳 2,146,996,224 B seed，但实际布局和元数据空间仍须单独证明。尾部五块 `[61880315,61880320)` 在 userdata 和窗口之外，不是从 userdata 内再减五块；其中有备份 GPT 结构，绝不可写。对于历史 9,382,658,048 B root 镜像，末端为 4,977,664，guard 末端为 4,978,688，低于窗口起点；每次启动仍需检查实际 manifest，不以历史值代替。

对照仅为容量比例：题述 nuwa `[59491258,61588475)` 长 2,097,217 块，本窗口长 2,097,403 块，约 1.00008869 倍；不是复制 nuwa 地址、身份或硬件配置。

## 重定位与介质格式

每次启动重新从主 GPT 推导窗口，不把绝对地址作为持久状态使用。首次写之前，仅读窗口首 MiB 并核验可解析的 APFS NXSB；随后通过可靠的 APFS 元数据路径解析 **Data 卷 UUID**，与绑定的 seed Data 卷 UUID 精确相等（不是 NX 容器 UUID）。NXSB 缺失、损坏、UUID 无法解析或不符都只拒绝并回退 scratch，不能静默重建。新建或重建需另设默认关闭的独立 create 开关及当轮设备写授权；创建流程、空介质判断、种子布局、掉电恢复、创建后的 UUID 再核验均须另行规格化和 deep 审查，不能将 create 用作正常挂载的兜底。

现有 `UniXNU/drivers/RamBlock/PersistOverlay.h:6-16,45-64` 的窗口 block 0 是 `SHNGDATA`，后跟 bitmap 与稀疏页面，并非裸 APFS NXSB；其现有接口不能直接满足本节。窗口首 MiB 搜索 NXSB 也不能单凭魔数证明数据完整或卷 UUID。这里的 UUID 解析是必需能力、非已实现 API；主机模型只注入已解析的合成 UUID，不测试真正 APFS 解析。

## 唯一写入口与静态绕行检查

将来所有用于本 Data 的介质写都必须经过同一入口；在提交每个 WRITE(10) chunk 前强制所选 LU=0、`start <= lba < end`、`0 < count <= end-lba`，同时检查命令编码上限与授权仍有效；关闭/撤销后不再签发新命令，失败不能报告成功。禁止绕过入口直接发 Data 写，sync 必须受同一会话约束。锁、并发、TOCTOU、在途命令与故障时序必须 deep 审查，不能由本主机模型证明。

检查对象为 `candidates/shengufs-r64-source-20261129/Source/native/NativeUfs.cpp` 和固定基座 `UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241`：

| 路径 | 静态检查结论 |
| --- | --- |
| `startRoot` | `NativeUfs.cpp:2867-2907,2958-2977` 撤销后采集布局；`storeBound=false`，本候选不能打开 mode 2。root block `:1989,2218` 写保护。尚未接入新门禁。 |
| probe | `:2584-2600,2824-2850` 分支含只读探针及调用 `startRoot` 的模式；`:1317` 写明该 host 命令路径不写存储。寄存器写不等于介质写；未对所有条件编译变体证明无绕行。 |
| log/export/维护 | `:1848-1857` 在 Sm8250Warm 禁用 log；`:1895-1921` 仍存在直接调用 `hostWrite4k` 的 log/export 代码，不能声称单一全局写入口。其他维护候选及外部 store provider 需逐个复核、禁用或纳入入口，当前未完成。 |
| overlay reset 初始化 | `NativeRamBlock.cpp:82-105` reset 在 mount 前触发 `overlay.open`；`PersistOverlay.h:98-106` 会先写 bitmap，再写 header。此路径必须先完成完整准入，且不得绕过单一入口；现有 overlay 格式与 NXSB 方案不兼容。 |
| 普通 Data store | `NativeUfs.cpp:1809-1826` 经 `native_ufs_store_write` 调用 `hostWrite4k`，mode 2、owner 标志、相对区间及 epoch 检查现存；不是新方案的完整实现。 |

## 写入及持久性语义

每个 Data `WRITE(10)` 使用 FUA=1；APFS 提交点之后发 `SYNCHRONIZE CACHE(10)` opcode `0x35` 并等待成功后才上报对应持久化完成；命令错误、超时、设备不支持或语义无法证明均停止写并返回失败。该命令作用于 LU，不能当成窗口范围命令；外部写者残余风险仍在。APFS 提交点如何接到 block flush、UFS FUA/flush 是否受设备正确实现、以及掉电后持久性均未验证。题述 nuwa NODUR 不置 FUA、不发 0x35 的做法不得照抄，也不能据此证明 enuma 可持久化。

## 决策条目建议（供主控写入共享 `docs/decisions.md`）

2026-12-01：用户接受 analyzer PARTIAL ROUTE SWITCH，撤出 ENUSTOR1 owner placement 签名和运行时全程排他作为 Data 写门槛，接受外部写者未证排除的残余风险；保留明确开关、主 GPT 身份/CRC/几何、窗口与 root 间隔、NXSB/卷 UUID、红线和逐次授权；失败拒绝并回退 scratch，创建需独立授权；主备 CRC 冲突须另行裁定，deep 审查前不放行。此条不是设备操作授权，不改变 root 签名和其他安全门禁。

## 主机测试边界

`python3 -B scripts/tests/test_enuma_data_write_gate_spec.py -v` 运行合成主 GPT、窗口和已解析 UUID 的规格模型，复用项目 `store_placement_v1.gpt.header` 的 GPT 主头及 CRC 验证。测试不接设备、不读取真实 GUID，也不运行内核、APFS 解析或模拟并发；不能证明这些路径已实现或设备持久性。
