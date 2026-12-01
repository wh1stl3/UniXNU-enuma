#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the crash-observation kernel from the display-chain r2 objects.

Host-only. The recipe does not rebuild unrelated kernel TUs: it recompiles
kern_exec.o, kern_exit.o and video_console.o with the recorded display-chain
r2 / proc-events r5 commands, relinks with the display-chain r2 file list and
prelinks with the recorded arguments. The boot image keeps the
seedfix-systemgroup r2 Payloads/scratch-data.img and all non-kernel members.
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
OUT = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else DEV / "out/crash-observe-20261127-r1"

DC = DEV / "out/bootprogress-display-chain-20261126-r2"
R5 = DEV / "out/bootprogress-proc-events-20261126-r5"
R4 = DEV / "out/bootprogress-proc-events-20261126-r4"
SEEDFIX = DEV / "out/seedfix-systemgroup-20261127-r2"
R1 = DEV / "out/seedfix-systemgroup-20261127-r1"
R6_SRC = DEV / "candidates/bootprogress-20261125"
RUNSTATE = DEV / "candidates/bootprogress-run-state-20261126"
LEGACY = DEV / "candidates/bootprogress-legacy-open-20261126"
DISPLAY_EVENTS = DEV / "out/bootprogress-display-events-20261126-r4"

DC_BOOT = "6533f27e784037cd479d905dff5d732ad01e0398770b90a7ecf59006fe3533af"
DC_PRELINK = "bc6d2d39d5bd119c5cc89623260a8f774c64251d1ab4fdb05daca0f9b5bc9d0f"
DC_EXEC_OBJ = "98b876338fb510aa45f2f36d88953863fc986c50b652062453e540cc1dd416fe"
DC_VC_OBJ = "474cbf09d70a2404f88f4f573f92627c8132c8077523f45961366d745e622218"
R5_EXIT_OBJ = "db64be8feb6c92fd69a5e51d4e6d6a077eedf502ee6626eaf4c2e43213fec0d8"
SEEDFIX_BOOT = "e3f86704b44e2d451f4a0912bcf78593091505212870bb31064929980f3812bc"
SEEDFIX_PAYLOAD = "1b09a23f69a6f5eb92106c2a5f4b7400c07cef93fd5e62e5fab3ddbdc68da30e"
SEEDFIX_SEED = "5df2cc5ee9a1bf01f67a12864bf30793d85917b527c7bd31ad96f22a76fe756a"
R1_SEED = "bba9e4f55aec68bc22a102d69011d5d11cd5c8009ce71034537cfefae3910008"
EXPECTED_MEMBERS_R2 = {
    "unixnu.toml": "f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578",
    "Payloads/kernel.macho": DC_PRELINK,
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": SEEDFIX_SEED,
}
BASE_INPUTS = {
    DC / "boot.img": DC_BOOT,
    DC / "prelink.macho": DC_PRELINK,
    DC / "kern_exec.o": DC_EXEC_OBJ,
    DC / "video_console.o": DC_VC_OBJ,
    R5 / "kern_exit.o": R5_EXIT_OBJ,
    SEEDFIX / "boot.img": SEEDFIX_BOOT,
    SEEDFIX / "payload.img": SEEDFIX_PAYLOAD,
}
MEMBER = "::/EFI/UniXNU/"
EPOCH = 315532800
BUDGET = 201326592
records = {}


def sha(path):
    return hashlib.file_digest(Path(path).open("rb"), "sha256").hexdigest()


def need(ok, message):
    if not ok:
        raise SystemExit("GATE FAILED: " + message)


def run(tag, argv, cwd=None, env=None):
    argv = [str(a) for a in argv]
    proc = subprocess.run(argv, cwd=str(cwd or OUT), env=env or os.environ,
                          text=True, capture_output=True)
    (OUT / (tag + ".log")).write_text(proc.stdout + proc.stderr)
    records[tag] = {"argv": argv, "cwd": str(cwd or OUT), "exit": proc.returncode}
    (OUT / "commands.json").write_text(json.dumps(records, indent=2) + "\n")
    need(proc.returncode == 0,
         f"{tag} exit {proc.returncode}: {proc.stdout[-500:]!r} {proc.stderr[-500:]!r}")
    return proc.stdout


