#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-only single-object rebuild and repack of the pinned keystore panel."""
import difflib
import hashlib
import importlib.util
import json
import os
import re
import shutil
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
BASE = DEV / "out/keystore-panel-20261127-r1"
R1 = DEV / "out/crash-observe-20261127-r1"
BASE_RECIPE = DEV / "candidates/keystore-restore-20261127/build.py"
ARGS = [arg for arg in sys.argv[1:] if not arg.startswith("--")]
OUT = Path(ARGS[0]).resolve() if ARGS else DEV / "out/ustack-once-20261128-r1"
PASS2 = "--pass2" in sys.argv
MEMBER = "::/EFI/UniXNU/"
EPOCH = 315532800
BUDGET = 201326592
BASE_BOOT = "0925a3249304b5f99fcb7ea21ffa471608e05f946629085ed9647bb56f8d2a7c"
BASE_KERNEL = "b532b430a002c3b58b4344ad60c1175d995bc9a8676e3fe726b1587e578e45a8"
INPUTS = {
    BASE / "boot.img": BASE_BOOT,
    BASE / "prelink.macho": BASE_KERNEL,
    BASE / "native.macho": "d91306b23648fdf11645381537a05c4e7614bb3df68855e77553914c36768afd",
    BASE / "kern_exit.c": "e994a3cabfc72c65e8246b5c5c9c7f91f0a4d13de87f777f95183f9f4a731dee",
    BASE / "proc-events.h": "4fc2f0387b14cc77e13e2b93ba102981db4b132958e8f4002bdcba8ebea855e4",
    BASE / "link.filelist": "c23053fa8fd1066a7a83cfc1fe3250b4b0d473dcaae1a37109bc6cd435cf511c",
    BASE / "libAppleKeyStoreState.a": "a7fa01136b803512f1c4d46f175cfe2a9cb7205b8db651d909180134c39e21e2",
    R1 / "kern_exit.o": "6c600bf11581e30fa63f5f8a462d5959ecb96823e49b7b5fb4e1337b0b827746",
}
BASE_MEMBERS = {
    "unixnu.toml": "f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578",
    "Payloads/kernel.macho": BASE_KERNEL,
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2",
}
FD_SHA = "e524988b8a05f15847ffc991170de8a5e0ead607400421e0835084497a71bf1e"
DTB_SHA = "42d36a005024e1a7c55cb5da077a13bb17e9fb9a79dc9dfac8a61cf1e182f698"


