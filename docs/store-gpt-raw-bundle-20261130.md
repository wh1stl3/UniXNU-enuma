# ENUGPTR1：维护 GPT 原始字节包

主机格式与验证器，`self-checked`。这不是 ENUSTOR1 声明、运行时快照输入或写许可。`gpt_bundle.py` 不读设备，也不产生 `storeBound`。格式不携带原始 serial、私钥或 APFS 内容；原始 GPT 本身含 GUID，仅存受限本地证据，不提交。

## V1 固定布局

所有整数小端，偏移从包开始。长度是**逻辑包长**；介质槽的填充不属于包。

| 偏移 | 长度 | 内容 |
| ---: | ---: | --- |
| 0 | 8 | `ENUGPTR1` |
| 8 / 10 / 12 | 2 / 2 / 4 | 版本 `1`、头长 `512`、总包长 |
| 16 / 20 / 24 / 28 | 4 / 4 / 4 / 8 | 来源 `1` 历史 fixture / `2` 维护报告、LUN `0`、逻辑块 `4096`、RC10 末 LBA（容量为末 LBA + 1；拒绝饱和） |
| 36 / 40 / 44 | 4 / 4 / 4 | `status=1`（complete）、`terminal=1`（acquisition-complete, offline validation required, no grant）、保留 `0` |
| 48 / 56 | 8 / 8 | seed 封装长度（32 B 至 256 MiB）、逻辑长度（4 KiB 对齐且 ≤2 GiB） |
| 64 / 96 | 32 / 16 | 介质 `mediaIDHash`、非零 run tag（关联用，不认证新鲜度） |
| 112 | 64 | 四个目录项，每项 `u64 LBA, u32 包偏移, u32 有效长度`，顺序主 header、主 entries、备 header、备 entries |
| 176 / 208 / 240 | 32 / 32 / 32 | 收据 `media`、`gpt`、`root` SHA-256 |
| 272 / 320 | 48 / 48 | 收据 OS、SystemOS 完整已接受 envelope 的 SHA-384 |
| 368 / 400 | 32 / 32 | 收据 packed、logical seed SHA-256 |
| 432 | 80 | 保留全零 |
| 512 起 | 可变 | 四段原始字节紧密相接，目录互不重叠、无间隙、无尾随字节 |

单头 92–4096 B，单表 128–16384 B，且必须分别等于头声明的 `HeaderSize`、`EntryCount × 128`。上限 **41,472 B**（512 + 2×4096 + 2×16384）。不收 PMBR、头或表的块尾填充、无用保留扇区；不重写 CRC、GUID 或数组。合并摘要为 `SHA256(Σ(u32le(len(segment)) || segment))`。

## 主机验收与样包

`gpt_bundle.verify()` 先验证范围、目录、来源、完成码和几何；检查目录 LBA 与 GPT 自述地址一致，再复用 `gpt.snapshot()` 检查两份 header CRC、互指、备份位置、表 CRC 与字节等同、分区范围、非重叠和唯一 `userdata`，并重新计算合并摘要，与**同包收据**逐字节比对。为了适配现有 GPT reader，只在内存临时补足 `read_exact()` 要求的扇区宽度；不将补零当设备字节。

介质字段须与收据及包外提供的预期 `mediaIDHash` 一致；可用同次可信采集通过 `placement.media_digest()` 计算，不用包内值自证。其余五项分别以包外固定输入验证：完整 4096 B SHNGROOT、完整 OS/SystemOS envelope（并复用 `vr_open` 验签，把角色和镜像绑定回 SHNGROOT）、实际 packed DBR、按官方 `packed_ramdisk.regions/logical_hash` 得到的展开流。Data UUID 不属此七摘要，也不在 GPT 包判断；签发仍走原 APFS 与同次证据门禁。复用版本和许可见[离线绑定记录](store-owner-binding-v1-host-20261129.md)与[维护记录](store-evidence-isolation-20261130.md)。

`python3 -B scripts/tests/test_enuma_store_v1.py -q`：28 项通过，包含 `.cache/android-ufs-identity-gpt-20261114-201917/` 的四段原始块正例、11-12 SHNGROOT、原签名双策略、r3 seed 和**合成介质 ID**。25 个负例子项覆盖截断/尾随、非法范围与 LBA、主备互换、头或表损坏、互相一致但越界或重复 `userdata`、状态与几何、七摘要或外部介质不符。历史正例若缺本地捕获会显式跳过，不代替采集。

本地样包 `out/enu-gpt-raw-v1-historical-fixture.bin`：17,080 B，SHA-256 `2645edd6ca4e60e0a5fe7ebe3bc5c4404c320b1f3ccd3185920a2d0901326a53`，`HISTORICAL_FIXTURE`，未入 Git。由 `StoreV1Tests.historical_gpt_bundle()` 提供原始输入，`encode()` 后 `verify()` 并逐字节回读。其 GPT 哈希是历史值，**不是当前设备认证**；维护来源和 run tag 也只是包内自述。即便篡改来源码，验证结果仍只表示离线一致性，不产生当前会话权能。

## RAM-only 候选与槽预检

`--fixed-panel --memory-gpt-bundle` 在冻结维护候选上接入 `GptMemoryBundle.h`：在原主头、主表、备头、备表读取成功后，scratch 被覆盖之前，把有效字节按顺序复制到同一个 41,472 B 包缓冲，目录成员随复制写定。已有 GPT SHA-256 累加器改用这些已复制字节，其余六项仍来自同一维护收集。主头/主表复制时完整校验尚未结束；失败路径不发布。原有 `startRoot` 的单次诊断 claim 是唯一写者，正常路径 `EvidenceCapture.packet == nullptr`，不复制和封包，不加 UFS 命令。

