#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Replay r13, replacing only the early panel unit and the frozen ShengUfs member."""
import argparse
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tomllib
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parents[1]
BASE = DEVICE.parents[1] / "UniXNU"
R13 = DEVICE / "out/bootprogress-live-wait-lsd-r13"
R64 = DEVICE / "out/ufs-sm8250-ustack-20261124-r64"
PROBE = HERE.parent / "ufs-media-identity-20261129"


def need(ok, why):
    if not ok:
        raise ValueError(why)


def insert(text, seam, delta):
    need(text.count(seam) == 1, "source seam: " + seam.strip())
    # Keep subsequent source line IDs from the pinned snapshot.
    line = 1 + text[:text.index(seam) + len(seam)].count("\n")
    return text.replace(seam, seam + delta + f"#line {line}\n", 1)


def probe_source(text):
    # Only metadata publication; do not patch the reviewed command helper.
    edits = (
        ('#include "MediaProbeEntry.h"\n', '''#include "media-state.h"
extern "C" { struct enuma_media_snapshot enuma_media_id_state = {}; }
'''),
        ('    IOLog ("ENUMA_MEDIA_ID TERMINAL denied argument conflict\\n");\n',
         '    enuma_media_publish (&enuma_media_id_state, ENUMA_MEDIA_DENIED, 0, 0, 0, nullptr);\n'),
        ('    IOLog ("ENUMA_MEDIA_ID TERMINAL denied platform\\n");\n',
         '    enuma_media_publish (&enuma_media_id_state, ENUMA_MEDIA_DENIED, 0, 0, 0, nullptr);\n'),
        ('    native_ufs_root_failure = "media ID warm host unavailable";\n', '''
    const auto phase = gRootDiagnostic.result == static_cast<uint32_t> (kIOReturnTimeout) ? ENUMA_MEDIA_TIMEOUT :
        gHost.poisoned ? ENUMA_MEDIA_POISON : ENUMA_MEDIA_DENIED;
    enuma_media_publish (&enuma_media_id_state, phase, 0, 0, 0, nullptr);
'''),
    )
    # The 67a5b57 transform already restores baseline line numbers. Each
    # addition lives inside its guarded diagnostic code, never the r64 path.
    for seam, delta in edits:
        need(text.count(seam) == 1, "probe source seam: " + seam.strip())
        text = text.replace(seam, seam + delta, 1)
    return text


def probe_target(text):
    text = insert(text, '    native_ufs_root_failure = "media ID probe refused";\n', '''
    const auto phase = status == kIOReturnTimeout ? ENUMA_MEDIA_TIMEOUT :
        gHost.poisoned ? ENUMA_MEDIA_POISON : ENUMA_MEDIA_DENIED;
    enuma_media_publish (&enuma_media_id_state, phase, 0, 0, 0, nullptr);
''')
    return insert(text, '  native_ufs_root_failure = "media ID probe completed; no root";\n', '''
  enuma_media_publish (&enuma_media_id_state, ENUMA_MEDIA_COMPLETE, identity.manufacturerId,
                       identity.serialLength - 2, identity.specVersion, identity.mediaIDHash);
''')


