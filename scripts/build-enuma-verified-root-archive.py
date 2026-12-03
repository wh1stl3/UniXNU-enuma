#!/usr/bin/env python3
"""Bind verified owner policies and the pinned VerifiedRoot implementation to ShengUfs."""

import argparse
import ctypes
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import uuid

from enuma_store_provider import selected


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def main(with_probe=False):
    if selected() == "stub":
        if with_probe:
            raise ValueError("verified-root probe requires the r64 store provider")
        print("stub store provider selected; skipping r64 VerifiedRoot archive")
        return
    device = Path(os.environ["UNIXNU_DEVICE"]).resolve()
    tree = Path.cwd()
    reports = [
        Path(os.environ["ENUMA_VERIFIED_ROOT_OS_REPORT"]).resolve(),
        Path(os.environ["ENUMA_VERIFIED_ROOT_SYSTEMOS_REPORT"]).resolve(),
    ]
    archive = tree / "build/sheng-ufs/libShengUfs.a"
    work_root = tree / "build/verified-root-provider"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="run-", dir=work_root))
    original = work / "libShengUfs.input.a"
    shutil.copyfile(archive, original)

    verifier_path = device / "scripts/verify-enuma-owner-policy.py"
    spec = importlib.util.spec_from_file_location("enuma_owner_policy_verifier", verifier_path)
    verifier = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(verifier)
    library = work / "verified-root.so"
    verified_root = verifier.BASE / "kits/VerifiedRoot"
    subprocess.run([
        "/usr/bin/cc", "-shared", "-fPIC", "-I", str(verified_root / "include"),
        str(verified_root / "src/verified_root.c"),
        str(verified_root / "tests/openssl_provider.c"), "-lcrypto", "-o", str(library),
    ], check=True, env=dict(os.environ, PATH=os.defpath))
    host = ctypes.CDLL(str(library))
    host.vr_host_open.argtypes = [
        ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_uint64,
        ctypes.POINTER(verifier.View),
    ]
    inputs = []
    for report_path in reports:
        report = json.loads(report_path.read_text())
        policy = Path(report["policy_path"]).resolve()
        anchor = Path(report["anchor_path"]).resolve()
        if (report["base_commit"] != verifier.PIN or report["vr_open_exit"] != 0
                or report["blocks_verified"] != (report["raw_bytes"] + 4095) // 4096):
            raise ValueError(f"incomplete verification report: {report_path}")
        policy_buffer, anchor_buffer, policy_hash, anchor_hash = verifier.input_buffers(policy, anchor)
        if policy_hash != report["policy_sha256"] or anchor_hash != report["anchor_sha256"]:
            raise ValueError(f"verified input changed: {report_path}")
        view = verifier.View()
        status = host.vr_host_open(policy_buffer, len(policy_buffer), anchor_buffer, 1, ctypes.byref(view))
        if (status != 0 or view.block_count != report["blocks_verified"]
                or view.image_bytes != report["raw_bytes"] or view.generation != report["generation"]
                or str(uuid.UUID(bytes=bytes(view.volume_uuid))).upper() != report["volume_uuid"]
                or bytes(view.image_sha256).hex() != report["image_sha256_signed"]):
            raise ValueError(f"current signed policy verification failed: {report_path} (status {status})")
        inputs.append({"report": str(report_path), "report_sha256": sha256(report_path),
                       "policy": str(policy), "policy_sha256": policy_hash,
                       "anchor": str(anchor), "anchor_sha256": anchor_hash})
    if inputs[0]["anchor_sha256"] != inputs[1]["anchor_sha256"]:
        raise ValueError("OS and SystemOS reports use different anchors")
    if inputs[0]["policy_sha256"] == inputs[1]["policy_sha256"]:
        raise ValueError("OS and SystemOS policies must be distinct")

    members = subprocess.check_output(["llvm-ar", "t", str(original)], text=True).splitlines()
    if members not in (["NativeUfs.o"], ["NativeUfs.o", "verified_root.o", "xnu_crypto.o", "provider.o"]):
        raise ValueError(f"unexpected ShengUfs archive members: {members}")
    candidate = work / "NativeUfs.o"
    with candidate.open("wb") as stream:
        subprocess.run(["llvm-ar", "p", str(original), "NativeUfs.o"], stdout=stream, check=True)
    pins = json.loads((device / "candidates/shengufs-r64-source-20261129/input-pins.json").read_text())
    if sha256(candidate) != pins["expected_object_sha256"]:
        raise ValueError("ShengUfs NativeUfs.o does not match the pinned r64 object")

    output = work / "provider"
    record = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json"
    command = [
        sys.executable, str(device / "scripts/build-enuma-verified-root-provider.py"),
        "production", "--output", str(output), "--compile-record", str(record),
        "--candidate", str(candidate), "--anchor", inputs[0]["anchor"],
        "--os-policy", inputs[0]["policy"], "--systemos-policy", inputs[1]["policy"],
    ]
    if with_probe:
        command += ["--probe-samples", os.environ["ENUMA_VERIFIED_ROOT_OS_SAMPLES"]]
    subprocess.run(command, check=True)
    merged = work / "libShengUfs.a"
    subprocess.run(["llvm-ar", "rcsD", str(merged), str(candidate),
                     *(str(output / name) for name in
                       ("verified_root.o", "xnu_crypto.o", "provider.o"))], check=True)
    if with_probe:
        probe = work / "libVerifiedRootProbe.a"
        subprocess.run(["llvm-ar", "rcsD", str(probe), str(output / "verified-root-probe.o")], check=True)
        probe_destination = tree / "build/verified-root-xnu/libVerifiedRootProbe.a"
        probe_destination.parent.mkdir(parents=True, exist_ok=True)
        os.replace(probe, probe_destination)
    result = {"inputs": inputs, "original_archive_sha256": sha256(original),
              "archive_sha256": sha256(merged), "provider_audit": str(output / "result.json"),
              "signature_check": "vr_host_open; full-block verification inherited from reports"}
    (work / "archive-result.json").write_text(json.dumps(result, indent=2) + "\n")
    os.replace(merged, archive)
    print(f"self-checked VerifiedRoot provider: {result['archive_sha256']}  {archive}")
    print(f"provider evidence: {work}")


if __name__ == "__main__":
    try:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--with-probe", action="store_true")
        main(parser.parse_args().with_probe)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        print(f"VerifiedRoot archive stopped: {exc}", file=sys.stderr)
        raise SystemExit(1)
