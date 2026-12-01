#!/usr/bin/env python3
"""Build an isolated DataArk kernel and boot image from the frozen r13 inputs."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
CORE = ROOT.parents[1] / "UniXNU"
R13 = ROOT / "out/bootprogress-live-wait-lsd-r13"
EXEC = ROOT / "out/keystore-panel-20261127-r1"
PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
BOOT_SHA = "330d4cfc3cc5d143e85be5e328f383500d585cc8fb86c01dde6289192a0b8b58"
BASE_BOOT = ROOT / "out/seed-ls-a/boot.img"
MEMBER = "::/EFI/UniXNU/Payloads/kernel.macho"
MEMBERS = ("unixnu.toml", "Payloads/kernel.macho", "Payloads/kernel.macho.adt",
           "Payloads/kernel.macho.trustcache", "Payloads/scratch-data.img")
SEED_SHA = "3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5"
LOGICAL_SHA = "396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67"
EPOCH = 315532800


def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def run(argv, cwd, env):
    result = subprocess.run(list(map(str, argv)), cwd=cwd, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines()
                      if ("ld:" in line and "warning:" not in line)
                      or "Undefined symbols" in line or "error:" in line),
                     result.stdout.splitlines()[0] if result.stdout else "no output")
        raise SystemExit(f"{argv[0]}: {first} (exit {result.returncode})")
    return result.stdout


def build(out, enabled):
    if out.exists() or not out.is_relative_to((ROOT / "out").resolve()):
        raise SystemExit("output must be a new directory under device out")
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1",
               PATH="/home/wh1stl3/.local/bin:" + os.environ["PATH"],
               TZ="UTC", MTOOLS_SKIP_CHECK="1")
    if run(["git", "-C", CORE, "rev-parse", "HEAD"], ROOT, env).strip() != PIN:
        raise SystemExit("base pin changed")
    if sha(BASE_BOOT) != BOOT_SHA:
        raise SystemExit("seed-ls boot input changed")
    out.mkdir(parents=True)
    src = out / "src/bsd/kern"
    src.mkdir(parents=True)
    source = src / "kern_exec.c"
    shutil.copyfile(EXEC / "kern_exec.c", source)
    for pattern in ("*.h", "*.inc"):
        for dependency in EXEC.glob(pattern):
            shutil.copyfile(dependency, src / dependency.name)
    run(["patch", "--fuzz=0", "-p1", "-i", ROOT / "patches/xnu/enuma-data-ark.patch"],
        out / "src", env)
    text = source.read_text()
    anchor = ('\tint data_error = native_owner_data_prepare(p, (user_addr_t)scratch_addr);\n'
              '#if defined(XNU_ENUMA_DATA_ARK) && XNU_ENUMA_DATA_ARK\n'
              '\textern void enuma_data_ark(dev_t);\n'
              '\tif (!data_error) enuma_data_ark(native_owner_data_device);\n#endif\n'
              '\tif (data_error) panic("offline scratch Data mount failed: %d", data_error);\n')
    if text.count(anchor) != 1 or text.count("enuma_data_ark(native_owner_data_device)") != 1:
        raise SystemExit("DataArk hook placement is not unique")
    cc = json.loads((EXEC / "commands.json").read_text())["compile-kern_exec.o"]
    sys.path.insert(0, str(CORE / "scripts"))
    from unixnu.kernel import linux_env
    env.update(linux_env(SimpleNamespace(tree=Path(cc["cwd"]).parents[3])))
    env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]
    command = cc["argv"][:]
    command[2] = str(source)
    command[4] = str(out / "kern_exec.o")
    command += ["-iquote", str(EXEC), "-I", str(ROOT / "package"),
                "-ffile-prefix-map=" + str(out) + "=/enuma-data-ark",
                "-D", "XNU_ENUMA_DATA_ARK=" + str(int(enabled))]
    run(command, cc["cwd"], env)
    os.utime(out / "kern_exec.o", (EPOCH, EPOCH))
    objects = []
    if enabled:
        for name in ("EnumaDataArk", "EnumaDataArkMetadata"):
            obj = out / (name + ".o")
            args = command[:]
            args[2] = str(ROOT / "package" / (name + ".c"))
            args[4] = str(obj)
            args.append("-mgeneral-regs-only")
            run(args, cc["cwd"], env)
            os.utime(obj, (EPOCH, EPOCH))
            objects.append(obj)
        probe = (ROOT / "package/EnumaDataArk.c").read_text()
        forbidden = ("UIO_WRITE", "O_CREAT", "O_TRUNC", "FWRITE", "VNOP_FSYNC",
                     "VNOP_WRITE", "VNOP_CREATE", "VNOP_REMOVE", "VNOP_RENAME",
                     "VNOP_SETATTR", "VATTR_SET", "vnode_setattr", "vnode_setsize",
                     "vn_open_auth", "vnode_open", "vn_create", "vn_remove", "vn_rename",
                     "vn_authorize_mkdir", "vnode_update_identity", "ark_mkdir",
                     "ark_write", "ark_xml")
        if any(token in probe for token in forbidden) or probe.count("vn_rdwr(UIO_READ") != 1:
            raise SystemExit("read-only source invariant failed")
        imports = run(["llvm-nm", "-u", objects[0]], out, env)
        if any("_" + token in imports for token in forbidden):
            raise SystemExit("read-only object imports a forbidden write interface")
        if any("_" + name not in imports for name in
               ("kernel_thread_start", "assert_wait_deadline", "thread_block")):
            raise SystemExit("polling thread imports are missing")
    files = (R13 / "link.filelist").read_text()
    old = str(EXEC / "kern_exec.o")
    if files.count(old) != 1:
        raise SystemExit("baseline kern_exec object is not unique")
    commands = json.loads((R13 / "commands.json").read_text())
    files = files.replace(old, str(out / "kern_exec.o"))
    if enabled:
        panel = out / "panel"
        panel.mkdir()
        for pattern in ("*.h", "*.inc"):
            for dependency in R13.glob(pattern):
                shutil.copyfile(dependency, panel / dependency.name)
        shutil.copyfile(R13 / "video_console.c", panel / "video_console.c")
        banner = panel / "live-banner.inc"
        text = banner.read_text()
        substitutions = (
            ('#include "EnumaAksReport.h"\n',
             '#include "EnumaAksReport.h"\n#include "EnumaDataArkPanel.h"\n'),
            ('\tpanel_bb_reports(page);\n',
             '\tpanel_bb_reports(page);\n'
             '\tenuma_data_ark_row(page->main[42].text, PANEL_COLS, &enuma_data_ark_report);\n'
             '\tpage->main[42].fg = PANEL_WHITE;\n'),
            ('\tenuma_live_log_lines();\n',
             '\tenuma_live_log_lines();\n'
             '\tenuma_data_ark_row(enuma_live_rows[10], LIVE_COLS, &enuma_data_ark_report);\n'),
        )
        for source_text, replacement in substitutions:
            if text.count(source_text) != 1:
                raise SystemExit("panel source anchor is not unique")
            text = text.replace(source_text, replacement)
        banner.write_text(text)
        raster = panel / "live-raster.h"
        text = raster.read_text()
        before = "LIVE_DIAG_ROWS = 10, LIVE_ROWS = LIVE_DIAG_ROWS + 12"
        if text.count(before) != 1:
            raise SystemExit("panel geometry anchor is not unique")
        raster.write_text(text.replace(before, "LIVE_DIAG_ROWS = 11, LIVE_ROWS = LIVE_DIAG_ROWS + 12"))
        video = commands["compile-video_console.o"]
        args = video["argv"][:]
        args[2] = str(panel / "video_console.c")
        args[4] = str(out / "video_console.o")
        args += ["-I", str(ROOT / "package"),
                 "-ffile-prefix-map=" + str(out) + "=/enuma-data-ark"]
        run(args, video["cwd"], env)
        os.utime(out / "video_console.o", (EPOCH, EPOCH))
        old_video = str(R13 / "video_console.o")
        if files.count(old_video) != 1:
            raise SystemExit("baseline video console object is not unique")
        files = files.replace(old_video, str(out / "video_console.o"))
    (out / "link.filelist").write_text(files)
    for tag in ("link", "prelink"):
        original = commands[tag]
        args = original["argv"][:]
        for name in ("link.filelist", "native.macho", "native-link.map", "prelink.macho"):
            args = [a.replace(str(R13 / name), str(out / name)) for a in args]
        args = [str(out) + "/" if a == str(R13) + "/" else a for a in args]
        if tag == "link":
            args.extend(map(str, objects))
        run(args, original["cwd"], env)
    for name in ("native.macho", "prelink.macho"):
        if run(["llvm-nm", "-u", out / name], out, env).strip():
            raise SystemExit(name + " has undefined symbols")
    assembly = run(["llvm-objdump", "-d", "--disassemble-symbols=_load_init_program",
                    out / "native.macho"], out, env)
    calls = re.findall(r"\bbl\s+[^\n]*<_enuma_data_ark>", assembly)
    if len(calls) != int(enabled):
        raise SystemExit("unexpected DataArk call count in load_init_program")

    data = BASE_BOOT.read_bytes()
    if data[:8] != b"ANDROID!":
        raise SystemExit("invalid baseline boot header")
    kernel_size, ramdisk_size = struct.unpack_from("<I", data, 8)[0], struct.unpack_from("<I", data, 16)[0]
    page = struct.unpack_from("<I", data, 36)[0]
    start = page * (1 + (kernel_size + page - 1) // page)
    payload = out / "payload.img"
    payload.write_bytes(data[start:start + ramdisk_size])
    before = {}
    for name in MEMBERS:
        path = out / ("before-" + name.replace("/", "_"))
        run(["mcopy", "-i", payload, "::/EFI/UniXNU/" + name, path], out, env)
        before[name] = sha(path)
    seed = out / "before-Payloads_scratch-data.img"
    sys.path.insert(0, str(CORE / "drivers/DarwinBoot/Test"))
    from packed_ramdisk import inspect
    seed_meta, _ = inspect(seed)
    if seed_meta != {"bytes": 2146996224, "sha256": LOGICAL_SHA,
                     "encoded_bytes": 2302096, "encoded_sha256": SEED_SHA, "packed": True}:
        raise SystemExit("scratch Data seed pin mismatch")
    staged = out / "staged-kernel.macho"
    shutil.copyfile(out / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    run(["mcopy", "-o", "-m", "-i", payload, staged, MEMBER], out, env)
    after = {}
    for name in MEMBERS:
        path = out / ("after-" + name.replace("/", "_"))
        run(["mcopy", "-i", payload, "::/EFI/UniXNU/" + name, path], out, env)
        after[name] = sha(path)
    if any(before[n] != after[n] for n in MEMBERS if n != "Payloads/kernel.macho"):
        raise SystemExit("unexpected payload member change")
    if after["Payloads/kernel.macho"] != sha(staged):
        raise SystemExit("kernel member readback mismatch")
    kernel = out / "boot-kernel.bin"
    kernel.write_bytes(data[page:page + kernel_size])
    sys.path.insert(0, str(CORE / "scripts"))
    from unixnu import bootimg
    from unixnu.cli import parser
    from unixnu.config import Context
    uefi = ROOT.parent / "uefi-enuma"
    ctx = Context(parser().parse_args([
        "bootimg", "-D", str(ROOT / "out/ufs-sm8250-fp-20261124-r65/device"),
        "--out", str(out / "work"),
        "--config", str(ROOT / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"),
        "--local-module", "soc:sm8250=" + str(ROOT.parent / "UniXNU-sm8250-common"),
    ]))
    image, _, _, _, _ = bootimg.settings(ctx, uefi)
    args = [sys.executable, uefi / "Resources/Scripts/mkbootimg.py", "--kernel", kernel,
            "--ramdisk", payload, "-o", out / "boot.img"]
    for key in bootimg.MKBOOTIMG_FLAGS:
        if key in image:
            args += ["--" + key, str(image[key])]
    run(args, out, env)
    final = (out / "boot.img").read_bytes()
    if len(final) != len(data) or final[start:start + ramdisk_size] != payload.read_bytes():
        raise SystemExit("boot payload or size mismatch")
    result = {"enabled": enabled, "boot_sha256": sha(out / "boot.img"),
              "kernel_sha256": sha(out / "prelink.macho"),
              "seed": seed_meta, "members_before": before, "members_after": after}
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result))


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[2] not in ("0", "1"):
        raise SystemExit("usage: build.py OUT 0|1")
    build(Path(sys.argv[1]).resolve(), sys.argv[2] == "1")
