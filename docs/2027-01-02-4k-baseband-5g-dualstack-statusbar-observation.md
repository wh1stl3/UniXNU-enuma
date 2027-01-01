# 2027-01-02 4K `enuma` 基带 `#23`：5G NR SA + OEM IPv4v6 双栈 + 动态 5G/4G 状态栏图标观测报告

## 摘要
- **目标设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / 外挂 PCIe SDX55M / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）
- **当前验证配置**：`Mav16 (J121AP / iPad7,2)` 稳定基线，`enuma-baseband=1 enuma-bb-cc=1`（按当前基带联调阶段保持开启；`Mav20` 残留占位目录与死代码已清理，回收 ~508 KB）
- **已闭环成果**：
  1. **5G NR SA 真实驻网**：`BB st=8 rc=0`、`sah=6`、`cli=60..61`、`sim=1/1/1`、`nas=1/12`（NR5G）、运营商名与信号格正常；
  2. **OEM IPv4v6 双栈高速移动数据**：用户实测 IPv6 **318.67 Mbps 下载 / 25.72 Mbps 上传（55.0 ms / 5.77 ms 抖动）**，IPv4 **203.48 Mbps 下载 / 22.02 Mbps 上传（32.0 ms / 7.70 ms 抖动）**，Safari 与 B站 HD 稳定流畅；
  3. **动态 `5G`/`4G` 状态栏图标**：新增只读零 PII `sysctl hw.enuma_bb_rat`（更新于 QMI NAS `0x0024`，`12=NR5G`, `8=LTE`, `0=none`）与 4K 签名 dylib `libenuma_bb_sb_hook.dylib`（独立 union-mount 至 `/usr/lib`，与 `appsync` 解耦，零磁盘 I/O，hook `STMutableTelephonyStatusDomainSIMInfo` / `STTelephonyStatusDomainSIMInfo` / `_UIStatusBarCellularItem`），实机 **`rat=12/478`、`p=10`、`SpringBoard` 0 崩溃**，用户已目视确认状态栏显示 **`5G`**（`120 Hz` 与壁纸完全正常）；
  4. **诊断与能力位**：新增无截断 `COM4 wms` 命令并开启 ADT `product/sms=1`，实机 `CommCenter` / `MobileSMS` / `SpringBoard` 零崩溃。
- **隐私脱敏**：本文档与全部源码/串口输出均严格 **零 PII**（不包含任何真实 IPv4/IPv6 地址、DNS 地址、IMEI、ICCID、IMSI、手机号、短信正文、Cell-ID 或经纬度坐标），且对物理 `modemst1`/`modemst2`/`fsg`/`persist`/`efs` 分区保持绝对零写入。

---

## 1. 为什么保持 `Mav16 (J121AP)` 并放弃 `Mav20 (J518AP)` 全局切换
- 静态反汇编 `dyld_shared_cache` 确认：
  - `Mav20`（`radioType in [8..13]`）下 `capabilities::updater::shouldStripFDRDataOnAP()` 返回 `1`，强制 `BBUEUR20UpdateSource` 校验 `apticket.der`（`SHA-384 == /chosen/boot-manifest-hash`）与苹果工厂 FDR 校准，非苹果硬件在 `sahara` 握手前直接中止；
  - 全局将机型改为 `J518AP / iPad13,5` 还会导致 `PosterBoard` 触发 `AGXDeviceUserClient` 管线异常（壁纸缺损、掉帧、温度升至 `71°C`）。
- 回退至 `Mav16 (J121AP / iPad7,2)` 后，画面流畅度与壁纸立即恢复正常（`GPU st=10 pub=1 lvl=1 busy=0`，`T=62/50/32`），且底层已通过 SDX55M 原生运行 **5G NR SA**（`nas=1/12`）。

---

## 2. 动态 `5G`/`4G` 状态栏图标实现与实机证据
- **内核只读遥测**：`EnumaCommCenterBridge.cpp` / `EnumaCommCenterPdp.cpp` 暴露 `SYSCTL_PROC` `hw.enuma_bb_rat`（仅读），原子统计用户态读取次数 `g_enuma_bb_rat_reads` 并在 `BB_CC` 打印 `rat=<val>/<reads>`。
- **`SpringBoard` 轻量注入**：`package/baseband/enuma_bb_sb_hook.c` 编译为 4K 页 ad-hoc 签名 `libenuma_bb_sb_hook.dylib`（`-Wall -Wextra -Werror`，无 `-Wno-*`，无 Foundation/UIKit 依赖，零磁盘 I/O），放在独立 overlay 目录 `baseband/lib/` 并 union-mount 至 `/usr/lib`，在 `enuma-bb-cc=1` 时独立于 `appsync_enabled()` 注入 `SpringBoard`：
  - `-[STMutableTelephonyStatusDomainSIMInfo setDataNetworkType:]`：`6..9` 且 `rat == 12` 时提升为 `11`（`STTelephonyDataNetworkType5G`）；
  - `-[STTelephonyStatusDomainSIMInfo dataNetworkType]`：返回值 `6..9` 且 `rat == 12` 时返回 `11`；
  - `-[_UIStatusBarCellularItem _stringForCellularType:]`：`5..9` 且 `rat == 12` 时改为 `10`（`5G`）；
  - `rat == 8`（LTE）或 `0`（无服务）原样透传。
- **实机验证**（脱敏）：
  - 诊断轮次：`init=1 h1=1 h2=1 h3=1 rat=12 err=0 c1=36 c2=441 c3=0 last_t1=6 last_t2=0 last_t3=0 p=10`，`BB_CC ... rat=12/478`；
  - 用户目视确认右上角显示 **`5G`**，`SpringBoard` **0 崩溃**；
  - 清理临时诊断文件写入后重编，零磁盘 I/O 开销。

---

## 3. 短信（WMS）与个人热点的精确根因定位（留待后续专题）
### 3.1 5G SA 短信（`SMS-over-IMS`）
- 实机 `COM4 wms` 抓包确认 `CommCenter` 与 SDX55M 初始化全部 `e0`（`QMI_ERR_NONE`）：
  - `BB_CC_WMS wms=9/14 t0:0x38/e0 t0:0x5c/e0 t2:0x5c/e0 t2:0x38/e0 t4:0x5d/e0 t4:0x5d/e0 t4:0x5d/e0 t4:0x5d/e0 t0:0x43/e0 t2:0x43/e0 t0:0x43/e0 t2:0x43/e0`
- 外部测试短信发送后 `wms=9/14` 计数未增长，modem 未收到核心网下发的 QMI WMS 报文。
- **根因**：中国电信 5G SA（纯分组域，无 2G/3G CS 域）短信走 **SMS-over-IMS**，必须建立第二路 QMAP mux `pdp_ip1`（`ims` APN）+ `ipsec` ESP + SIP `IMS registered for SMS`；同时 iPadOS 17.7.11 官方 iPad 形态需额外打通 `CommCenter` / `imagent` 短信路由。

### 3.2 个人热点（Personal Hotspot）
- **UI 鉴权层**：「若要启用用户该账户的个人热点，请联系中国电信」来自 `CommCenter` / `CarrierBundle` 运营商热点鉴权校验。
- **底层数据通路**：当前 `package/wifi/` 下 QCA6390 驱动仅实现 STA 客户端模式（`en0`），尚未实现 SoftAP 模式（`ap1` / WMI `VDEV_TYPE_AP` / Beacon / WPA2 AP 握手），USB 亦仅实现 `COM4` 串口（无 USB NCM/ECM）；后续需补齐 QCA6390 `ap1` SoftAP + `pdp_ip0 <-> ap1` NAT 转发。
