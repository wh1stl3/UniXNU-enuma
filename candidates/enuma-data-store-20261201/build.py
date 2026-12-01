#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the default-off enuma Data store candidate from the frozen r64 inputs."""
import argparse
import difflib
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parents[1]
BASE = DEVICE.parents[1] / "UniXNU"
R64 = DEVICE / "out/ufs-sm8250-ustack-20261124-r64"
PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
OLD = "        true, true, false,\n"
OLD_COMMENT = """      // Pending geometry is never bound (storeBound=false): no owner-authenticated statement
      // of the write-addressing geometry exists in this chain, so mode-2 store open stays
      // fail-closed ("store geometry not owner-bound") until a real binding is added.
"""
NEW_COMMENT = """      // RootLayout validates the primary GPT before this point; this is not owner placement authentication.
      // A candidate build may opt into the existing store window after signed root verification.
      // The default build retains its fail-closed storeBound value.
"""
NEW = """#if XNU_ENUMA_DATA_STORE
#line 2971
        true, true, true,
#else
#line 2971
        true, true, false,
#endif
#line 2972
"""


def stage(text):
    field = "  bool storeBound;     // the write-addressing geometry is bound to an owner-authenticated statement\n"
    if text.count(OLD) != 1 or text.count(OLD_COMMENT) != 1 or text.count(field) != 1:
        raise ValueError("r64 storeBound initializer seam differs")
    return (text.replace(field, "  bool storeBound;     // the write-addressing geometry is admitted for store writes\n", 1)
            .replace(OLD_COMMENT, NEW_COMMENT, 1).replace(OLD, NEW, 1))


def need(condition, message):
    if not condition:
        raise ValueError(message)