def replace_once(text, before, after, label):
    need(text.count(before) == 1, f"expected one {label} anchor, got {text.count(before)}")
    return text.replace(before, after)


def copy(src, dst):
    shutil.copyfile(src, dst)
    return dst


def substitute_argv(argv, old_out, new_out):
    text = [str(a) for a in argv]
    out = []
    for arg in text:
        arg = arg.replace(str(old_out), str(new_out))
        out.append(arg)
    return out


def members(image):
    text = run("members-" + Path(image).stem, ["mdir", "-b", "-s", "-i", image, MEMBER],
               env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})
    return [line for line in text.splitlines()
            if line.startswith(MEMBER) and not line.endswith("/")]


def extract(image, member, dst):
    if dst.exists():
        dst.unlink()
    run("read-" + dst.name, ["mcopy", "-o", "-i", image, MEMBER + member, dst],
        env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})
    return dst


def generate_sources(out):
    # The display-chain r2 kern_exec.c already contains every earlier hook.
    exec_src = (DC / "kern_exec.c").read_text()
    exec_src = replace_once(
        exec_src,
        """\tobs->reached = true;
\tobs->proc_slot = enuma_bp_classify(p->p_comm);
\tif (obs->proc_slot) {
\t\tstruct proc_ident id = proc_ident(p);
\t\tobs->proc_identity = (struct enuma_bp_identity){id.p_uniqueid, id.p_pid, id.p_idversion};
\t\tif (obs->proc_slot == ENUMA_BP_BACKBOARDD || obs->proc_slot == ENUMA_BP_SPRINGBOARD)
\t\t\tobs->initial_tid = thread_tid(imgp->ip_new_thread);
\t}
\tif (!os_atomic_load(&enuma_ex_report_done, acquire)) {
\t\tchar comm[17];
\t\tint pid = proc_getpid(p);
\t\tstrlcpy(comm, p->p_comm, sizeof(comm));
\t\tprintf("enuma-exec: pid=%d comm=%s\\n", pid, comm);
\t}
""",
        """\tobs->reached = true;
\tenuma_bp_capture_exec(p, &obs->proc_event);
\tobs->proc_slot = enuma_bp_classify(obs->proc_event.name);
\tif (obs->proc_slot) {
\t\tobs->proc_identity = obs->proc_event.identity;
\t\tif (obs->proc_slot == ENUMA_BP_BACKBOARDD || obs->proc_slot == ENUMA_BP_SPRINGBOARD)
\t\t\tobs->initial_tid = thread_tid(imgp->ip_new_thread);
\t}
\tif (!os_atomic_load(&enuma_ex_report_done, acquire)) {
\t\tint pid = proc_getpid(p);
\t\tprintf("enuma-exec: pid=%d comm=%s\\n", pid, obs->proc_event.name);
\t}
""", "exec capture")
    exec_src = replace_once(
        exec_src,
        """\tif (obs.proc_slot && enuma_bp_exec_observed(obs.reached, obs.failed, error,
\t    exec_done, bp_notified) && (spawn_no_exec || task_did_exec(old_task)) && !proc_is_shadow(p)) {
\t\tenuma_bp_record_exec(obs.proc_slot, obs.proc_identity, obs.initial_tid);
\t}
""",
        """\tif (obs.proc_event.valid && enuma_bp_exec_observed(obs.reached, obs.failed, error,
\t    exec_done, bp_notified) && (spawn_no_exec || task_did_exec(old_task)) && !proc_is_shadow(p)) {
\t\tenuma_bp_record_exec(&obs.proc_event, obs.proc_slot, obs.initial_tid);
\t}
""", "spawn publish")
    exec_src = replace_once(
        exec_src,
        """\tif (obs.proc_slot && enuma_bp_exec_observed(obs.reached, obs.failed, error,
\t    exec_done, bp_notified) && task_did_exec(old_task) && !proc_is_shadow(p)) {
\t\tenuma_bp_record_exec(obs.proc_slot, obs.proc_identity, obs.initial_tid);
\t}
""",
        """\tif (obs.proc_event.valid && enuma_bp_exec_observed(obs.reached, obs.failed, error,
\t    exec_done, bp_notified) && task_did_exec(old_task) && !proc_is_shadow(p)) {
\t\tenuma_bp_record_exec(&obs.proc_event, obs.proc_slot, obs.initial_tid);
\t}
""", "setexec publish")
    (out / "kern_exec.c").write_text(exec_src)

    exit_src = (R5 / "kern_exit.c").read_text()
    exit_src = replace_once(
        exit_src,
        """\tif (!proc_is_shadow(p)) {
\t\tchar comm[17];
\t\tint pid = proc_getpid(p);
\t\tint status = rv;
\t\tint sig = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
\t\tstrlcpy(comm, p->p_comm, sizeof(comm));
\t\tenum enuma_bp_proc_slot slot = enuma_bp_classify(comm);
\t\tif (slot) {
\t\t\tstruct proc_ident id = proc_ident(p);
\t\t\tstruct enuma_bp_identity who = {id.p_uniqueid, id.p_pid, id.p_idversion};
\t\t\tenuma_bp_record_exit(slot, who, rv);
\t\t}
\t\tprintf("enuma-exit: pid=%d st=%d sig=%d comm=%s\\n", pid, status, sig, comm);
\t}
""",
        """\tif (!proc_is_shadow(p)) {
\t\tint status = rv;
\t\tint sig = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
\t\tstruct enuma_bp_exit_event event;
\t\tif (enuma_bp_capture_exit(p, rv, &event)) {
\t\t\tenum enuma_bp_proc_slot slot = enuma_bp_classify(event.name);
\t\t\tenuma_bp_record_exit(&event, slot);
\t\t}
\t\tprintf("enuma-exit: pid=%d st=%d sig=%d comm=%s\\n",
\t\t    proc_getpid(p), status, sig, event.name[0] ? event.name : "-");
\t}
""", "exit hook")
    (out / "kern_exit.c").write_text(exit_src)

    report = (DC / "EnumaProcExecReport.inc").read_text()
    report = replace_once(
        report,
        """\tbool reached, failed;
\tenum enuma_bp_proc_slot proc_slot;
\tuint64_t initial_tid;
\tstruct enuma_bp_identity proc_identity;
""",
        """\tbool reached, failed;
\tenum enuma_bp_proc_slot proc_slot;
\tuint64_t initial_tid;
\tstruct enuma_bp_identity proc_identity;
\tstruct enuma_bp_exec_event proc_event;
""", "exec observation")
    (out / "EnumaProcExecReport.inc").write_text(report)
    diff = subprocess.run(["diff", "-u", str(DC / "kern_exec.c"), str(out / "kern_exec.c")],
                          text=True, capture_output=True).stdout
    diff += subprocess.run(["diff", "-u", str(R5 / "kern_exit.c"), str(out / "kern_exit.c")],
                           text=True, capture_output=True).stdout
    (out / "proc-source.diff").write_text(diff)


