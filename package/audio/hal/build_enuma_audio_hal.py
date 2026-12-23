#!/usr/bin/env python3
"""Build, ad-hoc sign (4 KiB pages, SHA-256), and optionally pack EnumaAudio.driver (AudioServerPlugIn)
for enuma (SM8250-AC, iPadOS 17.7.11 arm64).

Usage:
  python3 package/audio/hal/build_enuma_audio_hal.py [--pack]

Without --pack: builds build/enuma-audio-hal/EnumaAudio.driver and prints its CDHash.
With --pack: also backs up .cache/firmware/adreno/{gpuaddon.bin,owner-trust.bundle},
packs audio/EnumaAudio.driver into gpuaddon.bin, and appends its CDHash to owner-trust.bundle.
"""
import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib
from pathlib import Path

HAL_DIR = Path(__file__).resolve().parent
REPO_ROOT = HAL_DIR.parents[2]
CLANG = Path("/opt/unixnu-linux/llvm/bin/clang")
LD64_LLD = Path("/usr/bin/ld64.lld-14")
BUNDLE_ID = "org.unixnu.enuma.audio.driver"

LIBSYSTEM_TBD = """--- !tapi-tbd
tbd-version:     4
targets:         [ arm64-ios ]
install-name:    '/usr/lib/libSystem.B.dylib'
exports:
  - targets:         [ arm64-ios ]
    symbols:         [ ___stack_chk_fail, ___stack_chk_guard,
                       __dyld_register_func_for_add_image,
                       _dladdr, _dlopen, _dlsym, _getpagesize,
                       _mach_absolute_time, _mach_task_self_, _mach_timebase_info,
                       _memcpy, _memset, _mprotect, _nanosleep,
                       _pthread_create, _pthread_detach,
                       _pthread_mutex_lock, _pthread_mutex_unlock,
                       _strcmp, _strstr, _vm_protect,
                       dyld_stub_binder ]
...
"""

COREFOUNDATION_TBD = """--- !tapi-tbd
tbd-version:     4
targets:         [ arm64-ios ]
install-name:    '/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation'
exports:
  - targets:         [ arm64-ios ]
    symbols:         [ _CFDictionaryCreateMutable, _CFDictionarySetValue,
                       _CFEqual, _CFNumberCreate, _CFRelease,
                       _CFStringCreateWithCString, _CFUUIDCreateFromUUIDBytes,
                       _CFUUIDGetConstantUUIDWithBytes,
                       _kCFAllocatorDefault, _kCFBooleanFalse, _kCFBooleanTrue,
                       _kCFTypeDictionaryKeyCallBacks, _kCFTypeDictionaryValueCallBacks ]
...
"""

IOKIT_TBD = """--- !tapi-tbd
tbd-version:     4
targets:         [ arm64-ios ]
install-name:    '/System/Library/Frameworks/IOKit.framework/IOKit'
exports:
  - targets:         [ arm64-ios ]
    symbols:         [ _IOConnectCallScalarMethod, _IOConnectCallStructMethod,
                       _IOConnectMapMemory64,
                       _IOObjectRelease, _IORegistryEntrySetCFProperties,
                       _IOServiceClose, _IOServiceGetMatchingService,
                       _IOServiceMatching, _IOServiceOpen ]
...
"""


