#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-only fixed-row observations, based on the pinned ustack-once image."""
import bisect
import difflib
import importlib.util
import json
import os
import re
import shutil
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
OUT = Path(ARGS[0]).resolve() if ARGS else DEV / "out/once-panel-20261128-r1"
PASS2 = "--pass2" in sys.argv
BASE = DEV / "out/ustack-once-20261128-r1"
PANEL = DEV / "out/keystore-panel-20261127-r1"
R64 = DEV / "out/ufs-sm8250-ustack-20261124-r64"
HID = DEV / "out/bootprogress-hid-event-20261126-r2"
HID_SOURCE = DEV / "out/bootprogress-display-chain-20261126-src/package/EnumaHidStandin.cpp"
EPOCH = 315532800
BOOT_SHA = "23a863cecb3d5e0433406d7b02328cfceacee17adff6b50fe80b04157a2d2434"
KERNEL_SHA = "ff7b0c41f0825ce26ba671b1c4835f221efe52a3c49c7b096bc6b3a52b06c5f3"
PANEL_FILES = {
    "display-events.h": "e8d01c28a9860d27143451cdac8597aad676d33b8c9f32ecc25639670a41851f",
    "open.h": "27d71a1c8a43f2903e43439c003ad631cb32d32dc37d0c93b24b0b90338693c7",
    "page.inc": "bcd53cf4e79dd27fd478a510fc66cc2e9c74c7c1a53ebd0fc8bec8c0c5f4ae55",
    "page.h": "d7201acc2329721eb7cd2f67e4b08ab1a3b107b62239f59990ac3846c68071e6",
    "proc-events.h": "4fc2f0387b14cc77e13e2b93ba102981db4b132958e8f4002bdcba8ebea855e4",
    "proc-page.inc": "ddf776936a8c013f1d1ecc577c712ce598eaea62e099133d3d5eef6cfe226c6f",
    "display-page.inc": "e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774",
    "run-state-page.inc": "593b76471d5fd9eb472a84f5f1d94dbc8f42f8e2734c55cd2b1e270ad49148e2",
    "run-state-result.h": "1c8a576c661b9b9591e992320e04caab16215a01224b8fc05cf199627bb87212",
    "refresh.inc": "86d9f88022ba30eb3c1fe41ce00577d741ff790bacf55f013f65a350d0bd2479",
    "renderer.inc": "4b688510bb15108460ba5c6d7a1a5bdc1d99537ff75657b40569102538766191",
    "sample.inc": "9ed0ddeb6be2a1897e78707c03baea5be99becc758692b2a908dfb4b14e0eebe",
    "video_console.c": "81b4fe597a6ac4b1ace16be18e2e3d8934882bdb8aa6578324d25f747c419dc5",
    "EnumaAksReport.h": "ebee20a5b57bad111d97146ccb3af2a065880190332948541fae9c454a4c414c",
}
INPUTS = {
    BASE / "boot.img": BOOT_SHA,
    BASE / "prelink.macho": KERNEL_SHA,
    BASE / "native.macho": "3e4ad7f5caa4fc55ad7797b0713c57e1bca1b659dbef977f2989dad174533ee8",
    BASE / "kern_exit.c": "7dc0d6e8456f57951291bba58335ef7086299cb819932daab74ba5d5eaa32ca4",
    BASE / "kern_exit.o": "db828d5a142d9e49b7de8ae218946f3816e3d4c6b7011a45505d56170b243741",
    BASE / "ustack.inc": "20501b64f17940da58647561eecdc062e70974a3df7a54264d9113f678c254ef",
    BASE / "link.filelist": "3f2828b3e20292cf555115ae48b58719f5b2fc5bb81145f7c0dd846a22b14b6f",
    BASE / "commands.json": "91ba78394f5102febf290961a84a649af72ac4a99c577c4bb998a322a07a59c1",
    BASE / "boot.json": "d4a1cc76460158f3aff4dd6b9afdc6c5c878540cee6b1af20aa772f0d0e1c0e6",
    PANEL / "video_console.o": "89b5592cb2a19901e2f6eaf10c26d2bb1fd2451374c57669fb970bdb229125eb",
    PANEL / "commands.json": "35a66dcba6487f837264d01a22c5c0c646b12736dab774f433c95d1c0632ff8e",
    R64 / "source/bsd/vm/vm_unix.c": "9cf08d356413fd09d0d5c35dab2d5c4b9c93a357f7c1129bd7a7e2a2eed4a39f",
    R64 / "objects/vm_unix.o": "8d0115b386fb1d1843f25c5f891061222cc85819a81fa349323fa8481cbab3b2",
    R64 / "commands.json": "701376e90e392f149e622d9055649a78bd35c336cfff80353c34e263e5476ac9",
    HID / "libShengHidInputStandin.a": "8861e7dc3cb8ca54fb80859bc71c32b00204402ba14b4f3805f2404ed58cee30",
    HID / "EnumaHidStandin.o": "624cdab48449b1ba2fb2f47d8b13a9ababd4302757daacad1d41fbf30b0e4775",
    HID / "commands.json": "3de369068d91287d49610a89c668d07fbd1f6e40fc4d77b3b32dba4c294a8b0c",
    HID_SOURCE: "34985344ebd1f8aec33e7e993ff4c49790fdb9fa5433efa55cb196fbfee0feb9",
    DEV / "candidates/ustack-once-20261128/build.py": "4a8a1d61b4538399c0588d8ad84443dabeadcfe74a4240bd5d903a465b5d1588",
    DEV / "candidates/keystore-restore-20261127/build.py": "a369dca51c72ad38ab55ff66808346a30fabe378411e1820df470fb83504f73f",
}
FORMATS = [
    "USTACK: not observed", "USTACK: n=0 (attempt returned)", "USTACK: n=%u",
    "SR: not observed", "SR: ret=%d first=%u",
    "HID: not observed", "HID: props=%u",
    "AKS: not observed", "AKS reg=%d pub=%d match=%d %s aksid=%s",
]


