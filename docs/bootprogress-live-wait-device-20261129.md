# live banner 等待链 r8 审验与设备记录（2026-11-29）

`self-checked`：以下最终审验由主控提供；本记录创建时尚未接设备、刷写或
创建 claim。用户授权仅一次 `boot_b` 刷写，**不重启**；banner 和等待链未验证。

## 最终审验（主控提供）

审验对象为提交 `6561954bd0043233930d6868409a58c4cfc4e66f` 和镜像
`out/bootprogress-live-wait-20261129-r8/boot.img`，169,951,232 B，
SHA-256 `6f803d3be1270df291a8452148cc1baf7b4f35e9a77de66557d78a7d1237e1fe`。

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ`：
  **PASS WITH CONDITIONS**，无必须修改代码项；链头身份、exec/PID
  复用、用户缺页、共享 gate、映射三态及 22 行布局闭合。放行仅限该哈希的
  一次诊断；若出现 `stop outside bound provider/family gate`、
  `non-waitable or recursive stop` 等 panic，立即终止且不重试。
  `WAIT_CHANGED`、`busy`、`stale`、横幅未出现或半屏更新不能单独确认或
  排除依赖。
- 独立 `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv`：**PASS**；
  新输出目录构建得到上述大小和同一哈希，`reproduce.json` 的 `same_path`
  和 `identical` 均为 true；fixture、ABI 358 槽及记录检查 43 区域通过。
  这些结果为主控转述，不是本记录作者复跑。

## 当轮授权与待执行门禁

用户授权仅对唯一确认的 enuma 执行一次 `fastboot -s <enuma> flash boot_b`
指定镜像；写前复核设备身份、槽、解锁状态、分区容量及镜像大小和哈希，
新建独立 claim。禁止重试、刷其他分区或操作 nuwa；**不执行 reboot**。
本记录创建时设备尚未识别，刷写、设备回读及运行时观察均未执行。
