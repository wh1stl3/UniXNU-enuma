# UFS 介质身份：隔离主机候选

## 范围与接口

本次只提供 `candidates/ufs-media-identity-20261129/RootMediaIdentity.h`；默认宏 `NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC=0`，没有生产 include、入口调用或自动触发。启用时它要求位于现有 `RootCommands.h` 之后；由未来调用方提供已就绪且独占的 host 和 SHA-256 callback。本次不实现锁、host 初始化、flush、reset、provider、store、写入、日志或持久输出；没有设备操作或正式阶段提升。未运行 XNU 构建、真实 controller、真实 serial、串号稳定性或唯一性测试，摘要也不是防伪证明。

先以 index 0 查询 Device Descriptor，再以其 `iSerialNumber` 查询 String Descriptor，index 0 也照常发送。两次均以无请求数据段、无 PRDT 的标准 READ DESCRIPTOR 请求 255 B；传输状态和 OCS 成功后校验 response type、tag、LUN、EHS、function、result、opcode/IDN/index/selector 回显，以及响应段、TSF 长度、`bLength` 三者一致且不超过请求、512 B response 槽或目的缓冲。首条不合格不发送第二条；失败不向输出提交身份。

Device 字段取 `wSpecVersion` 大端 `[0x10:0x12]`、serial index `[0x16]`、`wManufacturerID` 大端 `[0x18:0x1a]`。虽然需求写 `bLength ≥ 0x19`，读取下标 `0x19` 实际要求 **至少 `0x1a` 字节**；`0x19` 被拒绝。String 必须是类型 5、总长 4–254 偶数。原 descriptor（含长度、类型、非 ASCII、内嵌零和尾空格）原样保留并按下式计算：

```text
SHA-256("ENUUFS01" || deviceDescriptor[0x18:0x1a] || serialDescriptor[0:bLength])
```

拒绝空描述符、仅 U+0000/空格、仅 U+0000/空格/数字零、全部 U+FFFF，以及忽略首尾 U+0020 后大小写不敏感的 `UNKNOWN`、`NONE`、`NULL`、`N/A`、`NOT SPECIFIED`、`NOT AVAILABLE`、`NOT SET`。这些匹配只用于拒绝，哈希绝不清洗或转码；占位符名单是明确的保守本地规则，并不证明能识别所有厂商占位符。旧 `store_placement_v1` fixture 的 `u32le(n) || identity` 公式不同，**不兼容**；本候选未连接旧 fixture、未替换黄金文件或生成 policy。

## 复用和来源

- 命令执行、OCS、回复基本头、超时 poison 和 PRDT 生成：直接编译 `wh1stl3/UniXNU-enuma@ab82c4386f70442d4504396ff131f08e659dda99:candidates/shengufs-r64-source-20261129/Source/headers/RootCommands.h` 和 `TransferPoll.h`，SPDX BSD-2-Clause-Patent。它是本地修改快照，**不能声称等同特定上游提交**；源 SHA-256 `96fe7124912fa748c8aad410cfb02938b937578b288ebe45026f44a762492cdc`，其他 provenance 见同目录 `input-pins.json`。没有改该快照或 `hostQueryRead`。
- `RootTransportLayout.h` 来自同一冻结快照，pin 记录其与 `UniXNU/ShengUfs@99d8bcd3e43dd24fc3c8437c67b5d4cc71ab94d0:RootTransportLayout.h` 字节相同，SPDX BSD-2-Clause-Patent；配套快照仓 LICENSE 为 BSD-2-Clause。helper 只使用既有 slot 布局，不复制整个生产命令块。
- SHA-256 用一次性 callback，签名与 `UniXNU/VerifiedRoot@974f043d0c71ba2e60331483a41c6c6d35274ee3:include/verified_root.h`（BSD-2-Clause-Patent）一致；合成 fixture 调用本机 OpenSSL 3.5.9 `EVP_Digest`（Apache-2.0），没有另写散列实现。未来 XNU 适配尚未接入或测试。
- 仅作协议字段交叉参考、没有复制代码：[Linux v6.12 `include/ufs/ufs.h`](https://github.com/torvalds/linux/blob/v6.12/include/ufs/ufs.h)（GPL-2.0-or-later，descriptor IDN/字段偏移）和 [QEMU v9.2.0 `hw/ufs/ufs.c`](https://github.com/qemu/qemu/blob/v9.2.0/hw/ufs/ufs.c)（GPL-2.0-or-later，query response 建模）。QEMU 的 function 回显不是本板实测，不能以合成模拟器行为作为硬件验证。

## 本次自检与复跑

`self-checked`：WSL 中在设备仓执行：

```sh
python3 -B scripts/tests/test_enuma_ufs_media_identity.py -v
python3 -B scripts/tests/test_enuma_store_v1.py -v
python3 -B scripts/tests/test_rebuild_sheng_ufs_r64.py -v
```

首条以 clang++、OpenSSL、ASan/UBSan、`-fno-pie -no-pie` 构建默认关闭、常规启用、observation-only 启用三种主机 fixture。最初 PIE 自检间歇性在 ASan 初始化时无报告地 SIGSEGV：同一诊断 binary 的 8 次运行中 3 次失败，ASan verbosity 停在信号 handler 安装；non-PIE 的 8 次均 exit 0，因此固定 non-PIE，不把这归因于设备或隐藏失败。每条真实 `hostSubmit` 的合成 MMIO 提交都断言整个 32 B 请求、UTRD 无数据方向和 PRDT 长度/首项为空；注入短设备描述符、三长度错配、response/type/tag/LUN/EHS/function/result/回显异常、容量边界、两阶段 timeout/OCS，以及空、占位、非 ASCII、内嵌零、尾空格、最小/最大长度和动态 index（含 0）。正常模式还运行原属性/flag 读取并拒绝带段回复；预处理断言 observation-only 不包含 `hostNop`/`hostQueryRead`/`hostRead4k` 生产块。摘要有独立固定向量；不含真实串号。

普通 reviewer 须复核描述符边界、占位值拒绝、function/长度判定、空 PRDT、来源和两种摘要的不兼容；任何实际接入须另审查串行化、生命周期、真实 response 和私密数据处理。请独立 verifier 复跑上述三条及在 `UniXNU` 目录执行：

```sh
python3 -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

本机测试是 `self-checked`，普通 review 和独立 verifier 均待主控安排。
