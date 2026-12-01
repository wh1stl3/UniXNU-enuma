#!/usr/bin/env python3
import hashlib
import json
import os
from pathlib import Path
import stat
import sys

import guest_base as base
from packed_ramdisk import pack

BASE_SHA = "3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5"
RAW_SHA = "396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67"
TARGETS = (
    "db/lsd/com.apple.LaunchServices-05028-v2.csstore",
    "mobile/Library/FrontBoard/applicationState.db",
)
PARENTS = {str(Path(p).parent) for p in TARGETS}


def main(work):
    original = (work / "input.dbr").read_bytes()
    base.need(hashlib.sha256(original).hexdigest() == BASE_SHA, "baseline packed pin")
    raw, edited, roundtrip = (work / n for n in ("original.raw", "edited.raw", "roundtrip.raw"))
    mount = work / "mount"
    mount.mkdir()
    base.need(base.expand(original, raw) == RAW_SHA, "baseline logical pin")
    base.run("/bin/cp", "-c", raw, edited)
    with base.attached(raw, mount):
        before = base.inventory(mount)
    base.need(all(p not in before and p.rsplit("/", 1)[0] in before for p in TARGETS),
              "targets must be absent and parents present")
    with base.attached(edited, mount, readonly=False):
        for target in TARGETS:
            path = mount / target
            with path.open("xb"):
                pass
            os.chown(path, 501, 501)
            os.chmod(path, 0o644)
    seed = work / "scratch-data.img"
    pack(edited, seed)
    data = seed.read_bytes()
    raw_sha = base.expand(data, roundtrip)
    base.need(base.file_sha(edited) == raw_sha, "DBR roundtrip raw mismatch")
    with base.attached(roundtrip) as dev:
        (work / "fsck.txt").write_bytes(base.run("/sbin/fsck_apfs", "-n", dev))
    with base.attached(roundtrip, mount):
        after = base.inventory(mount)
    for name, rows in (("before", before), ("after", after)):
        (work / (name + ".json")).write_text(json.dumps(rows, sort_keys=True, indent=2) + "\n")
    added, removed = sorted(after.keys() - before.keys()), sorted(before.keys() - after.keys())
    changed = {p: sorted(k for k, v in before[p].items() if after[p][k] != v)
               for p in before.keys() & after.keys() if before[p] != after[p]}
    metadata = all((after[p]["mode"], after[p]["uid"], after[p]["gid"], after[p]["size"]) ==
                   (stat.S_IFREG | 0o644, 501, 501, 0) for p in TARGETS)
    ok = (added == sorted(TARGETS) and not removed and metadata and set(changed) <= PARENTS
          and all(set(fields) <= {"nlink", "size", "mtime", "ctime"} for fields in changed.values()))
    report = dict(ok=ok, volume=base.VOLUME, logical_bytes=base.LOGICAL, raw_sha256=raw_sha,
                  before=dict(bytes=len(original), sha256=BASE_SHA),
                  after=dict(bytes=len(data), sha256=hashlib.sha256(data).hexdigest()),
                  inventory_counts=[len(before), len(after)], added=added, removed=removed, changed=changed)
    (work / "report.json").write_text(json.dumps(report, sort_keys=True, indent=2) + "\n")
    base.need(ok, f"unexpected inventory change: added={added}, removed={removed}, changed={changed}")


if __name__ == "__main__":
    base.need(sys.platform == "darwin" and os.getuid() == 0, "requires macOS guest root")
    with base.quiet_vm():
        main(Path(sys.argv[1]).resolve())
