#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Persist the one-shot AKS probe result as a diagnostic-page fixed row.

Baseline: out/keystore-restore-20261127-r1/boot.img, which already links the
XNU_ENUMA_KEYSTORE=1 bsd_init.o. This recipe changes observation only:

  * package/EnumaKeyStoreProbe.cpp publishes reg/published/matched/meta-class/
    aksid into the single-writer struct in package/EnumaAksReport.h instead of
    printing four one-shot enuma-aks lines;
  * video_console.o renders main[21] from that struct, above the crash panel
    rows 22-29 (main[21] and main[30] were never written);
  * kern_exec.o stops the periodic enuma-ctl/enuma-att/enuma-ipc prints at the
    same production point as the reviewed probe v4.

Registration/start/match/identity order and conditions, boot arguments, ADT,
trustcache, the Data seed, the display implementation and the crash probe are
unchanged. Only Payloads/kernel.macho is replaced in the boot image.

Run under WSL root:
  python3.11 -B candidates/keystore-panel-20261127/build.py OUT
  python3.11 -B candidates/keystore-panel-20261127/build.py OUT --pass2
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

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
PASS2 = "--pass2" in sys.argv
OUT = (Path(ARGS[0]).resolve() if ARGS
       else DEV / "out/keystore-panel-20261127-r1")

BASE = DEV / "out/keystore-restore-20261127-r1"
BASE_RECIPE = DEV / "candidates/keystore-restore-20261127"
R1 = DEV / "out/crash-observe-20261127-r1"
DC = DEV / "out/bootprogress-display-chain-20261126-r2"
R64 = DEV / "out/ufs-sm8250-ustack-20261124-r64"
P4 = DEV / "candidates/crash-observe-probe4-20261127"

BASE_BOOT = "1390197051b08b42473d8751cbb9ae245e448323aa1ff311faa43a987a4dd97c"
BASE_NATIVE = "e0199331b9d43c33cf357d7ee4c93644a317f748254aa8d656b81c4cf29572e8"
BASE_KERNEL = "648227f98f336f4dca73526ea47c94ad7e27c0a72d05071e07ea06ba428d771f"
BASE_PAYLOAD = "eaf8095e80c8828b46cfd623886c69d29e663b06f688a8c052642bfdb500fc1d"
BASE_BSD_INIT = "510a83801821da31b6684465ae44bc301820b574cc075345646351728b67efc4"
FD_SHA = "e524988b8a05f15847ffc991170de8a5e0ead607400421e0835084497a71bf1e"
DTB_SHA = "42d36a005024e1a7c55cb5da077a13bb17e9fb9a79dc9dfac8a61cf1e182f698"
BASE_MEMBERS = {
    "unixnu.toml": "f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578",
    "Payloads/kernel.macho": BASE_KERNEL,
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2",
}
SEED_SHA = BASE_MEMBERS["Payloads/scratch-data.img"]

