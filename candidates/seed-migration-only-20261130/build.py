#!/usr/bin/env python3
"""Replace only the r13 scratch Data member with the audited VM seed."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tomllib

DEVICE = Path(__file__).resolve().parents[2]
BASE = DEVICE.parents[1] / "UniXNU"
R13 = DEVICE / "out/bootprogress-live-wait-lsd-r13"
GUEST = DEVICE / "out/seed-migration-only-20261130-guest-quiet-wait"
BASE_COMMIT = "f50391d63a747910c36effc0d9e8eb37b07e9ec2"
UNIXNU_COMMIT = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
R13_BOOT = "b1296b5cd59019dbec3a1cb2fff2278660d51c825b3b2742be12d3fff3fe84ce"
R13_FAT = "ef42c8507d1dbbca5fb247b6f9c884776935e3b1f74773505cba6c434c14e6d3"
OLD = {"bytes": 2211984, "sha256": "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2"}
NEW = {"bytes": 2302096, "sha256": "b6f552e65acd865bf2dc6dc382ac7867f0d6e13679931fecb83a2fcc4202fdc0"}
VOL = "62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F"
TARGET = "mobile/Library/Preferences/com.apple.migration.plist"
MEMBER = "Payloads/scratch-data.img"
PREFIX = "::/EFI/UniXNU/"
EPOCH = 315532800


def need(ok, why):
    if not ok:
        raise ValueError(why)


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def unpack_outer(path):
    # Fixed Android header v1 from r13. Read only up to the FAT offset.
    with path.open("rb") as f:
        header = f.read(4096)
        need(header[:8] == b"ANDROID!", "Android boot magic")
        ksize, kaddr, rsize, _, aux_size, _, tags, page, ver, _ = struct.unpack_from("<10I", header, 8)
        need((kaddr, tags, page, ver, aux_size, rsize) ==
             (32768, 31457280, 4096, 1, 0, 167772160), "r13 boot header")
        offset = page + ((ksize + page - 1) // page) * page
        f.seek(0)
        prefix = f.read(offset)
        fat_sha = hashlib.file_digest(f, "sha256").hexdigest()
    need(path.stat().st_size == offset + rsize == 169951232, "r13 outer extent/size")
    return prefix, prefix[page:page + ksize], fat_sha


def audit_guest(guest):
    def load(name):
        return json.loads((guest / name).read_text())
    report, before, after = (load(n) for n in ("report.json", "before.json", "after.json"))
    need(report["ok"] is True and report["volume"] == VOL and report["before"] == OLD
         and report["after"] == NEW and report["logical_bytes"] == 2146996224, "guest receipt pin")
    need(before.keys() - after.keys() == {TARGET} and not (after.keys() - before.keys()),
         "only the migration plist may disappear")
    parent = TARGET.rsplit("/", 1)[0]
    changed = {p: sorted(k for k, v in before[p].items() if after[p].get(k) != v)
               for p in after if after[p] != before[p]}
    need(changed == report["changed"] and set(changed) <= {parent}
         and all(set(k) <= {"nlink", "size", "mtime", "ctime"} for k in changed.values()),
         "only expected parent metadata may change")
    fsck = (guest / "fsck.txt").read_text()
    need(VOL + " appears to be OK." in fsck and re.search(r"The container .* appears to be OK\.", fsck),
         "guest fsck did not accept Data and container")
    seed = guest / "scratch-data.img"
    need({"bytes": seed.stat().st_size, "sha256": digest(seed)} == NEW, "seed differs from guest receipt")
    sys.path.insert(0, str(BASE / "drivers/DarwinBoot/Test"))
    from packed_ramdisk import inspect
    meta, _ = inspect(seed)
    need(meta["packed"] and meta["bytes"] == report["logical_bytes"] and meta["sha256"] == report["raw_sha256"],
         "guest DBR logical readback")
    return seed


def build(guest, out, first):
    need(out.parent == DEVICE / "out" and not out.exists(), "fresh device out/ child required")
    need(subprocess.check_output(["git", "-C", BASE, "rev-parse", "HEAD"], text=True).strip() == UNIXNU_COMMIT,
         "UniXNU source pin")
    need(digest(R13 / "boot.img") == R13_BOOT and digest(R13 / "payload.img") == R13_FAT, "r13 image pins")
    seed = audit_guest(guest)
    prefix, kernel, fat_sha = unpack_outer(R13 / "boot.img")
    need(fat_sha == R13_FAT, "r13 payload is not its outer ramdisk")
    out.mkdir()
    env = {**os.environ, "TZ": "UTC", "MTOOLS_SKIP_CHECK": "1", "LC_ALL": "C"}
    steps = {}

    def command(tag, args, text=False):
        args = list(map(str, args))
        result = subprocess.run(args, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=text)
        steps[tag] = dict(argv=args, exit=result.returncode)
        (out / "commands.json").write_text(json.dumps(steps, indent=2) + "\n")
        if result.returncode:
            raise ValueError(f"{tag}: {result.stderr!r}")
        return result.stdout

    def members(label, image):
        # mdir/mtype invocation from pre-r13 scripts/build-enuma-r22-memory-window.py.
        tree = set(command(label + "-tree", ["mdir", "-b", "-/", "-i", image, "::/"], text=True).splitlines())
        files = sorted(p for p in tree if not p.endswith("/"))
        need(len(files) == 5 and all(p.startswith(PREFIX) for p in files), "unexpected r13 FAT members")
        hashes = {p[len(PREFIX):]: hashlib.sha256(command(
            label + "-" + p[len(PREFIX):], ["mtype", "-i", image, p])).hexdigest() for p in files}
        return tree, hashes

    baseline_tree, baseline = members("r13", R13 / "payload.img")
    need(baseline[MEMBER] == OLD["sha256"], "r13 input seed")
    scratch = out / "scratch-data.img"
    shutil.copyfile(seed, scratch)
    os.utime(scratch, (EPOCH, EPOCH))
    payload = out / "payload.img"
    shutil.copyfile(R13 / "payload.img", payload)
    command("replace-seed", ["mcopy", "-o", "-m", "-i", payload, scratch, PREFIX + MEMBER])
    tree, after = members("candidate", payload)
    need(tree == baseline_tree and {p for p in baseline if baseline[p] != after[p]} == {MEMBER}
         and after[MEMBER] == NEW["sha256"], "not a seed-only FAT replacement")
    args = command("r13-args", ["mtype", "-i", payload, PREFIX + "unixnu.toml"], text=True)
    tokens = next(e["args"] for e in tomllib.loads(args)["entry"] if e["id"] == "xnu").split()
    need(tokens.count("boot-progress=2") == 1 and tokens.count("native-ufs-root=1") == 1 and not
         any(t.startswith(("enuma-media-id", "native-ufs-probe", "sheng-data-persist", "sheng-data-reset"))
             for t in tokens), "unexpected change of r13 diagnostics or store parameters")
    shim = out / "boot-kernel.bin"
    shim.write_bytes(kernel)
    boot = out / "boot.img"
    command("bootimg", [sys.executable, DEVICE.parent / "uefi-enuma/Resources/Scripts/mkbootimg.py",
        "--kernel", shim, "--ramdisk", payload, "-o", boot, "--base", "0", "--kernel_offset", "32768",
        "--tags_offset", "31457280", "--pagesize", "4096", "--header_version", "1"])
    cand_prefix, cand_kernel, cand_fat = unpack_outer(boot)
    need(cand_kernel == kernel and cand_prefix[:576] == prefix[:576] and cand_prefix[608:] == prefix[608:]
         and cand_fat == digest(payload), "outer differs beyond its ramdisk and image ID")
    result = dict(baseline_commit=BASE_COMMIT, before=baseline, after=after,
                  changed_members=[MEMBER], seed=NEW, boot=dict(bytes=boot.stat().st_size, sha256=digest(boot)),
                  payload_sha256=cand_fat)
    if first is not None:
        need(result == json.loads((first / "result.json").read_text()), "cross-directory pass2 differs")
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--guest", type=Path, default=GUEST)
    parser.add_argument("--pass2", type=Path, metavar="PASS1")
    cli = parser.parse_args()
    build(cli.guest, cli.out.resolve(), cli.pass2)
