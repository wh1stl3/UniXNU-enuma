// SPDX-License-Identifier: BSD-2-Clause-Patent
// EnumaAudioDriver: Full IOKit speaker audio driver for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
// Wires 8x CS35L41 (i2c@984000 + i2c@98c000 + TLMM resets/pinmux), SMEM (0x80900000),
// GLINK ("lpass"/"apr_audio_svc"), IPCC (0x00408000), TLMM tert_tdm, Q6AFE/Q6ASM & 48kHz test tone.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "BoleroTxMacro.h"
#include "EnumaGeniI2c.h"
#include "Cs35l41Amp.h"
#include "Cs35l41Halo.h"
#include "EnumaSpeakerEffects.h"
#include "EnumaAudioGuard.h"
#include "EnumaAudioLowLat.h"
#include "EnumaAudioSpin.h"
#include "EnumaAudioAbi.h"
#include "J716fFat16.h"
#include "Sm8250LpassAudio.h"
extern volatile uint32_t enuma_slpi_audio_orient __attribute__((weak_import));
extern IOReturn armcpu_spi_share(uint32_t intid, void (*handler)(void *), void *context) __attribute__((weak_import));
extern void enuma_ipcc_notify_slpi_irq(void) __attribute__((weak_import));
volatile uint32_t enuma_audio_ipcc_diag[4] = {0u, 0u, 0u, 0u};
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));
}
#include "../AppsSmmuLock.h"

#define ENUMA_AUDIO_I2C_SOUTH_PHYS  0x00984000ULL  // qup1: wrap0 SE1
#define ENUMA_AUDIO_I2C_NORTH_PHYS  0x0098C000ULL  // qup3: wrap0 SE3
#define ENUMA_AUDIO_I2C_SIZE        0x00004000ULL
#define ENUMA_AUDIO_QUP_WRAP        0u
#define ENUMA_AUDIO_SE_SOUTH        1u
#define ENUMA_AUDIO_SE_NORTH        3u

#define ENUMA_AUDIO_SAMPLE_RATE     48000u
#define ENUMA_AUDIO_CHANNELS        8u
#define ENUMA_AUDIO_BITS            16u
#define ENUMA_AUDIO_SLOT_BITS       32u
#define ENUMA_AUDIO_TONE_FRAMES     960u           // 20 ms @ 48 kHz

extern "C" {
// Weak definitions for optional embedded squashed adsp.mbn firmware blob.
// Static Mach-O kernel links resolve these to (nullptr, 0) unless a firmware object overrides them.
__attribute__((weak)) const uint8_t *g_enuma_adsp_mbn_ptr = nullptr;
__attribute__((weak)) size_t g_enuma_adsp_mbn_len = 0u;

// Diag layout:
//   [0] = init_stage (0=uninit, 1=i2c_ok, 2=amps_probed, 3=amps_cfg, 4=smem_glink_ok, 5=lpass_ready, 6=tone_played)
//   [1] = probed_amp_count (0..8)
//   [2] = last_amp_rc (cast uint32_t)
//   [3] = lpass_state
//   [4] = last_lpass_rc (cast uint32_t)
//   [5] = muted (0/1)
//   [6] = volume_db_q8 (cast uint32_t)
//   [7] = apr_tx_count
volatile uint32_t enuma_audio_diag[8] = {};
// UserClient diag layout:
//   [0] = uc_opens
//   [1] = uc_start_io
//   [2] = uc_stop_io
//   [3] = uc_writes
//   [4] = uc_frames
//   [5] = uc_clock_patches
volatile uint32_t enuma_audio_uc_diag[6] = {};
// [0] = otp_ok_count, [1] = first_otp_id, [2] = amps_powered (0/1), [3] = io_active_count
volatile uint32_t enuma_audio_otp_diag[4] = {};
// [0] = halo_ok_count, [1] = halo_fail_mask, [2] = halo_first_rc, [3] = halo_enabled
volatile uint32_t enuma_audio_halo_diag[4] = {};
// Mic TX capture diag layout:
// [0]=rc, [1]=stage, [2]=dmic_idx, [3]=sub, [4]=done, [5]=read_bytes, [6]=read_frames,
// [7]=peak_abs, [8]=nonzero, [9]=mean_abs, [10]=tx_map_handle, [11]=tx_copp,
// [12]=s0_s1, [13]=last_op, [14]=last_st, [15]=runs
volatile uint32_t enuma_audio_mic_diag[16] = {};
extern volatile uint64_t enuma_last_touch_ns __attribute__((weak_import));
extern volatile uint32_t native_gpu_dcvs[15] __attribute__((weak_import));
char enuma_audio_adsp_crash[128] = {};
vm_offset_t phystokv(uint64_t pa);
uint64_t pmap_find_pa(void *pmap, uint64_t va);
}

static uint32_t audio_mmio_rd(void *ctx, uint32_t reg)
{
    return static_cast<volatile uint32_t *>(ctx)[reg / 4u];
}

static void audio_mmio_wr(void *ctx, uint32_t reg, uint32_t val)
{
    static_cast<volatile uint32_t *>(ctx)[reg / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void audio_delay_us(void *, unsigned us)
{
    IODelay(us);
}

static void pas_delay_us(void *, uint32_t us)
{
    IODelay(us);
}

static void glink_sleep_us(void *, uint32_t us)
{
    uint32_t ms = (us + 999u) / 1000u;
    IOSleep(ms > 0u ? ms : 1u);
}

static bool audio_map_mmio(uint64_t phys, uint64_t size,
                           IOMemoryDescriptor **outDesc,
                           IOMemoryMap **outMap, void **outVa)
{
    *outDesc = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);
    if (!*outDesc) return false;
    *outMap = (*outDesc)->map(kIOMapInhibitCache);
    if (!*outMap) {
        OSSafeReleaseNULL(*outDesc);
        return false;
    }
    *outVa = reinterpret_cast<void *>((*outMap)->getVirtualAddress());
    if (!*outVa) {
        OSSafeReleaseNULL(*outMap);
        OSSafeReleaseNULL(*outDesc);
        return false;
    }
    return true;
}

static bool audio_map_dram(uint64_t phys, uint64_t size,
                           IOMemoryDescriptor **outDesc,
                           IOMemoryMap **outMap, void **outVa)
{
    // Match NuwaAdsp.cpp: map PIL carveout as Write-Combine via IODeviceMemory so
    // unaligned memcpy tails succeed without WB cache speculation into neighbor XPU regions.
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) return false;
    *outDesc = mem;
    *outMap = mem->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    if (!*outMap) {
        OSSafeReleaseNULL(*outDesc);
        return false;
    }
    *outVa = reinterpret_cast<void *>((*outMap)->getVirtualAddress());
    if (!*outVa) {
        OSSafeReleaseNULL(*outMap);
        OSSafeReleaseNULL(*outDesc);
        return false;
    }
    return true;
}

static void clean_dcache_range(const void *addr, size_t len)
{
#ifdef __aarch64__
    if (addr && len > 0u) {
        uint64_t ctr = 0;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        size_t line = static_cast<size_t>(4u) << ((ctr >> 16) & 15u);
        uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(line - 1u);
        uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
        for (; p < end; p += line) {
            __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)addr;
    (void)len;
#endif
}

static void clean_inv_dcache_range(void *addr, size_t len)
{
#ifdef __aarch64__
    if (addr && len > 0u) {
        uint64_t ctr = 0;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        size_t line = static_cast<size_t>(4u) << ((ctr >> 16) & 15u);
        uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(line - 1u);
        uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
        for (; p < end; p += line) {
            __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)addr;
    (void)len;
#endif
}

struct enuma_audio_hw_ctx {
    struct enuma_geni_i2c i2c_south;
    struct enuma_geni_i2c i2c_north;
    bool south_ready;
    bool north_ready;
    volatile uint32_t *tlmm_west;
    volatile uint32_t *tlmm_south;
    volatile uint32_t *tlmm_north;
    volatile uint32_t *ipcc_base;
    uint8_t *smem_base;
    IOMemoryDescriptor *tcsr_desc;
    IOMemoryMap *tcsr_map;
    volatile uint32_t *tcsr_hwlock;
    IOMemoryDescriptor *qmp_desc;
    IOMemoryMap *qmp_map;
    volatile uint32_t *aoss_qmp;
    IOMemoryDescriptor *cmd_db_desc;
    IOMemoryMap *cmd_db_map;
    const uint8_t *cmd_db_base;
    IOMemoryDescriptor *rsc_desc;
    IOMemoryMap *rsc_map;
    volatile uint32_t *rsc_base;
    struct glink_smem_ring glink;
    bool glink_ready;
    bool adsp_pil_ready;
    struct sm8250_lpass_audio *lpass;
    IOLock *audio_lock;
    volatile thread_t audio_lock_owner;
};

static int cs35l41_i2c_write_cb(void *ctx, uint8_t bus_id, uint8_t addr7,
                                const uint8_t *buf, size_t len, int stop_stretch)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw) return -22;
    struct enuma_geni_i2c *bus = (bus_id == ENUMA_CS35L41_BUS_SOUTH)
                                     ? &hw->i2c_south
                                     : &hw->i2c_north;
    bool ready = (bus_id == ENUMA_CS35L41_BUS_SOUTH) ? hw->south_ready : hw->north_ready;
    if (!ready) return -5;
    return enuma_geni_i2c_write(bus, addr7, buf, len, stop_stretch);
}

static int cs35l41_i2c_read_cb(void *ctx, uint8_t bus_id, uint8_t addr7,
                               uint8_t *buf, size_t len)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw) return -22;
    struct enuma_geni_i2c *bus = (bus_id == ENUMA_CS35L41_BUS_SOUTH)
                                     ? &hw->i2c_south
                                     : &hw->i2c_north;
    bool ready = (bus_id == ENUMA_CS35L41_BUS_SOUTH) ? hw->south_ready : hw->north_ready;
    if (!ready) return -5;
    return enuma_geni_i2c_read(bus, addr7, buf, len);
}

static int cs35l41_gpio_set_cb(void *ctx, enum cs35l41_tlmm_tile tile,
                               uint8_t gpio, int level)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw) return -22;
    volatile uint32_t *base = sm8250_tlmm_find_tile(
        hw->tlmm_west, hw->tlmm_south, hw->tlmm_north, gpio);
    if (!base) {
        switch (tile) {
        case CS35L41_TLMM_WEST:  base = hw->tlmm_west; break;
        case CS35L41_TLMM_SOUTH: base = hw->tlmm_south; break;
        case CS35L41_TLMM_NORTH: base = hw->tlmm_north; break;
        }
    }
    if (!base) return -5;
    sm8250_tlmm_config_pin(base, gpio, 0u, 0u, 0u, 1, level);
    return 0;
}

static void lpass_doorbell_thunk(void *ctx)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw) return;
    sm8250_ipcc_ring_doorbell(hw->ipcc_base, SM8250_IPCC_CLIENT_LPASS,
                              SM8250_IPCC_SIGNAL_GLINK);
}

static constexpr size_t kAdspMbnMinBytes   = 4097u;               // > 4096 bytes
static constexpr size_t kAdspMbnMaxBytes   = 24u * 1024u * 1024u; // <= 24 MiB
static constexpr size_t kAdspVfsChunkBytes = 256u * 1024u;        // 256 KiB per vn_rdwr

static int load_adsp_mbn_from_vfs(uint8_t **out_buf, size_t *out_len)
{
    if (!out_buf || !out_len) {
        return LPASS_ERR_PARAM;
    }
    *out_buf = nullptr;
    *out_len = 0u;

    static const char *const kCandidatePaths[] = {
        "/private/var/ngpu/firmware/adsp/adsp.mbn",
        "/private/var/mobile/adsp.mbn",
    };

    vfs_context_t ctx = vfs_context_current();
    if (!ctx) {
        return LPASS_ERR_STATE;
    }

    for (size_t idx = 0u; idx < sizeof(kCandidatePaths) / sizeof(kCandidatePaths[0]); ++idx) {
        vnode_t vp = NULLVP;
        errno_t err = vnode_lookup(kCandidatePaths[idx], 0, &vp, ctx);
        if (err != 0 || vp == NULLVP) {
            continue;
        }

        if (vnode_vtype(vp) != VREG) {
            (void)vnode_put(vp);
            continue;
        }

        struct vnode_attr va;
        VATTR_INIT(&va);
        VATTR_WANTED(&va, va_data_size);
        err = vnode_getattr(vp, &va, ctx);
        if (err != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size) ||
            va.va_data_size < kAdspMbnMinBytes ||
            va.va_data_size > kAdspMbnMaxBytes) {
            (void)vnode_put(vp);
            continue;
        }

        const size_t file_size = static_cast<size_t>(va.va_data_size);
        uint8_t *buf = static_cast<uint8_t *>(IOMallocData(file_size));
        if (!buf) {
            (void)vnode_put(vp);
            return LPASS_ERR_NOMEM;
        }

        size_t offset = 0u;
        bool read_ok = true;
        kauth_cred_t cred = vfs_context_ucred(ctx);
        proc_t proc = vfs_context_proc(ctx);
        while (offset < file_size) {
            size_t rem = file_size - offset;
            int chunk = static_cast<int>(rem > kAdspVfsChunkBytes ? kAdspVfsChunkBytes : rem);
            int resid = 0;
            int rerr = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(buf + offset),
                               chunk, static_cast<off_t>(offset), UIO_SYSSPACE,
                               IO_NOAUTH, cred, &resid, proc);
            if (rerr != 0 || resid < 0 || resid >= chunk) {
                read_ok = false;
                break;
            }
            offset += static_cast<size_t>(chunk - resid);
        }

        (void)vnode_put(vp);

        if (!read_ok || offset != file_size ||
            buf[0] != 0x7Fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') {
            IOFreeData(buf, file_size);
            continue;
        }

        *out_buf = buf;
        *out_len = file_size;
        return LPASS_OK;
    }

    return LPASS_ERR_NOENT;
}

static int adsp_ufs_read_cb(void *ctx, uint64_t lba4k, uint32_t count4k, uint8_t *dst)
{
    uint32_t lun = *static_cast<const uint32_t *>(ctx);
    if (!&native_ufs_part_read) return J716F_FAT_ERR_IO;
    return native_ufs_part_read(lun, lba4k, count4k, dst) ? J716F_FAT_OK : J716F_FAT_ERR_IO;
}

static inline uint16_t adsp_le16(const uint8_t *p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
static inline uint32_t adsp_le32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

static int load_adsp_mbn_from_modem_lun4(uint8_t **out_buf, size_t *out_len)
{
    if (!out_buf || !out_len) return LPASS_ERR_PARAM;
    *out_buf = nullptr;
    *out_len = 0u;
    if (!&native_ufs_part_find || !&native_ufs_part_read) return LPASS_ERR_NOENT;

    uint32_t lun = 0u;
    uint64_t first = 0u, blocks = 0u;
    if (!native_ufs_part_find("modem_a", &lun, &first, &blocks) &&
        !native_ufs_part_find("modem_b", &lun, &first, &blocks)) {
        printf("enuma audio pil: modem_a/modem_b GPT not found\n");
        return LPASS_ERR_NOENT;
    }

    J716fFat16Vol vol = {};
    int frc = j716f_fat16_mount(&vol, adsp_ufs_read_cb, &lun, first, blocks);
    if (frc != J716F_FAT_OK) {
        printf("enuma audio pil: modem FAT16 mount failed rc=%d lun=%u lba=%llu\n",
               frc, lun, static_cast<unsigned long long>(first));
        return LPASS_ERR_IO;
    }

    J716fFat16File mdt = {};
    frc = j716f_fat16_find(&vol, "/image/adsp.mdt", &mdt);
    if (frc != J716F_FAT_OK || mdt.size < 52u || mdt.size > 65536u) {
        printf("enuma audio pil: /image/adsp.mdt missing/bad rc=%d sz=%u\n", frc, mdt.size);
        return LPASS_ERR_NOENT;
    }

    uint8_t *hdr = static_cast<uint8_t *>(IOMallocData(mdt.size));
    if (!hdr) return LPASS_ERR_NOMEM;
    frc = j716f_fat16_read(&vol, &mdt, 0u, hdr, mdt.size);
    if (frc != J716F_FAT_OK || hdr[0] != 0x7fu || hdr[1] != 'E' || hdr[2] != 'L' || hdr[3] != 'F' || hdr[4] != 1u) {
        IOFreeData(hdr, mdt.size);
        return LPASS_ERR_IO;
    }

    const uint32_t phoff = adsp_le32(hdr + 28u);
    const uint16_t phentsize = adsp_le16(hdr + 42u);
    const uint16_t phnum = adsp_le16(hdr + 44u);
    if (phentsize < 32u || phnum == 0u || phnum > 32u ||
        uint64_t(phoff) + uint64_t(phentsize) * phnum > mdt.size) {
        IOFreeData(hdr, mdt.size);
        return LPASS_ERR_IO;
    }

    uint64_t maxEnd = mdt.size;
    for (uint16_t i = 0u; i < phnum; ++i) {
        const uint8_t *ph = hdr + phoff + uint32_t(i) * phentsize;
        const uint32_t off = adsp_le32(ph + 4u);
        const uint32_t fsz = adsp_le32(ph + 16u);
        if (fsz == 0u) continue;
        const uint64_t end = uint64_t(off) + fsz;
        if (end > maxEnd) maxEnd = end;
    }
    if (maxEnd > (48ULL * 1024ULL * 1024ULL)) {
        IOFreeData(hdr, mdt.size);
        return LPASS_ERR_NOMEM;
    }

    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(static_cast<size_t>(maxEnd)));
    if (!buf) {
        IOFreeData(hdr, mdt.size);
        return LPASS_ERR_NOMEM;
    }
    memset(buf, 0, static_cast<size_t>(maxEnd));
    memcpy(buf, hdr, mdt.size);

    bool ok = true;
    for (uint16_t i = 0u; i < phnum; ++i) {
        const uint8_t *ph = hdr + phoff + uint32_t(i) * phentsize;
        const uint32_t off = adsp_le32(ph + 4u);
        const uint32_t fsz = adsp_le32(ph + 16u);
        if (fsz == 0u) continue;
        char bname[32];
        snprintf(bname, sizeof(bname), "/image/adsp.b%02u", unsigned(i));
        J716fFat16File bf = {};
        if (j716f_fat16_find(&vol, bname, &bf) != J716F_FAT_OK || bf.size < fsz ||
            j716f_fat16_read(&vol, &bf, 0u, buf + off, fsz) != J716F_FAT_OK) {
            printf("enuma audio pil: failed reading %s (need=%u got=%u)\n", bname, fsz, bf.size);
            ok = false;
            break;
        }
    }
    IOFreeData(hdr, mdt.size);
    if (!ok) {
        IOFreeData(buf, static_cast<size_t>(maxEnd));
        return LPASS_ERR_IO;
    }
    *out_buf = buf;
    *out_len = static_cast<size_t>(maxEnd);
    printf("enuma audio pil: loaded ADSP ELF read-only from LUN%u modem (%u segs, %zu B)\n",
           lun, unsigned(phnum), *out_len);
    return LPASS_OK;
}

