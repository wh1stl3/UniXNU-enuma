// SPDX-License-Identifier: BSD-2-Clause-Patent
// XNU IOKit / kernel-thread wrapper for SM8250-AC DWC3 CDC-ACM USB Serial Debug Console.
// Boot-arg `enuma-usb-cdc=1` enables the console (default OFF).
// Supports live diagnostic streaming + host commands (`status`, `fastboot`, `reboot`).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "Sm8250Dwc3.h"
#include "EnumaThermal.h"
#include "EnumaRtcCore.h"
}

// Live diagnostic globals from sibling drivers (weak so standalone builds never break)
extern "C" volatile uint32_t enuma_gpu_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_diag2[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_diag3[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cpufreq_mhz[4] __attribute__((weak_import));
extern "C" volatile uint32_t native_gpu_dcvs[15] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_batt_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_batt_wake_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_bl_wake_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_btn_diag[4] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_direct[14] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_surfaces[14] __attribute__((weak_import));
extern "C" volatile uint64_t native_gop_gpu_offers __attribute__((weak_import));
extern "C" volatile uint64_t native_gop_gpu_completions __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_dpu_state __attribute__((weak_import));
extern "C" volatile uint32_t enuma_dpu_smmu_diag[6] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_bar0_dump[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_wifi_net_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_baseband_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_cam_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_audio_diag[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_audio_hal_diag[6] __attribute__((weak_import));
extern "C" int enuma_audio_retry_lpass(void) __attribute__((weak_import));
extern "C" int enuma_audio_play_test_tone(uint32_t freq_hz, uint32_t duration_ms) __attribute__((weak_import));
extern "C" void enuma_audio_get_pil_diag(uint32_t out_pil[4]) __attribute__((weak_import));
extern "C" void enuma_rtc_get_diag(struct enuma_rtc_diag_snap *out) __attribute__((weak_import));
extern "C" int enuma_rtc_set_utc(long new_secs) __attribute__((weak_import));
extern "C" volatile uint32_t enuma_gpu_coherent_diag __attribute__((weak_import));
extern "C" volatile uint32_t native_adreno_fence_wait[8] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_frame_dt_ring[256] __attribute__((weak_import));
extern "C" volatile uint32_t enuma_frame_dt_idx __attribute__((weak_import));
extern "C" volatile uint32_t enuma_frame_dt_idle_gaps __attribute__((weak_import));
extern "C" volatile uint64_t enuma_frame_last_ns __attribute__((weak_import));

// Lock-free zero-allocation PM8150 PON SPMI pre-mapping handoff (defined in pe_init.c).
extern "C" {
struct enuma_panic_spmi_premap {
    volatile uint32_t *obs_page;   // single 4 KiB page containing OBSRVR[apid]
    volatile uint32_t *chnl_page;  // single 4 KiB page containing CHNLS[apid]
    uint32_t obs_off;              // byte offset of OBSRVR[apid] within obs_page (0..0xF80)
    uint16_t apid;                 // matched SPMI APID for PM8150 PON (PPID 0x008)
    uint8_t  reg_off;              // PON_SOFT_RB_SPARE (0x8F)
    uint8_t  magic_val;            // PON_REASON_BOOTLOADER (0x04 = 2 << 1)
    volatile uint32_t ready;       // published with __ATOMIC_RELEASE last
};
extern struct enuma_panic_spmi_premap enuma_panic_spmi_premap __attribute__((weak_import));

// Cold-path process crash/exit ring buffer (defined in bsd/kern/kern_exit.c).
struct enuma_crash_entry {
    uint64_t code;
    uint64_t pc;
    uint64_t lr;
    uint64_t bt[16];
    int32_t  pid;
    uint32_t rv;
    uint32_t sig;
    uint32_t ns;
    uint32_t uptime_s;
    uint32_t bt_count;
    uint32_t flags;
    uint32_t seq;
    char     comm[20];
    uint32_t _pad;
    char     msg[384];
};
static_assert(sizeof(struct enuma_crash_entry) == 592, "enuma_crash_entry size mismatch");
extern struct enuma_crash_entry enuma_crash_ring[8] __attribute__((weak_import));
extern volatile uint32_t enuma_crash_count __attribute__((weak_import));
extern volatile uint32_t enuma_gpu_diag2[6] __attribute__((weak_import));
extern volatile uint32_t enuma_gpu_diag3[6] __attribute__((weak_import));
extern volatile uint32_t native_adreno_table_switches[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_cp_aperture[4] __attribute__((weak_import));
extern volatile uint32_t native_adreno_recovery[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_recovery_fault[5] __attribute__((weak_import));
}

// Exported USB diagnostic counters: [0]=stage, [1]=gsnpsid, [2]=dsts, [3]=events, [4]=tx_bytes, [5]=rx_bytes
extern "C" volatile uint32_t enuma_usb_diag[6] = {0u, 0u, 0u, 0u, 0u, 0u};

#define ENUMA_IMEM_PHYS                0x146BF000ULL
#define ENUMA_IMEM_SIZE                0x00001000ULL
#define ENUMA_IMEM_RESTART_REASON_OFF  0x65Cu
#define ENUMA_IMEM_BOOTLOADER_MAGIC    0x77665500u
#define ENUMA_MPM_PSHOLD_PHYS          0x0C264000ULL
#define PSCI_0_2_FN_SYSTEM_RESET       0x84000009ULL

// SM8250 SPMI Arbiter v5 minimal-page discovery & PM8150 Gen2 PON (qcom,power-on@800, PPID 0x008).
#define ENUMA_SPMI_CORE_PHYS           0x0C440000ULL
#define ENUMA_SPMI_CORE_MAP_SIZE       0x00002000ULL  // 8 KiB
#define ENUMA_SPMI_CNFG_PHYS           0x0C40A000ULL
#define ENUMA_SPMI_CNFG_MAP_SIZE       0x00001000ULL  // 4 KiB
#define ENUMA_SPMI_OBSRVR_PHYS         0x0E600000ULL
#define ENUMA_SPMI_CHNLS_PHYS          0x0C600000ULL
#define ENUMA_SPMI_VERSION_V5          0x50000000u
#define ENUMA_SPMI_VERSION_V7          0x70000000u
#define ENUMA_SPMI_FEATURES_OFF        0x004u
#define ENUMA_SPMI_APID_MAP_OFF        0x900u
#define ENUMA_SPMI_CNFG_OWNER_OFF      0x700u
#define ENUMA_SPMI_APID_MAX            512u
#define ENUMA_SPMI_OBSRVR_STRIDE       0x80ULL
#define ENUMA_SPMI_CHNL_STRIDE         0x10000ULL
#define ENUMA_SPMI_OP_EXT_WRITEL       0u
#define ENUMA_SPMI_OP_EXT_READL        1u
#define ENUMA_PON_PPID                 0x008u         // pm8150@0 qcom,power-on@800 (SID=0, PID=0x08)
#define ENUMA_PON_TYPE_REG             0x04u
#define ENUMA_PON_SUBTYPE_REG          0x05u
#define ENUMA_PON_PERIPH_TYPE          0x01u
#define ENUMA_PON_GEN2_PRIMARY         0x04u
#define ENUMA_PON_GEN2_SECONDARY       0x05u
#define ENUMA_PON_SOFT_RB_SPARE        0x8Fu
#define ENUMA_PON_REASON_MASK          0xFEu
#define ENUMA_PON_REASON_BOOTLOADER    0x04u          // (2 << 1)

namespace {

struct UsbMmio {
    IOMemoryDescriptor *desc;
    IOMemoryMap *map;
    volatile uint8_t *base;
    size_t bytes;

    bool init(uint64_t phys, size_t size) {
        desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(phys), size, kIODirectionInOut);
        if (!desc) return false;
        map = desc->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        if (!map) {
            desc->release();
            desc = nullptr;
            return false;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        bytes = size;
        return base != nullptr;
    }

    void release() {
        if (map) { map->release(); map = nullptr; }
        if (desc) { desc->release(); desc = nullptr; }
        base = nullptr;
        bytes = 0u;
    }
};

struct UsbCdcContext {
    UsbMmio dwc3;
    UsbMmio qscratch;
    UsbMmio hsphy;
    UsbMmio smmu;
    struct sm8250_dwc3 dev;
    char cmd_buf[512];
    size_t cmd_len;
    char tx_ring[4096];
    size_t tx_head;
    size_t tx_tail;
    volatile uint32_t reboot_action; // 0=none, 1=reboot, 2=fastboot
    vnode_t fw_vp;
    off_t fw_off;
};

static UsbCdcContext g_ctx;

static uint32_t usb_mmio_rd32(void *ctx, enum sm8250_dwc3_space sp, uint32_t off)
{
    auto *c = static_cast<UsbCdcContext *>(ctx);
    const UsbMmio *m = (sp == SM8250_DWC3_SPACE_DWC3) ? &c->dwc3 :
                       (sp == SM8250_DWC3_SPACE_QSCRATCH) ? &c->qscratch :
                       (sp == SM8250_DWC3_SPACE_HSPHY) ? &c->hsphy : &c->smmu;
    if (!m->base || off + 4u > m->bytes)
        return 0u;
    return *reinterpret_cast<volatile uint32_t *>(m->base + off);
}

static void usb_mmio_wr32(void *ctx, enum sm8250_dwc3_space sp, uint32_t off, uint32_t val)
{
    auto *c = static_cast<UsbCdcContext *>(ctx);
    const UsbMmio *m = (sp == SM8250_DWC3_SPACE_DWC3) ? &c->dwc3 :
                       (sp == SM8250_DWC3_SPACE_QSCRATCH) ? &c->qscratch :
                       (sp == SM8250_DWC3_SPACE_HSPHY) ? &c->hsphy : &c->smmu;
    if (!m->base || off + 4u > m->bytes)
        return;
    *reinterpret_cast<volatile uint32_t *>(m->base + off) = val;
}

static void usb_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static void usb_mb(void *)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static void usb_dma_clean(void *, void *addr, size_t len)
{
    if (!addr || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + len + 63u) & ~static_cast<uintptr_t>(63u);
    for (uintptr_t p = start; p < end; p += 64u)
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static void usb_dma_inv(void *, void *addr, size_t len)
{
    if (!addr || len == 0u) return;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(63u);
    uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + len + 63u) & ~static_cast<uintptr_t>(63u);
    for (uintptr_t p = start; p < end; p += 64u)
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static int usb_dma_alloc(void *, size_t size, struct sm8250_dwc3_dma_buf *out)
{
    size_t alloc_sz = (size < 4096u) ? 4096u : ((size + 4095u) & ~static_cast<size_t>(4095u));
    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        alloc_sz,
        0xFFFFFFFFULL);
    if (!desc) return -1;
    if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        desc->release();
        return -1;
    }
    IOByteCount seg_len = 0;
    uint64_t pa = static_cast<uint64_t>(desc->getPhysicalSegment(0, &seg_len, kIOMemoryMapperNone));
    void *va = desc->getBytesNoCopy();
    if (!va || !pa || seg_len < size) {
        desc->complete();
        desc->release();
        return -1;
    }
    memset(va, 0, alloc_sz);
    usb_dma_inv(nullptr, va, alloc_sz);
    out->cpu = va;
    out->dma = pa;
    out->size = alloc_sz;
    out->handle = desc;
    out->map_handle = nullptr;
    return 0;
}

static void usb_dma_free(void *, struct sm8250_dwc3_dma_buf *buf)
{
    if (buf->map_handle)
        static_cast<IOMemoryMap *>(buf->map_handle)->release();
    if (buf->handle) {
        auto *desc = static_cast<IOBufferMemoryDescriptor *>(buf->handle);
        desc->complete();
        desc->release();
    }
}

static void tx_enqueue(UsbCdcContext *c, const char *s, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        size_t next = (c->tx_head + 1u) % sizeof(c->tx_ring);
        if (next == c->tx_tail)
            break;
        c->tx_ring[c->tx_head] = s[i];
        c->tx_head = next;
    }
}

static void tx_enqueue_str(UsbCdcContext *c, const char *s)
{
    tx_enqueue(c, s, strlen(s));
}

static void tx_flush_step(UsbCdcContext *c)
{
    if (!c->dev.configuration || c->dev.bulk_in_active)
        return;
    if (c->tx_tail == c->tx_head)
        return;
    uint8_t pkt[SM8250_DWC3_BULK_BUF_SIZE];
    size_t n = 0u;
    while (n < sizeof(pkt) && c->tx_tail != c->tx_head) {
        pkt[n++] = static_cast<uint8_t>(c->tx_ring[c->tx_tail]);
        c->tx_tail = (c->tx_tail + 1u) % sizeof(c->tx_ring);
    }
    if (n > 0u)
        (void)sm8250_dwc3_bulk_tx(&c->dev, pkt, n);
}

static IOMemoryDescriptor *g_panic_spmi_obs_desc = nullptr;
static IOMemoryMap        *g_panic_spmi_obs_map = nullptr;
static IOMemoryDescriptor *g_panic_spmi_chnl_desc = nullptr;
static IOMemoryMap        *g_panic_spmi_chnl_map = nullptr;

static bool spmi_obs_read8(volatile uint32_t *obs_page, uint32_t obs_off, uint8_t reg, uint8_t *out)
{
    if (!obs_page || !out || obs_off > 0xF80u || (obs_off & 0x3u) != 0u)
        return false;
    volatile uint32_t *ob = obs_page + (obs_off / 4u);
    ob[0] = (ENUMA_SPMI_OP_EXT_READL << 27) | (static_cast<uint32_t>(reg) << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0u; i < 200u; ++i) {
        const uint32_t st = ob[2];
        if (st & 1u) {
            if (st & 0x0Eu)
                return false;
            *out = static_cast<uint8_t>(ob[6] & 0xFFu);
            return true;
        }
        IODelay(5u);
    }
    return false;
}

static bool spmi_chnl_write8(volatile uint32_t *chnl_page, uint8_t reg, uint8_t val)
{
    if (!chnl_page)
        return false;
    chnl_page[4] = static_cast<uint32_t>(val);
    __asm__ volatile("dsb sy" ::: "memory");
    chnl_page[0] = (ENUMA_SPMI_OP_EXT_WRITEL << 27) | (static_cast<uint32_t>(reg) << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0u; i < 200u; ++i) {
        const uint32_t st = chnl_page[2];
        if (st & 1u)
            return (st & 0x0Eu) == 0u;
        IODelay(5u);
    }
    return false;
}

static void init_panic_spmi_premap()
{
    if (!(&enuma_panic_spmi_premap))
        return;
    if (__atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE) == 1u)
        return;

    // Minimal discovery: map CORE (8 KiB) + CNFG (4 KiB), find PM8150 PON (PPID 0x008, EE0), then unmap both.
    IOMemoryDescriptor *coreDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CORE_PHYS, ENUMA_SPMI_CORE_MAP_SIZE, kIODirectionInOut);
    IOMemoryMap *coreMap = coreDesc ? coreDesc->map(kIOMapInhibitCache) : nullptr;
    IOMemoryDescriptor *cnfgDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_SPMI_CNFG_PHYS, ENUMA_SPMI_CNFG_MAP_SIZE, kIODirectionInOut);
    IOMemoryMap *cnfgMap = cnfgDesc ? cnfgDesc->map(kIOMapInhibitCache) : nullptr;

    int found = -1;
    bool found_ee0 = false;
    if (coreMap && cnfgMap) {
        auto *core = reinterpret_cast<volatile uint32_t *>(coreMap->getVirtualAddress());
        auto *cnfg = reinterpret_cast<volatile uint32_t *>(cnfgMap->getVirtualAddress());
        const uint32_t ver = core[0];
        uint32_t max_apids = core[ENUMA_SPMI_FEATURES_OFF / 4u] & 0x7FFu;
        if (max_apids > ENUMA_SPMI_APID_MAX)
            max_apids = ENUMA_SPMI_APID_MAX;
        if (ver >= ENUMA_SPMI_VERSION_V5 && ver < ENUMA_SPMI_VERSION_V7) {
            for (uint32_t apid = 0u; apid < max_apids; ++apid) {
                const uint32_t map = core[(ENUMA_SPMI_APID_MAP_OFF / 4u) + apid];
                if (map == 0u || ((map >> 8) & 0xFFFu) != ENUMA_PON_PPID)
                    continue;
                const bool ee0 = (cnfg[(ENUMA_SPMI_CNFG_OWNER_OFF / 4u) + apid] & 0x7u) == 0u;
                if (found < 0 || ee0) {
                    found = static_cast<int>(apid);
                    found_ee0 = ee0;
                }
            }
        }
    }

    if (cnfgMap) cnfgMap->release();
    if (cnfgDesc) cnfgDesc->release();
    if (coreMap) coreMap->release();
    if (coreDesc) coreDesc->release();

    if (found < 0 || !found_ee0)
        return;

    // Persistent mapping: ONLY 1 observer 4 KiB page + 1 channel 4 KiB page (total 8 KiB).
    const uint64_t obs_phys = ENUMA_SPMI_OBSRVR_PHYS + static_cast<uint64_t>(found) * ENUMA_SPMI_OBSRVR_STRIDE;
    const uint64_t obs_page_phys = obs_phys & ~0xFFFULL;
    const uint32_t obs_off = static_cast<uint32_t>(obs_phys & 0xFFFULL);
    const uint64_t chnl_phys = ENUMA_SPMI_CHNLS_PHYS + static_cast<uint64_t>(found) * ENUMA_SPMI_CHNL_STRIDE;

    IOMemoryDescriptor *obsDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(obs_page_phys), 0x1000u, kIODirectionInOut);
    IOMemoryMap *obsMap = obsDesc ? obsDesc->map(kIOMapInhibitCache) : nullptr;
    IOMemoryDescriptor *chnlDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(chnl_phys), 0x1000u, kIODirectionInOut);
    IOMemoryMap *chnlMap = chnlDesc ? chnlDesc->map(kIOMapInhibitCache) : nullptr;

    if (!obsMap || !chnlMap) {
        if (chnlMap) chnlMap->release();
        if (chnlDesc) chnlDesc->release();
        if (obsMap) obsMap->release();
        if (obsDesc) obsDesc->release();
        return;
    }

    auto *obs_va = reinterpret_cast<volatile uint32_t *>(obsMap->getVirtualAddress());
    auto *chnl_va = reinterpret_cast<volatile uint32_t *>(chnlMap->getVirtualAddress());

    // Verify Gen2 PON peripheral identity before publishing.
    uint8_t ptype = 0u, psub = 0u;
    if (!spmi_obs_read8(obs_va, obs_off, ENUMA_PON_TYPE_REG, &ptype) ||
        !spmi_obs_read8(obs_va, obs_off, ENUMA_PON_SUBTYPE_REG, &psub) ||
        ptype != ENUMA_PON_PERIPH_TYPE ||
        (psub != ENUMA_PON_GEN2_PRIMARY && psub != ENUMA_PON_GEN2_SECONDARY)) {
        chnlMap->release();
        chnlDesc->release();
        obsMap->release();
        obsDesc->release();
        return;
    }

    g_panic_spmi_obs_desc = obsDesc;
    g_panic_spmi_obs_map = obsMap;
    g_panic_spmi_chnl_desc = chnlDesc;
    g_panic_spmi_chnl_map = chnlMap;

    enuma_panic_spmi_premap.obs_page = obs_va;
    enuma_panic_spmi_premap.chnl_page = chnl_va;
    enuma_panic_spmi_premap.obs_off = obs_off;
    enuma_panic_spmi_premap.apid = static_cast<uint16_t>(found);
    enuma_panic_spmi_premap.reg_off = ENUMA_PON_SOFT_RB_SPARE;
    enuma_panic_spmi_premap.magic_val = ENUMA_PON_REASON_BOOTLOADER;
    __atomic_store_n(&enuma_panic_spmi_premap.ready, 1u, __ATOMIC_RELEASE);
}

