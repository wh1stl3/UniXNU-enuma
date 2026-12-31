# LLM Build, Extraction, and Flashing Guide (`enuma`)

This guide is structured for both humans and LLM assistants helping build, verify, and boot iPadOS 17.7.11 (`21H461`) on **Xiaomi Pad 5 Pro 5G (`enuma`, Qualcomm SM8250-AC / Snapdragon 870)**.

---

## 1. Architecture & Repository Layout

Place the three repositories alongside read-only `UniXNU`:

```text
<workspace>/
├── UniXNU/                 # Read-only upstream UniXNU base
├── buildkit/               # Local incremental build orchestrator (bk)
└── enuma/
    ├── UniXNU-enuma/       # This repo: board config, XNU patches, drivers, overlay scripts
    ├── UniXNU-sm8250-common/ # SM8250 DTSI, SMP/topology patches, A650 GMU kit (FFT-infra@166235ec)
    └── uefi-enuma/         # Mu-Silicium UEFI firmware (enumaPkg)
```

Key files in `UniXNU-enuma/`:
- `board.toml` / `configs/enuma_ufs_boot.toml` — board metadata, boot-args, payload sizing (`size_mib = 172`).
- `porting.toml` — authoritative porting record with the 14 official UniXNU `[[area]]` entries.
- `proprietary-files.txt` — SHA-256 manifest of required vendor firmware blobs extracted into local `.cache/`.
- `profiles/enuma/profile.json` & `profiles/enuma/package.py` — local `buildkit` graph, kernel/userland patches, and `text_fixups`.
- `package/` — device kernel drivers (`audio`, `baseband`, `bluetooth`, `camera`, `display`, `gpu`, `power`, `sensors`, `storage`, `touch`, `usb`, `video`, `wifi`).
- `scripts/run_host_c_tests.sh` — runs all 21 host C11 ASan+UBSan unit tests (`-Wall -Wextra -Werror`).

---

## 2. Public Inputs & Proprietary Extraction

**Never commit copyrighted or proprietary binaries.** Keep all extracted inputs inside `.cache/` or `out/` (gitignored).

### 2.1 Apple IPSW (Public)
- Target: `iPad7,1` / iPadOS `17.7.11` (`21H461`, `arm64`, 4 KiB page)
- URL (pinned in `board.toml`):
  `https://updates.cdn-apple.com/2025SpringFCS/fullrestores/122-77166/DCA6CFE8-90E9-4B92-880D-3DE171798E40/iPad_Pro_HFR_17.7.11_21H461_Restore.ipsw`
- Pinned DMG SHA-256 values:
  - `044-76040-038.dmg`: `3f99b859c9728379110b66657c7b15285bcb1925ad8b5726542e2cdcf8b1028d`
  - `044-76034-038.dmg`: `b4908cde41d23e6bc05e6af51a2c9eeb00cf0f863a6a18b1600c96a3fd70414f`

### 2.2 Xiaomi Official OTA Firmware (`proprietary-files.txt`)
Extract read-only from the official Xiaomi `enuma` fastboot package (e.g., `OS1.0.3.0.TKZCNXM_13.0`: `NON-HLOS.bin`, `dtbo.img`, `vendor_boot.img`, `super.img`) into `.cache/firmware/` matching every relative path and SHA-256 listed in `proprietary-files.txt`:
- Adreno 650 ZAP & GMU firmware
- Venus video decoder firmware (`venus.mbn`)
- QCA6390 Wi-Fi / Bluetooth firmware & board data
- CS35L41 amplifier DSP firmware & tuning
- SLPI sensor subsystem firmware
- Novatek NT36523 touch firmware

---

## 3. Building

### Option A — GitHub Actions (Layer 1 CI & Layer 2 Package)
1. **Layer 1 CI** (`.github/workflows/ci.yml`): runs automatically on every push/PR on `ubuntu-latest` with **zero proprietary files**. Verifies:
   - All 21 host C11 ASan+UBSan unit tests (`scripts/run_host_c_tests.sh`)
   - Zero-proprietary Python unit tests
   - TOML syntax, forbidden `-Wno-*` flags, and binary/secret leak scan
2. **Porting record** (`.github/workflows/porting-record.yml`): runs official `porting-record.py check`.
3. **Layer 2 Release Packaging** (`.github/workflows/package.yml`):
   - Fork `wh1stl3/UniXNU-enuma` to your own GitHub account.
   - Add repository secret `UNIXNU_UNIQUE_CHIP_ID` (8-hex-character random unique chip ID; do not use a real Apple device ECID).
   - Trigger `workflow_dispatch` on the `package` workflow. Artifacts are short-lived and never published to public Releases.