# Objects that the baseline kernel links; only the three below are rebuilt.
R1_OBJECTS = {
    "video_console.o": "a25159a7a68a2ac61412f643815cde07ab974f4920af4312b0e2d0c51b02635e",
    "kern_exec.o": "e57c7fa2c56c68e4236a8d9484ba76ad564fee412a5e6f09e2238f8b39c150c2",
    "kern_exit.o": "6c600bf11581e30fa63f5f8a462d5959ecb96823e49b7b5fb4e1337b0b827746",
}
# Text inputs staged in out/crash-observe-20261127-r1; all must match what
# produced the baseline kernel objects before the two candidate files replace
# sample.inc and EnumaBbScan.inc.
R1_STAGED = {
    "display-events.h": "e8d01c28a9860d27143451cdac8597aad676d33b8c9f32ecc25639670a41851f",
    "open.h": "27d71a1c8a43f2903e43439c003ad631cb32d32dc37d0c93b24b0b90338693c7",
    "page.inc": "bcd53cf4e79dd27fd478a510fc66cc2e9c74c7c1a53ebd0fc8bec8c0c5f4ae55",
    "record.inc": "1bf3397a961d81627d0d4496a2e2707a42b0c0390c16fccaaa2b925a72474d3d",
    "run-state-page.inc": "593b76471d5fd9eb472a84f5f1d94dbc8f42f8e2734c55cd2b1e270ad49148e2",
    "run-state-result.h": "1c8a576c661b9b9591e992320e04caab16215a01224b8fc05cf199627bb87212",
    "run-state.inc": "ee433cb7df6a171dde5387af4b74ab6af6209ce54800c9173e049e2959da0aff",
    "EnumaBbScan.inc": "6b16c62594ead0290dd1819ac7f7780a4dbc2bfcd80108ddfc0556e198093ebe",
    "EnumaBootProgress2.inc": "665f4e9b910a4fc2ac2324a9460ad59008fa3a78feb57e5d6faa81ae3148d2d2",
    "EnumaProcExecReport.inc": "f16f584ca8e3e1ff8f75985411db06abb99ae279ff4099a8680403df5f3815ee",
    "display-page.inc": "e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774",
    "kern_exec.c": "2fef02c0dd2629119d9767537d73017087ac9d83c4005607e3b933b86826e34c",
    "kern_exit.c": "e994a3cabfc72c65e8246b5c5c9c7f91f0a4d13de87f777f95183f9f4a731dee",
    "page.h": "d7201acc2329721eb7cd2f67e4b08ab1a3b107b62239f59990ac3846c68071e6",
    "proc-events.h": "4fc2f0387b14cc77e13e2b93ba102981db4b132958e8f4002bdcba8ebea855e4",
    "proc-page.inc": "ddf776936a8c013f1d1ecc577c712ce598eaea62e099133d3d5eef6cfe226c6f",
    "proc-recorder.inc": "b5158184464827603d08726f11d772ae91bc5426471aaba643b3d82ee96e0a04",
    "refresh.inc": "86d9f88022ba30eb3c1fe41ce00577d741ff790bacf55f013f65a350d0bd2479",
    "renderer.inc": "4b688510bb15108460ba5c6d7a1a5bdc1d99537ff75657b40569102538766191",
    "sample.inc": "605133446a096bf9cb691870b2fa2cb5e480f531e4fc05ce111dfc7ae0e379ba",
    "video_console.c": "81b4fe597a6ac4b1ace16be18e2e3d8934882bdb8aa6578324d25f747c419dc5",
}
P4_BBSCAN = "d28bc63774557f86354c2a93ca76e3b4257fa933d1bfd72a62de17f1514f0273"
R64_PROBE_OBJ = "0536cd232556d034757777f444a0b8378e6f6a2ef5bc0bab324a63f4f0278390"
R64_LATE_OBJ = "5959cb2f2cadbe3e81177725ca886a885702c4b7cf7afaeb4e4deba2502ded4e"
R64_ARCHIVE = "dfb7eacc06c335d926e12cb68ee00ec55bd20217a3d66be45c9a84594c464149"
MEMBER = "::/EFI/UniXNU/"
EPOCH = 315532800
BUDGET = 201326592
PRINT_GROUPS = ("enuma-ctl:", "enuma-att:", "enuma-ipc:")
AKS_FORMAT = "AKS reg=%d pub=%d match=%d %s aksid=%s"
AKS_ABSENT = "AKS: not observed"

# Exact derivations; the tracked candidate files must equal these texts.
SAMPLE_ANCHOR = '#include "page.inc"\n'
SAMPLE_INCLUDE = SAMPLE_ANCHOR + '#include "EnumaAksReport.h"\n'
AKS_FUNCTION = """/* Fixed row 21, above the crash panel rows 22-29. The probe publishes once;
 * this is the only reader. observed == 0 means the probe never ran. */
static void
panel_aks_report(struct panel_page *page)
{
\tchar text[PANEL_COLS];
\tif (!__atomic_load_n(&enuma_aks_report.observed, __ATOMIC_ACQUIRE)) {
\t\tpanel_line(&page->main[21], "AKS: not observed", PANEL_GREY, 0);
\t\treturn;
\t}
\tsnprintf(text, sizeof(text), "AKS reg=%d pub=%d match=%d %s aksid=%s",
\t    (int)enuma_aks_report.reg, (int)enuma_aks_report.published,
\t    (int)enuma_aks_report.matched, enuma_aks_report.klass,
\t    enuma_aks_report.id);
\tpanel_line(&page->main[21], text, PANEL_WHITE, 0);
}

"""
LOAD_ANCHOR = "#define PANEL_LOAD(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)\n"
CRASH_CALL = "\tpanel_crash_events(page, proc_available ? &proc_events : NULL);\n"
DROPPED_CALLS = """\tprintf("enuma-bb: end\\n");
\tenuma_ctl_dump();
\tenuma_att_dump();
\tenuma_ipc_dump();
"""
REPLACEMENT = """\tprintf("enuma-bb: end\\n");
\t/* Probe v4: the periodic enuma-ctl/enuma-att/enuma-ipc print groups are
\t * deliberately not produced here. Their record functions keep updating
\t * the same counters; only this reporter's console output stops. */
"""

