#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-only presenter-skip r3 repack with post-handoff wait diagnostics."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
DEV = HERE.parents[1]
CORE = DEV.parents[1] / "UniXNU"
XNU_HEADERS = CORE / "out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/xnu-work/osfmk"
ULOCK = XNU_HEADERS.parent / "bsd/kern/sys_ulock.c"
R1 = DEV / "out/bb-kdebug-trace-20261128-r1"
R2 = DEV / "out/bb-kdebug-trace-20261128-r3-presenter-skip"
DISPLAY = DEV / "out/bootprogress-display-events-20261126-r4"
R6_DISPLAY = DEV / "out/bootprogress-full-link-20261125-r6/display"
FONT_DIR = DISPLAY / "reference"
ARGS = [x for x in sys.argv[1:] if not x.startswith("--")]
PASS2 = "--pass2" in sys.argv
OUT = Path(ARGS[0]).resolve() if ARGS else DEV / "out/bootprogress-live-wait-20261129"
EXTRACT = None
EPOCH = 315532800
CORE_PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"
MEMBER = "::/EFI/UniXNU/"
FIXUP = "text-fixup0=backboardd,23bcc,03cd0114,c0035fd6"
FIXUP1 = "text-fixup1=backboardd,8ba08,452f0094,1f2003d5"
TRACE = ("trace=1", "trace_wrap=1", "trace_typefilter=S0x2b8a")
BASE_MEMBERS = {
    "unixnu.toml": "2b163491cf242cfcffc1428d23d4f15d31bb9f1df11a13485f061e6a48c04b07",
    "Payloads/kernel.macho": "bb7f0e0fb46440e440690e378ef722084864fc962433fde0d37947667f337e7b",
    "Payloads/kernel.macho.adt": "1fb896cf756f7cfbd93ac99ddb9ed6ac062ece28697a487708b6bbe3449a7457",
    "Payloads/kernel.macho.trustcache": "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7",
    "Payloads/scratch-data.img": "2cf7601d6668b65d3cb5d9dd72c2cd7d5f10abb739068c7df9942f281d6635e2",
}
PINS = {
    ULOCK: "0882575230601b76769186e9871c003f2d5b8af08b9a64358149e919d2632427",
    R2 / "boot.img": "21f272465f646a6df6023cf83df3539394ace63e9a3d7ed9ee6f22957dbfea02",
    R1 / "commands.json": "94e272d00718cb1604249af8dc47f00a8757ba3a73fedc43abef68140db38d2a",
    R1 / "link.filelist": "3a2cd34792afb6fcf804aab149c95676b79941ece155289ca3e3aa1676658b68",
    R1 / "video_console.c": "81b4fe597a6ac4b1ace16be18e2e3d8934882bdb8aa6578324d25f747c419dc5",
    R1 / "renderer.inc": "4b688510bb15108460ba5c6d7a1a5bdc1d99537ff75657b40569102538766191",
    R1 / "video_console.o": "d8224714246548138fea266659d289129a19a45d33c9825b8628dc9bfb7c2a4e",
    R1 / "prelink.macho": BASE_MEMBERS["Payloads/kernel.macho"],
    DISPLAY / "NativeLegacyDisplay.cpp": "33d1aa8bc25bd3e8aefcc300eafff1def6bbae7a5ff4b474a4601b2e0eb47dbf",
    DISPLAY / "EnumaLegacyDisplay.cpp": "bd075b7148a326dc3114a0d526a19016989700755e17ea896e5233cd82de3c13",
    DISPLAY / "display-events.inc": "46cff296d660e41c60484e2fa39f9827a0319c279cedbaf72f28a1d04617dc00",
    DISPLAY / "commands.json": "fec6716b578208446222152ffa99c6cb5cb97ca5d8080f439c5a6c372cd13af9",
    DISPLAY / "libEnumaGopLegacy.a": "1bccae1dff30ef5fdd2bc687489b06fe34eadda81d7b8f8022251fbec435bf75",
    DISPLAY / "EnumaLegacyDisplay.o": "6d7c76cbb08b5573d0aa8123ce02f0dd8a1667597fd1898fa6232b0fc9d7129e",
    FONT_DIR / "Font.h": "7749b211129f6f669f53fd9ee16b8e8dc9464aad41ba1bb6f7ce9b45c4eb2f1d",
}
PANEL = {
    "page.inc": "bcd53cf4e79dd27fd478a510fc66cc2e9c74c7c1a53ebd0fc8bec8c0c5f4ae55",
    "refresh.inc": "86d9f88022ba30eb3c1fe41ce00577d741ff790bacf55f013f65a350d0bd2479",
    "display-events.h": "e8d01c28a9860d27143451cdac8597aad676d33b8c9f32ecc25639670a41851f",
    "display-page.inc": "e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774",
    "open.h": "27d71a1c8a43f2903e43439c003ad631cb32d32dc37d0c93b24b0b90338693c7",
    "proc-events.h": "4fc2f0387b14cc77e13e2b93ba102981db4b132958e8f4002bdcba8ebea855e4",
    "proc-page.inc": "ddf776936a8c013f1d1ecc577c712ce598eaea62e099133d3d5eef6cfe226c6f",
    "run-state-page.inc": "593b76471d5fd9eb472a84f5f1d94dbc8f42f8e2734c55cd2b1e270ad49148e2",
    "run-state-result.h": "1c8a576c661b9b9591e992320e04caab16215a01224b8fc05cf199627bb87212",
    "EnumaAksReport.h": "ebee20a5b57bad111d97146ccb3af2a065880190332948541fae9c454a4c414c",
    "once-report.h": "28eb56d2629e3b51bb4a2c919438c3a27bef1f40227317e090466c12920e0263",
    "panel.inc": "24c5709d0fde261f2717fc538ce406f8eb598c4d67f32237c0a0730d491fb49f",
    "bb-trace.h": "4a66904b428eebe4188254d42d099b24613ec8af5348e99e81a35ed0bb5eca68",
    "panel-bb.inc": "0714b97929d6a1e31008102dc4f4ad75a4b86f1629184b703a0e396b5a5bd69c",
}


