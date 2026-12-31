# UniXNU-enuma

iPadOS 17.7.11 (`21H461`, `arm64`, 4 KiB page) port for **Xiaomi Pad 5 Pro 5G (`enuma` / Qualcomm SM8250-AC / Snapdragon 870)**.

> **Using an AI assistant?** Start at [`llms.txt`](llms.txt) and [`docs/llm-build-and-flash.md`](docs/llm-build-and-flash.md) for repository layout, IPSW/OTA extraction, building, and safe flashing.

## Device Overview
| Field | Value |
| --- | --- |
| Device | Xiaomi Pad 5 Pro 5G (`enuma`, `M2105K81C`) |
| SoC | Qualcomm SM8250-AC (`kona` / Snapdragon 870) |
| Target OS | iPadOS 17.7.11 (`21H461`, `arm64`, 4 KiB page) |
| Display | 11" IPS LCD, `1600×2560` @ 120 Hz (`800×1280` pt) |
| Memory / Storage | 8 GiB LPDDR5 / 256 GiB UFS 3.1 |
| Current Image | `out/current/bootimg-0.bin` (`174.08 MiB`, limit `<= 176 MiB`) |
| Porting Record | [`porting.toml`](porting.toml) (14 official UniXNU areas) |

## Subsystem Support Status
| Subsystem | Status | Notes |
| --- | --- | --- |
| Boot / UEFI / SMP | `device-verified` | `uefi-enuma` + `DarwinBoot`, 8-core SMP, 8-core parallel `cs_native4k_pass` (`~49.6s` wall, `+35.2–35.6s` XNU), PSCI idle/sleep/wake, `Ramoops` `ULOG v2` snapshot |
| Display (DPU 6.0) | `device-verified` | `1600×2560` @ 120 Hz zero-copy DPU direct scan + UBWC 4.0, adaptive refresh, KTZ8866 backlight |
| GPU (Adreno 650) | `device-verified` | `NativeMetal` (`feat/enuma-a650 @ edba70a`), UBWC 4.0 rotated twin (`~119 fps` home/CC), `pso-v2` disk cache, LLCC + IFPC, 7,642 precompiled `.metallib` entries |
| Storage (UFS 3.1) | `device-verified` | Persistent `userdata` root, HS-Gear3 ×2 (`maxG=3/3`) + WriteBooster (`wb=1`), 31-slot non-blocking async queue (`r4k1=13,377 IOPS`, `seq8=679.0 MB/s`, `r4k16=69.6k–69.9k IOPS`, `err=0`, `sense=0x0`, `irq/op<=0.97`) |
| Input (Touch / Buttons) | `device-verified` | Novatek NT36523 (`INTID 585` PDC IRQ), volume/power keys (SPMI v5 PIC `INTID 513`) |
| Sensors / Orientation | `device-verified` | SLPI/SSC (`INTID 261`), accel/gyro/auto-rotate (`'ashd'`), AMS TCS3701 proximity/ALS |
| Wi-Fi & Bluetooth | `device-verified` | QCA6390 Wi-Fi (40 MiB O(1) slab, ~350–410 Mbps TCP), QCA6390 BT + AirPods audio |
| Audio | `device-verified` | 8× CS35L41 + Halo DSP, Q30 HPF/DRC guard, `audio_spin` rotation, DMIC capture |
| Video Decode (Venus) | `device-verified` | H.264/HEVC HW decode (`vt-direct=1`), WC/NC HFI queues + `dc civac` broadcast (zero green frames) |
| Power / Battery | `device-verified` | Native `AppleSmartBattery` + `PerfPowerServices`, PM8150B PD PHY, thermal/CPUfreq governor, auto-lock/wake |
| Camera | `device-verified` (Ph 1/2/C5–C7) | PM8008 + CCI real IDs (OV8856 front / OV50C40 rear), front RAW10 live capture, `enuma-camerad` CMIOExtension (`420f` BT.601, zero green tint) |
| App Store / iCloud | `device-verified` | FairPlay `auto_enroll` + EL1 preemption-guarded HW AES pager (`2.28–2.36 µs/pg`) + `passd` hook |
| Cellular (SDX55M 5G) | `device-verified` (opt-in) | Opt-in (`enuma-baseband=0`), Sahara RO EFS (`mdm1m9kefs1/2/3`) keep-alive `AMSS M0`, `QRTR v2`, 9/9 QMI services, `IP_HW0`, zero-error `GNSS st=3 RUNNING -> st=0 OFF` (`errs=0/0/0/0/0`) & `UIM USIM` verified on device |

## Repository Structure
- `UniXNU-enuma` (this repo) — board config, XNU patches, drivers, `buildkit` profile, CI
- `UniXNU-sm8250-common` — `FFT-infra/UniXNU-sm8250-common@166235ec` (SM8250 DTSI & GMU kit)
- `uefi-enuma` — `wh1stl3/uefi-enuma` (Mu-Silicium `enumaPkg`)

## Quick Verification & Build
```bash
# Host C11 ASan+UBSan unit tests (31 suites, zero proprietary files)
bash scripts/run_host_c_tests.sh

# Official UniXNU porting record check
python3 ../UniXNU/scripts/porting-record.py check --device .

# Buildkit input hygiene check
bk check inputs --profile profiles/enuma/profile.json --deny-history

# Local build (WSL2 Ubuntu, ext4 bind mounts required — see docs/llm-build-and-flash.md)
sudo bk build --profile profiles/enuma/profile.json \
  --cache-root /mnt/d/Code/PortingiOS/enuma/.bk-cache \
  --work-root /mnt/d/Code/PortingiOS/enuma/.bk-work \
  --out out/current

# Non-destructive boot (verify product == enuma and battery >= 25% first!)
fastboot -s <serial> getvar product
fastboot -s <serial> boot out/current/bootimg-0.bin
```

