# SPDX-License-Identifier: BSD-2-Clause-Patent
import hashlib
import json
from pathlib import Path
import re
import runpy
import shutil

HERE = Path(__file__).resolve().parent
FIXED = runpy.run_path(str(HERE / "fixed-panel.py"))
replace, need = FIXED["replace"], FIXED["need"]
BASELINE = HERE.parents[1] / "out/ufs-store-evidence-order-b"
BOOT = "9d87eb92d6942b802c05dd103f7c2c477472de462e184470eb8c5acd9696eaa6"
SYMBOLS = (*FIXED["SYMBOLS"], "sealGptMemoryER15GptMemoryBundleRK16GptMemoryReceipt",
           "enumaStoreEvidenceERKNS_16UfsMediaIdentityE")


def stage_ufs(source, text):
    text = FIXED["stage_ufs"](source, text)
    headers = source / "headers"
    shutil.copyfile(HERE / "GptMemoryBundle.h", headers / "GptMemoryBundle.h")
    text = replace(text, '#include "maint-state.h"\n', '''#include "maint-state.h"
#include "GptMemoryBundle.h"
#include <sys/random.h>
extern "C" { GptMemoryBundle enuma_maint_gpt_packet = {}; }
''')
    layout = headers / "EvidenceCapture.h"
    code = replace(layout.read_text(), '  SHA256_CTX gpt;\n',
                   '  SHA256_CTX gpt;\n  GptMemoryBundle *packet;\n')
    for index, length in ((0, "headerBytes"), (1, "tableBytes")):
        seam = f"    evidencePart (e->gpt, buf, e->{length});\n"
        code = replace(code, seam, f'''    const uint8_t *part = e->packet ? e->packet->append ({index}, lba, buf, e->{length}) : buf;
    if (!part) return kIOReturnBadArgument;
    evidencePart (e->gpt, part, e->{length});
''')
    layout.write_text(code)

    store = headers / "StoreEvidence.inc"
    code = replace(store.read_text(), '  evidencePart (e.gpt, gScratch, bytes);\n',
        '''  const uint8_t *header = e.packet->append (2, e.lastLba, gScratch, bytes);
  if (!header) return false;
  evidencePart (e.gpt, header, bytes);
''')
    code = replace(code, '  evidencePart (e.gpt, gScratch, e.tableBytes);\n',
        '''  const uint8_t *entries = e.packet->append (3, table, gScratch, e.tableBytes);
  if (!entries) return false;
  evidencePart (e.gpt, entries, e.tableBytes);
''')
    seam = '__attribute__((noinline)) static void enumaStoreEvidence (const UfsMediaIdentity &media)\n'
    code = replace(code, seam, '''__attribute__((noinline)) static bool sealGptMemory (
    GptMemoryBundle &packet, const GptMemoryReceipt &receipt)
{
  if (!packet.seal (receipt, mediaProbeSha256)) return false;
  const char digits[] = "0123456789abcdef";
  char tag[33] = {}, hash[65] = {};
  for (unsigned i = 0; i < sizeof (packet.digest); ++i) {
    hash[i * 2] = digits[packet.digest[i] >> 4];
    hash[i * 2 + 1] = digits[packet.digest[i] & 15];
    if (i < 16) {
      tag[i * 2] = digits[receipt.runTag[i] >> 4];
      tag[i * 2 + 1] = digits[receipt.runTag[i] & 15];
    }
  }
  IOLog ("ENUGPTR1_MEMORY run=%s bytes=%u sha256=%s offline-only\\n", tag, packet.used, hash);
  return true;
}

''' + seam)
    code = replace(code, '  EvidenceCapture capture {};\n',
                   '  EvidenceCapture capture {};\n  capture.packet = &enuma_maint_gpt_packet;\n')
    seam = '  const char *why = collectStoreEvidence (capture, layout, gpt, policy, seed);\n'
    code = replace(code, seam, seam + '''  if (!why && gHost.ready && !gHost.poisoned) {
    uint8_t runTag[16];
    read_random (runTag, sizeof (runTag));
    const GptMemoryReceipt receipt { capture.lastLba, seed.bytes, seed.logical, runTag, media.mediaIDHash,
                                    gpt, capture.root, policy[0], policy[1], seed.packed, seed.raw };
    if (!sealGptMemory (*capture.packet, receipt)) why = "GPT memory bundle";
  }
''')
    store.write_text(code)
    return text


def stage_panel(out, panel):
    with (BASELINE / "boot.img").open("rb") as f:
        need(hashlib.file_digest(f, "sha256").hexdigest() == BOOT, "fixed-panel baseline boot pin")
    return FIXED["stage_panel"](out, panel)


def check_owners(link_map, ufs):
    FIXED["check_owners"](link_map, ufs)
    owners = re.findall(r"(?m)^\S+\s+\S+\s+\[\s*(\d+)\]\s+_enuma_maint_gpt_packet\s*$", link_map)
    need(owners == [ufs], "GPT RAM bundle owner")


def check_edges(root, done, refresh, live, symbols, sections, edges):
    FIXED["check_edges"](root, done, refresh, live, symbols[:4], sections, edges)
    seal, terminal = symbols[4:]
    need(edges(terminal, seal) == 1 and all(edges(s, seal) == 0 for s in (root, done, refresh, live)),
         "GPT RAM seal must be maintenance-only")
    need(not re.search(r"\b(?:bl|b)\b[^\n]*<[^>]*(?:hostRead|hostScsi|hostWrite|hostSync|hostSubmit|reset)", sections[seal]),
         "GPT RAM seal contains a transport edge")


def check_baseline(result):
    previous = json.loads((BASELINE / "result.json").read_text())
    need(previous["hashes"]["boot.img"] == BOOT and previous["args"] == result["args"]
         and previous["bytes"] == result["bytes"]
         and previous["hashes"]["video_console.o"] == result["hashes"]["video_console.o"]
         and previous["members"].keys() == result["members"].keys()
         and {name for name, sha in result["members"].items() if sha != previous["members"][name]} ==
         {"Payloads/kernel.macho"}, "GPT RAM bundle delta from 9d87eb92")
