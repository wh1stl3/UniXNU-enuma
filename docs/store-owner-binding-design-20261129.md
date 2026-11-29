# enuma 持久 Data：owner 写入位置绑定（设计草案）

**推荐独立、域隔离的 owner placement 声明；复用 VerifiedRoot 的 anchor 和验签原语，不改变 root policy 格式。** 仅当运行时所见根、介质、分区、窗口和实际 seed 全部匹配，且硬件写入所有权另行通过，才签发本次 host 会话的 store 写权限。不把 `storeBound` 改成常量，不把 mode 1/2 放入默认 recipe。本文只定义本板方案，不是 UniXNU 官方格式，不授权任何设备写入。

第一阶段仅有主机实现，固定偏移、摘要编码、复用来源与验证记录见 [ENUSTOR1 V1 主机记录](store-owner-binding-v1-host-20261129.md)；下述 provider 与 reset 是后续设计。

## 1. 基线与备选

- `UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241`；enuma 基线 `f50391d`。r64 指 `out/ufs-sm8250-ustack-20261124-r64/` 的源码和链接图，非当前默认构建。r64 `NativeUfs.cpp:2958–2974` 验证 root policy 后只产生未绑定候选，`:2393–2404` 在最终 OS 服务发布前暴露 root 几何，`:1759` 仍拒绝 mode 2；这不是写准入。r64 链接图的六个 `_native_ufs_store_*` 都来自 `libShengUfs.a(NativeUfs.o)`，不能据此判定其 mode 2 可用。默认 stub 是另一路径。
- `EnumaUfsOwnerQuery.cpp:34–101` 按 IOMedia/UUID 查已认证只读窗口，不提供介质、seed 或位置授权；保留原语义。`native_verified_block_manifest_sha384` 返回对应窗口的 **VerifiedRoot policy envelope** 摘要，不是 `userdata` 首块 SHNGROOT 的摘要。
- **推荐：独立声明**，不扰动只读 root 验签；能单独更新 placement 授权，不让可写 store 头或可改启动参数成为根信任。**备选：扩展 VerifiedRoot/SHNGROOT**，可共用分发路径，但须改变格式和消费者、处理兼容性；把声明放进被其自身摘要覆盖的 SHNGROOT 又会形成循环，本板收益不足。**不采用**固定几何、GPT CRC 或 seed CRC 代替签名，也不采用仅凭 boot-arg 启写；donor 对照见 `store-owner-binding-survey-20261124.md`。

## 2. 签名声明与运行时证据

提议 `ENUSTOR1`：固定 456 字节二进制正文后紧跟 384 字节签名。正文按下表顺序编码；`u32/u64` 为小端，UUID 为 RFC 9562 的 16 字节 canonical 顺序（GPT GUID 先从盘上混合端序转换），摘要为原始字节。版本/长度不符、零 UUID、未知算法/版式、额外尾随字节、转换溢出一律拒绝。V1 固定 enuma SM8250-AC、LUN 0、4 KiB 介质块及 OS/SystemOS 两个根窗口；其他支持范围另立版本，不在 V1 推断。发布工具从原始输入生成记录，JSON 只供审计，不作验签输入。

