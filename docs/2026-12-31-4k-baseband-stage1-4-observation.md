# enuma `#23` 外挂 PCIe SDX55M 5G 基带 Stage 1–4 观测报告

- **日期**：2026-12-31
- **目标平台**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / 外挂 PCIe SDX55M / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）
- **默认开关守卫**：`enuma-baseband=0`（恢复主线默认）、`M1=NO`、`ls_opt=0`、`enuma-cs35-halo=0`、`gpu-bo-contig=0`
- **镜像体积**：`out/current/bootimg-0.bin` = `182,534,144 B`（`174.08 MiB <= 176 MiB`）
- **主机 C 单测**：`PASS=39 FAIL=0`（`test_baseband` 15/15、`test_gnss_loc` 10/10）
- **Python 单测 / 输入门禁 / 记录校验**：`Ran 108 tests OK (skipped=2)`、`541 unique files, 0 failures`、`14 structured areas checked`、`=== ALL_ENUMA_GATES_PASS ===`
- **隐私与安全**：**零物理 UFS 分区写入**（`modemst1`/`modemst2`/`fsg`/`persist`/`efs` 严格只读或纯内存）；**零 PII 泄露**（无 IMEI、ICCID、IMSI、手机号、短信正文、IP、Cell-ID 或经纬度坐标）。

## 阶段达成总览

| 阶段 | 状态 | 核心实证指标（脱敏） |
| --- | --- | --- |
| **Stage 1：突破 OFFLINE / 5G NR 驻网** | **已实机闭环** | `BB_TFTP req=201..202 r=12 w=3 blk=170 err=0`；`DMS 5->0 ONLINE (~560ms)`；`nas_reg=1/1/12`（5G NR）；46 项 QMI 服务在线；`GNSS` 零回归 |
| **Stage 2：MHI `IP_HW0` / QMAP / `pdp_ip0` 真实 5G 联网** | **已实机闭环** | `BB_DATA tx=112/0 rx=93/0 bar0_bad=0 dtx_rc=0`（跨越 64 槽 ring 回绕）；`BB_PDP up=1 ifx=2 mtu=1420 cfg_rc=0 rt_rc=0 \| dns=0/6..11 http=0/200/316..406 tls=0/1/512 burst=5/5` |
| **Stage 3A：`CommCenter` 原生蜂窝集成** | **已实机闭环（驻网+真实运营商+信号格）** | Rounds 18–34 修复 `kern.hv_vmm_present` 隐藏名单、`boot-manifest-hash` 动态读取、`/private/var/wireless` `25:25` 属主、`BB_TX=256`+`enuma_bb_cc_poll()`、`SDX55_IPCR_BUF_SIZE=8192`、NAS `NR5G->LTE` 兼容垫片与驻网后易失性 `0x0033 (0x001C, POWER_CYCLE)`；实机 `op=1/1/1 drop=0/0 qrx=444 sim=1/1/1 esim=1/0/0 wd=0/0:2/5/5 lpref=2/1/0 nas_pref=1/0x001c/0 nas_reg=1/1/8 nas=1/8:2/0:1/1`；锁屏左上角显示真实运营商名、右上角显示真实蜂窝信号格 |
| **Stage 3B：个人热点（`ap1` SoftAP + NAT）** | **待实现** | `Qca6390Wifi.h` 含 `WMI_VDEV_TYPE_AP=1u` 常量；`package/wifi/` 尚未实现 `ap1` SoftAP vdev 与 `pdp_ip0 <-> ap1` NAT 转发 |
| **Stage 4：`QMI WMS (0x05)` 与 3GPP PDU** | **协议栈与 `CommCenter` 转发计数就绪（待人工 SMS 终验）** | `Sdx55QmiWms.{h,c}` 含 `BIND_SUBSCRIPTION (0x004C)`/`SET_EVENT_REPORT`/`EVENT_REPORT_IND`/`LIST_MESSAGES`/`RAW_READ`/`RAW_SEND`/`DELETE` + GSM-7/UCS-2 PDU 与防 PII 单测；`EnumaCommCenterBridge.cpp` 新增脱敏 `wms=%u/%u` 计数；实机 `BB_WMS srv=1 bind=1/0 ev=1/0 uim=0/47:0 nv=0/47:0` |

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

### 3. Stage 3A：`CommCenter` 全链路实机突破（Rounds 18–34）
- **Round 18（`hvg-sysctl-object.py` + `package.py`）**：`libTelephonyUtilDynamic.dylib` 读取 `sysctl("kern.hv_vmm_present")` 判断虚拟机；扩充 `native_vmm_hide_list` 至 1024 字节并加入 `CommCenter`/`abm-helper`/`locationd`/`MobileSMS`/`imagent` 等守护进程，修正 `imeisv` 为 `u32 60`。
- **Rounds 19–26（`EnumaCommCenterBridge.cpp` + `deferred-bootstrap.{c,py}` + `arkv-objects.py`）**：从 `IODeviceTree:/chosen` 读取真实 48 字节 `boot-manifest-hash` 动态挂载 `Mav16` preboot 路径（消除 `ENOENT`）。
- **Round 27（`arkv-objects.py`）**：修正 `/private/var/wireless/...` 目录属主为 `_wireless (25:25)`，打通 `PBL -> Sahara -> QMUX -> DPM/WDA -> ACT`（`cli=54 sah=6 data=3 epfix=61 act=3`）。
- **Rounds 28–29（`Sdx55Mhi.{h,c}` + `EnumaCommCenterBridge.cpp` + `EnumaBasebandDriver.cpp`）**：
  - 将 `BB_TX` 由 `64` 增至 `256`、`SDX55_IPCR_BUF_SIZE` 与 `g_bb_rx_buf`/`g_bb_tx_buf` 由 `4096` 增至 `8192`；
  - 新增 `uint32_t enuma_bb_cc_poll(void)`（保留 `void coachz_baseband_poll(void)` 签名兼容）返回工作量并在 `enuma-bb-cc=1` 下将空转睡眠降至 `2–5 ms`；
  - 增加零隐私 `BB_IPCR_ST`（`ch21`/`er2`/`cc`/`nomem`/`rtx`/`g_st`/`g_ef`/`ee`）与 `BB_QRTR_RX`/`BB_QRTR_TX` 环形头元数据跟踪；
  - **实机立即消除重置循环**：`op=1/1/1 drop=0/0 qrx=299..322 g_st=1 g_ef=0 ee=2`！
