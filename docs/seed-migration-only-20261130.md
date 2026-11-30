# r13 单变量：从 scratch Data seed 删除 migration plist

**主机候选，self-checked；设备写入情况见设备记录。** 基线是 `f50391d63a747910c36effc0d9e8eb37b07e9ec2` 的 r13/rowtag 产物 `out/bootprogress-live-wait-lsd-r13/`，原 boot SHA-256 `b1296b5cd59019dbec3a1cb2fff2278660d51c825b3b2742be12d3fff3fe84ce`。直接重打包冻结产物，不链接当前工作树的代码；保留 presenter skip、原诊断页、等待链和 `boot-progress=2`。未引入 ENUSTOR1、media-id、provider、store、reset 或 nuwa 资产。

## macOS VM 与 APFS 复核

macOS VM 认证成功。第一轮正常读写挂载引入两个 `.fseventsd` 文件；该 seed 拒绝。首次临时停服检查发现 `fseventsd` 尚未退出，未挂载 seed，已恢复服务。最终运行中用 `launchctl bootout` 临时卸载 `system/com.apple.fseventsd` 和 `system/com.apple.metadata.mds`，有界等待至 `pgrep` 确认 FSEvents/Spotlight writer 均不在；编辑完成再确认，随后 `bootstrap` 两个原服务并检查其恢复。未改全局索引偏好、SIP 或 VM 启动配置。

`guest-edit.py` 从精确匹配 r13 实际内嵌成员的 `data.systemgroup-r3.dbr` 展开 raw、克隆，确认目标是 `501:501`、`0644` 普通文件，删除 Data 根下 `mobile/Library/Preferences/com.apple.migration.plist`（运行时路径 `/private/var/mobile/Library/Preferences/com.apple.migration.plist`）。只读挂载原始与重新展开的 DBR，核对内容、权限、属主、flags、inode、链接、时间、ACL、xattr 字节摘要。394 → 393 条；仅该路径消失，无新增条目，仅其父目录 `ctime/mtime/nlink/size` 改变，`.fseventsd` 完全不变。APFS 容器和 Data 卷 `fsck_apfs -n` 均 exit 0；Data 卷 UUID `62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F` 和逻辑尺寸 2,146,996,224 B 不变。

| 文件 | 字节数 | SHA-256 |
| --- | ---: | --- |
| r13 原 seed | 2,211,984 | `2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2` |
| 新 `scratch-data.img` | 2,302,096 | `b6f552e65acd865bf2dc6dc382ac7867f0d6e13679931fecb83a2fcc4202fdc0` |
| 候选 `boot.img` | 169,951,232 | `bd86c7608ff7a564403afc65f39fecb49d486d2fe5c019f40369ca0d81352200` |

新逻辑 raw SHA-256 `39d3e929c4096ee245ae25462ece10692b426578882818ffc86756d821f39c54`。VM 回读收据、清单、fsck 输出和 DBR 仅在 `out/seed-migration-only-20261130-guest-quiet-wait/`。使用官方 `UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241:drivers/DarwinBoot/Test/packed_ramdisk.py`（BSD-2-Clause-Patent）；VM APFS 挂载、回读流程沿用本仓 `docs/seed-systemgroup-r3-20261127.md`，本次补严格 ACL/xattr 和文件清单检查。FAT 解包调用沿用 `f50391d6:scripts/build-enuma-r22-memory-window.py:69–74`，Android 封装复用 r13 的 Mu-Silicium `mkbootimg.py` 调用及其实际 shim/FD/DTB 字节。

nuwa 的参照仅是思路：`nuwa/out/session-seed-20261130/SEED-CHANGE.txt:13–36` 是离线删除，不是运行时删除；`worktree-container-owner-20261128/docs/nuwa-seed-reset-candidate-20261130.md:56–65,102–105` 记载其持久 overlay 依赖 `sheng-data-reset=1`。该文档在 `667494f7` 工作树未提交，未记录实际进度条；进度条是用户报告，不作为 enuma 预期结果。

## 打包与复跑

`out/seed-migration-only-20261130-pass1/` 和 `out/seed-migration-only-20261130-pass2/` 跨目录复建结果一致，两个 `boot.img` 经 `cmp` 字节相同。FAT 成员集合相同，内容唯一差异为 `Payloads/scratch-data.img`；`kernel.macho`、`unixnu.toml`、ADT、trustcache 哈希不变。外层除实际 FAT ramdisk 与 Android image ID 字段外不变。完整哈希与命令在各自 `result.json`、`commands.json`。

常规 reviewer 核对 APFS 清单例外与 FAT 比对；verifier 用同一已核验 seed 独立重包（重新编辑 APFS 会产生新的时间/事务元数据，不是镜像字节复建）：

```sh
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/seed-migration-only-20261130/build.py
a=out/seed-migration-only-verifier-a
z=out/seed-migration-only-verifier-b
"$p" -B "$b" "$a"
"$p" -B "$b" "$z" --pass2 "$a"
cmp "$a/boot.img" "$z/boot.img"
cd ../../UniXNU
"$p" -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

构建时仅主机 `self-checked`，未接设备、刷写或重启；未验证迁移执行、进度条或持久 Data。

## 最终审验

主控提供的审验对象为提交 `7c911d1a48e40f6fad693c56d2d9c6ec216c7129`
及上述候选镜像：

- `reviewer` `ses_dd4e92ba3ffeG9KUZAoctATgvq` **PASS**：FAT 唯一
  内容变化为 `Payloads/scratch-data.img`；seed 394 → 393 仅删除
  `com.apple.migration.plist`，`.fseventsd` 和 Data UUID 不变，fsck
  通过；未混入持久 Data、ENUSTOR1、reset 或 media probe。
- `verifier` `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：两目录
  `boot.img` 均为上述大小和哈希，只有 seed 成员变化，记录检查
  48 区域；APFS 编辑本体为 VM 一次性记录，未独立重跑。

以上为主控提供的普通 reviewer 与 verifier 结论，登记者未复跑审查、
构建或 APFS 编辑；未提供 deep_reviewer 结论。写前授权及设备动作见
`docs/seed-migration-only-device-20261130.md`。
