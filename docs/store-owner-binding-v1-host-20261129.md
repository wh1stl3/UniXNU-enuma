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

- Anchor SHA-256 覆盖 395 B `VROOTKEY` 公钥编码；镜像 pin 用完整 840 B 的 SHA-256、精确 epoch 和独立 installUUID。V1 介质摘要使用 `SHA256("ENUUFS01" || deviceDescriptor[0x18:0x1a] || serialDescriptor[0:bLength])`，沿用本仓 `ee3ae53:candidates/ufs-media-identity-20261129/RootMediaIdentity.h:94–121`（BSD-2-Clause-Patent）。VID 是两个原始字节，不转整数/主机字节序；String 包含原始长度和类型，保留 NUL、非 ASCII 与尾空格。主机接口检查长度、类型和字节形状，描述符协议、占位拒绝和同次 host 来源仍由取证端负责。Seed hash/卷 UUID 仍来自 fixture；本阶段不解析 DBR/APFS。
- 原 `u32le(n) || identity` 仅为此前的未部署合成编码，不保留兼容分支。即使旧摘要使用当前 key 正确签名，且设置了匹配的完整 envelope pin，也在 GPT I/O 前拒绝。三次媒体探针样本证明的是独立终止式探针，不能替代正常启动中的同次证据；未把真实串号或摘要加入向量。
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

`scripts/tests/enuma_store_v1_golden.json` 固定正文、公开 anchor、签名及各摘要；没有私钥。正文 SHA-256 `42cdd66dfa548a11ccbfc7f77da85a2c484435a1006651ea43fa3b35cee88332`；完整 envelope SHA-256 `c7ca12e5d708431246ad3ac06b27aca4c982312a8f90042540b990309e6bb6b5`；双 GPT SHA-256 `2be649e77768e40c6bd329266b594dfb2c4d3b46748e06535527895dfbdc00d1`。介质 `[88:120]` 用描述符 fixture 的独立预期摘要；OS 与 SystemOS 的 SHA-384 从各自合成 policy envelope 取得，核对固定切片 `[272:320]`、`[320:368]` 及解码角色。

`self-checked`：`python3 -B scripts/tests/test_enuma_store_v1.py -v` 编译主机 adapter（`-Wall -Wextra -Werror`），19 项通过，含旧编码与坏描述符在零 LU 读取时拒绝、角色偏移交换使黄金向量失败、主备 GPT 与 seed 故障。`python3 -B scripts/tests/test_enuma_ufs_media_identity.py -v` 的 3 种配置通过。均不证明运行时 mode 0/1 的命令轨迹。

第 2 步接线阻塞：冻结 r64 `Source/headers/RootCommands.h:89–94` 的 `hostSubmit()` 对 timeout/fatal 隔离 backing 并将共享 host 置为 `ready=false`。`Source/native/NativeUfs.cpp:2243–2247` 的合法根窗口也通过同一 `hostRead4k()`，后者在 `RootCommands.h:246` 拒绝不可用 host。即使不撤下 IOMedia，正常根读取也会失败。须先由 deep 批准可证的隔离/恢复边界，再接正常启动取证；不得通过清 poison 或假装正常挂载放行。本轮未接 provider、未构建 `boot.img`。

`self-checked`：从 `UniXNU` 运行 `python3 -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe`，输出 `enuma: 48 structured areas checked`。该检查比较 base 与已提交 HEAD，最终提交上须重跑。

普通 reviewer 复核固定偏移、摘要语义、所有读取范围、信任来源和拒绝顺序；verifier 重跑上述测试及 `UniXNU` 内的 `python3 scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe`。后续仍须审查真实介质/seed 取证、实际 XNU adapter 接线、单一 host 快照与写入所有权、撤销/掉电；本轮无 kernel build/link、无设备操作。