static int lpass_pil_boot_cb(void *ctx)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw) return LPASS_ERR_PARAM;
    if (hw->adsp_pil_ready) return LPASS_OK;

    auto set_substep = [&](enum sm8250_pil_substep step) {
        if (hw->lpass) hw->lpass->pil_substep = static_cast<uint32_t>(step);
    };

    // Prefer embedded adsp.mbn if linked; next read-only LUN 4 modem_a/modem_b FAT16; fallback Data VFS.
    set_substep(PIL_SUBSTEP_VFS_LOAD);
    const uint8_t *mbn = g_enuma_adsp_mbn_ptr;
    size_t mbn_len = g_enuma_adsp_mbn_len;
    uint8_t *vfs_buf = nullptr;
    size_t vfs_len = 0u;
    if (!mbn || mbn_len == 0u) {
        int mrc = load_adsp_mbn_from_modem_lun4(&vfs_buf, &vfs_len);
        if (mrc != LPASS_OK) {
            mrc = load_adsp_mbn_from_vfs(&vfs_buf, &vfs_len);
        }
        if (mrc != LPASS_OK) {
            return mrc;
        }
        mbn = vfs_buf;
        mbn_len = vfs_len;
    }

    set_substep(PIL_SUBSTEP_ELF_PLAN);
    struct pil_elf_plan plan = {};
    int rc = pil_elf_plan_segments(mbn, mbn_len, SM8250_PIL_ADSP_PHYS,
                                   SM8250_PIL_ADSP_SIZE, &plan);
    if (rc != LPASS_OK) {
        if (vfs_buf) IOFreeData(vfs_buf, vfs_len);
        printf("enuma audio pil: elf plan failed rc=%d len=%zu\n", rc, mbn_len);
        return rc;
    }
    set_substep(PIL_SUBSTEP_ELF_BOUNDS);
    rc = pil_elf_validate_file_bounds(&plan, mbn_len);
    if (rc != LPASS_OK) {
        if (vfs_buf) IOFreeData(vfs_buf, vfs_len);
        printf("enuma audio pil: elf file bounds failed rc=%d len=%zu segs=%u\n",
               rc, mbn_len, plan.seg_count);
        return rc;
    }

    // Map TCSR SMEM hwlock 3 and AOSS QMP mailbox safely on demand.
    if (!hw->tcsr_hwlock) {
        void *tcsrVa = nullptr;
        if (audio_map_mmio(SM8250_TCSR_HWLOCK_SMEM_PHYS, SM8250_TCSR_HWLOCK_SIZE,
                           &hw->tcsr_desc, &hw->tcsr_map, &tcsrVa)) {
            hw->tcsr_hwlock = static_cast<volatile uint32_t *>(tcsrVa);
        }
    }
    if (!hw->aoss_qmp) {
        // Match NuwaAdsp.cpp:272-273: map AOP MSGRAM via IODeviceMemory with 1 KiB ceiling.
        IODeviceMemory *qmpMem = IODeviceMemory::withRange(SM8250_AOSS_QMP_PHYS,
                                                           SM8250_AOSS_QMP_MBOX_LIMIT);
        IOMemoryMap *qmpMap = qmpMem ? qmpMem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (qmpMap && qmpMap->getVirtualAddress() != 0) {
            hw->qmp_desc = qmpMem;
            hw->qmp_map = qmpMap;
            hw->aoss_qmp = reinterpret_cast<volatile uint32_t *>(qmpMap->getVirtualAddress());
        } else {
            OSSafeReleaseNULL(qmpMap);
            OSSafeReleaseNULL(qmpMem);
        }
    }

    if (!hw->cmd_db_base) {
        void *dbVa = nullptr;
        if (audio_map_mmio(SM8250_LPASS_CMD_DB_PHYS, SM8250_LPASS_CMD_DB_SIZE,
                           &hw->cmd_db_desc, &hw->cmd_db_map, &dbVa)) {
            hw->cmd_db_base = static_cast<const uint8_t *>(dbVa);
        }
    }
    if (!hw->rsc_base) {
        void *rscVa = nullptr;
        if (audio_map_mmio(SM8250_LPASS_RSC_DRV2_PHYS, SM8250_LPASS_RSC_DRV2_SIZE,
                           &hw->rsc_desc, &hw->rsc_map, &rscVa)) {
            hw->rsc_base = static_cast<volatile uint32_t *>(rscVa);
        }
    }

    // Serialize QMP, RPMh ARC rail vote, TZ PAS SMC64, and SMEM pre-alloc under AppsSmmuLock
    // (m_lock -> AppsSmmuLock order across all callers: audio_start_worker, ondemand, lpass-retry, enuma_audio_retry_lpass).
    struct sm8250_pas_ops pas = { nullptr, sm8250_tz_smc_default, pas_delay_us };
    int64_t smc_r0 = 0;
    uint64_t smc_r1 = 0;
    {
        AppsSmmuLock smmuGuard;

        // Vote LPASS-dedicated ARC power rails (lcx.lvl, lmx.lvl -> TURBO 0x180) via RPMh before PAS reset.
        if (hw->cmd_db_base && hw->rsc_base) {
            int rail_rc = sm8250_lpass_vote_arc_rails(hw->cmd_db_base, SM8250_LPASS_CMD_DB_SIZE,
                                                      hw->rsc_base, SM8250_LPASS_ARC_CORNER_TURBO,
                                                      pas_delay_us, nullptr);
            if (hw->lpass) hw->lpass->rail_last_rc = rail_rc;
            printf("enuma audio pil: RPMh lcx/lmx ARC vote rc=%d\n", rail_rc);
        } else if (hw->lpass) {
            hw->lpass->rail_last_rc = LPASS_ERR_STATE;
        }

        // Notify AOP of ADSP load_state=on via QMP mailbox (guarded by descriptor sanity + optional boot-arg).
        uint32_t no_qmp = 0u;
        (void)PE_parse_boot_argn("enuma-adsp-no-qmp", &no_qmp, sizeof(no_qmp));
        if (hw->aoss_qmp && hw->ipcc_base && no_qmp == 0u) {
            const uint32_t magic  = hw->aoss_qmp[QMP_DESC_MAGIC_OFF / 4u];
            const uint32_t u_link = hw->aoss_qmp[QMP_DESC_UCORE_LINK_STATE_OFF / 4u];
            const uint32_t u_ch   = hw->aoss_qmp[QMP_DESC_UCORE_CH_STATE_OFF / 4u];
            const uint32_t m_link = hw->aoss_qmp[QMP_DESC_MCORE_LINK_STATE_OFF / 4u];
            const uint32_t m_ch   = hw->aoss_qmp[QMP_DESC_MCORE_CH_STATE_OFF / 4u];
            const uint32_t m_sz   = hw->aoss_qmp[QMP_DESC_MCORE_MBOX_SIZE_OFF / 4u];
            const uint32_t m_off  = hw->aoss_qmp[QMP_DESC_MCORE_MBOX_OFF / 4u];
            const bool mbox_ok = (magic == QMP_DESC_MAGIC) &&
                                 (m_off >= 0x40u) && ((m_off & 3u) == 0u) &&
                                 (m_sz >= 64u) && (m_sz <= SM8250_AOSS_QMP_MBOX_LIMIT) &&
                                 ((uint64_t)m_off + (uint64_t)m_sz <= SM8250_AOSS_QMP_MBOX_LIMIT);
            uint32_t qflags = (magic == QMP_DESC_MAGIC ? (1u << 0) : 0u) |
                              (m_link == QMP_STATE_UP  ? (1u << 1) : 0u) |
                              (m_ch == QMP_STATE_UP    ? (1u << 2) : 0u) |
                              (u_link == QMP_STATE_UP  ? (1u << 3) : 0u) |
                              (u_ch == QMP_STATE_UP    ? (1u << 4) : 0u) |
                              (mbox_ok                 ? (1u << 5) : 0u) |
                              ((m_link == QMP_STATE_DOWN || m_ch == QMP_STATE_DOWN) ? (1u << 6) : 0u);
            if (hw->lpass) hw->lpass->qmp_diag_flags = qflags;
            int qmp_rc = LPASS_ERR_PROTO;
            if (mbox_ok) {
                qmp_rc = sm8250_qmp_send_adsp_load_state(hw->aoss_qmp, hw->ipcc_base, 1,
                                                         audio_delay_us, nullptr, 1000u);
            }
            if (hw->lpass) hw->lpass->qmp_last_rc = qmp_rc;
            printf("enuma audio pil: AOP QMP load_state=on rc=%d flags=0x%x\n", qmp_rc, qflags);
        } else if (hw->lpass) {
            hw->lpass->qmp_last_rc = (no_qmp != 0u) ? 0 : LPASS_ERR_STATE;
        }

        // Build contiguous .mdt metadata buffer (ehdr + phdrs + hash segment) for TZ PAS.
        set_substep(PIL_SUBSTEP_META_ALLOC);
        IOBufferMemoryDescriptor *metaBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, kIODirectionOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
            static_cast<mach_vm_size_t>(plan.meta_bytes), 0x00000000FFFFF000ULL);
        if (!metaBuf) {
            if (vfs_buf) IOFreeData(vfs_buf, vfs_len);
            return LPASS_ERR_NOMEM;
        }
        if (metaBuf->prepare(kIODirectionOut) != kIOReturnSuccess) {
            metaBuf->release();
            if (vfs_buf) IOFreeData(vfs_buf, vfs_len);
            return LPASS_ERR_NOMEM;
        }
        uint8_t *metaVa = static_cast<uint8_t *>(metaBuf->getBytesNoCopy());
        IOByteCount metaSegLen = 0;
        uint64_t metaPhys = static_cast<uint64_t>(metaBuf->getPhysicalSegment(0, &metaSegLen, kIOMemoryMapperNone));
        if (!metaVa || metaPhys == 0ULL || metaSegLen < plan.meta_bytes) {
            metaBuf->complete(kIODirectionOut);
            metaBuf->release();
            if (vfs_buf) IOFreeData(vfs_buf, vfs_len);
            return LPASS_ERR_NOMEM;
        }
        memset(metaVa, 0, static_cast<size_t>(plan.meta_bytes));
        memcpy(metaVa, mbn, static_cast<size_t>(plan.ehdr_bytes));
        memcpy(metaVa + plan.ehdr_bytes, mbn + plan.hash_offset,
               static_cast<size_t>(plan.hash_bytes));
        clean_dcache_range(metaVa, static_cast<size_t>(plan.meta_bytes));

        set_substep(PIL_SUBSTEP_PAS_INIT);
        rc = sm8250_pas_call_ex(&pas, TZ_PIL_INIT_ID, TZ_PIL_INIT_ARGINFO,
                                SM8250_LPASS_PAS_ID, metaPhys, 0ULL, &smc_r0, &smc_r1);
        if (hw->lpass) {
            hw->lpass->pas_last_r0 = static_cast<int32_t>(smc_r0);
            hw->lpass->pas_last_r1 = static_cast<uint32_t>(smc_r1);
        }
        if (rc == LPASS_OK) {
            set_substep(PIL_SUBSTEP_PAS_MEM_SETUP);
            rc = sm8250_pas_call_ex(&pas, TZ_PIL_MEM_ID, TZ_PIL_MEM_ARGINFO,
                                    SM8250_LPASS_PAS_ID, SM8250_PIL_ADSP_PHYS,
                                    plan.span_size, &smc_r0, &smc_r1);
            if (hw->lpass) {
                hw->lpass->pas_last_r0 = static_cast<int32_t>(smc_r0);
                hw->lpass->pas_last_r1 = static_cast<uint32_t>(smc_r1);
            }
        }

        // Map PIL ADSP DRAM as normal cacheable memory, copy segments, clean cache, and unmap before TZ auth_and_reset.
        if (rc == LPASS_OK) {
            set_substep(PIL_SUBSTEP_SEG_COPY);
            IOMemoryDescriptor *pilDesc = nullptr;
            IOMemoryMap *pilMap = nullptr;
            void *pilVaRaw = nullptr;
            if (!audio_map_dram(SM8250_PIL_ADSP_PHYS, SM8250_PIL_ADSP_SIZE,
                                &pilDesc, &pilMap, &pilVaRaw)) {
                rc = LPASS_ERR_NOMEM;
            } else {
                uint8_t *pilVa = static_cast<uint8_t *>(pilVaRaw);
                for (uint32_t i = 0u; i < plan.seg_count; ++i) {
                    const struct pil_elf_seg *s = &plan.segs[i];
                    uint8_t *dst = pilVa + s->region_offset;
                    if (s->filesz > 0u) {
                        memcpy(dst, mbn + s->file_offset, static_cast<size_t>(s->filesz));
                    }
                    if (s->memsz > s->filesz) {
                        memset(dst + s->filesz, 0, static_cast<size_t>(s->memsz - s->filesz));
                    }
                }
                __asm__ volatile("dsb sy" ::: "memory");
                OSSafeReleaseNULL(pilMap);
                OSSafeReleaseNULL(pilDesc);
            }
        }

        // Release VFS firmware buffer as soon as metadata & segments are copied (never hold 19 MB).
        if (vfs_buf) {
            IOFreeData(vfs_buf, vfs_len);
            vfs_buf = nullptr;
            vfs_len = 0u;
        }

        // Pre-allocate outbound SMP2P item 443 and SMEM GLINK-SMEM ring (items 478/479/480) BEFORE
        // PAS_AUTH_AND_RESET (matching NuwaAdsp.cpp:608-641) so ADSP sees clean descriptors and
        // APPS SMP2P endpoint immediately on boot.
        if (rc == LPASS_OK && hw->smem_base) {
            uint32_t partOff = 0u, partSize = 0u;
            if (sm8250_smem_find_partition(hw->smem_base, SM8250_SMEM_SIZE,
                                           SMEM_HOST_APPS, SMEM_HOST_ADSP,
                                           &partOff, &partSize) == LPASS_OK) {
                uint8_t *partBase = hw->smem_base + partOff;
                uint32_t descOff = 0u, descSize = 0u;
                uint32_t txOff = 0u, txSize = 0u;
                uint32_t smpOff = 0u, smpSize = 0u;
                bool hwlock_held = (hw->tcsr_hwlock != nullptr) &&
                                   (sm8250_tcsr_hwlock_try_lock(hw->tcsr_hwlock, 1000u) == LPASS_OK);
                int smpRc = sm8250_smp2p_init_outbound(partBase, partSize,
                                                       SMEM_ITEM_SMP2P_ADSP_OUT,
                                                       SMEM_HOST_APPS, SMEM_HOST_ADSP,
                                                       &smpOff, &smpSize);
                int dRc = LPASS_ERR_STATE, tRc = LPASS_ERR_STATE;
                if (!hw->glink_ready) {
                    // Linux qcom_glink_smem.c allocates 32 bytes for item 478 (XPRT_DESC)
                    // and 16 KiB for item 479 (TX FIFO); ADSP itself allocates item 480 (RX FIFO).
                    dRc = sm8250_smem_alloc_item(partBase, partSize, SMEM_ITEM_GLINK_XPRT_DESC,
                                                 32u, &descOff, &descSize);
                    tRc = (dRc == LPASS_OK)
                              ? sm8250_smem_alloc_item(partBase, partSize, SMEM_ITEM_GLINK_TX_FIFO,
                                                       16384u, &txOff, &txSize)
                              : dRc;
                }
                if (hwlock_held) {
                    sm8250_tcsr_hwlock_unlock(hw->tcsr_hwlock);
                }
                if (smpRc == LPASS_OK && smpSize >= SM8250_SMP2P_ITEM_SIZE) {
                    clean_dcache_range(partBase + smpOff, smpSize);
                }
                if (dRc == LPASS_OK && descSize >= 16u) {
                    volatile uint32_t *d32 = reinterpret_cast<volatile uint32_t *>(partBase + descOff);
                    uint32_t nwords = (descSize >= 32u) ? 8u : 4u;
                    for (uint32_t wi = 0u; wi < nwords; ++wi) d32[wi] = 0u;
                    __asm__ volatile("dsb sy" ::: "memory");
                    clean_dcache_range(partBase + descOff, descSize);
                }
                (void)tRc; (void)txOff; (void)txSize;
            }
        }

        if (rc == LPASS_OK) {
            set_substep(PIL_SUBSTEP_PAS_AUTH_RESET);
            rc = sm8250_pas_call_ex(&pas, TZ_PIL_AUTH_RESET_ID, TZ_PIL_AUTH_ARGINFO,
                                    SM8250_LPASS_PAS_ID, 0ULL, 0ULL, &smc_r0, &smc_r1);
            if (hw->lpass) {
                hw->lpass->pas_last_r0 = static_cast<int32_t>(smc_r0);
                hw->lpass->pas_last_r1 = static_cast<uint32_t>(smc_r1);
            }
        }

        metaBuf->complete(kIODirectionOut);
        metaBuf->release();
    }
    if (rc != LPASS_OK) {
        printf("enuma audio pil: failed step=%u rc=%d r0=%d r1=0x%x\n",
               hw->lpass ? hw->lpass->pil_substep : 0u, rc,
               static_cast<int>(smc_r0), static_cast<unsigned>(smc_r1));
        return rc;
    }

    // Poll ADSP->APPS SMP2P item 443 briefly (best-effort, matching NuwaAdsp.cpp which proceeds
    // directly to GLINK-SMEM handshake after PAS_AUTH_AND_RESET); abort only on FATAL bit.
    set_substep(PIL_SUBSTEP_SMP2P_WAIT);
    if (hw->smem_base) {
        uint32_t partOff = 0u, partSize = 0u;
        if (sm8250_smem_find_partition(hw->smem_base, SM8250_SMEM_SIZE,
                                       SMEM_HOST_APPS, SMEM_HOST_ADSP,
                                       &partOff, &partSize) == LPASS_OK) {
            const uint8_t *partBase = hw->smem_base + partOff;
            for (unsigned i = 0u; i < 100u; ++i) {
                uint32_t bits = 0u;
                int src = sm8250_smp2p_read_bits(partBase, partSize,
                                                 SMEM_ITEM_SMP2P_ADSP_IN, &bits);
                if (src == LPASS_OK) {
                    if (hw->lpass) hw->lpass->smp2p_last_bits = bits;
                    if ((bits & SM8250_SMP2P_BIT_FATAL) != 0u) {
                        printf("enuma audio pil: ADSP SMP2P fatal bits=0x%x\n", bits);
                        return LPASS_ERR_IO;
                    }
                    if ((bits & SM8250_SMP2P_BIT_READY) != 0u) {
                        break;
                    }
                }
                IOSleep(10u);
            }
        }
    }

    hw->adsp_pil_ready = true;
    printf("enuma audio pil: ADSP booted OK (span=0x%llx segs=%u)\n",
           static_cast<unsigned long long>(plan.span_size), plan.seg_count);
    return LPASS_OK;
}

