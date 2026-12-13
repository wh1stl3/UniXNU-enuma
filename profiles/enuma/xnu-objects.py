#!/usr/bin/env python3
"""Build XNU component objects and ordered filelists from pinned source."""

import argparse
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile


DEVICE = Path(__file__).resolve().parents[2]
REGEN = DEVICE / "profiles/enuma/regen.py"
TOOL = Path("/opt/unixnu-linux")
COMPONENTS = ("osfmk", "bsd", "libkern", "iokit", "pexpert", "libsa", "security", "san")
METADATA = ("all-alias.exp", "symbolsets.plist", "version.o",
            "lastkerneldataconst.o", "lastkernelconstructor.o", "nonlto.o")
VERSION_DATE = "Mon Nov  9 22:58:06 CST 2026"
VERSION_OBJROOT = "ios-obj/DEVELOPMENT_ARM64_BCM2837"
PERL_SHA256 = "101f714a771a6ba955c80870da1804e583656910682b3b8c2e8968536492c6d1"
WARNINGS = ("-Wno-reserved-identifier -Wno-pre-c11-compat "
            "-Wno-missing-designated-field-initializers -Wno-suggest-override "
            "-Wno-unnecessary-virtual-specifier -Wno-suggest-destructor-override "
            "-Wno-ms-bitfield-padding")
BSD_INIT_FLAGS = ("-DXNU_SHENG_PMGR=0 -DXNU_VERIFIED_ROOT_PROBE=0 "
                  "-DXNU_OWNER_ROOT_AUDIT=1 -DXNU_OWNER_ROOT_TRUST=1 "
                  "-DXNU_ADRENO_FIRMWARE_PROBE=0 -DXNU_ADRENO_PM4_PROBE=0 "
                  "-DXNU_SMMU4K_PROBE=0 -DXNU_CONSTANT_UPLOADS_PROBE=0 "
                  "-DXNU_NATIVE_OFFLINE_GPU=0 -DXNU_ENUMA_KEYSTORE=1 "
                  "-DXNU_NATIVE_LEGACY_DISPLAY=1")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def check_perl(path):
    if sha256(path) != PERL_SHA256:
        raise ValueError(f"Perl tool digest changed: {path}")


def check_log(log, offset, returncode, cwd=None):
    if not returncode:
        return
    with log.open("rb") as stream:
        stream.seek(offset)
        for line in stream:
            if b"fatal error:" in line or b": error:" in line or line.startswith(b"fatal:"):
                message = line.decode(errors="replace").strip()
                raise RuntimeError(f"{message}; log: {log}")
    raise RuntimeError(f"command exited {returncode}; log: {log}")


def build_environment(work):
    env = dict(os.environ)
    base_path = f"{TOOL}/CommandLineTools/usr/bin:{TOOL}/bin:/usr/local/bin:/usr/bin:/bin"
    existing_path = os.environ.get("PATH")
    path = f"{existing_path}{os.pathsep}{base_path}" if existing_path else base_path
    env.update(PATH=path,
               LC_ALL="C", TZ="UTC", PYTHONDONTWRITEBYTECODE="1",
               KERNEL_BUILD_DATE=VERSION_DATE, KERNEL_BUILD_OBJROOT=VERSION_OBJROOT)
    return env


CROSS_CLANG_MJ_WHITELIST = frozenset({
    "IOPlatformExpert.cpo.json",
    "prng_random.o.json",
    "kern_exec.o.json",
    "vfs_conf.o.json",
    "bsd_init.o.json",
})


