/* SPDX-License-Identifier: MIT */
/* A6xx board override of UniXNU/drivers/Adreno740/NativeAdrenoGpuContext.h for Adreno A650 (enuma, SM8250-AC):
 * - Kernel buffer IOVAs placed >= 32 MiB (0x02000000+), outside the A650 GMEM window (0x000000..0x11ffff).
 * - Multi-stream bring-up (up to 8 exact-match SMMU SIDs, e.g. 4 GPU SIDs {0x0000, 0x0001, 0x0400, 0x0401} on CB0). */
#ifndef NATIVE_ADRENO_GPU_CONTEXT_H
#define NATIVE_ADRENO_GPU_CONTEXT_H
#include "NativeAdrenoGmuContext.h"

/* The GPU's own SMMU context, built like the GMU's (NativeAdrenoGmuContext): a native4K lower-region (TTBR0) table
 * for a 0..2^ias GPU space (ias: the bank's input size from ID2.UBS, NativeAdrenoSmmuInputBits), its pages taken on demand,
 * one context bank, the GPU's streams routed to it, then the kernel buffers the command processor needs at fixed GPU
 * addresses >= 32 MiB (outside the A650 GMEM window at base 0, size 0x120000):
 *   sqe      the SQE microcode (a650_sqe.fw without its first dword, as adreno_fw_create_bo copies it), R+X
 *   ring     ring buffer 0, 32 KiB, aligned to its size, R+W
 *   memptrs  msm_rbmemptrs layout: +0 rptr, +4 fence, +8 bv_rptr, +12 bv_fence, R+W
 *   pwrup    power-up register list (unused on A650), R+W
 *   scratch  one page the first submissions may write, R+W
 * All mappings are Normal non-cacheable (Linux maps kernel BOs write-combined) and outer shareable; the CPU must use
 * a matching non-cacheable (WC) view. Bank, ASID, SMR slots and stream IDs are caller inputs. Nothing is torn down. */
enum : uint64_t {
    GpuSqeIova=0x02000000ULL, GpuRingIova=0x02100000ULL, GpuMemptrsIova=0x02200000ULL,
    GpuPwrupIova=0x02201000ULL, GpuScratchIova=0x02202000ULL,
    /* The two rings' CP preemption state (NativeAdrenoPreempt): a record per ring of PREEMPT_RECORD_SIZE (4192 KiB, what the CP
     * writes its save area into; msm's PREEMPT_RECORD_SIZE) and the cp_smmu_info page its switch reads, then the second
     * ring and its memptrs. */
    GpuPreemptRecordIova=0x10000000ULL, GpuPreemptRecord1Iova=0x10000000ULL+0x418000ULL,
    GpuPreemptSmmuIova=0x20000000ULL, GpuPreemptSmmu1Iova=0x20001000ULL,
    GpuRing1Iova=0x30000000ULL, GpuMemptrs1Iova=0x30008000ULL,
    /* Where every process's own buffers start, as msm's per-process VM (adreno_gpu.h ADRENO_VM_START), above the kernel buffers and
     * the GMEM window; the window ends at 2^ias (adreno_private_vm_size: BIT(ias) - ADRENO_VM_START). */
    GpuClientVaStart=0x100000000ULL
};
enum : size_t {
    GpuSqeBytes=0x13000, GpuRingBytes=0x8000, GpuPageBytes=0x1000,
    /* PREEMPT_RECORD_SIZE(adreno_gpu) = info->preempt_record_size, 4192 KiB where the catalog has none (a6xx_gpu.h); the CP stores
     * its save area in it, so the size is the firmware's, not ours. */
    GpuPreemptRecordBytes=4192*1024,
    GpuBufferCount=11
};
struct NativeAdrenoGpuBuffer {uint64_t physical,bytes,iova;};
/* One GPU process's own address space: a table of the kernel table's shape (the same 0..2^ias aperture and attributes) under its
 * own ASID, switched into the bank's TTBR0 while the GPU runs that process's work (NativeAdrenoSubmit table switching). The kernel
 * buffers are mapped at the same GPU addresses as in the kernel table, so the CP finds its ring, SQE and memptrs whatever table runs. */
