#!/usr/bin/env python3
import argparse
import importlib.util
import json
from pathlib import Path
import re
import stat
import sys

DEVICE = Path(__file__).resolve().parents[2]
BASE_SCRIPT = DEVICE / "candidates/seed-migration-only-20261130/build.py"
spec = importlib.util.spec_from_file_location("migration_build", BASE_SCRIPT)
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)
TARGETS = {"mobile/Library/FrontBoard", "mobile/Library/MobileInstallation"}
PARENT = "mobile/Library"
NEW = {"bytes": 2302096, "sha256": "3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5"}
RAW_SHA = "396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67"


def audit_guest(guest):
    report, before, after = (json.loads((guest / n).read_text())
                             for n in ("report.json", "before.json", "after.json"))
    builder.need(report["ok"] is True and report["volume"] == builder.VOL
                 and report["before"] == builder.OLD and report["after"] == builder.NEW
                 and report["logical_bytes"] == 2146996224
                 and report["raw_sha256"] == RAW_SHA, "guest receipt pin")
    builder.need(after.keys() - before.keys() == TARGETS and not before.keys() - after.keys(),
                 "unexpected added or removed paths")
    builder.need(all((after[p]["mode"], after[p]["uid"], after[p]["gid"]) ==
                     (stat.S_IFDIR | 0o755, 501, 501) for p in TARGETS), "directory metadata")
    changed = {p: sorted(k for k, v in before[p].items() if after[p].get(k) != v)
               for p in before if after[p] != before[p]}
    builder.need(changed == report["changed"] and set(changed) <= {PARENT}
                 and all(set(k) <= {"nlink", "size", "mtime", "ctime"} for k in changed.values()),
                 "unexpected existing entry changes")
    fsck = (guest / "fsck.txt").read_text()
    builder.need(builder.VOL + " appears to be OK." in fsck
                 and re.search(r"The container .* appears to be OK\.", fsck), "guest fsck")
    seed = guest / "scratch-data.img"
    builder.need({"bytes": seed.stat().st_size, "sha256": builder.digest(seed)} == builder.NEW,
                 "seed receipt mismatch")
    sys.path.insert(0, str(builder.BASE / "drivers/DarwinBoot/Test"))
    from packed_ramdisk import inspect
    meta, _ = inspect(seed)
    builder.need(meta["packed"] and meta["bytes"] == report["logical_bytes"]
                 and meta["sha256"] == report["raw_sha256"], "DBR logical readback")
    return seed


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("out", type=Path)
    parser.add_argument("--guest", type=Path, default=DEVICE / "out/seed-ls-directories-20261201-guest")
    parser.add_argument("--pass2", type=Path)
    args = parser.parse_args()
    builder.NEW = NEW
    builder.audit_guest = audit_guest
    builder.build(args.guest, args.out.resolve(), args.pass2)