static int discover_glink_rings(struct enuma_audio_hw_ctx *hw)
{
    if (!hw || !hw->smem_base) return LPASS_ERR_STATE;
    if (hw->glink_ready) return LPASS_OK;

    uint32_t partOff = 0u, partSize = 0u;
    int rc = sm8250_smem_find_partition(hw->smem_base, SM8250_SMEM_SIZE,
                                        SMEM_HOST_APPS, SMEM_HOST_ADSP,
                                        &partOff, &partSize);
    if (rc != LPASS_OK) return rc;

    // Ensure TCSR SMEM hwlock 3 is mapped before allocating SMEM items.
    if (!hw->tcsr_hwlock) {
        void *tcsrVa = nullptr;
        if (audio_map_mmio(SM8250_TCSR_HWLOCK_SMEM_PHYS, SM8250_TCSR_HWLOCK_SIZE,
                           &hw->tcsr_desc, &hw->tcsr_map, &tcsrVa)) {
            hw->tcsr_hwlock = static_cast<volatile uint32_t *>(tcsrVa);
        }
    }
    if (!hw->tcsr_hwlock) return LPASS_ERR_STATE;

    uint8_t *partBase = hw->smem_base + partOff;
    uint32_t descOff = 0u, descSize = 0u;
    uint32_t txOff = 0u, txSize = 0u;
    uint32_t rxOff = 0u, rxSize = 0u;

    rc = sm8250_tcsr_hwlock_try_lock(hw->tcsr_hwlock, 1000u);
    if (rc != LPASS_OK) return rc;
    int descRc = sm8250_smem_alloc_item(partBase, partSize, SMEM_ITEM_GLINK_XPRT_DESC,
                                        32u, &descOff, &descSize);
    int txRc = (descRc == LPASS_OK)
                   ? sm8250_smem_alloc_item(partBase, partSize, SMEM_ITEM_GLINK_TX_FIFO,
                                            16384u, &txOff, &txSize)
                   : descRc;
    sm8250_tcsr_hwlock_unlock(hw->tcsr_hwlock);

    if (descRc != LPASS_OK || descSize < 16u || txRc != LPASS_OK) {
        return LPASS_ERR_STATE;
    }

    // ADSP creates RX FIFO (item 480) after PIL boot; poll up to 5s for ADSP rcinit.
    int rxRc = LPASS_ERR_NOENT;
    for (unsigned i = 0u; i < 500u; ++i) {
        rxRc = sm8250_smem_find_item(partBase, partSize, SMEM_ITEM_GLINK_RX_FIFO,
                                     &rxOff, &rxSize);
        if (rxRc == LPASS_OK) break;
        IOSleep(10u);
    }
    if (rxRc != LPASS_OK) return rxRc;

    volatile uint32_t *descBase = reinterpret_cast<volatile uint32_t *>(partBase + descOff);
    uint8_t *txFifo = partBase + txOff;
    const uint8_t *rxFifo = partBase + rxOff;
    rc = glink_smem_ring_init(&hw->glink, descBase, txFifo, txSize, rxFifo, rxSize);
    hw->glink_ready = (rc == LPASS_OK);
    return rc;
}

static void refresh_adsp_smp2p_and_crash(struct enuma_audio_hw_ctx *hw, bool log_on_find)
{
    if (!hw || !hw->smem_base) return;
    uint32_t partOff = 0u, partSize = 0u;
    const uint8_t *crashPtr = nullptr;
    uint32_t crashLen = 0u;
    if (sm8250_smem_find_partition(hw->smem_base, SM8250_SMEM_SIZE,
                                   SMEM_HOST_APPS, SMEM_HOST_ADSP,
                                   &partOff, &partSize) == LPASS_OK) {
        const uint8_t *partBase = hw->smem_base + partOff;
        uint32_t bits = 0u;
        if (sm8250_smp2p_read_bits(partBase, partSize,
                                   SMEM_ITEM_SMP2P_ADSP_IN, &bits) == LPASS_OK) {
            if (hw->lpass) hw->lpass->smp2p_last_bits = bits;
            if (log_on_find) {
                IOLog("enuma audio glink: timeout re-read smp2p=0x%x\n", bits);
            }
        }
        uint32_t cOff = 0u, cSz = 0u;
        if (sm8250_smem_find_item(partBase, partSize, SMEM_ADSP_CRASH_REASON,
                                  &cOff, &cSz) == LPASS_OK && cSz > 0u) {
            crashPtr = partBase + cOff;
            crashLen = cSz;
        }
    }
    // Fallback 1: SMEM global partition (0xFFFE, 0xFFFE)
    if (!crashPtr) {
        uint32_t gOff = 0u, gSz = 0u;
        if (sm8250_smem_find_partition(hw->smem_base, SM8250_SMEM_SIZE,
                                       SMEM_HOST_GLOBAL, SMEM_HOST_GLOBAL,
                                       &gOff, &gSz) == LPASS_OK) {
            uint32_t cOff = 0u, cSz = 0u;
            if (sm8250_smem_find_item(hw->smem_base + gOff, gSz,
                                      SMEM_ADSP_CRASH_REASON, &cOff, &cSz) == LPASS_OK &&
                cSz > 0u) {
                crashPtr = hw->smem_base + gOff + cOff;
                crashLen = cSz;
            }
        }
    }
    // Fallback 2: Legacy global SMEM header toc[423] at offset 0xD0 + 423 * 16
    if (!crashPtr) {
        const size_t entOff = 0xD0u + static_cast<size_t>(SMEM_ADSP_CRASH_REASON) * 16u;
        if (entOff + 16u <= SM8250_SMEM_SIZE) {
            const volatile uint32_t *ent =
                reinterpret_cast<const volatile uint32_t *>(hw->smem_base + entOff);
            const uint32_t allocd = ent[0];
            const uint32_t off = ent[1];
            const uint32_t sz = ent[2];
            if (allocd == 1u && off > 0u && sz > 0u &&
                static_cast<uint64_t>(off) + static_cast<uint64_t>(sz) <= SM8250_SMEM_SIZE) {
                crashPtr = hw->smem_base + off;
                crashLen = sz;
            }
        }
    }
    if (crashPtr && crashLen > 0u) {
        const volatile uint8_t *src = reinterpret_cast<const volatile uint8_t *>(crashPtr);
        size_t outIdx = 0u;
        const size_t maxRead = (crashLen < 256u) ? static_cast<size_t>(crashLen) : 256u;
        for (size_t i = 0u; i < maxRead && outIdx + 1u < sizeof(enuma_audio_adsp_crash); ++i) {
            const uint8_t ch = src[i];
            if (ch == 0u) break;
            if (ch >= 0x20u && ch <= 0x7Eu) {
                enuma_audio_adsp_crash[outIdx++] = static_cast<char>(ch);
            } else if (ch == '\n' || ch == '\r' || ch == '\t') {
                enuma_audio_adsp_crash[outIdx++] = ' ';
            }
        }
        enuma_audio_adsp_crash[outIdx] = '\0';
        if (log_on_find && outIdx > 0u) {
            IOLog("enuma audio glink: ADSP crash reason (423): %s\n",
                  enuma_audio_adsp_crash);
        }
    }
}

static int lpass_glink_open_cb(void *ctx, const char *, const char *chan)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw) return LPASS_ERR_STATE;
    if (!hw->glink_ready) {
        if (hw->lpass) hw->lpass->pil_substep = static_cast<uint32_t>(PIL_SUBSTEP_GLINK_DISCOVER);
        int rc = discover_glink_rings(hw);
        if (rc != LPASS_OK) return rc;
    }
    if (hw->lpass) hw->lpass->pil_substep = static_cast<uint32_t>(PIL_SUBSTEP_GLINK_HANDSHAKE);
    hw->glink.poll_delay_us = glink_sleep_us;
    hw->glink.poll_delay_ctx = nullptr;
    int rc = glink_smem_handshake(&hw->glink, 1u, chan,
                                  lpass_doorbell_thunk, hw, 2000u);
    if (rc == LPASS_OK && hw->lpass) {
        hw->lpass->pil_substep = static_cast<uint32_t>(PIL_SUBSTEP_READY);
    } else {
        if (hw->lpass && hw->glink.rx_head_ptr && hw->glink.tx_tail_ptr) {
            // Pack GLINK ring state into pas_last_r1: [31:24]=flags, [23:12]=rx_head, [11:0]=tx_tail.
            uint32_t flags = (hw->glink.version_acked ? 1u : 0u) |
                             (hw->glink.channel_open ? 2u : 0u) |
                             (hw->glink.remote_intent_ready ? 4u : 0u);
            uint32_t rxh = (*hw->glink.rx_head_ptr) & 0xFFFu;
            uint32_t txt = (*hw->glink.tx_tail_ptr) & 0xFFFu;
            hw->lpass->pas_last_r1 = (flags << 24) | (rxh << 12) | txt;
        }
        // On GLINK handshake timeout, re-read SMP2P item 429 and check SMEM item 423 (ADSP crash reason).
        refresh_adsp_smp2p_and_crash(hw, true);
    }
    return rc;
}

static int lpass_send_apr_cb(void *ctx, const uint8_t *pkt, size_t len)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw || !hw->glink_ready) return LPASS_ERR_STATE;
    if (hw->glink.remote_iid_head == hw->glink.remote_iid_tail) {
        if (glink_smem_send_rx_intent_req(&hw->glink, static_cast<uint32_t>(len)) == LPASS_OK) {
            lpass_doorbell_thunk(hw);
        }
        uint8_t rxBuf[512];
        size_t rxLen = 0u;
        uint16_t cmd = 0u;
        for (unsigned i = 0u;
             i < 100u && hw->glink.remote_iid_head == hw->glink.remote_iid_tail; ++i) {
            bool got_any = false;
            for (unsigned d = 0u; d < 16u; ++d) {
                int prc = glink_smem_poll_rx(&hw->glink, rxBuf, sizeof(rxBuf), &rxLen, &cmd);
                if (prc != LPASS_OK) break;
                got_any = true;
                if (cmd == GLINK_CMD_OPEN || cmd == GLINK_CMD_RX_INTENT_REQ ||
                    cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT ||
                    cmd == GLINK_CMD_CLOSE) {
                    lpass_doorbell_thunk(hw);
                }
                if ((cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT) &&
                    rxLen > 0u && hw->lpass) {
                    (void)sm8250_lpass_audio_handle_apr_rx(hw->lpass, rxBuf, rxLen);
                }
                if (hw->glink.remote_iid_head != hw->glink.remote_iid_tail) {
                    break;
                }
            }
            if (hw->glink.remote_iid_head != hw->glink.remote_iid_tail) {
                break;
            }
            if (!got_any) {
                const bool unlock_for_sleep = hw->audio_lock &&
                    (__atomic_load_n(&hw->audio_lock_owner, __ATOMIC_ACQUIRE) == current_thread());
                if (unlock_for_sleep) {
                    __atomic_store_n(&hw->audio_lock_owner, nullptr, __ATOMIC_RELEASE);
                    IOLockUnlock(hw->audio_lock);
                }
                IOSleep(2u);
                if (unlock_for_sleep) {
                    IOLockLock(hw->audio_lock);
                    __atomic_store_n(&hw->audio_lock_owner, current_thread(), __ATOMIC_RELEASE);
                }
                if (!hw->glink_ready) {
                    return LPASS_ERR_STATE;
                }
            }
        }
    }
    return glink_smem_send_tx_data(&hw->glink, pkt, len);
}

static int lpass_recv_apr_cb(void *ctx, uint8_t *buf, size_t cap, size_t *out_len)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw || !hw->glink_ready) return LPASS_ERR_STATE;
    uint16_t cmd = 0u;
    int rc = glink_smem_poll_rx(&hw->glink, buf, cap, out_len, &cmd);
    if (rc == LPASS_OK &&
        (cmd == GLINK_CMD_OPEN || cmd == GLINK_CMD_RX_INTENT_REQ ||
         cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT ||
         cmd == GLINK_CMD_CLOSE)) {
        lpass_doorbell_thunk(hw);
    }
    return rc;
}

static void lpass_ring_ipcc_cb(void *ctx, uint32_t client_id, uint32_t signal_id)
{
    auto *hw = static_cast<struct enuma_audio_hw_ctx *>(ctx);
    if (!hw) return;
    sm8250_ipcc_ring_doorbell(hw->ipcc_base, client_id, signal_id);
}

static volatile uint32_t g_audio_ipcc_wake = 0u;
static volatile uint32_t *g_audio_ipcc_va = nullptr;
static bool g_audio_ipcc_attached = false;

static uint64_t audioNowNs()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

extern "C" void enuma_ipcc_notify_lpass_irq(void)
{
    __atomic_fetch_add(&enuma_audio_ipcc_diag[1], 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_audio_ipcc_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_audio_ipcc_wake)));
}

static void ipccAudioIsr(void *)
{
    volatile uint32_t *ipcc = g_audio_ipcc_va;
    if (!ipcc) return;
    uint32_t lpass_drained = 0u;
    uint32_t slpi_drained = 0u;
    for (unsigned i = 0u; i < 32u; ++i) {
        const uint32_t id = ipcc[SM8250_IPCC_REG_RECV_ID / 4u];
        if (id == 0xFFFFFFFFu) break;
        const uint32_t client = id >> 16;
        const uint32_t sig = id & 0xFFFFu;
        ipcc[SM8250_IPCC_REG_RECV_CLEAR / 4u] = id;
        __asm__ volatile("dsb sy" ::: "memory");
        if (client == SM8250_IPCC_CLIENT_LPASS && sig == SM8250_IPCC_SIGNAL_GLINK) {
            ++lpass_drained;
        } else if (client == 4u && (sig == 0u || sig == 2u)) {
            ++slpi_drained;
        }
    }
    if (lpass_drained) {
        __atomic_fetch_add(&enuma_audio_ipcc_diag[1], lpass_drained - 1u, __ATOMIC_RELAXED);
        enuma_ipcc_notify_lpass_irq();
    }
    if (slpi_drained && &enuma_ipcc_notify_slpi_irq) {
        enuma_ipcc_notify_slpi_irq();
    }
}

static void attachAudioIpccIrq(volatile uint32_t *ipcc_base)
{
    if (g_audio_ipcc_attached || !ipcc_base || !&armcpu_spi_share) return;
    uint32_t force_poll = 0u;
    if (PE_parse_boot_argn("enuma-audio-poll", &force_poll, sizeof(force_poll)) && force_poll != 0u) {
        return;
    }
    g_audio_ipcc_va = ipcc_base;
    __asm__ volatile("dmb ishst" ::: "memory");
    if (armcpu_spi_share(SM8250_IPCC_GIC_INTID, ipccAudioIsr, nullptr) == kIOReturnSuccess) {
        const uint32_t glink_id = (SM8250_IPCC_CLIENT_LPASS << 16) | SM8250_IPCC_SIGNAL_GLINK;
        ipcc_base[SM8250_IPCC_REG_RECV_ENABLE / 4u] = glink_id;
        __asm__ volatile("dsb sy" ::: "memory");
        g_audio_ipcc_attached = true;
        __atomic_store_n(&enuma_audio_ipcc_diag[0], 1u, __ATOMIC_RELEASE);
        IOLog("[enuma audio] IPCC IRQ enabled intid=%u\n", SM8250_IPCC_GIC_INTID);
    }
}

static void audioWaitIpcc(uint32_t timeout_ms)
{
    assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_audio_ipcc_wake)),
                        THREAD_UNINT, timeout_ms, NSEC_PER_MSEC);
    if (__atomic_exchange_n(&g_audio_ipcc_wake, 0u, __ATOMIC_ACQ_REL) != 0u) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        __atomic_fetch_add(&enuma_audio_ipcc_diag[2], 1u, __ATOMIC_RELAXED);
    } else {
        const wait_result_t wr = thread_block(THREAD_CONTINUE_NULL);
        __atomic_store_n(&g_audio_ipcc_wake, 0u, __ATOMIC_RELEASE);
        if (wr == THREAD_TIMED_OUT) {
            __atomic_fetch_add(&enuma_audio_ipcc_diag[3], 1u, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&enuma_audio_ipcc_diag[2], 1u, __ATOMIC_RELAXED);
        }
    }
}

class EnumaAudioDriver : public IOService {
    OSDeclareDefaultStructors(EnumaAudioDriver)

private:
    IOMemoryDescriptor *m_gccDesc = nullptr;
    IOMemoryMap *m_gccMap = nullptr;
    IOMemoryDescriptor *m_tlmmWestDesc = nullptr;
    IOMemoryMap *m_tlmmWestMap = nullptr;
    IOMemoryDescriptor *m_tlmmSouthDesc = nullptr;
    IOMemoryMap *m_tlmmSouthMap = nullptr;
    IOMemoryDescriptor *m_tlmmNorthDesc = nullptr;
    IOMemoryMap *m_tlmmNorthMap = nullptr;
    IOMemoryDescriptor *m_southDesc = nullptr;
    IOMemoryMap *m_southMap = nullptr;
    IOMemoryDescriptor *m_northDesc = nullptr;
    IOMemoryMap *m_northMap = nullptr;
    IOMemoryDescriptor *m_ipccDesc = nullptr;
    IOMemoryMap *m_ipccMap = nullptr;
    IOMemoryDescriptor *m_smemDesc = nullptr;
    IOMemoryMap *m_smemMap = nullptr;
    IOBufferMemoryDescriptor *m_pcmBuf = nullptr;
    bool m_pcmPrepared = false;
    IOBufferMemoryDescriptor *m_ctrlBuf = nullptr;
    IOBufferMemoryDescriptor *m_ringBuf = nullptr;
    EnumaAudioControl *m_ctrl = nullptr;
    int16_t *m_ring = nullptr;
    bool m_pacingRunning = false;
    volatile bool m_pacingStop = false;
    uint64_t m_paceNextFrame = 0u;
    IOLock *m_lock = nullptr;

    struct enuma_audio_hw_ctx m_hw = {};
    struct cs35l41_bus_ops m_csBusOps = {};
    struct cs35l41_amp m_amps[ENUMA_CS35L41_COUNT] = {};
    struct sm8250_lpass_transport_ops m_lpassOps = {};
    struct sm8250_lpass_audio m_lpass = {};

    unsigned m_probedCount = 0;
    unsigned m_haloOkCount = 0;
    ShengSpeakerEffects m_speakerFx = {};
    uint32_t m_speakerFxMode = 0u;
    uint64_t m_speakerFxPeriod = 0u;
    struct enuma_audio_guard m_guard = {};
    struct enuma_audio_spin_state m_spin = {};
    uint32_t m_audioHpfHz = 120u;
    uint32_t m_audioSpinMode = 1u;
    int16_t m_volumeDbQ8 = (int16_t)(-12 * 256);
    bool m_muted = false;
    bool m_ampsPowered = false;
    bool m_adspBringupSpawned = false;
    uint32_t m_ioActiveCount = 0u;
    uint64_t m_ampIdleDeadline = 0u;
    IOLock *m_inLock = nullptr;
    uint32_t m_inRefCount = 0u;
    volatile uint32_t m_inRunning = 0u;
    volatile uint32_t m_inThreadAlive = 0u;
    static constexpr uint32_t kInRingFrames = 32768u;
    uint32_t m_inWr = 0u;
    uint32_t m_inRd = 0u;
    volatile uint64_t m_inFrames = 0u;
    static constexpr uint32_t kPcmNumPeriods = 16u;
    static constexpr uint32_t kPcmPeriodBytes = 8192u;
    static constexpr uint32_t kPcmDmaBytes = kPcmNumPeriods * kPcmPeriodBytes; // 128 KiB (170.7 ms @ 48 kHz)
    static constexpr uint32_t kStreamChunkFrames = 512u;
    int16_t m_tdm8Scratch[kStreamChunkFrames * ENUMA_AUDIO_CHANNELS] = {};
    // Q30/Q12 excursion protection, volume-aware DRC, -6 dBFS limiter & 8-slot audio_spin state live in m_guard / m_spin.
    uint32_t m_streamPeriodIdx = 0u;

