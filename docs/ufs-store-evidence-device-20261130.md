# enuma ENUSTOR1 维护取证：审验与设备记录

## 写前审验与授权

用户授权唯一确认的 enuma 单次刷写 `boot_b`、单次重启采集；不刷
其他分区、不重试、不对 nuwa 写入或改变其状态，不开启介质写或
flush。审验对象为提交 `86fff6769cbbaf0b400521039e346d9654a55fe4`
及 `out/ufs-store-evidence-20261130-f/boot.img`，169,951,232 B，
SHA-256 `77b2bd9af854fc9aab04db8e847da9ba903b2006dbc88e1afc20e2b603930d58`。

主控提供 `deep_reviewer` `ses_dddca4b8fffeCn2TCH4w8gNqoZ`
**PASS WITH CONDITIONS**，仅限该哈希、原维护参数、唯一 enuma 与
当轮授权；`verifier` `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：
两目录镜像同哈希、23 项及 3 种媒体配置测试、调用图、宏关闭对照和
48 区域记录检查通过。High 修复 `7d6c73d7` 只改主机签发路径及
其测试、文档和记录，不改目标端镜像；源码涉及 `sign_maintenance()`、
`maintenance_body()` 和 `_validate_terminal()`，未提供该修复的
独立复审结论。细节见 `docs/store-evidence-isolation-20261130.md`。

采集完成必须在同一次启动取得完整九行 `ENUSTOR1_MAINT`：一行
geometry、七项完整摘要及
`terminal acquisition-complete; offline validation required; no grant`。
`MEDIA complete` 单独不算完成；`denied`、timeout、poison、缺行、
摘要截断、只有 MEDIA 或 root-wait 即停、不重试，意外发布 UFS 根
窗口亦停止。root-wait 本身不是采集完成证据。完整摘要和影像只留
本地受限证据，不入 Git；不得拼接不同启动的记录。

九行只是采集完成，不是离线验证、签发、介质写/flush、`storeBound`
或 mode 1/2 准入；不证明持久 Data 或正式阶段通过。写前登记时自检
指定镜像大小与哈希匹配，尚未识别设备、创建本轮 claim、刷写或重启。
