# enuma `#23` 外挂 PCIe SDX55M 5G 基带 Stage 1–4 观测报告

- **日期**：2026-12-31
- **目标平台**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / 外挂 PCIe SDX55M / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）
- **默认开关守卫**：`enuma-baseband=0`（恢复主线默认）、`M1=NO`、`ls_opt=0`、`enuma-cs35-halo=0`、`gpu-bo-contig=0`
- **镜像体积**：`out/current/bootimg-0.bin` = `182,534,144 B`（`174.08 MiB <= 176 MiB`）
- **主机 C 单测**：`PASS=39 FAIL=0`（`test_baseband` 15/15、`test_gnss_loc` 9/9）
- **隐私与安全**：**零物理 UFS 分区写入**（`modemst1`/`modemst2`/`fsg`/`persist`/`efs` 严格只读或纯内存）；**零 PII 泄露**（无 IMEI、ICCID、IMSI、手机号、短信正文、IP、Cell-ID 或经纬度坐标）。

## 阶段达成总览

| 阶段 | 状态 | 核心实证指标（脱敏） |
| --- | --- | --- |
| **Stage 1：突破 OFFLINE / 5G NR 驻网** | **已实机闭环** | `BB_TFTP req=201..202 r=12 w=3 blk=170 err=0`；`DMS 5->0 ONLINE (~560ms)`；`nas_reg=1/1/12`（5G NR）；46 项 QMI 服务在线；`GNSS` 零回归 |
| **Stage 2：MHI `IP_HW0` / QMAP / `pdp_ip0` 真实 5G 联网** | **已实机闭环** | `BB_DATA tx=112/0 rx=93/0 bar0_bad=0 dtx_rc=0`（跨越 64 槽 ring 回绕）；`BB_PDP up=1 ifx=2 mtu=1420 cfg_rc=0 rt_rc=0 \| dns=0/6..11 http=0/200/316..406 tls=0/1/512 burst=5/5` |
| **Stage 3：`CommCenter` 桥接 + 个人热点** | **内核桥接已落地（UI/热点待前置项）** | `EnumaCommCenterBridge.cpp` / `EnumaBbData.h` / `EnumaCommCenterPdp.cpp` 已通过主机单测与默认静默实机验证（`BB_CC en=0 pub=0`）；待补外部 `Mav16.Release.bbfw` 固件包与 `ath11k` `ap1` SoftAP |
| **Stage 4：`QMI WMS (0x05)` 与 3GPP PDU** | **协议栈已落地（实机事件注册通过）** | `Sdx55QmiWms.{h,c}` 含 `SET_EVENT_REPORT`/`EVENT_REPORT_IND`/`LIST_MESSAGES`/`RAW_READ`/`RAW_SEND`/`DELETE` + GSM-7/UCS-2 PDU 与防 PII 单测；实机 `BB_WMS srv=1 ev=1/0`（`LIST_MESSAGES` 待补 `BIND_SUBSCRIPTION 0x004C`） |

## 关键根因与修复记录

### 1. Stage 1：`DMS op=3 OFFLINE` 与 `band=0x0` 根因
- 外挂 PCIe SDX55M 侧 `rfs_tftp.c` 按非零 QRTR instance ID 查找 TFTP 服务 `0x1000`（`0x0101`/`0x0201`/`0x0301`），此前仅广播 `instance=0` 导致 `BB_TFTP req=0`、MPSS 未加载动态射频 SO（`/readonly/firmware/image/modem_pr/so/581_0_0.mbn`）并回落 `OFFLINE`。
- 在 `EnumaBasebandDriver.cpp` 增加多 instance ID 广播/单播 `bb_qrtr_announce_tftp()` 及 IPCR `START_CHAN` 重试（`150 ms x 3`），并修正 `pdc_hw_id[128]` / `pdc_sw_id[128]` 与 TLV `0x12` 解析。
- 实机复测连续稳定达成 `BB st=8 rc=0`、`BB_DMS_HIST ... 567:0`（`ONLINE`）、`nas_reg=1/1/12`（5G NR）、全频段能力。

### 2. Stage 2：`pdp_ip0` 端到端 5G DNS / HTTP / TLS(HTTPS) 联网
- **Stage 2A**：实现 `QMI WDA (0x1A)`（`ep=3 PCIE`, `iface=4 IP_HW0`, `RAW_IP`, `QMAP`, `dl_max=32/32768`）+ `QMI WDS (0x01)`（`BIND_MUX_DATA_PORT`, `SET_CLIENT_IP_FAMILY_PREF`, `START_NETWORK_INTERFACE`, `GET_CURRENT_SETTINGS`），直发 QMAP IPv4 DNS 探针即获 `an=6..11` 真实应答。
- **Stage 2B**：
  - 新增 `EnumaBbPdpCore.h`（纯 C11 可单测）与 `EnumaBbPdp.cpp`（XNU `ifnet_allocate_extended` raw-IP `pdp_ip0` + `SIOCAIFADDR` + `PF_ROUTE RTM_ADD RTF_IFSCOPE` 默认路由 + 独立内核线程 `IP_BOUND_IF` 跑 UDP DNS / TCP 80 HTTP GET / TCP 443 TLS ClientHello↔ServerHello / 5 轮 HTTP burst）。
  - **关键 bug 修复 1（`dns=-51 ENETUNREACH`）**：`SIOCAIFADDR` 仅建立点对点直连路由，补加 `PF_ROUTE RTM_ADD`（`RTF_UP | RTF_GATEWAY | RTF_STATIC | RTF_IFSCOPE`）后 `rt_rc=0`。
  - **关键 bug 修复 2（`tx=1/17` 第 2 包起假满）**：`Sdx55Mhi.c` `reclaim_outbound_tx()` 在硬件加速通道 `IP_HW0_OUT` 直接上报 `ptr == rbase + wp_idx * 16` 时将 `rp_idx` 越推至 `(wp_idx + 1) % nelem`。修复后严格钳位在 `[rp_idx, wp_idx]` 窗口内，并补 `test_tx_comp_no_overshoot_wp()` 回归单测。
