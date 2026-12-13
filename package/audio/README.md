# enuma Speaker Audio Driver (`package/audio/`)

Xiaomi Pad 5 Pro 5G (`enuma`, Qualcomm SM8250-AC / `kona`) 外放音频基础驱动模块。

## 硬件拓扑（来自 `UniXNU-enuma/.cache/firmware/fdt-live.dts`）

1. **8 颗 Cirrus Logic CS35L41 智能功放**（`Cs35l41Amp.h/.c`）：
   - `i2c@984000`（QUPv3 wrap0 SE1，`qupv3_se1_i2c`）：
     - `0x40` (`BRH`, reset GPIO 6, irq GPIO 7, TDM slot 0)
     - `0x41` (`BLH`, reset GPIO 62, irq GPIO 67, TDM slot 1, `right-channel`)
     - `0x42` (`BRL`, reset GPIO 69, irq GPIO 100, TDM slot 2)
     - `0x43` (`BLL`, reset GPIO 49, irq GPIO 126, TDM slot 3)
   - `i2c@98c000`（QUPv3 wrap0 SE3，`qupv3_se3_i2c`）：
     - `0x40` (`TRH`, reset GPIO 50, irq GPIO 27, TDM slot 4)
     - `0x41` (`TLH`, reset GPIO 78, irq GPIO 92, TDM slot 5)
     - `0x42` (`TLL`, reset GPIO 30, irq GPIO 112, TDM slot 6, `right-channel`)
     - `0x43` (`TRL`, reset GPIO 144, irq GPIO 129, TDM slot 7)
   - 初始化覆盖：PLL/SYSCLK（48 kHz 8-slot `12.288 MHz` BCLK）、Boost 4000 mA、`GPIO2` 输出、`asp-sdout-hiz = 3`、热保护阈值 `DTEMP_WARN_THLD = 3` 与 `IRQ1_MASK1`、8 声道离散 TDM / 左右声道绑定（`right_channel`）、数字音量与静音。
2. **SMEM + GLINK + IPCC + PIL + Q6AFE/Q6ASM**（`Sm8250LpassAudio.h/.c`）：
   - `smem_region@80900000`（`0x200000` 字节）：`$TOC` 与 `$PRT` 分区表查找，定位 `SMEM_HOST_APPS <-> SMEM_HOST_ADSP` 分区的 GLINK TX/RX FIFO。
   - `qcom,glink`（`"lpass"` / `"apr_audio_svc"`）：环形缓冲区 8 字节对齐收发（`OPEN` / `OPEN_ACK` / `RX_INTENT` / `TX_DATA`）。
   - `qcom,ipcc@408000`：APPS→ADSP doorbell（client `3`, signal `0`, `IPCC_REG_SEND_ID = 0x000C`）。
   - `qcom,lpass@17300000` & `pil_adsp_region@8bb00000`（`0x02500000` 字节）：ELF32/ELF64 `.mdt` + `.bNN` 段规划与物理地址边界校验（供 TZ PAS `pas-id = 1` 验签启动）。
   - LPI TLMM `tert_tdm`：GPIO 133 (`mi2s2_sck`)、134 (`mi2s2_data0`)、135 (`mi2s2_ws`)、137 (`mi2s2_data1`)；Q6AFE Tertiary TDM `0x9020`；Q6ASM `MEMORY_MAP_REGIONS` / `OPEN_WRITE_V3` / `RUN_V2` / `WRITE_V2` / `WRITE_DONE_V2` 与纯整数 48 kHz 8 声道测试音生成器。

## 所需外部固件（不入库，仅存 `.cache/firmware/adsp/`）

实机启动 LPASS/ADSP 前需从原厂 `vendor` / `modem` 分区提取并放置到 `UniXNU-enuma/.cache/firmware/adsp/`（禁止提交到 Git）：
- `adsp.mdt`（PIL ELF header + hash segment，供 TZ PAS `pas-id = 1` 验签）
- `adsp.b00` .. `adsp.bNN`（ADSP ELF 分段镜像，含 `adsp_core` / `q6afe` / `q6asm` / `q6adm`）
- `adsp.jsn` / `adspr.jsn`（PD restart / Protection Domain 描述，若启用 user-PD）
- 可选（仅当开启 CS35L41 DSP 保护算法时）：`*-dsp1-spk-*.wmfw` 与 `BRH/BLH/BRL/BLL/TRH/TLH/TLL/TRL-{music,voice,voip,misc}.bin`。

## 集成入口与签名

`EnumaAudioDriver.cpp` 依赖 `package/power/EnumaGeniI2c.c`（需与本目录 `.c/.cpp` 一并接入内核构建），对外提供：

```c
// 诊断数组：[0]=init_stage (1=i2c,2=probed,3=cfg,4=smem_glink,5=lpass,6=tone),
//           [1]=probed_amps, [2]=last_amp_rc, [3]=lpass_state,
//           [4]=last_lpass_rc, [5]=muted, [6]=volume_db_q8, [7]=apr_tx_count
extern volatile uint32_t enuma_audio_diag[8];

int  enuma_audio_init(void);
int  enuma_audio_set_volume(int16_t db_q8);
int  enuma_audio_set_mute(int mute);
int  enuma_audio_play_test_tone(uint32_t freq_hz, uint32_t duration_ms);
void enuma_audio_get_diag(uint32_t out_diag[8]);
```

IOKit 侧类名为 `EnumaAudioDriver : IOService`，可通过 `setProperties()` 传入 `volume`（`OSNumber`）、`mute`（`OSBoolean`）或 `test-tone`（`OSBoolean = true` 触发 440 Hz 200 ms 测试音）。

## 主机单元测试

```bash
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
  Cs35l41Amp.c Sm8250LpassAudio.c test_audio.c -o /tmp/test_audio_gcc && /tmp/test_audio_gcc

clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
  Cs35l41Amp.c Sm8250LpassAudio.c test_audio.c -o /tmp/test_audio_clang && setarch x86_64 -R /tmp/test_audio_clang
```

`self-checked`：上述 `gcc` 与 `clang`（ASan+UBSan）命令均零警告通过全部 5 组测试（`ALL ENUMA AUDIO HOST TESTS PASSED`）。
