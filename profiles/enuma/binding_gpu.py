#!/usr/bin/env python3
"""Build the gpu-binding archive against generated XNU objects and headers."""

import json
import runpy
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bindings_common import (
    BASE,
    DEVICE,
    compile_c,
    late_globalize,
    one,
    require,
    run,
    run_cli,
    sha,
    with_diag_level,
)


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
    mem_hdr = out / "NativeAdrenoMemory.h"
    mem_hdr_txt = one(
        mem_hdr.read_text(),
        "    bool imported() const {return imported_!=nullptr;}\n",
        "    bool imported() const {return imported_!=nullptr;}\n"
        "    IOMemoryDescriptor *importedDescriptor() const {return imported_;}\n",
    )
    mem_hdr.write_text(mem_hdr_txt)
    shutil.copyfile(gpu_dir / "NativeAdrenoGpuContext.h", out / "NativeAdrenoGpuContext.h")
    shutil.copyfile(gpu_dir / "EnumaGpuPurgeCore.h", out / "EnumaGpuPurgeCore.h")
    shutil.copyfile(gpu_dir / "EnumaGpuBoReclaimCore.h", out / "EnumaGpuBoReclaimCore.h")
    shutil.copyfile(gpu_dir / "EnumaGpuHurryPolicy.h", out / "EnumaGpuHurryPolicy.h")
    shutil.copyfile(DEVICE / "package/power/EnumaFreqOptPolicy.h", out / "EnumaFreqOptPolicy.h")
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
            # 3. Wave 2B (#33): GPU VRAM ledger accounting (xnu-10063: options=0, no VM_LEDGER_FLAG_FROM_KERNEL).
            #    Called strictly before prepare() on pageable client BOs so Jetsam sees real graphics footprint.
            mem_src = one(
                mem_src,
                "static IOBufferMemoryDescriptor *systemDescriptor(size_t bytes,bool write_combined,uint64_t *made=nullptr,uint64_t *wired=nullptr)\n"
                "{\n"
                "    IOOptionBits options=static_cast<IOOptionBits>(kIODirectionInOut)|static_cast<IOOptionBits>(kIOMemoryMapperNone)|\n"
                "        static_cast<IOOptionBits>(kIOMemoryPageable);\n"
                "    if(write_combined)options|=kIOMapWriteCombineCache;\n",
                'extern "C" volatile uint32_t enuma_gpu_mem_diag[4] = {0u, 0u, 0u, 0u}; // [0]credit_ok [1]credit_err [2]guard_deny [3]last_err\n'
                "static IOBufferMemoryDescriptor *systemDescriptor(size_t bytes,bool write_combined,uint64_t *made=nullptr,uint64_t *wired=nullptr)\n"
                "{\n"
                "    static uint32_t ledgerMode = UINT32_MAX;\n"
                '    if(ledgerMode == UINT32_MAX) { ledgerMode = 1u; PE_parse_boot_argn("enuma-gpu-ledger", &ledgerMode, sizeof(ledgerMode)); }\n'
                "    IOOptionBits options=static_cast<IOOptionBits>(kIODirectionInOut)|static_cast<IOOptionBits>(kIOMemoryMapperNone)|\n"
                "        static_cast<IOOptionBits>(kIOMemoryPageable);\n"
                "    if(ledgerMode != 0u)options|=kIOMemoryPurgeable;\n"
                "    if(write_combined)options|=kIOMapWriteCombineCache;\n",
            )
            mem_src = one(
                mem_src,
                "    if(descriptor && descriptor->prepare()!=kIOReturnSuccess) {descriptor->release();descriptor=nullptr;}\n",
                "    if(descriptor) {\n"
                "        if(ledgerMode != 0u && current_task() != kernel_task) {\n"
                "            const IOReturn lkr = descriptor->setOwnership(current_task(), kIOMemoryLedgerTagGraphics, 0);\n"
                "            if(lkr == kIOReturnSuccess) __atomic_add_fetch(&enuma_gpu_mem_diag[0], 1u, __ATOMIC_RELAXED);\n"
                "            else { __atomic_add_fetch(&enuma_gpu_mem_diag[1], 1u, __ATOMIC_RELAXED); enuma_gpu_mem_diag[3] = static_cast<uint32_t>(lkr); }\n"
                "        }\n"
                "        if(descriptor->prepare()!=kIOReturnSuccess) {descriptor->release();descriptor=nullptr;}\n"
                "    }\n",
            )
            src_path = out / name
            src_path.write_text(mem_src)
        elif name == "NativeAdrenoVm.cpp":
            vm_src = src_path.read_text()
            # Temporarily restored in v101 to bisect v100 stall vs torch535/1536.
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
                '    const uint32_t d0  = __atomic_load_n(fp + 1, __ATOMIC_ACQUIRE);\n'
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
                '/* Wave 6.5 (#69): lock-free Jetsam notification + independent worker GPU reclaim. */\n'
                '#include "EnumaGpuPurgeCore.h"\n'
                'extern "C" void enuma_gpu_dcvs_kick(void) __attribute__((weak));\n'
                'static struct enuma_gpu_purge_state gEnumaGpuPurgeState = {};\n'
                '/* Called from Jetsam/memorystatus_thread: 100% lock-free, never touches g.lock. */\n'
                'static volatile uint32_t gEnumaGpuPurgeEvt = 0u;\n'
                'static volatile uint32_t gEnumaGpuPurgeUrgent = 0u;\n'
                'static volatile uint32_t gEnumaGpuPurgeWorkerInit = 0u;\n'
                'static void enuma_gpu_purge_exec_once(bool urgent)\n'
                '{\n'
                '    if (!__atomic_load_n(&g.published, __ATOMIC_ACQUIRE) || !g.submit || !g.lock) return;\n'
                '    if (!urgent && enuma_gpu_purge_should_defer(__atomic_load_n(&native_adreno_metal_diag.inflight, __ATOMIC_RELAXED) != 0u, false)) return;\n'
                '    if (!enuma_gpu_purge_consume_pending(&gEnumaGpuPurgeState)) return;\n'
                '    if (!IOLockTryLock(g.lock)) {\n'
                '        (void)enuma_gpu_purge_requeue_busy(&gEnumaGpuPurgeState);\n'
                '        return;\n'
                '    }\n'
                '    if (g.retire_in_flight) {\n'
                '        IOLockUnlock(g.lock);\n'
                '        (void)enuma_gpu_purge_requeue_busy(&gEnumaGpuPurgeState);\n'
                '        return;\n'
                '    }\n'
                '    uint64_t objs = 0u, bytes = 0u;\n'
                '    NativeAdrenoSubmit::RetireBatch batch{};\n'
                '    const IOReturn st = g.submit->beginRetireCompleted(&batch);\n'
                '    objs += batch.inline_retired;\n'
                '    if (st == kIOReturnSuccess && batch.acquire_count > 0u) {\n'
                '        g.retire_in_flight = true;\n'
                '        IOLockUnlock(g.lock);\n'
                '        for (size_t i = 0; i < batch.acquire_count; ++i) {\n'
                '            auto &it = batch.acquires[i];\n'
                '            it.status = it.memory->acquireDeviceWrites(it.offset, it.bytes, NativeAdrenoPhaseComplete);\n'
                '            bytes += it.bytes;\n'
                '            ++objs;\n'
                '        }\n'
                '        IOLockLock(g.lock);\n'
                '        (void)g.submit->finishRetireCompleted(batch);\n'
                '        publishSharedStatus();\n'
                '        g.retire_in_flight = false;\n'
                '        IOLockWakeup(g.lock, &g.retire_in_flight, false);\n'
                '        (void)wakeReadyWaitersLocked();\n'
                '    }\n'
                '    IOLockUnlock(g.lock);\n'
                '    enuma_gpu_purge_record_work(&gEnumaGpuPurgeState, objs, bytes, false);\n'
                '}\n'
                'static void enuma_gpu_purge_worker(void *, wait_result_t)\n'
                '{\n'
                '    for (;;) {\n'
                '        const uint32_t seen = __atomic_load_n(&gEnumaGpuPurgeEvt, __ATOMIC_SEQ_CST);\n'
                '        const bool urgent = (__atomic_exchange_n(&gEnumaGpuPurgeUrgent, 0u, __ATOMIC_ACQ_REL) != 0u);\n'
                '        if (__atomic_load_n(&gEnumaGpuPurgeState.pending, __ATOMIC_ACQUIRE) != 0u) {\n'
                '            enuma_gpu_purge_exec_once(urgent);\n'
                '        }\n'
                '        assert_wait(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gEnumaGpuPurgeEvt)), THREAD_UNINT);\n'
                '        if (__atomic_load_n(&gEnumaGpuPurgeEvt, __ATOMIC_SEQ_CST) != seen) {\n'
                '            clear_wait(current_thread(), THREAD_AWAKENED);\n'
                '        } else {\n'
                '            thread_block(THREAD_CONTINUE_NULL);\n'
                '        }\n'
                '    }\n'
                '}\n'
                'static void enuma_gpu_purge_ensure_worker(void)\n'
                '{\n'
                '    uint32_t expected = 0u;\n'
                '    if (!__atomic_compare_exchange_n(&gEnumaGpuPurgeWorkerInit, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;\n'
                '    thread_t th = THREAD_NULL;\n'
                '    if (kernel_thread_start(enuma_gpu_purge_worker, nullptr, &th) == KERN_SUCCESS && th) {\n'
                '        thread_deallocate(th);\n'
                '        __atomic_store_n(&gEnumaGpuPurgeWorkerInit, 2u, __ATOMIC_RELEASE);\n'
                '    } else {\n'
                '        __atomic_store_n(&gEnumaGpuPurgeWorkerInit, 0u, __ATOMIC_RELEASE);\n'
                '    }\n'
                '}\n'
                'extern "C" uint64_t enuma_gpu_jetsam_reclaim(void)\n'
                '{\n'
                '    if (!__atomic_load_n(&g.published, __ATOMIC_ACQUIRE)) return 0u;\n'
                '    uint64_t now_ns = 0ULL;\n'
                '    absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);\n'
                '    if (enuma_gpu_purge_request(&gEnumaGpuPurgeState, now_ns, ENUMA_GPU_PURGE_MIN_INTERVAL_NS)) {\n'
                '        __atomic_store_n(&gEnumaGpuPurgeUrgent, 1u, __ATOMIC_RELEASE);\n'
                '        __atomic_fetch_add(&gEnumaGpuPurgeEvt, 1u, __ATOMIC_SEQ_CST);\n'
                '        thread_wakeup_one(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gEnumaGpuPurgeEvt)));\n'
                '    }\n'
                '    return 0u;\n'
                '}\n'
                '/* Wave 14 P2-7: DCVS thread only notifies the decoupled purge worker (no g.lock here). */\n'
                'extern "C" void enuma_gpu_run_pending_purge(void)\n'
                '{\n'
                '    if (!__atomic_load_n(&g.published, __ATOMIC_ACQUIRE)) return;\n'
                '    if (__atomic_load_n(&gEnumaGpuPurgeState.pending, __ATOMIC_ACQUIRE) == 0u) return;\n'
                '    enuma_gpu_purge_ensure_worker();\n'
                '    if (enuma_gpu_purge_should_defer(__atomic_load_n(&native_adreno_metal_diag.inflight, __ATOMIC_RELAXED) != 0u,\n'
                '                                     __atomic_load_n(&gEnumaGpuPurgeUrgent, __ATOMIC_RELAXED) != 0u)) return;\n'
                '    __atomic_fetch_add(&gEnumaGpuPurgeEvt, 1u, __ATOMIC_SEQ_CST);\n'
                '    thread_wakeup_one(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gEnumaGpuPurgeEvt)));\n'
                '}\n'
                'extern "C" void enuma_gpu_get_purge_stats(uint64_t out[5])\n'
                '{\n'
                '    if (!out) return;\n'
                '    out[0] = __atomic_load_n(&gEnumaGpuPurgeState.calls, __ATOMIC_RELAXED);\n'
                '    out[1] = __atomic_load_n(&gEnumaGpuPurgeState.reclaimed_objs, __ATOMIC_RELAXED);\n'
                '    out[2] = __atomic_load_n(&gEnumaGpuPurgeState.reclaimed_bytes, __ATOMIC_RELAXED);\n'
                '    out[3] = __atomic_load_n(&gEnumaGpuPurgeState.busy_skips, __ATOMIC_RELAXED);\n'
                '    out[4] = __atomic_load_n(&gEnumaGpuPurgeState.throttled_skips, __ATOMIC_RELAXED);\n'
                '}\n'
                '/* #59: Asynchronous bounded batch reclaim queue for BoFree page unwire/free.\n'
                ' * Lock ordering: gBoReclaimLock is NEVER nested with g.lock, and discardSystem()\n'
                ' * ALWAYS executes outside gBoReclaimLock. enuma_gpu_jetsam_reclaim() stays lock-free. */\n'
                '#include "EnumaGpuBoReclaimCore.h"\n'
                'static IOLock *gBoReclaimLock = nullptr;\n'
                'static NativeAdrenoSystemPages gBoReclaimSlots[ENUMA_BO_RECLAIM_CAP] = {};\n'
                'static struct enuma_bo_reclaim_ring gBoReclaimRing = {};\n'
                'static uint32_t gBoReclaimInitState = 0u;\n'
                'static uint32_t gBoReclaimWakeToken = 0u;\n'
                'static void enuma_bo_reclaim_worker(void *, wait_result_t)\n'
                '{\n'
                '    NativeAdrenoSystemPages batch[ENUMA_BO_RECLAIM_BATCH] = {};\n'
                '    for (;;) {\n'
                '        uint32_t n = 0u;\n'
                '        IOLockLock(gBoReclaimLock);\n'
                '        while (gBoReclaimRing.count == 0u) {\n'
                '            IOLockSleep(gBoReclaimLock, &gBoReclaimWakeToken, THREAD_UNINT);\n'
                '        }\n'
                '        while (n < ENUMA_BO_RECLAIM_BATCH && gBoReclaimRing.count > 0u) {\n'
                '            const uint32_t peek = gBoReclaimRing.head;\n'
                '            const uint64_t bytes = gBoReclaimSlots[peek].bytes;\n'
                '            uint32_t slot = 0u;\n'
                '            if (!enuma_bo_reclaim_pop_slot(&gBoReclaimRing, bytes, &slot)) break;\n'
                '            batch[n++] = gBoReclaimSlots[slot];\n'
                '            gBoReclaimSlots[slot] = NativeAdrenoSystemPages{};\n'
                '        }\n'
                '        IOLockUnlock(gBoReclaimLock);\n'
                '        uint64_t batch_bytes = 0ULL;\n'
                '        for (uint32_t i = 0u; i < n; ++i) {\n'
                '            batch_bytes += batch[i].bytes;\n'
                '            NativeAdrenoMemory::discardSystem(&batch[i]);\n'
                '        }\n'
                '        if (batch_bytes != 0ULL) {\n'
                '            IOLockLock(gBoReclaimLock);\n'
                '            enuma_bo_reclaim_finish(&gBoReclaimRing, batch_bytes);\n'
                '            IOLockUnlock(gBoReclaimLock);\n'
                '        }\n'
                '    }\n'
                '}\n'
                'static bool enuma_bo_reclaim_ensure_started(void)\n'
                '{\n'
                '    if (__atomic_load_n(&gBoReclaimInitState, __ATOMIC_ACQUIRE) == 2u) return true;\n'
                '    uint32_t expected = 0u;\n'
                '    if (!__atomic_compare_exchange_n(&gBoReclaimInitState, &expected, 1u,\n'
                '                                     false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {\n'
                '        return false;\n'
                '    }\n'
                '    enuma_bo_reclaim_init(&gBoReclaimRing);\n'
                '    gBoReclaimLock = IOLockAlloc();\n'
                '    thread_t th = THREAD_NULL;\n'
                '    if (!gBoReclaimLock || kernel_thread_start(enuma_bo_reclaim_worker, nullptr, &th) != KERN_SUCCESS) {\n'
                '        if (gBoReclaimLock) { IOLockFree(gBoReclaimLock); gBoReclaimLock = nullptr; }\n'
                '        __atomic_store_n(&gBoReclaimInitState, 0u, __ATOMIC_RELEASE);\n'
                '        return false;\n'
                '    }\n'
                '    thread_deallocate(th);\n'
                '    __atomic_store_n(&gBoReclaimInitState, 2u, __ATOMIC_RELEASE);\n'
                '    return true;\n'
                '}\n'
                'static void enuma_bo_reclaim_submit(NativeAdrenoSystemPages *freed)\n'
                '{\n'
                '    if (!freed || !freed->held()) return;\n'
                '    if (!enuma_bo_reclaim_ensure_started()) {\n'
                '        NativeAdrenoMemory::discardSystem(freed);\n'
                '        return;\n'
                '    }\n'
                '    const bool pressure = (__atomic_load_n(&gEnumaGpuPurgeState.pending, __ATOMIC_RELAXED) != 0u) ||\n'
                '                          NativeAdrenoMemory::memoryPressure();\n'
                '    uint32_t slot = 0u;\n'
                '    IOLockLock(gBoReclaimLock);\n'
                '    const bool was_empty = (gBoReclaimRing.count == 0u);\n'
                '    const enum enuma_bo_reclaim_rc rc =\n'
                '        enuma_bo_reclaim_push_slot(&gBoReclaimRing, freed->bytes, pressure, &slot);\n'
                '    if (rc == ENUMA_BO_RECLAIM_OK) {\n'
                '        gBoReclaimSlots[slot] = *freed;\n'
                '        *freed = NativeAdrenoSystemPages{};\n'
                '        if (was_empty) {\n'
                '            IOLockWakeup(gBoReclaimLock, &gBoReclaimWakeToken, true);\n'
                '        }\n'
                '        IOLockUnlock(gBoReclaimLock);\n'
                '        return;\n'
                '    }\n'
                '    IOLockUnlock(gBoReclaimLock);\n'
                '    NativeAdrenoMemory::discardSystem(freed);\n'
                '}\n'
                'extern "C" void enuma_gpu_bo_reclaim_get_diag(uint64_t out[7])\n'
                '{\n'
                '    if (!out) return;\n'
                '    if (__atomic_load_n(&gBoReclaimInitState, __ATOMIC_ACQUIRE) != 2u || !gBoReclaimLock) {\n'
                '        for (int i = 0; i < 7; ++i) out[i] = 0u;\n'
                '        return;\n'
                '    }\n'
                '    IOLockLock(gBoReclaimLock);\n'
                '    out[0] = gBoReclaimRing.enqueued_total;\n'
                '    out[1] = gBoReclaimRing.drained_total;\n'
                '    out[2] = gBoReclaimRing.sync_fallback_full +\n'
                '             gBoReclaimRing.sync_fallback_bytes +\n'
                '             gBoReclaimRing.sync_fallback_pressure;\n'
                '    out[3] = gBoReclaimRing.count;\n'
                '    out[4] = gBoReclaimRing.max_depth;\n'
                '    out[5] = gBoReclaimRing.max_total_bytes >> 10;\n'
                '    out[6] = gBoReclaimRing.inflight_bytes >> 10;\n'
                '    IOLockUnlock(gBoReclaimLock);\n'
                '}\n'
                '/* Publishes the service once.',
            )
            # Fix permanent system-BO leak in AGXDeviceUserClient::dropViews():
            # removeMappingForDescriptor() returns a retained (+1) IOMemoryMap*, so
            # unconditionally release it for both pool and system BOs (not only pool).
            pub_src = one(
                pub_src,
                '        const bool pool=OSDynamicCast(NativeAdrenoPoolView,view)!=nullptr;\n'
                '        while(IOMemoryMap *map=removeMappingForDescriptor(view)) {\n'
                '            native_adreno_metal_diag.forced_unmaps=native_adreno_metal_diag.forced_unmaps+1;\n'
                '            if(pool)map->release();\n'
                '        }',
                '        while(IOMemoryMap *map=removeMappingForDescriptor(view)) {\n'
                '            native_adreno_metal_diag.forced_unmaps=native_adreno_metal_diag.forced_unmaps+1;\n'
                '            map->release();\n'
                '        }',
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
                'extern "C" void enuma_cpufreq_kick(void) __attribute__((weak_import));\n'
                'extern "C" volatile uint32_t enuma_gpu_submit_seq = 0u;\n'
                'extern "C" volatile uint64_t enuma_gpu_last_submit_ns = 0ULL;\n'
                'static void enuma_bo_reclaim_submit(NativeAdrenoSystemPages *freed);\n'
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
            # Keep native_adreno_metal_diag.inflight & .calls active even at ENUMA_DIAG_LEVEL==0
            # so GPU inflight boost, EnumaCpuFreq frame_floor, and PSCI render guard work in --perf.
            pub_src = one(
                pub_src,
                '    native_adreno_metal_diag.inflight=method+1;\n'
                '    native_adreno_metal_diag.inflight_since_calls=native_adreno_metal_diag.calls;\n',
                '    native_adreno_metal_diag.inflight=method+1;\n'
                '    native_adreno_metal_diag.inflight_since_calls=native_adreno_metal_diag.calls;\n',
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
                '        if(is_submit && !status) {\n'
                '            uint64_t sub_ns=0;\n'
                '            absolutetime_to_nanoseconds(mach_absolute_time(),&sub_ns);\n'
                '            __atomic_store_n(&enuma_gpu_last_submit_ns,sub_ns,__ATOMIC_RELAXED);\n'
                '            __atomic_fetch_add(&enuma_gpu_submit_seq,1u,__ATOMIC_RELEASE);\n'
                '            static uint64_t s_last_sub_kick_ns=0;\n'
                '            if(&enuma_cpufreq_kick && (sub_ns<=s_last_sub_kick_ns || (sub_ns-s_last_sub_kick_ns)>=4000000ULL)) {\n'
                '                s_last_sub_kick_ns=sub_ns;\n'
                '                enuma_cpufreq_kick();\n'
                '            }\n'
                '        }\n'
                '        if((method==NativeAdrenoMethodSubmit || method==NativeAdrenoMethodSubmitManifest) &&\n'
                '           !status && !connection->kernel_ && !isRenderServer(connection->name_,sizeof(connection->name_)) &&\n'
                '           &sheng_sched_note_gpu_client_thread)\n'
                '            sheng_sched_note_gpu_client_thread();\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
                '        const bool taken=offered && !pages.held();\n'
                '#endif\n'
                '        NativeAdrenoMemory::discardSystem(&pages);\n'
                '        if(freed.held()) {native_adreno_freed_outside=native_adreno_freed_outside+1;enuma_bo_reclaim_submit(&freed);}\n'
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
                '    native_adreno_metal_diag.inflight=0;\n'
                '    native_adreno_metal_diag.calls=native_adreno_metal_diag.calls+1;\n'
                '#if ENUMA_DIAG_LEVEL >= 1\n'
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
        elif name == "NativeAdrenoUserClient.cpp":
            uc_src = src_path.read_text()
            uc_src = one(
                uc_src,
                '#include "NativeAdrenoSubmitDiagnostic.h"\n',
                '#include "NativeAdrenoSubmitDiagnostic.h"\n'
                'extern "C" {\n'
                '__attribute__((weak)) bool native_adreno_dpu_ubwc_ready(void) { return false; }\n'
                '__attribute__((weak)) bool native_adreno_is_dpu_scanout_surface(uint64_t) { return false; }\n'
                '__attribute__((weak)) bool native_adreno_note_ubwc_surface(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t) { return false; }\n'
                '__attribute__((weak)) bool native_adreno_note_ubwc_companion(uint64_t, void *, uint32_t, uint32_t, uint32_t, uint32_t) { return false; }\n'
                '__attribute__((weak)) bool native_adreno_ensure_ubwc_companion(uint64_t, void *, uint32_t, uint32_t, uint32_t, uint32_t, bool) { return false; }\n'
                '__attribute__((weak)) void native_adreno_clear_ubwc_surface(uint64_t) {}\n'
                '__attribute__((weak)) void native_adreno_clear_ubwc_by_companion(void *) {}\n'
                '__attribute__((weak)) void native_adreno_unpair_ubwc_surface(uint64_t) {}\n'
                '}\n',
            )
            uc_src = one(
                uc_src,
                "    const size_t bytes=entry->memory.bytes();\n"
                "    const IOReturn release=freed_pages_?entry->memory.releaseSystemInto(freed_pages_):entry->memory.release();\n",
                '    if(entry->imported && entry->metadata_bytes==20u &&\n'
                '       memcmp(entry->metadata,"UBW4",4)==0 && entry->memory.spanCount()) {\n'
                '        native_adreno_clear_ubwc_surface(entry->memory.spans()[0].physical);\n'
                '    } else if(entry->imported && entry->metadata_bytes==4u &&\n'
                '       memcmp(entry->metadata,"UBWC",4)==0 && entry->memory.importedDescriptor()) {\n'
                '        native_adreno_clear_ubwc_by_companion(entry->memory.importedDescriptor());\n'
                '    }\n'
                '    const size_t bytes=entry->memory.bytes();\n'
                '    const IOReturn release=freed_pages_?entry->memory.releaseSystemInto(freed_pages_):entry->memory.release();\n',
            )
            uc_src = one(
                uc_src,
                "    if(!entry || entry->unreleasable)return kIOReturnBadArgument;\n"
                "    if(request->bytes)memcpy(entry->metadata,request->text,request->bytes);\n",
                "    if(!entry || entry->unreleasable)return kIOReturnBadArgument;\n"
                '    if(entry->imported && entry->memory.spanCount() &&\n'
                '       request->bytes==4u && memcmp(request->text,"UBWU",4)==0) {\n'
                '        native_adreno_unpair_ubwc_surface(entry->memory.spans()[0].physical);\n'
                '        return kIOReturnSuccess;\n'
                '    }\n'
                '    if(entry->imported &&\n'
                '       ((request->bytes==28u && memcmp(request->text,"UBWC",4)==0) ||\n'
                '        (request->bytes==20u && memcmp(request->text,"UBW4",4)==0) ||\n'
                '        (request->bytes==4u && memcmp(request->text,"DPUQ",4)==0)) &&\n'
                '       !native_adreno_dpu_ubwc_ready())return kIOReturnUnsupported;\n'
                '    if(entry->imported && entry->memory.spanCount() &&\n'
                '       request->bytes==4u && memcmp(request->text,"DPUQ",4)==0) {\n'
                '        return native_adreno_is_dpu_scanout_surface(entry->memory.spans()[0].physical)\n'
                '            ?kIOReturnSuccess:kIOReturnNotFound;\n'
                '    }\n'
                '    if(entry->imported && entry->memory.spanCount() &&\n'
                '       request->bytes==28u && memcmp(request->text,"UBWC",4)==0) {\n'
                '        uint64_t compHandle=0;\n'
                '        uint32_t meta[4]={};\n'
                '        memcpy(&compHandle,request->text+4,sizeof(compHandle));\n'
                '        memcpy(meta,request->text+12,sizeof(meta));\n'
                '        Entry *comp=find(compHandle);\n'
                '        if(!comp || comp==entry || comp->unreleasable || !comp->imported || comp->memory.readOnly() ||\n'
                '           !comp->memory.importedDescriptor() || comp->memory.bytes()<meta[3] ||\n'
                '           !comp->memory.spanCount() ||\n'
                '           comp->memory.spans()[0].physical==entry->memory.spans()[0].physical) {\n'
                '            return kIOReturnBadArgument;\n'
                '        }\n'
                '        const bool alreadyPaired=(comp->metadata_bytes==4u && memcmp(comp->metadata,"UBWC",4)==0);\n'
                '        if(!native_adreno_ensure_ubwc_companion(entry->memory.spans()[0].physical,\n'
                '                                              comp->memory.importedDescriptor(),\n'
                '                                              meta[3],meta[0],meta[1],meta[2],\n'
                '                                              alreadyPaired))\n'
                '            return kIOReturnNoResources;\n'
                '        if(!alreadyPaired) {\n'
                '            if(comp->metadata_bytes==20u && memcmp(comp->metadata,"UBW4",4)==0 && comp->memory.spanCount()) {\n'
                '                native_adreno_clear_ubwc_surface(comp->memory.spans()[0].physical);\n'
                '            }\n'
                '            memcpy(comp->metadata,"UBWC",4);\n'
                '            comp->metadata_bytes=4u;\n'
                '        }\n'
                '        return kIOReturnSuccess;\n'
                '    }\n'
                '    if(entry->imported && ((entry->metadata_bytes==20u && !memcmp(entry->metadata,"UBW4",4)) ||\n'
                '                           (entry->metadata_bytes==4u && !memcmp(entry->metadata,"UBWC",4)))) {\n'
                '        return entry->metadata_bytes==request->bytes && !memcmp(entry->metadata,request->text,request->bytes)\n'
                '            ?kIOReturnSuccess:kIOReturnBusy;\n'
                '    }\n'
                '    if(request->bytes==20u && memcmp(request->text,"UBW4",4)==0) {\n'
                '        uint32_t meta[4]={};\n'
                '        memcpy(meta,request->text+4,sizeof(meta));\n'
                '        if(!entry->imported || entry->memory.readOnly() || !entry->memory.spanCount() ||\n'
                '           meta[3]>entry->memory.bytes())return kIOReturnBadArgument;\n'
                '        if(!native_adreno_note_ubwc_surface(entry->memory.spans()[0].physical,\n'
                '                                            meta[3],meta[0],meta[1],meta[2]))return kIOReturnNoResources;\n'
                '    }\n'
                '    if(request->bytes)memcpy(entry->metadata,request->text,request->bytes);\n',
            )
            src_path = out / name
            src_path.write_text(uc_src)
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


def main(argv=None):
    run_cli(
        "gpu",
        lambda args, _headers, _tree, _record_path, record: build_gpu(
            args.output, with_diag_level(record, args.diag_level), diag_level=args.diag_level),
        require_prelink=False,
        description=__doc__,
        argv=argv,
    )


if __name__ == "__main__":
    main()
