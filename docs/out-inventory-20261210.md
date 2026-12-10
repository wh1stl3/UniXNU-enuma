# UniXNU-enuma/out/ 盘点清单（2026-12-10）

只读盘点，未删除、移动或重命名任何文件。扫描过程中遇到符号链接（顶层 `out/current -> .suite-ypm33lq2` 及内部符号链接），已按约束跳过、不跟随、不删除。

## 汇总（2026-12-10 第二波收窄白名单口径，与 `scripts/clean-out.ps1` 同一套计算）

政策已收窄为**最小构建链白名单**（仅 `profiles/enuma/` 与 `buildkit/bk/` 为当前构建链；固定缓存已迁至 `enuma/.bk-cache`，不再保留 `out/*/.bk-cache`；第一波清理后实扫）：

- 当前扫描顶层条目：297 项（含符号链接 `out/current` 1 项），总大小 **241.713 GB**
- **白名单保留（WHITELIST KEEP）**：**2 项**，**0.046 GB**
  - **R1（`profiles/enuma/` + `buildkit/bk/` 精确 `out/<name>` 引用）** + **R2（`profile.json` `external-input`/节点输入）** + **R3（用户明示保留 `production-os-trust-20261113`）**：
    - `out/apple-inputs`（**0.045 GB**，`R2:profile.json:3085 external-input`；`R1:profiles/enuma/profile.json:3085`、`prelink.py`、`real-bindings.py`、`package.py`）
    - `out/production-os-trust-20261113`（**0.001 GB**，`R3:user-explicit-keep`；`R1:profiles/enuma/profile.json:3669`）
  - **R4（活跃构建目录：mtime < 6h 且 `launcher.pid` 进程存活）**：0 项（已停止的 `enuma-bootimg-clock-20261210-r1`、`enuma-bootimg-safe-dir-20261210-r1`、`enuma-verified-root-20261210-r1` 及 `cache-reuse-verify-*` 不再保留）
  - **R5（旧 `.bk-cache` 保留）**：已移除（缓存已迁至 `D:/Code/PortingiOS/enuma/.bk-cache`，`out/*/.bk-cache` 随顶层目录释放）
- **符号链接（跳过不跟随不删）**：1 项（`out/current -> .suite-ypm33lq2`）
- **CLAIM-PROTECTED（规则保留；明示解除后用 `-IncludeClaimProtected` 删除）**：**144 项**，**115.957 GB**（原 104 项 72.974 GB + 40 项原被旧 R1/R5 遮蔽而现显露的 `.claimed` 匹配项）
- **将删除（TO DELETE，默认待清理）**：**150 项**，**125.710 GB**
  - 其中 `enuma-*`：7 项，**3.111 GB**
  - 其中非 `enuma-*`：143 项，**122.599 GB**