static void trigger_psci_reboot(bool to_fastboot)
{
    if (to_fastboot) {
        if (&enuma_panic_spmi_premap &&
            __atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE) == 1u) {
            uint8_t cur = 0u;
            (void)spmi_obs_read8(enuma_panic_spmi_premap.obs_page,
                                 enuma_panic_spmi_premap.obs_off,
                                 enuma_panic_spmi_premap.reg_off, &cur);
            const uint8_t next = static_cast<uint8_t>(
                (cur & static_cast<uint8_t>(~ENUMA_PON_REASON_MASK)) |
                (enuma_panic_spmi_premap.magic_val & ENUMA_PON_REASON_MASK));
            (void)spmi_chnl_write8(enuma_panic_spmi_premap.chnl_page,
                                   enuma_panic_spmi_premap.reg_off, next);
        }
        UsbMmio imem = {};
        if (imem.init(ENUMA_IMEM_PHYS, ENUMA_IMEM_SIZE)) {
            *reinterpret_cast<volatile uint32_t *>(imem.base + ENUMA_IMEM_RESTART_REASON_OFF) =
                ENUMA_IMEM_BOOTLOADER_MAGIC;
            __asm__ volatile("dsb sy" ::: "memory");
            imem.release();
        }
    }
    // Halt PMIC arbiter via QCOM SCM (matching uefi-enuma RamoopsLogLib.c) before deasserting MPM_PS_HOLD.
    {
        register uint64_t x0 __asm__("x0") = 0xC2000901ULL; // SCM_HALT_PMIC_ARB (SIP_SVC_CALL_ID)
        register uint64_t x1 __asm__("x1") = 0ULL;
        __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1) :: "x2", "x3", "memory");
    }
    // Deassert MPM_PS_HOLD (0x0C264000 = 0), with PSCI SYSTEM_RESET fallback.
    {
        UsbMmio pshold = {};
        if (pshold.init(ENUMA_MPM_PSHOLD_PHYS, 0x1000u)) {
            *reinterpret_cast<volatile uint32_t *>(pshold.base) = 0u;
            __asm__ volatile("dsb sy" ::: "memory");
            IODelay(100000u);
            pshold.release();
        }
    }
    register uint64_t x0 __asm__("x0") = PSCI_0_2_FN_SYSTEM_RESET;
    __asm__ volatile("smc #0" : "+r"(x0) :: "x1", "x2", "x3", "memory");
    for (;;)
        __asm__ volatile("wfe");
}