def load_recipe():
    path = DEV / "candidates/ustack-once-20261128/build.py"
    spec = importlib.util.spec_from_file_location("ustack_recipe", path)
    module = importlib.util.module_from_spec(spec)
    old = sys.argv
    sys.argv = [str(path), str(OUT)] + (["--pass2"] if PASS2 else [])
    try:
        spec.loader.exec_module(module)
    finally:
        sys.argv = old
    module.BASE = BASE
    module.BASE_BOOT = BOOT_SHA
    module.BASE_KERNEL = KERNEL_SHA
    module.BASE_MEMBERS["Payloads/kernel.macho"] = KERNEL_SHA
    return module


def replace_once(text, before, after, label):
    need(text.count(before) == 1, label + " anchor")
    return text.replace(before, after)


def diff(name, old, new):
    (OUT / (name + ".diff")).write_text("".join(difflib.unified_diff(
        old.splitlines(keepends=True), new.splitlines(keepends=True),
        fromfile="baseline/" + name, tofile="candidate/" + name)))


def stage(recipe):
    for path, expected in INPUTS.items():
        need(recipe.sha(path) == expected, "input drift: " + str(path))
    for name, expected in PANEL_FILES.items():
        path = PANEL / name
        need(recipe.sha(path) == expected, "panel input drift: " + name)
        shutil.copyfile(path, OUT / name)
    for name in ("once-report.h", "once-report.inc", "ustack.inc", "panel.inc"):
        shutil.copyfile(HERE / name, OUT / name)

    old = (BASE / "kern_exit.c").read_text()
    new = replace_once(old, '#include "ustack.inc"\n',
                       '#include "once-report.inc"\n#include "ustack.inc"\n', "exit include")
    (OUT / "kern_exit.c").write_text(new)
    diff("kern_exit.c", old, new)
    diff("ustack.inc", (BASE / "ustack.inc").read_text(), (HERE / "ustack.inc").read_text())

    old = (PANEL / "sample.inc").read_text()
    new = replace_once(old, '#include "EnumaAksReport.h"\n',
                       '#include "EnumaAksReport.h"\n#include "panel.inc"\n', "panel include")
    new = replace_once(new, "static void\npanel_sample(struct panel_page *page)\n",
                       "static __attribute__((always_inline)) inline void\n"
                       "panel_sample(struct panel_page *page)\n", "panel inline")
    new = replace_once(new, "\tpanel_aks_report(page);\n",
                       "\tpanel_aks_report(page);\n\tpanel_once_reports(page);\n", "panel call")
    (OUT / "sample.inc").write_text(new)
    diff("sample.inc", old, new)

    old = (R64 / "source/bsd/vm/vm_unix.c").read_text()
    new = replace_once(old, "__attribute__((noinline))\nstatic void\nenuma_sr_check",
                       '#include "once-report.h"\n\n__attribute__((noinline))\n'
                       "static void\nenuma_sr_check", "SR include")
    anchor = '\t\tprintf("enuma-sr: check ret=%d first=%u\\n", error, (unsigned int)first);\n'
    new = replace_once(new, anchor, anchor +
                       "\t\tenuma_once_sr_publish(error, (unsigned int)first);\n", "SR print")
    (OUT / "vm_unix.c").write_text(new)
    diff("vm_unix.c", old, new)

    old = HID_SOURCE.read_text()
    new = replace_once(old, "#include <pexpert/pexpert.h>\n",
                       '#include <pexpert/pexpert.h>\n#include "once-report.h"\n', "HID include")
    anchor = '    printf("enuma HID stand-in: digitizer properties=%d\\n", ok);\n'
    new = replace_once(new, anchor, anchor + "    enuma_once_hid_publish((unsigned int)ok);\n",
                       "HID print")
    (OUT / "EnumaHidStandin.cpp").write_text(new)
    diff("EnumaHidStandin.cpp", old, new)