    bool mapMmio(uint64_t phys, uint64_t size, IOMemoryDescriptor **outDesc,
                 IOMemoryMap **outMap, void **outVa);
    bool ensurePcmDmaBuffer(size_t minBytes);
    void unmapAll();
    void publishAudioProperties();
    bool initHardwareAndSmem();
    void pollGlinkResponses(unsigned max_iters);
    void drainGlinkResponses(unsigned max_iters);

public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual IOReturn setProperties(OSObject *properties) override;
    virtual IOReturn newUserClient(task_t owningTask, void *securityID,
                                   UInt32 type, OSDictionary *properties,
                                   IOUserClient **handler) override;

    int applyVolumeDbQ8(int16_t db_q8);
    int applyMute(bool mute);
    void setIoActive(bool active);
    int playTestTone(uint32_t freq_hz, uint32_t duration_ms);
    int testAmpPower(bool enable);
    int testPcmOnly(uint32_t freq_hz, uint32_t duration_ms, uint32_t *out_done);
    int testMicCapture(uint32_t dmic_idx, uint32_t duration_ms);
    int startInputIO();
    void stopInputIO();
    uint32_t readInputPcmS16(int16_t *dst, uint32_t frames);
    void runInputLoop();
    int tryBringupLpass();
    void submitStereoPcm(const int16_t *stereo_in, uint32_t frames);
    IOBufferMemoryDescriptor *retainSharedMemory(UInt32 type);
    void ensurePacingThread();
    void runPacingLoop();
    void fillAprDiag(uint32_t out_apr[6]) const;
    void fillGlinkDiag(uint32_t out_glink[11]);
    void fillSpinDiag(uint32_t out_spin[6]);
};

OSDefineMetaClassAndStructors(EnumaAudioDriver, IOService)

// Selectors come from EnumaAudioAbi.h.

// Patch CoreAudio's 24 MHz host-clock constant in the dyld shared cache to SM8250's 19.2 MHz timer.
static IOReturn enumaSetHostClock(task_t task, uint64_t address)
{
    constexpr uint64_t kApple24MHz = 0x4176E36000000000ULL; // 24000000.0
    if (!task || (address & 7u) != 0u || address < 0x180000000ULL || address >= 0x400000000ULL) {
        return kIOReturnBadArgument;
    }
    IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(address, 8, kIODirectionOut, task);
    if (!memory) {
        return kIOReturnNoMemory;
    }
    IOReturn r = memory->prepare();
    if (r != kIOReturnSuccess) {
        memory->release();
        return r;
    }
    uint64_t seen = 0;
    r = copyin(address, &seen, 8) ? kIOReturnNotReadable : kIOReturnNoResources;
    const uint64_t pa = (r == kIOReturnNoResources) ? pmap_find_pa(get_task_pmap(task), address) : 0;
    if (pa != 0) {
        volatile uint64_t *value = reinterpret_cast<volatile uint64_t *>(phystokv(pa));
        mach_timebase_info_data_t tb = {0, 0};
        clock_timebase_info(&tb);
        const uint64_t hz = (tb.numer != 0u) ? (1000000000ULL * tb.denom / tb.numer) : 19200000ULL;
        const unsigned top = 63u - static_cast<unsigned>(__builtin_clzll(hz));
        const uint64_t bits = (static_cast<uint64_t>(1023u + top) << 52) |
                              ((hz << (52u - top)) & ((1ULL << 52) - 1ULL));
        r = kIOReturnUnsupported;
        if (*value == seen && (seen == kApple24MHz || seen == bits)) {
            *value = bits;
            __asm__ volatile("dsb sy" ::: "memory");
            __atomic_fetch_add(&enuma_audio_uc_diag[5], 1u, __ATOMIC_RELAXED);
            r = kIOReturnSuccess;
        }
    }
    memory->complete();
    memory->release();
    return r;
}

class EnumaAudioUserClient : public IOUserClient {
    OSDeclareDefaultStructors(EnumaAudioUserClient)

private:
    EnumaAudioDriver *m_owner = nullptr;
    task_t m_task = nullptr;
    bool m_ioStarted = false;

public:
    void setClientTask(task_t task) { m_task = task; }

    virtual bool start(IOService *provider) override
    {
        if (!IOUserClient::start(provider)) {
            return false;
        }
        m_owner = OSDynamicCast(EnumaAudioDriver, provider);
        if (!m_owner) {
            return false;
        }
        __atomic_fetch_add(&enuma_audio_uc_diag[0], 1u, __ATOMIC_RELAXED);
        return true;
    }

    virtual void stop(IOService *provider) override
    {
        if (m_owner && m_ioStarted) {
            m_ioStarted = false;
            m_owner->setIoActive(false);
        }
        m_owner = nullptr;
        IOUserClient::stop(provider);
    }

    virtual IOReturn clientClose() override
    {
        if (m_owner && m_ioStarted) {
            m_ioStarted = false;
            m_owner->setIoActive(false);
        }
        terminate();
        return kIOReturnSuccess;
    }

    virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
                                         IOMemoryDescriptor **memory) override
    {
        if (!m_owner || !options || !memory) {
            return kIOReturnBadArgument;
        }
        IOBufferMemoryDescriptor *m = m_owner->retainSharedMemory(type);
        if (!m) {
            return kIOReturnBadArgument;
        }
        *options = 0;
        *memory = m;
        return kIOReturnSuccess;
    }

    virtual IOReturn externalMethod(uint32_t selector,
                                    IOExternalMethodArguments *arguments,
                                    IOExternalMethodDispatch *dispatch = nullptr,
                                    OSObject *target = nullptr,
                                    void *reference = nullptr) override
    {
        (void)dispatch;
        (void)target;
        (void)reference;
        if (!m_owner) {
            return kIOReturnNotAttached;
        }
        switch (selector) {
        case kEnumaAudioSelStartIO:
            __atomic_fetch_add(&enuma_audio_uc_diag[1], 1u, __ATOMIC_RELAXED);
            if (!m_ioStarted) {
                m_ioStarted = true;
                m_owner->setIoActive(true);
            }
            return kIOReturnSuccess;
        case kEnumaAudioSelStopIO:
            __atomic_fetch_add(&enuma_audio_uc_diag[2], 1u, __ATOMIC_RELAXED);
            if (m_ioStarted) {
                m_ioStarted = false;
                m_owner->setIoActive(false);
            }
            return kIOReturnSuccess;
        case kEnumaAudioSelWritePcmS16: {
            if (!arguments || !arguments->structureInput ||
                arguments->structureInputSize < 4u ||
                (arguments->structureInputSize & 3u) != 0u ||
                arguments->structureInputSize > 16384u) {
                return kIOReturnBadArgument;
            }
            const int16_t *pcm = static_cast<const int16_t *>(arguments->structureInput);
            const uint32_t frames = arguments->structureInputSize / 4u;
            __atomic_fetch_add(&enuma_audio_uc_diag[3], 1u, __ATOMIC_RELAXED);
            __atomic_fetch_add(&enuma_audio_uc_diag[4], frames, __ATOMIC_RELAXED);
            m_owner->submitStereoPcm(pcm, frames);
            return kIOReturnSuccess;
        }
        case kEnumaAudioSelSetHostClock:
            if (!arguments || arguments->scalarInputCount != 1u || arguments->structureInputSize != 0u) {
                return kIOReturnBadArgument;
            }
            return enumaSetHostClock(m_task, arguments->scalarInput[0]);
        case kEnumaAudioSelStartInputIO:
            return (m_owner->startInputIO() == 0) ? kIOReturnSuccess : kIOReturnNotReady;
        case kEnumaAudioSelStopInputIO:
            m_owner->stopInputIO();
            return kIOReturnSuccess;
        case kEnumaAudioSelReadInputPcm: {
            if (!arguments || !arguments->structureOutput ||
                arguments->structureOutputSize < 2u ||
                (arguments->structureOutputSize & 1u) != 0u ||
                arguments->structureOutputSize > 16384u) {
                return kIOReturnBadArgument;
            }
            int16_t *dst = static_cast<int16_t *>(arguments->structureOutput);
            const uint32_t frames = arguments->structureOutputSize / 2u;
            (void)m_owner->readInputPcmS16(dst, frames);
            return kIOReturnSuccess;
        }
        default:
            return kIOReturnUnsupported;
        }
    }
};

OSDefineMetaClassAndStructors(EnumaAudioUserClient, IOUserClient)

static EnumaAudioDriver *g_enumaAudioInstance = nullptr;

bool EnumaAudioDriver::mapMmio(uint64_t phys, uint64_t size,
                               IOMemoryDescriptor **outDesc,
                               IOMemoryMap **outMap, void **outVa)
{
    return audio_map_mmio(phys, size, outDesc, outMap, outVa);
}

bool EnumaAudioDriver::ensurePcmDmaBuffer(size_t minBytes)
{
    if (minBytes == 0u || minBytes > (16u * 1024u * 1024u)) {
        return false;
    }
    const size_t allocBytes = (minBytes + 4095u) & ~static_cast<size_t>(4095u);
    if (!m_pcmBuf) {
        IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, kIODirectionOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
            allocBytes, 0x00000000FFFFF000ULL);
        if (!buf) {
            return false;
        }
        if (buf->prepare(kIODirectionOut) != kIOReturnSuccess) {
            buf->release();
            return false;
        }
        uint8_t *va = static_cast<uint8_t *>(buf->getBytesNoCopy());
        IOByteCount pcmSegLen = 0;
        uint64_t phys = static_cast<uint64_t>(buf->getPhysicalSegment(0, &pcmSegLen, kIOMemoryMapperNone));
        if (!va || phys == 0ULL || pcmSegLen < allocBytes) {
            buf->complete(kIODirectionOut);
            buf->release();
            return false;
        }
        m_pcmBuf = buf;
        m_pcmPrepared = true;
        m_lpass.pcm_dma_va = va;
        m_lpass.pcm_dma_phys = phys;
        m_lpass.pcm_dma_size = static_cast<uint32_t>(allocBytes);
    }
    return m_pcmBuf && m_pcmPrepared && m_lpass.pcm_dma_va &&
           m_lpass.pcm_dma_phys != 0ULL && m_lpass.pcm_dma_size >= minBytes;
}

void EnumaAudioDriver::unmapAll()
{
    m_lpass.pcm_dma_va = nullptr;
    m_lpass.pcm_dma_phys = 0ULL;
    m_lpass.pcm_dma_size = 0u;
    if (m_pcmBuf) {
        if (m_pcmPrepared) {
            m_pcmBuf->complete(kIODirectionOut);
            m_pcmPrepared = false;
        }
        m_pcmBuf->release();
        m_pcmBuf = nullptr;
    }
    OSSafeReleaseNULL(m_hw.rsc_map);
    OSSafeReleaseNULL(m_hw.rsc_desc);
    m_hw.rsc_base = nullptr;
    OSSafeReleaseNULL(m_hw.cmd_db_map);
    OSSafeReleaseNULL(m_hw.cmd_db_desc);
    m_hw.cmd_db_base = nullptr;
    OSSafeReleaseNULL(m_hw.qmp_map);
    OSSafeReleaseNULL(m_hw.qmp_desc);
    m_hw.aoss_qmp = nullptr;
    OSSafeReleaseNULL(m_hw.tcsr_map);
    OSSafeReleaseNULL(m_hw.tcsr_desc);
    m_hw.tcsr_hwlock = nullptr;
    OSSafeReleaseNULL(m_smemMap);
    OSSafeReleaseNULL(m_smemDesc);
    m_hw.smem_base = nullptr;
    OSSafeReleaseNULL(m_ipccMap);
    OSSafeReleaseNULL(m_ipccDesc);
    OSSafeReleaseNULL(m_northMap);
    OSSafeReleaseNULL(m_northDesc);
    OSSafeReleaseNULL(m_southMap);
    OSSafeReleaseNULL(m_southDesc);
    OSSafeReleaseNULL(m_tlmmNorthMap);
    OSSafeReleaseNULL(m_tlmmNorthDesc);
    OSSafeReleaseNULL(m_tlmmSouthMap);
    OSSafeReleaseNULL(m_tlmmSouthDesc);
    OSSafeReleaseNULL(m_tlmmWestMap);
    OSSafeReleaseNULL(m_tlmmWestDesc);
    OSSafeReleaseNULL(m_gccMap);
    OSSafeReleaseNULL(m_gccDesc);
}

bool EnumaAudioDriver::initHardwareAndSmem()
{
    void *gccVa = nullptr;
    void *westVa = nullptr, *southTlmmVa = nullptr, *northTlmmVa = nullptr;
    void *southVa = nullptr, *northVa = nullptr;
    void *ipccVa = nullptr, *smemVa = nullptr;

    if (!mapMmio(ENUMA_GCC_BASE_PHYS, ENUMA_GCC_SIZE, &m_gccDesc, &m_gccMap, &gccVa))
        return false;
    if (mapMmio(SM8250_TLMM_WEST_PHYS, SM8250_TLMM_TILE_SIZE, &m_tlmmWestDesc, &m_tlmmWestMap, &westVa))
        m_hw.tlmm_west = static_cast<volatile uint32_t *>(westVa);
    if (mapMmio(SM8250_TLMM_SOUTH_PHYS, SM8250_TLMM_TILE_SIZE, &m_tlmmSouthDesc, &m_tlmmSouthMap, &southTlmmVa))
        m_hw.tlmm_south = static_cast<volatile uint32_t *>(southTlmmVa);
    if (mapMmio(SM8250_TLMM_NORTH_PHYS, SM8250_TLMM_TILE_SIZE, &m_tlmmNorthDesc, &m_tlmmNorthMap, &northTlmmVa))
        m_hw.tlmm_north = static_cast<volatile uint32_t *>(northTlmmVa);

    if (!mapMmio(ENUMA_AUDIO_I2C_SOUTH_PHYS, ENUMA_AUDIO_I2C_SIZE, &m_southDesc, &m_southMap, &southVa))
        return false;
    if (!mapMmio(ENUMA_AUDIO_I2C_NORTH_PHYS, ENUMA_AUDIO_I2C_SIZE, &m_northDesc, &m_northMap, &northVa))
        return false;
    if (mapMmio(SM8250_IPCC_PHYS, SM8250_IPCC_SIZE, &m_ipccDesc, &m_ipccMap, &ipccVa)) {
        m_hw.ipcc_base = static_cast<volatile uint32_t *>(ipccVa);
        attachAudioIpccIrq(m_hw.ipcc_base);
    }

    // Configure I2C SE1 (gpio4/5 qup1) and SE3 (gpio119/120 qup3) pinmux via dynamic TLMM tile probe.
    static const uint32_t i2c_pins[4] = {4u, 5u, 119u, 120u};
    for (unsigned i = 0; i < 4u; ++i) {
        volatile uint32_t *t = sm8250_tlmm_find_tile(
            m_hw.tlmm_west, m_hw.tlmm_south, m_hw.tlmm_north, i2c_pins[i]);
        if (!t) t = m_hw.tlmm_north;
        if (t) sm8250_tlmm_config_pin(t, i2c_pins[i], 1u, 0u, 0u, 0, 0);
    }

    if (mapMmio(SM8250_SMEM_PHYS, SM8250_SMEM_SIZE, &m_smemDesc, &m_smemMap, &smemVa)) {
        m_hw.smem_base = static_cast<uint8_t *>(smemVa);
    }

    struct enuma_geni_io gccIo = { gccVa, audio_mmio_rd, audio_mmio_wr, audio_delay_us };
    int clkSouthRc = enuma_geni_i2c_enable_clocks(&gccIo, ENUMA_AUDIO_QUP_WRAP, ENUMA_AUDIO_SE_SOUTH);
    int clkNorthRc = enuma_geni_i2c_enable_clocks(&gccIo, ENUMA_AUDIO_QUP_WRAP, ENUMA_AUDIO_SE_NORTH);

    m_hw.i2c_south.se = { southVa, audio_mmio_rd, audio_mmio_wr, audio_delay_us };
    m_hw.i2c_south.poll_limit = 10000u;
    m_hw.south_ready = (clkSouthRc == 0) && (enuma_geni_i2c_init(&m_hw.i2c_south) == 0);

    m_hw.i2c_north.se = { northVa, audio_mmio_rd, audio_mmio_wr, audio_delay_us };
    m_hw.i2c_north.poll_limit = 10000u;
    m_hw.north_ready = (clkNorthRc == 0) && (enuma_geni_i2c_init(&m_hw.i2c_north) == 0);

    return m_hw.south_ready || m_hw.north_ready;
}

void EnumaAudioDriver::pollGlinkResponses(unsigned max_iters)
{
    if (!m_hw.glink_ready) return;
    uint8_t rxBuf[512];
    size_t rxLen = 0;
    uint16_t cmd = 0;
    bool need_db = false;
    for (unsigned i = 0; i < max_iters; ++i) {
        int rc = glink_smem_poll_rx(&m_hw.glink, rxBuf, sizeof(rxBuf), &rxLen, &cmd);
        if (rc == LPASS_ERR_NOENT) {
            if (need_db) {
                lpass_doorbell_thunk(&m_hw);
                need_db = false;
            }
            IOSleep(2u);
            continue;
        }
        if (rc != LPASS_OK) break;
        if (cmd == GLINK_CMD_RX_INTENT_REQ || cmd == GLINK_CMD_OPEN ||
            cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT ||
            cmd == GLINK_CMD_CLOSE) {
            need_db = true;
        }
        if ((cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT) && rxLen > 0u) {
            (void)sm8250_lpass_audio_handle_apr_rx(&m_lpass, rxBuf, rxLen);
        }
    }
    if (need_db) {
        lpass_doorbell_thunk(&m_hw);
    }
}

void EnumaAudioDriver::drainGlinkResponses(unsigned max_iters)
{
    if (!m_hw.glink_ready) return;
    uint8_t rxBuf[512];
    size_t rxLen = 0;
    uint16_t cmd = 0;
    bool need_db = false;
    for (unsigned i = 0; i < max_iters; ++i) {
        int rc = glink_smem_poll_rx(&m_hw.glink, rxBuf, sizeof(rxBuf), &rxLen, &cmd);
        if (rc != LPASS_OK) break;
        if (cmd == GLINK_CMD_RX_INTENT_REQ || cmd == GLINK_CMD_OPEN ||
            cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT ||
            cmd == GLINK_CMD_CLOSE) {
            need_db = true;
        }
        if ((cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT) && rxLen > 0u) {
            (void)sm8250_lpass_audio_handle_apr_rx(&m_lpass, rxBuf, rxLen);
        }
    }
    if (need_db) {
        lpass_doorbell_thunk(&m_hw);
    }
}