def _cross_clang_shim_source(wrapper, clang):
    return f"""#!/usr/bin/env python3
import json
import os
import subprocess
import sys

WRAPPER = {wrapper!r}
CLANG = {clang!r}
WHITELIST = {sorted(CROSS_CLANG_MJ_WHITELIST)!r}
VALUE_FLAGS = frozenset({{
    "-o", "-target", "-arch", "-x", "-I", "-isysroot", "-isystem",
    "-iquote", "-idirafter", "-include", "-imacros", "-iprefix",
    "-iwithprefix", "-iwithprefixbefore", "-F", "-L", "-l", "-D", "-U",
    "-MF", "-MT", "-MQ", "-mllvm", "-Xclang", "-Xassembler",
    "-Xpreprocessor", "-Xlinker", "-Wl", "-Wa", "-Wp", "-framework",
    "-weak_framework", "-serialize-diagnostics", "-dependency-file",
    "--param", "-aux-info", "-B",
}})
SOURCE_EXTS = (".c", ".cc", ".cpp", ".cxx", ".c++", ".m", ".mm", ".s", ".S", ".i", ".ii")


def parse_args(args):
    mj_path = None
    filtered = []
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == "-MJ":
            if i + 1 < len(args):
                mj_path = args[i + 1]
                i += 2
            else:
                mj_path = ""
                i += 1
        elif arg.startswith("-MJ"):
            mj_path = arg[3:]
            i += 1
        else:
            filtered.append(arg)
            i += 1
    return mj_path, filtered


def extract_io(args):
    out = ""
    positional = []
    after_double_dash = False
    i = 0
    while i < len(args):
        arg = args[i]
        if after_double_dash:
            positional.append(arg)
            i += 1
            continue
        if arg == "--":
            after_double_dash = True
            i += 1
            continue
        if arg == "-o" and i + 1 < len(args):
            out = args[i + 1]
            i += 2
            continue
        if arg.startswith("-o") and len(arg) > 2:
            out = arg[2:]
            i += 1
            continue
        if arg in VALUE_FLAGS and i + 1 < len(args):
            i += 2
            continue
        if arg.startswith("-"):
            i += 1
            continue
        positional.append(arg)
        i += 1
    src = ""
    for candidate in reversed(positional):
        if candidate.endswith(SOURCE_EXTS):
            src = candidate
            break
    if not src and positional:
        src = positional[-1]
    return src, out


def main():
    orig_args = sys.argv[1:]
    mj_path, filtered_args = parse_args(orig_args)
    if mj_path is not None and os.path.basename(mj_path) in WHITELIST:
        os.execv(CLANG, [CLANG, *orig_args])
    if mj_path is None:
        os.execv(WRAPPER, [WRAPPER, CLANG, *orig_args])
    result = subprocess.run([WRAPPER, CLANG, *filtered_args])
    if result.returncode == 0 and mj_path:
        parent = os.path.dirname(mj_path)
        if parent:
            os.makedirs(parent, exist_ok=True)
        src, out = extract_io(filtered_args)
        record = {{
            "directory": os.getcwd(),
            "file": src,
            "output": out,
            "arguments": [CLANG, *filtered_args],
        }}
        with open(mj_path, "w", encoding="utf-8") as fh:
            fh.write(json.dumps(record) + "\\n")
    sys.exit(result.returncode)


if __name__ == "__main__":
    main()
"""


