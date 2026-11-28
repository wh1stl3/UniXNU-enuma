#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Repack the pinned r2 boot with one additional presenter text fixup."""
import hashlib
import importlib.util
import json
import os
import re
import struct
import sys
import tomllib
from pathlib import Path

sys.dont_write_bytecode = True
DEV = Path(__file__).resolve().parents[2]
RECIPE = DEV / "candidates/bb-kdebug-trace-r2-20261128/build.py"
RECIPE_SHA = "26016f7d4c7196fa0aedf44c748420ffc5d6fec4193b5cb514320d3a37670652"
BASE_SHA = "8f1cf5aae9fe4dfffceb02de15d328dd56bfc124c9d80c3f2d4eaa0f83e9b4cc"
BASE_CONFIG_SHA = "0ab547ad99bd27c9485518af41b71acdde42682f81f3a082ee1fe064cfe5b7ea"
FIXUP0 = "text-fixup0=backboardd,23bcc,03cd0114,c0035fd6"
FIXUP1 = "text-fixup1=backboardd,8ba08,452f0094,1f2003d5"
MARKER = "bb-kdebug-trace-r3-presenter-skip-20261128"


def need(condition, message):
    if not condition:
        raise SystemExit("GATE FAILED: " + message)


def load_recipe():
    with RECIPE.open("rb") as stream:
        need(hashlib.file_digest(stream, "sha256").hexdigest() == RECIPE_SHA,
             "pinned r2 packaging recipe drift")
    spec = importlib.util.spec_from_file_location("r2_recipe", RECIPE)
    recipe = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(recipe)
    recipe.BASE = DEV / "out/bb-kdebug-trace-20261128-r2"
    recipe.BOOT_SHA = BASE_SHA
    recipe.BASE_MEMBERS = {**recipe.BASE_MEMBERS, "unixnu.toml": BASE_CONFIG_SHA}
    recipe.FIXUP = FIXUP1
    if not recipe.ARGS:
        recipe.OUT = DEV / "out/bb-kdebug-trace-20261128-r3-presenter-skip"
    return recipe


def check_official_parser(recipe, helper):
    """Compile the unchanged XNU parser extracted from the pinned patch."""
    payload_source = (recipe.CORE / "scripts/unixnu/payload.py").read_text()
    patterns = re.findall(r"re\.fullmatch\(r'([^']+)',\s*fixup\)", payload_source)
    need(len(patterns) == 1, "official payload fixup validator")
    values = [FIXUP0.split("=", 1)[1], FIXUP1.split("=", 1)[1]]
    need(all(re.fullmatch(patterns[0], value) and len(value) < 160
             for value in values), "official payload fixup syntax")

    patch = (recipe.CORE / "patches/xnu/native-text-fixup.patch").read_text()
    added = "\n".join(line[1:] for line in patch.splitlines()
                      if line.startswith("+") and not line.startswith("+++"))
    layout_start = added.index("#define CS_TEXT_FIXUP_BYTES 16")
    layout_end = added.index("static TUNABLE_STR(", layout_start)
    function_start = added.index("static int\ncs_text_fixup_hex(")
    function_end = added.index("static void\ncs_text_fixup_init(", function_start)
    layout = added[layout_start:layout_end]
    functions = added[function_start:function_end]
    preamble = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define PAGE_SIZE 4096U
#define PAGE_MASK (PAGE_SIZE - 1U)
static size_t strlcpy(char *dst, const char *src, size_t size)
{
    size_t n = strlen(src);
    if (size) {
        size_t copy = n < size - 1 ? n : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = 0;
    }
    return n;
}
"""
    test = r"""