void EnumaAudioDriver::publishAudioProperties()
{
    setProperty("NativeSandboxGrantProcess", "audiomxd,mediaserverd,coreaudiod");
    setProperty("IOAudioDeviceName", "Enuma Octa-Speaker CS35L41");
    setProperty("IOAudioDeviceShortName", "enuma-spk");
    setProperty("IOAudioDeviceManufacturerName", "Xiaomi / Cirrus Logic / Qualcomm");
    setProperty("IOAudioSampleRate", ENUMA_AUDIO_SAMPLE_RATE, 32);
    setProperty("IOAudioChannels", ENUMA_AUDIO_CHANNELS, 32);
    setProperty("volume", static_cast<uint32_t>(static_cast<int32_t>(m_volumeDbQ8)), 32);
    setProperty("mute", m_muted ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("enuma-audio-amps-probed", m_probedCount, 32);
    setProperty("enuma-audio-lpass-state", static_cast<uint32_t>(m_lpass.state), 32);
    setProperty("enuma-audio-glink-ready", m_hw.glink_ready ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("enuma-audio-pil-substep", m_lpass.pil_substep, 32);
    setProperty("enuma-audio-pas-r0", static_cast<uint32_t>(m_lpass.pas_last_r0), 32);
    setProperty("enuma-audio-pas-r1", m_lpass.pas_last_r1, 32);
    setProperty("enuma-audio-smp2p-bits", m_lpass.smp2p_last_bits, 32);
    setProperty("enuma-audio-rail-rc", static_cast<uint32_t>(m_lpass.rail_last_rc), 32);
    setProperty("enuma-audio-qmp-rc", static_cast<uint32_t>(m_lpass.qmp_last_rc), 32);
    setProperty("enuma-audio-qmp-flags", m_lpass.qmp_diag_flags, 32);
    setProperty("enuma-audio-mem-map-handle", m_lpass.mem_map_handle, 32);
    setProperty("enuma-audio-adm-copp-id", static_cast<uint32_t>(m_lpass.adm_copp_id), 32);
}

bool EnumaAudioDriver::start(IOService *provider)
{
    if (!IOService::start(provider)) {
        return false;
    }

    m_lock = IOLockAlloc();
    if (!m_lock) {
        IOService::stop(provider);
        return false;
    }

    m_hw.lpass = &m_lpass;
    m_hw.audio_lock = m_lock;
    m_hw.audio_lock_owner = nullptr;
    m_csBusOps.ctx = &m_hw;
    m_csBusOps.i2c_write = cs35l41_i2c_write_cb;
    m_csBusOps.i2c_read = cs35l41_i2c_read_cb;
    m_csBusOps.gpio_set_output = cs35l41_gpio_set_cb;
    m_csBusOps.delay_us = audio_delay_us;

    m_lpassOps.ctx = &m_hw;
    m_lpassOps.pil_boot_adsp = lpass_pil_boot_cb;
    m_lpassOps.glink_open = lpass_glink_open_cb;
    m_lpassOps.send_apr = lpass_send_apr_cb;
    m_lpassOps.recv_apr = lpass_recv_apr_cb;
    m_lpassOps.ring_ipcc = lpass_ring_ipcc_cb;
    m_lpassOps.delay_us = audio_delay_us;

    sm8250_lpass_audio_init(&m_lpass, &m_lpassOps);

    if (initHardwareAndSmem()) {
        enuma_audio_diag[0] = m_hw.glink_ready ? 4u : 1u;
        // Release hardware reset GPIOs before I2C probing.
        (void)cs35l41_array_release_resets(&m_csBusOps);
        int rc = cs35l41_array_init_and_probe(m_amps, &m_csBusOps, &m_probedCount);
        enuma_audio_diag[1] = m_probedCount;
        enuma_audio_diag[2] = static_cast<uint32_t>(rc);
        {
            uint8_t otpId = 0u;
            unsigned otpOk = cs35l41_array_otp_summary(m_amps, &otpId);
            enuma_audio_otp_diag[0] = otpOk;
            enuma_audio_otp_diag[1] = otpId;
            enuma_audio_otp_diag[2] = m_ampsPowered ? 1u : 0u;
            enuma_audio_otp_diag[3] = m_ioActiveCount;
        }
        if (m_probedCount > 0u) {
            enuma_audio_diag[0] = 2u;
            if (rc == CS35L41_OK) {
                rc = cs35l41_array_configure_all(m_amps, ENUMA_AUDIO_SAMPLE_RATE,
                                                 ENUMA_AUDIO_SLOT_BITS, ENUMA_AUDIO_BITS);
                enuma_audio_diag[2] = static_cast<uint32_t>(rc);
                if (rc == CS35L41_OK) {
                    uint32_t fxMode = 0u;
                    PE_parse_boot_argn("enuma-speaker-fx", &fxMode, sizeof(fxMode));
                    m_speakerFxMode = (fxMode < SHENG_EFFECTS_MODES) ? fxMode : 0u;
                    uint32_t hpfHz = 200u;
                    PE_parse_boot_argn("enuma-audio-hpf", &hpfHz, sizeof(hpfHz));
                    m_audioHpfHz = (hpfHz == 0u || hpfHz == 120u || hpfHz == 200u) ? hpfHz : 200u;
                    enuma_audio_guard_init(&m_guard, m_audioHpfHz);
                    uint32_t spinMode = 1u;
                    PE_parse_boot_argn("enuma-audio-spin", &spinMode, sizeof(spinMode));
                    m_audioSpinMode = (spinMode <= 2u) ? spinMode : 1u;
                    enuma_audio_spin_init(&m_spin, m_audioSpinMode);
                    uint32_t haloEn = 0u; /* #4: default DSP-bypass (uncalibrated Halo DSP caused resonance/distortion) */
                    PE_parse_boot_argn("enuma-cs35-halo", &haloEn, sizeof(haloEn));
                    enuma_audio_halo_diag[3] = haloEn ? 1u : 0u;
                    if (haloEn) {
                        uint32_t haloFailMask = 0u;
                        int haloRc = CS35L41_OK;
                        m_haloOkCount = cs35l41_halo_load_and_start_all(
                            m_amps, &enuma_cs35l41_halo_bundle, &haloFailMask, &haloRc);
                        enuma_audio_halo_diag[0] = m_haloOkCount;
                        enuma_audio_halo_diag[1] = haloFailMask;
                        enuma_audio_halo_diag[2] = static_cast<uint32_t>(haloRc);
                    }
                    enuma_audio_diag[0] = m_hw.glink_ready ? 4u : 3u;
                }
            }
        }
    }

    // Defer ADSP PIL boot out of early start() so COM4 and lockscreen are never blocked;
    // auto-boots after UFS Data mounts or on first StartIO (opt-out via `enuma-adsp-auto=0`).
    enuma_audio_diag[4] = static_cast<uint32_t>(LPASS_ERR_NOENT);

    m_ctrlBuf = IOBufferMemoryDescriptor::withOptions(
        kIODirectionInOut | kIOMemoryKernelUserShared, ENUMA_AUDIO_CTRL_BYTES, 4096u);
    m_ringBuf = IOBufferMemoryDescriptor::withOptions(
        kIODirectionInOut | kIOMemoryKernelUserShared, ENUMA_AUDIO_RING_BYTES, 4096u);
    if (m_ctrlBuf && m_ringBuf) {
        m_ctrl = static_cast<EnumaAudioControl *>(m_ctrlBuf->getBytesNoCopy());
        m_ring = static_cast<int16_t *>(m_ringBuf->getBytesNoCopy());
        memset(m_ctrl, 0, ENUMA_AUDIO_CTRL_BYTES);
        memset(m_ring, 0, ENUMA_AUDIO_RING_BYTES);
        mach_timebase_info_data_t tb = {0, 0};
        clock_timebase_info(&tb);
        const uint64_t hz = (tb.numer != 0u) ? (1000000000ULL * tb.denom / tb.numer) : 19200000ULL;
        m_ctrl->magic = ENUMA_AUDIO_MAGIC;
        m_ctrl->version = ENUMA_AUDIO_VERSION;
        m_ctrl->rate = ENUMA_AUDIO_RATE;
        m_ctrl->out_channels = ENUMA_AUDIO_OUT_CHANNELS;
        m_ctrl->period_frames = ENUMA_AUDIO_PERIOD_FRAMES;
        m_ctrl->ring_frames = ENUMA_AUDIO_RING_FRAMES;
        m_ctrl->lead_frames = ENUMA_AUDIO_LEAD_FRAMES;
        m_ctrl->ticks_per_frame_q32 = (hz << 32) / ENUMA_AUDIO_RATE;
        m_ctrl->out_seq = 2u;
    }

    g_enumaAudioInstance = this;
    publishAudioProperties();
    return true;
}

static void audio_pacing_worker(void *, wait_result_t)
{
    if (g_enumaAudioInstance) {
        g_enumaAudioInstance->runPacingLoop();
    }
}

IOBufferMemoryDescriptor *EnumaAudioDriver::retainSharedMemory(UInt32 type)
{
    IOBufferMemoryDescriptor *m = nullptr;
    if (type == EnumaAudioMemoryControl) {
        m = m_ctrlBuf;
    } else if (type == EnumaAudioMemoryOutput) {
        m = m_ringBuf;
    }
    if (m) {
        m->retain();
    }
    return m;
}

void EnumaAudioDriver::ensurePacingThread()
{
    if (!m_ctrl || !m_ring) {
        return;
    }
    bool spawn = false;
    IOLockLock(m_lock);
    if (!m_pacingRunning && m_ioActiveCount > 0u && m_lpass.state >= LPASS_STATE_ASM_RUNNING) {
        m_pacingRunning = true;
        m_pacingStop = false;
        spawn = true;
    }
    IOLockUnlock(m_lock);
    if (spawn) {
        thread_t thread = THREAD_NULL;
        if (kernel_thread_start(audio_pacing_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
            thread_deallocate(thread);
        } else {
            IOLockLock(m_lock);
            m_pacingRunning = false;
            IOLockUnlock(m_lock);
        }
    }
}

void EnumaAudioDriver::runPacingLoop()
{
    if (!m_ctrl || !m_ring) {
        return;
    }
    auto frames_since = [](uint64_t now_t, uint64_t anchor_t) -> uint64_t {
        if (now_t <= anchor_t) return 0u;
        uint64_t ns = 0u;
        absolutetime_to_nanoseconds(now_t - anchor_t, &ns);
        return (ns / 1000ULL) * 48ULL / 1000ULL;
    };
    uint64_t anchor = m_ctrl->out_anchor_host;
    if (anchor == 0u) {
        anchor = mach_absolute_time();
        uint32_t seq = m_ctrl->out_seq;
        if (seq & 1u) seq++;
        m_ctrl->out_seq = seq + 1u;
        __asm__ volatile("dmb ishst" ::: "memory");
        m_ctrl->out_anchor_host = anchor;
        m_ctrl->out_frames = 0u;
        m_ctrl->out_written = 0u;
        m_ctrl->out_late = 0u;
        m_ctrl->state = 1u;
        __asm__ volatile("dmb ishst" ::: "memory");
        m_ctrl->out_seq = seq + 2u;
        memset(m_ring, 0, ENUMA_AUDIO_RING_BYTES);
        m_paceNextFrame = 0u;
    } else {
        // Keep the boot-anchored timeline so CoreAudio never jumps or loses early samples on StartIO.
        const uint64_t now = mach_absolute_time();
        const uint64_t cur_frame = frames_since(now, anchor);
        const uint64_t aligned = ((cur_frame + ENUMA_AUDIO_PERIOD_FRAMES - 1u) / ENUMA_AUDIO_PERIOD_FRAMES)
                                 * ENUMA_AUDIO_PERIOD_FRAMES;
        m_paceNextFrame = aligned;
        m_ctrl->out_frames = m_paceNextFrame;
        m_ctrl->state = 1u;
        __asm__ volatile("dmb ishst" ::: "memory");
    }
    int16_t chunk[ENUMA_AUDIO_PERIOD_FRAMES * ENUMA_AUDIO_OUT_CHANNELS];
    struct enuma_audio_lowlat_state lowlat_st;
    enuma_audio_lowlat_init(&lowlat_st);
    uint32_t prev_out_late = m_ctrl->out_late;

    while (!m_pacingStop) {
        const uint64_t take = m_paceNextFrame;
        for (uint32_t i = 0u; i < ENUMA_AUDIO_PERIOD_FRAMES; ++i) {
            const uint32_t idx = static_cast<uint32_t>((take + i) & (ENUMA_AUDIO_RING_FRAMES - 1u));
            int16_t *slot = m_ring + static_cast<size_t>(idx) * ENUMA_AUDIO_OUT_CHANNELS;
            chunk[i * 2u + 0u] = slot[0];
            chunk[i * 2u + 1u] = slot[1];
            slot[0] = 0;
            slot[1] = 0;
        }
        __atomic_fetch_add(&enuma_audio_uc_diag[3], 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&enuma_audio_uc_diag[4], ENUMA_AUDIO_PERIOD_FRAMES, __ATOMIC_RELAXED);
        submitStereoPcm(chunk, ENUMA_AUDIO_PERIOD_FRAMES);
        m_paceNextFrame = take + ENUMA_AUDIO_PERIOD_FRAMES;
        m_ctrl->out_frames = m_paceNextFrame;

        const uint32_t gpu_busy_pm = (&native_gpu_dcvs)
            ? __atomic_load_n(&native_gpu_dcvs[2], __ATOMIC_RELAXED) : 0u;
        const uint32_t cur_out_late = m_ctrl->out_late;
        const int underrun_evt = (cur_out_late != prev_out_late) ? 1 : 0;
        prev_out_late = cur_out_late;
        const uint32_t target_in_flight = enuma_audio_lowlat_step(&lowlat_st, gpu_busy_pm, underrun_evt);

        // Hardware-clock pacing via Q6ASM WRITE_DONE_V2 (J716f/Pdx203 pattern):
        // adaptive 2..4 periods (~20..40 ms) in flight inside the 16-slot DMA ring
        // (#72 M9: zero change to Wave 4h pre-TDM pad or CS35L41 analog gain).
        const uint64_t wait_start_ns = audioNowNs();
        uint64_t elapsed_ms = 0u;
        while (!m_pacingStop && elapsed_ms < 50u) {
            IOLockLock(m_lock);
            drainGlinkResponses(8u);
            const uint64_t in_flight = (m_lpass.frames_submitted >= m_lpass.frames_completed)
                ? (m_lpass.frames_submitted - m_lpass.frames_completed)
                : 0u;
            IOLockUnlock(m_lock);
            if (in_flight < target_in_flight) {
                break;
            }
            if (g_audio_ipcc_attached) {
                audioWaitIpcc(10u);
            } else {
                IOSleep(1u);
            }
            elapsed_ms = (audioNowNs() - wait_start_ns) / 1000000ULL;
        }
        const uint64_t now = mach_absolute_time();
        if (m_ioActiveCount == 0u && m_ampIdleDeadline != 0u && now >= m_ampIdleDeadline) {
            IOLockLock(m_lock);
            if (m_ioActiveCount == 0u && m_ampIdleDeadline != 0u && now >= m_ampIdleDeadline) {
                if (m_ampsPowered) {
                    enuma_audio_guard_reset(&m_guard);
                    m_speakerFx = {};
                    (void)cs35l41_array_set_mute(m_amps, 1);
                    (void)cs35l41_array_set_power(m_amps, 0);
                    m_ampsPowered = false;
                    m_ampIdleDeadline = 0u;
                    enuma_audio_otp_diag[2] = 0u;
                }
                m_ctrl->state = 0u;
                m_pacingRunning = false;
                IOLockUnlock(m_lock);
                return;
            }
            IOLockUnlock(m_lock);
        }
        if (elapsed_ms >= 50u) {
            m_ctrl->out_late = m_ctrl->out_late + 1u;
        }
    }

    m_ctrl->state = 0u;
    IOLockLock(m_lock);
    if (m_ioActiveCount == 0u && m_ampsPowered) {
        enuma_audio_guard_reset(&m_guard);
        m_speakerFx = {};
        (void)cs35l41_array_set_mute(m_amps, 1);
        (void)cs35l41_array_set_power(m_amps, 0);
        m_ampsPowered = false;
        m_ampIdleDeadline = 0u;
        enuma_audio_otp_diag[2] = 0u;
    }
    m_pacingRunning = false;
    IOLockUnlock(m_lock);
}

static void audio_ondemand_bringup_worker(void *, wait_result_t)
{
    if (g_enumaAudioInstance) {
        if (g_enumaAudioInstance->tryBringupLpass() == LPASS_OK) {
            g_enumaAudioInstance->ensurePacingThread();
        }
    }
}

int EnumaAudioDriver::tryBringupLpass()
{
    if (!m_lock) {
        return LPASS_ERR_PARAM;
    }
    IOLockLock(m_lock);
    __atomic_store_n(&m_hw.audio_lock_owner, current_thread(), __ATOMIC_RELEASE);
    if (m_lpass.state >= LPASS_STATE_ASM_RUNNING) {
        if (m_ioActiveCount > 0u && !m_ampsPowered) {
            (void)cs35l41_array_set_power(m_amps, 1);
            (void)cs35l41_array_set_mute(m_amps, m_muted ? 1 : 0);
            m_ampsPowered = true;
        }
        __atomic_store_n(&m_hw.audio_lock_owner, nullptr, __ATOMIC_RELEASE);
        IOLockUnlock(m_lock);
        return LPASS_OK;
    }

    int lpassRc = sm8250_lpass_audio_bringup(&m_lpass);
    m_hw.glink.q6core_ready = m_lpass.q6core_ready;
    m_hw.glink.apr_decode_err_cnt = m_lpass.apr_decode_err_cnt;
    if (lpassRc == LPASS_OK) {
        if (m_hw.glink_ready && enuma_audio_diag[0] < 4u) {
            enuma_audio_diag[0] = 4u;
        }
        (void)sm8250_tlmm_config_tert_tdm_tiles(m_hw.tlmm_west, m_hw.tlmm_south, m_hw.tlmm_north, 1);
        lpassRc = sm8250_lpass_audio_start_tdm(&m_lpass, &m_lpass.tdm);
        if (lpassRc == LPASS_OK) {
            // Linux 6.18.54 Q6ASM ordering: allocate 32 KiB (8 x 4096B) 4K-aligned DMA buffer
            // and map it (ASM_CMD_SHARED_MEM_MAP_REGIONS -> CMDRSP) BEFORE OPEN_WRITE_V3.
            if (!ensurePcmDmaBuffer(kPcmDmaBytes)) {
                lpassRc = LPASS_ERR_NOMEM;
            } else if (m_lpass.mem_map_handle == 0u) {
                lpassRc = sm8250_lpass_audio_map_pcm_buffer(&m_lpass, m_lpass.pcm_dma_phys,
                                                            m_lpass.pcm_dma_size);
            }
            if (lpassRc == LPASS_OK) {
                lpassRc = sm8250_lpass_audio_open_and_run_pcm(&m_lpass, ENUMA_AUDIO_SAMPLE_RATE,
                                                              ENUMA_AUDIO_CHANNELS, ENUMA_AUDIO_BITS);
            }
            if (lpassRc == LPASS_OK) {
                enuma_audio_diag[0] = 5u;
                // Power up amps immediately if CoreAudio StartIO is already active.
                if (m_ioActiveCount > 0u && !m_ampsPowered) {
                    (void)cs35l41_array_set_power(m_amps, 1);
                    (void)cs35l41_array_set_mute(m_amps, m_muted ? 1 : 0);
                    m_ampsPowered = true;
                }
            }
        }
    }
    enuma_audio_diag[3] = static_cast<uint32_t>(m_lpass.state);
    enuma_audio_diag[4] = static_cast<uint32_t>(lpassRc);
    enuma_audio_diag[5] = m_muted ? 1u : 0u;
    enuma_audio_diag[6] = static_cast<uint32_t>(static_cast<int32_t>(m_volumeDbQ8));
    enuma_audio_diag[7] = m_lpass.apr_tx_count;
    publishAudioProperties();
    __atomic_store_n(&m_hw.audio_lock_owner, nullptr, __ATOMIC_RELEASE);
    IOLockUnlock(m_lock);
    return lpassRc;
}

void EnumaAudioDriver::stop(IOService *provider)
{
    if (m_lock) {
        IOLockLock(m_lock);
        if (g_enumaAudioInstance == this) {
            g_enumaAudioInstance = nullptr;
        }
        (void)cs35l41_array_set_mute(m_amps, 1);
        (void)cs35l41_array_set_power(m_amps, 0);
        (void)sm8250_lpass_audio_unmap_pcm_buffer(&m_lpass);
        (void)sm8250_lpass_audio_stop(&m_lpass);
        if (m_hw.tlmm_west || m_hw.tlmm_south || m_hw.tlmm_north) {
            (void)sm8250_tlmm_config_tert_tdm_tiles(m_hw.tlmm_west, m_hw.tlmm_south,
                                                    m_hw.tlmm_north, 0);
        }
        unmapAll();
        IOLockUnlock(m_lock);
        IOLockFree(m_lock);
        m_lock = nullptr;
    } else {
        if (g_enumaAudioInstance == this) {
            g_enumaAudioInstance = nullptr;
        }
        unmapAll();
    }
    IOService::stop(provider);
}

int EnumaAudioDriver::applyVolumeDbQ8(int16_t db_q8)
{
    if (!m_lock) return CS35L41_ERR_PARAM;
    IOLockLock(m_lock);
    if (db_q8 == m_volumeDbQ8) {
        IOLockUnlock(m_lock);
        return CS35L41_OK;
    }
    int rc = cs35l41_array_set_volume_db_q8(m_amps, db_q8);
    if (rc == CS35L41_OK) {
        m_volumeDbQ8 = db_q8;
        enuma_audio_diag[6] = static_cast<uint32_t>(static_cast<int32_t>(m_volumeDbQ8));
    }
    publishAudioProperties();
    IOLockUnlock(m_lock);
    return rc;
}

int EnumaAudioDriver::applyMute(bool mute)
{
    if (!m_lock) return CS35L41_ERR_PARAM;
    IOLockLock(m_lock);
    m_muted = mute;
    int rc = cs35l41_array_set_mute(m_amps, mute ? 1 : 0);
    enuma_audio_diag[5] = m_muted ? 1u : 0u;
    publishAudioProperties();
    IOLockUnlock(m_lock);
    return rc;
}

void EnumaAudioDriver::setIoActive(bool active)
{
    if (!m_lock) return;
    bool spawnBringup = false;
    bool spawnPacing = false;
    IOLockLock(m_lock);
    if (active) {
        m_ioActiveCount++;
        m_ampIdleDeadline = 0u;
        if (m_ioActiveCount == 1u) {
            enuma_audio_guard_reset(&m_guard);
            m_speakerFx = {};
            if (m_lpass.state >= LPASS_STATE_ASM_RUNNING && !m_ampsPowered) {
                (void)cs35l41_array_set_power(m_amps, 1);
                (void)cs35l41_array_set_mute(m_amps, m_muted ? 1 : 0);
                m_ampsPowered = true;
            }
            if (m_lpass.state >= LPASS_STATE_ASM_RUNNING) {
                spawnPacing = true;
            } else if (!m_adspBringupSpawned) {
                uint32_t adsp_auto = 1u;
                (void)PE_parse_boot_argn("enuma-adsp-auto", &adsp_auto, sizeof(adsp_auto));
                if (adsp_auto != 0u) {
                    m_adspBringupSpawned = true;
                    spawnBringup = true;
                }
            }
        }
    } else {
        if (m_ioActiveCount > 0u) {
            m_ioActiveCount--;
        }
        if (m_ioActiveCount == 0u) {
            // De-click & clear unread future ring slots on StopIO so rapid ringtone switches
            // never mix with the previous tail or emit a step-function end-of-tone pop.
            if (m_ring) {
                const uint64_t head = m_paceNextFrame;
                constexpr uint32_t kRampFrames = 64u;
                for (uint32_t i = 0u; i < ENUMA_AUDIO_RING_FRAMES / 2u; ++i) {
                    const uint32_t idx = static_cast<uint32_t>((head + i) & (ENUMA_AUDIO_RING_FRAMES - 1u));
                    int16_t *slot = m_ring + static_cast<size_t>(idx) * ENUMA_AUDIO_OUT_CHANNELS;
                    if (i < kRampFrames) {
                        const int32_t g = static_cast<int32_t>(kRampFrames - i);
                        slot[0] = static_cast<int16_t>((static_cast<int32_t>(slot[0]) * g) / static_cast<int32_t>(kRampFrames));
                        slot[1] = static_cast<int16_t>((static_cast<int32_t>(slot[1]) * g) / static_cast<int32_t>(kRampFrames));
                    } else {
                        slot[0] = 0;
                        slot[1] = 0;
                    }
                }
            }
            // Keep amps powered for 15 s after StopIO so short system sounds (e.g. lock.caf)
            // never get clipped by immediate power-down; runPacingLoop powers them down after idle.
            uint64_t idleDeadline = 0u;
            clock_interval_to_deadline(15000u, kMillisecondScale, &idleDeadline);
            m_ampIdleDeadline = idleDeadline;
            if (!m_pacingRunning && m_ampsPowered) {
                enuma_audio_guard_reset(&m_guard);
                m_speakerFx = {};
                (void)cs35l41_array_set_mute(m_amps, 1);
                (void)cs35l41_array_set_power(m_amps, 0);
                m_ampsPowered = false;
                m_ampIdleDeadline = 0u;
            }
        }
    }
    enuma_audio_otp_diag[2] = m_ampsPowered ? 1u : 0u;
    enuma_audio_otp_diag[3] = m_ioActiveCount;
    IOLockUnlock(m_lock);

    if (spawnPacing) {
        ensurePacingThread();
    }
    if (spawnBringup) {
        thread_t thread = THREAD_NULL;
        if (kernel_thread_start(audio_ondemand_bringup_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
            thread_deallocate(thread);
        }
    }
}

IOReturn EnumaAudioDriver::newUserClient(task_t owningTask, void *securityID,
                                         UInt32 type, OSDictionary *properties,
                                         IOUserClient **handler)
{
    (void)properties;
    if (!handler) {
        return kIOReturnBadArgument;
    }
    EnumaAudioUserClient *client = OSTypeAlloc(EnumaAudioUserClient);
    if (!client || !client->initWithTask(owningTask, securityID, type)) {
        OSSafeReleaseNULL(client);
        return kIOReturnNoMemory;
    }
    client->setClientTask(owningTask);
    if (!client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }
    *handler = client;
    return kIOReturnSuccess;
}

int EnumaAudioDriver::playTestTone(uint32_t freq_hz, uint32_t duration_ms)
{
    if (!m_lock) return LPASS_ERR_PARAM;
    if (freq_hz == 0u || duration_ms == 0u) return LPASS_ERR_PARAM;

    IOLockLock(m_lock);
    const uint16_t activeCh = (m_lpass.active_channels >= 2u) ? m_lpass.active_channels
                                                              : ENUMA_AUDIO_CHANNELS;
    const size_t chunkBytes = ENUMA_AUDIO_TONE_FRAMES * activeCh * sizeof(int16_t);
    const size_t needBytes = (chunkBytes > kPcmDmaBytes) ? chunkBytes : kPcmDmaBytes;
    if (!ensurePcmDmaBuffer(needBytes)) {
        IOLockUnlock(m_lock);
        return LPASS_ERR_NOMEM;
    }

    int16_t *pcmVa = static_cast<int16_t *>(m_pcmBuf->getBytesNoCopy());
    uint64_t pcmPhys = m_lpass.pcm_dma_phys;
    int rc = enuma_audio_generate_test_tone_s16(pcmVa, ENUMA_AUDIO_TONE_FRAMES,
                                                activeCh,
                                                ENUMA_AUDIO_SAMPLE_RATE,
                                                freq_hz, 8192);
    if (rc == LPASS_OK && activeCh == 8u) {
        /* Route 450 Hz test tone strictly to woofers (ch 2,3,6,7); mute tweeters (ch 0,1,4,5). */
        for (uint32_t f = 0u; f < ENUMA_AUDIO_TONE_FRAMES; ++f) {
            int16_t *slot = pcmVa + static_cast<size_t>(f) * 8u;
            slot[0] = 0;
            slot[1] = 0;
            slot[4] = 0;
            slot[5] = 0;
        }
    }
    if (rc == LPASS_OK) {
        clean_dcache_range(pcmVa, chunkBytes);
    }
    if (rc == LPASS_OK && m_lpass.state == LPASS_STATE_ASM_RUNNING) {
        if (m_lpass.mem_map_handle == 0u) {
            rc = sm8250_lpass_audio_map_pcm_buffer(&m_lpass, pcmPhys, m_lpass.pcm_dma_size);
        }
        if (m_lpass.mem_map_handle == 0u) {
            rc = LPASS_ERR_STATE;
        } else {
            // AFE BCLK is running -> now power up and unmute CS35L41 amps.
            if (!m_ampsPowered) {
                const int ampRc = cs35l41_array_set_power(m_amps, 1);
                enuma_audio_diag[2] = static_cast<uint32_t>(ampRc);
                if (ampRc == CS35L41_OK) {
                    m_ampsPowered = true;
                }
            }
            (void)cs35l41_array_set_mute(m_amps, 0);
            uint32_t chunks = (duration_ms + 19u) / 20u;
            uint32_t submitted = 0u;
            uint32_t start_done = m_lpass.frames_completed;
            // Pipeline up to 2 chunks in flight so Q6ASM never starves between 20ms buffers.
            for (uint32_t i = 0; i < chunks; ++i) {
                rc = sm8250_lpass_audio_submit_pcm(&m_lpass, pcmPhys, static_cast<uint32_t>(chunkBytes));
                if (rc != LPASS_OK) break;
                submitted++;
                if ((submitted - (m_lpass.frames_completed - start_done)) >= 2u) {
                    uint32_t target_done = start_done + submitted - 1u;
                    for (unsigned w = 0; w < 50u && m_lpass.frames_completed < target_done; ++w) {
                        drainGlinkResponses(8u);
                        if (m_lpass.frames_completed >= target_done) break;
                        IOLockUnlock(m_lock);
                        IOSleep(2u);
                        IOLockLock(m_lock);
                    }
                }
            }
            for (unsigned w = 0; w < 80u && (m_lpass.frames_completed - start_done) < submitted; ++w) {
                drainGlinkResponses(8u);
                if ((m_lpass.frames_completed - start_done) >= submitted) break;
                IOLockUnlock(m_lock);
                IOSleep(2u);
                IOLockLock(m_lock);
            }
            (void)cs35l41_array_set_mute(m_amps, m_muted ? 1 : 0);
            if (m_ioActiveCount == 0u && m_ampsPowered) {
                (void)cs35l41_array_set_mute(m_amps, 1);
                (void)cs35l41_array_set_power(m_amps, 0);
                m_ampsPowered = false;
            }
            enuma_audio_diag[0] = 6u;
            enuma_audio_diag[7] = m_lpass.apr_tx_count;
        }
    } else if (rc == LPASS_OK) {
        rc = LPASS_ERR_STATE;
    }
    enuma_audio_diag[4] = static_cast<uint32_t>(rc);
    enuma_audio_diag[7] = m_lpass.apr_tx_count;
    publishAudioProperties();
    IOLockUnlock(m_lock);
    return rc;
}

int EnumaAudioDriver::testAmpPower(bool enable)
{
    if (!m_lock) return LPASS_ERR_PARAM;
    IOLockLock(m_lock);
    int rc = cs35l41_array_set_power(m_amps, enable ? 1 : 0);
    enuma_audio_diag[2] = static_cast<uint32_t>(rc);
    if (rc == CS35L41_OK) {
        m_ampsPowered = enable;
        if (enable) (void)cs35l41_array_set_mute(m_amps, 0);
    }
    IOLockUnlock(m_lock);
    return rc;
}

int EnumaAudioDriver::testPcmOnly(uint32_t freq_hz, uint32_t duration_ms, uint32_t *out_done)
{
    if (out_done) *out_done = 0u;
    if (!m_lock || freq_hz == 0u || duration_ms == 0u) return LPASS_ERR_PARAM;
    IOLockLock(m_lock);
    const uint16_t activeCh = (m_lpass.active_channels >= 2u) ? m_lpass.active_channels : ENUMA_AUDIO_CHANNELS;
    const size_t chunkBytes = ENUMA_AUDIO_TONE_FRAMES * activeCh * sizeof(int16_t);
    const size_t needBytes = (chunkBytes > kPcmDmaBytes) ? chunkBytes : kPcmDmaBytes;
    if (!ensurePcmDmaBuffer(needBytes)) {
        IOLockUnlock(m_lock);
        return LPASS_ERR_NOMEM;
    }
    int16_t *pcmVa = static_cast<int16_t *>(m_pcmBuf->getBytesNoCopy());
    uint64_t pcmPhys = m_lpass.pcm_dma_phys;
    int rc = enuma_audio_generate_test_tone_s16(pcmVa, ENUMA_AUDIO_TONE_FRAMES, activeCh,
                                                ENUMA_AUDIO_SAMPLE_RATE, freq_hz, 8192);
    if (rc == LPASS_OK) clean_dcache_range(pcmVa, chunkBytes);
    const uint32_t start_done = m_lpass.frames_completed;
    if (rc == LPASS_OK && m_lpass.state == LPASS_STATE_ASM_RUNNING && m_lpass.mem_map_handle != 0u) {
        uint32_t chunks = (duration_ms + 19u) / 20u;
        for (uint32_t i = 0; i < chunks; ++i) {
            uint32_t prev_done = m_lpass.frames_completed;
            rc = sm8250_lpass_audio_submit_pcm(&m_lpass, pcmPhys, static_cast<uint32_t>(chunkBytes));
            if (rc != LPASS_OK) break;
            for (unsigned w = 0; w < 50u && m_lpass.frames_completed == prev_done; ++w) {
                drainGlinkResponses(8u);
                if (m_lpass.frames_completed != prev_done) break;
                IOLockUnlock(m_lock);
                IOSleep(2u);
                IOLockLock(m_lock);
            }
        }
    } else if (rc == LPASS_OK) {
        rc = LPASS_ERR_STATE;
    }
    if (out_done) *out_done = m_lpass.frames_completed - start_done;
    enuma_audio_diag[4] = static_cast<uint32_t>(rc);
    enuma_audio_diag[7] = m_lpass.apr_tx_count;
    IOLockUnlock(m_lock);
    return rc;
}

void EnumaAudioDriver::fillAprDiag(uint32_t out_apr[6]) const
{
    out_apr[0] = m_lpass.apr_rx_count;
    out_apr[1] = m_lpass.last_rx_opcode;
    out_apr[2] = m_lpass.last_rsp_status;
    out_apr[3] = m_lpass.mem_map_handle;
    out_apr[4] = (static_cast<uint32_t>(m_lpass.adm_copp_id) << 16) |
                 (m_hw.glink.remote_cid & 0xFFFFu);
    out_apr[5] = static_cast<uint32_t>(
        (m_hw.glink.remote_iid_head - m_hw.glink.remote_iid_tail) &
        (GLINK_MAX_REMOTE_INTENTS - 1u));
}

void EnumaAudioDriver::fillGlinkDiag(uint32_t out_glink[11])
{
    // Re-read live SMP2P item 429 & SMEM item 423 crash reason even if GLINK handshake succeeded.
    refresh_adsp_smp2p_and_crash(&m_hw, false);
    m_hw.glink.apr_decode_err_cnt = m_lpass.apr_decode_err_cnt;
    m_hw.glink.q6core_ready = m_lpass.q6core_ready;

    __asm__ volatile("dsb sy" ::: "memory");
    out_glink[0] = m_hw.glink.tx_tail_ptr ? *m_hw.glink.tx_tail_ptr : 0u;
    out_glink[1] = m_hw.glink.tx_head_ptr ? *m_hw.glink.tx_head_ptr : 0u;
    out_glink[2] = m_hw.glink.rx_tail_ptr ? *m_hw.glink.rx_tail_ptr : 0u;
    out_glink[3] = m_hw.glink.rx_head_ptr ? *m_hw.glink.rx_head_ptr : 0u;
    out_glink[4] = m_hw.glink.rx_done_reuse_cnt;
    out_glink[5] = m_hw.glink.rx_tx_data_cnt;
    out_glink[6] = m_hw.glink.rx_tx_data_other_cnt;
    out_glink[7] = m_hw.glink.rx_proto_err_cnt;
    out_glink[8] = m_hw.glink.apr_decode_err_cnt;
    out_glink[9] = m_hw.glink.q6core_ready;
    out_glink[10] = m_lpass.smp2p_last_bits;
}

void EnumaAudioDriver::submitStereoPcm(const int16_t *stereo_in, uint32_t frames)
{
    if (!stereo_in || frames == 0u || m_lpass.state < LPASS_STATE_ASM_RUNNING ||
        !m_lpass.pcm_dma_va || m_lpass.pcm_dma_phys == 0ULL ||
        m_lpass.pcm_dma_size < kPcmPeriodBytes) {
        return;
    }
    if (!m_lock) {
        return;
    }
    IOLockLock(m_lock);
    if (m_lpass.state >= LPASS_STATE_ASM_RUNNING && m_lpass.mem_map_handle != 0u &&
        m_lpass.pcm_dma_va && m_lpass.pcm_dma_phys != 0ULL &&
        m_lpass.pcm_dma_size >= kPcmPeriodBytes) {
        if (!m_ampsPowered) {
            (void)cs35l41_array_set_power(m_amps, 1);
            (void)cs35l41_array_set_mute(m_amps, m_muted ? 1 : 0);
            m_ampsPowered = true;
        }
        // Drain completed WRITE_DONE_V2 events first without sleeping under m_lock.
        drainGlinkResponses(8u);

        const uint16_t activeCh = (m_lpass.active_channels >= 2u) ? m_lpass.active_channels
                                                                  : ENUMA_AUDIO_CHANNELS;
        const uint32_t numPeriods = m_lpass.pcm_dma_size / kPcmPeriodBytes;
        const uint32_t maxInFlight = (numPeriods > 0u) ? numPeriods : 1u;

        // Single lock-free atomic read of live screen orientation per submitStereoPcm call.
        uint32_t rawOrientWord = (&enuma_slpi_audio_orient)
                                     ? __atomic_load_n(&enuma_slpi_audio_orient, __ATOMIC_ACQUIRE)
                                     : 1u;
        enuma_audio_spin_update_orient(&m_spin, rawOrientWord);

        uint32_t offset = 0u;
        while (offset < frames) {
            if ((m_lpass.frames_submitted - m_lpass.frames_completed) >= maxInFlight) {
                drainGlinkResponses(8u);
                if ((m_lpass.frames_submitted - m_lpass.frames_completed) >= maxInFlight) {
                    break;
                }
            }
            uint32_t chunk = frames - offset;
            if (chunk > kStreamChunkFrames) {
                chunk = kStreamChunkFrames;
            }
            uint32_t slot = m_streamPeriodIdx % maxInFlight;
            uint32_t dmaOff = slot * kPcmPeriodBytes;
            uint8_t *dst = m_lpass.pcm_dma_va + dmaOff;
            uint32_t byteLen = 0u;
            if (activeCh == 2u) {
                byteLen = chunk * 2u * sizeof(int16_t);
                if (m_muted) {
                    memset(dst, 0, byteLen);
                    enuma_audio_guard_reset(&m_guard);
                    m_speakerFx = {};
                } else {
                    const int16_t *src = stereo_in + static_cast<size_t>(offset) * 2u;
                    int16_t *dst16 = reinterpret_cast<int16_t *>(dst);
                    const bool swap2ch = (m_spin.spin_mode != 0u) &&
                                         (m_spin.eff_orient == 2u || m_spin.eff_orient == 3u);
                    for (uint32_t f = 0u; f < chunk; ++f) {
                        int16_t l = src[static_cast<size_t>(f) * 2u + 0u];
                        int16_t r = src[static_cast<size_t>(f) * 2u + 1u];
                        dst16[static_cast<size_t>(f) * 2u + 0u] = swap2ch ? r : l;
                        dst16[static_cast<size_t>(f) * 2u + 1u] = swap2ch ? l : r;
                    }
                }
            } else {
                byteLen = chunk * ENUMA_AUDIO_CHANNELS * sizeof(int16_t);
                if (m_muted) {
                    memset(m_tdm8Scratch, 0, byteLen);
                    enuma_audio_guard_reset(&m_guard);
                    m_speakerFx = {};
                } else {
                    const int16_t *src = stereo_in + static_cast<size_t>(offset) * 2u;
                    int16_t fxBuf[kStreamChunkFrames * 2u];
                    if (m_haloOkCount == ENUMA_CS35L41_COUNT && m_speakerFxMode != 0u && chunk <= kStreamChunkFrames) {
                        memcpy(fxBuf, src, chunk * 2u * sizeof(int16_t));
                        uint32_t fxVolQ24 = (m_volumeDbQ8 >= 0) ? (1u << 24)
                                            : (m_volumeDbQ8 <= -36 * 256 ? (1u << 18)
                                               : ((1u << 24) >> static_cast<uint32_t>((-m_volumeDbQ8) / (6 * 256))));
                        sheng_effects_process(&m_speakerFx, fxBuf, chunk, m_speakerFxPeriod++,
                                              m_speakerFxMode, fxVolQ24);
                        src = fxBuf;
                    }
                    // Q30/Q12 excursion-protection HPF + volume-aware DRC + -1 dBFS soft limiter
                    // + Q30/Q12 2-way crossover + 4-way 8-slot audio_spin with 480-frame crossfade.
                    for (uint32_t f = 0u; f < chunk; ++f) {
                        int16_t wl = 0, wr = 0, yl = 0, yr = 0;
                        enuma_audio_guard_process_frame(
                            &m_guard,
                            src[static_cast<size_t>(f) * 2u + 0u],
                            src[static_cast<size_t>(f) * 2u + 1u],
                            static_cast<int32_t>(m_volumeDbQ8),
                            &wl, &wr, &yl, &yr);
                        int16_t *out8 = m_tdm8Scratch + static_cast<size_t>(f) * 8u;
                        /* #4: -6.02 dB linear digital pad (>> 1) before TDM keeps every wire sample
                         * strictly within [-14602, +14602] (< ±16384) to prevent 1-bit MSB wraparound;
                         * compensated by +6.0 dB analog AMP_GAIN_CTRL (6.5 -> 12.5 dB). */
                        enuma_audio_spin_pack_tdm8(&m_spin,
                                                   static_cast<int16_t>(wl >> 1),
                                                   static_cast<int16_t>(wr >> 1),
                                                   static_cast<int16_t>(yl >> 1),
                                                   static_cast<int16_t>(yr >> 1),
                                                   out8);
                    }
                }
                memcpy(dst, m_tdm8Scratch, byteLen);
            }
            clean_dcache_range(dst, byteLen);
            int rc = sm8250_lpass_audio_submit_pcm(&m_lpass,
                                                   m_lpass.pcm_dma_phys + dmaOff,
                                                   byteLen);
            if (rc != LPASS_OK) {
                break;
            }
            m_streamPeriodIdx++;
            m_lpass.pcm_periods_sent++;
            offset += chunk;
        }
        drainGlinkResponses(8u);
        enuma_audio_diag[7] = m_lpass.apr_tx_count;
    }
    IOLockUnlock(m_lock);
}

IOReturn EnumaAudioDriver::setProperties(OSObject *properties)
{
    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (!dict) {
        return kIOReturnBadArgument;
    }

    if (OSNumber *volNum = OSDynamicCast(OSNumber, dict->getObject("volume"))) {
        int16_t dbQ8 = static_cast<int16_t>(volNum->unsigned32BitValue());
        (void)applyVolumeDbQ8(dbQ8);
    }
    if (OSBoolean *muteBool = OSDynamicCast(OSBoolean, dict->getObject("mute"))) {
        (void)applyMute(muteBool->getValue());
    }
    if (OSBoolean *retryBool = OSDynamicCast(OSBoolean, dict->getObject("lpass-retry"))) {
        if (retryBool->getValue()) {
            (void)tryBringupLpass();
        }
    }
    if (OSBoolean *ioBool = OSDynamicCast(OSBoolean, dict->getObject("io-active"))) {
        setIoActive(ioBool->getValue());
    }
    if (OSData *pcmData = OSDynamicCast(OSData, dict->getObject("pcm-s16"))) {
        uint32_t len = pcmData->getLength();
        if (len >= 4u && (len & 3u) == 0u && len <= 16384u) {
            submitStereoPcm(static_cast<const int16_t *>(pcmData->getBytesNoCopy()), len / 4u);
        }
    }
    if (OSBoolean *toneBool = OSDynamicCast(OSBoolean, dict->getObject("test-tone"))) {
        if (toneBool->getValue()) {
            (void)playTestTone(450u, 200u);
        }
    }
    return kIOReturnSuccess;
}

extern kmod_info_t g_kernel_kmod_info;
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" void enuma_audio_hal_static_init(void)
    __asm__("__GLOBAL__sub_I_EnumaAudioHal.cpp");
extern "C" IOService *enuma_audio_hal_allocate(void);
extern "C" volatile uint32_t enuma_audio_hal_diag[6];

extern "C" void enuma_audio_hal_publish(void)
{
    static bool attempted = false;
    if (attempted) {
        return;
    }
    attempted = true;

    const kern_return_t kext_rc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudio2Family");
    const OSSymbol *base_name = OSSymbol::withCString("IOAudio2Device");
    const OSMetaClass *base_meta =
        base_name ? OSMetaClass::getMetaClassWithName(base_name) : nullptr;
    const unsigned base_size = base_meta ? base_meta->getClassSize() : 0u;
    OSSafeReleaseNULL(base_name);
    if (base_size != 0xe8u) {
        printf("enuma audio hal: IOAudio2Family load=0x%x IOAudio2Device size=%u (expected 232)\n",
               static_cast<unsigned>(kext_rc), base_size);
        enuma_audio_hal_diag[0] = 0xE1u;
        return;
    }

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        printf("enuma audio hal: preModLoad failed\n");
        enuma_audio_hal_diag[0] = 0xE2u;
        return;
    }
    enuma_audio_hal_static_init();
    const kern_return_t post_rc = OSMetaClass::postModLoad(handle);
    if (post_rc != KERN_SUCCESS) {
        printf("enuma audio hal: postModLoad failed: 0x%x\n", static_cast<unsigned>(post_rc));
        enuma_audio_hal_diag[0] = 0xE3u;
        return;
    }

    IOService *platform = IOService::getPlatform();
    IOService *hal = enuma_audio_hal_allocate();
    const bool valid = hal && hal->metaCast("IOAudio2Device") && hal->init();
    const bool attached = valid && platform && hal->attach(platform);
    if (attached) {
        // Set name before start() because IOAudio2Device::start() invokes registerService(0).
        hal->setName("EnumaAudioHal");
    }
    const bool started = attached && hal->start(platform);
    if (!started) {
        printf("enuma audio hal: init=%d attach=%d start=%d\n",
               valid ? 1 : 0, attached ? 1 : 0, started ? 1 : 0);
        if (attached) {
            hal->detach(platform);
        }
        OSSafeReleaseNULL(hal);
        enuma_audio_hal_diag[0] = 0xE4u;
        return;
    }

    hal->registerService();
    hal->release();
    enuma_audio_hal_diag[0] = (enuma_audio_hal_diag[0] & 0xFFFFFF00u) | 1u;
    printf("enuma audio hal: published IOAudio2Device Speaker (48kHz 2ch 16-bit)\n");
}

static void audio_start_worker(void *, wait_result_t)
{
    // Stage 1 (pre-lockscreen): brief yield, then bring up 8xCS35L41 & ADSP early before backboardd paging.
    IOSleep(100u);
    IOService *resource = IOService::getResourceService();
    if (resource) {
        EnumaAudioDriver *drv = OSTypeAlloc(EnumaAudioDriver);
        if (drv && drv->init() && drv->attach(resource) && drv->start(resource)) {
            drv->setName("EnumaAudioDriver");
            drv->registerService();
            drv->release();
        } else if (drv) {
            if (drv->getProvider() == resource) {
                drv->detach(resource);
            }
            OSSafeReleaseNULL(drv);
        }
    }
    uint32_t enable_ioa2 = 0u;
    if (PE_parse_boot_argn("enuma-ioa2", &enable_ioa2, sizeof(enable_ioa2)) &&
        enable_ioa2 == 1u) {
        enuma_audio_hal_publish();
    }

    // Auto-boot ADSP by default after UFS Data volume mounts (opt-out via `enuma-adsp-auto=0`).
    uint32_t adsp_auto = 1u;
    (void)PE_parse_boot_argn("enuma-adsp-auto", &adsp_auto, sizeof(adsp_auto));
    if (adsp_auto != 0u && g_enumaAudioInstance) {
        // Stage 1b: bring up ADSP/LPASS early (~1.5s) in the low-I/O launchd window
        // so audio/SLPI finish before UI page-fault peak, serialized under AppsSmmuLock.
        IOSleep(1500u);
        for (unsigned attempt = 0u;
             attempt < 12u && g_enumaAudioInstance &&
             (static_cast<int32_t>(enuma_audio_diag[4]) == LPASS_ERR_NOENT ||
              static_cast<int32_t>(enuma_audio_diag[4]) == -16);
             ++attempt) {
            int rc = g_enumaAudioInstance->tryBringupLpass();
            if (rc == LPASS_OK || (rc != LPASS_ERR_NOENT && rc != -16)) {
                break;
            }
            IOSleep(4000u);
        }
    }
}

extern "C" void enuma_venus_start(void) __attribute__((weak_import));
extern "C" void enuma_audio_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;

    if (&enuma_venus_start) {
        enuma_venus_start();
    }

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(audio_start_worker, nullptr, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    }
}

extern "C" int enuma_audio_init(void)
{
    return g_enumaAudioInstance ? 0 : -19;
}

extern "C" int enuma_audio_set_volume(int32_t db_q8)
{
    if (db_q8 < -32768) db_q8 = -32768;
    if (db_q8 > 32767) db_q8 = 32767;
    if (!g_enumaAudioInstance) {
        enuma_audio_diag[6] = static_cast<uint32_t>(db_q8);
        return -19;
    }
    return g_enumaAudioInstance->applyVolumeDbQ8(static_cast<int16_t>(db_q8));
}

extern "C" int enuma_audio_set_mute(int mute)
{
    if (!g_enumaAudioInstance) {
        enuma_audio_diag[5] = mute ? 1u : 0u;
        return -19;
    }
    return g_enumaAudioInstance->applyMute(mute != 0);
}

extern "C" int enuma_audio_play_test_tone(uint32_t freq_hz, uint32_t duration_ms)
{
    return g_enumaAudioInstance ? g_enumaAudioInstance->playTestTone(freq_hz, duration_ms) : -19;
}

extern "C" int enuma_audio_test_amp_power(int enable)
{
    if (!g_enumaAudioInstance) return -19;
    return g_enumaAudioInstance->testAmpPower(enable != 0);
}

extern "C" int enuma_audio_test_pcm_only(uint32_t freq_hz, uint32_t duration_ms, uint32_t *out_done)
{
    if (!g_enumaAudioInstance) return -19;
    return g_enumaAudioInstance->testPcmOnly(freq_hz, duration_ms, out_done);
}

int EnumaAudioDriver::testMicCapture(uint32_t dmic_idx, uint32_t duration_ms)
{
    if (dmic_idx >= BOLERO_TX_MAX_DECIMATORS) dmic_idx = 0u;
    if (duration_ms < 50u) duration_ms = 50u;
    if (duration_ms > 2000u) duration_ms = 2000u;

    uint32_t runs = enuma_audio_mic_diag[15] + 1u;
    for (unsigned i = 0u; i < 15u; ++i) enuma_audio_mic_diag[i] = 0u;
    enuma_audio_mic_diag[15] = runs;
    enuma_audio_mic_diag[2] = dmic_idx;

    if (!m_lock || m_lpass.state < LPASS_STATE_APR_READY) {
        enuma_audio_mic_diag[1] = 1u;
        enuma_audio_mic_diag[0] = static_cast<uint32_t>(LPASS_ERR_STATE);
        return LPASS_ERR_STATE;
    }

    // 1. FIRST enable Bolero clocks & HW votes via ADSP Q6AFE BEFORE touching Bolero MMIO!
    // Accessing 0x03220000 / 0x03370000 while LPASS macro clocks are gated causes an SError/reboot.
    IOLockLock(m_lock);
    int clk_rc = sm8250_lpass_audio_enable_bolero_clocks(&m_lpass, AFE_PORT_ID_TX_CODEC_DMA_TX_3);
    IOLockUnlock(m_lock);
    if (clk_rc != LPASS_OK) {
        enuma_audio_mic_diag[1] = 2u;
        enuma_audio_mic_diag[0] = static_cast<uint32_t>(clk_rc);
        enuma_audio_mic_diag[13] = m_lpass.last_rx_opcode;
        enuma_audio_mic_diag[14] = m_lpass.last_rsp_status;
        return clk_rc;
    }

    IOMemoryDescriptor *txDesc = nullptr, *vaDesc = nullptr, *lpiDesc = nullptr;
    IOMemoryMap *txMap = nullptr, *vaMap = nullptr, *lpiMap = nullptr;
    void *txVa = nullptr, *vaVa = nullptr, *lpiVa = nullptr;
    if (!audio_map_mmio(BOLERO_TX_MACRO_PHYS, BOLERO_TX_MACRO_SIZE, &txDesc, &txMap, &txVa) ||
        !audio_map_mmio(BOLERO_VA_MACRO_PHYS, BOLERO_VA_MACRO_SIZE, &vaDesc, &vaMap, &vaVa) ||
        !audio_map_mmio(SM8250_LPI_TLMM_PHYS, SM8250_LPI_TLMM_SIZE, &lpiDesc, &lpiMap, &lpiVa)) {
        OSSafeReleaseNULL(lpiMap); OSSafeReleaseNULL(lpiDesc);
        OSSafeReleaseNULL(vaMap);  OSSafeReleaseNULL(vaDesc);
        OSSafeReleaseNULL(txMap);  OSSafeReleaseNULL(txDesc);
        enuma_audio_mic_diag[1] = 2u;
        enuma_audio_mic_diag[0] = static_cast<uint32_t>(LPASS_ERR_IO);
        return LPASS_ERR_IO;
    }

    struct bolero_tx_io tx_io  = { txVa,  audio_mmio_rd, audio_mmio_wr, audio_delay_us };
    struct bolero_tx_io va_io  = { vaVa,  audio_mmio_rd, audio_mmio_wr, audio_delay_us };
    struct bolero_tx_io lpi_io = { lpiVa, audio_mmio_rd, audio_mmio_wr, nullptr };
    struct bolero_tx_macro bolero;
    int rc = bolero_tx_macro_init(&bolero, &tx_io, &lpi_io);
    if (rc == BOLERO_OK) {
        bolero_tx_macro_set_va_io(&bolero, &va_io);
        rc = bolero_tx_macro_configure_dmic4(&bolero, ENUMA_AUDIO_SAMPLE_RATE,
                                             BOLERO_TX_DMIC_CLK_DEFAULT_HZ,
                                             static_cast<uint8_t>(1u << dmic_idx));
    }
    if (rc == BOLERO_OK) {
        rc = bolero_tx_macro_set_gain_db(&bolero, static_cast<uint8_t>(dmic_idx), 24);
    }
    if (rc == BOLERO_OK) {
        rc = bolero_tx_macro_start(&bolero);
    }
    if (rc != BOLERO_OK) {
        OSSafeReleaseNULL(lpiMap); OSSafeReleaseNULL(lpiDesc);
        OSSafeReleaseNULL(vaMap);  OSSafeReleaseNULL(vaDesc);
        OSSafeReleaseNULL(txMap);  OSSafeReleaseNULL(txDesc);
        enuma_audio_mic_diag[1] = 3u;
        enuma_audio_mic_diag[0] = static_cast<uint32_t>(rc);
        return rc;
    }

    // Separate 64 KiB physically contiguous <4 GiB TX DMA buffer (never shares RX speaker buffer).
    constexpr size_t kTxDmaBytes = 65536u;
    constexpr uint32_t kTxChunkBytes = 3840u; // 40 ms @ 48 kHz mono 16-bit
    IOBufferMemoryDescriptor *txBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        kTxDmaBytes, 0x00000000FFFFF000ULL);
    if (!txBuf || txBuf->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        (void)bolero_tx_macro_stop(&bolero);
        OSSafeReleaseNULL(txBuf);
        OSSafeReleaseNULL(lpiMap); OSSafeReleaseNULL(lpiDesc);
        OSSafeReleaseNULL(vaMap);  OSSafeReleaseNULL(vaDesc);
        OSSafeReleaseNULL(txMap);  OSSafeReleaseNULL(txDesc);
        enuma_audio_mic_diag[1] = 4u;
        enuma_audio_mic_diag[0] = static_cast<uint32_t>(LPASS_ERR_NOMEM);
        return LPASS_ERR_NOMEM;
    }

    uint8_t *txDmaVa = static_cast<uint8_t *>(txBuf->getBytesNoCopy());
    uint64_t txDmaPa = txBuf->getPhysicalSegment(0u, nullptr);
    memset(txDmaVa, 0, kTxDmaBytes);
    clean_inv_dcache_range(txDmaVa, kTxDmaBytes);

    IOLockLock(m_lock);
    const uint32_t base_sub = m_lpass.tx_frames_submitted;
    const uint32_t base_done = m_lpass.tx_frames_completed;

    rc = sm8250_lpass_audio_map_tx_buffer(&m_lpass, txDmaPa, kTxDmaBytes);
    if (rc != LPASS_OK) {
        enuma_audio_mic_diag[1] = 5u;
        goto out_unlock;
    }
    enuma_audio_mic_diag[10] = m_lpass.tx_mem_map_handle;

    rc = sm8250_lpass_audio_start_tx_capture(&m_lpass, AFE_PORT_ID_TX_CODEC_DMA_TX_3,
                                             ENUMA_AUDIO_SAMPLE_RATE, 1u, 16u,
                                             (1u << dmic_idx));
    if (rc != LPASS_OK) {
        enuma_audio_mic_diag[1] = 6u;
        goto out_unmap;
    }
    enuma_audio_mic_diag[11] = m_lpass.tx_adm_copp_id;

    {
        uint32_t target_bufs = (duration_ms + 39u) / 40u;
        if (target_bufs > 16u) target_bufs = 16u;
        uint32_t peak = 0u, nonzero = 0u;
        uint64_t sum_abs = 0u, total_samples = 0u;
        for (uint32_t b = 0u; b < target_bufs; ++b) {
            uint32_t off = (b & 7u) * 4096u;
            memset(txDmaVa + off, 0, kTxChunkBytes);
            clean_inv_dcache_range(txDmaVa + off, kTxChunkBytes);
            uint32_t before = m_lpass.tx_frames_completed;
            int src = sm8250_lpass_audio_submit_capture_buf(&m_lpass, txDmaPa + off, kTxChunkBytes);
            if (src != LPASS_OK) {
                rc = src;
                break;
            }
            for (unsigned poll = 0u; poll < 250u && m_lpass.tx_frames_completed == before; ++poll) {
                pollGlinkResponses(8u);
                if (m_lpass.tx_frames_completed == before) IOSleep(2u);
            }
            if (m_lpass.tx_frames_completed == before) {
                rc = LPASS_ERR_IO;
                break;
            }
            clean_inv_dcache_range(txDmaVa + off, kTxChunkBytes);
            const int16_t *pcm = reinterpret_cast<const int16_t *>(txDmaVa + off);
            uint32_t nsamp = kTxChunkBytes / 2u;
            if (b == 0u && nsamp >= 2u) {
                enuma_audio_mic_diag[12] =
                    static_cast<uint32_t>(static_cast<uint16_t>(pcm[0])) |
                    (static_cast<uint32_t>(static_cast<uint16_t>(pcm[1])) << 16);
            }
            for (uint32_t s = 0u; s < nsamp; ++s) {
                int32_t v = pcm[s];
                uint32_t av = static_cast<uint32_t>(v < 0 ? -v : v);
                if (av > 0u) nonzero++;
                if (av > peak) peak = av;
                sum_abs += av;
                total_samples++;
            }
        }
        enuma_audio_mic_diag[3] = m_lpass.tx_frames_submitted - base_sub;
        enuma_audio_mic_diag[4] = m_lpass.tx_frames_completed - base_done;
        enuma_audio_mic_diag[5] = m_lpass.tx_last_read_bytes;
        enuma_audio_mic_diag[6] = m_lpass.tx_last_read_frames;
        enuma_audio_mic_diag[7] = peak;
        enuma_audio_mic_diag[8] = nonzero;
        enuma_audio_mic_diag[9] = total_samples ? static_cast<uint32_t>(sum_abs / total_samples) : 0u;
        enuma_audio_mic_diag[1] = (rc == LPASS_OK && nonzero > 0u) ? 7u : 8u;
    }

    (void)sm8250_lpass_audio_stop_tx_capture(&m_lpass);
out_unmap:
    (void)sm8250_lpass_audio_unmap_tx_buffer(&m_lpass);
out_unlock:
    enuma_audio_mic_diag[0] = static_cast<uint32_t>(rc);
    enuma_audio_mic_diag[13] = m_lpass.last_rx_opcode;
    enuma_audio_mic_diag[14] = m_lpass.last_rsp_status;
    enuma_audio_mic_diag[15] = m_lpass.tx_substep;
    IOLockUnlock(m_lock);

    txBuf->complete(kIODirectionInOut);
    OSSafeReleaseNULL(txBuf);
    (void)bolero_tx_macro_stop(&bolero);
    OSSafeReleaseNULL(lpiMap); OSSafeReleaseNULL(lpiDesc);
    OSSafeReleaseNULL(vaMap);  OSSafeReleaseNULL(vaDesc);
    OSSafeReleaseNULL(txMap);  OSSafeReleaseNULL(txDesc);
    return rc;
}

extern "C" int enuma_audio_mic_test(uint32_t dmic_idx, uint32_t duration_ms)
{
    if (!g_enumaAudioInstance) return -19;
    return g_enumaAudioInstance->testMicCapture(dmic_idx, duration_ms);
}

static int16_t g_enumaInRing[32768] = {};

static void enumaInputThreadEntry(void *arg, wait_result_t)
{
    if (arg) {
        static_cast<EnumaAudioDriver *>(arg)->runInputLoop();
    }
}

int EnumaAudioDriver::startInputIO()
{
    if (!m_inLock) m_inLock = IOLockAlloc();
    if (!m_inLock || !m_lock || m_lpass.state < LPASS_STATE_APR_READY) {
        return -19;
    }
    IOLockLock(m_inLock);
    m_inRefCount++;
    const bool needSpawn = (m_inRefCount == 1u && !__atomic_load_n(&m_inThreadAlive, __ATOMIC_ACQUIRE));
    if (needSpawn) {
        m_inWr = 0u;
        m_inRd = 0u;
        __atomic_store_n(&m_inRunning, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&m_inThreadAlive, 1u, __ATOMIC_RELEASE);
    }
    IOLockUnlock(m_inLock);
    if (needSpawn) {
        thread_t th = THREAD_NULL;
        if (kernel_thread_start(enumaInputThreadEntry, this, &th) == KERN_SUCCESS && th) {
            thread_deallocate(th);
        } else {
            __atomic_store_n(&m_inRunning, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&m_inThreadAlive, 0u, __ATOMIC_RELEASE);
            return -12;
        }
    }
    return 0;
}

void EnumaAudioDriver::stopInputIO()
{
    if (!m_inLock) return;
    IOLockLock(m_inLock);
    if (m_inRefCount > 0u) {
        m_inRefCount--;
        if (m_inRefCount == 0u) {
            __atomic_store_n(&m_inRunning, 0u, __ATOMIC_RELEASE);
        }
    }
    IOLockUnlock(m_inLock);
}

uint32_t EnumaAudioDriver::readInputPcmS16(int16_t *dst, uint32_t frames)
{
    if (!dst || !frames) return 0u;
    if (!m_inLock) {
        memset(dst, 0, frames * sizeof(int16_t));
        return 0u;
    }
    IOLockLock(m_inLock);
    uint32_t avail = m_inWr - m_inRd;
    if (avail > kInRingFrames) {
        m_inRd = m_inWr - kInRingFrames;
        avail = kInRingFrames;
    }
    const uint32_t take = (frames < avail) ? frames : avail;
    for (uint32_t i = 0u; i < take; ++i) {
        dst[i] = g_enumaInRing[(m_inRd + i) & (kInRingFrames - 1u)];
    }
    m_inRd += take;
    IOLockUnlock(m_inLock);
    if (take < frames) {
        memset(dst + take, 0, (frames - take) * sizeof(int16_t));
    }
    return take;
}

void EnumaAudioDriver::runInputLoop()
{
    constexpr uint32_t kDmicIdx = 2u; // DMIC2 live-verified peak=12 nz=4848 in v147
    constexpr size_t kTxDmaBytes = 65536u;
    constexpr uint32_t kTxChunkBytes = 3840u; // 40 ms @ 48 kHz mono 16-bit
    constexpr uint32_t kTxChunkFrames = kTxChunkBytes / 2u;

    IOMemoryDescriptor *txDesc = nullptr, *vaDesc = nullptr, *lpiDesc = nullptr;
    IOMemoryMap *txMap = nullptr, *vaMap = nullptr, *lpiMap = nullptr;
    void *txVa = nullptr, *vaVa = nullptr, *lpiVa = nullptr;
    IOBufferMemoryDescriptor *txBuf = nullptr;
    bool boleroStarted = false, txMapped = false, txStarted = false;
    struct bolero_tx_macro bolero = {};

    IOLockLock(m_lock);
    int rc = sm8250_lpass_audio_enable_bolero_clocks(&m_lpass, AFE_PORT_ID_TX_CODEC_DMA_TX_3);
    IOLockUnlock(m_lock);
    if (rc != LPASS_OK) goto done;

    if (!audio_map_mmio(BOLERO_TX_MACRO_PHYS, BOLERO_TX_MACRO_SIZE, &txDesc, &txMap, &txVa) ||
        !audio_map_mmio(BOLERO_VA_MACRO_PHYS, BOLERO_VA_MACRO_SIZE, &vaDesc, &vaMap, &vaVa) ||
        !audio_map_mmio(SM8250_LPI_TLMM_PHYS, SM8250_LPI_TLMM_SIZE, &lpiDesc, &lpiMap, &lpiVa)) {
        goto done;
    }
    {
        struct bolero_tx_io tx_io  = { txVa,  audio_mmio_rd, audio_mmio_wr, audio_delay_us };
        struct bolero_tx_io va_io  = { vaVa,  audio_mmio_rd, audio_mmio_wr, audio_delay_us };
        struct bolero_tx_io lpi_io = { lpiVa, audio_mmio_rd, audio_mmio_wr, nullptr };
        rc = bolero_tx_macro_init(&bolero, &tx_io, &lpi_io);
        if (rc == BOLERO_OK) {
            bolero_tx_macro_set_va_io(&bolero, &va_io);
            rc = bolero_tx_macro_configure_dmic4(&bolero, ENUMA_AUDIO_SAMPLE_RATE,
                                                 BOLERO_TX_DMIC_CLK_DEFAULT_HZ,
                                                 static_cast<uint8_t>(1u << kDmicIdx));
        }
        if (rc == BOLERO_OK) rc = bolero_tx_macro_set_gain_db(&bolero, kDmicIdx, 24);
        if (rc == BOLERO_OK) rc = bolero_tx_macro_start(&bolero);
        if (rc != BOLERO_OK) goto done;
        boleroStarted = true;
    }

    txBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        kTxDmaBytes, 0x00000000FFFFF000ULL);
    if (!txBuf || txBuf->prepare(kIODirectionInOut) != kIOReturnSuccess) goto done;
    {
        uint8_t *txDmaVa = static_cast<uint8_t *>(txBuf->getBytesNoCopy());
        uint64_t txDmaPa = txBuf->getPhysicalSegment(0u, nullptr);
        memset(txDmaVa, 0, kTxDmaBytes);
        clean_inv_dcache_range(txDmaVa, kTxDmaBytes);

        IOLockLock(m_lock);
        rc = sm8250_lpass_audio_map_tx_buffer(&m_lpass, txDmaPa, kTxDmaBytes);
        if (rc == LPASS_OK) {
            txMapped = true;
            rc = sm8250_lpass_audio_start_tx_capture(&m_lpass, AFE_PORT_ID_TX_CODEC_DMA_TX_3,
                                                     ENUMA_AUDIO_SAMPLE_RATE, 1u, 16u,
                                                     (1u << kDmicIdx));
            if (rc == LPASS_OK) txStarted = true;
        }
        IOLockUnlock(m_lock);
        if (!txStarted) goto done;

        uint32_t b = 0u;
        while (__atomic_load_n(&m_inRunning, __ATOMIC_ACQUIRE)) {
            const uint32_t off = (b++ & 7u) * 4096u;
            memset(txDmaVa + off, 0, kTxChunkBytes);
            clean_inv_dcache_range(txDmaVa + off, kTxChunkBytes);
            IOLockLock(m_lock);
            const uint32_t before = m_lpass.tx_frames_completed;
            int src = sm8250_lpass_audio_submit_capture_buf(&m_lpass, txDmaPa + off, kTxChunkBytes);
            bool got = false;
            IOLockUnlock(m_lock);
            if (src == LPASS_OK) {
                const uint64_t tx_wait_start_ns = audioNowNs();
                while (__atomic_load_n(&m_inRunning, __ATOMIC_ACQUIRE) &&
                       (audioNowNs() - tx_wait_start_ns) < 200000000ULL) {
                    IOLockLock(m_lock);
                    pollGlinkResponses(8u);
                    got = (m_lpass.tx_frames_completed != before);
                    IOLockUnlock(m_lock);
                    if (got) break;
                    if (g_audio_ipcc_attached) {
                        audioWaitIpcc(10u);
                    } else {
                        IOSleep(2u); // sleep OUTSIDE m_lock so RX 10 ms pacing thread is never stalled
                    }
                }
            }
            if (!got) break;
            clean_inv_dcache_range(txDmaVa + off, kTxChunkBytes);
            const int16_t *pcm = reinterpret_cast<const int16_t *>(txDmaVa + off);
            IOLockLock(m_inLock);
            for (uint32_t i = 0u; i < kTxChunkFrames; ++i) {
                g_enumaInRing[(m_inWr + i) & (kInRingFrames - 1u)] = pcm[i];
            }
            m_inWr += kTxChunkFrames;
            IOLockUnlock(m_inLock);
            __atomic_fetch_add(&m_inFrames, kTxChunkFrames, __ATOMIC_RELAXED);
        }
    }

done:
    bool txSafeToFree = true;
    if (txStarted || txMapped) {
        int stopRc = LPASS_OK;
        int unmapRc = LPASS_OK;
        IOLockLock(m_lock);
        if (txStarted) stopRc = sm8250_lpass_audio_stop_tx_capture(&m_lpass);
        if (txMapped)  unmapRc = sm8250_lpass_audio_unmap_tx_buffer(&m_lpass);
        IOLockUnlock(m_lock);
        if ((txStarted && stopRc != LPASS_OK) || (txMapped && unmapRc != LPASS_OK)) {
            txSafeToFree = false;
            IOLog("enuma audio: TX DMA quarantined (stopRc=%d unmapRc=%d)\n", stopRc, unmapRc);
        }
    }
    if (txBuf && txSafeToFree) {
        txBuf->complete(kIODirectionInOut);
        OSSafeReleaseNULL(txBuf);
    }
    if (boleroStarted) (void)bolero_tx_macro_stop(&bolero);
    OSSafeReleaseNULL(lpiMap); OSSafeReleaseNULL(lpiDesc);
    OSSafeReleaseNULL(vaMap);  OSSafeReleaseNULL(vaDesc);
    OSSafeReleaseNULL(txMap);  OSSafeReleaseNULL(txDesc);
    __atomic_store_n(&m_inThreadAlive, 0u, __ATOMIC_RELEASE);
}

