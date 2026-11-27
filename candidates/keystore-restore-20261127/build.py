#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Restore the XNU_ENUMA_KEYSTORE=1 compile flag on bsd_init.o.

Host-only.  The device image out/crash-observe-20261127-r2 links the
bootprogress-full-link r6 bsd_init.o, which was compiled without
-D XNU_ENUMA_KEYSTORE=1.  bsd_init.c gates the enuma_keystore_probe() call
behind that macro, so the call is absent and the sheng-aks=1 boot argument
does nothing.

This recipe recompiles only that object with the same r6 command plus the
recorded r40/r64 spelling of the macro, relinks with the crash-observe r1
link file list, prelinks with the r1 arguments, and repacks the r2 image
replacing only Payloads/kernel.macho.  Boot arguments, ADT, trustcache,
display implementation, diagnostic page, crash probe and the r3 seed stay
byte-identical.

Run under WSL root:
  python3.11 -B candidates/keystore-restore-20261127/build.py OUT
  python3.11 -B candidates/keystore-restore-20261127/build.py OUT --pass2
"""
import difflib
import hashlib
import importlib.util
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path
from types import SimpleNamespace

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
BASE_REPO = DEV.parent / "UniXNU"
ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
PASS2 = "--pass2" in sys.argv
OUT = (Path(ARGS[0]).resolve() if ARGS
       else DEV / "out/keystore-restore-20261127-r1")

R6 = DEV / "out/bootprogress-full-link-20261125-r6"
R1 = DEV / "out/crash-observe-20261127-r1"
R2 = DEV / "out/crash-observe-20261127-r2"
R6_SRC = DEV / "candidates/bootprogress-20261125"

BSD_INIT_C = "652a1121bb8e5324069a58efddc37b422ab2b67aa4343b5a5c7e824a42ef3efb"
BSD_INIT_O_R6 = "7163cc0e024f1cedae663cb96ef39f46ade2b55a61a45a10a8fff847eba5eb1f"
R1_NATIVE = "e4690f9e94e4546a9e97387476f364253f787f9612192c343b8692225ba76dfe"
R1_PRELINK = "672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec"
R1_BOOT = "5af3a277ebdd60063e230a0f3d9e159996dcbd0b111c433a58b223d7e2a45262"
R2_BOOT = "df216ffe2f2d75f744fb366ca0805d2f206a614f7768aaa8551128fc308dabc8"
FD_SHA = "e524988b8a05f15847ffc991170de8a5e0ead607400421e0835084497a71bf1e"
DTB_SHA = "42d36a005024e1a7c55cb5da077a13bb17e9fb9a79dc9dfac8a61cf1e182f698"
MEMBERS_R2 = {
    "unixnu.toml": "f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578",
    "Payloads/kernel.macho": R1_PRELINK,
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2",
}
SEED_SHA = MEMBERS_R2["Payloads/scratch-data.img"]
MEMBER = "::/EFI/UniXNU/"
EPOCH = 315532800
BUDGET = 201326592
records = {}


def digest(path):
    return hashlib.file_digest(Path(path).open("rb"), "sha256").hexdigest()


def need(ok, message):
    if not ok:
        raise SystemExit("GATE FAILED: " + message)


COMMANDS = "commands-pass2.json" if PASS2 else "commands.json"


def run(tag, argv, cwd=None, env=None):
    argv = [str(a) for a in argv]
    proc = subprocess.run(argv, cwd=str(cwd or OUT), env=env or os.environ,
                          text=True, capture_output=True)
    (OUT / (tag + ".log")).write_text(proc.stdout + proc.stderr)
    records[tag] = {"argv": argv, "cwd": str(cwd or OUT), "exit": proc.returncode}
    (OUT / COMMANDS).write_text(json.dumps(records, indent=2) + "\n")
    need(proc.returncode == 0,
         f"{tag} exit {proc.returncode}: {proc.stdout[-800:]!r} {proc.stderr[-800:]!r}")
    return proc.stdout


def substitute(argv, old, new):
    return [str(a).replace(str(old), str(new)) for a in argv]


def members(image):
    text = run("members-" + Path(image).stem,
               ["mdir", "-b", "-s", "-i", image, MEMBER],
               env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})
    return [line for line in text.splitlines()
            if line.startswith(MEMBER) and not line.endswith("/")]


def extract(tag, image, member, dst):
    if dst.exists():
        dst.unlink()
    run(tag, ["mcopy", "-o", "-i", image, MEMBER + member, dst],
        env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})
    return dst


def extract_boot(path):
    data = Path(path).read_bytes()
    need(data[:8] == b"ANDROID!", f"{path}: magic")
    version = struct.unpack_from("<I", data, 40)[0]
    kernel_size, ramdisk_size, page = (struct.unpack_from("<I", data, i)[0]
                                       for i in (8, 16, 36))
    need(version == 1 and page == 4096, f"{path}: header")
    header = {"kernel_size": kernel_size, "ramdisk_size": ramdisk_size, "page": page,
              "kernel_address": struct.unpack_from("<I", data, 12)[0],
              "tags_address": struct.unpack_from("<I", data, 32)[0],
              "header_version": version,
              "os_version": struct.unpack_from("<I", data, 44)[0]}
    start = page
    kernel = data[start:start + kernel_size]
    ram_start = page * (1 + (kernel_size + page - 1) // page)
    ramdisk = data[ram_start:ram_start + ramdisk_size]
    return data, header, kernel, ram_start, ramdisk


def compile_bsd_init(r6_cmds, env, output, with_macro):
    argv = substitute(r6_cmds["compile-bsd_init.o"]["argv"], R6, OUT)
    need(argv.count(str(OUT / "bsd_init.c")) == 1, "bsd_init.c missing from argv")
    need(argv.count(str(OUT / "bsd_init.o")) == 1, "bsd_init.o missing from argv")
    argv[argv.index(str(OUT / "bsd_init.o"))] = str(output)
    joined = " ".join(argv)
    need("XNU_ENUMA_KEYSTORE" not in joined, "macro already in recorded command")
    need("-DXNU_NATIVE_LEGACY_DISPLAY=1" in argv, "display macro missing")
    need("XNU_SHENG_PMGR=0" in joined, "unexpected XNU_SHENG_PMGR value")
    if with_macro:
        argv = argv + ["-D", "XNU_ENUMA_KEYSTORE=1"]
        tag = "compile-bsd_init.o"
    else:
        tag = "compile-bsd_init-control.o"
    run(tag, argv, cwd=r6_cmds["compile-bsd_init.o"]["cwd"], env=env)
    os.utime(output, (EPOCH, EPOCH))
    return output


def relocs(obj, symbol):
    text = run("reloc-" + Path(obj).stem + "-" + symbol.lstrip("_"),
               ["llvm-objdump", "--macho", "--reloc", obj])
    return sum("BR26" in line and line.rstrip().endswith(symbol)
               for line in text.splitlines())


# Mask branch/adrp targets but keep "#0x.." immediates readable.
HEX = re.compile(r"(?<!#)0x[0-9a-f]+")
SYM = re.compile(r"<([^>+]+)(?:\+0x[0-9a-f]+)?>")


def normalize_instruction(line):
    line = line.split("\t", 1)[-1].strip()
    line = line.split(":", 1)[-1].strip() if line[:1].isdigit() and ":" in line else line
    line = re.sub(r"\s+", " ", line)
    if line.startswith("adrp "):
        # The target page is layout-independent; the objdump-chosen symbol
        # annotation changes when any later symbol shifts.
        return re.sub(r",.*$", ", A", line)
    line = SYM.sub(lambda m: "<" + m.group(1) + ">", line)
    return HEX.sub("A", line)


def single_block(old, new):
    """Return the single inserted block if new is old plus one contiguous insert."""
    opcodes = difflib.SequenceMatcher(None, old, new, autojunk=False).get_opcodes()
    if len(opcodes) != 3:
        return None
    tags = [op[0] for op in opcodes]
    if tags != ["equal", "insert", "equal"]:
        return None
    _, i1, i2, j1, j2 = opcodes[1]
    if i1 != i2:
        return None
    return new[j1:j2]


def disasm_functions(obj):
    text = run("disasm-" + Path(obj).stem, ["llvm-objdump", "-d",
                                           "--no-show-raw-insn", obj])
    result = {}
    current = None
    for line in text.splitlines():
        m = re.match(r"^[0-9a-f]{16} <([^>]+)>:$", line)
        if m:
            current = m.group(1)
            result[current] = []
            continue
        if current is not None and line.strip() and "\t" in line:
            result[current].append(normalize_instruction(line))
    return result


def keystore_calls(kernel, label, symbol):
    text = run("calls-" + label + "-" + symbol.lstrip("_"),
               ["llvm-objdump", "-d", "--disassemble-symbols=" + symbol, kernel])
    bl = re.findall(r"\b(?:bl|b)\s+0x[0-9a-f]+\s+<([^>]+)>", text)
    return {"bl_targets": len(bl),
            "keystore": sum("_enuma_keystore_probe" in t for t in bl),
            "display_late": sum("_native_legacy_display_late_probe" in t for t in bl)}


def function_lines(kernel, symbol, label):
    text = run("disasm-" + label + "-" + symbol.lstrip("_"),
               ["llvm-objdump", "-d", "--no-show-raw-insn",
                "--disassemble-symbols=" + symbol, kernel])
    return [normalize_instruction(l) for l in text.splitlines()
            if re.match(r"^\s*[0-9a-f]{8,16}:\s*\t", l)]


def symbols(path, label):
    text = run("nm-" + label, ["llvm-nm", path])
    rows = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) == 3:
            rows[parts[2]] = parts[1]
    return rows


def segments(path):
    blob = Path(path).read_bytes()
    need(blob[:4] == b"\xcf\xfa\xed\xfe", f"{path}: not little-endian 64-bit Mach-O")
    ncmds = struct.unpack_from("<I", blob, 16)[0]
    off = 32
    out = {}
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", blob, off)
        if cmd == 0x19:
            name = blob[off + 8:off + 24].rstrip(b"\0").decode()
            fileoff, filesize = struct.unpack_from("<QQ", blob, off + 40)
            out[name] = hashlib.sha256(blob[fileoff:fileoff + filesize]).hexdigest()
        off += size
    return out


def linux_env():
    sys.path.insert(0, str(BASE_REPO / "scripts"))
    spec = importlib.util.spec_from_file_location("r6", R6_SRC / "build-full.py")
    r6 = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(r6)
    tree = r6.BASE / "out/enuma/ipados-17.7.11-21H461/enuma/tree"
    env = {**os.environ, **r6.linux_env(SimpleNamespace(tree=tree)),
           "TMPDIR": str(OUT / "tmp"), "PYTHONDONTWRITEBYTECODE": "1",
           "PYTHONPATH": str(BASE_REPO / "scripts")}
    env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]
    return env


def gates():
    need(digest(R6 / "bsd_init.c") == BSD_INIT_C, "r6 bsd_init.c drift")
    need(digest(R6 / "bsd_init.o") == BSD_INIT_O_R6, "r6 bsd_init.o drift")
    need(digest(R1 / "native.macho") == R1_NATIVE, "r1 native.macho drift")
    need(digest(R1 / "prelink.macho") == R1_PRELINK, "r1 prelink.macho drift")
    need(digest(R1 / "boot.img") == R1_BOOT, "r1 boot.img drift")
    need(digest(R2 / "boot.img") == R2_BOOT, "r2 boot.img drift")
    files = (R1 / "link.filelist").read_text().splitlines()
    need(files.count(str(R6 / "bsd_init.o")) == 1, "r1 filelist bsd_init.o entry")
    calls = keystore_calls(R1 / "prelink.macho", "baseline", "_bsd_init")
    need(calls["keystore"] == 0, f"baseline already calls keystore probe: {calls}")
    need(calls["display_late"] == 1, f"baseline display probe count: {calls}")
    ref = json.loads((R2 / "boot.json").read_text())
    need(ref["fd_sha256"] == FD_SHA and ref["dtb_sha256"] == DTB_SHA,
         "r2 boot report FD/DTB drift")
    for key in ("kernel_sha256", "ramdisk_bytes", "header_version",
                "kernel_address", "tags_address", "shim_bytes"):
        need(key in ref, f"r2 boot report missing {key}")
    return ref


def build():
    (OUT / "tmp").mkdir(parents=True, exist_ok=True)
    ref = gates()
    shutil.copyfile(R6 / "bsd_init.c", OUT / "bsd_init.c")
    env = linux_env()
    r6_cmds = json.loads((R6 / "commands.json").read_text())

    # 1. bsd_init.o with the macro, and a control object without it.
    obj = compile_bsd_init(r6_cmds, env, OUT / "bsd_init.o", True)
    control = compile_bsd_init(r6_cmds, env, OUT / "bsd_init-control.o", False)
    need(digest(obj) != digest(control), "macro object equals control")

    # bsd_autoconf is emitted standalone and inlined into _bsd_init, so the
    # single source hook yields two BR26 relocations, as in r11 and r40/r64.
    need(relocs(obj, "_enuma_keystore_probe") == 2,
         f"keystore relocation count {relocs(obj, '_enuma_keystore_probe')}")
    need(relocs(control, "_enuma_keystore_probe") == 0,
         "control object references keystore probe")
    need(relocs(obj, "_native_legacy_display_late_probe") == 2,
         "display late probe relocation changed")
    need(relocs(control, "_native_legacy_display_late_probe") == 2,
         "control display late probe relocation changed")

    # 2. Only the two bsd_autoconf copies may differ; every other function
    # keeps the same normalized instruction sequence.
    new_fns, old_fns = disasm_functions(obj), disasm_functions(control)
    need(set(new_fns) == set(old_fns), "function set changed")
    changed = sorted(name for name in new_fns if new_fns[name] != old_fns[name])
    need(changed == ["_bsd_autoconf", "_bsd_init"],
         f"unexpected changed functions: {changed}")
    deltas = {}
    for name in changed:
        block = single_block(old_fns[name], new_fns[name])
        need(block is not None and len(block) == 2 and
             block[0].startswith("cbnz w0, A <" + name + ">") and
             block[1] == "bl A <" + name + ">",
             f"{name} object delta: {block}")
        deltas[name] = block
    changed_functions = changed
    delta = deltas["_bsd_init"]

    # 3. Link and prelink with the r1 arguments; swap only bsd_init.o.
    files = (R1 / "link.filelist").read_text()
    need(files.count(str(R6 / "bsd_init.o")) == 1, "filelist bsd_init.o entry")
    (OUT / "link.filelist").write_text(files.replace(str(R6 / "bsd_init.o"), str(obj)))
    r1_cmds = json.loads((R1 / "commands.json").read_text())
    for path in (OUT / "native.macho", OUT / "prelink.macho"):
        if path.exists():
            path.unlink()
    link = substitute(r1_cmds["link"]["argv"], R1, OUT)
    need(str(OUT / "link.filelist") in link, "filelist not in link argv")
    run("link", link, cwd=r1_cmds["link"]["cwd"], env=env)
    prelink_argv = substitute(r1_cmds["prelink"]["argv"], R1, OUT)
    run("prelink", prelink_argv, cwd=r1_cmds["prelink"]["cwd"], env=env)

    for image in (OUT / "native.macho", OUT / "prelink.macho"):
        undef = run("undefined-" + image.stem, ["llvm-nm", "-u", image], env=env)
        need(not undef.strip(), f"undefined symbols in {image.name}")
    new_syms = symbols(OUT / "prelink.macho", "new")
    for symbol in ("_enuma_keystore_probe", "_native_aks_device_id"):
        need(new_syms.get(symbol) not in (None, "U"), f"{symbol} not defined")
    base_syms = symbols(R1 / "prelink.macho", "baseline")
    need(set(new_syms) == set(base_syms), "kernel symbol name set changed")
    need(not any(k.startswith("_enuma_keystore_probe") or
                 k.startswith("_native_aks_device_id") for k in set(new_syms) - set(base_syms)),
         "probe symbols appeared/disappeared")

    calls = keystore_calls(OUT / "prelink.macho", "new", "_bsd_init")
    need(calls["keystore"] == 1, f"keystore call count {calls}")
    need(calls["display_late"] == 1, f"display late probe count {calls}")
    base_calls = keystore_calls(R1 / "prelink.macho", "baseline", "_bsd_init")
    need(base_calls["keystore"] == 0 and base_calls["display_late"] == 1,
         f"baseline call counts drifted: {base_calls}")
    autocalls = keystore_calls(OUT / "prelink.macho", "new", "_bsd_autoconf")
    base_autocalls = keystore_calls(R1 / "prelink.macho", "baseline", "_bsd_autoconf")
    need(autocalls["keystore"] == 1 and base_autocalls["keystore"] == 0,
         f"_bsd_autoconf keystore calls: {base_autocalls} -> {autocalls}")
    need(autocalls["display_late"] == 1 == base_autocalls["display_late"],
         f"_bsd_autoconf display calls: {base_autocalls} -> {autocalls}")

    new_segs, base_segs = segments(OUT / "prelink.macho"), segments(R1 / "prelink.macho")
    need(set(new_segs) == set(base_segs), "segment set changed")
    seg_diff = sorted(name for name in new_segs if new_segs[name] != base_segs[name])

    # Kernel-level normalized diffs: each bsd_autoconf copy gains only the
    # KERN_SUCCESS guard and the keystore call; no other instruction changes.
    kernel_deltas = {}
    for symbol in ("_bsd_init", "_bsd_autoconf"):
        base_lines = function_lines(R1 / "prelink.macho", symbol, "baseline")
        new_lines = function_lines(OUT / "prelink.macho", symbol, "new")
        block = single_block(base_lines, new_lines)
        need(block == ["cbnz w0, A <" + symbol + ">",
                       "bl A <_enuma_keystore_probe>"],
             f"kernel {symbol} delta: {block}")
        kernel_deltas[symbol] = block

    # 4. Repack: r2 image, r3 seed and every other member stay identical.
    _, _, _, _, r2_ramdisk = extract_boot(R2 / "boot.img")
    image = OUT / "payload.img"
    image.write_bytes(r2_ramdisk)
    before = members(image)
    need(len(before) == 5 and len(set(before)) == 5, "baseline member list")
    before_hashes = {}
    for line in before:
        member = line[len(MEMBER):]
        dst = OUT / "tmp" / ("before-" + member.replace("/", "_"))
        before_hashes[member] = digest(extract("read-before-" + Path(dst).stem.split("-", 1)[-1],
                                               image, member, dst))
    need(before_hashes == MEMBERS_R2, f"r2 member drift: {before_hashes}")

    staged = OUT / "staged-kernel.macho"
    shutil.copyfile(OUT / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    run("write-kernel", ["env", "MTOOLS_SKIP_CHECK=1", "TZ=UTC", "mcopy", "-o", "-m",
                         "-i", image, staged, MEMBER + "Payloads/kernel.macho"], env=env)
    after_hashes = {}
    for line in members(image):
        member = line[len(MEMBER):]
        dst = OUT / "tmp" / ("after-" + member.replace("/", "_"))
        after_hashes[member] = digest(extract("read-after-" + Path(dst).stem.split("-", 1)[-1],
                                              image, member, dst))
    changed_members = sorted(m for m in before_hashes if before_hashes[m] != after_hashes[m])
    need(changed_members == ["Payloads/kernel.macho"], f"members changed: {changed_members}")
    need(after_hashes["Payloads/kernel.macho"] == digest(OUT / "prelink.macho"),
         "embedded kernel differs from prelink")
    need(after_hashes["Payloads/scratch-data.img"] == SEED_SHA, "r3 seed changed")

    fd = DEV.parent / "uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
    dtb = Path("/root/enuma-step10/inputs/enuma.dtb")
    need(digest(fd) == FD_SHA, "FD drift")
    need(digest(dtb) == DTB_SHA, "DTB drift")
    from unixnu import bootimg
    from unixnu.cli import parser
    from unixnu.config import Context

    ctx = Context(parser().parse_args([
        "bootimg", "-D", str(DEV / "out/ufs-sm8250-fp-20261124-r65/device"),
        "--out", str(OUT / "work"),
        "--config", str(DEV / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"),
        "--local-module", "soc:sm8250=" + str(DEV.parent / "UniXNU-sm8250-common")]))
    boot = OUT / "boot.img"
    if boot.exists():
        boot.unlink()
    bootimg.build(ctx, DEV.parent / "uefi-enuma", fd, dtb, image, boot)
    report = json.loads((OUT / "boot.json").read_text())
    for key in ("fd_sha256", "dtb_sha256", "kernel_sha256", "ramdisk_bytes",
                "header_version", "kernel_address", "tags_address", "shim_bytes"):
        need(report[key] == ref[key], f"boot report drift: {key}")
    need(boot.stat().st_size == (R2 / "boot.img").stat().st_size, "boot size changed")
    need(boot.stat().st_size < BUDGET, "boot_b budget exceeded")

    base_data, base_header, base_kernel, base_ram, base_ramdisk = extract_boot(R2 / "boot.img")
    new_data, new_header, new_kernel, new_ram, new_ramdisk = extract_boot(boot)
    need(new_header == base_header, "boot header fields changed")
    need(new_ramdisk == image.read_bytes(), "boot ramdisk differs from payload.img")
    need(new_kernel == base_kernel, "boot kernel shim changed")
    need(digest(boot) != R2_BOOT, "boot image identical to baseline")
    base_view, new_view = bytearray(base_data), bytearray(new_data)
    for view in (base_view, new_view):
        view[base_ram:base_ram + base_header["ramdisk_size"]] = b""
        view[576:608] = b""
    need(bytes(base_view) == bytes(new_view),
         "non-ramdisk boot bytes changed outside header id")

    extracted = extract("read-embedded-kernel", image, "Payloads/kernel.macho",
                        OUT / "embedded-kernel.macho")
    need(digest(extracted) == digest(OUT / "prelink.macho"), "boot kernel readback differs")
    embedded_seed = extract("read-embedded-seed", image, "Payloads/scratch-data.img",
                            OUT / "embedded-seed.img")
    need(digest(embedded_seed) == SEED_SHA, "boot seed readback differs")

    return {
        "boot": {"path": str(boot.relative_to(DEV.parent)), "bytes": boot.stat().st_size,
                 "sha256": digest(boot), "boot_partition_bytes": BUDGET,
                 "remaining": BUDGET - boot.stat().st_size, "boot_report": report},
        "kernel": {"member_sha256": digest(OUT / "prelink.macho"),
                   "member_bytes": (OUT / "prelink.macho").stat().st_size,
                   "native_sha256": digest(OUT / "native.macho"),
                   "baseline_member_sha256": R1_PRELINK,
                   "baseline_bytes": (R1 / "prelink.macho").stat().st_size,
                   "keystore_calls": calls["keystore"],
                   "baseline_keystore_calls": base_calls["keystore"],
                   "display_late_calls": calls["display_late"],
                   "bsd_autoconf_keystore_calls": autocalls["keystore"],
                   "function_deltas": kernel_deltas,
                   "symbol_names_identical": True,
                   "changed_segments": seg_diff},
        "object": {"bsd_init_o": digest(obj), "bsd_init_o_bytes": obj.stat().st_size,
                   "control_o": digest(control),
                   "keystore_relocs": relocs(obj, "_enuma_keystore_probe"),
                   "display_late_relocs": relocs(obj, "_native_legacy_display_late_probe"),
                   "changed_functions": changed_functions,
                   "bsd_init_delta": delta},
        "payload": {"bytes": image.stat().st_size, "sha256": digest(image)},
        "members_before": before_hashes, "members_after": after_hashes,
        "changed_members": changed_members,
        "seed_sha256": SEED_SHA,
        "non_ramdisk_boot_bytes_identical_except_header_id": True,
        "device_tested": False,
    }


def main():
    if PASS2:
        need((OUT / "pass1.json").is_file(), "pass1.json required for --pass2")
        first = json.loads((OUT / "pass1.json").read_text())
        result = build()
        need(first["boot"]["sha256"] == result["boot"]["sha256"], "boot.img not reproducible")
        need(first["kernel"]["member_sha256"] == result["kernel"]["member_sha256"],
             "kernel not reproducible")
        need(first["payload"]["sha256"] == result["payload"]["sha256"],
             "payload not reproducible")
        reproduce = {"status": "self-checked", "same_path": True,
                     "identical": True, "pass1": first, "pass2": result}
        (OUT / "reproduce.json").write_text(json.dumps(reproduce, indent=2) + "\n")
        print(json.dumps({"reproducible": True, "boot_sha256": result["boot"]["sha256"],
                          "kernel_sha256": result["kernel"]["member_sha256"]}, indent=2))
        return
    need(not (OUT / "boot.img").exists(), "output already built")
    result = build()
    manifest = {"status": "self-checked",
                "candidate": str(OUT.relative_to(DEV.parent)),
                "baseline": {"boot_img": str((R2 / "boot.img").relative_to(DEV.parent)),
                             "boot_sha256": R2_BOOT,
                             "kernel_sha256": R1_PRELINK,
                             "seed_sha256": SEED_SHA},
                "restored_macro": "XNU_ENUMA_KEYSTORE=1",
                "bsd_init_source": str((R6 / "bsd_init.c").relative_to(DEV.parent)),
                **result}
    (OUT / "keystore-restore-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    pass1 = {"boot": result["boot"], "kernel": result["kernel"],
             "payload": result["payload"], "object": result["object"]}
    (OUT / "pass1.json").write_text(json.dumps(pass1, indent=2) + "\n")
    print(json.dumps({"boot": result["boot"], "kernel": result["kernel"],
                      "changed_members": result["changed_members"]}, indent=2))


if __name__ == "__main__":
    main()
