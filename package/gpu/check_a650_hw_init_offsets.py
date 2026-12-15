#!/usr/bin/env python3
"""
Verify every /* REG_A6XX_<NAME> */ 0x<off> in EnumaA650HwInit.c against
Linux v6.6 a6xx.xml.h, and cross-check enuma_a650_hwcg[] and
enuma_a650_protect[] against a6xx_gpu.c.
"""

import pathlib
import re
import sys


def load_xml_offsets(xml_path: pathlib.Path) -> dict[str, int]:
    text = xml_path.read_text(encoding="utf-8")
    offsets: dict[str, int] = {}

    for m in re.finditer(
        r"^#define\s+(REG_A6XX_[A-Za-z0-9_]+)\s+(0x[0-9a-fA-F]+)\b",
        text,
        re.MULTILINE,
    ):
        offsets[m.group(1)] = int(m.group(2), 16)

    for m in re.finditer(
        r"static\s+inline\s+uint32_t\s+(REG_A6XX_[A-Za-z0-9_]+)\s*\([^)]*\)\s*\{\s*return\s+(0x[0-9a-fA-F]+)\s*\+",
        text,
    ):
        offsets[m.group(1)] = int(m.group(2), 16)

    return offsets


def check_offsets(c_text: str, offsets: dict[str, int]) -> list[str]:
    errors: list[str] = []
    # Match /* REG_A6XX_FOO */ followed by hex literal
    pattern = re.compile(r"/\*\s*(REG_A6XX_[A-Za-z0-9_]+)\s*\*/\s*(0x[0-9a-fA-F]+)")
    matches = list(pattern.finditer(c_text))
    if not matches:
        errors.append("no /* REG_A6XX_* */ offset annotations found in EnumaA650HwInit.c")
        return errors

    for m in matches:
        name = m.group(1)
        val = int(m.group(2), 16)
        line = c_text.count("\n", 0, m.start()) + 1
        if name not in offsets:
            errors.append(f"line {line}: {name} not found in a6xx.xml.h")
        elif offsets[name] != val:
            errors.append(
                f"line {line}: {name} is 0x{val:04x}, expected 0x{offsets[name]:04x}"
            )
    return errors


def parse_hwcg_from_linux(gpu_c_text: str, offsets: dict[str, int]) -> list[tuple[str, int, int]]:
    m = re.search(
        r"const\s+struct\s+adreno_reglist\s+a650_hwcg\[\]\s*=\s*\{(.*?)\};",
        gpu_c_text,
        re.DOTALL,
    )
    if not m:
        raise RuntimeError("a650_hwcg[] not found in a6xx_gpu.c")
    entries = []
    for em in re.finditer(
        r"\{\s*(REG_A6XX_[A-Za-z0-9_]+)\s*,\s*(0x[0-9a-fA-F]+|[0-9]+)\s*\}",
        m.group(1),
    ):
        name = em.group(1)
        val = int(em.group(2), 0)
        entries.append((name, offsets[name], val))
    return entries


def parse_hwcg_from_c(c_text: str) -> list[tuple[str, int, int]]:
    m = re.search(
        r"enuma_a650_hwcg\[\]\s*=\s*\{(.*?)\};",
        c_text,
        re.DOTALL,
    )
    if not m:
        raise RuntimeError("enuma_a650_hwcg[] not found in EnumaA650HwInit.c")
    entries = []
    for em in re.finditer(
        r"\{\s*/\*\s*(REG_A6XX_[A-Za-z0-9_]+)\s*\*/\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+|[0-9]+)\s*\}",
        m.group(1),
    ):
        entries.append((em.group(1), int(em.group(2), 16), int(em.group(3), 0)))
    return entries


def parse_protect(text: str, sym_regex: str) -> list[tuple[str, int, int]]:
    m = re.search(sym_regex + r".*?=\s*\{(.*?)\};", text, re.DOTALL)
    if not m:
        raise RuntimeError(f"protect table matching {sym_regex} not found")
    entries = []
    for em in re.finditer(
        r"(A6XX_PROTECT_(?:RDONLY|NORDWR))\s*\(\s*(0x[0-9a-fA-F]+|[0-9]+)\s*,\s*(0x[0-9a-fA-F]+|[0-9]+)\s*\)",
        m.group(1),
    ):
        entries.append((em.group(1), int(em.group(2), 0), int(em.group(3), 0)))
    return entries


def main() -> int:
    here = pathlib.Path(__file__).resolve().parent
    repo = here.parent.parent
    linux_ref = repo / ".cache" / "linux-ref" / "v6.6"
    xml_path = linux_ref / "drivers__gpu__drm__msm__adreno__a6xx.xml.h"
    gpu_c_path = linux_ref / "drivers__gpu__drm__msm__adreno__a6xx_gpu.c"
    c_path = here / "EnumaA650HwInit.c"

    offsets = load_xml_offsets(xml_path)
    c_text = c_path.read_text(encoding="utf-8")
    gpu_c_text = gpu_c_path.read_text(encoding="utf-8")

    errors = check_offsets(c_text, offsets)

    linux_hwcg = parse_hwcg_from_linux(gpu_c_text, offsets)
    c_hwcg = parse_hwcg_from_c(c_text)
    if linux_hwcg != c_hwcg:
        errors.append(
            f"a650_hwcg mismatch: linux={len(linux_hwcg)} entries, c={len(c_hwcg)} entries"
        )
        for idx, (lh, ch) in enumerate(zip(linux_hwcg, c_hwcg)):
            if lh != ch:
                errors.append(f"  hwcg[{idx}]: linux={lh} vs c={ch}")
                break

    linux_prot = parse_protect(gpu_c_text, r"static\s+const\s+u32\s+a650_protect\[\]")
    c_prot = parse_protect(c_text, r"const\s+uint32_t\s+enuma_a650_protect\[")
    if linux_prot != c_prot:
        errors.append(
            f"a650_protect mismatch: linux={len(linux_prot)} entries, c={len(c_prot)} entries"
        )
        for idx, (lp, cp) in enumerate(zip(linux_prot, c_prot)):
            if lp != cp:
                errors.append(f"  protect[{idx}]: linux={lp} vs c={cp}")
                break

    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1

    count = len(re.findall(r"/\*\s*REG_A6XX_[A-Za-z0-9_]+\s*\*/\s*0x[0-9a-fA-F]+", c_text))
    print(
        f"OK: {count} REG_A6XX_* offsets verified, "
        f"a650_hwcg={len(c_hwcg)} entries, a650_protect={len(c_prot)} entries."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