在所有采集、VerifiedRoot、seed 和 host 检查成功后，使用 XNU `read_random()` 生成 16 B run tag，封存 header、七项摘要，再对逻辑包长做 SHA-256 并 release 发布 `publishedBytes`（初始为零）。封存后不再改这四段字节，不再读盘。`enuma_maint_gpt_packet` 仅在该诊断候选中持有 RAM 副本；只输出 `ENUGPTR1_MEMORY` 的 tag、长度和整包摘要，不输出 raw 或 serial，固定面板未改。这个日志不是已认证通道，也不是内存导出；本轮没有内存读者接线、UFS export、slot I/O 或复位协议。

`gpt_bundle.verify_slot()` 是纯主机预检：拒绝非 45,056 B 槽、外部批准长度与内头不符、外部预期 tag 不符、非零尾填充或整包 SHA-256 不符；只切逻辑包长交 V1 verifier，来源为历史 fixture 时拒绝。预期 tag、长度和摘要必须从槽外同轮证据独立取得；不能从被验槽自己提取为期望值。通过仍只说明包一致，不是 owner 或设备认证。

`self-checked`：28 项主机测试通过，包含 12 个槽负例（短读、旧包/历史包、错轮、撕裂、非零尾填充、长度不符、目录越界/回退、主备调换、头 CRC/收据摘要破坏）；3 种描述符配置通过。实际 C++ 封包器 ASan/UBSan fixture 覆盖缓冲区覆写、缺段、无效 tag、重复封存、普通包和 41,472 B 上限包，两包均与 Python `encode()` 和 SHA-256 逐字节相同。历史原始 GPT 仍仅走离线格式正例。

候选 `out/ufs-store-evidence-memory-{a,b}/boot.img`，169,951,232 B，SHA-256 `d5ef20f5f1f592315806a69964ff10f9a5760359086ad1c541c374ed0311f19d`，两目录 `cmp` 相同。native/prelink 调用边检查维护封包、原有 GPT/RC10/描述符读边、无写或同步边；宏关闭时指令及重定位等于 r64。相对 `9d87eb92` 只有内核 FAT 成员变化，video console 对象字节相同。

Verifier 复跑两套 `scripts/tests/test_enuma_{store_v1,ufs_media_identity}.py` 和 `porting-record`；在 WSL root Python 3.11 下运行两次 `candidates/ufs-store-evidence-20261130/build.py OUT --fixed-panel --memory-gpt-bundle`，第二次加 `--pass2 OUT1`，再 `cmp`。deep 复审四个复制点、长度发布与生命周期、随机 tag 仅用于关联、槽外证据和模拟预检；未验证实机内存、读出口或掉电行为。

## 维护导出设计（未实现、无可写 LBA）

1. **同轮采集。** 上述候选已接 RAM 封包；优先使用已验证的非落盘导出通道，当前没有已证实的读出口。若后续实现写出口，单独证明超时/poison 时不得继续提交，且必须排空或隔离在途 DMA、保持 backing 直到控制器不再访问；reset 后旧 run 失效，不能沿用旧槽或重发写请求。
2. **如需落盘，独立批准。** 候选仅设计一个专用 **11 个 4 KiB 块**的 export 槽 `[E,E+11)`，绝对 LUN 0 LBA。相对槽偏移 0 为包首字节；`totalBytes` 后补零至 45,056 B。`E` **未分配**。owner 必须独立批准介质、当次 GPT/容量、确切区间与用途；证明该槽完全位于明确保留的范围，与 GPT/其它分区、SHNGROOT 所有载荷与 guard、store/overlay 元数据和数据、以及其它日志区均不相交。历史 LBA、`MAINT complete` 和本格式均不能给出地址或授权。export 权限与 store 严格分离，不能借用未放行的 log/store 写接口；实际写入须另获用户当轮授权。还需单独深审写入、持久化顺序和断电恢复：不能假定最后写 header 或一次回读就有原子/耐久保证。用独立渠道取得的本轮 run tag、`totalBytes`、包 SHA-256 拒绝旧槽、撕裂、部分或跨轮拼接；这仍不是设备认证。
3. **TWRP 拉取仅为设计。** 将来在确认唯一 enuma、当前底层块设备确为批准 LUN 0、逻辑块大小及范围实核、读路不经过 DM 别名且隔离其他写者之后，可用下列模板读取**已批准绝对 LBA**，不在设备创建文件。模板不得用历史 LBA 填值；字节偏移为 `E × 4096`。

   ```sh
   adb -s "$SERIAL" exec-out "dd if=$VERIFIED_LUN0 bs=4096 skip=$E count=11" > "$LOCAL_IGNORED_CAPTURE"
   ```

   `VERIFIED_LUN0` 只接受已核实的底层 `/dev/block/...` 路径，`E` 只接受批准整数；主机先核对读取恰为 45,056 B、尾填充和独立包摘要，再切出精确 `totalBytes` 交 `verify()`。先用主机模拟槽和目标环境受权前置读通道验收，端到端读出口成立、deep 批准上述边界后才可提请上机；本轮未接设备、未执行此命令、无导出写实现。
