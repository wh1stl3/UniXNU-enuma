# SPDX-License-Identifier: BSD-2-Clause-Patent
import hashlib
import json
from pathlib import Path
import re
import shutil

HERE = Path(__file__).resolve().parent
BASELINE = HERE.parents[1] / "out/ufs-store-evidence-20261130-f"
BOOT = "77b2bd9af854fc9aab04db8e847da9ba903b2006dbc88e1afc20e2b603930d58"
SYMBOLS = (" _enuma_maint_panel_sample", " _enuma_maint_request_refresh",
           "enumaMaintPausev", " _IOSleep")


def need(ok, why):
    if not ok:
        raise ValueError(why)


def replace(text, old, new):
    need(text.count(old) == 1, "fixed panel source seam: " + repr(old))
    return text.replace(old, new, 1)


def stage_ufs(source, text):
    headers = source / "headers"
    shutil.copyfile(HERE / "maint-state.h", headers / "maint-state.h")
    text = replace(text, '#include "media-state.h"\n', '''#include "media-state.h"
#include "maint-state.h"
extern "C" {
struct enuma_maint_snapshot enuma_maint_state = {};
bool enuma_bp_scanout_context (void);
}
static void enumaMaintDeny (unsigned status, bool poison)
{
  const auto phase = status == static_cast<unsigned> (kIOReturnTimeout) ? MAINT_TIMEOUT :
      poison ? MAINT_POISON : MAINT_DENIED;
  enuma_maint_publish (&enuma_maint_state, phase, nullptr);
}
__attribute__((noinline)) static void enumaMaintPause ()
{
  enuma_maint_visible_window (enuma_bp_scanout_context (), enuma_maint_request_refresh,
                             [](unsigned ms) { IOSleep (ms); });
}
''')
    for message in ("argument conflict", "platform"):
        seam = f'    IOLog ("ENUMA_MEDIA_ID TERMINAL denied {message}\\n");\n'
        text = replace(text, seam, seam + '''    enumaMaintDeny (0, false);
    enuma_maint_request_refresh ();
''')
    seam = '    native_ufs_root_failure = "media ID warm host unavailable";\n'
    text = replace(text, seam, seam + '    enumaMaintDeny (gRootDiagnostic.result, gHost.poisoned);\n')
    text = replace(text, '  })) return false;\n  if (!ready) {',
        '  })) {\n    enumaMaintPause ();\n    return false;\n  }\n  if (!ready) {')

    target = headers / "MediaProbeTarget.inc"
    seam = '    native_ufs_root_failure = "media ID probe refused";\n'
    target.write_text(replace(target.read_text(), seam,
        seam + '    enumaMaintDeny (static_cast<unsigned> (status), gHost.poisoned);\n'))

    store = headers / "StoreEvidence.inc"
    seam = '  if (why || !gHost.ready || gHost.poisoned) {\n'
    inc = replace(store.read_text(), seam,
        seam + '    enumaMaintDeny (gRootDiagnostic.result, gHost.poisoned);\n')
    seam = '  IOLog ("ENUSTOR1_MAINT terminal acquisition-complete; offline validation required; no grant\\n");\n'
    inc = replace(inc, seam, seam + '''  enuma_maint_result result {};
  result.last = capture.lastLba;
  result.packed_bytes = seed.bytes;
  result.logical_bytes = seed.logical;
  memcpy (result.gpt, gpt, sizeof (result.gpt));
  memcpy (result.root, capture.root, sizeof (result.root));
  memcpy (result.os, policy[0], sizeof (result.os));
  memcpy (result.systemos, policy[1], sizeof (result.systemos));
  memcpy (result.packed, seed.packed, sizeof (result.packed));
  memcpy (result.logical, seed.raw, sizeof (result.logical));
  enuma_maint_publish (&enuma_maint_state, MAINT_COMPLETE, &result);
''')
    store.write_text(inc)
    return text