| 正文字段（按序） | 主机来源 → 消费时核对 |
| --- | --- |
| `magic[8]`、`version:u32`、`bodyBytes:u32`、`anchorSHA256[32]` | `ENUSTOR1`、1、精确长度；既有 owner anchor 原始编码的 SHA-256。运行时只用受信镜像内的现有 anchor，不接受声明自带公钥。 |
| `installUUID[16]`、`policyEpoch:u64`、`overlayUUID[16]` | owner 主机生成并保存随机安装/overlay UUID、非零递增策略代数；安装 ID 与当前授权由受保护的本地候选镜像配置固定，不从 GPT、可写 store 或 boot-arg 反推；overlay UUID 同时绑定 store 头。 |
| `mediaIDHash[32]`、`lun:u32`、`logicalBlockBytes:u32`、`lunBlockCount:u64` | 只读采集同一介质的稳定、可区分 UFS device identity 与 LUN；候选为 UFS device descriptor 指向的 serial string，先由 deep 确认板上值、固定字节编码和读取契约，不能用型号、`sda`、GPIO 或 GPT GUID 冒充。身份域分隔摘要只留本地产物，不入库、不打日志。以同一已接管 host/LUN 的容量回复取 `lastLBA + 1`（溢出、饱和值或未经验证的回复即拒绝）及实际 block size；不能拿历史 probe、分区长度或 seed 页大小代替。串号类标识用于识别介质，不提供硬件防伪证明。 |
| `diskGUID[16]`、`partitionTypeGUID[16]`、`partitionGUID[16]`、`partFirst:u64`、`partEnd:u64`、`gptSnapshotSHA256[32]` | 原始主/备 GPT 从实际目标读出；要求两个 header 和 entry array 的 CRC 正确、互指 LBA 与容量一致、同磁盘 GUID/usable range/entry 布局、两个 entry array 字节一致、不重叠、唯一 `userdata` 且唯一非零 partition GUID；`partEnd` 是含末 LBA 加一。摘要输入固定为主 header 有效字节、主 entries 有效字节、备 header 有效字节、备 entries 有效字节，四段各附在自身 `u32 LE` 长度后，不含扇区尾填充。校验结构后才取摘要。 |
| `rootManifestSHA256[32]`、`imageBytes:u64`、`osPolicySHA384[48]`、`systemOsPolicySHA384[48]` | 主机对镜像中的完整 4096 B SHNGROOT 首块和两个实际 `manifest.bin` 分别取摘要；运行时比较同一快照实际读到的首块、已校验的布局字段，以及按角色实际被 `vr_open` 接受的两个 envelope（header + signature + block-hash table；不含 padding/key）。复用 r64 `NativeUfs.cpp:2158–2164` 的摘要口径，在 `validate()` 取已验签对象，不能对未选中的输入表或外部报告取摘要充数。SHNGROOT 自带摘要仅检测损坏；其身份由本声明覆盖。 |
| `overlayFormat:u32`、`storeFirst:u64`、`storeEnd:u64`、`reserveBlocks:u64` | 主机从经核实的分区与 seed 计算，provider 独立重算并精确比对；不能把签名 LBA 直接送给 transport。V1 声明仅允许绑定型 overlay 头版本 2；页/位图位置公式与现有版相同。签名 reserve 是事实，运行时设置若不同即拒绝，不自动选另一个窗口。 |
| `seedHashKind:u32`、`seedSHA256[32]`、`seedLogicalBytes:u64`、`dataVolumeUUID[16]` | 主机解包实际装载的 DBR，按 RamBlock 的运行时算法求 hash：1 = 全逻辑字节，2 = `SHNGSEED2` 散页身份（逻辑大小及按索引排列的非零页，按 `SeedDisk.h` 定义）；压缩包 hash 只用于交付核对。以只读 APFS 枚举确认实际 Data **卷** UUID（非容器 UUID）；运行时先唯一选中 RamBlock 的 Data IOMedia，从该实例的不可变 seed 取 hash kind/hash/逻辑大小，取其 seed 上实际发现的卷 UUID，并与所请求的 mount UUID 一致。未拿到唯一卷及经验证的 seed 前不得 attach；不能只转传编译期 UUID 或用已覆盖的可写页反证种子身份。 |

令 `pages = seedLogicalBytes / 4096`（非零且整除），`blocks = 1 + ceil(pages / 32768) + pages`；校验 `storeEnd = partEnd - reserveBlocks`、`storeFirst = storeEnd - blocks`，`storeFirst >= partFirst + imageBytes/4096 + 1024`，且整个 store 在 `userdata` 可用 LBA、实际 LU、现有 transport 可寻址范围内。所有区间半开；以减法界检或受检加法检查溢出、READ/WRITE(10) LBA/长度上限、root/对象/4 MiB guard、主备 GPT、其他分区与 log/export reserve 不相交。继续关闭 enuma 的 log/export 写路径；不从注释推导额外几何规则。调查里的历史 LBA 不是签名输入。

## 3. 信任、重放与撤销

