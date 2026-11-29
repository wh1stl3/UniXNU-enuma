#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Replay the frozen r64 link plus a terminal, read-only media-ID probe."""
import argparse
import difflib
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
R64 = DEVICE / "out/ufs-sm8250-ustack-20261124-r64"
PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
MARKER = "NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC"
SOURCE_GUARD = """#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
#if !NATIVE_UFS_WARM_TARGET_BACKEND || !NATIVE_UFS_ENUMA_WARM_ADOPT || NATIVE_UFS_OBSERVATION_ONLY || NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC || NATIVE_UFS_ENUMA_READ_DIAGNOSTIC || NATIVE_UFS_REUSE_DIAGNOSTIC || NATIVE_UFS_EXTERNAL_STORE_PROVIDER || NATIVE_UFS_WARM_HOST_FIXTURE || NATIVE_UFS_ENABLE_SM8550_LEGACY
#error Media identity probe needs the production SM8250 warm configuration
#endif
#include "MediaProbeEntry.h"
#endif
"""


def stage(text):
    # Keep the frozen r64 file pristine. Require each seam to match exactly.
    patches = (
        ("static UfsPlatform::Request ufsRequest (void)\n{\n", SOURCE_GUARD + """
static UfsPlatform::Request ufsRequest (void)
{
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  if (EnumaMediaProbe::request (PE_boot_args ()) == EnumaMediaProbe::Mode::Refuse) {
    IOLog ("ENUMA_MEDIA_ID TERMINAL denied argument conflict\\n");
    return {UfsPlatform::Mode::Disabled, false, "media ID argument conflict"};
  }
#endif
"""),
        ('#include "RootCommands.h"\n', '''#include "RootCommands.h"
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
#include "MediaProbeTarget.inc"
#endif
'''),
        ('  if (resources.policy == UfsPlatform::Policy::Sm8250Warm &&\n',
         '''#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  if (EnumaMediaProbe::request (PE_boot_args ()) == EnumaMediaProbe::Mode::Run &&
      resources.policy != UfsPlatform::Policy::Sm8250Warm) {
    IOLog ("ENUMA_MEDIA_ID TERMINAL denied platform\\n");
    return false;
  }
#endif
  if (resources.policy == UfsPlatform::Policy::Sm8250Warm &&
'''),
        ('  if (__atomic_exchange_n (&gStartRootClaim, 1U, __ATOMIC_ACQ_REL)) {\n',
         '''#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  const auto media = EnumaMediaProbe::request (PE_boot_args ());
  if (media == EnumaMediaProbe::Mode::Refuse ||
      (media == EnumaMediaProbe::Mode::Run &&
       (gActiveRootProvider != provider || gActivePolicy != UfsPlatform::Policy::Sm8250Warm))) return false;
#endif
  if (__atomic_exchange_n (&gStartRootClaim, 1U, __ATOMIC_ACQ_REL)) {
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
    if (media == EnumaMediaProbe::Mode::Run) return false;
#endif
'''),
        ('''  revokeStoreGeometry ();
  gPendingStoreGeometry = {};
  const char *why = "";
  native_ufs_root_step = 1;
  if (!hostBringUp (&why)) {
''', '''#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  if (media == EnumaMediaProbe::Mode::Off) {
#endif
  revokeStoreGeometry ();
  gPendingStoreGeometry = {};
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  }
#endif
  const char *why = "";
  native_ufs_root_step = 1;
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  const bool ready = hostBringUp (&why);
  if (EnumaMediaProbe::terminal (media, ready, enumaMediaIdentityTerminal, [&] {
    native_ufs_root_failure = "media ID warm host unavailable";
    IOLog ("ENUMA_MEDIA_ID TERMINAL denied bring-up=%s poison=%u\\n", why, unsigned (gHost.poisoned));
  })) return false;
  if (!ready) {
#else
  if (!hostBringUp (&why)) {
#endif
'''),
    )
    original = text
    for old, new in patches:
        if text.count(old) != 1:
            raise ValueError(f"r64 seam did not match once: {old.splitlines()[0]}")
        # Preserve original panic __LINE__ and DWARF line records outside the seams.
        line = 1 + original[:original.index(old) + len(old)].count("\n")
        text = text.replace(old, new + f"#line {line}\n", 1)
    return text


