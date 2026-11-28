#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-only SYS 180 observation, derived from the pinned USTACK image."""
import difflib
import importlib.util
import json
import os
import re
import shutil
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
ARGS = [arg for arg in sys.argv[1:] if not arg.startswith("--")]
OUT = Path(ARGS[0]).resolve() if ARGS else DEV / "out/bb-kdebug-20261128-r1"
PASS2 = "--pass2" in sys.argv
BASE = DEV / "out/ustack-symbolize-20261128-r1"
PANEL_RECIPE = DEV / "candidates/once-panel-20261128/build.py"
TREE = Path("/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree")
KDEBUG_SOURCE = TREE / ".cache/xnu-work/bsd/kern/kdebug.c"
KDEBUG_OBJ = TREE / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kdebug.o"
KDEBUG_META = Path(str(KDEBUG_OBJ) + ".json")
BASE_BOOT = "09dfc4b7acb92a877b42a8c37d75544cc747c3ee1fcc428b77ce46a69f81af5a"
BASE_KERNEL = "fd837b18947f46ac9085f969fd94c58ce9051dc52eb90582f68022b43c3caa0c"
INPUTS = {
    BASE / "boot.img": BASE_BOOT,
    BASE / "prelink.macho": BASE_KERNEL,
    BASE / "native.macho": "d6b87631583e705e19296c55d0cd9eefe2319474143848b4bf39150747d5080f",
    BASE / "commands.json": "acbe1946781f85b78c544f2eb1b028f7621a697b7c17e9385e6fc3019de504ad",
    BASE / "boot.json": "e716151c0d35f0b1e626ba394c78294ca30d0897c66fef12f359964ffc473100",
    BASE / "link.filelist": "e79a8ac219823d0583913897b5a5434dd224528a3f179c5246197a1f5a3cb64f",
    BASE / "video_console.o": "5e192ec98a7cdac9e052266826521c3f8ca17714bdb84e4f51facfdbf86357ed",
    BASE / "kern_exit.o": "4e1da1936aa12bc35f3625f8d176eda6428a3c9c5991e6b88836c7b13efdfd3e",
    KDEBUG_SOURCE: "47c0f008b45d7302c46c9dd860b589a2f9c60f64c3932af0edf7bd967e253e83",
    KDEBUG_OBJ: "b4f21167fff85f4d75dbe09e09a39ef8f26d27c969cbf38e14d7c83a4cf28347",
    KDEBUG_META: "d82e029681a75b19bd48b709c790c0e2c6ffd57d30189a0424304e3146bc9f47",
    PANEL_RECIPE: "4e994d3f300c1b60f0d7296b7f174867def962f7ac86742bee73f1f459c95ff6",
    DEV / "candidates/ustack-once-20261128/build.py": "4a8a1d61b4538399c0588d8ad84443dabeadcfe74a4240bd5d903a465b5d1588",
    DEV / "candidates/keystore-restore-20261127/build.py": "a369dca51c72ad38ab55ff66808346a30fabe378411e1820df470fb83504f73f",
}
PANEL_FILES = {
    "video_console.c": "81b4fe597a6ac4b1ace16be18e2e3d8934882bdb8aa6578324d25f747c419dc5",
    "sample.inc": "876c9bf76ed1af4f41598ba10c22306b39860f59f6ba6c818ce7a1cbab3ba01e",
    "page.h": "d7201acc2329721eb7cd2f67e4b08ab1a3b107b62239f59990ac3846c68071e6",
    "page.inc": "bcd53cf4e79dd27fd478a510fc66cc2e9c74c7c1a53ebd0fc8bec8c0c5f4ae55",
    "refresh.inc": "86d9f88022ba30eb3c1fe41ce00577d741ff790bacf55f013f65a350d0bd2479",
    "renderer.inc": "4b688510bb15108460ba5c6d7a1a5bdc1d99537ff75657b40569102538766191",
    "display-events.h": "e8d01c28a9860d27143451cdac8597aad676d33b8c9f32ecc25639670a41851f",
    "display-page.inc": "e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774",
    "open.h": "27d71a1c8a43f2903e43439c003ad631cb32d32dc37d0c93b24b0b90338693c7",
    "proc-events.h": "4fc2f0387b14cc77e13e2b93ba102981db4b132958e8f4002bdcba8ebea855e4",
    "proc-page.inc": "ddf776936a8c013f1d1ecc577c712ce598eaea62e099133d3d5eef6cfe226c6f",
    "run-state-page.inc": "593b76471d5fd9eb472a84f5f1d94dbc8f42f8e2734c55cd2b1e270ad49148e2",
    "run-state-result.h": "1c8a576c661b9b9591e992320e04caab16215a01224b8fc05cf199627bb87212",
    "EnumaAksReport.h": "ebee20a5b57bad111d97146ccb3af2a065880190332948541fae9c454a4c414c",
    "once-report.h": "28eb56d2629e3b51bb4a2c919438c3a27bef1f40227317e090466c12920e0263",
    "panel.inc": "24c5709d0fde261f2717fc538ce406f8eb598c4d67f32237c0a0730d491fb49f",
}
FORMATS = [
    "USTACK: not observed",
    "USTACK: n=0 pc=%016llx (attempt returned)%s",
    "USTACK: n=%u pc=%016llx%s", "USTACK[%02u]:", " (pc unavailable)",
    "SR: not observed", "SR: ret=%d first=%u",
    "HID: not observed", "HID: props=%u",
    "AKS: not observed", "AKS reg=%d pub=%d match=%d %s aksid=%s",
    "BB2: in=%u out=%u | BB6: in=%u out=%u", "BB seq(first16): %s",
]


