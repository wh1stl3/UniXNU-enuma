# enuma media-id 终止式探针：审验与设备记录

## 最终审验与写前状态

用户本轮仅授权对唯一确认的 enuma 单次刷写 `boot_b`，**不重启、不
启动探针**；不刷其他分区、不重试、不对 nuwa 写入或改变其状态。
审验对象为提交 `67a5b57a86a9e81de1c3bf5ac5f571ee7380195b` 与镜像
`out/ufs-media-id-probe-20261130-a/boot.img`，169,951,232 B，
SHA-256 `4e30004fec2402e40a214617d2fb397999a15a30614982316f5c76b35d34e29e`。

### 最终审验（用户提供）

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对上述提交
  和镜像给出 **PASS WITH CONDITIONS**：放行单次终止式取样，仅限该
  哈希、包内参数、唯一 enuma 和当轮一次启动。本轮用户仅授权刷写，
  审验结论不是启动或重启授权。
- 后续观察成功须捕获 `ENUMA_MEDIA_ID TERMINAL complete` 及 VID、
  serial 内容字节数、spec 和 64 个十六进制字符的摘要；`TERMINAL denied`、
  poison、timeout、误入 root 或缺终态即停止，不重试。serial 字段是
  内容字节数，不是原始 serial。
- 一个 warm 会话只取一个样本，不能据此认定跨启动稳定；不签发
  ENUSTOR1、不置 `storeBound`、不开 mode 1/2，不改变默认准入。
- `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：
  两目录 boot 镜像均为上述大小和哈希；宏关闭的反汇编/重定位归一化
  后同 r64，`startRoot` 调用边正确，记录检查 48 区域通过。审验结果
  为用户提供，登记者未复跑构建或审查。

登记时主机自检指定镜像大小与 SHA-256 匹配；未枚举设备、未建新
claim、未刷写或重启。写前仍须逐台只读确认唯一 enuma，核对槽、
解锁、容量和镜像，再新建独立 claim；写后保持 fastboot，不重启。