extern "C" int enuma_audio_retry_lpass(void)
{
    return g_enumaAudioInstance ? g_enumaAudioInstance->tryBringupLpass() : -19;
}

extern "C" void enuma_audio_set_io_active(int active)
{
    if (!g_enumaAudioInstance) {
        return;
    }
    g_enumaAudioInstance->setIoActive(active != 0);
}

extern "C" void enuma_audio_submit_stereo_pcm(const int16_t *stereo_in, uint32_t frames)
{
    if (!g_enumaAudioInstance || !stereo_in || frames == 0u) {
        return;
    }
    g_enumaAudioInstance->submitStereoPcm(stereo_in, frames);
}

extern "C" void enuma_audio_get_diag(uint32_t out_diag[8])
{
    if (!out_diag) return;
    for (unsigned i = 0; i < 8u; ++i) {
        out_diag[i] = enuma_audio_diag[i];
    }
}

extern "C" void enuma_audio_get_spin_diag(uint32_t out_spin[6])
{
    if (!out_spin) return;
    if (g_enumaAudioInstance) {
        g_enumaAudioInstance->fillSpinDiag(out_spin);
        return;
    }
    uint32_t rawWord = (&enuma_slpi_audio_orient)
                           ? __atomic_load_n(&enuma_slpi_audio_orient, __ATOMIC_ACQUIRE)
                           : 1u;
    uint32_t card = rawWord & 0xFu;
    uint32_t ovr  = (rawWord & 0x10u) ? 1u : 0u;
    uint32_t eff  = (card >= 1u && card <= 4u) ? card : 1u;
    out_spin[0] = 1u;
    out_spin[1] = eff;
    out_spin[2] = enuma_audio_spin_right_mask(eff, 1u);
    out_spin[3] = 0u;
    out_spin[4] = ovr;
    out_spin[5] = 0u;
}