## Safety Rules
- **Never** modify `xbl*`, `abl*`, `tz`, `hyp`, `modem`, `persist`, or RPMB.
- **Never** commit proprietary firmware, IPSW/DMG files, device serial numbers, MAC/BSSID/SSID, Apple ID credentials, or photos.
- Use `fastboot boot` for testing; only flash `boot_a` when explicitly authorized.

## Documentation Index
- [`llms.txt`](llms.txt) — concise LLM entry point
- [`docs/llm-build-and-flash.md`](docs/llm-build-and-flash.md) — full extraction, build, and flashing guide
- [`docs/sm8250-ac-opp-thermal-diff.md`](docs/sm8250-ac-opp-thermal-diff.md) — SM8250-AC OPP & thermal table diffs
- [`docs/nt36523-touch-survey.md`](docs/nt36523-touch-survey.md) — NT36523 touch interface facts
- [`docs/persistent-boot-slot-plan.md`](docs/persistent-boot-slot-plan.md) — UFS partition & GPT layout
- [`docs/enuma-fastboot-entry-and-pmgr-write.md`](docs/enuma-fastboot-entry-and-pmgr-write.md) — fastboot reset behavior
- [`docs/data-seed-macos-vm-procedure.md`](docs/data-seed-macos-vm-procedure.md) — Data seed reproduction guide
- [`docs/goal-bili-4k-camera-20261228-observation.md`](docs/goal-bili-4k-camera-20261228-observation.md) — prior device verification log
- [`docs/goal-ci-wechat-boot-ufs-cam-20261229-observation.md`](docs/goal-ci-wechat-boot-ufs-cam-20261229-observation.md) — 2026-12-29 CI, WeChat, boot time, UFS 3.1, and camera bridge observation log
- [`docs/4k-perf-proving-ground-wave1-20261230-observation.md`](docs/4k-perf-proving-ground-wave1-20261230-observation.md) — 2026-12-30 `#64` Wave 1 profiler, 32 KiB kernel stack, DDR hold, Venus probe civac, Wi-Fi 564 & `#23` sync observation log
- [`docs/baseband-sdx55m-phase3-20261230-observation.md`](docs/baseband-sdx55m-phase3-20261230-observation.md) — 2026-12-30 `#23` SDX55M Phase 3 CB7 coherent DMA, `IPCR` split ERs, `IP_HW0`, 9/9 QMI & `st=0xffffffff` Codex review observation log
- [`docs/baseband-sdx55m-phase4-20261230-observation.md`](docs/baseband-sdx55m-phase4-20261230-observation.md) — 2026-12-30 `#23` SDX55M Phase 4 concurrency fixes, dual deep review root-cause proof (`IMGEFS- DUMMY` + `mhi_core_flush_ctx`), Sahara RO EFS `AMSS M0 >= 142s` keep-alive & `GNSS st=3 RUNNING`
- [`docs/baseband-sdx55m-phase5-20261230-observation.md`](docs/baseband-sdx55m-phase5-20261230-observation.md) — 2026-12-30 `#23` SDX55M Phase 5 `libqmi` LOC/DMS TLV alignment, strict `START` response gating, `off=0x0000/0`, `bb lpm`/`online` & redundant RMTFS `0x0E` removal
- [`docs/baseband-sdx55m-phase6-20261230-observation.md`](docs/baseband-sdx55m-phase6-20261230-observation.md) — 2026-12-30 `#23` SDX55M Phase 6 zero-error `GNSS st=3 RUNNING -> st=0 OFF`, `UIM USIM` fix, redundant RMTFS removal, early `BB_DMS_HIST` & read-only/RAM QRTR TFTP `0x1000` observation log
- [`docs/buildkit-incremental-71-20261230-observation.md`](docs/buildkit-incremental-71-20261230-observation.md) — 2026-12-30 `#71` `buildkit` incremental build (`ccache` 100% hit rate, decoupled `boot_args.json`, `-j16`) and 7-gate `run-build.sh --verify` observation log
- [`docs/4k-perf-proving-ground-wave6-20261230-observation.md`](docs/4k-perf-proving-ground-wave6-20261230-observation.md) — 2026-12-30 Wave 6 `.mtlb` whitelist, `NativeMetal` `vertexAttributes` + `std::deque` async pool, `enuma_gpu_jetsam_reclaim()`, and `UT` Prime borrow / `ticks->ns` fix observation log
- [`docs/4k-perf-proving-ground-wave65-20261230-observation.md`](docs/4k-perf-proving-ground-wave65-20261230-observation.md) — 2026-12-30 Wave 6.5 lock-free Jetsam GPU reclaim fixes, `nmv2-stats-*` export, and `#64` closure (`Aweme` 96.9% AIR / 100% PSO) observation log
- [`docs/2026-12-31-4k-wave3-dfps-auto-coldstart-4k60-observation.md`](docs/2026-12-31-4k-wave3-dfps-auto-coldstart-4k60-observation.md) — 2026-12-31 Wave 3 `#34` DFPS auto-idle (`60.00/120.02 Hz`, `rb=0`), `#66` Douyin cold-start A/B (`13.53s -> 11.79s`, 8-swipe `106.9 fps`), and `#31` real `4K60` OPP3 HW decode (`VT_DIRECT 99.77%`, zero green frames) observation log
