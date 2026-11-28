#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Repack the frozen SYS 179 image with one backboardd text fixup."""
import hashlib
import importlib.util
import json
import os
import re
import struct
import subprocess
import sys
import tomllib
from pathlib import Path

sys.dont_write_bytecode = True
DEV = Path(__file__).resolve().parents[2]
CORE = DEV.parents[1] / "UniXNU"
BASE = DEV / "out/bb-kdebug-trace-20261128-r1"
DONOR = DEV / "out/bb-offline-20261123/backboardd"
HELPER = DEV / "candidates/keystore-restore-20261127/build.py"
ARGS = [arg for arg in sys.argv[1:] if not arg.startswith("--")]
OUT = Path(ARGS[0]).resolve() if ARGS else DEV / "out/bb-kdebug-trace-20261128-r2"
PASS2 = "--pass2" in sys.argv
BOOT_SHA = "62d0aee13ca86815db0123367bf6f8999bc2cceb79860a8e7f78c863bd1cec4e"
DONOR_SHA = "6e362a46a2b46eb2741ecc6fcb50ffecb2fbc299641159045475361e62b34634"
HELPER_SHA = "a369dca51c72ad38ab55ff66808346a30fabe378411e1820df470fb83504f73f"
CORE_PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
MEMBER = "::/EFI/UniXNU/"
BASE_MEMBERS = {
    "unixnu.toml": "031bed117b2b879a41c86dca1addf759e98f6d0f4add907896d7310d5ce24d8f",
    "Payloads/kernel.macho": "bb7f0e0fb46440e440690e378ef722084864fc962433fde0d37947667f337e7b",
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2",
}
FIXUP = "text-fixup0=backboardd,23bcc,03cd0114,c0035fd6"
FD_SHA = "e524988b8a05f15847ffc991170de8a5e0ead607400421e0835084497a71bf1e"
DTB_SHA = "42d36a005024e1a7c55cb5da077a13bb17e9fb9a79dc9dfac8a61cf1e182f698"
EPOCH = 315532800
BUDGET = 201326592


def need(condition, message):
    if not condition:
        raise SystemExit("GATE FAILED: " + message)


