# Stage 1b Verification Record: Bright-Screen Idle OPP Drop & 8×CS35L41 On-Demand Power (`enuma`, 2026-12-18)

- **Target Device**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, `d0fd0840`, `product=enuma`, `slot=a`, iPadOS 17.7.11 `21H461`)
- **Flashed Image**: `out/current/bootimg-0.bin` SHA-256 `fdbf5363418e86e664e246da3a5800772b09db199ddf4ab2d4f80bf08488db67`
- **Verification Status**: `self-checked` (ASan+UBSan `test_audio` 15/15 PASS + on-device COM4 telemetry & 10× swipe FPS).

## 1. Changes Implemented

1. **Bright-Screen Idle OPP Drop (>250 ms without touch or frame submission)**:
   - `package/power/EnumaCpuFreq.cpp`: Shortened default touch boost (`1500 -> 600 ms`), tracked `last_frame_ns` (GPU submit / swapstat flip), and added >250 ms (`enuma-idle-drop-ms`) immediate snap-to-row-0 (min OPP: `300/710/844 MHz`, `L3=300 MHz`) with relaxed `32 ms` idle poll (instantly woken by `enuma_cpufreq_kick()` on touch).
   - `package/gpu/EnumaGpuStage1.cpp`: Shortened default GPU boost (`1800 -> 600 ms`), added >250 ms idle immediate drop to A650 GMU `dcvs_min=1` with `50 ms` idle poll (instantly woken by `enuma_gpu_dcvs_kick()`).
   - **QCA6390 PCIe ASPM / L1SS**: Strictly untouched (kept disabled per `9ac4c83` hardware constraint).
2. **8×CS35L41 On-Demand `StartIO`/`StopIO` Power Management & OTP Check**:
   - `package/audio/Cs35l41Amp.{h,c}`: Added pop-free `IRQ1_STATUS1 & PDN_DONE (BIT 23)` polling + W1C on `cs35l41_set_power(amp, 0)` before disabling `BST_EN | AMP_EN`, and added `OTP_MEM0` / `TRIM_OSC` inspection helpers (ref: `shinyquagsire23-UniXNU-pdx203/package/Cs35l41Otp.h`, BSD-2-Clause-Patent).
   - `package/audio/EnumaAudioDriver.cpp` & `package/usb/EnumaUsbCdc.cpp`: Ensured `playTestTone()` powers down all 8 amps when `m_ioActiveCount == 0` and exposed `AUDIO_OTP` (`ok`, `id`, `amps_pwr`, `io_act`) in `COM4 audio`.

## 2. Hardware Verification Evidence (`d0fd0840`)

- **Host Unit Tests**: `test_audio` (ASan+UBSan, `-Wall -Wextra -Werror`) **15/15 PASS**.
- **Bright-Screen Idle OPP Drop**:
  - Idle before swipe & 2 s after swipe: **`CPU=300/710/844 L3=300 | GPU st=10 pub=1 lvl=1 busy=0 ok=38 err=0 rc=0`**.
- **10× Swipe Instant Touch Rebound**:
  - **`Avg 97.0 FPS (10.30 ms) / P50 9.47 ms / P95 14.22 ms / P99 14.79 ms / 1% Low 66.6 FPS / 0.1% Low 66.3 FPS / jank16=0 / jank33=0 / slow=0 / coh=0xf`**.
- **8×CS35L41 On-Demand Power & OTP**:
  - Idle: `AUDIO_UC open=1 sio=1 stop=1 wr=885 fr=169920 clk=1`, **`amps_pwr=0 io_act=0`** (zero quiescent amp draw).
  - `audio-tone`: `AUDIO_TONE rc=0`, automatically returned to **`amps_pwr=0 io_act=0`** after playback.
  - Hardware observation: `OTP_MEM0`/`TRIM_OSC` returned `0` without `TEST_KEY_CTL` unlock (ROM `OTP_BOOT_DONE` already passed on all 8/8 amps during probe).
  - *Queued for Manual Checklist*: Ear check for pop-free 8×CS35L41 power-up/down during media playback.
- **Full-Stack Zero Regression**: Wi-Fi `mst=2 rdy=1 BAR0[28]=0x1414c200 ce3_hp=5 ce3_tp=5 WIFI_BSS cnt=6`, UFS `hci=0x300 fua=2799 sense=0x0`, Battery `icl=1500 rb=1500 m_soc=99%`, `BACK_IN_FASTBOOT=true`.