def stage_panel(out, panel):
    with (BASELINE / "boot.img").open("rb") as f:
        need(hashlib.file_digest(f, "sha256").hexdigest() == BOOT, "maintenance baseline boot pin")
    for name in ("maint-state.h", "maint-panel.inc"):
        shutil.copyfile(HERE / name, out / name)
    renderer = out / "renderer.inc"
    text = replace(renderer.read_text(), '#include "live-banner.inc"\n', '''static unsigned enuma_maint_call_ready;
extern void enuma_maint_request_refresh(void);
void
enuma_maint_request_refresh(void)
{
	if (!__atomic_load_n(&enuma_maint_call_ready, __ATOMIC_ACQUIRE))
		return;
	const unsigned state = __atomic_load_n(&enuma_bp_gate.state, __ATOMIC_ACQUIRE);
	if ((state & (BP_ACTIVE | BP_STOP | BP_PANIC)) == BP_ACTIVE)
		thread_call_enter(&enuma_bp_call);
}
#include "live-banner.inc"
''')
    text = replace(text, '\t    THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);\n',
        '\t    THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);\n'
        '\t__atomic_store_n(&enuma_maint_call_ready, 1, __ATOMIC_RELEASE);\n')
    renderer.write_text(text)
    panel = replace(panel, '#include "media-panel.inc"\n', '#include "media-panel.inc"\n#include "maint-panel.inc"\n')
    panel = replace(panel, '\tpage->main[0].bg = 0x203b58;\n}\n',
                    '\tpage->main[0].bg = 0x203b58;\n\tenuma_maint_panel_sample(page);\n}\n')
    start = 'static void\npanel_sample(struct panel_page *page)\n'
    end = 'static void\nenuma_live_sample(void)\n'
    need(panel.count(start) == panel.count(end) == 1, "early panel fixture source seam")
    (out / "test-panel-sample.inc").write_text(panel[panel.index(start):panel.index(end)])
    return panel


def check_owners(link_map, ufs):
    def owner(sym):
        rows = re.findall(r"(?m)^\S+\s+\S+\s+\[\s*(\d+)\]\s+" + sym + r"\s*$", link_map)
        need(len(rows) == 1, "fixed panel owner: " + sym)
        return rows[0]
    need(owner("_enuma_maint_state") == ufs, "MAINT state must belong to NativeUfs")
    need(owner("_enuma_maint_request_refresh") == owner("_enuma_bp_scanout_context") != ufs,
         "MAINT refresh must belong to the console")


def check_edges(root, done, refresh, live, symbols, sections, edges):
    paint, request, hold, sleep = symbols
    need(edges(refresh, paint) == 1 and edges(live, paint) == 0, "MAINT paint escaped early sampler")
    need(edges(root, hold) == 1 and edges(done, hold) == 0 and
         edges(hold, request) == edges(hold, sleep) == 1, "MAINT terminal hold edges")
    need(len(re.findall(r"\b(?:bl|b)\b[^\n]*<_thread_call_enter>", sections[request])) == 1,
         "MAINT refresh must enqueue the existing thread call")
    for sym in (hold, request):
        need(not re.search(r"\b(?:bl|b)\b[^\n]*<[^>]*(?:hostRead|hostScsi|hostWrite|hostSync|hostSubmit|reset)", sections[sym]),
             "MAINT hold/refresh contains a transport edge")


def check_baseline(result):
    previous = json.loads((BASELINE / "result.json").read_text())
    need(previous["hashes"]["boot.img"] == BOOT and
         result["args"] == previous["args"] and result["bytes"] == previous["bytes"] and
         result["members"].keys() == previous["members"].keys() and
         {key for key, sha in result["members"].items() if sha != previous["members"][key]} ==
         {"Payloads/kernel.macho"}, "fixed-panel FAT delta from 77b2bd9a")
    need(result["hashes"]["NativeUfs.o"] ==
         "92beff7d7a419f18dd9c81a068996ba5764a851aa707e9d0495ea9119a6da496",
         "MAINT last-writer fix must leave the UFS object byte-identical to bb55d296")
