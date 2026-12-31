#!/usr/bin/env python3
"""Build the board-drivers archive against generated XNU objects and headers."""

import runpy
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bindings_common import (
    BASE,
    DEVICE,
    DONOR,
    compile_c,
    late_globalize,
    require,
    run,
    run_cli,
    with_diag_level,
)


def compile_cxx_relaxed(record, src, obj, incdirs, call):
    args = iter(record["arguments"])
    cmd = []
    for arg in args:
        if arg == record["file"]:
            cmd.append(src)
        elif arg == "-o":
            next(args)
            cmd.extend((arg, obj))
        elif arg in ("-MF", "-MQ", "-MT", "-MJ"):
            next(args)
        elif arg == "-Xclang":
            nxt = next(args)
            if not nxt.startswith("-W"):
                cmd.extend((arg, nxt))
        elif arg in ("-MD", "-MMD", "-MP") or arg.startswith("-W"):
            continue
        else:
            cmd.append(arg)
    cmd.append("-w")
    for inc in incdirs:
        cmd.extend(("-I", inc))
    call(obj.stem, cmd, record["directory"])


def compile_bsd_c(record, headers, src, obj, incdirs, call):
    args = iter(record["arguments"])
    cmd = []
    for arg in args:
        if arg == record["file"]:
            cmd.append(src)
        elif arg == "-o":
            next(args)
            cmd.extend((arg, obj))
        elif arg in ("-MF", "-MQ", "-MT", "-MJ"):
            next(args)
        elif arg == "-xc++":
            cmd.append("-xc")
        elif arg.startswith(("-std=c++", "-fno-rtti", "-fno-exceptions", "-stdlib=", "-fapple-kext")):
            continue
        elif arg == "-Xclang":
            nxt = next(args)
            if not nxt.startswith("-W"):
                cmd.extend((arg, nxt))
        elif arg in ("-MD", "-MMD", "-MP") or arg.startswith("-W"):
            continue
        else:
            cmd.append(arg)
    cmd.extend((
        "-std=gnu11", "-w",
        "-DBSD_KERNEL_PRIVATE", "-DPRIVATE", "-DSK_ENABLE_NEON=0",
        "-include", headers / "source/libkern/libkern/section_keywords.h",
        "-I", headers / "source/bsd",
        "-I", headers / "build/ios-obj/EXPORT_HDRS/bsd",
        "-I", headers / "source/osfmk",
        "-I", headers / "source/libkern",
    ))
    for inc in incdirs:
        cmd.extend(("-I", inc))
    call(obj.stem, cmd, record["directory"])


