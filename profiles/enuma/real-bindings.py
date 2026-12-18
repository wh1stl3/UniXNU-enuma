#!/usr/bin/env python3
"""Build one real ABI binding group from the generated bootstrap prelink."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tarfile
from types import SimpleNamespace


import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from unixnu_pin import resolve_and_verify_unixnu_base

DEVICE = Path(__file__).resolve().parents[2]
BASE = resolve_and_verify_unixnu_base(DEVICE)
EXTERNAL = DEVICE.parent / "external/enuma-full-ext"
DISPLAY_SOURCE = EXTERNAL / "display-legacy-20261208"
HID_SOURCE = EXTERNAL / "hid-71a40e76"
DONOR = DEVICE / "out/apple-inputs/kernelcache.decompressed"
HID_REVISION = "71a40e76daeae1bb4127546f96ffa7339c7a06ff"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def one(text, before, after):
    require(text.count(before) == 1, "source transform anchor differs: " + before[:80])
    return text.replace(before, after, 1)


def run(tag, argv, cwd, output):
    argv = [str(value) for value in argv]
    result = subprocess.run(argv, cwd=cwd, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    (output / (tag + ".log")).write_text(result.stdout)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines() if "error:" in line.lower()),
                     next(iter(result.stdout.splitlines()), f"exit {result.returncode}"))
        raise ValueError(f"{tag}: {first}; log: {output / (tag + '.log')}")
    return result.stdout


def setup(headers_archive, xnu, prelink, output):
    if prelink is not None:
        require(json.loads(prelink[1].read_text())["candidate_sha256"] == sha(prelink[0]),
                "bootstrap prelink report mismatch")
    output.mkdir()
    core = load("enuma_core", DEVICE / "scripts/enuma-core-node-20261202.py")
    direct = load("enuma_direct", DEVICE / "profiles/enuma/direct-board.py")
    arm = load("enuma_arm", DEVICE / "profiles/enuma/arm-drivers.py")
    merge = load("enuma_merge", DEVICE / "profiles/enuma/merge-filelist.py")
    merge.xnu_inputs(*xnu)
    headers = output / "headers"
    core.unpack_headers(headers_archive, headers)
    with tarfile.open(xnu[0], "r:") as archive:
        record = direct.compile_record(archive, "iokit/DEVELOPMENT/IOPlatformExpert.cpo")
    record = arm.staged_record(direct, record, headers)
    record_path = headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
    record_path.write_text(json.dumps(record) + "\n")
    tree = output / "tree"
    (tree / ".cache").mkdir(parents=True)
    (tree / "build/xnu").mkdir(parents=True)
    (tree / ".cache/xnu-work").symlink_to(headers / "source", target_is_directory=True)
    (tree / ".cache/fakeroot").symlink_to(headers / "fakeroot", target_is_directory=True)
    (tree / "build/xnu/ios-obj").symlink_to(headers / "build/ios-obj", target_is_directory=True)
    os.environ.update(arm.environment(tree, os.environ))
    os.environ.update(PYTHONDONTWRITEBYTECODE="1", GIT_OPTIONAL_LOCKS="0", GIT_NO_LAZY_FETCH="1")
    return headers, tree, record_path, record


def relocation_slots(raw, image, symbols, symbol, count):
    table, = [va for name, _, _, va in symbols if name == symbol]
    section, = [section for segment in image["segments"] for section in segment["sections"]
                if section["va"] <= table < section["va"] + section["size"]]
    start, total = struct.unpack_from("<2I", raw, section["command_offset"] + 56)
    relocations = {}
    for index in range(total):
        offset, bits = struct.unpack_from("<2I", raw, start + index * 8)
        if bits >> 27 & 1 and bits >> 28 == 0 and bits >> 25 & 3 == 3:
            relocations[section["va"] + offset] = symbols[bits & 0xffffff][0]
    slots = [relocations.get(table + 16 + index * 8) for index in range(count)]
    require(all(slots) and table + 16 + count * 8 not in relocations,
            f"invalid {count}-slot table: {symbol}")
    return slots


def late_globalize(path, name, macho):
    raw = bytearray(path.read_bytes())
    image = macho(raw)
    require(not any(section["name"] == "__mod_init_func" for segment in image["segments"]
                    for section in segment["sections"]), "initializer section remains")
    command = next(at for kind, at, _ in image["commands"] if kind == 2)
    table, count, strings, _ = struct.unpack_from("<4I", raw, command + 8)
    positions = []
    for index in range(count):
        at = table + 16 * index
        offset = strings + struct.unpack_from("<I", raw, at)[0]
        if raw[offset:raw.index(b"\0", offset)].decode() == name:
            positions.append(at + 4)
    require(len(positions) == 1 and raw[positions[0]] & 0x0f == 0x0e,
            "late initializer symbol differs")
    raw[positions[0]] |= 1
    path.write_bytes(raw)


def transform_display_sources(native_src, enuma_src):
    """Apply enuma-specific hooks onto upstream GopFramebuffer@85d0873 NativeLegacyDisplay.cpp
    and EnumaLegacyDisplay.cpp without modifying external/ or UniXNU/."""
    native_disp = native_src
    # 1. display-events + live-banner includes and scanout context declarations
    native_disp = one(
        native_disp,
        '#include "NativeLegacyRequest.h"\n',
        '#include "NativeLegacyRequest.h"\n#include "display-events.h"\n',
    )
    native_disp = one(
        native_disp,
        "#include <pexpert/pexpert.h>\n",
        '#include <pexpert/pexpert.h>\n#include "live-copy.h"\n#include "live-provider.h"\n',
    )
    native_disp = one(
        native_disp,
        'extern "C" bool native_legacy_prepare_scanout(void);',
        'extern "C" bool native_legacy_prepare_scanout(const PE_Video *);\n'
        'extern "C" bool enuma_bp_scanout_context(void);',
    )
    native_disp = one(
        native_disp,
        'extern "C" void native_legacy_pm_observed(unsigned,IOReturn,unsigned long);\n',
        'extern "C" void native_legacy_pm_observed(unsigned,IOReturn,unsigned long);\n'
        'extern "C" void native_legacy_blank_display(void);\n'
        'extern "C" void enuma_backlight_set_power(bool on) __attribute__((weak_import));\n'
        'extern "C" void enuma_gpu_dcvs_kick(void) __attribute__((weak_import));\n'
        'extern "C" { volatile uint32_t enuma_frame_dt_ring[256] = {}; volatile uint32_t enuma_frame_dt_idx = 0u; '
        'volatile uint32_t enuma_frame_dt_idle_gaps = 0u; volatile uint64_t enuma_frame_last_ns = 0ULL; '
        'volatile uint64_t enuma_last_frame_miss_ns = 0ULL; }\n'
        'static inline void enuma_record_frame_dt(uint64_t nowAbs) {\n'
        '    uint64_t _fns=0ULL;absolutetime_to_nanoseconds(nowAbs,&_fns);\n'
        '    const uint64_t _prev=enuma_frame_last_ns;enuma_frame_last_ns=_fns;\n'
        '    if(_prev && _fns>_prev){const uint64_t _du=(_fns-_prev)/1000ULL;\n'
        '        if(_du>100000ULL){enuma_frame_dt_idle_gaps=enuma_frame_dt_idle_gaps+1u;}\n'
        '        else if(_du>0ULL){\n'
        '            if(_du>9000ULL){__atomic_store_n(&enuma_last_frame_miss_ns,_fns,__ATOMIC_RELEASE);'
        'if(&enuma_gpu_dcvs_kick)enuma_gpu_dcvs_kick();}\n'
        '            const uint32_t _fi=enuma_frame_dt_idx;enuma_frame_dt_ring[_fi&255u]=uint32_t(_du);'
        '__atomic_store_n(&enuma_frame_dt_idx,_fi+1u,__ATOMIC_RELEASE);}}}\n',
    )
    # 2. Boot-arg compatibility: accept both unprefixed upstream and enuma sheng-* boot-args
    native_disp = one(
        native_disp,
        '    unsigned hz=0;PE_parse_boot_argn("vsync",&hz,sizeof(hz));return hz;\n',
        '    unsigned hz=0;if(!PE_parse_boot_argn("vsync",&hz,sizeof(hz)))PE_parse_boot_argn("sheng-vsync",&hz,sizeof(hz));return hz;\n',
    )
    native_disp = one(
        native_disp,
        '        unsigned locked=0;PE_parse_boot_argn("vsync-fixed",&locked,sizeof(locked));\n',
        '        unsigned locked=0;if(!PE_parse_boot_argn("vsync-fixed",&locked,sizeof(locked)))PE_parse_boot_argn("sheng-vsync-fixed",&locked,sizeof(locked));\n',
    )
    # 3. Member fields: liveLoop (live-banner) + bootBlanked (sleep/backlight blank)
    native_disp = one(
        native_disp,
        "    IOMemoryMap *bootMapping=nullptr;",
        "    IOMemoryMap *bootMapping=nullptr;\n    IOWorkLoop *liveLoop=nullptr;",
    )
    native_disp = one(
        native_disp,
        "    bool directOn=false,directBoot=true;\n",
        "    bool directOn=false,directBoot=true,bootBlanked=false;\n"
        "    // SM8250 DPU 6.0 QSEED3 3.0 dual-VIG hardware scaler (+0xa00 in VIG0/VIG1).\n"
        "    bool dpuScale=false,programmedScale=false;\n"
        "    uint32_t dpuPanelW=0,dpuPanelH=0,scaledW=0,scaledH=0;\n"
        "    static constexpr uint32_t kScaleWords[]={0x00,0x08,0x38,0x100,0x104,0x108,0x110,0x114,0x118,0x120,0x124,0x128,\n"
        "        0xa10,0xa14,0xa18,0xa1c,0xa20,0xa40,0xa44,0xa48,0xa90,0xa94,0xa98,0xa9c,0xa04};\n"
        "    uint32_t bootScaleWords[2][25]={};\n"
        "    uint32_t bootStride[2]={},bootOp[2]={};\n"
        "    static constexpr uint32_t pipeSize(uint32_t w,uint32_t h) {return (h<<16)|w;}\n"
        "    static constexpr uint32_t phaseStep(uint32_t src,uint32_t dst) {return uint32_t((uint64_t(src)<<21)/dst);}\n"
        "    void restoreScale() {\n"
        "        if(!programmedScale)return;\n"
        "        for(unsigned k=0;k<2;++k)for(unsigned j=0;j<25;++j)\n"
        "            mdp[(kVig[k]+kScaleWords[j])/4]=bootScaleWords[k][j];\n"
        "        programmedScale=false;scaledW=0;scaledH=0;\n"
        "    }\n"
        "    void scalePipe(uint32_t vig,uint32_t bootOpVal,uint32_t srcX,uint32_t srcW,uint32_t srcH,uint32_t dstW,uint32_t dstH) {\n"
        "        const uint32_t size=pipeSize(srcW,srcH),out=pipeSize(dstW,dstH);\n"
        "        mdp[(vig+0x08)/4]=srcX;\n"
        "        mdp[(vig+0x00)/4]=size;\n"
        "        mdp[(vig+0x38)/4]=bootOpVal|(1u<<31);\n"
        "        for(uint32_t pe=0x100;pe<=0x120;pe+=0x10) {\n"
        "            mdp[(vig+pe)/4]=0;mdp[(vig+pe+4)/4]=0;mdp[(vig+pe+8)/4]=size;\n"
        "        }\n"
        "        const uint32_t sc=vig+0xa00;\n"
        "        const uint32_t stepX=phaseStep(srcW,dstW),stepY=phaseStep(srcH,dstH);\n"
        "        mdp[(sc+0x10)/4]=stepX;mdp[(sc+0x14)/4]=stepY;\n"
        "        mdp[(sc+0x18)/4]=stepX;mdp[(sc+0x1c)/4]=stepY;\n"
        "        mdp[(sc+0x20)/4]=0x02040204u;\n"
        "        mdp[(sc+0x40)/4]=size;mdp[(sc+0x44)/4]=size;mdp[(sc+0x48)/4]=out;\n"
        "        for(uint32_t phase=0x90;phase<=0x9c;phase+=4)mdp[(sc+phase)/4]=0;\n"
        "        const bool alpha=(mdp[(vig+0x30)/4]&(1u<<8))!=0;\n"
        "        mdp[(sc+0x04)/4]=(1u<<31)|(3u<<16)|(1u<<14)|1u|(alpha?((1u<<29)|(1u<<10)):0);\n"
        "    }\n",
    )
    # 4. SM8250-AC (DPU 6.0) hardware constants & 16 KiB-aligned MDP MMIO mapping
    native_disp = one(
        native_disp,
        "static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018,kBootIova=0xb8000000U,kBootStride=0x2fa0;",
        "static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x1018,kBootIova=0x9c000000U,kBootStride=0x1900;",
    )
    native_disp = one(
        native_disp,
        '        unsigned mode=0;PE_parse_boot_argn("dpu-scanout",&mode,sizeof(mode));\n'
        '        if(mode<2 || !&native_ufs_dpu_map || !&native_ufs_dpu_state || !(native_ufs_dpu_state>>31) || !primary)return;\n'
        '        IODeviceMemory *memory=IODeviceMemory::withRange(0xae01000,0x8f000);\n',
        '        unsigned mode=0;if(!PE_parse_boot_argn("dpu-scanout",&mode,sizeof(mode)))PE_parse_boot_argn("sheng-dpu-scanout",&mode,sizeof(mode));\n'
        '        if(mode<2 || !&native_ufs_dpu_map || !&native_ufs_dpu_state || !(native_ufs_dpu_state>>31) || !primary)return;\n'
        '        IODeviceMemory *memory=IODeviceMemory::withRange(0xae00000,0x90000);\n',
    )
    native_disp = one(
        native_disp,
        "        mdp=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());\n",
        "        mdp=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress()+0x1000u);\n",
    )
    # 5. Clear bootBlanked when snapshotLocked writes into boot FB
    native_disp = one(
        native_disp,
        "            a->ok=true;\n            return kIOReturnSuccess;\n",
        "            d->bootBlanked=false;\n            a->ok=true;\n            return kIOReturnSuccess;\n",
    )
    # 6. Frame dt ring + DCVS kick on BOTH 3-stage pipeline flip sites (flipStagedNow & kickOnce)
    native_disp = one(
        native_disp,
        "        shadowValid=false;pendingSlot=slot;latchRequest=request;transferred=true;\n"
        "        latchStart=mach_absolute_time();armLatchTimer(true);\n",
        "        shadowValid=false;pendingSlot=slot;latchRequest=request;transferred=true;\n"
        "        latchStart=mach_absolute_time();enuma_record_frame_dt(latchStart);armLatchTimer(true);\n",
    )
    native_disp = one(
        native_disp,
        "                shadowValid=false;pendingSlot=slot;latchRequest=request;transferred=true;\n"
        "                latchStart=mach_absolute_time();armLatchTimer(true);\n",
        "                shadowValid=false;pendingSlot=slot;latchRequest=request;transferred=true;\n"
        "                latchStart=mach_absolute_time();enuma_record_frame_dt(latchStart);armLatchTimer(true);\n",
    )
    # 7. blankToBoot + live-banner makeLiveNub / free / stop lifecycle hooks
    native_disp = one(
        native_disp,
        "        directOn=true;\n        __atomic_store_n(&gDirectDisplay,this,__ATOMIC_RELEASE);\n",
        "        for(unsigned k=0;k<2;++k){bootStride[k]=mdp[(kVig[k]+0x24)/4];bootOp[k]=mdp[(kVig[k]+0x38)/4];}\n"
        "        unsigned scaleArg=0;PE_parse_boot_argn(\"dpu-scale\",&scaleArg,sizeof(scaleArg));\n"
        "        if(scaleArg!=0) {\n"
        "            PE_Video pv={};\n"
        "            if(!PE_current_console(&pv) && pv.v_width==1600 && pv.v_height==2560 && pv.v_depth==32 && !pv.v_rotate) {\n"
        "                const uint32_t half=pipeSize(800u,2560u);\n"
        "                const uint32_t s0=mdp[(kVig[0]+0x00)/4],o0=mdp[(kVig[0]+0x0c)/4];\n"
        "                const uint32_t s1=mdp[(kVig[1]+0x00)/4],o1=mdp[(kVig[1]+0x0c)/4];\n"
        "                const uint32_t lm0=mdp[(0x44000+0x04)/4]&0x3fff3fffu,lm1=mdp[(0x45000+0x04)/4]&0x3fff3fffu;\n"
        "                if(s0==half && s1==half && o0==half && o1==half && lm0==half && lm1==half) {\n"
        "                    for(unsigned k=0;k<2;++k)for(unsigned j=0;j<25;++j)\n"
        "                        bootScaleWords[k][j]=mdp[(kVig[k]+kScaleWords[j])/4];\n"
        "                    dpuScale=true;dpuPanelW=1600u;dpuPanelH=2560u;\n"
        "                    printf(\"enuma dpu-scale: QSEED3 armed (panel=1600x2560, half=0x%x)\\n\",half);\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "        directOn=true;\n        __atomic_store_n(&gDirectDisplay,this,__ATOMIC_RELEASE);\n",
    )
    native_disp = one(
        native_disp,
        "    void flip(uint32_t iova,uint32_t stride) {\n"
        "        shownStride=stride;\n"
        "        for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=stride&0xffff;}\n",
        "    void flip(uint32_t iova,uint32_t stride) {\n"
        "        shownStride=stride;\n"
        "        uint32_t cw=0,ch=0;getDisplayDimensions(&cw,&ch);\n"
        "        const bool doScale=(iova!=kBootIova) && dpuScale && cw && ch && !(cw&1u) && (cw!=dpuPanelW || ch!=dpuPanelH);\n"
        "        if(doScale) {\n"
        "            const bool reprogram=!programmedScale || cw!=scaledW || ch!=scaledH;\n"
        "            for(unsigned k=0;k<2;++k) {\n"
        "                const uint32_t vig=kVig[k];\n"
        "                mdp[(vig+0x14)/4]=iova;\n"
        "                mdp[(vig+0x24)/4]=(bootStride[k]&0xffff0000u)|(stride&0xffffu);\n"
        "                if(reprogram)scalePipe(vig,bootOp[k],k?(cw/2u):0u,cw/2u,ch,dpuPanelW/2u,dpuPanelH);\n"
        "            }\n"
        "            programmedScale=true;scaledW=cw;scaledH=ch;\n"
        "        } else {\n"
        "            restoreScale();\n"
        "            for(unsigned k=0;k<2;++k){mdp[(kVig[k]+0x14)/4]=iova;mdp[(kVig[k]+0x24)/4]=(bootStride[k]&0xffff0000u)|(stride&0xffffu);}\n"
        "        }\n",
    )
    native_disp = one(
        native_disp,
        "            PE_Video blank={};\n"
        "            uint32_t bw=0,bh=0;getDisplayDimensions(&bw,&bh);\n"
        "            uint64_t blankLength=(uint64_t)bw*bh*4;\n"
        "            if(PE_current_console(&blank) || blank.v_baseAddr!=bootMapping->getPhysicalAddress() ||\n"
        "               blank.v_width!=bw || blank.v_height!=bh || blank.v_depth!=32 || blank.v_rotate ||\n"
        "               !native_legacy_surface_bounds(bw,bh,blank.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {",
        "            PE_Video blank={};\n"
        "            if(PE_current_console(&blank) || blank.v_baseAddr!=bootMapping->getPhysicalAddress() ||\n"
        "               !blank.v_width || !blank.v_height || blank.v_depth!=32 || blank.v_rotate ||\n"
        "               !native_legacy_surface_bounds((uint32_t)blank.v_width,(uint32_t)blank.v_height,blank.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {\n"
        "                native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;\n"
        "            }\n"
        "            const uint32_t bw=(uint32_t)blank.v_width,bh=(uint32_t)blank.v_height;\n"
        "            const uint64_t blankLength=(uint64_t)bw*bh*4;\n"
        "            if(false) {",
    )
    native_disp = one(
        native_disp,
        "           PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() ||\n"
        "           video.v_width!=width || video.v_height!=height || video.v_depth!=32 || video.v_rotate ||\n"
        "           !native_legacy_surface_bounds(width,height,video.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {",
        "           PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() ||\n"
        "           !video.v_width || !video.v_height || video.v_depth!=32 || video.v_rotate ||\n"
        "           (!dpuScale && (video.v_width!=width || video.v_height!=height)) ||\n"
        "           !native_legacy_surface_bounds((uint32_t)video.v_width,(uint32_t)video.v_height,video.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {",
    )
    native_disp = one(
        native_disp,
        "            installBootDimensions((uint32_t)video.v_width,(uint32_t)video.v_height);\n"
        "            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);\n"
        "            valid=width==video.v_width && height==video.v_height;\n",
        "            uint32_t logicalW=(uint32_t)video.v_width,logicalH=(uint32_t)video.v_height;\n"
        "            uint32_t argW=0,argH=0;\n"
        "            PE_parse_boot_argn(\"fb-logical-w\",&argW,sizeof(argW));\n"
        "            PE_parse_boot_argn(\"fb-logical-h\",&argH,sizeof(argH));\n"
        "            if(argW>0 && argW<=16384 && argH>0 && argH<=16384){logicalW=argW;logicalH=argH;}\n"
        "            installBootDimensions(logicalW,logicalH);\n"
        "            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);\n"
        "            valid=width==logicalW && height==logicalH;\n",
    )
    native_disp = one(
        native_disp,
        "public:\n    // Called by the GPU client's completion (any thread): the swap is finished on the framebuffer's work loop.\n",
        "public:\n"
        "    void blankToBoot() {\n"
        "        if(!bootBlanked && bootMapping) {\n"
        "            PE_Video pv={};\n"
        "            if(!PE_current_console(&pv) && pv.v_width && pv.v_height && native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),pv.v_rowBytes,(uint32_t)pv.v_width,(uint32_t)pv.v_height,0xFF000000U)) {\n"
        '                __asm__ volatile("dsb sy" ::: "memory");\n'
        "                shadowValid=false;bootBlanked=true;\n"
        "            }\n"
        "        }\n"
        "        directToBoot();\n"
        "    }\n"
        "    IOPlatformDevice *makeLiveNub() {\n"
        "        IOWorkLoop *loop=getWorkLoop();\n"
        "        if(!loop || liveLoop)return nullptr;\n"
        "        EnumaLiveNub *nub=new EnumaLiveNub;\n"
        "        if(!nub)return nullptr;\n"
        "        loop->retain();\n"
        "        liveLoop=loop;\n"
        "        nub->bind(*loop);\n"
        "        return nub;\n"
        "    }\n"
        "    // Called by the GPU client's completion (any thread): the swap is finished on the framebuffer's work loop.\n",
    )
    native_disp = one(
        native_disp,
        "    void free() override {stopVsync();",
        "    void free() override {enuma_live_close();stopVsync();",
    )
    native_disp = one(
        native_disp,
        "OSSafeReleaseNULL(bootMapping);IOMobileFramebufferLegacy::free();",
        "OSSafeReleaseNULL(bootMapping);OSSafeReleaseNULL(liveLoop);IOMobileFramebufferLegacy::free();",
    )
    native_disp = one(
        native_disp,
        "    void stop(IOService *provider) override {\n",
        "    void stop(IOService *provider) override {\n"
        "        enuma_live_close();\n"
        "        if(!enuma_bp_scanout_context() || !liveLoop ||\n"
        "           provider->getWorkLoop()!=liveLoop || !liveLoop->inGate())\n"
        '            panic("enuma live: stop outside bound provider/family gate");\n'
        "        enuma_live_drain();\n",
    )
    # 8. setPowerState: enuma_backlight_set_power(ordinal != 0) + sleep blankToBoot / wake kick
    native_disp = one(
        native_disp,
        "        native_legacy_pm_observed(4,status,ordinal);return status;\n",
        "        native_legacy_pm_observed(4,status,ordinal);\n"
        "        if(status==kIOReturnSuccess){\n"
        "            if(IOWorkLoop *loop=getWorkLoop()){\n"
        "                if(ordinal==0){\n"
        "                    loop->runAction([](OSObject *t,void *,void *,void *,void *)->IOReturn{\n"
        "                        auto *s=static_cast<NativeLegacyDisplay *>(t);\n"
        "                        s->disarmFenceWatch();\n"
        "                        if(s->latchTimer)s->latchTimer->cancelTimeout();\n"
        "                        if(s->fenceTimer)s->fenceTimer->cancelTimeout();\n"
        "                        s->latchRequest=nullptr;s->pendingSlot=-1;s->pendingE1={};\n"
        "                        s->vsyncPllAnchor=0;s->latchCoarseWake=false;\n"
        "                        s->clearStaged();\n"
        "                        for(auto &tk:s->takenSwaps)tk={};\n"
        "                        s->scanReturn.reset();\n"
        "                        s->snapshotPin.cancelPendingWork();\n"
        "                        s->fenceFor=nullptr;s->fenceTarget=0;s->fenceSince=0;s->fenceCaptured=false;s->fenceSlow=false;s->traceGpuComplete=false;\n"
        "                        s->gpuRequest=nullptr;s->gpuRetired=false;s->transferred=false;s->timedKickDeferred=false;\n"
        "                        for(unsigned i=0;i<8;++i){s->validated[i]=nullptr;s->validatedAt[i]=0;s->validatedAtMach[i]=0;s->traceRequestIds[i]=0;}\n"
        "                        s->blankToBoot();\n"
        "                        return kIOReturnSuccess;\n"
        "                    },this);\n"
        "                }else{\n"
        "                    loop->runAction([](OSObject *t,void *,void *,void *,void *)->IOReturn{\n"
        "                        auto *s=static_cast<NativeLegacyDisplay *>(t);\n"
        "                        s->transferred=false;s->timedKickDeferred=false;s->armVsync();s->kickSwapQueue();\n"
        "                        return kIOReturnSuccess;\n"
        "                    },this);\n"
        "                }\n"
        "            }\n"
        "            if(&enuma_backlight_set_power)enuma_backlight_set_power(ordinal!=0);\n"
        "        }\n"
        "        return status;\n",
    )
    # 9. live-banner gate on kickSwapQueue / kickOnce / startHardware
    native_disp = one(
        native_disp,
        "    void kickSwapQueue() override {\n"
        "        armVsync();\n"
        "        if(kicking){rekick=true;return;}\n"
        "        kicking=true;\n",
        "    void kickSwapQueue() override {\n"
        "        if(!enuma_bp_scanout_context())return;\n"
        "        EnumaLiveReference<NativeLegacyDisplay> self(*this);\n"
        "        IOWorkLoop *loop=liveLoop;\n"
        "        if(!loop)return;\n"
        "        if(loop->inGate()){kickGated();return;}\n"
        "        EnumaLiveReference<IOWorkLoop> workloop(*loop);\n"
        "        auto action=[](OSObject *obj,void *,void *,void *,void *)->IOReturn {\n"
        "            static_cast<NativeLegacyDisplay *>(obj)->kickGated();\n"
        "            return kIOReturnSuccess;\n"
        "        };\n"
        "        loop->runAction(action,this);\n"
        "    }\n"
        "    __attribute__((noinline)) void kickGated() {\n"
        "        if(getWorkLoop()!=liveLoop)return;\n"
        "        if(kicking){rekick=true;return;}\n"
        "        EnumaLiveOperation operation;\n"
        "        if(!operation)return;\n"
        "        kicking=true;\n"
        "        armVsync();\n",
    )
    # Scope bootMapping -> scanoutMapping + EnumaLiveCopy + prepare_scanout(&blank/&video) inside kickOnce()
    kick_start = native_disp.index("    void kickOnce() {\n")
    kick_end = native_disp.index("    // The GPU client reported", kick_start)
    kick = native_disp[kick_start:kick_end]
    require(kick.count("bootMapping") == 19, f"unexpected kickOnce bootMapping count: {kick.count('bootMapping')}")
    kick = kick.replace("bootMapping", "scanoutMapping")
    kick = one(
        kick,
        "    void kickOnce() {\n",
        "    __attribute__((noinline)) void kickOnce() {\n"
        "        if(!enuma_bp_scanout_context())return;\n",
    )
    kick = one(
        kick,
        "        if(enabled!=1 || !logicalPM || !scanoutMapping || !primary){stat(3);return;}\n",
        "        if(enabled!=1 || !logicalPM || !primary){stat(3);return;}\n"
        "        EnumaLiveCopy liveCopy(bootMapping);\n"
        "        IOMemoryMap *const scanoutMapping=liveCopy.get();\n"
        "        if(!scanoutMapping){stat(3);return;}\n",
    )
    # Blank swap path
    kick = one(
        kick,
        "            if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
        "            directToBoot();\n",
        "            if(!native_legacy_prepare_scanout(&blank)) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
        "            if(!liveCopy.begin(&blank)) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
        "            directToBoot();\n",
    )
    kick = one(
        kick,
        "                scanoutMapping->getLength(),blank.v_rowBytes,bw,bh,0xff000000U)) {\n"
        "                native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n",
        "                scanoutMapping->getLength(),blank.v_rowBytes,bw,bh,0xff000000U)) {\n"
        "                liveCopy.cancel();native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n",
    )
    kick = one(
        kick,
        '            __asm__ volatile("dsb sy" ::: "memory");\n            shadowValid=false;\n',
        '            __asm__ volatile("dsb sy" ::: "memory");\n'
        "            liveCopy.complete();\n            shadowValid=false;\n",
    )
    # Direct scanout / GPU offer prepare_scanout(&video) + liveCopy release
    kick = one(
        kick,
        "        if(!gpuBypass) {\n"
        "            if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
        "        }\n",
        "        if(!gpuBypass) {\n"
        "            if(!native_legacy_prepare_scanout(&video)) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
        "        }\n",
    )
    kick = one(
        kick,
        "                noteScanTaken(request,directSlots[slot].memory);\n"
        "                native_legacy_swap_stage(1);\n",
        "                noteScanTaken(request,directSlots[slot].memory);\n"
        "                if(liveCopy.begin(&video)) liveCopy.complete();\n"
        "                native_legacy_swap_stage(1);\n",
    )
    kick = one(
        kick,
        "        if(nativeFull && !gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height,half?halfOfferFormat():NGP_BGRX8888)) {\n",
        "        if(nativeFull && !gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height,half?halfOfferFormat():NGP_BGRX8888)) {\n"
        "            if(liveCopy.begin(&video)) liveCopy.complete();\n"
        "            bootBlanked=false;\n",
    )
    # Scaled blit (!nativeFull) path
    kick = one(
        kick,
        "        if(!nativeFull) {\n"
        "            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n",
        "        if(!nativeFull) {\n"
        "            if(!native_legacy_prepare_scanout(&video)) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
        "            if(!liveCopy.begin(&video)) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n",
    )
    kick = one(
        kick,
        "            if(!blitted) {\n"
        "                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n",
        "            if(!blitted) {\n"
        "                liveCopy.cancel();OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n",
    )
    kick = one(
        kick,
        '            __asm__ volatile("dsb sy" ::: "memory");\n'
        '            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}\n'
        "            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(half?9:8);obsPath(half?5:4);\n",
        '            __asm__ volatile("dsb sy" ::: "memory");\n'
        "            liveCopy.complete();\n"
        '            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}\n'
        "            bootBlanked=false;shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(half?9:8);obsPath(half?5:4);\n",
    )
    # Half-float CPU copy path
    kick = one(
        kick,
        "        if(half) {\n"
        "            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n",
        "        if(half) {\n"
        "            if(!native_legacy_prepare_scanout(&video)) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n"
        "            if(!liveCopy.begin(&video)) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}\n",
    )
    kick = one(
        kick,
        "                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {\n"
        "                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n",
        "                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {\n"
        "                liveCopy.cancel();OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n",
    )
    kick = one(
        kick,
        '            __asm__ volatile("dsb sy" ::: "memory");\n'
        '            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}\n'
        "            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(9);\n",
        '            __asm__ volatile("dsb sy" ::: "memory");\n'
        "            liveCopy.complete();\n"
        '            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}\n'
        "            bootBlanked=false;shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(9);\n",
    )
    # BGRA / diff CPU copy path
    kick = one(
        kick,
        "        if(!native_legacy_prepare_scanout()) {\n"
        "            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;\n"
        "        }\n",
        "        if(!native_legacy_prepare_scanout(&video)) {\n"
        "            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;\n"
        "        }\n"
        "        if(!liveCopy.begin(&video)) {\n"
        "            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;\n"
        "        }\n",
    )
    kick = one(
        kick,
        "                source->getLength(),sourceStride,width,height)) {\n"
        "                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n"
        "            }\n            stored=length;",
        "                source->getLength(),sourceStride,width,height)) {\n"
        "                liveCopy.cancel();OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n"
        "            }\n            stored=length;",
    )
    kick = one(
        kick,
        '        __asm__ volatile("dsb sy" ::: "memory");\n'
        "        {uint64_t copyEnd;",
        '        __asm__ volatile("dsb sy" ::: "memory");\n'
        "        liveCopy.complete();\n        {uint64_t copyEnd;",
    )
    kick = one(
        kick,
        "        OSSafeReleaseNULL(source);transferred=true;countFormat(8);obsPath(4);\n",
        "        bootBlanked=false;OSSafeReleaseNULL(source);transferred=true;countFormat(8);obsPath(4);\n",
    )
    require("native_legacy_prepare_scanout()" not in kick, "unconverted native_legacy_prepare_scanout() remains in kickOnce")
    native_disp = native_disp[:kick_start] + kick + native_disp[kick_end:]
    # 10. display-events hooks on validateSwap & newUserClient
    native_disp = one(
        native_disp,
        "    bool validateSwap(const OriginalLegacySwapRequest *request) override {\n",
        "    bool validateSwap(const OriginalLegacySwapRequest *request) override {\n"
        "        enuma_bp_display_mark(ENUMA_DISPLAY_VALIDATE_ENTER);\n",
    )
    native_disp = one(
        native_disp,
        "        native_legacy_swap_validation_observed(accepted,reason,request,surface);return accepted;\n",
        "        enuma_bp_display_mark(accepted ? ENUMA_DISPLAY_VALIDATE_ACCEPT : ENUMA_DISPLAY_VALIDATE_REJECT);\n"
        "        native_legacy_swap_validation_observed(accepted,reason,request,surface);return accepted;\n",
    )
    native_disp = one(
        native_disp,
        "    IOReturn newUserClient(task_t task,void *security,UInt32 type,IOUserClient **client) override {\n",
        "    IOReturn newUserClient(task_t task,void *security,UInt32 type,IOUserClient **client) override {\n"
        "        enuma_bp_display_mark(ENUMA_DISPLAY_LEGACY4_ENTER);\n",
    )
    native_disp = one(
        native_disp,
        "        IOReturn status=IOMobileFramebufferLegacy::newUserClient(task,security,type,client);\n",
        "        IOReturn status=IOMobileFramebufferLegacy::newUserClient(task,security,type,client);\n"
        "        enuma_bp_display_mark(status == kIOReturnSuccess ? ENUMA_DISPLAY_PARENT_OK : ENUMA_DISPLAY_PARENT_ERR);\n",
    )
    # 11. live-banner gate on startHardware
    native_disp = one(
        native_disp,
        "    bool startHardware() override {\n        unsigned enabled=0;\n",
        "    bool startHardware() override {\n"
        "        if(!enuma_bp_scanout_context())return false;\n"
        "        EnumaLiveReference<NativeLegacyDisplay> self(*this);\n"
        "        IOWorkLoop *loop=liveLoop;\n"
        "        if(!loop)return false;\n"
        "        if(loop->inGate())return startHardwareGated();\n"
        "        EnumaLiveReference<IOWorkLoop> workloop(*loop);\n"
        "        auto action=[](OSObject *obj,void *,void *,void *,void *)->IOReturn {\n"
        "            return static_cast<NativeLegacyDisplay *>(obj)->startHardwareGated() ?\n"
        "                kIOReturnSuccess : kIOReturnNotReady;\n"
        "        };\n"
        "        return loop->runAction(action,this)==kIOReturnSuccess;\n"
        "    }\n"
        "    __attribute__((noinline)) bool startHardwareGated() {\n"
        "        if(getWorkLoop()!=liveLoop)return false;\n"
        "        EnumaLiveOperation operation;\n"
        "        if(!operation)return false;\n"
        "        unsigned enabled=0;\n",
    )
    native_disp = one(
        native_disp,
        "                OSSafeReleaseNULL(bootMapping);bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;\n"
        "                valid=native_legacy_gop_mapping_observed(this,bootMapping,width,height);",
        "                if(!enuma_live_update_begin()){OSSafeReleaseNULL(mapping);return false;}\n"
        "                if(!enuma_live_update_can_commit()){enuma_live_update_end();OSSafeReleaseNULL(mapping);return false;}\n"
        "                IOMemoryMap *previous=bootMapping;\n"
        "                if(previous)enuma_live_update_replaced();\n"
        "                bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;\n"
        "                IOMemoryMap *installed=bootMapping;installed->retain();\n"
        "                enuma_live_update_end();OSSafeReleaseNULL(previous);\n"
        "                valid=native_legacy_gop_mapping_observed(this,installed,(uint32_t)video.v_width,(uint32_t)video.v_height);\n"
        "                installed->release();",
    )
    # 12. Exported C helpers: native_legacy_blank_display + enuma_live_make_nub
    native_disp = one(
        native_disp,
        "IOService *native_legacy_display_allocate(void) {return new NativeLegacyDisplay;}",
        'extern "C" void native_legacy_blank_display(void) {\n'
        "    NativeLegacyDisplay *d=__atomic_load_n(&gDirectDisplay,__ATOMIC_ACQUIRE);\n"
        "    if(!d)return;\n"
        "    if(IOWorkLoop *loop=d->getWorkLoop()) {\n"
        "        if(loop->inGate()){d->blankToBoot();return;}\n"
        "        loop->runAction([](OSObject *t,void *,void *,void *,void *)->IOReturn {\n"
        "            static_cast<NativeLegacyDisplay *>(t)->blankToBoot();\n"
        "            return kIOReturnSuccess;\n"
        "        },d);\n"
        "    }\n"
        "}\n"
        'extern "C" IOPlatformDevice *enuma_live_make_nub(IOService *display) {\n'
        "    return static_cast<NativeLegacyDisplay *>(display)->makeLiveNub();\n"
        "}\n"
        "IOService *native_legacy_display_allocate(void) {return new NativeLegacyDisplay;}",
    )
    # 13. EnumaLegacyDisplay.cpp: display-events + live-banner + GPU handoff + DPU SMMU
    enuma_disp = enuma_src
    enuma_disp = one(
        enuma_disp,
        "#include <machine/machine_routines.h>\n",
        '#include <machine/machine_routines.h>\n#include "display-events.inc"\n',
    )
    enuma_disp = one(
        enuma_disp,
        "bool native_legacy_prepare_scanout(const PE_Video *v) {\n"
        "    return displayObject && enuma_bp_gui_take(v);\n}\n",
        "bool native_legacy_prepare_scanout(const PE_Video *v) {\n"
        "    enuma_bp_display_mark(ENUMA_DISPLAY_PREPARE_ENTER);\n"
        "    const bool prepared = displayObject && enuma_bp_gui_take(v);\n"
        "    if (!prepared) enuma_bp_display_mark(ENUMA_DISPLAY_PREPARE_FALSE);\n"
        "    return prepared;\n}\n",
    )
    enuma_disp = one(
        enuma_disp,
        "IOService *native_legacy_display_allocate(void);",
        "IOPlatformDevice *enuma_live_make_nub(IOService *);\n"
        "IOService *native_legacy_display_allocate(void);",
    )
    enuma_disp = one(
        enuma_disp,
        "    nub = new IOPlatformDevice;",
        "    nub = enuma_live_make_nub(displayObject);",
    )
    enuma_disp = one(
        enuma_disp,
        'void enuma_legacy_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");',
        'void enuma_legacy_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");\n'
        'void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");\n'
        'IOService *native_gop_presenter_create(void);\n'
        'void native_gop_presenter_set_source(IOService *, IOService *);\n'
        'bool native_gop_gpu_offer(IOService *, void *, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t, uint32_t);\n'
        'void enuma_dpu_smmu_init(void) __attribute__((weak_import));',
    )
    enuma_disp = one(
        enuma_disp,
        "IOService *displayObject, *displayNub;",
        "IOService *displayObject, *displayNub;\nstatic IOService *gpuHandoffPresenter;",
    )
    enuma_disp = one(
        enuma_disp,
        "    enuma_legacy_static_init();\n",
        "    enuma_legacy_static_init();\n    native_gop_presenter_static_init();\n    if (&enuma_dpu_smmu_init) enuma_dpu_smmu_init();\n",
    )
    enuma_disp = one(
        enuma_disp,
        "    displayObject->registerService();\n",
        "    displayObject->registerService();\n"
        "    enuma_bp_display_mark(ENUMA_DISPLAY_REGISTERED);\n"
        "    {\n"
        "        unsigned gpu = 0;\n"
        '        if (PE_parse_boot_argn("sheng-fb-gpu", &gpu, sizeof(gpu)) && gpu == 1) {\n'
        "            IOService *handoff = native_gop_presenter_create();\n"
        "            IOService *home = IOService::getResourceService();\n"
        "            bool handoffAttached = false;\n"
        "            if (handoff && home) native_gop_presenter_set_source(handoff, nub);\n"
        "            if (handoff && home && handoff->init() &&\n"
        "                (handoffAttached = handoff->attach(home)) && handoff->start(home)) {\n"
        "                gpuHandoffPresenter = handoff;\n"
        "            } else {\n"
        "                if (handoffAttached) handoff->detach(home);\n"
        "                OSSafeReleaseNULL(handoff);\n"
        "            }\n"
        "        }\n"
        "    }\n",
    )
    enuma_disp = one(
        enuma_disp,
        "bool native_legacy_gpu_offer(void *, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t, uint32_t) { return false; }",
        "bool native_legacy_gpu_offer(void *display, IOMemoryDescriptor *memory, uint64_t stride, uint32_t width, uint32_t height, uint32_t format) {\n"
        "    return gpuHandoffPresenter && native_gop_gpu_offer(gpuHandoffPresenter, display, memory, stride, width, height, format);\n"
        "}",
    )
    return native_disp, enuma_disp


def build_display(prelink, output, headers, tree, record, diag_level=2):
    wrapper = load("enuma_display_wrapper",
                   DEVICE / "candidates/bootprogress-20261125/build-enuma-gop-legacy.py")
    builder = wrapper.load_builder(DISPLAY_SOURCE, tree, prelink[1], False, output)
    base, live = output / "display-base", output / "display-live"
    base.mkdir()
    (base / "source").mkdir()
    live.mkdir()
    # 1. Qualify IOMobileFramebufferLegacy ABI against the bootstrap prelink
    abi = builder["qualify"](prelink[0])
    known = {
        184: "bool isMainDisplay()", 188: "IOReturn getDotPitch(uint32_t *)",
        213: "IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)",
        249: "void getDisplayDimensions(uint32_t *,uint32_t *)",
        288: "bool startHardware()", 290: "void kickSwapQueue()", 295: "void completeCurrentSwap()",
        296: "bool validateSwap(const OriginalLegacySwapRequest *)",
        301: "bool getRefreshAttributes(uint64_t *,bool)",
        337: "IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)",
        354: "int applyStateRequest(OriginalLegacyStateRequest *,bool)",
    }
    virtuals = []
    for i in range(168, 358):
        if i in known:
            virtuals.append("virtual " + known[i] + (" = 0;" if i in abi["pure"] else ";"))
        else:
            virtuals.append("virtual " + ("__attribute__((noreturn)) " if i in abi["pure"] else "") +
                            "void opaque" + str(i) + "()" + (" = 0;" if i in abi["pure"] else ";"))
    abi_header = (DISPLAY_SOURCE / "package/LegacyABI.in.h").read_text()
    abi_header = one(
        abi_header,
        "    const OriginalLegacySwapRequest *pendingSwapRequest() const {\n"
        "        const OriginalLegacySwapRequest *head;\n"
        "        memcpy(&head, reinterpret_cast<const char *>(this) + 5480, sizeof(head));\n"
        "        return head;\n"
        "    }\n",
        "    const OriginalLegacySwapRequest *pendingSwapRequest() const {\n"
        "        const OriginalLegacySwapRequest *head;\n"
        "        memcpy(&head, reinterpret_cast<const char *>(this) + 5480, sizeof(head));\n"
        "        return head;\n"
        "    }\n"
        "    static const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) {\n"
        "        if (!request) return nullptr;\n"
        "        const OriginalLegacySwapRequest *next = nullptr;\n"
        "        memcpy(&next, reinterpret_cast<const char *>(request) + 2960, sizeof(next));\n"
        "        return next;\n"
        "    }\n",
    )
    abi_header = abi_header.replace("// @VIRTUALS@", "\n".join(virtuals))
    abi_header = abi_header.replace("// @LEAVES@", "#define NATIVE_LEGACY_LEAVES(LEAF) " +
                                    " ".join("LEAF(%d)" % i for i in abi["pure"] if i not in (213, 337)))
    (base / "OriginalLegacyFramebufferABI.h").write_text(abi_header)
    # 2. Copy all upstream GopFramebuffer *.h headers + enuma display-events/live-banner headers into live/
    gop_dir = BASE / "drivers/GopFramebuffer"
    for hdr in gop_dir.glob("*.h"):
        shutil.copyfile(hdr, live / hdr.name)
        shutil.copyfile(hdr, base / "source" / hdr.name)
    ev_dir = DEVICE / "candidates/bootprogress-display-events-20261126"
    for name in ("display-events.h", "display-events.inc"):
        shutil.copyfile(ev_dir / name, live / name)
    lb_dir = DEVICE / "candidates/bootprogress-live-banner-20261128"
    for name in ("live-copy.h", "live-provider.h", "live-gate.h"):
        shutil.copyfile(lb_dir / name, live / name)
    # 3. Apply enuma-only hooks onto upstream NativeLegacyDisplay.cpp & EnumaLegacyDisplay.cpp
    native_src = (gop_dir / "NativeLegacyDisplay.cpp").read_text()
    enuma_src = wrapper.wire_release((DISPLAY_SOURCE / "package/EnumaLegacyDisplay.cpp").read_text())
    native_disp, enuma_disp = transform_display_sources(native_src, enuma_src)
    (live / "NativeLegacyDisplay.cpp").write_text(native_disp)
    (live / "EnumaLegacyDisplay.cpp").write_text(enuma_disp)
    # 4. Compile display translation units
    for unit, source_path in (
        ("NativeLegacyDisplay", live / "NativeLegacyDisplay.cpp"),
        ("EnumaLegacyDisplay", live / "EnumaLegacyDisplay.cpp"),
        ("NativeGOPPresenter", gop_dir / "NativeGOPPresenter.cpp"),
    ):
        args = iter(record["arguments"])
        argv = []
        for arg in args:
            if arg == record["file"]:
                argv.append(source_path)
            elif arg == "-o":
                next(args)
                argv.extend(("-o", live / (unit + ".o")))
            elif arg in ("-MF", "-MT", "-MQ", "-MJ"):
                next(args)
            elif arg not in ("-MD", "-MMD", "-MP"):
                argv.append(arg)
        argv.extend(("-I", live, "-I", base, "-I", base / "source",
                     "-I", gop_dir, "-I", headers / "source/osfmk",
                     f"-DENUMA_DIAG_LEVEL={diag_level}"))
        run("compile-" + unit, argv, record["directory"], output)
    # 5. Verify 358-slot vtable ABI and generate original-bindings.o + display-base/result.json
    raw = (live / "NativeLegacyDisplay.o").read_bytes()
    image, symbols = builder["symbols"](raw)
    slots = relocation_slots(raw, image, [(name, kind, sec, va) for name, va, kind, sec in symbols],
                             "__ZTV19NativeLegacyDisplay", 358)
    bindings = dict(abi["bindings"])
    for i, name in enumerate(slots):
        if "25IOMobileFramebufferLegacy" in name:
            require(i not in abi["pure"], f"abstract original import at slot {i}")
            bindings[name] = abi["methods"][i]
        elif not name.startswith(("__ZN19NativeLegacyDisplay", "__ZNK19NativeLegacyDisplay")):
            require(i < 168 and abi["names"].get(name) == abi["methods"][i],
                    f"native base slot mismatch: {i}")
    unresolved = {name for name, _, kind, _ in symbols if kind == 1 and "25IOMobileFramebufferLegacy" in name}
    require(unresolved == {n for n in bindings if "25IOMobileFramebufferLegacy" in n},
            "all original imports classified")
    assembly = "".join(".globl " + n + "\n.set " + n + ", " + hex(v) + "\n" for n, v in sorted(bindings.items()))
    (base / "original-bindings.S").write_text(assembly)
    run("display-bindings", ["clang", "-target", "arm64-apple-ios17.0", "-c",
                             base / "original-bindings.S", "-o", base / "original-bindings.o"], output, output)
    abi_report = dict(abi)
    del abi_report["names"]
    abi_report["bindings"] = bindings
    abi_report["compiled_vtable_symbols"] = slots
    (base / "result.json").write_text(json.dumps({"status": "self-checked", "abi": abi_report}, indent=2) + "\n")
    # 6. Late-initialize conversion and archive assembly
    late = live / "NativeLegacyDisplay.late.o"
    run("display-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                         live / "NativeLegacyDisplay.o", late], output, output)
    late_globalize(late, "__GLOBAL__sub_I_NativeLegacyDisplay.cpp", builder["macho"])
    gop_late = live / "NativeGOPPresenter.late.o"
    run("gop-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                     live / "NativeGOPPresenter.o", gop_late], output, output)
    late_globalize(gop_late, "__GLOBAL__sub_I_NativeGOPPresenter.cpp", builder["macho"])
    archive = output / "libEnumaGopLegacy.a"
    run("display-archive", ["llvm-ar", "rcsD", archive, late, gop_late, live / "EnumaLegacyDisplay.o",
                            base / "original-bindings.o"], output, output)
    shutil.copyfile(base / "original-bindings.o", output / "display-bindings.o")
    return ("display-base/result.json", "display-live/NativeLegacyDisplay.o",
            "display-live/NativeLegacyDisplay.late.o")


def write_fw_blob_header(fw_path, out_path):
    data = fw_path.read_bytes()
    require(len(data) >= 0x40, f"invalid Novatek firmware blob: {fw_path}")
    lines = ["// Generated at build time from local .cache/firmware/novatek; do not commit.",
             "#pragma once", "#include <stdint.h>",
             f"static const uint8_t g_nvt36523_fw_blob[{len(data)}] = {{"]
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.append("};")
    out_path.write_text("\n".join(lines) + "\n")


def write_a650_fw_blobs_header(adreno_dir, out_path):
    blobs = (
        ("g_a650_gmu_fw", adreno_dir / "a650_gmu.bin"),
        ("g_a650_sqe_fw", adreno_dir / "a650_sqe.fw"),
        ("g_a650_zap_fw", adreno_dir / "a650_zap.elf"),
    )
    lines = ["// Generated at build time from local .cache/firmware/adreno; do not commit.",
             "#pragma once", "#include <stdint.h>"]
    hashes = {}
    for sym, fw_path in blobs:
        data = fw_path.read_bytes()
        require(len(data) >= 0x40, f"invalid Adreno firmware blob: {fw_path}")
        hashes[fw_path.name] = sha(fw_path)
        lines.append(f"static const uint8_t {sym}[{len(data)}] = {{")
        for i in range(0, len(data), 16):
            chunk = data[i:i + 16]
            lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
        lines.append("};")
    out_path.write_text("\n".join(lines) + "\n")
    return hashes


def compile_c(record, src, obj, incdirs, call):
    args = iter(record["arguments"])
    cmd = []
    for arg in args:
        if arg == record["file"]:
            cmd.append(src)
        elif arg == "-o":
            next(args)
            cmd.extend((arg, obj))
        elif arg in ("-MF", "-MQ", "-MT", "-MJ"):
            next(args)
        elif arg == "-xc++":
            cmd.append("-xc")
        elif arg.startswith(("-std=c++", "-fno-rtti", "-fno-exceptions", "-stdlib=", "-fapple-kext")):
            continue
        elif arg not in ("-MD", "-MMD", "-MP") and (not arg.startswith("-W") or arg.startswith("-Wno-")):
            cmd.append(arg)
    cmd.extend(("-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"))
    for inc in incdirs:
        cmd.extend(("-I", inc))
    call(obj.stem, cmd, record["directory"])


def compile_cxx_relaxed(record, src, obj, incdirs, call):
    args = iter(record["arguments"])
    cmd = []
    for arg in args:
        if arg == record["file"]:
            cmd.append(src)
        elif arg == "-o":
            next(args)
            cmd.extend((arg, obj))
        elif arg in ("-MF", "-MQ", "-MT", "-MJ"):
            next(args)
        elif arg == "-Xclang":
            nxt = next(args)
            if not nxt.startswith("-W"):
                cmd.extend((arg, nxt))
        elif arg in ("-MD", "-MMD", "-MP") or arg.startswith("-W"):
            continue
        else:
            cmd.append(arg)
    cmd.append("-w")
    for inc in incdirs:
        cmd.extend(("-I", inc))
    call(obj.stem, cmd, record["directory"])


def build_hid(prelink, output, record):
    hid = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))
    donor = hid["check_donor"](prelink[0], json.loads(prelink[1].read_text()))
    out = output / "hid"
    out.mkdir()
    source = out / "NativeHidInput.cpp"
    hid_src = (HID_SOURCE / "NativeHidInput.cpp").read_text()
    hid_src = one(
        hid_src,
        "    0x75,0x08,0x95,0x06,0x81,0x00,\n"
        "    0x85,0x02,0x05,0x0c,0x09,0x40,0x09,0x30,0x09,0xe9,0x09,0xea,0x15,0x00,0x25,0x01,",
        "    0x75,0x08,0x95,0x06,0x81,0x00,0xc0,\n"
        "    0x05,0x0c,0x09,0x01,0xa1,0x01,0x85,0x02,\n"
        "    0x05,0x0c,0x09,0x40,0x09,0x30,0x09,0xe9,0x09,0xea,0x15,0x00,0x25,0x01,",
    )
    hid_src = one(
        hid_src,
        "self->buttons=static_cast<uint8_t>(uintptr_t(mask)&0xe);",
        "self->buttons=static_cast<uint8_t>(uintptr_t(mask)&0xf);",
    )
    hid_src = one(
        hid_src,
        "static const int32_t kEdgeX=48*65536/3048,kEdgeY=48*65536/2032;",
        "static const int32_t kEdgeX=24*65536/1600,kEdgeY=24*65536/2560;",
    )
    source.write_text(hid_src)
    (out / "OriginalHidDeviceABI.h").write_text(hid["abi_header"]())
    publisher = (DEVICE / "candidates/bootprogress-hid-event-20261126/EnumaHidStandin.cpp").read_text()
    a = "#include <pexpert/pexpert.h>\n"
    b = '    printf("enuma HID stand-in: digitizer properties=%d\\n", ok);\n'
    publisher = one(publisher, a, a + '#include "once-report.h"\n')
    publisher = one(publisher, b, b + "    enuma_once_hid_publish((unsigned int)ok);\n")
    (out / "EnumaHidStandin.cpp").write_text(publisher)
    shutil.copyfile(DEVICE / "candidates/ustack-symbolize-20261128/once-report.h", out / "once-report.h")
    touch_dir = DEVICE / "package/touch"
    geni_dir = BASE / "drivers/QcomGeniSpi"
    fw_path = DEVICE / ".cache/firmware/novatek/novatek_nt36523_k81_fw01.bin"
    write_fw_blob_header(fw_path, out / "nvt36523_fw_blob.h")
    shutil.copyfile(geni_dir / "GeniSpi.h", out / "GeniSpi.h")
    shutil.copyfile(touch_dir / "Nvt36523.h", out / "Nvt36523.h")
    shutil.copyfile(DEVICE / "package/power/EnumaGeniI2c.h", out / "EnumaGeniI2c.h")
    shutil.copyfile(DEVICE / "package/usb/EnumaFrameTrace.h", out / "EnumaFrameTrace.h")
    def call(tag, argv, cwd):
        return run("hid-" + tag, argv, cwd, output)
    obj = out / "NativeHidInput.o"
    hid["compile_cxx"](record, source, obj, out, call)
    hid["compile_cxx"](record, out / "EnumaHidStandin.cpp", out / "EnumaHidStandin.o", out, call)
    hid["compile_cxx"](record, touch_dir / "EnumaTouchDriver.cpp", out / "EnumaTouchDriver.o", out, call)
    hid["compile_cxx"](record, touch_dir / "EnumaButtonsDriver.cpp", out / "EnumaButtonsDriver.o", out, call)
    compile_c(record, touch_dir / "Nvt36523.c", out / "Nvt36523.o", (out,), call)
    compile_c(record, geni_dir / "GeniSpi.c", out / "GeniSpi.o", (out,), call)
    bindings, table, owned = hid["check_object"](obj.read_bytes(), donor)
    asm = out / "original-bindings.S"
    asm.write_text("".join(f".globl {name}\n.set {name}, {value:#x}\n"
                           for name, value in sorted(bindings.items())))
    binding = out / "original-bindings.o"
    call("bindings", [record["arguments"][0], "--target=arm64-apple-ios17.0", "-c", asm, "-o", binding], output)
    late = out / "NativeHidInput.late.o"
    call("late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func", obj, late], output)
    hid["late_init"](late)
    require(hid["check_object"](late.read_bytes(), donor) == (bindings, table, owned),
            "late HID ABI changed")
    run("hid-archive", ["llvm-ar", "rcsD", output / "libShengHidInputStandin.a",
                        late, binding, out / "EnumaHidStandin.o",
                        out / "EnumaTouchDriver.o", out / "EnumaButtonsDriver.o",
                        out / "Nvt36523.o", out / "GeniSpi.o"], output, output)
    shutil.copyfile(binding, output / "hid-bindings.o")
    report = {"source_revision": HID_REVISION, "bindings": {name: hex(value) for name, value in bindings.items()},
              "slots": table, "owned": owned, "first_prelink_sha256": sha(prelink[0]),
              "touch_fw_sha256": sha(fw_path)}
    (out / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    return ("hid/result.json", "hid/NativeHidInput.o", "hid/NativeHidInput.late.o")


def build_gpu(output, record, diag_level=2):
    hid = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))
    out = output / "gpu"
    out.mkdir()
    gpu_dir = DEVICE / "package/gpu"
    sm8250_gpu_dir = DEVICE.parent / "UniXNU-sm8250-common/kits/Sm8250Platform"
    adreno_fw_dir = BASE / "kits/AdrenoFirmware"
    adreno_pm4_dir = BASE / "kits/AdrenoPM4"
    arm_smmu_dir = BASE / "kits/ArmSmmu4K"
    gpu_fw_hashes = write_a650_fw_blobs_header(
        DEVICE / ".cache/firmware/adreno", out / "a650_fw_blobs.h")
    for hdr in ("A650Gmu.h", "A650GmuPower.h", "A650GmuRegions.h"):
        shutil.copyfile(sm8250_gpu_dir / hdr, out / hdr)
    shutil.copyfile(gpu_dir / "EnumaA650HwInit.h", out / "EnumaA650HwInit.h")
    shutil.copyfile(gpu_dir / "EnumaA650Zap.h", out / "EnumaA650Zap.h")
    for hdr in ("AdrenoFirmware.h", "AdrenoHfi.h", "AdrenoHfiStartup.h", "AdrenoHfiVotes.h"):
        shutil.copyfile(adreno_fw_dir / hdr, out / hdr)
    shutil.copyfile(adreno_pm4_dir / "AdrenoPM4.h", out / "AdrenoPM4.h")
    for hdr in arm_smmu_dir.glob("ArmSmmu4K*.h"):
        shutil.copyfile(hdr, out / hdr.name)
    adreno_drv_dir = BASE / "drivers/Adreno740"
    for hdr in list(adreno_drv_dir.glob("*.h")) + list(adreno_drv_dir.glob("*.inc")):
        shutil.copyfile(hdr, out / hdr.name)
    shutil.copyfile(gpu_dir / "NativeAdrenoGpuContext.h", out / "NativeAdrenoGpuContext.h")
    def call(tag, argv, cwd):
        return run("gpu-" + tag, argv, cwd, output)
    hid["compile_cxx"](record, gpu_dir / "EnumaGpuStage1.cpp", out / "EnumaGpuStage1.o", out, call)
    hid["compile_cxx"](record, gpu_dir / "EnumaGpuAccelerator.cpp", out / "EnumaGpuAccelerator.o", out, call)
    gpu_cxx_objs = []
    a6xx_overrides = (
        "NativeAdrenoRing.cpp",
        "NativeAdrenoIrq.cpp",
        "NativeAdrenoCpInit.cpp",
        "NativeAdrenoSmmuContext.cpp",
        "NativeAdrenoGpuContext.cpp",
    )
    adreno_common = (
        "NativeAdrenoPublish.cpp",
        "NativeAdrenoUserClient.cpp",
        "NativeAdrenoVm.cpp",
        "NativeAdrenoSubmit.cpp",
        "NativeAdrenoMemory.cpp",
        "NativeAdrenoPool.cpp",
        "NativeAdrenoSmmuMemory.cpp",
        "NativeAdrenoTimer.cpp",
        "NativeAdrenoSha256.cpp",
        "NativeAdrenoBoard.cpp",
        "NativeAdrenoCpu.cpp",
        "NativeAdrenoClient.cpp",
        "NativeAdrenoPreempt.cpp",
    )
    for name in a6xx_overrides:
        cxx_obj = out / (Path(name).stem + ".o")
        hid["compile_cxx"](record, gpu_dir / name, cxx_obj, out, call)
        gpu_cxx_objs.append(cxx_obj)
    adreno_record = dict(record)
    adreno_flags = [
        "-Dtask_get_gpu_role(t)=0",
        # 21H461 bsd/sys/resource.h defines PRIO_DARWIN_GPU_ALLOW=0x1, PRIO_DARWIN_GPU_DENY=0x2.
        # Keep BACKGROUND/UTILITY distinct from ALLOW (0x1) so foreground tasks are never misclassified.
        "-DPRIO_DARWIN_GPU_DENY=0x2",
        "-DPRIO_DARWIN_GPU_BACKGROUND=0x4",
        "-DPRIO_DARWIN_GPU_UTILITY=0x8",
    ]
    diag_flag = f"-DENUMA_DIAG_LEVEL={diag_level}"
    if diag_flag not in record["arguments"]:
        adreno_flags.append(diag_flag)
    adreno_record["arguments"] = list(record["arguments"]) + adreno_flags
    for name in adreno_common:
        cxx_obj = out / (Path(name).stem + ".o")
        src_path = adreno_drv_dir / name
        if name == "NativeAdrenoMemory.cpp":
            mem_src = src_path.read_text()
            # 1. Pass kernel_task so physically contiguous BOs (sheng-gpu-bo-contig=64) succeed on xnu-10063.
            mem_src = one(
                mem_src,
                "IOBufferMemoryDescriptor *run=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(nullptr,\n",
                "IOBufferMemoryDescriptor *run=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,\n",
            )
            # 2. Clean+invalidate newly allocated WC BOs once at allocation time: xnu-10063 batch WIMG_WCOMB
            #    does not flush dirty CPU zero-fill lines, which otherwise evict over Turnip IBs and hang A650.
            mem_src = one(
                mem_src,
                "    if(!write_combined && !coherent) {\n"
                "        cleaned=true;\n"
                "        for(size_t offset=0;offset<bytes && cleaned;) {\n"
                "            IOByteCount length=0;\n"
                "            const addr64_t physical=descriptor->getPhysicalSegment(offset,&length,kIOMemoryMapperNone);\n"
                "            if(!physical || (physical&4095) || length<4096) {cleaned=false;break;}\n"
                "            if(length>bytes-offset)length=bytes-offset;\n"
                "            length&=~IOByteCount(4095);\n"
                "            if(NativeAdrenoMaintainPhysicalPages(physical,length,NativeAdrenoClean)!=kIOReturnSuccess)cleaned=false;\n"
                "            offset+=length;\n"
                "        }\n"
                "        if(cleaned)NativeAdrenoNotePhase(NativeAdrenoPhaseAllocate,bytes);\n"
                "    }\n",
                "    if(!coherent) {\n"
                "        const NativeAdrenoCacheOperation op=write_combined?NativeAdrenoCleanInvalidate:NativeAdrenoClean;\n"
                "        cleaned=true;\n"
                "        for(size_t offset=0;offset<bytes && cleaned;) {\n"
                "            IOByteCount length=0;\n"
                "            const addr64_t physical=descriptor->getPhysicalSegment(offset,&length,kIOMemoryMapperNone);\n"
                "            if(!physical || (physical&4095) || length<4096) {cleaned=false;break;}\n"
                "            if(length>bytes-offset)length=bytes-offset;\n"
                "            length&=~IOByteCount(4095);\n"
                "            if(NativeAdrenoMaintainPhysicalPages(physical,length,op)!=kIOReturnSuccess)cleaned=false;\n"
                "            offset+=length;\n"
                "        }\n"
                "        if(cleaned)NativeAdrenoNotePhase(NativeAdrenoPhaseAllocate,bytes);\n"
                "    }\n",
            )
            mem_src = one(
                mem_src,
                "        if(status==kIOReturnSuccess && descriptor_ && !write_combined && !coherent && !cleaned) {\n"
                "            status=maintainImported(0,bytes,NativeAdrenoClean);\n"
                "            NativeAdrenoNotePhase(NativeAdrenoPhaseAllocate,bytes);\n"
                "        }\n",
                "        if(status==kIOReturnSuccess && descriptor_ && !coherent && !cleaned) {\n"
                "            status=maintainImported(0,bytes,write_combined?NativeAdrenoCleanInvalidate:NativeAdrenoClean);\n"
                "            NativeAdrenoNotePhase(NativeAdrenoPhaseAllocate,bytes);\n"
                "        }\n",
            )
            src_path = out / name
            src_path.write_text(mem_src)
        elif name == "NativeAdrenoVm.cpp":
            vm_src = src_path.read_text()
            # Skip per-submit reassertWriteCombined walk when hardware IO-coherence (coh=0xf) is verified.
            vm_src = one(
                vm_src,
                "IOReturn NativeAdrenoVm::reassertWriteCombined(uint32_t *reset) const\n"
                "{\n"
                "    if(!reset)return kIOReturnBadArgument;\n"
                "    if(!attached_ || poisoned_)return kIOReturnNotReady;\n",
                "IOReturn NativeAdrenoVm::reassertWriteCombined(uint32_t *reset) const\n"
                "{\n"
                "    if(!reset)return kIOReturnBadArgument;\n"
                "    if(!attached_ || poisoned_)return kIOReturnNotReady;\n"
                "    if(native_adreno_io_coherent)return kIOReturnSuccess;\n",
            )
            src_path = out / name
            src_path.write_text(vm_src)
        elif name == "NativeAdrenoPublish.cpp":
            pub_src = src_path.read_text()
            pub_src = one(
                pub_src,
                '#include "NativeGpuTrace.inc"\n',
                '#include "NativeGpuTrace.inc"\n'
                '#ifndef ENUMA_DIAG_LEVEL\n'
                '#define ENUMA_DIAG_LEVEL 0\n'
                '#endif\n',
            )
            # Gate hot-path BO view diag counters & atomic refcount when ENUMA_DIAG_LEVEL == 0.
            pub_src = one(
                pub_src,
                '    native_adreno_view_diag[0]=native_adreno_view_diag[0]+1;\n'
                '    /* [5]: threads inside this function right now (a thread stuck here, on the gate or in a mapping, shows as a non-zero count that stays). */\n'
                '    struct Inside {Inside() {__atomic_fetch_add(&native_adreno_view_diag[5],1,__ATOMIC_RELAXED);} ~Inside() {__atomic_fetch_sub(&native_adreno_view_diag[5],1,__ATOMIC_RELAXED);}} inside;\n',
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    native_adreno_view_diag[0]=native_adreno_view_diag[0]+1;\n'
                '    /* [5]: threads inside this function right now (a thread stuck here, on the gate or in a mapping, shows as a non-zero count that stays). */\n'
                '    struct Inside {Inside() {__atomic_fetch_add(&native_adreno_view_diag[5],1,__ATOMIC_RELAXED);} ~Inside() {__atomic_fetch_sub(&native_adreno_view_diag[5],1,__ATOMIC_RELAXED);}} inside;\n'
                '#endif\n',
            )
            pub_src = one(
                pub_src,
                '        v->descriptor->retain();*memory=v->descriptor;\n'
                '        *options=kIOMapAnywhere|(OSDynamicCast(NativeAdrenoPoolView,v->descriptor)?kIOMapWriteCombineCache:kIOMapInhibitCache);\n'
                '        native_adreno_view_diag[2]=native_adreno_view_diag[2]+1;\n',
                '        v->descriptor->retain();*memory=v->descriptor;\n'
                '        *options=kIOMapAnywhere|(OSDynamicCast(NativeAdrenoPoolView,v->descriptor)?kIOMapWriteCombineCache:kIOMapInhibitCache);\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        native_adreno_view_diag[2]=native_adreno_view_diag[2]+1;\n'
                '#endif\n',
            )
            pub_src = one(
                pub_src,
                '    IOLockUnlock(g.lock);\n'
                '    return known;\n'
                '}\n'
                '/* Publishes the service once.',
                '    IOLockUnlock(g.lock);\n'
                '    return known;\n'
                '}\n'
                '/* Lock-free GPU ring0 fence query for GopFramebuffer when g.lock is contended. */\n'
                'extern "C" volatile uint32_t *enuma_adreno_ring0_fence_ptr;\n'
                'extern "C" volatile uint32_t enuma_adreno_lf_diag[3] = {0u, 0u, 0u};\n'
                'extern "C" bool native_adreno_ring_done_lockfree(uint32_t done[2], uint32_t *epoch)\n'
                '{\n'
                '    __atomic_fetch_add(&enuma_adreno_lf_diag[0], 1u, __ATOMIC_RELAXED);\n'
                '    if (!done || !epoch || !g.published || !gStatusLine) return false;\n'
                '    volatile uint32_t *fp = __atomic_load_n(&enuma_adreno_ring0_fence_ptr, __ATOMIC_ACQUIRE);\n'
                '    if (!fp) return false;\n'
                '    const uint32_t ep1 = __atomic_load_n(&gStatusLine->recovery_epoch, __ATOMIC_ACQUIRE);\n'
                '    const uint32_t d0  = __atomic_load_n(fp, __ATOMIC_ACQUIRE);\n'
                '    const uint32_t ep2 = __atomic_load_n(&gStatusLine->recovery_epoch, __ATOMIC_ACQUIRE);\n'
                '    if (ep1 != ep2) {\n'
                '        __atomic_fetch_add(&enuma_adreno_lf_diag[2], 1u, __ATOMIC_RELAXED);\n'
                '        return false;\n'
                '    }\n'
                '    done[0] = d0;\n'
                '    done[1] = 0u;\n'
                '    *epoch = ep1;\n'
                '    __atomic_fetch_add(&enuma_adreno_lf_diag[1], 1u, __ATOMIC_RELAXED);\n'
                '    return true;\n'
                '}\n'
                '/* Publishes the service once.',
            )
            # Gate hot-path mach_absolute_time() in lockTimed/unlockTimed/microseconds.
            pub_src = one(
                pub_src,
                'static void lockTimed(uint64_t *clock)\n'
                '{\n'
                '    if(!clock) {IOLockLock(g.lock);return;}\n'
                '    if(!IOLockTryLock(g.lock)) {\n'
                '        const uint64_t began=mach_absolute_time();\n'
                '        IOLockLock(g.lock);\n'
                '        clock[LockWaited]+=mach_absolute_time()-began;\n'
                '    }\n'
                '    clock[LockSince]=mach_absolute_time();\n'
                '}\n'
                'static void unlockTimed(uint64_t *clock)\n'
                '{\n'
                '    const uint64_t now=mach_absolute_time();\n'
                '    IOLockUnlock(g.lock);\n'
                '    if(clock)clock[LockHeld]+=now-clock[LockSince];\n'
                '}\n'
                'static uint32_t microseconds(uint64_t from,uint64_t to)\n'
                '{\n'
                '    uint64_t ns=0;\n'
                '    if(to>from)absolutetime_to_nanoseconds(to-from,&ns);\n'
                '    return uint32_t(ns/1000>UINT32_MAX?UINT32_MAX:ns/1000);\n'
                '}\n',
                'static void lockTimed(uint64_t *clock)\n'
                '{\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    if(!clock) {IOLockLock(g.lock);return;}\n'
                '    if(!IOLockTryLock(g.lock)) {\n'
                '        const uint64_t began=mach_absolute_time();\n'
                '        IOLockLock(g.lock);\n'
                '        clock[LockWaited]+=mach_absolute_time()-began;\n'
                '    }\n'
                '    clock[LockSince]=mach_absolute_time();\n'
                '#else\n'
                '    (void)clock;\n'
                '    IOLockLock(g.lock);\n'
                '#endif\n'
                '}\n'
                'static void unlockTimed(uint64_t *clock)\n'
                '{\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    const uint64_t now=mach_absolute_time();\n'
                '    IOLockUnlock(g.lock);\n'
                '    if(clock)clock[LockHeld]+=now-clock[LockSince];\n'
                '#else\n'
                '    (void)clock;\n'
                '    IOLockUnlock(g.lock);\n'
                '#endif\n'
                '}\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                'static uint32_t microseconds(uint64_t from,uint64_t to)\n'
                '{\n'
                '    uint64_t ns=0;\n'
                '    if(to>from)absolutetime_to_nanoseconds(to-from,&ns);\n'
                '    return uint32_t(ns/1000>UINT32_MAX?UINT32_MAX:ns/1000);\n'
                '}\n'
                '#endif\n',
            )
            # Gate hot-path native_adreno_metal_diag & mach_absolute_time() in runCore & run.
            pub_src = one(
                pub_src,
                '    native_adreno_metal_diag.inflight=method+1;\n'
                '    native_adreno_metal_diag.inflight_since_calls=native_adreno_metal_diag.calls;\n',
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    native_adreno_metal_diag.inflight=method+1;\n'
                '    native_adreno_metal_diag.inflight_since_calls=native_adreno_metal_diag.calls;\n'
                '#endif\n',
            )
            pub_src = one(
                pub_src,
                '        uint64_t began=0,limited=0,made=0,wired=0,prepared=0,locked=0,dispatched=0;\n'
                '        uint32_t spans=0;\n'
                '        bool offered=false,cleaned=false,pooled=false;\n'
                '        if(alloc) {\n'
                '            memcpy(&request,input,sizeof(request));\n'
                '            began=mach_absolute_time();\n'
                '            lockTimed(lockWait);\n'
                '            const uint64_t limit=connection->live_?connection->core_->boLimit():0;\n'
                '            const unsigned bits=connection->live_?connection->core_->outputBits():0;\n'
                '            unlockTimed(lockWait);\n'
                '            limited=mach_absolute_time();\n'
                '            /* Pool pages when the board registered some (zero-filled here), else the VM\'s. */\n'
                '            if(!request.contiguous && request.bytes && !(request.bytes&4095) && request.bytes<=limit)\n'
                '                (void)NativeAdrenoMemory::prepareSystem((size_t)request.bytes,NativeAdrenoUserClient::systemWriteCombined(),&pages,bits,\n'
                '                    NativeAdrenoUserClient::ownedCoherent());\n'
                '            offered=pages.held();pooled=pages.grant!=nullptr;made=pages.made;wired=pages.wired;cleaned=pages.cleaned;\n'
                '            prepared=mach_absolute_time();\n'
                '        }\n'
                '        /* i e38a0b1eb: a BoFree held the lock up to 38 ms, unwiring and freeing a large BO\'s pages; they now go after the lock. */\n'
                '        NativeAdrenoSystemPages freed{};\n'
                '        const bool freeing=method==NativeAdrenoMethodBoFree;\n'
                '        lockTimed(lockWait);\n'
                '        locked=mach_absolute_time();\n'
                '        spans=native_adreno_bo_memory[1];\n'
                '        /* Offered for every BoAlloc, held or not: allocateSystem then knows it runs under the lock and leaves the pool alone. */\n'
                '        if(connection->live_)connection->core_->offerSystemPages(alloc?&pages:nullptr);\n'
                '        if(connection->live_ && freeing)connection->core_->collectFreedPages(&freed);\n'
                '        const bool is_submit=(method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest);\n'
                '        status=connection->live_?connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock):kIOReturnNotReady;\n'
                '        if(method==NativeAdrenoMethodWaitFence && status==kIOReturnBusy && g.retire_in_flight && connection->live_) {\n'
                '            NativeAdrenoAbiWaitFence wf{};\n'
                '            if(input && input_size==sizeof(wf))memcpy(&wf,input,sizeof(wf));\n'
                '            const uint64_t wf_us=wf.timeout_ns/1000;\n'
                '            if(!wf_us) {\n'
                '                status=kIOReturnTimeout;\n'
                '            } else {\n'
                '                uint64_t dl=0;\n'
                '                clock_interval_to_deadline(wf_us>UINT32_MAX?UINT32_MAX:uint32_t(wf_us),NSEC_PER_USEC,&dl);\n'
                '                (void)waitRetireIdleLockedDeadline(dl);\n'
                '                if(!connection->live_)status=kIOReturnNotReady;\n'
                '                else if(g.retire_in_flight && g.submit && g.submit->hasRetiringFenceAtOrBefore(uint32_t(wf.fence)))status=kIOReturnTimeout;\n'
                '                else status=connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock);\n'
                '                if(status==kIOReturnBusy)status=kIOReturnTimeout;\n'
                '            }\n'
                '        } else {\n'
                '            const bool retry_retire_busy=(freeing || is_submit || method==NativeAdrenoMethodCloseQueue);\n'
                '            for(unsigned tries=0;tries<64 && retry_retire_busy && status==kIOReturnBusy && g.retire_in_flight && connection->live_;++tries) {\n'
                '                if(freeing)connection->core_->collectFreedPages(nullptr);\n'
                '                waitRetireIdleLocked();\n'
                '                if(connection->live_) {\n'
                '                    if(freeing)connection->core_->collectFreedPages(&freed);\n'
                '                    status=connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock);\n'
                '                } else status=kIOReturnNotReady;\n'
                '            }\n'
                '        }\n'
                '        if(method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest || method==NativeAdrenoMethodWaitFence)\n'
                '            publishSharedStatus();\n'
                '        if(connection->live_)connection->core_->offerSystemPages(nullptr);\n'
                '        if(connection->live_ && freeing)connection->core_->collectFreedPages(nullptr);\n'
                '        if(method==NativeAdrenoMethodBoMap && !status && connection->live_ && !connection->kernel_)\n'
                '            if(NativeAdrenoClientRecord *record=clientRecord(connection->name_))\n'
                '                if(connection->core_->windowPeak()>>20>record->peak_mib)record->peak_mib=uint32_t(connection->core_->windowPeak()>>20);\n'
                '        spans=native_adreno_bo_memory[1]-spans;\n'
                '        dispatched=mach_absolute_time();\n'
                '        unlockTimed(lockWait);\n'
                '        if((method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest) &&\n'
                '           !status && !connection->kernel_ && !isRenderServer(connection->name_,sizeof(connection->name_)) &&\n'
                '           &sheng_sched_note_gpu_client_thread)\n'
                '            sheng_sched_note_gpu_client_thread();\n'
                '        const bool taken=offered && !pages.held();\n'
                '        NativeAdrenoMemory::discardSystem(&pages);\n'
                '        if(freed.held()) {native_adreno_freed_outside=native_adreno_freed_outside+1;NativeAdrenoMemory::discardSystem(&freed);}\n'
                '        if(alloc && request.bytes>=(UINT64_C(256)<<10))\n'
                '            if(void (*hook)(const NativeAdrenoBoTrace *)=native_adreno_bo_hook) {\n'
                '                NativeAdrenoBoTrace trace{};\n'
                '                trace.entered=began;trace.kib=uint32_t(request.bytes>>10);\n'
                '                trace.flags=(NativeAdrenoUserClient::systemWriteCombined()?1u:0u)|(taken?2u:0u)|(cleaned?4u:0u)|(offered?8u:0u)|(pooled?16u:0u);\n'
                '                trace.limit_us=microseconds(began,limited);\n'
                '                trace.create_us=microseconds(limited,offered?made:prepared);\n'
                '                trace.wire_us=offered?microseconds(made,wired):0;\n'
                '                trace.clean_us=offered?microseconds(wired,prepared):0;\n'
                '                trace.lock_us=microseconds(prepared,locked);trace.dispatch_us=microseconds(locked,dispatched);\n'
                '                trace.discard_us=microseconds(dispatched,mach_absolute_time());trace.spans=spans;trace.status=int32_t(status);\n'
                '                hook(&trace);\n'
                '            }\n'
                '    }\n'
                '    native_adreno_metal_diag.inflight=0;\n'
                '    native_adreno_metal_diag.calls=native_adreno_metal_diag.calls+1;\n'
                '    native_adreno_metal_diag.last_selector=method;\n'
                '    native_adreno_metal_diag.last_status=uint32_t(status);\n'
                '    return status;\n'
                '}\n'
                'IOReturn AGXDeviceUserClient::run(uint32_t method,const void *input,size_t input_size,void *output,size_t output_size)\n'
                '{\n'
                '    uint64_t lockClock[LockClockWords]={};\n'
                '    const uint64_t entered=mach_absolute_time();\n'
                '    const IOReturn status=runTimed(method,input,input_size,output,output_size,lockClock);\n'
                '    if(NativeAdrenoCallRec *ring=native_adreno_call_ring) {\n'
                '        const uint32_t held=microseconds(0,lockClock[LockHeld])/16;\n'
                '        const uint32_t n=__atomic_fetch_add(&native_adreno_call_count,1,__ATOMIC_RELAXED);\n'
                '        NativeAdrenoCallRec &r=ring[n&262143];\n'
                '        r.entered=entered;r.us=microseconds(entered,mach_absolute_time());r.lock_us=microseconds(0,lockClock[LockWaited]);\n'
                '        r.method=uint16_t(method);r.held16=uint16_t(held>0xffff?0xffff:held);r.pid=proc_selfpid();\n'
                '        r.status=uint32_t(status);\n'
                '        r.kib=method==NativeAdrenoMethodBoAlloc && input && input_size==sizeof(NativeAdrenoAbiBoAlloc)?\n'
                '            uint32_t(static_cast<const NativeAdrenoAbiBoAlloc *>(input)->bytes>>10):0;\n'
                '    }\n'
                '    return status;\n'
                '}\n',
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        uint64_t began=0,limited=0,made=0,wired=0,prepared=0,locked=0,dispatched=0;\n'
                '        uint32_t spans=0;\n'
                '        bool offered=false,cleaned=false,pooled=false;\n'
                '#endif\n'
                '        if(alloc) {\n'
                '            memcpy(&request,input,sizeof(request));\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '            began=mach_absolute_time();\n'
                '#endif\n'
                '            lockTimed(lockWait);\n'
                '            const uint64_t limit=connection->live_?connection->core_->boLimit():0;\n'
                '            const unsigned bits=connection->live_?connection->core_->outputBits():0;\n'
                '            unlockTimed(lockWait);\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '            limited=mach_absolute_time();\n'
                '#endif\n'
                '            /* Pool pages when the board registered some (zero-filled here), else the VM\'s. */\n'
                '            if(!request.contiguous && request.bytes && !(request.bytes&4095) && request.bytes<=limit)\n'
                '                (void)NativeAdrenoMemory::prepareSystem((size_t)request.bytes,NativeAdrenoUserClient::systemWriteCombined(),&pages,bits,\n'
                '                    NativeAdrenoUserClient::ownedCoherent());\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '            offered=pages.held();pooled=pages.grant!=nullptr;made=pages.made;wired=pages.wired;cleaned=pages.cleaned;\n'
                '            prepared=mach_absolute_time();\n'
                '#endif\n'
                '        }\n'
                '        /* i e38a0b1eb: a BoFree held the lock up to 38 ms, unwiring and freeing a large BO\'s pages; they now go after the lock. */\n'
                '        NativeAdrenoSystemPages freed{};\n'
                '        const bool freeing=method==NativeAdrenoMethodBoFree;\n'
                '        lockTimed(lockWait);\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        locked=mach_absolute_time();\n'
                '        spans=native_adreno_bo_memory[1];\n'
                '#endif\n'
                '        /* Offered for every BoAlloc, held or not: allocateSystem then knows it runs under the lock and leaves the pool alone. */\n'
                '        if(connection->live_)connection->core_->offerSystemPages(alloc?&pages:nullptr);\n'
                '        if(connection->live_ && freeing)connection->core_->collectFreedPages(&freed);\n'
                '        const bool is_submit=(method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest);\n'
                '        status=connection->live_?connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock):kIOReturnNotReady;\n'
                '        if(method==NativeAdrenoMethodWaitFence && status==kIOReturnBusy && g.retire_in_flight && connection->live_) {\n'
                '            NativeAdrenoAbiWaitFence wf{};\n'
                '            if(input && input_size==sizeof(wf))memcpy(&wf,input,sizeof(wf));\n'
                '            const uint64_t wf_us=wf.timeout_ns/1000;\n'
                '            if(!wf_us) {\n'
                '                status=kIOReturnTimeout;\n'
                '            } else {\n'
                '                uint64_t dl=0;\n'
                '                clock_interval_to_deadline(wf_us>UINT32_MAX?UINT32_MAX:uint32_t(wf_us),NSEC_PER_USEC,&dl);\n'
                '                (void)waitRetireIdleLockedDeadline(dl);\n'
                '                if(!connection->live_)status=kIOReturnNotReady;\n'
                '                else if(g.retire_in_flight && g.submit && g.submit->hasRetiringFenceAtOrBefore(uint32_t(wf.fence)))status=kIOReturnTimeout;\n'
                '                else status=connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock);\n'
                '                if(status==kIOReturnBusy)status=kIOReturnTimeout;\n'
                '            }\n'
                '        } else {\n'
                '            const bool retry_retire_busy=(freeing || is_submit || method==NativeAdrenoMethodCloseQueue);\n'
                '            for(unsigned tries=0;tries<64 && retry_retire_busy && status==kIOReturnBusy && g.retire_in_flight && connection->live_;++tries) {\n'
                '                if(freeing)connection->core_->collectFreedPages(nullptr);\n'
                '                waitRetireIdleLocked();\n'
                '                if(connection->live_) {\n'
                '                    if(freeing)connection->core_->collectFreedPages(&freed);\n'
                '                    status=connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock);\n'
                '                } else status=kIOReturnNotReady;\n'
                '            }\n'
                '        }\n'
                '        if(method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest || method==NativeAdrenoMethodWaitFence)\n'
                '            publishSharedStatus();\n'
                '        if(connection->live_)connection->core_->offerSystemPages(nullptr);\n'
                '        if(connection->live_ && freeing)connection->core_->collectFreedPages(nullptr);\n'
                '        if(method==NativeAdrenoMethodBoMap && !status && connection->live_ && !connection->kernel_)\n'
                '            if(NativeAdrenoClientRecord *record=clientRecord(connection->name_))\n'
                '                if(connection->core_->windowPeak()>>20>record->peak_mib)record->peak_mib=uint32_t(connection->core_->windowPeak()>>20);\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        spans=native_adreno_bo_memory[1]-spans;\n'
                '        dispatched=mach_absolute_time();\n'
                '#endif\n'
                '        unlockTimed(lockWait);\n'
                '        if((method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest) &&\n'
                '           !status && !connection->kernel_ && !isRenderServer(connection->name_,sizeof(connection->name_)) &&\n'
                '           &sheng_sched_note_gpu_client_thread)\n'
                '            sheng_sched_note_gpu_client_thread();\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        const bool taken=offered && !pages.held();\n'
                '#endif\n'
                '        NativeAdrenoMemory::discardSystem(&pages);\n'
                '        if(freed.held()) {native_adreno_freed_outside=native_adreno_freed_outside+1;NativeAdrenoMemory::discardSystem(&freed);}\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        if(alloc && request.bytes>=(UINT64_C(256)<<10))\n'
                '            if(void (*hook)(const NativeAdrenoBoTrace *)=native_adreno_bo_hook) {\n'
                '                NativeAdrenoBoTrace trace{};\n'
                '                trace.entered=began;trace.kib=uint32_t(request.bytes>>10);\n'
                '                trace.flags=(NativeAdrenoUserClient::systemWriteCombined()?1u:0u)|(taken?2u:0u)|(cleaned?4u:0u)|(offered?8u:0u)|(pooled?16u:0u);\n'
                '                trace.limit_us=microseconds(began,limited);\n'
                '                trace.create_us=microseconds(limited,offered?made:prepared);\n'
                '                trace.wire_us=offered?microseconds(made,wired):0;\n'
                '                trace.clean_us=offered?microseconds(wired,prepared):0;\n'
                '                trace.lock_us=microseconds(prepared,locked);trace.dispatch_us=microseconds(locked,dispatched);\n'
                '                trace.discard_us=microseconds(dispatched,mach_absolute_time());trace.spans=spans;trace.status=int32_t(status);\n'
                '                hook(&trace);\n'
                '            }\n'
                '#endif\n'
                '    }\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    native_adreno_metal_diag.inflight=0;\n'
                '    native_adreno_metal_diag.calls=native_adreno_metal_diag.calls+1;\n'
                '    native_adreno_metal_diag.last_selector=method;\n'
                '    native_adreno_metal_diag.last_status=uint32_t(status);\n'
                '#endif\n'
                '    return status;\n'
                '}\n'
                'IOReturn AGXDeviceUserClient::run(uint32_t method,const void *input,size_t input_size,void *output,size_t output_size)\n'
                '{\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    uint64_t lockClock[LockClockWords]={};\n'
                '    const uint64_t entered=mach_absolute_time();\n'
                '    const IOReturn status=runTimed(method,input,input_size,output,output_size,lockClock);\n'
                '    if(NativeAdrenoCallRec *ring=native_adreno_call_ring) {\n'
                '        const uint32_t held=microseconds(0,lockClock[LockHeld])/16;\n'
                '        const uint32_t n=__atomic_fetch_add(&native_adreno_call_count,1,__ATOMIC_RELAXED);\n'
                '        NativeAdrenoCallRec &r=ring[n&262143];\n'
                '        r.entered=entered;r.us=microseconds(entered,mach_absolute_time());r.lock_us=microseconds(0,lockClock[LockWaited]);\n'
                '        r.method=uint16_t(method);r.held16=uint16_t(held>0xffff?0xffff:held);r.pid=proc_selfpid();\n'
                '        r.status=uint32_t(status);\n'
                '        r.kib=method==NativeAdrenoMethodBoAlloc && input && input_size==sizeof(NativeAdrenoAbiBoAlloc)?\n'
                '            uint32_t(static_cast<const NativeAdrenoAbiBoAlloc *>(input)->bytes>>10):0;\n'
                '    }\n'
                '    return status;\n'
                '#else\n'
                '    return runTimed(method,input,input_size,output,output_size,nullptr);\n'
                '#endif\n'
                '}\n',
            )
            pub_src = one(
                pub_src,
                '    native_adreno_metal_diag.ext_entries=native_adreno_metal_diag.ext_entries+1;\n'
                '    if(selector<256)native_adreno_metal_diag.sel_bits[selector>>5]|=1u<<(selector&31);\n',
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    native_adreno_metal_diag.ext_entries=native_adreno_metal_diag.ext_entries+1;\n'
                '    if(selector<256)native_adreno_metal_diag.sel_bits[selector>>5]|=1u<<(selector&31);\n'
                '#endif\n',
            )
            pub_src = one(
                pub_src,
                '        native_adreno_metal_diag.tunnel_calls=native_adreno_metal_diag.tunnel_calls+1;\n'
                '        const IOReturn tunneled=run(header[1],reinterpret_cast<const uint8_t *>(arguments->structureInput)+8,\n'
                '            arguments->structureInputSize-8,arguments->structureOutput,arguments->structureOutputSize);\n'
                '        native_adreno_metal_diag.ext_status=uint32_t(tunneled);\n'
                '        return tunneled;\n'
                '    }\n'
                '    native_adreno_metal_diag.ext_selector=selector;\n'
                '    native_adreno_metal_diag.ext_in=arguments?arguments->structureInputSize:0xffff;\n'
                '    native_adreno_metal_diag.ext_out=arguments?arguments->structureOutputSize:0xffff;\n'
                '    if(selector<1 || selector>sizeof(table)/sizeof(table[0])) {\n'
                '        native_adreno_metal_diag.ext_status=uint32_t(kIOReturnUnsupported);\n'
                '        return kIOReturnUnsupported;\n'
                '    }\n'
                '    const IOReturn result=IOUserClient::externalMethod(selector,arguments,const_cast<IOExternalMethodDispatch *>(&table[selector-1]),\n'
                '        target?target:this,reference);\n'
                '    native_adreno_metal_diag.ext_status=uint32_t(result);\n'
                '    return result;\n',
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        native_adreno_metal_diag.tunnel_calls=native_adreno_metal_diag.tunnel_calls+1;\n'
                '#endif\n'
                '        const IOReturn tunneled=run(header[1],reinterpret_cast<const uint8_t *>(arguments->structureInput)+8,\n'
                '            arguments->structureInputSize-8,arguments->structureOutput,arguments->structureOutputSize);\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        native_adreno_metal_diag.ext_status=uint32_t(tunneled);\n'
                '#endif\n'
                '        return tunneled;\n'
                '    }\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    native_adreno_metal_diag.ext_selector=selector;\n'
                '    native_adreno_metal_diag.ext_in=arguments?arguments->structureInputSize:0xffff;\n'
                '    native_adreno_metal_diag.ext_out=arguments?arguments->structureOutputSize:0xffff;\n'
                '#endif\n'
                '    if(selector<1 || selector>sizeof(table)/sizeof(table[0])) {\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        native_adreno_metal_diag.ext_status=uint32_t(kIOReturnUnsupported);\n'
                '#endif\n'
                '        return kIOReturnUnsupported;\n'
                '    }\n'
                '    const IOReturn result=IOUserClient::externalMethod(selector,arguments,const_cast<IOExternalMethodDispatch *>(&table[selector-1]),\n'
                '        target?target:this,reference);\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '    native_adreno_metal_diag.ext_status=uint32_t(result);\n'
                '#endif\n'
                '    return result;\n',
            )
            # Lock-free fast path for native_adreno_fences_detail() on single-ring ring0 to eliminate
            # g.lock contention between NativeLegacyDisplay::gpuWrote() and GPU submissions.
            pub_src = one(
                pub_src,
                'extern "C" bool native_adreno_fences_detail(uint32_t *submitted,uint32_t *retired,uint32_t *detail)\n'
                '{\n'
                '    if(detail){detail[0]=detail[1]=detail[2]=0;}\n'
                '    if(!g.published || !g.submit || !submitted || !retired) {\n'
                '        return false;\n'
                '    }\n'
                '    if(!IOLockTryLock(g.lock)){\n',
                'extern "C" volatile uint32_t enuma_adreno_ring0_submitted;\n'
                'extern "C" volatile uint32_t *enuma_adreno_ring0_fence_ptr;\n'
                'extern "C" bool native_adreno_fences_detail(uint32_t *submitted,uint32_t *retired,uint32_t *detail)\n'
                '{\n'
                '    if(detail){detail[0]=detail[1]=detail[2]=0;}\n'
                '    if(!g.published || !g.submit || !submitted || !retired) {\n'
                '        return false;\n'
                '    }\n'
                '    if(!g.submit->preemption() && !g.submit->poisoned()) {\n'
                '        volatile uint32_t *fptr=__atomic_load_n(&enuma_adreno_ring0_fence_ptr,__ATOMIC_ACQUIRE);\n'
                '        if(fptr) {\n'
                '            const uint32_t sub=__atomic_load_n(&enuma_adreno_ring0_submitted,__ATOMIC_ACQUIRE);\n'
                '            __asm__ volatile("dmb ld":::"memory");\n'
                '            const uint32_t ret=fptr[1];\n'
                '            *submitted=((int32_t)(ret-sub)>0)?ret:sub;\n'
                '            *retired=ret;\n'
                '            if(detail){detail[0]=ret;detail[1]=0;detail[2]=2;}\n'
                '            return true;\n'
                '        }\n'
                '    }\n'
                '    if(!IOLockTryLock(g.lock)){\n',
            )
            src_path = out / name
            src_path.write_text(pub_src)
        hid["compile_cxx"](adreno_record, src_path, cxx_obj, out, call)
        gpu_cxx_objs.append(cxx_obj)
    accel_obj = out / "NativeAdrenoAccelerator.o"
    hid["compile_cxx"](record, BASE / "drivers/Adreno740/NativeAdrenoAccelerator.cpp", accel_obj,
                       BASE / "drivers/AdrenoMetal", call)
    accel_late = out / "NativeAdrenoAccelerator.late.o"
    call("accel-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func", accel_obj, accel_late], output)
    late_globalize(accel_late, "__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp", hid["macho"])
    adreno_bindings = {
        "__ZN15IOAcceleratorES10gMetaClassE": 0xfffffff006aeb688,
        "__ZN15IOAcceleratorESC2EPK11OSMetaClass": 0xfffffff004bd3b20,
        "__ZN15IOAcceleratorESD2Ev": 0xfffffff004bd3b64,
    }
    adreno_asm = out / "adreno-bindings.S"
    adreno_asm.write_text("".join(f".globl {name}\n.set {name}, {value:#x}\n"
                                  for name, value in sorted(adreno_bindings.items())))
    adreno_binding = out / "adreno-bindings.o"
    call("adreno-bindings", [record["arguments"][0], "--target=arm64-apple-ios17.0", "-c",
                             adreno_asm, "-o", adreno_binding], output)
    gpu_c_objs = []
    for name in ("EnumaA650HwInit", "EnumaA650Zap"):
        c_obj = out / (name + ".o")
        compile_c(record, gpu_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    for name in ("A650Gmu", "A650GmuPower", "A650GmuRegions"):
        c_obj = out / (name + ".o")
        compile_c(record, sm8250_gpu_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    for name in ("AdrenoFirmware", "AdrenoHfi", "AdrenoHfiStartup", "AdrenoHfiVotes"):
        c_obj = out / (name + ".o")
        compile_c(record, adreno_fw_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    for name in ("AdrenoPM4",):
        c_obj = out / (name + ".o")
        compile_c(record, adreno_pm4_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    for name in ("ArmSmmu4K", "ArmSmmu4KAudit", "ArmSmmu4KContext", "ArmSmmu4KLive",
                 "ArmSmmu4KMmio", "ArmSmmu4KProgram", "ArmSmmu4KStreams", "ArmSmmu4KTableMemory"):
        c_obj = out / (name + ".o")
        compile_c(record, arm_smmu_dir / (name + ".c"), c_obj, (out,), call)
        gpu_c_objs.append(c_obj)
    run("gpu-archive", ["llvm-ar", "rcsD", output / "libEnumaGpu.a",
                        out / "EnumaGpuStage1.o", out / "EnumaGpuAccelerator.o",
                        *gpu_cxx_objs, accel_late, adreno_binding, *gpu_c_objs], output, output)
    (output / "gpu-report.json").write_text(json.dumps({"gpu_fw_sha256": gpu_fw_hashes}, indent=2) + "\n")
    return ()


def build_board(output, record):
    hid = runpy.run_path(str(DEVICE / "scripts/build-enuma-r23-hid-standin.py"))
    out = output / "board"
    out.mkdir()
    power_dir = DEVICE / "package/power"
    usb_dir = DEVICE / "package/usb"
    disp_dir = DEVICE / "package/display"
    wifi_dir = DEVICE / "package/wifi"
    audio_dir = DEVICE / "package/audio"
    baseband_dir = DEVICE / "package/baseband"
    camera_dir = DEVICE / "package/camera"
    qcom_bb_dir = BASE / "drivers/QcomBaseband/baseband"
    qcom_ipa_dir = BASE / "drivers/QcomBaseband/ipa"
    shutil.copyfile(power_dir / "EnumaGeniI2c.h", out / "EnumaGeniI2c.h")
    shutil.copyfile(power_dir / "EnumaThermal.h", out / "EnumaThermal.h")
    shutil.copyfile(power_dir / "Bq25970Pump.h", out / "Bq25970Pump.h")
    shutil.copyfile(power_dir / "Pm8150bPdPhy.h", out / "Pm8150bPdPhy.h")
    shutil.copyfile(power_dir / "EnumaRtcCore.h", out / "EnumaRtcCore.h")
    shutil.copyfile(usb_dir / "Sm8250Dwc3.h", out / "Sm8250Dwc3.h")
    shutil.copyfile(usb_dir / "EnumaFrameTrace.h", out / "EnumaFrameTrace.h")
    shutil.copyfile(usb_dir / "EnumaAutotestCore.h", out / "EnumaAutotestCore.h")
    shutil.copyfile(wifi_dir / "Sm8250Pcie.h", out / "Sm8250Pcie.h")
    shutil.copyfile(wifi_dir / "Qca6390Wifi.h", out / "Qca6390Wifi.h")
    shutil.copyfile(wifi_dir / "EnumaWifiNet.h", out / "EnumaWifiNet.h")
    shutil.copyfile(wifi_dir / "WifiScan.h", out / "WifiScan.h")
    shutil.copyfile(wifi_dir / "WifiScanPolicy.h", out / "WifiScanPolicy.h")
    shutil.copyfile(wifi_dir / "WifiScanResult.h", out / "WifiScanResult.h")
    ath11k_inc = DEVICE.parent / ".bk-cache/ath11k-work/include"
    ath11k_lib = DEVICE.parent / ".bk-cache/ath11k-out/libEnumaAth11kWifi.a"
    require(ath11k_inc.is_dir(), f"missing ath11k headers: {ath11k_inc}")
    require(ath11k_lib.is_file(), f"missing ath11k archive: {ath11k_lib}")
    for hdr in ("nw_abi.h", "nw_control.h", "nw_control_endpoint.h"):
        shutil.copyfile(ath11k_inc / hdr, out / hdr)
    shutil.copyfile(audio_dir / "Cs35l41Amp.h", out / "Cs35l41Amp.h")
    shutil.copyfile(audio_dir / "Sm8250LpassAudio.h", out / "Sm8250LpassAudio.h")
    shutil.copyfile(camera_dir / "Pm8008Regulator.h", out / "Pm8008Regulator.h")
    shutil.copyfile(camera_dir / "Sm8250Camss.h", out / "Sm8250Camss.h")
    shutil.copyfile(camera_dir / "EnumaCameraSensor.h", out / "EnumaCameraSensor.h")
    shutil.copyfile(audio_dir / "OriginalAudio2DeviceABI.h", out / "OriginalAudio2DeviceABI.h")
    shutil.copyfile(audio_dir / "EnumaAudioHal.h", out / "EnumaAudioHal.h")
    shutil.copyfile(baseband_dir / "Sm8250Pcie2Modem.h", out / "Sm8250Pcie2Modem.h")
    shutil.copyfile(baseband_dir / "Sdx55Mhi.h", out / "Sdx55Mhi.h")
    shutil.copyfile(baseband_dir / "Sdx55Rmtfs.h", out / "Sdx55Rmtfs.h")
    shutil.copyfile(qcom_bb_dir / "QcomBaseband.h", out / "QcomBaseband.h")
    def call(tag, argv, cwd):
        return run("board-" + tag, argv, cwd, output)
    hid["compile_cxx"](record, power_dir / "EnumaBacklight.cpp", out / "EnumaBacklight.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaBattery.cpp", out / "EnumaBattery.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaRtc.cpp", out / "EnumaRtc.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaCpuFreq.cpp", out / "EnumaCpuFreq.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaPowerControl.cpp", out / "EnumaPowerControl.o", out, call)
    hid["compile_cxx"](record, power_dir / "EnumaThermal.cpp", out / "EnumaThermal.o", out, call)
    hid["compile_cxx"](record, usb_dir / "EnumaUsbCdc.cpp", out / "EnumaUsbCdc.o", out, call)
    hid["compile_cxx"](record, disp_dir / "EnumaDpuSmmu.cpp", out / "EnumaDpuSmmu.o", out, call)
    hid["compile_cxx"](record, wifi_dir / "EnumaWifiDriver.cpp", out / "EnumaWifiDriver.o", out, call)
    hid["compile_cxx"](record, wifi_dir / "EnumaAth11kStack.cpp", out / "EnumaAth11kStack.o", out, call)
    ath_net_obj = out / "EnumaAth11kNet.o"
    hid["compile_cxx"](record, wifi_dir / "EnumaAth11kNet.cpp", ath_net_obj, out, call)
    ath_net_late = out / "EnumaAth11kNet.late.o"
    call("ath11k-net-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                             ath_net_obj, ath_net_late], output)
    late_globalize(ath_net_late, "__GLOBAL__sub_I_EnumaAth11kNet.cpp", hid["macho"])
    ath11k_objs_dir = out / "ath11k-objs"
    ath11k_objs_dir.mkdir(exist_ok=True)
    call("ath11k-extract", ["llvm-ar", "x", ath11k_lib], ath11k_objs_dir)
    ath11k_objs = sorted(ath11k_objs_dir.glob("*.o"))
    require(len(ath11k_objs) >= 100, f"unexpected ath11k object count: {len(ath11k_objs)}")
    hid["compile_cxx"](record, audio_dir / "EnumaAudioDriver.cpp", out / "EnumaAudioDriver.o", out, call)
    hid["compile_cxx"](record, baseband_dir / "EnumaBasebandDriver.cpp", out / "EnumaBasebandDriver.o", out, call)
    hid["compile_cxx"](record, camera_dir / "EnumaCameraDriver.cpp", out / "EnumaCameraDriver.o", out, call)
    compile_cxx_relaxed(record, qcom_bb_dir / "coachz_baseband.cpp", out / "coachz_baseband.o",
                        (qcom_bb_dir, qcom_ipa_dir), call)
    audio_hal_obj = out / "EnumaAudioHal.o"
    hid["compile_cxx"](record, audio_dir / "EnumaAudioHal.cpp", audio_hal_obj, out, call)
    audio_hal_late = out / "EnumaAudioHal.late.o"
    call("audio-hal-late", ["llvm-objcopy", "--remove-section=__DATA,__mod_init_func",
                            audio_hal_obj, audio_hal_late], output)
    late_globalize(audio_hal_late, "__GLOBAL__sub_I_EnumaAudioHal.cpp", hid["macho"])
    donor_raw = DONOR.read_bytes()
    a2_needle = struct.pack("<QQ", 0xFFFFFFF005F7C8D0, 0xFFFFFFF005F7C8D4)
    a2_off = donor_raw.find(a2_needle)
    require(a2_off >= 0 and donor_raw.count(a2_needle) == 1, "IOAudio2Device vtable not found in donor")
    a2_slots = [struct.unpack_from("<Q", donor_raw, a2_off + i * 8)[0] - 0x1000000 for i in range(197)]
    require(a2_slots[21] == 0xFFFFFFF004F7CA44 and a2_slots[168] == 0xFFFFFFF004F7CE14 and a2_slots[196] == 0xFFFFFFF004F7D724,
            "IOAudio2Device vtable sentinel mismatch")
    audio_bindings = {
        "__ZN14IOAudio2Device10gMetaClassE": 0xFFFFFFF006AFE358,
        "__ZN14IOAudio2DeviceC2EPK11OSMetaClass": 0xFFFFFFF004F7C88C,
        "__ZN14IOAudio2DeviceD2Ev": 0xFFFFFFF004F7C8CC,
        "__ZTV14IOAudio2Device": 0xFFFFFFF005DFC458,
        "__ZN14IOAudio2Device4initEP12OSDictionary": a2_slots[21],
        "__ZN14IOAudio2Device13setPropertiesEP8OSObject": a2_slots[44],
        "__ZN14IOAudio2Device15configureReportEP19IOReportChannelListjPvS2_": a2_slots[81],
        "__ZN14IOAudio2Device12updateReportEP19IOReportChannelListjPvS2_": a2_slots[82],
        "__ZN14IOAudio2Device13newUserClientEP4taskPvjP12OSDictionaryPP12IOUserClient": a2_slots[140],
        "__ZN14IOAudio2Device9isRunningEv": a2_slots[168],
        "__ZN14IOAudio2Device15getStatusBufferEv": a2_slots[174],
        "__ZN14IOAudio2Device16sendNotificationEjjjjyy": a2_slots[180],
    }
    for s in (*range(171, 174), *range(175, 180), *range(181, 183), *range(184, 194), 195, 196):
        audio_bindings[f"__ZN14IOAudio2Device9opaque{s}Ev"] = a2_slots[s]
    audio_asm = out / "audio-bindings.S"
    audio_asm.write_text("".join(f".globl {name}\n.set {name}, {val:#x}\n"
                                 for name, val in sorted(audio_bindings.items())))
    audio_bind_obj = out / "audio-bindings.o"
    call("audio-bindings", [record["arguments"][0], "--target=arm64-apple-ios17.0",
                            "-c", audio_asm, "-o", audio_bind_obj], output)
    compile_c(record, power_dir / "EnumaGeniI2c.c", out / "EnumaGeniI2c.o", (out,), call)
    compile_c(record, power_dir / "EnumaThermalCore.c", out / "EnumaThermalCore.o", (out,), call)
    compile_c(record, power_dir / "Bq25970Pump.c", out / "Bq25970Pump.o", (out,), call)
    compile_c(record, power_dir / "Pm8150bPdPhy.c", out / "Pm8150bPdPhy.o", (out,), call)
    compile_c(record, power_dir / "EnumaRtcCore.c", out / "EnumaRtcCore.o", (out,), call)
    compile_c(record, usb_dir / "Sm8250Dwc3.c", out / "Sm8250Dwc3.o", (out,), call)
    compile_c(record, usb_dir / "EnumaFrameTrace.c", out / "EnumaFrameTrace.o", (out,), call)
    compile_c(record, usb_dir / "EnumaAutotestCore.c", out / "EnumaAutotestCore.o", (out,), call)
    compile_c(record, wifi_dir / "Sm8250Pcie.c", out / "Sm8250Pcie.o", (out,), call)
    compile_c(record, wifi_dir / "Qca6390Wifi.c", out / "Qca6390Wifi.o", (out,), call)
    compile_c(record, audio_dir / "Cs35l41Amp.c", out / "Cs35l41Amp.o", (out,), call)
    compile_c(record, audio_dir / "Sm8250LpassAudio.c", out / "Sm8250LpassAudio.o", (out,), call)
    compile_c(record, baseband_dir / "Sm8250Pcie2Modem.c", out / "Sm8250Pcie2Modem.o", (out,), call)
    compile_c(record, camera_dir / "Pm8008Regulator.c", out / "Pm8008Regulator.o", (out,), call)
    compile_c(record, camera_dir / "Sm8250Camss.c", out / "Sm8250Camss.o", (out,), call)
    compile_c(record, camera_dir / "EnumaCameraSensor.c", out / "EnumaCameraSensor.o", (out,), call)
    compile_c(record, baseband_dir / "Sdx55Mhi.c", out / "Sdx55Mhi.o", (out,), call)
    compile_c(record, baseband_dir / "Sdx55Rmtfs.c", out / "Sdx55Rmtfs.o", (out,), call)
    amss_bin = DEVICE / ".cache/firmware/ath11k/QCA6390/hw2.0/amss20.bin"
    bdf_bin = DEVICE / ".cache/firmware/ath11k/QCA6390/hw2.0/bd_k81.elf"
    m3_bin = DEVICE / ".cache/firmware/ath11k/QCA6390/hw2.0/m3.bin"
    require(amss_bin.is_file(), f"missing QCA6390 firmware: {amss_bin}")
    require(bdf_bin.is_file(), f"missing QCA6390 BDF: {bdf_bin}")
    require(m3_bin.is_file(), f"missing QCA6390 M3 firmware: {m3_bin}")
    amss_asm = out / "qca6390_amss_blob.S"
    amss_asm.write_text(
        ".section __DATA,__const\n"
        ".globl _g_qca6390_amss_fw\n"
        ".globl _g_qca6390_amss_fw_end\n"
        ".globl _g_qca6390_bdf_fw\n"
        ".globl _g_qca6390_bdf_fw_end\n"
        ".globl _g_qca6390_m3_fw\n"
        ".globl _g_qca6390_m3_fw_end\n"
        ".p2align 4\n"
        "_g_qca6390_amss_fw:\n"
        f'.incbin "{amss_bin}"\n'
        "_g_qca6390_amss_fw_end:\n"
        ".p2align 4\n"
        "_g_qca6390_bdf_fw:\n"
        f'.incbin "{bdf_bin}"\n'
        "_g_qca6390_bdf_fw_end:\n"
        ".p2align 4\n"
        "_g_qca6390_m3_fw:\n"
        f'.incbin "{m3_bin}"\n'
        "_g_qca6390_m3_fw_end:\n"
    )
    amss_obj = out / "qca6390_amss_blob.o"
    call("qca-amss", [record["arguments"][0], "--target=arm64-apple-ios17.0", "-c", amss_asm, "-o", amss_obj], output)
    run("board-archive", ["llvm-ar", "rcsD", output / "libEnumaBoardDrivers.a",
                          out / "EnumaBacklight.o", out / "EnumaBattery.o", out / "EnumaRtc.o",
                          out / "EnumaRtcCore.o", out / "EnumaCpuFreq.o", out / "EnumaPowerControl.o",
                          out / "EnumaThermal.o", out / "EnumaThermalCore.o",
                          out / "Bq25970Pump.o", out / "Pm8150bPdPhy.o",
                          out / "EnumaUsbCdc.o", out / "EnumaDpuSmmu.o", out / "EnumaWifiDriver.o",
                          out / "EnumaAth11kStack.o", ath_net_late,
                          *ath11k_objs,
                          out / "EnumaAudioDriver.o", audio_hal_late, audio_bind_obj,
                          out / "Cs35l41Amp.o", out / "Sm8250LpassAudio.o",
                          out / "EnumaBasebandDriver.o", out / "coachz_baseband.o",
                          out / "Sm8250Pcie2Modem.o", out / "Sdx55Mhi.o", out / "Sdx55Rmtfs.o",
                          out / "EnumaCameraDriver.o", out / "Pm8008Regulator.o",
                          out / "Sm8250Camss.o", out / "EnumaCameraSensor.o",
                          out / "EnumaGeniI2c.o", out / "Sm8250Dwc3.o",
                          out / "EnumaFrameTrace.o", out / "EnumaAutotestCore.o",
                          out / "Sm8250Pcie.o", out / "Qca6390Wifi.o", amss_obj], output, output)
    return ()


def build_pmgr(prelink, output, tree, record_path):
    pmgr = load("enuma_pmgr_builder", DEVICE / "scripts/build-enuma-platform-power.py")
    pmgr.build(SimpleNamespace(tree=tree, base=BASE, source=DEVICE / "package/ShengPlatformPower.cpp",
               compile_record=record_path, donor=DONOR, candidate=prelink[0], manifest=prelink[1],
               donor_sha256=sha(DONOR), candidate_sha256=sha(prelink[0]), manifest_sha256=sha(prelink[1])))
    built = tree / "build/sheng-platform-power"
    shutil.copyfile(built / "libShengPlatformPower.a", output / "libShengPlatformPower.a")
    shutil.copyfile(built / "original-bindings.o", output / "pmgr-bindings.o")
    shutil.copyfile(built / "build-report.json", output / "pmgr-report.json")
    shutil.copyfile(built / "contract/report.json", output / "pmgr-contract.json")
    return ("pmgr-report.json", "pmgr-contract.json")


def build(group, headers_archive, xnu, prelink, output, diag_level=2):
    if group in ("display", "hid", "pmgr"):
        require(prelink is not None, f"{group} requires --prelink")
    headers, tree, record_path, record = setup(headers_archive, xnu, prelink, output)
    if group in ("hid", "gpu", "board"):
        record = dict(record)
        record["arguments"] = list(record["arguments"]) + [f"-DENUMA_DIAG_LEVEL={diag_level}"]
    if group == "display":
        names = build_display(prelink, output, headers, tree, record, diag_level=diag_level)
    elif group == "hid":
        names = build_hid(prelink, output, record)
    elif group == "gpu":
        names = build_gpu(output, record, diag_level=diag_level)
    elif group == "board":
        names = build_board(output, record)
    else:
        names = build_pmgr(prelink, output, tree, record_path)
    if names:
        with tarfile.open(output / (group + "-audit.tar"), "w") as archive:
            for name in names:
                info = archive.gettarinfo(str(output / name), arcname=name)
                info.uid = info.gid = info.mtime = 0
                info.uname = info.gname = ""
                with (output / name).open("rb") as stream:
                    archive.addfile(info, stream)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("group", choices=("display", "hid", "pmgr", "gpu", "board"))
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--prelink", type=Path, nargs=2, required=False)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--diag-level", type=int, choices=(0, 1, 2), default=2)
    args = parser.parse_args()
    try:
        build(args.group, args.headers, args.xnu, args.prelink, args.output,
              diag_level=args.diag_level)
    except (OSError, ValueError, KeyError, AssertionError, tarfile.TarError,
            subprocess.SubprocessError) as exc:
        parser.exit(1, str(exc) + "\n")


if __name__ == "__main__":
    main()
