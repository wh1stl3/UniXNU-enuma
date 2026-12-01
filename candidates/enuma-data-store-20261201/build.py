#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the default-off enuma Data store candidate from the frozen r64 inputs."""
import argparse
import difflib
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tomllib
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parents[1]
BASE = DEVICE.parents[1] / "UniXNU"
R64 = DEVICE / "out/ufs-sm8250-ustack-20261124-r64"
PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
OLD = "        true, true, false,\n"
OLD_COMMENT = """      // Pending geometry is never bound (storeBound=false): no owner-authenticated statement
      // of the write-addressing geometry exists in this chain, so mode-2 store open stays
      // fail-closed ("store geometry not owner-bound") until a real binding is added.
"""
NEW_COMMENT = """      // RootLayout validates the primary GPT before this point; this is not owner placement authentication.
      // A candidate build may opt into the existing store window after signed root verification.
      // The default build retains its fail-closed storeBound value.
"""
NEW = """#if XNU_ENUMA_DATA_STORE
#line 2971
        true, true, true,
#else
#line 2971
        true, true, false,
#endif
#line 2972
"""


def stage(text):
    text = stage_windows(text)
    field = "  bool storeBound;     // the write-addressing geometry is bound to an owner-authenticated statement\n"
    if text.count(OLD) != 1 or text.count(OLD_COMMENT) != 1 or text.count(field) != 1:
        raise ValueError("r64 storeBound initializer seam differs")
    return (text.replace(field, "  bool storeBound;     // the write-addressing geometry is admitted for store writes\n", 1)
            .replace(OLD_COMMENT, NEW_COMMENT, 1).replace(OLD, NEW, 1))


def need(condition, message):
    if not condition:
        raise ValueError(message)


def replace_once(text, old, new):
    need(text.count(old) == 1, f"r64 seam differs: {old.splitlines()[0]}")
    return text.replace(old, new, 1)


class GatedEdits:
    def __init__(self, text):
        self.text = text
        self.edits = []

    def add(self, old, new):
        need(self.text.count(old) == 1, f"r64 seam differs: {old.splitlines()[0]}")
        start = self.text.index(old)
        self.edits.append((start, start + len(old), new))

    def body(self, name, transform):
        signature = self.text.index(name)
        start = self.text.rindex("\n", 0, signature) + 1
        end = self.text.index("\n}\n", signature) + 3
        old = self.text[start:end]
        self.add(old, transform(old))

    def render(self):
        tail = len(self.text)
        result = self.text
        for start, end, new in sorted(self.edits, reverse=True):
            need(end <= tail and self.text[start - 1] == "\n" and self.text[end - 1] == "\n",
                 "overlapping or partial-line candidate edits")
            line = self.text.count("\n", 0, start) + 1
            resume = self.text.count("\n", 0, end) + 1
            old = self.text[start:end]
            result = (result[:start] + f"#if XNU_ENUMA_DATA_STORE\n#line {line}\n" + new +
                      f"#else\n#line {line}\n" + old + f"#endif\n#line {resume}\n" + result[end:])
            tail = start
        return result