def sha(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def need(ok, text):
    if not ok:
        raise SystemExit("GATE FAILED: " + text)


def replace_once(text, old, new):
    need(text.count(old) == 1, "source anchor count for " + repr(old))
    return text.replace(old, new)


def load_base():
    spec = importlib.util.spec_from_file_location("restore_recipe", BASE_RECIPE)
    module = importlib.util.module_from_spec(spec)
    saved = sys.argv
    sys.argv = [str(BASE_RECIPE), str(OUT)]
    try:
        spec.loader.exec_module(module)
    finally:
        sys.argv = saved
    module.COMMANDS = "commands-pass2.json" if PASS2 else "commands.json"
    module.records = {}
    need(module.OUT == OUT, "base recipe output path")
    return module


def fixture(base):
    env = {**os.environ, "PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}
    for key in ("CC", "CXX", "CFLAGS", "LDFLAGS", "CCC_OVERRIDE_OPTIONS",
                "CROSS_CLANG", "CROSS_EXTRA_FLAGS", "XNU_TOOLCHAIN_BIN"):
        env.pop(key, None)
    base.run("compile-test-ustack", [
        "/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-pthread",
        "-I", HERE, HERE / "test-ustack.c", "-o", OUT / "test-ustack",
    ], env=env)
    base.run("test-ustack", [OUT / "test-ustack"], env=env)


def stage():
    for path, expected in INPUTS.items():
        need(sha(path) == expected, "input drift: " + str(path))
    original = (BASE / "kern_exit.c").read_text()
    text = replace_once(
        original, "void\nproc_prepareexit(proc_t p, int rv, boolean_t perf_notify)\n",
        '#include "ustack.inc"\n\nvoid\n'
        "proc_prepareexit(proc_t p, int rv, boolean_t perf_notify)\n",
    )
    output = ('\t\tprintf("enuma-exit: pid=%d st=%d sig=%d comm=%s\\n",\n'
              '\t\t    proc_getpid(p), status, sig, event.name[0] ? event.name : "-");\n')
    text = replace_once(text, output, output + "\t\tenuma_ustack_observe(p, rv, event.name);\n")
    (OUT / "kern_exit.c").write_text(text)
    shutil.copyfile(BASE / "proc-events.h", OUT / "proc-events.h")
    shutil.copyfile(HERE / "ustack.inc", OUT / "ustack.inc")
    diff = difflib.unified_diff(
        original.splitlines(keepends=True), text.splitlines(keepends=True),
        fromfile="baseline/kern_exit.c", tofile="candidate/kern_exit.c",
    )
    (OUT / "kern_exit.diff").write_text("".join(diff))


def compile_and_link(base, env):
    r1 = json.loads((R1 / "commands.json").read_text())
    step = r1["compile-kern_exit.o"]
    argv = list(step["argv"])
    for old, new in ((R1 / "kern_exit.c", OUT / "kern_exit.c"),
                     (R1 / "kern_exit.o", OUT / "kern_exit.o")):
        need(argv.count(str(old)) == 1, "compile argument: " + str(old))
        argv[argv.index(str(old))] = str(new)
    base.run("compile-kern_exit.o", argv, cwd=step["cwd"], env=env)
    os.utime(OUT / "kern_exit.o", (EPOCH, EPOCH))

    files = (BASE / "link.filelist").read_text()
    old, new = str(R1 / "kern_exit.o"), str(OUT / "kern_exit.o")
    need(files.count(old) == 1, "baseline kern_exit object entry")
    (OUT / "link.filelist").write_text(files.replace(old, new))
    commands = json.loads((BASE / "commands.json").read_text())
    for path in (OUT / "native.macho", OUT / "prelink.macho", OUT / "native-link.map"):
        if path.exists():
            path.unlink()
    step = commands["link"]
    argv = list(step["argv"])
    for old, new in ((BASE / "link.filelist", OUT / "link.filelist"),
                     (BASE / "native.macho", OUT / "native.macho")):
        need(argv.count(str(old)) == 1, "link argument: " + str(old))
        argv[argv.index(str(old))] = str(new)
    old_map = "-Wl,-map," + str(BASE / "native-link.map")
    need(argv.count(old_map) == 1, "link map argument")
    argv[argv.index(old_map)] = "-Wl,-map," + str(OUT / "native-link.map")
    need(sum(str(BASE / "libAppleKeyStoreState.a") in arg for arg in argv) == 1,
         "baseline keystore archive")
    base.run("link", argv, cwd=step["cwd"], env=env)
    step = commands["prelink"]
    argv = list(step["argv"])
    for old, new in ((BASE / "native.macho", OUT / "native.macho"),
                     (BASE / "prelink.macho", OUT / "prelink.macho")):
        need(argv.count(str(old)) == 1, "prelink argument: " + str(old))
        argv[argv.index(str(old))] = str(new)
    base.run("prelink", argv, cwd=step["cwd"], env=env)


def member_hashes(base, image, label):
    names = base.members(image)
    need(len(names) == 5 and len(set(names)) == 5, label + " member list")
    result = {}
    for line in names:
        member = line[len(MEMBER):]
        stem = member.replace("/", "_")
        result[member] = sha(base.extract("read-" + label + "-" + stem, image, member,
                                          OUT / "tmp" / (label + "-" + stem)))
    return result


def pack(base, env):
    _, ref_header, ref_kernel, ram_start, ramdisk = base.extract_boot(BASE / "boot.img")
    image = OUT / "payload.img"
    image.write_bytes(ramdisk)
    before = member_hashes(base, image, "before")
    need(before == BASE_MEMBERS, "baseline member hashes")
    staged = OUT / "staged-kernel.macho"
    shutil.copyfile(OUT / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    base.run("write-kernel", ["env", "MTOOLS_SKIP_CHECK=1", "TZ=UTC", "mcopy", "-o", "-m",
                              "-i", image, staged, MEMBER + "Payloads/kernel.macho"], env=env)
    after = member_hashes(base, image, "after")
    changed = sorted(name for name in before if before[name] != after[name])
    need(changed == ["Payloads/kernel.macho"], "unexpected changed members: " + repr(changed))
    need(after["Payloads/kernel.macho"] == sha(OUT / "prelink.macho"), "kernel member hash")

    fd = DEV.parent / "uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
    dtb = Path("/root/enuma-step10/inputs/enuma.dtb")
    need(sha(fd) == FD_SHA and sha(dtb) == DTB_SHA, "FD or DTB drift")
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
    if boot.exists():
        boot.unlink()
    bootimg.build(ctx, DEV.parent / "uefi-enuma", fd, dtb, image, boot)
    report = json.loads((OUT / "boot.json").read_text())
    ref = json.loads((BASE / "boot.json").read_text())
    for key in ("fd_sha256", "dtb_sha256", "kernel_sha256", "ramdisk_bytes",
                "header_version", "kernel_address", "tags_address", "shim_bytes"):
        need(report[key] == ref[key], "boot report field changed: " + key)
    need(report["image_sha256"] == sha(boot), "boot report image hash")
    need(boot.stat().st_size == (BASE / "boot.img").stat().st_size, "boot size")
    need(boot.stat().st_size < BUDGET, "boot slot budget")
    new_data, header, kernel, new_start, new_ramdisk = base.extract_boot(boot)
    base_data = (BASE / "boot.img").read_bytes()
    need(header == ref_header and kernel == ref_kernel and new_start == ram_start,
         "boot header or shim drift")
    need(new_ramdisk == image.read_bytes(), "boot ramdisk mismatch")
    base_view, new_view = bytearray(base_data), bytearray(new_data)
    for view in (base_view, new_view):
        del view[ram_start:ram_start + ref_header["ramdisk_size"]]
        del view[576:608]
    need(base_view == new_view, "non-ramdisk bytes changed outside header id")
    boot_payload = OUT / "boot-ramdisk.img"
    boot_payload.write_bytes(new_ramdisk)
    embedded = base.extract("read-boot-kernel", boot_payload, "Payloads/kernel.macho",
                            OUT / "embedded-kernel.macho")
    need(sha(embedded) == sha(OUT / "prelink.macho"), "boot kernel readback")
    need(member_hashes(base, boot_payload, "boot") == after, "boot member readback")
    return {
        "boot": {"bytes": boot.stat().st_size, "sha256": sha(boot),
                 "slot_bytes": BUDGET, "remaining": BUDGET - boot.stat().st_size},
        "kernel": {"bytes": embedded.stat().st_size, "sha256": sha(embedded),
                   "native_sha256": sha(OUT / "native.macho")},
        "object_sha256": sha(OUT / "kern_exit.o"),
        "payload_sha256": sha(image),
        "members_before": before, "members_after": after,
        "changed_members": changed,
        "boot_header_fields_equal": True, "non_ramdisk_equal_except_header_id": True,
    }


def instructions(base, env, image, symbol):
    text = base.run("disasm-" + symbol.lstrip("_"),
                    ["llvm-objdump", "-d", "--disassemble-symbols=" + symbol, image], env=env)
    return text


def calls(text, symbol):
    return len(re.findall(r"\b(?:bl|b)\s+[^\n]*<" + re.escape(symbol) + r">", text))


def checks(base, env):
    image = OUT / "embedded-kernel.macho"
    for path in (OUT / "native.macho", image):
        text = base.run("undefined-" + path.stem, ["llvm-nm", "-u", path], env=env)
        need(not text.strip(), "undefined symbols: " + path.name)
    prepare = instructions(base, env, image, "_proc_prepareexit")
    probe = instructions(base, env, image, "_enuma_ustack_observe")
    recorder = instructions(base, env, image, "_enuma_bp_record_exit")
    for name, count in (("_enuma_bp_capture_exit", 1), ("_enuma_bp_record_exit", 1),
                        ("_enuma_ustack_observe", 1), ("_backtrace_user", 1)):
        need(calls(prepare, name) == count, "proc_prepareexit -> " + name)
    for name, count in (("_current_proc", 1), ("_backtrace_user", 1),
                        ("_printf", 1), ("_lck_spin_lock", 0), ("_lck_spin_unlock", 0)):
        need(calls(probe, name) == count, "ustack probe -> " + name)
    need(calls(recorder, "_lck_spin_lock") == 1 and
         calls(recorder, "_lck_spin_unlock") == 1, "recorder spin-lock edges")
    need(prepare.index("<_enuma_bp_record_exit>") < prepare.index("<_enuma_ustack_observe>"),
         "probe runs before recorder returns")
    atomic = re.search(r"\b(?:ldxr|ldaxr|swp|swpa|swpal)\b", probe)
    need(atomic is not None and atomic.start() < probe.index("<_backtrace_user>"),
         "atomic one-shot instruction before backtrace")
    need("enuma-ustack: n=%u" in base.run("kernel-strings",
         ["strings", "-a", image], env=env), "ustack format missing")
    return {"probe_backtrace_call_sites": 1, "existing_prepareexit_backtrace_call_sites": 1,
            "probe_printf_call_sites": 1, "atomic_before_probe_backtrace": True,
            "recorder_lock_unlock": "1/1", "probe_spin_lock_calls": 0,
            "undefined_native_and_boot_kernel": 0}


def build():
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "tmp").mkdir(exist_ok=True)
    base = load_base()
    stage()
    fixture(base)
    env = base.linux_env()
    compile_and_link(base, env)
    result = pack(base, env)
    result["kernel_checks"] = checks(base, env)
    result["status"] = "self-checked"
    result["device_tested"] = False
    (OUT / "manifest.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


def main():
    if PASS2:
        need((OUT / "pass1.json").is_file(), "pass1.json required for --pass2")
        first = json.loads((OUT / "pass1.json").read_text())
        second = build()
        need(first == second, "same-path rebuild mismatch")
        (OUT / "reproduce.json").write_text(json.dumps(
            {"status": "self-checked", "same_path": True, "identical": True,
             "pass1": first, "pass2": second}, indent=2) + "\n")
        print(json.dumps({"identical": True, "boot": second["boot"],
                          "kernel": second["kernel"]}, indent=2))
    else:
        need(not (OUT / "boot.img").exists(), "output already built")
        result = build()
        (OUT / "pass1.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
