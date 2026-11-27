#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Probe v2: re-point the four fixed crash-observation rows.

Only the fixed-name list changes relative to candidates/crash-observe-20261127:
proc-events.h (fixed slot enum and enuma_bp_fixed_classify), proc-recorder.inc
(enuma_bp_is_fixed_name), proc-page.inc (row labels) and the host fixture.
The legacy three-slot display/run-state ABI, the capture points, both PC/LR
guards, proc_best_name, table fields, lock protocol, dynamic-slot logic and
panel row budget are untouched.

Host-only. The kernel build reuses the r1 candidate recipe for staging,
compilation, link, prelink and the ASan/UBSan fixture, then rebuilds boot.img
from out/crash-observe-20261127-r1/boot.img so that the kernel member is the
only difference against the image reported as running on the device. The r2
Data seed (5df2cc5e...756a) is carried over unchanged.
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
       else DEV / "out/crash-observe-probe2-20261127-r1")

R1 = DEV / "out/crash-observe-20261127-r1"
R1_BOOT = "5af3a277ebdd60063e230a0f3d9e159996dcbd0b111c433a58b223d7e2a45262"
R1_PAYLOAD = "2139d1839202cc3616c68dd987c749e0cef06a81b0e0d70fabab43686f3dc32a"
R1_KERNEL = "672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec"
R1_SEED = "5df2cc5ee9a1bf01f67a12864bf30793d85917b527c7bd31ad96f22a76fe756a"
R1_SHIM = "4c7586e0346ae29aff334fc49426df923623a878a64ef0e382abf3351bce0d31"
BUDGET = 201326592
EPOCH = 315532800
MEMBER = "::/EFI/UniXNU/"
EXPECTED_R1 = {
    "unixnu.toml": "f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578",
    "Payloads/kernel.macho": R1_KERNEL,
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": R1_SEED,
}
FIXED_NAMES = ["mobileactivationd", "containermanagerd", "securityd", "lsd"]
LEGACY_NAMES = ["launchd", "backboardd", "SpringBoard"]
FORBIDDEN = ["_machine_thread_pc", "_get_useraddr", "_backtrace_user", "_copyin"]
# (caller, callee, expected bl count)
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


def stage(base):
    OWN = ("page.h", "display-page.inc", "renderer.inc", "refresh.inc",
           "sample.inc", "kern_exec.c", "video_console.c", "EnumaBbScan.inc",
           "EnumaBootProgress2.inc", "EnumaProcExecReport.inc",
           "proc-events.h", "proc-recorder.inc", "proc-page.inc")
    for name in OWN:
        if name == "refresh.inc":
            shutil.copyfile(base.R5 / name, OUT / name)
            continue
        src = next((p for p in (HERE / name, P1 / name, base.DC / name) if p.is_file()), None)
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


def run_host_tests(base, out, env):
    # Same host toolchain rule as the r1 recipe, but compiled from this
    # candidate's fixture; base.run_host_tests would pick the r1 test file.
    host_env = {k: v for k, v in env.items()
                if k not in ("CC", "CXX", "CFLAGS", "LDFLAGS",
                             "CCC_OVERRIDE_OPTIONS", "CROSS_CLANG",
                             "CROSS_EXTRA_FLAGS", "XNU_TOOLCHAIN_BIN")}
    host_env["PATH"] = "/usr/bin:/bin"
    test = out / "test-crash"
    compile_argv = ["/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
                    "-Wno-unused-function", "-pthread", "-I", out,
                    "-I", base.R5 / "reference", "-I", base.R6_SRC,
                    HERE / "test-crash.c", "-o", test]
    proc = subprocess.run([str(a) for a in compile_argv], env=host_env, cwd=out,
                          text=True, capture_output=True)
    (out / "compile-test-crash.log").write_text(proc.stdout + proc.stderr)
    need(proc.returncode == 0, f"test-crash compile exit {proc.returncode}")
    env2 = {**host_env, "ASAN_OPTIONS": "detect_leaks=0"}
    proc = subprocess.run([str(test)], env=env2, cwd=out, text=True, capture_output=True)
    (out / "test-crash.log").write_text(proc.stdout + proc.stderr)
    need(proc.returncode == 0, f"test-crash exit {proc.returncode}")
    (out / "host-tests.json").write_text(json.dumps({
        "source": str(HERE / "test-crash.c"),
        "source_sha256": digest(HERE / "test-crash.c"),
        "compile": {"argv": [str(a) for a in compile_argv], "exit": 0},
        "run": {"argv": [str(test)], "exit": 0, "log": "test-crash.log"},
    }, indent=2) + "\n")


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
    """(index of the adrp, address) for adjacent adrp+add constant loads."""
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


