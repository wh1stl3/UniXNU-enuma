# ENUSTOR1 V1 第一阶段：只读主机实现

按主控转述的 deep PASS WITH CONDITIONS 做第一阶段。只验证合成 LU 的 placement，不发行运行时 capability，不接收实物设备、不改 provider/`storeBound`/mode/启动配置；生产 key、init/reset、APFS/UFS 实际取证、最终链接与上机均不在本次范围。

## 固定编码与摘要

`scripts/store_placement_v1/placement.py:LAYOUT` 定义 456 B 正文 + 384 B RSA-3072 PKCS#1 v1.5 / SHA-256 签名，合计 840 B。正文必须完整签署，整数小端且不做隐式截断，UUID 使用 canonical 字节，不以 Python/C 的内存对象布局编码。偏移（十进制）：

```text
  0 magic                  8 version                12 bodyBytes
 16 anchorSHA256           48 installUUID            64 policyEpoch
 72 overlayUUID            88 mediaIDHash           120 lun
124 logicalBlockBytes     128 lunBlockCount         136 diskGUID
152 partitionTypeGUID     168 partitionGUID         184 partFirst
192 partEnd               200 gptSnapshotSHA256     232 rootManifestSHA256
264 imageBytes            272 osPolicySHA384        320 systemOsPolicySHA384
368 overlayFormat         372 storeFirst            380 storeEnd
388 reserveBlocks         396 seedHashKind           400 seedSHA256
432 seedLogicalBytes      440 dataVolumeUUID         456 signature
```

- Anchor SHA-256 覆盖 395 B `VROOTKEY` 公钥编码；镜像 pin 用完整 840 B 的 SHA-256、精确 epoch 和独立 installUUID。`mediaIDHash = SHA256("ENUUFS01" || u32le(n) || identity[n])`；`1 ≤ n ≤ 255` 是此主机证据接口限制，不声称真实 UFS 描述符已取证。Seed hash/卷 UUID 来自 fixture 传入的已测量值；本阶段不解析 DBR/APFS，也不从声明反推这些事实。
- 后续独立描述符候选改用 `SHA256("ENUUFS01" || manufacturerID[2] || serialDescriptor[0:bLength])`，与本 fixture 的 `u32le(n)` 编码**不兼容**；本文件的黄金数据、编码和 verifier 不变，未接入该候选，不能相互替换。见 `docs/ufs-media-identity-host-20261129.md`。
- GPT 摘要输入为主 header、主 entry array、备 header、备 entry array，各段前加自身的 `u32le` 有效字节长度。包括 header CRC 原值，不包括填充。按实际 LU 检查 header 互指、独立 table 位置及至少 16 KiB 保留区，确保元数据在 usable 之外，核对两个表及 CRC、分区 GUID、type GUID 与半开区间。拒绝 READ CAPACITY(10) 饱和值；LBA、计数、上限和区间先核对再换算，不把整 store 当成一条 16 位计数 CDB。
- 根摘要覆盖完整 4096 B SHNGROOT（含自检摘要）；OS/SystemOS 各用完整、经 `vr_open` 接受的 envelope 做 SHA-384，并核对根窗口角色、大小和签署的镜像身份。不读取根镜像文件系统块，也不替代 VerifiedRoot 运行时逐块校验。overlay identity 为 `SHA256("ENUOVLY1" || body[48:64] || body[72:200] || body[368:456])`；不读取或写入 overlay 头。
- 先验签与 pin，后读两张 GPT 及 SHNGROOT；所有读取位置来自受检容量/GPT，不来自签名声明。以独立观察重编码并逐字节核对。`sign_checked` 先做同一只读检查，再用临时文件签名和复核；失败不返回 envelope、不改变 LU，没有修复入口。旧镜像若同时恢复旧 pin，仍可通过旧声明；不声称跨镜像反回滚。

## 复制、适配与复用来源