- 用现有 owner 私钥按 `RSA-3072 PKCS#1 v1.5 / SHA-256` 签**完整**正文（独立 magic 作为签名域）；复用 `scripts/enuma-owner-policy.py` 的 key/anchor 匹配、离线 OpenSSL 签名与发布不覆盖流程，运行时复用 `VerifiedRoot/adapters/xnu_crypto.c` 的 `vr_xnu_crypto` 原语，不把它当 `vr_open()` 的新输入。来源：`UniXNU@693f5d9c:kits/VerifiedRoot`，BSD-2-Clause-Patent。签名工具拒绝证据不全、分区/容量/seed 不一致的输入，私钥不进设备。
- 安装候选把**唯一当前完整声明摘要**和该 `policyEpoch` 精确 pin 在与 anchor 同一受保护边界；可把声明本身作为只读 kernel 配套数据，不从 userdata/store 找授权。不要求时钟或在线服务。同一声明在同一安装跨正常开机复用是预期；当前镜像拒绝旧 epoch、同 epoch 不同声明、异介质和异安装。升 epoch、换 anchor、取消摘要 pin 或发布禁用版均可撤销旧声明对**新镜像**的授权；不在 store 头、GPT、boot-arg 或普通可回滚变量里存信任下限。
- 未证实 enuma 有不可回滚的可信 boot/epoch 状态；旧内核连旧声明一起被启动仍可重放。整窗或介质身份仿冒也不是签名能解决的。要承诺跨镜像反回滚，必须先有独立不可回滚的信任来源及 boot/更新路径证据；不写 RPMB，不新增安全存储。若部署模型允许未受控旧镜像重启，就不能把上述 pin 当成持久撤销保证，也不能据此放行生产 mode 2。
- `policyEpoch` 是发行策略代数；`gStoreEpoch` 是本次运行的会话失效代数；overlay header generation 是恢复用元数据。三者不得互代。签名只授权位置及基底，不认证可变 Data，不防整窗回滚，不等于设备或 DMA 所有权。任何运行时凭证都不跨 host reset。

## 4. 接入顺序与失败状态

1. **Root 提供证据，不发布写权限。** `findRootLayout()` 同一次 host/LUN 会话捕获容量、介质、主备 GPT 与 SHNGROOT；`startRoot::validate()` 从实际验证的 pending 窗口捕获两个 policy 摘要。保留 r64 的 root-only 快照发布语义；只在最终 OS 发布成功且 root publication 可确认后允许签发 store 凭证。若 Data 查询先到，返回未就绪、不消费 attach 的一次机会，不改 root 发布顺序；需与调用方确认上层可等待/重试该状态。取得额外 store 证据失败不得取消已合法的 root 授权；若取证 I/O 使 shared host poisoned，则 root 也不能假装仍可读。
2. **只对最终唯一 seed 申请。** 本地 RamBlock `selectVolumeSeed` 当前在枚举中先 `attachStore()`，随后才 `seedInfo()` 和最终唯一性判断；需移到枚举结束后，对已保留实例验证 seed/UUID，再绑定本次 attach。现有 `native_ufs_store_open(blocks, …)` 无 seed/UUID/会话参数，不足以对 mode 2 授权。推荐本板内部绑定型入口，交付不可伪造的内核内会话对象（不是对外 ABI），把 open/read/write/sync 与选定实例、窗口和 epoch 连在一起。共享六符号形态如保留，旧入口不得为未附加已绑定会话的调用开写；审计所有调用者，包括两个 `native_ram_block_volume_*` 路径。现有 `gpt_check` 首尾 CRC 是诊断量（RamBlock 只记录），不是准入判据。
3. **先只读检查、后发写权限。** mode 0 不碰 store。未放行的 mode 1 设计为校验声明/几何并只读查验 header/bitmap，不打开 write window、不恢复为可写 Data、不发 sync/WRITE/reset；不把现用大 seed 在 mode 1 的加载可用性当验收。mode 2 在同一快照、已验 seed、正常 header 校验及独立硬件所有权均就绪时，才允许 `hostStoreOpen` 与消费者发布 direct；`storeBound` 只能表示已发布的不可变验证结果，不能替代带权限和代数的会话。检查与开窗提交原子化；预检/资源/打开失败都不留下可写窗口、旧地址或半发布 direct。未发布 direct 前 root 保持原状；仅已有明确 mode 0 诊断路径可继续 volatile，不把失败标为持久成功，大 seed 也不承诺可用的 RAM 回退。
4. **每条命令都校验会话。** `native_ufs_store_write` 每个 chunk 检查 mode 2、会话、epoch、host healthy、精确 LUN/子区间并要求 FUA；`read` 同样拒绝旧会话和越界；`sync` 只接受当前可写会话，发送前复核 epoch，绝不借用 log window 的授权。合并到真正取 transport 锁后的提交边界，保证 revoke 后无新 doorbell；只在外层检查 epoch 再读全局 LBA 不安全。`SYNCHRONIZE CACHE(10)` 是整 LU 命令，须确认同一 host 为该 LU 唯一写方。区分“未提交”“已在途”“完成但会话已失效”，不得以 stale completion 宣告持久成功。
5. **撤销与损坏。** 在 root 发布失败、provider stop/解绑、host poison/link reset、介质/容量/布局变化、权限撤销或 overlay 致命 I/O 时先撤销提交资格并使旧会话失效；排空或确证隔离在途 DMA 后才释放 backing/重用 host。取消 active/direct 的成功语义，已发布的 direct Data 返 I/O 错（不得切回旧 seed 页或重新开放），正常重启从新会话重验。绑定型 header 用既有单头块增加 `overlayUUID` 与稳定 identity 摘要：SHA-256 输入为 `ENUOVLY1` 的 8 字节，再按上表顺序拼接 `installUUID`、`overlayUUID`、`mediaIDHash` 到 `partEnd`（含）、`overlayFormat` 到 `dataVolumeUUID`（含）。不含签名、策略代数或根摘要，使同位置、同 seed 的重新授权不擦 Data。CRC 与 bitmap tail 检查只检测损坏；旧版、不符、空白或损坏的 header 保留原字节并拒绝 direct，先不启写；不自动 adopt、repair、重建或扫描旧位置。
6. **初始化/reset 与日常启动分离。** 首期运行时不实现写盘 reset，`sheng-data-reset=1|2` 不授予任何权限，带 reset 请求的持久启动拒绝而非悄悄清除。主机测试在合成介质预置合格头；真实首装或后续重置另需维护流程、独立操作授权和 D2 当轮授权，同一绑定条件下只改已签窗口。后续如支持维护 reset，授权须涵盖旧/新 overlay UUID、位置、预期旧头状态以及只在当次维护会话可消费的请求；不能将可重放的 boot-arg 或正常 placement 声明当 reset 票。写序要求先持久化不可恢复/未提交状态，再清位图并 flush，最后写新身份的提交头并 flush；失败不能把旧头配半清空位图认作 Resumed。介质无法证明该协议时停止自动维护恢复，保留拒绝状态。

