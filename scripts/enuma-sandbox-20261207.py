#!/usr/bin/env python3
"""Run declared enuma profile nodes in a private filesystem namespace."""

import argparse
import ctypes
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


SCRIPT = Path(__file__).resolve()
DEVICE = SCRIPT.parent.parent


def absolute(root, value):
    return Path(os.path.abspath(root / value))


def declared_paths(profile, node, spec):
    config = json.loads(profile.read_text())
    root = absolute(profile.parent, config.get("root", "."))
    declaration = json.loads(spec) if spec else config["nodes"][node]
    return root, [absolute(root, item["path"]) for item in declaration["inputs"]
                  if "path" in item]


def executable(command, cwd, paths):
    program = command[0]
    selected = (absolute(cwd, program) if "/" in program else
                Path(shutil.which(program, path=os.environ["PATH"]) or ""))
    if not selected.is_file():
        raise ValueError(f"node executable not found: {program}")
    real = selected.resolve()
    if not any(real == p.resolve() or
               (p.is_dir() and real.is_relative_to(p.resolve())) for p in paths):
        raise ValueError(f"node executable is not declared: {selected}")
    return selected


def mount(source, target, readonly):
    target.parent.mkdir(parents=True, exist_ok=True)
    if source.is_dir():
        target.mkdir(exist_ok=True)
    else:
        target.touch(exist_ok=True)
    subprocess.run(["/usr/bin/mount", "--bind", str(source), str(target)], check=True)
    if readonly:
        subprocess.run(["/usr/bin/mount", "-o", "remount,bind,ro", str(target)], check=True)


def staged_input(path, staging):
    if not path.is_relative_to("/mnt/d"):
        return path
    target = staging / path.relative_to("/")
    target.parent.mkdir(parents=True, exist_ok=True)
    if path.is_dir():
        shutil.copytree(path, target, symlinks=True)
    else:
        shutil.copy2(path, target)
    return target


def drop_capabilities():
    libc = ctypes.CDLL(None, use_errno=True)
    prctl = libc.prctl
    for capability in range(41):
        if prctl(24, capability, 0, 0, 0) != 0:
            raise OSError(ctypes.get_errno(), "PR_CAPBSET_DROP failed")
    if prctl(38, 1, 0, 0, 0) != 0:
        raise OSError(ctypes.get_errno(), "PR_SET_NO_NEW_PRIVS failed")

    class Header(ctypes.Structure):
        _fields_ = [("version", ctypes.c_uint32), ("pid", ctypes.c_int)]

    class Data(ctypes.Structure):
        _fields_ = [("effective", ctypes.c_uint32), ("permitted", ctypes.c_uint32),
                    ("inheritable", ctypes.c_uint32)]

    header = Header(0x20080522, 0)
    data = (Data * 2)()
    if libc.capset(ctypes.byref(header), ctypes.byref(data)) != 0:
        raise OSError(ctypes.get_errno(), "capset failed")