def stage_commands(text):
    edits = GatedEdits(text)
    edits.add(
        """// Run a SCSI command. direction 0: no data, 1: host -> device from the DMA data area (already filled by the caller), 2: device
// -> host into the DMA data area. Callers other than hostWrite4k never pass direction 1.
""",
        """// The write source is copied only after the controller preflight succeeds.
// After publication the caller owns the transport lock through completion and poison handling.
""")
    edits.body("static IOReturn hostScsiDir (", lambda s: replace_once(
        replace_once(replace_once(s, "hostScsiDir (", "hostScsiDirLocked ("),
                     "uint32_t *scsiStatus)", "uint32_t *scsiStatus, const void *src = nullptr)"),
        "  if (!hostClearUcd ()) return kIOReturnNotReady;\n",
        "  if (!hostClearUcd ()) return kIOReturnNotReady;\n"
        "  if (direction == 1) memcpy (gHost.virt + kDataOffset, src, dataBytes);\n"))
    edits.add("  return hostScsiDir (lun, cdb, cdbLength, dataBytes ? 2U : 0U, dataBytes, timeoutUs, scsiStatus);\n",
              "  return hostScsiDirLocked (lun, cdb, cdbLength, dataBytes ? 2U : 0U, dataBytes, timeoutUs, scsiStatus);\n")

    def locked(s, name):
        s = replace_once(s, name + " (", name + "Locked (")
        s = replace_once(s, "  IOLockLock (gHost.lock);\n", "")
        return replace_once(s, "  IOLockUnlock (gHost.lock);\n", "")

    edits.body("static IOReturn hostRead4k (", lambda s: replace_once(
        locked(s, "hostRead4k"), "!gHost.ready ||", "!gHost.ready || gHost.poisoned ||") + """
static IOReturn hostRead4k (uint8_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
  IOLockLock (gHost.lock);
  const IOReturn status = hostRead4kLocked (lun, lba, blocks, dst);
  IOLockUnlock (gHost.lock);
  return status;
}
""")
    for name, args in (("hostStoreOpen", "uint64_t first, uint64_t blocks"),
                       ("hostLogOpen", "uint64_t first, uint64_t blocks"),
                       ("hostInWindow", "uint64_t lba, uint32_t blocks")):
        edits.add(f"static bool {name} ({args})\n", f"static bool {name}Locked ({args})\n")

    def write_locked(s):
        s = locked(s, "hostWrite4k")
        s = replace_once(s, "!gHost.ready ||", "!gHost.ready || gHost.poisoned ||")
        s = replace_once(s, "hostInWindow (", "hostInWindowLocked (")
        s = replace_once(s, "  memcpy (gHost.virt + kDataOffset, src, blocks * 4096U);\n", "")
        return replace_once(s, "hostScsiDir (0, cdb, 10, 1, blocks * 4096U, 2000000, &scsi)",
                            "hostScsiDirLocked (0, cdb, 10, 1, blocks * 4096U, 2000000, &scsi, src)")

    edits.body("static IOReturn hostWrite4k (", write_locked)
    edits.body("static IOReturn hostSyncCache (", lambda s: replace_once(replace_once(
        locked(s, "hostSyncCache"), "!gHost.ready ||", "!gHost.ready || gHost.poisoned ||"),
        "hostScsiDir (", "hostScsiDirLocked ("))
    return edits.render()


