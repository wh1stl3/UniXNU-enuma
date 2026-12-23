#!/usr/bin/env python3
"""Combine generated XNU and candidate object filelists without linking."""

import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import tarfile


REPLACEMENTS = {
    "osfmk/DEVELOPMENT/ipc_kmsg.o": "ipc_kmsg.o",
    "osfmk/DEVELOPMENT/mach_msg.o": "mach_msg.o",
    "osfmk/DEVELOPMENT/debug.o": "debug.o",
    "osfmk/DEVELOPMENT/vm_fault.o": "vm_fault.o",
    "bsd/DEVELOPMENT/bsd_init.o": "bsd_init.o",
    "bsd/DEVELOPMENT/kdebug.o": "kdebug.o",
    "bsd/DEVELOPMENT/kern_exit.o": "kern_exit.o",
    "bsd/DEVELOPMENT/ubc_subr.o": "ubc_subr.o",
    "bsd/DEVELOPMENT/vm_unix.o": "vm_unix.o",
    "libkern/DEVELOPMENT/OSKext.cpo": "OSKext.cpo",
    "iokit/DEVELOPMENT/IOUserClient.cpo": "IOUserClient.cpo",
    "iokit/DEVELOPMENT/IOMemoryDescriptor.cpo": "IOMemoryDescriptor.cpo",
    "iokit/DEVELOPMENT/IOKitBSDInit.cpo": "IOKitBSDInit.cpo",
    "pexpert/DEVELOPMENT/pe_init.o": "pe_init.o",
    "osfmk/DEVELOPMENT/video_console.o": "video_console.o",
    "bsd/DEVELOPMENT/kern_exec.o": "kern_exec.o",
    "bsd/DEVELOPMENT/sys_ulock.o": "sys_ulock.o",
    "bsd/DEVELOPMENT/kern_descrip.o": "kern_descrip.o",
    "bsd/DEVELOPMENT/bind_vfsops.o": "bind_vfsops.o",
    "bsd/DEVELOPMENT/vfs_lookup.o": "vfs_lookup.o",
    "bsd/DEVELOPMENT/vfs_attrlist.o": "vfs_attrlist.o",
    "bsd/DEVELOPMENT/kern_memorystatus.o": "kern_memorystatus.o",
    "bsd/DEVELOPMENT/kern_trustcache.o": "kern_trustcache.o",
    "osfmk/DEVELOPMENT/cpu.o": "cpu.o",
    "osfmk/DEVELOPMENT/pmap.o": "pmap.o",
    "osfmk/DEVELOPMENT/pmap_data.o": "pmap_data.o",
    "osfmk/DEVELOPMENT/pmap_cs.o": "pmap_cs.o",
    "osfmk/DEVELOPMENT/pmap_iommu.o": "pmap_iommu.o",
    "osfmk/DEVELOPMENT/pmap_misc.o": "pmap_misc.o",
    "osfmk/DEVELOPMENT/pmap_ppl_interface.o": "pmap_ppl_interface.o",
    "osfmk/DEVELOPMENT/arm_vm_init.o": "arm_vm_init.o",
    "osfmk/DEVELOPMENT/machine_routines.o": "machine_routines.o",
    "osfmk/DEVELOPMENT/sleh.o": "sleh.o",
    "osfmk/DEVELOPMENT/ipc_kobject.o": "ipc_kobject.o",
}
INSERT_AFTER = "bsd/DEVELOPMENT/kern_exec.o"
INSERTIONS = ("EnumaDataArkv.o", "EnumaDataArk.o", "EnumaDataArkMetadata.o")


def digest(stream):
    h = hashlib.sha256()
    while block := stream.read(1024 * 1024):
        h.update(block)
    return h.hexdigest()


def file_digest(path):
    with path.open("rb") as stream:
        return digest(stream)


def checked_name(name, prefix):
    path = PurePosixPath(name)
    if (str(path) != name or path.is_absolute() or "\\" in name
            or ".." in path.parts or not name.startswith(prefix)):
        raise ValueError(f"invalid archived path: {name}")
    return name


