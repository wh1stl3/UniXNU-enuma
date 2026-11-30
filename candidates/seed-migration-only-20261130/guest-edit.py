#!/usr/bin/env python3
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import stat
import subprocess
import sys
import time
from contextlib import contextmanager

from packed_ramdisk import logical_hash, pack, regions

TARGET = Path("mobile/Library/Preferences/com.apple.migration.plist")
SEED_SHA = "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2"
RAW_SHA = "ccfc5443632457621f99c5149c33ebdbf74a5aaf9645d70c494cba21eeb76b45"
TARGET_SHA = "eff5d630a9ed30a4f2b9dec853ea3d92ce526e5a00bbf980d540df27b72c4330"
VOLUME = "62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F"
LOGICAL = 2146996224
HDI = "/usr/bin/hdiutil"
DISKUTIL = "/usr/sbin/diskutil"
LAUNCHCTL = "/bin/launchctl"
JOBS = ("com.apple.fseventsd", "com.apple.metadata.mds")
WRITERS = ("fseventsd", "mds", "mds_stores", "mdworker", "mdworker_shared")


def need(condition, reason):
    if not condition:
        raise ValueError(reason)


def run(*args):
    return subprocess.check_output([str(a) for a in args], stderr=subprocess.PIPE)


def active_watchers():
    active = []
    for name in WRITERS:
        result = subprocess.run(["/usr/bin/pgrep", "-x", name], capture_output=True)
        need(result.returncode in (0, 1), f"pgrep could not inspect {name}")
        if result.returncode == 0:
            active.append(name)
    return active


@contextmanager
def quiet_vm():
    changed = []
    try:
        for label in JOBS:
            target = "system/" + label
            plist = Path("/System/Library/LaunchDaemons") / (label + ".plist")
            need(plist.is_file(), f"missing restoration plist for {target}")
            run(LAUNCHCTL, "print", target)
        for label in JOBS:
            target = "system/" + label
            try:
                run(LAUNCHCTL, "bootout", target)
            except subprocess.CalledProcessError as exc:
                raise ValueError(f"bootout {target}: {exc.stderr.decode(errors='replace').strip()}") from None
            changed.append(label)
        limit = time.monotonic() + 8
        while (active := active_watchers()) and time.monotonic() < limit:
            time.sleep(0.2)
        need(not active, "VM filesystem watchers still running: " + ", ".join(active))
        print("VM: FSEvents and Spotlight jobs unloaded; writer processes absent", flush=True)
        yield
        active = active_watchers()
        need(not active, "VM filesystem watchers restarted: " + ", ".join(active))
    finally:
        errors = []
        for label in reversed(changed):
            plist = Path("/System/Library/LaunchDaemons") / (label + ".plist")
            try:
                run(LAUNCHCTL, "bootstrap", "system", plist)
                run(LAUNCHCTL, "print", "system/" + label)
            except subprocess.CalledProcessError as exc:
                errors.append(f"{label}: {exc.stderr.decode(errors='replace').strip()}")
        need(not errors, "VM service restoration failed: " + "; ".join(errors))
        if changed:
            print("VM: original launchd jobs restored", flush=True)