static void emit_status_line(UsbCdcContext *c)
{
    uint64_t ticks = 0ULL, ns = 0ULL;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    const uint32_t up_s = static_cast<uint32_t>(ns / 1000000000ULL);
    const uint32_t up_ms = static_cast<uint32_t>((ns / 1000000ULL) % 1000ULL);

    const uint32_t c0 = (&enuma_cpufreq_mhz) ? enuma_cpufreq_mhz[0] : 0u;
    const uint32_t c1 = (&enuma_cpufreq_mhz) ? enuma_cpufreq_mhz[1] : 0u;
    const uint32_t c2 = (&enuma_cpufreq_mhz) ? enuma_cpufreq_mhz[2] : 0u;
    const uint32_t c3 = (&enuma_cpufreq_mhz) ? enuma_cpufreq_mhz[3] : 0u;
    const uint32_t g_lvl = (&native_gpu_dcvs) ? native_gpu_dcvs[1] : 0u;
    const uint32_t g_busy = (&native_gpu_dcvs) ? native_gpu_dcvs[2] : 0u;
    const uint32_t g_ok = (&native_gpu_dcvs) ? native_gpu_dcvs[3] : 0u;
    const uint32_t g_err = (&native_gpu_dcvs) ? native_gpu_dcvs[4] : 0u;
    const uint32_t g_rc = (&native_gpu_dcvs) ? native_gpu_dcvs[5] : 0u;
    const uint32_t g_vs = (&native_gpu_dcvs) ? native_gpu_dcvs[6] : 0u;
    const uint32_t g_ve = (&native_gpu_dcvs) ? native_gpu_dcvs[7] : 0u;
    const uint32_t g_q0 = (&native_gpu_dcvs) ? native_gpu_dcvs[8] : 0u;
    const uint32_t g_q1 = (&native_gpu_dcvs) ? native_gpu_dcvs[9] : 0u;
    const uint32_t g_pw = (&native_gpu_dcvs) ? native_gpu_dcvs[10] : 0u;
    const uint32_t g_in = (&native_gpu_dcvs) ? native_gpu_dcvs[11] : 0u;
    const uint32_t g_st = (&enuma_gpu_diag) ? enuma_gpu_diag[0] : 0u;
    const uint32_t g_pub = (&enuma_gpu_diag) ? enuma_gpu_diag[5] : 0u;

    const uint32_t b_icl = (&enuma_batt_diag) ? enuma_batt_diag[1] : 0u;
    const uint32_t b_rb  = (&enuma_batt_diag) ? enuma_batt_diag[5] : 0u;
    const uint32_t b_aps = (&enuma_batt_diag) ? enuma_batt_diag[3] : 0u;
    const uint32_t b_ch  = (&enuma_batt_diag) ? enuma_batt_diag[4] : 0u;

    const int32_t t_cpu = enuma_thermal_state.t_gold_prime_dc / 10;
    const int32_t t_gpu = enuma_thermal_state.t_gpu_dc / 10;
    const int32_t t_bat = enuma_thermal_state.t_batt_dc / 10;
    const uint32_t th_lvl = enuma_thermal_state.level;

    const uint32_t spmi_rdy = (&enuma_panic_spmi_premap)
        ? __atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE) : 0u;
    const uint32_t spmi_apid = (spmi_rdy == 1u) ? enuma_panic_spmi_premap.apid : 0u;

    char line[384];
    snprintf(line, sizeof(line),
             "[%u.%03us] CPU=%u/%u/%u L3=%u | GPU st=%u pub=%u lvl=%u busy=%u ok=%u err=%u rc=%u | T=%d/%d/%d th=%u | BATT icl=%u rb=%u aps=0x%x ch=0x%x | USB ev=%u tx=%u rx=%u | SPMI=%u/%u\r\n",
             up_s, up_ms, c0, c1, c2, c3, g_st, g_pub, g_lvl, g_busy, g_ok, g_err, g_rc,
             t_cpu, t_gpu, t_bat, th_lvl, b_icl, b_rb, b_aps, b_ch,
             c->dev.events_total, c->dev.tx_bytes, c->dev.rx_bytes, spmi_rdy, spmi_apid);
    (void)g_vs; (void)g_ve; (void)g_q0; (void)g_q1; (void)g_pw; (void)g_in;
    tx_enqueue_str(c, line);
}