- **加上 `-IncludeClaimProtected` 后总可删**：**294 项**，**241.667 GB**（`enuma-*`：12 项 **8.986 GB**；非 `enuma-*`：282 项 **232.681 GB**）
- 执行守卫：`scripts/clean-out.ps1` 默认 dry-run；须同时传入 `-Apply -IHaveReadTheInventory` 才执行删除，每项删除前校验绝对路径父目录为 `UniXNU-enuma\out`、非符号链接且 `launcher.pid` 进程非存活；真删优先 `cmd /c rmdir /s /q`（超长路径回退 `robocopy` 空目录镜像清空或 `\\?\` 删除）。

> 注：下表「`.bk-cache` 位置与合计大小」及「全量清单」为第一波删除前的基线快照（790 项 / 448.434 GB），部分条目已在第一波中删除。

## CLAIM-PROTECTED 清单

对应 `D:/Code/PortingiOS/enuma/.cache/*.claimed`（共 4 个 claim 文件）：

| 目录名 | 大小 | 对应 Claim | 说明 |
| --- | --- | --- | --- |
| crash-observe-20261127-r1 | 1.169 GB | `enuma/.cache/crash-observe-r1-flash-20261127.claimed` | 同时为 KEEP-EVIDENCE |
| crash-observe-probe2-20261127-r1 | 1.014 GB | `enuma/.cache/crash-observe-probe2-r1-flash-20261127.claimed` | 同时为 KEEP-EVIDENCE |
| keystore-restore-20261127-r1 | 1.445 GB | `enuma/.cache/keystore-restore-r1-flash-20261127.claimed` | 同时为 KEEP-EVIDENCE |
| crash-observe-20261127-r2 | 1007.6 MB | `enuma/.cache/crash-observe-r3-flash-20261127.claimed` | 同时为 KEEP-EVIDENCE；claim 内容指向 `out/crash-observe-20261127-r2/boot.img` |

注：2026-12-10 复核已保守匹配 `UniXNU-enuma/.cache/*.claimed`（82 个顶层 + 4 个隔离）与 `enuma/.cache/*.claimed`（4 个），将 72 项原 `DELETABLE`（49.875 GB）转为 `CLAIM-PROTECTED`，并将其中 5 个 `out\enuma-*` 目录（`enuma-data-store-first-install-20261201-{on1,on2,reset2}`、`enuma-data-lock-20261201-{on1,on2}`）移入 `scripts/clean-out.ps1` 的 `$ClaimProtected` 列表；`crash-observe-20261127-r2` 亦补充 `CLAIM-PROTECTED` 标记。无对应 `out/` 目录的 `.claimed`（如 `ufs-launchd-cache-r2-20261119.claimed`、`ufs-launchd-cache-r3-20261119.claimed`、`twrp-gpt-slot-b-20261130.claimed`、`live-roster-r14-20261130.claimed`、`ufs-store-maint-panel-boot-b-20261130-attempt1.claimed` 等）按实不编造目录。

## `.bk-cache` 位置与合计大小

共 17 处，合计 **7.619 GB**（8180655436 B）：

| 路径 | 大小 (MB) | 文件数 |
| --- | --- | --- |
| `out\bk-correct-entry-20261209-r1\.bk-cache` | 1967.68 MB | 10447 |
| `out\arkv-node-apple-inputs-foreground-20261209-r1\.bk-cache` | 713.68 MB | 10362 |
| `out\arkv-node-two-pass-20261208\.bk-cache` | 674.99 MB | 10387 |
| `out\enuma-verified-root-20261210-r1\.bk-cache` | 635.73 MB | 10351 |
| `out\enuma-libc-version-20261210-r1\.bk-cache` | 635.73 MB | 10351 |
| `out\arkv-verified-root-node-20261208-bVI3tEyd\.bk-cache` | 620.58 MB | 10239 |
| `out\bk-definition-cached-20261204-r1\.bk-cache` | 528.73 MB | 7 |
| `out\bk-final-enuma-20261204-r1\.bk-cache` | 528.72 MB | 7 |
| `out\arkv-node-macho-link-20261209-r1\.bk-cache` | 508.43 MB | 10231 |
| `out\bk-tree-pins-20261209-r1\.bk-cache` | 320.39 MB | 45 |
| `out\enuma-stage2-full-20261207\.bk-cache` | 222.12 MB | 87 |
| `out\enuma-bootimg-clock-20261210-r1\.bk-cache` | 205.95 MB | 8263 |
| `out\enuma-bootimg-safe-dir-20261210-r1\.bk-cache` | 106.53 MB | 6847 |
| `out\bk-definition-all-sources-20261203-r1\.bk-cache` | 66.62 MB | 3 |
| `out\arkv-direct-libs-node-20261207-xJURKtfH\.bk-cache` | 65.81 MB | 13 |
| `out\bk-definition-offline-20261203-r1\.bk-cache` | 0 MB | 0 |
| `out\bk-definition-20261203\.bk-cache` | 0 MB | 0 |

## 全量清单（按大小降序）

| 目录名 | 大小 | 文件数 | 最新 mtime | 分类标记 | 分类依据 |
| --- | --- | --- | --- | --- | --- |
| userdata-prepare-20261112-b | 25.682 GB | 13 | 2026-12-01 10:10:42 | KEEP-EVIDENCE | porting.toml:715; README.md:104; docs/build-space-preview-20261202.md:33 |
| bk-correct-entry-20261209-r1 | 7 GB | 143894 | 2026-12-09 19:58:43 | KEEP-EVIDENCE, CACHE | porting.toml:14 ; .bk-cache (1967.68 MB) |
| userdata-clean-20261112 | 5.661 GB | 8 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | porting.toml:594; docs/backboardd-dependency-strings-20261123.md:9; docs/backboardd-offline-20261123.md:7 |
| data-seed-macos-20261119 | 4.001 GB | 4 | 2026-11-24 22:40:35 | KEEP-EVIDENCE | porting.toml:717; docs/build-space-preview-20261202.md:35; docs/data-mount-flags-20261123.md:44 |
| bk-definition-cached-20261204-r1 | 3.857 GB | 26426 | 2026-12-04 21:15:51 | KEEP-EVIDENCE, CACHE | docs/live-migration-plan-20261202.md:1135 ; .bk-cache (528.73 MB) |
| bk-tree-pins-20261209-r1 | 3.808 GB | 143571 | 2026-12-09 15:42:54 | CACHE | .bk-cache (320.39 MB) |
| ls-empty-analysis-20261201 | 3.714 GB | 55 | 2026-12-01 14:00:56 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:36; docs/ls-empty-store-analysis-20261201.md:28 |
| bk-final-enuma-20261204-r1 | 3.441 GB | 26016 | 2026-12-05 02:15:27 | KEEP-EVIDENCE, CACHE | docs/live-migration-plan-20261202.md:1182 ; .bk-cache (528.72 MB) |
| arkv-node-apple-inputs-foreground-20261209-r1 | 3.256 GB | 133020 | 2026-12-09 04:36:30 | CACHE | .bk-cache (713.68 MB) |
| bk-definition-all-sources-20261203-r1 | 2.63 GB | 51346 | 2026-12-03 18:32:00 | KEEP-EVIDENCE, CACHE | docs/buildkit-definition-blocker-20261203.md:101; docs/live-migration-plan-20261202.md:762 ; .bk-cache (66.62 MB) |
| ufs-sm8250-seedfix-20261124-r66 | 2.47 GB | 9 | 2026-11-24 22:45:08 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:37; docs/enuma-r66-ipc-20261125.md:18; docs/ls-empty-store-analysis-20261201.md:28 |
| data-seed-systemgroup-r3-20261127 | 2.002 GB | 13 | 2026-11-27 12:31:50 | KEEP-INPUT, KEEP-EVIDENCE | profiles/enuma/profile.json:1294 ; porting.toml:720; docs/build-space-preview-20261202.md:38; docs/live-migration-plan-20261202.md:465 |
| data-seed-systemgroup-r2-20261127 | 2.002 GB | 13 | 2026-11-27 10:49:05 | KEEP-EVIDENCE | porting.toml:719; docs/build-space-preview-20261202.md:39; docs/ls-empty-store-analysis-20261201.md:30 |
| data-seed-systemgroup-20261127 | 2.001 GB | 14 | 2026-11-27 10:22:27 | KEEP-EVIDENCE | porting.toml:718; docs/build-space-preview-20261202.md:40; docs/ls-empty-store-analysis-20261201.md:30 |
| arkv-ordered-pinned-20261207-lc9dVDmp | 1.858 GB | 81876 | 2026-12-07 11:09:18 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:486 |
| _superseded | 1.779 GB | 224 | 2026-11-24 01:07:19 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:41; docs/enuma-r62-smpobs-host-20261124.md:29 |
| bk-definition-live-20261204-r1 | 1.747 GB | 26414 | 2026-12-04 16:38:24 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:980 |
| ufs-prepublish-rollback-20261114-r1 | 1.664 GB | 26026 | 2026-11-14 13:03:11 | KEEP-EVIDENCE | porting.toml:448; docs/build-space-preview-20261202.md:42; docs/disk-cleanup-review-20261123.md:86 |
| bootprogress-lsw-20261201-verify-a | 1.647 GB | 202 | 2026-12-01 15:00:14 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:44 |
| bootprogress-live-wait-lsd-roster-20261130-g | 1.647 GB | 201 | 2026-11-30 23:08:43 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:45 |
| bootprogress-live-wait-lsd-roster-verifier-a | 1.647 GB | 201 | 2026-11-30 23:26:25 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:47 |
| bootprogress-live-wait-lsd-roster-20261130-i | 1.647 GB | 201 | 2026-11-30 23:12:17 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:46 |
| bootprogress-live-wait-lsd-roster-20261130-e | 1.647 GB | 201 | 2026-11-30 23:05:27 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:48 |
| bootprogress-live-wait-lsd-roster-20261130-h | 1.647 GB | 200 | 2026-11-30 23:08:07 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:49 |
| bootprogress-live-wait-lsd-roster-verifier-b | 1.647 GB | 200 | 2026-11-30 23:25:22 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:51 |
| bootprogress-live-wait-lsd-roster-20261130-j | 1.647 GB | 200 | 2026-11-30 23:11:55 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:50 |
| bootprogress-live-wait-lsd-roster-20261130-f | 1.647 GB | 200 | 2026-11-30 23:04:45 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:52 |
| bootprogress-live-wait-lsd-r13-verify-a | 1.646 GB | 201 | 2026-11-29 22:28:59 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:113 |
| bootprogress-lsw-exact-20261201-d | 1.646 GB | 200 | 2026-12-01 15:09:38 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:35 |
| bootprogress-lsw-exact-20261201-c | 1.646 GB | 200 | 2026-12-01 15:08:50 | KEEP-INPUT, KEEP-EVIDENCE | profiles/enuma/profile.json:45 ; porting.toml:1695; docs/archives-generated-rebuild-20261202.md:31; docs/bootprogress-live-banner-20261128.md:34 |
| bootprogress-lsw-exact-20261201-b | 1.646 GB | 200 | 2026-12-01 15:04:51 | DELETABLE | unreferenced |
| bootprogress-live-wait-lsd-r12-rowtag-verify-a | 1.646 GB | 201 | 2026-11-29 19:48:47 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-live-wait-lsd-r12-rowtag-boot-b-20261129-da1d72c04b7a4b8a8685e060bc389e0d.claimed |
| bootprogress-live-wait-lsd-r13 | 1.646 GB | 201 | 2026-11-29 22:20:04 | KEEP-EVIDENCE | porting.toml:1711; docs/bootprogress-live-banner-20261128.md:94; docs/build-space-preview-20261202.md:72 |
| bootprogress-lsw-20261201-f | 1.646 GB | 200 | 2026-12-01 14:53:22 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:46 |
| bootprogress-lsw-20261201-e | 1.646 GB | 200 | 2026-12-01 14:51:42 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:45 |
| bootprogress-live-wait-lsd-r13-verify-b | 1.646 GB | 200 | 2026-11-29 22:28:14 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:114 |
| bootprogress-live-wait-lsd-r13-cross | 1.646 GB | 200 | 2026-11-29 22:18:50 | KEEP-EVIDENCE | porting.toml:1711; docs/bootprogress-live-banner-20261128.md:95 |
| bootprogress-live-wait-lsd-r12-verify-a | 1.646 GB | 201 | 2026-11-29 19:41:10 | DELETABLE | unreferenced |
| bootprogress-live-wait-lsd-r12-rowtag | 1.646 GB | 200 | 2026-11-29 19:44:30 | KEEP-EVIDENCE | porting.toml:1730; docs/bootprogress-live-banner-20261128.md:152; docs/bootprogress-live-wait-device-20261129.md:481 |
| bootprogress-live-wait-lsd-r12-final | 1.646 GB | 200 | 2026-11-29 19:36:06 | KEEP-EVIDENCE | porting.toml:1729; docs/bootprogress-live-banner-20261128.md:193 |
| bootprogress-live-wait-lsd-r12 | 1.646 GB | 200 | 2026-11-29 19:33:07 | DELETABLE | unreferenced |
| bootprogress-live-wait-owner-r11-verify-a | 1.646 GB | 201 | 2026-11-29 18:30:40 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:250 |
| bootprogress-live-wait-owner-r11 | 1.646 GB | 201 | 2026-11-29 18:23:57 | KEEP-EVIDENCE | porting.toml:1749; docs/bootprogress-live-banner-20261128.md:226; docs/bootprogress-live-wait-device-20261129.md:368 |
| bootprogress-live-wait-owner-r10-verify-a | 1.646 GB | 195 | 2026-11-29 11:54:11 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:323 |
| bootprogress-live-wait-owner-r10-tagged | 1.646 GB | 194 | 2026-11-29 11:49:33 | KEEP-EVIDENCE | porting.toml:1763; docs/bootprogress-live-banner-20261128.md:308; docs/bootprogress-live-wait-device-20261129.md:270 |
| bootprogress-live-wait-owner-r10 | 1.646 GB | 194 | 2026-11-29 11:45:52 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-live-wait-owner-r10-boot-b-20261129-3d78f04bb17142b9a19a1969436f5e41.claimed |
| bootprogress-live-wait-owner-r9-verify-a | 1.646 GB | 195 | 2026-11-29 11:00:34 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:412 |
| bootprogress-live-wait-owner-r9-cross | 1.646 GB | 195 | 2026-11-29 10:56:12 | KEEP-EVIDENCE | porting.toml:1777; docs/bootprogress-live-banner-20261128.md:395 |
| bootprogress-live-wait-owner-r9 | 1.646 GB | 194 | 2026-11-29 10:55:45 | KEEP-EVIDENCE | porting.toml:1777; docs/bootprogress-live-banner-20261128.md:394; docs/bootprogress-live-wait-device-20261129.md:176 |
| bootprogress-live-wait-verifier-r8 | 1.645 GB | 187 | 2026-11-29 02:57:36 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-live-wait-r8-boot-b-20261129-df901ae9ebb74224be9795c61fc2645d.claimed |
| bootprogress-live-wait-cross-path-r8 | 1.645 GB | 186 | 2026-11-29 02:54:07 | KEEP-EVIDENCE | porting.toml:1791; docs/bootprogress-live-banner-20261128.md:538 |
| bootprogress-live-wait-cross-path-r7 | 1.645 GB | 186 | 2026-11-29 02:51:00 | DELETABLE | unreferenced |
| bootprogress-live-wait-20261129-r5 | 1.644 GB | 182 | 2026-11-29 02:43:53 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:550 |
| bootprogress-live-wait-verifier | 1.644 GB | 182 | 2026-11-29 02:44:18 | DELETABLE | unreferenced |
| bootprogress-live-banner-20261128-r8 | 1.644 GB | 165 | 2026-11-28 21:15:49 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:700 |
| bootprogress-live-banner-r8-verify | 1.644 GB | 165 | 2026-11-28 21:22:58 | DELETABLE | unreferenced |
| bootprogress-live-banner-20261128-r7 | 1.644 GB | 159 | 2026-11-28 21:10:21 | DELETABLE | unreferenced |
| bootprogress-live-banner-20261128-r5 | 1.644 GB | 152 | 2026-11-28 20:47:18 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-r5-flash-20261126.claimed |
| bootprogress-live-banner-verify | 1.644 GB | 151 | 2026-11-28 20:52:46 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:785 |
| verify-prepublish-fullbuild-20261114 | 1.636 GB | 25570 | 2026-11-14 13:25:27 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:43 |
| arkv-verified-root-node-20261208-bVI3tEyd | 1.583 GB | 23724 | 2026-12-08 18:13:08 | KEEP-EVIDENCE, CACHE | docs/live-migration-plan-20261202.md:451 ; .bk-cache (620.58 MB) |
| ufs-sm8250-policy-20261116-r1 | 1.522 GB | 246 | 2026-11-17 01:59:51 | KEEP-EVIDENCE | docs/data-store-2gib-analysis.md:5; docs/disk-cleanup-review-20261123.md:89; docs/payload-shrink-plan.md:5 |
| ufs-sm8250-startroot-mode0-20261118-r1 | 1.499 GB | 861 | 2026-11-18 11:38:32 | KEEP-EVIDENCE | porting.toml:594; README.md:106; docs/build-inputs-triage-20261202.md:100 |
| ufs-sm8250-launchd-data-20261119-r1 | 1.46 GB | 522 | 2026-11-25 22:05:14 | KEEP-INPUT, KEEP-EVIDENCE | profiles/enuma/profile.json:40 ; porting.toml:660; README.md:96; docs/build-inputs-triage-20261202.md:84 |
| keystore-restore-20261127-r1 | 1.445 GB | 68 | 2026-11-27 22:08:01 | KEEP-EVIDENCE, CLAIM-PROTECTED | porting.toml:1451; docs/keystore-panel-20261127.md:16; docs/keystore-restore-20261127.md:61 ; enuma/.cache/keystore-restore-r1-flash-20261127.claimed |
| arkv-node-two-pass-20261208 | 1.381 GB | 59323 | 2026-12-08 18:04:28 | KEEP-EVIDENCE, CACHE | porting.toml:91 ; .bk-cache (674.99 MB) |
| ufs-sm8250-launchd-cache-20261119-r1 | 1.366 GB | 509 | 2026-11-19 00:20:47 | KEEP-EVIDENCE | docs/archives-generated-rebuild-20261202.md:11; docs/disk-cleanup-review-20261123.md:168; docs/retained-link-audit-20261124.md:666 |
| live-fullbuild-20261203-r2 | 1.361 GB | 26415 | 2026-12-03 07:18:49 | KEEP-EVIDENCE | docs/live-fullbuild-20261203.md:131; docs/live-observation-20261203.md:18; docs/ufs-store-duplicate-20261203.md:12 |
| once-panel-20261128-r1 | 1.309 GB | 120 | 2026-11-28 01:29:58 | KEEP-EVIDENCE | porting.toml:1555; docs/live-migration-plan-20261202.md:292; docs/once-panel-20261128.md:52 |
| once-panel-verify | 1.309 GB | 120 | 2026-11-28 01:34:46 | KEEP-EVIDENCE | docs/once-panel-20261128.md:117 |
| once-panel-migration-20261201-selfcheck | 1.309 GB | 118 | 2026-12-01 23:36:04 | DELETABLE | unreferenced |
| vfy-once-panel-20261201 | 1.309 GB | 118 | 2026-12-01 23:42:30 | DELETABLE | unreferenced |
| bb-kdebug-trace-20261128-r1 | 1.297 GB | 109 | 2026-12-01 23:32:59 | KEEP-EVIDENCE | porting.toml:1625; docs/bb-kdebug-trace-20261128.md:65; docs/bb-kdebug-trace-device-20261128.md:9 |
| bb-kdebug-trace-verify-20261128 | 1.297 GB | 108 | 2026-11-28 17:25:07 | DELETABLE | unreferenced |
| bb-kdebug-trace-verify | 1.297 GB | 108 | 2026-11-28 17:45:00 | KEEP-EVIDENCE | docs/bb-kdebug-trace-20261128.md:122 |
| bb-kdebug-20261128-r1 | 1.295 GB | 101 | 2026-11-28 16:32:37 | KEEP-EVIDENCE | docs/bb-kdebug-20261128.md:50 |
| ustack-symbolize-verify-20261128 | 1.294 GB | 99 | 2026-11-28 16:19:17 | DELETABLE | unreferenced |
| ustack-symbolize-20261128-r1 | 1.294 GB | 101 | 2026-11-28 16:10:33 | KEEP-EVIDENCE | porting.toml:1569; docs/bb-kdebug-trace-20261128.md:12; docs/live-migration-plan-20261202.md:290 |
| ustack-once-20261128-r1 | 1.291 GB | 68 | 2026-11-28 00:31:30 | KEEP-EVIDENCE | porting.toml:1541; docs/once-panel-20261128.md:10; docs/ustack-once-20261128.md:54 |
| bootprogress-live-banner-20261128-r4 | 1.288 GB | 96 | 2026-11-28 20:41:11 | DELETABLE | unreferenced |
| live-observation-20261203 | 1.259 GB | 26414 | 2026-12-03 18:36:13 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:711; docs/live-observation-20261203.md:18 |
| ufs-sm8250-launchd-display-20261119-r1 | 1.228 GB | 515 | 2026-11-19 23:52:19 | KEEP-EVIDENCE | README.md:98; docs/disk-cleanup-review-20261123.md:88; docs/reproducible-build-20261124.md:36 |
| data-arkv-rebuild-20261201-on1 | 1.178 GB | 225 | 2026-12-01 21:55:26 | KEEP-EVIDENCE | porting.toml:14; docs/live-fullbuild-20261203.md:59; docs/live-migration-plan-20261202.md:7 |
| data-arkv-rebuild-20261201-on2 | 1.178 GB | 225 | 2026-12-01 21:56:23 | DELETABLE | unreferenced |
| data-arkv-pc-20261201-pass1 | 1.178 GB | 225 | 2026-12-01 21:48:02 | DELETABLE | unreferenced |
| verify-data-arkv-on2 | 1.178 GB | 225 | 2026-12-01 22:03:16 | DELETABLE | unreferenced |
| verify-data-arkv-on1 | 1.178 GB | 225 | 2026-12-01 22:02:23 | DELETABLE | unreferenced |
| data-arkv-check-20261201-on1 | 1.177 GB | 223 | 2026-12-01 21:45:21 | DELETABLE | unreferenced |
| enuma-pc-20261201-r3-on1 | 1.177 GB | 218 | 2026-12-01 21:37:37 | KEEP-EVIDENCE | docs/enuma-data-store-20261201.md:195 |
| enuma-pc-20261201-r3-on2 | 1.177 GB | 218 | 2026-12-01 21:38:46 | DELETABLE | unreferenced |
| data-arkv-rebuild-20261201-off | 1.175 GB | 183 | 2026-12-01 21:54:25 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:88 |
| data-arkv-pc-20261201-off | 1.175 GB | 183 | 2026-12-01 21:47:07 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:87 |
| verify-data-arkv-off | 1.175 GB | 183 | 2026-12-01 22:01:24 | DELETABLE | unreferenced |
| enuma-data-store-first-install-20261201-reset1 | 1.175 GB | 196 | 2026-12-01 18:58:35 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:686 |
| enuma-data-store-first-install-20261201-reset2 | 1.175 GB | 196 | 2026-12-01 18:59:22 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-first-install-20261201.claimed |
| enuma-data-store-first-install-20261201-on1 | 1.175 GB | 196 | 2026-12-01 18:56:58 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-first-install-20261201.claimed |
| enuma-data-store-first-install-20261201-on2 | 1.175 GB | 196 | 2026-12-01 18:57:47 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-first-install-20261201.claimed |
| verify-data-store-first-install-reset2 | 1.175 GB | 196 | 2026-12-01 19:08:34 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-first-install-20261201.claimed |
| verify-data-store-first-install-reset1 | 1.175 GB | 196 | 2026-12-01 19:07:46 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-first-install-20261201.claimed |
| verify-data-store-first-install-on1 | 1.175 GB | 196 | 2026-12-01 19:06:09 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-first-install-20261201.claimed |
| verify-data-store-first-install-on2 | 1.175 GB | 196 | 2026-12-01 19:06:57 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-first-install-20261201.claimed |
| verify-data-store-live-20261201-v-on2 | 1.175 GB | 195 | 2026-12-01 18:47:32 | DELETABLE | unreferenced |
| verify-data-store-live-20261201-v-on1 | 1.175 GB | 195 | 2026-12-01 18:46:38 | DELETABLE | unreferenced |
| enuma-data-store-live-20261201-pass1 | 1.175 GB | 195 | 2026-12-01 18:36:07 | DELETABLE | unreferenced |
| enuma-data-store-live-20261201-pass2 | 1.175 GB | 195 | 2026-12-01 18:37:13 | DELETABLE | unreferenced |
| enuma-data-store-first-install-20261201-off | 1.174 GB | 181 | 2026-12-01 18:56:09 | KEEP-EVIDENCE | docs/enuma-data-store-20261201.md:213 |
| verify-data-store-live-20261201-v-off | 1.174 GB | 181 | 2026-12-01 18:45:39 | DELETABLE | unreferenced |
| verify-data-store-first-install-off | 1.174 GB | 181 | 2026-12-01 19:05:23 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-first-install-20261201.claimed |
| enuma-data-store-live-20261201-off | 1.174 GB | 181 | 2026-12-01 18:37:12 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:92 |
| enuma-pc-20261201-off | 1.174 GB | 181 | 2026-12-01 21:34:59 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:95; docs/enuma-data-store-20261201.md:194 |
| bootprogress-live-wait-lsd-roster-20261130-c | 1.173 GB | 131 | 2026-11-30 23:00:22 | DELETABLE | unreferenced |
| bootprogress-live-wait-lsd-roster-20261130-b | 1.173 GB | 131 | 2026-11-30 22:58:34 | DELETABLE | unreferenced |
| bootprogress-live-wait-lsd-roster-20261130-a | 1.173 GB | 131 | 2026-11-30 22:56:02 | DELETABLE | unreferenced |
| bootprogress-lsw-20261201-verify-b | 1.173 GB | 138 | 2026-12-01 15:00:00 | DELETABLE | unreferenced |
| bootprogress-lsw-20261201-d | 1.173 GB | 131 | 2026-12-01 14:48:59 | DELETABLE | unreferenced |
| bootprogress-lsw-20261201-b | 1.173 GB | 131 | 2026-12-01 14:47:03 | DELETABLE | unreferenced |
| bootprogress-live-wait-lsd-r12-rowtag-cross | 1.173 GB | 132 | 2026-11-29 19:44:44 | KEEP-EVIDENCE | porting.toml:1730; docs/bootprogress-live-banner-20261128.md:153 |
| bootprogress-live-wait-lsd-r12-final-cross | 1.173 GB | 132 | 2026-11-29 19:37:00 | KEEP-EVIDENCE | porting.toml:1729; docs/bootprogress-live-banner-20261128.md:194 |
| bootprogress-live-wait-lsd-r12-rowtag-verify-b | 1.173 GB | 131 | 2026-11-29 19:47:34 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-live-wait-lsd-r12-rowtag-boot-b-20261129-da1d72c04b7a4b8a8685e060bc389e0d.claimed |
| bootprogress-live-wait-lsd-r12-verify-b | 1.173 GB | 131 | 2026-11-29 19:39:51 | DELETABLE | unreferenced |
| bootprogress-live-wait-lsd-r12-cross | 1.173 GB | 131 | 2026-11-29 19:32:27 | DELETABLE | unreferenced |
| bootprogress-live-wait-owner-r11-verify-b | 1.173 GB | 131 | 2026-11-29 18:29:23 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:251 |
| bootprogress-live-wait-owner-r11-cross | 1.173 GB | 131 | 2026-11-29 18:22:43 | KEEP-EVIDENCE | porting.toml:1749; docs/bootprogress-live-banner-20261128.md:227 |
| bootprogress-live-wait-owner-r10-tagged-cross | 1.173 GB | 128 | 2026-11-29 11:49:30 | KEEP-EVIDENCE | porting.toml:1763; docs/bootprogress-live-banner-20261128.md:309 |
| bootprogress-live-wait-owner-r10-verify-b | 1.173 GB | 127 | 2026-11-29 11:53:03 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:324 |
| bootprogress-live-wait-owner-r10-cross | 1.173 GB | 127 | 2026-11-29 11:45:12 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-live-wait-owner-r10-boot-b-20261129-3d78f04bb17142b9a19a1969436f5e41.claimed |
| bootprogress-live-wait-owner-r9-verify-b | 1.172 GB | 127 | 2026-11-29 10:59:25 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:413 |
| bootprogress-live-wait-20261129-r8 | 1.172 GB | 122 | 2026-11-29 02:54:46 | KEEP-EVIDENCE | porting.toml:1791; docs/bootprogress-live-banner-20261128.md:537; docs/bootprogress-live-wait-device-20261129.md:10 |
| bootprogress-live-wait-20261129-r7 | 1.172 GB | 121 | 2026-11-29 02:49:47 | DELETABLE | unreferenced |
| bootprogress-live-wait-20261129-r4 | 1.171 GB | 117 | 2026-11-29 02:31:41 | DELETABLE | unreferenced |
| bootprogress-live-banner-20261128-r6 | 1.171 GB | 96 | 2026-11-28 21:06:07 | DELETABLE | unreferenced |
| crash-observe-migration-20261201-selfcheck | 1.169 GB | 81 | 2026-12-01 23:37:23 | DELETABLE | unreferenced |
| verify-crash-observe-20261127 | 1.169 GB | 81 | 2026-11-27 12:48:57 | DELETABLE | unreferenced |
| vfy-crash-observe-20261201 | 1.169 GB | 81 | 2026-12-01 23:42:24 | DELETABLE | unreferenced |
| crash-observe-20261127-r1 | 1.169 GB | 82 | 2026-11-27 12:44:20 | KEEP-EVIDENCE, CLAIM-PROTECTED | porting.toml:1434; docs/build-space-preview-20261202.md:72; docs/crash-observe-20261127.md:13 ; enuma/.cache/crash-observe-r1-flash-20261127.claimed |
| vfy2-crash-observe-20261201 | 1.169 GB | 81 | 2026-12-01 23:45:44 | DELETABLE | unreferenced |
| arkv-node-selfcheck-20261206-TrFXSH51 | 1.144 GB | 67312 | 2026-12-07 00:18:50 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:48 |
| crash-observe-probe4-20261127-r1-verify | 1.136 GB | 100 | 2026-11-27 20:58:17 | KEEP-EVIDENCE | docs/crash-observe-probe4-20261127.md:120 |
| crash-observe-probe4-20261127-r1 | 1.136 GB | 100 | 2026-11-27 21:05:15 | KEEP-EVIDENCE | porting.toml:1437; docs/crash-observe-probe4-20261127.md:83 |
| crash-observe-probe4-20261127-r1-run1 | 1.136 GB | 100 | 2026-11-27 20:56:54 | CLAIM-PROTECTED | .cache/crash-observe-r1-flash-20261127.claimed |
| bootprogress-live-banner-20261128-r3 | 1.085 GB | 93 | 2026-11-28 19:33:10 | DELETABLE | unreferenced |
| keystore-panel-20261127-r1 | 1.035 GB | 152 | 2026-12-01 23:32:59 | KEEP-INPUT, KEEP-EVIDENCE | profiles/enuma/profile.json:50 ; porting.toml:1465; docs/archives-generated-rebuild-20261202.md:30; docs/build-inputs-triage-20261202.md:85 |
| arkv-link-support-20261207-mx1n772Z | 1.017 GB | 71644 | 2026-12-07 03:44:53 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:151 |
| verify-crash-observe-probe2-20261127-r1-rebuild | 1.014 GB | 95 | 2026-11-27 15:46:59 | CLAIM-PROTECTED | .cache/crash-observe-probe2-r1-flash-20261127.claimed; .cache/crash-observe-r1-flash-20261127.claimed |
| crash-observe-probe2-20261127-r1 | 1.014 GB | 95 | 2026-11-27 15:40:45 | KEEP-EVIDENCE, CLAIM-PROTECTED | porting.toml:1436; docs/crash-observe-probe2-20261127.md:56 ; enuma/.cache/crash-observe-probe2-r1-flash-20261127.claimed |
| crash-observe-probe2-20261127-r1-run3-pinned | 1.014 GB | 95 | 2026-11-27 15:36:55 | CLAIM-PROTECTED | .cache/crash-observe-probe2-r1-flash-20261127.claimed; .cache/crash-observe-r1-flash-20261127.claimed |
| crash-observe-probe2-20261127-r1-run1 | 1.014 GB | 95 | 2026-11-27 15:32:49 | CLAIM-PROTECTED | .cache/crash-observe-probe2-r1-flash-20261127.claimed; .cache/crash-observe-r1-flash-20261127.claimed |
| crash-observe-probe2-20261127-r1-run2-unpinned | 1.014 GB | 95 | 2026-11-27 15:33:44 | CLAIM-PROTECTED | .cache/crash-observe-probe2-r1-flash-20261127.claimed; .cache/crash-observe-r1-flash-20261127.claimed |
| crash-observe-20261127-r2-verifier | 1007.6 MB | 39 | 2026-11-27 14:52:48 | CLAIM-PROTECTED | .cache/crash-observe-r3-flash-20261127.claimed |
| crash-observe-20261127-r2-verify | 1007.6 MB | 39 | 2026-11-27 14:44:38 | KEEP-EVIDENCE | porting.toml:1434; docs/crash-observe-seed-r3-20261127.md:79 |
| crash-observe-20261127-r2 | 1007.6 MB | 39 | 2026-11-27 14:44:12 | KEEP-EVIDENCE, CLAIM-PROTECTED | porting.toml:1426; docs/build-space-preview-20261202.md:126; docs/crash-keystore-observation-20261128.md:31 ; enuma/.cache/crash-observe-r3-flash-20261127.claimed |
| enuma-gop-production-20261114-r5 | 1006.13 MB | 431 | 2026-11-17 14:49:35 | KEEP-EVIDENCE | porting.toml:735; README.md:124; docs/build-space-preview-20261202.md:74 |
| smmu-visible-routes-tail-candidate-20261113 | 999.21 MB | 131 | 2026-11-19 00:06:00 | KEEP-EVIDENCE | README.md:140; docs/disk-cleanup-review-20261123.md:91; docs/retained-link-audit-20261124.md:781 |
| smmu-visible-routes-candidate-20261113 | 999.12 MB | 135 | 2026-11-13 19:53:15 | KEEP-EVIDENCE | porting.toml:672; README.md:142; docs/disk-cleanup-review-20261123.md:92 |
| smmu-visible-routes-paged-candidate-20261113 | 999.1 MB | 131 | 2026-11-13 20:48:03 | KEEP-EVIDENCE | porting.toml:670; README.md:142; docs/disk-cleanup-review-20261123.md:93 |
| smmu-visible-routes-tail-independent-candidate-20261113 | 998.95 MB | 122 | 2026-11-13 22:07:19 | DELETABLE | unreferenced |
| smmu-visible-routes-paged-independent-verify-20261113 | 998.84 MB | 122 | 2026-11-13 20:50:32 | DELETABLE | unreferenced |
| smmu-visible-routes-independent-NEW | 998.8 MB | 126 | 2026-11-13 19:59:37 | DELETABLE | unreferenced |
| bootprogress-proc-events-20261126-r5 | 985.75 MB | 142 | 2026-11-26 11:30:21 | KEEP-EVIDENCE | docs/bootprogress-proc-events-20261126.md:194; docs/bootprogress-proc-events-r5-flash-20261126.md:7 |
| bootprogress-display-events-20261126-r4 | 981.76 MB | 130 | 2026-11-26 12:50:49 | KEEP-EVIDENCE | porting.toml:1264; docs/bootprogress-display-events-20261126.md:3; docs/bootprogress-display-events-r4-flash-20261126.md:5 |
| bootprogress-wrap-20261126-r3 | 979.03 MB | 90 | 2026-11-26 01:17:41 | KEEP-EVIDENCE | docs/bootprogress-wrap-r3-flash-20261126.md:5 |
| bootprogress-wrap-20261126-r2 | 979.03 MB | 90 | 2026-11-26 01:16:33 | DELETABLE | unreferenced |
| bootprogress-upstream-2x-20261126-r1 | 979 MB | 90 | 2026-11-26 01:05:21 | KEEP-EVIDENCE | docs/bootprogress-upstream-2x-r1-flash-20261126.md:7 |
| bootprogress-upstream-20261126-r5 | 978.95 MB | 90 | 2026-11-26 00:50:59 | KEEP-EVIDENCE | docs/bootprogress-r5-flash-20261126.md:8 |
| bootprogress-proc-events-20261126-r4 | 961.94 MB | 131 | 2026-11-26 11:22:52 | DELETABLE | unreferenced |
| bootprogress-full-link-20261125-r6 | 959.98 MB | 112 | 2026-11-25 23:50:36 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:127; docs/bootprogress-r6-flash-20261125.md:7; docs/build-space-preview-20261202.md:124 |
| bootprogress-full-link-20261125-r5-reviewed-fixes | 959.82 MB | 99 | 2026-11-25 23:35:04 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-r5-flash-20261126.claimed |
| bootprogress-display-chain-20261126-r2 | 958.9 MB | 122 | 2026-11-26 22:38:29 | KEEP-EVIDENCE | porting.toml:1437; docs/bootprogress-display-chain-r2-flash-20261126.md:5; docs/crash-observe-probe4-20261127.md:29 |
| bootprogress-display-chain-20261126-verify | 958.88 MB | 120 | 2026-11-26 22:40:43 | DELETABLE | unreferenced |
| bootprogress-display-chain-20261126-r1 | 958.86 MB | 117 | 2026-11-26 22:34:41 | DELETABLE | unreferenced |
| bootprogress-legacy-open-20261126-r4 | 958.73 MB | 113 | 2026-11-26 21:27:43 | KEEP-EVIDENCE | docs/bootprogress-legacy-open-r4-flash-20261126.md:6 |
| bootprogress-legacy-open-20261126-r3 | 958.72 MB | 112 | 2026-11-26 21:25:49 | DELETABLE | unreferenced |
| bootprogress-legacy-open-20261126-r2 | 958.6 MB | 103 | 2026-11-26 21:23:50 | DELETABLE | unreferenced |
| bootprogress-run-state-20261126-r9 | 957.1 MB | 95 | 2026-11-26 14:22:43 | KEEP-EVIDENCE | porting.toml:1419; docs/bootprogress-run-state-r9-flash-20261126.md:5; docs/clean-xnu-20261202.md:356 |
| bootprogress-run-state-20261126-r8 | 957.09 MB | 92 | 2026-11-26 14:21:33 | DELETABLE | unreferenced |
| bootprogress-hid-event-20261126-r2 | 956.5 MB | 115 | 2026-11-26 19:16:46 | KEEP-EVIDENCE | docs/bootprogress-hid-event-r2-flash-20261126.md:5 |
| bootprogress-run-state-20261126-r6 | 956.25 MB | 89 | 2026-11-26 14:12:48 | DELETABLE | unreferenced |
| bootprogress-run-state-20261126-r5 | 956.19 MB | 88 | 2026-11-26 14:10:37 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-r5-flash-20261126.claimed |
| bootprogress-run-state-20261126-r4 | 956.19 MB | 86 | 2026-11-26 14:09:16 | DELETABLE | unreferenced |
| bootprogress-run-state-20261126-r3 | 956.03 MB | 81 | 2026-11-26 14:08:13 | DELETABLE | unreferenced |
| arkv-definition-preflight-20261207-0R9FrF7d | 953 MB | 71586 | 2026-12-07 04:31:09 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:155 |
| ufs-native-warm-capacity-20261114-r1 | 932.53 MB | 373 | 2026-11-14 20:25:34 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:358; docs/retained-link-audit-20261124.md:660 |
| data-arkv-20261201-pass1 | 918.46 MB | 88 | 2026-12-01 21:38:00 | DELETABLE | unreferenced |
| data-arkv-20261201-pass2 | 918.46 MB | 88 | 2026-12-01 21:38:33 | DELETABLE | unreferenced |
| data-arkv-20261201-final-pass2 | 918.45 MB | 88 | 2026-12-01 21:40:48 | DELETABLE | unreferenced |
| data-arkv-20261201-final-pass1 | 918.45 MB | 88 | 2026-12-01 21:40:15 | DELETABLE | unreferenced |
| data-ark-rn-rd-20261201-vfy-b | 917.12 MB | 80 | 2026-12-01 13:09:44 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-rn-rd-20261201.claimed |
| data-ark-rn-rd-20261201-vfy-a | 917.12 MB | 80 | 2026-12-01 13:09:16 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-rn-rd-20261201.claimed |
| data-ark-rn-rd-20261201-b | 917.12 MB | 80 | 2026-12-01 13:01:51 | KEEP-EVIDENCE | porting.toml:507; docs/data-ark-feasibility-20261201.md:74 |
| data-ark-rn-rd-20261201-a | 917.12 MB | 80 | 2026-12-01 13:01:15 | KEEP-EVIDENCE | porting.toml:507; docs/data-ark-feasibility-20261201.md:73 |
| data-ark-atomic-20261201-final-a | 917.11 MB | 80 | 2026-12-01 12:38:29 | DELETABLE | unreferenced |
| data-ark-atomic-20261201-final-b | 917.11 MB | 80 | 2026-12-01 12:39:04 | DELETABLE | unreferenced |
| data-ark-atomic-20261201-a | 917.11 MB | 80 | 2026-12-01 12:36:13 | DELETABLE | unreferenced |
| data-ark-atomic-nounlink-20261201-a | 917.11 MB | 80 | 2026-12-01 12:46:29 | KEEP-EVIDENCE | porting.toml:506; docs/data-ark-feasibility-20261201.md:126 |
| data-ark-atomic-nounlink-20261201-b | 917.11 MB | 80 | 2026-12-01 12:47:06 | KEEP-EVIDENCE | porting.toml:506; docs/data-ark-feasibility-20261201.md:127 |
| verify-dataark-atomic-20261201-b | 917.11 MB | 80 | 2026-12-01 12:55:07 | DELETABLE | unreferenced |
| verify-dataark-atomic-20261201-a | 917.11 MB | 80 | 2026-12-01 12:54:37 | DELETABLE | unreferenced |
| data-ark-poll-20261201-final-a | 917.1 MB | 80 | 2026-12-01 12:15:26 | KEEP-EVIDENCE | porting.toml:504; docs/data-ark-feasibility-20261201.md:221 |
| data-ark-poll-20261201-final-b | 917.1 MB | 80 | 2026-12-01 12:16:03 | KEEP-EVIDENCE | porting.toml:504; docs/data-ark-feasibility-20261201.md:222 |
| data-ark-poll-20261201-a2 | 917.1 MB | 80 | 2026-12-01 12:11:15 | DELETABLE | unreferenced |
| data-ark-poll-20261201-b | 917.1 MB | 80 | 2026-12-01 12:12:20 | DELETABLE | unreferenced |
| data-ark-direct-panel-20261201-vfy-a1 | 917.03 MB | 80 | 2026-12-01 11:19:58 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-direct-20261201.claimed |
| data-ark-direct-panel-20261201-vfy-b | 917.03 MB | 80 | 2026-12-01 11:20:27 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-direct-20261201.claimed |
| data-ark-direct-panel-20261201-a1 | 917.03 MB | 80 | 2026-12-01 11:11:40 | KEEP-EVIDENCE | porting.toml:503; docs/data-ark-feasibility-20261201.md:276 |
| data-ark-direct-panel-20261201-b | 917.03 MB | 80 | 2026-12-01 11:12:50 | KEEP-EVIDENCE | porting.toml:503; docs/data-ark-feasibility-20261201.md:277 |
| data-ark-poll-readonly-verify-20261201-a | 917.02 MB | 80 | 2026-12-01 12:31:35 | DELETABLE | unreferenced |
| data-ark-poll-readonly-20261201-a | 917.02 MB | 80 | 2026-12-01 12:23:19 | KEEP-EVIDENCE | porting.toml:505; docs/data-ark-feasibility-20261201.md:166 |
| data-ark-poll-readonly-20261201-b | 917.02 MB | 80 | 2026-12-01 12:24:02 | KEEP-EVIDENCE | porting.toml:505; docs/data-ark-feasibility-20261201.md:167 |
| data-ark-panel-smoke-20261201 | 917.01 MB | 80 | 2026-12-01 11:06:26 | DELETABLE | unreferenced |
| data-arkv-20261201-final-off | 916.85 MB | 25 | 2026-12-01 21:39:43 | DELETABLE | unreferenced |
| data-arkv-20261201-off | 916.85 MB | 25 | 2026-12-01 21:37:28 | DELETABLE | unreferenced |
| data-ark-enabled-repro-20261201-b | 916.37 MB | 45 | 2026-12-01 02:41:11 | DELETABLE | unreferenced |
| data-ark-enabled-repro-20261201-a | 916.37 MB | 45 | 2026-12-01 02:41:12 | DELETABLE | unreferenced |
| data-ark-enabled-final-20261201-a | 916.37 MB | 45 | 2026-12-01 02:39:39 | DELETABLE | unreferenced |
| data-ark-enabled-final-20261201-b | 916.37 MB | 45 | 2026-12-01 02:40:11 | DELETABLE | unreferenced |
| data-ark-hook-v2-20261201-b | 916.37 MB | 45 | 2026-12-01 02:46:46 | DELETABLE | unreferenced |
| data-ark-hook-v3-20261201-b | 916.37 MB | 45 | 2026-12-01 02:51:25 | KEEP-EVIDENCE | docs/data-ark-feasibility-20261201.md:480 |
| data-ark-hook-v3-20261201-a | 916.37 MB | 45 | 2026-12-01 02:51:25 | KEEP-EVIDENCE | docs/data-ark-feasibility-20261201.md:479 |
| data-ark-hook-v2-20261201-a | 916.37 MB | 45 | 2026-12-01 02:46:46 | DELETABLE | unreferenced |
| verify-data-ark-20261201-a | 916.37 MB | 45 | 2026-12-01 02:56:16 | DELETABLE | unreferenced |
| verify-data-ark-20261201-b | 916.37 MB | 45 | 2026-12-01 02:56:38 | DELETABLE | unreferenced |
| verify-data-ark-readonly-20261201-a | 916.36 MB | 45 | 2026-12-01 03:01:24 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-readonly-20261201.claimed |
| verify-data-ark-readonly-20261201-b | 916.36 MB | 45 | 2026-12-01 03:01:46 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-readonly-20261201.claimed |
| data-ark-readonly-20261201-b | 916.36 MB | 45 | 2026-12-01 02:57:17 | KEEP-EVIDENCE | porting.toml:502; docs/data-ark-feasibility-20261201.md:345 |
| data-ark-readonly-20261201-a | 916.36 MB | 45 | 2026-12-01 02:57:17 | KEEP-EVIDENCE | porting.toml:502; docs/data-ark-feasibility-20261201.md:344 |
| data-ark-poll-readonly-verify-20261201-off | 916.26 MB | 43 | 2026-12-01 12:31:04 | DELETABLE | unreferenced |
| data-ark-direct-panel-20261201-vfy-off | 916.26 MB | 43 | 2026-12-01 11:19:30 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-direct-20261201.claimed |
| data-ark-atomic-nounlink-20261201-off | 916.26 MB | 43 | 2026-12-01 12:46:59 | KEEP-EVIDENCE | porting.toml:506; docs/data-ark-feasibility-20261201.md:125 |
| verify-data-ark-readonly-20261201-off | 916.26 MB | 43 | 2026-12-01 03:00:58 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-readonly-20261201.claimed |
| data-ark-poll-readonly-20261201-off | 916.26 MB | 43 | 2026-12-01 12:23:54 | KEEP-EVIDENCE | porting.toml:505; docs/data-ark-feasibility-20261201.md:165 |
| data-ark-direct-panel-20261201-off | 916.26 MB | 43 | 2026-12-01 11:12:43 | KEEP-EVIDENCE | porting.toml:503; docs/data-ark-feasibility-20261201.md:275 |
| data-ark-atomic-20261201-final-off | 916.26 MB | 43 | 2026-12-01 12:38:22 | DELETABLE | unreferenced |
| verify-dataark-atomic-20261201-off | 916.26 MB | 43 | 2026-12-01 12:54:08 | DELETABLE | unreferenced |
| verify-data-ark-poll-20261201-off | 916.26 MB | 43 | 2026-12-01 12:21:29 | DELETABLE | unreferenced |
| data-ark-poll-20261201-final-off | 916.26 MB | 43 | 2026-12-01 12:15:18 | KEEP-EVIDENCE | porting.toml:504; docs/data-ark-feasibility-20261201.md:220 |
| data-ark-rn-rd-20261201-vfy-off | 916.26 MB | 43 | 2026-12-01 13:08:48 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-rn-rd-20261201.claimed |
| data-ark-readonly-20261201-off | 916.26 MB | 43 | 2026-12-01 02:57:17 | KEEP-EVIDENCE | porting.toml:502; docs/data-ark-feasibility-20261201.md:343 |
| data-ark-hook-v2-20261201-off | 916.26 MB | 43 | 2026-12-01 02:46:46 | DELETABLE | unreferenced |
| data-ark-hook-v3-20261201-off | 916.26 MB | 43 | 2026-12-01 02:51:25 | KEEP-EVIDENCE | docs/data-ark-feasibility-20261201.md:478 |
| verify-data-ark-20261201-off | 916.26 MB | 43 | 2026-12-01 02:55:53 | DELETABLE | unreferenced |
| data-ark-rn-rd-20261201-off | 916.26 MB | 43 | 2026-12-01 13:01:07 | KEEP-EVIDENCE | porting.toml:507; docs/data-ark-feasibility-20261201.md:72 |
| data-ark-disabled-repro-20261201 | 916.26 MB | 43 | 2026-12-01 02:41:47 | DELETABLE | unreferenced |
| data-ark-disabled-final-20261201 | 916.26 MB | 43 | 2026-12-01 02:39:04 | DELETABLE | unreferenced |
| data-ark-poll-20261201-off | 916.26 MB | 43 | 2026-12-01 12:12:12 | DELETABLE | unreferenced |
| arkv-node-macho-link-20261209-r1 | 913.83 MB | 10240 | 2026-12-09 07:20:15 | CACHE | .bk-cache (508.43 MB) |
| seedfix-systemgroup-20261127-r3 | 847.56 MB | 40 | 2026-11-27 12:23:20 | KEEP-EVIDENCE | porting.toml:720; docs/crash-observe-seed-r3-20261127.md:16; docs/seed-systemgroup-r3-20261127.md:120 |
| seedfix-systemgroup-20261127-r3-verify | 847.55 MB | 39 | 2026-11-27 12:23:44 | KEEP-EVIDENCE | docs/seed-systemgroup-r3-20261127.md:141 |
| bb-kdebug-trace-20261128-r3-presenter-skip | 847.14 MB | 50 | 2026-11-28 22:59:01 | KEEP-EVIDENCE | porting.toml:1653; docs/bb-kdebug-trace-r3-presenter-skip-20261128.md:42; docs/bb-kdebug-trace-r3-presenter-skip-device-20261128.md:20 |
| bb-kdebug-trace-r3-presenter-skip-verify2 | 847.14 MB | 50 | 2026-11-28 23:08:51 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bb-kdebug-trace-r3-presenter-skip-boot-b-20261128-a362a9b8c6454da582115588c61cb167.claimed |
| seedfix-systemgroup-20261127-r2 | 846.96 MB | 41 | 2026-11-27 10:51:18 | KEEP-EVIDENCE | porting.toml:719; docs/crash-keystore-observation-20261128.md:28; docs/crash-observe-20261127.md:14 |
| seedfix-systemgroup-20261127-r2-verify | 846.95 MB | 40 | 2026-11-27 10:51:44 | KEEP-EVIDENCE | docs/seed-systemgroup-expand-20261127.md:167 |
| seedfix-systemgroup-20261127-r2-independent | 846.95 MB | 39 | 2026-11-27 11:05:46 | DELETABLE | unreferenced |
| bb-kdebug-trace-20261128-r2 | 845.77 MB | 46 | 2026-11-28 18:32:59 | KEEP-EVIDENCE | porting.toml:1639; docs/bb-kdebug-trace-r2-20261128.md:63; docs/bb-kdebug-trace-r2-device-20261128.md:13 |
| bb-kdebug-trace-r2-verify | 845.77 MB | 46 | 2026-11-28 18:41:11 | KEEP-EVIDENCE | docs/bb-kdebug-trace-r2-20261128.md:103 |
| seedfix-systemgroup-20261127-r1 | 845.7 MB | 40 | 2026-11-27 02:35:24 | KEEP-EVIDENCE | porting.toml:718; docs/crash-observe-20261127.md:19; docs/crash-observe-seed-r3-20261127.md:97 |
| seedfix-systemgroup-20261127-r1-verify | 845.69 MB | 39 | 2026-11-27 02:36:00 | CLAIM-PROTECTED | UniXNU-enuma/.cache/seedfix-systemgroup-r1-flash-20261127.claimed |
| arkv-xnu-objects-20261207-vqpOOxWM | 845.25 MB | 10227 | 2026-12-07 07:20:26 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:471 |
| seedfix-display-chain-20261127-r1 | 842.67 MB | 39 | 2026-11-27 01:08:49 | KEEP-EVIDENCE | porting.toml:718; docs/seed-systemgroup-20261127.md:129; docs/seedfix-display-chain-host-20261127.md:34 |
| verify-seedfix-display-chain-20261127-r1 | 842.66 MB | 38 | 2026-11-27 01:14:10 | KEEP-EVIDENCE | porting.toml:861; docs/seedfix-display-chain-host-20261127.md:101 |
| seedfix-display-chain-20261127-r1-verify | 842.66 MB | 38 | 2026-11-27 01:09:15 | KEEP-EVIDENCE | porting.toml:861; docs/seedfix-display-chain-host-20261127.md:46 |
| core-pin-91b906e-20261208-xdfifu_f | 751.87 MB | 50084 | 2026-12-08 17:06:31 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:516 |
| stage0-core-final2-20261207-m2l_6a7v | 751.72 MB | 50073 | 2026-12-07 17:59:12 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:408 |
| stage0-core-final-20261207-lo_y_lo1 | 751.71 MB | 50073 | 2026-12-07 16:58:12 | DELETABLE | unreferenced |
| stage0-core-20261207-31n_ob5b | 751.67 MB | 50073 | 2026-12-07 15:59:31 | DELETABLE | unreferenced |
| ufs-sm8250-ustack-20261124-r64 | 727.27 MB | 112 | 2026-11-25 20:15:26 | KEEP-INPUT, KEEP-EVIDENCE | profiles/enuma/profile.json:35 ; docs/archives-generated-rebuild-20261202.md:7; docs/build-full-pipeline-20261125.md:9; docs/build-inputs-triage-20261202.md:83 |
| ufs-sm8250-fp-20261124-r65 | 711.99 MB | 27 | 2026-11-24 14:08:25 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:72; docs/enuma-r65-fp-host-20261124.md:80; docs/live-migration-plan-20261202.md:9 |
| ufs-store-evidence-optical-b | 682.13 MB | 119 | 2026-11-30 21:26:08 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-optical-a | 682.13 MB | 119 | 2026-11-30 21:24:56 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| optical-pass2 | 682.12 MB | 119 | 2026-11-30 21:46:44 | KEEP-EVIDENCE | docs/store-gpt-optical-20261130.md:68 |
| optical-pass1 | 682.12 MB | 119 | 2026-11-30 21:36:22 | KEEP-EVIDENCE | docs/store-gpt-optical-20261130.md:66 |
| ufs-store-evidence-memory-verifier-a | 682.03 MB | 115 | 2026-11-30 20:02:55 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-memory-verifier-b | 682.03 MB | 115 | 2026-11-30 20:03:38 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-memory-a | 682.02 MB | 115 | 2026-11-30 19:58:07 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-memory-b | 682.02 MB | 115 | 2026-11-30 19:59:29 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-order-verifier-a | 681.96 MB | 114 | 2026-11-30 18:55:16 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-order-verifier-b | 681.96 MB | 114 | 2026-11-30 18:56:00 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-order-a | 681.96 MB | 114 | 2026-11-30 18:51:37 | KEEP-EVIDENCE | docs/twrp-boot-offline-review-20261130.md:101 |
| ufs-store-evidence-order-b | 681.96 MB | 114 | 2026-11-30 18:52:15 | KEEP-EVIDENCE | docs/twrp-gpt-capture-20261130.md:76; docs/ufs-store-evidence-device-20261130.md:90 |
| ufs-store-evidence-verifier-fixed-a | 681.93 MB | 113 | 2026-11-30 18:49:20 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-verifier-fixed-b | 681.93 MB | 113 | 2026-11-30 18:50:02 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-fixed-b | 681.93 MB | 113 | 2026-11-30 18:45:08 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-fixed-a | 681.93 MB | 113 | 2026-11-30 18:44:13 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-verifier-b | 681.76 MB | 107 | 2026-11-30 14:52:02 | KEEP-EVIDENCE | docs/store-evidence-isolation-20261130.md:74 |
| ufs-store-evidence-verifier-a | 681.76 MB | 107 | 2026-11-30 14:51:25 | KEEP-EVIDENCE | docs/store-evidence-isolation-20261130.md:73 |
| ufs-store-evidence-20261130-f | 681.76 MB | 107 | 2026-11-30 14:46:50 | KEEP-EVIDENCE | docs/ufs-store-evidence-device-20261130.md:8 |
| ufs-store-evidence-20261130-d | 681.65 MB | 107 | 2026-11-30 14:43:28 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-media-panel-20261130-second | 681.41 MB | 105 | 2026-11-30 00:35:40 | KEEP-EVIDENCE | docs/ufs-media-id-probe-device-20261130.md:66; docs/ufs-media-panel-20261130.md:14 |
| ufs-media-panel-verifier-b | 681.41 MB | 105 | 2026-11-30 00:40:10 | KEEP-EVIDENCE | docs/ufs-media-panel-20261130.md:25 |
| ufs-media-panel-verifier-a | 681.37 MB | 104 | 2026-11-30 00:38:57 | KEEP-EVIDENCE | docs/ufs-media-panel-20261130.md:24 |
| ufs-media-panel-20261130-first | 681.35 MB | 104 | 2026-11-30 00:32:58 | KEEP-EVIDENCE | docs/ufs-media-panel-20261130.md:14 |
| ufs-media-id-probe-20261130-b | 680.73 MB | 84 | 2026-11-30 00:03:41 | KEEP-EVIDENCE | docs/ufs-media-id-probe-20261130.md:17 |
| ufs-media-id-probe-20261130-a | 680.73 MB | 84 | 2026-11-30 00:05:01 | KEEP-EVIDENCE | docs/ufs-media-id-probe-20261130.md:17; docs/ufs-media-id-probe-device-20261130.md:8 |
| ufs-media-id-verifier-b | 680.73 MB | 84 | 2026-11-30 00:08:50 | KEEP-EVIDENCE | docs/ufs-media-id-probe-20261130.md:25 |
| ufs-media-id-verifier-a | 680.73 MB | 84 | 2026-11-30 00:08:18 | KEEP-EVIDENCE | docs/ufs-media-id-probe-20261130.md:24 |
| bootprogress-full-link-20261125-r5-build1 | 678.16 MB | 84 | 2026-11-25 23:29:07 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-r5-flash-20261126.claimed |
| bootprogress-full-link-20261125-r4 | 677.95 MB | 81 | 2026-11-25 23:08:48 | DELETABLE | unreferenced |
| bootprogress-full-link-20261125-r3 | 677.95 MB | 80 | 2026-11-25 23:05:27 | DELETABLE | unreferenced |
| data-ark-enabled-seed-ls-20261201-a | 673.74 MB | 35 | 2026-12-01 02:37:25 | DELETABLE | unreferenced |
| enuma-data-quarantine-fixture-20261201-on1 | 673.67 MB | 70 | 2026-12-01 16:40:05 | DELETABLE | unreferenced |
| enuma-data-quarantine-fixture-20261201-on2 | 673.67 MB | 70 | 2026-12-01 16:40:27 | DELETABLE | unreferenced |
| verify-data-quarantine-r2-20261201-on1 | 673.67 MB | 70 | 2026-12-01 16:46:46 | DELETABLE | unreferenced |
| verify-data-quarantine-r2-20261201-on2 | 673.67 MB | 70 | 2026-12-01 16:47:09 | DELETABLE | unreferenced |
| verify-data-store-lock-20261201-on1 | 673.67 MB | 70 | 2026-12-01 16:36:28 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-lock-20261201.claimed |
| verify-data-store-lock-20261201-on2 | 673.67 MB | 70 | 2026-12-01 16:36:50 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-lock-20261201.claimed |
| enuma-data-lock-20261201-on1 | 673.67 MB | 70 | 2026-12-01 16:27:16 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-lock-20261201.claimed |
| enuma-data-lock-20261201-on2 | 673.67 MB | 70 | 2026-12-01 16:27:38 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-lock-20261201.claimed |
| enuma-data-quarantine-fixture-20261201-off | 673.66 MB | 68 | 2026-12-01 16:39:44 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:91 |
| verify-data-quarantine-r2-20261201-off | 673.66 MB | 68 | 2026-12-01 16:46:24 | DELETABLE | unreferenced |
| verify-data-store-lock-20261201-off | 673.66 MB | 68 | 2026-12-01 16:36:04 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-store-lock-20261201.claimed |
| enuma-data-lock-20261201-off | 673.66 MB | 68 | 2026-12-01 16:26:43 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:90 |
| data-ark-disabled-seed-ls-20261201-r5 | 673.63 MB | 33 | 2026-12-01 02:36:59 | DELETABLE | unreferenced |
| enuma-data-store-on-final1-20261201 | 673.63 MB | 67 | 2026-12-01 15:50:44 | DELETABLE | unreferenced |
| enuma-data-store-on-final2-20261201 | 673.63 MB | 67 | 2026-12-01 15:51:15 | DELETABLE | unreferenced |
| enuma-data-store-off-final-20261201 | 673.63 MB | 67 | 2026-12-01 15:50:43 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:94 |
| verify-data-on1 | 673.63 MB | 69 | 2026-12-01 16:04:23 | DELETABLE | unreferenced |
| verify-data-on2 | 673.63 MB | 69 | 2026-12-01 16:04:45 | DELETABLE | unreferenced |
| enuma-data-store-on-pass1-20261201 | 673.63 MB | 67 | 2026-12-01 15:48:30 | DELETABLE | unreferenced |
| enuma-data-store-on-pass2-20261201 | 673.63 MB | 67 | 2026-12-01 15:48:57 | DELETABLE | unreferenced |
| verify-data-off | 673.62 MB | 67 | 2026-12-01 16:04:01 | DELETABLE | unreferenced |
| enuma-data-store-off-20261201 | 673.62 MB | 67 | 2026-12-01 15:47:58 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:93 |
| _retained-images | 648.31 MB | 4 | 2026-11-24 01:08:22 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:134; docs/disk-cleanup-executed-20261124.md:16; docs/retained-link-audit-20261124.md:5 |
| enuma-verified-root-20261210-r1 | 635.73 MB | 10354 | 2026-12-10 20:19:47 | CACHE | .bk-cache (635.73 MB) |
| enuma-libc-version-20261210-r1 | 635.73 MB | 10354 | 2026-12-10 17:19:00 | CACHE | .bk-cache (635.73 MB) |
| stage0-compare-final2-20261207-0p02yzhv | 564.54 MB | 39576 | 2026-12-07 18:20:08 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:395 |
| stage0-compare-final-20261207-amru8esr | 564.53 MB | 39576 | 2026-12-07 17:20:32 | DELETABLE | unreferenced |
| stage0-compare-20261207-if2xp2em | 564.46 MB | 39576 | 2026-12-07 15:33:03 | DELETABLE | unreferenced |
| ufs-sm8250-bp-20261123-r46-initial | 558.68 MB | 46 | 2026-11-23 00:17:12 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:195; docs/live-migration-plan-20261202.md:1049 |
| enuma-core-outside-normalize-20261202-r1 | 558.67 MB | 13620 | 2026-12-02 19:51:05 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:219 |
| ufs-sm8250-launchd-bbscan-20261123-r29-rebuilt-display | 558.27 MB | 53 | 2026-11-22 17:46:34 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:221 |
| arkv-direct-libs-node-20261207-xJURKtfH | 557.14 MB | 28030 | 2026-12-07 09:32:53 | KEEP-EVIDENCE, CACHE | docs/live-migration-plan-20261202.md:555 ; .bk-cache (65.81 MB) |
| ufs-sm8250-launchd-fbcount-20261123-r28-before-open-table | 557.01 MB | 50 | 2026-11-22 17:21:36 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:223 |
| ufs-sm8250-fbfill3-20261123-r54 | 553.74 MB | 49 | 2026-11-23 11:21:06 | KEEP-EVIDENCE | docs/enuma-r55-dk0-host-20261123.md:9; docs/live-migration-plan-20261202.md:1054; docs/missing-bootargs-and-fdrloader-20261123.md:10 |
| ufs-sm8250-r66-ipc-20261125 | 553.21 MB | 34 | 2026-11-25 21:39:51 | KEEP-EVIDENCE | docs/enuma-r66-ipc-20261125.md:7; docs/ufs-sm8250-r66-ipc-device-20261125.md:9 |
| ufs-sm8250-thsnap-20261123-r56 | 553.04 MB | 50 | 2026-11-23 17:33:03 | KEEP-EVIDENCE | docs/enuma-r56-thsnap-host-20261123.md:102; docs/live-migration-plan-20261202.md:1097; docs/retained-link-audit-20261124.md:12 |
| ufs-sm8250-smpobs-20261124-r62 | 552.79 MB | 53 | 2026-11-24 01:08:11 | KEEP-EVIDENCE | docs/enuma-r62-smpobs-host-20261124.md:29; docs/instrumentation-audit-20261124.md:3; docs/live-migration-plan-20261202.md:1091 |
| ufs-sm8250-txpeer-20261123-r57 | 552.4 MB | 35 | 2026-11-23 22:52:19 | KEEP-EVIDENCE | docs/bootstrap-mig-ids-20261123.md:3; docs/enuma-r57-txpeer-host-20261123.md:100; docs/live-migration-plan-20261202.md:1098 |
| ufs-sm8250-rxpid-20261123-r58-pre-comment | 552.09 MB | 31 | 2026-11-23 23:22:32 | DELETABLE | unreferenced |
| ufs-sm8250-rxpid-20261123-r58 | 552.09 MB | 31 | 2026-11-23 23:24:02 | KEEP-EVIDENCE | docs/enuma-r58-rxpid-host-20261123.md:28; docs/enuma-r61-smp2-host-20261124.md:53; docs/enuma-r62-smpobs-host-20261124.md:42 |
| ramoops-20261201-pass1-r2 | 551.86 MB | 19 | 2026-12-01 00:38:11 | DELETABLE | unreferenced |
| ramoops-20261201-pass2 | 551.86 MB | 19 | 2026-12-01 00:38:43 | DELETABLE | unreferenced |
| ramoops-20261201-disabled | 551.84 MB | 19 | 2026-12-01 00:38:43 | DELETABLE | unreferenced |
| ufs-sm8250-th7-20261123-r60 | 551.8 MB | 32 | 2026-11-23 23:46:26 | KEEP-EVIDENCE | docs/enuma-r60-th7-host-20261123.md:42; docs/live-migration-plan-20261202.md:1096 |
| r60-selfcheck-20261123 | 551.8 MB | 32 | 2026-11-23 23:49:27 | DELETABLE | unreferenced |
| ramoops-20261201-final-pass1 | 544.38 MB | 19 | 2026-12-01 00:42:25 | DELETABLE | unreferenced |
| ramoops-20261201-final-pass2 | 544.38 MB | 19 | 2026-12-01 00:42:25 | DELETABLE | unreferenced |
| ramoops-20261201-r3-pass1 | 544.38 MB | 19 | 2026-12-01 00:40:39 | DELETABLE | unreferenced |
| ramoops-20261201-r3-pass2 | 544.38 MB | 19 | 2026-12-01 00:40:39 | DELETABLE | unreferenced |
| ramoops-check-pass1 | 544.38 MB | 19 | 2026-12-01 00:51:18 | KEEP-EVIDENCE | docs/ramoops-xnu-offline-20261201.md:58 |
| ramoops-check-pass2 | 544.38 MB | 19 | 2026-12-01 00:51:35 | KEEP-EVIDENCE | docs/ramoops-xnu-offline-20261201.md:60 |
| ramoops-20261201-final-disabled | 544.36 MB | 19 | 2026-12-01 00:42:25 | DELETABLE | unreferenced |
| ramoops-20261201-r3-disabled | 544.36 MB | 19 | 2026-12-01 00:40:39 | DELETABLE | unreferenced |
| ramoops-check-disabled | 544.36 MB | 19 | 2026-12-01 00:51:02 | KEEP-EVIDENCE | docs/ramoops-xnu-offline-20261201.md:56 |
| ufs-sm8250-smp2-20261124-r61-selfcheck | 535.03 MB | 12 | 2026-11-24 00:48:24 | DELETABLE | unreferenced |
| ufs-sm8250-smp2-20261124-r61 | 535.03 MB | 12 | 2026-11-24 00:46:08 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:1089 |
| ufs-sm8250-smp3-20261124-r63 | 535 MB | 12 | 2026-11-24 01:12:48 | KEEP-EVIDENCE | docs/enuma-r63-smp3-host-20261124.md:29; docs/live-migration-plan-20261202.md:1090 |
| bk-definition-restart-20261204-r1 | 534.79 MB | 20961 | 2026-12-04 10:35:54 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:978 |
| ufs-sm8250-dk0-20261123-r55 | 528.74 MB | 10 | 2026-11-23 17:11:20 | KEEP-EVIDENCE | docs/enuma-r55-dk0-host-20261123.md:61; docs/live-migration-plan-20261202.md:1051 |
| bk-definition-llvm-20261203-r1 | 498.64 MB | 19170 | 2026-12-03 12:11:43 | KEEP-EVIDENCE | docs/buildkit-definition-blocker-20261203.md:71 |
| enuma-core-headers-filter-20261202-r1 | 487.32 MB | 29802 | 2026-12-02 20:18:06 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:229 |
| ufs-sm8250-full-20261125-r69 | 483.02 MB | 14 | 2026-11-25 10:45:22 | KEEP-EVIDENCE | docs/enuma-r69-diagnostics-20261125.md:57 |
| ufs-sm8250-full-20261125-r69b | 482.64 MB | 16 | 2026-11-25 14:29:52 | KEEP-EVIDENCE | porting.toml:1387; docs/ufs-sm8250-r69b-flash-20261125.md:20 |
| ufs-sm8250-full-20261125-r69c | 482.08 MB | 6 | 2026-11-25 19:01:36 | KEEP-EVIDENCE | porting.toml:1389; docs/enuma-r69c-typed-data-20261125.md:14; docs/ufs-sm8250-r69c-flash-20261125.md:14 |
| ufs-sm8250-full-20261125-r68 | 482.08 MB | 5 | 2026-11-25 03:54:52 | DELETABLE | unreferenced |
| ufs-sm8250-full-20261125-r69d | 482.08 MB | 5 | 2026-11-25 20:35:41 | KEEP-EVIDENCE | docs/enuma-r69d-data-stage-20261125.md:20 |
| bk-definition-offline-20261203-r1 | 470.07 MB | 19102 | 2026-12-03 11:51:12 | KEEP-EVIDENCE, CACHE | docs/buildkit-definition-blocker-20261203.md:55 ; .bk-cache (0 MB) |
| ownerdata-20261125 | 457.28 MB | 10974 | 2026-11-25 00:29:14 | KEEP-EVIDENCE | porting.toml:280 |
| live-fullbuild-20261203 | 456.45 MB | 17548 | 2026-12-03 02:17:33 | KEEP-EVIDENCE | docs/buildkit-definition-blocker-20261203.md:7; docs/live-fullbuild-20261203.md:15; docs/live-migration-plan-20261202.md:1266 |
| enuma-stage2-full-20261207 | 444.28 MB | 154 | 2026-12-07 19:44:49 | CACHE | .bk-cache (222.12 MB) |
| stage0-libraries-final-20261207-u6k27hm8 | 431.84 MB | 28016 | 2026-12-07 18:37:50 | DELETABLE | unreferenced |
| stage0-libraries-20261207-y6zt4ahg | 431.82 MB | 28016 | 2026-12-07 16:29:10 | DELETABLE | unreferenced |
| bk-definition-20261203 | 424.4 MB | 13969 | 2026-12-03 11:25:43 | KEEP-EVIDENCE, CACHE | docs/buildkit-definition-blocker-20261203.md:31 ; .bk-cache (0 MB) |
| enuma-core-ext-verification-20261202 | 418.01 MB | 13561 | 2026-12-02 18:56:47 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:174 |
| enuma-core-deps-generated-20261202 | 391 MB | 13616 | 2026-12-02 19:24:53 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:203 |
| enuma-core-deps-final-20261202 | 390.99 MB | 13618 | 2026-12-02 19:31:53 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:205 |
| enuma-core-deps-source-20261202 | 390.88 MB | 13603 | 2026-12-02 19:17:42 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:203 |
| enuma-core-deps-baseline-20261202 | 390.87 MB | 13594 | 2026-12-02 19:10:48 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:203 |
| arkv-corecrypto-diagnostic-20261208-r2 | 381.97 MB | 8313 | 2026-12-08 16:21:00 | DELETABLE | unreferenced |
| headers-20261202 | 374.96 MB | 22611 | 2026-12-02 21:56:41 | KEEP-EVIDENCE | porting.toml:326; docs/build-headers-regen-20261202.md:11; docs/build-space-preview-20261202.md:77 |
| arkv-corecrypto-diagnostic-20261208 | 370.14 MB | 6182 | 2026-12-08 16:07:56 | DELETABLE | unreferenced |
| ufs-sm8250-dk0-20261123-r55.incomplete | 366.65 MB | 7 | 2026-11-23 17:09:42 | KEEP-EVIDENCE | docs/enuma-r55-dk0-host-20261123.md:65 |
| patch-audit-20261202 | 359.27 MB | 21063 | 2026-12-02 15:44:02 | DELETABLE | unreferenced |
| crash-observe-probe4-20261127-r1-aborted-gate | 356.93 MB | 65 | 2026-11-27 20:55:18 | KEEP-EVIDENCE | docs/crash-observe-probe4-20261127.md:113 |
| ufs-sm8250-fxdiag-20261123-r47 | 351.54 MB | 25 | 2026-11-24 01:50:11 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:20; docs/enuma-r47-fxdiag-host-20261123.md:9; docs/instrumentation-audit-20261124.md:9 |
| ufs-sm8250-matchcnt-20261123-r42 | 351.19 MB | 22 | 2026-11-24 01:38:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:25; docs/enuma-r42-matchcnt-host-20261123.md:3; docs/live-migration-plan-20261202.md:1083 |
| ufs-sm8250-matchcnt2-20261123-r43 | 350.85 MB | 21 | 2026-11-24 01:38:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:24; docs/enuma-r43-matchcnt2-host-20261123.md:3; docs/instrumentation-audit-20261124.md:11 |
| ufs-sm8250-bp-20261123-r46 | 350.82 MB | 20 | 2026-11-24 01:38:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:21; docs/enuma-r46-bp-host-20261123.md:59; docs/live-migration-plan-20261202.md:1048 |
| ufs-sm8250-ps-20261123-r45 | 350.81 MB | 20 | 2026-11-24 01:38:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:22; docs/enuma-r45-ps-host-20261123.md:3; docs/live-migration-plan-20261202.md:1086 |
| ufs-sm8250-matchcnt2fx-20261123-r44 | 350.72 MB | 21 | 2026-11-24 01:38:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:23; docs/enuma-r44-device-20261123.md:7; docs/enuma-r44-matchcnt2fx-host-20261123.md:3 |
| ufs-sm8250-launchd-ipc-20261123-r34 | 348.9 MB | 27 | 2026-11-24 01:58:12 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:31; docs/display-config-diff-20261123.md:9; docs/instrumentation-audit-20261124.md:7 |
| ufs-sm8250-launchd-match-20261123-r36 | 348.77 MB | 25 | 2026-11-24 01:38:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:28 |
| ufs-sm8250-launchd-control-20261123-r30 | 348.5 MB | 24 | 2026-11-24 01:38:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:34; docs/enuma-r30-device-20261123.md:8 |
| ufs-sm8250-launchd-bbscan-20261123-r29 | 348.5 MB | 24 | 2026-11-24 01:38:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:35; docs/enuma-r29-bbscan-host-20261123.md:27; docs/enuma-r29-device-20261123.md:7 |
| ufs-sm8250-launchd-fbcount-20261123-r28 | 348.09 MB | 23 | 2026-11-24 01:38:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:36; docs/enuma-r28-device-20261123.md:8; docs/enuma-r28-fbchain-host-20261123.md:3 |
| enuma-stage2-resample-20261207 | 347.98 MB | 15 | 2026-12-07 20:13:36 | DELETABLE | unreferenced |
| ufs-sm8250-launchd-fbcount-20261122-r26 | 345.81 MB | 28 | 2026-11-24 01:38:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:38; docs/enuma-r26-device-20261123.md:8; docs/enuma-r26-fbcount-host-20261122.md:3 |
| ufs-sm8250-launchd-fbcount-20261123-r27 | 345.73 MB | 23 | 2026-11-24 01:38:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:37; docs/enuma-r27-fbcount-host-20261123.md:3 |
| ufs-sm8250-fbfill2-20261123-r53 | 345.7 MB | 19 | 2026-11-24 01:38:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:181; docs/live-migration-plan-20261202.md:1053; docs/retained-link-audit-20261124.md:9 |
| ufs-sm8250-fbfill-20261123-r52 | 345.7 MB | 21 | 2026-11-24 01:38:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:183; docs/live-migration-plan-20261202.md:1052 |
| ufs-sm8250-rx-20261123-r51 | 345.63 MB | 19 | 2026-11-24 01:38:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:17; docs/enuma-r51-rx-host-20261123.md:8; docs/instrumentation-audit-20261124.md:19 |
| ufs-sm8250-launchd-census-20261122-r25 | 345.36 MB | 24 | 2026-11-24 01:38:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:39; docs/enuma-r25-census-host-20261122.md:3 |
| ufs-sm8250-bp2-20261123-r49 | 345.33 MB | 18 | 2026-11-24 01:38:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:19; docs/enuma-r49-bp2-host-20261123.md:6; docs/live-migration-plan-20261202.md:1050 |
| ufs-sm8250-lite4-20261123-r50 | 345.17 MB | 20 | 2026-11-24 01:38:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:18; docs/enuma-r50-lite4-host-20261123.md:31; docs/live-migration-plan-20261202.md:1082 |
| ufs-sm8250-storegeom-20261123-r40 | 345.07 MB | 29 | 2026-11-24 01:38:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:26; docs/enuma-r40-device-20261123.md:9; docs/enuma-r40-storegeom-host-20261123.md:3 |
| ufs-sm8250-launchd-hid-20261122-r23 | 345.01 MB | 22 | 2026-11-24 01:38:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:42; docs/enuma-r23-hid-device-20261122.md:8; docs/enuma-r23-hid-standin-host-20261122.md:34 |
| ufs-sm8250-launchd-aksid-20261123-r39 | 344.71 MB | 18 | 2026-11-24 01:38:24 | KEEP-EVIDENCE | docs/apple-arm-io-device-20261123.md:16; docs/disk-cleanup-review-20261123.md:27; docs/enuma-r39-aksid-host-20261123.md:26 |
| seed-empty-stores-20261201-b | 326.44 MB | 6 | 2026-12-01 14:07:48 | KEEP-EVIDENCE | docs/seed-empty-stores-20261201.md:39 |
| seed-empty-stores-20261201-a | 326.44 MB | 6 | 2026-12-01 14:07:35 | KEEP-EVIDENCE | docs/seed-empty-stores-20261201.md:38 |
| seed-migration-only-20261130-pass1 | 326.35 MB | 6 | 2026-11-30 14:10:47 | KEEP-EVIDENCE | docs/seed-migration-only-20261130.md:23 |
| seed-migration-only-20261130-pass2 | 326.35 MB | 6 | 2026-11-30 14:10:58 | KEEP-EVIDENCE | docs/seed-migration-only-20261130.md:23; docs/seed-migration-only-device-20261130.md:8 |
| seed-migration-only-verifier-b | 326.35 MB | 6 | 2026-11-30 14:14:52 | KEEP-EVIDENCE | docs/seed-migration-only-20261130.md:31 |
| seed-migration-only-verifier-a | 326.35 MB | 6 | 2026-11-30 14:14:38 | KEEP-EVIDENCE | docs/seed-migration-only-20261130.md:30 |
| seed-ls-a | 326.35 MB | 6 | 2026-12-01 02:06:41 | KEEP-EVIDENCE | porting.toml:555; docs/build-space-preview-20261202.md:72; docs/data-ark-feasibility-20261201.md:335 |
| seed-ls-b | 326.35 MB | 6 | 2026-12-01 02:06:59 | KEEP-EVIDENCE | porting.toml:555; docs/seed-ls-directories-20261201.md:79 |
| ufs-sm8250-launchd-keystore-20261122-r22 | 322.36 MB | 8 | 2026-11-22 14:47:29 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:43; docs/enuma-r22-device-20261122.md:8; docs/enuma-r22-memory-window-host-20261122.md:3 |
| ufs-sm8250-launchd-keystore-20261122-r22-memory-only | 322.36 MB | 8 | 2026-11-22 14:38:43 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:247 |
| ufs-sm8250-launchd-scale-20261123-r35 | 322.35 MB | 7 | 2026-11-22 20:20:13 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:30; docs/enuma-r35-scale-host-20261123.md:26; docs/live-migration-plan-20261202.md:1081 |
| ufs-sm8250-fxdiagbp-20261123-r48 | 322.1 MB | 8 | 2026-11-24 01:38:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:190; docs/live-migration-plan-20261202.md:1058 |
| ufs-sm8250-launchd-hid-20261122-r24 | 322.09 MB | 8 | 2026-11-24 01:38:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:40; docs/enuma-r24-census-20261122.md:8; docs/enuma-r24-nodisplay-host-20261122.md:55 |
| enuma-core-git-pin-20261205-xQ61AISd | 319.92 MB | 36 | 2026-12-05 22:14:06 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:280 |
| enuma-core-outside-normalize-20261202-r2 | 288.45 MB | 6971 | 2026-12-02 19:47:25 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:219 |
| stage0-candidate-final-20261207-kiboqn3m | 288.02 MB | 19942 | 2026-12-07 17:34:48 | DELETABLE | unreferenced |
| stage0-candidate-20261207-mgcf33dc | 287.99 MB | 19942 | 2026-12-07 16:15:05 | DELETABLE | unreferenced |
| ufs-sm8250-ipc2-20261124-r67 | 286.14 MB | 5370 | 2026-11-25 00:26:14 | DELETABLE | unreferenced |
| arkv-bootstrap-real-bindings-20261208 | 269.21 MB | 3276 | 2026-12-08 17:04:11 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:316 |
| ufs-sm8250-launchd-keystore-20261122-r13-audit-first | 240.62 MB | 156 | 2026-11-21 22:19:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:261; docs/live-migration-plan-20261202.md:1075 |
| ufs-store-evidence-20261130-e | 237.73 MB | 96 | 2026-11-30 14:44:55 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-20261130-a | 237.67 MB | 96 | 2026-11-30 14:38:48 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-20261130-c | 237.32 MB | 95 | 2026-11-30 14:41:46 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-20261130-b | 237.32 MB | 95 | 2026-11-30 14:40:31 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-media-identity-terminal-20261130-a | 235.03 MB | 70 | 2026-11-30 00:01:19 | DELETABLE | unreferenced |
| bootprogress-full-link-20261125-r2 | 234.52 MB | 51 | 2026-11-25 23:03:00 | DELETABLE | unreferenced |
| arkv-vm-prefix-20261207-b_xee0p1 | 233.13 MB | 15279 | 2026-12-07 03:44:11 | DELETABLE | unreferenced |
| ufs-media-id-probe-20261130-pass1 | 232.57 MB | 68 | 2026-11-30 00:02:15 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-media-id-probe-boot-b-20261130-9bae3ec374bd4e04a5ff4eb331b31fea.claimed |
| arkv-bootstrap-stage2-diagnostic-20261208-r2 | 231.75 MB | 13 | 2026-12-08 16:36:40 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:307 |
| bootprogress-legacy-open-20261126-control-link | 231.39 MB | 16 | 2026-11-26 21:11:57 | DELETABLE | unreferenced |
| enuma-full-corecrypto-20261203 | 226.19 MB | 1853 | 2026-12-03 07:43:41 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:711 |
| arkv-mig-20261207-tpdcokpp | 216.17 MB | 10235 | 2026-12-07 01:00:13 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:118 |
| arkv-core-regression-20261206-yG4GBk6t | 210.4 MB | 10118 | 2026-12-07 00:21:16 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:73 |
| owner-sign-20261113 | 209.81 MB | 23 | 2026-11-13 11:29:56 | KEEP-EVIDENCE | docs/root-uuid-alignment.md:54; docs/ufs-store-evidence-device-20261130.md:181; docs/verified-root-provider-20261203.md:20 |
| enuma-bootimg-clock-20261210-r1 | 205.95 MB | 8265 | 2026-12-10 23:09:19 | CACHE | .bk-cache (205.95 MB) |
| stage0-header-selfcheck-20261207-3mtqrkuc | 182.02 MB | 7054 | 2026-12-07 15:00:25 | DELETABLE | unreferenced |
| arkv-pthread-diagnostic-20261208 | 180.36 MB | 7984 | 2026-12-08 16:12:17 | DELETABLE | unreferenced |
| arkv-ipc-node-20261207-ard8t8sg | 173.99 MB | 10106 | 2026-12-07 00:38:12 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:81 |
| ufs-full-fv-nonexec-20261114-r3 | 173.68 MB | 12714 | 2026-11-30 21:54:16 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:174 |
| ufs-allocation-full-nonexec-20261114-r1 | 173.44 MB | 12737 | 2026-11-30 21:53:08 | KEEP-EVIDENCE | porting.toml:449; docs/disk-cleanup-review-20261123.md:81; docs/retained-link-audit-20261124.md:651 |
| arkv-verified-root-diagnostic-20261207-m6Y11iKk | 173.26 MB | 3187 | 2026-12-07 09:28:51 | DELETABLE | unreferenced |
| ufs-full-fv-nonexec-20261114-r3-verifier | 154.13 MB | 12617 | 2026-11-30 21:55:00 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:288 |
| root-match-assertion-20261118-2 | 150.11 MB | 8636 | 2026-11-30 21:52:20 | DELETABLE | unreferenced |
| root-match-assertion-20261118 | 150.1 MB | 8635 | 2026-11-30 21:52:15 | KEEP-EVIDENCE | docs/persona-decmpfs-r4-offline-20261120.md:6; docs/ufs-launchd-data-20261119-observation.md:352 |
| owner-data-query-20261113-r3 | 150.06 MB | 8631 | 2026-11-30 21:52:08 | KEEP-EVIDENCE | porting.toml:676; README.md:128; docs/data-store-2gib-analysis.md:5 |
| verify-owner-data-query-20261113-fresh | 150.02 MB | 8626 | 2026-11-30 21:56:39 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:372 |
| ufs-full-fv-nonexec-20261114-r2 | 149.62 MB | 12605 | 2026-11-30 21:53:34 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:322 |
| ufs-full-fv-nonexec-20261114-verify1 | 146.41 MB | 12594 | 2026-11-30 21:56:24 | DELETABLE | unreferenced |
| provider-probe-integration-20261203-r1 | 141.52 MB | 14 | 2026-12-03 23:41:06 | DELETABLE | unreferenced |
| owner-data-config-20261113-final | 133.79 MB | 8619 | 2026-11-30 21:51:52 | KEEP-EVIDENCE | porting.toml:677; docs/disk-cleanup-review-20261123.md:94; docs/r60-launchd-state-20261124.md:30 |
| owner-data-query-20261113-r2 | 133.77 MB | 8622 | 2026-11-30 21:52:03 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:296 |
| owner-data-config-20261113-r2 | 133.27 MB | 8578 | 2026-11-30 21:51:52 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:295 |
| clean-xnu-20261202 | 128.54 MB | 7318 | 2026-12-02 21:56:27 | KEEP-EVIDENCE | porting.toml:320; docs/build-space-preview-20261202.md:77; docs/clean-xnu-20261202.md:124 |
| ufs-full-fv-nonexec-20261114-r1 | 125.23 MB | 10717 | 2026-11-30 21:53:09 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:348 |
| enuma-bootimg-safe-dir-20261210-r1 | 106.53 MB | 6850 | 2026-12-10 22:14:02 | CACHE | .bk-cache (106.53 MB) |
| r56-dyld-cache-20261123 | 102.69 MB | 1 | 2026-11-23 22:31:47 | KEEP-EVIDENCE | docs/bb-kdebug-20261128.md:20; docs/ls-empty-store-analysis-20261201.md:7; docs/mach-msg2-branch-analysis-20261124.md:7 |
| current | 98.33 MB | 3 | 2026-12-02 18:29:18 | KEEP-EVIDENCE | porting.toml:14; README.md:152; docs/apple-arm-io-device-20261123.md:81 |
| .suite-ypm33lq2 | 98.33 MB | 3 | 2026-12-02 18:29:18 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:9 |
| shengufs-three-tree-audit-20261125 | 98.19 MB | 200 | 2026-11-25 22:25:24 | DELETABLE | unreferenced |
| enuma-declared-apple-inputs-20261208 | 94.19 MB | 5 | 2026-12-08 18:49:20 | KEEP-INPUT, KEEP-EVIDENCE | profiles/enuma/profile.json:1098 ; porting.toml:73 |
| ufs-sm8250-startroot-wip-20261118 | 89.74 MB | 976 | 2026-11-18 03:46:00 | KEEP-EVIDENCE | docs/clean-xnu-20261202.md:218; docs/live-migration-plan-20261202.md:813; docs/shengufs-clean-baseline-20261125.md:19 |
| enuma-core-deps-source-quick-20261202 | 87.36 MB | 6630 | 2026-12-02 19:19:28 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:89 |
| arkv-oskext-fixed-20261207-NGgJmdLb | 73.11 MB | 4 | 2026-12-07 14:38:53 | DELETABLE | unreferenced |
| arkv-oskext-20261207-2n1sl42V | 73.11 MB | 4 | 2026-12-07 14:38:24 | DELETABLE | unreferenced |
| arkv-pe-init-20261207-9E9Szx1x | 72.12 MB | 4 | 2026-12-07 14:39:23 | DELETABLE | unreferenced |
| arkv-extended-headers-20261207-nv5bU3GC | 71.99 MB | 3 | 2026-12-07 14:34:03 | DELETABLE | unreferenced |
| verified-root-probe-selfcheck-20261203-r1 | 70.04 MB | 6 | 2026-12-03 23:32:13 | DELETABLE | unreferenced |
| arkv-firehose-20261207-Ae3y6kc0 | 67.16 MB | 6988 | 2026-12-07 09:00:44 | DELETABLE | unreferenced |
| arkv-firehose-node-20261207-GHvOE7Ps | 65.8 MB | 8 | 2026-12-07 14:34:53 | DELETABLE | unreferenced |
| arkv-firehose-20261207-kYlggbdI | 63.48 MB | 6737 | 2026-12-07 08:52:22 | DELETABLE | unreferenced |
| arkv-firehose-20261207-kfTRbYGs | 63.48 MB | 6737 | 2026-12-07 08:44:36 | DELETABLE | unreferenced |
| arkv-firehose-20261207-Hg7WnJFb | 63.48 MB | 6737 | 2026-12-07 08:36:54 | DELETABLE | unreferenced |
| arkv-cc-kext-20261207-VMb55gMX | 56.13 MB | 3563 | 2026-12-07 08:23:55 | DELETABLE | unreferenced |
| arkv-mig-components-20261207-yr2tktgd | 43.11 MB | 28 | 2026-12-07 14:37:35 | DELETABLE | unreferenced |
| arkv-mig-core-20261207-vw4map86 | 37.03 MB | 5 | 2026-12-07 14:37:53 | DELETABLE | unreferenced |
| core-newheaders-verify3 | 37.03 MB | 4 | 2026-12-07 14:42:20 | DELETABLE | unreferenced |
| arkv-io-user-client-20261207-LNEFPmpF | 36.89 MB | 5 | 2026-12-07 14:35:27 | DELETABLE | unreferenced |
| core-newheaders-verify2 | 36.58 MB | 5 | 2026-12-07 14:42:02 | DELETABLE | unreferenced |
| core-newheaders-verify1 | 36.49 MB | 3 | 2026-12-07 14:41:44 | DELETABLE | unreferenced |
| arkv-vm-fault-20261207-0sHGDl5l | 36.45 MB | 3 | 2026-12-07 14:41:06 | DELETABLE | unreferenced |
| arkv-bsd-init-20261207-BWL9tqVA | 36.38 MB | 5 | 2026-12-07 14:32:40 | DELETABLE | unreferenced |
| arkv-vm-unix-20261207-CMppcwh3 | 36.36 MB | 3 | 2026-12-07 14:41:24 | DELETABLE | unreferenced |
| arkv-iokit-bsd-20261207-i08xqXjW | 36.3 MB | 3 | 2026-12-07 14:35:46 | DELETABLE | unreferenced |
| arkv-ubc-fixed-20261207-rLRihdFr | 36.26 MB | 3 | 2026-12-07 14:40:48 | DELETABLE | unreferenced |
| arkv-kern-exit-20261207-G7SUZISg | 36.22 MB | 3 | 2026-12-07 14:36:22 | DELETABLE | unreferenced |
| arkv-prepared-sources-20261207-JE34Mgsw | 36.21 MB | 4 | 2026-12-07 14:39:35 | DELETABLE | unreferenced |
| arkv-kdebug-20261207-BxScT8Iy | 36.2 MB | 3 | 2026-12-07 14:36:04 | DELETABLE | unreferenced |
| arkv-debug-20261207-PXHWuiZN | 36.14 MB | 3 | 2026-12-07 14:33:40 | DELETABLE | unreferenced |
| arkv-mach-msg-20261207-q4jYq2wv | 36.09 MB | 3 | 2026-12-07 14:36:40 | DELETABLE | unreferenced |
| arkv-sys-ulock-20261207-5BvGWV2x | 36.09 MB | 3 | 2026-12-07 14:40:12 | DELETABLE | unreferenced |
| arkv-arm-drivers-20261207-CBayDHgE | 36.02 MB | 3212 | 2026-12-07 08:05:23 | DELETABLE | unreferenced |
| arkv-arm-drivers-20261207-nGD437Kp | 36.02 MB | 3212 | 2026-12-07 08:09:23 | DELETABLE | unreferenced |
| arkv-headers-node-20261207-xVUmGhNW | 35.99 MB | 2 | 2026-12-07 14:35:08 | DELETABLE | unreferenced |
| enuma-core-verifier-20261202-r1 | 35.87 MB | 4 | 2026-12-07 14:45:35 | DELETABLE | unreferenced |
| enuma-core-verifier-20261202-r3 | 35.34 MB | 3 | 2026-12-07 14:46:05 | DELETABLE | unreferenced |
| arkv-arm-drivers-20261207-4XQkHbcK | 35.17 MB | 3197 | 2026-12-07 08:00:23 | DELETABLE | unreferenced |
| enuma-core-headers-filter-20261202-r2 | 34.84 MB | 2 | 2026-12-07 14:45:17 | DELETABLE | unreferenced |
| enuma-core-verifier-20261202-r2 | 34.84 MB | 2 | 2026-12-07 14:45:47 | DELETABLE | unreferenced |
| arkv-mockfs-20261207-kicBXBLd | 34.34 MB | 3193 | 2026-12-07 07:48:48 | DELETABLE | unreferenced |
| arkv-direct-board-20261207-AYoVV419 | 33.85 MB | 3184 | 2026-12-07 07:34:29 | DELETABLE | unreferenced |
| arkv-direct-board-20261207-FCrTStct | 33.61 MB | 3181 | 2026-12-07 07:30:23 | DELETABLE | unreferenced |
| arkv-arm-drivers-20261207-DBcnwtk0 | 33.44 MB | 3185 | 2026-12-07 07:56:28 | DELETABLE | unreferenced |
| arkv-cc-kext-node-20261207-HlSX5tSq | 29.74 MB | 5 | 2026-12-07 14:33:04 | DELETABLE | unreferenced |
| arkv-sdk-headers-20261207-5jVIao1w | 29.72 MB | 3 | 2026-12-07 14:39:54 | DELETABLE | unreferenced |
| bootprogress-proc-events-20261126-r1 | 26.91 MB | 49 | 2026-11-26 11:06:49 | DELETABLE | unreferenced |
| smmu-4k-bind-hard-20261114 | 23.42 MB | 432 | 2026-11-14 03:40:33 | DELETABLE | unreferenced |
| enuma-gop-production-20261114-r2 | 18.95 MB | 351 | 2026-11-30 21:51:46 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:294 |
| enuma-gop-production-20261114-r4 | 18.9 MB | 350 | 2026-11-30 21:51:46 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:272 |
| ufs-upstream-provider-nonexec-20261114-r3 | 17.47 MB | 534 | 2026-11-30 21:56:30 | KEEP-EVIDENCE | porting.toml:665; README.md:132; docs/disk-cleanup-review-20261123.md:66 |
| production-final-link-guard-20261113-r4 | 16.84 MB | 30 | 2026-11-30 21:52:09 | KEEP-EVIDENCE | porting.toml:871; README.md:152; docs/disk-cleanup-review-20261123.md:60 |
| verify-guard-r4-independent-20261113 | 16.84 MB | 29 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | porting.toml:679; README.md:152; docs/disk-cleanup-review-20261123.md:61 |
| production-final-link-guard-20261113-r2 | 16.83 MB | 29 | 2026-11-30 21:52:09 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:298 |
| production-final-link-guard-20261113-r3 | 16.81 MB | 28 | 2026-11-30 21:52:09 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:281 |
| ufs-iommu-live-verify-20261114-r1 | 16.52 MB | 1161 | 2026-11-14 06:07:51 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:355; docs/retained-link-audit-20261124.md:657 |
| ufs-upstream-provider-nonexec-20261114 | 15.41 MB | 519 | 2026-11-30 21:56:28 | KEEP-EVIDENCE | porting.toml:666; README.md:132; docs/disk-cleanup-review-20261123.md:97 |
| _retained-signing | 14.21 MB | 6977 | 2026-11-24 01:01:11 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:134; docs/disk-cleanup-executed-20261124.md:16 |
| shengufs-r64-rebuild-20261129 | 10.69 MB | 68 | 2026-11-29 23:18:47 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:96 |
| ufs-native-warm-adopt-host-20261113-r1 | 10.08 MB | 1409 | 2026-11-13 23:17:36 | KEEP-EVIDENCE | porting.toml:668; README.md:138; docs/disk-cleanup-review-20261123.md:84 |
| ufs-sm8250-ustack-20261124-r64-missing-header | 10.04 MB | 55 | 2026-11-24 02:18:07 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:97 |
| bootprogress-proc-exit-replay-audit-20261126 | 8.74 MB | 48 | 2026-11-26 11:21:35 | KEEP-EVIDENCE | docs/bootprogress-proc-events-20261126.md:128 |
| kernel-objects-rebuild-20261202 | 7.76 MB | 189 | 2026-12-02 16:40:52 | KEEP-EVIDENCE | porting.toml:322; docs/kernel-objects-rebuild-20261202.md:24 |
| ufs-upstream-provider-nonexec-20261114-r4 | 7.56 MB | 229 | 2026-11-30 21:56:31 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:275 |
| bootprogress-proc-events-20261126-r3 | 7.17 MB | 62 | 2026-11-26 11:13:33 | KEEP-EVIDENCE | docs/bootprogress-proc-events-20261126.md:19; docs/clean-xnu-20261202.md:358 |
| ufs-native-warm-target-wiring-20261113-r1 | 6.58 MB | 971 | 2026-11-13 23:52:00 | KEEP-EVIDENCE | porting.toml:667; README.md:136; docs/disk-cleanup-review-20261123.md:85 |
| bootprogress-proc-events-20261126-r2 | 6.56 MB | 57 | 2026-11-26 11:10:30 | DELETABLE | unreferenced |
| arkv-bootstrap-stage2-diagnostic-20261208 | 6.13 MB | 26 | 2026-12-08 16:27:54 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:372 |
| ufs-upstream-provider-nonexec-20261114-r5 | 5.91 MB | 167 | 2026-11-14 03:14:57 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:271 |
| arkv-merge-20261207-sy_hm6cc | 5.79 MB | 3 | 2026-12-07 07:23:28 | DELETABLE | unreferenced |
| data-arkv-pc-20261201-pass2 | 5.58 MB | 146 | 2026-12-01 21:48:17 | DELETABLE | unreferenced |
| bootprogress-full-link-20261125-r5-final | 5.56 MB | 44 | 2026-11-25 23:32:58 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-r5-flash-20261126.claimed |
| bootprogress-full-link-20261125-r5 | 5.55 MB | 44 | 2026-11-25 23:31:35 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-r5-flash-20261126.claimed |
| ramblock-patched-20261202 | 5.03 MB | 76 | 2026-12-02 16:34:47 | KEEP-EVIDENCE | porting.toml:323; docs/ramblock-bindings-rebuild-20261202.md:9; docs/ramblock-generated-patch-20261202.md:29 |
| r64-verifier-20261129-a | 5.02 MB | 4 | 2026-11-29 23:25:57 | DELETABLE | unreferenced |
| enuma-sandbox-subset-20261207-r3 | 4.99 MB | 40 | 2026-12-07 19:34:06 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:469 |
| enuma-sandbox-subset-20261207-r2 | 4.99 MB | 40 | 2026-12-07 19:34:06 | KEEP-EVIDENCE | docs/enuma-core-profile-20261202.md:469 |
| ufs-media-panel-20261130-a | 4.93 MB | 82 | 2026-11-30 00:32:03 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-media-panel-boot-b-20261130-d7f3a17db43f4c2cba515cbfa4ef4e4b.claimed |
| bootprogress-legacy-open-20261126-control | 4.79 MB | 13 | 2026-11-26 21:10:01 | DELETABLE | unreferenced |
| bootprogress-full-link-20261125 | 4.48 MB | 37 | 2026-11-25 23:00:30 | DELETABLE | unreferenced |
| launchd-21h461-analysis | 4.01 MB | 2 | 2026-11-24 22:18:52 | KEEP-EVIDENCE | docs/launchd-21h461-routine-320.md:9 |
| bootprogress-legacy-open-20261126-r1 | 3.8 MB | 21 | 2026-11-26 21:22:30 | DELETABLE | unreferenced |
| verify-arkv-entry-20261201-off | 3.75 MB | 64 | 2026-12-01 21:48:16 | DELETABLE | unreferenced |
| smmu-visible-routes-20261113 | 3.41 MB | 418 | 2026-11-13 19:13:08 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:377 |
| smmu-route-contexts-20261114-r1 | 3.23 MB | 438 | 2026-11-14 15:26:21 | KEEP-EVIDENCE | porting.toml:664; docs/disk-cleanup-review-20261123.md:78 |
| ufs-observation-final-20261203-w4VZHVJo | 3.22 MB | 23 | 2026-12-03 07:13:03 | KEEP-EVIDENCE | docs/ufs-observation-external-provider-20261203.md:77 |
| bootprogress-display-events-20261126-r3 | 3.14 MB | 45 | 2026-11-26 12:49:37 | DELETABLE | unreferenced |
| bootprogress-live-wait-20261129-r6 | 2.99 MB | 54 | 2026-11-29 02:48:27 | DELETABLE | unreferenced |
| ufs-observation-builder-20261203-Qq7Iy5Mw | 2.93 MB | 23 | 2026-12-03 07:09:02 | DELETABLE | unreferenced |
| _retained-manifest-20261124.md (file) | 2.84 MB | 1 | 2026-11-24 01:05:29 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:618 |
| seed-empty-stores-20261201-http | 2.58 MB | 5 | 2026-12-01 14:07:05 | DELETABLE | unreferenced |
| seed-ls-directories-20261201-http | 2.48 MB | 5 | 2026-12-01 02:05:39 | KEEP-EVIDENCE | docs/seed-ls-directories-20261201.md:70 |
| enuma-data-store-live-20261201-on1 | 2.48 MB | 102 | 2026-12-01 18:35:01 | DELETABLE | unreferenced |
| seed-migration-only-20261130-guest-quiet-wait | 2.48 MB | 5 | 2026-11-30 14:08:30 | KEEP-EVIDENCE | docs/seed-migration-only-20261130.md:17 |
| bootprogress-full-20261125 | 2.44 MB | 26 | 2026-11-25 23:07:40 | DELETABLE | unreferenced |
| bootprogress-legacy-open-20261126-control-r2 | 2.43 MB | 8 | 2026-11-26 21:10:39 | DELETABLE | unreferenced |
| sandbox-stage1-runtime2-20261207 | 2.35 MB | 345 | 2026-12-07 18:57:10 | DELETABLE | unreferenced |
| enuma-gop-production-20261114-r3 | 2.32 MB | 340 | 2026-11-30 21:51:46 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:278 |
| owner-data-query-20261113 | 2.25 MB | 333 | 2026-11-30 21:51:57 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:101 |
| ufs-observation-guard-20261203-oo2h50ik | 2.19 MB | 10 | 2026-12-03 07:02:45 | DELETABLE | unreferenced |
| ufs-observation-guard-20261203-94r5kn41 | 2.13 MB | 8 | 2026-12-03 07:01:53 | DELETABLE | unreferenced |
| verify-r4-independent-20261114b | 2.07 MB | 62 | 2026-11-30 21:56:39 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:277 |
| ufs-observation-release-selfcheck-MLeqvXdQ | 2.07 MB | 14 | 2026-12-03 07:15:00 | DELETABLE | unreferenced |
| ufs-observation-guard-20261203-qpn61cgu | 1.92 MB | 10 | 2026-12-03 07:05:42 | DELETABLE | unreferenced |
| bootprogress-live-wait-owner-r9-stage1 | 1.92 MB | 54 | 2026-11-29 10:50:54 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-live-wait-owner-r9-boot-b-20261129-c32418e352b341bcae198d5363252f36.claimed |
| smmu-route-contexts-candidate-20261114-r2-verifier-20261114 | 1.87 MB | 82 | 2026-11-30 21:52:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:307 |
| production-recipe-r3 | 1.82 MB | 324 | 2026-11-13 10:23:56 | KEEP-EVIDENCE | porting.toml:948; README.md:160; docs/disk-cleanup-review-20261123.md:63 |
| verify-r3-20261113 | 1.82 MB | 323 | 2026-11-13 10:25:32 | KEEP-EVIDENCE | porting.toml:953; README.md:160; docs/disk-cleanup-review-20261123.md:67 |
| production-recipe-r2 | 1.82 MB | 323 | 2026-11-13 10:22:46 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:299 |
| recipe-gen-verify-20261113 | 1.81 MB | 323 | 2026-11-13 10:20:19 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:406 |
| bootprogress-live-wait-owner-r9-stage2 | 1.81 MB | 54 | 2026-11-29 10:52:02 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-live-wait-owner-r9-boot-b-20261129-c32418e352b341bcae198d5363252f36.claimed |
| production-recipe | 1.81 MB | 322 | 2026-11-13 10:15:21 | KEEP-EVIDENCE | porting.toml:941; docs/disk-cleanup-review-20261123.md:102 |
| bootprogress-live-r9-partial-stage-20261128 | 1.72 MB | 28 | 2026-11-28 21:30:00 | DELETABLE | unreferenced |
| ufs-sm8250-thsnap-20261123-r56-osfmk-proc-failure | 1.69 MB | 27 | 2026-11-23 17:31:46 | DELETABLE | unreferenced |
| smmu-visible-routes-paged-20261113 | 1.65 MB | 205 | 2026-11-13 20:47:28 | KEEP-EVIDENCE | porting.toml:670; README.md:142; docs/disk-cleanup-review-20261123.md:98 |
| ufs-store-evidence-order-negative2 | 1.58 MB | 80 | 2026-11-30 18:50:41 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| ufs-store-evidence-order-negative | 1.48 MB | 78 | 2026-11-30 18:50:23 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed |
| bb-kdebug-trace-r3-presenter-skip-verify | 1.41 MB | 6 | 2026-11-28 23:04:36 | KEEP-EVIDENCE | docs/bb-kdebug-trace-r3-presenter-skip-20261128.md:101 |
| bootprogress-recorder-20261125 | 1.4 MB | 15 | 2026-11-25 22:38:12 | DELETABLE | unreferenced |
| data-ark-disabled-seed-ls-20261201-r4 | 1.39 MB | 23 | 2026-12-01 02:36:29 | DELETABLE | unreferenced |
| data-ark-disabled-seed-ls-20261201-r3 | 1.39 MB | 23 | 2026-12-01 02:36:11 | DELETABLE | unreferenced |
| data-ark-disabled-seed-ls-20261201-r2 | 1.39 MB | 23 | 2026-12-01 02:35:13 | DELETABLE | unreferenced |
| data-ark-disabled-seed-ls-20261201 | 1.39 MB | 23 | 2026-12-01 02:34:47 | DELETABLE | unreferenced |
| fdr-loader-investigation-20261123 | 1.39 MB | 2 | 2026-11-23 17:02:37 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:103; docs/missing-bootargs-and-fdrloader-20261123.md:15 |
| bootprogress-live-banner-20261128-r2 | 1.34 MB | 30 | 2026-11-28 19:31:32 | DELETABLE | unreferenced |
| bootprogress-lsw-20261201-c | 1.34 MB | 55 | 2026-12-01 14:47:59 | DELETABLE | unreferenced |
| bootprogress-20261125 | 1.32 MB | 22 | 2026-11-25 22:30:24 | KEEP-EVIDENCE | porting.toml:111; docs/bootprogress-live-banner-20261128.md:122; docs/bootprogress-source-provenance-20261126.md:18 |
| verify-data-ark-poll-20261201-a | 1.32 MB | 24 | 2026-12-01 12:21:32 | DELETABLE | unreferenced |
| bootprogress-wrap-20261126-r1 | 1.31 MB | 30 | 2026-11-26 01:15:14 | DELETABLE | unreferenced |
| data-ark-poll-readonly-verify-20261201-b | 1.3 MB | 24 | 2026-12-01 12:31:39 | DELETABLE | unreferenced |
| ufs-observation-guard-20261203-ntu76bqu | 1.26 MB | 7 | 2026-12-03 07:04:37 | DELETABLE | unreferenced |
| ufs-r64-current-abi-20261204-r1 | 1.26 MB | 7 | 2026-12-04 00:04:31 | DELETABLE | unreferenced |
| dispatch-r64-default-tree-20261203-r1 | 1.26 MB | 7 | 2026-12-03 23:34:23 | DELETABLE | unreferenced |
| dispatch-r64-official-env-20261203-r1 | 1.26 MB | 7 | 2026-12-03 23:37:00 | DELETABLE | unreferenced |
| data-ark-poll-20261201-a1 | 1.2 MB | 22 | 2026-12-01 12:06:21 | DELETABLE | unreferenced |
| data-ark-poll-20261201-a | 1.2 MB | 22 | 2026-12-01 12:05:42 | DELETABLE | unreferenced |
| verify-data-ark-poll-20261201-b | 1.2 MB | 22 | 2026-12-01 12:21:35 | DELETABLE | unreferenced |
| data-ark-direct-panel-20261201-a | 1.2 MB | 22 | 2026-12-01 11:10:38 | CLAIM-PROTECTED | UniXNU-enuma/.cache/data-ark-direct-20261201.claimed |
| bb-offline-20261123 | 1.18 MB | 2 | 2026-11-22 22:31:16 | KEEP-EVIDENCE | docs/backboardd-offline-20261123.md:10; docs/bb-entry-disassembly-20261123.md:3; docs/bb-kdebug-20261128.md:16 |
| data-seed-transfer-20261113 | 1.16 MB | 17 | 2026-11-30 21:51:45 | KEEP-EVIDENCE | porting.toml:678; README.md:154; docs/data-store-2gib-analysis.md:21 |
| r23-upstream | 1.15 MB | 121 | 2026-12-08 17:15:05 | KEEP-EVIDENCE | porting.toml:754; docs/disk-cleanup-review-20261123.md:41; docs/enuma-r23-hid-standin-host-20261122.md:80 |
| enuma-pc-20261201-r2-on1 | 1.12 MB | 44 | 2026-12-01 21:35:32 | DELETABLE | unreferenced |
| enuma-pc-20261201-on1 | 1.12 MB | 44 | 2026-12-01 21:34:28 | DELETABLE | unreferenced |
| r64-prefix-order-check-20261204-r1 | 1.1 MB | 3 | 2026-12-04 15:50:15 | DELETABLE | unreferenced |
| bootprogress-upstream-20261126-r3 | 1.08 MB | 28 | 2026-11-26 00:48:00 | DELETABLE | unreferenced |
| bootprogress-lsw-20261201-a | 1.07 MB | 51 | 2026-12-01 14:46:02 | DELETABLE | unreferenced |
| bootprogress-upstream-20261126-r4 | 1.07 MB | 28 | 2026-11-26 00:49:34 | DELETABLE | unreferenced |
| archives-rebuild-20261202 | 1.06 MB | 12 | 2026-12-02 16:19:30 | KEEP-EVIDENCE | porting.toml:325; docs/archives-generated-rebuild-20261202.md:13 |
| shengufs-rebuild-20261202 | 1.06 MB | 4 | 2026-12-02 16:07:15 | KEEP-EVIDENCE | porting.toml:326; docs/archives-generated-rebuild-20261202.md:7; docs/shengufs-generated-rebuild-20261202.md:22 |
| smmu-visible-routes-tail-20261113 | 1.06 MB | 137 | 2026-11-13 21:50:24 | KEEP-EVIDENCE | porting.toml:669; README.md:140; docs/disk-cleanup-review-20261123.md:100 |
| bootprogress-live-wait-20261129-r3 | 1.05 MB | 46 | 2026-11-29 02:30:23 | DELETABLE | unreferenced |
| ufs-allocation-facts-20261114-r1 | 1 MB | 88 | 2026-11-14 10:38:17 | KEEP-EVIDENCE | porting.toml:450; docs/disk-cleanup-review-20261123.md:80; docs/retained-link-audit-20261124.md:643 |
| smmu-prepare-final-r2-independent-verify-20261114 | 1034694 B | 39 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:304 |
| bootprogress-display-events-20261126-r2 | 1003852 B | 28 | 2026-11-26 12:48:21 | DELETABLE | unreferenced |
| production-os-trust-20261113 | 957704 B | 11 | 2026-11-13 15:14:22 | KEEP-EVIDENCE | profiles/enuma/profile.json:1293 (provenance); docs/enuma-trustcache-coverage-20261122.md:7; docs/live-migration-plan-20261202.md:721 |
| ufs-media-identity-terminal-20261129-a | 944430 B | 51 | 2026-11-30 00:00:01 | DELETABLE | unreferenced |
| enuma-full-observation-tree-20261203-r1 | 937330 B | 7 | 2026-12-03 19:08:53 | DELETABLE | unreferenced |
| ufs-sm8250-thsnap-20261123-r56-bsd-private-failure | 922340 B | 26 | 2026-11-23 17:29:30 | DELETABLE | unreferenced |
| bootprogress-upstream-20261126-r2 | 884486 B | 17 | 2026-11-26 00:47:16 | DELETABLE | unreferenced |
| ufs-iommu-live-20261114-r1 | 874209 B | 67 | 2026-11-30 21:56:24 | KEEP-EVIDENCE | porting.toml:451; docs/disk-cleanup-review-20261123.md:83; docs/retained-link-audit-20261124.md:655 |
| bootprogress-stage-only-20261125 | 868249 B | 12 | 2026-11-25 22:41:20 | DELETABLE | unreferenced |
| ufs-sm8250-thsnap-20261123-r56-include-failure | 826264 B | 26 | 2026-11-23 17:28:53 | DELETABLE | unreferenced |
| smmu-three-id-candidate-guard-20261113 | 779207 B | 61 | 2026-11-30 21:52:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:376 |
| userdata-cdn-20261112 | 760346 B | 4 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | README.md:166 |
| shengufs-baseline-audit-20261125 | 753416 B | 33 | 2026-11-25 22:10:52 | KEEP-EVIDENCE | docs/shengufs-clean-baseline-20261125.md:30 |
| smmu-prepare-final-r3-independent-20261114 | 741313 B | 33 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:285 |
| smmu-prepare-final-r3-check-20261114 | 741313 B | 33 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:284 |
| bootprogress-live-wait-20261129-r1 | 710166 B | 43 | 2026-11-29 02:29:35 | DELETABLE | unreferenced |
| bootprogress-live-wait-20261129-r2 | 699262 B | 43 | 2026-11-29 02:30:04 | DELETABLE | unreferenced |
| data-ark-correct-hook-20261201-a | 654868 B | 22 | 2026-12-01 02:44:40 | DELETABLE | unreferenced |
| data-ark-correct-hook-20261201-off | 654868 B | 22 | 2026-12-01 02:44:40 | DELETABLE | unreferenced |
| data-ark-correct-hook-20261201-b | 654868 B | 22 | 2026-12-01 02:44:40 | DELETABLE | unreferenced |
| smmu-visible-routes-tail-independent-increment-20261113 | 637970 B | 68 | 2026-11-30 21:52:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:391 |
| production-final-link-guard-20261113 | 626365 B | 26 | 2026-11-30 21:52:08 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:95 |
| bootprogress-live-banner-20261128-r1 | 622640 B | 28 | 2026-11-28 19:30:34 | DELETABLE | unreferenced |
| verify-prepublish-independent-20261114 | 607123 B | 24 | 2026-11-30 21:56:39 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:386 |
| production-final-link-20261113-r4 | 589515 B | 28 | 2026-11-30 21:52:08 | KEEP-EVIDENCE | porting.toml:680; docs/disk-cleanup-review-20261123.md:59 |
| data-ark-disabled-20261201 | 581214 B | 2 | 2026-12-01 02:33:10 | DELETABLE | unreferenced |
| data-ark-disabled-20261201-r2 | 581214 B | 2 | 2026-12-01 02:33:53 | DELETABLE | unreferenced |
| _retained-audit-docs | 568219 B | 80 | 2026-11-24 01:05:29 | KEEP-EVIDENCE | docs/build-space-preview-20261202.md:134; docs/disk-cleanup-executed-20261124.md:16 |
| ufs-iommu-identity-20261114-r1 | 560746 B | 26 | 2026-11-14 05:18:29 | KEEP-EVIDENCE | porting.toml:452; docs/disk-cleanup-review-20261123.md:82 |
| ufs-controlled-provider-lifecycle-20261113-r1 | 538906 B | 23 | 2026-11-30 21:53:08 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:347; docs/usb0-smmu-evidence-20261201.md:16 |
| ramoops-20261201-pass1 | 516542 B | 3 | 2026-12-01 00:36:59 | DELETABLE | unreferenced |
| enuma-gop-legacy-20261114-r2 | 512455 B | 36 | 2026-11-30 21:51:46 | KEEP-EVIDENCE | docs/apple-arm-io-device-20261123.md:50; docs/disk-cleanup-review-20261123.md:68; docs/enuma-gop-r5-device-observation.md:75 |
| ufs-media-panel-20261130-pass1 | 487380 B | 56 | 2026-11-30 00:31:33 | CLAIM-PROTECTED | UniXNU-enuma/.cache/ufs-media-panel-boot-b-20261130-d7f3a17db43f4c2cba515cbfa4ef4e4b.claimed |
| ufs-allocation-full-independent-verify-20261114-r1b | 471411 B | 12 | 2026-11-30 21:52:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:345 |
| bootprogress-upstream-20261126 | 468321 B | 11 | 2026-11-26 00:45:23 | KEEP-EVIDENCE | porting.toml:1502; docs/bootprogress-source-provenance-20261126.md:36; docs/worktree-backlog-20261128.md:19 |
| bootprogress-run-state-20261126-r7 | 448384 B | 12 | 2026-11-26 14:20:37 | DELETABLE | unreferenced |
| r43-host-format-smoke (file) | 399752 B | 1 | 2026-11-22 22:54:49 | DELETABLE | unreferenced |
| smmu-prepare-final-check-20261114 | 388209 B | 18 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:382 |
| smmu-prepare-final-r2-check-20261114 | 388209 B | 18 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:303 |
| r44-host-fixup-smoke (file) | 386184 B | 1 | 2026-11-22 23:10:11 | DELETABLE | unreferenced |
| smmu-prepare-r3-oracle-probe-20261114 | 349001 B | 14 | 2026-11-14 04:04:58 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:286 |
| smmu-prepare-oracle-seed1-20261114 | 344898 B | 13 | 2026-11-14 03:58:48 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:416 |
| owner-data-config-20261113 | 340475 B | 1 | 2026-11-30 21:51:46 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:105 |
| ufs-sm8250-r66-symbolfix-20261125 | 326450 B | 15 | 2026-11-25 21:08:03 | DELETABLE | unreferenced |
| bootprogress-live-r9-partial-host-check-20261128 | 325576 B | 2 | 2026-11-28 21:29:28 | DELETABLE | unreferenced |
| compile-kern_exec-20261125.log (file) | 321891 B | 1 | 2026-11-25 01:06:21 | DELETABLE | unreferenced |
| bootprogress-live-protocol-check2-20261128 | 321352 B | 2 | 2026-11-28 21:13:48 | DELETABLE | unreferenced |
| bootprogress-run-state-20261126-r2 | 319077 B | 9 | 2026-11-26 14:07:20 | DELETABLE | unreferenced |
| bootprogress-run-state-20261126-r1 | 318562 B | 9 | 2026-11-26 14:06:48 | DELETABLE | unreferenced |
| seed-migration-only-20261130-guest-final | 300893 B | 4 | 2026-11-30 14:04:55 | CLAIM-PROTECTED | UniXNU-enuma/.cache/seed-migration-only-boot-b-20261130-attempt2.claimed; UniXNU-enuma/.cache/seed-migration-only-boot-b-20261130-attempt3.claimed |
| arkv-mig-20261207-t2mlryl6 | 293425 B | 1 | 2026-12-07 14:36:58 | DELETABLE | unreferenced |
| bootprogress-r6-generated-host-20261125 | 286391 B | 8 | 2026-11-25 23:49:21 | DELETABLE | unreferenced |
| smmu-three-id-candidate-20261113 | 278260 B | 35 | 2026-11-30 21:52:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:404 |
| smmu-4k-table-pool-hard-20261114 | 269112 B | 41 | 2026-11-30 21:52:21 | KEEP-EVIDENCE | porting.toml:454; docs/disk-cleanup-review-20261123.md:99 |
| smmu-4k-live-pool-hard-r2-20261114 | 262443 B | 40 | 2026-11-30 21:52:21 | KEEP-EVIDENCE | porting.toml:453; docs/disk-cleanup-review-20261123.md:69 |
| bootprogress-live-protocol-check-20261128 | 255336 B | 2 | 2026-11-28 21:04:36 | DELETABLE | unreferenced |
| smmu-4k-live-pool-hard-20261114 | 251346 B | 37 | 2026-11-30 21:52:20 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:403 |
| production-final-link-20261113-r3 | 235941 B | 26 | 2026-11-30 21:52:08 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:280 |
| bootprogress-display-events-20261126-r1 | 230118 B | 17 | 2026-11-26 12:47:45 | DELETABLE | unreferenced |
| bootprogress-live-stage-check2-20261128 | 222067 B | 23 | 2026-11-28 21:13:50 | DELETABLE | unreferenced |
| bootprogress-live-stage-check-20261128 | 220075 B | 23 | 2026-11-28 21:05:06 | DELETABLE | unreferenced |
| smmu-prepare-range-20261114 | 218811 B | 29 | 2026-11-30 21:52:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:408 |
| bootprogress-live-wait-owner-r11-fixture | 216013 B | 2 | 2026-11-29 18:20:26 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-live-wait-owner-r11-boot-b-20261129-78f978b6648242319ae3c03346163eab.claimed |
| crash-observe-test (file) | 202832 B | 1 | 2026-11-27 12:40:32 | DELETABLE | unreferenced |
| owner-query-dispatch-negative-20261203-r2 | 192715 B | 6 | 2026-12-03 23:38:23 | KEEP-EVIDENCE | porting.toml:280; docs/live-migration-plan-20261202.md:952 |
| owner-query-dispatch-negative-20261203-r1 | 192594 B | 6 | 2026-12-03 23:19:26 | DELETABLE | unreferenced |
| userdata-host-20261112 | 125407 B | 18 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:418 |
| bootprogress-hid-event-20261126-r1 | 120955 B | 8 | 2026-11-26 19:15:27 | DELETABLE | unreferenced |
| gop-cpu-consumer-20261114-r1 | 93978 B | 2 | 2026-11-14 20:29:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:76; docs/repo-diff-implementation-20261123.md:64 |
| shengufs-observation-external-20261203 | 86234 B | 7 | 2026-12-03 06:54:11 | KEEP-EVIDENCE | docs/ufs-observation-external-provider-20261203.md:19 |
| bootprogress-full-r5-test-20261125 (file) | 79264 B | 1 | 2026-11-25 23:32:12 | CLAIM-PROTECTED | UniXNU-enuma/.cache/bootprogress-r5-flash-20261126.claimed |
| verified-root-provider-test4-20261113 | 74031 B | 1 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:421 |
| verified-root-provider-test3-20261113 | 73938 B | 1 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | porting.toml:682; docs/disk-cleanup-review-20261123.md:106 |
| provider-rebuild-20261113 | 73624 B | 1 | 2026-11-30 21:52:09 | KEEP-EVIDENCE | porting.toml:681; README.md:158; docs/disk-cleanup-review-20261123.md:96 |
| bootprogress-live-banner-gate-check-20261128 | 60168 B | 1 | 2026-11-28 20:45:08 | DELETABLE | unreferenced |
| bootprogress-live-banner-test-20261128 | 59912 B | 1 | 2026-11-28 19:24:18 | DELETABLE | unreferenced |
| ls-offline-20261201 | 57680 B | 1 | 2026-12-01 13:58:22 | KEEP-EVIDENCE | docs/ls-empty-store-analysis-20261201.md:14 |
| smmu-prepare-final-r2-independent-verify2-20261114 | 43311 B | 5 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:305 |
| smmu-prepare-range-verify5-20261114 | 41974 B | 4 | 2026-11-30 21:52:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:387 |
| verify-data-seed-receipt-20261113 | 41921 B | 9 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | porting.toml:678; README.md:154; docs/data-store-2gib-analysis.md:229 |
| smmu-route-contexts-rebuild-runner-20261114-r1 | 41613 B | 6 | 2026-11-14 19:20:45 | KEEP-EVIDENCE | porting.toml:662; docs/disk-cleanup-review-20261123.md:79 |
| ufs-iommu-live-r2-verifier-20261114 | 40192 B | 1 | 2026-11-30 21:56:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:327 |
| bootprogress-display-source-20261125 | 34973 B | 4 | 2026-11-25 22:46:22 | KEEP-EVIDENCE | docs/bootprogress-live-banner-20261128.md:124; docs/bootprogress-source-provenance-20261126.md:23; docs/ufs-media-panel-20261130.md:33 |
| ufs-iommu-live-20261114-r2 | 34097 B | 5 | 2026-11-14 06:14:56 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:323 |
| ufs-controlled-provider-design-20261113 | 32744 B | 3 | 2026-11-13 22:20:03 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:426 |
| verified-root-provider-test2-20261113 | 31578 B | 1 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:427 |
| verify-data-store-live-20261201-v-report | 31072 B | 1 | 2026-12-01 18:49:06 | DELETABLE | unreferenced |
| smmu-prepare-range-verify4-20261114 | 28534 B | 3 | 2026-11-30 21:52:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:400 |
| smmu-prepare-range-verify3-20261114 | 28534 B | 3 | 2026-11-30 21:52:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:401 |
| smmu-prepare-range-verify2-20261114 | 28534 B | 3 | 2026-11-30 21:52:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:425 |
| verify-owner-query-host-20261113-fresh | 24172 B | 3 | 2026-11-30 21:56:39 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:419 |
| owner-query-host-check-20261113 | 24070 B | 3 | 2026-11-30 21:52:08 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:420 |
| verify-core-newheaders.log (file) | 19035 B | 1 | 2026-12-07 01:36:12 | DELETABLE | unreferenced |
| enu-gpt-raw-v1-historical-fixture.bin (file) | 17080 B | 1 | 2026-11-30 19:48:59 | KEEP-EVIDENCE | docs/store-gpt-raw-bundle-20261130.md:34 |
| ufs-early-takeover-boundary-20261114 | 16947 B | 2 | 2026-11-14 02:52:05 | KEEP-EVIDENCE | porting.toml:666; README.md:134; docs/disk-cleanup-review-20261123.md:109 |
| owner-verified-block-20261203 | 16384 B | 1 | 2026-12-03 23:49:16 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:604 |
| verified-root-provider-test-20261113 | 14756 B | 1 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:431 |
| smmu-prepare-range-verify-20261114 | 13395 B | 1 | 2026-11-30 21:52:23 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:430 |
| ufs-allocation-facts-20261114-r2 | 13174 B | 5 | 2026-11-14 10:49:36 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:313 |
| bootprogress-legacy-open-20261126-prep | 12477 B | 2 | 2026-11-26 21:13:19 | DELETABLE | unreferenced |
| userdata-verification-20261112 | 11429 B | 3 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:428 |
| verify-data-arkv-logs | 11180 B | 6 | 2026-12-01 22:03:36 | DELETABLE | unreferenced |
| smmu-prepare-final-r3-20261114 | 9355 B | 3 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:283 |
| verify-fresh-20261113 | 7874 B | 3 | 2026-11-13 11:44:22 | KEEP-EVIDENCE | porting.toml:292; README.md:158; docs/disk-cleanup-review-20261123.md:107 |
| ufs-issuer-lifecycle-20261114-r2 | 7859 B | 1 | 2026-11-14 06:30:17 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:328; docs/usb0-smmu-evidence-20261201.md:16 |
| smmu-prepare-final-r2-20261114 | 7522 B | 3 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:302 |
| ufs-issuer-lifecycle-20261114-r1 | 7227 B | 1 | 2026-11-14 06:23:54 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:356 |
| run-live-observation-20261203.py (file) | 6980 B | 1 | 2026-12-03 07:26:27 | KEEP-EVIDENCE | docs/live-observation-20261203.md:18 |
| boot-entry-contract-20261114 | 6929 B | 1 | 2026-11-14 00:54:10 | KEEP-EVIDENCE | README.md:134; docs/disk-cleanup-review-20261123.md:110 |
| enuma-eperm-cap-control-hwi6pboa | 5942 B | 1 | 2026-12-07 19:07:12 | DELETABLE | unreferenced |
| enuma-eperm-probe-8ba6e49i | 5942 B | 1 | 2026-12-07 19:06:14 | DELETABLE | unreferenced |
| ufs-allocation-facts-r2-independent-verifier-20261114a | 5938 B | 3 | 2026-11-30 21:52:25 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:314 |
| smmu-prepare-disasm-20261114 | 5720 B | 3 | 2026-11-30 21:52:21 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:434 |
| smmu-4k-live-pool-hard-r2-verifier-20261114 | 5381 B | 2 | 2026-11-30 21:52:21 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:301 |
| verified-root-partial-link-20261113 | 5307 B | 1 | 2026-11-30 21:56:33 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:415 |
| verify-core-newheaders.sh (file) | 5237 B | 1 | 2026-12-07 01:24:35 | DELETABLE | unreferenced |
| smmu-4k-table-pool-verifier-20261114a | 5230 B | 2 | 2026-11-30 21:52:21 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:409 |
| arkv-deferred-bootstrap-node-20261208-r2 | 4888 B | 6 | 2026-12-08 16:32:50 | DELETABLE | unreferenced |
| seed-role-20261130 | 4735 B | 2 | 2026-11-30 19:24:02 | DELETABLE | unreferenced |
| smmu-4k-bind-20261114 | 4701 B | 4 | 2026-11-30 21:52:20 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:432 |
| smmu-prepare-final-20261114 | 4229 B | 2 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:436 |
| arkv-deferred-bootstrap-node-20261208 | 4022 B | 6 | 2026-12-08 16:20:38 | DELETABLE | unreferenced |
| bootprogress-proc-events-20261126-r5-audit | 3627 B | 1 | 2026-11-26 11:29:07 | KEEP-EVIDENCE | porting.toml:1263; docs/bootprogress-proc-events-20261126.md:180 |
| owner-keys | 3504 B | 3 | 2026-11-13 11:12:22 | KEEP-EVIDENCE | README.md:158; docs/verified-root-provider-20261203.md:19 |
| arkv-pmgr-bootstrap-20261208-r2 | 3500 B | 6 | 2026-12-08 15:51:57 | DELETABLE | unreferenced |
| data-arkv-pc-20261201-pass1.log (file) | 3415 B | 1 | 2026-12-01 21:48:02 | DELETABLE | unreferenced |
| bk-definition-direct-20261204-r1 | 3409 B | 1 | 2026-12-04 10:35:49 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:978 |
| arkv-pmgr-bootstrap-20261208-r1 | 3391 B | 6 | 2026-12-08 15:47:47 | DELETABLE | unreferenced |
| ufs-iommu-live-postcheck-20261114-r1 | 3332 B | 2 | 2026-11-30 21:56:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:354 |
| verify-data-store-live-20261201-v-on1.log (file) | 3055 B | 1 | 2026-12-01 18:46:38 | DELETABLE | unreferenced |
| verify-data-store-live-20261201-v-on2.log (file) | 3055 B | 1 | 2026-12-01 18:47:32 | DELETABLE | unreferenced |
| verify-data-seed-ci-20261113 | 3054 B | 1 | 2026-11-13 14:02:53 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:438 |
| data-arkv-pc-20261201-off.log (file) | 2892 B | 1 | 2026-12-01 21:47:07 | DELETABLE | unreferenced |
| verify-data-store-live-20261201-v-off.log (file) | 2854 B | 1 | 2026-12-01 18:45:39 | DELETABLE | unreferenced |
| smmu-4k-bind-debug-20261114 | 2413 B | 2 | 2026-11-30 21:52:20 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:410 |
| seed-ls-stream-20261201.py (file) | 1814 B | 1 | 2026-12-01 02:01:39 | DELETABLE | unreferenced |
| arkv-deferred-bootstrap-20261208-r2 | 1721 B | 2 | 2026-12-08 16:31:11 | DELETABLE | unreferenced |
| production-final-link-20261113-r2 | 1678 B | 1 | 2026-11-30 21:52:08 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:297 |
| smmu-prepare-disasm-check-20261114 | 1337 B | 1 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:437 |
| smmu-prepare-disasm-check2-20261114 | 1337 B | 1 | 2026-11-30 21:52:22 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:435 |
| arkv-deferred-bootstrap-20261208 | 1288 B | 2 | 2026-12-08 16:18:42 | DELETABLE | unreferenced |
| owner-policy-fix-20261113 | 1269 B | 1 | 2026-11-13 11:36:34 | DELETABLE | unreferenced |
| compile-kern-exec-r67.py (file) | 1119 B | 1 | 2026-11-25 00:53:53 | DELETABLE | unreferenced |
| bootprogress-display-build-20261125 | 1101 B | 3 | 2026-11-25 22:46:31 | DELETABLE | unreferenced |
| smmu-route-contexts-candidate-20261114-r2-verifier-20261114-protocol | 985 B | 1 | 2026-11-30 21:52:24 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:308 |
| bootprogress-live-banner-nontty-test-20261128 | 976 B | 1 | 2026-11-28 20:43:35 | DELETABLE | unreferenced |
| seed-ls-directories-20261201-guest | 689 B | 1 | 2026-12-01 00:21:48 | KEEP-EVIDENCE | docs/seed-ls-directories-20261201.md:47 |
| verify-data-store-live-20261201-v-test.log (file) | 656 B | 1 | 2026-12-01 18:44:40 | DELETABLE | unreferenced |
| sandbox-stage1-runtime-20261207 | 498 B | 1 | 2026-12-07 18:56:01 | DELETABLE | unreferenced |
| sandbox-stage1-20261207 | 490 B | 1 | 2026-12-07 18:53:14 | DELETABLE | unreferenced |
| verify-artifacts-independent-20261114 | 187 B | 1 | 2026-11-14 13:06:52 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:439 |
| inspect-cmds.py (file) | 185 B | 1 | 2026-11-25 00:53:39 | DELETABLE | unreferenced |
| bk-input-preflight-20261204-r1 | 102 B | 1 | 2026-12-04 22:21:04 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:1180 |
| hook-check-20261125.txt (file) | 26 B | 1 | 2026-11-25 00:50:41 | DELETABLE | unreferenced |
| smmu-route-contexts-rebuild-stage-selfcheck-20261114-r1-file (file) | 14 B | 1 | 2026-11-14 19:18:38 | DELETABLE | unreferenced |
| ufs-sm8250-ipc2-20261125-r67 | 12 B | 2 | 2026-11-25 01:06:21 | DELETABLE | unreferenced |
| arkv-node-apple-inputs-20261208-r1 | 8 B | 2 | 2026-12-08 19:03:19 | DELETABLE | unreferenced |
| arkv-cc-kext-node-20261207-ulf9fCgw | 0 B | 0 | 2026-12-07 14:33:22 | DELETABLE | unreferenced |
| seed-ls-directories-20261201-small | 0 B | 1 | 2026-12-01 01:14:47 | CLAIM-PROTECTED | UniXNU-enuma/.cache/seed-ls-dirs-20261201.claimed |
| seed-ls-directories-20261201-transfer | 0 B | 1 | 2026-12-01 00:25:48 | CLAIM-PROTECTED | UniXNU-enuma/.cache/seed-ls-dirs-20261201.claimed |
| seed-migration-only-20261130-guest | 0 B | 0 | 2026-11-30 14:03:18 | CLAIM-PROTECTED | UniXNU-enuma/.cache/seed-migration-only-boot-b-20261130-attempt2.claimed; UniXNU-enuma/.cache/seed-migration-only-boot-b-20261130-attempt3.claimed |
| production-final-link-20261113 | 0 B | 0 | 2026-11-13 11:58:21 | DELETABLE | unreferenced |
| arkv-ubc-20261207-8Jsx3mqz | 0 B | 0 | 2026-12-07 14:40:30 | DELETABLE | unreferenced |
| live-migration-check-20261206-r1 | 0 B | 0 | 2026-12-06 23:24:04 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:29 |
| arkv-definition-attempt-20261207-UKWMGbR1 | 0 B | 0 | 2026-12-07 03:20:48 | KEEP-EVIDENCE | docs/live-migration-plan-20261202.md:145 |
| fastboot-fetch-20261130-r1 | 0 B | 2 | 2026-11-30 21:46:05 | KEEP-EVIDENCE | docs/twrp-gpt-device-20261130.md:99 |
| data-arkv-pc-20261201-pass2.log (file) | 0 B | 1 | 2026-12-01 21:48:02 | DELETABLE | unreferenced |
| ufs-allocation-full-independent-verify-20261114-r1 | 0 B | 0 | 2026-11-14 11:41:35 | KEEP-EVIDENCE | docs/disk-cleanup-review-20261123.md:344 |
| arkv-xnu-objects-20261207-6mcgvzIV | 0 B | 0 | 2026-12-07 14:41:26 | DELETABLE | unreferenced |
| arkv-ordered-final-20261207-scpyYkuK | 0 B | 0 | 2026-12-07 14:37:56 | DELETABLE | unreferenced |
| arkv-mig-definition-20261207-nz1r6nnl | 0 B | 0 | 2026-12-07 14:37:54 | DELETABLE | unreferenced |
