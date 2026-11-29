# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage the exact same-donor blobs, extracting only the paths enuma uses."""
import re
import subprocess

PIN = "da9fab96aea0b5dcdb3bef730b10397276514dac"
BLOBS = {
    "BootProcessProbe.c": "73a9ab327f7f7021a2679b3d02fda65b648cb428",
    "BootUiTraceProbe.c": "fc3b4cc5824cfb415989b5f4bd351d46cb4a5039",
    "BootUiTraceCore.h": "3ecf40ef79aa4e7ad7e0110d8b05301d2b805225",
    "BootUiTraceDetails.h": "70baf550d4c5721fc94fdf96baf7dcf1bbcc11a6",
    "BootProgress.c": "67d49e34bca6aa8dbe6d2875587ebfb52869b8cd",
}


def stage(dev, out, need, one):
    repo = dev / ".cache/bootprogress-sheng-c8f92b.git"
    originals = out / "sheng-21H461"
    originals.mkdir(exist_ok=True)
    source = {}
    for name, blob in BLOBS.items():
        ref = f"{PIN}:package/{name}"
        git = ["git", "--git-dir", str(repo)]
        oid = subprocess.check_output(git + ["rev-parse", ref], text=True).strip()
        need(oid == blob, "sheng 21H461 source drift: " + name)
        raw = subprocess.check_output(git + ["cat-file", "blob", oid])
        (originals / name).write_bytes(raw)
        source[name] = raw.decode().replace("\r\n", "\n")
    for name, end in (
        ("BootUiTraceCore.h", "// Exact integer encoding"),
        ("BootUiTraceDetails.h", "static char bt_role_char"),
    ):
        body = source[name]
        (out / name).write_text(body[:body.index(end)] + "#endif\n")

    # The source's packed register read and frame walk are kept. No board
    # hooks, xnu-27 additions, hot thread sampling or sheng display ownership.
    trace = source["BootUiTraceProbe.c"]
    start = trace.index("static int read_user(")
    read = trace[start:trace.index("static void lookup_peer", start)]
    start = trace.index("   e->pc=")
    regs = trace[start:trace.index("\n  }", start)]
    start = trace.index("static void bt_kernel_stack(")
    stack = trace[start:trace.index("#define BT_ROLES", start)]
    stack = one(stack, "static void bt_kernel_stack", "static unsigned bt_kernel_stack")
    stack = one(stack, " if(!thread->kernel_stack)return;", """
 if((thread->state & (TH_WAIT|TH_RUN|TH_TERMINATE|TH_TERMINATE2)) != TH_WAIT)return KSTACK_NA;
 if(!thread->kernel_stack)return KSTACK_NO_STACK;
 if(kernel_stack_size<16)return KSTACK_INVALID;""")
    stack = one(stack, " uint64_t fp=state->machine.ss.fp;out[0]=state->machine.ss.lr;",
                """ if((uintptr_t)state<low || sizeof(*state)>high-low ||
    (uintptr_t)state>high-sizeof(*state))return KSTACK_INVALID;
 uint64_t fp=state->machine.ss.fp;out[0]=state->machine.ss.lr;""")
    stack = one(stack, "fp+16<=high", "fp<=high-16")
    stack = stack.rstrip()[:-1] + " return out[0] ? KSTACK_OK : KSTACK_INVALID;\n}\n"
    (out / "sheng-trace.inc").write_text(
        "// SPDX-License-Identifier: MIT\n#define BT_KFRAMES 12\n" + read + stack +
        "static void sheng_read_regs(arm_saved_state_t *state, struct bt_entry *e) {\n" +
        regs + "\n}\n")

    process = source["BootProcessProbe.c"]
    start = process.index("struct proc;")
    declarations = process[start:process.index("char boot_process_rows", start)]
    (out / "sheng-proc.inc").write_text(
        "// SPDX-License-Identifier: BSD-2-Clause-Patent\n" + declarations)

    progress = source["BootProgress.c"]
    start = progress.index("static void px_text(")
    stop = progress.index("\n}", start)
    bits = re.findall(r"unsigned bits=(.*);", progress[start:stop])
    need(len(bits) == 1, "sheng px_text glyph anchor")
    (out / "sheng-pixels.inc").write_text(
        "// SPDX-License-Identifier: MIT\n"
        "static inline unsigned sheng_pixel_bits(uint64_t glyph, unsigned y) {\n"
        f"    return {bits[0]};\n}}\n")
    (out / "sheng-reference-pixels.inc").write_text(
        "// SPDX-License-Identifier: MIT\n" + progress[start:stop + 2] + "\n")
