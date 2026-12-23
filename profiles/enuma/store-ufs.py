#!/usr/bin/env python3
"""Build the enabled Data-store ShengUfs archive from the pinned r64 source."""

import argparse
import importlib.util
from pathlib import Path
import runpy
import shlex
import shutil
import sys


DEVICE = Path(__file__).resolve().parents[2]
STORE = DEVICE / "candidates/enuma-data-store-20261201"
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = DEVICE / "candidates/shengufs-r64-source-20261129/Source"


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def patch_ufs_poll_spin(text, replace_once):
    """Replace per-poll IODelay(2) with a 250us busy-spin followed by IODelay(20)."""
    text = replace_once(
        text,
        "struct HardwareTransferPort {\n"
        "  uint64_t deadline;\n"
        "  uint32_t doorbell () { return read32 (gHost.hc, 0x58); }\n"
        "  uint32_t interrupt () { return read32 (gHost.hc, 0x20); }\n"
        "  uint32_t completedOcs () {\n"
        "    cacheInvalidate (gHost.virt, 64);\n"
        "    return *reinterpret_cast<volatile uint32_t *> (gHost.virt + 8) & 0xff;\n"
        "  }\n"
        "  bool expired () { return mach_absolute_time () >= deadline; }\n"
        "  void delay () { IODelay (2); }\n"
        "};\n",
        "struct HardwareTransferPort {\n"
        "  uint64_t deadline;\n"
        "  uint64_t spinUntil;\n"
        "  uint32_t doorbell () { return read32 (gHost.hc, 0x58); }\n"
        "  uint32_t interrupt () { return read32 (gHost.hc, 0x20); }\n"
        "  uint32_t completedOcs () {\n"
        "    cacheInvalidate (gHost.virt, 64);\n"
        "    return *reinterpret_cast<volatile uint32_t *> (gHost.virt + 8) & 0xff;\n"
        "  }\n"
        "  bool expired () { return mach_absolute_time () >= deadline; }\n"
        "  void delay () {\n"
        "    if (mach_absolute_time () < spinUntil) {\n"
        "      __asm__ volatile (\"yield\" ::: \"memory\");\n"
        "      return;\n"
        "    }\n"
        "    IODelay (20);\n"
        "  }\n"
        "};\n",
    )
    text = replace_once(
        text,
        "  clock_interval_to_deadline (timeoutUs, kMicrosecondScale, &port.deadline);\n",
        "  clock_interval_to_deadline (timeoutUs, kMicrosecondScale, &port.deadline);\n"
        "  clock_interval_to_deadline (250, kMicrosecondScale, &port.spinUntil);\n",
    )
    return text


def patch_ufs_part_readonly(text, replace_once):
    """Append read-only GPT locator & 4K reader for LUN 4 modem_a/modem_b (from pdx203 NativeUfs.cpp, BSD-2-Clause-Patent)."""
    part_code = r'''
// ---- Read-only access to firmware partitions (e.g. LUN 4 modem_a/modem_b for ADSP ELF) ----
static const uint8_t kPartLuns[] = { 4, 0, 5, 1, 2, 3 };
static inline uint32_t partLe32 (const uint8_t *p) {
  return uint32_t (p[0]) | (uint32_t (p[1]) << 8) | (uint32_t (p[2]) << 16) | (uint32_t (p[3]) << 24);
}
static inline uint64_t partLe64 (const uint8_t *p) {
  return uint64_t (partLe32 (p)) | (uint64_t (partLe32 (p + 4)) << 32);
}

extern "C" int native_ufs_part_find (const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks)
{
  if (!gHost.ready || !name || !name[0] || strlen (name) > 36) return 0;
  uint8_t *block = static_cast<uint8_t *> (IOMallocData (4096));
  if (!block) return 0;
  int found = 0;
  for (unsigned l = 0; l < sizeof kPartLuns && !found; l++) {
    const uint8_t unit = kPartLuns[l];
    if (hostRead4k (unit, 1, 1, block) != kIOReturnSuccess || memcmp (block, "EFI PART", 8)) continue;
    const uint64_t entriesLba = partLe64 (block + 72);
    const uint32_t count = partLe32 (block + 80), size = partLe32 (block + 84);
    if (size < 128 || size > 4096 || (size & (size - 1)) || count > 1024 || !entriesLba) continue;
    const uint32_t perBlock = 4096 / size;
    for (uint32_t index = 0; index < count && !found; index += perBlock) {
      if (hostRead4k (unit, entriesLba + index / perBlock, 1, block) != kIOReturnSuccess) break;
      for (uint32_t k = 0; k < perBlock && index + k < count && !found; k++) {
        const uint8_t *entry = block + k * size;
        const uint64_t start = partLe64 (entry + 32), end = partLe64 (entry + 40);
        if (!start || end < start) continue;
        unsigned c = 0;
        while (c < 36 && name[c] && entry[56 + 2 * c] == uint8_t (name[c]) && !entry[57 + 2 * c]) c++;
        if (name[c] || (c < 36 && (entry[56 + 2 * c] || entry[57 + 2 * c]))) continue;
        if (lun) *lun = unit;
        if (first) *first = start;
        if (blocks) *blocks = end - start + 1;
        found = 1;
      }
    }
  }
  IOFreeData (block, 4096);
  return found;
}

extern "C" int native_ufs_part_read (uint32_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
  if (!gHost.ready || !dst || !blocks || lun > 7) return 0;
  uint8_t *out = static_cast<uint8_t *> (dst);
  while (blocks) {
    const uint32_t chunk = blocks > kDataMax / 4096 ? static_cast<uint32_t> (kDataMax / 4096) : blocks;
    if (hostRead4k (uint8_t (lun), lba, chunk, out) != kIOReturnSuccess) return 0;
    out += chunk * 4096ULL;
    lba += chunk;
    blocks -= chunk;
  }
  return 1;
}
'''
    anchor = "// One read-only window of the root image as a block device:"
    return replace_once(text, anchor, part_code + "\n" + anchor)


def stage(source):
    candidate = runpy.run_path(str(STORE / "build.py"))
    live = runpy.run_path(str(STORE / "live.py"))
    native = source / "native/NativeUfs.cpp"
    commands = source / "headers/RootCommands.h"
    native_text = live["stage_ufs"](candidate["stage"](native.read_text()),
                                    candidate["replace_once"])
    native_text = patch_ufs_part_readonly(native_text, candidate["replace_once"])
    native.write_text(native_text)
    commands.write_text(patch_ufs_poll_spin(
        candidate["stage_commands"](commands.read_text()),
        candidate["replace_once"]))


def build(headers, output):
    core = load_core()
    work = output.parent / "store-ufs-work"
    work.mkdir()
    header_dir = work / "headers"
    core.unpack_headers(headers, header_dir)
    storage = core.storage_headers(work, header_dir)
    source = work / "Source"
    shutil.copytree(SOURCE, source)
    stage(source)
    verified = BASE / "kits/VerifiedRoot/include"
    policy = BASE / "drivers/VirtioMmioBlock"
    flags = [*core.stable_flags(output.parent),
             "-DXNU_ENUMA_DATA_STORE=1", "-I", str(STORE)]
    core.run([sys.executable, "-B", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py",
              "--xnu-source", header_dir / "source", "--headers", header_dir,
              "--source", source, "--toolchain", core.CLANG, "--ar", core.AR,
              "--storage-headers", storage, "--include", verified, "--include", policy,
              "--cflags", shlex.join(flags), "--no-expect-sha256", "--output-dir", output])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