def panel_row_names(text, table):
    insns = instructions(text)
    calls = [i for i in range(len(insns))
             if insns[i][1] == "bl" and "_enuma_bp_entry_line" in insns[i][2]]
    need(len(calls) >= 7, f"entry_line call sites: {len(calls)}")
    pairs = dict(resolved(insns))
    names = []
    for call in calls[:len(FIXED_NAMES)]:
        name = None
        for j in range(call - 1, max(call - 12, -1), -1):
            if j in pairs:
                name = table.get(pairs[j])
                break
        need(name is not None, f"unresolved row name before call at {insns[call][0]}")
        names.append(name)
    return names, len(calls)


def kernel_checks(base, env):
    prelink = OUT / "prelink.macho"
    native = OUT / "native.macho"
    undefined_native = base.run("probe2-native-undefined", ["llvm-nm", "-u", native],
                                cwd=OUT, env=env).strip()
    undefined_prelink = base.run("probe2-prelink-undefined", ["llvm-nm", "-u", prelink],
                                 cwd=OUT, env=env).strip()
    need(not undefined_native and not undefined_prelink, "undefined symbols present")

    edge_counts = {}
    for caller, callee, count in EDGES:
        text = base.run("probe2-" + caller + "-" + callee,
                        ["llvm-objdump", "-d", f"--disassemble-symbols={caller}", prelink],
                        cwd=OUT, env=env)
        found = len(calls_to(instructions(text), callee))
        edge_counts[caller + " -> " + callee] = found
        need(found == count, f"{caller} -> {callee}: expected {count}, found {found}")

    capture = base.run("probe2-capture-exit",
                       ["llvm-objdump", "-d", "--disassemble-symbols=_enuma_bp_capture_exit",
                        prelink], cwd=OUT, env=env)
    capture_insns = instructions(capture)
    forbidden = {name: len(calls_to(capture_insns, name)) for name in FORBIDDEN}
    need(all(v == 0 for v in forbidden.values()), f"forbidden API used: {forbidden}")
    capture_calls = {name: len(calls_to(capture_insns, name))
                     for name in ("_current_proc", "_current_thread", "_find_user_regs")}

    table = cstrings(base.run("probe2-cstrings",
                              ["llvm-objdump", "--macho", "-s", "--section=__TEXT,__cstring",
                               prelink], cwd=OUT, env=env))
    refresh = base.run("probe2-refresh",
                       ["llvm-objdump", "-d", "--disassemble-symbols=_enuma_bp_refresh",
                        prelink], cwd=OUT, env=env)
    rows, call_sites = panel_row_names(refresh, table)
    need(rows == FIXED_NAMES, f"panel fixed row names: {rows}")
    classify = base.run("probe2-classify",
                        ["llvm-objdump", "-d", "--disassemble-symbols=_enuma_bp_classify",
                         prelink], cwd=OUT, env=env)
    legacy = [table.get(addr) for _, addr in resolved(instructions(classify))]
    need(legacy == LEGACY_NAMES, f"legacy classify names: {legacy}")
    for name in FIXED_NAMES:
        need(name in table.values(), f"missing fixed-name literal: {name}")

    checks = {
        "undefined_native": undefined_native,
        "undefined_prelink": undefined_prelink,
        "edges": edge_counts,
        "capture_exit_calls": capture_calls,
        "capture_exit_forbidden": forbidden,
        "panel_fixed_row_names": rows,
        "entry_line_call_sites": call_sites,
        "legacy_classify_names": legacy,
        "fixed_names": FIXED_NAMES,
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
    need(digest(R1 / "boot.img") == R1_BOOT, "baseline boot.img drift")
    need(digest(R1 / "payload.img") == R1_PAYLOAD, "baseline payload.img drift")
    ref = json.loads((R1 / "boot.json").read_text())
    need(ref["kernel_sha256"] == R1_SHIM, "baseline shim kernel hash drift")

    base_data, base_header, base_kernel, ram_start, base_ramdisk = extract_boot(R1 / "boot.img")
    need(base_ramdisk == (R1 / "payload.img").read_bytes(),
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
    need(before_hashes == EXPECTED_R1, f"baseline member hash drift: {before_hashes}")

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
    for member, expected in EXPECTED_R1.items():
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
    need(report["kernel_sha256"] == R1_SHIM, "boot kernel field changed")
    need(report["image_sha256"] == digest(boot), "image_sha256 mismatch")
    need(report["image_bytes"] == boot.stat().st_size, "image_bytes mismatch")
    need(boot.stat().st_size == (R1 / "boot.img").stat().st_size, "boot size changed")
    need(boot.stat().st_size < BUDGET, "boot_b budget exceeded")

    new_data, new_header, new_kernel, _, new_ramdisk = extract_boot(boot)
    need(new_header == base_header, "boot header fields changed")
    need(new_kernel == base_kernel, "boot kernel field changed")
    need(new_ramdisk == image.read_bytes(), "boot ramdisk differs from payload.img")
    need(digest(boot) != R1_BOOT, "boot image identical to baseline")
    base_view, new_view = bytearray(base_data), bytearray(new_data)
    for view in (base_view, new_view):
        view[ram_start:ram_start + base_header["ramdisk_size"]] = b""
        view[576:608] = b""
    need(bytes(base_view) == bytes(new_view),
         "non-ramdisk boot bytes changed outside header id")

    embedded = base.extract(image, "Payloads/kernel.macho", OUT / "embedded-kernel.macho")
    need(digest(embedded) == digest(OUT / "prelink.macho"), "embedded kernel differs")

    manifest = {
        "status": "self-checked",
        "candidate": str(OUT.relative_to(DEV.parent)),
        "baseline": {
            "boot_img": str((R1 / "boot.img").relative_to(DEV.parent)),
            "boot_sha256": R1_BOOT,
            "boot_bytes": len(base_data),
            "payload_sha256": R1_PAYLOAD,
            "kernel_sha256": R1_KERNEL,
            "seed_sha256": R1_SEED,
            "note": "seed stays r2; r3 seed is not used",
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
        "fixed_names": {"before": ["mobileactivationd", "launchd", "backboardd", "SpringBoard"],
                        "after": FIXED_NAMES},
        "kernel_checks": checks,
        "boot_report": report,
        "device_tested": False,
    }
    (OUT / "probe2-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps({k: manifest[k] for k in ("boot", "changed_members")}, indent=2))


def main():
    base = load_base()
    if "--tests-only" in sys.argv:
        need(OUT.is_dir(), "output directory required")
        run_host_tests(base, OUT, {**os.environ,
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
    # The linker records each object's mtime in N_OSO stab entries, which
    # changes __LINKEDIT and the derived _PrelinkKCID without touching any
    # loadable byte. Pin the three recompiled objects so two fresh builds of
    # the same sources are byte-identical.
    for name in ("kern_exec.o", "kern_exit.o", "video_console.o"):
        os.utime(OUT / name, (EPOCH, EPOCH))
    base.link_and_prelink(OUT, env)
    run_host_tests(base, OUT, env)
    checks = kernel_checks(base, env)
    pack(base, env, checks)


if __name__ == "__main__":
    main()