def need(ok, text):
    if not ok:
        raise SystemExit("GATE FAILED: " + text)


def sha(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def one(text, old, new):
    need(text.count(old) == 1, "source anchor: " + old[:100])
    return text.replace(old, new)


def helper():
    path = DEV / "candidates/keystore-restore-20261127/build.py"
    need(sha(path) == "a369dca51c72ad38ab55ff66808346a30fabe378411e1820df470fb83504f73f",
         "packaging helper drift")
    spec = importlib.util.spec_from_file_location("enuma_restore", path)
    module = importlib.util.module_from_spec(spec)
    saved = sys.argv
    sys.argv = [str(path), str(OUT)]
    try:
        spec.loader.exec_module(module)
    finally:
        sys.argv = saved
    module.BASE_REPO = CORE
    module.COMMANDS = "commands-pass2.json" if PASS2 else "commands.json"
    module.records = {}

    def noninteractive_run(tag, argv, cwd=None, env=None):
        argv = [str(arg) for arg in argv]
        directory = str(cwd or OUT)
        log = OUT / (tag + ("-pass2" if PASS2 else "") + ".log")
        timeout = (120 if Path(argv[0]).name in ("mcopy", "mdir") else
                    30 if tag in ("test-live", "test-live-copy", "test-wait-chain",
                                  "test-live-trace") else None)
        try:
            proc = subprocess.run(argv, cwd=directory, env=env or os.environ,
                                  stdin=subprocess.DEVNULL, start_new_session=True,
                                  capture_output=True, text=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            log.write_text(f"timed out after {timeout}s; no controlling terminal\n")
            module.records[tag] = {"argv": argv, "cwd": directory, "exit": "timeout"}
            (OUT / module.COMMANDS).write_text(json.dumps(module.records, indent=2) + "\n")
            raise SystemExit(f"GATE FAILED: {tag} timed out after {timeout}s")
        log.write_text(proc.stdout + proc.stderr)
        module.records[tag] = {"argv": argv, "cwd": directory, "exit": proc.returncode}
        (OUT / module.COMMANDS).write_text(json.dumps(module.records, indent=2) + "\n")
        need(proc.returncode == 0,
             f"{tag} exit {proc.returncode}: {proc.stdout[-800:]!r} {proc.stderr[-800:]!r}")
        return proc.stdout

    module.run = noninteractive_run
    return module


def stage():
    for path, expected in PINS.items():
        need(sha(path) == expected, "input drift: " + str(path))
    for name, expected in PANEL.items():
        need(sha(R1 / name) == expected, "panel input drift: " + name)
        shutil.copyfile(R1 / name, OUT / name)
    shutil.copyfile(DISPLAY / "display-events.inc", OUT / "display-events.inc")
    for name in ("live-banner.inc", "live-gate.h", "live-copy.h", "live-raster.h",
                 "boot-panel.h", "wait-probe.inc", "wait-chain.h", "live-provider.h",
                 "wait-owner.h", "wait-owner.inc"):
        shutil.copyfile(HERE / name, OUT / name)
    (OUT / "sys_ulock.c").write_bytes(ULOCK.read_bytes() + b'\n#include "wait-owner.inc"\n')
    spec = importlib.util.spec_from_file_location("trace_stage", HERE / "trace-stage.py")
    trace = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(trace)
    trace.stage(DEV, OUT, need, one)

    source = (R1 / "renderer.inc").read_text()
    source = one(source, "extern void enuma_bp_panic(void);\n",
                 "static void enuma_live_panic(void);\nextern void enuma_bp_panic(void);\n")
    source = one(source, "\tbp_panic(&enuma_bp_gate);\n",
                 "\tenuma_live_panic();\n\tbp_panic(&enuma_bp_gate);\n")
    source = one(source, '#include "sample.inc"\n#include "refresh.inc"\n',
                  '#include "live-banner.inc"\n#include "refresh.inc"\n')
    source = one(source, "\tthread_call_setup_with_options(&enuma_bp_call, enuma_bp_refresh, NULL,\n",
                 "\tenuma_live_setup();\n\tthread_call_setup_with_options(&enuma_bp_call, enuma_bp_refresh, NULL,\n")
    (OUT / "renderer.inc").write_text(source)

    source = (R1 / "video_console.c").read_text()
    before = "extern bool enuma_bp_gui_take(const PE_Video *);\n"
    insertion = """bool enuma_live_mapping_valid(const PE_Video *);
bool
enuma_live_mapping_valid(const PE_Video *video)
{
\tuint32_t state = __atomic_load_n(&enuma_bp_gate.state, __ATOMIC_ACQUIRE);
\treturn video && (state & BP_GUI) && !(state & BP_PANIC) &&
\t    enuma_bp_map.base == (volatile unsigned char *)(uintptr_t)vinfo.v_baseaddr &&
\t    enuma_bp_map.width == vinfo.v_width && enuma_bp_map.height == vinfo.v_height &&
\t    enuma_bp_map.stride == vinfo.v_rowbytes && vinfo.v_depth == 32 &&
\t    vinfo.v_physaddr == video->v_baseAddr && vinfo.v_width == video->v_width &&
\t    vinfo.v_height == video->v_height && vinfo.v_rowbytes == video->v_rowBytes &&
\t    video->v_depth == 32 && !video->v_rotate;
}

"""
    (OUT / "video_console.c").write_text(one(source, before, insertion + before))

    source = (DISPLAY / "NativeLegacyDisplay.cpp").read_text()
    source = one(source, "#include <pexpert/pexpert.h>\n",
                 '#include <pexpert/pexpert.h>\n#include "live-copy.h"\n#include "live-provider.h"\n')
    source = one(source, "    IOMemoryMap *bootMapping=nullptr;",
                 "    IOMemoryMap *bootMapping=nullptr;\n    IOWorkLoop *liveLoop=nullptr;")
    source = one(source, "    void free() override {stopVsync();",
                 """    IOPlatformDevice *makeLiveNub() {
        // The family creates this loop in init, before we expose the nub.
        IOWorkLoop *loop=getWorkLoop();
        if(!loop || liveLoop)return nullptr;
        EnumaLiveNub *nub=new EnumaLiveNub;
        if(!nub)return nullptr;
        loop->retain();
        liveLoop=loop;
        nub->bind(*loop);
        return nub;
    }
    void free() override {enuma_live_close();stopVsync();""")
    source = one(source, "OSSafeReleaseNULL(bootMapping);IOMobileFramebufferLegacy::free();",
                 "OSSafeReleaseNULL(bootMapping);OSSafeReleaseNULL(liveLoop);IOMobileFramebufferLegacy::free();")
    source = one(source, "    void stop(IOService *provider) override {\n",
                  "    void stop(IOService *provider) override {\n"
                  "        enuma_live_close();\n"
                  "        if(!enuma_bp_scanout_context() || !liveLoop ||\n"
                  "           provider->getWorkLoop()!=liveLoop || !liveLoop->inGate())\n"
                  '            panic("enuma live: stop outside bound provider/family gate");\n'
                  "        enuma_live_drain();\n")
    source = one(source, "    void kickSwapQueue() override {\n        armVsync();\n",
                 """    void kickSwapQueue() override {
        if(!enuma_bp_scanout_context())return;
        EnumaLiveReference<NativeLegacyDisplay> self(*this);
        IOWorkLoop *loop=liveLoop;
        if(!loop)return;
        if(loop->inGate()){kickGated();return;}
        EnumaLiveReference<IOWorkLoop> workloop(*loop);
        auto action=[](OSObject *obj,void *,void *,void *,void *)->IOReturn {
            static_cast<NativeLegacyDisplay *>(obj)->kickGated();
            return kIOReturnSuccess;
        };
        loop->runAction(action,this);
    }
    __attribute__((noinline)) void kickGated() {
        if(getWorkLoop()!=liveLoop)return;
        if(kicking){rekick=true;return;}
        EnumaLiveOperation operation;
        if(!operation)return;
        kicking=true;
        armVsync();
""")
    source = one(source, "        if(kicking){rekick=true;return;}\n        kicking=true;",
                 "")
    source = one(source, "    bool startHardware() override {\n        unsigned enabled=0;\n",
                 """    bool startHardware() override {
        if(!enuma_bp_scanout_context())return false;
        EnumaLiveReference<NativeLegacyDisplay> self(*this);
        IOWorkLoop *loop=liveLoop;
        if(!loop)return false;
        if(loop->inGate())return startHardwareGated();
        EnumaLiveReference<IOWorkLoop> workloop(*loop);
        auto action=[](OSObject *obj,void *,void *,void *,void *)->IOReturn {
            return static_cast<NativeLegacyDisplay *>(obj)->startHardwareGated() ?
                kIOReturnSuccess : kIOReturnNotReady;
        };
        return loop->runAction(action,this)==kIOReturnSuccess;
    }
    __attribute__((noinline)) bool startHardwareGated() {
        if(getWorkLoop()!=liveLoop)return false;
        EnumaLiveOperation operation;
        if(!operation)return false;
        unsigned enabled=0;
""")
    source = one(source,
                 "                OSSafeReleaseNULL(bootMapping);bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;\n"
                 "                valid=native_legacy_gop_mapping_observed(this,bootMapping,width,height);",
                  "                if(!enuma_live_update_begin()){OSSafeReleaseNULL(mapping);return false;}\n"
                  "                if(!enuma_live_update_can_commit()){enuma_live_update_end();OSSafeReleaseNULL(mapping);return false;}\n"
                 "                IOMemoryMap *previous=bootMapping;\n"
                 "                if(previous)enuma_live_update_replaced();\n"
                 "                bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;\n"
                 "                IOMemoryMap *installed=bootMapping;installed->retain();\n"
                 "                enuma_live_update_end();OSSafeReleaseNULL(previous);\n"
                 "                valid=native_legacy_gop_mapping_observed(this,installed,width,height);\n"
                 "                installed->release();")
    start = source.index("    __attribute__((noinline)) void kickOnce() {\n")
    end = source.index("    // The GPU client reported", start)
    kick = source[start:end]
    need(kick.count("bootMapping") == 21, "kick mapping references")
    kick = kick.replace("bootMapping", "scanoutMapping")
    kick = one(kick,
               "        if(enabled!=1 || !logicalPM || !scanoutMapping || !primary){stat(3);return;}\n",
               "        if(enabled!=1 || !logicalPM || !primary){stat(3);return;}\n"
               "        EnumaLiveCopy liveCopy(bootMapping);\n"
               "        IOMemoryMap *const scanoutMapping=liveCopy.get();\n"
               "        if(!scanoutMapping){stat(3);return;}\n")
    source = source[:start] + kick + source[end:]
    source = one(source,
                 "            if(!native_legacy_prepare_scanout(&blank)) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n",
                 "            if(!native_legacy_prepare_scanout(&blank)) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
                 "            if(!liveCopy.begin(&blank)) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n")
    source = one(source,
                 "                scanoutMapping->getLength(),blank.v_rowBytes,bw,bh,0xff000000U)) {\n"
                 "                native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n",
                 "                scanoutMapping->getLength(),blank.v_rowBytes,bw,bh,0xff000000U)) {\n"
                 "                liveCopy.cancel();native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n")
    source = one(source, '            __asm__ volatile("dsb sy" ::: "memory");\n            shadowValid=false;',
                 '            __asm__ volatile("dsb sy" ::: "memory");\n'
                 "            liveCopy.complete();\n            shadowValid=false;")
    source = one(source,
                 "            if(!native_legacy_prepare_scanout(&video)) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n",
                 "            if(!native_legacy_prepare_scanout(&video)) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
                 "            if(!liveCopy.begin(&video)) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n")
    source = one(source,
                 '            __asm__ volatile("dsb sy" ::: "memory");\n'
                 "            {uint64_t copyEnd;",
                 '            __asm__ volatile("dsb sy" ::: "memory");\n'
                 "            liveCopy.complete();\n            {uint64_t copyEnd;")
    anchor = """        if(!native_legacy_prepare_scanout(&video)) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
        }
"""
    source = one(source, anchor, anchor +
                 "        if(!liveCopy.begin(&video)) {\n"
                 "            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;\n"
                 "        }\n")
    source = one(source,
                 "                source->getLength(),sourceStride,width,height)) {\n"
                 "                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n"
                 "            }\n            stored=length;",
                 "                source->getLength(),sourceStride,width,height)) {\n"
                 "                liveCopy.cancel();OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n"
                 "            }\n            stored=length;")
    source = one(source,
                 '        __asm__ volatile("dsb sy" ::: "memory");\n'
                 "        {uint64_t copyEnd;",
                 '        __asm__ volatile("dsb sy" ::: "memory");\n'
                 "        liveCopy.complete();\n        {uint64_t copyEnd;")
    (OUT / "NativeLegacyDisplay.cpp").write_text(source)

    source = (OUT / "NativeLegacyDisplay.cpp").read_text()
    source += """
extern "C" IOPlatformDevice *enuma_live_make_nub(IOService *display)
{
    return static_cast<NativeLegacyDisplay *>(display)->makeLiveNub();
}
"""
    (OUT / "NativeLegacyDisplay.cpp").write_text(source)
    source = (DISPLAY / "EnumaLegacyDisplay.cpp").read_text()
    source = one(source, "IOService *native_legacy_display_allocate(void);",
                 "IOPlatformDevice *enuma_live_make_nub(IOService *);\n"
                 "IOService *native_legacy_display_allocate(void);")
    source = one(source, "    nub = new IOPlatformDevice;",
                 "    nub = enuma_live_make_nub(displayObject);")
    (OUT / "EnumaLegacyDisplay.cpp").write_text(source)


def replay(base, tag, record, replacements, env, extra=()):
    argv = list(record["argv"])
    for old, new in replacements:
        need(sum(str(old) in arg for arg in argv) == 1, tag + " arg: " + str(old))
        argv = [arg.replace(str(old), str(new)) for arg in argv]
    return base.run(tag, argv + list(map(str, extra)), cwd=record["cwd"], env=env)


def qualify_late():
    # Same Mach-O slot and late-initializer procedure as the existing enuma
    # display-events builder (BSD-2-Clause-Patent).
    sys.path.insert(0, str(CORE / "kits/XnuPrelink"))
    from native_prelink import macho

    def symbols(raw):
        at = next(at for cmd, at, _ in macho(raw)["commands"] if cmd == 2)
        so, count, strings, _ = struct.unpack_from("<4I", raw, at + 8)
        result = []
        for i in range(count):
            pos = so + i * 16
            idx, kind, _, _, value = struct.unpack_from("<IBBHQ", raw, pos)
            result.append((raw[strings + idx:raw.index(b"\0", strings + idx)].decode(),
                           kind, value, pos))
        return result

    raw = (OUT / "NativeLegacyDisplay.o").read_bytes()
    syms = symbols(raw)
    table, = (value for name, _, value, _ in syms if name == "__ZTV19NativeLegacyDisplay")
    section = next(s for g in macho(raw)["segments"] for s in g["sections"]
                   if s["va"] <= table < s["va"] + s["size"])
    at, count = struct.unpack_from("<II", raw, section["command_offset"] + 56)
    relocs = {}
    for i in range(count):
        offset, bits = struct.unpack_from("<II", raw, at + 8 * i)
        if bits >> 27 & 1 and not (bits >> 28) and bits >> 25 & 3 == 3:
            relocs[section["va"] + offset] = syms[bits & 0xffffff][0]
    slots = [relocs.get(table + 16 + 8 * i) for i in range(358)]
    expected = json.loads((R6_DISPLAY / "result.json").read_text())["abi"]["compiled_vtable_symbols"]
    need(slots == expected and table + 16 + 358 * 8 not in relocs, "compiled vtable drift")
    late_path = OUT / "NativeLegacyDisplay.late.o"
    late = bytearray(late_path.read_bytes())
    _, kind, _, pos = next(e for e in symbols(late) if e[0] == "__GLOBAL__sub_I_NativeLegacyDisplay.cpp")
    need(kind & 0x0f == 0x0e, "late initializer symbol")
    late[pos + 4] |= 1
    need(not any(s["name"] == "__mod_init_func" for g in macho(late)["segments"] for s in g["sections"]),
         "late initializer section")
    late_path.write_bytes(late)
    return len(slots)


def compile_link(base, env, extra_flags=(), archives=(), objects=()):
    commands = json.loads((R1 / "commands.json").read_text())
    display = json.loads((DISPLAY / "commands.json").read_text())
    prefix = (f"-ffile-prefix-map={OUT}=.",)
    replay(base, "compile-video_console.o", commands["compile-video_console.o"],
           [(R1 / "video_console.c", OUT / "video_console.c"),
              (R1 / "video_console.o", OUT / "video_console.o")], env, prefix + extra_flags)
    replay(base, "compile-sys_ulock.o", commands["compile-kdebug.o"],
           [(R1 / "kdebug.c", OUT / "sys_ulock.c"), (R1 / "kdebug.o", OUT / "sys_ulock.o")],
           env, prefix)
    replay(base, "compile-NativeLegacyDisplay.o", display["compile-NativeLegacyDisplay.o"],
           [(DISPLAY / "NativeLegacyDisplay.cpp", OUT / "NativeLegacyDisplay.cpp"),
             (DISPLAY / "NativeLegacyDisplay.o", OUT / "NativeLegacyDisplay.o")], env, prefix)
    replay(base, "late", display["late"],
           [(DISPLAY / "NativeLegacyDisplay.o", OUT / "NativeLegacyDisplay.o"),
            (DISPLAY / "NativeLegacyDisplay.late.o", OUT / "NativeLegacyDisplay.late.o")], env)
    slots = qualify_late()
    replay(base, "compile-EnumaLegacyDisplay.o", display["compile-EnumaLegacyDisplay.o"],
           [(DISPLAY / "EnumaLegacyDisplay.cpp", OUT / "EnumaLegacyDisplay.cpp"),
            (DISPLAY / "EnumaLegacyDisplay.o", OUT / "EnumaLegacyDisplay.o")], env, prefix)
    replay(base, "archive", display["archive"],
           [(DISPLAY / "libEnumaGopLegacy.a", OUT / "libEnumaGopLegacy.a"),
            (DISPLAY / "NativeLegacyDisplay.late.o", OUT / "NativeLegacyDisplay.late.o"),
            (DISPLAY / "EnumaLegacyDisplay.o", OUT / "EnumaLegacyDisplay.o")], env)
    for name in ("video_console.o", "sys_ulock.o", "NativeLegacyDisplay.late.o",
                 "EnumaLegacyDisplay.o", "libEnumaGopLegacy.a"):
        os.utime(OUT / name, (EPOCH, EPOCH))
    files = (R1 / "link.filelist").read_text()
    need(files.count(str(R1 / "video_console.o")) == 1, "video filelist entry")
    original_ulock = [path for path in files.splitlines() if path.endswith("/bsd/DEVELOPMENT/sys_ulock.o")]
    need(len(original_ulock) == 1, "ulock filelist entry")
    files = files.replace(str(R1 / "video_console.o"),
          str(OUT / "video_console.o")).replace(original_ulock[0], str(OUT / "sys_ulock.o"))
    for old, new in objects:
        files = one(files, f"{old}\n", f"{new}\n")
    (OUT / "link.filelist").write_text(files)
    replay(base, "link", commands["link"],
           [(R1 / "link.filelist", OUT / "link.filelist"),
            (R1 / "native.macho", OUT / "native.macho"),
            (R1 / "native-link.map", OUT / "native-link.map"),
              (DISPLAY / "libEnumaGopLegacy.a", OUT / "libEnumaGopLegacy.a"), *archives], env,
           ("-Xlinker", "-oso_prefix", "-Xlinker", str(OUT) + "/"))
    replay(base, "prelink", commands["prelink"],
           [(R1 / "native.macho", OUT / "native.macho"),
            (R1 / "prelink.macho", OUT / "prelink.macho")], env)
    for name in ("native.macho", "prelink.macho"):
        need(not base.run("undefined-" + name, ["llvm-nm", "-u", OUT / name], env=env).strip(),
             "undefined symbols: " + name)
        need(os.fsencode(OUT) not in (OUT / name).read_bytes(), "output path in " + name)
    return slots


def members(base, image, label, env):
    names = base.members(image)
    need(len(names) == 5 and len(set(names)) == 5, label + " members")
    result = {}
    for name in names:
        need(name.startswith(MEMBER), "unexpected member")
        short = name[len(MEMBER):]
        path = EXTRACT / (label + "-" + short.replace("/", "_"))
        need(not path.exists(), "extraction target already exists: " + str(path))
        base.run("read-" + label + "-" + short.replace("/", "_"),
                 ["mcopy", "-o", "-i", image, name, path],
                 env={**env, "MTOOLS_SKIP_CHECK": "1"})
        result[short] = sha(path)
    return result


def pack(base, env, config_edit=None):
    ref, header, kernel, start, ramdisk = base.extract_boot(R2 / "boot.img")
    payload = OUT / "payload.img"
    payload.write_bytes(ramdisk)
    overwrite_probe = EXTRACT / "overwrite-probe.toml"
    overwrite_probe.write_text("noninteractive overwrite sentinel\n")
    base.run("test-mcopy-overwrite", ["mcopy", "-o", "-i", payload,
                                     MEMBER + "unixnu.toml", overwrite_probe],
             env={**env, "MTOOLS_SKIP_CHECK": "1"})
    need(sha(overwrite_probe) == BASE_MEMBERS["unixnu.toml"],
         "noninteractive mcopy overwrite")
    before = members(base, payload, "before", env)
    need(before == BASE_MEMBERS, "r3 extracted members")
    staged = OUT / "staged-kernel.macho"
    shutil.copyfile(OUT / "prelink.macho", staged)
    os.utime(staged, (EPOCH, EPOCH))
    base.run("write-kernel", ["mcopy", "-o", "-m", "-i", payload,
                              staged, MEMBER + "Payloads/kernel.macho"],
              env={**env, "MTOOLS_SKIP_CHECK": "1", "TZ": "UTC"})
    expected = {"Payloads/kernel.macho": sha(staged)}
    if config_edit is not None:
        config = OUT / "unixnu.toml"
        config.write_bytes(config_edit((EXTRACT / "before-unixnu.toml").read_bytes()))
        os.utime(config, (EPOCH, EPOCH))
        base.run("write-config", ["mcopy", "-o", "-m", "-i", payload, config,
                                  MEMBER + "unixnu.toml"],
                 env={**env, "MTOOLS_SKIP_CHECK": "1", "TZ": "UTC"})
        expected["unixnu.toml"] = sha(config)
    after = members(base, payload, "after", env)
    changed = sorted(k for k in before if before[k] != after[k])
    need(changed == sorted(expected) and all(after[k] == v for k, v in expected.items()),
         "unexpected r3 member changes")
    config = tomllib.loads((EXTRACT / "after-unixnu.toml").read_text())
    args = next(x for x in config["entry"] if x["id"] == "xnu")["args"].split()
    need(all(args.count(arg) == 1 for arg in (*TRACE, FIXUP, FIXUP1)), "r3 trace/fixup args")

    # Reuse the exact r3 shim+FD+DTB kernel and official mkbootimg settings.
    # This avoids bootimg.build's TemporaryDirectory deletion: no input or
    # pre-existing file is removed by this recipe.
    sys.path.insert(0, str(CORE / "scripts"))
    from unixnu import bootimg
    from unixnu.cli import parser
    from unixnu.config import Context
    uefi = DEV.parent / "uefi-enuma"
    ctx = Context(parser().parse_args([
        "bootimg", "-D", str(DEV / "out/ufs-sm8250-fp-20261124-r65/device"),
        "--out", str(OUT / "work"),
        "--config", str(DEV / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/packaging/local-build.toml"),
        "--local-module", "soc:sm8250=" + str(DEV.parent / "UniXNU-sm8250-common"),
    ]))
    image, _, _, _, _ = bootimg.settings(ctx, uefi)
    kernel_file = OUT / "boot-kernel.bin"
    kernel_file.write_bytes(kernel)
    command = ["python3", uefi / "Resources/Scripts/mkbootimg.py",
               "--kernel", kernel_file, "--ramdisk", payload, "-o", OUT / "boot.img"]
    for key in bootimg.MKBOOTIMG_FLAGS:
        if key in image:
            command += ["--" + key, str(image[key])]
    base.run("bootimg", command, env=env)
    data, new_header, new_kernel, new_start, new_ramdisk = base.extract_boot(OUT / "boot.img")
    need(new_header == header and new_kernel == kernel and new_start == start, "header/shim drift")
    need(new_ramdisk == payload.read_bytes(), "payload readback")
    old_view, new_view = bytearray(ref), bytearray(data)
    for view in (old_view, new_view):
        del view[start:start + header["ramdisk_size"]]
        del view[576:608]
    need(old_view == new_view, "non-ramdisk drift outside image id")
    need(len(data) == len(ref) and len(data) < 201326592, "boot size/budget")
    embedded = OUT / "boot-ramdisk.img"
    embedded.write_bytes(new_ramdisk)
    need(members(base, embedded, "boot", env) == after, "boot member readback")
    return {"boot": {"bytes": len(data), "sha256": sha(OUT / "boot.img"),
                     "remaining": 201326592 - len(data)},
            "kernel_sha256": after["Payloads/kernel.macho"],
            "payload_sha256": sha(payload), "members_before": before,
            "members_after": after, "changed_members": changed,
            "trace_and_fixup_preserved": True, "non_ramdisk_equal_except_header_id": True}


def checks(base, env):
    kernel = OUT / "prelink.macho"
    kick = "__ZN19NativeLegacyDisplay8kickOnceEv"
    begin = "__ZN13EnumaLiveCopy5beginEPK8PE_Video"
    start = "__ZN19NativeLegacyDisplay18startHardwareGatedEv"
    stop = "__ZN19NativeLegacyDisplay4stopEP9IOService"
    free = "__ZN19NativeLegacyDisplay4freeEv"
    result = {}
    for symbol in (kick, begin, start, stop, free, "_enuma_live_refresh", "_enuma_live_close",
                    "_enuma_live_copy_begin", "_enuma_live_copy_done", "_enuma_bp_panic"):
        text = base.run("disasm-" + symbol.lstrip("_"),
                        ["llvm-objdump", "-d", "--disassemble-symbols=" + symbol, kernel], env=env)
        need("<" + symbol + ">:" in text, "missing final symbol: " + symbol)
        result[symbol] = text
    kick_code = result[kick]
    for name, count in (("_native_legacy_prepare_scanout", 3), (begin, 3),
                        ("_enuma_live_pin_begin", 1), ("_enuma_live_pin_end", 1)):
        need(len(re.findall(r"\bbl\s+[^\n]*<" + name + ">", kick_code)) == count,
             "final kick edge: " + name)
    need(len(re.findall(r"\bbl\s+[^\n]*<_enuma_live_copy_begin>", result[begin])) == 1,
         "final begin-to-admission edge")
    need("<_enuma_live_copy_done>" in result[begin], "identity-rejection release edge")
    for symbol, count in (("_enuma_live_update_begin", 1), ("_enuma_live_update_can_commit", 1),
                          ("_enuma_live_update_replaced", 1), ("_enuma_live_update_end", 2)):
        need(len(re.findall(r"\bbl\s+[^\n]*<" + symbol + ">", result[start])) == count,
             "final mapping update edge: " + symbol)
    for symbol in (stop, free):
        need("<_enuma_live_close>" in result[symbol], "final close edge: " + symbol)
    need("<_enuma_live_drain>" in result[stop] and "<_enuma_live_drain>" not in result[free],
         "final stop/free drain split")
    need("dsb" in result["_enuma_live_copy_done"], "final copy store barrier")
    need("<_enuma_live_copy_done>" in kick_code, "copy completion edge")
    need("<_enuma_bb_read>" in result["_enuma_live_refresh"], "live BB reader edge")
    owner = base.run("disasm-enuma_ulock_owner_observe",
                     ["llvm-objdump", "-d", "--disassemble-symbols=_enuma_ulock_owner_observe", kernel],
                     env=env)
    need("<_enuma_ulock_owner_observe>:" in owner and "<_thread_reference>" in owner and
         "<_enuma_ulock_waiter_matches>" in owner,
         "final owner lookup/ref edge")
    return {"kick_prepare_edges": 3, "kick_live_copy_wrapper_edges": 3,
            "wrapper_live_copy_begin_edges": 1, "wrapper_rejection_releases": True,
            "kick_pin_begin_edges": 1, "kick_pin_end_edges": 1,
             "mapping_update_edges": 5, "stop_free_drain_split": True,
            "copy_release_barrier": True,
            "live_copy_completion_present": True, "live_bb_reader_present": True,
             "owner_lookup_reference_present": True, "zero_undefined_native_and_prelink": True}


def stage_trace_test():
    banner = (HERE / "live-banner.inc").read_text()
    probe = (HERE / "wait-probe.inc").read_text()

    def section(source, start, end):
        need(source.count(start) == 1 and source.count(end) == 1, "trace fixture anchors")
        first, last = source.index(start), source.index(end)
        need(first < last, "trace fixture anchor order")
        return source[first:last]

    need(banner.count('"BB seq(last16): %s"') == 1, "independent BB trace field")
    focus = section(banner, "static const char *const enuma_wait_focus[",
                    "static uint64_t enuma_diag_epoch;")
    select = section(probe, "struct enuma_wait_select {", "static void\nwait_get_task(")
    trace = section(banner, "static void\nenuma_live_sample_trace(",
                    "static void\nenuma_live_refresh(")
    (OUT / "test-live-trace-extract.inc").write_text(focus + select + trace)


def build(overlay=None):
    need(subprocess.check_output(["git", "-C", str(CORE), "rev-parse", "HEAD"],
                                 text=True).strip() == CORE_PIN, "UniXNU pin drift")
    stage()
    base = helper()
    env = base.linux_env()
    flags, archives = overlay.stage(base, env) if overlay else ((), ())
    test_env = {**os.environ, "PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}
    base.run("compile-test-live", ["/usr/bin/cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
             "-Wno-unused-function",
             "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-pthread",
             "-I", HERE, "-I", OUT, "-I", FONT_DIR,
             HERE / "test-live.c", "-o", OUT / "test-live"], env=test_env)
    base.run("test-live", [OUT / "test-live"], env=test_env)
    base.run("compile-test-live-copy", ["/usr/bin/c++", "-std=c++17", "-Wall", "-Wextra",
             "-Werror", "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-pthread",
             "-I", HERE, HERE / "test-live-copy.cpp", "-o", OUT / "test-live-copy"], env=test_env)
    base.run("test-live-copy", [OUT / "test-live-copy"], env=test_env)
    base.run("compile-test-wait-chain", ["/usr/bin/cc", "-std=gnu11", "-Wall",
             "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
             "-fno-pie", "-no-pie", "-pthread", "-I", OUT, "-I", XNU_HEADERS,
             HERE / "test-wait-chain.c",
             "-o", OUT / "test-wait-chain"], env=test_env)
    base.run("test-wait-chain", [OUT / "test-wait-chain"], env=test_env)
    stage_trace_test()
    base.run("compile-test-live-trace", ["/usr/bin/cc", "-std=gnu11", "-Wall",
             "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
             "-fno-pie", "-no-pie", "-I", OUT, "-I", XNU_HEADERS,
             HERE / "test-live-trace.c", "-o", OUT / "test-live-trace"], env=test_env)
    base.run("test-live-trace", [OUT / "test-live-trace"], env=test_env)
    slots = compile_link(base, env, flags, archives, overlay.objects if overlay else ())
    result = pack(base, env, overlay.config if overlay else None)
    result["kernel_checks"] = checks(base, env)
    result["compiled_vtable_slots"] = slots
    result["status"] = "self-checked"
    result["device_tested"] = False
    (OUT / "manifest.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


def main():
    global EXTRACT
    need(len(ARGS) <= 1 and all(a == "--pass2" for a in sys.argv[1:]
                                if a.startswith("--")), "arguments")
    need(OUT.parent == (DEV / "out").resolve() and OUT != R1.resolve() and OUT != R2.resolve(),
         "fresh output path")
    if PASS2:
        need((OUT / "pass1.json").is_file(), "pass1 required")
        first = json.loads((OUT / "pass1.json").read_text())
        retained = Path(tempfile.mkdtemp(prefix="pass2-retained-", dir=OUT))
        # XnuPrelink refuses an existing candidate; updating the prior ar
        # archive in place also changes its member table. Preserve both and
        # recreate them at the original paths without deleting either file.
        for name in ("prelink.macho", "libEnumaGopLegacy.a"):
            (OUT / name).rename(retained / name)
    else:
        need(not OUT.exists(), "fresh output required")
        OUT.mkdir()
    (OUT / "tmp").mkdir(exist_ok=True)
    EXTRACT = Path(tempfile.mkdtemp(prefix="pass2-" if PASS2 else "pass1-", dir=OUT / "tmp"))
    second = build()
    if PASS2:
        need(first == second, "same-path rebuild mismatch")
        (OUT / "reproduce.json").write_text(json.dumps(
            {"status": "self-checked", "same_path": True, "identical": True,
             "pass1": first, "pass2": second}, indent=2) + "\n")
        print(json.dumps({"identical": True, "boot": second["boot"]}))
    else:
        (OUT / "pass1.json").write_text(json.dumps(second, indent=2) + "\n")
        print(json.dumps(second, indent=2))


if __name__ == "__main__":
    main()