def make_environment(tree):
    xnu = tree / ".cache/xnu-work"
    sdk = tree / ".cache/fakeroot"
    objroot = tree / "build/xnu/ios-obj"
    objpath = objroot / "DEVELOPMENT_ARM64_BCM2837"
    clt = TOOL / "CommandLineTools/usr"
    xct = TOOL / "XcodeDefault.xctoolchain/usr"
    wrapper = os.environ.get("BK_OBJECT_CACHE_WRAPPER")
    clang = f"{TOOL}/llvm/bin/clang"
    if wrapper:
        shim = tree / ".cache/bk-ccache-cross-clang"
        shim.parent.mkdir(parents=True, exist_ok=True)
        shim.write_text(_cross_clang_shim_source(wrapper, clang), encoding="utf-8")
        shim.chmod(0o755)
        cross_clang = str(shim)
    else:
        cross_clang = clang
    env = dict(os.environ, LC_ALL="C", TZ="UTC", KERNEL_BUILD_DATE=VERSION_DATE,
               KERNEL_BUILD_OBJROOT=VERSION_OBJROOT, PLATFORM="iPhoneOS", SRCROOT=str(xnu),
               VERSDIR=str(xnu), OBJROOT=str(objroot), OBJPATH=str(objpath),
               SOURCE=f"{xnu}/", RELATIVE_SOURCE_PATH=".", TARGET=f"{objpath}/",
               CURRENT_KERNEL_CONFIG="DEVELOPMENT", CURRENT_ARCH_CONFIG="ARM64",
               CURRENT_MACHINE_CONFIG="BCM2837",
               CURRENT_BUILD_CONFIG="DEVELOPMENT_ARM64_BCM2837",
               SDKROOT_RESOLVED=str(sdk), HOST_SDKROOT_RESOLVED="/", SDKVERSION="17.0",
               CLT_PREFIX=str(clt), XCTOOLCHAIN_PREFIX=str(xct),
               XNU_TOOLCHAIN_BIN=f"{clt}/bin {xct}/bin", UNIXNU_SDKROOT=str(sdk),
               UNIXNU_SDK_VERSION="17.0",
               UNIXNU_PLATFORM_PATH=f"{sdk}/Platforms/iPhoneOS.platform",
               CROSS_CLANG=cross_clang, DARWIN_TRIPLE="arm64-apple-ios17.0",
               CROSS_EXTRA_FLAGS="-mllvm -disable-atexit-based-global-dtor-lowering",
               CCC_OVERRIDE_OPTIONS="# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global",
               HOST_CC=f"{clt}/bin/xnu-host-cc", MIG=f"{clt}/bin/mig",
               MIGCOM=f"{clt}/libexec/migcom", MIGCC=f"{clt}/bin/clang",
               XNU_AVAILABILITY_PL=f"{sdk}/usr/local/libexec/availability.pl",
               KERNEL_SDKROOT=str(sdk))
    if wrapper and "CCACHE_BASEDIR" not in env:
        env["CCACHE_BASEDIR"] = str(tree)
    return env


