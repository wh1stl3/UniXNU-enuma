# LaunchServices 空库分支离线调查（2026-12-01）

状态：`self-checked`。仅本地主机只读调查；未接设备、未构建镜像、未修改 donor 或 seed。**没有证据证明空数据库会直接 completion 返回错误，也不能给出安全的最小预置产物。**

## 输入与检索

- 对本仓 `out/`、`.cache/` 中实际文件名 `dyld_shared_cache_arm64*` 的递归检索只发现 `out/r56-dyld-cache-20261123/root/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.23`，107,675,648 字节，SHA-256 `3b8b3d970cfb6a0baf4c526230da7e59edb24a70cc319d4b2287012221916302`。该检索不是对磁盘镜像内部的搜索。
- `out/userdata-clean-20261112/OS.raw` 存在，6,077,580,800 字节。历史 `docs/dyld-cache-versions-20261123.md:7` 对该卷只读扫描没有缓存；本轮未重新扫描整个卷。
- 历史完整 SystemOS 输入 `out/userdata-clean-20261112/044-76034-038.dmg` 当前原路径不存在。历史同文档第 9–66 行完整列出该镜像内主缓存、`.01`–`.52`（其中 `.33`/`.51` 为 `dylddata`，`.34`/`.52` 为 `dyldlinkedit`）、`.symbols` 及字节数；那是历史清单，不能当作当前文件存在。历史 `docs/pc-resolve-r56-20261123.md:7` 的完整提取也不再代表当前目录状态。
- 对 `out/`、`.cache/` 递归搜索 `*.dmg`、`SystemOS.raw`、`*.ipsw`，仅找到 `out/userdata-prepare-20261112-b/run-1/ipsw/21H461/044-76034-038.dmg` 和 `044-76040-038.dmg`，均为 0 字节，不能用于提取。未搜索这些目录外的其他位置或不同名称的镜像。

## lsd 提取与符号

使用现有 `sgan81/apfs-fuse@66b86bd525e8cb90f9012543be89b1f092b75cf3` 本机编译版，对 `OS.raw` 以 `-o ro` 挂载。卷内 `root/usr/libexec/lsd` 为 57,680 字节，模式 `0755`、UID:GID `0:0`；复制到忽略的 `out/ls-offline-20261201/lsd`，卸载成功。文件为 Mach-O 64-bit arm64 executable，SHA-256 `43ee16e03145f3ad6b84fc7dac63ee767ec8182b51bc9cb5bd8bf8650baa4e5b`。这些权限属于 OS 上的 `lsd`，不是数据库或 seed 权限。

`llvm-nm -m` 显示 `__LSServerMain` 为从 CoreServices 导入的未定义符号；`llvm-objdump --macho --dylibs-used` 同时显示依赖 `/System/Library/Frameworks/CoreServices.framework/CoreServices`。挂载的 OS 卷内 CoreServices.framework 目录存在，但该目录没有 CoreServices 可执行文件；本轮指定的嵌套 LaunchServices.framework 路径亦不存在。不能据此断言其不在缓存中，也不能从 lsd 导入推断具体服务实现。

上轮转述的三个地址 `0x187cc6bb4`、`0x187d430ec`、`0x187d63e5c`，都落在历史缓存映射 `.03` 的 `[0x186dac000,0x18da64000)` 内，**仅是对转述地址的区间比较，不是符号核验**；现存 `.23` 的历史映射为 `[0x1c79c4000,0x1ce040000)`。历史映射来自 `docs/pc-resolve-r56-20261123.md:16,36`，本轮未核 `.03` 本体或三个符号。`__LSServer_GetServerStoreForConnectionWithCompletionHandler`、`LSDatabaseBuilder createAndSeedLocalDatabase` 及 `__LAUNCH_SERVICES_IS_WAITING_FOR_THE_DATABASE_TO_FINISH_SEEDING__` 的真实地址和函数边界均未独立核实。

## 尚未确定

