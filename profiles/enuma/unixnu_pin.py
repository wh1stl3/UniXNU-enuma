"""Fail-fast SHA pin verification for enuma's UniXNU base tree (pinned-unixnu or fallback)."""
from __future__ import annotations

import json
import subprocess
from pathlib import Path

PIN_FILE = Path(__file__).resolve().parent / "unixnu-pin.json"


def load_pins(pin_file: Path = PIN_FILE) -> dict[str, str]:
    data = json.loads(pin_file.read_text(encoding="utf-8"))
    pins = data.get("pins")
    if not isinstance(pins, dict) or "UniXNU" not in pins:
        raise RuntimeError(f"invalid unixnu-pin.json: {pin_file}")
    return {str(k): str(v).strip() for k, v in pins.items()}


def _parse_manifest(manifest_path: Path) -> dict[str, str]:
    found: dict[str, str] = {}
    for raw in manifest_path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        found[k.strip()] = v.strip()
    return found


def _git_head(repo: Path) -> str:
    return subprocess.check_output(
        ["git", "-C", str(repo), "rev-parse", "HEAD"],
        text=True,
        stderr=subprocess.STDOUT,
    ).strip()


def verify_unixnu_base(base: Path, pin_file: Path = PIN_FILE) -> Path:
    pins = load_pins(pin_file)
    manifest = base / "PINNED_MANIFEST.txt"
    mismatches: list[str] = []

    if (base / ".git").exists():
        for key, expected in pins.items():
            repo = base if key == "UniXNU" else base / key
            if not repo.exists():
                mismatches.append(f"{key}: missing directory {repo}")
                continue
            try:
                got = _git_head(repo)
            except Exception as exc:
                mismatches.append(f"{key}: git rev-parse failed ({exc})")
                continue
            if got != expected:
                mismatches.append(f"{key}: expected {expected[:12]}, got {got[:12]}")
    elif manifest.is_file():
        actual = _parse_manifest(manifest)
        for key, expected in pins.items():
            got = actual.get(key, "<missing>")
            if got != expected:
                mismatches.append(f"{key}: expected {expected[:12]}, got {got[:12]}")
    else:
        raise RuntimeError(
            f"UniXNU base {base} has neither PINNED_MANIFEST.txt nor .git; cannot verify pins"
        )

    if mismatches:
        raise RuntimeError(
            f"UniXNU SHA pin mismatch at {base} (against {pin_file.name}):\n  "
            + "\n  ".join(mismatches)
        )
    return base


def resolve_and_verify_unixnu_base(device_dir: Path, pin_file: Path = PIN_FILE) -> Path:
    pinned = device_dir.parent / ".bk-cache/pinned-unixnu"
    base = pinned if pinned.is_dir() else device_dir.parent.parent / "UniXNU"
    return verify_unixnu_base(base, pin_file=pin_file)