def make_arguments(tree):
    xnu = tree / ".cache/xnu-work"
    objroot = tree / "build/xnu/ios-obj"
    sdk = tree / ".cache/fakeroot"
    flags = (f"{WARNINGS} -DXNU_NATIVE_PAN=1 -DXNU_SOURCE_CORECRYPTO14=1 "
             f"-DXNU_BOOT_PROGRESS=0 -ffile-prefix-map={tree}=/__enuma_build__ "
             f"-fdebug-compilation-dir=/__enuma_build__ "
             f"-fmacro-prefix-map={xnu}=/__enuma_xnu_source__")
    return [
        "SDKROOT=iphoneos", "ARCH_CONFIGS=ARM64", "MACHINE_CONFIGS=BCM2837",
        "KERNEL_CONFIGS=DEVELOPMENT", "ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64",
        "LARGE_MEMORY_DEFINE=-UARM_LARGE_MEMORY", "ARM64_LINK_ADDR=0xfffffff007004000",
        "ARM64_PLKSEG_ADDR=0xfffffff004004000",
        "DEPLOYMENT_TARGET_FLAGS=-miphoneos-version-min=17.0 -DXNU_TARGET_OS_IOS",
        "DEPLOYMENT_LINKER_FLAGS=-Wl,-ios_version_min,17.0",
        "RC_DARWIN_KERNEL_VERSION=23.6.0", "RC_ProjectSourceVersion=10063.141.1",
        "BUILD_LTO=0", "BOUND_CHECKS=0", "BUILD_WERROR=0", "BUILD_DSYM=0",
        "TIGHTBEAMC=tightbeamc-not-supported", "XNU_KERNEL_CHAINED_FIXUPS=0",
        "MEMORY_SIZE=4294967296", "SYSCTL_HW_PHYSICALCPU=8", "SYSCTL_HW_LOGICALCPU=8",
        f"OBJROOT={objroot}", f"SYMROOT={tree / 'build/xnu/ios-sym'}",
        f"DSTROOT={tree / 'build/xnu/ios-dst'}",
        f"LD_KERNEL_LIBS={sdk}/usr/local/lib/kernel/libcc_kext.a",
        f"CFLAGS_EXTRA={flags}",
        "KernelConfigTables.cpo_CFLAGS_ADD=-DXNU_NATIVE_AES=1 -DXNU_NATIVE_RAM_BLOCK=1 -DXNU_NATIVE_UFS=1",
        "prng_random.o_CFLAGS_ADD=-UXNU_SOURCE_CORECRYPTO14",
        "startup.o_CFLAGS_ADD=-DXNU_NATIVE_TRUST_CACHE=1",
        "vfs_conf.o_CFLAGS_ADD=-DMOCKFS=1",
        "ubc_subr.o_CFLAGS_ADD=-DXNU_NATIVE_CS_HASH_CACHE=1",
        "zalloc.o_CFLAGS_ADD=-DXNU_ZONE_PGZ_ALIGNMENT_PROBE=0",
        "start.o_SFLAGS_ADD=-DXNU_NATIVE_ARCH_TIMER=1",
        "copyio.o_CFLAGS_ADD=-march=armv8.1-a",
        "pcb.o_CFLAGS_ADD=-march=armv8.1-a",
        "platform_tests.o_CFLAGS_ADD=-march=armv8.1-a",
        f"vm_tests.o_CFLAGS_ADD=-O0 -g -fsanitize-undefined-strip-path-components={len(tree.parts)}",
        f"bsd_init.o_CFLAGS_ADD={BSD_INIT_FLAGS}",
        "IOUserClient.cpo_CFLAGS_ADD=-DXNU_NATIVE_MOBILE_DISPLAY=0 -DXNU_NATIVE_LEGACY_DISPLAY=1",
        "IOKitBSDInit.cpo_CFLAGS_ADD=-DXNU_OWNER_BOOT_MANIFEST=1",
        "pe_init.o_CFLAGS_ADD=-DXNU_DT_PANIC_REGION=1",
    ]


def component_objects(objpath):
    objects = []
    seen = set()
    root = objpath.resolve()
    for component in COMPONENTS:
        listing = root / component / "DEVELOPMENT" / f"{component}.filelist"
        lines = listing.read_text().splitlines()
        if not lines:
            raise ValueError(f"empty XNU component filelist: {listing}")
        for line in lines:
            source = Path(line)
            resolved = source.resolve()
            if not resolved.is_relative_to(root / component / "DEVELOPMENT"):
                raise ValueError(f"XNU filelist path is outside its component: {line}")
            relative = resolved.relative_to(root)
            if relative in seen or not resolved.is_file():
                raise ValueError(f"duplicate or missing XNU object: {line}")
            record = Path(str(resolved) + ".json")
            if not record.is_file():
                raise ValueError(f"missing XNU compile record: {record}")
            seen.add(relative)
            objects.append((relative, resolved, record))
    return objects


def logical_text(text, path_map):
    for actual, logical in path_map:
        text = text.replace(str(actual), logical)
    text = re.sub(r"(/__enuma_tmp__/[^/\"\s]+)-[0-9a-f]{6}(\.s)", r"\1\2", text)
    return re.sub(r"(-fsanitize-undefined-strip-path-components=)\d+", r"\g<1>2", text)


