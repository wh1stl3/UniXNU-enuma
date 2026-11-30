# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read-only TWRP GPT capture and comparison, not a signing input."""
import argparse
from hashlib import sha256
import json
from pathlib import Path, PurePosixPath
import re
import subprocess

from store_placement_v1 import gpt
from store_placement_v1.gpt import require

ROOT = Path(__file__).resolve().parents[1]
RECEIPT = "a696d2c2cd4cd43e06166a3eae000f10c79abc15d54e446e85c05d958e3c642c"
MARK = b"\nENUMA_GPT_OK\n"
PROBE = """set -e
id -u
getprop ro.twrp.version
getprop ro.product.device
getprop ro.boot.hardware
cat /proc/sys/kernel/random/boot_id
part=$(readlink -f /dev/block/by-name/userdata)
test -b "$part"
printf '%s\\n' "$part"
sys=$(readlink -f "/sys/class/block/${part##*/}")
printf '%s\\n' "$sys"
disk=${sys%/*}
test -b "/dev/block/${disk##*/}"
readlink -f "$disk/device"
cat "$disk/queue/logical_block_size" "$disk/size" "$sys/start" "$sys/size"
cat "$disk/dev" "$sys/dev"
stat -c '%t:%T' "/dev/block/${disk##*/}" "$part"
"""


def number(text):
    require(re.fullmatch(r"[0-9]{1,16}", text) is not None, "invalid sysfs number")
    return int(text)