records = {}
COMMANDS = "commands-pass2.json" if PASS2 else "commands.json"


def digest(path):
    return hashlib.file_digest(Path(path).open("rb"), "sha256").hexdigest()


def need(ok, message):
    if not ok:
        raise SystemExit("GATE FAILED: " + message)


def load_base():
    spec = importlib.util.spec_from_file_location("keystore_restore", BASE_RECIPE / "build.py")
    base = importlib.util.module_from_spec(spec)
    saved = sys.argv
    sys.argv = [str(BASE_RECIPE / "build.py"), str(OUT)]
    try:
        spec.loader.exec_module(base)
    finally:
        sys.argv = saved
    need(base.OUT == OUT, "base recipe resolved another output directory")
    base.PASS2 = PASS2
    base.COMMANDS = COMMANDS
    base.records = records
    return base


def expected_sample(sample_text):
    need(sample_text.count(SAMPLE_ANCHOR) == 1, "r1 sample.inc include anchor")
    need(sample_text.count(LOAD_ANCHOR) == 1, "r1 sample.inc PANEL_LOAD anchor")
    need(sample_text.count(CRASH_CALL) == 1, "r1 sample.inc crash-call anchor")
    text = sample_text.replace(SAMPLE_ANCHOR, SAMPLE_INCLUDE)
    text = text.replace(LOAD_ANCHOR, AKS_FUNCTION + LOAD_ANCHOR)
    return text.replace(CRASH_CALL, CRASH_CALL + "\tpanel_aks_report(page);\n")


def expected_bbs(text):
    need(text.count(DROPPED_CALLS) == 1, "display-chain r2 EnumaBbScan.inc drift")
    return text.replace(DROPPED_CALLS, REPLACEMENT)


# --- Mach-O helpers ---------------------------------------------------------

def section(path, segname, sectname):
    blob = Path(path).read_bytes()
    need(blob[:4] == b"\xcf\xfa\xed\xfe", f"{path}: not little-endian 64-bit Mach-O")
    ncmds = struct.unpack_from("<I", blob, 16)[0]
    off = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", blob, off)
        if cmd == 0x19:
            nsects = struct.unpack_from("<I", blob, off + 64)[0]
            soff = off + 72
            for _ in range(nsects):
                sname = blob[soff:soff + 16].rstrip(b"\0").decode()
                sseg = blob[soff + 16:soff + 32].rstrip(b"\0").decode()
                addr = struct.unpack_from("<Q", blob, soff + 32)[0]
                fsize = struct.unpack_from("<Q", blob, soff + 40)[0]
                foff = struct.unpack_from("<I", blob, soff + 48)[0]
                if sseg == segname and sname == sectname:
                    return addr, blob[foff:foff + fsize]
                soff += 80
        off += size
    raise SystemExit(f"GATE FAILED: section {segname},{sectname} not found in {path}")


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


def disasm(base, image, symbol, tag, env):
    text = base.run(tag, ["llvm-objdump", "-d", "--disassemble-symbols=" + symbol,
                          image], cwd=OUT, env=env)
    return instructions(text)


# --- gates ------------------------------------------------------------------

