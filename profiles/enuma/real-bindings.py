#!/usr/bin/env python3
"""Build one real ABI binding group from the generated bootstrap prelink."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tarfile
from types import SimpleNamespace


DEVICE = Path(__file__).resolve().parents[2]
BASE = DEVICE.parent.parent / "UniXNU"
EXTERNAL = DEVICE.parent / "external/enuma-full-ext"
DISPLAY_SOURCE = EXTERNAL / "display-legacy-20261208"
HID_SOURCE = EXTERNAL / "hid-71a40e76"
DONOR = DEVICE / "out/apple-inputs/kernelcache.decompressed"
HID_REVISION = "71a40e76daeae1bb4127546f96ffa7339c7a06ff"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def one(text, before, after):
    require(text.count(before) == 1, "source transform anchor differs: " + before[:80])
    return text.replace(before, after, 1)


def run(tag, argv, cwd, output):
    argv = [str(value) for value in argv]
    result = subprocess.run(argv, cwd=cwd, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    (output / (tag + ".log")).write_text(result.stdout)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines() if "error:" in line.lower()),
                     next(iter(result.stdout.splitlines()), f"exit {result.returncode}"))
        raise ValueError(f"{tag}: {first}; log: {output / (tag + '.log')}")
    return result.stdout


def setup(headers_archive, xnu, prelink, output):
    require(json.loads(prelink[1].read_text())["candidate_sha256"] == sha(prelink[0]),
            "bootstrap prelink report mismatch")
    output.mkdir()
    core = load("enuma_core", DEVICE / "scripts/enuma-core-node-20261202.py")
    direct = load("enuma_direct", DEVICE / "profiles/enuma/direct-board.py")
    arm = load("enuma_arm", DEVICE / "profiles/enuma/arm-drivers.py")
    merge = load("enuma_merge", DEVICE / "profiles/enuma/merge-filelist.py")
    merge.xnu_inputs(*xnu)
    headers = output / "headers"
    core.unpack_headers(headers_archive, headers)
    with tarfile.open(xnu[0], "r:") as archive:
        record = direct.compile_record(archive, "iokit/DEVELOPMENT/IOPlatformExpert.cpo")
    record = arm.staged_record(direct, record, headers)
    record_path = headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
    record_path.write_text(json.dumps(record) + "\n")
    tree = output / "tree"
    (tree / ".cache").mkdir(parents=True)
    (tree / "build/xnu").mkdir(parents=True)
    (tree / ".cache/xnu-work").symlink_to(headers / "source", target_is_directory=True)
    (tree / ".cache/fakeroot").symlink_to(headers / "fakeroot", target_is_directory=True)
    (tree / "build/xnu/ios-obj").symlink_to(headers / "build/ios-obj", target_is_directory=True)
    os.environ.update(arm.environment(tree, os.environ))
    os.environ.update(PYTHONDONTWRITEBYTECODE="1", GIT_OPTIONAL_LOCKS="0", GIT_NO_LAZY_FETCH="1")
    return headers, tree, record_path, record


def relocation_slots(raw, image, symbols, symbol, count):
    table, = [va for name, _, _, va in symbols if name == symbol]
    section, = [section for segment in image["segments"] for section in segment["sections"]
                if section["va"] <= table < section["va"] + section["size"]]
    start, total = struct.unpack_from("<2I", raw, section["command_offset"] + 56)
    relocations = {}
    for index in range(total):
        offset, bits = struct.unpack_from("<2I", raw, start + index * 8)
        if bits >> 27 & 1 and bits >> 28 == 0 and bits >> 25 & 3 == 3:
            relocations[section["va"] + offset] = symbols[bits & 0xffffff][0]
    slots = [relocations.get(table + 16 + index * 8) for index in range(count)]
    require(all(slots) and table + 16 + count * 8 not in relocations,
            f"invalid {count}-slot table: {symbol}")
    return slots


def late_globalize(path, name, macho):
    raw = bytearray(path.read_bytes())
    image = macho(raw)
    require(not any(section["name"] == "__mod_init_func" for segment in image["segments"]
                    for section in segment["sections"]), "initializer section remains")
    command = next(at for kind, at, _ in image["commands"] if kind == 2)
    table, count, strings, _ = struct.unpack_from("<4I", raw, command + 8)
    positions = []
    for index in range(count):
        at = table + 16 * index
        offset = strings + struct.unpack_from("<I", raw, at)[0]
        if raw[offset:raw.index(b"\0", offset)].decode() == name:
            positions.append(at + 4)
    require(len(positions) == 1 and raw[positions[0]] & 0x0f == 0x0e,
            "late initializer symbol differs")
    raw[positions[0]] |= 1
    path.write_bytes(raw)


def build_display(prelink, output, headers, tree, record):
    wrapper = load("enuma_display_wrapper",
                   DEVICE / "candidates/bootprogress-20261125/build-enuma-gop-legacy.py")
    builder = wrapper.load_builder(DISPLAY_SOURCE, tree, prelink[1], True, output)
    base, event, live = (output / name for name in ("display-base", "display-events", "display-live"))
    builder["build"](prelink[0], base)
    event.mkdir()
    live.mkdir()
    path = DEVICE / "candidates/bootprogress-display-events-20261126/build.py"
    text = path.read_text()
    start = text.index('    native_name = "NativeLegacyDisplay.cpp"', text.index("def generate("))
    end = text.index("    sample_new = one(", start)
    block = text[start:end].replace('    sample = (R5 / "sample.inc").read_text()\n', "")
    namespace = {}
    code = ("def apply_event(DISPLAY, out, one):\n" + block +
            '    (out / native_name).write_text(native_new)\n'
            '    (out / backend_name).write_text(backend_new)\n')
    exec(compile(code, str(path), "exec"), namespace)
    namespace["apply_event"](base, event, one)
    for name in ("display-events.h", "display-events.inc"):
        shutil.copyfile(path.parent / name, live / name)
    path = DEVICE / "candidates/bootprogress-live-banner-20261128/build.py"
    text = path.read_text()
    start = text.index('    source = (DISPLAY / "NativeLegacyDisplay.cpp").read_text()',
                       text.index("def stage():"))
    ending = '    (OUT / "EnumaLegacyDisplay.cpp").write_text(source)\n'
    end = text.index(ending, start) + len(ending)
    namespace = {}
    exec(compile("def apply_live(DISPLAY, OUT, one, need):\n" + text[start:end],
                 str(path), "exec"), namespace)
    namespace["apply_live"](event, live, one, require)
    for name in ("live-copy.h", "live-provider.h", "live-gate.h"):
        shutil.copyfile(path.parent / name, live / name)
    enuma_disp = (live / "EnumaLegacyDisplay.cpp").read_text()
    enuma_disp = one(
        enuma_disp,
        'void enuma_legacy_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");',
        'void enuma_legacy_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");\n'
        'void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");\n'
        'IOService *native_gop_presenter_create(void);\n'
        'void native_gop_presenter_set_source(IOService *, IOService *);\n'
        'bool native_gop_gpu_offer(IOService *, void *, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t, uint32_t);',
    )
    enuma_disp = one(
        enuma_disp,
        "IOService *displayObject, *displayNub;",
        "IOService *displayObject, *displayNub;\nstatic IOService *gpuHandoffPresenter;",
    )
    enuma_disp = one(
        enuma_disp,
        "    enuma_legacy_static_init();\n",
        "    enuma_legacy_static_init();\n    native_gop_presenter_static_init();\n",
    )
    enuma_disp = one(
        enuma_disp,
        "    displayObject->registerService();\n    enuma_bp_display_mark(ENUMA_DISPLAY_REGISTERED);\n",
        "    displayObject->registerService();\n"
        "    enuma_bp_display_mark(ENUMA_DISPLAY_REGISTERED);\n"
        "    {\n"
        "        unsigned gpu = 0;\n"
        '        if (PE_parse_boot_argn("sheng-fb-gpu", &gpu, sizeof(gpu)) && gpu == 1) {\n'
        "            IOService *handoff = native_gop_presenter_create();\n"
        "            IOService *home = IOService::getResourceService();\n"
        "            bool handoffAttached = false;\n"
        "            if (handoff && home) native_gop_presenter_set_source(handoff, nub);\n"
        "            if (handoff && home && handoff->init() &&\n"
        "                (handoffAttached = handoff->attach(home)) && handoff->start(home)) {\n"
        "                gpuHandoffPresenter = handoff;\n"
        "            } else {\n"
        "                if (handoffAttached) handoff->detach(home);\n"
        "                OSSafeReleaseNULL(handoff);\n"
        "            }\n"
        "        }\n"
        "    }\n",
    )
    enuma_disp = one(
        enuma_disp,
        "bool native_legacy_gpu_offer(void *, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t, uint32_t) { return false; }",
        "bool native_legacy_gpu_offer(void *display, IOMemoryDescriptor *memory, uint64_t stride, uint32_t width, uint32_t height, uint32_t format) {\n"
        "    return gpuHandoffPresenter && native_gop_gpu_offer(gpuHandoffPresenter, display, memory, stride, width, height, format);\n"
        "}",
    )
    (live / "EnumaLegacyDisplay.cpp").write_text(enuma_disp)
    for unit, source_path in (
        ("NativeLegacyDisplay", live / "NativeLegacyDisplay.cpp"),
        ("EnumaLegacyDisplay", live / "EnumaLegacyDisplay.cpp"),
        ("NativeGOPPresenter", BASE / "drivers/GopFramebuffer/NativeGOPPresenter.cpp"),
    ):
        args = iter(record["arguments"])
        argv = []
        for arg in args:
            if arg == record["file"]:
                argv.append(source_path)
            elif arg == "-o":
                next(args)
                argv.extend(("-o", live / (unit + ".o")))
            elif arg in ("-MF", "-MT", "-MQ", "-MJ"):
                next(args)
            elif arg not in ("-MD", "-MMD", "-MP"):
                argv.append(arg)
        argv.extend(("-I", live, "-I", base, "-I", base / "source",
                     "-I", BASE / "drivers/GopFramebuffer", "-I", headers / "source/osfmk"))
        run("compile-" + unit, argv, record["directory"], output)
    raw = (live / "NativeLegacyDisplay.o").read_bytes()
    image, symbols = builder["symbols"](raw)
    slots = relocation_slots(raw, image, [(name, kind, sec, va) for name, va, kind, sec in symbols],
                             "__ZTV19NativeLegacyDisplay", 358)
    require(slots == json.loads((base / "result.json").read_text())["abi"]["compiled_vtable_symbols"],
            "live display vtable differs from first-pass ABI")
    late = live / "NativeLegacyDisplay.late.o"
    run("display-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                         live / "NativeLegacyDisplay.o", late], output, output)
    late_globalize(late, "__GLOBAL__sub_I_NativeLegacyDisplay.cpp", builder["macho"])
    gop_late = live / "NativeGOPPresenter.late.o"
    run("gop-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                     live / "NativeGOPPresenter.o", gop_late], output, output)
    late_globalize(gop_late, "__GLOBAL__sub_I_NativeGOPPresenter.cpp", builder["macho"])
    archive = output / "libEnumaGopLegacy.a"
    run("display-archive", ["llvm-ar", "rcsD", archive, late, gop_late, live / "EnumaLegacyDisplay.o",
                            base / "original-bindings.o"], output, output)
    shutil.copyfile(base / "original-bindings.o", output / "display-bindings.o")
    return ("display-base/result.json", "display-live/NativeLegacyDisplay.o",
            "display-live/NativeLegacyDisplay.late.o")


def write_fw_blob_header(fw_path, out_path):
    data = fw_path.read_bytes()
    require(len(data) >= 0x40, f"invalid Novatek firmware blob: {fw_path}")
    lines = ["// Generated at build time from local .cache/firmware/novatek; do not commit.",
             "#pragma once", "#include <stdint.h>",
             f"static const uint8_t g_nvt36523_fw_blob[{len(data)}] = {{"]
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.append("};")
    out_path.write_text("\n".join(lines) + "\n")


def write_a650_fw_blobs_header(adreno_dir, out_path):
    blobs = (
        ("g_a650_gmu_fw", adreno_dir / "a650_gmu.bin"),
        ("g_a650_sqe_fw", adreno_dir / "a650_sqe.fw"),
        ("g_a650_zap_fw", adreno_dir / "a650_zap.elf"),
    )
    lines = ["// Generated at build time from local .cache/firmware/adreno; do not commit.",
             "#pragma once", "#include <stdint.h>"]
    hashes = {}
    for sym, fw_path in blobs:
        data = fw_path.read_bytes()
        require(len(data) >= 0x40, f"invalid Adreno firmware blob: {fw_path}")
        hashes[fw_path.name] = sha(fw_path)
        lines.append(f"static const uint8_t {sym}[{len(data)}] = {{")
        for i in range(0, len(data), 16):
            chunk = data[i:i + 16]
            lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
        lines.append("};")
    out_path.write_text("\n".join(lines) + "\n")
    return hashes


def compile_c(record, src, obj, incdirs, call):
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
        elif arg not in ("-MD", "-MMD", "-MP") and (not arg.startswith("-W") or arg.startswith("-Wno-")):
            cmd.append(arg)
    cmd.extend(("-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"))
    for inc in incdirs:
        cmd.extend(("-I", inc))
    call(obj.stem, cmd, record["directory"])


def build_hid(prelink, output, record):
    hid = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))
    donor = hid["check_donor"](prelink[0], json.loads(prelink[1].read_text()))
    out = output / "hid"
    out.mkdir()
    source = out / "NativeHidInput.cpp"
    shutil.copyfile(HID_SOURCE / "NativeHidInput.cpp", source)
    (out / "OriginalHidDeviceABI.h").write_text(hid["abi_header"]())
    publisher = (DEVICE / "candidates/bootprogress-hid-event-20261126/EnumaHidStandin.cpp").read_text()
    a = "#include <pexpert/pexpert.h>\n"
    b = '    printf("enuma HID stand-in: digitizer properties=%d\\n", ok);\n'
    publisher = one(publisher, a, a + '#include "once-report.h"\n')
    publisher = one(publisher, b, b + "    enuma_once_hid_publish((unsigned int)ok);\n")
    (out / "EnumaHidStandin.cpp").write_text(publisher)
    shutil.copyfile(DEVICE / "candidates/ustack-symbolize-20261128/once-report.h", out / "once-report.h")
    touch_dir = DEVICE / "package/touch"
    geni_dir = BASE / "drivers/QcomGeniSpi"
    fw_path = DEVICE / ".cache/firmware/novatek/novatek_nt36523_k81_fw01.bin"
    write_fw_blob_header(fw_path, out / "nvt36523_fw_blob.h")
    shutil.copyfile(geni_dir / "GeniSpi.h", out / "GeniSpi.h")
    shutil.copyfile(touch_dir / "Nvt36523.h", out / "Nvt36523.h")
    power_dir = DEVICE / "package/power"
    shutil.copyfile(power_dir / "EnumaGeniI2c.h", out / "EnumaGeniI2c.h")
    gpu_dir = DEVICE / "package/gpu"
    sm8250_gpu_dir = DEVICE.parent / "UniXNU-sm8250-common/kits/Sm8250Platform"
    adreno_fw_dir = BASE / "kits/AdrenoFirmware"
    adreno_pm4_dir = BASE / "kits/AdrenoPM4"
    arm_smmu_dir = BASE / "kits/ArmSmmu4K"
    gpu_fw_hashes = write_a650_fw_blobs_header(
        DEVICE / ".cache/firmware/adreno", out / "a650_fw_blobs.h")
    for hdr in ("A650Gmu.h", "A650GmuPower.h", "A650GmuRegions.h"):
        shutil.copyfile(sm8250_gpu_dir / hdr, out / hdr)
    shutil.copyfile(gpu_dir / "EnumaA650HwInit.h", out / "EnumaA650HwInit.h")
    shutil.copyfile(gpu_dir / "EnumaA650Zap.h", out / "EnumaA650Zap.h")
    for hdr in ("AdrenoFirmware.h", "AdrenoHfi.h", "AdrenoHfiStartup.h", "AdrenoHfiVotes.h"):
        shutil.copyfile(adreno_fw_dir / hdr, out / hdr)
    shutil.copyfile(adreno_pm4_dir / "AdrenoPM4.h", out / "AdrenoPM4.h")
    for hdr in arm_smmu_dir.glob("ArmSmmu4K*.h"):
        shutil.copyfile(hdr, out / hdr.name)
    adreno_drv_dir = BASE / "drivers/Adreno740"
    for hdr in list(adreno_drv_dir.glob("*.h")) + list(adreno_drv_dir.glob("*.inc")):
        shutil.copyfile(hdr, out / hdr.name)
    # Board-override headers must be copied AFTER upstream Adreno740 headers.
    shutil.copyfile(gpu_dir / "NativeAdrenoGpuContext.h", out / "NativeAdrenoGpuContext.h")
    def call(tag, argv, cwd):
        return run("hid-" + tag, argv, cwd, output)
    obj = out / "NativeHidInput.o"
    hid["compile_cxx"](record, source, obj, out, call)
    hid["compile_cxx"](record, out / "EnumaHidStandin.cpp", out / "EnumaHidStandin.o", out, call)
    hid["compile_cxx"](record, touch_dir / "EnumaTouchDriver.cpp", out / "EnumaTouchDriver.o", out, call)
    hid["compile_cxx"](record, touch_dir / "EnumaButtonsDriver.cpp", out / "EnumaButtonsDriver.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaBacklight.cpp", out / "EnumaBacklight.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaBattery.cpp", out / "EnumaBattery.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaCpuFreq.cpp", out / "EnumaCpuFreq.o", out, call)
    hid["compile_cxx"](record, gpu_dir / "EnumaGpuStage1.cpp", out / "EnumaGpuStage1.o", out, call)
    hid["compile_cxx"](record, gpu_dir / "EnumaGpuAccelerator.cpp", out / "EnumaGpuAccelerator.o", out, call)
    gpu_cxx_objs = []
    a6xx_overrides = (
        "NativeAdrenoRing.cpp",
        "NativeAdrenoIrq.cpp",
        "NativeAdrenoCpInit.cpp",
        "NativeAdrenoSmmuContext.cpp",
        "NativeAdrenoGpuContext.cpp",
    )
    adreno_common = (
        "NativeAdrenoPublish.cpp",
        "NativeAdrenoUserClient.cpp",
        "NativeAdrenoVm.cpp",
        "NativeAdrenoSubmit.cpp",
        "NativeAdrenoMemory.cpp",
        "NativeAdrenoSmmuMemory.cpp",
        "NativeAdrenoTimer.cpp",
        "NativeAdrenoSha256.cpp",
        "NativeAdrenoBoard.cpp",
        "NativeAdrenoCpu.cpp",
        "NativeAdrenoClient.cpp",
        "NativeAdrenoPreempt.cpp",
    )
    for name in a6xx_overrides:
        cxx_obj = out / (Path(name).stem + ".o")
        hid["compile_cxx"](record, gpu_dir / name, cxx_obj, out, call)
        gpu_cxx_objs.append(cxx_obj)
    adreno_record = dict(record)
    adreno_record["arguments"] = list(record["arguments"]) + [
        "-Dtask_get_gpu_role(t)=0",
        "-DPRIO_DARWIN_GPU_BACKGROUND=1",
        "-DPRIO_DARWIN_GPU_UTILITY=2",
    ]
    for name in adreno_common:
        cxx_obj = out / (Path(name).stem + ".o")
        hid["compile_cxx"](adreno_record, adreno_drv_dir / name, cxx_obj, out, call)
        gpu_cxx_objs.append(cxx_obj)
    accel_obj = out / "NativeAdrenoAccelerator.o"
    hid["compile_cxx"](record, BASE / "drivers/Adreno740/NativeAdrenoAccelerator.cpp", accel_obj,
                       BASE / "drivers/AdrenoMetal", call)
    accel_late = out / "NativeAdrenoAccelerator.late.o"
    call("accel-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func", accel_obj, accel_late], output)
    late_globalize(accel_late, "__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp", hid["macho"])
    adreno_bindings = {
        "__ZN15IOAcceleratorES10gMetaClassE": 0xfffffff006aeb688,
        "__ZN15IOAcceleratorESC2EPK11OSMetaClass": 0xfffffff004bd3b20,
        "__ZN15IOAcceleratorESD2Ev": 0xfffffff004bd3b64,
    }
    adreno_asm = out / "adreno-bindings.S"
    adreno_asm.write_text("".join(f".globl {name}\n.set {name}, {value:#x}\n"
                                  for name, value in sorted(adreno_bindings.items())))
    adreno_binding = out / "adreno-bindings.o"
    call("adreno-bindings", [record["arguments"][0], "--target=arm64-apple-ios17.0", "-c",
                             adreno_asm, "-o", adreno_binding], output)
    compile_c(record, touch_dir / "Nvt36523.c", out / "Nvt36523.o", (out,), call)
    compile_c(record, geni_dir / "GeniSpi.c", out / "GeniSpi.o", (out,), call)
    compile_c(record, power_dir / "EnumaGeniI2c.c", out / "EnumaGeniI2c.o", (out,), call)
    gpu_c_objs = []
    for name in ("EnumaA650HwInit", "EnumaA650Zap"):
        c_obj = out / (name + ".o")
        compile_c(record, gpu_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    for name in ("A650Gmu", "A650GmuPower", "A650GmuRegions"):
        c_obj = out / (name + ".o")
        compile_c(record, sm8250_gpu_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    for name in ("AdrenoFirmware", "AdrenoHfi", "AdrenoHfiStartup", "AdrenoHfiVotes"):
        c_obj = out / (name + ".o")
        compile_c(record, adreno_fw_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    for name in ("AdrenoPM4",):
        c_obj = out / (name + ".o")
        compile_c(record, adreno_pm4_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    for name in ("ArmSmmu4K", "ArmSmmu4KAudit", "ArmSmmu4KContext", "ArmSmmu4KLive",
                 "ArmSmmu4KMmio", "ArmSmmu4KProgram", "ArmSmmu4KStreams", "ArmSmmu4KTableMemory"):
        c_obj = out / (name + ".o")
        compile_c(record, arm_smmu_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    bindings, table, owned = hid["check_object"](obj.read_bytes(), donor)
    asm = out / "original-bindings.S"
    asm.write_text("".join(f".globl {name}\n.set {name}, {value:#x}\n"
                           for name, value in sorted(bindings.items())))
    binding = out / "original-bindings.o"
    call("bindings", [record["arguments"][0], "--target=arm64-apple-ios17.0", "-c", asm, "-o", binding], output)
    late = out / "NativeHidInput.late.o"
    call("late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func", obj, late], output)
    hid["late_init"](late)
    require(hid["check_object"](late.read_bytes(), donor) == (bindings, table, owned),
            "late HID ABI changed")
    run("hid-archive", ["llvm-ar", "rcsD", output / "libShengHidInputStandin.a",
                        late, binding, out / "EnumaHidStandin.o",
                        out / "EnumaTouchDriver.o", out / "EnumaButtonsDriver.o",
                        out / "EnumaBacklight.o", out / "EnumaBattery.o", out / "EnumaCpuFreq.o",
                        out / "EnumaGpuStage1.o", out / "EnumaGpuAccelerator.o",
                        *gpu_cxx_objs, accel_late, adreno_binding,
                        out / "Nvt36523.o", out / "GeniSpi.o", out / "EnumaGeniI2c.o", *gpu_c_objs], output, output)
    shutil.copyfile(binding, output / "hid-bindings.o")
    report = {"source_revision": HID_REVISION, "bindings": {name: hex(value) for name, value in bindings.items()},
              "slots": table, "owned": owned, "first_prelink_sha256": sha(prelink[0]),
              "touch_fw_sha256": sha(fw_path), "gpu_fw_sha256": gpu_fw_hashes}
    (out / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    return ("hid/result.json", "hid/NativeHidInput.o", "hid/NativeHidInput.late.o")


def build_pmgr(prelink, output, tree, record_path):
    pmgr = load("enuma_pmgr_builder", DEVICE / "scripts/build-enuma-platform-power.py")
    pmgr.build(SimpleNamespace(tree=tree, base=BASE, source=DEVICE / "package/ShengPlatformPower.cpp",
               compile_record=record_path, donor=DONOR, candidate=prelink[0], manifest=prelink[1],
               donor_sha256=sha(DONOR), candidate_sha256=sha(prelink[0]), manifest_sha256=sha(prelink[1])))
    built = tree / "build/sheng-platform-power"
    shutil.copyfile(built / "libShengPlatformPower.a", output / "libShengPlatformPower.a")
    shutil.copyfile(built / "original-bindings.o", output / "pmgr-bindings.o")
    shutil.copyfile(built / "build-report.json", output / "pmgr-report.json")
    shutil.copyfile(built / "contract/report.json", output / "pmgr-contract.json")
    return ("pmgr-report.json", "pmgr-contract.json")


def build(group, headers_archive, xnu, prelink, output):
    headers, tree, record_path, record = setup(headers_archive, xnu, prelink, output)
    if group == "display":
        names = build_display(prelink, output, headers, tree, record)
    elif group == "hid":
        names = build_hid(prelink, output, record)
    else:
        names = build_pmgr(prelink, output, tree, record_path)
    with tarfile.open(output / (group + "-audit.tar"), "w") as archive:
        for name in names:
            info = archive.gettarinfo(str(output / name), arcname=name)
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = ""
            with (output / name).open("rb") as stream:
                archive.addfile(info, stream)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("group", choices=("display", "hid", "pmgr"))
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--prelink", type=Path, nargs=2, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        build(args.group, args.headers, args.xnu, args.prelink, args.output)
    except (OSError, ValueError, KeyError, AssertionError, tarfile.TarError,
            subprocess.SubprocessError) as exc:
        parser.exit(1, str(exc) + "\n")


if __name__ == "__main__":
    main()
