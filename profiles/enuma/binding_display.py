#!/usr/bin/env python3
"""Build the display-binding ABI archive from the generated bootstrap prelink."""

import json
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bindings_common import (
    BASE,
    DEVICE,
    EXTERNAL,
    late_globalize,
    load,
    one,
    require,
    run,
    run_cli,
)

DISPLAY_SOURCE = EXTERNAL / "display-legacy-20261208"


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
        "        // Centered 21-bit signed init phase for downscale/upscale (avoids half-pixel seam/stroke bias).\n"
        "        const uint32_t initX=uint32_t((int32_t(stepX)-int32_t(1u<<21))/2)&0x1FFFFFu;\n"
        "        const uint32_t initY=uint32_t((int32_t(stepY)-int32_t(1u<<21))/2)&0x1FFFFFu;\n"
        "        mdp[(sc+0x90)/4]=initX;mdp[(sc+0x94)/4]=initY;\n"
        "        mdp[(sc+0x98)/4]=initX;mdp[(sc+0x9c)/4]=initY;\n"
        "        const bool alpha=(mdp[(vig+0x30)/4]&(1u<<8))!=0;\n"
        "        // Keep LUT-free bilinear (3u<<16) until QSEED3 DIR/CIR/SEP coefficient LUTs are programmed.\n"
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
        'void enuma_dpu_smmu_init(void) __attribute__((weak_import));\n'
        'void enuma_cpufreq_start(void) __attribute__((weak_import));',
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
        "    enuma_legacy_stage = 3;\n",
        "    enuma_legacy_stage = 3;\n    if (&enuma_cpufreq_start) enuma_cpufreq_start();\n",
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
        345: "bool cancelSwapsAfterTimeout()",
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
                                    " ".join("LEAF(%d)" % i for i in abi["pure"] if i not in (213, 337, 345)))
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
                     "-DNATIVE_LEGACY_CANCEL_SWAPS=1",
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


def main(argv=None):
    run_cli(
        "display",
        lambda args, headers, tree, _record_path, record: build_display(
            args.prelink, args.output, headers, tree, record, diag_level=args.diag_level),
        require_prelink=True,
        description=__doc__,
        argv=argv,
    )


if __name__ == "__main__":
    main()