def enter(profile, node, spec, out, generated, masks, devices, rootdir, staging, command):
    config = json.loads(profile.read_text())
    declaration = json.loads(spec) if spec else config["nodes"][node]
    root, paths = declared_paths(profile, node, spec)
    cwd = absolute(root, declaration.get("cwd", "."))
    program = executable(command, cwd, paths)
    paths.extend(generated)
    paths.append(program)
    out = out.resolve()
    for path in paths:
        if not path.exists():
            raise ValueError(f"declared input missing: {path}")
        if path == out or path.is_relative_to(out) or out.is_relative_to(path):
            raise ValueError(f"input overlaps writable output: {path}")
    git_config = Path(os.environ["GIT_CONFIG_GLOBAL"])
    paths.append(git_config)
    program_real = program.resolve()
    aliases = [path for path in paths if path.is_file() and path != program_real
               and path.resolve() == program_real]
    paths = [path for path in paths if path not in aliases]
    paths.append(program_real)

    subprocess.run(["/usr/bin/mount", "-t", "tmpfs", "-o", "mode=755",
                    "tmpfs", str(rootdir)], check=True)
    for alias in set(aliases):
        target = rootdir / alias.relative_to("/")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.symlink_to(program_real)
    mounted = []
    for path in sorted(set(paths), key=lambda p: (len(p.parts), str(p))):
        if any(path.is_relative_to(parent) for parent in mounted):
            continue
        mount(staged_input(path, staging), rootdir / path.relative_to("/"), True)
        if path.is_dir():
            mounted.append(path)
    for path in masks:
        if not any(path.is_relative_to(parent) for parent in mounted):
            raise ValueError(f"mask is outside declared directories: {path}")
        target = rootdir / path.relative_to("/")
        if not target.is_dir():
            raise ValueError(f"masked directory missing: {path}")
        subprocess.run(["/usr/bin/mount", "-t", "tmpfs", "-o", "mode=555",
                        "tmpfs", str(target)], check=True)
        subprocess.run(["/usr/bin/mount", "-o", "remount,ro", str(target)], check=True)
    for device in devices:
        if device != Path("/dev/null"):
            raise ValueError(f"unsupported sandbox device: {device}")
        mount(device, rootdir / device.relative_to("/"), False)
    mount(out, rootdir / out.relative_to("/"), False)
    for path in (cwd, Path(os.environ["HOME"]), Path(os.environ["TMPDIR"])):
        (rootdir / path.relative_to("/")).mkdir(parents=True, exist_ok=True)
    os.chroot(rootdir)
    os.chdir(cwd)
    drop_capabilities()
    os.execve(str(program), [str(program), *command[1:]], dict(os.environ))


def run(profile, node, spec, out, generated, masks, devices, command):
    staging = Path(tempfile.mkdtemp(prefix=".sandbox-inputs-", dir=out.parent))
    with tempfile.TemporaryDirectory(prefix=".sandbox-root-", dir=out) as rootdir:
        argv = ["/usr/bin/unshare", "--mount", "--net", "--fork",
                sys.executable, "-B", str(SCRIPT), "enter", "--profile", str(profile),
                "--node", node, "--out", str(out), "--rootdir", rootdir,
                "--staging", str(staging)]
        if spec:
            argv.extend(("--spec", spec))
        for path in generated:
            argv.extend(("--generated", str(path)))
        for path in masks:
            argv.extend(("--mask", str(path)))
        for path in devices:
            argv.extend(("--device", str(path)))
        argv.extend(("--", *command))
        return subprocess.run(argv, check=False).returncode


def wrapped(config, profile, selected, runtime):
    nodes = config["nodes"]
    seen = set()

    def visit(name):
        if name in seen:
            return
        node = nodes[name]
        deps = [item["node"] for item in node["inputs"] if "node" in item]
        for dep in deps:
            visit(dep)
        node["inputs"].extend(runtime["inputs"])
        spec = json.dumps({"inputs": [item for item in node["inputs"] if "path" in item],
                           "cwd": node.get("cwd", ".")}, separators=(",", ":"))
        node["inputs"].append({"path": str(SCRIPT), "kind": "source"})
        command = [sys.executable, "-B", str(SCRIPT), "run", "--profile", str(profile),
                   "--node", name, "--spec", spec, "--out", "{out}"]
        for dep in deps:
            command.extend(("--generated", f"{{node:{dep}}}"))
        for path in runtime["masks"]:
            command.extend(("--mask", path))
        for path in runtime.get("devices", []):
            command.extend(("--device", path))
        node["command"] = [*command, "--", *node["command"]]
        seen.add(name)

    for name in selected:
        visit(name)
    return config