def gates(base):
    for path, expected in ((BASE / "boot.img", BASE_BOOT),
                           (BASE / "prelink.macho", BASE_KERNEL),
                           (BASE / "native.macho", BASE_NATIVE),
                           (BASE / "payload.img", BASE_PAYLOAD),
                           (BASE / "bsd_init.o", BASE_BSD_INIT),
                           (R64 / "objects/EnumaKeyStoreProbe.o", R64_PROBE_OBJ),
                           (R64 / "objects/NativeKeyStoreEvents.late.o", R64_LATE_OBJ),
                           (R64 / "objects/libAppleKeyStoreState.a", R64_ARCHIVE),
                           (P4 / "EnumaBbScan.inc", P4_BBSCAN)):
        need(digest(path) == expected, f"input drift: {path}")
    for path, expected in ((R1 / n, h) for n, h in R1_STAGED.items()):
        need(digest(path) == expected, f"crash-observe r1 staged source drift: {path.name}")
    for name, expected in R1_OBJECTS.items():
        need(digest(R1 / name) == expected, f"crash-observe r1 object drift: {name}")
    need(digest(DC / "EnumaBbScan.inc") == R1_STAGED["EnumaBbScan.inc"],
         "display-chain r2 EnumaBbScan.inc drift")
    ref = json.loads((BASE / "boot.json").read_text())
    need(ref["fd_sha256"] == FD_SHA and ref["dtb_sha256"] == DTB_SHA,
         "baseline boot report FD/DTB drift")
    need(ref["kernel_sha256"] == "4c7586e0346ae29aff334fc49426df923623a878a64ef0e382abf3351bce0d31",
         "baseline shim kernel hash drift")
    for key in ("ramdisk_bytes", "header_version", "kernel_address",
                "tags_address", "shim_bytes", "image_bytes"):
        need(key in ref, f"baseline boot report missing {key}")

    # Baseline kernel state relative to this candidate.
    calls = base.keystore_calls(BASE / "prelink.macho", "base", "_bsd_init")
    need(calls["keystore"] == 1, f"baseline keystore call count {calls}")
    need(calls["display_late"] == 1, f"baseline display late call count {calls}")
    lines = enuma_lines(base, BASE / "prelink.macho", "base-strings", os.environ)
    counts = string_counts(lines)
    need(counts["enuma-ctl:"] == 3 and counts["enuma-att:"] == 3 and
         counts["enuma-ipc:"] == 4, f"baseline periodic groups {counts}")
    need(counts_cstring(BASE / "prelink.macho", AKS_FORMAT) == 0,
         "AKS fixed-row format already in baseline")
    need(counts_cstring_prefix(BASE / "prelink.macho", "enuma-aks:") == 4,
         "baseline one-shot AKS lines missing")
    return ref


def string_counts(lines):
    counts = {}
    for prefix in PRINT_GROUPS:
        counts[prefix] = sum(line.startswith(prefix) for line in lines)
    return counts


def enuma_lines(base, image, tag, env):
    text = base.run(tag, ["llvm-objdump", "--macho", "-s",
                          "--section=__TEXT,__cstring", image], cwd=OUT, env=env)
    table = {}
    for line in text.splitlines():
        m = re.match(r"^([0-9a-f]{6,16})\s{2,}(.*)$", line)
        if m:
            table[int(m.group(1), 16)] = m.group(2).rstrip()
    return [s for s in table.values() if s.startswith("enuma-")]


def counts_cstring(image, text):
    _, data = section(image, "__TEXT", "__cstring")
    return data.count(text.encode() + b"\0")


def counts_cstring_prefix(image, text):
    _, data = section(image, "__TEXT", "__cstring")
    needle = text.encode()
    count = 0
    index = data.find(needle)
    while index >= 0:
        if index == 0 or data[index - 1] == 0:
            count += 1
        index = data.find(needle, index + 1)
    return count


# --- staging ----------------------------------------------------------------

def stage(base):
    for name in R1_STAGED:
        shutil.copyfile(R1 / name, OUT / name)
    expected = expected_sample((R1 / "sample.inc").read_text())
    actual = (HERE / "sample.inc").read_text()
    need(actual == expected, "candidate sample.inc differs from the derived text")
    (OUT / "sample.inc").write_text(actual)
    bbs = (HERE / "EnumaBbScan.inc").read_text()
    need(bbs == expected_bbs((DC / "EnumaBbScan.inc").read_text()),
         "candidate EnumaBbScan.inc differs from the derived text")
    need(digest(HERE / "EnumaBbScan.inc") == P4_BBSCAN, "candidate EnumaBbScan.inc drift")
    shutil.copyfile(HERE / "EnumaBbScan.inc", OUT / "EnumaBbScan.inc")
    shutil.copyfile(DEV / "package/EnumaAksReport.h", OUT / "EnumaAksReport.h")
    for name, expected_sha in R1_STAGED.items():
        if name in ("sample.inc", "EnumaBbScan.inc"):
            continue
        need(digest(OUT / name) == expected_sha, f"staged source drift: {name}")
    for name in ("page.h", "refresh.inc", "renderer.inc", "display-page.inc",
                 "proc-page.inc"):
        need(digest(OUT / name) == R1_STAGED[name], f"page geometry source drift: {name}")


def compile_objects(base, env):
    r1_cmds = json.loads((R1 / "commands.json").read_text())
    for unit, tag in (("video_console.o", "compile-video_console.o"),
                      ("kern_exec.o", "compile-kern_exec.o")):
        argv = base.substitute(r1_cmds[tag]["argv"], R1, OUT)
        need(str(OUT / unit.replace(".o", ".c")) in argv, f"{unit} source not in argv")
        need(str(OUT / unit) in argv, f"{unit} output not in argv")
        base.run(tag, argv, cwd=r1_cmds[tag]["cwd"], env=env)
        os.utime(OUT / unit, (EPOCH, EPOCH))

    r64_cmds = json.loads((R64 / "commands.json").read_text())
    step = r64_cmds["compile-EnumaUfsOwnerQuery.o"]
    argv = list(step["argv"])
    argv[2] = str(DEV / "package/EnumaKeyStoreProbe.cpp")
    argv[4] = str(OUT / "EnumaKeyStoreProbe.o")
    base.run("compile-EnumaKeyStoreProbe.o", argv, cwd=step["cwd"], env=env)
    os.utime(OUT / "EnumaKeyStoreProbe.o", (EPOCH, EPOCH))