static void emit_dpu_probe(UsbCdcContext *c)
{
    // Phase 0 read-only SM8250 DPU 6.0 + apps-smmu MDSS probe (ZERO MMIO writes).
    UsbMmio mdss = {};
    if (!mdss.init(0x0AE00000ULL, 0x30000u)) {
        tx_enqueue_str(c, "dpu: mdss map failed\r\n");
        return;
    }
    auto rd_mdss = [&](uint32_t off) -> uint32_t {
        return *reinterpret_cast<volatile uint32_t *>(mdss.base + off);
    };
    char line[256];
    snprintf(line, sizeof(line),
             "DPU CTL0: top=0x%x flush=0x%x intf=0x%x fetch=0x%x\r\n",
             rd_mdss(0x2014u), rd_mdss(0x2018u), rd_mdss(0x20F4u), rd_mdss(0x20FCu));
    tx_enqueue_str(c, line);

    static const struct { const char *name; uint32_t off; } kPipes[8] = {
        {"VIG0", 0x05000u}, {"VIG1", 0x07000u}, {"VIG2", 0x09000u}, {"VIG3", 0x0B000u},
        {"DMA0", 0x25000u}, {"DMA1", 0x27000u}, {"DMA2", 0x29000u}, {"DMA3", 0x2B000u},
    };
    for (unsigned i = 0; i < 8u; ++i) {
        const uint32_t addr = rd_mdss(kPipes[i].off + 0x14u);
        const uint32_t stride = rd_mdss(kPipes[i].off + 0x24u);
        const uint32_t xy = rd_mdss(kPipes[i].off + 0x08u);
        const uint32_t out_sz = rd_mdss(kPipes[i].off + 0x0Cu);
        if (addr != 0u || stride != 0u) {
            snprintf(line, sizeof(line),
                     "DPU %s: addr=0x%08x stride=0x%x xy=0x%x out=0x%x\r\n",
                     kPipes[i].name, addr, stride, xy, out_sz);
            tx_enqueue_str(c, line);
        }
    }
    mdss.release();

    // Read-only apps-smmu MDSS SID (0x820/0x822/0xC20/0xC22) scan
    const uint32_t idr0 = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR0);
    const uint32_t idr1 = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR1);
    const bool exids = ((idr0 >> 8) & 1u) != 0u;
    uint32_t num_smr = idr0 & 0xFFu;
    if (num_smr == 0u || num_smr > SM8250_SMMU_MAX_SMR) num_smr = SM8250_SMMU_MAX_SMR;
    const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    const uint32_t cb_base = (1u << (((idr1 >> 28) & 0x7u) + 1u)) * pg;
    const uint32_t id_bits = exids ? 0xFFFFu : SM8250_SMMU_SMR_ID_MASK;
    for (uint32_t i = 0; i < num_smr; ++i) {
        const uint32_t smr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_SMR(i));
        const uint32_t s2cr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_S2CR(i));
        const bool valid = exids ? ((s2cr & SM8250_SMMU_S2CR_EXIDVALID) != 0u)
                                 : ((smr & SM8250_SMMU_SMR_VALID) != 0u);
        if (!valid) continue;
        const uint32_t id = smr & id_bits;
        const uint32_t mask = (smr >> 16) & id_bits;
        if ((id & ~mask) == (0x820u & ~mask) || id == 0x820u || id == 0x822u || id == 0xC20u || id == 0xC22u) {
            const uint32_t cb = s2cr & 0xFFu;
            const uint32_t sctlr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, cb_base + cb * pg);
            snprintf(line, sizeof(line),
                     "SMMU MDSS smr[%u]=0x%08x s2cr=0x%08x cb=%u sctlr=0x%x\r\n",
                     i, smr, s2cr, cb, sctlr);
            tx_enqueue_str(c, line);
        }
    }
    if (&native_ufs_dpu_state && &enuma_dpu_smmu_diag) {
        snprintf(line, sizeof(line),
                 "DPU_SMMU state=0x%x cb=%u cbar=0x%x cba2r=0x%x sctlr0=0x%x sctlr1=0x%x fsr=0x%x\r\n",
                 native_ufs_dpu_state, enuma_dpu_smmu_diag[0], enuma_dpu_smmu_diag[1],
                 enuma_dpu_smmu_diag[2], enuma_dpu_smmu_diag[3], enuma_dpu_smmu_diag[4],
                 enuma_dpu_smmu_diag[5]);
        tx_enqueue_str(c, line);
    }
    if (&native_legacy_direct) {
        snprintf(line, sizeof(line),
                 "DPU_DIRECT flips=%u map=%u mfail=%u slow=%u maxus=%u fb=%u boot=%u fw=%u sd=0x%x\r\n",
                 native_legacy_direct[0], native_legacy_direct[1], native_legacy_direct[2],
                 native_legacy_direct[3], native_legacy_direct[4], native_legacy_direct[7],
                 native_legacy_direct[8], native_legacy_direct[9], native_legacy_direct[13]);
        tx_enqueue_str(c, line);
    }
    if (&native_legacy_swapstat && &native_legacy_surfaces) {
        const uint64_t goff = (&native_gop_gpu_offers) ? native_gop_gpu_offers : 0ULL;
        const uint64_t gcmp = (&native_gop_gpu_completions) ? native_gop_gpu_completions : 0ULL;
        snprintf(line, sizeof(line),
                 "DISP_SWAP kick=%u dir9=%u gop=%llu/%llu surf_n=%u sw=%u fmt0=0x%x fmt1=0x%x\r\n",
                 native_legacy_swapstat[7], native_legacy_swapstat[9],
                 static_cast<unsigned long long>(goff), static_cast<unsigned long long>(gcmp),
                 native_legacy_surfaces[0], native_legacy_surfaces[1],
                 native_legacy_surfaces[2], native_legacy_surfaces[5]);
        tx_enqueue_str(c, line);
    }
    if (&enuma_bl_diag) {
        snprintf(line, sizeof(line),
                 "KTZ8866 cfg1=0x%02x cfg2=0x%02x full=0x%02x lvl=%u sp=%u goal=%u ms=%u ctrl=%u\r\n",
                 enuma_bl_diag[0], enuma_bl_diag[1], enuma_bl_diag[2], enuma_bl_diag[3],
                 enuma_bl_diag[4], enuma_bl_diag[5], enuma_bl_diag[6], enuma_bl_diag[7]);
        tx_enqueue_str(c, line);
    }
    if (&enuma_bl_wake_diag) {
        snprintf(line, sizeof(line),
                 "BL_WAKE n=%u t=%ums goal=%u ms=%u\r\n",
                 enuma_bl_wake_diag[0], enuma_bl_wake_diag[1],
                 enuma_bl_wake_diag[2], enuma_bl_wake_diag[3]);
        tx_enqueue_str(c, line);
    }
    if (&enuma_btn_diag) {
        snprintf(line, sizeof(line),
                 "BTN ev=%u mask=0x%x t=%ums err=%u\r\n",
                 enuma_btn_diag[0], enuma_btn_diag[1],
                 enuma_btn_diag[2], enuma_btn_diag[3]);
        tx_enqueue_str(c, line);
    }
    if (&enuma_batt_wake_diag) {
        snprintf(line, sizeof(line),
                 "BATT_WAKE ext=%u chg=%u adp=%u t=%ums\r\n",
                 enuma_batt_wake_diag[0], enuma_batt_wake_diag[1],
                 enuma_batt_wake_diag[2], enuma_batt_wake_diag[3]);
        tx_enqueue_str(c, line);
    }
}

static void emit_crash_ring(UsbCdcContext *c)
{
    if (!(&enuma_crash_ring) || !(&enuma_crash_count)) {
        tx_enqueue_str(c, "CRASH not linked\r\n");
        return;
    }
    const uint32_t total = __atomic_load_n(&enuma_crash_count, __ATOMIC_ACQUIRE);
    static struct enuma_crash_entry snap[8];
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < 8u; ++i) {
        const uint32_t seq1 = __atomic_load_n(&enuma_crash_ring[i].seq, __ATOMIC_ACQUIRE);
        if (seq1 == 0u)
            continue;
        struct enuma_crash_entry tmp = enuma_crash_ring[i];
        const uint32_t seq2 = __atomic_load_n(&enuma_crash_ring[i].seq, __ATOMIC_ACQUIRE);
        if (seq1 == seq2 && tmp.seq == seq1) {
            tmp.comm[sizeof(tmp.comm) - 1u] = '\0';
            tmp.msg[sizeof(tmp.msg) - 1u] = '\0';
            snap[n++] = tmp;
        }
    }
    for (uint32_t i = 1u; i < n; ++i) {
        struct enuma_crash_entry key = snap[i];
        uint32_t j = i;
        while (j > 0u && snap[j - 1u].seq > key.seq) {
            snap[j] = snap[j - 1u];
            --j;
        }
        snap[j] = key;
    }
    char line[448];
    snprintf(line, sizeof(line), "CRASH total=%u captured=%u\r\n", total, n);
    tx_enqueue_str(c, line);
    for (uint32_t i = 0u; i < n; ++i) {
        const struct enuma_crash_entry &e = snap[i];
        snprintf(line, sizeof(line),
                 "[#%u +%us] %s pid=%d rv=0x%x sig=%u ns=%u code=0x%llx pc=0x%llx lr=0x%llx\r\n",
                 e.seq, e.uptime_s, e.comm[0] ? e.comm : "-", e.pid, e.rv, e.sig, e.ns,
                 static_cast<unsigned long long>(e.code),
                 static_cast<unsigned long long>(e.pc),
                 static_cast<unsigned long long>(e.lr));
        tx_enqueue_str(c, line);
        uint32_t btc = e.bt_count;
        if (btc > 16u) btc = 16u;
        if (btc > 0u) {
            const uint32_t first = (btc > 8u) ? 8u : btc;
            int pos = snprintf(line, sizeof(line), "  bt(%u):", btc);
            for (uint32_t f = 0u; f < first && pos > 0 && static_cast<size_t>(pos) + 24u < sizeof(line); ++f) {
                pos += snprintf(line + pos, sizeof(line) - static_cast<size_t>(pos),
                                " 0x%llx", static_cast<unsigned long long>(e.bt[f]));
            }
            if (pos > 0 && static_cast<size_t>(pos) + 3u <= sizeof(line))
                snprintf(line + pos, sizeof(line) - static_cast<size_t>(pos), "\r\n");
            tx_enqueue_str(c, line);
            if (btc > 8u) {
                pos = snprintf(line, sizeof(line), "  bt+8:");
                for (uint32_t f = 8u; f < btc && pos > 0 && static_cast<size_t>(pos) + 24u < sizeof(line); ++f) {
                    pos += snprintf(line + pos, sizeof(line) - static_cast<size_t>(pos),
                                    " 0x%llx", static_cast<unsigned long long>(e.bt[f]));
                }
                if (pos > 0 && static_cast<size_t>(pos) + 3u <= sizeof(line))
                    snprintf(line + pos, sizeof(line) - static_cast<size_t>(pos), "\r\n");
                tx_enqueue_str(c, line);
            }
        }
        if ((e.flags & 4u) != 0u && e.msg[0] != '\0') {
            char clean[sizeof(e.msg)];
            size_t j = 0u;
            for (; j + 1u < sizeof(clean) && e.msg[j] != '\0'; ++j) {
                const char ch = e.msg[j];
                clean[j] = (ch == '\r' || ch == '\n') ? ' ' : ch;
            }
            clean[j] = '\0';
            snprintf(line, sizeof(line), "  msg: %s\r\n", clean);
            tx_enqueue_str(c, line);
        }
    }
}