def export_objects(objpath, output, commands, path_map=()):
    objects = component_objects(objpath)
    metadata = [(name, objpath / name) for name in METADATA]
    for name, source in metadata:
        if not source.is_file():
            raise ValueError(f"missing XNU link metadata: {name}")
    (output / "link.filelist").write_text(
        "".join(f"objects/{relative.as_posix()}\n" for relative, _, _ in objects))
    members = [(f"objects/{relative.as_posix()}", path)
               for relative, path, _ in objects]
    members += [(f"metadata/{name}", source) for name, source in metadata]
    with tarfile.open(output / "xnu-objects.tar", "w") as archive:
        for name, source in members:
            info = archive.gettarinfo(str(source), arcname=name)
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = ""
            with source.open("rb") as stream:
                archive.addfile(info, stream)
        for relative, _, record in objects:
            text = record.read_text()
            fields = json.loads(text.rstrip().removesuffix(","))
            temporary = fields.get("output", "")
            if re.fullmatch(re.escape(relative.stem) + r"-[0-9a-f]{6}\.s", Path(temporary).name):
                text = text.replace(temporary, f"/__enuma_tmp__/{relative.stem}.s")
            data = logical_text(text, path_map).encode()
            info = archive.gettarinfo(str(record), arcname=f"compile-records/{relative.as_posix()}.json")
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = ""
            info.size = len(data)
            archive.addfile(info, io.BytesIO(data))
    commands = json.loads(logical_text(json.dumps(commands), path_map))
    manifest = {"scope": "xnu-base-objects", "object_count": len(objects),
                "perl_sha256": PERL_SHA256,
                "component_order": list(COMPONENTS),
                "objects": [{"path": f"objects/{relative.as_posix()}", "sha256": sha256(path)}
                            for relative, path, _ in objects],
                "metadata": [{"path": f"metadata/{name}", "sha256": sha256(source)}
                             for name, source in metadata],
                "commands": commands}
    (output / "objects.json").write_text(json.dumps(manifest, indent=2) + "\n")


def workspace(output):
    location = os.environ.get("BK_INCREMENTAL_WORKSPACE")
    if not location:
        work = output / "work"
        work.mkdir()
        return work, None, None
    family = Path(location)
    family.mkdir(parents=True, exist_ok=True)
    state_path = family / "state.json"
    try:
        state = json.loads(state_path.read_text())
    except (FileNotFoundError, json.JSONDecodeError):
        state = {}
    work = family / "work"
    name = state.get("work")
    script_digest = sha256(Path(__file__))
    if (state.get("status") == "complete" and name == "work"
            and state.get("script_digest") == script_digest
            and (work / "tree").is_dir()):
        previous = state.get("source_digest")
    else:
        if work.exists():
            shutil.rmtree(work)
        work.mkdir(parents=True, exist_ok=True)
        previous = None
    state_path.write_text(json.dumps({"status": "building", "work": work.name,
                                      "script_digest": script_digest}) + "\n")
    return work, state_path, previous


def preserve_generated_times(tree):
    result = {}
    for root, objects in ((tree / ".cache/xnu-work", False),
                          (tree / ".cache/fakeroot", False),
                          (tree / "build/xnu/ios-obj", True)):
        for directory, dirs, files in os.walk(root):
            dirs[:] = [name for name in dirs if name != ".git"]
            for name in files:
                path = Path(directory) / name
                if (not path.is_symlink() and
                        not (objects and path.suffix in (".o", ".cpo", ".json"))):
                    stat = path.stat()
                    result[path] = (stat.st_size, stat.st_atime_ns, stat.st_mtime_ns, sha256(path))
    return result


def restore_unchanged_times(tree, records):
    for root, objects in ((tree / ".cache/xnu-work", False),
                          (tree / ".cache/fakeroot", False),
                          (tree / "build/xnu/ios-obj", True)):
        for directory, dirs, files in os.walk(root):
            dirs[:] = [name for name in dirs if name != ".git"]
            for name in files:
                path = Path(directory) / name
                if (not path.is_symlink() and
                        not (objects and path.suffix in (".o", ".cpo", ".json"))):
                    old = records.get(path)
                    if not old:
                        os.utime(path, None)
                        continue
                    stat = path.stat()
                    old_size, old_atime, old_mtime, old_digest = old
                    if stat.st_size == old_size and stat.st_mtime_ns == old_mtime:
                        continue
                    if stat.st_size == old_size and sha256(path) == old_digest:
                        os.utime(path, ns=(old_atime, old_mtime))
                    else:
                        os.utime(path, None)