def build(out, enabled, first):
    need(out.parent == DEVICE / "out" and not out.exists(), "fresh device out/ child required")
    need(subprocess.check_output(["git", "-C", str(BASE), "rev-parse", "HEAD"],
                                 text=True).strip() == PIN, "UniXNU pin mismatch")
    r = runpy.run_path(str(DEVICE / "scripts/rebuild-sheng-ufs-r64.py"))
    helpers = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))["R"]
    frozen = DEVICE / r["SNAPSHOT"]
    load = lambda p: json.loads(p.read_text())
    pins, cc = load(frozen / "input-pins.json"), load(frozen / "compile-command.json")
    r["validate_inputs"](frozen, pins)
    prior, records = load(R64 / "candidate-manifest.json"), load(R64 / "commands.json")
    for name in ("boot.img", "payload.img"):
        r["require_hash"](R64 / name, prior["after"][name])
    old_archive = R64 / "objects/libShengUfs.a"
    old_object = R64 / "objects/NativeUfs.o"
    r["require_hash"](old_archive, pins["expected_archive_sha256"])
    r["require_hash"](old_object, pins["expected_object_sha256"])
    link = records["link"]
    filelist = (R64 / "link.filelist").read_bytes()
    inputs = [Path(p) for p in filelist.decode().splitlines()]
    inputs += [Path(x) for a in link["argv"] if (x := a.rsplit(",", 1)[-1]).startswith("/")
               and x.endswith((".a", ".o", ".exp", ".plist"))]
    prelink = records["prelink"]
    inputs.append(Path(prelink["argv"][prelink["argv"].index("--prelinked") + 1]))
    receipt = helpers["snapshot"](sorted(set(inputs)))
    out.mkdir()
    (out / "logs").mkdir()
    (out / "tmp").mkdir()
    source = out / "Source"
    shutil.copytree(frozen / "Source", source)
    path = source / "native/NativeUfs.cpp"
    before = path.read_text()
    after = stage(before)
    path.write_text(after)
    (out / "NativeUfs.diff").write_text("".join(difflib.unified_diff(
        before.splitlines(True), after.splitlines(True), "r64/NativeUfs.cpp", "candidate/NativeUfs.cpp")))
    sys.path.insert(0, str(BASE / "scripts"))
    from unixnu import bootimg, payload
    from unixnu.cli import parser
    from unixnu.config import Context
    from unixnu.kernel import linux_env
    env = r["clean_environment"]()
    env.update(linux_env(SimpleNamespace(tree=Path(link["cwd"]).parents[3])))
    env.update(TMPDIR=str(out / "tmp"), TZ="UTC", MTOOLS_SKIP_CHECK="1", PYTHONDONTWRITEBYTECODE="1")
    commands = {}

    def call(tag, argv, cwd=out):
        argv = list(map(str, argv))
        proc = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / "logs" / (tag + ".log")).write_bytes(proc.stdout)
        commands[tag] = dict(argv=argv, cwd=str(cwd), exit=proc.returncode)
        (out / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        text = proc.stdout.decode(errors="replace")
        need(proc.returncode == 0, tag + ": " + next((s for s in text.splitlines() if "error:" in s), text[:500]))
        print(tag, flush=True)
        return text

    obj, dep = out / "NativeUfs.o", out / "NativeUfs.d"
    argv = r["compiler_command"](cc, pins, source, obj, dep)
    call("compile", argv + (["-DXNU_ENUMA_DATA_STORE=1"] if enabled else []), cc["cwd"])
    r["check_dependencies"](dep, cc["cwd"], pins, source)
    if not enabled:
        r["require_hash"](obj, pins["expected_object_sha256"])
    archive = out / "libShengUfs.a"
    call("archive", [pins["tools"]["ar"]["path"], "rcsD", archive, obj])
    if not enabled:
        r["require_hash"](archive, pins["expected_archive_sha256"])
    for file in (obj, archive):
        os.utime(file, (payload.EPOCH, payload.EPOCH))
    (out / "link.filelist").write_bytes(filelist)
    changes = {str(R64 / name): str(out / name) for name in
               ("native.macho", "prelink.macho", "native-link.map", "link.filelist")}
    changes[str(old_archive)] = str(archive)
    for tag in ("link", "prelink"):
        step = records[tag]
        args = [changes.get(a, a) for a in step["argv"]]
        args = [a.rsplit(",", 1)[0] + "," + changes[a.rsplit(",", 1)[-1]]
                if "," in a and a.rsplit(",", 1)[-1] in changes else a for a in args]
        if tag == "link":
            need(sum(a.endswith(str(archive)) for a in args) == 1, "archive replacement")
            args += ["-Xlinker", "-oso_prefix", "-Xlinker", str(out) + "/"]
        call(tag, args, link["cwd"] if tag == "link" else out)
    for name in ("native.macho", "prelink.macho"):
        need(not call("undefined-" + name, ["llvm-nm", "-u", out / name]).strip(),
             "undefined symbols in " + name)
    image = out / "payload.img"
    shutil.copyfile(R64 / "payload.img", image)
    shutil.copyfile(out / "prelink.macho", out / "kernel.macho")
    os.utime(out / "kernel.macho", (payload.EPOCH, payload.EPOCH))
    call("fat-kernel", ["mcopy", "-o", "-m", "-i", image, out / "kernel.macho",
                        "::/EFI/UniXNU/Payloads/kernel.macho"])
    need(helpers["fat_tree"](image) == helpers["fat_tree"](R64 / "payload.img"), "FAT member names changed")
    members = list(prior["payload_members_after"])
    actual = {m: hashlib.sha256(helpers["read_member"](image, m)).hexdigest() for m in members}
    need(actual["Payloads/kernel.macho"] == r["digest"](out / "prelink.macho"), "kernel extraction mismatch")
    need(all(actual[m] == prior["payload_members_after"][m] for m in members
             if m != "Payloads/kernel.macho"), "unrelated payload member changed")
    uefi = DEVICE.parent / "uefi-enuma"
    local = DEVICE / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"
    ctx = Context(parser().parse_args(["bootimg", "-D", str(R64 / "device"),
        "--out", str(out / "work"), "--config", str(local), "--local-module",
        "soc:sm8250=" + str(DEVICE.parent / "UniXNU-sm8250-common")]))
    settings, _, _, _, _ = bootimg.settings(ctx, uefi)
    offset = prior["boot_payload_offset"]
    with (R64 / "boot.img").open("rb") as f:
        header = f.read(offset)
    kernel_size, page = struct.unpack_from("<I", header, 8)[0], struct.unpack_from("<I", header, 36)[0]
    need(header[:8] == b"ANDROID!" and page + kernel_size <= offset, "r64 boot kernel layout")
    (out / "boot-kernel.bin").write_bytes(header[page:page + kernel_size])
    call("bootimg", [sys.executable, uefi / "Resources/Scripts/mkbootimg.py",
         "--kernel", out / "boot-kernel.bin", "--ramdisk", image, "-o", out / "boot.img",
         *(arg for key in bootimg.MKBOOTIMG_FLAGS if key in settings for arg in ("--" + key, str(settings[key])))])
    with (out / "boot.img").open("rb") as f:
        new_header = f.read(offset)
        need(new_header[:576] == header[:576] and new_header[608:] == header[608:], "boot header/kernel drift")
        need(hashlib.file_digest(f, "sha256").hexdigest() == r["digest"](image), "embedded FAT mismatch")
    need((out / "boot.img").stat().st_size == (R64 / "boot.img").stat().st_size < 201326592, "boot budget")
    need(helpers["snapshot"](sorted(set(inputs))) == receipt, "link inputs changed")
    names = ("NativeUfs.o", "libShengUfs.a", "native.macho", "prelink.macho", "payload.img", "boot.img")
    result = dict(enabled=enabled, hashes={n: r["digest"](out / n) for n in names},
                  bytes=(out / "boot.img").stat().st_size, payload_members=actual)
    if first:
        need(result == load(first / "result.json"), "pass2 differs")
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("out", type=Path)
    p.add_argument("--enable", action="store_true")
    p.add_argument("--pass2", type=Path)
    args = p.parse_args()
    build(args.out.resolve(), args.enable, args.pass2)