static int hex_nibble(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

static void handle_fw_open(UsbCdcContext *c, const char *path)
{
    static const char kFwPrefix[] = "/private/var/ngpu/firmware/";
    static constexpr size_t kFwPrefixLen = sizeof(kFwPrefix) - 1u;
    const size_t len = strlen(path);
    bool has_dotdot = false;
    for (size_t i = 0; i + 1u < len; ++i) {
        if (path[i] == '.' && path[i + 1u] == '.') {
            has_dotdot = true;
            break;
        }
    }
    if (len <= kFwPrefixLen || strncmp(path, kFwPrefix, kFwPrefixLen) != 0 ||
        has_dotdot || path[len - 1u] == '/') {
        tx_enqueue_str(c, "ERR fw-open bad-path\r\n");
        return;
    }
    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        tx_enqueue_str(c, "ERR fw-open no-ctx\r\n");
        return;
    }
    if (c->fw_vp != NULLVP) {
        (void)vnode_close(c->fw_vp, FWRITE, ctx);
        c->fw_vp = NULLVP;
        c->fw_off = 0;
    }
    vnode_t vp = NULLVP;
    const errno_t err = vnode_open(path, FWRITE | O_CREAT | O_TRUNC | O_NOFOLLOW,
                                   S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH, 0, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        char line[96];
        snprintf(line, sizeof(line), "ERR fw-open rc=%d\r\n", err);
        tx_enqueue_str(c, line);
        return;
    }
    if (vnode_vtype(vp) != VREG) {
        (void)vnode_close(vp, FWRITE, ctx);
        tx_enqueue_str(c, "ERR fw-open not-reg\r\n");
        return;
    }
    c->fw_vp = vp;
    c->fw_off = 0;
    tx_enqueue_str(c, "OK fw-open\r\n");
}

