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
        'extern "C" void enuma_gnss_set_display(int on) __attribute__((weak_import));\n'
        'extern "C" void enuma_gpu_dcvs_kick(void) __attribute__((weak_import));\n'
        'extern "C" void enuma_cpufreq_kick(void) __attribute__((weak_import));\n'
        'extern "C" volatile uint64_t enuma_last_touch_ns __attribute__((weak_import));\n'
        'extern "C" { volatile uint32_t enuma_frame_dt_ring[256] = {}; volatile uint32_t enuma_frame_dt_idx = 0u; '
        'volatile uint32_t enuma_frame_dt_idle_gaps = 0u; volatile uint64_t enuma_frame_last_ns = 0ULL; '
        'volatile uint64_t enuma_active_frame_ns = 0ULL; '
        'volatile uint64_t enuma_last_frame_miss_ns = 0ULL; }\n'
        'static inline void enuma_record_frame_dt(uint64_t nowAbs) {\n'
        '    uint64_t _fns=0ULL;absolutetime_to_nanoseconds(nowAbs,&_fns);\n'
        '    const uint64_t _prev=enuma_frame_last_ns;enuma_frame_last_ns=_fns;\n'
        '    if(_prev==0ULL || (_fns>_prev && (_fns-_prev)>100000000ULL)){'
        'if(&enuma_cpufreq_kick)enuma_cpufreq_kick();if(&enuma_gpu_dcvs_kick)enuma_gpu_dcvs_kick();}\n'
        '    __atomic_store_n(&enuma_active_frame_ns,_fns,__ATOMIC_RELEASE);\n'
        '    if(_prev && _fns>_prev){const uint64_t _du=(_fns-_prev)/1000ULL;\n'
        '        if(_du>50000ULL){enuma_frame_dt_idle_gaps=enuma_frame_dt_idle_gaps+1u;}\n'
        '        else if(_du>0ULL){\n'
        '            static uint8_t _steady_60=0u,_steady_30=0u,_steady_24=0u;\n'
        '            const uint64_t _lt=(&enuma_last_touch_ns)?__atomic_load_n(&enuma_last_touch_ns,__ATOMIC_ACQUIRE):0ULL;\n'
        '            const bool _touch_recent=(_lt!=0ULL)&&(_fns<=_lt||(_fns-_lt)<=900000000ULL);\n'
        '            bool _steady_cadence=false;\n'
        '            if(_touch_recent){_steady_60=0u;_steady_30=0u;_steady_24=0u;}\n'
        '            else{\n'
        '                const bool _is60=(_du>=15000ULL && _du<=18200ULL);\n'
        '                const bool _is30=(_du>=31000ULL && _du<=35500ULL);\n'
        '                const bool _is24=(_du>=39000ULL && _du<=44500ULL);\n'
        '                const bool _tol60=(_steady_60>=3u && _du>=15000ULL && _du<=26000ULL);\n'
        '                const bool _tol30=(_steady_30>=3u && _du>=24000ULL && _du<=43000ULL);\n'
        '                const bool _tol24=(_steady_24>=3u && _du>=32000ULL && _du<=50000ULL);\n'
        '                _steady_60=_is60?(_steady_60<10u?_steady_60+1u:10u):(_tol60?_steady_60-1u:0u);\n'
        '                _steady_30=_is30?(_steady_30<10u?_steady_30+1u:10u):(_tol30?_steady_30-1u:0u);\n'
        '                _steady_24=_is24?(_steady_24<10u?_steady_24+1u:10u):(_tol24?_steady_24-1u:0u);\n'
        '                _steady_cadence=(_steady_60>=3u || _steady_30>=3u || _steady_24>=3u || _tol60 || _tol30 || _tol24);\n'
        '            }\n'
        '            if(!_steady_cadence && _du>13500ULL && _du<50000ULL){__atomic_store_n(&enuma_last_frame_miss_ns,_fns,__ATOMIC_RELEASE);'
        'if(&enuma_cpufreq_kick)enuma_cpufreq_kick();if(&enuma_gpu_dcvs_kick)enuma_gpu_dcvs_kick();}\n'
        '            const uint32_t _fi=enuma_frame_dt_idx;enuma_frame_dt_ring[_fi&255u]=uint32_t(_du);'
        '__atomic_store_n(&enuma_frame_dt_idx,_fi+1u,__ATOMIC_RELEASE);}}}\n' +
        'namespace {\n'
        'constexpr unsigned kEnumaUbwcMaxEntries = 64u;\n'
        'struct EnumaUbwcEntry {\n'
        '    uint64_t physical;\n'
        '    void *compDesc;\n'
        '    uint32_t totalBytes, pixelOffset, pixelPitch, flagPitch, users;\n'
        '};\n'
        'EnumaUbwcEntry gEnumaUbwcEntries[kEnumaUbwcMaxEntries] = {};\n'
        'uint64_t gEnumaScanoutSlotPa[8] = {};\n'
        'IOLock *gEnumaUbwcLock = nullptr;\n'
        'bool gEnumaDpuUbwcReady = false;\n'
        'static inline bool enumaUbwcCovers(uint32_t total, uint32_t off, uint32_t pitch, uint32_t fpitch) {\n'
        '    return total >= 4096u && off > 0u && off < total && pitch >= 64u && !(pitch & 63u) && fpitch >= 64u && !(fpitch & 63u);\n'
        '}\n'
        'static inline bool enumaUbwcStore(uint64_t physical, void *compDesc, uint32_t total, uint32_t off, uint32_t pitch, uint32_t fpitch, bool idempotent = false) {\n'
        '    if (!gEnumaUbwcLock || !physical || (physical & 4095u) || !enumaUbwcCovers(total, off, pitch, fpitch)) return false;\n'
        '    bool ok = false, addedComp = false, matched = false;\n'
        '    void *oldComp = nullptr, *staleComp = nullptr;\n'
        '    int emptyIdx = -1;\n'
        '    IOLockLock(gEnumaUbwcLock);\n'
        '    for (unsigned i = 0; i < kEnumaUbwcMaxEntries; ++i) {\n'
        '        auto &e = gEnumaUbwcEntries[i];\n'
        '        if (!e.physical) { if (emptyIdx < 0) emptyIdx = int(i); continue; }\n'
        '        if (e.physical != physical) {\n'
        '            if (compDesc && e.compDesc == compDesc) {\n'
        '                if (!idempotent) { matched = true; break; }\n'
        '                staleComp = e.compDesc; e = {};\n'
        '                if (emptyIdx < 0) emptyIdx = int(i);\n'
        '            }\n'
        '            continue;\n'
        '        }\n'
        '        matched = true;\n'
        '        if (e.compDesc == compDesc && e.totalBytes == total && e.pixelOffset == off && e.pixelPitch == pitch && e.flagPitch == fpitch) {\n'
        '            if (idempotent) {\n'
        '                ok = true;\n'
        '            } else if (e.users != UINT32_MAX) {\n'
        '                ++e.users;\n'
        '                ok = true;\n'
        '            }\n'
        '        } else if (compDesc || !e.compDesc) {\n'
        '            oldComp = e.compDesc;\n'
        '            e = {physical, compDesc, total, off, pitch, fpitch, 1u};\n'
        '            addedComp = (compDesc != nullptr);\n'
        '            ok = true;\n'
        '        }\n'
        '        break;\n'
        '    }\n'
        '    if (!matched && emptyIdx >= 0) {\n'
        '        gEnumaUbwcEntries[emptyIdx] = {physical, compDesc, total, off, pitch, fpitch, 1u};\n'
        '        addedComp = (compDesc != nullptr);\n'
        '        ok = true;\n'
        '    }\n'
        '    IOLockUnlock(gEnumaUbwcLock);\n'
        '    if (addedComp && compDesc) static_cast<IOMemoryDescriptor *>(compDesc)->retain();\n'
        '    if (staleComp) static_cast<IOMemoryDescriptor *>(staleComp)->release();\n'
        '    if (oldComp) static_cast<IOMemoryDescriptor *>(oldComp)->release();\n'
        '    return ok;\n'
        '}\n'
        'static bool enumaUbwcMatches(uint64_t anchorPa, bool curActive, void *curComp, uint32_t curOff, uint32_t curPitch, uint32_t curFpitch, uint32_t curTotal) {\n'
        '    if (!gEnumaUbwcLock || !anchorPa) return false;\n'
        '    bool match = false;\n'
        '    IOLockLock(gEnumaUbwcLock);\n'
        '    for (const auto &e : gEnumaUbwcEntries) {\n'
        '        if (e.physical == anchorPa) {\n'
        '            match = curActive && (e.compDesc == curComp) && (e.pixelOffset == curOff) && '
        '(e.pixelPitch == curPitch) && (e.flagPitch == curFpitch) && (e.totalBytes == curTotal);\n'
        '            break;\n'
        '        }\n'
        '    }\n'
        '    IOLockUnlock(gEnumaUbwcLock);\n'
        '    return match;\n'
        '}\n'
        'static bool enumaUbwcRetain(uint64_t anchorPa, IOMemoryDescriptor **outComp, uint32_t *outTotal, uint32_t *outOff, uint32_t *outPitch, uint32_t *outFpitch) {\n'
        '    if (outComp) *outComp = nullptr;\n'
        '    if (!gEnumaUbwcLock || !anchorPa) return false;\n'
        '    bool found = false; void *comp = nullptr;\n'
        '    uint32_t total = 0, off = 0, pitch = 0, fpitch = 0;\n'
        '    IOLockLock(gEnumaUbwcLock);\n'
        '    for (const auto &e : gEnumaUbwcEntries) {\n'
        '        if (e.physical == anchorPa) {\n'
        '            comp = e.compDesc; total = e.totalBytes; off = e.pixelOffset; pitch = e.pixelPitch; fpitch = e.flagPitch;\n'
        '            if (comp) static_cast<IOMemoryDescriptor *>(comp)->retain();\n'
        '            found = true; break;\n'
        '        }\n'
        '    }\n'
        '    IOLockUnlock(gEnumaUbwcLock);\n'
        '    if (!found) return false;\n'
        '    if (comp) {\n'
        '        auto *md = static_cast<IOMemoryDescriptor *>(comp);\n'
        '        if (md->prepare() != kIOReturnSuccess) { md->release(); return false; }\n'
        '        *outComp = md;\n'
        '    }\n'
        '    *outTotal = total; *outOff = off; *outPitch = pitch; *outFpitch = fpitch;\n'
        '    return true;\n'
        '}\n'
        '} // namespace\n'
        'extern "C" {\n'
        'extern volatile uint64_t enuma_last_touch_ns __attribute__((weak_import));\n'
        'uint32_t enuma_dfps_get_hz(void) __attribute__((weak_import));\n'
        'volatile uint32_t enuma_vsync_idle_diag[4] = {120u, 0u, 0u, 0u};\n'
        'static uint32_t gEnumaIdleTickToggle = 0;\n'
        'static uint32_t gEnumaVsyncIdleDiv = 1u;\n'
        'static uint32_t gEnumaLastHwHz = 120u;\n'
        'void enuma_dpu_set_slot_ubwc(uint32_t iova, uint32_t active, uint32_t pixel_offset, uint32_t pixel_pitch, uint32_t flag_pitch, uint32_t total_bytes) __attribute__((weak_import));\n'
        'void enuma_boot_timing_mark_now(unsigned id) __attribute__((weak_import));\n'
        'volatile uint32_t enuma_dpu_ubwc_diag[8] = {}; // [0]ready [1]decVer [2]ubwcFlips [3]uerrEvents [4]lastErr [5]mdss144 [6]ctrl2 [7]pred\n'
        'volatile uint32_t enuma_disp_rej_diag[8] = {}; // [0]cnt [1]reason [2]opt0 [3]surfW [4]surfH [5]srcW [6]srcH [7]dstW\n'
        'volatile uint32_t enuma_disp_last_diag[16] = {}; // [0..3]bytes[0..15] [4..6]masks [7..10]src [11..14]dst [15](sw<<16|sh|ubwc?0x80000000)\n'
        'bool native_adreno_dpu_ubwc_ready(void) {\n'
        '    return __atomic_load_n(&gEnumaDpuUbwcReady, __ATOMIC_ACQUIRE);\n'
        '}\n'
        'bool native_adreno_is_dpu_scanout_surface(uint64_t pa) {\n'
        '    if (!pa) return false;\n'
        '    for (unsigned i = 0; i < 8; ++i) if (__atomic_load_n(&gEnumaScanoutSlotPa[i], __ATOMIC_ACQUIRE) == pa) return true;\n'
        '    return false;\n'
        '}\n'
        'bool native_adreno_note_ubwc_surface(uint64_t pa, uint32_t b, uint32_t m0, uint32_t m1, uint32_t m2) { return enumaUbwcStore(pa, nullptr, b, m0, m1, m2); }\n'
        'bool native_adreno_note_ubwc_companion(uint64_t pa, void *c, uint32_t b, uint32_t m0, uint32_t m1, uint32_t m2) { return c && enumaUbwcStore(pa, c, b, m0, m1, m2, false); }\n'
        'bool native_adreno_ensure_ubwc_companion(uint64_t pa, void *c, uint32_t b, uint32_t m0, uint32_t m1, uint32_t m2, bool already_paired) { return c && enumaUbwcStore(pa, c, b, m0, m1, m2, already_paired); }\n'
        'void native_adreno_clear_ubwc_surface(uint64_t pa) {\n'
        '    if (!gEnumaUbwcLock || !pa) return;\n'
        '    IOLockLock(gEnumaUbwcLock);\n'
        '    for (auto &e : gEnumaUbwcEntries) if (e.physical == pa && !e.compDesc && e.users) { if (!--e.users) e = {}; break; }\n'
        '    IOLockUnlock(gEnumaUbwcLock);\n'
        '}\n'
        'void native_adreno_clear_ubwc_by_companion(void *c) {\n'
        '    if (!gEnumaUbwcLock || !c) return;\n'
        '    bool found = false;\n'
        '    IOLockLock(gEnumaUbwcLock);\n'
        '    for (auto &e : gEnumaUbwcEntries) if (e.compDesc == c && e.users) { if (!--e.users) { e = {}; found = true; } break; }\n'
        '    IOLockUnlock(gEnumaUbwcLock);\n'
        '    if (found) static_cast<IOMemoryDescriptor *>(c)->release();\n'
        '}\n'
        'void native_adreno_unpair_ubwc_surface(uint64_t pa) {\n'
        '    if (!gEnumaUbwcLock || !pa) return;\n'
        '    void *comp = nullptr;\n'
        '    IOLockLock(gEnumaUbwcLock);\n'
        '    for (auto &e : gEnumaUbwcEntries) {\n'
        '        if (e.physical == pa) { comp = e.compDesc; e = {}; break; }\n'
        '    }\n'
        '    IOLockUnlock(gEnumaUbwcLock);\n'
        '    if (comp) static_cast<IOMemoryDescriptor *>(comp)->release();\n'
        '}\n'
        '}\n',
    )
    native_disp = one(
        native_disp,
        '        const uint64_t now=mach_absolute_time();\n'
        '        native_legacy_vsync_notify(this,now,mach_continuous_time(),vsyncInterval);\n'
        '        native_legacy_vsync_observed(1,vsyncHz);\n',
        '        const uint64_t now=mach_absolute_time();\n'
        '        enumaDispatchVsync(now);\n',
    )
    # 1b. Shared two-stage VBlank divider helper for BOTH HW DPU VBlank IRQ and software timer fallback
    native_disp = one(
        native_disp,
        '    static void vsyncFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->vsyncTick();}\n',
        '    void enumaDispatchVsync(uint64_t now) {\n'
        '        uint64_t enumaNowNs=0;\n'
        '        absolutetime_to_nanoseconds(now,&enumaNowNs);\n'
        '        const uint64_t enumaTouchNs=(&enuma_last_touch_ns)?__atomic_load_n(&enuma_last_touch_ns,__ATOMIC_RELAXED):0ULL;\n'
        '        const uint64_t enumaFrameNs=__atomic_load_n(&enuma_active_frame_ns,__ATOMIC_RELAXED);\n'
        '        const uint64_t enumaLastActNs=(enumaTouchNs>enumaFrameNs)?enumaTouchNs:enumaFrameNs;\n'
        '        const uint64_t enumaIdleNs=(vsyncHz>=120u && enumaLastActNs!=0ULL && enumaNowNs>enumaLastActNs)?(enumaNowNs-enumaLastActNs):0ULL;\n'
        '        const uint32_t enumaHwRaw=(gopHwVblank && &enuma_dfps_get_hz)?enuma_dfps_get_hz():vsyncHz;\n'
        '        const uint32_t enumaEffHw=(enumaHwRaw>0u && enumaHwRaw<=vsyncHz)?enumaHwRaw:vsyncHz;\n'
        '        if(enumaEffHw!=gEnumaLastHwHz){gEnumaLastHwHz=enumaEffHw;gEnumaIdleTickToggle=0u;}\n'
        '        uint32_t enumaTargetHz=enumaEffHw;\n'
        '        if(vsyncHz>=120u) {\n'
        '            if(enumaIdleNs>=8000000000ULL)enumaTargetHz=30u;\n'
        '            else if(enumaIdleNs>=4000000000ULL)enumaTargetHz=60u;\n'
        '        }\n'
        '        if(enumaTargetHz>enumaEffHw)enumaTargetHz=enumaEffHw;\n'
        '        if(enumaTargetHz==0u)enumaTargetHz=enumaEffHw;\n'
        '        uint32_t enumaTargetDiv=enumaEffHw/enumaTargetHz;\n'
        '        if(enumaTargetDiv==0u)enumaTargetDiv=1u;\n'
        '        uint32_t enumaIntervalMul=vsyncHz/enumaTargetHz;\n'
        '        if(enumaIntervalMul==0u)enumaIntervalMul=1u;\n'
        '        if(enumaTargetDiv>1u || enumaTargetHz<vsyncHz) {\n'
        '            if(gEnumaVsyncIdleDiv!=enumaTargetDiv){gEnumaVsyncIdleDiv=enumaTargetDiv;gEnumaIdleTickToggle=0u;}\n'
        '            __atomic_store_n(&enuma_vsync_idle_diag[0],enumaTargetHz,__ATOMIC_RELAXED);\n'
        '            if(enumaTargetDiv==1u || ((gEnumaIdleTickToggle++) % enumaTargetDiv)==0u) {\n'
        '                native_legacy_vsync_notify(this,now,mach_continuous_time(),vsyncInterval*static_cast<uint64_t>(enumaIntervalMul));\n'
        '                native_legacy_vsync_observed(1,enumaTargetHz);\n'
        '            } else {\n'
        '                __atomic_fetch_add(&enuma_vsync_idle_diag[2],1u,__ATOMIC_RELAXED);\n'
        '            }\n'
        '        } else {\n'
        '            if(gEnumaVsyncIdleDiv>1u) {\n'
        '                gEnumaVsyncIdleDiv=1u;gEnumaIdleTickToggle=0u;\n'
        '                __atomic_store_n(&enuma_vsync_idle_diag[0],vsyncHz,__ATOMIC_RELAXED);\n'
        '                __atomic_fetch_add(&enuma_vsync_idle_diag[3],1u,__ATOMIC_RELAXED);\n'
        '                uint32_t rampUs=0u;\n'
        '                if(enumaTouchNs && enumaNowNs>=enumaTouchNs && (enumaNowNs-enumaTouchNs)<100000000ULL)rampUs=static_cast<uint32_t>((enumaNowNs-enumaTouchNs)/1000ULL);\n'
        '                else if(enumaFrameNs && enumaNowNs>=enumaFrameNs && (enumaNowNs-enumaFrameNs)<100000000ULL)rampUs=static_cast<uint32_t>((enumaNowNs-enumaFrameNs)/1000ULL);\n'
        '                __atomic_store_n(&enuma_vsync_idle_diag[1],rampUs,__ATOMIC_RELAXED);\n'
        '            }\n'
        '            native_legacy_vsync_notify(this,now,mach_continuous_time(),vsyncInterval);\n'
        '            native_legacy_vsync_observed(1,vsyncHz);\n'
        '        }\n'
        '    }\n'
        '    static void vsyncFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->vsyncTick();}\n',
    )
    native_disp = one(
        native_disp,
        '        if(vsyncArmed && vsyncWanted() && vsyncTimer) {\n'
        '            native_legacy_vsync_notify(this,now,mach_continuous_time(),vsyncInterval);\n'
        '            native_legacy_vsync_observed(1,vsyncHz);\n',
        '        if(vsyncArmed && vsyncWanted() && vsyncTimer) {\n'
        '            enumaDispatchVsync(now);\n',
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
        "    static constexpr unsigned kDirectSlots=4;\n",
        "    static constexpr unsigned kDirectSlots=8;\n",
    )
    native_disp = one(
        native_disp,
        "           !nativeBgra(format,planes))return;\n",
        "           (!nativeScanoutFormat(format,planes) || nativeHalf(format,planes)))return;\n",
    )
    native_disp = one(
        native_disp,
        "        if(!gopVsyncPll) {\n"
        "            latchCoarseWake=false;\n"
        "            latchTimer->setTimeoutUS(500);\n"
        "            return;\n"
        "        }\n",
        "        if(!gopVsyncPll) {\n"
        "            latchCoarseWake=false;\n"
        "            if(initial && gopHwVblank && &sheng_dpu_vblank_arm) {\n"
        "                sheng_dpu_vblank_arm(true);\n"
        "                latchTimer->setTimeoutUS(2000);\n"
        "            } else {\n"
        "                latchTimer->setTimeoutUS(initial?500:150);\n"
        "            }\n"
        "            return;\n"
        "        }\n",
    )
    native_disp = one(
        native_disp,
        "    bool directOn=false,directBoot=true;\n",
        "    bool directOn=false,directBoot=true,bootBlanked=false,firstFramePresented=false;\n"
        "    uint32_t bootDirectFlips=0u;\n"
        "    // SM8250 DPU 6.0 QSEED3 3.0 dual-VIG hardware scaler (+0xa00 in VIG0/VIG1).\n"
        "    bool dpuScale=false,programmedScale=false,dpuUbwc=false,programmedUbwc=false;\n"
        "    volatile uint32_t *mdss=nullptr;\n"
        "    uint32_t bootMdss144=0,bootMdss150=0,bootMdss154=0;\n"
        "    uint32_t dpuPanelW=0,dpuPanelH=0,scaledW=0,scaledH=0;\n"
        "    static constexpr uint32_t kScaleWords[]={0x00,0x04,0x08,0x38,0x100,0x104,0x108,0x110,0x114,0x118,0x120,0x124,0x128,\n"
        "        0xa10,0xa14,0xa18,0xa1c,0xa20,0xa40,0xa44,0xa48,0xa90,0xa94,0xa98,0xa9c,0xa04};\n"
        "    uint32_t bootScaleWords[2][26]={};\n"
        "    uint32_t bootImgSize[2]={},bootStride[2]={},bootStride1[2]={},bootFmt[2]={},bootUnpack[2]={},bootOp[2]={},bootUbwcCtrl[2]={},bootFetchCfg[2]={};\n"
        "    static constexpr uint32_t pipeSize(uint32_t w,uint32_t h) {return (h<<16)|w;}\n"
        "    static constexpr uint32_t phaseStep(uint32_t src,uint32_t dst) {return uint32_t((uint64_t(src)<<21)/dst);}\n"
        "    void restoreScale() {\n"
        "        if(!programmedScale)return;\n"
        "        for(unsigned k=0;k<2;++k)for(unsigned j=0;j<26;++j)\n"
        "            mdp[(kVig[k]+kScaleWords[j])/4]=bootScaleWords[k][j];\n"
        "        programmedScale=false;scaledW=0;scaledH=0;\n"
        "    }\n"
        "    void scalePipe(uint32_t vig,uint32_t bootOpVal,uint32_t srcX,uint32_t srcW,uint32_t srcH,uint32_t dstW,uint32_t dstH,bool isUbwc=false) {\n"
        "        const uint32_t size=pipeSize(srcW,srcH),out=pipeSize(dstW,dstH);\n"
        "        mdp[(vig+0x08)/4]=srcX;\n"
        "        mdp[(vig+0x00)/4]=size;\n"
        "        mdp[(vig+0x04)/4]=pipeSize(srcW*2u,srcH);\n"
        "        mdp[(vig+0x38)/4]=bootOpVal|(1u<<31)|(isUbwc?1u:0u);\n"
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
        "        mdss=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());\n"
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
        "        for(unsigned k=0;k<2;++k){\n"
        "            bootImgSize[k]=mdp[(kVig[k]+0x04)/4];\n"
        "            bootStride[k]=mdp[(kVig[k]+0x24)/4];\n"
        "            bootStride1[k]=mdp[(kVig[k]+0x28)/4];\n"
        "            bootFmt[k]=mdp[(kVig[k]+0x30)/4];\n"
        "            bootUnpack[k]=mdp[(kVig[k]+0x34)/4];\n"
        "            bootOp[k]=mdp[(kVig[k]+0x38)/4];\n"
        "            bootUbwcCtrl[k]=mdp[(kVig[k]+0x44)/4];\n"
        "            bootFetchCfg[k]=mdp[(kVig[k]+0x48)/4];\n"
        "        }\n"
        "        unsigned scaleArg=0;PE_parse_boot_argn(\"dpu-scale\",&scaleArg,sizeof(scaleArg));\n"
        "        if(scaleArg!=0) {\n"
        "            PE_Video pv={};\n"
        "            if(!PE_current_console(&pv) && pv.v_width==1600 && pv.v_height==2560 && pv.v_depth==32 && !pv.v_rotate) {\n"
        "                const uint32_t half=pipeSize(800u,2560u);\n"
        "                const uint32_t s0=mdp[(kVig[0]+0x00)/4],o0=mdp[(kVig[0]+0x0c)/4];\n"
        "                const uint32_t s1=mdp[(kVig[1]+0x00)/4],o1=mdp[(kVig[1]+0x0c)/4];\n"
        "                const uint32_t lm0=mdp[(0x44000+0x04)/4]&0x3fff3fffu,lm1=mdp[(0x45000+0x04)/4]&0x3fff3fffu;\n"
        "                if(s0==half && s1==half && o0==half && o1==half && lm0==half && lm1==half) {\n"
        "                    for(unsigned k=0;k<2;++k)for(unsigned j=0;j<26;++j)\n"
        "                        bootScaleWords[k][j]=mdp[(kVig[k]+kScaleWords[j])/4];\n"
        "                    dpuScale=true;dpuPanelW=1600u;dpuPanelH=2560u;\n"
        "                    printf(\"enuma dpu-scale: QSEED3 armed (panel=1600x2560, half=0x%x)\\n\",half);\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "        unsigned ubwcArg=0;PE_parse_boot_argn(\"dpu-ubwc\",&ubwcArg,sizeof(ubwcArg));\n"
        "        if(ubwcArg!=0 && mdss) {\n"
        "            if(!gEnumaUbwcLock)gEnumaUbwcLock=IOLockAlloc();\n"
        "            const uint32_t decVer=mdss[0x058/4];\n"
        "            enuma_dpu_ubwc_diag[1]=decVer;\n"
        "            if((decVer>>24)==0x40u && gEnumaUbwcLock) {\n"
        "                bootMdss144=mdss[0x144/4];bootMdss150=mdss[0x150/4];bootMdss154=mdss[0x154/4];\n"
        "                mdss[0x144/4]=0x0000103Eu;mdss[0x150/4]=0x00000002u;mdss[0x154/4]=0x00000001u;\n"
        "                __asm__ volatile(\"dsb sy\" ::: \"memory\");\n"
        "                const uint32_t r144=mdss[0x144/4],r150=mdss[0x150/4],r154=mdss[0x154/4];\n"
        "                enuma_dpu_ubwc_diag[5]=r144;enuma_dpu_ubwc_diag[6]=r150;enuma_dpu_ubwc_diag[7]=r154;\n"
        "                if(r144==0x0000103Eu && r150==0x00000002u && r154==0x00000001u) {\n"
        "                    dpuUbwc=true;\n"
        "                    __atomic_store_n(&gEnumaDpuUbwcReady,true,__ATOMIC_RELEASE);\n"
        "                    enuma_dpu_ubwc_diag[0]=1u;\n"
        "                    printf(\"enuma dpu-ubwc: UBWC 4.0 ready decVer=0x%x mdss144=0x%x ctrl2=0x%x pred=0x%x\\n\",decVer,r144,r150,r154);\n"
        "                } else {\n"
        "                    mdss[0x144/4]=bootMdss144;mdss[0x150/4]=bootMdss150;mdss[0x154/4]=bootMdss154;\n"
        "                    __asm__ volatile(\"dsb sy\" ::: \"memory\");\n"
        "                    printf(\"enuma dpu-ubwc: readback mismatch decVer=0x%x r144=0x%x r150=0x%x r154=0x%x\\n\",decVer,r144,r150,r154);\n"
        "                }\n"
        "            } else {\n"
        "                printf(\"enuma dpu-ubwc: unsupported decVer=0x%x\\n\",decVer);\n"
        "            }\n"
        "        }\n"
        "        directOn=true;\n        __atomic_store_n(&gDirectDisplay,this,__ATOMIC_RELEASE);\n",
    )
    native_disp = one(
        native_disp,
        "    void flip(uint32_t iova,uint32_t stride) {\n"
        "        shownStride=stride;\n"
        "        for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=stride&0xffff;}\n",
        "    void flip(uint32_t iova,uint32_t stride,const DirectSlot *slot=nullptr) {\n"
        "        shownStride=stride;\n"
        "        if(slot && iova!=kBootIova && bootDirectFlips<4u) {\n"
        "            ++bootDirectFlips;\n"
        "            if(bootDirectFlips==1u && &enuma_boot_timing_mark_now)enuma_boot_timing_mark_now(20u /* ENUMA_BM_FLIP_1 */);\n"
        "            else if(bootDirectFlips==4u && &enuma_boot_timing_mark_now)enuma_boot_timing_mark_now(21u /* ENUMA_BM_FLIP_4 */);\n"
        "        }\n"
        "        uint32_t cw=0,ch=0;getDisplayDimensions(&cw,&ch);\n"
        "        const bool isUbwc=(slot!=nullptr) && slot->ubwcActive && dpuUbwc && (iova!=kBootIova);\n"
        "        const bool doScale=(iova!=kBootIova) && dpuScale && cw && ch && !(cw&1u) && (cw!=dpuPanelW || ch!=dpuPanelH);\n"
        "        const bool ubwcChanged=(isUbwc!=programmedUbwc);\n"
        "        if(&enuma_dpu_set_slot_ubwc!=nullptr) {\n"
        "            if(isUbwc && slot)enuma_dpu_set_slot_ubwc(iova,1u,slot->ubwcPixelOffset,slot->ubwcPixelPitch,slot->ubwcFlagPitch,slot->ubwcTotalBytes);\n"
        "            else enuma_dpu_set_slot_ubwc(iova,0u,0u,0u,0u,0u);\n"
        "        }\n"
        "        if(isUbwc) {\n"
        "            const uint32_t pixIova=iova+slot->ubwcPixelOffset;\n"
        "            const bool reprogram=ubwcChanged || (doScale && (!programmedScale || cw!=scaledW || ch!=scaledH));\n"
        "            for(unsigned k=0;k<2;++k) {\n"
        "                const uint32_t vig=kVig[k];\n"
        "                if(ubwcChanged) {\n"
        "                    const uint32_t uerr=mdp[(vig+0x138)/4];\n"
        "                    if(uerr){enuma_dpu_ubwc_diag[3]=enuma_dpu_ubwc_diag[3]+1u;enuma_dpu_ubwc_diag[4]=uerr;}\n"
        "                    mdp[(vig+0x138)/4]=0x80000000u;\n"
        "                }\n"
        "                mdp[(vig+0x14)/4]=pixIova;\n"
        "                mdp[(vig+0x1c)/4]=iova;\n"
        "                mdp[(vig+0x24)/4]=slot->ubwcPixelPitch;\n"
        "                mdp[(vig+0x28)/4]=slot->ubwcFlagPitch;\n"
        "                if(reprogram) {\n"
        "                    mdp[(vig+0x04)/4]=pipeSize(cw,ch);\n"
        "                    mdp[(vig+0x30)/4]=(bootFmt[k]&~(3u<<30))|(2u<<30);\n"
        "                    mdp[(vig+0x34)/4]=0x03010002u;\n"
        "                    mdp[(vig+0x44)/4]=0x40000000u;\n"
        "                    mdp[(vig+0x48)/4]=0x000C0087u;\n"
        "                    if(doScale)scalePipe(vig,bootOp[k],k?(cw/2u):0u,cw/2u,ch,dpuPanelW/2u,dpuPanelH,true);\n"
        "                    else mdp[(vig+0x38)/4]=bootOp[k]|(1u<<31)|1u;\n"
        "                }\n"
        "            }\n"
        "            if(doScale){programmedScale=true;scaledW=cw;scaledH=ch;}\n"
        "            programmedUbwc=true;\n"
        "            enuma_dpu_ubwc_diag[2]=enuma_dpu_ubwc_diag[2]+1u;\n"
        "        } else {\n"
        "            if(ubwcChanged) {\n"
        "                for(unsigned k=0;k<2;++k) {\n"
        "                    const uint32_t vig=kVig[k];\n"
        "                    const uint32_t uerr=mdp[(vig+0x138)/4];\n"
        "                    if(uerr){enuma_dpu_ubwc_diag[3]=enuma_dpu_ubwc_diag[3]+1u;enuma_dpu_ubwc_diag[4]=uerr;}\n"
        "                    mdp[(vig+0x138)/4]=0x80000000u;\n"
        "                    mdp[(vig+0x38)/4]=bootOp[k];\n"
        "                    mdp[(vig+0x1c)/4]=0u;\n"
        "                    mdp[(vig+0x28)/4]=bootStride1[k];\n"
        "                    mdp[(vig+0x30)/4]=bootFmt[k];\n"
        "                    mdp[(vig+0x34)/4]=bootUnpack[k];\n"
        "                    mdp[(vig+0x44)/4]=bootUbwcCtrl[k];\n"
        "                    mdp[(vig+0x48)/4]=bootFetchCfg[k];\n"
        "                    mdp[(vig+0x04)/4]=bootImgSize[k];\n"
        "                }\n"
        "                programmedUbwc=false;\n"
        "            }\n"
        "            if(doScale) {\n"
        "                const bool reprogram=!programmedScale || cw!=scaledW || ch!=scaledH || ubwcChanged;\n"
        "                for(unsigned k=0;k<2;++k) {\n"
        "                    const uint32_t vig=kVig[k];\n"
        "                    mdp[(vig+0x14)/4]=iova;\n"
        "                    mdp[(vig+0x24)/4]=(bootStride[k]&0xffff0000u)|(stride&0xffffu);\n"
        "                    if(reprogram)scalePipe(vig,bootOp[k],k?(cw/2u):0u,cw/2u,ch,dpuPanelW/2u,dpuPanelH,false);\n"
        "                }\n"
        "                programmedScale=true;scaledW=cw;scaledH=ch;\n"
        "            } else {\n"
        "                restoreScale();\n"
        "                for(unsigned k=0;k<2;++k){mdp[(kVig[k]+0x14)/4]=iova;mdp[(kVig[k]+0x24)/4]=(bootStride[k]&0xffff0000u)|(stride&0xffffu);}\n"
        "            }\n"
        "        }\n",
    )
    native_disp = one(
        native_disp,
        "    struct DirectSlot {OSObject *surface;IOMemoryDescriptor *memory;uint32_t iova;uint64_t used,physical,midPhysical,lastPhysical;};\n",
        "    struct DirectSlot {OSObject *surface;IOMemoryDescriptor *memory;IOMemoryDescriptor *compMemory;uint32_t iova;uint64_t used,physical,midPhysical,lastPhysical,anchorPhysical;bool ubwcActive;uint32_t ubwcPixelOffset,ubwcPixelPitch,ubwcFlagPitch,ubwcTotalBytes;bool stale;};\n",
    )
    native_disp = one(
        native_disp,
        '        if(!directBoot && mdp && directSlots[entry].iova && mdp[(kVig[0]+0x14)/4]==directSlots[entry].iova)\n',
        '        if(!directBoot && mdp && directSlots[entry].iova && mdp[(kVig[0]+0x14)/4]==directSlots[entry].iova+(directSlots[entry].ubwcActive?directSlots[entry].ubwcPixelOffset:0u))\n',
    )
    native_disp = one(
        native_disp,
        "        for(unsigned k=0;k<kDirectSlots;++k)if(directSlots[k].surface==surface && directSlots[k].memory==memory){directSlots[k].used=directClock;return int(k);}\n"
        "        for(unsigned k=0;k<kDirectSlots;++k) {\n"
        "            if(int(k)==shownSlot || int(k)==pendingSlot || int(k)==stagedSlot || snapshotPin.isPinnedSlot(int(k)))continue;\n"
        "            if(pick<0 || !directSlots[k].surface || (directSlots[pick].surface && directSlots[k].used<directSlots[pick].used))pick=int(k);\n"
        "        }\n"
        "        if(pick<0)return -1;\n"
        "        DirectSlot &slot=directSlots[pick];\n"
        "        if(slot.surface) {\n"
        "            slot.memory->complete();OSSafeReleaseNULL(slot.memory);OSSafeReleaseNULL(slot.surface);\n"
        "            native_legacy_direct[6]=native_legacy_direct[6]+1;\n"
        "        }\n"
        "        if(memory->getLength()>8192ull*4096 || memory->prepare()!=kIOReturnSuccess){native_legacy_direct[2]=native_legacy_direct[2]+1;return -1;}\n"
        "        unsigned count=0;bool ok=true;\n"
        "        for(IOByteCount offset=0;offset<memory->getLength() && ok;) {\n"
        "            IOByteCount length=0;\n"
        "            const addr64_t pa=memory->getPhysicalSegment(offset,&length,kIOMemoryMapperNone);\n"
        "            if(!pa || (pa&0xfff) || !length){ok=false;break;}\n"
        "            for(IOByteCount at=0;at<length && offset+at<memory->getLength();at+=4096)directPages[count++]=pa+at;\n"
        "            offset+=length;\n"
        "        }\n"
        "        const uint32_t iova=ok?native_ufs_dpu_map(unsigned(pick),directPages,count):0;\n"
        "        if(!iova){memory->complete();native_legacy_direct[2]=native_legacy_direct[2]+1;return -1;}\n"
        "        surface->retain();memory->retain();\n"
        "        const uint64_t firstPa=count?directPages[0]:0;\n"
        "        const uint64_t midPa=count?directPages[count/2]:0;\n"
        "        const uint64_t lastPa=count?directPages[count-1]:0;\n"
        "        slot={surface,memory,iova,directClock,firstPa,midPa,lastPa};\n",
        "        int hitIdx=-1;\n"
        "        for(unsigned k=0;k<kDirectSlots;++k)if(!directSlots[k].stale && directSlots[k].surface==surface && directSlots[k].memory==memory){hitIdx=int(k);break;}\n"
        "        IOMemoryDescriptor *compMem=nullptr;\n"
        "        uint32_t ubwcTotal=0,ubwcOff=0,ubwcPitch=0,ubwcFpitch=0;\n"
        "        bool hasUbwc=false,queriedUbwc=false;\n"
        "        if(hitIdx>=0 && dpuUbwc && directSlots[hitIdx].anchorPhysical) {\n"
        "            if(enumaUbwcMatches(directSlots[hitIdx].anchorPhysical,directSlots[hitIdx].ubwcActive,directSlots[hitIdx].compMemory,directSlots[hitIdx].ubwcPixelOffset,directSlots[hitIdx].ubwcPixelPitch,directSlots[hitIdx].ubwcFlagPitch,directSlots[hitIdx].ubwcTotalBytes)) {\n"
        "                directSlots[hitIdx].used=directClock;return hitIdx;\n"
        "            }\n"
        "            hasUbwc=enumaUbwcRetain(directSlots[hitIdx].anchorPhysical,&compMem,&ubwcTotal,&ubwcOff,&ubwcPitch,&ubwcFpitch);\n"
        "            queriedUbwc=true;\n"
        "            if(directSlots[hitIdx].ubwcActive==hasUbwc && directSlots[hitIdx].compMemory==compMem && directSlots[hitIdx].ubwcPixelOffset==ubwcOff && directSlots[hitIdx].ubwcPixelPitch==ubwcPitch && directSlots[hitIdx].ubwcFlagPitch==ubwcFpitch && directSlots[hitIdx].ubwcTotalBytes==ubwcTotal) {\n"
        "                if(compMem){compMem->complete();compMem->release();}\n"
        "                directSlots[hitIdx].used=directClock;return hitIdx;\n"
        "            }\n"
        "            if(hitIdx!=shownSlot && hitIdx!=pendingSlot && hitIdx!=stagedSlot && !snapshotPin.isPinnedSlot(hitIdx)) {\n"
        "                pick=hitIdx;\n"
        "            }\n"
        "        } else if(hitIdx>=0) {\n"
        "            directSlots[hitIdx].used=directClock;return hitIdx;\n"
        "        }\n"
        "        if(pick<0) {\n"
        "            for(unsigned k=0;k<kDirectSlots;++k) {\n"
        "                if(int(k)==shownSlot || int(k)==pendingSlot || int(k)==stagedSlot || snapshotPin.isPinnedSlot(int(k)))continue;\n"
        "                if(pick<0 || !directSlots[k].surface || (directSlots[pick].surface && directSlots[k].used<directSlots[pick].used))pick=int(k);\n"
        "            }\n"
        "        }\n"
        "        if(pick<0){if(compMem){compMem->complete();compMem->release();}return -1;}\n"
        "        DirectSlot &slot=directSlots[pick];\n"
        "        if(slot.surface) {\n"
        "            if(slot.compMemory){slot.compMemory->complete();OSSafeReleaseNULL(slot.compMemory);}\n"
        "            slot.memory->complete();OSSafeReleaseNULL(slot.memory);OSSafeReleaseNULL(slot.surface);\n"
        "            slot={};\n"
        "            __atomic_store_n(&gEnumaScanoutSlotPa[pick],0ULL,__ATOMIC_RELEASE);\n"
        "            native_legacy_direct[6]=native_legacy_direct[6]+1;\n"
        "        }\n"
        "        if(memory->getLength()>8192ull*4096 || memory->prepare()!=kIOReturnSuccess){if(compMem){compMem->complete();compMem->release();}native_legacy_direct[2]=native_legacy_direct[2]+1;return -1;}\n"
        "        IOByteCount aLen=0;\n"
        "        const uint64_t anchorPa=memory->getPhysicalSegment(0,&aLen,kIOMemoryMapperNone);\n"
        "        if(!queriedUbwc && dpuUbwc && anchorPa) {\n"
        "            hasUbwc=enumaUbwcRetain(anchorPa,&compMem,&ubwcTotal,&ubwcOff,&ubwcPitch,&ubwcFpitch);\n"
        "        }\n"
        "        IOMemoryDescriptor *mapMem=compMem?compMem:memory;\n"
        "        if(mapMem->getLength()>8192ull*4096 || (hasUbwc && mapMem->getLength()<ubwcTotal)) {\n"
        "            if(compMem){compMem->complete();compMem->release();compMem=nullptr;}\n"
        "            hasUbwc=false;ubwcTotal=ubwcOff=ubwcPitch=ubwcFpitch=0;mapMem=memory;\n"
        "        }\n"
        "        unsigned count=0;bool ok=true;\n"
        "        for(IOByteCount offset=0;offset<mapMem->getLength() && ok;) {\n"
        "            IOByteCount length=0;\n"
        "            const addr64_t pa=mapMem->getPhysicalSegment(offset,&length,kIOMemoryMapperNone);\n"
        "            if(!pa || (pa&0xfff) || !length){ok=false;break;}\n"
        "            for(IOByteCount at=0;at<length && offset+at<mapMem->getLength();at+=4096)directPages[count++]=pa+at;\n"
        "            offset+=length;\n"
        "        }\n"
        "        const uint32_t iova=ok?native_ufs_dpu_map(unsigned(pick),directPages,count):0;\n"
        "        if(!iova){if(compMem){compMem->complete();compMem->release();}memory->complete();native_legacy_direct[2]=native_legacy_direct[2]+1;return -1;}\n"
        "        surface->retain();memory->retain();\n"
        "        const uint64_t firstPa=count?directPages[0]:0;\n"
        "        const uint64_t midPa=count?directPages[count/2]:0;\n"
        "        const uint64_t lastPa=count?directPages[count-1]:0;\n"
        "        if(hitIdx>=0 && hitIdx!=pick){directSlots[hitIdx].stale=true;directSlots[hitIdx].used=0;}\n"
        "        slot={surface,memory,compMem,iova,directClock,firstPa,midPa,lastPa,anchorPa,hasUbwc,ubwcOff,ubwcPitch,ubwcFpitch,ubwcTotal,false};\n"
        "        __atomic_store_n(&gEnumaScanoutSlotPa[pick],anchorPa,__ATOMIC_RELEASE);\n",
    )
    native_disp = one(
        native_disp,
        "        flip(directSlots[slot].iova,stride);directBoot=false;\n",
        "        flip(directSlots[slot].iova,stride,&directSlots[slot]);directBoot=false;\n"
        "        if(!firstFramePresented){firstFramePresented=true;clearBootFramebufferOnce();}\n",
    )
    native_disp = one(
        native_disp,
        "                flip(directSlots[slot].iova,uint32_t(sourceStride));directBoot=false;\n",
        "                flip(directSlots[slot].iova,uint32_t(sourceStride),&directSlots[slot]);directBoot=false;\n"
        "                if(!firstFramePresented){firstFramePresented=true;clearBootFramebufferOnce();}\n",
    )
    native_disp = one(
        native_disp,
        "        flip(kBootIova,kBootStride);directBoot=true;shownSlot=-1;\n",
        "        flip(kBootIova,kBootStride,nullptr);directBoot=true;shownSlot=-1;\n",
    )
    native_disp = one(
        native_disp,
        "            sampleSurfaceDigest(directSlots[stagedSlot].memory,stagedStride,width,height,\n"
        "                                &stagedContentHash,&stagedObs5FrameId,&obs5Valid,&readErr);\n",
        "            if(!directSlots[stagedSlot].ubwcActive)\n"
        "                sampleSurfaceDigest(directSlots[stagedSlot].memory,stagedStride,width,height,\n"
        "                                    &stagedContentHash,&stagedObs5FrameId,&obs5Valid,&readErr);\n",
    )
    native_disp = one(
        native_disp,
        "                    sampleSurfaceDigest(directSlots[slot].memory, sourceStride, width, height,\n"
        "                                        &pendingContentHash, &pendingObs5FrameId, &obs5Valid, &readErr);\n",
        "                    if(!directSlots[slot].ubwcActive)\n"
        "                        sampleSurfaceDigest(directSlots[slot].memory, sourceStride, width, height,\n"
        "                                            &pendingContentHash, &pendingObs5FrameId, &obs5Valid, &readErr);\n",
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
        "    void clearBootFramebufferOnce() {\n"
        "        if(!bootBlanked && bootMapping) {\n"
        "            PE_Video pv={};\n"
        "            if(!PE_current_console(&pv) && pv.v_width && pv.v_height && native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),pv.v_rowBytes,(uint32_t)pv.v_width,(uint32_t)pv.v_height,0xFF000000U)) {\n"
        '                __asm__ volatile("dsb sy" ::: "memory");\n'
        "                shadowValid=false;bootBlanked=true;\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    void blankToBoot() {\n"
        "        clearBootFramebufferOnce();\n"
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
        "                    if(native_legacy_rect_in_bounds(srcRect,surfW,surfH) &&\n"
        "                       nativeScanoutFormat(format,planes) &&\n"
        "                       memory && memory->metaCast(\"IOMemoryDescriptor\") &&\n"
        "                       native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,\n"
        "                           native_legacy_surface_stride(surface),\n"
        "                           native_legacy_surface_allocation(surface),memory->getLength())) {",
        "                    if(native_legacy_rect_in_bounds(srcRect,surfW,surfH) &&\n"
        "                       nativeScanoutFormat(format,planes) &&\n"
        "                       (!directOn || (!nativeHalf(format,planes) &&\n"
        "                           native_legacy_is_full_rect(srcRect,width,height) &&\n"
        "                           native_legacy_is_full_rect(dstRect,width,height) &&\n"
        "                           surfW>=width && surfH>=height)) &&\n"
        "                       memory && memory->metaCast(\"IOMemoryDescriptor\") &&\n"
        "                       native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,\n"
        "                           native_legacy_surface_stride(surface),\n"
        "                           native_legacy_surface_allocation(surface),memory->getLength())) {",
    )
    native_disp = one(
        native_disp,
        "        const OriginalLegacySwapRequest *request=pendingSwapRequest();\n"
        "        if(!request || !isValidated(request)){stat(4);return;}\n",
        "        const OriginalLegacySwapRequest *request=pendingSwapRequest();\n"
        "        if(!request){stat(4);return;}\n"
        "        // gts7xlwifi head-drop: retire unvalidated head swap unshown so rejected frames never stall the queue.\n"
        "        if(!isValidated(request)) {\n"
        "            if(retireSwap(request,true,0)){rekick=true;}\n"
        "            stat(4);return;\n"
        "        }\n",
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
        "            if(&enuma_gnss_set_display)enuma_gnss_set_display(ordinal!=0?1:0);\n"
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
        "            if(!firstFramePresented) {\n"
        "                liveCopy.complete();\n"
        "                transferred=true;\n"
        "                noteScanTaken(request,&scanBlank);\n"
        "                stat(8);note(8,-1,request);\n"
        "                native_legacy_transfer_observed(kIOReturnSuccess,request,blankLength);\n"
        "                finishTransfer(request,false,mach_absolute_time());\n"
        "                return;\n"
        "            }\n"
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
        "        noteSurface(surface,memory);\n",
        "",
    )
    kick = one(
        kick,
        "                noteScanTaken(request,directSlots[slot].memory);\n"
        "                native_legacy_swap_stage(1);\n",
        "                noteSurface(surface,memory);\n"
        "                noteScanTaken(request,directSlots[slot].memory);\n"
        "                if(liveCopy.begin(&video)) liveCopy.complete();\n"
        "                native_legacy_swap_stage(1);\n",
    )
    kick = one(
        kick,
        "        if(nativeFull && !gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height,half?halfOfferFormat():NGP_BGRX8888)) {\n",
        "        if(nativeFull && !gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height,half?halfOfferFormat():NGP_BGRX8888)) {\n"
        "            if(liveCopy.begin(&video)) liveCopy.complete();\n"
        "            bootBlanked=false;firstFramePresented=true;\n",
    )
    # Never expose stale UEFI Apple logo on non-direct fallback inside kickOnce()
    kick = one(
        kick,
        "        if(&sheng_display_standby_wait_awake)sheng_display_standby_wait_awake();\n"
        "        directToBoot();\n"
        "        noteScanTaken(request,&scanBlank);\n",
        "        if(&sheng_display_standby_wait_awake)sheng_display_standby_wait_awake();\n"
        "        if(!directBoot && !bootBlanked && bootMapping) {\n"
        "            PE_Video pv={};\n"
        "            if(!PE_current_console(&pv) && pv.v_width && pv.v_height &&\n"
        "               native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n"
        "                   bootMapping->getLength(),pv.v_rowBytes,(uint32_t)pv.v_width,(uint32_t)pv.v_height,0xFF000000U)) {\n"
        '                __asm__ volatile("dsb sy" ::: "memory");\n'
        "                shadowValid=false;bootBlanked=true;\n"
        "            }\n"
        "        }\n"
        "        directToBoot();\n"
        "        noteScanTaken(request,&scanBlank);\n",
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
        "            bootBlanked=false;firstFramePresented=true;shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(half?9:8);obsPath(half?5:4);\n",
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
        "            bootBlanked=false;firstFramePresented=true;shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(9);\n",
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
        "        bootBlanked=false;firstFramePresented=true;OSSafeReleaseNULL(source);transferred=true;countFormat(8);obsPath(4);\n",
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
        "            if(reason==5){gPanelBlanked=true;__atomic_store_n(&native_legacy_panel_off,1u,__ATOMIC_RELEASE);}\n",
        "            if(reason==5 && firstFramePresented){gPanelBlanked=true;__atomic_store_n(&native_legacy_panel_off,1u,__ATOMIC_RELEASE);}\n",
    )
    native_disp = one(
        native_disp,
        "        native_legacy_swap_validation_observed(accepted,reason,request,surface);return accepted;\n",
        "        enuma_bp_display_mark(accepted ? ENUMA_DISPLAY_VALIDATE_ACCEPT : ENUMA_DISPLAY_VALIDATE_REJECT);\n"
        "        if(!accepted && request) {\n"
        "            auto rb=reinterpret_cast<const unsigned char *>(request);\n"
        "            uint32_t rw=0,rh=0,ro=0,rsW=0,rsH=0,rdW=0;\n"
        "            memcpy(&ro,rb+kRequestOptions,4);memcpy(&rsW,rb+kRequestRect0+8,4);memcpy(&rsH,rb+kRequestRect0+12,4);memcpy(&rdW,rb+kRequestRect1+8,4);\n"
        "            if(surface){rw=(uint32_t)native_legacy_surface_width(surface);rh=(uint32_t)native_legacy_surface_height(surface);}\n"
        "            enuma_disp_rej_diag[0]=enuma_disp_rej_diag[0]+1u;\n"
        "            enuma_disp_rej_diag[1]=reason;enuma_disp_rej_diag[2]=ro;\n"
        "            enuma_disp_rej_diag[3]=rw;enuma_disp_rej_diag[4]=rh;\n"
        "            enuma_disp_rej_diag[5]=rsW;enuma_disp_rej_diag[6]=rsH;enuma_disp_rej_diag[7]=rdW;\n"
        "        }\n"
        "        if(accepted && reason==0 && request) {\n"
        "            auto rb=reinterpret_cast<const unsigned char *>(request);\n"
        "            uint32_t h[4]={},mk[3]={},sr[4]={},dr[4]={};\n"
        "            memcpy(h,rb,16);memcpy(mk,rb+kRequestMasks,12);memcpy(sr,rb+kRequestRect0,16);memcpy(dr,rb+kRequestRect1,16);\n"
        "            for(unsigned i=0;i<4;++i)enuma_disp_last_diag[i]=h[i];\n"
        "            for(unsigned i=0;i<3;++i)enuma_disp_last_diag[4+i]=mk[i];\n"
        "            for(unsigned i=0;i<4;++i)enuma_disp_last_diag[7+i]=sr[i];\n"
        "            for(unsigned i=0;i<4;++i)enuma_disp_last_diag[11+i]=dr[i];\n"
        "            uint32_t sw=0,sh=0;\n"
        "            if(surface){sw=(uint32_t)native_legacy_surface_width(surface);sh=(uint32_t)native_legacy_surface_height(surface);}\n"
        "            enuma_disp_last_diag[15]=(sw<<16)|(sh&0xffffu);\n"
        "        }\n"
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
        'void enuma_cpufreq_start(void) __attribute__((weak_import));\n'
        'void enuma_usb_cdc_start(void) __attribute__((weak_import));',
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
        "    enuma_legacy_stage = 2;\n",
        "    enuma_legacy_stage = 2;\n    if (&enuma_cpufreq_start) enuma_cpufreq_start();\n    if (&enuma_usb_cdc_start) enuma_usb_cdc_start();\n",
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