def build_board(output, record, headers):
    hid = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))
    out = output / "board"
    out.mkdir()
    power_dir = DEVICE / "package/power"
    usb_dir = DEVICE / "package/usb"
    disp_dir = DEVICE / "package/display"
    wifi_dir = DEVICE / "package/wifi"
    bt_dir = DEVICE / "package/bluetooth"
    audio_dir = DEVICE / "package/audio"
    baseband_dir = DEVICE / "package/baseband"
    camera_dir = DEVICE / "package/camera"
    video_dir = DEVICE / "package/video"
    sensors_dir = DEVICE / "package/sensors"
    qcom_bb_dir = BASE / "drivers/QcomBaseband/baseband"
    qcom_ipa_dir = BASE / "drivers/QcomBaseband/ipa"
    shutil.copyfile(power_dir / "EnumaGeniI2c.h", out / "EnumaGeniI2c.h")
    shutil.copyfile(DEVICE / "package/EnumaSpmiLock.h", out / "EnumaSpmiLock.h")
    shutil.copyfile(DEVICE / "package/AppsSmmuLock.h", out / "AppsSmmuLock.h")
    shutil.copyfile(power_dir / "EnumaThermal.h", out / "EnumaThermal.h")
    shutil.copyfile(power_dir / "EnumaFreqOptPolicy.h", out / "EnumaFreqOptPolicy.h")
    shutil.copyfile(power_dir / "Bq25970Pump.h", out / "Bq25970Pump.h")
    shutil.copyfile(power_dir / "Pm8150bPdPhy.h", out / "Pm8150bPdPhy.h")
    shutil.copyfile(power_dir / "EnumaRtcCore.h", out / "EnumaRtcCore.h")
    shutil.copyfile(power_dir / "EnumaTimebaseCompat.h", out / "EnumaTimebaseCompat.h")
    shutil.copyfile(usb_dir / "Sm8250Dwc3.h", out / "Sm8250Dwc3.h")
    shutil.copyfile(usb_dir / "EnumaFrameTrace.h", out / "EnumaFrameTrace.h")
    shutil.copyfile(usb_dir / "EnumaAutotestCore.h", out / "EnumaAutotestCore.h")
    shutil.copyfile(wifi_dir / "Sm8250Pcie.h", out / "Sm8250Pcie.h")
    shutil.copyfile(wifi_dir / "Qca6390Wifi.h", out / "Qca6390Wifi.h")
    shutil.copyfile(wifi_dir / "EnumaWifiNet.h", out / "EnumaWifiNet.h")
    shutil.copyfile(wifi_dir / "WifiScan.h", out / "WifiScan.h")
    shutil.copyfile(wifi_dir / "WifiScanPolicy.h", out / "WifiScanPolicy.h")
    shutil.copyfile(wifi_dir / "WifiScanResult.h", out / "WifiScanResult.h")
    shutil.copyfile(bt_dir / "EnumaBtBoard.h", out / "EnumaBtBoard.h")
    shutil.copyfile(bt_dir / "EnumaBtTransport.h", out / "EnumaBtTransport.h")
    ath11k_inc = DEVICE.parent / ".bk-cache/ath11k-work/include"
    ath11k_lib = DEVICE.parent / ".bk-cache/ath11k-out/libEnumaAth11kWifi.a"
    require(ath11k_inc.is_dir(), f"missing ath11k headers: {ath11k_inc}")
    require(ath11k_lib.is_file(), f"missing ath11k archive: {ath11k_lib}")
    for hdr in ("nw_abi.h", "nw_control.h", "nw_control_endpoint.h"):
        shutil.copyfile(ath11k_inc / hdr, out / hdr)
    shutil.copyfile(audio_dir / "BoleroTxMacro.h", out / "BoleroTxMacro.h")
    shutil.copyfile(audio_dir / "Cs35l41Amp.h", out / "Cs35l41Amp.h")
    shutil.copyfile(audio_dir / "EnumaAudioGuard.h", out / "EnumaAudioGuard.h")
    shutil.copyfile(audio_dir / "EnumaAudioSpin.h", out / "EnumaAudioSpin.h")
    shutil.copyfile(audio_dir / "J716fFat16.h", out / "J716fFat16.h")
    shutil.copyfile(audio_dir / "Sm8250LpassAudio.h", out / "Sm8250LpassAudio.h")
    shutil.copyfile(camera_dir / "Pm8008Regulator.h", out / "Pm8008Regulator.h")
    shutil.copyfile(camera_dir / "Sm8250Camss.h", out / "Sm8250Camss.h")
    shutil.copyfile(camera_dir / "EnumaCameraSensor.h", out / "EnumaCameraSensor.h")
    shutil.copyfile(camera_dir / "EnumaCameraAbi.h", out / "EnumaCameraAbi.h")
    shutil.copyfile(camera_dir / "EnumaCameraDemosaic.h", out / "EnumaCameraDemosaic.h")
    shutil.copyfile(camera_dir / "Ov50c40Init.h", out / "Ov50c40Init.h")
    shutil.copyfile(video_dir / "EnumaVenusCore.h", out / "EnumaVenusCore.h")
    shutil.copyfile(video_dir / "EnumaVenus.h", out / "EnumaVenus.h")
    shutil.copyfile(video_dir / "EnumaVenusTestFrame.h", out / "EnumaVenusTestFrame.h")
    shutil.copyfile(video_dir / "IrisMedia.h", out / "IrisMedia.h")
    shutil.copyfile(video_dir / "VtWire.h", out / "VtWire.h")
    for shdr in ("EnumaSlpiBoard.h", "EnumaFastRpcCore.h", "EnumaQrtrCore.h",
                 "EnumaSensorsPack.h", "J716fExt4Ro.h"):
        shutil.copyfile(sensors_dir / shdr, out / shdr)
    shutil.copyfile(audio_dir / "OriginalAudio2DeviceABI.h", out / "OriginalAudio2DeviceABI.h")
    shutil.copyfile(audio_dir / "EnumaAudioHal.h", out / "EnumaAudioHal.h")
    shutil.copyfile(baseband_dir / "Sm8250Pcie2Modem.h", out / "Sm8250Pcie2Modem.h")
    shutil.copyfile(baseband_dir / "Sdx55Mhi.h", out / "Sdx55Mhi.h")
    shutil.copyfile(baseband_dir / "Sdx55Rmtfs.h", out / "Sdx55Rmtfs.h")
    shutil.copyfile(baseband_dir / "Sdx55QmiLoc.h", out / "Sdx55QmiLoc.h")
    shutil.copyfile(baseband_dir / "Sdx55QmiWms.h", out / "Sdx55QmiWms.h")
    shutil.copyfile(baseband_dir / "Sdx55Tftp.h", out / "Sdx55Tftp.h")
    shutil.copyfile(baseband_dir / "EnumaBbData.h", out / "EnumaBbData.h")
    shutil.copyfile(baseband_dir / "EnumaBbPdpCore.h", out / "EnumaBbPdpCore.h")
    shutil.copyfile(qcom_bb_dir / "QcomBaseband.h", out / "QcomBaseband.h")
    def call(tag, argv, cwd):
        return run("board-" + tag, argv, cwd, output)
    hid["compile_cxx"](record, power_dir / "EnumaBacklight.cpp", out / "EnumaBacklight.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaBattery.cpp", out / "EnumaBattery.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaTorch.cpp", out / "EnumaTorch.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaRtc.cpp", out / "EnumaRtc.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaCpuFreq.cpp", out / "EnumaCpuFreq.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaPowerControl.cpp", out / "EnumaPowerControl.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaThermal.cpp", out / "EnumaThermal.o", out, call)
    hid["compile_cxx"](record, usb_dir / "EnumaUsbCdc.cpp", out / "EnumaUsbCdc.o", out, call)
    hid["compile_cxx"](record, disp_dir / "EnumaDpuSmmu.cpp", out / "EnumaDpuSmmu.o", out, call)
    hid["compile_cxx"](record, wifi_dir / "EnumaWifiDriver.cpp", out / "EnumaWifiDriver.o", out, call)
    hid["compile_cxx"](record, bt_dir / "EnumaBtDriver.cpp", out / "EnumaBtDriver.o", out, call)
    compile_bsd_c(record, headers, bt_dir / "EnumaBtTransport.c", out / "EnumaBtTransport.o", (out,), call)
    compile_bsd_c(record, headers, power_dir / "EnumaTimebaseCompat.c", out / "EnumaTimebaseCompat.o", (out,), call)
    compile_bsd_c(record, headers, power_dir / "EnumaMonotonicClock.c", out / "EnumaMonotonicClock.o", (out,), call)
    hid["compile_cxx"](record, wifi_dir / "EnumaAth11kStack.cpp", out / "EnumaAth11kStack.o", out, call)
    ath_net_obj = out / "EnumaAth11kNet.o"
    hid["compile_cxx"](record, wifi_dir / "EnumaAth11kNet.cpp", ath_net_obj, out, call)
    ath_net_late = out / "EnumaAth11kNet.late.o"
    call("ath11k-net-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                             ath_net_obj, ath_net_late], output)
    late_globalize(ath_net_late, "__GLOBAL__sub_I_EnumaAth11kNet.cpp", hid["macho"])
    ath11k_objs_dir = out / "ath11k-objs"
    ath11k_objs_dir.mkdir(exist_ok=True)
    call("ath11k-extract", ["llvm-ar", "x", ath11k_lib], ath11k_objs_dir)
    ath11k_objs = sorted(ath11k_objs_dir.glob("*.o"))
    require(len(ath11k_objs) >= 100, f"unexpected ath11k object count: {len(ath11k_objs)}")
    hid["compile_cxx"](record, audio_dir / "EnumaAudioDriver.cpp", out / "EnumaAudioDriver.o", out, call)
    hid["compile_cxx"](record, baseband_dir / "EnumaBasebandDriver.cpp", out / "EnumaBasebandDriver.o", out, call)
    hid["compile_cxx"](record, baseband_dir / "EnumaBbPdp.cpp", out / "EnumaBbPdp.o", out, call)
    hid["compile_cxx"](record, camera_dir / "EnumaCameraDriver.cpp", out / "EnumaCameraDriver.o", out, call)
    cam_svc_obj = out / "EnumaCameraService.o"
    hid["compile_cxx"](record, camera_dir / "EnumaCameraService.cpp", cam_svc_obj, out, call)
    cam_svc_late = out / "EnumaCameraService.late.o"
    call("camera-service-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                                 cam_svc_obj, cam_svc_late], output)
    late_globalize(cam_svc_late, "__GLOBAL__sub_I_EnumaCameraService.cpp", hid["macho"])
    hid["compile_cxx"](record, video_dir / "EnumaVenus.cpp", out / "EnumaVenus.o", out, call)
    hid["compile_cxx"](record, video_dir / "EnumaVenusMedia.cpp", out / "EnumaVenusMedia.o", out, call)
    hid["compile_cxx"](record, video_dir / "VtParavirt.cpp", out / "VtParavirt.o", out, call)
    hid["compile_cxx"](record, video_dir / "VtHost.cpp", out / "VtHost.o", out, call)
    hid["compile_cxx"](record, sensors_dir / "EnumaSlpiProbe.cpp", out / "EnumaSlpiProbe.o", out, call)
    compile_cxx_relaxed(record, baseband_dir / "EnumaCommCenterBridge.cpp", out / "EnumaCommCenterBridge.o",
                        (baseband_dir, qcom_bb_dir, qcom_ipa_dir), call)
    audio_hal_obj = out / "EnumaAudioHal.o"
    hid["compile_cxx"](record, audio_dir / "EnumaAudioHal.cpp", audio_hal_obj, out, call)
    audio_hal_late = out / "EnumaAudioHal.late.o"
    call("audio-hal-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                            audio_hal_obj, audio_hal_late], output)
    late_globalize(audio_hal_late, "__GLOBAL__sub_I_EnumaAudioHal.cpp", hid["macho"])
    donor_raw = DONOR.read_bytes()
    a2_needle = struct.pack("<QQ", 0xFFFFFFF005F7C8D0, 0xFFFFFFF005F7C8D4)
    a2_off = donor_raw.find(a2_needle)
    require(a2_off >= 0 and donor_raw.count(a2_needle) == 1, "IOAudio2Device vtable not found in donor")
    a2_slots = [struct.unpack_from("<Q", donor_raw, a2_off + i * 8)[0] - 0x1000000 for i in range(197)]
    require(a2_slots[21] == 0xFFFFFFF004F7CA44 and a2_slots[168] == 0xFFFFFFF004F7CE14 and a2_slots[196] == 0xFFFFFFF004F7D724,
            "IOAudio2Device vtable sentinel mismatch")
    audio_bindings = {
        "__ZN14IOAudio2Device10gMetaClassE": 0xFFFFFFF006AFE358,
        "__ZN14IOAudio2DeviceC2EPK11OSMetaClass": 0xFFFFFFF004F7C88C,
        "__ZN14IOAudio2DeviceD2Ev": 0xFFFFFFF004F7C8CC,
        "__ZTV14IOAudio2Device": 0xFFFFFFF005DFC458,
        "__ZN14IOAudio2Device4initEP12OSDictionary": a2_slots[21],
        "__ZN14IOAudio2Device13setPropertiesEP8OSObject": a2_slots[44],
        "__ZN14IOAudio2Device15configureReportEP19IOReportChannelListjPvS2_": a2_slots[81],
        "__ZN14IOAudio2Device12updateReportEP19IOReportChannelListjPvS2_": a2_slots[82],
        "__ZN14IOAudio2Device13newUserClientEP4taskPvjP12OSDictionaryPP12IOUserClient": a2_slots[140],
        "__ZN14IOAudio2Device9isRunningEv": a2_slots[168],
        "__ZN14IOAudio2Device15getStatusBufferEv": a2_slots[174],
        "__ZN14IOAudio2Device16sendNotificationEjjjjyy": a2_slots[180],
    }
    for s in (*range(171, 174), *range(175, 180), *range(181, 183), *range(184, 194), 195, 196):
        audio_bindings[f"__ZN14IOAudio2Device9opaque{s}Ev"] = a2_slots[s]
    audio_asm = out / "audio-bindings.S"
    audio_asm.write_text("".join(f".globl {name}\n.set {name}, {val:#x}\n"
                                 for name, val in sorted(audio_bindings.items())))
    audio_bind_obj = out / "audio-bindings.o"
    call("audio-bindings", [record["arguments"][0], "--target=arm64-apple-ios17.0",
                            "-c", audio_asm, "-o", audio_bind_obj], output)
    compile_c(record, power_dir / "EnumaGeniI2c.c", out / "EnumaGeniI2c.o", (out,), call)
    compile_c(record, power_dir / "EnumaThermalCore.c", out / "EnumaThermalCore.o", (out,), call)
    compile_c(record, power_dir / "Bq25970Pump.c", out / "Bq25970Pump.o", (out,), call)
    compile_c(record, power_dir / "Pm8150bPdPhy.c", out / "Pm8150bPdPhy.o", (out,), call)
    compile_c(record, power_dir / "EnumaRtcCore.c", out / "EnumaRtcCore.o", (out,), call)
    compile_c(record, usb_dir / "Sm8250Dwc3.c", out / "Sm8250Dwc3.o", (out,), call)
    compile_c(record, usb_dir / "EnumaFrameTrace.c", out / "EnumaFrameTrace.o", (out,), call)
    compile_c(record, usb_dir / "EnumaAutotestCore.c", out / "EnumaAutotestCore.o", (out,), call)
    compile_c(record, wifi_dir / "Sm8250Pcie.c", out / "Sm8250Pcie.o", (out,), call)
    compile_c(record, wifi_dir / "Qca6390Wifi.c", out / "Qca6390Wifi.o", (out,), call)
    compile_c(record, audio_dir / "BoleroTxMacro.c", out / "BoleroTxMacro.o", (out,), call)
    compile_c(record, audio_dir / "Cs35l41Amp.c", out / "Cs35l41Amp.o", (out,), call)
    halo_data_c = out / "Cs35l41HaloData.c"
    halo_fw_dir = DEVICE / ".cache/firmware/audio"
    run("cs35l41-halo-gen",
        [sys.executable, DEVICE / "scripts/gen_cs35l41_halo_data.py",
         "--fw-dir", halo_fw_dir, "--out", halo_data_c],
        output, output)
    compile_c(record, audio_dir / "Cs35l41Halo.c", out / "Cs35l41Halo.o", (out, audio_dir), call)
    compile_c(record, halo_data_c, out / "Cs35l41HaloData.o", (out, audio_dir), call)
    compile_c(record, audio_dir / "J716fFat16.c", out / "J716fFat16.o", (out,), call)
    compile_c(record, audio_dir / "Sm8250LpassAudio.c", out / "Sm8250LpassAudio.o", (out,), call)
    compile_c(record, baseband_dir / "Sm8250Pcie2Modem.c", out / "Sm8250Pcie2Modem.o", (out,), call)
    compile_c(record, camera_dir / "Pm8008Regulator.c", out / "Pm8008Regulator.o", (out,), call)
    compile_c(record, camera_dir / "Sm8250Camss.c", out / "Sm8250Camss.o", (out,), call)
    compile_c(record, camera_dir / "EnumaCameraSensor.c", out / "EnumaCameraSensor.o", (out,), call)
    compile_c(record, video_dir / "EnumaVenusCore.c", out / "EnumaVenusCore.o", (out,), call)
    compile_c(record, sensors_dir / "J716fExt4Ro.c", out / "J716fExt4Ro.o", (out,), call)
    compile_c(record, power_dir / "EnumaBuiltinBootArgs.c", out / "EnumaBuiltinBootArgs.o", (out,), call)
    compile_c(record, baseband_dir / "Sdx55Mhi.c", out / "Sdx55Mhi.o", (out,), call)
    compile_c(record, baseband_dir / "Sdx55Rmtfs.c", out / "Sdx55Rmtfs.o", (out,), call)
    compile_c(record, baseband_dir / "Sdx55QmiLoc.c", out / "Sdx55QmiLoc.o", (out,), call)
    compile_c(record, baseband_dir / "Sdx55QmiWms.c", out / "Sdx55QmiWms.o", (out,), call)
    amss_bin = DEVICE / ".cache/firmware/ath11k/QCA6390/hw2.0/amss20.bin"
    bdf_bin = DEVICE / ".cache/firmware/ath11k/QCA6390/hw2.0/bd_k81.elf"
    m3_bin = DEVICE / ".cache/firmware/ath11k/QCA6390/hw2.0/m3.bin"
    require(amss_bin.is_file(), f"missing QCA6390 firmware: {amss_bin}")
    require(bdf_bin.is_file(), f"missing QCA6390 BDF: {bdf_bin}")
    require(m3_bin.is_file(), f"missing QCA6390 M3 firmware: {m3_bin}")
    amss_asm = out / "qca6390_amss_blob.S"
    amss_asm.write_text(
        ".section __DATA,__const\n"
        ".globl _g_qca6390_amss_fw\n"
        ".globl _g_qca6390_amss_fw_end\n"
        ".globl _g_qca6390_bdf_fw\n"
        ".globl _g_qca6390_bdf_fw_end\n"
        ".globl _g_qca6390_m3_fw\n"
        ".globl _g_qca6390_m3_fw_end\n"
        ".p2align 4\n"
        "_g_qca6390_amss_fw:\n"
        f'.incbin "{amss_bin}"\n'
        "_g_qca6390_amss_fw_end:\n"
        ".p2align 4\n"
        "_g_qca6390_bdf_fw:\n"
        f'.incbin "{bdf_bin}"\n'
        "_g_qca6390_bdf_fw_end:\n"
        ".p2align 4\n"
        "_g_qca6390_m3_fw:\n"
        f'.incbin "{m3_bin}"\n'
        "_g_qca6390_m3_fw_end:\n"
    )
    amss_obj = out / "qca6390_amss_blob.o"
    call("qca-amss", [record["arguments"][0], "--target=arm64-apple-ios17.0", "-c", amss_asm, "-o", amss_obj], output)
    bt_fw_bin = DEVICE / ".cache/firmware/qca6390-bt/htbtfw20.tlv"
    bt_nv_bin = DEVICE / ".cache/firmware/qca6390-bt/htnv20.bin"
    require(bt_fw_bin.is_file(), f"missing QCA6390 BT FW: {bt_fw_bin}")
    require(bt_nv_bin.is_file(), f"missing QCA6390 BT NV: {bt_nv_bin}")
    bt_asm = out / "qca6390_bt_blob.S"
    bt_asm.write_text(
        ".section __DATA,__const\n"
        ".globl _g_qca6390_bt_fw\n"
        ".globl _g_qca6390_bt_fw_end\n"
        ".globl _g_qca6390_bt_nv\n"
        ".globl _g_qca6390_bt_nv_end\n"
        ".p2align 4\n"
        "_g_qca6390_bt_fw:\n"
        f'.incbin "{bt_fw_bin}"\n'
        "_g_qca6390_bt_fw_end:\n"
        ".p2align 4\n"
        "_g_qca6390_bt_nv:\n"
        f'.incbin "{bt_nv_bin}"\n'
        "_g_qca6390_bt_nv_end:\n"
    )
    bt_blob_obj = out / "qca6390_bt_blob.o"
    call("qca-bt-fw", [record["arguments"][0], "--target=arm64-apple-ios17.0", "-c", bt_asm, "-o", bt_blob_obj], output)
    run("board-archive", ["llvm-ar", "rcsD", output / "libEnumaBoardDrivers.a",
                          out / "EnumaBacklight.o", out / "EnumaBattery.o", out / "EnumaTorch.o",
                          out / "EnumaRtc.o",
                          out / "EnumaRtcCore.o", out / "EnumaCpuFreq.o", out / "EnumaPowerControl.o",
                          out / "EnumaBuiltinBootArgs.o",
                          out / "EnumaTimebaseCompat.o", out / "EnumaMonotonicClock.o",
                          out / "EnumaThermal.o", out / "EnumaThermalCore.o",
                          out / "Bq25970Pump.o", out / "Pm8150bPdPhy.o",
                          out / "EnumaUsbCdc.o", out / "EnumaDpuSmmu.o", out / "EnumaWifiDriver.o",
                          out / "EnumaAth11kStack.o", ath_net_late,
                          *ath11k_objs,
                          out / "EnumaAudioDriver.o", audio_hal_late, audio_bind_obj,
                          out / "BoleroTxMacro.o",
                          out / "Cs35l41Amp.o", out / "Cs35l41Halo.o", out / "Cs35l41HaloData.o",
                          out / "J716fFat16.o", out / "Sm8250LpassAudio.o",
                          out / "EnumaBasebandDriver.o", out / "EnumaBbPdp.o", out / "EnumaCommCenterBridge.o",
                          out / "Sm8250Pcie2Modem.o", out / "Sdx55Mhi.o", out / "Sdx55Rmtfs.o",
                          out / "Sdx55QmiLoc.o", out / "Sdx55QmiWms.o",
                          out / "EnumaCameraDriver.o", cam_svc_late, out / "Pm8008Regulator.o",
                          out / "Sm8250Camss.o", out / "EnumaCameraSensor.o",
                          out / "EnumaVenus.o", out / "EnumaVenusCore.o",
                          out / "EnumaVenusMedia.o", out / "VtParavirt.o", out / "VtHost.o",
                          out / "EnumaSlpiProbe.o", out / "J716fExt4Ro.o",
                          out / "EnumaGeniI2c.o", out / "Sm8250Dwc3.o",
                          out / "EnumaFrameTrace.o", out / "EnumaAutotestCore.o",
                          out / "Sm8250Pcie.o", out / "Qca6390Wifi.o", amss_obj,
                          out / "EnumaBtDriver.o", out / "EnumaBtTransport.o", bt_blob_obj], output, output)
    return ()


def main(argv=None):
    run_cli(
        "board",
        lambda args, headers, _tree, _record_path, record: build_board(
            args.output, with_diag_level(record, args.diag_level), headers),
        require_prelink=False,
        description=__doc__,
        argv=argv,
    )


if __name__ == "__main__":
    main()