def stage_windows(text):
    edits = GatedEdits(text)
    old = text[text.index("// Monotonic revocation generation."):text.index("// The diagnostic log (sheng-log=1)")]
    edits.add(old, """// The transport lock has kernel lifetime; its publication is one-shot.
static IOLock *gStoreHostLock;
static uint64_t gStoreEpoch;

class StoreTransportGuard {
  IOLock *const lock;
public:
  explicit StoreTransportGuard (IOLock *held) : lock (held) { if (lock) IOLockLock (lock); }
  ~StoreTransportGuard () { if (lock) IOLockUnlock (lock); }
  StoreTransportGuard (const StoreTransportGuard &) = delete;
  explicit operator bool () const { return lock != nullptr; }
};

static IOLock *publishedStoreLock ()
{
  return __atomic_load_n (&gStoreHostLock, __ATOMIC_ACQUIRE);
}

static void publishStoreGeometry (const StoreGeometry &geometry)
{
  StoreTransportGuard guard (gHost.lock);
  gStoreGeometry = geometry;
  __atomic_store_n (&gStoreHostLock, gHost.lock, __ATOMIC_RELEASE);
}

static void revokeStoreGeometry ()
{
  StoreTransportGuard guard (publishedStoreLock ());
  if (!guard || !gStoreGeometry.valid) return;
  ++gStoreEpoch;
  gStoreOpen = false; gStoreBlocks = 0; gStoreFirst = 0;
  gLogOpen = false; gLogBlocks = 0; gLogFirst = 0;
  gStoreRegionFirst = 0; gStoreRegionBlocks = 0;
  gLogRegionFirst = 0; gLogRegionBlocks = 0;
  gStoreGeometry = {};
}
""")
    edits.body("static unsigned storeMode (", lambda _: """static unsigned storeMode (void)
{
  uint32_t value = 0;
  if (!PE_parse_boot_argn ("sheng-data-persist", &value, sizeof (value)) || value > 2) return 0;
  return value;
}
""")
    guard = """  StoreTransportGuard guard (publishedStoreLock ());
"""
    open_guard = guard + """  if (!guard) {
    if (why) *why = "no root layout";
    return 0;
  }
"""

    def open_locked(s):
        s = replace_once(s, "  const uint64_t epoch = __atomic_load_n (&gStoreEpoch, __ATOMIC_ACQUIRE);\n", open_guard)
        s = replace_once(s, "hostStoreOpen (", "hostStoreOpenLocked (")
        start = s.index("        // Revalidate")
        end = s.index("\n      }", start)
        return s[:start] + "        if (firstLba) *firstLba = first;\n        ok = 1;" + s[end:]

    edits.body("int native_ufs_store_open (", open_locked)
    transfer = """enum class StoreWindow { Data, Log, Export };

static bool storeWriteAllowedLocked ()
{
  return gStoreGeometry.storeBound && gStoreOpen;
}

static bool windowTransfer (StoreWindow window, uint64_t rel, uint32_t blocks, void *dst, const void *src)
{
  if ((!dst && !src) || !blocks) return false;
  IOLock *lock = publishedStoreLock ();
  if (!lock) return false;
  uint64_t epoch = 0;
  bool firstChunk = true;
  while (blocks) {
    const uint32_t chunk = blocks > kDataMax / 4096 ? kDataMax / 4096 : blocks;
    {
      StoreTransportGuard guard (lock);
      if (firstChunk) epoch = gStoreEpoch;
      if (epoch != gStoreEpoch || !gStoreGeometry.valid || !gStoreGeometry.ownerVerified ||
          !gHost.ready || gHost.poisoned) return false;
      const bool data = window == StoreWindow::Data;
      if (data ? (src && !storeWriteAllowedLocked ()) : !gLogOpen) return false;
      const uint64_t length = data ? gStoreRegionBlocks :
                               window == StoreWindow::Export ? kExportBlocks : gLogRegionBlocks;
      if (rel >= length || blocks > length - rel) return false;
      const uint64_t base = data ? gStoreRegionFirst :
                             window == StoreWindow::Export ? gLogRegionFirst - kExportBlocks : gLogRegionFirst;
      const uint64_t lba = base + rel;
      const IOReturn status = src ? hostWrite4kLocked (0, lba, chunk, src, data) :
                                    hostRead4kLocked (0, lba, chunk, dst);
      if (status != kIOReturnSuccess) return false;
    }
    if (src) src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;
    else dst = static_cast<uint8_t *> (dst) + chunk * 4096ULL;
    firstChunk = false;
    rel += chunk;
    blocks -= chunk;
  }
  return true;
}

"""
    def endpoint(s, body):
        return s[:s.index("\n{\n")] + "\n{\n" + body + "}\n"

    edits.body("int native_ufs_store_read (", lambda s: transfer + endpoint(
        s, "  return windowTransfer (StoreWindow::Data, rel, blocks, dst, nullptr);\n"))
    edits.body("int native_ufs_store_write (", lambda s: endpoint(
        s, "  return windowTransfer (StoreWindow::Data, rel, blocks, nullptr, src);\n"))
    edits.body("int native_ufs_store_sync (", lambda s: endpoint(
        s, guard + "  return guard && gStoreGeometry.valid && gStoreGeometry.ownerVerified &&\n"
        "         storeWriteAllowedLocked () && hostSyncCacheLocked () == kIOReturnSuccess;\n"))
    edits.body("int native_ufs_log_open (", lambda s: replace_once(
        replace_once(s, '  const char *reason = "";\n', open_guard + '  const char *reason = "";\n'),
        "hostLogOpen (", "hostLogOpenLocked ("))
    edits.body("int native_ufs_log_write (", lambda s: endpoint(
        s, "  return windowTransfer (StoreWindow::Log, rel, blocks, nullptr, src);\n"))
    edits.add('extern "C" uint64_t native_ufs_export_blocks (void) { return gLogRegionBlocks ? kExportBlocks : 0; }\n',
              'extern "C" uint64_t native_ufs_export_blocks (void)\n{\n' + guard +
              "  return guard && gLogOpen ? kExportBlocks : 0;\n}\n")
    edits.body("int native_ufs_export_write (", lambda s: endpoint(
        s, "  return windowTransfer (StoreWindow::Export, rel, blocks, nullptr, src);\n"))
    edits.body("int native_ufs_log_sync (", lambda s: endpoint(
        s, guard + "  return guard && gLogOpen && hostSyncCacheLocked () == kIOReturnSuccess;\n"))
    edits.body("unsigned native_ufs_store_gpt_check (", lambda s:
        replace_once(s, "{\n", "{\n" + guard + "  if (!guard) return 1;\n")
        .replace("hostRead4k (", "hostRead4kLocked ("))
    edits.add("  revokeStoreGeometry ();\n  gPendingStoreGeometry = {};\n",
              "  // Before bring-up there is no transport lock and the store is statically unpublished.\n"
              "  gPendingStoreGeometry = {};\n")
    return edits.render()