def build_archive(base, env):
    archive = OUT / "libAppleKeyStoreState.a"
    if archive.exists():
        archive.unlink()
    base.run("archive-libAppleKeyStoreState.a",
             ["llvm-ar", "rcsD", archive,
              R64 / "objects/NativeKeyStoreEvents.late.o",
              OUT / "EnumaKeyStoreProbe.o"], cwd=OUT, env=env)


def link_and_prelink(base, env):
    shutil.copyfile(BASE / "bsd_init.o", OUT / "bsd_init.o")
    os.utime(OUT / "bsd_init.o", (EPOCH, EPOCH))
    files = (BASE / "link.filelist").read_text()
    swaps = {
        str(BASE / "bsd_init.o"): str(OUT / "bsd_init.o"),
        str(R1 / "video_console.o"): str(OUT / "video_console.o"),
        str(R1 / "kern_exec.o"): str(OUT / "kern_exec.o"),
    }
    for before, after in swaps.items():
        need(files.count(before) == 1, f"baseline filelist entry missing: {before}")
        files = files.replace(before, after)
    (OUT / "link.filelist").write_text(files)

    base_cmds = json.loads((BASE / "commands.json").read_text())
    for path in (OUT / "native.macho", OUT / "prelink.macho", OUT / "native-link.map"):
        if path.exists():
            path.unlink()
    argv = base.substitute(base_cmds["link"]["argv"], BASE, OUT)
    need(str(OUT / "link.filelist") in argv, "filelist not in link argv")
    old_archive = str(R64 / "objects/libAppleKeyStoreState.a")
    need(sum(old_archive in a for a in argv) == 1, "baseline keystore archive not in link")
    argv = [a.replace(old_archive, str(OUT / "libAppleKeyStoreState.a")) for a in argv]
    base.run("link", argv, cwd=base_cmds["link"]["cwd"], env=env)

    argv = base.substitute(base_cmds["prelink"]["argv"], BASE, OUT)
    need(str(OUT / "native.macho") in argv and str(OUT / "prelink.macho") in argv,
         "prelink paths not in argv")
    base.run("prelink", argv, cwd=base_cmds["prelink"]["cwd"], env=env)