void EnumaAudioDriver::fillSpinDiag(uint32_t out_spin[6])
{
    uint32_t rawWord = (&enuma_slpi_audio_orient)
                           ? __atomic_load_n(&enuma_slpi_audio_orient, __ATOMIC_ACQUIRE)
                           : 1u;
    uint32_t card = rawWord & 0xFu;
    uint32_t ovr  = (rawWord & 0x10u) ? 1u : 0u;
    uint32_t eff  = (card >= 1u && card <= 4u) ? card : 1u;
    if (m_audioSpinMode == 0u) {
        eff = 4u;
    } else if (card < 1u || card > 4u) {
        eff = m_spin.eff_orient;
    }
    out_spin[0] = m_audioSpinMode;
    out_spin[1] = eff;
    out_spin[2] = enuma_audio_spin_right_mask(eff, m_audioSpinMode);
    out_spin[3] = m_spin.switches;
    out_spin[4] = ovr;
    out_spin[5] = m_spin.xfade_count;
}

extern "C" void enuma_audio_get_pil_diag(uint32_t out_pil[4])
{
    if (!out_pil) return;
    out_pil[0] = 0u;
    out_pil[1] = 0u;
    out_pil[2] = 0u;
    out_pil[3] = 0u;
    if (!g_enumaAudioInstance) return;
    if (OSNumber *n = OSDynamicCast(OSNumber, g_enumaAudioInstance->getProperty("enuma-audio-pil-substep")))
        out_pil[0] = n->unsigned32BitValue();
    if (OSNumber *n = OSDynamicCast(OSNumber, g_enumaAudioInstance->getProperty("enuma-audio-pas-r0")))
        out_pil[1] = n->unsigned32BitValue();
    if (OSNumber *n = OSDynamicCast(OSNumber, g_enumaAudioInstance->getProperty("enuma-audio-pas-r1")))
        out_pil[2] = n->unsigned32BitValue();
    uint32_t smp2p = 0u, rail_rc = 0u, qmp_rc = 0u, qmp_flags = 0u;
    if (OSNumber *n = OSDynamicCast(OSNumber, g_enumaAudioInstance->getProperty("enuma-audio-smp2p-bits")))
        smp2p = n->unsigned32BitValue();
    if (OSNumber *n = OSDynamicCast(OSNumber, g_enumaAudioInstance->getProperty("enuma-audio-rail-rc")))
        rail_rc = n->unsigned32BitValue();
    if (OSNumber *n = OSDynamicCast(OSNumber, g_enumaAudioInstance->getProperty("enuma-audio-qmp-rc")))
        qmp_rc = n->unsigned32BitValue();
    if (OSNumber *n = OSDynamicCast(OSNumber, g_enumaAudioInstance->getProperty("enuma-audio-qmp-flags")))
        qmp_flags = n->unsigned32BitValue();
    // Pack into out_pil[3]: [31:24]=qmp_flags, [23:16]=qmp_rc, [15:8]=rail_rc, [7:0]=smp2p.
    out_pil[3] = ((qmp_flags & 0xFFu) << 24) |
                 ((qmp_rc & 0xFFu) << 16) |
                 ((rail_rc & 0xFFu) << 8) |
                 (smp2p & 0xFFu);
}

extern "C" void enuma_audio_get_apr_diag(uint32_t out_apr[6])
{
    if (!out_apr) return;
    for (unsigned i = 0u; i < 6u; ++i) {
        out_apr[i] = 0u;
    }
    if (!g_enumaAudioInstance) return;
    g_enumaAudioInstance->fillAprDiag(out_apr);
}

extern "C" void enuma_audio_get_glink_diag(uint32_t out_glink[11])
{
    if (!out_glink) return;
    for (unsigned i = 0u; i < 11u; ++i) {
        out_glink[i] = 0u;
    }
    if (!g_enumaAudioInstance) return;
    g_enumaAudioInstance->fillGlinkDiag(out_glink);
}