def file_sha(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def expand(seed, raw):
    logical, extents = regions(seed)
    need(logical == LOGICAL, "logical size")
    with raw.open("xb") as f:
        f.truncate(logical)
        for off, data in extents:
            f.seek(off)
            f.write(data)
    return logical_hash(logical, extents)


@contextmanager
def attached(img, mount=None, readonly=True):
    mode = ("-nomount",) if mount is None else ("-mountpoint", mount)
    raw = plistlib.loads(run(HDI, "attach", "-plist", "-nobrowse", "-owners", "on",
                             "-imagekey", "diskimage-class=CRawDiskImage",
                             *(("-readonly",) if readonly else ()), *mode, img))
    dev = next(x["dev-entry"] for x in raw["system-entities"]
               if re.fullmatch(r"/dev/disk[0-9]+", x["dev-entry"]))
    try:
        if mount is not None:
            info = plistlib.loads(run(DISKUTIL, "info", "-plist", mount))
            need(info["VolumeUUID"] == VOLUME and info["MountPoint"] == str(mount)
                 and info["GlobalPermissionsEnabled"]
                 and bool(os.statvfs(mount).f_flag & os.ST_RDONLY) == readonly,
                 "unexpected Data mount identity, ownership or mode")
        yield dev
    finally:
        run(HDI, "detach", dev)


def inventory(root):
    rows = {}
    paths = [root]
    def walk_error(error):
        raise error
    for path, dirs, files in os.walk(root, followlinks=False, onerror=walk_error):
        paths.extend(Path(path) / name for name in dirs + files)
    for f in paths:
        s = f.lstat()
        file_hash = None
        link = None
        if stat.S_ISREG(s.st_mode):
            file_hash = file_sha(f)
        elif stat.S_ISLNK(s.st_mode):
            link = os.readlink(f)
        names = run("/usr/bin/xattr", "-s", f).decode().splitlines()
        xattrs = {name: hashlib.sha256(bytes.fromhex(run(
            "/usr/bin/xattr", "-p", "-s", "-x", name, f).decode())).hexdigest() for name in names}
        acl = run("/bin/ls", "-lde", f).decode().splitlines()[1:]
        rows[str(f.relative_to(root))] = dict(mode=s.st_mode, uid=s.st_uid, gid=s.st_gid, flags=s.st_flags,
            ino=s.st_ino, nlink=s.st_nlink, size=s.st_size, mtime=s.st_mtime_ns, ctime=s.st_ctime_ns,
            birthtime=s.st_birthtime, content=file_hash, link=link, xattrs=xattrs, acl=acl)
    return rows


def main(work):
    original = (work / "input.dbr").read_bytes()
    need(hashlib.sha256(original).hexdigest() == SEED_SHA, "r13 seed pin")
    base, edited, roundtrip = (work / n for n in ("original.raw", "edited.raw", "roundtrip.raw"))
    mount = work / "mount"
    mount.mkdir()
    need(expand(original, base) == RAW_SHA, "r13 raw identity")
    # APFS clone of the exact original raw; no copied filesystem tree or new UUID.
    run("/bin/cp", "-c", base, edited)
    with attached(base, mount):
        before = inventory(mount)
    marker = before[str(TARGET)]
    need((marker["mode"], marker["uid"], marker["gid"], marker["content"]) ==
         (0o100644, 501, 501, TARGET_SHA), "unexpected migration plist")
    with attached(edited, mount, readonly=False):
        path = mount / TARGET
        need(stat.S_ISREG(path.lstat().st_mode), "target is not a regular file")
        path.unlink()
    seed = work / "scratch-data.img"
    pack(edited, seed)
    data = seed.read_bytes()
    raw_sha = expand(data, roundtrip)
    need(file_sha(edited) == raw_sha, "DBR roundtrip raw mismatch")
    with attached(roundtrip) as dev:
        (work / "fsck.txt").write_bytes(run("/sbin/fsck_apfs", "-n", dev))
    with attached(roundtrip, mount):
        after = inventory(mount)
    for name, rows in (("before", before), ("after", after)):
        (work / (name + ".json")).write_text(json.dumps(rows, sort_keys=True, indent=2) + "\n")
    changed = {p: sorted(k for k, v in before[p].items() if after[p][k] != v)
               for p in before.keys() & after.keys() if before[p] != after[p]}
    added, removed = sorted(after.keys() - before.keys()), sorted(before.keys() - after.keys())
    ok = (not added and removed == [str(TARGET)] and set(changed) <= {str(TARGET.parent)}
          and all(set(fields) <= {"nlink", "size", "mtime", "ctime"} for fields in changed.values()))
    report = dict(ok=ok, volume=VOLUME, logical_bytes=LOGICAL, raw_sha256=raw_sha,
                  before=dict(bytes=len(original), sha256=SEED_SHA),
                  after=dict(bytes=len(data), sha256=hashlib.sha256(data).hexdigest()),
                  inventory_counts=[len(before), len(after)], added=added, removed=removed, changed=changed)
    (work / "report.json").write_text(json.dumps(report, sort_keys=True, indent=2) + "\n")
    need(ok, f"not a single-variable filesystem change: added={added}, removed={removed}, changed={changed}")


if __name__ == "__main__":
    need(sys.platform == "darwin" and os.getuid() == 0, "requires macOS guest root")
    with quiet_vm():
        main(Path(sys.argv[1]).resolve())