def kernel_checks(base, env):
    prelink = OUT / "prelink.macho"
    native = OUT / "native.macho"
    undefined_native = base.run("undefined-native", ["llvm-nm", "-u", native],
                                cwd=OUT, env=env).strip()
    undefined_prelink = base.run("undefined-prelink", ["llvm-nm", "-u", prelink],
                                 cwd=OUT, env=env).strip()
    need(not undefined_native and not undefined_prelink, "undefined symbols present")

    calls = base.keystore_calls(prelink, "new", "_bsd_init")
    need(calls["keystore"] == 1, f"_bsd_init keystore call count {calls}")
    need(calls["display_late"] == 1, f"_bsd_init display late call count {calls}")
    autocalls = base.keystore_calls(prelink, "new", "_bsd_autoconf")
    need(autocalls["keystore"] == 1, f"_bsd_autoconf keystore call count {autocalls}")

    reporter = disasm(base, prelink, "_enuma_fb_dump", "disasm-enuma_fb_dump", env)
    dump_calls = {name: len(calls_to(reporter, name))
                  for name in ("_enuma_ctl_dump", "_enuma_att_dump", "_enuma_ipc_dump")}
    need(all(v == 0 for v in dump_calls.values()), f"periodic dump calls remain: {dump_calls}")
    kept = {name: len(calls_to(reporter, name))
            for name in ("_enuma_matchcnt_dump", "_enuma_fixup_report",
                         "_enuma_ps_dump", "_enuma_ex_dump", "_enuma_bp_run_once")}
    need(all(v == 1 for v in kept.values()), f"one-time reporter call changed: {kept}")

    lines = enuma_lines(base, prelink, "new-strings", env)
    counts = string_counts(lines)
    need(all(counts[p] == 0 for p in PRINT_GROUPS), f"periodic print group remains: {counts}")
    whole = base.run("new-strings-all", ["strings", "-a", prelink], cwd=OUT, env=env)
    for prefix in PRINT_GROUPS:
        need(not any(line.startswith(prefix) for line in whole.splitlines()),
             f"whole-kernel strings still contain {prefix}")
    need(counts_cstring(prelink, "enuma-aks:") == 0, "one-shot AKS printf still in kernel")

    aks_target, aks_present, aks_hits, aks_symbols = resolve_string(
        base, prelink, AKS_FORMAT, "aks-format", env)
    absent_target, absent_present, absent_hits, absent_symbols = resolve_string(
        base, prelink, AKS_ABSENT, "aks-absent", env)
    need(aks_target and absent_target, "AKS fixed-row strings missing or duplicated")
    need(aks_hits == 1 and aks_symbols == ["_enuma_bp_refresh"],
         f"AKS format references {aks_symbols}")
    need(absent_hits == 1 and absent_symbols == ["_enuma_bp_refresh"],
         f"AKS not-observed references {absent_symbols}")
    _, probe_strings = section(OUT / "EnumaKeyStoreProbe.o", "__TEXT", "__cstring")
    need(AKS_FORMAT.encode() + b"\0" not in probe_strings,
         "probe object references the panel format")

    symbols = base.symbols(prelink, "new-symbols")
    base_symbols = base.symbols(BASE / "prelink.macho", "base-symbols")
    for symbol in ("_enuma_aks_report", "_enuma_keystore_probe", "_native_aks_device_id"):
        need(symbols.get(symbol) not in (None, "U"), f"{symbol} not defined")
    external = {name for name, kind in symbols.items() if kind.isupper()}
    base_external = {name for name, kind in base_symbols.items() if kind.isupper()}
    need(external - base_external == {"_enuma_aks_report"},
         f"new external symbols: {sorted(external - base_external)}")
    need(base_external - external == set(),
         f"removed external symbols: {sorted(base_external - external)}")

    # Crash panel rows 22-29 and its capture edges stay as in the baseline.
    for caller, callee, count in (
            ("_proc_prepareexit", "_enuma_bp_capture_exit", 1),
            ("_proc_prepareexit", "_enuma_bp_record_exit", 1),
            ("_enuma_bp_capture_exit", "_current_proc", 1),
            ("_enuma_bp_capture_exit", "_current_thread", 1),
            ("_enuma_bp_capture_exit", "_find_user_regs", 1),
            ("_enuma_bp_record_exit", "_lck_spin_lock", 1),
            ("_enuma_bp_record_exit", "_lck_spin_unlock", 1),
            ("_enuma_bp_proc_snapshot", "_lck_spin_try_lock", 1)):
        insns = disasm(base, prelink, caller, "edge-" + caller + "-" + callee, env)
        found = len(calls_to(insns, callee))
        need(found == count, f"{caller} -> {callee}: expected {count}, found {found}")

    refresh = disasm(base, prelink, "_enuma_bp_refresh", "disasm-enuma_bp_refresh", env)
    entry_lines = [i for i in range(len(refresh))
                   if refresh[i][1] == "bl" and "_enuma_bp_entry_line" in refresh[i][2]]
    need(len(entry_lines) == 7, f"panel entry_line call sites: {len(entry_lines)}")
    new_table = cstring_table(base, prelink, env)
    names = []
    pairs = dict(resolved(refresh))
    for call in entry_lines[:4]:
        name = None
        for j in range(call - 1, max(call - 12, -1), -1):
            if j in pairs:
                name = new_table.get(pairs[j])
                break
        need(name is not None, f"unresolved panel row name before {refresh[call][0]}")
        names.append(name)
    need(names == ["mobileactivationd", "launchd", "backboardd", "SpringBoard"],
         f"crash panel fixed row names changed: {names}")

    checks = {
        "undefined_native": undefined_native,
        "undefined_prelink": undefined_prelink,
        "bsd_init_keystore_calls": calls["keystore"],
        "bsd_init_display_late_calls": calls["display_late"],
        "bsd_autoconf_keystore_calls": autocalls["keystore"],
        "reporter_dump_calls": dump_calls,
        "reporter_kept_calls": kept,
        "periodic_string_counts": counts,
        "one_shot_aks_strings": counts_cstring(prelink, "enuma-aks:"),
        "aks_format_string_occurrences": aks_present,
        "aks_format_references": aks_hits,
        "aks_format_reference_symbols": aks_symbols,
        "aks_absent_string_occurrences": absent_present,
        "aks_absent_references": absent_hits,
        "aks_absent_reference_symbols": absent_symbols,
        "new_external_symbols": ["_enuma_aks_report"],
        "crash_edges": "1/1 each as in baseline",
        "panel_entry_line_sites": len(entry_lines),
        "panel_fixed_row_names": names,
    }
    (OUT / "kernel-check.json").write_text(json.dumps(checks, indent=2) + "\n")
    return checks


