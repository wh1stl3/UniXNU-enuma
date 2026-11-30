# r13 scratch Data：仅补 LaunchServices 相关父目录

状态：**主机候选已构建，self-checked；未独立复验或上机。**
本轮没有连接设备、刷写或启动。

## 范围与依据

以 r13 原 scratch Data r3 为基线，仅补以下空目录，均为 `501:501 0755`；
`0755` 对齐 r3 的同级 `mobile/Library/Preferences`。路径相对于
`/private/var`：

| 新目录 | 依据 |
| --- | --- |
| `mobile/Library/MobileInstallation` | 主控提供的 21H461 静态分析：`LSDatabaseBuilder syncWithMI:` 调用 `__LSServer_SyncWithMobileInstallation`，MobileInstallation 是重建链依赖；r3 清单缺此目录。 |
| `mobile/Library/FrontBoard` | 主控报告 r3 缺少 FrontBoard 及其 `applicationState.db`；仅建父目录，不假定数据库内容或已证明依赖。 |

`/private/var/installd`、`/private/var/db/lsd` 和容器父目录已经存在，
虽为空但不修改；不预置随机 UUID、`csstore`、`applicationState.db`、
`UninstalledApplications.plist` 或其他文件。主控提供的静态分析另指出，
数据库缺失或未 seeded 时会投递重建，空库可回错误对象而非必然卡住；
seeding 未完成可无限等待。数据库路径经运行时 MCM 解析，不能以手造 UUID
目录替代。以上静态分析来自委派简报，本轮未独立重做。

## VM 结果及此前阻塞

macOS 15.8.3 (24H241) 通过密码 SSH 登录，r3 packed 和官方 packer 的哈希
分别匹配既有 pin `2cf7601d…281d6635e2`、`2291ff80…dd2a3b3`。
VM 使用本仓 `candidates/seed-migration-only-20261130/guest-edit.py` 的
只读清单、挂载、writer 抑制/恢复及回读流程，以及
`UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241` 的
`drivers/DarwinBoot/Test/packed_ramdisk.py`（BSD-2-Clause-Patent）。
脚本退出 0，记录 writer 已卸载且已恢复；完整回读收据报告 `ok=true`、
394→396 项，恰好增加上述两目录，无移除，原有条目只有父目录
`ctime/mtime/nlink/size` 变化；`fsck_apfs -n` 命令退出 0。
以上为 VM 端脚本及其收据的结果；当时主机尚未复核镜像和完整清单。

| 字段 | r3 pin | VM 收据中候选值 |
| --- | --- | --- |
| packed 字节数 | 2,211,984 | 2,302,096 |
| packed SHA-256 | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` | `3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5` |
| logical 字节数 | 2,146,996,224 | 2,146,996,224 |
| logical SHA-256 | `ccfc5443632457621f99c5149c33ebdbf74a5aaf9645d70c494cba21eeb76b45` | `396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67` |

新 packed/logical 摘要均不同，故 `offline_seed.py` 对 r3 的
`Roles=[]` 例外 pin **不适用**；不能据此放宽角色门禁。

此前收据已传回 `out/seed-ls-directories-20261201-guest/report.json`。
多个远程文件一次 `scp` 仅传回第一项，之后 `sshpass` 返回 exit 5
（密码认证失败）；按本轮指示未重试密码。其余 VM 产物仍在
`/Users/wh1stl3/seed/ls-dirs-20261201/`，包括 DBR、展开镜像、清单和
fsck 输出；当时尚未在主机计算 DBR 哈希或运行 packer readback。
当时 `build.py` 尚未运行；下节记录后续结果。

后续传输尝试：小文件 `scp` 的 `before.json` 连续 20 秒均为 0 字节，
且 `scp` 仍在运行；按授权终止。单连接 tar 流在 40 秒后超时并终止；
逐文件 SSH `cat` 传回 `report.json` 689 B，但 `before.json` 在 30 秒
后超时，按要求停止，没有重试。当时 DBR 未传回、主机哈希和构建未运行。
主机侧 `packed_ramdisk.inspect()` 可解析 DBR 并计算 logical 摘要，
不需 macOS 或传输展开镜像。

## HTTP 传输及主机重包

原目录 `ls` exit 0、580 ms；VM 原 DBR `dd` 至 `/dev/null` exit 0、
602 ms（传输 2,302,096 B），`/tmp/seedxfer` 的副本 `dd` exit 0、
588 ms。此结果证明这两次 VM 侧读取未卡住，未证明所有 SSH 通道的故障机制。
VM 本机 HTTP 读取 exit 0、671 ms；Windows 主机 curl 获取 DBR exit 0、
129 ms，另四个清单/收据文件分别 exit 0。VM 上临时 HTTP 服务已终止，
`lsof` 对 8899 的监听检查 exit 1、无监听项；原 VM 文件未修改。

主机 `out/seed-ls-directories-20261201-http/scratch-data.img` 实测
2,302,096 B，SHA-256 `3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5`。
打包器通过官方 `packed_ramdisk.inspect()` 校验 logical 2,146,996,224 B、
SHA-256 `396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67`；
同时核对 VM 清单差异、目录属主权限及 `fsck` 收据。无需生成或传输 raw。

r13 `f50391d63a747910c36effc0d9e8eb37b07e9ec2` 启动输入仅替换
`Payloads/scratch-data.img`；FAT 成员集合不变，kernel、ADT、trustcache
及 `unixnu.toml` 内容不变。`out/seed-ls-a/boot.img` 和
`out/seed-ls-b/boot.img` 均为 169,951,232 B，SHA-256
`330d4cfc3cc5d143e85be5e328f383500d585cc8fb86c01dde6289192a0b8b58`，
`cmp` exit 0；payload SHA-256
`4a5ddd3b78f0f9e5aa91977317322cae3ee8de44215623cd92ff073bc67b2435`。
两次构建的命令和完整成员哈希在各自的 `commands.json` 和 `result.json`。

```sh
python3.11 -B candidates/seed-ls-directories-20261201/build.py out/seed-ls-a --guest out/seed-ls-directories-20261201-http
python3.11 -B candidates/seed-ls-directories-20261201/build.py out/seed-ls-b --guest out/seed-ls-directories-20261201-http --pass2 out/seed-ls-a
cmp out/seed-ls-a/boot.img out/seed-ls-b/boot.img
```

基座 HEAD 保持 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`；
构建前后其 origin HEAD 均为 `47657585ad2b357de7d544e7bd94057d0cef6c13`。
独立 verifier 仍需用新输出目录复跑以上构建和比较。

## 实验判据

若将来经另行授权运行后等待消失，只能支持路径缺失是相关因素，不能单凭
一次运行证明根因。若仍卡住，文件内容、MCM 或其他运行时依赖仍待调查，
不能直接证明必需预置特定文件。临时 scratch Data 不证明持久化。
