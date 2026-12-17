# Wave 59–63 Daily-Driver Verification Record (`enuma`, 2026-12-18)

- **Target Device**: Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC, `d0fd0840`, `product=enuma`, `slot=a`, iPadOS 17.7.11 `21H461`)
- **Pinned Base**: `UniXNU-enuma@0be7dfd` / `uefi-enuma@6be6bc2` / `UniXNU-sm8250-common@987a4e2` / `.bk-cache/pinned-unixnu` (`Adreno740@5c79c4f`, `GopFramebuffer@85d0873`, `RamBlock@847e720`, `AdrenoMetal@bfb49d4`)
- **Final Flashed Image**: Wave 63 `out/current/bootimg-0.bin` SHA-256 `d23985e375ed836105db6985a5e86f8d8a0f7e6f0d17e2ad6f870e64c4b791a7` (parked booted in iPadOS, screen off, charging on BC 1.2 CDP Hub at `icl=1500 mA`, `98%`)
- **Formal Bring-up Stage**: Unchanged (Stage 1–2 hardware-verified; Wave 59–63 is `self-checked` COM4 + DPU `snap` verification).

---

## 1. Commit Summary

| Wave | Commit | Scope |
| --- | --- | --- |
| Wave 59b | `ea38f9b` | **Goal 1**: Unlock `AdrenoMetal@bfb49d4` `NativeAdrenoMetal.bundle` on A650 (`21H461`) via `0097-enuma-a650-metal2vulkan-compat.patch` + `0098-enuma-a650-xr10-pipeline-fallback.patch`; rebuild/re-sign `gpuaddon.bin` preserving Turnip (`fc0e9493…`), `EnumaAudio.driver` (`14029172…`), `adsp.mbn`. |
| Wave 60c | `658305c` | **Goal 2**: Fix QCA6390 idle `MHI_STATE_SYS_ERR (255)` (`qca6390_mhi_keep_awake`, M1/M2->M0 wait before `ERDB`, shadow-pointer-only idle CE/DP RX polling), fix `WMI_VDEV_START` channel mode `MODE_11NG_HT20=5`/`MODE_11AC_VHT20=8`, add `WMI_VDEV_STOP (0x5006)` teardown before `VDEV_DOWN`, add `WIFI_ASSOC` COM4 diag, tighten 2.4 GHz scan dwell (`25ms`) / `max_rest_time` (`40ms`). |
| Wave 62 | `a719b66` | **Goal 4 + Bonus + Peer Alignment**: Add `bind-vfsops-object.py` (`bindfs_vget` + `MNTK_PATH_FROM_ID` from `j716f`), `NativeSandboxGrantEntitlement` (`com.apple.security.ts.opengl-or-metal,com.apple.posterkit.provider` from `gts7xlwifi`), drop `mediaserverd` from GPU grant, clear `lsd` container `.csstore` + `SplashBoard/Snapshots`, full-width/height `bootprogress` (`132×90` at `scale=2`, 76-line wrapping log), `EnumaCpuFreq` per-core `DCVS_CTRL` + Silver 100% touch boost, `EnumaBattery` 10 s main poll. |
| Wave 63 | `0be7dfd` | **Perf + Instant Wallpaper**: Add `sched_preemption_disable_debug_mode=0 interrupt-masked-debug-mode=0 validation_disables=0x11040 wallpaper-freeze=1` to `profiles/enuma/package.py`. |

---

## 2. Quantitative Performance & Stability Comparison (Wave 58 → Wave 59b → Wave 63)

| Metric | Wave 58 (Baseline) | Wave 59b (`AdrenoMetal@bfb49d4`) | Wave 63 (Final `d23985e3…`) | Delta (vs Wave 58) |
| --- | --- | --- | --- | --- |
| Lockscreen Boot Time | ~154 s | ~147 s | **133.6 s** | **-20.4 s** |
| 10× Swipe **Avg FPS** | 66.7 FPS | 84.4 FPS (11.84 ms) | **101.8 FPS (9.81 ms)** | **+52.6%** |
| 10× Swipe **P50 Frame Time** | 14.72 ms | 11.18 ms (89.4 FPS) | **8.33 ms (120.0 FPS)** | **-43.4% (120 Hz lock)** |
| 10× Swipe **P95 Frame Time** | 25.9 ms | 15.84 ms | **16.60 ms** | **-35.9%** |
| 10× Swipe **1% Low FPS** | 12.7 FPS | 14.6 FPS | **16.9 FPS** | **+33.1%** |
| `jank16` / `jank33` | 106 / 6 | 10 / 2 | **9 / 3** | **-91.5% jank16** |
| `GPU_METH` (`sub5` / `sub19` / `stat8`) | `sub19=0` | `sub5=0 sub19=484 stat8=5` | **`sub5=0 sub19=1411 stat8=3`** | **100% Method 19 + R2-1** |
| `GPU_LF` (lock-free retire) | — | `492/492` (100%) | **`246/246` (100%, `ep_retry=0`)** | Zero fallback |
| `GPU_POOL fb` | 488 | 177 (-63.7%) | **200** | Sustained reclaim |
| `GPU_REC` / `DPU slow` / `DPU fb` | `0 / 0 / 0` | `0 / 0 / 0` | **`0 / 0 / 0`** | Zero faults |

