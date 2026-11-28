#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-only same-instance USTACK observation, repacked from once-panel r1."""
import difflib
import importlib.util
import json
import os
import shutil
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
ARGS = [arg for arg in sys.argv[1:] if not arg.startswith("--")]
OUT = Path(ARGS[0]).resolve() if ARGS else DEV / "out/ustack-symbolize-20261128-r1"
PASS2 = "--pass2" in sys.argv
BASE = DEV / "out/once-panel-20261128-r1"
BASE_BOOT = "d36f7cd515921517948b8f1a1c910257c0eb9dcb363431fefd119e927563866c"
BASE_KERNEL = "b86d16d18492aa5aa56f8449ebffe008e37005db3c1b6f4a3d2bcd5f7156eb23"
PANEL_RECIPE = DEV / "candidates/once-panel-20261128/build.py"
INPUTS = {
    BASE / "boot.img": BASE_BOOT,
    BASE / "prelink.macho": BASE_KERNEL,
    BASE / "native.macho": "e4c5dc5e8c7b5e8ddaef941c19605dcdffd8fc0b2ff6a0826960c25e9ea27e74",
    BASE / "kern_exit.c": "97a6ad46c2b7b1dc6073100ece9e66fecac7ce0882d92c00f3aead4b7fc8bdc2",
    BASE / "kern_exit.o": "e6c4936c7e4ea8f0c4c733a2d11a757a2e682f2b1afaabb9dfc64eb9735c106c",
    BASE / "video_console.o": "7eb89986f3ce9872117239d9878fcf123f6acfb9bc9a4db15de40e071525dbd2",
    BASE / "vm_unix.o": "3c1b32f7746bc144ee71d82196728b93bdd78b82702830051bf54458648f397b",
    BASE / "libShengHidInputStandin.a": "dfcddd724e28693685d6267e217b2f7dcb86aea2cd6615b92ff5b28dccb97884",
    BASE / "once-report.h": "e98a90be96faf88fdd26d0b413841c102871f00069f0cac7b27941ad9c73e33d",
    BASE / "once-report.inc": "5f3bb8287fc8c8a4a74e1b52da1d2199d8d28ea4c0a969437c6c3739b283b0d3",
    BASE / "ustack.inc": "7a96b7bf72c0180d966e64ddd58e290dffebc07a6e91135af3d9f07a94dccd00",
    BASE / "panel.inc": "577c955c2b48ae32299e8b63df4b824ccf5920c21e031c610727c7e603ab4c01",
    BASE / "link.filelist": "74cfab66ea47f7721cc73b3960e62af5d21f5f805c40c3e8bf326bee3188888e",
    BASE / "commands.json": "5e8ed4044ad085f05a534b0ee6e7a186604a84ceb82ecad2abfa6a5f185a7700",
    BASE / "boot.json": "09effda2a74479eb6f43e2328b6365bf552519fff57002cb76b6ef90dc9492fc",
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
}
FORMATS = [
    "USTACK: not observed",
    "USTACK: n=0 pc=%016llx (attempt returned)%s",
    "USTACK: n=%u pc=%016llx%s",
    "USTACK[%02u]:",
    " (pc unavailable)",
    "SR: not observed", "SR: ret=%d first=%u",
    "HID: not observed", "HID: props=%u",
    "AKS: not observed", "AKS reg=%d pub=%d match=%d %s aksid=%s",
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
        path = BASE / name
        need(recipe.sha(path) == expected, "panel input drift: " + name)
        shutil.copyfile(path, OUT / name)
    for name in ("once-report.h", "once-report.inc", "ustack.inc", "panel.inc"):
        source = (HERE / name).read_text()
        diff(name, (BASE / name).read_text(), source)
        (OUT / name).write_text(source)

    old = (BASE / "kern_exit.c").read_text()
    before = "\t\tenuma_ustack_observe(p, rv, event.name);\n"
    after = ("\t\tenuma_ustack_observe(p, rv, event.name,\n"
             "\t\t    event.pc, event.pc_valid);\n")
    need(old.count(before) == 1, "same-exit event call anchor")
    new = old.replace(before, after)
    (OUT / "kern_exit.c").write_text(new)
    diff("kern_exit.c", old, new)


def fixture(base):
    env = {**os.environ, "PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}
    for key in ("CC", "CXX", "CFLAGS", "LDFLAGS", "CCC_OVERRIDE_OPTIONS",
                "CROSS_CLANG", "CROSS_EXTRA_FLAGS", "XNU_TOOLCHAIN_BIN"):
        env.pop(key, None)
    base.run("compile-test-panel", ["/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra",
             "-Werror", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
             "-pthread", "-I", HERE, HERE / "test-panel.c", "-o", OUT / "test-panel"], env=env)
    base.run("test-panel", [OUT / "test-panel"], env=env)


def compile_link(panel, recipe, base, env):
    need = recipe.need
    commands_path = BASE / "commands.json"
    for stem in ("kern_exit", "video_console"):
        panel.compile_unit(base, env, commands_path, "compile-" + stem + ".o",
                           BASE / (stem + ".c"), BASE / (stem + ".o"),
                           OUT / (stem + ".c"), OUT / (stem + ".o"))

    files = (BASE / "link.filelist").read_text()
    for stem in ("kern_exit", "video_console"):
        old, new = str(BASE / (stem + ".o")), str(OUT / (stem + ".o"))
        need(files.count(old) == 1, "filelist entry: " + old)
        files = files.replace(old, new)
    (OUT / "link.filelist").write_text(files)
    commands = json.loads(commands_path.read_text())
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
    need(sum(str(BASE / "libShengHidInputStandin.a") in arg for arg in argv) == 1,
         "baseline HID archive")
    need(str(BASE / "vm_unix.o") in files, "baseline SR object")
    base.run("link", argv, cwd=step["cwd"], env=env)
    step = commands["prelink"]
    argv = list(step["argv"])
    for old, new in ((BASE / "native.macho", OUT / "native.macho"),
                     (BASE / "prelink.macho", OUT / "prelink.macho")):
        need(argv.count(str(old)) == 1, "prelink argument: " + str(old))
        argv[argv.index(str(old))] = str(new)
    base.run("prelink", argv, cwd=step["cwd"], env=env)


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
                         for name in ("kern_exit.o", "video_console.o")}
    result["reused_objects"] = {name: recipe.sha(BASE / name)
                                for name in ("vm_unix.o", "libShengHidInputStandin.a")}
    result["kernel_checks"] = panel.checks(recipe, base, env)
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
    main()