static void handle_fw_hex(UsbCdcContext *c, const char *hex)
{
    if (c->fw_vp == NULLVP) {
        tx_enqueue_str(c, "ERR fw-hex not-open\r\n");
        return;
    }
    const size_t hlen = strlen(hex);
    if (hlen == 0u || (hlen & 1u) != 0u || hlen > 512u) {
        tx_enqueue_str(c, "ERR fw-hex bad-len\r\n");
        return;
    }
    uint8_t raw[256];
    const size_t nbytes = hlen / 2u;
    for (size_t i = 0u; i < nbytes; ++i) {
        const int hi = hex_nibble(hex[i * 2u]);
        const int lo = hex_nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            tx_enqueue_str(c, "ERR fw-hex bad-hex\r\n");
            return;
        }
        raw[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        tx_enqueue_str(c, "ERR fw-hex no-ctx\r\n");
        return;
    }
    int resid = 0;
    const int err = vn_rdwr(UIO_WRITE, c->fw_vp, reinterpret_cast<caddr_t>(raw),
                            static_cast<int>(nbytes), c->fw_off, UIO_SYSSPACE,
                            IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
    char line[96];
    if (err != 0 || resid != 0) {
        snprintf(line, sizeof(line), "ERR fw-hex rc=%d resid=%d\r\n", err, resid);
        tx_enqueue_str(c, line);
        return;
    }
    c->fw_off += static_cast<off_t>(nbytes);
    snprintf(line, sizeof(line), "OK fw-hex %llu\r\n", static_cast<unsigned long long>(c->fw_off));
    tx_enqueue_str(c, line);
}

static void handle_fw_close(UsbCdcContext *c)
{
    if (c->fw_vp == NULLVP) {
        tx_enqueue_str(c, "ERR fw-close not-open\r\n");
        return;
    }
    vfs_context_t ctx = vfs_context_current();
    const off_t total_written = c->fw_off;
    const errno_t err = ctx ? vnode_close(c->fw_vp, FWRITE, ctx) : -1;
    c->fw_vp = NULLVP;
    c->fw_off = 0;
    char line[96];
    snprintf(line, sizeof(line), "OK fw-close bytes=%llu rc=%d\r\n",
             static_cast<unsigned long long>(total_written), err);
    tx_enqueue_str(c, line);
}

static uint32_t g_fps_reset_idx = 0u;
static uint32_t g_fps_reset_idle = 0u;

static void handle_command(UsbCdcContext *c, const char *cmd)
{
    if (strcmp(cmd, "ping") == 0) {
        tx_enqueue_str(c, "pong enuma-usb-cdc\r\n");
    } else if (strcmp(cmd, "status") == 0 || strcmp(cmd, "s") == 0) {
        emit_status_line(c);
        tx_enqueue_str(c, "=== END STATUS ===\r\n");
    } else if (strcmp(cmd, "dpu") == 0) {
        emit_dpu_probe(c);
        tx_enqueue_str(c, "=== END DPU ===\r\n");
    } else if (strcmp(cmd, "fps") == 0) {
        char line[224];
        uint64_t ticks = 0ULL, ns = 0ULL;
        clock_get_uptime(&ticks);
        absolutetime_to_nanoseconds(ticks, &ns);
        const uint32_t up_s = static_cast<uint32_t>(ns / 1000000000ULL);
        const uint32_t up_ms = static_cast<uint32_t>((ns / 1000000ULL) % 1000ULL);
        const uint32_t flips = (&native_legacy_direct) ? native_legacy_direct[0] : 0u;
        const uint32_t slow = (&native_legacy_direct) ? native_legacy_direct[3] : 0u;
        const uint32_t maxus = (&native_legacy_direct) ? native_legacy_direct[4] : 0u;
        const uint32_t fb = (&native_legacy_direct) ? native_legacy_direct[7] : 0u;
        const uint32_t fw = (&native_legacy_direct) ? native_legacy_direct[9] : 0u;
        const uint32_t kick = (&native_legacy_swapstat) ? native_legacy_swapstat[7] : 0u;
        const uint32_t dir9 = (&native_legacy_swapstat) ? native_legacy_swapstat[9] : 0u;
        const uint32_t glvl = (&native_gpu_dcvs) ? native_gpu_dcvs[1] : 0u;
        const uint32_t gbusy = (&native_gpu_dcvs) ? native_gpu_dcvs[2] : 0u;
        const uint32_t coh = (&enuma_gpu_coherent_diag) ? enuma_gpu_coherent_diag : 0u;
        snprintf(line, sizeof(line),
                 "FPS up=%u.%03us flips=%u slow=%u maxus=%u fb=%u fw=%u kick=%u dir9=%u gpu_lvl=%u busy=%u%% coh=0x%x\r\n",
                 up_s, up_ms, flips, slow, maxus, fb, fw, kick, dir9, glvl, gbusy, coh);
        tx_enqueue_str(c, line);
        if (&native_adreno_fence_wait) {
            snprintf(line, sizeof(line),
                     "FENCE b=%u,%u,%u,%u,%u,%u,%u,%u\r\n",
                     native_adreno_fence_wait[0], native_adreno_fence_wait[1],
                     native_adreno_fence_wait[2], native_adreno_fence_wait[3],
                     native_adreno_fence_wait[4], native_adreno_fence_wait[5],
                     native_adreno_fence_wait[6], native_adreno_fence_wait[7]);
            tx_enqueue_str(c, line);
        }
        if (&enuma_frame_dt_ring && &enuma_frame_dt_idx) {
            const uint32_t total = __atomic_load_n(&enuma_frame_dt_idx, __ATOMIC_ACQUIRE);
            const uint32_t since = total - g_fps_reset_idx;
            const uint32_t n = (since > 256u) ? 256u : since;
            const uint32_t idle = (&enuma_frame_dt_idle_gaps)
                ? (__atomic_load_n(&enuma_frame_dt_idle_gaps, __ATOMIC_RELAXED) - g_fps_reset_idle) : 0u;
            if (n > 0u) {
                uint32_t tmp[256];
                uint64_t sum_us = 0ULL;
                uint32_t j8 = 0u, j16 = 0u, j33 = 0u;
                const uint32_t start = total - n;
                for (uint32_t i = 0u; i < n; ++i) {
                    const uint32_t dt = enuma_frame_dt_ring[(start + i) & 255u];
                    tmp[i] = dt;
                    sum_us += dt;
                    if (dt > 8333u) j8++;
                    if (dt > 16667u) j16++;
                    if (dt > 33333u) j33++;
                }
                for (uint32_t i = 1u; i < n; ++i) {
                    const uint32_t key = tmp[i];
                    uint32_t j = i;
                    while (j > 0u && tmp[j - 1u] > key) {
                        tmp[j] = tmp[j - 1u];
                        --j;
                    }
                    tmp[j] = key;
                }
                const uint32_t avg_us = static_cast<uint32_t>(sum_us / n);
                const uint32_t avg_fps10 = (avg_us > 0u) ? (10000000u / avg_us) : 0u;
                uint32_t low1_cnt = n / 100u;
                if (low1_cnt < 1u) low1_cnt = 1u;
                uint64_t low1_sum = 0ULL;
                for (uint32_t i = n - low1_cnt; i < n; ++i) low1_sum += tmp[i];
                const uint32_t low1_us = static_cast<uint32_t>(low1_sum / low1_cnt);
                const uint32_t low1_fps10 = (low1_us > 0u) ? (10000000u / low1_us) : 0u;
                const uint32_t max_us = tmp[n - 1u];
                const uint32_t low01_fps10 = (max_us > 0u) ? (10000000u / max_us) : 0u;
                const uint32_t p50 = tmp[(n - 1u) * 50u / 100u];
                const uint32_t p95 = tmp[(n - 1u) * 95u / 100u];
                const uint32_t p99 = tmp[(n - 1u) * 99u / 100u];
                snprintf(line, sizeof(line),
                         "FRAMETIME n=%u avg=%u.%ufps(%u.%02ums) low1=%u.%ufps(%u.%02ums) low01=%u.%ufps(%u.%02ums)\r\n",
                         n,
                         avg_fps10 / 10u, avg_fps10 % 10u, avg_us / 1000u, (avg_us % 1000u) / 10u,
                         low1_fps10 / 10u, low1_fps10 % 10u, low1_us / 1000u, (low1_us % 1000u) / 10u,
                         low01_fps10 / 10u, low01_fps10 % 10u, max_us / 1000u, (max_us % 1000u) / 10u);
                tx_enqueue_str(c, line);
                snprintf(line, sizeof(line),
                         "FRAMETIME_P p50=%u.%02ums p95=%u.%02ums p99=%u.%02ums jank8/16/33=%u/%u/%u idle=%u\r\n",
                         p50 / 1000u, (p50 % 1000u) / 10u,
                         p95 / 1000u, (p95 % 1000u) / 10u,
                         p99 / 1000u, (p99 % 1000u) / 10u,
                         j8, j16, j33, idle);
                tx_enqueue_str(c, line);
            } else {
                snprintf(line, sizeof(line), "FRAMETIME n=0 idle=%u\r\n", idle);
                tx_enqueue_str(c, line);
            }
        }
        tx_enqueue_str(c, "=== END FPS ===\r\n");
    } else if (strcmp(cmd, "fps-reset") == 0) {
        if (&enuma_frame_dt_idx) g_fps_reset_idx = __atomic_load_n(&enuma_frame_dt_idx, __ATOMIC_ACQUIRE);
        if (&enuma_frame_dt_idle_gaps) g_fps_reset_idle = __atomic_load_n(&enuma_frame_dt_idle_gaps, __ATOMIC_RELAXED);
        tx_enqueue_str(c, "OK fps-reset\r\n");
    } else if (strcmp(cmd, "audio") == 0) {
        char line[192];
        if (&enuma_audio_diag) {
            snprintf(line, sizeof(line),
                     "AUDIO st=%u amps=%u/8 amp_rc=%d lpass=%u lpass_rc=%d mute=%u vol_q8=%d apr_tx=%u\r\n",
                     enuma_audio_diag[0], enuma_audio_diag[1], static_cast<int32_t>(enuma_audio_diag[2]),
                     enuma_audio_diag[3], static_cast<int32_t>(enuma_audio_diag[4]),
                     enuma_audio_diag[5], static_cast<int32_t>(enuma_audio_diag[6]), enuma_audio_diag[7]);
            tx_enqueue_str(c, line);
            if (&enuma_audio_hal_diag) {
                snprintf(line, sizeof(line),
                         "AUDIO_HAL pub=0x%x run=%u vol=%u mute=%u sio=%u ctrl=%u\r\n",
                         enuma_audio_hal_diag[0], enuma_audio_hal_diag[1], enuma_audio_hal_diag[2],
                         enuma_audio_hal_diag[3], enuma_audio_hal_diag[4], enuma_audio_hal_diag[5]);
                tx_enqueue_str(c, line);
            }
            if (&enuma_audio_get_pil_diag) {
                uint32_t pil[4] = {0u, 0u, 0u, 0u};
                enuma_audio_get_pil_diag(pil);
                snprintf(line, sizeof(line),
                         "AUDIO_PIL sub=%u r0=0x%x r1=0x%x smp2p=0x%x\r\n",
                         pil[0], pil[1], pil[2], pil[3]);
                tx_enqueue_str(c, line);
            }
        } else {
            tx_enqueue_str(c, "AUDIO not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO ===\r\n");
    } else if (strcmp(cmd, "audio-retry") == 0) {
        char line[96];
        if (&enuma_audio_retry_lpass) {
            const int rc = enuma_audio_retry_lpass();
            snprintf(line, sizeof(line), "AUDIO_RETRY rc=%d\r\n", rc);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "AUDIO_RETRY not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO-RETRY ===\r\n");
    } else if (strcmp(cmd, "audio-tone") == 0) {
        char line[96];
        if (&enuma_audio_play_test_tone) {
            const int rc = enuma_audio_play_test_tone(440u, 200u);
            snprintf(line, sizeof(line), "AUDIO_TONE rc=%d\r\n", rc);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "AUDIO_TONE not linked\r\n");
        }
        tx_enqueue_str(c, "=== END AUDIO-TONE ===\r\n");
    } else if (strncmp(cmd, "fw-open ", 8u) == 0) {
        handle_fw_open(c, cmd + 8);
    } else if (strncmp(cmd, "fw-hex ", 7u) == 0) {
        handle_fw_hex(c, cmd + 7);
    } else if (strcmp(cmd, "fw-close") == 0) {
        handle_fw_close(c);
    } else if (strcmp(cmd, "temp") == 0) {
        char line[256];
        snprintf(line, sizeof(line),
                 "TEMP active=%u th=%u tr=%u v0=0x%04x v1=0x%03x | silver=%d.%dC gp=%d.%dC gpu=%d.%dC ddr=%d.%dC wlan=%d.%dC soc_max=%d.%dC batt=%d.%dC | cap cpu=%u/%u/%uM gpu=%u boost=%u fcc=%u\r\n",
                 enuma_thermal_state.active, enuma_thermal_state.level, enuma_thermal_state.transitions,
                 enuma_thermal_state.valid_mask0, enuma_thermal_state.valid_mask1,
                 enuma_thermal_state.t_silver_dc / 10, (enuma_thermal_state.t_silver_dc >= 0 ? enuma_thermal_state.t_silver_dc : -enuma_thermal_state.t_silver_dc) % 10,
                 enuma_thermal_state.t_gold_prime_dc / 10, (enuma_thermal_state.t_gold_prime_dc >= 0 ? enuma_thermal_state.t_gold_prime_dc : -enuma_thermal_state.t_gold_prime_dc) % 10,
                 enuma_thermal_state.t_gpu_dc / 10, (enuma_thermal_state.t_gpu_dc >= 0 ? enuma_thermal_state.t_gpu_dc : -enuma_thermal_state.t_gpu_dc) % 10,
                 enuma_thermal_state.t_ddr_dc / 10, (enuma_thermal_state.t_ddr_dc >= 0 ? enuma_thermal_state.t_ddr_dc : -enuma_thermal_state.t_ddr_dc) % 10,
                 enuma_thermal_state.t_wlan_dc / 10, (enuma_thermal_state.t_wlan_dc >= 0 ? enuma_thermal_state.t_wlan_dc : -enuma_thermal_state.t_wlan_dc) % 10,
                 enuma_thermal_state.t_soc_max_dc / 10, (enuma_thermal_state.t_soc_max_dc >= 0 ? enuma_thermal_state.t_soc_max_dc : -enuma_thermal_state.t_soc_max_dc) % 10,
                 enuma_thermal_state.t_batt_dc / 10, (enuma_thermal_state.t_batt_dc >= 0 ? enuma_thermal_state.t_batt_dc : -enuma_thermal_state.t_batt_dc) % 10,
                 enuma_thermal_state.cpu_max_khz[0] / 1000u, enuma_thermal_state.cpu_max_khz[1] / 1000u,
                 enuma_thermal_state.cpu_max_khz[2] / 1000u, enuma_thermal_state.gpu_max_perf,
                 enuma_thermal_state.allow_boost, enuma_thermal_state.chg_max_fcc_ma);
        tx_enqueue_str(c, line);
        tx_enqueue_str(c, "=== END TEMP ===\r\n");
    } else if (strcmp(cmd, "wifi") == 0) {
        char line[192];
        if (&enuma_wifi_diag) {
            snprintf(line, sizeof(line),
                     "WIFI st=%u rc=%d vid=0x%08x bar0=0x%x mhi=0x%08x ee=%u mst=%u rdy=%u\r\n",
                     enuma_wifi_diag[0], static_cast<int32_t>(enuma_wifi_diag[1]),
                     enuma_wifi_diag[2], enuma_wifi_diag[3], enuma_wifi_diag[4],
                     enuma_wifi_diag[5], enuma_wifi_diag[6], enuma_wifi_diag[7]);
            tx_enqueue_str(c, line);
            if (&enuma_wifi_bar0_dump) {
                snprintf(line, sizeof(line),
                         "WIFI BAR0 [0]=0x%08x [8]=0x%08x [28]=0x%08x [48]=0x%08x [100]=0x%08x [108]=0x%08x iatu0=0x%08x rc_cmd=0x%08x\r\n",
                         enuma_wifi_bar0_dump[0], enuma_wifi_bar0_dump[1],
                         enuma_wifi_bar0_dump[2], enuma_wifi_bar0_dump[3],
                         enuma_wifi_bar0_dump[4], enuma_wifi_bar0_dump[5],
                         enuma_wifi_bar0_dump[6], enuma_wifi_bar0_dump[7]);
                tx_enqueue_str(c, line);
                if (enuma_wifi_diag[0] >= 8u) {
                    snprintf(line, sizeof(line),
                             "WIFI QMI qrtr_rx=%u wlfw_port=%u qmi_st=%u\r\n",
                             (enuma_wifi_bar0_dump[4] >> 16) & 0xFFFFu,
                             enuma_wifi_bar0_dump[4] & 0xFFFFu,
                             enuma_wifi_bar0_dump[5]);
                    tx_enqueue_str(c, line);
                }
            }
        } else {
            tx_enqueue_str(c, "WIFI not linked\r\n");
        }
        if (&enuma_wifi_net_diag) {
            snprintf(line, sizeof(line),
                     "WIFI_NET att=%u pwr=%u st=%u ioctl=%u last=%u scan=%u rx=%u tx=%u\r\n",
                     enuma_wifi_net_diag[0], enuma_wifi_net_diag[1],
                     enuma_wifi_net_diag[2], enuma_wifi_net_diag[3],
                     enuma_wifi_net_diag[4], enuma_wifi_net_diag[5],
                     enuma_wifi_net_diag[6], enuma_wifi_net_diag[7]);
            tx_enqueue_str(c, line);
        }
        // Dump valid apps-smmu SMRs (read-only, capped so tx_ring never truncates === END WIFI ===).
        const uint32_t idr0 = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR0);
        const uint32_t idr1 = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_IDR1);
        const bool exids = ((idr0 >> 8) & 1u) != 0u;
        uint32_t nsmr = idr0 & 0xFFu;
        if (nsmr == 0u || nsmr > 128u) nsmr = 128u;
        const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
        const uint32_t cbb = (1u << (((idr1 >> 28) & 0x7u) + 1u)) * pg;
        snprintf(line, sizeof(line), "SMMU idr0=0x%08x idr1=0x%08x nsmr=%u cb6_sctlr=0x%x\r\n",
                 idr0, idr1, nsmr, usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, cbb + 6u * pg));
        tx_enqueue_str(c, line);
        uint32_t printed_smrs = 0u;
        for (uint32_t i = 0; i < nsmr && printed_smrs < 24u; ++i) {
            const uint32_t smr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_SMR(i));
            const uint32_t s2cr = usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, SM8250_SMMU_GR0_S2CR(i));
            const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & SM8250_SMMU_SMR_VALID) != 0u);
            if (!valid) continue;
            const uint32_t cb = s2cr & 0xFFu;
            const uint32_t sctlr = (cb < 16u) ? usb_mmio_rd32(c, SM8250_DWC3_SPACE_SMMU, cbb + cb * pg) : 0xDEADu;
            snprintf(line, sizeof(line), "SMMU[%u] smr=0x%08x s2cr=0x%08x cb=%u sctlr=0x%x\r\n",
                     i, smr, s2cr, cb, sctlr);
            tx_enqueue_str(c, line);
            ++printed_smrs;
        }
        tx_enqueue_str(c, "=== END WIFI ===\r\n");
    } else if (strcmp(cmd, "bb") == 0) {
        char line[192];
        if (&enuma_baseband_diag) {
            snprintf(line, sizeof(line),
                     "BB st=%u rc=%d vid=0x%08x bar0=0x%x mhi=0x%08x ee=%u mst=%u rdy=%u\r\n",
                     enuma_baseband_diag[0], static_cast<int32_t>(enuma_baseband_diag[1]),
                     enuma_baseband_diag[2], enuma_baseband_diag[3], enuma_baseband_diag[4],
                     enuma_baseband_diag[5], enuma_baseband_diag[6], enuma_baseband_diag[7]);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "BB not linked\r\n");
        }
        tx_enqueue_str(c, "=== END BB ===\r\n");
    } else if (strcmp(cmd, "cam") == 0) {
        char line[192];
        if (&enuma_cam_diag) {
            snprintf(line, sizeof(line),
                     "CAM st=%u rc=%d pm8008=0x%08x front=0x%04x rear=0x%04x camss=0x%08x ldo=0x%x rdy=%u\r\n",
                     enuma_cam_diag[0], static_cast<int32_t>(enuma_cam_diag[1]),
                     enuma_cam_diag[2], enuma_cam_diag[3], enuma_cam_diag[4],
                     enuma_cam_diag[5], enuma_cam_diag[6], enuma_cam_diag[7]);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "CAM not linked\r\n");
        }
        tx_enqueue_str(c, "=== END CAM ===\r\n");
    } else if (strcmp(cmd, "crash") == 0) {
        emit_crash_ring(c);
        tx_enqueue_str(c, "=== END CRASH ===\r\n");
    } else if (strcmp(cmd, "gpu") == 0) {
        char line[256];
        if (&enuma_gpu_diag2 && &enuma_gpu_diag3) {
            snprintf(line, sizeof(line),
                     "GPU_HW diag2=0x%x,0x%x,0x%x,0x%x,0x%x,0x%x | fsr=0x%x rbbm=0x%x rptr=0x%x wptr=0x%x\r\n",
                     enuma_gpu_diag2[0], enuma_gpu_diag2[1], enuma_gpu_diag2[2],
                     enuma_gpu_diag2[3], enuma_gpu_diag2[4], enuma_gpu_diag2[5],
                     enuma_gpu_diag3[1], enuma_gpu_diag3[4],
                     (enuma_gpu_diag3[5] >> 16) & 0xFFFFu, enuma_gpu_diag3[5] & 0xFFFFu);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_table_switches) {
            snprintf(line, sizeof(line),
                     "GPU_TBL cp=%u cpu=%u mk=%u rm=%u live=%u peak=%u err=%u step=%u\r\n",
                     native_adreno_table_switches[0], native_adreno_table_switches[1],
                     native_adreno_table_switches[2], native_adreno_table_switches[3],
                     native_adreno_table_switches[4], native_adreno_table_switches[5],
                     native_adreno_table_switches[6], native_adreno_table_switches[7]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_cp_aperture) {
            snprintf(line, sizeof(line),
                     "GPU_AP avail=0x%x set=0x%x chk=0x%x mode=%u\r\n",
                     native_adreno_cp_aperture[0], native_adreno_cp_aperture[1],
                     native_adreno_cp_aperture[2], native_adreno_cp_aperture[3]);
            tx_enqueue_str(c, line);
        }
        if (&native_adreno_recovery && &native_adreno_recovery_fault) {
            snprintf(line, sizeof(line),
                     "GPU_REC n=%u ok=%u fail=%u last=%u | fault=0x%x,0x%x,0x%x,0x%x,0x%x\r\n",
                     native_adreno_recovery[0], native_adreno_recovery[1],
                     native_adreno_recovery[2], native_adreno_recovery[3],
                     native_adreno_recovery_fault[0], native_adreno_recovery_fault[1],
                     native_adreno_recovery_fault[2], native_adreno_recovery_fault[3],
                     native_adreno_recovery_fault[4]);
            tx_enqueue_str(c, line);
        }
        tx_enqueue_str(c, "=== END GPU ===\r\n");
    } else if (strcmp(cmd, "rtc") == 0) {
        char line[192];
        if (&enuma_rtc_get_diag) {
            struct enuma_rtc_diag_snap snap = {};
            enuma_rtc_get_diag(&snap);
            snprintf(line, sizeof(line),
                     "RTC apid=%d ee=%d ctrl=0x%02x raw=%u off=%lld wall=%lld restored=%u saves=%u errs=%u\r\n",
                     snap.apid, snap.ee, snap.ctrl, snap.raw,
                     static_cast<long long>(snap.offset), static_cast<long long>(snap.wall),
                     snap.restored, snap.saves, snap.errs);
            tx_enqueue_str(c, line);
        } else {
            tx_enqueue_str(c, "RTC not linked\r\n");
        }
        tx_enqueue_str(c, "=== END RTC ===\r\n");
    } else if (strncmp(cmd, "rtc-set ", 8u) == 0) {
        char line[192];
        const char *arg = cmd + 8;
        while (*arg == ' ')
            ++arg;
        uint64_t epoch = 0ULL;
        bool valid = (*arg >= '0' && *arg <= '9');
        while (*arg >= '0' && *arg <= '9') {
            const uint64_t d = static_cast<uint64_t>(*arg - '0');
            if (epoch > (0x7FFFFFFFFFFFFFFFULL - d) / 10ULL) {
                valid = false;
                break;
            }
            epoch = epoch * 10ULL + d;
            ++arg;
        }
        while (*arg == ' ')
            ++arg;
        if (!valid || *arg != '\0' || epoch == 0ULL) {
            tx_enqueue_str(c, "ERR rtc-set invalid epoch\r\n");
        } else if (!&enuma_rtc_set_utc) {
            tx_enqueue_str(c, "RTC not linked\r\n");
        } else if (enuma_rtc_set_utc(static_cast<long>(epoch)) == 1) {
            clock_set_calendar_microtime(static_cast<clock_sec_t>(epoch), 0);
            snprintf(line, sizeof(line), "OK rtc-set epoch=%llu\r\n",
                     static_cast<unsigned long long>(epoch));
            tx_enqueue_str(c, line);
            if (&enuma_rtc_get_diag) {
                struct enuma_rtc_diag_snap snap = {};
                enuma_rtc_get_diag(&snap);
                snprintf(line, sizeof(line),
                         "RTC apid=%d ee=%d ctrl=0x%02x raw=%u off=%lld wall=%lld restored=%u saves=%u errs=%u\r\n",
                         snap.apid, snap.ee, snap.ctrl, snap.raw,
                         static_cast<long long>(snap.offset), static_cast<long long>(snap.wall),
                         snap.restored, snap.saves, snap.errs);
                tx_enqueue_str(c, line);
            }
        } else {
            tx_enqueue_str(c, "ERR rtc-set failed\r\n");
        }
        tx_enqueue_str(c, "=== END RTC-SET ===\r\n");
    } else if (strcmp(cmd, "fastboot") == 0 || strcmp(cmd, "reboot-fastboot") == 0 ||
               strcmp(cmd, "reboot bootloader") == 0) {
        tx_enqueue_str(c, "OK reboot-fastboot\r\n");
        c->reboot_action = 2u;
    } else if (strcmp(cmd, "reboot") == 0) {
        tx_enqueue_str(c, "OK reboot\r\n");
        c->reboot_action = 1u;
    } else if (strcmp(cmd, "help") == 0) {
        tx_enqueue_str(c, "commands: ping | status | dpu | fps | fps-reset | gpu | wifi | bb | audio | audio-retry | audio-tone | rtc | rtc-set <epoch> | fw-open | fw-hex | fw-close | temp | crash | fastboot | reboot-fastboot | reboot | help\r\n");
    } else if (cmd[0] != '\0') {
        tx_enqueue_str(c, "unknown command (try: ping, status, dpu, fastboot, reboot, help)\r\n");
    }
}

