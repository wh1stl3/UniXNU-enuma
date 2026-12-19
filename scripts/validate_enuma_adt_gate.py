#!/usr/bin/env python3
"""Post-build hard-assertion gate for enuma ADT & kernel coupling checks.

Enforces three invariants before a flashable payload/bootimg can be produced:
  1. Multi-cluster CPU coupling: when AMP/multi-cluster is enabled or dts/enuma.dts
     declares `unixnu,cluster-type`, every CPU node (`cpu0..cpu7`) in the generated
     ADT MUST carry `cluster-type` matching `dts/enuma.dts`.
  2. Memory window safety: `owned_memory_size` in `configs/enuma_ufs_boot.toml`
     (and `darwinboot-memory-size` in ADT `/chosen` if present) MUST be `<= 0xB8000000`
     so DarwinBoot's AllocateWindow fits inside enuma's 3 GiB contiguous bank
     (`0xC0000000..0x180000000`).
  3. WLAN hardware node: `/arm-io/wlan` MUST exist in the generated ADT.
  4. TrustCache binary integrity (`ValidTrustCaches`, byte-identical to `DarwinBoot.c`):
     module count, 4-byte aligned bounds, v2 header, entry count, hash_type (1..4),
     and strictly sorted 20-byte CDHashes, plus ADT `/chosen/memory-map/TrustCache` pairing.
  5. GPU Addon binary integrity (`NGPUADD2`, byte-identical to `DarwinBoot.c`):
     `magic == b"NGPUADD2"`, `count > 0`, `reserved == 0`, `total_size == len(data)`,
     plus ADT `/chosen/memory-map/GpuAddon` pairing.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass, field
from pathlib import Path
import re
import struct
import sys
import tomllib


DEVICE = Path(__file__).resolve().parents[1]
DEFAULT_DTS = DEVICE / "dts/enuma.dts"
DEFAULT_BOARD_TOML = DEVICE / "configs/enuma_ufs_boot.toml"
DEFAULT_KERNEL_CONFIGS = (
    DEVICE / "configs/enuma_ufs_boot_defconfig",
    DEVICE.parent / "UniXNU-sm8250-common/configs/sm8250.config",
    DEVICE.parent.parent / "UniXNU/profiles/arch/arm64/configs/common.config",
)
MAX_OWNED_MEMORY_SIZE = 0xB8000000
EXPECTED_CPUS = tuple(f"cpu{i}" for i in range(8))


@dataclass
class AdtNode:
    name: str
    properties: list[tuple[str, bytes]] = field(default_factory=list)
    children: list[AdtNode] = field(default_factory=list)

    def prop_map(self) -> dict[str, bytes]:
        return dict(self.properties)

    def child(self, name: str) -> AdtNode | None:
        for entry in self.children:
            if entry.name == name:
                return entry
        return None

    def lookup(self, path: str) -> AdtNode | None:
        parts = [part for part in path.strip("/").split("/") if part]
        cur: AdtNode | None = self
        for part in parts:
            if cur is None:
                return None
            cur = cur.child(part)
        return cur


def _parse_adt_node(blob: bytes, offset: int) -> tuple[AdtNode, int]:
    if offset + 8 > len(blob):
        raise ValueError(f"ADT truncated at node header offset {offset}")
    n_props, n_children = struct.unpack_from("<II", blob, offset)
    offset += 8
    properties: list[tuple[str, bytes]] = []
    node_name: str | None = None
    for _ in range(n_props):
        if offset + 36 > len(blob):
            raise ValueError(f"ADT truncated at property header offset {offset}")
        raw_key, raw_len = struct.unpack_from("<32sI", blob, offset)
        offset += 36
        length = raw_len & 0x7FFFFFFF
        if offset + length > len(blob):
            raise ValueError(f"ADT truncated at property payload offset {offset} (len={length})")
        key = raw_key.split(b"\0", 1)[0].decode("ascii", errors="strict")
        data = blob[offset:offset + length]
        offset += length + (-length % 4)
        if offset > len(blob):
            raise ValueError(f"ADT truncated at property padding offset {offset}")
        if key == "name":
            node_name = data.split(b"\0", 1)[0].decode("ascii", errors="strict")
        properties.append((key, data))
    if node_name is None:
        raise ValueError("ADT node is missing required 'name' property")
    children: list[AdtNode] = []
    for _ in range(n_children):
        child, offset = _parse_adt_node(blob, offset)
        children.append(child)
    return AdtNode(name=node_name, properties=properties, children=children), offset


def parse_adt(blob: bytes) -> AdtNode:
    """Parse a binary Apple DeviceTree (ADT) into an AdtNode tree."""
    if not blob:
        raise ValueError("ADT binary is empty")
    root, end = _parse_adt_node(blob, 0)
    if end != len(blob):
        raise ValueError(f"ADT has {len(blob) - end} trailing bytes after root node")
    return root


def serialize_adt(root: AdtNode) -> bytes:
    """Serialize an AdtNode tree back into binary Apple DeviceTree (ADT) format."""
    parts = [struct.pack("<II", len(root.properties), len(root.children))]
    for key, data in root.properties:
        key_bytes = key.encode("ascii")
        if len(key_bytes) > 31:
            raise ValueError(f"ADT property name exceeds 31 bytes: {key}")
        parts.append(struct.pack("<32sI", key_bytes, len(data)))
        parts.append(data)
        pad = (-len(data)) % 4
        if pad:
            parts.append(b"\0" * pad)
    for child in root.children:
        parts.append(serialize_adt(child))
    return b"".join(parts)


def _strip_dts_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def parse_dts_cpu_clusters(dts_path: Path) -> dict[str, str]:
    """Extract `&cpuN { unixnu,cluster-type = "E"|"P"; };` mappings from a DTS file."""
    text = _strip_dts_comments(dts_path.read_text(encoding="utf-8"))
    clusters: dict[str, str] = {}
    for match in re.finditer(r"&(cpu\d+)\s*\{([^}]*)\}", text):
        cpu_name, body = match.group(1), match.group(2)
        prop = re.search(r'unixnu,cluster-type\s*=\s*"([^"]+)"\s*;', body)
        if prop:
            kind = prop.group(1)
            if kind not in ("E", "P"):
                raise ValueError(f"{dts_path}: invalid unixnu,cluster-type={kind!r} on {cpu_name}")
            clusters[cpu_name] = kind
    return clusters


def kernel_has_multicluster(config_paths: tuple[Path, ...] | list[Path]) -> bool:
    """Detect whether kernel config fragments enable AMP / multi-cluster / ARMCPU."""
    for path in config_paths:
        if not path.is_file():
            continue
        for raw_line in path.read_text(encoding="utf-8").splitlines():
            line = raw_line.strip()
            if not line or line.startswith("#"):
                continue
            if line in ("CONFIG_XNU_ARMCPU=y", "CONFIG_AMP=y", "CONFIG_MULTI_CLUSTER=y"):
                return True
            m = re.match(r"^(?:CONFIG_)?MAX_CPU_CLUSTERS=(\d+)$", line)
            if m and int(m.group(1)) > 1:
                return True
    return False


def _decode_cluster_type(raw: bytes, cpu_name: str) -> str:
    if len(raw) != 4:
        raise ValueError(
            f"ADT /cpus/{cpu_name}: 'cluster-type' has invalid length {len(raw)} (expected 4-byte u32)"
        )
    code = struct.unpack("<I", raw)[0]
    if code not in (ord("E"), ord("P")):
        raise ValueError(
            f"ADT /cpus/{cpu_name}: 'cluster-type' has invalid value 0x{code:x} (expected 'E' or 'P')"
        )
    return chr(code)


def validate_trust_caches(data: bytes) -> None:
    """Mirror DarwinBoot.c ValidTrustCaches() byte-for-byte."""
    size = len(data)
    if size < 8:
        raise ValueError(f"TrustCache gate failure: size {size} < 8")
    count = struct.unpack_from("<I", data, 0)[0]
    if count == 0 or count > 128 or count > (size - 4) // 4:
        raise ValueError(f"TrustCache gate failure: invalid module count {count} (size={size})")
    header_end = 4 + count * 4
    for index in range(count):
        start = struct.unpack_from("<I", data, 4 + index * 4)[0]
        end = struct.unpack_from("<I", data, 8 + index * 4)[0] if (index + 1) < count else size
        if start < header_end or (start & 3) != 0 or end > size or end < start or (end - start) < 24:
            raise ValueError(
                f"TrustCache gate failure: module {index} invalid bounds start={start} end={end} size={size}"
            )
        version = struct.unpack_from("<I", data, start)[0]
        if version != 2:
            raise ValueError(f"TrustCache gate failure: module {index} version={version} (expected 2)")
        entries = struct.unpack_from("<I", data, start + 20)[0]
        if entries > (end - start - 24) // 24 or (end - start) != 24 + entries * 24:
            raise ValueError(
                f"TrustCache gate failure: module {index} entries={entries} size mismatch (span={end - start})"
            )
        prev_hash: bytes | None = None
        for entry in range(entries):
            off = start + 24 + entry * 24
            cdhash = data[off:off + 20]
            hash_type = data[off + 20]
            if hash_type < 1 or hash_type > 4:
                raise ValueError(
                    f"TrustCache gate failure: module {index} entry {entry} invalid hash_type={hash_type}"
                )
            if prev_hash is not None and prev_hash >= cdhash:
                raise ValueError(
                    f"TrustCache gate failure: module {index} entry {entry} CDHash not strictly sorted"
                )
            prev_hash = cdhash


def validate_gpu_addon(data: bytes) -> None:
    """Mirror DarwinBoot.c NGPUADD2 header check (prevents EFI_COMPROMISED_DATA boot refusal)."""
    size = len(data)
    if size < 24 or data[:8] != b"NGPUADD2":
        raise ValueError(f"GpuAddon gate failure: missing NGPUADD2 magic (size={size})")
    count, reserved, total_size = struct.unpack_from("<IIQ", data, 8)
    if count == 0 or reserved != 0 or total_size != size:
        raise ValueError(
            f"GpuAddon gate failure: NGPUADD2 header mismatch "
            f"(count={count}, reserved={reserved}, total_size={total_size}, actual={size})"
        )


def _check_memory_map_placeholder(root: AdtNode, prop_name: str, present: bool) -> None:
    mmap = root.lookup("/chosen/memory-map")
    props = mmap.prop_map() if mmap is not None else {}
    raw = props.get(prop_name)
    if present:
        if raw is None or len(raw) != 16 or raw != b"\0" * 16:
            raise ValueError(
                f"Payload gate failure: /chosen/memory-map/{prop_name} must be a 16-byte zero placeholder "
                f"when {prop_name} payload is present"
            )
    elif raw is not None:
        raise ValueError(
            f"Payload gate failure: /chosen/memory-map/{prop_name} present in ADT without {prop_name} payload"
        )


def validate_adt_gate(
    *,
    adt_bytes: bytes | None = None,
    adt_path: Path | None = None,
    dts_path: Path = DEFAULT_DTS,
    board_toml_path: Path = DEFAULT_BOARD_TOML,
    kernel_config_paths: tuple[Path, ...] | list[Path] = DEFAULT_KERNEL_CONFIGS,
    trust_bytes: bytes | None = None,
    trust_path: Path | None = None,
    gpu_addon_bytes: bytes | None = None,
    gpu_addon_path: Path | None = None,
    check_payload_pairing: bool = False,
) -> None:
    """Run all post-build hard-assertion gates; raise ValueError on any violation."""
    if adt_bytes is None:
        if adt_path is None:
            raise ValueError("validate_adt_gate requires adt_bytes or adt_path")
        adt_bytes = adt_path.read_bytes()

    root = parse_adt(adt_bytes)

    # Gate 1: Multi-cluster / AMP CPU cluster-type coupling check
    dts_clusters = parse_dts_cpu_clusters(dts_path)
    multicluster = kernel_has_multicluster(kernel_config_paths) or bool(dts_clusters)
    if multicluster:
        cpus_node = root.lookup("/cpus")
        if cpus_node is None:
            raise ValueError("ADT gate failure: missing /cpus node")
        for cpu_name in EXPECTED_CPUS:
            if cpu_name not in dts_clusters:
                raise ValueError(
                    f"ADT gate failure: {dts_path} is missing unixnu,cluster-type for {cpu_name}"
                )
            expected_kind = dts_clusters[cpu_name]
            cpu_node = cpus_node.child(cpu_name)
            if cpu_node is None:
                raise ValueError(f"ADT gate failure: missing /cpus/{cpu_name} node in generated ADT")
            props = cpu_node.prop_map()
            if "cluster-type" not in props:
                raise ValueError(
                    f"ADT gate failure: /cpus/{cpu_name} is missing 'cluster-type' property "
                    f"(expected {expected_kind!r} per {dts_path.name})"
                )
            actual_kind = _decode_cluster_type(props["cluster-type"], cpu_name)
            if actual_kind != expected_kind:
                raise ValueError(
                    f"ADT gate failure: /cpus/{cpu_name} cluster-type mismatch: "
                    f"ADT has {actual_kind!r}, {dts_path.name} declares {expected_kind!r}"
                )

    # Gate 2: owned_memory_size <= 0xB8000000 (fits inside 3 GiB bank 0xC0000000..0x180000000)
    board_cfg = tomllib.loads(board_toml_path.read_text(encoding="utf-8"))
    owned_raw = board_cfg.get("payload", {}).get("adt", {}).get("owned_memory_size")
    if owned_raw is None:
        raise ValueError(
            f"ADT gate failure: [payload.adt].owned_memory_size missing in {board_toml_path}"
        )
    owned_size = int(str(owned_raw), 0)
    if owned_size > MAX_OWNED_MEMORY_SIZE:
        raise ValueError(
            f"ADT gate failure: owned_memory_size=0x{owned_size:x} in {board_toml_path.name} "
            f"exceeds safe 3 GiB bank limit 0x{MAX_OWNED_MEMORY_SIZE:x}"
        )
    chosen = root.lookup("/chosen")
    if chosen is not None:
        chosen_props = chosen.prop_map()
        if "darwinboot-memory-size" in chosen_props:
            raw_mem = chosen_props["darwinboot-memory-size"]
            if len(raw_mem) != 8:
                raise ValueError(
                    f"ADT gate failure: /chosen/darwinboot-memory-size has invalid length {len(raw_mem)}"
                )
            adt_mem_size = struct.unpack("<Q", raw_mem)[0]
            if adt_mem_size > MAX_OWNED_MEMORY_SIZE:
                raise ValueError(
                    f"ADT gate failure: ADT /chosen/darwinboot-memory-size=0x{adt_mem_size:x} "
                    f"exceeds safe 3 GiB bank limit 0x{MAX_OWNED_MEMORY_SIZE:x}"
                )

    # Gate 3: /arm-io/wlan node MUST exist in generated ADT
    if root.lookup("/arm-io/wlan") is None:
        raise ValueError("ADT gate failure: required /arm-io/wlan node is missing from generated ADT")

    # Gate 4: TrustCache binary integrity (DarwinBoot.c ValidTrustCaches)
    if trust_bytes is None and trust_path is not None:
        trust_bytes = trust_path.read_bytes()
    if trust_bytes is not None:
        validate_trust_caches(trust_bytes)
    if check_payload_pairing:
        _check_memory_map_placeholder(root, "TrustCache", trust_bytes is not None)

    # Gate 5: GPU Addon binary integrity (DarwinBoot.c NGPUADD2)
    if gpu_addon_bytes is None and gpu_addon_path is not None:
        gpu_addon_bytes = gpu_addon_path.read_bytes()
    if gpu_addon_bytes is not None:
        validate_gpu_addon(gpu_addon_bytes)
    if check_payload_pairing:
        _check_memory_map_placeholder(root, "GpuAddon", gpu_addon_bytes is not None)

    # Gate 6: Fullscreen gesture ADT attributes (/product/thin-bezel=1, /buttons/home-button-type=2, no menu key)
    product_node = root.lookup("/product")
    if product_node is None:
        raise ValueError("ADT gate failure: missing /product node in generated ADT")
    product_props = product_node.prop_map()
    thin_bezel_raw = product_props.get("thin-bezel")
    if thin_bezel_raw is None or len(thin_bezel_raw) != 4:
        raise ValueError("ADT gate failure: /product/thin-bezel missing or not 4-byte u32")
    thin_bezel = struct.unpack("<I", thin_bezel_raw)[0]
    if thin_bezel != 1:
        raise ValueError(f"ADT gate failure: /product/thin-bezel={thin_bezel} (expected 1)")

    buttons_node = root.lookup("/buttons")
    if buttons_node is None:
        raise ValueError("ADT gate failure: missing /buttons node in generated ADT")
    buttons_props = buttons_node.prop_map()
    home_btn_raw = buttons_props.get("home-button-type")
    if home_btn_raw is None or len(home_btn_raw) != 4:
        raise ValueError("ADT gate failure: /buttons/home-button-type missing or not 4-byte u32")
    home_btn = struct.unpack("<I", home_btn_raw)[0]
    if home_btn != 2:
        raise ValueError(f"ADT gate failure: /buttons/home-button-type={home_btn} (expected 2)")
    btn_names_raw = buttons_props.get("button-names")
    if not btn_names_raw:
        raise ValueError("ADT gate failure: /buttons/button-names missing or empty")
    btn_names = [s.decode("ascii", errors="strict") for s in btn_names_raw.split(b"\0") if s]
    for required in ("hold", "voldown", "volup"):
        if required not in btn_names:
            raise ValueError(f"ADT gate failure: /buttons/button-names missing {required!r} ({btn_names!r})")
    if "menu" in btn_names:
        raise ValueError(f"ADT gate failure: /buttons/button-names must not contain 'menu' ({btn_names!r})")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adt", required=True, type=Path, help="Path to generated kernel.macho.adt")
    parser.add_argument("--trustcache", type=Path, default=None, help="Optional path to kernel.macho.trustcache")
    parser.add_argument("--gpu-addon", type=Path, default=None, help="Optional path to kernel.macho.gpuaddon")
    parser.add_argument("--dts", type=Path, default=DEFAULT_DTS, help="Path to board DTS")
    parser.add_argument("--board-toml", type=Path, default=DEFAULT_BOARD_TOML, help="Path to board TOML")
    parser.add_argument(
        "--kernel-config",
        type=Path,
        action="append",
        dest="kernel_configs",
        help="Optional kernel config fragment path(s)",
    )
    args = parser.parse_args()
    configs = tuple(args.kernel_configs) if args.kernel_configs else DEFAULT_KERNEL_CONFIGS
    try:
        validate_adt_gate(
            adt_path=args.adt,
            dts_path=args.dts,
            board_toml_path=args.board_toml,
            kernel_config_paths=configs,
            trust_path=args.trustcache,
            gpu_addon_path=args.gpu_addon,
        )
    except (OSError, ValueError, KeyError, tomllib.TOMLDecodeError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print("OK: enuma ADT & kernel coupling gate passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