- **Rounds 30–31（`EnumaBbData.h` + `EnumaCommCenterBridge.cpp` + `test_gnss_loc.c`）**：
  - 增加零隐私 `sim=`/`esim=`/`wd=`/`nas=`/`nfix=`/`4dc=`/`wds=`/`wms=` 诊断；实锤 `sim=1/1/1 esim=1/0/0 wd=0/0:2/5/5 nas=1/12:0/0:1/1`（`Mav16` / `iPad7,2` 不识别 5G NR SA 的 `radio_if=12` 及空 LTE `TLV 0x19`）；
  - 新增纯 C11 `cbd_nas_nr5g_compat_fix()` 及单测 `test_nas_nr5g_compat_fix()`（覆盖 `0x0024` 与 `0x004D/0x004E` 边界及未注册不伪造断言）。
- **Rounds 32–34（`Sdx55QmiLoc.{h,c}` + `EnumaBasebandDriver.cpp`）**：
  - 新增易失性 `sdx55_probe_encode_nas_set_sys_sel_pref()`（`QMI NAS 0x0033`, `mode_pref=0x001C GSM|UMTS|LTE`, `change_duration=0 POWER_CYCLE`，纯内存零 NV/EFS 写入），在 `DMS ONLINE` 且完成初始注册（`nas_reg==1 && nas_rat==12`）后下发并解码错误码；
  - **Round 34 真机实证**：`lpref=2/1/0`（`QMI_ERR_NONE`）、`nas_pref=1/0x001c/0`、`nas_reg=1/1/8`（REAL LTE REGISTERED）、`BB_CC: op=1/1/1 drop=0/0 qrx=444 sim=1/1/1 esim=1/0/0 wd=0/0:2/5/5 nas=1/8:2/0:1/1 wds=0/0`；锁屏截图（已立即删除）确认左上角显示**真实运营商名**（不再是「无服务」）、右上角显示**真实蜂窝信号格**！
- **Stage 3A/3B 剩余项**：
  - 本轮受限于自动解锁/触摸映射未进入「设置 → 蜂窝网络」关闭 Wi-Fi 触发 `CommCenter` 拉起 `pdp_ip0`（`wds=0/0`），待人工关闭 Wi-Fi 实测蜂窝浏览；
  - Stage 3B 个人热点需后续在 `package/wifi/` 实现 `ath11k` `ap1` SoftAP（`WMI_VDEV_TYPE_AP=1u`）与 `pdp_ip0 <-> ap1` NAT 转发。

### 4. Stage 4：`QMI WMS (0x05)` 与 3GPP PDU
- 新增无 `<stdio.h>` freestanding 模块 `Sdx55QmiWms.{h,c}`，实现 `BIND_SUBSCRIPTION (0x004C)`、`SET_EVENT_REPORT (0x0001)`、`EVENT_REPORT_IND`、`LIST_MESSAGES (0x0031)`、`RAW_READ (0x0022)`、`RAW_SEND (0x0020)`、`DELETE (0x0024)` 及 3GPP TS 23.040 GSM-7/UCS-2 PDU 编解码。
- `test_wms_pdu_and_qmi()` 内置严格防 PII 断言：编码/解码测试手机号与正文后，`sdx55_wms_format_diag()` 绝不含任何号码或正文。
- 实机验证 `BB_WMS srv=1 bind=1/0 ev=1/0 uim=0/47:0 nv=0/47:0`（`BIND_SUBSCRIPTION` 与 `SET_EVENT_REPORT` 均返回 `QMI_ERR_NONE`）；`LIST_MESSAGES` 仍返 `err=47`（MT 短信可经 `EVENT_REPORT_IND` 主动推送），待 Stage 3 `CommCenter` 接入 `QMUX` 后联调「信息」App。

## 后续人工协同与推进清单
1. 启用 `enuma-baseband=1 enuma-bb-cc=1` 后，关闭 Wi-Fi 实测 `CommCenter` 拉起 `pdp_ip0`（观察 `wds > 0`、`pdp0=1/<tx>/<rx>`）蜂窝上网；
2. 补齐 `ath11k` `ap1` SoftAP（`WMI_VDEV_TYPE_AP=1u`）与 `pdp_ip0 <-> ap1` NAT 转发后，使用另一台手机实测连接个人热点上网；
3. 在「信息」App 实机验收真实短信收发（观察脱敏 `wms=<tx>/<rx>` 与 `BB_WMS`，按需排查 `WMS_LIST_MESSAGES err=47`）。
