# USB0 apps SMMU 与固件交接取证

状态：`self-checked`，仅离线文档；无设备访问、构建、MMIO 或代码修改。历史 FDT 是历史输入，不是当前 UEFI 或 XNU 运行时寄存器快照；不同轮次不能拼成同一次快照。以下相对路径以 `UniXNU-enuma/` 为基准。

## 证据清单

| 来源 | 可用事实及边界 |
| --- | --- |
| `.cache/firmware/fdt-live.dts:5755-5796` | 历史 `ufshc@1d84000` 完整节点没有 `iommus` 属性；不能从该节点提取 UFS SID 或 mask。 |
| `.cache/firmware/fdt-live.dts:11854-11872,18555-18560,18586-18600` | apps SMMU `0x15000000`、phandle `0x47`、两参数；USB0 `<0x47 0 0>`，DWC3 最高 high-speed。specifier 的零 mask 不等同于实际 SMR 的 mask。 |
| `.cache/firmware/fdt-live.dts:18631-18644,18648-18665` | HS PHY 节点存在；SS PHY 状态 disabled。不是 USB 运行时状态证明。 |
| `docs/ufs-resource-evidence.md:16-30` | Linux v6.1 `830b3c68c1fb1e9176028d02ef86f3cf76aa2476` 的 `sm8250.dtsi:2120-2164` 提供 UFS `0xe0/0x4e0` 静态参考；不是本板历史 FDT 的 UFS `iommus`，也不是运行时所有权。 |
| `docs/ufs-resource-evidence.md:493-532,585-614` | enuma 私有 DAL 表的两条原始记录带 `0x4e0/0xe0`，均关联 raw `0x15000000`；静态选择器不是硬件 SID/CB 编号证明，未证明运行时选中此表。 |
| `porting.toml:228` | cp25r 三个 ID 读取的历史转录 `4c017e57/6000004a/00005111`；解码 87 槽、74 bank、15-bit SID、4 KiB 寄存器页；非 USB 路由或长期所有权证明。 |
| `README.md:130` | cp26r 主控转述 95/95、5 个有效槽、候选 `e0/4e0` 各一次；首屏缺失，不能重建未记录 raw 或 USB0 匹配情况。 |
| `out/ufs-controlled-provider-lifecycle-20261113-r1/CHECKPOINT.md:43`，`out/ufs-issuer-lifecycle-20261114-r2/ISSUER-LIFECYCLE.md:93-106` | 主控提供 cp27r vendor 路径转录：`4e0 → TRANS CB2`、`e0 → TRANS CB3`，各 visible ref 1。只计采集视野内引用，不能推定所有域或跨轮持续性。 |
| `docs/SESSION-HANDOFF-20261114.md:9` | 另一次六读 r2 的转述：101/101、context 6/6，`e0 → CB3`、`4e0 → CB2`，CBAR `0x1f000`、CBA2R `1`、SCTLR `0xe0`；以该记录所述为限，不是同一次 cp27r 的补录。 |
| `docs/ufs-reuse-diagnostic-implementation.md:309-322`，`porting.toml:219` | 离线候选支持有界 SMR/S2CR 和匹配 CBAR/CBA2R/SCTLR 读取，拒绝 mask/重复/可见共享等；候选能力和合成结果不是 USB 采样。 |
| `docs/ufs-reserved-memory-audit.md:187,223-235,416` | 历史 DT 窗口 `0x100000`，固件图窗口 `0xd0000`；HALIOMMU 是否为 UFSDxe 实际提供映射未由模块清单证明。 |
| `../uefi-enuma/Platforms/Xiaomi/enumaPkg/enuma.fdf:82-83`，`../uefi-enuma/Platforms/Xiaomi/enumaPkg/Include/DXE.inc:70-80,94-110` | FDF 纳入 DXE 清单，含 HALIOMMU、UFSDxe 和 USB 配置、初始化、USB function 驱动；清单不是 dispatch/初始化成功或交接完成证明。 |
| `../uefi-enuma/Platforms/Xiaomi/enumaPkg/Include/APRIORI.inc:13-16,106-112` | USB function 和配置驱动在 APRIORI；USB Device/Init/MSD 不在 APRIORI。APRIORI 也不证明每次成功执行。 |
| `README.md:228` | 历史 DarwinBoot 到达 ExitBootServices；没有给出 USB 停机或 DMA 排空状态。 |

以上 `out/` 和 `.cache/` 引用为本地 ignored 原始材料；本表已转写关键值，不将其当成 Git 内可复现的唯一结果。

## 对照与证据表