def sha(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def load_helper():
    need(sha(HELPER) == HELPER_SHA, "reused packaging helper drift")
    spec = importlib.util.spec_from_file_location("restore_recipe", HELPER)
    helper = importlib.util.module_from_spec(spec)
    saved = sys.argv
    sys.argv = [str(HELPER), str(OUT)]
    try:
        spec.loader.exec_module(helper)
    finally:
        sys.argv = saved
    helper.COMMANDS = "commands-pass2.json" if PASS2 else "commands.json"
    helper.records = {}
    return helper


def sign_extend(value, bits):
    return value - (1 << bits) if value & (1 << (bits - 1)) else value


def branch_target(blob, offset, link):
    word = struct.unpack_from("<I", blob, offset)[0]
    need(word & 0xfc000000 == (0x94000000 if link else 0x14000000),
         "unexpected branch at " + hex(offset))
    return 0x100000000 + offset + 4 * sign_extend(word & 0x3ffffff, 26)


def adr_target(blob, offset):
    word = struct.unpack_from("<I", blob, offset)[0]
    need(word & 0x9f000000 == 0x10000000, "unexpected ADR at " + hex(offset))
    imm = ((word >> 29) & 3) | (((word >> 5) & 0x7ffff) << 2)
    return 0x100000000 + offset + sign_extend(imm, 21)


def check_donor(helper):
    need(sha(DONOR) == DONOR_SHA, "donor backboardd drift")
    blob = DONOR.read_bytes()
    need(blob[:4] == b"\xcf\xfa\xed\xfe", "donor Mach-O magic")
    offset = 32
    text = None
    for _ in range(struct.unpack_from("<I", blob, 16)[0]):
        cmd, size = struct.unpack_from("<II", blob, offset)
        if cmd == 0x19 and blob[offset + 8:offset + 24].rstrip(b"\0") == b"__TEXT":
            text = struct.unpack_from("<QQQQ", blob, offset + 24)
        offset += size
    need(text is not None and text[0] == 0x100000000 and text[2] == 0 and
         text[3] > 0x23bd0, "donor text VA/file mapping")
    need(branch_target(blob, 0x22c90, True) == 0x1000226ac and
         branch_target(blob, 0x22cac, True) == 0x1000226ac, "shared wrapper calls")
    need(adr_target(blob, 0x22c84) == 0x1000e1698 and
         adr_target(blob, 0x22ca0) == 0x1000e16f8, "block literals")
    need(struct.unpack_from("<Q", blob, 0xe16a8)[0] == 0x0010000000023bd0 and
         struct.unpack_from("<Q", blob, 0xe1708)[0] == 0x0010000000023bcc,
         "oscard and accessory chained invoke pointers")
    need(blob[0x22770:0x2277c] == bytes.fromhex("880a40f9e00314aa00013fd6") and
         branch_target(blob, 0x2276c, True) == 0x1000977a0 and
         branch_target(blob, 0x22790, True) == 0x1000977a0,
         "trace wrapper surrounding indirect invoke")
    need(blob[0x23bcc:0x23bd0] == bytes.fromhex("03cd0114") and
         branch_target(blob, 0x23bcc, False) == 0x100096fd8,
         "CoreAccessories block tail branch")
    symbols = helper.run("donor-indirect-symbols",
                         ["llvm-objdump", "--macho", "--indirect-symbols", DONOR])
    for address, symbol in (("100096fd8", "_CoreAccessoriesInitForHID"),
                            ("1000977a0", "_kdebug_trace")):
        need(any(address in line and line.rstrip().endswith(symbol)
                 for line in symbols.splitlines()), "donor import " + symbol)
    patched = bytearray(blob)
    patched[0x23bcc:0x23bd0] = bytes.fromhex("c0035fd6")
    diffs = [i for i, (a, b) in enumerate(zip(blob, patched)) if a != b]
    need(diffs == list(range(0x23bcc, 0x23bd0)), "simulated donor diff")
    return {"donor_sha256": DONOR_SHA, "file_offset": "0x23bcc",
            "unslid_va": "0x100023bcc", "before": "03cd0114",
            "after": "c0035fd6", "changed_bytes": len(diffs),
            "wrapper_and_oscard_unchanged_in_simulation": True}


def member_hashes(helper, image, label):
    names = helper.members(image)
    need(len(names) == 5 and len(set(names)) == 5, label + " member list")
    result = {}
    for name in names:
        member = name[len(MEMBER):]
        stem = member.replace("/", "_")
        dst = OUT / "tmp" / (label + "-" + stem)
        result[member] = sha(helper.extract("read-" + label + "-" + stem, image, member, dst))
    return result


def configure():
    source = (OUT / "tmp/before-unixnu.toml").read_text()
    before = tomllib.loads(source)
    entries = [entry for entry in before["entry"] if entry["id"] == "xnu"]
    need(len(entries) == 1 and entries[0]["type"] == "xnu", "unique XNU entry")
    args = entries[0]["args"]
    need(not any(re.match(r"text-fixup[0-7]=", arg) for arg in args.split()),
         "baseline already has boot-argument fixups")
    need(all(args.split().count(arg) == 1 for arg in
             ("trace=1", "trace_wrap=1", "trace_typefilter=S0x2b8a")),
         "baseline trace arguments")
    adt = (OUT / "tmp/before-Payloads_kernel.macho.adt").read_bytes()
    need(not re.search(rb"text-fixup[0-7]=", adt), "ADT already has boot-argument fixups")
    anchor = 'args = "' + args + '"'
    need(source.count(anchor) == 1, "configuration args anchor")
    updated = source.replace(anchor, 'args = "' + args + " " + FIXUP + '"')
    after = tomllib.loads(updated)
    after["entry"][before["entry"].index(entries[0])]["args"] = args
    need(after == before, "configuration changed outside one appended argument")
    need(len((args + " " + FIXUP).encode()) < 1000, "boot argument length")
    path = OUT / "staged-unixnu.toml"
    path.write_text(updated)
    os.utime(path, (EPOCH, EPOCH))
    return path


def byte_diff(first, second):
    need(len(first) == len(second), "boot image size changed")
    ranges = []
    count = 0
    for start in range(0, len(first), 1 << 20):
        a, b = first[start:start + (1 << 20)], second[start:start + (1 << 20)]
        if a == b:
            continue
        for i, (x, y) in enumerate(zip(a, b)):
            if x == y:
                continue
            at = start + i
            count += 1
            if ranges and ranges[-1][1] == at:
                ranges[-1][1] += 1
            else:
                ranges.append([at, at + 1])
    return {"bytes_changed": count,
            "ranges_half_open": [[hex(start), hex(end)] for start, end in ranges]}


def build():
    need(sha(BASE / "boot.img") == BOOT_SHA, "r1 boot drift")
    head = subprocess.check_output(["git", "-C", str(CORE), "rev-parse", "HEAD"],
                                   text=True).strip()
    need(head == CORE_PIN, "UniXNU pin drift")
    helper = load_helper()
    donor = check_donor(helper)
    ref_data, ref_header, ref_kernel, ram_start, ramdisk = helper.extract_boot(BASE / "boot.img")
    image = OUT / "payload.img"
    image.write_bytes(ramdisk)
    before = member_hashes(helper, image, "before")
    need(before == BASE_MEMBERS, "r1 boot-extracted member hashes")
    config = configure()
    kernel = OUT / "tmp/before-Payloads_kernel.macho"
    disasm = helper.run("vm-fixup-call", ["llvm-objdump",
                        "--disassemble-symbols=_vm_page_validate_cs_mapped_slow", kernel])
    need("<_cs_text_fixup_page>" in disasm, "r1 kernel fixup hook")
    need(b"text-fixup0\0" in kernel.read_bytes(), "r1 kernel text-fixup0 tunable")
    env = {**os.environ, "MTOOLS_SKIP_CHECK": "1", "TZ": "UTC"}
    helper.run("write-unixnu", ["mcopy", "-o", "-m", "-i", image,
                                config, MEMBER + "unixnu.toml"], env=env)
    after = member_hashes(helper, image, "after")
    need([name for name in before if before[name] != after[name]] == ["unixnu.toml"],
         "only unixnu.toml may change")
    need(after["unixnu.toml"] == sha(config), "config member readback")
    fd = DEV.parent / "uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
    dtb = Path("/root/enuma-step10/inputs/enuma.dtb")
    need(sha(fd) == FD_SHA and sha(dtb) == DTB_SHA, "FD or DTB drift")
    sys.path.insert(0, str(CORE / "scripts"))
    from unixnu import bootimg
    from unixnu.cli import parser
    from unixnu.config import Context
    ctx = Context(parser().parse_args([
        "bootimg", "-D", str(DEV / "out/ufs-sm8250-fp-20261124-r65/device"),
        "--out", str(OUT / "work"),
        "--config", str(DEV / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"),
        "--local-module", "soc:sm8250=" + str(DEV.parent / "UniXNU-sm8250-common"),
    ]))
    boot = OUT / "boot.img"
    bootimg.build(ctx, DEV.parent / "uefi-enuma", fd, dtb, image, boot)
    report = json.loads((OUT / "boot.json").read_text())
    ref = json.loads((BASE / "boot.json").read_text())
    for key in ("fd_sha256", "dtb_sha256", "kernel_sha256", "ramdisk_bytes",
                "header_version", "kernel_address", "tags_address", "shim_bytes"):
        need(report[key] == ref[key], "boot report changed: " + key)
    need(report["image_sha256"] == sha(boot) and boot.stat().st_size < BUDGET,
         "boot hash or slot budget")
    new_data, header, boot_kernel, new_start, new_ramdisk = helper.extract_boot(boot)
    need(header == ref_header and boot_kernel == ref_kernel and new_start == ram_start,
         "boot header or shim drift")
    need(new_ramdisk == image.read_bytes(), "boot ramdisk readback")
    old_view, new_view = bytearray(ref_data), bytearray(new_data)
    for view in (old_view, new_view):
        del view[ram_start:ram_start + ref_header["ramdisk_size"]]
        del view[576:608]
    need(old_view == new_view, "non-ramdisk bytes changed outside header id")
    boot_image = OUT / "boot-ramdisk.img"
    boot_image.write_bytes(new_ramdisk)
    need(member_hashes(helper, boot_image, "boot") == after, "boot member readback")
    need((OUT / "tmp/boot-unixnu.toml").read_bytes() == config.read_bytes(),
         "boot config exact readback")
    diff = byte_diff(ref_data, new_data)
    result = {
        "status": "self-checked", "device_tested": False, "donor_patch": donor,
        "boot": {"bytes": boot.stat().st_size, "sha256": sha(boot),
                 "remaining": BUDGET - boot.stat().st_size},
        "payload_sha256": sha(image), "fixup_argument": FIXUP,
        "members_before": before, "members_after": after,
        "changed_members": ["unixnu.toml"], "boot_diff": diff,
        "ramdisk_offset": hex(ram_start),
        "non_ramdisk_equal_except_header_id": True,
    }
    (OUT / "manifest.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


def main():
    need(len(ARGS) <= 1 and all(arg == "--pass2" for arg in sys.argv[1:]
                                if arg.startswith("--")), "arguments")
    need(OUT.parent == (DEV / "out").resolve() and OUT != BASE.resolve(), "output path")
    if PASS2:
        need((OUT / "pass1.json").is_file(), "pass1.json required")
        first = json.loads((OUT / "pass1.json").read_text())
    else:
        need(not OUT.exists(), "fresh output directory required")
        OUT.mkdir(parents=True)
    (OUT / "tmp").mkdir(exist_ok=True)
    result = build()
    if PASS2:
        need(first == result, "same-path rebuild mismatch")
        (OUT / "reproduce.json").write_text(json.dumps(
            {"status": "self-checked", "same_path": True, "identical": True,
             "pass1": first, "pass2": result}, indent=2) + "\n")
        print(json.dumps({"identical": True, "boot": result["boot"]}))
    else:
        (OUT / "pass1.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