| 本地文件 | 来源与变更 |
| --- | --- |
| `scripts/store_placement_v1/gpt.py`、`UPSTREAM-LICENSE` | 复制并适配 `UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241` `scripts/dual_sys/gpt.py:11–13,26–42,57–83` 的 header/CRC/分区循环；保留同仓 BSD-2-Clause-Patent 许可和通知。去掉 PMBR/分区重写与 ADB，适配 4 KiB LU 只读 callback、分离主备边界校验、类型/唯一 GUID、canonical 摘要和半开区间。 |
| `scripts/tests/test_enuma_store_v1.py` | GPT 生成片段从同 revision `scripts/dual_sys/test_dual_sys.py:26–46` 复制（同许可），适配固定 GUID/sparse LU/故障注入；直接调用本仓 `f50391d:scripts/prepare_enuma_root_image.py:19–23` 的 fixture writer。临时 owner 策略直接用钉定 VerifiedRoot 的 `tools/manifest.py:make` 生成。 |
| `scripts/store_placement_v1/placement.py` | `RootView` 结构复制自本仓 `f50391d:scripts/verify-enuma-owner-policy.py:15–18`（原文件无 SPDX）；使用同一 C consumer 构建方式。SHNGROOT 的格式/边界取自 `UniXNU/ShengUfs@99d8bcd3e43dd24fc3c8437c67b5d4cc71ab94d0:RootLayout.h`（原头 SPDX BSD-2-Clause-Patent，仓 LICENSE BSD-2-Clause）；原解析器把主 GPT 与 kernel host 读取耦合，本阶段仅适配 SHNGROOT 字段与范围检查，不复制 host I/O。 |
| `scripts/store_placement_v1/vr_host.c` | 直接包含不改动的 `VerifiedRoot@974f043d0c71ba2e60331483a41c6c6d35274ee3:tests/openssl_provider.c`，并链接同版本 `src/verified_root.c`（BSD-2-Clause-Patent）；只加调用既有 `struct vr_crypto` 的签名桥。XNU 侧对应 `adapters/xnu_crypto.c` 的同一接口，本阶段没有执行 XNU/corecrypto，也不另写一套 RSA。 |
| `scripts/enuma-owner-policy.py` | 从本文件原 `:100–104` 原样抽出 OpenSSL 签名、复核与尺寸检查，root policy 生成仍走同一流程。主机回归用同一临时 key 核对其输出与上游工具字节一致。 |

没有为复制而引入 donor 的写槽或几何代码。先前调查未找到 nabu/pipa/sheng 通用的 owner placement 格式；本阶段能共用的 GPT、SHNGROOT、签名和测试原语采用上述固定上游及本仓来源。

## 黄金向量、复跑及审查

`scripts/tests/enuma_store_v1_golden.json` 固定正文、公开 anchor、签名及各摘要；没有私钥。正文 SHA-256 `0c2c0c5c6d8e10e9d420ed0f0b5c524ea3f6af3ee37a54a3db90289ce6070f88`；完整 envelope SHA-256 `af5f017c83163992632aec207a284c3699e1730dfa17f4a0431074631c0837bb`；双 GPT SHA-256 `2be649e77768e40c6bd329266b594dfb2c4d3b46748e06535527895dfbdc00d1`。黄金向量另独立记录 OS 与 SystemOS 的预期 SHA-384，分别对照正文固定切片 `[272:320]`、`[320:368]` 和对应解码字段；期望值取自原黄金正文及上述格式定义，不代表对真实设备政策的取证。测试另用每次生成的临时密钥贯通签名与实际政策验证。

`self-checked`：在设备仓，`python3 -B scripts/tests/test_enuma_store_v1.py -v` 编译主机 adapter（`-Wall -Wextra -Werror`）并通过 17 项测试，涵盖正确签名但字段/独立观察不匹配、精确同代 pin、旧镜像模拟重放、主备 GPT 与 LBA/计数/乘加边界、每次 LU 读异常与短读、根策略字节兼容。故障测试断言停止读、不签名、不写、不更改 LU。反例测试仅在内存中临时交换编解码的两个政策偏移：原正文仍可往返且 overlay 摘要不变，但黄金向量测试在 `osPolicySHA384 decoded` 断言失败；生产文件不变。

`self-checked`：从 `UniXNU` 运行 `python3 -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe`，输出 `enuma: 48 structured areas checked`。该检查比较 base 与已提交 HEAD，最终提交上须重跑。

普通 reviewer 复核固定偏移、摘要语义、所有读取范围、信任来源和拒绝顺序；verifier 重跑上述测试及 `UniXNU` 内的 `python3 scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe`。后续仍须审查真实介质/seed 取证、实际 XNU adapter 接线、单一 host 快照与写入所有权、撤销/掉电；本轮无 kernel build/link、无设备操作。