数据库缺失与未 seeded 的文件路径、`stat`/头/长度条件、错误 completion 路径及所需输入均未确定。空文件、特定头的 csstore、目录及其属主权限均无足够证据推荐，不能把目录存在当作已触发该分支。需取得同版本可读取的完整 SystemOS 共享缓存（至少目标代码 `.03` 及定位符号/数据引用所需主缓存、相关 data、linkedit 和 symbols），或同版本可独立分析的相应 CoreServices/LaunchServices 实现，再验证实际控制流；不一定仅 `.03` 足够。

本轮未运行设备测试，也未对缓存完整性、运行时加载、库建立或 completion 行为作出验证。

## 后续：缓存分片与符号复核

状态：`self-checked`。后续检查时 `out/ls-empty-analysis-20261201/cache/` 已有下列 54 个常规文件；本轮没有提取或修改它们，原提取过程未独立观察。使用 `sgan81/apfs-fuse@66b86bd525e8cb90f9012543be89b1f092b75cf3` 本机版 `-o ro` 挂载 `OS.raw`、`out/data-seed-macos-20261119/data.raw` 和 `out/ufs-sm8250-seedfix-20261124-r66/seed.raw` 并递归查找 `dyld_shared_cache_arm64*`，三者均未找到，均已卸载。同目录不存在 `SystemOS.raw` 或历史 SystemOS DMG；缓存文件不是设备回读。

对 `out/` 与 `.cache/` 大于等于 1 MiB 的常规文件只读检查前 0x5000 字节（跳过 `.claimed`），发现另外四个起始 APFS 容器：`out/data-seed-macos-20261119/data.raw.fixed`、`out/data-seed-systemgroup-20261127/data.raw.systemgroup`、`out/data-seed-systemgroup-r2-20261127/data.raw.r2`、`out/data-seed-systemgroup-r3-20261127/data.raw.r3`。这四个也以 `-o ro` 挂载并递归查找，均无同名前缀文件，均已卸载；前缀扫描不能排除封装或更深偏移的其他容器。

只读扫描还发现 `out/userdata-prepare-20261112-b/run-1/userdata/userdata-root.img`（SHNGROOT 中间镜像）。依据同目录 `README.md` 记录，在偏移 6079643648、长度 3303014400 的 SystemOS 窗口完整计算 SHA-256 为 `b4908cde41d23e6bc05e6af51a2c9eeb00cf0f863a6a18b1600c96a3fd70414f`，与 `out/userdata-clean-20261112/input-layout.json` 的 SystemOS pin 一致。以 `apfs-fuse -o ro -s 6079643648` 挂载该窗口，卷内 `root/System/Library/Caches/com.apple.dyld/` 恰有 54 个 `dyld_shared_cache_arm64*` 文件；逐项完整计算 SHA-256，全部与下表同名文件一致。脚本在输出 `SCAN_COMPLETE` 后因额外的 CR 行退出 1；退出陷阱执行卸载。此验证确立缓存文件内容与该窗口一致，不证明其最初是从该窗口提取。

下表文件均在上述 `cache/`，名称前缀为 `dyld_shared_cache_arm64`；大小为字节，哈希为本轮完整读取的 SHA-256。

