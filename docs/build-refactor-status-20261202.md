# 构建重构状态（2026-12-02）

本记录汇总主控提供的独立验证结果与现有历史记录；原整理未构建、未接设备。旧版 core profile 的独立 verifier PASS 为**已验证**，范围仅限当时的下列主机侧产物，不自动适用于当前 buildkit pin；本文自身的记录核对为 `self-checked`。完整候选和设备运行仍未验证，bring-up 阶段不提升。

## 要求与实现

四条要求以 [build-system-requirements-20261202.md](build-system-requirements-20261202.md) 为准，与独立 buildkit 的 `docs/requirements.md` 一致：R1 输入独立、R2 唯一当前交付、R3 机制复用、R4 增量整编与缓存复用。这些是目标与验收规格，不代表完整候选已满足。

buildkit 是独立本地仓 `D:/Code/PortingiOS/buildkit`，设备记录 `porting.toml` 现固定 `1df977b297a368251b31d46f60a1b60fcf67faa0`（MIT，尚未发布）。该版本支持 profile 定义节点、缓存、原子交付，以及 inputs、delivery、reuse、cache 四类检查；fixture 检查或局部节点成功不等于真实完整候选通过四项验收。

2026-12-08 本地提交链为 `86e4c556f74648a5b6f9a63ea8d2a95db6834950` → `fa5e64039be7a55c7e9a5a5762c7030bc67da5a8` → `5b74f100ffde5a274515b5b9f06c586b6a9b9212` → `df4682173d687f517e044175ec01008fb12c7408` → `91b906ec6d45742f7ade7777e012697db68b4a2f`。截至 `df468217`，新增内容寻址输入、板级复用与 `bk check reuse`；`source`/`patched-source` 可不预填 SHA-256，实际内容摘要仍进入 action key。`df468217` 到 `91b906e` 增加具名源码树、受控环境和逻辑路径 key，以及单写者增量工作区。

`91b906e` 的三轮 core 构建和输入检查见 [core 记录](enuma-core-profile-20261202.md#buildkit-91b906e-三轮-core-重建2026-12-08)，均为 `self-checked`，不自动适用于现固定的 `1df977b`。旧版 core 的独立三次验证也不能继承至新的 pin。

## 输入债务

完整候选 `profiles/enuma/profile.json` 的历史基线有 433 条按声明路径去重的历史依赖，分诊见 [build-inputs-triage-20261202.md](build-inputs-triage-20261202.md)。较小的 `profiles/enuma-core/profile.json` 旧版最终声明检查为 126 个唯一输入、0 条内容错误、0 条按声明路径识别的历史依赖；当前检查见上文。两者是不同范围，不能将 core 的 0 条表述成完整候选的 433 条已清零。

core 的外部输入实体位于 `D:/Code/PortingiOS/enuma/external/enuma-core-ext/`，不在 `out/` 下，设备仓通过本地链接访问。声明检查不追踪全部间接读取，也不证明首次准备已脱离旧缓存；完整输入闭包和无污染隔离验收仍未证明。迁移过程、链接与检查口径见 [enuma-core-profile-20261202.md](enuma-core-profile-20261202.md)。

## core 产物（已验证）

主控提供：独立 verifier 对旧版 core profile 的三次构建结果为 PASS。下表为当时对应产物 SHA-256；该结果不自动适用于当前 `1df977b`，也未外推为完整内核或镜像可复现。

| 产物 | SHA-256 |
|---|---|
| `headers.tar` | `7b2201d7577aa638aa94c7ad35b81d5fea2e501f5f863e6592dbc3c2d1a231ed` |
| `kern_exec.o` | `f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de` |
| `video_console.o` | `9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a` |
| `libShengUfs.a` | `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89` |
| `libRamBlock.a` | `6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395` |

`headers.tar` 有 3,723 个成员，其中 3,142 个头；构成、345 个原有 pin 的对照和过滤方式见 [core 记录](enuma-core-profile-20261202.md#头归档过滤与独立生成2026-12-02)。该文此前“独立 verifier 尚未复跑”的表述是当时快照；本节仅更新上述 core 产物的独立验证状态，不追认其他历史实验。

## 补丁格式（`self-checked`）

`patches/xnu/enuma-data-ark.patch` 已改为带上下文的补丁，SHA-256 为 `6782c8cb46e47fc1d42de2764b27410c829d25574c5b892ceefff9a3a181f2ab`。在记录的相同 series 前态，应用新旧补丁后的 `bsd/kern/kern_exec.c` 逐字节相同，SHA-256 为 `fc8f44b55f5c1d886458e64f14df37cb9f9a26acbaee7343bc477284710e50c3`。命令、另一历史前态及 UFS guard 的审查边界见 [patch-format-audit-20261202.md](patch-format-audit-20261202.md)。

## 未完成与验证边界

- **未验证**：完整候选已新增两遍链接、绑定、ABI 审核和打包节点，但最终声明下的完整图尚未成功构建；历史输入和实际间接读取闭包尚未证明。core profile 不是完整候选或默认生产 recipe。
- **未完成**：空间回收。先按要求做只读预览，排除证据、唯一输入和已消耗 claim；本次未删除任何产物。
- **未验证**：当前 enuma profile 和工作流依赖本机 `/root/enuma-step10/offline-sources`、`/opt/unixnu-linux` 及其他固定本地路径，跨机准备和可移植构建尚未证明。
- **未验证**：完整候选的 R1–R4 验收、与既有已实机镜像的端到端对照、运行时行为及硬件验证；既有启动链和并发补丁的 deep review 不因 core 产物复现而完成。

后续顺序及当前 pin 索引见 [SESSION-HANDOFF-20261202.md](SESSION-HANDOFF-20261202.md)。