def geometry(raw):
    rows = raw.decode("ascii").splitlines()
    require(len(rows) == 16, "incomplete TWRP preflight")
    uid, twrp, product, hardware, boot, part, sys, scsi, block, total, start, size, *dev = rows
    require(uid == "0" and re.fullmatch(r"[0-9][0-9A-Za-z._+-]*", twrp) is not None,
            "TWRP root adbd required (no su or adb root)")
    require(product == "enuma" and hardware in ("qcom", "kona", "enuma"), "enuma identity")
    require(re.fullmatch(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", boot) is not None,
            "missing boot identity")
    match = re.fullmatch(r"/dev/block/(sd[a-z]+)([1-9][0-9]*)", part)
    require(match is not None, "userdata is not a direct SCSI partition")
    disk = match[1]
    path = PurePosixPath(sys)
    require(path.parts[:3] == ("/", "sys", "devices") and
            path.parts[-3:] == ("block", disk, PurePosixPath(part).name) and
            str(path.parent.parent.parent) == scsi and "1d84000.ufshc" in path.parts and
            re.fullmatch(r"[0-9]+:[0-9]+:[0-9]+:0", PurePosixPath(scsi).name) is not None,
            "userdata parent is not the expected enuma UFS SCSI LUN 0")
    for decimal, hexadecimal in zip(dev[:2], dev[2:]):
        require(re.fullmatch(r"[0-9]+:[0-9]+", decimal) is not None and
                re.fullmatch(r"[a-f0-9]+:[a-f0-9]+", hexadecimal) is not None and
                [int(x) for x in decimal.split(":")] == [int(x, 16) for x in hexadecimal.split(":")],
                "block node and sysfs device numbers disagree")
    block, total, start, size = map(number, (block, total, start, size))
    require(block == gpt.BLOCK and all(x % 8 == 0 for x in (total, start, size)) and
            0 < start < total and 0 < size <= total - start, "invalid 4 KiB disk/partition geometry")
    last = total // 8 - 1
    gpt.lu_blocks(last, block)
    return dict(disk=f"/dev/block/{disk}", partition=part, sysfs=sys, scsi=scsi, twrp=twrp,
                hardware=hardware, boot_id=boot, disk_dev=dev[0], partition_dev=dev[1],
                block_bytes=block, last_lba=last,
                capacity_bytes=total * 512, userdata=[start // 8, (start + size) // 8])


def capture(call, output, report):
    devices = call("devices", "-l").decode("ascii").splitlines()
    require(devices and devices[0] == "List of devices attached", "unexpected adb device listing")
    matches = []
    for line in filter(str.strip, devices[1:]):
        fields = line.split()
        require(len(fields) >= 2 and re.fullmatch(r"[A-Za-z0-9_.:-]+", fields[0]) is not None
                and fields[1] in ("device", "recovery"), "unidentified adb device; disconnect it")
        serial = fields[0]
        product = call("-s", serial, "shell", "-T", "getprop ro.product.device").decode("ascii").strip()
        require(re.fullmatch(r"[A-Za-z0-9_.-]+", product) is not None, "unknown adb device model")
        if product == "enuma":
            matches.append(serial)
    require(len(matches) == 1, "expected exactly one enuma")
    target = ("-s", matches[0])
    before = geometry(call(*target, "shell", "-T", PROBE))
    report["geometry"] = before
    total = before["last_lba"] + 1
    raw = {}

    def read(name, lba, count):
        _, size = gpt.read10_extent(lba, count, total)
        command = (f"dd if={before['disk']} bs={gpt.BLOCK} skip={lba} count={count} "
                   "2>/dev/null && printf '\\nENUMA_GPT_OK\\n'")
        result = call(*target, "exec-out", command)
        require(len(result) == size + len(MARK) and result.endswith(MARK),
                f"{name}: failed dd or unexpected read length (expected {size} raw bytes)")
        data = result[:size]
        (output / f"{name}.bin").write_bytes(data)
        report.setdefault("segments", {})[name] = dict(lba=lba, blocks=count, bytes=size,
                                                      sha256=sha256(data).hexdigest())
        raw[lba, count] = data
        return data

    tail = total - 1
    primary = gpt.header(read("primary-header", 1, 1), 1, total)
    backup = gpt.header(read("backup-header", tail, 1), tail, total)
    require(all(primary[k] == backup[k] for k in ("first", "last", "guid", "count", "blocks", "crc")),
            "primary and backup GPT disagree")
    read("primary-entries", primary["table"], primary["blocks"])
    read("backup-entries", backup["table"], backup["blocks"])
    _, userdata, digest = gpt.snapshot(lambda lba, count: raw[lba, count], total)
    require([userdata["start"], userdata["end"]] == before["userdata"], "GPT and sysfs userdata disagree")
    require(geometry(call(*target, "shell", "-T", PROBE)) == before, "target or geometry changed during capture")
    report["gpt_sha256"] = digest.hex()
    report["receipt_match"] = digest.hex() == report["expected_gpt_sha256"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", help="new local capture name under .cache/twrp-gpt/")
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--receipt", default=RECEIPT, help="full transcribed MAINT GPT SHA-256")
    parser.add_argument("--authorized-twrp", action="store_true", required=True,
                        help="confirm separately authorized TWRP is already running")
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]*", args.name) or not re.fullmatch(r"[0-9a-f]{64}", args.receipt):
        parser.error("invalid capture name or receipt")
    parent = ROOT / ".cache" / "twrp-gpt"
    parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    output = parent / args.name
    output.mkdir(mode=0o700)
    report = dict(expected_gpt_sha256=args.receipt, commands=[])

    def call(*args_):
        argv = [args.adb, *args_]
        report["commands"].append(argv)
        result = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30)
        require(result.returncode == 0, f"adb {args_[2] if args_[0] == '-s' else args_[0]} exit {result.returncode}")
        return result.stdout

    try:
        capture(call, output, report)
    except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
        report["error"] = str(exc) if not isinstance(exc, subprocess.TimeoutExpired) else "adb timed out"
    finally:
        (output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if "error" in report:
        print(f"STOP: {report['error']} (partial capture: {output})")
        return 1
    print(f"GPT SHA-256 {report['gpt_sha256']}; MAINT receipt "
          f"{'MATCH (digest only)' if report['receipt_match'] else 'MISMATCH'}; {output}")
    return 0 if report["receipt_match"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