| 后缀 | 大小 | SHA-256 |
|---|---:|---|
| 主文件 | 491520 | `354ac39e0c5ac36d9c2652c6d092ec4f3cbcdc2655879f6cc3bc16b36bc927d4` |
| `.01` | 114720768 | `43a0e20d64a835266938b6dc5187a9ba74e68c433c0339935519a0cc860a6346` |
| `.02` | 49152 | `3d923c404fe519184a99042b60a4cb3d37247dcb8b070242ed3e670d4d523d04` |
| `.03` | 114229248 | `1d3387ecfe16d74c420e02257edccbba36073cbc0c909de11a353a59d9fc967c` |
| `.04` | 229376 | `d6b080594cfb533ecec8cf7341c94c0e14060a59c45d6a391580c00d2b6e6b2d` |
| `.05` | 115458048 | `083b0c30c2167eb72c978f952c61856419862a1a597798a9e1f7a94fcd2afe81` |
| `.06` | 327680 | `f1bb7c0ef425583acdaf29b0c98452d0c319d91ae59f54258790f701e3ad4c91` |
| `.07` | 75857920 | `4e726f5caa2913bd786ce9280fdee86faf8578516f638fd560433768db90a927` |
| `.08` | 245760 | `dae0186925311bf3e0a426e2269bcd4c4360f8b610d2bfe94a6c2d06f3f8d059` |
| `.09` | 112934912 | `6a0837b8c572c9cbc3c6d9552b2adb393b263d7c035dd3a54e2d5f0b1dee564a` |
| `.10` | 245760 | `7bd102238bc2d268945cb8a284e0eeb55c26ec271f6538b0b3cbde15c3c01f3d` |
| `.11` | 111951872 | `52a53135221ec94a15404877d57de51031e08451fc7daf0bc94bc19fe22a7ce6` |
| `.12` | 376832 | `a89e80395f48cc1dd19e8cd7cd370eb409260851abe99540cefd1c8f9d573d72` |
| `.13` | 113868800 | `4a7cd7eaed4e6acfa867b8349201676c5c372b01e885f61d7052855c31ef7c8f` |
| `.14` | 376832 | `4332ade9be43c2bf13fcc6571ed2d42fa7488dbb98aa436da8366ebb9d62c7b5` |
| `.15` | 104628224 | `84b2f6e50a79ac4beb683f17f0a5d5e78b5a6cbde72770bbdfb58a8f9ead15cf` |
| `.16` | 409600 | `b60e00b31db10a262976b73147d11fcc303648be1f50132805856917f245c69b` |
| `.17` | 115261440 | `327888d1dffcb0041c836b533f295ceb8c87b70f4698d009636d11b88ef7c7d3` |
| `.18` | 393216 | `cbce57492f3910c5c2b950c18db8a12eb4b7e4a36bf9690542c8f6ab956e7675` |
| `.19` | 107970560 | `1cfef20a417a45d6532f64b1c15065f6d4a88157fa167314e0b76ab4fdb59240` |
| `.20` | 442368 | `a6ce4d366ad34f90523cd3b54c7c63c0def6609470b9c301c2ca548a5e5c5bec` |
| `.21` | 113278976 | `101b852098724c6d6d5d76361ac8631ff5b5ad1c6ee43a752be0201b8388f613` |
| `.22` | 294912 | `fed9ed36d326b93cfaad4117d0f2e035229a8c37eaefb03c30e2fc78aaddd34c` |
| `.23` | 107675648 | `3b8b3d970cfb6a0baf4c526230da7e59edb24a70cc319d4b2287012221916302` |
| `.24` | 360448 | `2de5f7838e4bb8356d4670cdc4c925c92f7c573bd50bb32266c45b021bcafcdf` |
| `.25` | 112279552 | `2276309d3cdef453592537293d000afdc219e45d1267598f57f80c3f0c979d3b` |
| `.26` | 442368 | `cdcd55922063d5bf26ff545b8dcd9d75456af9a3acd9a1eb0d201723a6ca30f6` |
| `.27` | 111132672 | `440c87647ed244451ace8f124ddd5d1ae76c0bc768b08db22630807ffe1a3f9e` |
| `.28` | 507904 | `a60033cc420818112f638c4615a40f94c533acffdad3bb77c23cfdbf5a2549a2` |
| `.29` | 113197056 | `92b1729fd32631ed6f0140b7e64f44feea977b55486947f2a925b97ab14cd3e9` |
| `.30` | 327680 | `59d2223ab54ea821b837fa454b4a980eb79efcacbc5da9570190ce28292eea6c` |
| `.31` | 67960832 | `35f72bd3b25cf374fce704266965711547188f447889d55a27e19cb0a14e7428` |
| `.32` | 344064 | `8f62e8b5813282d0b108b986c67797566d505117bab9229dd75429d029a06adf` |
| `.33.dylddata` | 226721792 | `07d483b1b3aceb0a57b16c97efce421c5d9827256811418dd0e8bf076621b622` |
| `.34.dyldlinkedit` | 27410432 | `2ca97d9b160600576700f7f3097a1a4aa5f5fd4409e23e5ba821f3b9d883221f` |
| `.35` | 115818496 | `755a1c0b35778d527f3a0572dc7cbf45b9df25be12431b121d813cf478806022` |
| `.36` | 524288 | `cf438c101b9a6d89d6fc3022673637635eb0559d8e7ba64464721bad553d6f64` |
| `.37` | 115818496 | `1328b6c56e1eeb0225a2d9899c18d97a3d422023c7597e54bac417ad766e5fa9` |
| `.38` | 638976 | `277d857470bffc940bc85be2ae3218bb8bc454125a68b4cc50235386ad1bfe0e` |
| `.39` | 106545152 | `30f03f0558c16b0c9f6a3a4352058d6ce6de6adf028dad57c38ba928d5836460` |
| `.40` | 606208 | `d68b59033f19c6245a4345279ba115d95f320439245535f10805c8548f9d9997` |
| `.41` | 115965952 | `bd67e8fc93d943d58ac4537db09488c45a87ac209fc73949d8ec161fa12e3606` |
| `.42` | 491520 | `60159a43614f7e7250f73c1676a092f766be9e8ee3ad4ec71dea0893fe601c6d` |
| `.43` | 115326976 | `a6bd99912701d28207d63058bb6f6371769fe08cb87e92a7c9d179ad6e0f9684` |
| `.44` | 606208 | `2d4f4c8233c190011ac8dca0c2390810c4ee6427629ddf404a54e4acb2aec50b` |
| `.45` | 114573312 | `1639e03c2141a7f834979c8cec8ca541ec8fcf085c739482e1cc331651f53f5e` |
| `.46` | 770048 | `c9c739451332c6b621a8f987c7447757720198977661fca475ebfcb706057236` |
| `.47` | 115884032 | `c3b750087af334f35577e3ad8bc526b84f8d60631cefbdff00c392995bc452fa` |
| `.48` | 786432 | `821c0c6c007616a9c057a6dbeb70b206232b02d4e50632f494015cd500f1dd0d` |
| `.49` | 1458176 | `fc1f77d47ff8e203c122212a430952c63b8b7fd1ad058f23664df446c0c942b2` |
| `.50` | 49152 | `6f4055cbb42271adef113107413036673554dd1841c07cf2fbdb9fecc56bab09` |
| `.51.dylddata` | 118456320 | `7c7cf2219c7a81277744108838ceeaf2ff4e4b369357d3c19a78200d9df5a2a2` |
| `.52.dyldlinkedit` | 404865024 | `5da109fd9ea4f3d62b90dfb0699c03be56adea6ee5d36c6b9bbe5f5a588390ea` |
| `.symbols` | 685817856 | `1126abcd7cbb76957c489ed5a1e2b7bd278b1758bb5b0ff26c32d220480f0b37` |