| 对象 | 已知值及证据，或未证 |
| --- | --- |
| USB0 SID | 历史 FDT `0x0`、specifier mask `0x0`，apps SMMU phandle `0x47`（`.cache/firmware/fdt-live.dts:11854-11858,11872,18555-18560`）；实际启动时发出的 SID 未证。 |
| UFS SID | 上游静态参考 `0xe0/0x4e0`（`docs/ufs-resource-evidence.md:26-30`）；cp27r 有这两个候选路由的历史转录（`out/ufs-controlled-provider-lifecycle-20261113-r1/CHECKPOINT.md:43`）；本板历史 FDT 的 UFS 节点无 `iommus`（`.cache/firmware/fdt-live.dts:5755-5796`）。 |
| SMMU 实例 | USB FDT 指向 apps SMMU `0x15000000`；UFS 固件私有静态记录关联 raw `0x15000000`（`docs/ufs-resource-evidence.md:603-614`）；同一实际运行时路径及所有权未证。 |
| USB SMR | 槽号、raw、有效位、实际 mask、是否匹配其他 SID 均未证。 |
| UFS SMR | cp27r 两候选各有匹配路由的转录（`out/ufs-controlled-provider-lifecycle-20261113-r1/CHECKPOINT.md:43`）；具体槽号、raw、mask 未证。 |
| USB S2CR | raw、TYPE、关联 CB 未证。 |
| UFS S2CR | cp27r 两路转录为 TRANS，分别指 CB2、CB3（同上）；raw 未证。 |
| USB CB | CB 编号、与 UFS 是否共享、CBAR/CBA2R/SCTLR 未证。 |
| UFS CB / 开关 | 六读 r2 记 `e0 → CB3`、`4e0 → CB2`，CBAR `0x1f000`、CBA2R `1`、SCTLR `0xe0`（`docs/SESSION-HANDOFF-20261114.md:9`）；按 SCTLR 的 S1 M 为 bit 0 解读，所记值为 M=0；不是当前状态，也不能据此证明地址直通。 |
| USB 页表 | 是否存在、基址、所有者、映射、生命周期均未证；FDT 的 `qcom,use-3-lvl-tables` 仅配置声明（`.cache/firmware/fdt-live.dts:11859-11860`）。 |
| UFS 页表 | 存在性、内容、所有者、有效生命周期均未证；TRANS 和 M=0 不证明页表存在。 |
| 共享引用 | cp27r CB2/CB3 各 visible ref 1（`out/ufs-controlled-provider-lifecycle-20261113-r1/CHECKPOINT.md:43`）；USB 引用、其他安全域/隐藏引用及全局引用数未证。 |
| 固件初始化 | FDF/DXE 声明纳入 `UsbfnDwc3Dxe`、`UsbConfigDxe`、`UsbInitDxe`（`../uefi-enuma/Platforms/Xiaomi/enumaPkg/enuma.fdf:82-83`、`Include/DXE.inc:99,109-110`）；本轮没有 USB 驱动 dispatch、成功初始化或工作状态证据。 |
| EBS 交接 | 曾到 ExitBootServices（`README.md:228`）；USB 控制器停止、producer 排他、在途 DMA/总线排空、旧 buffer 和映射跨 EBS 保留或退役均未证。 |

**冲突判断：**USB 的历史 DT SID `0` 与 UFS 的上游候选 SID `0xe0/0x4e0` 数值不同；这是不同来源的静态数值对照，不能排除实际 SMR mask 导致同槽匹配，也不能确定是否共享 CB。历史材料分别指向同一 apps SMMU 地址，但不能将其提升为“运行时只共用实例、CB 不同”的结论。尤其不能因为 USB 的 DT mask 为零就推断硬件中所有 SMR 的 mask 为零。

## 阻塞与最小下一步

1. 先由 `deep_reviewer` 界定一个目标固件/入口的证据合同：USB0 实际 SID、可访问且完整的有效 SMR/S2CR（含 mask 和对 USB/UFS 的全部匹配）、USB CB 与可见/安全域共享引用、转换状态和实际地址映射。先复核既有采样转录和访问许可；不自动上机、不把历史诊断的只读许可扩展为 USB MMIO 许可。
2. 补证固件 USB 初始化与 EBS 的 producer 停止、DMA/interconnect 排空、旧 buffer/页表保存与转移；确定 USB 与持续运行的 UFS 均不受影响。仅停止控制器或看见 EBS 不证明上述条件。
3. J716F（`Denis0x00/UniXNU-j716f@9b4c57d6…`，用户提供的参考摘要，本轮未核源码与许可）可作为**待核的结构参考**：先检查匹配路由和保护范围，再判定是否需要转换处理；不能直接复用其固定槽 2–4、保护 SID、关 M、bypass 或映射失败仍成功的行为。先核上游官方等价实现、许可证与本板合同；无合同不得写 SMMU。
4. 若需真实 SMMU/DMA/交接改动，须另具明确实现 brief 并经 `deep_reviewer` 审查；本调查不授权构建、设备访问或部署。