def compile_objects(out, env):
    dc_cmds = json.loads((DC / "commands.json").read_text())
    r5_cmds = json.loads((R5 / "commands.json").read_text())
    stale_quote = str(DEV / "out/bootprogress-display-chain-20261126-src"
                      / "candidates/bootprogress-legacy-open-20261126")

    # kern_exec.o: display-chain r2 command, source/output/out-dir substitution.
    argv = substitute_argv(dc_cmds["compile-kern_exec.o"]["argv"], DC, out)
    need(argv.count(stale_quote) == 1, "kern_exec stale include missing or duplicated")
    i = argv.index(stale_quote)
    need(i > 0 and argv[i - 1] == "-iquote", "kern_exec stale include is not -iquote")
    del argv[i - 1:i + 1]
    need(str(out / "kern_exec.c") in argv, "kern_exec source not in argv")
    run("compile-kern_exec.o", argv, cwd=dc_cmds["compile-kern_exec.o"]["cwd"], env=env)

    # kern_exit.o: r5 command; r5's source and object are the display-chain link.
    argv = substitute_argv(r5_cmds["compile-kern_exit.o"]["argv"], R4, out)
    need(str(out / "kern_exit.c") in argv, "kern_exit source not in argv")
    run("compile-kern_exit.o", argv, cwd=r5_cmds["compile-kern_exit.o"]["cwd"], env=env)

    # video_console.o: display-chain r2 command.
    argv = substitute_argv(dc_cmds["compile-video_console.o"]["argv"], DC, out)
    need(argv.count(stale_quote) == 1, "video stale include missing or duplicated")
    i = argv.index(stale_quote)
    need(i > 0 and argv[i - 1] == "-iquote", "video stale include is not -iquote")
    del argv[i - 1:i + 1]
    need(str(out / "video_console.c") in argv, "video source not in argv")
    run("compile-video_console.o", argv, cwd=dc_cmds["compile-video_console.o"]["cwd"], env=env)