`.03` 映射为 `[0x186dac000, 0x18da64000)`，其 UUID `1b9ccf0c-7b68-3963-af64-484bcfdac14c` 与主缓存 subcache 条目匹配。主缓存 images-text 表给出 CoreServices `[0x187c7a000, 0x187e71000)`；按映射读取 `.03`，Mach-O 头为 arm64 dylib，`LC_ID_DYLIB` 为 `/System/Library/Frameworks/CoreServices.framework/CoreServices`。主缓存的 symbol-file UUID 与 `.symbols` 的 UUID 匹配；按 images-text 和 `.symbols` 的 local-symbols entry/nlist 解码：

| 符号表原名 | 未滑移地址 | 首 16 字节 |
|---|---|---|
| `__LSServer_GetServerStoreForConnectionWithCompletionHandler` | `0x187cc6bb4` | `ffc302d1f85f07a9f65708a9f44f09a9` |
| `-[LSDatabaseBuilder createAndSeedLocalDatabase:]` | `0x187d430ec` | `ffc302d1fa6706a9f85f07a9f65708a9` |
| `__ZL65__LAUNCH_SERVICES_IS_WAITING_FOR_THE_DATABASE_TO_FINISH_SEEDING__v` | `0x187d63e5c` | `f44fbea9fd7b01a9fd430091d46dff97` |

各地址的 16 字节分别输入 `llvm-mc --disassemble --triple=arm64-apple-darwin`，均 exit 0；前两处以 `sub sp, sp, #176` 开头，第三处以 `stp x20, x19, [sp, #-32]!` 开头。这核实本地缓存的符号值及指令，不证明设备运行时 slide/缓存 UUID、完整函数边界、空库行为或 completion 分支。未修改 Apple 文件、未接设备、未构建镜像。