- **实机连续 4 轮验真（含手动 `bb nettest` 跨越 64 槽回绕）**：
  - 第 1 轮（自动）：`BB_PDP up=1 ifx=2 mtu=1420 cfg_rc=0 rt_rc=0 tx=50 rx=45 drop=1 | dns=0/11 http=0/200/402 tls=0/1/512 burst=5/5`
  - 第 2 轮（`bb nettest`）：`BB_PDP up=1 ifx=2 mtu=1420 cfg_rc=0 rt_rc=0 tx=111 rx=92 drop=1 | dns=0/6 http=0/200/406 tls=0/1/512 burst=5/5`（累计 `BB_DATA tx=112/0 rx=93/0 bar0_bad=0 dtx_rc=0 sw100=47/48`）
  - 第 3 轮（WMS 联调回归）：`BB_PDP up=1 ifx=2 mtu=1420 cfg_rc=0 rt_rc=0 tx=50 rx=45 drop=1 | dns=0/6 http=0/200/406 tls=0/1/512 burst=5/5`
  - 第 4 轮（WMS TLV `0x11` 回归）：`BB_PDP up=1 ifx=2 mtu=1420 cfg_rc=0 rt_rc=0 tx=49 rx=52 drop=1 | dns=0/10 http=0/200/316 tls=0/1/512 burst=5/5`

### 3. Stage 3：`EnumaCommCenterBridge` 外挂 PCIe 适配
- 不修改只读 `../UniXNU/drivers/QcomBaseband/`，新增 `EnumaBbData.h`、`EnumaCommCenterPdp.cpp`、`EnumaCommCenterBridge.cpp`：
  - 保留外挂 PCIe SDX55M 原生端点 `{ep_type=3 PCIE, iface_id=4 IP_HW0}`（仅在缺 TLV `0x10` 时自动插入 `{3, 4}`）；
  - 跳过 SoC IPA `DPM_OPEN_PORT (0x2F)`；
  - 优先协商 `QMAP (5)` 并兼容 `QMAPv4 (8)`；
  - 提供脱敏诊断 `BB_CC en=... pub=... srv=... cli=... sah=... data=... epfix=... act=... pdp0=...`，默认未启 `enuma-bb-cc=1` 时静默零冲突。
- **剩余前置项**：本机 `inputs/` 与 `.cache/` 未包含 `iPad7,2 (J121AP)` 的 `Mav16.Release.bbfw` 固件包与 `CommCenter` postponement ticket `text_fixups`；`package/wifi/` 当前仅实现 STA `en0`，个人热点仍需后续补充 `ap1` SoftAP (`WMI_VDEV_TYPE_AP`) 与 NAT 转发。

### 4. Stage 4：`QMI WMS (0x05)` 与 3GPP PDU
- 新增无 `<stdio.h>` freestanding 模块 `Sdx55QmiWms.{h,c}`，实现 `SET_EVENT_REPORT (0x0001)`、`EVENT_REPORT_IND`、`LIST_MESSAGES (0x0031)`、`RAW_READ (0x0022)`、`RAW_SEND (0x0020)`、`DELETE (0x0024)` 及 3GPP TS 23.040 GSM-7/UCS-2 PDU 编解码。
- `test_wms_pdu_and_qmi()` 内置严格防 PII 断言：编码/解码测试手机号与正文后，`sdx55_wms_format_diag()` 绝不含任何号码或正文。
- 实机验证 `BB_WMS srv=1 ev=1/0`（事件注册成功）；`LIST_MESSAGES` 将 `msg_mode` 改为 TLV `0x11` 后由 `err=17 (MISSING_ARG)` 推进为 `err=47`，后续待补 `WMS_BIND_SUBSCRIPTION (0x004C)` 与 `CommCenter` 联调。

## 后续人工协同与推进清单
1. 提供 `Mav16.Release.bbfw`（`iPad7,2` / `J121AP`）外部构建输入及对应 `CommCenter` 兼容性副本（严禁提交进公开仓），开启 `enuma-bb-cc=1` 验证「设置 → 蜂窝网络」显示运营商/信号格/5G/APN；
2. 补齐 `ath11k` `ap1` SoftAP 与 `pdp_ip0 <-> ap1` NAT 转发后，使用另一台手机实测连接个人热点上网；
3. 补齐 `WMS_BIND_SUBSCRIPTION (0x004C)` 后，实机验收「信息」App 真实短信收发。