class NativeAdrenoProcessVm final {
    friend class NativeAdrenoGpuContext;
    NativeAdrenoTablePages tables_;
    ArmSmmu4KLiveArena arena_{};
    ArmSmmu4KLiveState state_{};
    ArmSmmu4KLiveVisibility visibility_{};
    ArmSmmu4KContextConfig config_{};
    NativeAdrenoVm vm_;
    uint64_t handles_[GpuBufferCount]{};
    unsigned asid_=0;
    bool attached_=false;
public:
    NativeAdrenoProcessVm()=default;
    NativeAdrenoProcessVm(const NativeAdrenoProcessVm &)=delete;
    NativeAdrenoProcessVm &operator=(const NativeAdrenoProcessVm &)=delete;
    NativeAdrenoVm *vm() {return attached_?&vm_:nullptr;}
};
class NativeAdrenoGpuContext final {
    NativeAdrenoTablePages tables_;
    NativeAdrenoMemory buffers_[GpuBufferCount];
    uint64_t handles_[GpuBufferCount]{};
    NativeAdrenoSmmuContext smmu_;
    NativeAdrenoVm vm_;
    unsigned input_bits_=0;
    bool ready_=false,used_=false;
public:
    enum Step : uint32_t {Allocate=1,Prepare,Program,Attach,VmAttach,Map,Ready};
    NativeAdrenoGpuContext()=default;
    NativeAdrenoGpuContext(const NativeAdrenoGpuContext &)=delete;
    NativeAdrenoGpuContext &operator=(const NativeAdrenoGpuContext &)=delete;
    /* General exact-match route bring-up (1..8 streams routed to the same context bank). */
    IOReturn bringUp(const ArmSmmu4KIo *io,unsigned bank,unsigned asid,const unsigned *slots,
        const uint16_t *sids,unsigned route_count,void (*progress)(uint32_t step),NativeAdrenoGmuContextReport *report);
    /* Convenience 2-stream overload matching upstream signature. */
    IOReturn bringUp(const ArmSmmu4KIo *io,unsigned bank,unsigned asid,const unsigned slots[2],
        const uint16_t sids[2],void (*progress)(uint32_t step),NativeAdrenoGmuContextReport *report) {
        return bringUp(io,bank,asid,slots,sids,2,progress,report);
    }
    bool ready() const {return ready_;}
    /* The GPU address size of every table of this bank (ias). */
    unsigned inputBits() const {return input_bits_;}
    const NativeAdrenoMemory &buffer(unsigned index) const {return buffers_[index];}
    NativeAdrenoVm *vm() {return ready_?&vm_:nullptr;}
    /* From now on the bank's TTBR0 may hold a process table: the kernel table's updates stop comparing the bank's TTBR0 with it. */
    IOReturn enableSwitching();
    /* The CPU's switch: TTBR0 (root | ASID << 48) into the bank. Every GPU master quiesced (the submit object waited for its jobs). */
    IOReturn writeTtbr0(uint64_t ttbr0);
    /* A new process address space (ASIDs 16..65535: the kernel's is the bring-up input); null when memory or ASIDs ran out. */
    IOReturn createVm(NativeAdrenoProcessVm **out);
    /* Only with every BO unmapped, the GPU idle and the table not installed (NativeAdrenoSubmit::forgetVm): drops its TLB entries, frees
     * the table and the ASID. A failure keeps the object (and its memory) for good. */
    IOReturn destroyVm(NativeAdrenoProcessVm *);
    uint32_t liveVms() const {return live_vms_;}
    /* The bank's register image against the kernel table's context (TTBR0 excepted): the kit status, and out[] = SCTLR, TCR, TCR2,
     * MAIR0, TTBR1 lo, TTBR1 hi, CBAR, FSR as read. */
    IOReturn observeContext(uint32_t *kit_status,uint32_t out[8]) const;
    /* Writes a latched fault status back (FSR is write-one-to-clear); *far gets FAR and FSYNR0 first (lo, hi, fsynr0). */
    IOReturn clearFault(uint32_t fsr,uint32_t far[3]);
    /* msm's handling of a GPU context fault before a restart (arm_smmu_context_fault, then msm_iommu_resume_translation with terminate):
     * a stalled transaction (FSR.SS) is terminated through CB_RESUME and the latched FSR written back. out[] = FSR, FAR lo, FAR hi,
     * FSYNR0 as found; FSR (its fault bits) 0 when no fault was latched. */
    IOReturn endFault(uint32_t out[4]);
    /* The bank's TTBR0 as the SMMU holds it now. */
    IOReturn readTtbr0(uint64_t *out) const;
    /* A one-dword indirect buffer (CP_NOP) in the scratch page of p's address space, for the CP table-switch check. */
    IOReturn probeBuffer(NativeAdrenoProcessVm *p,uint64_t *handle,uint64_t *iova,size_t *bytes);
private:
    uint64_t asids_[1024]{};   /* bit n: ASID n in use */
    uint32_t live_vms_=0;
    unsigned kernel_asid_=0;
};
extern "C" IOReturn NativeAdrenoGpuContextBringupRoutes(volatile uint8_t *smmu,size_t bytes,unsigned bank,unsigned asid,
    const unsigned *slots,const unsigned *sids,unsigned route_count,void (*progress)(uint32_t),
    NativeAdrenoGmuContextReport *report);
extern "C" IOReturn NativeAdrenoGpuContextBringup(volatile uint8_t *smmu,size_t bytes,unsigned bank,unsigned asid,
    unsigned slot0,unsigned sid0,unsigned slot1,unsigned sid1,void (*progress)(uint32_t),
    NativeAdrenoGmuContextReport *report);
/* sqe, ring, memptrs, pwrup, scratch, ...: physical base, size and GPU address, only after Ready. */
extern "C" IOReturn NativeAdrenoGpuContextBuffers(NativeAdrenoGpuBuffer out[GpuBufferCount]);
/* The GPU address size (ias) of the ready GPU context, 0 before Ready. */
extern "C" unsigned NativeAdrenoGpuContextInputBits();
/* The live VM of the ready GPU context (null before Ready), for the user-client core. */
extern "C" NativeAdrenoVm *NativeAdrenoGpuContextVm();
/* The board's context, for the published service's per-process address spaces (null before bring-up). */
extern "C" NativeAdrenoGpuContext *NativeAdrenoGpuContextObject();
#endif
