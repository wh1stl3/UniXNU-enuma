#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-only SYS 179 probe and boot-time kdebug configuration."""
import importlib.util
import json
import os
import re
import shutil
import struct
import sys
import tomllib
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
ARGS = [arg for arg in sys.argv[1:] if not arg.startswith("--")]
OUT = Path(ARGS[0]).resolve() if ARGS else DEV / "out/bb-kdebug-trace-20261128-r1"
PASS2 = "--pass2" in sys.argv
OLD_RECIPE = DEV / "candidates/bb-kdebug-20261128/build.py"
OLD_RECIPE_SHA = "61ba6c46bf299e76111dda1ab6d11aa31a009970f79140e15315ee1623bb0c38"
TRACE_ARGS = ["trace=1", "trace_wrap=1", "trace_typefilter=S0x2b8a"]
CODES = (0x2b8a00d1, 0x2b8a00d2, 0x2b8a00dd, 0x2b8a00de)
EPOCH = 315532800


def load():
    spec = importlib.util.spec_from_file_location("prior_bb_recipe", OLD_RECIPE)
    old = importlib.util.module_from_spec(spec)
    saved = sys.argv
    sys.argv = [str(OLD_RECIPE), str(OUT)] + (["--pass2"] if PASS2 else [])
    try:
        spec.loader.exec_module(old)
    finally:
        sys.argv = saved
    old.HERE = HERE
    old.FORMATS[-1] = "BB seq(last16): %s"
    panel, recipe = old.load()
    recipe.need(recipe.sha(OLD_RECIPE) == OLD_RECIPE_SHA, "prior recipe drift")
    return old, panel, recipe


def stage(old, recipe):
    need = recipe.need
    for path, expected in old.INPUTS.items():
        need(recipe.sha(path) == expected, "input drift: " + str(path))
    for name, expected in old.PANEL_FILES.items():
        need(recipe.sha(old.BASE / name) == expected, "panel input drift: " + name)
        shutil.copyfile(old.BASE / name, OUT / name)
    for name in ("bb-trace.h", "bb-trace.inc", "panel-bb.inc"):
        shutil.copyfile(HERE / name, OUT / name)
    shutil.copyfile(old.BASE / "kern_exit.o", OUT / "kern_exit.o")

    source = old.KDEBUG_SOURCE.read_text()
    anchor = ("// Support kdebug_trace(2).  64-bit arguments on K32 will get truncated\n")
    entry = ("kdebug_trace64(__unused struct proc *p, struct kdebug_trace64_args *uap,\n"
             "    __unused int32_t *retval)\n{\n")
    need(source.count(anchor) == 1 and source.count(entry) == 1, "SYS 179 source anchors")
    updated = source.replace(anchor, '#include "bb-trace.inc"\n\n' + anchor)
    updated = updated.replace(entry, entry + "\tenuma_bb_observe(uap->code);\n")
    (OUT / "kdebug.c").write_text(updated)
    old.diff("kdebug.c", source, updated)

    source = (old.BASE / "sample.inc").read_text()
    include, call = '#include "panel.inc"\n', "\tpanel_once_reports(page);\n"
    need(source.count(include) == 1 and source.count(call) == 1, "panel anchors")
    updated = source.replace(include, include + '#include "panel-bb.inc"\n')
    updated = updated.replace(call, call + "\tpanel_bb_reports(page);\n")
    (OUT / "sample.inc").write_text(updated)
    old.diff("sample.inc", source, updated)


def configure_toml(recipe):
    need = recipe.need
    source = (OUT / "tmp/before-unixnu.toml").read_text()
    before = tomllib.loads(source)
    entries = [entry for entry in before["entry"] if entry["id"] == "xnu"]
    need(len(entries) == 1 and entries[0]["type"] == "xnu", "unique XNU entry")
    old_args = entries[0]["args"]
    need(not any(arg.split("=", 1)[0] in {a.split("=", 1)[0] for a in TRACE_ARGS}
                 for arg in old_args.split()), "trace args already present")
    anchor = 'args = "' + old_args + '"'
    need(source.count(anchor) == 1, "boot args source anchor")
    updated = source.replace(anchor, 'args = "' + old_args + " " + " ".join(TRACE_ARGS) + '"')
    after = tomllib.loads(updated)
    after["entry"][before["entry"].index(entries[0])]["args"] = old_args
    need(after == before, "unixnu.toml changed outside XNU args")
    path = OUT / "staged-unixnu.toml"
    path.write_text(updated)
    os.utime(path, (EPOCH, EPOCH))
    return path