def fixture(base):
    env = {**os.environ, "PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}
    for key in ("CC", "CXX", "CFLAGS", "LDFLAGS", "CCC_OVERRIDE_OPTIONS",
                "CROSS_CLANG", "CROSS_EXTRA_FLAGS", "XNU_TOOLCHAIN_BIN"):
        env.pop(key, None)
    base.run("compile-test-panel", ["/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra",
             "-Werror", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
             "-pthread", "-I", HERE, HERE / "test-panel.c", "-o", OUT / "test-panel"], env=env)
    base.run("test-panel", [OUT / "test-panel"], env=env)


def compile_unit(base, env, commands, tag, old_source, old_output, new_source, new_output):
    step = json.loads(commands.read_text())[tag]
    argv = list(step["argv"])
    for old, new in ((old_source, new_source), (old_output, new_output)):
        need(argv.count(str(old)) == 1, tag + " input/output anchor: " + str(old))
        argv[argv.index(str(old))] = str(new)
    base.run("compile-" + new_output.name, argv, cwd=step["cwd"], env=env)
    os.utime(new_output, (EPOCH, EPOCH))


def compile_link(base, env):
    # Recompile the recovered, unmodified producer sources to establish that
    # their machine code and text relocations match the linked baseline objects.
    controls = (
        ("hid", HID / "commands.json", "compile-EnumaHidStandin.o",
         DEV / "package/EnumaHidStandin.cpp", HID / "EnumaHidStandin.o", HID_SOURCE),
        ("vm", R64 / "commands.json", "compile-vm_unix.o",
         R64 / "source/bsd/vm/vm_unix.c", R64 / "objects/vm_unix.o",
         R64 / "source/bsd/vm/vm_unix.c"),
    )
    for label, commands, tag, old_source, old_object, source in controls:
        control = OUT / (label + "-control.o")
        compile_unit(base, env, commands, tag, old_source, old_object, source, control)
        need(section(old_object, "__TEXT", "__text")[1] ==
             section(control, "__TEXT", "__text")[1], label + " baseline control text")
        def text_reloc(path, suffix):
            value = base.run("reloc-" + label + "-" + suffix,
                             ["llvm-objdump", "--macho", "--reloc", path], env=env)
            marker = "Relocation information (__TEXT,__text)"
            need(marker in value, label + " text relocations missing")
            return value.split(marker, 1)[1].split("Relocation information ", 1)[0]
        need(text_reloc(old_object, "baseline") == text_reloc(control, "control"),
             label + " baseline control relocations")

    compile_unit(base, env, BASE / "commands.json", "compile-kern_exit.o",
                 BASE / "kern_exit.c", BASE / "kern_exit.o", OUT / "kern_exit.c", OUT / "kern_exit.o")
    compile_unit(base, env, PANEL / "commands.json", "compile-video_console.o",
                 PANEL / "video_console.c", PANEL / "video_console.o",
                 OUT / "video_console.c", OUT / "video_console.o")
    compile_unit(base, env, R64 / "commands.json", "compile-vm_unix.o",
                 R64 / "source/bsd/vm/vm_unix.c", R64 / "objects/vm_unix.o",
                 OUT / "vm_unix.c", OUT / "vm_unix.o")
    compile_unit(base, env, HID / "commands.json", "compile-EnumaHidStandin.o",
                 DEV / "package/EnumaHidStandin.cpp", HID / "EnumaHidStandin.o",
                 OUT / "EnumaHidStandin.cpp", OUT / "EnumaHidStandin.o")

    archive = OUT / "libShengHidInputStandin.a"
    shutil.copyfile(HID / archive.name, archive)
    base.run("replace-hid-member", ["llvm-ar", "rD", archive, OUT / "EnumaHidStandin.o"], env=env)
    for member in ("NativeHidInput.late.o", "hid-original-bindings.o"):
        cmd = ["bash", "-o", "pipefail", "-c", 'llvm-ar p "$1" "$2" | sha256sum', "sh"]
        old = base.run("old-hid-" + member, cmd + [HID / archive.name, member], env=env)
        new = base.run("new-hid-" + member, cmd + [archive, member], env=env)
        need(old == new, "unchanged HID member: " + member)

    files = (BASE / "link.filelist").read_text()
    for old, new in ((BASE / "kern_exit.o", OUT / "kern_exit.o"),
                     (PANEL / "video_console.o", OUT / "video_console.o"),
                     (R64 / "objects/vm_unix.o", OUT / "vm_unix.o")):
        need(files.count(str(old)) == 1, "filelist entry: " + str(old))
        files = files.replace(str(old), str(new))
    (OUT / "link.filelist").write_text(files)
    commands = json.loads((BASE / "commands.json").read_text())
    for name in ("native.macho", "prelink.macho", "native-link.map"):
        path = OUT / name
        if path.exists():
            path.unlink()
    step = commands["link"]
    argv = list(step["argv"])
    replacements = ((BASE / "link.filelist", OUT / "link.filelist"),
                    (BASE / "native.macho", OUT / "native.macho"),
                    (BASE / "native-link.map", OUT / "native-link.map"),
                    (HID / archive.name, archive))
    for old, new in replacements:
        need(sum(str(old) in arg for arg in argv) == 1, "link argument: " + str(old))
        argv = [arg.replace(str(old), str(new)) for arg in argv]
    base.run("link", argv, cwd=step["cwd"], env=env)
    step = commands["prelink"]
    argv = list(step["argv"])
    for old, new in ((BASE / "native.macho", OUT / "native.macho"),
                     (BASE / "prelink.macho", OUT / "prelink.macho")):
        need(argv.count(str(old)) == 1, "prelink argument: " + str(old))
        argv[argv.index(str(old))] = str(new)
    base.run("prelink", argv, cwd=step["cwd"], env=env)


def section(path, segname, sectname):
    data = path.read_bytes()
    need(data[:4] == b"\xcf\xfa\xed\xfe", "expected 64-bit Mach-O")
    off = 32
    for _ in range(struct.unpack_from("<I", data, 16)[0]):
        cmd, size = struct.unpack_from("<II", data, off)
        if cmd == 0x19:
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            for i in range(nsects):
                s = off + 72 + 80 * i
                sect = data[s:s + 16].rstrip(b"\0").decode()
                seg = data[s + 16:s + 32].rstrip(b"\0").decode()
                if seg == segname and sect == sectname:
                    addr, length = struct.unpack_from("<QQ", data, s + 32)
                    fileoff = struct.unpack_from("<I", data, s + 48)[0]
                    return addr, data[fileoff:fileoff + length]
        off += size
    raise SystemExit("GATE FAILED: missing section " + segname + "," + sectname)


def check_references(base, env, image):
    caddr, cstring = section(image, "__TEXT", "__cstring")
    targets = {}
    blob = image.read_bytes()
    for text in FORMATS:
        needle = text.encode() + b"\0"
        need(cstring.count(needle) == 1, "format occurrence: " + text)
        address = caddr + cstring.index(needle)
        need(blob.count(struct.pack("<Q", address)) == 0, "absolute pointer to format: " + text)
        targets[address] = text
    text_addr, code = section(image, "__TEXT_EXEC", "__text")
    words = [w[0] for w in struct.iter_unpack("<I", code)]
    symbols = []
    for line in base.run("kernel-nm-sorted", ["llvm-nm", "-n", image], env=env).splitlines():
        fields = line.split()
        if len(fields) == 3 and re.fullmatch(r"[0-9a-fA-F]+", fields[0]):
            symbols.append((int(fields[0], 16), fields[2]))
    symbols.sort()
    addresses = [s[0] for s in symbols]
    hits = {text: [] for text in FORMATS}
    for i, word in enumerate(words):
        if word & 0x9f000000 == 0x10000000:  # ADR: signed PC-relative address
            imm = ((word >> 29) & 3) | (((word >> 5) & 0x7ffff) << 2)
            imm = imm - (1 << 21) if imm & (1 << 20) else imm
            value = text_addr + i * 4 + imm
            if value in targets:
                pos = bisect.bisect_right(addresses, text_addr + i * 4) - 1
                hits[targets[value]].append({"address": hex(text_addr + i * 4),
                                             "symbol": symbols[pos][1]})
        if word & 0x9f000000 != 0x90000000:
            continue
        imm = ((word >> 29) & 3) | (((word >> 5) & 0x7ffff) << 2)
        imm = imm - (1 << 21) if imm & (1 << 20) else imm
        page = ((text_addr + i * 4) & ~0xfff) + (imm << 12)
        reg = word & 31
        if not any((target & ~0xfff) == page for target in targets):
            continue
        for j in range(i + 1, min(i + 9, len(words))):
            add = words[j]
            if add & 0x9f000000 == 0x90000000 and (add & 31) == reg:
                break
            if add & 0xff800000 != 0x91000000:
                continue
            if ((add >> 5) & 31) != reg:
                continue
            value = page + (((add >> 10) & 0xfff) << (12 if add & (1 << 22) else 0))
            if value in targets:
                pos = bisect.bisect_right(addresses, text_addr + i * 4) - 1
                hits[targets[value]].append({"address": hex(text_addr + i * 4),
                                             "symbol": symbols[pos][1]})
    for text, found in hits.items():
        need(len(found) == 1 and found[0]["symbol"] == "_enuma_bp_refresh",
             "whole __text format references for " + text + ": " + repr(found))
    (OUT / "format-references.json").write_text(json.dumps(hits, indent=2) + "\n")
    return hits


def checks(recipe, base, env):
    image = OUT / "embedded-kernel.macho"
    for path in (OUT / "native.macho", image):
        need(not base.run("undefined-" + path.stem, ["llvm-nm", "-u", path], env=env).strip(),
             "undefined symbols: " + path.name)
    def dis(symbol):
        return recipe.instructions(base, env, image, symbol)
    probe, prepare, refresh = (dis(s) for s in
                               ("_enuma_ustack_observe", "_proc_prepareexit", "_enuma_bp_refresh"))
    need(recipe.calls(probe, "_backtrace_user") == 1, "probe backtrace call count")
    need(recipe.calls(prepare, "_backtrace_user") == 1, "existing prepareexit backtrace changed")
    need(recipe.calls(prepare, "_enuma_ustack_observe") == 1, "prepareexit probe count")
    need(recipe.calls(prepare, "_enuma_bp_capture_exit") == 1 and
         recipe.calls(prepare, "_enuma_bp_record_exit") == 1, "crash capture edges")
    need(prepare.index("<_enuma_bp_capture_exit>") < prepare.index("<_enuma_bp_record_exit>") <
         prepare.index("<_printf>") < prepare.index("<_enuma_ustack_observe>"),
         "exit capture/record/printf/probe order")
    need(recipe.calls(probe, "_printf") == 0, "ustack printf remains")
    need(recipe.calls(probe, "_current_proc") == 1 and recipe.calls(probe, "_strcmp") == 1,
         "current proc and name gates")
    atomic = re.search(r"\b(?:ldxr|ldaxr|swp|swpa|swpal)\b", probe)
    need(atomic and atomic.start() < probe.index("<_backtrace_user>"), "once before backtrace")
    need("cbnz" in probe[atomic.start():probe.index("<_backtrace_user>")],
         "once gate does not branch around backtrace")
    for sym in ("_enuma_once_ustack_read", "_enuma_once_sr_read", "_enuma_once_hid_read"):
        need(recipe.calls(refresh, sym) == 1, "refresh reader call: " + sym)
        need(re.search(r"\bldar\b", dis(sym)), "reader acquire: " + sym)
    for sym in ("_enuma_once_sr_publish", "_enuma_once_hid_publish"):
        need(re.search(r"\bstlr\b", dis(sym)), "publisher release: " + sym)
    need(re.search(r"\bstlr\b", probe), "ustack release after backtrace")
    for caller, callee in (("_enuma_sr_check", "_enuma_once_sr_publish"),
                           ("_native_hid_live_checkpoint", "_enuma_once_hid_publish")):
        body = dis(caller)
        need(recipe.calls(body, callee) == 1 and recipe.calls(body, "_printf") == 1,
             "original printf and new publication: " + caller)
    strings = base.run("kernel-strings", ["strings", "-a", image], env=env)
    for text in ("enuma-sr: check ret=%d first=%u",
                 "enuma HID stand-in: digitizer properties=%d",
                 "enuma-exit: pid=%d st=%d sig=%d comm=%s"):
        need(text in strings, "baseline output missing: " + text)
    need("enuma-ustack: n=%u" not in strings, "old one-shot ustack printf remains")
    return {"probe_backtrace_call_sites": 1, "existing_prepareexit_backtrace_call_sites": 1,
            "once_gate_before_backtrace": True, "reader_acquire_and_writer_release": True,
            "original_sr_hid_exit_printf_present": True, "undefined_native_and_boot_kernel": 0,
            "format_references": check_references(base, env, image)}


def build(recipe):
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "tmp").mkdir(exist_ok=True)
    base = recipe.load_base()
    stage(recipe)
    baseline = base.run("baseline-strings", ["strings", "-a", BASE / "prelink.macho"])
    for text in ("enuma-ustack: n=%u", "enuma-sr: check ret=%d first=%u",
                 "enuma HID stand-in: digitizer properties=%d",
                 "enuma-exit: pid=%d st=%d sig=%d comm=%s",
                 "enuma-fb:", "enuma-bb:", "enuma-ps:", "enuma-ex:",
                 "AKS: not observed", "AKS reg=%d pub=%d match=%d %s aksid=%s"):
        need(text in baseline, "baseline observation missing: " + text)
    need("enuma-aks:" not in baseline, "baseline still contains enuma-aks printf")
    fixture(base)
    env = base.linux_env()
    compile_link(base, env)
    result = recipe.pack(base, env)
    result["objects"] = {name: recipe.sha(OUT / name) for name in
                         ("kern_exit.o", "video_console.o", "vm_unix.o", "EnumaHidStandin.o",
                          "libShengHidInputStandin.a")}
    result["kernel_checks"] = checks(recipe, base, env)
    result["status"] = "self-checked"
    result["device_tested"] = False
    (OUT / "manifest.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


def main():
    recipe = load_recipe()
    global need
    need = recipe.need
    if PASS2:
        need((OUT / "pass1.json").is_file(), "pass1.json required")
        first = json.loads((OUT / "pass1.json").read_text())
        second = build(recipe)
        need(first == second, "same-path rebuild mismatch")
        (OUT / "reproduce.json").write_text(json.dumps(
            {"status": "self-checked", "same_path": True, "identical": True,
             "pass1": first, "pass2": second}, indent=2) + "\n")
        print(json.dumps({"identical": True, "boot": second["boot"], "kernel": second["kernel"]}))
    else:
        need(not (OUT / "boot.img").exists(), "output already built")
        result = build(recipe)
        (OUT / "pass1.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
