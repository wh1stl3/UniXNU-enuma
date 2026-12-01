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