static void usb_vendor_cb(void *ctx, uint8_t req, uint16_t val, uint16_t)
{
    auto *c = static_cast<UsbCdcContext *>(ctx);
    if (req == 0xFBu && (val == 1u || val == 2u))
        c->reboot_action = static_cast<uint32_t>(val);
}

static void usb_rx_cb(void *ctx, const uint8_t *data, size_t len)
{
    auto *c = static_cast<UsbCdcContext *>(ctx);
    for (size_t i = 0; i < len; ++i) {
        const char ch = static_cast<char>(data[i]);
        if (ch == '\r' || ch == '\n') {
            c->cmd_buf[c->cmd_len] = '\0';
            if (c->cmd_len > 0u)
                handle_command(c, c->cmd_buf);
            c->cmd_len = 0u;
        } else if (c->cmd_len + 1u < sizeof(c->cmd_buf)) {
            c->cmd_buf[c->cmd_len++] = ch;
        }
    }
}

static void usb_cdc_worker(void *, wait_result_t)
{
    memset(&g_ctx, 0, sizeof(g_ctx));
    // Pre-map PM8150 PON SPMI 8 KiB pages immediately for zero-allocation panic-to-fastboot.
    init_panic_spmi_premap();
    // Let HID, GPU, Backlight, Battery, and CpuFreq finish early init first.
    IOSleep(5000u);
    enuma_usb_diag[0] = 1u;

    // Guard against SError if UEFI/boot left USB30_PRIM GDSC or master clock off.
    {
        UsbMmio gcc = {};
        if (!gcc.init(0x0010F000ULL, 0x1000u)) {
            enuma_usb_diag[0] = 0xE0u;
            return;
        }
        const uint32_t gdscr = *reinterpret_cast<volatile uint32_t *>(gcc.base + 0x04u);
        const uint32_t mcbcr = *reinterpret_cast<volatile uint32_t *>(gcc.base + 0x10u);
        gcc.release();
        if (((gdscr & (1u << 31)) == 0u) || ((mcbcr & (1u << 31)) != 0u)) {
            enuma_usb_diag[0] = 0xE3u;
            enuma_usb_diag[1] = gdscr;
            enuma_usb_diag[2] = mcbcr;
            printf("enuma usb: usb30_prim unpowered gdscr=0x%x mcbcr=0x%x\n", gdscr, mcbcr);
            return;
        }
    }

    if (!g_ctx.dwc3.init(SM8250_USB0_DWC3_PHYS, SM8250_USB0_DWC3_SIZE) ||
        !g_ctx.smmu.init(SM8250_APPS_SMMU_PHYS, SM8250_APPS_SMMU_SIZE)) {
        enuma_usb_diag[0] = 0xE1u;
        printf("enuma usb: mmio map failed\n");
        g_ctx.dwc3.release();
        g_ctx.smmu.release();
        return;
    }
    (void)g_ctx.qscratch.init(SM8250_USB0_QSCRATCH_PHYS, SM8250_USB0_QSCRATCH_SIZE);
    (void)g_ctx.hsphy.init(SM8250_USB0_HSPHY_PHYS, SM8250_USB0_HSPHY_SIZE);

    static const struct sm8250_dwc3_ops kOps = {
        .ctx = &g_ctx,
        .mmio_read32 = usb_mmio_rd32,
        .mmio_write32 = usb_mmio_wr32,
        .delay_us = usb_delay_us,
        .memory_barrier = usb_mb,
        .dma_alloc = usb_dma_alloc,
        .dma_free = usb_dma_free,
        .rx_cb = usb_rx_cb,
        .dma_clean = usb_dma_clean,
        .dma_inv = usb_dma_inv,
        .vendor_cb = usb_vendor_cb,
    };

    enuma_usb_diag[0] = 2u;
    int rc = sm8250_dwc3_init(&g_ctx.dev, &kOps);
    enuma_usb_diag[1] = g_ctx.dev.gsnpsid;
    if (rc != SM8250_DWC3_OK) {
        enuma_usb_diag[0] = 0xE2u;
        enuma_usb_diag[2] = (rc == SM8250_DWC3_ERR_SMMU) ? g_ctx.dev.smmu_slot : static_cast<uint32_t>(-rc);
        printf("enuma usb: dwc3 init failed rc=%d gsnpsid=0x%x smmu_info=0x%x\n",
               rc, g_ctx.dev.gsnpsid, g_ctx.dev.smmu_slot);
        return;
    }

    enuma_usb_diag[0] = 3u;
    printf("enuma usb: cdc-acm ready gsnpsid=0x%x smmu_slot=%u\n",
           g_ctx.dev.gsnpsid, g_ctx.dev.smmu_slot);

    uint32_t tick = 0u;
    bool greeted = false;
    for (;;) {
        (void)sm8250_dwc3_poll(&g_ctx.dev);
        if (g_ctx.dev.configuration && g_ctx.dev.dtr) {
            if (!greeted) {
                greeted = true;
                tx_enqueue_str(&g_ctx, "UniXNU enuma USB CDC-ACM ready (commands: status, fastboot, reboot, help)\r\n");
                emit_status_line(&g_ctx);
            } else if (++tick >= 500u) { // ~1s periodic status
                tick = 0u;
                emit_status_line(&g_ctx);
            }
        } else {
            greeted = false;
            tick = 0u;
        }
        tx_flush_step(&g_ctx);

        if (g_ctx.reboot_action != 0u) {
            if (g_ctx.fw_vp != NULLVP) {
                vfs_context_t ctx = vfs_context_current();
                if (ctx)
                    (void)vnode_close(g_ctx.fw_vp, FWRITE, ctx);
                g_ctx.fw_vp = NULLVP;
                g_ctx.fw_off = 0;
            }
            const bool to_fastboot = (g_ctx.reboot_action == 2u);
            // Drain pending reply bytes safely from the outer loop (never recursively inside poll).
            for (unsigned i = 0; i < 30u; ++i) {
                tx_flush_step(&g_ctx);
                (void)sm8250_dwc3_poll(&g_ctx.dev);
                IOSleep(2u);
            }
            // Quiesce DWC3 (drop RUN_STOP) so host cleanly detaches the COM port before reset.
            uint32_t dctl = usb_mmio_rd32(&g_ctx, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL);
            usb_mmio_wr32(&g_ctx, SM8250_DWC3_SPACE_DWC3, DWC3_DCTL, dctl & ~DWC3_DCTL_RUN_STOP);
            usb_mb(&g_ctx);
            IOSleep(5u);
            trigger_psci_reboot(to_fastboot);
        }

        enuma_usb_diag[0] = g_ctx.dev.configuration ? 5u : (g_ctx.dev.connected ? 4u : 3u);
        enuma_usb_diag[2] = ((g_ctx.dev.events_total & 0xFFFFu) << 16) |
                            ((static_cast<uint32_t>(g_ctx.dev.dev_addr) & 0x7Fu) << 8) |
                            ((static_cast<uint32_t>(g_ctx.dev.configuration) & 0xFu) << 4) |
                            (static_cast<uint32_t>(g_ctx.dev.ep0_state) & 0xFu);
        enuma_usb_diag[3] = g_ctx.dev.events_total;
        enuma_usb_diag[4] = g_ctx.dev.tx_bytes;
        enuma_usb_diag[5] = g_ctx.dev.rx_bytes;

        IOSleep(2u);
    }
}

} // namespace

extern "C" void enuma_usb_cdc_start(void)
{
    static bool started = false;
    if (started) return;
    uint32_t mode = 0u;
    if (!PE_parse_boot_argn("enuma-usb-cdc", &mode, sizeof(mode)) || mode < 1u)
        return;
    started = true;
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(usb_cdc_worker, nullptr, &th) == KERN_SUCCESS && th)
        thread_deallocate(th);
}
