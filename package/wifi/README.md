# enuma Wi-Fi Driver Base (`SM8250-AC` PCIe0 + `QCA6390` MHI/QRTR)

> 独立开发于 `package/wifi/`，面向小米平板 5 Pro 5G（`enuma`，SM8250-AC / kona）。

## 1. 硬件参数来源（已核对实机 Stock DTB）

来自 `.cache/firmware/dtb/sm8250-xiaomi-enuma.dts`：

| 节点 / 属性 | 基址 / 值 | 说明 |
| --- | --- | --- |
| `qcom,pcie@1c00000` (`parf`) | `0x01C00000` (`0x3000`) | Qualcomm PCIe0 PARF 控制区 |
| `qcom,pcie@1c00000` (`phy`) | `0x01C06000` (`0x1000`) | QMP v4 PCIe0 PHY（`status=0x814` bit 6） |
| `qcom,pcie@1c00000` (`dm_core`) | `0x60000000` (`0xF1D`) | DWC PCIe RC DBI / Root Port 配置 |
| `qcom,pcie@1c00000` (`elbi`) | `0x60000F20` (`0xA8`) | ELBI (`SYS_CTRL=0x04`, `SYS_STTS=0x08`) |
| `qcom,pcie@1c00000` (`iatu`) | `0x60001000` (`0x1000`) | DWC Unroll iATU（Outbound MEM/CFG0） |
| `qcom,pcie@1c00000` (`conf` / `mem`) | `0x60100000` (`0x100000`) / `0x60300000` (`0x3D00000`) | ECAM 配置窗口 / 32-bit BAR0 空间 |
| `qcom,pcie0_msi@17a10040` | `0x17A10040`（SPI `0x300..0x31F`） | 32 路 MSI Doorbell（GICv3 SPI 768..799） |
| `apps-smmu@15000000` | SID RC=`0x1C00`, EP=`0x1C01` | `cnss_pci_iommu_group` IOVA `0xA0000000..0xB0000000` |
| `qcom,gdsc@16b004` (`pcie_0_gdsc`) | `0x0016B004` | GCC PCIe0 GDSC |
| GPIO (`pinctrl@f000000`) | `PERST#=79`, `CLKREQ=80`, `WAKE=81`, `WLAN_EN=20`, `BT_EN=21`, `SW_CTRL=124` | TLMM 引脚编号 |

## 2. 模块文件

- `Sm8250Pcie.h` / `Sm8250Pcie.c`：纯 C11 SM8250 PCIe0 RC + iATU + ECAM + EP BAR0/MSI 抽象层（主机可编译测试）。
- `Qca6390Wifi.h` / `Qca6390Wifi.c`：纯 C11 QCA6390 BHI 固件加载 + MHI v1.0 通道/事件环 + QRTR v1 协议层（主机可编译测试）。
- `EnumaWifiDriver.cpp`：XNU IOKit 胶水层，映射 MMIO 窗口与 DMA 缓冲并启动 `enuma_wifi_start()`。
- `test_wifi.c`：主机端单元测试（覆盖 PCIe0 RC 初始化、EP 枚举/BAR0/MSI、BHI/MHI 状态机、IPCR 环与 QRTR 编解码及错误路径）。

## 3. 所需 `QCA6390` 固件清单（仅放 `.cache/firmware/ath11k/`，禁止入库）

从 `enuma` 原厂镜像（`vendor` / `vendor_dlkm` / `firmware`）提取并放置到：
`UniXNU-enuma/.cache/firmware/ath11k/QCA6390/hw2.0/`

| 文件名 | 用途 | 阶段 |
| --- | --- | --- |
| `amss.bin` | QCA6390 主运行固件（BHI 加载至 `MHI_EE_AMSS`） | 必需 |
| `m3.bin` | QCA6390 M3 辅核固件（QMI `WLFW_MSA_READY` 后加载） | 必需 |
| `board-2.bin` | 板级 BDF 射频校准数据（`bus=pci`） | 必需 |
| `regdb.bin` | 无线电管理域规则库 | 推荐 |

## 4. 集成到 `profiles/enuma/real-bindings.py` 的入口签名

```c
// 由 EnumaWifiDriver.cpp 导出（C 链接）：
void enuma_wifi_start(void);
int enuma_wifi_is_ready(void);
extern volatile uint32_t enuma_wifi_diag[8];
```

后续在 `profiles/enuma/real-bindings.py` 中按 `EnumaTouchDriver.cpp` / `Nvt36523.c` 模式接入：
1. `shutil.copyfile(wifi_dir / "Sm8250Pcie.h", out / "Sm8250Pcie.h")` 与 `Qca6390Wifi.h`
2. `compile_c(record, wifi_dir / "Sm8250Pcie.c", out / "Sm8250Pcie.o", (out,), call)` 与 `Qca6390Wifi.c`
3. `hid["compile_cxx"](record, wifi_dir / "EnumaWifiDriver.cpp", out / "EnumaWifiDriver.o", out, call)`
4. 将 `Sm8250Pcie.o`、`Qca6390Wifi.o`、`EnumaWifiDriver.o` 打包进 `libShengHidInputStandin.a`（或独立 Wi-Fi 归档），并在内核启动后调用 `enuma_wifi_start()`。

## 5. 尚未具备的外部条件（上机前需补齐）

1. **时钟与复位**：`GCC` 下的 `pcie_0_pipe_clk`、`pcie_0_aux_clk`、`pcie_0_cfg_ahb_clk`、`pcie_0_mstr_axi_clk`、`pcie_0_slv_axi_clk`、`pcie_0_core_reset`、`pcie_0_phy_reset`。
2. **电源轨**：`vreg-1p8`、`vreg-0p9`、`vreg-cx` 及 QCA6390 专属 PM8008/RPMh 电源轨（`vdd-wlan-aon/dig/io/rfa1/rfa2`）。
3. **TLMM GPIO 映射**：`gpio79`（`PERST#`）与 `gpio20`（`WLAN_EN`）的 kona TLMM tile 物理偏移。
4. **SMMU-500**：`apps-smmu@15000000` 对 StreamID `0x1C01` 的 Context Bank 映射或旁路配置（当前 `qca_dma_alloc` 假设 1:1 物理/IOVA）。
5. **固件镜像注入**：将 `amss.bin` / `m3.bin` / `board-2.bin` 通过构建脚本或根文件系统传入 `qca6390_bhi_load_firmware()`。
