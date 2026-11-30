#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
import argparse
from pathlib import Path
import re
import runpy
import shutil

HERE = Path(__file__).resolve().parent
BASE = HERE.parents[3] / "UniXNU"
PANEL = runpy.run_path(str(HERE.parent / "ufs-media-panel-20261130/build.py"))


def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError("evidence source seam: " + old.splitlines()[0])
    prefix = text[:text.index(old) + len(old)]
    directives = list(re.finditer(r"(?m)^#line (\d+)\n", prefix))
    line = (int(directives[-1][1]) + prefix[directives[-1].end():].count("\n")
            if directives else 1 + prefix.count("\n"))
    return text.replace(old, new + f"#line {line}\n", 1)


def extend(source, text):
    headers = source / "headers"
    for name in ("EvidenceCapture.h", "StoreEvidence.inc"):
        shutil.copyfile(HERE / name, headers / name)
    shutil.copyfile(BASE / "drivers/RamBlock/SparseDisk.h", headers / "EvidenceSparseDisk.h")
    target = headers / "MediaProbeTarget.inc"
    target.write_text(replace(target.read_text(), '#include "RootMediaIdentity.h"\n',
        '#include "RootMediaIdentity.h"\nstatic void enumaStoreEvidence (const UfsMediaIdentity &);\n'))
    target.write_text(replace(target.read_text(), '  native_ufs_root_failure = "media ID probe completed; no root";\n',
        '  enumaStoreEvidence (identity);\n  native_ufs_root_failure = "media ID probe completed; no root";\n'))
    layout = headers / "RootLayout.h"
    parser = layout.read_text()
    parser = replace(parser, 'static bool findRootLayout (RootLayout *layout, const char **why)\n',
        '''static bool findRootLayout (RootLayout *layout, const char **why
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
                            , EvidenceCapture *capture = nullptr
#endif
                            )
''')
    for stage, call in (("header", "1, 1"), ("table", "entriesLba, blocks"),
                        ("root", "layout->userdataFirst, 1")):
        old = f'  if (hostRead4k (0, {call}, gScratch) != kIOReturnSuccess) {{\n'
        parser = replace(parser, old, f'''#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  if (evidenceRead (capture, EvidenceRead::{stage}, {call}, gScratch) != kIOReturnSuccess) {{
#else
{old}#endif
''')
    layout.write_text(parser)
    # Insert in reverse source order so #line values refer to the staged input.
    text = replace(text, '  } operations = { this, layout };\n',
        '''#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  } operations = { this, layout, &capture };
#else
  } operations = { this, layout };
#endif
''')
    text = replace(text, '      // Pending geometry is never bound (storeBound=false): no owner-authenticated statement\n',
        '''#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
      enumaNormalEvidence (*capture, *layout, gPendingDevice);
#endif
      // Pending geometry is never bound (storeBound=false): no owner-authenticated statement
''')
    text = replace(text, '    RootLayout *layout;\n    bool prepare (unsigned index) {\n',
        '''    RootLayout *layout;
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
    EvidenceCapture *capture;
#endif
    bool prepare (unsigned index) {
''')
    text = replace(text, '  native_ufs_root_step = 2;\n  RootLayout *layout = static_cast<RootLayout *> (IOMalloc (sizeof (RootLayout)));\n  if (!layout || !findRootLayout (layout, &why)) {\n',
        '''  native_ufs_root_step = 2;
  RootLayout *layout = static_cast<RootLayout *> (IOMalloc (sizeof (RootLayout)));
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  EvidenceCapture capture {};
  if (!layout || !findRootLayout (layout, &why, &capture)) {
#else
  if (!layout || !findRootLayout (layout, &why)) {
#endif
''')
    text = replace(text, 'bool NativeUfs::startRoot (IOService *provider)\n',
        '''#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
#include "StoreEvidence.inc"
#endif
bool NativeUfs::startRoot (IOService *provider)
''')
    text = replace(text, '  bool signedVolumeUuid (char out[37]) const;\n',
        '''  bool signedVolumeUuid (char out[37]) const;
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  void evidencePolicy (uint8_t out[48]) const {
    SHA384_CTX context;
    SHA384_Init (&context);
    SHA384_Update (&context, reinterpret_cast<const void *> (verifiedStorage),
                   VR_HEADER_BYTES + VR_SIGNATURE_BYTES + verified.block_count * 32);
    SHA384_Final (out, &context);
  }
#endif
''')
    text = replace(text, '#include "RootLayout.h"\n', '''#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
#include "EvidenceCapture.h"
#endif
#include "RootLayout.h"
''')
    return replace(text, '#include <IOKit/IOService.h>\n',
        '''#include <IOKit/IOService.h>
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
#if !NATIVE_VERIFIED_BLOCK
#error Store evidence requires VerifiedRoot
#endif
#include <IOKit/IODeviceTreeSupport.h>
#include <machine/machine_routines.h>
#include "EvidenceSparseDisk.h"
#endif
''')


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("out", type=Path)
    parser.add_argument("--pass2", type=Path)
    parser.add_argument("--fixed-panel", action="store_true")
    parser.add_argument("--memory-gpt-bundle", action="store_true")
    parser.add_argument("--optical", action="store_true")
    args = parser.parse_args()
    if args.memory_gpt_bundle and not args.fixed_panel:
        parser.error("--memory-gpt-bundle requires --fixed-panel")
    if args.optical and not args.memory_gpt_bundle:
        parser.error("--optical requires --memory-gpt-bundle")
    if args.fixed_panel:
        source = ("optical.py" if args.optical else
                  "memory-bundle.py" if args.memory_gpt_bundle else "fixed-panel.py")
        maint = runpy.run_path(str(HERE / source))
        PANEL["build"](args.out.resolve(), args.pass2,
                       lambda source, text: maint["stage_ufs"](source, extend(source, text)), maint)
    else:
        PANEL["build"](args.out.resolve(), args.pass2, extend)
