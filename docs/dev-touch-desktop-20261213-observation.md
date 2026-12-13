# enuma `dev` 真实 NT36523 触控首进 iPadOS 17.7.11 桌面观察记录（2026-12-13）

## 结论
- 状态：`self-checked`（阶段保持 1–2，待断电冷启持久化交互验收后提升）。
- 在真实 UFS 持久根卷 + 持久 Data Store 上，通过自研 Novatek NT36523 SPI 触控驱动（`package/touch/{Nvt36523.h,Nvt36523.c,EnumaTouchDriver.cpp}`）完成真机芯片识别（`id=236503`）、196KB 固件加载与大端硬件 CRC32 校验启动（`fw_ver=0x1a`），并经 `NativeHidInput`（`sheng-touch-hid=1`）成功在锁屏上滑解锁**首次进入 iPadOS 17.7.11 桌面**，触控坐标与方向准确。

## 产物与刷写
- `out/current/bootimg-0.bin`
  - 大小：`169,951,232` 字节
  - SHA-256：`4ceefb4e90a3089f8647d6487a097afc945af4cbe73cb0d017becf11b53ad1f7`
- 刷写锁：`.cache/enuma-dev-nvt36523-irqdiag-flash-20261213.claimed`（目标 `d0fd0840`，`product: enuma`）
- 审查：`reviewer` **ACCEPT**（方案 B 审查，未经 `deep_reviewer`）；宿主单测 `test_nvt36523`（ASan+UBSan）PASS；`bk check inputs --deny-history` PASS。

## 关键排障点
1. SM8250 GCC QUPv3 WRAP0 时钟投票全部 5 位，但仅轮询 `m_ahb`（`0x17004`）与 `se4`（`0x174CC`），跳过 HWCG 门控的 `s_ahb`（`0x17008`）。
2. SM8250 `TLMM_NORTH` 基址为 `0x0F900000`（`gpio8..11` 为 `0x0F908000`），`TLMM_SOUTH` 为 `0x0F500000`（`gpio39` 中断为 `0x0F527000`）。
3. `GeniSpi` 手动配置 `SE_GENI_CLK_SEL` / `GENI_SER_M_CLK_CFG` 后须补齐 `spi.cur_speed_hz` 与 `spi.poll_limit`。
4. NT36523 硬件 CRC32（`0x04C11DB7`）为大端字序（`24 - 8 * b`）。
5. 60B 单次读点（含 2B 头 = 62B ≤ 64B 单 GENI FIFO）+ `configs/enuma_ufs_boot.toml` 补齐 `sheng-touch-hid=1` + WDT 复位（`0xFD`/`0xFE`）自动重下固件。

## 已知现象与下一步
- 桌面当前无图标（`LS_CONTAINER_WAIT_TEXT_FIXUP` 绕过了容器注册）且双核软渲染卡顿。
- 下一步：接入 PM8150 硬按键（电源/音量键）、8 核全开、Adreno A650 GPU。
