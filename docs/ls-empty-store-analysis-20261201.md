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