def cstring_table(base, image, env):
    text = base.run("cstring-table-" + Path(image).stem,
                    ["llvm-objdump", "--macho", "-s",
                     "--section=__TEXT,__cstring", image], cwd=OUT, env=env)
    table = {}
    for line in text.splitlines():
        m = re.match(r"^([0-9a-f]{6,16})\s{2,}(.*)$", line)
        if m:
            table[int(m.group(1), 16)] = m.group(2).rstrip()
    return table


def resolve_string(base, image, text, label, env):
    addr, data = section(image, "__TEXT", "__cstring")
    needle = text.encode() + b"\0"
    occurrences = data.count(needle)
    if occurrences != 1:
        return None, occurrences, 0, []
    target = addr + data.index(needle)
    names = base.run("symbols-for-refs-" + label, ["llvm-nm", image], cwd=OUT, env=env).splitlines()
    candidates = []
    for line in names:
        parts = line.split()
        if len(parts) == 3 and re.search(r"refresh|panel|_enuma_bp_start", parts[2]):
            candidates.append(parts[2])
    hits = 0
    hit_symbols = []
    for symbol in candidates:
        insns = disasm(base, image, symbol, "refs-" + label + "-" + symbol.lstrip("_"), env)
        found = sum(1 for _, value in resolved(insns) if value == target)
        if found:
            hits += found
            hit_symbols.append(symbol)
    return target, occurrences, hits, hit_symbols


# --- boot image -------------------------------------------------------------

