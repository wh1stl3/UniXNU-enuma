#!/usr/bin/env python3
"""Check ldid pageSize, mount 21H461 OS DMG on macos-vm, and patch installd / HelperService / SpringBoard."""
import json
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))
from macho import add_dylib

DYLIB = "/usr/lib/UniXNUAppSync.dylib"
DMG = ROOT / "044-76040-038.dmg"
OUT = ROOT / "out"


def run(*args, capture=False):
    return subprocess.run([str(a) for a in args], check=True, capture_output=capture, text=capture)


def cd_info(path: Path):
    data = path.read_bytes()
    idx = data.rfind(b"\xfa\xde\x0c\x02")
    assert idx >= 0, f"No CodeDirectory in {path}"
    ht = data[idx + 37]
    ps = data[idx + 39]
    return ht, 1 << ps


def details(path: Path):
    res = run("codesign", "-d", "--verbose=4", path, capture=True).stderr
    return {
        "cdhash": re.search(r"^CDHash=(.+)$", res, re.M)[1],
        "identifier": re.search(r"^Identifier=(.+)$", res, re.M)[1],
    }


def entitlements(path: Path):
    val = run("codesign", "-d", "--entitlements", ":-", path, capture=True).stdout
    return plistlib.loads(val.encode()) if val.strip() else {}


def sign4k(path: Path):
    run("codesign", "--force", "--sign", "-", "--pagesize", "4096",
        "--digest-algorithm", "sha256",
        "--preserve-metadata=identifier,entitlements,flags", path)
    run("codesign", "--verify", "--strict", path)


def main():
    ldid_test = Path("/tmp/ldid-test/EnumaAppSyncTest")
    if ldid_test.is_file():
        ht, ps = cd_info(ldid_test)
        print(f"ldid-tool CodeDirectory: hashType={ht} pageSize={ps}")

    plist_out = subprocess.check_output(
        ["hdiutil", "attach", "-readonly", "-nobrowse", "-plist", str(DMG)]
    )
    info = plistlib.loads(plist_out)
    mount_point = None
    for ent in info.get("system-entities", []):
        if ent.get("mount-point"):
            mount_point = Path(ent["mount-point"])
            break
    assert mount_point, "Failed to find hdiutil mount-point"
    print("Mounted 21H461 OS at:", mount_point)

    try:
        installd_src = mount_point / "usr/libexec/installd"
        helper_rel = "System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/com.apple.MobileInstallationHelperService.xpc"
        sb_rel = "System/Library/CoreServices/SpringBoard.app"

        print("=== installd otool -L ===")
        print(run("otool", "-L", installd_src, capture=True).stdout)

        # 1. installd (standalone executable)
        installd_dst = OUT / "wifi-bin/installd"
        installd_dst.parent.mkdir(parents=True, exist_ok=True)
        before_ent = entitlements(installd_src)
        before_id = details(installd_src)["identifier"]
        installd_dst.write_bytes(add_dylib(installd_src.read_bytes(), DYLIB))
        installd_dst.chmod(0o755)
        sign4k(installd_dst)
        assert entitlements(installd_dst) == before_ent
        assert details(installd_dst)["identifier"] == before_id
        print("installd patched & 4K signed:", details(installd_dst), cd_info(installd_dst))

        # 2. MobileInstallationHelperService.xpc
        helper_dir = OUT / "helper"
        if helper_dir.exists():
            shutil.rmtree(helper_dir)
        shutil.copytree(mount_point / helper_rel, helper_dir)
        helper_bin_src = mount_point / helper_rel / "com.apple.MobileInstallationHelperService"
        helper_bin_dst = helper_dir / "com.apple.MobileInstallationHelperService"
        before_ent = entitlements(helper_bin_src)
        before_id = details(helper_bin_src)["identifier"]
        helper_bin_dst.write_bytes(add_dylib(helper_bin_src.read_bytes(), DYLIB))
        helper_bin_dst.chmod(0o755)
        sign4k(helper_bin_dst)
        assert entitlements(helper_bin_dst) == before_ent
        assert details(helper_bin_dst)["identifier"] == before_id
        print("HelperService patched & 4K signed:", details(helper_bin_dst), cd_info(helper_bin_dst))

        # 3. SpringBoard.app
        sb_dir = OUT / "coreservices/SpringBoard.app"
        if sb_dir.exists():
            shutil.rmtree(sb_dir)
        shutil.copytree(mount_point / sb_rel, sb_dir)
        sb_bin_src = mount_point / sb_rel / "SpringBoard"
        sb_bin_dst = sb_dir / "SpringBoard"
        before_ent = entitlements(sb_bin_src)
        before_id = details(sb_bin_src)["identifier"]
        sb_bin_dst.write_bytes(add_dylib(sb_bin_src.read_bytes(), DYLIB))
        sb_bin_dst.chmod(0o755)
        sign4k(sb_bin_dst)
        assert entitlements(sb_bin_dst) == before_ent
        assert details(sb_bin_dst)["identifier"] == before_id
        print("SpringBoard patched & 4K signed:", details(sb_bin_dst), cd_info(sb_bin_dst))

    finally:
        run("hdiutil", "detach", str(mount_point))
        print("Detached:", mount_point)


if __name__ == "__main__":
    main()