def xnu_inputs(archive_path, list_path, manifest_path):
    manifest = json.loads(manifest_path.read_text())
    entries = manifest["objects"]
    if manifest["scope"] != "xnu-base-objects" or manifest["object_count"] != len(entries):
        raise ValueError("unexpected XNU object manifest")
    expected = {}
    for entry in entries:
        name = checked_name(entry["path"], "objects/")
        if name in expected:
            raise ValueError(f"duplicate XNU object: {name}")
        expected[name] = entry["sha256"]
    lines = list_path.read_text().splitlines()
    if not lines or lines != list(expected):
        raise ValueError("XNU filelist differs from its object manifest")
    for entry in manifest["metadata"]:
        name = checked_name(entry["path"], "metadata/")
        if name in expected:
            raise ValueError(f"duplicate XNU metadata: {name}")
        expected[name] = entry["sha256"]
    records = {"compile-records/" + name[len("objects/"):] + ".json" for name in lines}
    seen = set()
    with tarfile.open(archive_path, "r:") as archive:
        for member in archive:
            if member.name in seen or not member.isfile():
                raise ValueError(f"duplicate or non-file XNU archive member: {member.name}")
            seen.add(member.name)
            if member.name in expected:
                if digest(archive.extractfile(member)) != expected[member.name]:
                    raise ValueError(f"XNU archive digest mismatch: {member.name}")
            elif member.name not in records:
                raise ValueError(f"unexpected XNU archive member: {member.name}")
    if seen != set(expected) | records:
        raise ValueError("missing XNU archive member")
    return lines, {entry["path"]: entry["sha256"] for entry in entries}


def candidate_inputs(paths):
    *files, manifest_path = paths
    manifest = json.loads(manifest_path.read_text())
    if (manifest["scope"] != "candidate-components"
            or manifest["link_closure_complete"] is not False
            or len(manifest["files"]) != len(files)):
        raise ValueError("unexpected candidate component manifest")
    result = {}
    for entry, path in zip(manifest["files"], files, strict=True):
        name = entry["name"]
        if path.name != name or name in result or file_digest(path) != entry["sha256"]:
            raise ValueError(f"candidate component mismatch: {name}")
        result[name] = (path, entry["sha256"])
    return result


def merge(lines, base_hashes, candidates):
    if len(lines) != len(set(lines)):
        raise ValueError("duplicate XNU filelist entry")
    pending = {"objects/" + source: target for source, target in REPLACEMENTS.items()}
    merged = []
    changes = []
    for source in lines:
        if source not in pending:
            merged.append(source)
            continue
        name = pending.pop(source)
        if name not in candidates:
            raise ValueError(f"missing replacement candidate: {name}")
        target = "candidate/" + name
        merged.append(target)
        changes.append({"source": source, "source_sha256": base_hashes[source],
                        "target": target, "target_sha256": candidates[name][1]})
        if source == "objects/" + INSERT_AFTER:
            for inserted in INSERTIONS:
                if inserted not in candidates:
                    raise ValueError(f"missing inserted candidate: {inserted}")
                merged.append("candidate/" + inserted)
    if pending:
        raise ValueError("missing XNU replacement site: " + next(iter(pending)))
    if len(merged) != len(set(merged)):
        raise ValueError("duplicate merged filelist entry")
    return merged, changes


def build(output, xnu_paths, component_paths):
    lines, hashes = xnu_inputs(*xnu_paths)
    candidates = candidate_inputs(component_paths)
    merged, changes = merge(lines, hashes, candidates)
    names = tuple(REPLACEMENTS.values()) + INSERTIONS
    output.mkdir()
    (output / "link.filelist").write_text("".join(line + "\n" for line in merged))
    with tarfile.open(output / "candidate-objects.tar", "w") as archive:
        for name in names:
            source = candidates[name][0]
            info = archive.gettarinfo(str(source), arcname="candidate/" + name)
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = ""
            with source.open("rb") as stream:
                archive.addfile(info, stream)
    after = ("kern_exec.o", *INSERTIONS[:-1])
    manifest = {"scope": "candidate-xnu-filelist", "link_closure_complete": False,
                "base_object_count": len(lines), "object_count": len(merged),
                "replacements": changes,
                "insertions": [{"after": "candidate/" + previous,
                                "path": "candidate/" + name,
                                "sha256": candidates[name][1]}
                               for previous, name in zip(after, INSERTIONS, strict=True)]}
    (output / "filelist.json").write_text(json.dumps(manifest, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--components", type=Path, nargs="+", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.output, args.xnu, args.components)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError) as exc:
        raise SystemExit(str(exc))
