#!/usr/bin/env python3
"""Link the non-deliverable first-pass kernel from generated node outputs."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
from types import SimpleNamespace


DEVICE = Path(__file__).resolve().parents[2]
CLANGXX = "/opt/unixnu-linux/CommandLineTools/usr/bin/clang++"
LD = "/opt/unixnu-linux/CommandLineTools/usr/bin/ld"
NM = "/usr/bin/llvm-nm"
FLAGS = (
    "--ld-path=" + LD, "--target=arm64-apple-ios17.0",
    "-nostdlib", "-nostdlib", "-fapple-kext", "-Wl,-e,__start",
    "-Wl,-sectalign,__TEXT,__text,0x1000", "-Wl,-sectalign,__DATA,__common,0x1000",
    "-Wl,-sectalign,__DATA,__bss,0x1000", "-Wl,-sectcreate,__PRELINK_TEXT,__text,/dev/null",
    "-Wl,-segprot,__PRELINK_TEXT,r-x,r-x", "-Wl,-sectcreate,__PRELINK_INFO,__info,/dev/null",
    "-Wl,-new_linker", "-Wl,-pagezero_size,0x0", "-Wl,-version_load_command",
    "-Wl,-function_starts", "-Wl,-headerpad,152", "-arch", "arm64", "-Wl,-pie",
    "-Wl,-static", "-Wl,-segaddr,__PRELINK_TEXT,0xfffffff004004000",
    "-Wl,-image_base,0xfffffff007004000",
    "-Wl,-rename_section,__HIB,__text,__TEXT_EXEC,__hib_text",
    "-Wl,-rename_section,__HIB,__const,__DATA_CONST,__hib_const",
    "-Wl,-rename_section,__HIB,__cstring,__DATA_CONST,__hib_const",
    "-Wl,-rename_section,__HIB,__literal8,__DATA_CONST,__hib_const",
    "-Wl,-rename_section,__HIB,__literal16,__DATA_CONST,__hib_const",
    "-Wl,-rename_segment,__HIB,__HIBDATA", "-Wl,-sectalign,__DATA,__const,0x4000",
    "-Wl,-sectalign,__DATA,__percpu,0x4000", "-Wl,-sectalign,__DATA,__data,0x4000",
    "-Wl,-rename_section,__DATA,__mod_init_func,__DATA_CONST,__mod_init_func",
    "-Wl,-rename_section,__DATA,__mod_term_func,__DATA_CONST,__mod_term_func",
    "-Wl,-rename_section,__DATA,__auth_ptr,__DATA_CONST,__auth_ptr",
    "-Wl,-rename_section,__DATA,__auth_got,__DATA_CONST,__auth_got",
    "-Wl,-rename_section,__DATA,__const,__DATA_CONST,__const",
    "-Wl,-segprot,__DATA_CONST,r--,r--", "-Wl,-rename_section,__KLD,__const,__KLDDATA,__const",
    "-Wl,-rename_section,__KLD,__cstring,__KLDDATA,__cstring",
    "-Wl,-segprot,__KLDDATA,rw-,rw-", "-Wl,-segprot,__KLD,r-x,r-x",
    "-Wl,-rename_section,__TEXT,__text,__TEXT_EXEC,__text",
    "-Wl,-rename_section,__TEXT,__stubs,__TEXT_EXEC,__stubs",
    "-Wl,-sectcreate,__PLK_TEXT_EXEC,__text,/dev/null",
    "-Wl,-sectcreate,__PRELINK_DATA,__data,/dev/null",
    "-Wl,-sectcreate,__PLK_DATA_CONST,__data,/dev/null",
    "-Wl,-sectcreate,__PLK_LLVM_COV,__llvm_covmap,/dev/null",
    "-Wl,-sectcreate,__PLK_LINKEDIT,__data,/dev/null",
    "-Wl,-rename_section,__PPLDATA,__const,__PPLDATA_CONST,__const",
    "-Wl,-segment_order,__TEXT:__DATA_CONST:__DATA_SPTM:__LINKEDIT:__TEXT_EXEC:__TEXT_BOOT_EXEC:__KLD:__PPLTEXT:__PPLTRAMP:__PPLDATA_CONST:__LASTDATA_CONST:__LAST:__PPLDATA:__KLDDATA:__DATA:__HIBDATA:__BOOTDATA",
    "-Wl,-segprot,__TEXT,r--,r--", "-Wl,-segprot,__TEXT_EXEC,r-x,r-x",
    "-Wl,-segprot,__TEXT_BOOT_EXEC,r-x,r-x", "-Wl,-segprot,__PPLTEXT,r-x,r-x",
    "-Wl,-segprot,__PPLTRAMP,r-x,r-x", "-Wl,-segprot,__PPLDATA_CONST,r--,r--",
    "-Wl,-segprot,__LASTDATA_CONST,r--,r--", "-Wl,-segprot,__LAST,r-x,r-x",
    "-miphoneos-version-min=17.0", "-DXNU_TARGET_OS_IOS",
)
METADATA = ("all-alias.exp", "symbolsets.plist", "version.o",
            "lastkerneldataconst.o", "lastkernelconstructor.o")
EXTERNAL_GROUPS = ("cc", "firehose", "corecrypto", "arm", "support", "pthread",
                   "mockfs", "verified", "board", "pmgr", "deferred")


def load_merge():
    spec = importlib.util.spec_from_file_location("enuma_merge_filelist",
                                                  DEVICE / "profiles/enuma/merge-filelist.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def extract(archive, names, root):
    for name in names:
        member = archive.getmember(name)
        if not member.isfile():
            raise ValueError(f"not a regular archived file: {name}")
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        with archive.extractfile(member) as source, target.open("xb") as destination:
            shutil.copyfileobj(source, destination)


def stage(xnu, ordered, support, root):
    merge = load_merge()
    base_lines, base_hashes = merge.xnu_inputs(*xnu)
    candidates = merge.candidate_inputs(support)
    expected, changes = merge.merge(base_lines, base_hashes, candidates)
    if ordered[1].read_text().splitlines() != expected:
        raise ValueError("ordered XNU filelist differs from generated inputs")
    manifest = json.loads(ordered[2].read_text())
    if (manifest["scope"] != "candidate-xnu-filelist"
            or manifest["object_count"] != len(expected)
            or manifest["replacements"] != changes):
        raise ValueError("ordered XNU manifest differs from generated inputs")
    with tarfile.open(xnu[0], "r:") as archive:
        extract(archive, [name for name in expected if name.startswith("objects/")]
                + ["metadata/" + name for name in METADATA], root)
    names = ["candidate/" + name for name in (*merge.REPLACEMENTS.values(), *merge.INSERTIONS)]
    with tarfile.open(ordered[0], "r:") as archive:
        members = archive.getmembers()
        if len(members) != len(names) or {member.name for member in members} != set(names):
            raise ValueError("candidate archive members differ from generated inputs")
        extract(archive, names, root)
    for name in names:
        if sha(root / name) != candidates[name.removeprefix("candidate/")][1]:
            raise ValueError(f"candidate archive digest mismatch: {name}")
    filelist = root / "link.filelist"
    filelist.write_text("".join(str(root / name) + "\n" for name in expected))
    return filelist


def named(paths, name):
    matches = [path for path in paths if path.name == name]
    if len(matches) != 1:
        raise ValueError(f"expected one generated input named {name}")
    return matches[0]


def stage_external(args, root, groups):
    ext = root / "external"
    ext.mkdir(exist_ok=True)
    staged = SimpleNamespace(**vars(args))
    for group in groups:
        items = []
        group_dir = ext / group
        for path in getattr(args, group):
            if path.suffix in (".a", ".o"):
                group_dir.mkdir(exist_ok=True)
                target = group_dir / path.name
                if not target.exists():
                    try:
                        os.link(path, target)
                    except OSError:
                        shutil.copyfile(path, target)
                items.append(target)
            else:
                items.append(path)
        setattr(staged, group, items)
    return staged


def verify_no_temp_paths(image, forbidden=()):
    raw = image.read_bytes()
    for needle in (".bk-work", *forbidden):
        if needle and needle.encode() in raw:
            raise ValueError(f"linked Mach-O contains forbidden path bytes: {needle}")


def command(args, root, filelist):
    meta = root / "metadata"
    force = lambda path: "-Wl,-force_load," + str(path)
    return [
        CLANGXX, *FLAGS, "-Wl,-oso_prefix," + str(root) + "/",
        "-Wl,-alias_list," + str(meta / "all-alias.exp"),
        "-Wl,-sectcreate,__LINKINFO,__symbolsets," + str(meta / "symbolsets.plist"),
        "-Wl,-segprot,__LINKINFO,r--,r--", str(named(args.cc, "libcc_kext.a")),
        "-filelist", str(filelist), *(str(meta / name) for name in METADATA[2:]),
        "-o", str(args.output / "native.macho"),
        str(named(args.firehose, "libfirehose_kernel.a")),
        str(named(args.corecrypto, "libcorecrypto_kernel_noasm-namespaced.a")),
        force(named(args.arm, "libArmDTPlatform.a")), force(named(args.arm, "libArmCpu.a")),
        force(named(args.support, "libShengUfs.a")), force(named(args.arm, "libSoftwareAES.a")),
        force(named(args.support, "libRamBlock.a")), force(named(args.pthread, "libpthread_kernel.a")),
        force(named(args.mockfs, "libmockfs_fixture.a")), str(named(args.pmgr, "pmgr-bootstrap.o")),
        "-Wl,-map," + str(args.output / "native-link.map"),
        force(named(args.verified, "libVerifiedRootDependencies.a")),
        str(named(args.board, "EnumaUfsOwnerQuery.o")),
        str(named(args.deferred, "deferred-bootstrap.o")),
        force(named(args.support, "libAppleKeyStoreState.a")),
        force(named(args.board, "libEnumaBootWatchdogPolicy.a")),
    ]


def build(args):
    args.output.mkdir()
    root = args.output.resolve() / "inputs"
    root.mkdir()
    filelist = stage(args.xnu, args.ordered, args.support, root)
    staged = stage_external(args, root, EXTERNAL_GROUPS)
    argv = command(staged, root, filelist)
    result = subprocess.run(argv, cwd=args.output, capture_output=True, text=True)
    (args.output / "link.log").write_text(result.stdout + result.stderr)
    if result.returncode:
        first = next((line for line in (result.stdout + result.stderr).splitlines()
                      if "error:" in line.lower() or "undefined symbols" in line.lower()),
                     f"exit {result.returncode}")
        raise ValueError(f"bootstrap native link: {first}; log: {args.output / 'link.log'}")
    image = args.output / "native.macho"
    undefined = subprocess.check_output([NM, "-u", image], text=True)
    if undefined.strip():
        raise ValueError("bootstrap native has undefined symbols: " + undefined.splitlines()[0])
    verify_no_temp_paths(image, (str(root),))
    report = {"scope": "bootstrap-native", "bootstrap_only": True, "release_allowed": False,
              "sha256": sha(image), "object_count": len(filelist.read_text().splitlines()),
              "command": argv, "undefined_including_weak": 0}
    (args.output / "bootstrap.json").write_text(json.dumps(report, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    for name, count in (("xnu", 3), ("ordered", 3), ("support", 28), ("cc", 2),
                        ("firehose", 4), ("corecrypto", 4), ("arm", 8), ("pthread", 2),
                        ("mockfs", 5), ("verified", 2), ("board", 4), ("pmgr", 2),
                        ("deferred", 2)):
        parser.add_argument("--" + name, required=True, type=Path, nargs=count)
    args = parser.parse_args()
    try:
        build(args)
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError,
            subprocess.SubprocessError) as exc:
        parser.exit(1, str(exc) + "\n")


if __name__ == "__main__":
    main()