def build_adhoc_codesig_4k(macho_prefix: bytes, identifier: str) -> tuple[bytes, str]:
    """Build an Apple SuperBlob + CodeDirectory (4 KiB pages, SHA-256, CS_ADHOC=0x2, ver=0x20400)."""
    page_size = 4096
    page_shift = 12
    code_limit = len(macho_prefix)
    n_code_slots = (code_limit + page_size - 1) // page_size
    ident_bytes = identifier.encode("utf-8") + b"\x00"

    # CodeDirectory header (version 0x20400 = 88 bytes before ident + hashes):
    # magic(4) length(4) version(4) flags(4) hashOffset(4) identOffset(4)
    # nSpecialSlots(4) nCodeSlots(4) codeLimit(4) hashSize(1) hashType(1)
    # platform(1) pageSize(1) spare2(4) scatterOffset(4) teamOffset(4)
    # spare3(4) codeLimit64(8) execSegBase(8) execSegLimit(8) execSegFlags(8)
    cd_hdr_size = 88
    ident_off = cd_hdr_size
    hash_off = ident_off + len(ident_bytes)
    hashes = bytearray()
    for i in range(n_code_slots):
        chunk = macho_prefix[i * page_size : (i + 1) * page_size]
        hashes += hashlib.sha256(chunk).digest()

    cd_len = hash_off + len(hashes)
    cd_hdr = struct.pack(
        ">IIIIIIIIIBBBBIIIIQQQQ",
        0xFADE0C02,   # CSMAGIC_CODEDIRECTORY
        cd_len,
        0x00020400,   # version 2.4.0 (execSeg fields present)
        0x00000002,   # CS_ADHOC
        hash_off,
        ident_off,
        0,            # nSpecialSlots
        n_code_slots,
        code_limit,
        32,           # hashSize (SHA-256)
        2,            # hashType (kSecCodeSignatureHashSHA256)
        0,            # platform
        page_shift,   # log2(4096) = 12
        0,            # spare2
        0,            # scatterOffset
        0,            # teamOffset
        0,            # spare3
        0,            # codeLimit64
        0,            # execSegBase
        0x4000,       # execSegLimit (first __TEXT segment)
        0,            # execSegFlags
    )
    cd_blob = cd_hdr + ident_bytes + bytes(hashes)
    cdhash = hashlib.sha256(cd_blob).hexdigest()[:40]

    # SuperBlob: magic(4) length(4) count(4) + 1 BlobIndex(type=0, offset=20)
    sb_len = 12 + 8 + len(cd_blob)
    superblob = struct.pack(">IIIII", 0xFADE0CC0, sb_len, 1, 0, 20) + cd_blob
    return superblob, cdhash


def rewrite_codesig_4k(macho_path: Path, identifier: str) -> str:
    """Replace ld64.lld's LC_CODE_SIGNATURE blob with a 4 KiB-page SHA-256 ad-hoc signature."""
    data = bytearray(macho_path.read_bytes())
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = struct.unpack_from("<IIIIIIII", data, 0)
    assert magic == 0xFEEDFACF, f"Expected 64-bit Mach-O, got {hex(magic)}"
    assert cputype == 0x0100000C, f"Expected ARM64, got {hex(cputype)}"

    linkedit_off = None
    codesig_cmd_off = None
    codesig_dataoff = None
    text_seg_filesize = 0x4000

    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x19:  # LC_SEGMENT_64
            segname = data[off + 8 : off + 24].split(b"\x00", 1)[0].decode("ascii", errors="ignore")
            if segname == "__LINKEDIT":
                linkedit_off = off
            elif segname == "__TEXT":
                _, _, _, filesize = struct.unpack_from("<QQQQ", data, off + 24)
                text_seg_filesize = filesize
        elif cmd == 0x1D:  # LC_CODE_SIGNATURE
            codesig_cmd_off = off
            codesig_dataoff, _ = struct.unpack_from("<II", data, off + 8)
        off += cmdsize

    assert linkedit_off is not None, "Missing __LINKEDIT segment"
    assert codesig_cmd_off is not None, "Missing LC_CODE_SIGNATURE (link with -adhoc_codesign first)"

    # Truncate to codesig_dataoff (16-byte aligned)
    prefix = bytearray(data[:codesig_dataoff])
    # First compute signature length so we can patch LC_CODE_SIGNATURE and __LINKEDIT BEFORE hashing!
    dummy_sig, _ = build_adhoc_codesig_4k(bytes(prefix), identifier)
    sig_len = len(dummy_sig)

    # Update LC_CODE_SIGNATURE datasize
    struct.pack_into("<II", prefix, codesig_cmd_off + 8, codesig_dataoff, sig_len)
    # Update __LINKEDIT filesize & vmsize (page-aligned to 16 KiB for arm64)
    le_vmaddr, le_vmsize, le_fileoff, le_filesize = struct.unpack_from("<QQQQ", prefix, linkedit_off + 24)
    new_le_filesize = (codesig_dataoff + sig_len) - le_fileoff
    new_le_vmsize = (new_le_filesize + 0x3FFF) & ~0x3FFF
    struct.pack_into("<QQQQ", prefix, linkedit_off + 24, le_vmaddr, new_le_vmsize, le_fileoff, new_le_filesize)

    # Now compute the real 4 KiB page hashes over the finalized Mach-O prefix!
    sig, cdhash = build_adhoc_codesig_4k(bytes(prefix), identifier)
    assert len(sig) == sig_len
    final_bytes = bytes(prefix) + sig
    macho_path.write_bytes(final_bytes)
    return cdhash