def link_and_prelink(out, env):
    dc_cmds = json.loads((DC / "commands.json").read_text())
    files = (DC / "link.filelist").read_text()
    old = {
        str(DC / "video_console.o"): str(out / "video_console.o"),
        str(DC / "kern_exec.o"): str(out / "kern_exec.o"),
        str(R5 / "kern_exit.o"): str(out / "kern_exit.o"),
    }
    for before, after in old.items():
        need(files.count(before) == 1, f"filelist entry missing: {before}")
        files = files.replace(before, after)
    (out / "link.filelist").write_text(files)

    argv = substitute_argv(dc_cmds["link"]["argv"], DC, out)
    for i, arg in enumerate(argv):
        if arg == str(DC / "link.filelist"):
            argv[i] = str(out / "link.filelist")
    need(str(out / "link.filelist") in argv, "filelist not in link argv")
    need(str(out / "native.macho") in argv, "native output not in link argv")
    run("link", argv, cwd=dc_cmds["link"]["cwd"], env=env)

    argv = substitute_argv(dc_cmds["prelink"]["argv"], DC, out)
    need(str(out / "native.macho") in argv and str(out / "prelink.macho") in argv,
         "prelink paths not in argv")
    run("prelink", argv, cwd=dc_cmds["prelink"]["cwd"], env=env)

    for image in (out / "native.macho", out / "prelink.macho"):
        undef = run(image.stem + "-undefined", ["llvm-nm", "-u", image], cwd=out, env=env)
        need(not undef.strip(), f"undefined symbols in {image.name}")
    symbols = run("final-symbols", ["llvm-nm", out / "prelink.macho"], cwd=out, env=env)
    need(" _find_user_regs\n" in symbols, "find_user_regs not present")
    for symbol in ("_enuma_bp_capture_exec", "_enuma_bp_capture_exit",
                   "_enuma_bp_record_exec", "_enuma_bp_record_exit",
                   "_enuma_bp_proc_snapshot"):
        need(re.search(r"^[0-9a-fA-F]+ [^Uu] " + re.escape(symbol) + r"$", symbols, re.M),
             f"missing recorder symbol: {symbol}")
    for caller, target, count in (
            ("_proc_prepareexit", "_enuma_bp_capture_exit", 1),
            ("_proc_prepareexit", "_enuma_bp_record_exit", 1),
            ("_enuma_bp_capture_exit", "_find_user_regs", 1),
            ("_enuma_bp_capture_exit", "_current_proc", 1),
            ("_enuma_bp_record_exit", "_lck_spin_lock", 1),
            ("_enuma_bp_record_exit", "_lck_spin_unlock", 1),
            ("_enuma_bp_proc_snapshot", "_lck_spin_try_lock", 1)):
        code = run("edge-" + caller + "-" + target, ["llvm-objdump", "-d",
                   f"--disassemble-symbols={caller}", out / "prelink.macho"], cwd=out, env=env)
        found = len(re.findall(r"\b(?:bl|b)\s+[^\n]*<" + re.escape(target) + r">", code))
        need(found == count, f"{caller} -> {target}: expected {count}, found {found}")