def load():
    spec = importlib.util.spec_from_file_location("once_panel_recipe", PANEL_RECIPE)
    panel = importlib.util.module_from_spec(spec)
    saved = sys.argv
    sys.argv = [str(PANEL_RECIPE), str(OUT)] + (["--pass2"] if PASS2 else [])
    try:
        spec.loader.exec_module(panel)
        recipe = panel.load_recipe()
    finally:
        sys.argv = saved
    panel.need = recipe.need
    panel.FORMATS = FORMATS
    recipe.BASE = BASE
    recipe.BASE_BOOT = BASE_BOOT
    recipe.BASE_KERNEL = BASE_KERNEL
    recipe.BASE_MEMBERS["Payloads/kernel.macho"] = BASE_KERNEL
    return panel, recipe


def diff(name, old, new):
    (OUT / (name + ".diff")).write_text("".join(difflib.unified_diff(
        old.splitlines(keepends=True), new.splitlines(keepends=True),
        fromfile="baseline/" + name, tofile="candidate/" + name)))


def stage(recipe):
    need = recipe.need
    for path, expected in INPUTS.items():
        need(recipe.sha(path) == expected, "input drift: " + str(path))
    for name, expected in PANEL_FILES.items():
        need(recipe.sha(BASE / name) == expected, "panel input drift: " + name)
        shutil.copyfile(BASE / name, OUT / name)
    for name in ("bb-trace.h", "bb-trace.inc", "panel-bb.inc"):
        shutil.copyfile(HERE / name, OUT / name)
    shutil.copyfile(BASE / "kern_exit.o", OUT / "kern_exit.o")

    old = KDEBUG_SOURCE.read_text()
    before = ("// Support SYS_kdebug_trace.\nint\n"
              "kdebug_trace(struct proc *p, struct kdebug_trace_args *uap, int32_t *retval)\n{\n")
    after = ('#include "bb-trace.inc"\n\n' + before +
             "\tif (__improbable(enuma_bb_match(uap->code)))\n"
             "\t\tenuma_bb_observe(uap->code);\n")
    need(old.count(before) == 1, "kdebug syscall entry anchor")
    new = old.replace(before, after)
    (OUT / "kdebug.c").write_text(new)
    diff("kdebug.c", old, new)

    old = (BASE / "sample.inc").read_text()
    include = '#include "panel.inc"\n'
    call = "\tpanel_once_reports(page);\n"
    need(old.count(include) == 1 and old.count(call) == 1, "panel anchors")
    new = old.replace(include, include + '#include "panel-bb.inc"\n')
    new = new.replace(call, call + "\tpanel_bb_reports(page);\n")
    (OUT / "sample.inc").write_text(new)
    diff("sample.inc", old, new)


