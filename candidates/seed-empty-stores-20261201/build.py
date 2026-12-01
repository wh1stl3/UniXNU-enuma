#!/usr/bin/env python3
import argparse
import importlib.util
import json
from pathlib import Path
import re
import stat
import sys

DEVICE = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location(
    "migration_build", DEVICE / "candidates/seed-migration-only-20261130/build.py")
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)
BASELINE = {"bytes": 2302096, "sha256": "3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5"}
NEW = {"bytes": 2400400, "sha256": "bef99f9dfbfc81914557774edbdb79859607cc8c7d077ad4e9e8e032e333e9dc"}
RAW_SHA = "b0ca01e0a1d7183d2f3463565135568e135e9635d7e5d75f11fac0ecfefa1d0c"
TARGETS = {"db/lsd/com.apple.LaunchServices-05028-v2.csstore",
           "mobile/Library/FrontBoard/applicationState.db"}
PARENTS = {p.rsplit("/", 1)[0] for p in TARGETS}


def audit_guest(guest):
    report, before, after = (json.loads((guest / n).read_text())
                             for n in ("report.json", "before.json", "after.json"))
    builder.need(report["ok"] is True and report["volume"] == builder.VOL
                 and report["before"] == BASELINE and report["after"] == NEW
                 and report["logical_bytes"] == 2146996224
                 and report["raw_sha256"] == RAW_SHA, "guest receipt pin")
    builder.need(after.keys() - before.keys() == TARGETS and not before.keys() - after.keys(),
                 "unexpected added or removed paths")
    builder.need(all((after[p]["mode"], after[p]["uid"], after[p]["gid"], after[p]["size"]) ==
                     (stat.S_IFREG | 0o644, 501, 501, 0) for p in TARGETS), "file metadata")
    changed = {p: sorted(k for k, v in before[p].items() if after[p].get(k) != v)
               for p in before if after[p] != before[p]}
    builder.need(changed == report["changed"] and set(changed) <= PARENTS
                 and all(set(k) <= {"nlink", "size", "mtime", "ctime"} for k in changed.values()),
                 "unexpected existing entry changes")
    fsck = (guest / "fsck.txt").read_text()
    builder.need(builder.VOL + " appears to be OK." in fsck
                 and re.search(r"The container .* appears to be OK\.", fsck), "guest fsck")
    seed = guest / "scratch-data.img"
    builder.need({"bytes": seed.stat().st_size, "sha256": builder.digest(seed)} == NEW,
                 "seed receipt mismatch")
    sys.path.insert(0, str(builder.BASE / "drivers/DarwinBoot/Test"))
    from packed_ramdisk import inspect
    meta, _ = inspect(seed)
    builder.need(meta["packed"] and meta["bytes"] == report["logical_bytes"]
                 and meta["sha256"] == RAW_SHA, "DBR logical readback")
    return seed


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("out", type=Path)
    parser.add_argument("--guest", type=Path, default=DEVICE / "out/seed-empty-stores-20261201-http")
    parser.add_argument("--pass2", type=Path)
    args = parser.parse_args()
    builder.NEW = NEW
    builder.audit_guest = audit_guest
    builder.build(args.guest, args.out.resolve(), args.pass2)
