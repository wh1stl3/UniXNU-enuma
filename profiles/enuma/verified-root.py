#!/usr/bin/env python3
"""Build the candidate's verified-root dependency archive from declared inputs."""

import argparse
import ctypes
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import uuid


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
OWNER = DEVICE.parent / "external/enuma-full-ext/owner-verified-block-20261203"
VERIFIED = BASE / "kits/VerifiedRoot"
PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
MEMBERS = ("verified_root.o", "xnu_crypto.o", "provider.o")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def check_report(report, policy_hash, anchor_hash, view, status):
    if (report["base_commit"] != PIN or report["vr_open_exit"] != 0
            or report["blocks_verified"] != (report["raw_bytes"] + 4095) // 4096
            or report["policy_sha256"] != policy_hash
            or report["anchor_sha256"] != anchor_hash):
        raise ValueError("verified-root report does not match the declared inputs")
    if (status != 0 or view.block_count != report["blocks_verified"]
            or view.image_bytes != report["raw_bytes"]
            or view.generation != report["generation"]
            or str(uuid.UUID(bytes=bytes(view.volume_uuid))).upper() != report["volume_uuid"]
            or bytes(view.image_sha256).hex() != report["image_sha256_signed"]):
        raise ValueError(f"current signed policy verification failed: {status}")


def verify_policies(work, verifier):
    library = work / "verified-root-host.so"
    subprocess.run(["/usr/bin/cc", "-shared", "-fPIC", "-I", str(VERIFIED / "include"),
                    str(VERIFIED / "src/verified_root.c"),
                    str(VERIFIED / "tests/openssl_provider.c"), "-lcrypto",
                    "-o", str(library)], check=True)
    host = ctypes.CDLL(str(library))
    host.vr_host_open.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p,
                                 ctypes.c_uint64, ctypes.POINTER(verifier.View)]
    results = []
    for name in ("os", "systemos"):
        report_path = OWNER / (name + "-report.json")
        report = json.loads(report_path.read_text())
        policy, anchor, policy_hash, anchor_hash = verifier.input_buffers(
            OWNER / (name + "-policy.bin"), OWNER / "anchor.bin")
        view = verifier.View()
        status = host.vr_host_open(policy, len(policy), anchor, 1, ctypes.byref(view))
        check_report(report, policy_hash, anchor_hash, view, status)
        results.append({"name": name, "policy_sha256": policy_hash,
                        "anchor_sha256": anchor_hash, "vr_host_open": status,
                        "blocks_verified_in_report": report["blocks_verified"]})
    if results[0]["policy_sha256"] == results[1]["policy_sha256"]:
        raise ValueError("OS and SystemOS policies must be distinct")
    return results


def build(headers_archive, xnu_archive, ufs_object, output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    direct = load("enuma_direct_board", DEVICE / "profiles/enuma/direct-board.py")
    verifier = load("enuma_policy_verifier", DEVICE / "scripts/verify-enuma-owner-policy.py")
    policies = verify_policies(work, verifier)
    headers = work / "headers"
    core.unpack_headers(headers_archive, headers)
    with tarfile.open(xnu_archive, "r:") as archive:
        record = direct.compile_record(archive, "bsd/DEVELOPMENT/bsd_init.o")
    source = headers / "source/bsd/kern/bsd_init.c"
    cwd, argv = direct.retarget(record, headers, "bsd", source, work / "placeholder.o")
    record_path = work / "compile-record.json"
    record_path.write_text(json.dumps({"directory": str(cwd), "file": str(source),
                                       "arguments": argv}) + "\n")
    provider = work / "provider"
    env = dict(os.environ)
    env["PATH"] = ("/opt/unixnu-linux/CommandLineTools/usr/bin:"
                   "/opt/unixnu-linux/bin:/usr/local/bin:/usr/bin:/bin")
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    command = [sys.executable, "-B", str(DEVICE / "scripts/build-enuma-verified-root-provider.py"),
               "production", "--output", str(provider), "--compile-record", str(record_path),
               "--candidate", str(ufs_object), "--anchor", str(OWNER / "anchor.bin"),
               "--os-policy", str(OWNER / "os-policy.bin"),
               "--systemos-policy", str(OWNER / "systemos-policy.bin")]
    result = subprocess.run(command, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    log = work / "provider.log"
    log.write_text(result.stdout)
    if result.returncode:
        raise ValueError(f"verified-root provider: {direct.first_error(result.stdout, result.returncode)}; log: {log}")
    audit = json.loads((provider / "result.json").read_text())
    if audit["mode"] != "production" or audit["unresolved_provider"]:
        raise ValueError("verified-root provider symbol audit failed")
    library = output / "libVerifiedRootDependencies.a"
    subprocess.run([direct.ARCHIVER, "rcsD", str(library),
                    *(str(provider / name) for name in MEMBERS)], check=True, env=env)
    members = subprocess.check_output([direct.ARCHIVER, "t", str(library)],
                                      text=True, env=env).splitlines()
    if members != list(MEMBERS):
        raise ValueError("unexpected verified-root archive members")
    manifest = {
        "scope": "verified-root-dependencies", "link_closure_complete": False,
        "source": "UniXNU/VerifiedRoot@974f043d0c71ba2e60331483a41c6c6d35274ee3, BSD-2-Clause-Patent",
        "policies": policies, "whole_image_blocks_reverified": False,
        "kernel_linked": False, "members": members,
        "archive_sha256": direct.sha256(library),
    }
    (output / "verified-root.json").write_text(json.dumps(manifest, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--ufs", type=Path, nargs=2, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.xnu[0].resolve(), args.ufs[0].resolve(),
          args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.CalledProcessError) as exc:
        raise SystemExit(str(exc))
