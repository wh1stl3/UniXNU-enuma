# Handoff: enuma GPU `st=6` (`GPU_CC_PLL0` Lock Timeout) & Current State (2026-12-14)

## 1. Current Verified State
- **Committed to `UniXNU-enuma` `main`**:
  - `eab6822`: `enuma: fix Backlight CoreBrightness 21H461 properties and serialize 0x52008 clock vote`
    - `package/power/EnumaBacklight.cpp`: Backlight slider works on device without `backboardd` `SIGSEGV` or snap-back.
    - `package/power/EnumaGeniI2c.{h,c}`, `package/touch/EnumaTouchDriver.cpp`: `enuma_gcc_vote_bits()` atomic spinlock on `0x52008`.
- **Latest flashed & tested `bootimg-0.bin`**:
  - `SHA-256: 699AF6624658DAAB04BE3F8CB8A5B86B3A735A7E628B17660D88BC00470840DB`
  - Device `d0fd0840` (`enuma`) booted to desktop/diagnostic banner; Backlight OK; Battery USB plug/unplug (`0x215` + `0x216:0x0B`) currently shows not-charging in both states (paused per user request to prioritize GPU); Volume still snaps to max (`package/audio/` not yet wired).
- **Uncommitted working-tree changes (keep & build on top of)**:
  - `UniXNU-sm8250-common`: `kits/Sm8250Platform/{A650Gmu.c, A650Gmu.h, A650GmuPower.c}`
  - `UniXNU-enuma`: `package/gpu/{EnumaGpuStage1.cpp, EnumaA650HwInit.*, EnumaA650Zap.*, check_*, test_*}`, `package/power/EnumaBattery.cpp`, `profiles/enuma/{real-bindings.py, profile.json}`, `candidates/{shengufs-r64-source-20261129/, enuma-data-store-20261201/}`

## 2. Exact GPU Breakthrough & Root-Cause Narrowing
Live diagnostic on `699AF662...`:
```
GPU st=6 rc=c0000a06 ph=0 gx=400 fn=222001 pub=9000004
```
- `st=5` (`A650GmuColdStart` + all 4 startup HFI exchanges `4, 3, 14, 10`) **PASSED**.
- `gx=400` (`CB1_FSR = 0x0400`) is **NOT** an SMMU fault (just `FORMAT=2`, AArch64 64-bit table format; `EnumaGpuStage1.cpp:673` needs `& 0xC00001FEu` mask).
- `st=6` (`A650GmuPowerGx`) failed at `AdrenoHfiExchange(&d->hfi, 30, {1, 7, 0}, ...)` with `vote_status = 0x0a` (`AdrenoHfiTimeout`).
- Disassembly of `a650_gmu.bin` (`0x4d00 -> 0x4924 -> 0x4b98 -> 0x4bd4`) + live `GPU_CC_PLL0_MODE = 0x09000004` proves:
  1. `IRQ 61 -> RSCC TCS1 -> IRQ 22 -> 0x4924 -> 0x4b98` **did execute** on `GPU_CC_PLL0` (`0x3d90000`).
  2. `BIT(27) LUCID_PCAL_DONE` = `1` and `BIT(22) PLL_UPDATE` = `0` (**XO `PCAL` succeeded!**).
  3. `BIT(24)` and `BIT(2) PLL_RESET_N` = `1`, `PLL_OPMODE = 1` (`RUN`), then `0x4bd4` timed out waiting for **`BIT(31) PLL_LOCK_DET` == 1** within 4 ms.
  4. On timeout, `0x193c` logs `HFI_F2H_MSG_ERROR` (`100`) to **HFI Queue 2 (`DEBUG`)** (not Queue 1 `MSG`), sets `GMU_CM3_FW_INIT_RESULT` (`0x501c`) `[11:9] = 4`, and enters NMI `wfi` (so `CM3_FAULT` and `hfi.skipped` remain `0`).

## 3. Top 3 Candidates & Immediate Next Steps
1. **Enable `GCC_GPU_IREF_EN` (`0x0018c014` `BIT(0)`)** before `A650GmuColdStart` / `A650GmuPowerGx`:
   - `gcc_gpu_iref_en` (`gcc-sm8250.c` `0x8c014` `BIT(0)`) supplies the analog PLL `IREF` bias to GPU PLLs; neither `enuma` stage-1 nor `ClockDxe.efi` (`0x22760`) enables it (if `pipa` XBL left it on and `enuma` XBL did not, `GPU_CC_PLL0` cannot lock in `RUN` mode).
   - Log `readl(0x0018c014)` before setting `BIT(0)` and polling `BIT(31) == 0`.
2. **Verify `VDD_MX` (`mx.lvl`) & `VDD_GFX` (`gfx.lvl`) / `RSCC TCS1 -> PDC (0xb290000)`**:
   - Dump `cmd-db` queried addresses/levels (`gfx.lvl`, `mx.lvl`, `cx.lvl`, `mc0`, `sh0`, `acv`, `cn0`), `RSCC_TCS1`, `PDC` `TCS1/TCS3`, and `GPU_CC_PLL0_OPMODE` (`0x3d90038`) / `GMU_CM3_FW_INIT_RESULT` (`0x501c`) / HFI Queue 2 error code on failure.
   - Also mask `cb1_fsr & 0xC00001FEu` in `EnumaGpuStage1.cpp:673`.
3. **Check `enuma`-only `A650GmuPower.c` / `EnumaGpuStage1.cpp` divergences from `pipa`** (`0x171018`, `0x171028`, `0x3d9106c`, `kAuxGpuccClks`) if #1 does not immediately lock `GPU_CC_PLL0`.
4. **Build & Flash Rules**:
   - Build via `wsl -u root bash -c "cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma && PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 .cache/sync-profile-all.py && PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit python3 profiles/enuma/build.py --work-root /mnt/d/Code/PortingiOS/enuma/.bk-work --cache-root /mnt/d/Code/PortingiOS/enuma/.bk-cache --to bootimg --why-rebuild --json"`.
   - Never touch `fe5ed56e` (`nuwa`); always verify `fastboot -s d0fd0840 getvar product == enuma` and request explicit user `授权` before flashing `boot_a`.

## 4. 后续架构重构项（待办，2026-12-15 记录）
- **拆分 `hid-binding` 多外设耦合**：当前 `profiles/enuma/real-bindings.py` 的 `build_hid()` 同时编译并打包了触控（`EnumaTouchDriver`）、按键（`EnumaButtonsDriver`）、背光（`EnumaBacklight`）、电池（`EnumaBattery`）和 GPU（`EnumaGpuStage1` / `EnumaGpuAccelerator`），且运行时均由 `EnumaHidStandin.cpp` 拉起（强依赖 `sheng-touch-hid=1`）。后续需按子系统拆分独立 binding 节点（如 `power-binding`、`gpu-binding`，以及待接入的 `audio-binding`、`wifi-binding`、`baseband-binding`），同步更新 `profile.json` DAG、`final-link.py` 链接顺序与 ABI 门禁，解耦编译缓存与运行时启动链。
- **文档进度同步**：触控实机已打通（含 10 指多点），后续集中更新 `AGENTS.md` 时一并修正旧的“stand-in 不可触控”描述。