def pack(base, ref, checks, env):
    image = OUT / "payload.img"
    _, _, _, _, base_ramdisk = base.extract_boot(BASE / "boot.img")
    image.write_bytes(base_ramdisk)
    before = base.members(image)
    need(len(before) == 5 and len(set(before)) == 5, "baseline member list")
    before_hashes = {}
    for line in before:
        member = line[len(MEMBER):]
        dst = OUT / "tmp" / ("before-" + member.replace("/", "_"))
        before_hashes[member] = digest(base.extract(
            "read-before-" + Path(dst).stem.split("-", 1)[-1], image, member, dst))
    need(before_hashes == BASE_MEMBERS, f"baseline member drift: {before_hashes}")

    staged = OUT / "staged-kernel.macho"
    shutil.copyfile(OUT / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    base.run("write-kernel", ["env", "MTOOLS_SKIP_CHECK=1", "TZ=UTC", "mcopy", "-o", "-m",
                              "-i", image, staged, MEMBER + "Payloads/kernel.macho"], env=env)
    after_hashes = {}
    for line in base.members(image):
        member = line[len(MEMBER):]
        dst = OUT / "tmp" / ("after-" + member.replace("/", "_"))
        after_hashes[member] = digest(base.extract(
            "read-after-" + Path(dst).stem.split("-", 1)[-1], image, member, dst))
    changed = sorted(m for m in before_hashes if before_hashes[m] != after_hashes[m])
    need(changed == ["Payloads/kernel.macho"], f"members changed: {changed}")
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
    need(report["image_sha256"] == digest(boot), "image_sha256 mismatch")
    need(report["image_bytes"] == boot.stat().st_size, "image_bytes mismatch")
    need(boot.stat().st_size == (BASE / "boot.img").stat().st_size, "boot size changed")
    need(boot.stat().st_size < BUDGET, "boot_b budget exceeded")

    base_data, base_header, base_kernel, ram_start, base_ramdisk = base.extract_boot(BASE / "boot.img")
    new_data, new_header, new_kernel, _, new_ramdisk = base.extract_boot(boot)
    need(new_header == base_header, "boot header fields changed")
    need(new_kernel == base_kernel, "boot kernel shim field changed")
    need(new_ramdisk == image.read_bytes(), "boot ramdisk differs from payload.img")
    need(digest(boot) != BASE_BOOT, "boot image identical to baseline")
    base_view, new_view = bytearray(base_data), bytearray(new_data)
    for view in (base_view, new_view):
        view[ram_start:ram_start + base_header["ramdisk_size"]] = b""
        view[576:608] = b""
    need(bytes(base_view) == bytes(new_view),
         "non-ramdisk boot bytes changed outside header id")

    embedded = base.extract("read-embedded-kernel", image, "Payloads/kernel.macho",
                            OUT / "embedded-kernel.macho")
    need(digest(embedded) == digest(OUT / "prelink.macho"), "embedded kernel readback differs")
    embedded_seed = base.extract("read-embedded-seed", image, "Payloads/scratch-data.img",
                                 OUT / "embedded-seed.img")
    need(digest(embedded_seed) == SEED_SHA, "embedded seed readback differs")

    manifest = {
        "status": "self-checked",
        "candidate": str(OUT.relative_to(DEV.parent)),
        "baseline": {
            "boot_img": str((BASE / "boot.img").relative_to(DEV.parent)),
            "boot_sha256": BASE_BOOT,
            "kernel_sha256": BASE_KERNEL,
            "seed_sha256": SEED_SHA,
        },
        "changes": [
            {"file": "package/EnumaKeyStoreProbe.cpp",
             "sha256": digest(DEV / "package/EnumaKeyStoreProbe.cpp"),
             "effect": "publish reg/published/matched/meta-class/aksid; drop four one-shot printfs"},
            {"file": "package/EnumaAksReport.h",
             "sha256": digest(DEV / "package/EnumaAksReport.h"),
             "effect": "single-writer report struct, C/C++ ABI"},
            {"file": "candidates/keystore-panel-20261127/sample.inc",
             "sha256": digest(HERE / "sample.inc"),
             "effect": "diagnostic page fixed row main[21]; rows 22-29 and page geometry unchanged"},
            {"file": "candidates/keystore-panel-20261127/EnumaBbScan.inc",
             "sha256": digest(HERE / "EnumaBbScan.inc"),
             "effect": "probe v4: no periodic enuma-ctl/enuma-att/enuma-ipc calls"},
        ],
        "boot": {
            "path": str(boot.relative_to(DEV.parent)),
            "bytes": boot.stat().st_size,
            "sha256": digest(boot),
            "boot_partition_bytes": BUDGET,
            "remaining": BUDGET - boot.stat().st_size,
            "boot_report": report,
        },
        "kernel": {
            "member_sha256": digest(OUT / "prelink.macho"),
            "member_bytes": (OUT / "prelink.macho").stat().st_size,
            "native_sha256": digest(OUT / "native.macho"),
            "boot_header_kernel_sha256": report["kernel_sha256"],
        },
        "objects": {
            "kern_exec.o": digest(OUT / "kern_exec.o"),
            "video_console.o": digest(OUT / "video_console.o"),
            "EnumaKeyStoreProbe.o": digest(OUT / "EnumaKeyStoreProbe.o"),
            "bsd_init.o": digest(OUT / "bsd_init.o"),
            "libAppleKeyStoreState.a": digest(OUT / "libAppleKeyStoreState.a"),
        },
        "payload": {"bytes": image.stat().st_size, "sha256": digest(image)},
        "members_before": before_hashes,
        "members_after": after_hashes,
        "changed_members": changed,
        "kernel_checks": checks,
        "non_ramdisk_boot_bytes_identical_except_header_id": True,
        "device_tested": False,
    }
    (OUT / "keystore-panel-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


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
        need(first["objects"] == result["objects"], "recompiled objects not reproducible")
        reproduce = {"status": "self-checked", "same_path": True,
                     "identical": True, "pass1": first, "pass2": result}
        (OUT / "reproduce.json").write_text(json.dumps(reproduce, indent=2) + "\n")
        print(json.dumps({"reproducible": True,
                          "boot_sha256": result["boot"]["sha256"],
                          "kernel_sha256": result["kernel"]["member_sha256"]}, indent=2))
        return
    need(not (OUT / "boot.img").exists(), "output already built")
    result = build()
    pass1 = {"boot": result["boot"], "kernel": result["kernel"],
             "payload": result["payload"], "objects": result["objects"]}
    (OUT / "pass1.json").write_text(json.dumps(pass1, indent=2) + "\n")
    print(json.dumps({"boot": result["boot"], "kernel": result["kernel"],
                      "changed_members": result["changed_members"]}, indent=2))


def build():
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "tmp").mkdir(exist_ok=True)
    base = load_base()
    ref = gates(base)
    stage(base)
    env = base.linux_env()
    env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]
    compile_objects(base, env)
    build_archive(base, env)
    link_and_prelink(base, env)
    checks = kernel_checks(base, env)
    return pack(base, ref, checks, env)


if __name__ == "__main__":
    main()