def verify_macho_sig(macho_path: Path, expected_cdhash: str) -> None:
    data = macho_path.read_bytes()
    magic, cputype, subtype, filetype, ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", data, 0)
    assert magic == 0xFEEDFACF and cputype == 0x0100000C and filetype == 8, "Bad Mach-O header"
    off = 32
    found = False
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x1D:
            doff, dsize = struct.unpack_from("<II", data, off + 8)
            sig = data[doff : doff + dsize]
            smagic, slen, scnt = struct.unpack_from(">III", sig, 0)
            assert smagic == 0xFADE0CC0 and scnt >= 1
            btype, boff = struct.unpack_from(">II", sig, 12)
            assert btype == 0
            cmagic, clen = struct.unpack_from(">II", sig, boff)
            assert cmagic == 0xFADE0C02
            cd = sig[boff : boff + clen]
            ver, cflags, hashOff, identOff, nSpec, nCode, codeLim, hashSize, hashType, plat, pageShift = struct.unpack_from(
                ">IIIIIIIBBBB", cd, 8
            )
            assert (ver, cflags, hashSize, hashType, pageShift) == (0x20400, 0x2, 32, 2, 12), (
                f"Unexpected CD fields: ver={hex(ver)} flags={hex(cflags)} pageShift={pageShift}"
            )
            assert codeLim == doff
            for i in range(nCode):
                expected = cd[hashOff + i * 32 : hashOff + (i + 1) * 32]
                actual = hashlib.sha256(data[i * 4096 : min((i + 1) * 4096, codeLim)]).digest()
                assert actual == expected, f"Page {i} hash mismatch"
            cdhash = hashlib.sha256(cd).hexdigest()[:40]
            assert cdhash == expected_cdhash
            found = True
        off += cmdsize
    assert found, "LC_CODE_SIGNATURE not found"


def pad8(b: bytes) -> bytes:
    return b + bytes(-len(b) % 8)