def build(out, first):
    def need(ok, why):
        if not ok:
            raise ValueError(why)

    need(out.parent == DEVICE / "out" and not out.exists(), "use a fresh device out/ child")
    need(subprocess.check_output(["git", "-C", BASE, "rev-parse", "HEAD"], text=True).strip() == PIN,
         "UniXNU pin mismatch")
    r = runpy.run_path(str(DEVICE / "scripts/rebuild-sheng-ufs-r64.py"))
    helpers = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))["R"]
    frozen = DEVICE / r["SNAPSHOT"]
    load = lambda p: json.loads(p.read_text())
    pins, cc = load(frozen / "input-pins.json"), load(frozen / "compile-command.json")
    r["validate_inputs"](frozen, pins)
    digest = r["digest"]
    prior, records = load(R64 / "candidate-manifest.json"), load(R64 / "commands.json")
    for name in ("boot.img", "payload.img"):
        r["require_hash"](R64 / name, prior["after"][name])
    need(prior["after"]["boot.img"] == "8a80bfde1891495102bee30326de230735ad1499c6cd1130dd641031ec29b446",
         "wrong r64 boot seed")
    old_archive = R64 / "objects/libShengUfs.a"
    r["require_hash"](old_archive, pins["expected_archive_sha256"])
    link = records["link"]
    files = (R64 / "link.filelist").read_bytes()
    absolute = [Path(p) for p in files.decode().splitlines()]
    argv = link["argv"]
    absolute += [Path(x) for a in argv if (x := a.rsplit(",", 1)[-1]).startswith("/") and
                 x.endswith((".a", ".o", ".exp", ".plist"))]
    prelink = records["prelink"]
    absolute += [Path(prelink["argv"][prelink["argv"].index("--prelinked") + 1])]
    frozen_inputs = helpers["snapshot"](sorted(set(absolute)))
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
        before.splitlines(True), after.splitlines(True), "r64/NativeUfs.cpp", "media/NativeUfs.cpp")))
    for name in ("MediaProbeEntry.h", "MediaProbeTarget.inc", "RootMediaIdentity.h"):
        shutil.copyfile(HERE / name, source / "headers" / name)
    sys.path.insert(0, str(BASE / "scripts"))
    from unixnu import bootimg, payload
    from unixnu.cli import parser
    from unixnu.config import Context
    from unixnu.kernel import linux_env
    env = r["clean_environment"]()
    env.update(linux_env(SimpleNamespace(tree=Path(link["cwd"]).parents[3])))
    env.update(TMPDIR=str(out / "tmp"), TZ="UTC", MTOOLS_SKIP_CHECK="1", PYTHONDONTWRITEBYTECODE="1")
    commands = {}

    def call(tag, args, cwd=out):
        args = list(map(str, args))
        proc = subprocess.run(args, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / "logs" / (tag + ".log")).write_bytes(proc.stdout)
        commands[tag] = dict(argv=args, cwd=str(cwd), exit=proc.returncode)
        (out / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        if proc.returncode:
            msg = proc.stdout.decode(errors="replace")
            raise ValueError(f"{tag}: {next((line for line in msg.splitlines() if 'error:' in line), msg[:500])}")
        print(tag, flush=True)
        return proc.stdout.decode(errors="replace")

    def compile_unit(tag, obj, *extra):
        call(tag, r["compiler_command"](cc, pins, source, obj, out / (tag + ".d")) + list(extra), cc["cwd"])

    compile_unit("compile-disabled", out / "disabled.o")
    old_object = R64 / "objects/NativeUfs.o"
    r["require_hash"](old_object, pins["expected_object_sha256"])
    def instructions(label, file):
        return call(label, ["llvm-objdump", "-dr", file]).splitlines()[3:]
    need(instructions("disabled-reference", old_object) == instructions("disabled-replay", out / "disabled.o"),
         "macro-off instruction/relocation drift")
    compile_unit("compile-enabled", out / "NativeUfs.o", "-D" + MARKER + "=1")
    archive = out / "libShengUfs.a"
    ar = pins["tools"]["ar"]["path"]
    call("archive", [ar, "rcsD", archive, out / "NativeUfs.o"])
    need(call("archive-members", [ar, "t", archive]).splitlines() == ["NativeUfs.o"], "archive members")
    for file in (archive, out / "NativeUfs.o"):
        os.utime(file, (payload.EPOCH, payload.EPOCH))
    for label, file in (("r64", old_archive), ("new", archive)):
        names = call(f"global-{label}", ["llvm-nm", "-g", "--defined-only", "--format=posix", file])
        exported = sorted(line.split()[0] for line in names.splitlines() if len(line.split()) > 1)
        if label == "r64":
            original_exports = exported
        else:
            need(exported == original_exports and len(exported) == len(set(exported)), "different exported ABI")
    (out / "link.filelist").write_bytes(files)
    changes = {str(R64 / name): str(out / name) for name in
               ("native.macho", "prelink.macho", "native-link.map", "link.filelist", "objects/libShengUfs.a")}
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

    link_map = (out / "native-link.map").read_text(errors="replace")
    index, = re.findall(r"(?m)^\[\s*(\d+)\]\s+" + re.escape(str(archive)) + r"\(NativeUfs\.o\)\s*$", link_map)
    for sym in ("mode", "open", "read", "write", "sync", "gpt_check"):
        owner, = re.findall(r"(?m)^\S+\s+\S+\s+\[\s*(\d+)\]\s+_native_ufs_store_" + sym + r"\s*$", link_map)
        need(owner == index, f"r64 store owner changed: {sym}")
    for name in ("native.macho", "prelink.macho"):
        image = out / name
        need(not call("undefined-" + name, ["llvm-nm", "-u", image]).strip(), f"undefined {name}")
        syms = call("symbols-" + name, ["llvm-nm", image])
        def find(token, end):
            hits = [line.split()[-1] for line in syms.splitlines()
                    if token in line and line.endswith(end)]
            need(len(hits) == 1, f"{name}: expected one {token} symbol: {hits[:3]}")
            return hits[0]
        root = find("NativeUfs9startRoot", "NativeUfs9startRootEP9IOService")
        terminal = find("enumaMediaIdentityTerminal", "enumaMediaIdentityTerminalEv")
        query = find("hostReadIdentityDescriptor", "hostReadIdentityDescriptorEhhPhmPj")
        dump = call("calls-" + name, ["llvm-objdump", "-d",
                    "--disassemble-symbols=" + ",".join((root, terminal, query)), image])
        labels = re.split(r"(?m)^[0-9a-f]+ <([^>]+)>:\n", dump)
        bodies = dict(zip(labels[1::2], labels[2::2], strict=True))
        def edges(caller, callee):
            return len(re.findall(r"\b(?:bl|b)\b[^\n]*<" + re.escape(callee) + r">", bodies[caller]))
        need(edges(root, terminal) == 1 and edges(terminal, query) == 2, f"{name}: descriptor call edges")
        need(not re.search(r"\b(?:bl|b)\b[^\n]*<(?:[^>\n]*)(?:hostWrite4k|hostSyncCache|findRootLayout|hostStoreOpen|hostQueryRead|hostWarmBringUp)", bodies[terminal]),
             f"{name}: terminal reaches unrelated path")
    path = out / "payload.img"
    shutil.copyfile(R64 / "payload.img", path)
    fat_tree, read_member = helpers["fat_tree"], helpers["read_member"]
    members = list(prior["payload_members_after"])
    old_toml = read_member(path, "unixnu.toml").decode()
    old_args = next(e["args"] for e in tomllib.loads(old_toml)["entry"] if e["id"] == "xnu")
    need(old_args == prior["args"] and old_toml.count(old_args) == 1, "r64 argument pin")
    args = old_args + " enuma-media-id=1"
    (out / "unixnu.toml").write_text(old_toml.replace(old_args, args))
    shutil.copyfile(out / "prelink.macho", out / "kernel.macho")
    for file, member in ((out / "kernel.macho", "Payloads/kernel.macho"), (out / "unixnu.toml", "unixnu.toml")):
        os.utime(file, (payload.EPOCH, payload.EPOCH))
        call("fat-" + file.name, ["mcopy", "-o", "-m", "-i", path, file, "::/EFI/UniXNU/" + member])
    need(fat_tree(path) == fat_tree(R64 / "payload.img"), "FAT member names changed")
    import hashlib
    actual = {m: hashlib.sha256(read_member(path, m)).hexdigest() for m in members}
    need({m for m in members if actual[m] != prior["payload_members_after"][m]} ==
         {"Payloads/kernel.macho", "unixnu.toml"}, "unexpected payload content delta")
    need(actual["Payloads/kernel.macho"] == digest(out / "prelink.macho") and
         actual["unixnu.toml"] == digest(out / "unixnu.toml"), "payload extraction mismatch")
    uefi = DEVICE.parent / "uefi-enuma"
    local = DEVICE / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"
    ctx = Context(parser().parse_args(["bootimg", "-D", str(R64 / "device"),
        "--out", str(out / "work"), "--config", str(local), "--local-module",
        "soc:sm8250=" + str(DEVICE.parent / "UniXNU-sm8250-common")]))
    image, _, _, _, _ = bootimg.settings(ctx, uefi)
    offset = prior["boot_payload_offset"]
    with (R64 / "boot.img").open("rb") as f:
        header = f.read(offset)
    kernel_size, page = struct.unpack_from("<I", header, 8)[0], struct.unpack_from("<I", header, 36)[0]
    need(header[:8] == b"ANDROID!" and page + kernel_size <= offset, "r64 boot kernel layout")
    (out / "boot-kernel.bin").write_bytes(header[page:page + kernel_size])
    call("bootimg", [sys.executable, uefi / "Resources/Scripts/mkbootimg.py",
         "--kernel", out / "boot-kernel.bin", "--ramdisk", path, "-o", out / "boot.img",
         *(arg for key in bootimg.MKBOOTIMG_FLAGS if key in image for arg in ("--" + key, str(image[key])))])
    with (out / "boot.img").open("rb") as f:
        new_header = f.read(offset)
        need(new_header[:576] == header[:576] and new_header[608:] == header[608:], "boot header/kernel drift")
        need(hashlib.file_digest(f, "sha256").hexdigest() == digest(path), "embedded FAT mismatch")
    need((out / "boot.img").stat().st_size == (R64 / "boot.img").stat().st_size < 201326592, "boot budget")
    need(helpers["snapshot"](sorted(set(absolute))) == frozen_inputs, "link inputs changed")
    names = ("NativeUfs.o", "libShengUfs.a", "native.macho", "prelink.macho", "payload.img", "boot.img")
    result = dict(hashes={n: digest(out / n) for n in names}, args=args,
                  bytes=(out / "boot.img").stat().st_size, payload_members=actual)
    if first:
        need(result == load(first / "result.json"), "pass2 differs across directories")
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("out", type=Path)
    p.add_argument("--pass2", type=Path, metavar="PASS1", help="require cross-directory replay equality")
    options = p.parse_args()
    build(options.out.resolve(), options.pass2)