def stage_args(data, enabled):
    old = tomllib.loads(data.decode())
    entry, = (item for item in old["entry"] if item["id"] == "xnu")
    args = entry["args"]
    need(not any(token.startswith("sheng-data-persist=") for token in args.split()),
         "r64 already specifies store mode")
    if not enabled:
        return data
    needle = b'"\n[[entry]]\nid = "reset"'
    need(data.count(needle) == 1, "r64 boot argument seam differs")
    result = data.replace(needle, b' sheng-data-persist=2' + needle, 1)
    parsed = tomllib.loads(result.decode())
    updated, = (item for item in parsed["entry"] if item["id"] == "xnu")
    need(updated["args"] == args + " sheng-data-persist=2", "unexpected boot argument change")
    return result


def build(out, enabled, first):
    need(out.parent == DEVICE / "out" and not out.exists(), "fresh device out/ child required")
    need(subprocess.check_output(["git", "-C", str(BASE), "rev-parse", "HEAD"],
                                 text=True).strip() == PIN, "UniXNU pin mismatch")
    r = runpy.run_path(str(DEVICE / "scripts/rebuild-sheng-ufs-r64.py"))
    helpers = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))["R"]
    frozen = DEVICE / r["SNAPSHOT"]
    load = lambda p: json.loads(p.read_text())
    pins, cc = load(frozen / "input-pins.json"), load(frozen / "compile-command.json")
    r["validate_inputs"](frozen, pins)
    prior, records = load(R64 / "candidate-manifest.json"), load(R64 / "commands.json")
    for name in ("boot.img", "payload.img"):
        r["require_hash"](R64 / name, prior["after"][name])
    old_archive = R64 / "objects/libShengUfs.a"
    old_object = R64 / "objects/NativeUfs.o"
    r["require_hash"](old_archive, pins["expected_archive_sha256"])
    r["require_hash"](old_object, pins["expected_object_sha256"])
    link = records["link"]
    filelist = (R64 / "link.filelist").read_bytes()
    inputs = [Path(p) for p in filelist.decode().splitlines()]
    inputs += [Path(x) for a in link["argv"] if (x := a.rsplit(",", 1)[-1]).startswith("/")
               and x.endswith((".a", ".o", ".exp", ".plist"))]
    prelink = records["prelink"]
    inputs.append(Path(prelink["argv"][prelink["argv"].index("--prelinked") + 1]))
    receipt = helpers["snapshot"](sorted(set(inputs)))
    out.mkdir()
    (out / "logs").mkdir()
    (out / "tmp").mkdir()
    source = out / "Source"
    shutil.copytree(frozen / "Source", source)
    path = source / "native/NativeUfs.cpp"
    before = path.read_text()
    after = stage(before)
    path.write_text(after)
    (out / "NativeUfs.diff").write_text("".join(difflib.unified_diff(
        before.splitlines(True), after.splitlines(True), "r64/NativeUfs.cpp", "candidate/NativeUfs.cpp")))
    path = source / "headers/RootCommands.h"
    before = path.read_text()
    after = stage_commands(before)
    path.write_text(after)
    (out / "RootCommands.diff").write_text("".join(difflib.unified_diff(
        before.splitlines(True), after.splitlines(True), "r64/RootCommands.h", "candidate/RootCommands.h")))
    sys.path.insert(0, str(BASE / "scripts"))
    from unixnu import bootimg, payload
    from unixnu.cli import parser
    from unixnu.config import Context
    from unixnu.kernel import linux_env
    env = r["clean_environment"]()
    env.update(linux_env(SimpleNamespace(tree=Path(link["cwd"]).parents[3])))
    env.update(TMPDIR=str(out / "tmp"), TZ="UTC", MTOOLS_SKIP_CHECK="1", PYTHONDONTWRITEBYTECODE="1")
    commands = {}

    def call(tag, argv, cwd=out):
        argv = list(map(str, argv))
        proc = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / "logs" / (tag + ".log")).write_bytes(proc.stdout)
        commands[tag] = dict(argv=argv, cwd=str(cwd), exit=proc.returncode)
        (out / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        text = proc.stdout.decode(errors="replace")
        need(proc.returncode == 0, tag + ": " + next((s for s in text.splitlines() if "error:" in s), text[:500]))
        print(tag, flush=True)
        return text

    obj, dep = out / "NativeUfs.o", out / "NativeUfs.d"
    argv = r["compiler_command"](cc, pins, source, obj, dep)
    call("compile", argv + (["-DXNU_ENUMA_DATA_STORE=1"] if enabled else []), cc["cwd"])
    r["check_dependencies"](dep, cc["cwd"], pins, source)
    if not enabled:
        r["require_hash"](obj, pins["expected_object_sha256"])
    archive = out / "libShengUfs.a"
    call("archive", [pins["tools"]["ar"]["path"], "rcsD", archive, obj])
    if not enabled:
        r["require_hash"](archive, pins["expected_archive_sha256"])
    for file in (obj, archive):
        os.utime(file, (payload.EPOCH, payload.EPOCH))
    (out / "link.filelist").write_bytes(filelist)
    changes = {str(R64 / name): str(out / name) for name in
               ("native.macho", "prelink.macho", "native-link.map", "link.filelist")}
    changes[str(old_archive)] = str(archive)
    for tag in ("link", "prelink"):
        step = records[tag]
        args = [changes.get(a, a) for a in step["argv"]]
        args = [a.rsplit(",", 1)[0] + "," + changes[a.rsplit(",", 1)[-1]]
                if "," in a and a.rsplit(",", 1)[-1] in changes else a for a in args]
        if tag == "link":
            need(sum(a.endswith(str(archive)) for a in args) == 1, "archive replacement")
            args += ["-Xlinker", "-oso_prefix", "-Xlinker", str(out) + "/"]
        call(tag, args, link["cwd"] if tag == "link" else out)
    for name in ("native.macho", "prelink.macho"):
        need(not call("undefined-" + name, ["llvm-nm", "-u", out / name]).strip(),
             "undefined symbols in " + name)
    image = out / "payload.img"
    shutil.copyfile(R64 / "payload.img", image)
    shutil.copyfile(out / "prelink.macho", out / "kernel.macho")
    os.utime(out / "kernel.macho", (payload.EPOCH, payload.EPOCH))
    call("fat-kernel", ["mcopy", "-o", "-m", "-i", image, out / "kernel.macho",
                         "::/EFI/UniXNU/Payloads/kernel.macho"])
    config = stage_args(helpers["read_member"](R64 / "payload.img", "unixnu.toml"), enabled)
    if enabled:
        config_path = out / "unixnu.toml"
        config_path.write_bytes(config)
        os.utime(config_path, (payload.EPOCH, payload.EPOCH))
        call("fat-config", ["mcopy", "-o", "-m", "-i", image, config_path,
                             "::/EFI/UniXNU/unixnu.toml"])
    need(helpers["read_member"](image, "unixnu.toml") == config, "boot arguments extraction mismatch")
    need(helpers["fat_tree"](image) == helpers["fat_tree"](R64 / "payload.img"), "FAT member names changed")
    members = list(prior["payload_members_after"])
    actual = {m: hashlib.sha256(helpers["read_member"](image, m)).hexdigest() for m in members}
    need(actual["Payloads/kernel.macho"] == r["digest"](out / "prelink.macho"), "kernel extraction mismatch")
    need(all(actual[m] == prior["payload_members_after"][m] for m in members
             if m != "Payloads/kernel.macho" and not (enabled and m == "unixnu.toml")),
         "unrelated payload member changed")
    uefi = DEVICE.parent / "uefi-enuma"
    local = DEVICE / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"
    ctx = Context(parser().parse_args(["bootimg", "-D", str(R64 / "device"),
        "--out", str(out / "work"), "--config", str(local), "--local-module",
        "soc:sm8250=" + str(DEVICE.parent / "UniXNU-sm8250-common")]))
    settings, _, _, _, _ = bootimg.settings(ctx, uefi)
    offset = prior["boot_payload_offset"]
    with (R64 / "boot.img").open("rb") as f:
        header = f.read(offset)
    kernel_size, page = struct.unpack_from("<I", header, 8)[0], struct.unpack_from("<I", header, 36)[0]
    need(header[:8] == b"ANDROID!" and page + kernel_size <= offset, "r64 boot kernel layout")
    (out / "boot-kernel.bin").write_bytes(header[page:page + kernel_size])
    call("bootimg", [sys.executable, uefi / "Resources/Scripts/mkbootimg.py",
         "--kernel", out / "boot-kernel.bin", "--ramdisk", image, "-o", out / "boot.img",
         *(arg for key in bootimg.MKBOOTIMG_FLAGS if key in settings for arg in ("--" + key, str(settings[key])))])
    with (out / "boot.img").open("rb") as f:
        new_header = f.read(offset)
        need(new_header[:576] == header[:576] and new_header[608:] == header[608:], "boot header/kernel drift")
        need(hashlib.file_digest(f, "sha256").hexdigest() == r["digest"](image), "embedded FAT mismatch")
    need((out / "boot.img").stat().st_size == (R64 / "boot.img").stat().st_size < 201326592, "boot budget")
    need(helpers["snapshot"](sorted(set(inputs))) == receipt, "link inputs changed")
    names = ("NativeUfs.o", "libShengUfs.a", "native.macho", "prelink.macho", "payload.img", "boot.img")
    result = dict(enabled=enabled, hashes={n: r["digest"](out / n) for n in names},
                  bytes=(out / "boot.img").stat().st_size, payload_members=actual)
    if first:
        need(result == load(first / "result.json"), "pass2 differs")
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("out", type=Path)
    p.add_argument("--enable", action="store_true")
    p.add_argument("--pass2", type=Path)
    args = p.parse_args()
    build(args.out.resolve(), args.enable, args.pass2)
