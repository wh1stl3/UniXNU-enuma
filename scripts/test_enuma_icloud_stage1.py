#!/usr/bin/env python3
"""Host unit tests for Stage 1A iCloud/APNs gpuaddon, trustcache, launchd, and union mounts."""

from __future__ import annotations

from pathlib import Path
import plistlib
import struct
import sys
import unittest


DEVICE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(DEVICE / "scripts"))
sys.path.insert(0, str(DEVICE / "scripts/icloud"))

import validate_enuma_adt_gate as gate  # noqa: E402
import repack_icloud_addon as repack  # noqa: E402


EXPECTED_ICLOUD_MACHOS = [
    "appsync-lib/libredwood_store.dylib",
    "wifi-bin/redwood_anisetted",
    "icloud-pfw/ApplePushService.framework/apsd",
    "icloud-pfw/AuthKit.framework/akd",
    "icloud-pfw/CoreCDP.framework/cdpd",
    "icloud-pfw/CloudKitDaemon.framework/Support/cloudd",
    "icloud-pfw/iCloudNotification.framework/ind",
    "icloud-pfw/FamilyCircle.framework/familycircled",
    "icloud-pfw/CloudServices.framework/Helpers/com.apple.sbd",
    "icloud-accounts/accountsd",
    "icloud-apps/Preferences.app/Preferences",
    "appsync-lib/libredwood_fp.dylib",
    "wifi-bin/redwood_fpdec",
    "icloud-pfw/AppStoreDaemon.framework/Support/appstored",
    "icloud-pfw/AppleMediaServices.framework/amsaccountsd",
    "icloud-pfw/iTunesStore.framework/Support/itunesstored",
    "icloud-apps/AppStore.app/AppStore",
]

EXPECTED_PRESERVED_ENTRIES = [
    "appsync-lib/UniXNUAppSync.dylib",
    "appsync-lib/libunixnu-ldid.dylib",
    "wifi-bin/installd",
    "wifi-bin/unixnu-wpa_supplicant",
]

EXPECTED_REMOVED_SIDELOAD_ENTRIES = [
    "wifi-bin/unixnu-appinst",
    "appsync-ipa/IPAInstaller.ipa",
    "daemons/org.unixnu.ipainstaller-setup.plist",
]


def _collect_bundle_cdhashes(bundle_path: Path) -> set[bytes]:
    raw = bundle_path.read_bytes()
    n = struct.unpack_from("<I", raw, 0)[0]
    offs = list(struct.unpack_from(f"<{n}I", raw, 4))
    cdhashes: set[bytes] = set()
    for i, off in enumerate(offs):
        end = offs[i + 1] if i + 1 < n else len(raw)
        mod = raw[off:end]
        entries = struct.unpack_from("<I", mod, 20)[0]
        for idx in range(entries):
            eoff = 24 + idx * 24
            cdhashes.add(mod[eoff : eoff + 20])
    return cdhashes


class EnumaIcloudStage1Tests(unittest.TestCase):
    def test_gpuaddon_and_trustcache_contain_stage1a(self) -> None:
        fw = DEVICE / ".cache/firmware/adreno"
        addon = fw / "gpuaddon.bin"
        trust = fw / "owner-trust.bundle"
        self.assertTrue(addon.is_file(), f"Missing {addon}")
        self.assertTrue(trust.is_file(), f"Missing {trust}")

        gate.validate_gpu_addon(addon.read_bytes())
        gate.validate_trust_caches(trust.read_bytes())

        entries = repack.read_ngpuadd2(addon)
        by_rel = {rel: (mode, raw) for rel, mode, raw in entries}

        for rel in EXPECTED_PRESERVED_ENTRIES:
            self.assertIn(rel, by_rel, f"Pre-existing entry {rel} was dropped!")

        for rel in EXPECTED_REMOVED_SIDELOAD_ENTRIES:
            self.assertNotIn(rel, by_rel, f"Removed sideload entry {rel} should not be present!")
        self.assertFalse(
            any(k.startswith("appsync-appdir/IPAInstaller.app/") for k in by_rel),
            "IPAInstaller.app entries should be stripped!",
        )

        self.assertIn("daemons/com.redwood.anisetted.plist", by_rel)
        tc_cdhashes = _collect_bundle_cdhashes(trust)

        for rel in EXPECTED_ICLOUD_MACHOS:
            self.assertIn(rel, by_rel, f"Missing Stage 1A entry {rel}")
            _mode, raw = by_rel[rel]
            cdh = repack.macho_cdhash_sha256(raw)
            self.assertIn(cdh, tc_cdhashes, f"4K CDHash missing from owner-trust.bundle for {rel}")

        # Verify launchd.plist has com.redwood.anisetted and does not retain removed ipainstaller-setup
        self.assertIn("xpc/launchd.plist", by_rel)
        self.assertIn("xpc/launchd.plist.sig", by_rel)
        lp = plistlib.loads(by_rel["xpc/launchd.plist"][1])
        lds = lp.get("LaunchDaemons", {})
        self.assertIn("/System/Library/LaunchDaemons/com.redwood.anisetted.plist", lds)
        self.assertNotIn("/System/Library/LaunchDaemons/org.unixnu.ipainstaller-setup.plist", lds)
        sig_cdh = repack.cdhash_from_superblob(by_rel["xpc/launchd.plist.sig"][1])
        self.assertIn(sig_cdh, tc_cdhashes)

    def test_arkv_objects_has_icloud_union_mounts(self) -> None:
        text = (DEVICE / "profiles/enuma/arkv-objects.py").read_text(encoding="utf-8")
        for needle in (
            "/private/var/ngpu/icloud-pfw",
            "/System/Library/PrivateFrameworks",
            "/private/var/ngpu/icloud-accounts",
            "/System/Library/Frameworks/Accounts.framework",
            "/private/var/ngpu/icloud-apps",
            "/Applications",
        ):
            self.assertIn(needle, text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