def build(out, compare, extend=None, maint=None):
    need(out.parent == DEVICE / "out" and not out.exists(), "fresh device out/ child required")
    media = runpy.run_path(str(PROBE / "build.py"))
    r = runpy.run_path(str(DEVICE / "scripts/rebuild-sheng-ufs-r64.py"))
    p = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))["R"]
    digest, pin = r["digest"], r["require_hash"]
    need(subprocess.check_output(["git", "-C", BASE, "rev-parse", "HEAD"],
                                 text=True).strip() == media["PIN"], "UniXNU pin")
    frozen = DEVICE / r["SNAPSHOT"]
    load = lambda f: json.loads(f.read_text())
    pins, cc = load(frozen / "input-pins.json"), load(frozen / "compile-command.json")
    r["validate_inputs"](frozen, pins)
    prior, cmd = load(R13 / "manifest.json"), load(R13 / "commands.json")
    pin(R13 / "boot.img", "b1296b5cd59019dbec3a1cb2fff2278660d51c825b3b2742be12d3fff3fe84ce")
    pin(R13 / "payload.img", prior["payload_sha256"])
    pin(R64 / "objects/libShengUfs.a", pins["expected_archive_sha256"])
    # R13 retains the same r64 archive, but not r64's video object/link plan.
    files = (R13 / "link.filelist").read_text().splitlines()
    link = cmd["link"]
    inputs = {Path(x) for x in files}
    inputs.update(Path(x) for a in link["argv"] if (x := a.rsplit(",", 1)[-1]).startswith("/")
                  and x.endswith((".a", ".o", ".exp", ".plist")))
    prelink = cmd["prelink"]
    inputs.add(Path(prelink["argv"][prelink["argv"].index("--prelinked") + 1]))
    inputs.update(R13 / n for n in ("commands.json", "boot-kernel.bin", "video_console.c",
                                    "renderer.inc", "live-banner.inc", "refresh.inc", "boot-panel.h"))
    receipt = p["snapshot"](sorted(inputs))
    out.mkdir()
    (out / "logs").mkdir()
    (out / "tmp").mkdir()
    source = out / "Source"
    shutil.copytree(frozen / "Source", source)
    for name in ("RootMediaIdentity.h", "MediaProbeEntry.h"):
        shutil.copyfile(PROBE / name, source / "headers" / name)
    shutil.copyfile(HERE / "media-state.h", source / "headers/media-state.h")
    (source / "headers/MediaProbeTarget.inc").write_text(probe_target((PROBE / "MediaProbeTarget.inc").read_text()))
    path = source / "native/NativeUfs.cpp"
    original = path.read_text()
    modified = probe_source(media["stage"](original))
    if extend is not None:
        modified = extend(source, modified)
    path.write_text(modified)
    for name in ("video_console.c", "renderer.inc"):
        shutil.copyfile(R13 / name, out / name)
    shutil.copyfile(HERE / "media-panel.inc", out / "media-panel.inc")
    shutil.copyfile(HERE / "media-state.h", out / "media-state.h")
    banner = (R13 / "live-banner.inc").read_text()
    panel = insert(banner, '#include "boot-panel.h"\n', '#include "media-panel.inc"\n')
    panel = insert(panel, "\tpanel_bb_reports(page);\n", "\tenuma_media_panel_sample(page);\n")
    if maint is not None:
        panel = maint["stage_panel"](out, panel)
    (out / "live-banner.inc").write_text(panel)
    for name, before, after in (("NativeUfs.cpp", original, modified), ("live-banner.inc", banner, panel)):
        (out / (name + ".diff")).write_text("".join(difflib.unified_diff(
            before.splitlines(True), after.splitlines(True), "baseline/" + name, "media-panel/" + name)))
    sys.path.insert(0, str(BASE / "scripts"))
    from unixnu import payload
    from unixnu.kernel import linux_env
    env = {**r["clean_environment"](), **linux_env(SimpleNamespace(tree=Path(link["cwd"]).parents[3])),
           "TMPDIR": str(out / "tmp"), "TZ": "UTC", "MTOOLS_SKIP_CHECK": "1", "PYTHONDONTWRITEBYTECODE": "1"}
    commands = {}

    def call(tag, args, cwd=out):
        args = list(map(str, args))
        run_env = env
        if tag.startswith(("compile-test-", "test-", "compile-media-fixture")):
            run_env = {**r["clean_environment"](), "PATH": "/usr/bin:/bin", "TMPDIR": str(out / "tmp")}
        proc = subprocess.run(args, cwd=cwd, env=run_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / "logs" / (tag + ".log")).write_bytes(proc.stdout)
        commands[tag] = {"argv": args, "cwd": str(cwd), "exit": proc.returncode}
        (out / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        text = proc.stdout.decode(errors="replace")
        need(proc.returncode == 0, f"{tag}: " + next((s for s in text.splitlines() if "error:" in s), text[:300]))
        print(tag, flush=True)
        return text

    def replay(tag, changes, cwd=None, extra=(), first=()):
        original_cmd = cmd[tag]
        def replace(a):
            if a in changes:
                return changes[a]
            prefix, sep, tail = a.rpartition(",")
            return prefix + sep + changes[tail] if sep and tail in changes else a
        executable, *argv = original_cmd["argv"]
        return call(tag, [executable, *first, *(replace(a) for a in argv), *extra],
                    cwd if cwd is not None else original_cmd["cwd"])

    for test in ("test-live", "test-live-copy", "test-live-trace", "test-wait-chain"):
        replay("compile-" + test, {str(R13 / test): str(out / test)}, cwd=out)
        call(test, [out / test])
    ref_dir = DEVICE / "out/bootprogress-display-events-20261126-r4/reference"
    call("compile-media-fixture", ["/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-function", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
        "-I", HERE, "-I", R13, "-I", ref_dir, "-I", HERE.parent / "bootprogress-20261125",
        HERE / "test-media-panel.c", "-o", out / "test-media-panel"])
    call("test-media-fixture", [out / "test-media-panel"])
    if maint is not None:
        call("compile-test-maint", ["/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
             "-Wno-unused-function", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
             "-I", out, "-I", R13, "-I", ref_dir, "-I", HERE.parent / "bootprogress-20261125",
             maint["HERE"] / "test-maint-panel.c", "-o", out / "test-maint"])
        call("test-maint", [out / "test-maint"])
    for name, options in (("disabled", []), ("NativeUfs", ["-D" + media["MARKER"] + "=1"])):
        args = r["compiler_command"](cc, pins, source, out / (name + ".o"), out / (name + ".d"))
        call("compile-" + name, args + options, cc["cwd"])
    r64_o = R64 / "objects/NativeUfs.o"
    pin(r64_o, pins["expected_object_sha256"])
    def insns(tag, path):
        return call(tag, ["llvm-objdump", "-dr", path]).splitlines()[3:]
    need(insns("r64-insns", r64_o) == insns("disabled-insns", out / "disabled.o"), "macro-off instructions")
    ar = pins["tools"]["ar"]["path"]
    archive = out / "libShengUfs.a"
    call("archive", [ar, "rcsD", archive, out / "NativeUfs.o"])
    need(call("archive-members", [ar, "t", archive]).splitlines() == ["NativeUfs.o"], "archive members")
    replay("compile-video_console.o", {str(R13 / n): str(out / n) for n in ("video_console.c", "video_console.o")},
           first=("-iquote", R13), extra=(f"-ffile-prefix-map={out}=.",))
    for file in (archive, out / "video_console.o"):
        os.utime(file, (payload.EPOCH, payload.EPOCH))
    need(files.count(str(R13 / "video_console.o")) == 1, "r13 video owner")
    (out / "link.filelist").write_text("".join(
        (str(out / "video_console.o") if s == str(R13 / "video_console.o") else s) + "\n" for s in files))
    changes = {str(R13 / n): str(out / n) for n in ("native.macho", "prelink.macho", "native-link.map", "link.filelist")}
    changes[str(R13) + "/"] = str(out) + "/"
    changes[str(R64 / "objects/libShengUfs.a")] = str(archive)
    need(sum(a.endswith(str(R64 / "objects/libShengUfs.a")) for a in link["argv"]) == 1, "r13 UFS owner")
    replay("link", changes)
    replay("prelink", changes, cwd=out)
    link_map = (out / "native-link.map").read_text(errors="replace")
    ufs_index, = re.findall(r"(?m)^\[\s*(\d+)\]\s+" + re.escape(str(archive)) + r"\(NativeUfs\.o\)\s*$", link_map)
    for sym in ("_enuma_media_id_state", *("_native_ufs_store_" + n for n in ("mode", "open", "read", "write", "sync", "gpt_check"))):
        owner, = re.findall(r"(?m)^\S+\s+\S+\s+\[\s*(\d+)\]\s+" + sym + r"\s*$", link_map)
        need(owner == ufs_index, "unexpected symbol owner: " + sym)
    if maint is not None:
        maint["check_owners"](link_map, ufs_index)
    for file in ("native.macho", "prelink.macho"):
        full = out / file
        need(not call("undefined-" + file, ["llvm-nm", "-u", full]).strip(), "undefined symbols: " + file)
        symbols = call("symbols-" + file, ["llvm-nm", full])
        def find(suffix):
            peers = [line.split()[-1] for line in symbols.splitlines() if line.endswith(suffix)]
            need(len(peers) == 1, f"{file}: missing or duplicate {suffix}")
            return peers[0]
        root = find("NativeUfs9startRootEP9IOService")
        done = find("enumaMediaIdentityTerminalEv")
        query = find("hostReadIdentityDescriptorEhhPhmPj")
        refresh, paint, live = map(find, (" _enuma_bp_refresh", " _enuma_media_panel_sample", " _enuma_live_refresh"))
        evidence = tuple(find(s) for s in (
            "enumaStoreEvidenceERKNS_16UfsMediaIdentityE",
            "collectStoreEvidenceERNS_15EvidenceCaptureERNS_10RootLayoutEPhRA2_A48_hRNS_12EvidenceSeedE",
            "findRootLayoutEPNS_10RootLayoutEPPKcPNS_15EvidenceCaptureE",
            "evidenceReadEPNS_15EvidenceCaptureENS_12EvidenceReadEyjPh", "hostRead4kEhyjPv",
            "hostScsiDirEhPKhjjjjPj",
        )) if extend is not None else ()
        maintenance = tuple(find(s) for s in maint["SYMBOLS"]) if maint is not None else ()
        dis = call("calls-" + file, ["llvm-objdump", "-d", "--disassemble-symbols=" +
            ",".join((root, done, query, refresh, paint, live, *evidence, *maintenance)), full])
        labels = re.split(r"(?m)^[0-9a-f]+ <([^>]+)>:\n", dis)
        sections = dict(zip(labels[1::2], labels[2::2], strict=True))
        def edges(a, b):
            return len(re.findall(r"\b(?:bl|b)\b[^\n]*<" + re.escape(b) + r">", sections[a]))
        need(edges(root, done) == 1 and edges(done, query) == 2, "media transport call edges")
        need(edges(refresh, paint) == 1 and edges(live, paint) == 0, "MEDIA line escaped early sampler")
        need(not re.search(r"\b(?:bl|b)\b[^\n]*<[^>\n]*(?:hostWrite4k|hostSyncCache|findRootLayout|hostStoreOpen|hostQueryRead|hostWarmBringUp)", sections[done]),
             "terminal transport escaped")
        if evidence:
            collect, reads, layout, capture, read4k, scsi = evidence
            need(edges(done, collect) == 1 and edges(collect, reads) == 1 and
                 edges(root, collect) == edges(root, reads) == 0, "maintenance branch isolation")
            # The null-capture branch tail-calls the same reader; each branch reads once.
            need(edges(root, layout) == edges(reads, layout) == 1 and edges(capture, read4k) == 2 and
                 edges(layout, capture) == 3 and edges(layout, read4k) == 0 and
                 edges(root, read4k) == edges(root, scsi) == edges(capture, scsi) == 0,
                 "normal root UFS command edges")
            need(edges(reads, scsi) == 1 and edges(reads, read4k) == 2,
                 "maintenance capacity and backup GPT command edges")
            for sym in (collect, reads):
                need(not re.search(r"\b(?:bl|b)\b[^\n]*<[^>\n]*(?:hostWrite4k|hostSyncCache|hostStoreOpen|registerService|hostWarmBringUp)", sections[sym]),
                     "maintenance write/publication edge")
        if maint is not None:
            maint["check_edges"](root, done, refresh, live, maintenance, sections, edges)
    image = out / "payload.img"
    shutil.copyfile(R13 / "payload.img", image)
    old_toml = p["read_member"](image, "unixnu.toml").decode()
    old_args = next(e["args"] for e in tomllib.loads(old_toml)["entry"] if e["id"] == "xnu")
    tokens = old_args.split()
    need(old_toml.count(old_args) == 1 and tokens.count("boot-progress=2") == 1 and
         tokens.count("native-ufs-root=1") == 1 and
         not any(t.startswith(("native-ufs-probe", "enuma-media-id", "sheng-data-persist")) for t in tokens),
         "r13 package arguments")
    args = old_args + " enuma-media-id=1" + (maint.get("EXTRA_ARGS", "") if maint else "")
    (out / "unixnu.toml").write_text(old_toml.replace(old_args, args))
    shutil.copyfile(out / "prelink.macho", out / "kernel.macho")
    for file, member in (("kernel.macho", "Payloads/kernel.macho"), ("unixnu.toml", "unixnu.toml")):
        target = out / file
        os.utime(target, (payload.EPOCH, payload.EPOCH))
        call("fat-" + file, ["mcopy", "-o", "-m", "-i", image, target, "::/EFI/UniXNU/" + member])
    need(p["fat_tree"](image) == p["fat_tree"](R13 / "payload.img"), "FAT members")
    members = {m: hashlib.sha256(p["read_member"](image, m)).hexdigest() for m in prior["members_after"]}
    need({m for m in members if members[m] != prior["members_after"][m]} ==
         {"Payloads/kernel.macho", "unixnu.toml"}, "FAT content delta")
    need(members["Payloads/kernel.macho"] == digest(out / "prelink.macho") and
         members["unixnu.toml"] == digest(out / "unixnu.toml"), "FAT readback")
    replay("bootimg", {str(R13 / n): str(out / n) for n in ("payload.img", "boot.img")}, cwd=out)
    with (R13 / "boot.img").open("rb") as f, (out / "boot.img").open("rb") as g:
        data = f.read(4096)
        kernel_bytes, page = struct.unpack_from("<I", data, 8)[0], struct.unpack_from("<I", data, 36)[0]
        offset = page + ((kernel_bytes + page - 1) // page) * page
        f.seek(0)
        before, after = f.read(offset), g.read(offset)
        need(before[:576] == after[:576] and before[608:] == after[608:], "boot header/shim drift")
        need(hashlib.file_digest(g, "sha256").hexdigest() == digest(image), "embedded FAT")
    size = (out / "boot.img").stat().st_size
    need(size == (R13 / "boot.img").stat().st_size < 201326592, "boot size")
    need(p["snapshot"](sorted(inputs)) == receipt, "r13 link inputs changed")
    names = ("NativeUfs.o", "libShengUfs.a", "video_console.o", "native.macho", "prelink.macho", "payload.img", "boot.img")
    result = dict(hashes={n: digest(out / n) for n in names}, args=args, bytes=size, members=members)
    if maint is not None:
        maint["check_baseline"](result)
    if compare is not None:
        need(result == load(compare / "result.json"), "cross-directory pass2 differs")
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    arg = argparse.ArgumentParser(description=__doc__)
    arg.add_argument("out", type=Path)
    arg.add_argument("--pass2", type=Path, metavar="PASS1")
    options = arg.parse_args()
    build(options.out.resolve(), options.pass2)