def build(profile, selected, work, environment, runtime_path, export, subset):
    from bk.pipeline import build_nodes

    work.mkdir(parents=True, exist_ok=True)
    filesystem = subprocess.check_output(
        ["/usr/bin/findmnt", "--noheadings", "--output", "FSTYPE", "--target", str(work)],
        text=True).strip()
    if filesystem != "ext4":
        raise ValueError(f"sandbox work directory must be on ext4, got {filesystem}: {work}")
    config = json.loads(profile.read_text())
    runtime = json.loads(runtime_path.read_text())
    selected = list(selected)
    if subset:
        script = DEVICE / "scripts/enuma-sandbox-subset-20261207.py"
        module_spec = importlib.util.spec_from_file_location("enuma_sandbox_subset", script)
        module = importlib.util.module_from_spec(module_spec)
        module_spec.loader.exec_module(module)
        config["nodes"]["sandbox-xnu-subset"] = {
            "command": [sys.executable, "-B", str(script), "--output", "{out}/result"],
            "inputs": [*config["nodes"]["headers"]["inputs"],
                       {"path": str(script), "kind": "source"}],
            "outputs": [f"{{out}}/result/objects/{name}" for name in module.TARGETS],
        }
        selected.extend(("sandbox-xnu-subset", "keystore", "store-ramblock"))
    if not selected:
        raise ValueError("select --node or --subset")
    python = next(item for item in config["nodes"]["headers"]["inputs"]
                  if item.get("path") == "/usr/local/bin/python3")
    config["nodes"]["sandbox-selection"] = {
        "command": [sys.executable, "-c",
                    "from pathlib import Path; import sys; Path(sys.argv[1]).write_bytes(b'ok')",
                    "{out}/complete"],
        "inputs": [*({"node": name, "kind": "generated"} for name in selected), python],
        "outputs": ["{out}/complete"],
    }
    config = wrapped(config, profile, ["sandbox-selection"], runtime)
    try:
        done, executed, _ = build_nodes(profile, config, work, work.parent / "cache",
                                        to="sandbox-selection", cache_enabled=False,
                                        environment=json.loads(environment.read_text()))
    except RuntimeError as exc:
        if isinstance(exc.__cause__, subprocess.CalledProcessError):
            print(exc.__cause__.stdout.decode(errors="replace")[-8000:], file=sys.stderr)
        raise
    exported = {}
    if export:
        export = export.resolve()
        if not export.is_relative_to(DEVICE / "out"):
            raise ValueError(f"export must be below device out: {export}")
        export.mkdir(parents=True, exist_ok=False)
        for name in selected:
            exported[name] = []
            for index, source in enumerate(done[name]):
                target = export / f"{name}-{index}-{source.name}"
                shutil.copy2(source, target)
                exported[name].append(str(target))
    print(json.dumps({"executed": executed, "outputs": {
        name: [str(path) for path in done[name]] for name in selected},
        "exported": exported}, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="mode", required=True)
    for mode in ("run", "enter"):
        child = sub.add_parser(mode)
        child.add_argument("--profile", type=Path, required=True)
        child.add_argument("--node", required=True)
        child.add_argument("--spec")
        child.add_argument("--out", type=Path, required=True)
        child.add_argument("--generated", type=Path, action="extend", nargs="+", default=[])
        child.add_argument("--mask", type=Path, action="append", default=[])
        child.add_argument("--device", type=Path, action="append", default=[])
        if mode == "enter":
            child.add_argument("--rootdir", type=Path, required=True)
            child.add_argument("--staging", type=Path, required=True)
        child.add_argument("command", nargs=argparse.REMAINDER)
    driver = sub.add_parser("build")
    driver.add_argument("--profile", type=Path, required=True)
    driver.add_argument("--environment", type=Path, required=True)
    driver.add_argument("--runtime", type=Path, required=True)
    driver.add_argument("--work", type=Path, required=True)
    driver.add_argument("--export", type=Path)
    driver.add_argument("--node", action="append", default=[])
    driver.add_argument("--subset", action="store_true")
    args = parser.parse_args()
    if args.mode == "build":
        build(args.profile.resolve(), args.node, args.work.resolve(),
              args.environment.resolve(), args.runtime.resolve(), args.export, args.subset)
        return 0
    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        raise ValueError("missing node command")
    if args.mode == "run":
        return run(args.profile.resolve(), args.node, args.spec, args.out.resolve(),
                   args.generated, args.mask, args.device, command)
    enter(args.profile.resolve(), args.node, args.spec, args.out.resolve(), args.generated,
          args.mask, args.device, args.rootdir.resolve(), args.staging.resolve(), command)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