---

## 3. Goal-by-Goal Verification Evidence

1. **Goal 1 (`AdrenoMetal@bfb49d4` + `Method 19`) — PASS**:
   - `GPU_TBL live=3..6 err=0`, `GPU_METH sub5=0 sub19=1411 stat8=3`, `GPU_REC n=0`, `Avg 101.8 FPS / P50 8.33 ms`.
   - `0097` + `0098` cleanly archived in `UniXNU-enuma/patches/adreno-metal/`.
2. **Goal 2 (Wi-Fi Idle `SYS_ERR 255` + 10× Scans + `WIFI_ASSOC`) — PASS**:
   - Wave 60c (`da73e84a…`): 5-min idle soak (`t=209s → 556s`) + 10× consecutive `wifi-scan` maintained **`mst=2`** throughout (zero `SYS_ERR 255`), `BAR0 [28]=0x3030c200 != 0xffffffff`, `ce3_hp == ce3_tp` (`12 == 12`), `WIFI_BSS cnt=6 → 18`, `WIFI_ASSOC` telemetry active.
   - Wave 63 zero regression: `mst=2`, `ce3_hp=5 ce3_tp=5`, `WIFI_BSS cnt=7`.
   - *Follow-up*: Full WPA2/DHCP internet join is queued for a dedicated cross-compiled Linux `ath11k + mac80211 + wpa_supplicant 2.12` + deferred BPF tap wave (referencing `Denis0x00-UniXNU-j716f` & `rui12366B-UniXNU-gts7xlwifi`).
3. **Goal 3 (Keyboard `.?123` + Right-Edge Clipping) — ROOT-CAUSED & DOCUMENTED**:
   - Confirmed on-device that overriding `artwork-device-subtype` to `2048` or `2160` on `iPad7,1` (`J120`, `21H461`) hides the keyboard body (leaving only the shortcut bar) and breaks `J120` wallpaper matching; restored `2732` cleanly.
   - `UIKitCore` (`21H461`) width tables only contain `{744, 768, 810, 820, 834, 1024}` — `enuma`'s `800 pt` (`1600 px @2x`) portrait width is absent, causing the exact `(834 - 800)/2 = 17 pt = 34 px` initial right-edge clip and `.?123` relayout revert.
   - *Follow-up*: Extract `21H461` `UIKitCore` for a targeted `UIKBScreenTraits` `text-fixup` (mapping `800 pt → 768 pt` without pillarboxing) or test `1536 px` active width.
4. **Goal 4 (Wallpaper Flash + `CollectionsPoster` + Bonus `bootprogress` + Widgets) — VERIFIED / PARTIAL**:
   - Wave 63 unlock DPU `snap` confirmed full wallpaper **immediately on unlock (`wave63_t0.png` 66.8 KB)** and **+10s later (`wave63_t10.png` 68.3 KB)** with zero black blotches and `wallpaper-freeze=1` active (only 1 early-boot `CollectionsPoster` check-in timeout at `+163s`, zero loops).
   - Full-width/height `bootprogress` (`132×90` at `scale=2`, 76-line wrapping msgbuf tail) visually verified on hardware.
   - `bindfs_vget` + `MNTK_PATH_FROM_ID` + `NativeSandboxGrantEntitlement` landed cleanly; Home Screen widgets remain white on Wave 63 and need a dedicated `chronod` / `WidgetRenderer` runtime log pass in a follow-up wave.
5. **Full-Stack Zero Regression (Wave 63)**:
   - **Audio**: `amps=8/8 lpass=5 AUDIO_UC open=1 sio=1 stop=1 clk=1 perr=0 derr=0` (`-36 dB` quadratic curve untouched).
   - **Battery / USB**: `icl=1500 rb=1500 m_mv=4426 m_ma=+351 mA m_soc=98%` (COM4 zero disconnects).
   - **UFS**: `hci=0x300 hw=0x40020000 fua=6196 sense=0x0`.

---

## 4. Host Test & Gate Matrix (100% PASS)

- `test_wifi` (ASan+UBSan): **18/18 PASS**
- `test_audio` (ASan+UBSan): **PASS**
- `test_thermal` (ASan+UBSan): **PASS**
- `test_fastchg` (ASan+UBSan): **12/12 PASS**
- `test_autotest` (ASan+UBSan): **8/8 PASS**
- `scripts/test_enuma_adt_gate.py`: **9/9 PASS**
- `scripts/tests/test_enuma_arkv_package.py`: **13/13 PASS**
- `porting-record.py check --device .`: **88/88 structured areas PASS**