def fixture(base):
    env = {**os.environ, "PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}
    for key in ("CC", "CXX", "CFLAGS", "LDFLAGS", "CCC_OVERRIDE_OPTIONS",
                "CROSS_CLANG", "CROSS_EXTRA_FLAGS", "XNU_TOOLCHAIN_BIN"):
        env.pop(key, None)
    base.run("compile-test-bb", ["/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra",
             "-Werror", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
             "-pthread", "-I", HERE, HERE / "test-bb.c", "-o", OUT / "test-bb"], env=env)
    base.run("test-bb", [OUT / "test-bb"], env=env)


def compile_kdebug(base, recipe, env, source, output, label):
    meta = json.loads(KDEBUG_META.read_text().rstrip().rstrip(","))
    argv = list(meta["arguments"])
    old_source = meta["file"]
    recipe.need(argv.count(old_source) == 1 and argv.count(meta["output"]) == 1,
                "kdebug compiler input/output")
    argv[argv.index(old_source)] = str(source)
    argv[argv.index(meta["output"])] = str(output)
    argv += ["-iquote", str(KDEBUG_SOURCE.parent)]
    base.run(label, argv, cwd=meta["directory"], env=env)
    os.utime(output, (315532800, 315532800))


def compile_link(panel, recipe, base, env):
    need = recipe.need
    # Compare the complete executable text and relocations to the original
    # linked object before accepting the copied source/compiler as its basis.
    compile_kdebug(base, recipe, env, KDEBUG_SOURCE, OUT / "kdebug-control.o", "compile-kdebug-control")
    need(panel.section(KDEBUG_OBJ, "__TEXT", "__text")[1] ==
         panel.section(OUT / "kdebug-control.o", "__TEXT", "__text")[1],
         "unmodified kdebug baseline text mismatch")

    def reloc(path, label):
        text = base.run(label, ["llvm-objdump", "--macho", "--reloc", path], env=env)
        marker = "Relocation information (__TEXT,__text)"
        need(marker in text, "missing kdebug text relocations")
        return text.split(marker, 1)[1].split("Relocation information ", 1)[0]
    need(reloc(KDEBUG_OBJ, "reloc-kdebug-baseline") ==
         reloc(OUT / "kdebug-control.o", "reloc-kdebug-control"),
         "unmodified kdebug baseline relocations mismatch")

    compile_kdebug(base, recipe, env, OUT / "kdebug.c", OUT / "kdebug.o", "compile-kdebug.o")
    panel.compile_unit(base, env, BASE / "commands.json", "compile-video_console.o",
                       BASE / "video_console.c", BASE / "video_console.o",
                       OUT / "video_console.c", OUT / "video_console.o")
    files = (BASE / "link.filelist").read_text()
    for old, new in ((KDEBUG_OBJ, OUT / "kdebug.o"),
                     (BASE / "video_console.o", OUT / "video_console.o")):
        need(files.count(str(old)) == 1, "filelist entry: " + str(old))
        files = files.replace(str(old), str(new))
    (OUT / "link.filelist").write_text(files)
    commands = json.loads((BASE / "commands.json").read_text())
    for name in ("native.macho", "prelink.macho", "native-link.map"):
        path = OUT / name
        if path.exists():
            path.unlink()
    step = commands["link"]
    argv = list(step["argv"])
    for old, new in ((BASE / "link.filelist", OUT / "link.filelist"),
                     (BASE / "native.macho", OUT / "native.macho"),
                     (BASE / "native-link.map", OUT / "native-link.map")):
        need(sum(str(old) in arg for arg in argv) == 1, "link argument: " + str(old))
        argv = [arg.replace(str(old), str(new)) for arg in argv]
    base.run("link", argv, cwd=step["cwd"], env=env)
    step = commands["prelink"]
    argv = list(step["argv"])
    for old, new in ((BASE / "native.macho", OUT / "native.macho"),
                     (BASE / "prelink.macho", OUT / "prelink.macho")):
        need(argv.count(str(old)) == 1, "prelink argument: " + str(old))
        argv[argv.index(str(old))] = str(new)
    base.run("prelink", argv, cwd=step["cwd"], env=env)


def checks(panel, recipe, base, env):
    result = panel.checks(recipe, base, env)
    image = OUT / "embedded-kernel.macho"
    syscall = recipe.instructions(base, env, image, "_kdebug_trace")
    observer = recipe.instructions(base, env, image, "_enuma_bb_observe")
    reader = recipe.instructions(base, env, image, "_enuma_bb_read")
    refresh = recipe.instructions(base, env, image, "_enuma_bp_refresh")
    need = recipe.need
    need(recipe.calls(syscall, "_enuma_bb_observe") == 1, "SYS 180 observation call count")
    need(recipe.calls(syscall, "_kernel_debug_internal") == 1, "original kdebug path")
    need(re.search(r"\b(?:cmp|tst|ands)\b", syscall[:syscall.index("<_enuma_bb_observe>")]),
         "entry code comparison before observer")
    for sym in ("_current_proc", "_proc_best_name", "_strcmp", "_mach_absolute_time"):
        need(recipe.calls(observer, sym) == 1, "observer call: " + sym)
    need(observer.index("<_strcmp>") < observer.index("<_mach_absolute_time>"),
         "process name before clock")
    need(recipe.calls(refresh, "_enuma_bb_read") == 1, "panel reads BB snapshot")
    need(re.search(r"\bstlr\b", observer) and re.search(r"\bldar\b", reader),
         "slot release/acquire")
    need(not any(recipe.calls(observer, sym) for sym in
                 ("_lck_spin_lock", "_lck_mtx_lock", "_thread_block")),
         "observer must not block")
    result.update({"kdebug_entry_observer_calls": 1, "kdebug_original_trace_path": True,
                   "process_filter_before_clock": True, "bounded_slots_release_acquire": True,
                   "control_kdebug_text_and_relocations_equal": True})
    return result


def build(panel, recipe):
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "tmp").mkdir(exist_ok=True)
    base = recipe.load_base()
    stage(recipe)
    fixture(base)
    env = base.linux_env()
    compile_link(panel, recipe, base, env)
    result = recipe.pack(base, env)
    result["objects"] = {name: recipe.sha(OUT / name)
                         for name in ("kdebug.o", "video_console.o", "kern_exit.o")}
    result["kernel_checks"] = checks(panel, recipe, base, env)
    result["status"] = "self-checked"
    result["device_tested"] = False
    (OUT / "manifest.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


def main():
    panel, recipe = load()
    if PASS2:
        recipe.need((OUT / "pass1.json").is_file(), "pass1.json required")
        first = json.loads((OUT / "pass1.json").read_text())
        second = build(panel, recipe)
        recipe.need(first == second, "same-path rebuild mismatch")
        (OUT / "reproduce.json").write_text(json.dumps(
            {"status": "self-checked", "same_path": True, "identical": True,
             "pass1": first, "pass2": second}, indent=2) + "\n")
        print(json.dumps({"identical": True, "boot": second["boot"], "kernel": second["kernel"]}))
    else:
        recipe.need(not (OUT / "boot.img").exists(), "output already built")
        result = build(panel, recipe)
        (OUT / "pass1.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    raise SystemExit("BLOCKED: donor kdebug_trace uses SYS 179 after a userspace enable filter; "
                     "SYS 180 cannot observe the specified calls. See docs/bb-kdebug-20261128.md")