## 5. 最小实现与主机验收（后续，不在本轮执行）

**第一步：** enuma 仓新增声明序列化/签名/只读校验与合成 fixtures，冻结格式向量，保持两种构建均不开写。**第二步：** deep 批准后才接本板 ShengUfs root 快照证据与 RamBlock 的唯一 seed/会话桥，增加同一窗口布局的绑定型头、只读验证与真实 provider 审计；用测试 backend 跑 mode 2 流程，默认仍 0。只改设备本地 overlay/构建选择，不改官方基座、root policy 语义，不加日志窗口、自动迁移、在线 key 管理、reset 部署或设备操作；若需要新 UFS 读命令或不同的提交/锁生命周期，先作专项 brief。

主机用临时测试 key、合成 GPT/LU/SHNGROOT/seed、可记录每个命令和注入失败的 backend，运行**候选实际解析器、准入器、分块和 overlay 状态机**：

- 基线正向：唯一安装、正确签名、已验证双 root、合法 seed/UUID 和预置头，mode 2 harness 仅向已签子区间发写，关闭重开可见已提交页。mode 0 及 mode 1（含 reset 请求、空白/损坏头）记录零 WRITE、零 store SYNC、零写窗口。
- 负向逐字段：缺失、截断、尾随、错域/版本/anchor、篡改字段、旧或同代异声明、异安装/介质/LUN；分别测试签名错误和**签名正确但观测不匹配**。交换 OS/SystemOS policy、改 SHNGROOT 但重算其内校验、改 seed hash/算法/尺寸或 Data UUID、重复卷（不得枚举到首个即触发 attach）。在合法几何中替换 GPT GUID 并重算 CRC、主/备分歧、改变容量/4 KiB、reserve、window 起止、root guard、跨分区/日志区、零长/最大整数/分块越界。失败都断言未派命令、未公开 direct、未改介质。
- 在 open 各阶段、每个 chunk 与实际提交之间、sync 前/在途、stop/reset/poison 注入 revoke；断言旧代不能提交新命令，排空前 backing 不复用。注入坏头、旧头、错误 overlay UUID/CRC/位图尾位、部分页写、位图/flush 失败和模拟掉电；拒绝未提交初始化、禁止正常启动自动重置。另测模拟 reset 的全掉电点，不把它计为运行时候选已实现。记录重启后数据有无及是否正确报告失败；有既存 overlay 的页覆盖也要测撕裂，不能只测首次置位。
- **最终链接两种审计配置。** 保持 RAM-only profile 强制 stub；另显式声明 placement profile 要求六符号唯一归属已钉真实 provider、候选绑定入口和密码原语唯一归属，拒绝 stub、弱未定及混搭。`check-enuma-ufs-store-symbols.py:32–55` 当前把对象名锁为 `EnumaRamBlockStore.o`，`audit-enuma-ufs-final-link.py:217–238` 也调用它；两种 profile 及调用方须一起区分，不以旧脚本 PASS 证明持久链。检查实际 force-load/filelist、native/prelink（以及载荷提取的实际镜像）及实际 native link map；llvm-nm 查重复/未定符号（含 weak），llvm-objdump 核查实际 RamBlock caller、签名/seed/根/epoch/范围 gate 与最后 transport write/sync 可达路径，检查跳过 gate 的替代调用，确认不是死符号或恒拒 stub；再与命令轨迹测试交叉验证。保留最终输入哈希、链接图和反汇编；由 verifier 复跑最终 build、上述测试和两类审计。主机成功不是硬件写放行。