def run_host_tests(out, env):
    # Use the system gcc/as/ld, not the cross toolchain wrappers from
    # linux_env() (their ld helper rejects gcc's --64 argument).
    host_env = {k: v for k, v in env.items()
                if k not in ("CC", "CXX", "CFLAGS", "LDFLAGS",
                             "CCC_OVERRIDE_OPTIONS", "CROSS_CLANG",
                             "CROSS_EXTRA_FLAGS", "XNU_TOOLCHAIN_BIN")}
    host_env["PATH"] = "/usr/bin:/bin"
    cc = "/usr/bin/cc"
    test = out / "test-crash"
    compile_argv = [cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
                    "-Wno-unused-function", "-pthread", "-I", out,
                    "-I", R5 / "reference", "-I", R6_SRC,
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
        "compile": {"argv": [str(a) for a in compile_argv], "exit": 0},
        "run": {"argv": [str(test)], "exit": 0,
                "log": "test-crash.log"},
    }, indent=2) + "\n")


def pack(out, env):
    ref = json.loads((SEEDFIX / "boot.json").read_text())
    image = out / "payload.img"
    image.write_bytes((SEEDFIX / "payload.img").read_bytes())
    before = members(image)
    need(len(before) == 5, "unexpected baseline member list")
    before_hashes = {}
    for line in before:
        member = line[len(MEMBER):]
        dst = out / "tmp" / ("before-" + member.replace("/", "_"))
        before_hashes[member] = sha(extract(image, member, dst))
    need(before_hashes == EXPECTED_MEMBERS_R2, f"r2 member hash drift: {before_hashes}")

    staged = out / "staged-kernel.macho"
    shutil.copyfile(out / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    run("write-kernel", ["env", "MTOOLS_SKIP_CHECK=1", "TZ=UTC", "mcopy", "-o", "-m",
                         "-i", image, staged, MEMBER + "Payloads/kernel.macho"], cwd=out, env=env)
    after = members(image)
    need(sorted(before) == sorted(after), "member list changed")
    after_hashes = {}
    for line in after:
        member = line[len(MEMBER):]
        dst = out / "tmp" / ("after-" + member.replace("/", "_"))
        after_hashes[member] = sha(extract(image, member, dst))
    changed = [m for m in before_hashes if before_hashes[m] != after_hashes[m]]
    need(changed == ["Payloads/kernel.macho"], f"unexpected members changed: {changed}")
    for member in ("unixnu.toml", "Payloads/kernel.macho.adt",
                   "Payloads/kernel.macho.trustcache", "Payloads/scratch-data.img"):
        need(after_hashes[member] == EXPECTED_MEMBERS_R2[member], f"{member} changed")
    need(after_hashes["Payloads/kernel.macho"] == sha(out / "prelink.macho"),
         "embedded kernel differs from prelink")

    import unixnu  # noqa: F401
    from unixnu import bootimg
    from unixnu.cli import parser
    from unixnu.config import Context

    spec = importlib.util.spec_from_file_location("r6", R6_SRC / "build-full.py")
    r6 = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(r6)
    tree = r6.BASE / "out/enuma/ipados-17.7.11-21H461/enuma/tree"
    env2 = {**os.environ, **r6.linux_env(SimpleNamespace(tree=tree)),
            "TMPDIR": str(out / "tmp"), "PYTHONDONTWRITEBYTECODE": "1"}
    env2["PATH"] = "/home/wh1stl3/.local/bin:" + env2["PATH"]
    old_env = dict(os.environ)
    try:
        os.environ.clear()
        os.environ.update(env2)
        ctx = Context(parser().parse_args([
            "bootimg", "-D", str(DEV / "out/ufs-sm8250-fp-20261124-r65/device"),
            "--out", str(out / "work"),
            "--config", str(DEV / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"),
            "--local-module", "soc:sm8250=" + str(DEV.parent / "UniXNU-sm8250-common"),
        ]))
        fd = DEV.parent / "uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
        dtb = Path("/root/enuma-step10/inputs/enuma.dtb")
        need(sha(fd) == ref["fd_sha256"], "FD differs from r2 boot.json")
        need(sha(dtb) == ref["dtb_sha256"], "DTB differs from r2 boot.json")
        bootimg.build(ctx, DEV.parent / "uefi-enuma", fd, dtb, image, out / "boot.img")
    finally:
        os.environ.clear()
        os.environ.update(old_env)
    report = json.loads((out / "boot.json").read_text())
    for key in ("fd_sha256", "dtb_sha256", "kernel_sha256", "ramdisk_bytes",
                "header_version", "kernel_address", "tags_address"):
        need(report[key] == ref[key], f"boot report drift: {key}")
    need((out / "boot.img").stat().st_size == (SEEDFIX / "boot.img").stat().st_size,
         "boot size changed")
    need((out / "boot.img").stat().st_size < BUDGET, "boot_b budget exceeded")

    base = (SEEDFIX / "boot.img").read_bytes()
    new = (out / "boot.img").read_bytes()
    page = struct.unpack_from("<I", base, 36)[0]
    need(page == 4096, "page size")
    kernel_size, ramdisk_size = (struct.unpack_from("<I", base, i)[0] for i in (8, 16))
    ram_start = page * (1 + (kernel_size + page - 1) // page)
    base_view, new_view = bytearray(base), bytearray(new)
    for view in (base_view, new_view):
        view[ram_start:ram_start + ramdisk_size] = b""
        view[576:608] = b""
    need(bytes(base_view) == bytes(new_view),
         "non-ramdisk boot bytes changed outside header id")
    embedded = out / "embedded-payload.img"
    embedded.write_bytes((out / "boot.img").read_bytes()[ram_start:ram_start + ramdisk_size])
    need(sha(embedded) == sha(image), "embedded payload differs from payload.img")
    extracted = extract(image, "Payloads/kernel.macho", out / "embedded-kernel.macho")
    need(sha(extracted) == sha(out / "prelink.macho"), "embedded kernel differs")

    r1_manifest = json.loads((R1 / "seedfix-manifest.json").read_text())
    r1_members = r1_manifest["members_after"]
    manifest = {
        "status": "self-checked",
        "candidate": str(out.relative_to(DEV.parent)),
        "base": {
            "boot_img": str(SEEDFIX.relative_to(DEV.parent)),
            "boot_sha256": SEEDFIX_BOOT,
            "payload_sha256": SEEDFIX_PAYLOAD,
            "seed_sha256": SEEDFIX_SEED,
            "display_chain_boot": DC_BOOT,
            "display_chain_prelink": DC_PRELINK,
        },
        "boot": {
            "path": str((out / "boot.img").relative_to(DEV.parent)),
            "bytes": (out / "boot.img").stat().st_size,
            "sha256": sha(out / "boot.img"),
            "boot_partition_bytes": BUDGET,
            "remaining": BUDGET - (out / "boot.img").stat().st_size,
            "boot_report": report,
        },
        "kernel": {
            "prelink_bytes": (out / "prelink.macho").stat().st_size,
            "prelink_sha256": sha(out / "prelink.macho"),
            "member_sha256": sha(out / "prelink.macho"),
            "boot_header_kernel_sha256": report["kernel_sha256"],
        },
        "payload": {
            "path": str((out / "payload.img").relative_to(DEV.parent)),
            "bytes": (out / "payload.img").stat().st_size,
            "sha256": sha(out / "payload.img"),
        },
        "members_before": before_hashes,
        "members_after": after_hashes,
        "changed_members": changed,
        "relative_r2": {
            "members": {"before": EXPECTED_MEMBERS_R2, "after": after_hashes},
            "changed_members": ["Payloads/kernel.macho"],
        },
        "relative_r1": {
            "members": {"before": r1_members, "after": after_hashes},
            "changed_members": sorted(
                m for m in after_hashes if after_hashes[m] != r1_members.get(m)),
            "seed": {"r1": R1_SEED, "new": SEEDFIX_SEED},
            "kernel": {"r1": DC_PRELINK, "new": sha(out / "prelink.macho")},
            "note": "r1 -> candidate changes both the Data seed and the kernel observation code",
        },
        "device_tested": False,
    }
    (out / "crash-observe-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps({k: manifest[k] for k in ("boot", "members_after")}, indent=2))


def main():
    if "--tests-only" in sys.argv:
        need(OUT.is_dir(), "output directory required")
        run_host_tests(OUT, {**os.environ, "PATH": "/home/wh1stl3/.local/bin:" + os.environ["PATH"]})
        return
    OUT.mkdir(parents=True, exist_ok=True)
    need(not (OUT / "boot.img").exists(), "output already built")
    for path, digest in BASE_INPUTS.items():
        need(path.is_file(), f"missing base input: {path}")
        need(sha(path) == digest, f"base input drift: {path}")
    need(sha(R1 / "boot.img") == "7ba51e3e6973f159cb0212f9a37e5a2635a646ae2e38cce47332b9fe2ca3485c",
         "r1 boot drift")
    (OUT / "tmp").mkdir(exist_ok=True)

    for name in ("page.h", "display-page.inc", "renderer.inc", "refresh.inc",
                 "sample.inc", "kern_exec.c", "video_console.c", "EnumaBbScan.inc",
                 "EnumaBootProgress2.inc", "EnumaProcExecReport.inc",
                 "proc-events.h", "proc-recorder.inc", "proc-page.inc"):
        src = HERE / name if (HERE / name).is_file() else DC / name
        if name == "refresh.inc":
            src = R5 / name
        copy(src, OUT / name)
    for name in ("run-state-page.inc", "run-state-result.h", "run-state.inc"):
        copy(RUNSTATE / name, OUT / name)
    for name in ("page.inc", "open.h", "record.inc"):
        copy(LEGACY / name, OUT / name)
    copy(DISPLAY_EVENTS / "display-events.h", OUT / "display-events.h")
    copy(R5 / "kern_exit.c", OUT / "kern_exit.c")

    generate_sources(OUT)
    shutil.copyfile(DC / "page.h", OUT / "page.h")
    shutil.copyfile(DC / "display-page.inc", OUT / "display-page.inc")
    shutil.copyfile(DC / "renderer.inc", OUT / "renderer.inc")
    shutil.copyfile(R5 / "refresh.inc", OUT / "refresh.inc")

    spec = importlib.util.spec_from_file_location("r6", R6_SRC / "build-full.py")
    r6 = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(r6)
    tree = r6.BASE / "out/enuma/ipados-17.7.11-21H461/enuma/tree"
    env = {**os.environ, **r6.linux_env(SimpleNamespace(tree=tree)),
           "TMPDIR": str(OUT / "tmp"), "PYTHONDONTWRITEBYTECODE": "1"}
    env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]
    compile_objects(OUT, env)
    link_and_prelink(OUT, env)
    run_host_tests(OUT, env)
    pack(OUT, env)


if __name__ == "__main__":
    main()
