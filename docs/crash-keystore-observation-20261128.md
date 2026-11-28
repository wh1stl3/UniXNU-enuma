# 崩溃与 AppleKeyStore 观察（2026-11-27/28）

`self-checked`，以下实机记录和审查归属由主控提供；本次整理未访问设备、
未重新核读影像。影像不入库，阶段不提升。

## 可对应镜像的观察

时间为 +08:00；镜像文件哈希由本次整理只读核对。

| 候选及 boot.img SHA-256 | 刷写、重启 | 主控转述的观察 | 相对指定基线的变量 |
| --- | --- | --- | --- |
| seedfix-display-chain r1 `7b0356125af4e5dd1d22fb316bd6a60ab11c8392a24307a3273248a948050b6f` | 11-27 01:18、01:18 | `mobileactivationd` 反复 `st=5 sig=5`，两次 pid 143/145，PC 尾 `ac0`；显示链全 `unknown` | 相对 display-chain r2 仅替换 seed；见 [主机记录](seedfix-display-chain-host-20261127.md) |
| crash-observe r1 `5af3a277ebdd60063e230a0f3d9e159996dcbd0b111c433a58b223d7e2a45262` | 11-27 13:04、13:26 | `s=5 n=2:5 pc=…ac0`，累计 crash 6→14，`ovf=0`；动态槽仅 `xpcproxy`，`r=4e00` 是 exit 78，非崩溃 | 相对 seedfix-systemgroup r2 只换内核；相对更早 r1 同时换 seed 和内核，非单变量；见 [主机记录](crash-observe-20261127.md) |
| keystore-restore r1 `1390197051b08b42473d8751cbb9ae245e448323aa1ff311faa43a987a4dd97c` | 11-27 22:10 刷写并重启 | 早期输出被 console 洪水顶掉，未捕获 `enuma-aks:`；崩溃签名不变 | 相对 crash-observe r2 只恢复 `bsd_init.o` 的 keystore 宏接线；见 [主机记录](keystore-restore-20261127.md) |
| keystore-panel r1 `0925a3249304b5f99fcb7ea21ffa471608e05f946629085ed9647bb56f8d2a7c` | 11-27 22:51、22:55 | `AKS reg=0 pub=1 match=1 AppleKeyStore aksid=998bcde4175b1d7a`；崩溃仍为 `s=5 n=2:5` | 相对 keystore-restore r1 同时改 AKS 固定行和三组周期输出，属复合观测变更；见 [主机记录](keystore-panel-20261127.md) |

## 判读与边界

- 主控提供的离线判读将 `mobileactivationd` 崩溃定位到
  `_main.cold.5+0x60`，对应 `main:354` 的 `Migration failed.`；本次整理未
  独立复算地址映射，migration 内具体失败原因未定。
- 主控提供的观察和分析表明，MCM 使用 UUID 目录且 UUID 为随机 v4；本轮
  靠预先补同名 SystemGroup seed 目录的路线已证伪，不等于所有 seed 或
  migration 问题已解决。
- AKS 行直接支持探针报告的注册返回 0、发布成功和自匹配成功；不单凭该行
  推断所有密钥操作或用户态认证正常。
- 对 11-27 20:39/20:40 的刷写和 `ustate: caching container path` 观察，
  主控给出的路径 `out/seedfix-systemgroup-20261127-r2/boot.img` 与给出的
  SHA-256 `df216ffe…dabc8` 不一致：只读核对前者为
  `e3f86704b44e2d451f4a0912bcf78593091505212870bb31064929980f3812bc`，
  后者对应 `out/crash-observe-20261127-r2/boot.img`，见
  [seed r3 主机记录](crash-observe-seed-r3-20261127.md)。该次观察的镜像
  身份不在此绑定。

## 审查

主控提供：crash-observe 设计由 `deep_reviewer` Neon 给出 PASS WITH
CONDITIONS；r1 候选由 Astra 方案 B 终审 PASS WITH CONDITIONS，未经
`deep_reviewer` 二次审。keystore-restore 和 keystore-panel 的对应 diff 或
设计由 Astra 以 `deep_reviewer` 角色审查，均为 PASS WITH CONDITIONS，
`verifier` 独立复跑对应发布物；具体条件和复跑命令未在本次转述中提供。
主控称 seedfix-systemgroup r2/r3 上机候选经 Astra 审查，r1（34 组）及更早
seedfix 未逐版独立审查。历史 seedfix 主机记录中的方案 A reviewer 与
verifier 结果保留其原有范围。
