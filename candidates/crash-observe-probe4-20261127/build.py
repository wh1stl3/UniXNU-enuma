#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Probe v4: stop the three periodic console print groups at their source.

Only `EnumaBbScan.inc` changes relative to the image reported as running on
the device: the periodic reporter (`enuma_fb_dump`) no longer calls
`enuma_ctl_dump()`, `enuma_att_dump()` or `enuma_ipc_dump()`. The record
functions keep updating the same counters; every other print, the BP panels,
the crash-observer capture points, the lock protocol, ADT, trustcache,
boot arguments and the Data seed are untouched.

Host-only. The kernel build reuses the r1 candidate recipe for staging,
compilation, link, prelink and the ASan/UBSan fixture. boot.img is rebuilt
from out/crash-observe-20261127-r2/boot.img so the kernel member is the only
difference against the image reported as running on the device.
"""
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
P1 = DEV / "candidates/crash-observe-20261127"
OUT = (Path(sys.argv[1]).resolve() if len(sys.argv) > 1 and not sys.argv[1].startswith("-")
       else DEV / "out/crash-observe-probe4-20261127-r1")

R2 = DEV / "out/crash-observe-20261127-r2"
R2_BOOT = "df216ffe2f2d75f744fb366ca0805d2f206a614f7768aaa8551128fc308dabc8"
R2_PAYLOAD = "6bf14a5b993c011b7947e444396822a692cc3e84a811565afe9103cf09f1f4b0"
R2_KERNEL = "672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec"
R2_SEED = "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2"
R2_SHIM = "4c7586e0346ae29aff334fc49426df923623a878a64ef0e382abf3351bce0d31"
BUDGET = 201326592
EPOCH = 315532800
MEMBER = "::/EFI/UniXNU/"
EXPECTED_R2 = {
    "unixnu.toml": "f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578",
    "Payloads/kernel.macho": R2_KERNEL,
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": R2_SEED,
}
# Every staged source except EnumaBbScan.inc must be byte-identical to the
# file that produced the r1/r2 probe kernel.
EXPECTED_STAGED = {
    "kern_exec.c": "2fef02c0dd2629119d9767537d73017087ac9d83c4005607e3b933b86826e34c",
    "kern_exit.c": "e994a3cabfc72c65e8246b5c5c9c7f91f0a4d13de87f777f95183f9f4a731dee",
    "EnumaProcExecReport.inc": "f16f584ca8e3e1ff8f75985411db06abb99ae279ff4099a8680403df5f3815ee",
    "EnumaBootProgress2.inc": "665f4e9b910a4fc2ac2324a9460ad59008fa3a78feb57e5d6faa81ae3148d2d2",
    "proc-events.h": "4fc2f0387b14cc77e13e2b93ba102981db4b132958e8f4002bdcba8ebea855e4",
    "proc-recorder.inc": "b5158184464827603d08726f11d772ae91bc5426471aaba643b3d82ee96e0a04",
    "proc-page.inc": "ddf776936a8c013f1d1ecc577c712ce598eaea62e099133d3d5eef6cfe226c6f",
    "sample.inc": "605133446a096bf9cb691870b2fa2cb5e480f531e4fc05ce111dfc7ae0e379ba",
    "display-page.inc": "e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774",
    "renderer.inc": "4b688510bb15108460ba5c6d7a1a5bdc1d99537ff75657b40569102538766191",
    "refresh.inc": "86d9f88022ba30eb3c1fe41ce00577d741ff790bacf55f013f65a350d0bd2479",
    "page.h": "d7201acc2329721eb7cd2f67e4b08ab1a3b107b62239f59990ac3846c68071e6",
    "video_console.c": "81b4fe597a6ac4b1ace16be18e2e3d8934882bdb8aa6578324d25f747c419dc5",
}
# Counter record code stays byte-identical to the linked stock includes.
EXPECTED_STOCK = {
    "EnumaControl.inc": "34c4272f2f3d0d950a99533864e2ea91bba6b8dc1a5b7d19eb8f45412bf57dfe",
    "EnumaAttempt.inc": "9cf4fb238e7aa865ed61c3ae755ac4063a9609746bda42630a424b05d5f5cf0b",
    "EnumaIpc.inc": "df1a0d2bb315fa39fa8d792c389ce46dedb1bf0ca573ec9b4f8a49a1adb68924",
}
PRINT_GROUPS = ("enuma-ctl:", "enuma-att:", "enuma-ipc:")
REQUIRED_PREFIXES = ("enuma-fb:", "enuma-bb:", "enuma-exit:", "enuma-exec:",
                     "enuma-ps:", "enuma-ex:", "enuma-mt:", "enuma-fx:",
                     "enuma-bp")
FIXED_NAMES = ["mobileactivationd", "launchd", "backboardd", "SpringBoard"]
FORBIDDEN = ["_machine_thread_pc", "_get_useraddr", "_backtrace_user", "_copyin"]
EDGES = [
    ("_proc_prepareexit", "_enuma_bp_capture_exit", 1),
    ("_proc_prepareexit", "_enuma_bp_record_exit", 1),
    ("_enuma_bp_capture_exit", "_current_proc", 1),
    ("_enuma_bp_capture_exit", "_current_thread", 1),
    ("_enuma_bp_capture_exit", "_find_user_regs", 1),
    ("_enuma_bp_record_exit", "_lck_spin_lock", 1),
    ("_enuma_bp_record_exit", "_lck_spin_unlock", 1),
    ("_enuma_bp_proc_snapshot", "_lck_spin_try_lock", 1),
]
DROPPED_CALLS = """	printf("enuma-bb: end\\n");
	enuma_ctl_dump();
	enuma_att_dump();
	enuma_ipc_dump();