int main(int argc, char **argv)
{
    struct cs_text_fixup first = {0}, second = {0}, invalid = {0};
    const uint8_t first_before[] = {0x03, 0xcd, 0x01, 0x14};
    const uint8_t first_after[] = {0xc0, 0x03, 0x5f, 0xd6};
    const uint8_t second_before[] = {0x45, 0x2f, 0x00, 0x94};
    const uint8_t second_after[] = {0x1f, 0x20, 0x03, 0xd5};
    assert(argc == 3);
    assert(cs_text_fixup_parse(argv[1], &first));
    assert(cs_text_fixup_parse(argv[2], &second));
    assert(strcmp(first.name, "backboardd") == 0 && first.offset == 0x23bcc);
    assert(strcmp(second.name, "backboardd") == 0 && second.offset == 0x8ba08);
    assert(first.length == 4 && second.length == 4);
    assert(memcmp(first.original, first_before, 4) == 0);
    assert(memcmp(first.replacement, first_after, 4) == 0);
    assert(memcmp(second.original, second_before, 4) == 0);
    assert(memcmp(second.replacement, second_after, 4) == 0);
    assert(!cs_text_fixup_parse("backboardd,8ba08,452f0094,1f20", &invalid));
    assert(!cs_text_fixup_parse("backboardd,fff,452f0094,1f2003d5", &invalid));
    assert(!cs_text_fixup_parse("backboardd,8ba08,zz2f0094,1f2003d5", &invalid));
    puts("pinned XNU parser: 2 accepted, 3 malformed rejected");
    return 0;
}
"""
    source = recipe.OUT / "tmp/r3-fixup-parser.c"
    binary = recipe.OUT / "tmp/r3-fixup-parser"
    source.write_text(preamble + layout + functions + test)
    helper.run("r3-compile-fixup-parser",
               ["clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                source, "-o", binary])
    output = helper.run("r3-run-fixup-parser", [binary, *values])
    need("2 accepted, 3 malformed rejected" in output, "XNU parser fixture")
    return {"official_payload_syntax": True, "pinned_xnu_parser": True,
            "parser_negative_cases": 3, "page_bytes": 4096}


def install_checks(recipe):
    original_donor_check = recipe.check_donor
    original_build = recipe.build

    def check_donor(helper):
        result = original_donor_check(helper)
        donor = recipe.DONOR.read_bytes()
        offset = 32
        text_section = None
        for _ in range(struct.unpack_from("<I", donor, 16)[0]):
            cmd, size = struct.unpack_from("<II", donor, offset)
            if cmd == 0x19 and donor[offset + 8:offset + 24].rstrip(b"\0") == b"__TEXT":
                nsects = struct.unpack_from("<I", donor, offset + 64)[0]
                for index in range(nsects):
                    section = offset + 72 + index * 80
                    if donor[section:section + 16].rstrip(b"\0") == b"__text":
                        addr, length = struct.unpack_from("<QQ", donor, section + 32)
                        file_offset = struct.unpack_from("<I", donor, section + 48)[0]
                        text_section = (addr, length, file_offset)
            offset += size
        need(text_section is not None, "donor __TEXT,__text missing")
        addr, length, file_offset = text_section
        need(addr - file_offset == 0x100000000 and
             file_offset <= 0x8ba08 and 0x8ba0c <= file_offset + length,
             "presenter instruction VA/file mapping")
        need(donor[0x8ba08:0x8ba0c] == bytes.fromhex("452f0094") and
             recipe.branch_target(donor, 0x8ba08, True) == 0x10009771c,
             "presenter dispatch_sync branch")
        symbols = (recipe.OUT / "donor-indirect-symbols.log").read_text()
        need(any("10009771c" in line and line.rstrip().endswith("_dispatch_sync")
                 for line in symbols.splitlines()), "dispatch_sync import")
        before = bytearray(donor)
        before[0x23bcc:0x23bd0] = bytes.fromhex("c0035fd6")
        after = bytearray(before)
        after[0x8ba08:0x8ba0c] = bytes.fromhex("1f2003d5")
        changed = [i for i, (a, b) in enumerate(zip(before, after)) if a != b]
        need(changed == list(range(0x8ba08, 0x8ba0c)),
             "simulated incremental donor diff")
        result["presenter_sync"] = {
            "file_offset": "0x8ba08", "unslid_va": "0x10008ba08",
            "before": "452f0094", "after": "1f2003d5",
            "branch_target": "0x10009771c", "import": "_dispatch_sync",
            "incremental_changed_bytes": len(changed),
        }
        result["config_validation"] = check_official_parser(recipe, helper)
        return result

    def configure():
        source = (recipe.OUT / "tmp/before-unixnu.toml").read_text()
        before = tomllib.loads(source)
        entries = [entry for entry in before["entry"] if entry["id"] == "xnu"]
        need(len(entries) == 1 and entries[0]["type"] == "xnu", "unique XNU entry")
        args = entries[0]["args"]
        fixups = [arg for arg in args.split() if re.match(r"text-fixup[0-7]=", arg)]
        need(fixups == [FIXUP0], "r2 fixup configuration")
        need(all(args.split().count(arg) == 1 for arg in
                 ("trace=1", "trace_wrap=1", "trace_typefilter=S0x2b8a")),
             "r2 trace arguments")
        anchor = 'args = "' + args + '"'
        need(source.count(anchor) == 1, "configuration args anchor")
        updated = source.replace(anchor, 'args = "' + args + " " + FIXUP1 + '"')
        after = tomllib.loads(updated)
        after["entry"][before["entry"].index(entries[0])]["args"] = args
        need(after == before, "configuration changed outside appended fixup1")
        need(len((args + " " + FIXUP1).encode()) < 1000, "boot argument length")
        path = recipe.OUT / "staged-unixnu.toml"
        path.write_text(updated)
        os.utime(path, (recipe.EPOCH, recipe.EPOCH))
        return path

    def build():
        result = original_build()
        before = tomllib.loads((recipe.OUT / "tmp/before-unixnu.toml").read_text())
        final = tomllib.loads((recipe.OUT / "tmp/boot-unixnu.toml").read_text())
        before_xnu = next(entry for entry in before["entry"] if entry["id"] == "xnu")
        final_xnu = next(entry for entry in final["entry"] if entry["id"] == "xnu")
        need(final_xnu["args"] == before_xnu["args"] + " " + FIXUP1,
             "boot-extracted args differ from r2 plus fixup1")
        fixups = [arg for arg in final_xnu["args"].split()
                  if re.match(r"text-fixup[0-7]=", arg)]
        need(fixups == [FIXUP0, FIXUP1], "boot-extracted fixup arguments")
        kernel = (recipe.OUT / "tmp/boot-Payloads_kernel.macho").read_bytes()
        need(b"text-fixup0\0" in kernel and b"text-fixup1\0" in kernel,
             "boot kernel fixup tunables")
        result.update({"recipe": MARKER, "base_boot_sha256": BASE_SHA,
                       "fixup_arguments": fixups,
                       "boot_args_bytes": len(final_xnu["args"].encode())})
        (recipe.OUT / "manifest.json").write_text(json.dumps(result, indent=2) + "\n")
        return result

    recipe.check_donor = check_donor
    recipe.configure = configure
    recipe.build = build


def main():
    recipe = load_recipe()
    if recipe.PASS2:
        first_path = recipe.OUT / "pass1.json"
        need(first_path.is_file() and json.loads(first_path.read_text()).get("recipe") == MARKER,
             "pass2 requires this r3 recipe's pass1")
    install_checks(recipe)
    recipe.main()


if __name__ == "__main__":
    main()