def pack(old, recipe, base, env):
    need = recipe.need
    _, ref_header, ref_kernel, ram_start, ramdisk = base.extract_boot(old.BASE / "boot.img")
    image = OUT / "payload.img"
    image.write_bytes(ramdisk)
    before = recipe.member_hashes(base, image, "before")
    need(before == recipe.BASE_MEMBERS, "baseline member hashes")
    staged = OUT / "staged-kernel.macho"
    shutil.copyfile(OUT / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    config = configure_toml(recipe)
    for label, path, dest in (("write-kernel", staged, "Payloads/kernel.macho"),
                              ("write-unixnu", config, "unixnu.toml")):
        base.run(label, ["env", "MTOOLS_SKIP_CHECK=1", "TZ=UTC", "mcopy", "-o", "-m",
                         "-i", image, path, recipe.MEMBER + dest], env=env)
    after = recipe.member_hashes(base, image, "after")
    changed = sorted(name for name in before if before[name] != after[name])
    need(changed == ["Payloads/kernel.macho", "unixnu.toml"], "changed members: " + repr(changed))
    need(after["Payloads/kernel.macho"] == recipe.sha(OUT / "prelink.macho"), "kernel member hash")
    need(after["unixnu.toml"] == recipe.sha(config), "config member hash")

    fd = DEV.parent / "uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
    dtb = Path("/root/enuma-step10/inputs/enuma.dtb")
    need(recipe.sha(fd) == recipe.FD_SHA and recipe.sha(dtb) == recipe.DTB_SHA, "FD or DTB drift")
    from unixnu import bootimg
    from unixnu.cli import parser
    from unixnu.config import Context
    ctx = Context(parser().parse_args([
        "bootimg", "-D", str(DEV / "out/ufs-sm8250-fp-20261124-r65/device"),
        "--out", str(OUT / "work"),
        "--config", str(DEV / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"),
        "--local-module", "soc:sm8250=" + str(DEV.parent / "UniXNU-sm8250-common"),
    ]))
    boot = OUT / "boot.img"
    if boot.exists():
        boot.unlink()
    bootimg.build(ctx, DEV.parent / "uefi-enuma", fd, dtb, image, boot)
    report = json.loads((OUT / "boot.json").read_text())
    ref = json.loads((old.BASE / "boot.json").read_text())
    for key in ("fd_sha256", "dtb_sha256", "kernel_sha256", "ramdisk_bytes",
                "header_version", "kernel_address", "tags_address", "shim_bytes"):
        need(report[key] == ref[key], "boot report field changed: " + key)
    need(report["image_sha256"] == recipe.sha(boot), "boot report image hash")
    need(boot.stat().st_size == (old.BASE / "boot.img").stat().st_size, "boot size")
    need(boot.stat().st_size < recipe.BUDGET, "boot slot budget")
    data, header, kernel, start, new_ramdisk = base.extract_boot(boot)
    need(header == ref_header and kernel == ref_kernel and start == ram_start, "header or shim drift")
    need(new_ramdisk == image.read_bytes(), "boot ramdisk mismatch")
    old_view, new_view = bytearray((old.BASE / "boot.img").read_bytes()), bytearray(data)
    for view in (old_view, new_view):
        del view[ram_start:ram_start + ref_header["ramdisk_size"]]
        del view[576:608]
    need(old_view == new_view, "non-ramdisk bytes changed outside header id")
    boot_payload = OUT / "boot-ramdisk.img"
    boot_payload.write_bytes(new_ramdisk)
    embedded = base.extract("read-boot-kernel", boot_payload, "Payloads/kernel.macho",
                            OUT / "embedded-kernel.macho")
    need(recipe.sha(embedded) == recipe.sha(OUT / "prelink.macho"), "boot kernel readback")
    need(recipe.member_hashes(base, boot_payload, "boot") == after, "boot member readback")
    config_in_boot = tomllib.loads((OUT / "tmp/boot-unixnu.toml").read_text())
    args = next(e for e in config_in_boot["entry"] if e["id"] == "xnu")["args"].split()
    need(all(args.count(arg) == 1 for arg in TRACE_ARGS), "boot-extracted trace args")
    return {
        "boot": {"bytes": boot.stat().st_size, "sha256": recipe.sha(boot),
                 "slot_bytes": recipe.BUDGET, "remaining": recipe.BUDGET - boot.stat().st_size},
        "kernel": {"bytes": embedded.stat().st_size, "sha256": recipe.sha(embedded),
                   "native_sha256": recipe.sha(OUT / "native.macho")},
        "payload_sha256": recipe.sha(image),
        "members_before": before, "members_after": after,
        "changed_members": changed, "boot_extracted_trace_args": TRACE_ARGS,
        "boot_header_fields_equal": True, "non_ramdisk_equal_except_header_id": True,
    }


def entry_enable_load(panel, base, env, image, disassembly, need):
    """Locate the actual ADRP/LDR of kdebug_enable in the final entry code."""
    nm = base.run("bb-entry-nm", ["llvm-nm", "-n", image], env=env)
    addresses = {}
    for line in nm.splitlines():
        match = re.fullmatch(r"([0-9a-fA-F]+)\s+\S\s+(_kdebug_trace64|_kdebug_enable)", line)
        if match:
            addresses[match.group(2)] = int(match.group(1), 16)
    need(len(addresses) == 2, "trace64/enable symbols")
    code_addr, code = panel.section(image, "__TEXT_EXEC", "__text")
    start = addresses["_kdebug_trace64"]
    offset = start - code_addr
    need(offset >= 0 and offset + 512 <= len(code), "trace64 address bounds")
    words = struct.unpack_from("<128I", code, offset)
    hits = []
    for i, word in enumerate(words):
        if word & 0x9f000000 != 0x90000000:
            continue
        imm = ((word >> 29) & 3) | (((word >> 5) & 0x7ffff) << 2)
        if imm & (1 << 20):
            imm -= 1 << 21
        page = ((start + 4 * i) & ~0xfff) + (imm << 12)
        reg = word & 31
        for j in range(i + 1, min(i + 7, len(words))):
            load = words[j]
            if (load & 0xffc00000 == 0xb9400000 and (load >> 5) & 31 == reg and
                    page + (((load >> 10) & 0xfff) << 2) == addresses["_kdebug_enable"]):
                hits.append(start + 4 * j)
    call = re.search(r"(?m)^([0-9a-f]+):[^\n]*\bbl\s+[^\n]*<_enuma_bb_observe>", disassembly)
    need(call is not None and hits and int(call.group(1), 16) < hits[0],
         "observer call before actual kdebug_enable load")
    return {"entry": hex(start), "observer_call": "0x" + call.group(1),
            "enable_load": hex(hits[0]), "enable": hex(addresses["_kdebug_enable"])}


def checks(old, panel, recipe, base, env):
    result = panel.checks(recipe, base, env)
    image = OUT / "embedded-kernel.macho"
    syscall = recipe.instructions(base, env, image, "_kdebug_trace64")
    observer = recipe.instructions(base, env, image, "_enuma_bb_observe")
    reader = recipe.instructions(base, env, image, "_enuma_bb_read")
    refresh = recipe.instructions(base, env, image, "_enuma_bp_refresh")
    need = recipe.need
    need(recipe.calls(syscall, "_enuma_bb_observe") == 1, "SYS 179 observer call count")
    need(recipe.calls(syscall, "_kernel_debug_internal") == 1, "original kdebug path")
    order = entry_enable_load(panel, base, env, image, syscall, need)
    for sym in ("_current_proc", "_proc_best_name", "_strcmp", "_mach_absolute_time"):
        need(recipe.calls(observer, sym) == 1, "observer call: " + sym)
    need(observer.index("<_strcmp>") < observer.index("<_mach_absolute_time>"),
         "process name before clock")
    need(recipe.calls(refresh, "_enuma_bb_read") == 1, "panel reads BB snapshot")
    need(re.search(r"\b(?:stlxr|casl|casal|stlr)\b", observer) and
         re.search(r"\bldar\b", reader), "atomic slot publication/read")
    need(not any(recipe.calls(observer, sym) for sym in
                 ("_lck_spin_lock", "_lck_mtx_lock", "_thread_block")),
         "observer must not block")
    need(struct.pack("<4I", *CODES) in image.read_bytes(), "four exact code constants")
    result.update({"syscall_179_order": order, "process_filter_before_clock": True,
                   "exact_code_constants": [hex(code) for code in CODES],
                   "latest16_atomic_slots": True, "control_kdebug_text_and_relocations_equal": True})
    return result


def build(old, panel, recipe):
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "tmp").mkdir(exist_ok=True)
    base = recipe.load_base()
    stage(old, recipe)
    old.fixture(base)
    env = base.linux_env()
    old.compile_link(panel, recipe, base, env)
    result = pack(old, recipe, base, env)
    result["objects"] = {name: recipe.sha(OUT / name)
                         for name in ("kdebug.o", "video_console.o", "kern_exit.o")}
    result["kernel_checks"] = checks(old, panel, recipe, base, env)
    result["status"] = "self-checked"
    result["device_tested"] = False
    (OUT / "manifest.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


def main():
    old, panel, recipe = load()
    if PASS2:
        recipe.need((OUT / "pass1.json").is_file(), "pass1.json required")
        first = json.loads((OUT / "pass1.json").read_text())
        second = build(old, panel, recipe)
        recipe.need(first == second, "same-path rebuild mismatch")
        (OUT / "reproduce.json").write_text(json.dumps(
            {"status": "self-checked", "same_path": True, "identical": True,
             "pass1": first, "pass2": second}, indent=2) + "\n")
        print(json.dumps({"identical": True, "boot": second["boot"], "kernel": second["kernel"]}))
    else:
        recipe.need(not (OUT / "boot.img").exists(), "output already built")
        result = build(old, panel, recipe)
        (OUT / "pass1.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
