#!/usr/bin/env python3
"""Recheck the three generated bindings against the final linked prelink."""

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tarfile


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = DEVICE.parent / "external/enuma-full-ext/display-legacy-20261208"
DONOR_SHA = "f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7"
ENTRYPOINTS = ("_native_legacy_display_probe", "_native_legacy_display_late_probe",
               "_enuma_hid_standin_start", "_enuma_bp_display_sample",
               "_enuma_hid_digitizer_sample", "_sheng_pmgr_run")
MEMBERS = {
    "display": ("display-base/result.json", "display-live/NativeLegacyDisplay.o",
                "display-live/NativeLegacyDisplay.late.o"),
    "hid": ("hid/result.json", "hid/NativeHidInput.o", "hid/NativeHidInput.late.o"),
    "pmgr": ("pmgr-report.json", "pmgr-contract.json"),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unpack(path, root, group):
    with tarfile.open(path, "r:") as archive:
        members = archive.getmembers()
        require(len(members) == len(MEMBERS[group])
                and {item.name for item in members} == set(MEMBERS[group])
                and all(item.isfile() for item in members), f"{group} audit bundle differs")
        archive.extractall(root, filter="data")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def read_at(raw, image, address, size, backed_offset):
    offset = backed_offset(image["segments"], address, size, len(raw))
    return raw[offset:offset + size]


def checked(label, values):
    failures = [item for item in values if not item[1]]
    if failures:
        raise ValueError(f"{label}: {failures[0][0]}")
    return {"checked": len(values), "passed": len(values), "first_failure": None}


def audit(args):
    args.output.mkdir()
    for group in MEMBERS:
        unpack(getattr(args, group)[2], args.output, group)
    sys.path[:0] = [str(BASE / "kits/XnuPrelink"), str(BASE / "scripts")]
    from native_prelink import macho, backed_offset, exports
    hid = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))
    wrapper = load("enuma_display_wrapper",
                   DEVICE / "candidates/bootprogress-20261125/build-enuma-gop-legacy.py")
    builder = wrapper.load_builder(SOURCE, args.output, args.final_prelink[1], True)
    paths = (args.first_native[0], args.first_prelink[0], args.final_native[0], args.final_prelink[0])
    raws = [path.read_bytes() for path in paths]
    images = [macho(raw) for raw in raws]
    names = []
    for raw, image in zip(raws, images, strict=True):
        _, symbols = hid["symbols"](raw, image)
        missing = [name for name, kind, _, _ in symbols if not kind & 0xe0 and not kind & 0x0e]
        require(not missing, "undefined symbol including weak: " + (missing[0] if missing else ""))
        names.append({name: va for name, kind, _, va in symbols if not kind & 0xe0 and kind & 0x0e})
    first_native, first, final_native, final = names
    first_native_raw, first_raw, final_native_raw, final_raw = raws
    first_native_info, first_info, final_native_info, final_info = images
    final_exports = {name: va for va, group in exports(final_raw, final_info).items() for name in group}
    def read(raw, image, address, size):
        return read_at(raw, image, address, size, backed_offset)
    def pointer(address):
        return struct.unpack("<Q", read(final_raw, final_info, address, 8))[0]
    first_plan = json.loads(args.first_prelink[1].read_text())
    plan = json.loads(args.final_prelink[1].read_text())
    first_link_report = json.loads(args.first_native[2].read_text())
    final_link_report = json.loads(args.final_native[2].read_text())
    require(first_link_report["bootstrap_only"] is True
            and first_link_report["sha256"] == hashlib.sha256(first_native_raw).hexdigest()
            and final_link_report["bootstrap_placeholders_included"] is False
            and final_link_report["sha256"] == hashlib.sha256(final_native_raw).hexdigest(),
            "native link report binding differs")
    for report, native, candidate in ((first_plan, first_native_raw, first_raw),
                                       (plan, final_native_raw, final_raw)):
        require(report["native_sha256"] == hashlib.sha256(native).hexdigest()
                and report["candidate_sha256"] == hashlib.sha256(candidate).hexdigest()
                and report["original_sha256"] == DONOR_SHA, "prelink report binding differs")
    for key in ("components", "codeless_components", "original_executable_sha256"):
        require(plan[key] == first_plan[key], "prelink component drift: " + key)
    entries = {}
    for name in ENTRYPOINTS:
        word = struct.unpack("<I", read(final_native_raw, final_native_info, final_native[name], 4))[0]
        require(word & 0xffe0001f != 0xd4200000, "bootstrap trap remains: " + name)
        entries[name] = {"address": hex(final_native[name]), "first_instruction": hex(word)}
    drift = {}
    for label, before, after, old_names, new_names in (
            ("native", first_native_info, final_native_info, first_native, final_native),
            ("prelink", first_info, final_info, first, final)):
        drift[label] = {}
        for segment in ("__TEXT", "__TEXT_EXEC"):
            old, = [s for s in before["segments"] if s["name"] == segment]
            new, = [s for s in after["segments"] if s["name"] == segment]
            drift[label][segment] = {"first": hex(old["va"]), "second": hex(new["va"]),
                                     "delta": new["va"] - old["va"],
                                     "first_size": hex(old["size"]), "second_size": hex(new["size"])}
        drift[label]["__start"] = {"first": hex(old_names["__start"]), "second": hex(new_names["__start"]),
                                   "delta": new_names["__start"] - old_names["__start"]}
    old = json.loads((args.output / "display-base/result.json").read_text())["abi"]
    current = builder["qualify"](args.final_prelink[0])
    require(old["candidate_sha256"] == hashlib.sha256(first_raw).hexdigest(),
            "display bindings use a different first prelink")
    require(old["checks"] == current["checks"] and old["pure"] == current["pure"],
            "display donor instruction or abstract-slot drift")
    display_slots = old["compiled_vtable_symbols"]
    require(len(display_slots) == 358, "display slot count differs")
    display_actual = [pointer(final["__ZTV19NativeLegacyDisplay"] + 16 + i * 8) for i in range(358)]
    display = {
        "linked_slots": checked("display linked slots",
                                [(i, final.get(name) == display_actual[i])
                                 for i, name in enumerate(display_slots)]),
        "private_targets": checked("display private targets",
                                   [(i, old["methods"][i] == current["methods"][i])
                                    for i in range(168, 358) if i not in current["pure"]]),
        "native_exports": checked("display native exports",
                                  [(i, final_exports.get(name) == current["methods"][i])
                                   for i, name in enumerate(display_slots)
                                   if i < 168 and not name.startswith(("__ZN19NativeLegacyDisplay",
                                                                        "__ZNK19NativeLegacyDisplay"))]),
        "absolute_bindings": checked("display bindings",
                                     [(name, final_native.get(name) == value and final.get(name) == value)
                                      for name, value in old["bindings"].items()]),
    }
    hid_report = json.loads((args.output / "hid/result.json").read_text())
    require(hid_report["first_prelink_sha256"] == hashlib.sha256(first_raw).hexdigest(),
            "HID bindings use a different first prelink")
    hid_methods = hid["check_donor"](args.final_prelink[0], plan)[1]
    owned, slots = set(hid_report["owned"]), hid_report["slots"]
    require(len(slots) == 207, "HID slot count differs")
    hid_actual = [pointer(final["__ZTV14NativeHidInput"] + 16 + i * 8) for i in range(207)]
    hid_result = {
        "linked_slots": checked("HID slots", [(i, hid_actual[i] ==
            (final.get(name) if i in owned else hid_methods[i])) for i, name in enumerate(slots)]),
        "absolute_bindings": checked("HID bindings", [(name, final_native.get(name) == int(value, 16)
            and final.get(name) == int(value, 16)) for name, value in hid_report["bindings"].items()]),
    }
    pmgr_report = json.loads((args.output / "pmgr-report.json").read_text())
    pmgr_slots = pmgr_report["virtual_entries"]
    require(len(pmgr_slots) == 340, "PMGR slot count differs")
    contract = json.loads((args.output / "pmgr-contract.json").read_text())["enuma_dependency"]["inputs"]
    require(contract["candidate"]["sha256"] == hashlib.sha256(first_raw).hexdigest()
            and contract["manifest"]["sha256"] == hashlib.sha256(args.first_prelink[1].read_bytes()).hexdigest()
            and contract["donor"]["sha256"] == DONOR_SHA, "PMGR bindings use different first-pass inputs")
    pmgr_actual = [pointer(final["__ZTV18ShengPlatformPower"] + 16 + i * 8) for i in range(340)]
    pmgr = {
        "linked_slots": checked("PMGR slots", [(i, pmgr_actual[i] == final.get(name))
                                                for i, name in enumerate(pmgr_slots)]),
        "native_parent_slots": checked("PMGR parent slots", [(i, pmgr_actual[i] ==
            pointer(final["__ZTV6IOPMGR"] + 16 + i * 8)) for i in range(168) if i not in (0, 1, 7)]),
        "absolute_bindings": checked("PMGR bindings", [(name, final_native.get(name) == int(value, 16)
            and final.get(name) == int(value, 16)) for name, value in pmgr_report["bindings"].items()]),
    }
    for group, stem in (("display-live", "NativeLegacyDisplay"), ("hid", "NativeHidInput")):
        before = (args.output / group / (stem + ".o")).read_bytes()
        after = (args.output / group / (stem + ".late.o")).read_bytes()
        a, = [section for section in hid["sections"](macho(before)) if section["name"] == "__text"]
        b, = [section for section in hid["sections"](macho(after)) if section["name"] == "__text"]
        require(before[a["fileoff"]:a["fileoff"] + a["size"]] ==
                after[b["fileoff"]:b["fileoff"] + b["size"]], group + " late-init text changed")
    bsd = subprocess.check_output(["/usr/bin/llvm-objdump", "-d", "--disassemble-symbols=_bsd_init",
                                   args.final_native[0]], text=True)
    pmgr["bsd_init_references_run"] = "<_sheng_pmgr_run>" in bsd
    require(not pmgr["bsd_init_references_run"], "unexpected PMGR startup hook")
    report = {"status": "self-checked", "release_allowed": False, "pmgr_lifecycle_audited": False,
              "pmgr_startup_hook_enabled": False, "address_drift": drift, "entrypoints": entries,
              "display": display, "hid": hid_result, "pmgr": pmgr,
              "images": {name: hashlib.sha256(raw).hexdigest() for name, raw in
                         zip(("first_native", "first_prelink", "second_native", "second_prelink"), raws, strict=True)},
              "binding_artifacts": {name: {"object_sha256": hashlib.sha256(paths[0].read_bytes()).hexdigest(),
                                            "archive_sha256": hashlib.sha256(paths[1].read_bytes()).hexdigest()}
                                    for name, paths in (("display", args.display), ("hid", args.hid),
                                                        ("pmgr", args.pmgr))}}
    (args.output / "abi-audit.json").write_text(json.dumps(report, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    for name, count in (("first-native", 3), ("first-prelink", 2), ("final-native", 3),
                        ("final-prelink", 2), ("display", 3), ("hid", 3), ("pmgr", 3)):
        parser.add_argument("--" + name, required=True, type=Path, nargs=count)
    args = parser.parse_args()
    try:
        audit(args)
    except (OSError, ValueError, KeyError, AssertionError, tarfile.TarError,
            subprocess.SubprocessError) as exc:
        parser.exit(1, str(exc) + "\n")


if __name__ == "__main__":
    main()
