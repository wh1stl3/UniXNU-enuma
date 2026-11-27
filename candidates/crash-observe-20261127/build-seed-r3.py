#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Derive the next crash-observe image by swapping only the Data seed.

Host-only. Baseline: out/crash-observe-20261127-r1 (probe kernel
672f5342..., seed r2 5df2cc5e...). The single replaced payload member is
Payloads/scratch-data.img, with the r3 seed 2cf7601d... taken from
out/seedfix-systemgroup-20261127-r3/boot.img. The kernel, ADT, trustcache,
unixnu.toml (all boot arguments), FD and DTB stay unchanged, and boot.img is
rebuilt by the same official unixnu bootimg chain the baseline used.
"""
import hashlib
import importlib.util
import json
import os
import struct
import subprocess
import sys
from pathlib import Path
from types import SimpleNamespace

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
BASE_REPO = DEV.parent / "UniXNU"
OUT = (Path(sys.argv[1]).resolve() if len(sys.argv) > 1
       else DEV / "out/crash-observe-20261127-r2")

R1 = DEV / "out/crash-observe-20261127-r1"
SEED_BOOT = DEV / "out/seedfix-systemgroup-20261127-r3/boot.img"
BOOT_SHA = "5af3a277ebdd60063e230a0f3d9e159996dcbd0b111c433a58b223d7e2a45262"
PAYLOAD_SHA = "2139d1839202cc3616c68dd987c749e0cef06a81b0e0d70fabab43686f3dc32a"
KERNEL_SHA = "672f5342e3926cc6098e1daa8e02c9d46c1cf4b596c889f15b54ba8ef7059eec"
SEED_OLD = "5df2cc5ee9a1bf01f67a12864bf30793d85917b527c7bd31ad96f22a76fe756a"
SEED_NEW = "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2"
SEED_BYTES = 2211984
SEED_BOOT_SHA = "a37ca084bb00647d6fd80f80c168320e59863876868ffe53d6ad7f2e71b3e3a9"
BUDGET = 201326592
EPOCH = 315532800
MEMBER = "::/EFI/UniXNU/"
EXPECTED = {
    "unixnu.toml": "f02c33006a68ed9accc77eaa93a7824902836e8dedda785f7477fd3ba8039578",
    "Payloads/kernel.macho": KERNEL_SHA,
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": SEED_OLD,
}

records = {}


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def need(ok, message):
    if not ok:
        raise SystemExit("GATE FAILED: " + message)


def call(tag, argv, cwd=OUT, extra_env=None):
    argv = [str(a) for a in argv]
    env = {**os.environ, **(extra_env or {})}
    proc = subprocess.run(argv, cwd=str(cwd), env=env, capture_output=True)
    (OUT / (tag + ".log")).write_bytes(proc.stdout + proc.stderr)
    records[tag] = {"argv": argv, "cwd": str(cwd), "exit": proc.returncode}
    (OUT / "commands.json").write_text(json.dumps(records, indent=2) + "\n")
    need(proc.returncode == 0,
         f"{tag} exit {proc.returncode}: {proc.stdout[-500:]!r} {proc.stderr[-500:]!r}")
    return proc.stdout.decode(errors="replace")


def members(tag, image):
    text = call(tag, ["mdir", "-b", "-s", "-i", image, MEMBER],
                extra_env={"MTOOLS_SKIP_CHECK": "1"})
    return [line for line in text.splitlines()
            if line.startswith(MEMBER) and not line.endswith("/")]


def extract(image, member, dst):
    if dst.exists():
        dst.unlink()
    call("read-" + dst.name, ["mcopy", "-o", "-i", image, MEMBER + member, dst],
         extra_env={"MTOOLS_SKIP_CHECK": "1"})
    return dst


def extract_boot(path):
    data = Path(path).read_bytes()
    need(data[:8] == b"ANDROID!", f"{path}: magic")
    version = struct.unpack_from("<I", data, 40)[0]
    need(version == 1, f"{path}: header version {version}")
    kernel_size, ramdisk_size, page = (struct.unpack_from("<I", data, i)[0] for i in (8, 16, 36))
    need(page == 4096, f"{path}: page size")
    header = {"kernel_size": kernel_size, "ramdisk_size": ramdisk_size, "page": page,
              "kernel_address": struct.unpack_from("<I", data, 12)[0],
              "tags_address": struct.unpack_from("<I", data, 32)[0],
              "header_version": version,
              "os_version": struct.unpack_from("<I", data, 44)[0]}
    start = page
    kernel = data[start:start + kernel_size]
    ramdisk_start = page * (1 + (kernel_size + page - 1) // page)
    ramdisk = data[ramdisk_start:ramdisk_start + ramdisk_size]
    return data, header, kernel, ramdisk_start, ramdisk


def main():
    need(not (OUT / "boot.img").exists(), "output already built")
    (OUT / "tmp").mkdir(parents=True, exist_ok=True)
    need(digest(R1 / "boot.img") == BOOT_SHA, "baseline boot.img drift")
    need(digest(R1 / "payload.img") == PAYLOAD_SHA, "baseline payload.img drift")
    need(digest(SEED_BOOT) == SEED_BOOT_SHA, "seed r3 boot.img drift")
    ref = json.loads((R1 / "boot.json").read_text())

    # The seed is taken out of the r3 boot image, the same artifact named in
    # the request, so its identity is chain-checked rather than assumed.
    _, _, _, _, r3_ramdisk = extract_boot(SEED_BOOT)
    r3_payload = OUT / "tmp" / "seed-r3-payload.img"
    r3_payload.write_bytes(r3_ramdisk)
    staged = extract(r3_payload, "Payloads/scratch-data.img", OUT / "staged-seed.dbr")
    need(staged.stat().st_size == SEED_BYTES, f"seed size {staged.stat().st_size}")
    need(digest(staged) == SEED_NEW, "seed r3 member hash drift")

    base, base_header, base_kernel, base_ram_start, base_ramdisk = extract_boot(R1 / "boot.img")
    need(base_ramdisk == (R1 / "payload.img").read_bytes(),
         "baseline embedded payload differs from payload.img")

    limits = Path("/root/enuma-step10/inputs")
    fd = DEV.parent / "uefi-enuma/Build/enumaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
    dtb = limits / "enuma.dtb"
    need(digest(fd) == ref["fd_sha256"], "FD differs from baseline boot.json")
    need(digest(dtb) == ref["dtb_sha256"], "DTB differs from baseline boot.json")

    spec = importlib.util.spec_from_file_location(
        "r6", DEV / "candidates/bootprogress-20261125/build-full.py")
    r6 = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(r6)
    tree = r6.BASE / "out/enuma/ipados-17.7.11-21H461/enuma/tree"
    env = {**os.environ, **r6.linux_env(SimpleNamespace(tree=tree)),
           "TMPDIR": str(OUT / "tmp"), "PYTHONDONTWRITEBYTECODE": "1",
           "PYTHONPATH": str(BASE_REPO / "scripts")}
    env["PATH"] = "/home/wh1stl3/.local/bin:" + env["PATH"]
    os.environ.clear()
    os.environ.update(env)
    sys.path.insert(0, str(BASE_REPO / "scripts"))

    image = OUT / "payload.img"
    image.write_bytes(base_ramdisk)
    before = members("members-before", image)
    need(len(before) == 5 and len(set(before)) == 5, "unexpected baseline member list")
    before_hashes = {}
    for line in before:
        member = line[len(MEMBER):]
        dst = OUT / "tmp" / ("before-" + member.replace("/", "_"))
        before_hashes[member] = digest(extract(image, member, dst))
    need(before_hashes == EXPECTED, f"baseline member hash drift: {before_hashes}")
    base_toml = (OUT / "tmp" / "before-unixnu.toml").read_bytes()

    os.utime(staged, (EPOCH, EPOCH))
    call("write-seed", ["env", "MTOOLS_SKIP_CHECK=1", "TZ=UTC", "mcopy", "-o", "-m", "-i",
                        image, staged, MEMBER + "Payloads/scratch-data.img"])
    after = members("members-after", image)
    need(sorted(before) == sorted(after), "payload member list changed")
    after_hashes = {}
    for line in after:
        member = line[len(MEMBER):]
        dst = OUT / "tmp" / ("after-" + member.replace("/", "_"))
        after_hashes[member] = digest(extract(image, member, dst))
    changed = [m for m in before_hashes if before_hashes[m] != after_hashes[m]]
    need(changed == ["Payloads/scratch-data.img"], f"members changed: {changed}")
    need(after_hashes["Payloads/scratch-data.img"] == SEED_NEW, "new seed hash drift")
    need((OUT / "tmp" / "after-Payloads_scratch-data.img").stat().st_size == SEED_BYTES,
         "embedded seed size drift")
    need((OUT / "tmp" / "after-unixnu.toml").read_bytes() == base_toml,
         "boot arguments changed")

    from unixnu import bootimg
    from unixnu.cli import parser
    from unixnu.config import Context

    ctx = Context(parser().parse_args([
        "bootimg", "-D", str(DEV / "out/ufs-sm8250-fp-20261124-r65/device"),
        "--out", str(OUT / "work"),
        "--config", str(DEV / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"),
        "--local-module", "soc:sm8250=" + str(DEV.parent / "UniXNU-sm8250-common")]))
    boot = OUT / "boot.img"
    bootimg.build(ctx, DEV.parent / "uefi-enuma", fd, dtb, image, boot)
    report = json.loads((OUT / "boot.json").read_text())
    for key in ("fd_sha256", "dtb_sha256", "kernel_sha256", "ramdisk_bytes", "header_version",
                "kernel_address", "tags_address", "shim_bytes"):
        need(report[key] == ref[key], f"boot report drift: {key}")
    need(boot.stat().st_size == (R1 / "boot.img").stat().st_size, "boot size changed")
    need(boot.stat().st_size < BUDGET, "boot_b budget exceeded")
    need(report["image_sha256"] == digest(boot), "image_sha256 mismatch")
    need(report["image_bytes"] == boot.stat().st_size, "image_bytes mismatch")

    new_data, new_header, new_kernel, new_ram_start, new_ramdisk = extract_boot(boot)
    need(new_header == base_header, "boot header fields changed")
    need(new_kernel == base_kernel, "boot kernel field changed")
    need(new_ramdisk == image.read_bytes(), "boot ramdisk differs from payload.img")
    need(digest(boot) != BOOT_SHA, "boot image identical to baseline")
    base_view, new_view = bytearray(base), bytearray(new_data)
    for view in (base_view, new_view):
        view[base_ram_start:base_ram_start + base_header["ramdisk_size"]] = b""
        view[576:608] = b""
    need(bytes(base_view) == bytes(new_view),
         "non-ramdisk boot bytes changed outside header id")

    embedded = OUT / "embedded-payload.img"
    embedded.write_bytes(new_ramdisk)
    need(digest(embedded) == digest(image), "embedded payload differs from payload.img")
    extracted_kernel = extract(embedded, "Payloads/kernel.macho", OUT / "embedded-kernel.macho")
    need(digest(extracted_kernel) == KERNEL_SHA, "embedded kernel differs from baseline member")
    extracted_seed = extract(embedded, "Payloads/scratch-data.img", OUT / "embedded-seed.img")
    need(digest(extracted_seed) == SEED_NEW, "embedded seed differs")
    extracted_toml = extract(embedded, "unixnu.toml", OUT / "embedded.toml").read_bytes()
    need(extracted_toml == base_toml, "embedded boot arguments differ")

    manifest = {
        "status": "self-checked",
        "candidate": str(OUT.relative_to(DEV.parent)),
        "baseline": {
            "boot_img": str((R1 / "boot.img").relative_to(DEV.parent)),
            "boot_sha256": BOOT_SHA,
            "payload_sha256": PAYLOAD_SHA,
            "boot_bytes": len(base),
        },
        "seed": {
            "source": str(SEED_BOOT.relative_to(DEV.parent)),
            "source_sha256": SEED_BOOT_SHA,
            "old_sha256": SEED_OLD,
            "new_sha256": SEED_NEW,
            "new_bytes": SEED_BYTES,
        },
        "boot": {
            "path": str(boot.relative_to(DEV.parent)),
            "sha256": digest(boot),
            "bytes": boot.stat().st_size,
            "boot_partition_bytes": BUDGET,
            "remaining": BUDGET - boot.stat().st_size,
        },
        "boot_report": report,
        "members_before": before_hashes,
        "members_after": after_hashes,
        "changed_members": changed,
        "relative_r1": {
            "members": {"before": before_hashes, "after": after_hashes},
            "changed_members": changed,
            "kernel": {"r1": KERNEL_SHA, "new": after_hashes["Payloads/kernel.macho"]},
            "seed": {"r1": SEED_OLD, "new": after_hashes["Payloads/scratch-data.img"]},
            "note": "the only member change against the last device image is the Data seed",
        },
        "kernel_bytes_identical": True,
        "non_ramdisk_boot_bytes_identical_except_header_id": True,
        "device_tested": False,
    }
    (OUT / "seed-swap-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps({k: manifest[k] for k in ("boot", "changed_members")}, indent=2))


if __name__ == "__main__":
    main()