### Option B — Local `buildkit` Build (WSL2 Ubuntu 22.04)
Prerequisites:
- `/opt/unixnu-linux` UniXNU Linux toolchain (`clang`, `ld`, `mig`, `iig`, `lzfse`)
- Python 3.11+, `ipsw`, `dtc`, `mtools`, `fastboot`/`adb`
- WSL `ext4` bind mounts for `.bk-cache` and `.bk-work` (avoid compiling directly on NTFS/9P!)

Verify `ext4` bind mounts before building:
```bash
findmnt -n -o FSTYPE,SOURCE,TARGET /mnt/d/Code/PortingiOS/enuma/.bk-cache /mnt/d/Code/PortingiOS/enuma/.bk-work
```

Run input hygiene gate and build:
```bash
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
bk check inputs --profile profiles/enuma/profile.json --deny-history
sudo bk build --profile profiles/enuma/profile.json \
  --cache-root /mnt/d/Code/PortingiOS/enuma/.bk-cache \
  --work-root /mnt/d/Code/PortingiOS/enuma/.bk-work \
  --out /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/out/current
```

Verify output size (soft limit `<= 176 MiB`, `boot_a` partition is `192 MiB`):
```bash
ls -lh out/current/bootimg-0.bin
```

### Local Verification Gates
```bash
bash scripts/run_host_c_tests.sh
python3 /mnt/d/Code/PortingiOS/UniXNU/scripts/porting-record.py check --device .
bk check inputs --profile profiles/enuma/profile.json --deny-history
```

---

## 4. Flashing Safety & Booting

### 4.1 Hard Redline Partitions (NEVER MODIFY)
Do **not** flash, erase, or overwrite: `xbl*`, `abl*`, `tz`, `hyp`, `modem`, `persist`, or RPMB.

### 4.2 Pre-Boot Checklist
1. Enumerate fastboot devices and verify product name explicitly with `-s <serial>`:
   ```bash
   fastboot devices
   fastboot -s <serial> getvar product   # MUST return: enuma
   ```
2. Verify battery level is **>= 25%**. If below 25%, stop testing and charge first.
3. Verify SHA-256 of `out/current/bootimg-0.bin` matches your build log and size is `<= 176 MiB` (`184,549,376` bytes).

### 4.3 Tryout Boot (Recommended — Non-Destructive)
```bash
fastboot -s <serial> boot out/current/bootimg-0.bin
```
This loads the image into RAM without modifying `boot_a`. Never flash `boot_a` unless you have completed thorough stability testing and explicitly intend to replace the default boot slot.

### 4.4 Safe Return to Android / Troubleshooting
- From UniXNU: run `reboot` over the USB CDC debug console (`COM4` via `scripts/enuma-usb-ctl.py`) or hold Power to force reset.
- From fastboot: `fastboot -s <serial> reboot` returns to the active Android slot (`boot_a`).
- If warm reset keeps returning to `fastboot`, see `docs/enuma-fastboot-entry-and-pmgr-write.md` for `PON_SOFT_RB_SPARE` / `IMEM_RESTART_REASON` behavior.
- If a device appears unbootable due to slot flags, check `fastboot -s <serial> getvar slot-unbootable:a` and only re-enable a known-good slot.

---

## 5. COM4 自动化触控坐标换算公式（`orient 1` 竖屏 / `snap preview`）

`EnumaTouchDriver` 的 `enuma_touch_inject_point(x_px, y_px)` 将 `x_px ∈ [0, 2559]` 归一化映射至 HID 水平轴（`0..30479`），`y_px ∈ [0, 1599]` 归一化映射至 HID 垂直轴（`0..20319`）；而 `COM4 snap preview` 输出的是 1/4 缩略竖屏画面（`400 × 640`，对应物理屏 `1600 × 2560`）。

在 `orient 1`（竖屏）下，从 `snap preview` 像素坐标 `(u, v)`（`u ∈ [0, 399]` 自左向右，`v ∈ [0, 639]` 自上而下）换算为 `COM4 tap x y` 命令参数的精确公式为：

```text
x_tap = round(u / 400 * 2559)
y_tap = round(v / 640 * 1599)
```

实机校验示例：
- Page 2 抖音图标：`preview (200, 342)` → `tap 1280 854`（与 Wave 2 Part 2 实测 `(1285, 843)` 吻合）
- Dock 第 2 格 Safari：`preview (67, 612)` → `tap 430 1529`（Dock 中心 `y ≈ 1528–1535`）
- 抖音竖屏上滑切换视频：`swipe 1280 1200 1280 400 180`