## 后续：CoreServices 分支反汇编

状态：`self-checked`，仅离线静态分析。输入为 `out/ls-empty-analysis-20261201/cache/dyld_shared_cache_arm64.03`，大小 114229248 B；其先前完整 SHA-256 是 `1d3387ecfe16d74c420e02257edccbba36073cbc0c909de11a353a59d9fc967c`，本节未重算。`.03` 的 dyld mapping 表项实读为 VM `0x186dac000`、size `0x6cb8000`、file offset `0`；CoreServices image base `0x187c7a000` 在该文件的偏移 `0xece000`。因此对于此映射中的 VM 地址 `A`，文件偏移是 `A - 0x186dac000`，并非 `A - 0x187c7a000`；例如服务函数 `0x187cc6bb4` 对应偏移 `0xf1abb4`。未滑移 VM 地址用于下文。符号名从对应 `.symbols` local nlist 查得，arm64 字节用 WSL Python 的 Capstone 解码；外部 stub 未全部绑定解析。

复现单个函数的只读反汇编（这里 `0x250` 字节涵盖服务函数正常分支）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
python3 -c 'from capstone import *; f=open("out/ls-empty-analysis-20261201/cache/dyld_shared_cache_arm64.03","rb"); a=0x187cc6bb4; f.seek(a-0x186dac000); d=Cs(CS_ARCH_ARM64,CS_MODE_ARM); [print("%x: %-8s %s"%(i.address,i.mnemonic,i.op_str)) for i in d.disasm(f.read(0x250),a)]'
```

`__LSServer_GetServerStoreForConnectionWithCompletionHandler` 的 completion 签名可由 `0x187df89f8` 字符串读出为 `(id, FSNode *, NSError *)`，下列参数依 ARM64 block ABI 为 `x1/x2/x3`：

1. **不可映射**：`0x187cc6c20` 调 `__LSXPCConnectionMayMapDatabase`；`0x187cc6c2c` 返回零跳 `0x187cc6d2c`。`0x187cc6d70–0x187cc6d84` 以代码 `-0x36`（-54）、函数字符串和行号 `0x44` 调 `__LSMakeNSErrorImpl`，`0x187cc6d90–0x187cc6da4` completion `(nil, nil, constructed error)`。这是权限判断，不是空库判断。
2. **数据库对象 nil**：允许映射时 `0x187cc6c30–0x187cc6c48` 清零 error out、调用 `__LSServer_CopyLocalDatabase(&error)`、将返回对象存入 `x22`、error 存入 `x21`。`0x187cc6c4c` 对 nil 进入恢复块设置，`0x187cc6ce8` 对 nil 跳 `0x187cc6dac`，`0x187cc6dac–0x187cc6dc0` completion `(nil, nil, x21)`。这里没有检查 `x21` 是否非 nil；因此不能保证它一定是错误对象。执行上下文存在时 `-[LSDBExecutionContext getPerThreadDatabaseWithError:]` 在 `0x187cc56b4–0x187cc56d0` 从线程状态取数据库，若 nil 则将相邻保存的 error 返回。无执行上下文时调用 `__LSCopyLocalDatabase`；其 `0x187c8dc2c–0x187c8dc80` 缺少本地数据库时调用 `__LSMakeNSErrorImpl` 构造代码 `-0x2a3d`（-10813），不匹配分支 `0x187c8dc84–0x187c8dcc8` 构造 `-0x2a41`（-10817）；最终 error 被放入 out 参数。错误 domain 通过外部常量加载，未解析，不能把任意 nil 场景统一说成同一错误。
3. **有对象但未 seeded**：`0x187cc6c50–0x187cc6c58` 调 `-[_LSDatabase isSeeded]`；返回真跳过恢复块到 `0x187cc6cec`，返回假则经过 `0x187cc6c5c–0x187cc6ce4` 创建并提交 `____LSServer_GetServerStoreForConnectionWithCompletionHandler_block_invoke` 恢复块。该块在 `0x187d63d00–0x187d63d14` 调 `__LSServer_RebuildApplicationDatabases(1,1,1,1,0)`，之后调用 `-[LSDBExecutionContext syncWrite:]`；具体调度和完成时序未验证。接着 `0x187cc6ce8` 因对象非 nil 落入 `0x187cc6cec`，在 `0x187cc6d0c–0x187cc6d20` completion `(database 的实例字段, __LSDatabaseGetNode(database), nil)`。因此未 seeded **非空对象并不走直接错误 completion**，不能从恢复块提交推断其已执行或已完成。

`-[_LSDatabase isSeeded]` 本身在 `0x187cb6d50` 对 nil 返回假；对非 nil 的数据库在 `0x187cb6d80–0x187cb6da0` 读取数据库 header 与 `LSDBHeader::GetCurrentBuildVersion()`，当前 build 字符串为空时返回假（`0x187cb6e40` 日志为 `Could not get OS build version.`）；随后比较 header 的 build 字符串，失配走假（日志 `Local database thinks system build version is ...`），再比较另一组系统版本信息，失配走假（日志 `Local database thinks system version is ...`），成功由 `0x187cb7068` 返回真。并非本函数中检查 store 数量或某个可独立预置的单一标志位。`createAndSeedLocalDatabase:` 的 `0x187d43140` 调 `__LSDatabaseCreateFromPersistentStore`；`0x187d43154` 判对象 nil，非 nil 在 `0x187d4317c–0x187d4318c` 检查 `isSeeded` 和另一谓词；`0x187d43248–0x187d4325c` 调 `__LSDatabaseSessionSetSeedingInProgress(1)`、`-[_LSDatabase setSeeded:](0)`。`__LAUNCH_SERVICES_IS_WAITING_FOR_THE_DATABASE_TO_FINISH_SEEDING__` 在 `0x187d63e68–0x187d63e78` 取得 seeding group 并以 `-1` 参数传入外部 stub；未解析 stub 时不把具体等待 API 或超时语义当作已证事实。

**seed 结论**：现有证据没有证明路径存在、零长度、magic 或 plist/标志可使请求稳定命中 nil+error，也没有证明必须由 lsd 创建或无法离线预置。nil 条件是服务当前返回的内存数据库对象而非本函数直接检查文件；预置文件如何影响持久 store 加载、header 校验、内存对象及 error 尚未完整追踪。候选空文件实验仍属推测，不能据此建议部署或声称会直接回错误；运行时及设备侧行为未验证。未改 Apple 二进制、未接设备、未构建镜像。

## 后续：seeding 等待与容器注册

状态：`self-checked`，仅本地静态反汇编；地址均未滑移。输入为同一 `.03` 和匹配的 `.symbols`、`.52.dyldlinkedit`。本节以 CoreServices Mach-O 的 `__stubs`、indirect symbol table 和 symbol/string table 解析 dispatch stub；对 `.03` 整个映射逐个 4 字节扫描直接 `B`、`BL` 和 `ADR` 目标，发现指向 `0x187d63e5c` 的唯一直接引用是 `0x187d63e30`。该扫描不覆盖其他分片、间接引用、指针或运行时动态调用，不能声称全缓存所有引用均已穷尽。

- 唯一已发现的调用方为 `-[_LSDReadClient willHandleInvocation:isReply:]`（`0x187d63db8`）。在前序调用后，`0x187d63e04–0x187d63e2c` 比较 invocation 的 selector；`getServerStatusWithCompletionHandler:` 和 `getServerStoreNonBlockingWithCompletionHandler:` 两项免等待，其他 selector 才在 `0x187d63e30` 调等待函数。不能据此断定特定 SpringBoard 请求命中了哪项 selector。
- 等待函数 `0x187d63e68` 取得 `__LSDatabaseGetSeedingGroup`，`0x187d63e74` 装载 `x1=-1`，`0x187d63e78` 调 stub `0x187ddc5e0`，经 indirect symbol 解析为 `dispatch_group_wait`。这里 `-1` 是 `DISPATCH_TIME_FOREVER`，没有有限超时；函数中未见取消分支。
- `-[LSDatabaseBuilder createAndSeedLocalDatabase:]` 对新建/重建路径设置 in-progress 和 seeded=0，`0x187d43268–0x187d43274` 对 seeding group `dispatch_group_enter`，`0x187d4327c–0x187d432bc` 将 block `0x187d433a4` 异步提交到 builder 的队列。该 block 调重建路径，然后在 `0x187d43454–0x187d4349c` 调 `-[LSDBExecutionContext syncWrite:]`，其 block `0x187d43530–0x187d43544` 调 `setSeedingComplete:`；此同步写返回后才在 `0x187d434c0–0x187d434cc` 执行同一 group 的 `dispatch_group_leave`。`setSeedingComplete:` 的 `0x187d436cc–0x187d43708` 在数据库非 nil 时清 in-progress、设 seeded=1、设置另一状态并保存；数据库 nil 分支跳过这些写入，外层正常返回仍可 leave。已有有效且 seeded 的分支不进入上述异步重建。无证据证明任一 block 在设备运行或正常返回。
- 本次发现的具体无限等待在重建的容器内容扫描：`__LSServer_LSEnumerateAndRegisterAllBundles` 的 block `0x187d0a974` 在 `0x187d0a990` 创建初值 0 的 semaphore，`0x187d0aa20` 发送 `triggerRegistrationForContainerizedContentWithOptions:completion:`，`0x187d0aa2c–0x187d0aa30` 用 `DISPATCH_TIME_FOREVER` 调 `dispatch_semaphore_wait`。completion `0x187d0aa60` 在 error 非 nil 时记录错误并清成功位（`0x187d0aa70–0x187d0aa84`），随后无论有无 error 都在 `0x187d0aa94` signal。若请求返回但 completion 永不调用，这一 worker 将无限等待；若 completion 带错误调用，则此 semaphore 等待可结束，但不代表重建成功。`0x187d0a2f4–0x187d0a328` 将该 block 作为 `performContainerizedContentScan:` 的同步工作执行。调用者自身若在发送方法中卡住则尚未到 semaphore wait；服务端具体失败行为未反汇编，不能把 MI 不可用等同于必不回调。
- 单独的 `-[LSDatabaseBuilder syncWithMI:]` 位于 `0x187d43548`，在 `0x187d435d4` 调 `__LSServer_SyncWithMobileInstallation`（`0x187d0bcc0`）。后者先 enter MI sync group（`0x187d0bcd8–0x187d0bce4`），经 `__LSServer_ExecuteSyncWithQuiescedInstallationActivity`（`0x187d0bda0`）同步调用 block；其 `0x187d0efe4–0x187d0eff4` 先对 installing group 无限 `dispatch_group_wait`，随后才调用传入 block。MI block 在 `0x187d0becc–0x187d0bee0` 尝试 `dlopen` MobileInstallation framework；`dlopen` 失败走 `0x187d0c044–0x187d0c094` 构造错误分支，不直接证明后续服务不可用时的响应。成功时 `0x187d0bf20–0x187d0bf30` 间接调用函数指针；返回 error 非 nil 走 `0x187d0bf3c–0x187d0bf50` 并清成功位。该间接函数的内部、超时及服务不可用时是否返回未分析；函数外层只有同步调用返回后才在 `0x187d0bdac–0x187d0bdb8` leave MI sync group。不可把该单独方法当作已证的 create block 必经路径。

**判断与下一步**：静态代码支持“普通读取等待 seeding，而重建 worker 可在容器注册 completion 上无限等待”的完整候选链，比把 store completion 本身判作等待更具体；但缺设备线程栈/调用记录，无法在 group wait、容器注册 semaphore、installing group、同步写队列或 MI 函数中选定实际卡点。最小下一步是只读区分 lsd worker 的 `0x187d0aa30`、`0x187d0eff4`、`0x187d0bf30` 与读客户端 `0x187d63e78` 的运行时栈或等价信号；若确认容器注册不回调，则需服务按 completion 契约回调（错误也会 signal），再评估重建失败后果。现有证据不支持具体 seed 文件或安全绕过方案；没有修改 Apple 文件、接设备或构建。
