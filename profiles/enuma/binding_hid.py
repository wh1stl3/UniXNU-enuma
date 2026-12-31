#!/usr/bin/env python3
"""Build the hid-binding ABI archive from the generated bootstrap prelink."""

import json
import runpy
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bindings_common import (
    BASE,
    DEVICE,
    EXTERNAL,
    compile_c,
    one,
    require,
    run,
    run_cli,
    sha,
    with_diag_level,
)

HID_SOURCE = EXTERNAL / "hid-71a40e76"
HID_REVISION = "71a40e76daeae1bb4127546f96ffa7339c7a06ff"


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


def late_init_sym(hid, path, sym_name):
    import struct
    blob = bytearray(path.read_bytes())
    image = hid["macho"](blob)
    table, entries = hid["symbols"](blob, image)
    dys = next(at for kind, at, _ in image['commands'] if kind == 0xb)
    local, count, ext, next_, _, _ = struct.unpack_from('<6I', blob, dys + 8)
    i, = [i for i, (name, _, _, _) in enumerate(entries) if name == sym_name]
    last = local + count - 1
    assert local <= i <= last and ext == last + 1 and entries[i][1] == 0x0e
    a, b = table + 16 * i, table + 16 * last
    if i != last:
        blob[a:a+16], blob[b:b+16] = blob[b:b+16], blob[a:a+16]
        remap = {i: last, last: i}
        for section in hid["sections"](image):
            start, n = struct.unpack_from('<2I', blob, section['command_offset'] + 56)
            for at in range(start, start + 8 * n, 8):
                offset, bits = struct.unpack_from('<2I', blob, at)
                assert not offset >> 31
                if bits >> 27 & 1 and (index := bits & 0xffffff) in remap:
                    struct.pack_into('<I', blob, at + 4, bits & ~0xffffff | remap[index])
        start, n = struct.unpack_from('<2I', blob, dys + 56)
        for at in range(start, start + 4 * n, 4):
            index, = struct.unpack_from('<I', blob, at)
            if index in remap:
                struct.pack_into('<I', blob, at, remap[index])
    blob[b + 4] |= 1
    struct.pack_into('<4I', blob, dys + 8, local, count - 1, last, next_ + 1)
    assert not any(s['name'] == '__mod_init_func' for s in hid["sections"](image))
    path.write_bytes(blob)


def build_hid(prelink, output, record):
    hid = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))
    donor = hid["check_donor"](prelink[0], json.loads(prelink[1].read_text()))
    out = output / "hid"
    out.mkdir()
    source = out / "NativeHidInput.cpp"
    hid_src = (HID_SOURCE / "NativeHidInput.cpp").read_text()
    hid_src = one(
        hid_src,
        "    0x75,0x08,0x95,0x06,0x81,0x00,\n"
        "    0x85,0x02,0x05,0x0c,0x09,0x40,0x09,0x30,0x09,0xe9,0x09,0xea,0x15,0x00,0x25,0x01,",
        "    0x75,0x08,0x95,0x06,0x81,0x00,0xc0,\n"
        "    0x05,0x0c,0x09,0x01,0xa1,0x01,0x85,0x02,\n"
        "    0x05,0x0c,0x09,0x40,0x09,0x30,0x09,0xe9,0x09,0xea,0x15,0x00,0x25,0x01,",
    )
    hid_src = one(
        hid_src,
        "self->buttons=static_cast<uint8_t>(uintptr_t(mask)&0xe);",
        "self->buttons=static_cast<uint8_t>(uintptr_t(mask)&0xf);",
    )
    hid_src = one(
        hid_src,
        "static const int32_t kEdgeX=48*65536/3048,kEdgeY=48*65536/2032;",
        "static const int32_t kEdgeX=24*65536/1600,kEdgeY=24*65536/2560;",
    )
    source.write_text(hid_src)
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
    shutil.copyfile(touch_dir / "EnumaTouchGuard.h", out / "EnumaTouchGuard.h")
    shutil.copyfile(touch_dir / "EnumaButtonsCore.h", out / "EnumaButtonsCore.h")
    shutil.copyfile(DEVICE / "package/EnumaSpmiLock.h", out / "EnumaSpmiLock.h")
    shutil.copyfile(DEVICE / "package/power/EnumaGeniI2c.h", out / "EnumaGeniI2c.h")
    shutil.copyfile(DEVICE / "package/usb/EnumaFrameTrace.h", out / "EnumaFrameTrace.h")
    def call(tag, argv, cwd):
        return run("hid-" + tag, argv, cwd, output)
    obj = out / "NativeHidInput.o"
    hid["compile_cxx"](record, source, obj, out, call)
    hid["compile_cxx"](record, out / "EnumaHidStandin.cpp", out / "EnumaHidStandin.o", out, call)
    sensors_obj = out / "NativeHidSensors.o"
    hid["compile_cxx"](record, DEVICE / "package/sensors/NativeHidSensors.cpp", sensors_obj, out, call)
    hid["compile_cxx"](record, touch_dir / "EnumaTouchDriver.cpp", out / "EnumaTouchDriver.o", out, call)
    hid["compile_cxx"](record, touch_dir / "EnumaButtonsDriver.cpp", out / "EnumaButtonsDriver.o", out, call)
    compile_c(record, touch_dir / "Nvt36523.c", out / "Nvt36523.o", (out,), call)
    compile_c(record, geni_dir / "GeniSpi.c", out / "GeniSpi.o", (out,), call)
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
    sensors_late = out / "NativeHidSensors.late.o"
    call("sensors-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func", sensors_obj, sensors_late], output)
    late_init_sym(hid, sensors_late, "__GLOBAL__sub_I_NativeHidSensors.cpp")
    run("hid-archive", ["llvm-ar", "rcsD", output / "libShengHidInputStandin.a",
                        late, sensors_late, binding, out / "EnumaHidStandin.o",
                        out / "EnumaTouchDriver.o", out / "EnumaButtonsDriver.o",
                        out / "Nvt36523.o", out / "GeniSpi.o"], output, output)
    shutil.copyfile(binding, output / "hid-bindings.o")
    report = {"source_revision": HID_REVISION, "bindings": {name: hex(value) for name, value in bindings.items()},
              "slots": table, "owned": owned, "first_prelink_sha256": sha(prelink[0]),
              "touch_fw_sha256": sha(fw_path)}
    (out / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    return ("hid/result.json", "hid/NativeHidInput.o", "hid/NativeHidInput.late.o")


def main(argv=None):
    run_cli(
        "hid",
        lambda args, _headers, _tree, _record_path, record: build_hid(
            args.prelink, args.output, with_diag_level(record, args.diag_level)),
        require_prelink=True,
        description=__doc__,
        argv=argv,
    )


if __name__ == "__main__":
    main()
