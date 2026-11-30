# SPDX-License-Identifier: BSD-2-Clause-Patent
import json
from pathlib import Path
import re
import runpy
import shutil

HERE = Path(__file__).resolve().parent
MEMORY = runpy.run_path(str(HERE / "memory-bundle.py"))
replace, need = MEMORY["replace"], MEMORY["need"]
R13 = HERE.parents[1] / "out/bootprogress-live-wait-lsd-r13"
BASELINE = HERE.parents[1] / "out/ufs-store-evidence-memory-a"
BOOT = "d5ef20f5f1f592315806a69964ff10f9a5760359086ad1c541c374ed0311f19d"
EXTRA_ARGS = " enuma-gpt-optical=1"
SYMBOLS = (*MEMORY["SYMBOLS"], "enumaMaintOpticalPausej", " _enuma_maint_optical_frame")


def stage_ufs(source, text):
    text = MEMORY["stage_ufs"](source, text)
    headers = source / "headers"
    shutil.copyfile(HERE / "optical-wire.h", headers / "optical-wire.h")
    text = replace(text, 'extern "C" { GptMemoryBundle enuma_maint_gpt_packet = {}; }\n', '''\
extern "C" { GptMemoryBundle enuma_maint_gpt_packet = {}; }
#include "optical-wire.h"
extern "C" {
unsigned enuma_maint_optical_slot;
__attribute__((noinline)) bool
enuma_maint_optical_frame (unsigned slot, struct enuma_optical_frame *frame)
{
  const auto &packet = enuma_maint_gpt_packet;
  const unsigned n = __atomic_load_n (&packet.publishedBytes, __ATOMIC_ACQUIRE);
  if (!slot || slot > (n + OPT_PAYLOAD - 1) / OPT_PAYLOAD) return false;
  enuma_opt_encode (frame->wire, packet.bytes, n, slot - 1);
  memcpy (frame->digest, packet.digest, sizeof (frame->digest));
  return true;
}
}
__attribute__((noinline)) static void enumaMaintOpticalPause (unsigned count)
{
  uint64_t end, now, ns;
  clock_interval_to_deadline (ENUMA_MAINT_HOLD_MS, kMillisecondScale, &end);
  for (unsigned i = 0; (now = mach_absolute_time ()) < end; ++i) {
    __atomic_store_n (&enuma_maint_optical_slot, 1 + i % count, __ATOMIC_RELEASE);
    enuma_maint_request_refresh ();
    absolutetime_to_nanoseconds (end - now, &ns);
    const unsigned left = static_cast<unsigned> ((ns + 999999) / 1000000);
    IOSleep (left < OPT_TICK_MS ? left : static_cast<unsigned> (OPT_TICK_MS));
  }
  __atomic_store_n (&enuma_maint_optical_slot, 0, __ATOMIC_RELEASE);
  enuma_maint_request_refresh ();
}
''')
    # maint-state.h precedes this insertion in the staged NativeUfs unit.
    seam = '''  enuma_maint_visible_window (enuma_bp_scanout_context (), enuma_maint_request_refresh,
                             [](unsigned ms) { IOSleep (ms); });
'''
    return replace(text, seam, '''  unsigned option = 0;
  if (PE_parse_boot_argn ("enuma-gpt-optical", &option, sizeof(option)) && option == 1 &&
      __atomic_load_n (&enuma_maint_state.phase, __ATOMIC_ACQUIRE) == MAINT_COMPLETE) {
    const unsigned length = __atomic_load_n (&enuma_maint_gpt_packet.publishedBytes, __ATOMIC_ACQUIRE);
    if (length && enuma_bp_scanout_context ()) {
      enumaMaintOpticalPause ((length + OPT_PAYLOAD - 1) / OPT_PAYLOAD);
      return;
    }
  }
''' + seam)