def build(output):
    output.mkdir()
    work, state_path, previous = workspace(output)
    env = build_environment(work)
    env["MAKEFLAGS"] = "-r"
    if state_path:
        env.update(GIT_CONFIG_COUNT="2", GIT_CONFIG_KEY_0="safe.directory",
                   GIT_CONFIG_VALUE_0=str(work / "tree/.cache/xnu-work"),
                   GIT_CONFIG_KEY_1="safe.directory",
                   GIT_CONFIG_VALUE_1=str(output / "stage/tree/.cache/xnu-work"))
    os.environ.clear()
    os.environ.update(env)
    check_perl(Path("/usr/bin/perl"))
    commands = []
    log = output / "build.log"

    def run(args, **kwargs):
        argv = [str(arg) for arg in args]
        offset = log.stat().st_size if log.exists() else 0
        with log.open("a") as stream:
            result = subprocess.run(argv, stdout=stream, stderr=subprocess.STDOUT, **kwargs)
        commands.append({"argv": argv, "cwd": str(kwargs.get("cwd", Path.cwd())),
                         "exit": result.returncode})
        (output / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        check_log(log, offset, result.returncode, kwargs.get("cwd"))

    spec = importlib.util.spec_from_file_location("enuma_header_regen", REGEN)
    regen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(regen)
    regen.OLD = DEVICE / "inputs/enuma-core-ext"
    regen.run = run
    def set_work(path):
        regen.ROOT = path
        regen.TREE = path / "tree"
        regen.XNU = regen.TREE / ".cache/xnu-work"
        regen.SDK = regen.TREE / ".cache/fakeroot"

    current = os.environ.get("BK_INCREMENTAL_DIGEST")
    if previous is None:
        set_work(work)
        regen.prepare()
        regen.generate()
    elif previous != current:
        stage = output / "stage"
        stage.mkdir()
        set_work(stage)
        regen.prepare()
        source = regen.XNU
        set_work(work)
        sync = ["/usr/bin/rsync", "-a", "--checksum", "--delete", "--exclude=/.git",
                str(source) + "/", str(regen.XNU) + "/"]
        preview = subprocess.run([*sync[:1], "--dry-run", "--itemize-changes", *sync[1:]],
                                 text=True, capture_output=True, check=True)
        if sum(line.startswith("*deleting ") for line in preview.stdout.splitlines()) > 50:
            raise ValueError("incremental source sync would delete more than 50 entries")
        times = preserve_generated_times(regen.TREE)
        run(sync)
        restore_unchanged_times(regen.TREE, times)
        regen.generate()
        restore_unchanged_times(regen.TREE, times)
    else:
        set_work(work)
    tree = regen.TREE
    objpath = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    make = ["/usr/bin/make", "-j8", "-f", str(regen.XNU / "Makefile")]
    common = make_arguments(tree)
    targets = [f"build_all_recurse_into_{name}" for name in (*COMPONENTS, "config")]
    for _ in range(2):
        run([*make, *targets, *common], cwd=objpath, env=make_environment(tree))
    run([*make, "version.o", "lastkerneldataconst.o", "lastkernelconstructor.o",
         "nonlto.o", *common], cwd=objpath, env=make_environment(tree))
    export_objects(objpath, output, commands[-2:],
                   ((tree, "/__enuma_build__"), (output, "/__enuma_output__"),
                    (Path(env["TMPDIR"]), "/__enuma_tmp__"),
                    (TOOL, "/__enuma_toolchain__")))
    check_perl(Path("/usr/bin/perl"))
    if state_path:
        state_path.write_text(json.dumps({"status": "complete", "work": work.name,
                                          "source_digest": current,
                                          "script_digest": sha256(Path(__file__))}) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