## 6. 必须交 deep 的问题

1. **Warm UFS 与 DMA/IOMMU：** 只读成功不能证明写接管。核定本板 HCI/quirk、生产者排他、跨 EBS 旧队列退役、SID/CB/映射与 cache 一致性、新旧 backing 保留及超时后隔离。哪些可读标识/容量命令已在本板 transport 契约内？未取得可信运行时介质 ID、实际容量和主/备 GPT，不签生产声明。
2. **快照复用：** r64 `findRootLayout()` 基线只读主 GPT；`native_ufs_store_gpt_check()` 同样不是主备身份校验。签发所用快照必须同次 LU/host 世代且有独占期间不变的证据。能证明排除所有 GPT/根改写者及 reset 路径后，才用一次获证快照取代 attach 时重复读；否则不发 mode 2，不能用“两次 CRC 相同”替代生命周期保证。审查额外读的 timeout 会否 poison root。
3. **并发和生命周期：** 审查 `publishThread` 最终完成与 Data attach 的顺序（不是在最终 OS 注册前的几何发布点授权），RamBlock gate/host lock 顺序，真正的提交与撤销线性化点，stop/reset/poison 的调用上下文及在途排空。`RootCommands.h` 基线的窗口检查在 host 锁前，通用写也允许 log 窗；r64 外层 barrier 不证明无 TOCTOU。审查 panic 分支的绕锁路径不可达 store，并避免锁重入及持锁等待自身完成。
4. **掉电与持久承诺：** 核对 UFS 对 FUA/整 LU flush 的完成语义、实际介质写原子性、既有页覆写及 bitmap 整块撕裂。普通写要求 data durable → bitmap durable → 上报成功；初始化/重置需要“旧头已失效 → bitmap 清零持久 → 新头持久”。现有 `PersistOverlay.h:89–106` 对有效旧头请求 reset 后先清 bitmap，故“header 最后写”单独不能证明 reset 可恢复；单头 CRC 也不保护 bitmap。无法证明旧/新状态选择与已确认数据的掉电承诺时，必须另审带校验的提交/恢复机制，或不放行 mode 2。
5. **可信启动与运行可用性：** 确认 anchor、当前 pin 和版本在部署路径中不可被不可信输入替换，列清旧镜像重启边界；区分接管、位置授权、实际 Data 持久恢复与 GUI/冷启动验收。后者须另有授权及断电重启证据。

状态：设计草案，源码与 r64 链接图静态核对（self-checked）；未改实现、未构建或跑测试、未接设备；mode 1/2、默认 NoAccessPolicy/NoContract 与正式阶段均不变。