"""
REPLACEMENT = """	printf("enuma-bb: end\\n");
	/* Probe v4: the periodic enuma-ctl/enuma-att/enuma-ipc print groups are
	 * deliberately not produced here. Their record functions keep updating
	 * the same counters; only this reporter's console output stops. */
"""


def digest(path):
    return hashlib.file_digest(Path(path).open("rb"), "sha256").hexdigest()


def need(ok, message):
    if not ok:
        raise SystemExit("GATE FAILED: " + message)


def load_base():
    spec = importlib.util.spec_from_file_location("crash_observe_r1", P1 / "build.py")
    base = importlib.util.module_from_spec(spec)
    saved = sys.argv
    sys.argv = [str(P1 / "build.py"), str(OUT)]
    try:
        spec.loader.exec_module(base)
    finally:
        sys.argv = saved
    need(base.OUT == OUT, "base recipe resolved another output directory")
    return base


def expected_inc(base):
    text = (base.DC / "EnumaBbScan.inc").read_text()
    need(text.count(DROPPED_CALLS) == 1, "display-chain r2 EnumaBbScan.inc drift")
    expected = text.replace(DROPPED_CALLS, REPLACEMENT)
    actual = (HERE / "EnumaBbScan.inc").read_text()
    need(actual == expected, "candidate EnumaBbScan.inc differs from the derived text")
    for call in ("enuma_ctl_dump();", "enuma_att_dump();", "enuma_ipc_dump();"):
        need(call not in actual, f"periodic dump still called: {call}")
    need(actual.count("enuma_ctl_record();") == 1, "enuma_ctl_record call lost")
    return expected


def stage(base):
    expected_inc(base)
    own = ("page.h", "display-page.inc", "renderer.inc", "refresh.inc",
           "sample.inc", "kern_exec.c", "video_console.c", "EnumaBbScan.inc",
           "EnumaBootProgress2.inc", "EnumaProcExecReport.inc",
           "proc-events.h", "proc-recorder.inc", "proc-page.inc")
    for name in own:
        if name == "refresh.inc":
            src = base.R5 / name
        elif name == "EnumaBbScan.inc":
            src = HERE / name
        else:
            src = next((p for p in (P1 / name, base.DC / name) if p.is_file()), None)
        need(src is not None, f"missing source {name}")
        shutil.copyfile(src, OUT / name)
    for name in ("run-state-page.inc", "run-state-result.h", "run-state.inc"):
        shutil.copyfile(base.RUNSTATE / name, OUT / name)
    for name in ("page.inc", "open.h", "record.inc"):
        shutil.copyfile(base.LEGACY / name, OUT / name)
    shutil.copyfile(base.DISPLAY_EVENTS / "display-events.h", OUT / "display-events.h")
    shutil.copyfile(base.R5 / "kern_exit.c", OUT / "kern_exit.c")
    base.generate_sources(OUT)
    shutil.copyfile(base.DC / "page.h", OUT / "page.h")
    shutil.copyfile(base.DC / "display-page.inc", OUT / "display-page.inc")
    shutil.copyfile(base.DC / "renderer.inc", OUT / "renderer.inc")
    shutil.copyfile(base.R5 / "refresh.inc", OUT / "refresh.inc")

    for name, expected in EXPECTED_STAGED.items():
        need(digest(OUT / name) == expected, f"staged source drift: {name}")
    for name, expected in EXPECTED_STOCK.items():
        need(digest(base.R3STOCK / name) == expected, f"stock include drift: {name}")
        need(not (OUT / name).exists(), f"candidate overrides stock include: {name}")


# --- extracted-kernel checks -------------------------------------------------

INSN = re.compile(r"^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2} )+)\s*(\S+)\s*(.*)$")
ADRP = re.compile(r"^(x\d+), 0x([0-9a-f]+)")
ADD = re.compile(r"^(x\d+), (x\d+), #(\d+)$")


def instructions(text):
    out = []
    for line in text.splitlines():
        m = INSN.match(line)
        if m:
            out.append((m.group(1), m.group(3), m.group(4).strip()))
    return out


def cstrings(text):
    table = {}
    for line in text.splitlines():
        m = re.match(r"^([0-9a-f]{6,16})\s{2,}(.*)$", line)
        if m:
            table[int(m.group(1), 16)] = m.group(2).rstrip()
    return table


def resolved(insns):
    pairs = []
    for i in range(len(insns) - 1):
        first, second = insns[i], insns[i + 1]
        if first[1] != "adrp" or second[1] != "add":
            continue
        a, b = ADRP.match(first[2]), ADD.match(second[2])
        if not (a and b) or a.group(1) != b.group(1) or b.group(2) != a.group(1):
            continue
        pairs.append((i, int(a.group(2), 16) + int(b.group(3))))
    return pairs


def calls_to(insns, target):
    return [i for i in range(len(insns))
            if insns[i][1] in ("bl", "b") and target + ">" in insns[i][2]]


def enuma_lines(base, env, image, tag):
    text = base.run(tag, ["llvm-objdump", "--macho", "-s",
                          "--section=__TEXT,__cstring", image], cwd=OUT, env=env)
    return [s for s in cstrings(text).values() if s.startswith("enuma-")]


def kernel_checks(base, env):
    prelink = OUT / "prelink.macho"
    native = OUT / "native.macho"
    undefined_native = base.run("probe4-native-undefined", ["llvm-nm", "-u", native],
                                cwd=OUT, env=env).strip()
    undefined_prelink = base.run("probe4-prelink-undefined", ["llvm-nm", "-u", prelink],
                                 cwd=OUT, env=env).strip()
    need(not undefined_native and not undefined_prelink, "undefined symbols present")

    edge_counts = {}
    for caller, callee, count in EDGES:
        text = base.run("probe4-" + caller + "-" + callee,
                        ["llvm-objdump", "-d", f"--disassemble-symbols={caller}", prelink],
                        cwd=OUT, env=env)
        found = len(calls_to(instructions(text), callee))
        edge_counts[caller + " -> " + callee] = found
        need(found == count, f"{caller} -> {callee}: expected {count}, found {found}")

    capture = base.run("probe4-capture-exit",
                       ["llvm-objdump", "-d", "--disassemble-symbols=_enuma_bp_capture_exit",
                        prelink], cwd=OUT, env=env)
    capture_insns = instructions(capture)
    forbidden = {name: len(calls_to(capture_insns, name)) for name in FORBIDDEN}
    need(all(v == 0 for v in forbidden.values()), f"forbidden API used: {forbidden}")

    baseline = base.extract(R2 / "payload.img", "Payloads/kernel.macho",
                            OUT / "baseline-kernel.macho")
    need(digest(baseline) == R2_KERNEL, "baseline kernel member drift")
    base_lines = enuma_lines(base, env, baseline, "probe4-baseline-strings")
    new_lines = enuma_lines(base, env, prelink, "probe4-prelink-strings")
    for group in PRINT_GROUPS:
        need(any(s.startswith(group) for s in base_lines),
             f"baseline lacks expected print group: {group}")
        need(not any(s.startswith(group) for s in new_lines),
             f"periodic print group still present: {group}")
    removed = sorted(s for s in base_lines if s.startswith(PRINT_GROUPS))
    kept = sorted(s for s in base_lines if not s.startswith(PRINT_GROUPS))
    need(sorted(new_lines) == kept, "enuma format-string set changed beyond the three groups")
    for prefix in REQUIRED_PREFIXES:
        need(any(s.startswith(prefix) for s in new_lines),
             f"required output string missing: {prefix}")

    reporter = base.run("probe4-fb-dump",
                        ["llvm-objdump", "-d", "--disassemble-symbols=_enuma_fb_dump",
                         prelink], cwd=OUT, env=env)
    reporter_insns = instructions(reporter)
    dump_calls = {name: len(calls_to(reporter_insns, name))
                  for name in ("_enuma_ctl_dump", "_enuma_att_dump", "_enuma_ipc_dump")}
    need(all(v == 0 for v in dump_calls.values()), f"dump calls remain: {dump_calls}")
    kept_reporter = {name: len(calls_to(reporter_insns, name))
                     for name in ("_enuma_matchcnt_dump", "_enuma_fixup_report",
                                  "_enuma_ps_dump", "_enuma_ex_dump",
                                  "_enuma_bp_run_once")}
    need(all(v == 1 for v in kept_reporter.values()),
         f"one-time reporter call changed: {kept_reporter}")

    table = cstrings(base.run("probe4-cstrings",
                              ["llvm-objdump", "--macho", "-s",
                               "--section=__TEXT,__cstring", prelink], cwd=OUT, env=env))
    refresh = base.run("probe4-refresh",
                       ["llvm-objdump", "-d", "--disassemble-symbols=_enuma_bp_refresh",
                        prelink], cwd=OUT, env=env)
    refresh_insns = instructions(refresh)
    calls = [i for i in range(len(refresh_insns))
             if refresh_insns[i][1] == "bl" and "_enuma_bp_entry_line" in refresh_insns[i][2]]
    need(len(calls) == 7, f"panel entry_line call sites: {len(calls)}")
    pairs = dict(resolved(refresh_insns))
    rows = []
    for call in calls[:len(FIXED_NAMES)]:
        name = None
        for j in range(call - 1, max(call - 12, -1), -1):
            if j in pairs:
                name = table.get(pairs[j])
                break
        need(name is not None, f"unresolved row name before call at {refresh_insns[call][0]}")
        rows.append(name)
    need(rows == FIXED_NAMES, f"panel fixed row names changed: {rows}")

    symbols = base.run("probe4-symbols", ["llvm-nm", prelink], cwd=OUT, env=env)
    for symbol in ("_enuma_att_record", "_enuma_ipc_record", "_enuma_bb_record"):
        need(re.search(r"^[0-9a-fA-F]+ [^Uu] " + re.escape(symbol) + r"$",
                       symbols, re.M), f"counter record symbol missing: {symbol}")

    checks = {
        "undefined_native": undefined_native,
        "undefined_prelink": undefined_prelink,
        "edges": edge_counts,
        "capture_exit_forbidden": forbidden,
        "removed_strings": removed,
        "enuma_string_lines": len(new_lines),
        "reporter_dump_calls": dump_calls,
        "reporter_kept_calls": kept_reporter,
        "panel_fixed_row_names": rows,
        "panel_entry_line_call_sites": len(calls),
        "counter_record_symbols": ["_enuma_att_record", "_enuma_ipc_record",
                                   "_enuma_bb_record"],
    }
    (OUT / "kernel-check.json").write_text(json.dumps(checks, indent=2) + "\n")
    return checks


# --- boot image --------------------------------------------------------------

def extract_boot(path):
    data = Path(path).read_bytes()
    need(data[:8] == b"ANDROID!", f"{path}: magic")
    version = struct.unpack_from("<I", data, 40)[0]
    need(version == 1, f"{path}: header version {version}")
    kernel_size, ramdisk_size, page = (struct.unpack_from("<I", data, i)[0] for i in (8, 16, 36))
    need(page == 4096, f"{path}: page size")
    header = {
        "kernel_size": kernel_size,
        "ramdisk_size": ramdisk_size,
        "page": page,
        "kernel_address": struct.unpack_from("<I", data, 12)[0],
        "tags_address": struct.unpack_from("<I", data, 32)[0],
        "header_version": version,
        "os_version": struct.unpack_from("<I", data, 44)[0],
    }
    kernel = data[page:page + kernel_size]
    ramdisk_start = page * (1 + (kernel_size + page - 1) // page)
    ramdisk = data[ramdisk_start:ramdisk_start + ramdisk_size]
    return data, header, kernel, ramdisk_start, ramdisk


def pack(base, env, checks):
    need(digest(R2 / "boot.img") == R2_BOOT, "baseline boot.img drift")
    need(digest(R2 / "payload.img") == R2_PAYLOAD, "baseline payload.img drift")
    ref = json.loads((R2 / "boot.json").read_text())
    need(ref["kernel_sha256"] == R2_SHIM, "baseline shim kernel hash drift")

    base_data, base_header, base_kernel, ram_start, base_ramdisk = extract_boot(R2 / "boot.img")
    need(base_ramdisk == (R2 / "payload.img").read_bytes(),
         "baseline embedded payload differs from payload.img")
    image = OUT / "payload.img"
    image.write_bytes(base_ramdisk)

    before = base.members(image)
    need(len(before) == 5 and len(set(before)) == 5, "unexpected baseline member list")
    before_hashes = {}
    for line in before:
        member = line[len(MEMBER):]
        before_hashes[member] = digest(base.extract(image, member,
                                                    OUT / "tmp" / ("before-" + member.replace("/", "_"))))
    need(before_hashes == EXPECTED_R2, f"baseline member hash drift: {before_hashes}")

    staged = OUT / "staged-kernel.macho"
    shutil.copyfile(OUT / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    base.run("write-kernel", ["env", "MTOOLS_SKIP_CHECK=1", "TZ=UTC", "mcopy", "-o", "-m",
                              "-i", image, staged, MEMBER + "Payloads/kernel.macho"],
             cwd=OUT, env=env)
    after = base.members(image)
    need(sorted(before) == sorted(after), "payload member list changed")
    after_hashes = {}
    for line in after:
        member = line[len(MEMBER):]
        after_hashes[member] = digest(base.extract(image, member,
                                                   OUT / "tmp" / ("after-" + member.replace("/", "_"))))
    changed = [m for m in before_hashes if before_hashes[m] != after_hashes[m]]
    need(changed == ["Payloads/kernel.macho"], f"unexpected members changed: {changed}")
    for member, expected in EXPECTED_R2.items():
        if member != "Payloads/kernel.macho":
            need(after_hashes[member] == expected, f"{member} changed")
    need(after_hashes["Payloads/kernel.macho"] == digest(OUT / "prelink.macho"),
         "embedded kernel differs from prelink")

    fd = DEV.parent / "uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
    dtb = Path("/root/enuma-step10/inputs/enuma.dtb")
    need(digest(fd) == ref["fd_sha256"], "FD differs from baseline boot.json")
    need(digest(dtb) == ref["dtb_sha256"], "DTB differs from baseline boot.json")

    base_repo = DEV.parent / "UniXNU"
    sys.path.insert(0, str(base_repo / "scripts"))
    from unixnu import bootimg
    from unixnu.cli import parser
    from unixnu.config import Context

    ctx = Context(parser().parse_args([
        "bootimg", "-D", str(DEV / "out/ufs-sm8250-fp-20261124-r65/device"),
        "--out", str(OUT / "work"),
        "--config", str(DEV / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"),
        "--local-module", "soc:sm8250=" + str(DEV.parent / "UniXNU-sm8250-common")]))
    boot = OUT / "boot.img"
    saved = dict(os.environ)
    try:
        os.environ.clear()
        os.environ.update(env)
        bootimg.build(ctx, DEV.parent / "uefi-enuma", fd, dtb, image, boot)
    finally:
        os.environ.clear()
        os.environ.update(saved)
    report = json.loads((OUT / "boot.json").read_text())
    for key in ("fd_sha256", "dtb_sha256", "ramdisk_bytes", "header_version",
                "kernel_address", "tags_address", "shim_bytes"):
        need(report[key] == ref[key], f"boot report drift: {key}")
    need(report["kernel_sha256"] == R2_SHIM, "boot kernel field changed")
    need(report["image_sha256"] == digest(boot), "image_sha256 mismatch")
    need(report["image_bytes"] == boot.stat().st_size, "image_bytes mismatch")
    need(boot.stat().st_size == (R2 / "boot.img").stat().st_size, "boot size changed")
    need(boot.stat().st_size < BUDGET, "boot_b budget exceeded")

    new_data, new_header, new_kernel, _, new_ramdisk = extract_boot(boot)
    need(new_header == base_header, "boot header fields changed")
    need(new_kernel == base_kernel, "boot kernel field changed")
    need(new_ramdisk == image.read_bytes(), "boot ramdisk differs from payload.img")
    need(digest(boot) != R2_BOOT, "boot image identical to baseline")
    base_view, new_view = bytearray(base_data), bytearray(new_data)
    for view in (base_view, new_view):
        view[ram_start:ram_start + base_header["ramdisk_size"]] = b""
        view[576:608] = b""
    need(bytes(base_view) == bytes(new_view),
         "non-ramdisk boot bytes changed outside header id")

    embedded = base.extract(image, "Payloads/kernel.macho", OUT / "embedded-kernel.macho")
    need(digest(embedded) == digest(OUT / "prelink.macho"), "embedded kernel differs")

    inc_sha = digest(HERE / "EnumaBbScan.inc")
    manifest = {
        "status": "self-checked",
        "candidate": str(OUT.relative_to(DEV.parent)),
        "baseline": {
            "boot_img": str((R2 / "boot.img").relative_to(DEV.parent)),
            "boot_sha256": R2_BOOT,
            "boot_bytes": len(base_data),
            "payload_sha256": R2_PAYLOAD,
            "kernel_sha256": R2_KERNEL,
            "seed_sha256": R2_SEED,
        },
        "change": {
            "file": "candidates/crash-observe-probe4-20261127/EnumaBbScan.inc",
            "sha256": inc_sha,
            "removed_calls": ["enuma_ctl_dump();", "enuma_att_dump();",
                              "enuma_ipc_dump();"],
            "call_site": "out/bootprogress-display-chain-20261126-r2/EnumaBbScan.inc:174-176"
                         " (enuma_fb_dump periodic branch)",
        },
        "boot": {
            "path": str(boot.relative_to(DEV.parent)),
            "bytes": boot.stat().st_size,
            "sha256": digest(boot),
            "boot_partition_bytes": BUDGET,
            "remaining": BUDGET - boot.stat().st_size,
        },
        "kernel": {
            "prelink_bytes": (OUT / "prelink.macho").stat().st_size,
            "prelink_sha256": digest(OUT / "prelink.macho"),
            "member_sha256": after_hashes["Payloads/kernel.macho"],
            "boot_header_kernel_sha256": report["kernel_sha256"],
        },
        "payload": {
            "path": str(image.relative_to(DEV.parent)),
            "bytes": image.stat().st_size,
            "sha256": digest(image),
        },
        "members_before": before_hashes,
        "members_after": after_hashes,
        "changed_members": changed,
        "retained_counter_sources": EXPECTED_STOCK,
        "kernel_checks": checks,
        "boot_report": report,
        "device_tested": False,
    }
    (OUT / "probe4-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps({k: manifest[k] for k in ("boot", "changed_members")}, indent=2))


def main():
    base = load_base()
    base.R3STOCK = DEV / "out/bootprogress-proc-events-20261126-r3/stock"
    if "--tests-only" in sys.argv:
        need(OUT.is_dir(), "output directory required")
        base.run_host_tests(OUT, {**os.environ,
                                  "PATH": "/home/wh1stl3/.local/bin:" + os.environ["PATH"]})
        return
    need(not (OUT / "boot.img").exists(), "output already built")
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "tmp").mkdir(exist_ok=True)
    stage(base)

    spec = importlib.util.spec_from_file_location(
        "r6", DEV / "candidates/bootprogress-20261125/build-full.py")
    r6 = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(r6)
    tree = r6.BASE / "out/enuma/ipados-17.7.11-21H461/enuma/tree"
    env = {**os.environ, **r6.linux_env(SimpleNamespace(tree=tree)),
           "TMPDIR": str(OUT / "tmp"), "PYTHONDONTWRITEBYTECODE": "1"}
    env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]

    base.compile_objects(OUT, env)
    for name in ("kern_exec.o", "kern_exit.o", "video_console.o"):
        os.utime(OUT / name, (EPOCH, EPOCH))
    base.link_and_prelink(OUT, env)
    base.run_host_tests(OUT, env)
    checks = kernel_checks(base, env)
    pack(base, env, checks)


if __name__ == "__main__":
    main()