def pack_addon(addon_in: Path, addon_out: Path, prefix: str, src_dir: Path,
               extra_files: list[tuple[str, int, bytes]] | None = None) -> int:
    data = addon_in.read_bytes()
    assert data[:8] == b"NGPUADD2", "Not an NGPUADD2 addon"
    count = struct.unpack_from("<I", data, 8)[0]
    at, files = 24, []
    for _ in range(count):
        plen, mode, size, packed = struct.unpack_from("<IIQQ", data, at)
        at += 24
        name = data[at : at + plen - 1].decode()
        at += (plen + 7) & ~7
        body = data[at : at + packed] if packed == size else zlib.decompress(data[at : at + packed])
        assert len(body) == size
        at += (packed + 7) & ~7
        files.append((name, mode, body))

    for p in sorted(x for x in src_dir.rglob("*") if x.is_file()):
        name = prefix.rstrip("/") + "/" + p.relative_to(src_dir).as_posix()
        body = p.read_bytes()
        mode = 0o755 if body[:4] in (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe") else 0o644
        files = [f for f in files if f[0] != name] + [(name, mode, body)]

    for name, mode, body in (extra_files or []):
        files = [f for f in files if f[0] != name] + [(name, mode, body)]

    out = b""
    for name, mode, body in files:
        raw = name.encode() + b"\0"
        assert len(raw) <= 160, name
        packed = zlib.compress(body, 9)
        out += struct.pack("<IIQQ", len(raw), mode, len(body), len(packed)) + pad8(raw) + pad8(packed)
    blob = b"NGPUADD2" + struct.pack("<IIQ", len(files), 0, 24 + len(out)) + out
    addon_out.write_bytes(blob)
    return len(files)


def extract_macho_cdhash(data: bytes) -> str | None:
    if len(data) < 32:
        return None
    magic, _, _, _, ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", data, 0)
    if magic != 0xFEEDFACF:
        return None
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x1D:
            doff, dsize = struct.unpack_from("<II", data, off + 8)
            sig = data[doff : doff + dsize]
            smagic, _, scnt = struct.unpack_from(">III", sig, 0)
            if smagic == 0xFADE0CC0 and scnt >= 1:
                for i in range(scnt):
                    btype, boff = struct.unpack_from(">II", sig, 12 + i * 8)
                    if btype == 0:
                        cmagic, clen = struct.unpack_from(">II", sig, boff)
                        if cmagic == 0xFADE0C02:
                            return hashlib.sha256(sig[boff : boff + clen]).hexdigest()[:40]
        off += cmdsize
    return None


def extract_addon_cdhash(addon_path: Path, target_name: str) -> str | None:
    if not addon_path.is_file():
        return None
    data = addon_path.read_bytes()
    if data[:8] != b"NGPUADD2":
        return None
    count = struct.unpack_from("<I", data, 8)[0]
    at = 24
    for _ in range(count):
        plen, _, size, packed = struct.unpack_from("<IIQQ", data, at)
        at += 24
        name = data[at : at + plen - 1].decode()
        at += (plen + 7) & ~7
        raw_packed = data[at : at + packed]
        at += (packed + 7) & ~7
        if name == target_name:
            body = raw_packed if packed == size else zlib.decompress(raw_packed)
            assert len(body) == size
            return extract_macho_cdhash(body)
    return None


def append_trust_cdhash(trust_in: Path, trust_out: Path, cdhash_hex: str,
                        replace_cdhash_hex: str | None = None) -> tuple[int, int, str]:
    data = trust_in.read_bytes()
    count = struct.unpack_from("<I", data, 0)[0]
    starts = list(struct.unpack_from(f"<{count}I", data, 4)) + [len(data)]
    modules = [data[starts[i] : starts[i + 1]] for i in range(count)]

    target = bytes.fromhex(cdhash_hex)
    assert len(target) == 20
    # Check if already present in any module (idempotent)
    for m in modules:
        _, _, nh = struct.unpack_from("<I16sI", m, 0)
        for j in range(nh):
            if m[24 + j * 24 : 24 + j * 24 + 20] == target:
                if trust_in != trust_out:
                    trust_out.write_bytes(data)
                return count, count, "already present"

    ident = uuid.uuid5(uuid.NAMESPACE_URL, "org.unixnu.owner:" + cdhash_hex).bytes
    new_mod = struct.pack("<I16sI", 2, ident, 1) + target + bytes([2, 0, 0, 0])

    action = "appended"
    if replace_cdhash_hex:
        old_target = bytes.fromhex(replace_cdhash_hex)
        for idx, m in enumerate(modules):
            _, _, nh = struct.unpack_from("<I16sI", m, 0)
            if nh == 1 and m[24 : 44] == old_target:
                modules[idx] = new_mod
                action = f"replaced mod[{idx}]"
                break
        else:
            modules.append(new_mod)
    else:
        modules.append(new_mod)

    cursor, offsets = 4 + 4 * len(modules), []
    for m in modules:
        offsets.append(cursor)
        cursor += len(m)
    trust_out.write_bytes(struct.pack(f"<{len(modules) + 1}I", len(modules), *offsets) + b"".join(modules))
    return count, len(modules), action


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", type=Path, default=REPO_ROOT / "build/enuma-audio-hal")
    ap.add_argument("--pack", action="store_true", help="Pack into .cache/firmware/adreno/gpuaddon.bin and owner-trust.bundle")
    ap.add_argument("--with-adsp", action="store_true", help="With --pack, also pack .cache/firmware/adsp/adsp.mbn as firmware/adsp/adsp.mbn (not added to owner-trust.bundle)")
    args = ap.parse_args()

    out_dir: Path = args.out
    bundle = out_dir / "EnumaAudio.driver"
    if bundle.exists():
        shutil.rmtree(bundle)
    bundle.mkdir(parents=True)

    with tempfile.TemporaryDirectory(prefix="enuma-audio-hal-") as tmp_s:
        tmp = Path(tmp_s)
        tbd_sys = tmp / "libSystem.B.tbd"
        tbd_cf = tmp / "CoreFoundation.tbd"
        tbd_io = tmp / "IOKit.tbd"
        tbd_sys.write_text(LIBSYSTEM_TBD)
        tbd_cf.write_text(COREFOUNDATION_TBD)
        tbd_io.write_text(IOKIT_TBD)

        obj = tmp / "EnumaAudioPlugIn.o"
        exe = bundle / "EnumaAudio"

        subprocess.run(
            [
                str(CLANG),
                "-target", "arm64-apple-ios17.0",
                "-std=c11",
                "-ffreestanding",
                "-O2",
                "-Wall", "-Wextra", "-Werror",
                "-fvisibility=hidden",
                "-fstack-protector-strong",
                "-c", str(HAL_DIR / "EnumaAudioPlugIn.c"),
                "-o", str(obj),
            ],
            check=True,
        )

        subprocess.run(
            [
                str(LD64_LLD),
                "-arch", "arm64",
                "-platform_version", "ios", "17.0", "17.0",
                "-bundle",
                "-dead_strip",
                "-adhoc_codesign",
                "-exported_symbol", "_EnumaAudioPlugIn_Create",
                str(obj),
                str(tbd_sys),
                str(tbd_cf),
                str(tbd_io),
                "-o", str(exe),
            ],
            check=True,
        )

    os.chmod(exe, 0o755)
    cdhash = rewrite_codesig_4k(exe, BUNDLE_ID)
    verify_macho_sig(exe, cdhash)
    shutil.copyfile(HAL_DIR / "Info.plist", bundle / "Info.plist")
    os.chmod(bundle / "Info.plist", 0o644)

    print(f"Built {bundle}")
    print(f"  Executable: {exe} ({exe.stat().st_size} bytes)")
    print(f"  CDHash:     {cdhash}")

    if args.pack:
        adreno_dir = REPO_ROOT / ".cache/firmware/adreno"
        addon = adreno_dir / "gpuaddon.bin"
        trust = adreno_dir / "owner-trust.bundle"

        addon_bak = adreno_dir / "gpuaddon.bin.pre-audio.bak"
        trust_bak = adreno_dir / "owner-trust.bundle.bak"
        if not addon_bak.exists():
            shutil.copy2(addon, addon_bak)
            print(f"Backed up {addon.name} -> {addon_bak.name}")
        if not trust_bak.exists():
            shutil.copy2(trust, trust_bak)
            print(f"Backed up {trust.name} -> {trust_bak.name}")

        extra_files: list[tuple[str, int, bytes]] = []
        if args.with_adsp:
            adsp_path = REPO_ROOT / ".cache/firmware/adsp/adsp.mbn"
            assert adsp_path.is_file(), f"Missing ADSP firmware: {adsp_path}"
            adsp_bytes = adsp_path.read_bytes()
            assert adsp_bytes[:4] == b"\x7fELF", f"Expected ELF header in {adsp_path}"
            adsp_bak = adreno_dir / "gpuaddon.bin.pre-adsp.bak"
            if not adsp_bak.exists():
                shutil.copy2(addon, adsp_bak)
                print(f"Backed up {addon.name} -> {adsp_bak.name}")
            extra_files.append(("firmware/adsp/adsp.mbn", 0o644, adsp_bytes))

        old_audio_cdhash = extract_addon_cdhash(addon, "audio/EnumaAudio.driver/EnumaAudio")

        tmp_addon = adreno_dir / "gpuaddon.bin.tmp"
        nfiles = pack_addon(addon, tmp_addon, "audio/EnumaAudio.driver", bundle, extra_files=extra_files)
        tmp_addon.replace(addon)
        adsp_note = f" + firmware/adsp/adsp.mbn ({len(extra_files[0][2])} B raw)" if extra_files else ""
        print(f"Packed audio/EnumaAudio.driver{adsp_note} into {addon} ({nfiles} total files, {addon.stat().st_size} B)")

        tmp_trust = adreno_dir / "owner-trust.bundle.tmp"
        # Update the live owner-trust.bundle in-place (replacing the previous EnumaAudio.driver
        # single-hash module if present) so newer GPU Turnip CDHashes in mod[0] are always preserved.
        old_c, new_c, action = append_trust_cdhash(trust, tmp_trust, cdhash, replace_cdhash_hex=old_audio_cdhash)
        tmp_trust.replace(trust)
        print(f"Updated {trust}: {old_c} -> {new_c} modules ({action})")


if __name__ == "__main__":
    main()
