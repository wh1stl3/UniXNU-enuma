# enuma SDX55M 5G Baseband Package (Data-Only)

Pure-data + SMS 5G baseband driver module for **Xiaomi Pad 5 Pro 5G (`enuma`, SM8250-AC + SDX55M)**.
Implements data networking (`IP_HW0` QMAP/QMAPv4/raw-IP), SIM/modem/SMS control (`IPCR`/QRTR: `DMS`, `NAS`, `WDS`, `UIM`, `WMS`), and read-only/RAM-backed `RMTFS` (`0x0E`, never writes to real UFS `modemst1/2/fsg`).
Voice (`AUDIO_VOICE_0`, MHI channel 80) is intentionally omitted.

## Files

| File | Purpose |
| --- | --- |
| `Sm8250Pcie2Modem.h` / `Sm8250Pcie2Modem.c` | SM8250 PCIe2 RC (`0x1c10000`, PHY `0x1c16000`, `dm_core 0x64000000`, `conf 0x64100000`, `mem 0x64300000`), `cmd-db`/`apps_rsc` VRM/ARC (`ldoa5`, `ldoa9`, `cx.lvl`, verified AMC trigger), `pcie_2_gdsc` (`0x6004`), GCC voted clocks (`0x52010`) + `gcc_pcie_mdm_clkref_en` (`0x8C000`), 136-entry QMP PHY init (PIPE enabled before PHY poll), `apps-smmu@15000000` UEFI CB7 reuse / dynamic free-slot SID `0x1D00`/`0x1D01` binding, `qcom_pcie 2.7.0` PARF V2 (`PARF_SID_OFFSET=0`, CRC8 BDF→SID table, `PARF_LTSSM`), `PERST#`/`CLKREQ`/`WAKE` & `mdm0` sideband GPIOs (`1, 3, 56, 57`, `>=3s` status poll) |
| `Sdx55Mhi.h` / `Sdx55Mhi.c` | SDX55M MHI v1.0 host state machine (`PBL`/`SBL`/`AMSS`, 48B contexts, `BHIOFF=0x28`/`BHIEOFF=0x2C`, `READY=bit0`/`SYSERR=bit2`, `MHICFG` NHWER=0, `DEV_WAKE` db 127, targeted cache sync, high-then-low doorbells, ER0 `MHI_STATE_M1`/`SYS_ERR` handling, ER rp/wp & ring-full reclaim), BHI + Sahara, `IPCR` QRTR (chan `20`/`21`, `DMS`/`NAS`/`WDS`/`UIM`/`WMS`/`RMTFS`), software `IP_HW0` (chan `100`/`101`) & QMAP/QMAPv4/raw-IP framing |
| `Sdx55Rmtfs.h` / `Sdx55Rmtfs.c` | Read-only / RAM-backed QMI `RMTFS` (`0x0E`) server (`OPEN`, `CLOSE`, `ALLOC_BUFF`, `RW_IOVEC`, `GET_DEV_ERROR`, `FORCE_SYNC`); `FSG` forced strictly read-only, all writes stay in volatile RAM (never touches real UFS `modemst1/2/fsg`) |
| `EnumaBasebandDriver.cpp` | XNU IOKit driver (`enuma_baseband_start()`, `enuma_baseband_set_firmware_provider()`, `enuma_baseband_seed_rmtfs()`, `enuma_baseband_diag[8]`, CB7 Stage-1 8 MiB IOVA arena `0xA1000000..0xA17FFFFF` with WB coherent mapping, RAM-backed `RMTFS` QRTR server, `SYS_ERR` recovery) + `QcomBaseband.h` `21H461` bridge (`AppleBasebandPCIInterface` / `pdp_ip0..3` / `WDS`/`NAS`/`UIM`/`WMS`) |
| `test_baseband.c` | Host unit tests + `_Static_assert` ABI/register checks for `Sm8250Pcie2Modem`, `Sdx55Mhi`, & `Sdx55Rmtfs` |

## Host Unit Tests (WSL2)

```bash
clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined Sm8250Pcie2Modem.c Sdx55Mhi.c Sdx55Rmtfs.c test_baseband.c -o /tmp/test_bb_clang
setarch x86_64 -R /tmp/test_bb_clang

gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined Sm8250Pcie2Modem.c Sdx55Mhi.c Sdx55Rmtfs.c test_baseband.c -o /tmp/test_bb_gcc
/tmp/test_bb_gcc
```

> **WSL2 Note**: Under WSL2, `clang` ASan binaries can segfault at startup due to high-entropy ASLR shadow mapping; running with `setarch x86_64 -R` disables ASLR for the test process and runs full ASan/UBSan checks cleanly.

## Items Pending On-Device Verification (待上机确认)

1. **`mdm0` Sideband GPIO Tiles (`gpio1, 3, 56, 57`)**: `gpio85/86/87` are verified in `TLMM_NORTH` (`0x0F900000`, matching PCIe0 `79/80/81`). `gpio1/3/56/57` currently default to `TLMM_SOUTH` (`0x0F500000`); confirm exact tile in `pinctrl-sm8250.c` / on-device TLMM readback.
2. **PCIe2 `pcie_2_ldo` (`0x16 0x47`) / `clkref` Clock**: Present in `fdt-live.dts` (`qcom,pcie@1c10000` `clock-names`) but absent from upstream `gcc-sm8250.c` PCIe2 branch list; confirm whether bootloader leaves it enabled or if a separate `clkref` offset is needed.
3. **SDX55M MHI MMIO Window Registers**: `MHICTRLBASE/LIMIT` (`0x80`/`0x88`) and `MHIDATABASE/LIMIT` (`0x98`/`0xA0`) offsets and `SDX55M` Sahara `image_id` -> `.cache/firmware/sdx55m/` mapping when `EE != AMSS`.

## Firmware Extraction Checklist (Read-Only)

> **CRITICAL**: `modem` is a red-line partition. **NEVER** flash, erase, `dd` to, or otherwise modify `modem`, `xbl*`, `abl*`, `tz`, `hyp`, `persist`, or `RPMB` on the device.

1. Confirm target device is `enuma` (`adb -s <serial> shell getprop ro.product.device` == `enuma`).
2. Extract SDX55M firmware **read-only** into `.cache/firmware/sdx55m/` (already present locally with `sbl1.mbn`, `qdsp6sw.mbn`, `aop.mbn`, `tz.mbn`, `hyp.mbn`, `apps.mbn`, `acdb.mbn`, `devcfg.mbn`, `xbl_cfg.elf`, `modemr.jsn`; never commit vendor binaries to Git).

## Integration Checklist

1. Add `package/baseband/Sm8250Pcie2Modem.c`, `package/baseband/Sdx55Mhi.c`, and `package/baseband/EnumaBasebandDriver.cpp` to the build manifest with `UniXNU/drivers/QcomBaseband/baseband/` in the include path.
2. Register a firmware provider via `enuma_baseband_set_firmware_provider()` if SDX55M boots in `PBL`/`SBL` (skipped automatically if `EE=AMSS`), and call `enuma_baseband_start()`.
3. Monitor `enuma_baseband_diag[0..7]` (`stage 1..10`, `diag[7] == 1` ready).
