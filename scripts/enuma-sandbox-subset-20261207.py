#!/usr/bin/env python3
"""Build a fixed XNU object subset inside the declared headers sandbox."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


DEVICE = Path(__file__).resolve().parents[1]
TARGETS = (
    "mach_vm_server.o", "alternate_debugger.o",
    "ipc_entry.o", "ipc_eventlink.o", "ipc_hash.o", "ipc_importance.o",
    "ipc_init.o", "ipc_kmsg.o", "ipc_mqueue.o", "ipc_notify.o", "ipc_object.o",
    "ipc_policy.o", "ipc_port.o", "ipc_pset.o", "ipc_right.o", "ipc_space.o",
    "ipc_service_port.o", "ipc_voucher.o", "mach_debug.o", "mach_kernelrpc.o",
    "mach_msg.o", "mach_port.o", "affinity.o", "ast.o", "backtrace.o", "btlog.o",
    "build_config.o", "clock.o", "clock_oldops.o", "coalition.o", "compact_id.o",
    "core_analytics.o", "counter_common.o",
)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build(output):
    output.mkdir()
    headers = load("enuma_headers", DEVICE / "profiles/enuma/headers.py")
    headers.build(output / "headers.tar")
    xnu = headers.xnu
    tree = output / "headers-work/tree"
    obj = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT"
    env = xnu.make_environment(tree)
    env.update(SOURCE=str(tree / ".cache/xnu-work/osfmk") + "/",
               RELATIVE_SOURCE_PATH="./osfmk", TARGET=str(obj) + "/")
    results = []
    objects = output / "objects"
    logs = output / "logs"
    objects.mkdir()
    logs.mkdir()
    for name in TARGETS:
        command = ["/usr/bin/make", "-j8", "-f", str(obj / "Makefile"), name,
                   *xnu.make_arguments(tree)]
        result = subprocess.run(command, cwd=obj, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, check=False)
        (logs / (name + ".log")).write_text(result.stdout)
        ok = result.returncode == 0 and (obj / name).is_file()
        if ok:
            shutil.copyfile(obj / name, objects / name)
        results.append({"object": name, "exit": result.returncode, "ok": ok})
    (output / "results.json").write_text(json.dumps(results, indent=2) + "\n")
    print(json.dumps(results, indent=2), flush=True)
    if not all(item["ok"] for item in results):
        raise RuntimeError(f"XNU subset failed; see {output / 'results.json'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    build(parser.parse_args().output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