def stage_panel(out, panel):
    panel = MEMORY["stage_panel"](out, panel)
    for name in ("optical-wire.h", "optical-panel.inc"):
        shutil.copyfile(HERE / name, out / name)
    refresh = (R13 / "refresh.inc").read_text()
    refresh = '#include "optical-panel.inc"\n' + refresh
    refresh = replace(refresh, '\tstatic int painted;\n', '''\
	static int painted, optical_dirty;
	static unsigned shown;
	static struct enuma_optical_frame optical, previous_optical;
''')
    refresh = replace(refresh, '\t\tpanel_sample(&page);\n', '''\
		panel_sample(&page);
		const unsigned top = PANEL_ROWS * 14 * panel_scale(fb);
		unsigned slot = __atomic_load_n(&enuma_maint_optical_slot, __ATOMIC_ACQUIRE);
		int optical_change = 0;
		struct panel_line receipt[2];
		const unsigned old_slot = optical_dirty ? 0 : shown;
		if ((slot || shown || optical_dirty) && fb->width >= OPT_WIDTH &&
		    fb->height >= top + OPT_HEIGHT) {
			if (slot != old_slot && slot && !enuma_maint_optical_frame(slot, &optical))
				slot = 0;
			optical_change = optical_dirty || slot != shown;
			if (optical_change && slot && !old_slot)
				enuma_optical_receipt(&optical, receipt);
		}
''')
    refresh = replace(refresh, '''			if (!panel_row_changed(fb, y, &page, old))
''', '''			const int optical_row = optical_change && y >= top && y < top + OPT_HEIGHT;
			if (!optical_row && !panel_row_changed(fb, y, &page, old))
''')
    refresh = replace(refresh, '\t\t\tpanel_raster(fb, y, &page, old);\n', '''\
			if (optical_row) {
				optical_dirty = 1;
				enuma_optical_row(fb, y, top, slot, old_slot, &optical, &previous_optical, receipt);
			} else {
				panel_raster(fb, y, &page, old);
			}
''')
    refresh = replace(refresh, '\t\tprevious = page;\n', '''\
		if (optical_change) {
			if (slot)
				previous_optical = optical;
			shown = slot;
			optical_dirty = 0;
		}
		previous = page;
''')
    (out / "refresh.inc").write_text(refresh)
    return panel


def check_owners(link_map, ufs):
    MEMORY["check_owners"](link_map, ufs)
    for sym in ("_enuma_maint_optical_slot", "_enuma_maint_optical_frame"):
        owners = re.findall(r"(?m)^\S+\s+\S+\s+\[\s*(\d+)\]\s+" + sym + r"\s*$", link_map)
        need(owners == [ufs], "optical publisher owner: " + sym)


def check_edges(root, done, refresh, live, symbols, sections, edges):
    MEMORY["check_edges"](root, done, refresh, live, symbols[:6], sections, edges)
    _, request, hold, sleep, _, terminal, loop, frame = symbols
    need(edges(hold, loop) == edges(loop, sleep) == edges(refresh, frame) == 1 and
         edges(loop, request) == 2 and all(edges(s, loop) == 0 for s in (root, done, live, terminal)) and
         all(edges(s, frame) == 0 for s in (root, done, live, terminal, loop)),
         "optical pause/frame ownership edges")
    for sym in (loop, frame):
        need(not re.search(r"\b(?:bl|b)\b[^\n]*<[^>]*(?:hostRead|hostScsi|hostWrite|hostSync|hostSubmit|reset)",
                           sections[sym]), "optical transport edge")


def check_baseline(result):
    previous = json.loads((BASELINE / "result.json").read_text())
    need(previous["hashes"]["boot.img"] == BOOT and result["args"] == previous["args"] + EXTRA_ARGS
         and result["bytes"] == previous["bytes"] and result["members"].keys() == previous["members"].keys()
         and {key for key, sha in result["members"].items() if sha != previous["members"][key]} ==
         {"Payloads/kernel.macho", "unixnu.toml"}, "optical FAT delta from d5ef20f5")
