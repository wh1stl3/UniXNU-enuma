#!/usr/bin/env python3
"""Build the enabled Data-store ShengUfs archive from the pinned r64 source."""

import argparse
import importlib.util
from pathlib import Path
import runpy
import shlex
import shutil
import sys


DEVICE = Path(__file__).resolve().parents[2]
STORE = DEVICE / "candidates/enuma-data-store-20261201"
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = DEVICE / "candidates/shengufs-r64-source-20261129/Source"


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def patch_ufs_poll_spin(text, replace_once):
    """Replace per-poll IODelay(2) with a 250us busy-spin followed by IODelay(20)."""
    text = replace_once(
        text,
        "struct HardwareTransferPort {\n"
        "  uint64_t deadline;\n"
        "  uint32_t doorbell () { return read32 (gHost.hc, 0x58); }\n"
        "  uint32_t interrupt () { return read32 (gHost.hc, 0x20); }\n"
        "  uint32_t completedOcs () {\n"
        "    cacheInvalidate (gHost.virt, 64);\n"
        "    return *reinterpret_cast<volatile uint32_t *> (gHost.virt + 8) & 0xff;\n"
        "  }\n"
        "  bool expired () { return mach_absolute_time () >= deadline; }\n"
        "  void delay () { IODelay (2); }\n"
        "};\n",
        "struct HardwareTransferPort {\n"
        "  uint64_t deadline;\n"
        "  uint64_t spinUntil;\n"
        "  uint32_t doorbell () { return read32 (gHost.hc, 0x58); }\n"
        "  uint32_t interrupt () { return read32 (gHost.hc, 0x20); }\n"
        "  uint32_t completedOcs () {\n"
        "    cacheInvalidate (gHost.virt, 64);\n"
        "    return *reinterpret_cast<volatile uint32_t *> (gHost.virt + 8) & 0xff;\n"
        "  }\n"
        "  bool expired () { return mach_absolute_time () >= deadline; }\n"
        "  void delay () {\n"
        "    if (mach_absolute_time () < spinUntil) {\n"
        "      __asm__ volatile (\"yield\" ::: \"memory\");\n"
        "      return;\n"
        "    }\n"
        "    IODelay (4);\n"
        "  }\n"
        "};\n",
    )
    text = replace_once(
        text,
        "  clock_interval_to_deadline (timeoutUs, kMicrosecondScale, &port.deadline);\n",
        "  clock_interval_to_deadline (timeoutUs, kMicrosecondScale, &port.deadline);\n"
        "  clock_interval_to_deadline (1000, kMicrosecondScale, &port.spinUntil);\n",
    )
    text = replace_once(
        text,
        "  uint32_t completedOcs () {\n"
        "    cacheInvalidate (gHost.virt, 64);\n"
        "    return *reinterpret_cast<volatile uint32_t *> (gHost.virt + 8) & 0xff;\n"
        "  }\n",
        "  uint32_t completedOcs () {\n"
        "    if (gUfsWcReady) { __asm__ volatile (\"dsb sy\" ::: \"memory\"); return *reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + 8) & 0xff; }\n"
        "    cacheInvalidate (gHost.virt, 64);\n"
        "    return *reinterpret_cast<volatile uint32_t *> (gHost.virt + 8) & 0xff;\n"
        "  }\n",
    )
    text = replace_once(
        text,
        "  gRootDiagnostic.type = gHost.virt[kUcdOffset];\n"
        "  gRootDiagnostic.lun = gHost.virt[kUcdOffset + 2];\n"
        "  gRootDiagnostic.opcode = gHost.virt[kUcdOffset + (gRootDiagnostic.type == 1 ? 16 : 12)];\n",
        "  uint8_t *slot0Ucd = enumaUfsSlot0Ucd ();\n"
        "  gRootDiagnostic.type = slot0Ucd[0];\n"
        "  gRootDiagnostic.lun = slot0Ucd[2];\n"
        "  gRootDiagnostic.opcode = slot0Ucd[gRootDiagnostic.type == 1 ? 16 : 12];\n",
    )
    text = replace_once(
        text,
        "  uint8_t *utrd = gHost.virt;\n"
        "  uint64_t ucdPhys = gHost.phys + kUcdOffset;\n",
        "  uint8_t *utrd = enumaUfsSlot0Utrd ();\n"
        "  uint64_t ucdPhys = enumaUfsSlot0UcdPhys ();\n",
    )
    text = replace_once(
        text,
        "    uint32_t *prd = reinterpret_cast<uint32_t *> (gHost.virt + kUcdOffset + kPrdtOffset);\n",
        "    uint32_t *prd = reinterpret_cast<uint32_t *> (slot0Ucd + kPrdtOffset);\n",
    )
    text = replace_once(
        text,
        "  cacheCivac (gHost.virt, 64);\n"
        "  cacheCivac (gHost.virt + kUcdOffset, kPrdtOffset + kMaxPrdtEntries * 16);\n",
        "  if (gUfsWcReady) { __asm__ volatile (\"dsb sy\" ::: \"memory\"); }\n"
        "  else { cacheCivac (gHost.virt, 64); cacheCivac (gHost.virt + kUcdOffset, kPrdtOffset + kMaxPrdtEntries * 16); }\n",
    )
    text = replace_once(
        text,
        "  cacheInvalidate (gHost.virt + kUcdOffset + kRspOffset, 512);\n"
        "  if (direction == 2 && dataBytes) cacheInvalidate (gHost.virt + kDataOffset, dataBytes);\n"
        "  gRootDiagnostic.response = loadBe32 (gHost.virt + kUcdOffset + kRspOffset);\n",
        "  if (!gUfsWcReady) cacheInvalidate (slot0Ucd + kRspOffset, 512);\n"
        "  else __asm__ volatile (\"dsb sy\" ::: \"memory\");\n"
        "  if (direction == 2 && dataBytes) cacheInvalidate (gHost.virt + kDataOffset, dataBytes);\n"
        "  gRootDiagnostic.response = loadBe32 (slot0Ucd + kRspOffset);\n",
    )
    text = replace_once(
        text,
        "  uint32_t *words = reinterpret_cast<uint32_t *> (gHost.virt + kUcdOffset);\n",
        "  uint32_t *words = reinterpret_cast<uint32_t *> (enumaUfsSlot0Ucd ());\n",
    )
    text = text.replace("gHost.virt + kUcdOffset + kRspOffset", "enumaUfsSlot0Ucd () + kRspOffset")
    text = text.replace("gHost.virt[kUcdOffset + 3]", "enumaUfsSlot0Ucd ()[3]")
    text = text.replace("gHost.virt + kUcdOffset", "enumaUfsSlot0Ucd ()")
    # Slot-0 coexistence with concurrent pooled slots 1..31:
    # check only slot 0 doorbell bit and let enumaUfsIsr own IS.UTRCS W1C when IRQ mode is active.
    text = text.replace(
        "  if (read32 (gHost.hc, 0x58) != 0) {\n",
        "  if ((read32 (gHost.hc, 0x58) & (gUfsPoolActive ? 1u : 0xffffffffu)) != 0) {\n",
    )
    text = replace_once(
        text,
        "  hostWrite (0x20, 1);  // Acknowledge completion only; preserve error evidence.\n",
        "  if (!gUfsIrqMode) hostWrite (0x20, 1);  // Acknowledge completion only; preserve error evidence.\n",
    )
    return text


def patch_ufs_part_readonly(text, replace_once):
    """Append read-only GPT locator & 4K reader for LUN 4 modem_a/modem_b (from pdx203 NativeUfs.cpp, BSD-2-Clause-Patent)."""
    part_code = r'''
// ---- Read-only access to firmware partitions (e.g. LUN 4 modem_a/modem_b for ADSP ELF) ----
static const uint8_t kPartLuns[] = { 4, 0, 5, 1, 2, 3 };
static inline uint32_t partLe32 (const uint8_t *p) {
  return uint32_t (p[0]) | (uint32_t (p[1]) << 8) | (uint32_t (p[2]) << 16) | (uint32_t (p[3]) << 24);
}
static inline uint64_t partLe64 (const uint8_t *p) {
  return uint64_t (partLe32 (p)) | (uint64_t (partLe32 (p + 4)) << 32);
}

extern "C" int native_ufs_part_find (const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks)
{
  if (!gHost.ready || !name || !name[0] || strlen (name) > 36) return 0;
  struct PartCacheEntry { char name[37]; uint32_t lun; uint64_t first; uint64_t blocks; };
  static PartCacheEntry sCache[6] = {};
  static unsigned sCacheCount = 0;
  for (unsigned i = 0; i < sCacheCount; ++i) {
    if (strcmp (sCache[i].name, name) == 0) {
      if (lun) *lun = sCache[i].lun;
      if (first) *first = sCache[i].first;
      if (blocks) *blocks = sCache[i].blocks;
      return 1;
    }
  }
  uint8_t *block = static_cast<uint8_t *> (IOMallocData (4096));
  if (!block) return 0;
  int found = 0;
  for (unsigned l = 0; l < sizeof kPartLuns && !found; l++) {
    const uint8_t unit = kPartLuns[l];
    if (hostRead4k (unit, 1, 1, block) != kIOReturnSuccess || memcmp (block, "EFI PART", 8)) continue;
    const uint64_t entriesLba = partLe64 (block + 72);
    const uint32_t count = partLe32 (block + 80), size = partLe32 (block + 84);
    if (size < 128 || size > 4096 || (size & (size - 1)) || count > 1024 || !entriesLba) continue;
    const uint32_t perBlock = 4096 / size;
    for (uint32_t index = 0; index < count && !found; index += perBlock) {
      if (hostRead4k (unit, entriesLba + index / perBlock, 1, block) != kIOReturnSuccess) break;
      for (uint32_t k = 0; k < perBlock && index + k < count && !found; k++) {
        const uint8_t *entry = block + k * size;
        const uint64_t start = partLe64 (entry + 32), end = partLe64 (entry + 40);
        if (!start || end < start) continue;
        unsigned c = 0;
        while (c < 36 && name[c] && entry[56 + 2 * c] == uint8_t (name[c]) && !entry[57 + 2 * c]) c++;
        if (name[c] || (c < 36 && (entry[56 + 2 * c] || entry[57 + 2 * c]))) continue;
        if (lun) *lun = unit;
        if (first) *first = start;
        if (blocks) *blocks = end - start + 1;
        if (sCacheCount < 6) {
          PartCacheEntry &e = sCache[sCacheCount++];
          strlcpy (e.name, name, sizeof (e.name));
          e.lun = unit;
          e.first = start;
          e.blocks = end - start + 1;
        }
        found = 1;
      }
    }
  }
  IOFreeData (block, 4096);
  return found;
}

extern "C" int native_ufs_part_read (uint32_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
  if (!gHost.ready || !dst || !blocks || lun > 7) return 0;
  uint8_t *out = static_cast<uint8_t *> (dst);
  while (blocks) {
    const uint32_t chunk = blocks > kDataMax / 4096 ? static_cast<uint32_t> (kDataMax / 4096) : blocks;
    if (hostRead4k (uint8_t (lun), lba, chunk, out) != kIOReturnSuccess) return 0;
    out += chunk * 4096ULL;
    lba += chunk;
    blocks -= chunk;
  }
  return 1;
}
'''
    anchor = "// One read-only window of the root image as a block device:"
    return replace_once(text, anchor, part_code + "\n" + anchor)


def patch_ufs_readv_4slot(text, replace_once):
    """Upgrade UFS to 31-slot cross-thread async concurrent WC pool + GICv3 SPI 297 IRQ completion."""
    readv_code = r'''
// ---- Wave 2 (#39): 31-slot cross-thread async concurrent WC UTP pipeline + GICv3 SPI 297 IRQ ----
#include "EnumaUfsQueueCore.h"
extern "C" IOReturn armcpu_spi_attach (uint32_t intid, bool edge, void (*handler)(void *),
                                       void *context, uint32_t *readback, uint64_t *router)
                                       __attribute__((weak_import));
extern "C" IOReturn armcpu_spi_mask (uint32_t intid, bool masked) __attribute__((weak_import));

struct NativeUfsStoreRun { uint64_t rel; uint32_t blocks; void *dst; };
extern "C" volatile uint32_t native_ufs_readv_enabled = 1;
extern "C" volatile uint32_t native_ufs_readv_ops = 0;
extern "C" volatile uint32_t native_ufs_readv_batches = 0;
extern "C" volatile uint32_t native_ufs_zc_ops = 0;
extern "C" volatile uint32_t native_ufs_slots = 8;
extern "C" volatile uint32_t native_ufs_peak_batch = 0;
extern "C" volatile uint32_t native_ufs_writev_ops = 0;
extern "C" volatile uint32_t native_ufs_irq_mode = 0;
extern "C" volatile uint32_t native_ufs_irq_count = 0;
extern "C" volatile uint32_t native_ufs_sleep_count = 0;
extern "C" volatile uint32_t native_ufs_peak_busy = 0;
extern "C" volatile uint32_t native_ufs_write_zc_ops = 0;
extern "C" volatile uint32_t native_ufs_bounce_ops = 0;
extern "C" volatile uint32_t native_ufs_async_enabled = 1;
extern "C" volatile uint32_t native_ufs_async_ops = 0;
extern "C" volatile uint32_t native_ufs_async_reads = 0;
extern "C" volatile uint32_t native_ufs_async_writes = 0;
extern "C" volatile uint32_t native_ufs_async_errors = 0;
extern "C" volatile uint32_t native_ufs_async_peak = 0;
extern "C" volatile uint32_t enuma_ufs_link_diag[8] = {}; /* [0]=txGear [1]=rxGear [2]=lanes [3]=hsSeries [4]=wbEn [5]=iaCfg [6]=iaResets [7]=validMask */
extern "C" volatile uint32_t enuma_ufs_ext_diag[8] = {};  /* [0]=locMaxG [1]=peerMaxG [2]=wbType [3]=wbAlloc [4]=wbLife [5]=wbPreserve [6]=g4Rc [7]=wbRc */

enum : uint32_t {
  kEnumaUfsIrq = 297u, // SM8250-AC SPI 265 + 32 (level-high)
  kReadvUcdBytes = 512,
  kReadvRspOff = 64,
  kReadvPrdtOff = 464,
  kReadvSlotDataBytes = 65536,
  kZcPoolBytes = (1u + ENUMA_UFS_MAX_SLOTS) * ENUMA_UFS_UCD_STRIDE, // 132 KiB: 4 KiB UTRL + 32 x 4 KiB UCD
  kUfsMaxScsiRetries = 50u,
  kUfsMaxAsyncErrLogs = 16u,
};

struct UfsSlotWaiter {
  bool isWrite;
  bool granted;
  uint32_t slot;
  UfsSlotWaiter *next;
};

static IOBufferMemoryDescriptor *gUfsWcBuf = nullptr;
static IOMemoryDescriptor *gUfsWcDevMem = nullptr;
static IOMemoryMap *gUfsWcMap = nullptr;
static uint32_t gUfsTotalSlots = 1;
static uint32_t gUfsPoolSlots = 0;
static uint32_t gUfsWcTried = 0;
static uint64_t gUfsDmaLimit = 0x1000000000ULL; // 36-bit SM8250 default

static IOLock *gSlotLock = nullptr;
static struct enuma_ufs_slot_pool gSlotPool;
static UfsSlotWaiter *gSlotWaitHead = nullptr;
static UfsSlotWaiter *gSlotWaitTail = nullptr;
static volatile uint32_t gUfsOutstanding = 0u;
static volatile uint32_t gUfsSlotGen[ENUMA_UFS_MAX_SLOTS] = {};
static volatile uint32_t gUfsAsyncErrLogs = 0u;
static volatile bool gUfsIrqTried = false;
static volatile bool gUfsIaEnabled = false;
static volatile uint32_t gUfsLinkProbed = 0u;
static struct enuma_ufs_async_tracker gAsyncTracker;
static volatile uint32_t gAsyncSubmittedMask = 0u;
static volatile uint32_t gAsyncReadyMask = 0u;
static volatile uint32_t gSyncWaitMask = 0u;
static volatile uint32_t gUfsSpinUs = 200u;
static volatile bool gUfsAsyncWorkerReady = false;
static volatile bool gUfsAsyncWorkerStarted = false;

static uint32_t enumaUfsMmioRead32 (void *ctx, uint32_t reg) {
  return read32 (reinterpret_cast<uintptr_t> (ctx), reg);
}
static void enumaUfsMmioWrite32 (void *ctx, uint32_t reg, uint32_t val) {
  write32 (reinterpret_cast<uintptr_t> (ctx), reg, val);
}
static void enumaUfsMmioBarrier (void *) {
  __asm__ volatile ("dsb sy" ::: "memory");
}
static void enumaUfsMmioDelayUs (void *, uint32_t us) {
  IODelay (us);
}

/* Read-only UniPro DME_GET helper via HCS (0x30) UCRDY + IS.UCCS. Never poisons gHost. */
static bool enumaUfsDmeGet (uint16_t attr, uint32_t *outVal) {
  if (!gHost.hc || !gHost.ready || gHost.poisoned || !outVal) return false;
  const struct enuma_ufs_mmio_ops ops = {
    enumaUfsMmioRead32,
    enumaUfsMmioWrite32,
    enumaUfsMmioBarrier,
    enumaUfsMmioDelayUs,
  };
  uint32_t resCode = 0u;
  const enum enuma_ufs_dme_status st = enuma_ufs_dme_get (
      &ops, reinterpret_cast<void *> (gHost.hc), attr, 0u, 100u, 2000u, 10u, outVal, &resCode);
  return st == ENUMA_UFS_DME_OK;
}

/* Non-poisoning UFS 3.1 Query Read Flag helper on idle slot 0 (caller holds StoreTransportGuard, IRQ masked). */
static bool enumaUfsQueryReadFlag (uint8_t idn, uint32_t *outVal) {
  if (!gHost.hc || !gHost.ready || gHost.poisoned || !outVal) return false;
  if ((read32 (gHost.hc, ENUMA_UFS_REG_UTRLDBR) & 1u) != 0u) return false;
  if ((read32 (gHost.hc, ENUMA_UFS_REG_IS) & ENUMA_UFS_FATAL_IS_MASK) != 0u) return false;

  uint8_t *ucd = enumaUfsSlot0Ucd ();
  const uint64_t ucdPhys = enumaUfsSlot0UcdPhys ();
  volatile uint32_t *u32 = reinterpret_cast<volatile uint32_t *> (ucd);
  for (unsigned w = 0; w < 16u; ++w) u32[w] = 0u;
  volatile uint32_t *r32 = reinterpret_cast<volatile uint32_t *> (ucd + ENUMA_UFS_RSP_OFFSET);
  for (unsigned w = 0; w < 16u; ++w) r32[w] = 0u;

  ucd[0] = ENUMA_UFS_UPIU_QUERY_REQ;
  ucd[3] = 1u;
  ucd[5] = ENUMA_UFS_QUERY_FUNC_STD_READ;
  ucd[12] = ENUMA_UFS_QUERY_OP_READ_FLAG;
  ucd[13] = idn;

  volatile uint32_t *utrd = reinterpret_cast<volatile uint32_t *> (enumaUfsSlot0Utrd ());
  utrd[0] = 0x10000000U;
  utrd[1] = 0u;
  utrd[2] = 0x0fU;
  utrd[3] = 0u;
  utrd[4] = static_cast<uint32_t> (ucdPhys);
  utrd[5] = static_cast<uint32_t> (ucdPhys >> 32);
  utrd[6] = (512U >> 2) | ((ENUMA_UFS_RSP_OFFSET >> 2) << 16);
  utrd[7] = 0u;

  if (gUfsWcReady) {
    __asm__ volatile ("dsb sy" ::: "memory");
  } else {
    cacheCivac (enumaUfsSlot0Utrd (), 64);
    cacheCivac (ucd, ENUMA_UFS_RSP_OFFSET + 512u);
  }
  write32 (gHost.hc, ENUMA_UFS_REG_IS, ENUMA_UFS_IS_UTRCS);
  write32 (gHost.hc, ENUMA_UFS_REG_UTRLDBR, 1u);
  __asm__ volatile ("dsb sy" ::: "memory");

  uint64_t deadline = 0u;
  clock_interval_to_deadline (50000u, kMicrosecondScale, &deadline);
  while ((read32 (gHost.hc, ENUMA_UFS_REG_UTRLDBR) & 1u) != 0u) {
    if (mach_absolute_time () >= deadline) {
      gHost.poisoned = true;
      gHost.ready = false;
      return false;
    }
    IODelay (10);
  }
  write32 (gHost.hc, ENUMA_UFS_REG_IS, ENUMA_UFS_IS_UTRCS);
  if (gUfsWcReady) {
    __asm__ volatile ("dsb sy" ::: "memory");
  } else {
    cacheInvalidate (enumaUfsSlot0Utrd (), 64);
    cacheInvalidate (ucd + ENUMA_UFS_RSP_OFFSET, 512u);
  }
  const uint32_t ocs = utrd[2] & 0xffu;
  const uint8_t *rsp = ucd + ENUMA_UFS_RSP_OFFSET;
  return enuma_ufs_validate_query_flag_rsp (ocs, rsp, 512u, 1u, idn, outVal);
}

/* Non-poisoning UFS 3.1 Query helper for WriteBooster flags/attrs/descriptors on idle slot 0. */
static bool enumaUfsQuerySlot0 (uint8_t func, uint8_t opcode, uint8_t idn, uint8_t index,
                                uint8_t selector, uint16_t dataLen, uint8_t *outRsp, uint32_t *outVal) {
  if (!gHost.hc || !gHost.ready || gHost.poisoned) return false;
  if ((read32 (gHost.hc, ENUMA_UFS_REG_UTRLDBR) & 1u) != 0u) return false;
  if ((read32 (gHost.hc, ENUMA_UFS_REG_IS) & ENUMA_UFS_FATAL_IS_MASK) != 0u) return false;

  uint8_t *ucd = enumaUfsSlot0Ucd ();
  const uint64_t ucdPhys = enumaUfsSlot0UcdPhys ();
  volatile uint32_t *u32 = reinterpret_cast<volatile uint32_t *> (ucd);
  for (unsigned w = 0; w < 16u; ++w) u32[w] = 0u;
  volatile uint32_t *r32 = reinterpret_cast<volatile uint32_t *> (ucd + ENUMA_UFS_RSP_OFFSET);
  for (unsigned w = 0; w < 32u; ++w) r32[w] = 0u;

  ucd[0] = ENUMA_UFS_UPIU_QUERY_REQ;
  ucd[3] = 1u;
  ucd[5] = func;
  ucd[12] = opcode;
  ucd[13] = idn;
  ucd[14] = index;
  ucd[15] = selector;
  if (dataLen > 0u) {
    ucd[18] = static_cast<uint8_t> ((dataLen >> 8) & 0xffu);
    ucd[19] = static_cast<uint8_t> (dataLen & 0xffu);
  }

  volatile uint32_t *utrd = reinterpret_cast<volatile uint32_t *> (enumaUfsSlot0Utrd ());
  utrd[0] = 0x10000000U;
  utrd[1] = 0u;
  utrd[2] = 0x0fU;
  utrd[3] = 0u;
  utrd[4] = static_cast<uint32_t> (ucdPhys);
  utrd[5] = static_cast<uint32_t> (ucdPhys >> 32);
  utrd[6] = (512U >> 2) | ((ENUMA_UFS_RSP_OFFSET >> 2) << 16);
  utrd[7] = 0u;

  if (gUfsWcReady) {
    __asm__ volatile ("dsb sy" ::: "memory");
  } else {
    cacheCivac (enumaUfsSlot0Utrd (), 64);
    cacheCivac (ucd, ENUMA_UFS_RSP_OFFSET + 512u);
  }
  write32 (gHost.hc, ENUMA_UFS_REG_IS, ENUMA_UFS_IS_UTRCS);
  write32 (gHost.hc, ENUMA_UFS_REG_UTRLDBR, 1u);
  __asm__ volatile ("dsb sy" ::: "memory");

  uint64_t deadline = 0u;
  clock_interval_to_deadline (50000u, kMicrosecondScale, &deadline);
  while ((read32 (gHost.hc, ENUMA_UFS_REG_UTRLDBR) & 1u) != 0u) {
    if (mach_absolute_time () >= deadline) {
      return false;
    }
    IODelay (10);
  }
  write32 (gHost.hc, ENUMA_UFS_REG_IS, ENUMA_UFS_IS_UTRCS);
  if (gUfsWcReady) {
    __asm__ volatile ("dsb sy" ::: "memory");
  } else {
    cacheInvalidate (enumaUfsSlot0Utrd (), 64);
    cacheInvalidate (ucd + ENUMA_UFS_RSP_OFFSET, 512u);
  }
  const uint32_t ocs = utrd[2] & 0xffu;
  const uint8_t *rsp = ucd + ENUMA_UFS_RSP_OFFSET;
  if (ocs != 0u || rsp[0] != ENUMA_UFS_UPIU_QUERY_RSP || rsp[6] != 0u) return false;
  if (outRsp && dataLen > 0u) {
    const uint32_t got = (static_cast<uint32_t> (rsp[18]) << 8) | static_cast<uint32_t> (rsp[19]);
    const uint32_t copyN = (got < dataLen) ? got : dataLen;
    for (uint32_t i = 0u; i < copyN; ++i) outRsp[i] = rsp[32u + i];
  }
  if (outVal) {
    *outVal = (static_cast<uint32_t> (rsp[20]) << 24) |
              (static_cast<uint32_t> (rsp[21]) << 16) |
              (static_cast<uint32_t> (rsp[22]) << 8) |
              static_cast<uint32_t> (rsp[23]);
  }
  return true;
}

static void enumaUfsProbeLinkTelemetry (void) {
  if (__atomic_exchange_n (&gUfsLinkProbed, 1u, __ATOMIC_ACQ_REL)) return;
  const struct enuma_ufs_mmio_ops ops = {
    enumaUfsMmioRead32,
    enumaUfsMmioWrite32,
    enumaUfsMmioBarrier,
    enumaUfsMmioDelayUs,
  };
  uint32_t mask = 0u, v = 0u, rc = 0u;
  if (enumaUfsDmeGet (ENUMA_UFS_MIB_PA_TX_GEAR, &v)) { enuma_ufs_link_diag[0] = v; mask |= (1u << 0); }
  if (enumaUfsDmeGet (ENUMA_UFS_MIB_PA_RX_GEAR, &v)) { enuma_ufs_link_diag[1] = v; mask |= (1u << 1); }
  if (enumaUfsDmeGet (ENUMA_UFS_MIB_PA_ACTIVE_TX_LANES, &v)) { enuma_ufs_link_diag[2] = v; mask |= (1u << 2); }
  if (enumaUfsDmeGet (ENUMA_UFS_MIB_PA_HS_SERIES, &v)) { enuma_ufs_link_diag[3] = v; mask |= (1u << 3); }
  if (enumaUfsQueryReadFlag (ENUMA_UFS_FLAG_WRITE_BOOSTER_EN, &v)) { enuma_ufs_link_diag[4] = v; mask |= (1u << 4); }

  uint32_t locMaxG = 0u, peerMaxG = 0u;
  if (enuma_ufs_dme_cmd (&ops, reinterpret_cast<void *> (gHost.hc), ENUMA_UFS_UIC_DME_GET,
                         ENUMA_UFS_MIB_PA_MAX_RX_HS_GEAR, 0u, 0u, 100u, 2000u, 10u, &locMaxG, &rc) == ENUMA_UFS_DME_OK) {
    enuma_ufs_ext_diag[0] = locMaxG;
  }
  if (enuma_ufs_dme_cmd (&ops, reinterpret_cast<void *> (gHost.hc), ENUMA_UFS_UIC_DME_PEER_GET,
                         ENUMA_UFS_MIB_PA_MAX_RX_HS_GEAR, 0u, 0u, 100u, 2000u, 10u, &peerMaxG, &rc) == ENUMA_UFS_DME_OK) {
    enuma_ufs_ext_diag[1] = peerMaxG;
  }

  /* UFS 3.1 WriteBooster safe probe & optional enable (enuma-ufs-wb=1 default, strict eligibility gate). */
  struct enuma_ufs_wb_info wb = {};
  uint8_t desc[128] = {};
  uint32_t wbArg = 1u;
  PE_parse_boot_argn ("enuma-ufs-wb", &wbArg, sizeof (wbArg));
  if (enumaUfsQuerySlot0 (0x01u, 0x01u /* READ_DESC */, 0x00u /* DEVICE */, 0u, 0u, 0x59u, desc, nullptr)) {
    (void)enuma_ufs_parse_wb_device_desc (desc, 0x59u, &wb);
    enuma_ufs_ext_diag[2] = wb.wb_type;
    enuma_ufs_ext_diag[5] = wb.preserve_user_space;
    if (wb.wb_type == 0u) {
      uint8_t udesc[64] = {};
      if (enumaUfsQuerySlot0 (0x01u, 0x01u, 0x02u /* UNIT */, 0u, 0u, 0x2Du, udesc, nullptr)) {
        (void)enuma_ufs_parse_wb_unit_desc (udesc, 0x2Du, &wb);
      }
    }
    enuma_ufs_ext_diag[3] = (wb.wb_type == 1u) ? wb.shared_alloc_units : wb.lu_alloc_units;
    uint32_t life = 0u;
    if (enumaUfsQuerySlot0 (0x01u, 0x03u /* READ_ATTR */, ENUMA_UFS_ATTR_WB_LIFETIME_EST, 0u, 0u, 0u, nullptr, &life)) {
      wb.lifetime_est = life & 0xffu;
      enuma_ufs_ext_diag[4] = wb.lifetime_est;
    }
    if (wbArg && enuma_ufs_wb_eligible (&wb) && enuma_ufs_link_diag[4] == 0u) {
      const bool e1 = enumaUfsQuerySlot0 (0x81u, 0x06u /* SET_FLAG */, ENUMA_UFS_FLAG_WRITE_BOOSTER_EN, 0u, 0u, 0u, nullptr, nullptr);
      const bool e2 = e1 && enumaUfsQuerySlot0 (0x81u, 0x06u, ENUMA_UFS_FLAG_WB_FLUSH_EN, 0u, 0u, 0u, nullptr, nullptr);
      const bool e3 = e2 && enumaUfsQuerySlot0 (0x81u, 0x06u, ENUMA_UFS_FLAG_WB_FLUSH_HIBERN, 0u, 0u, 0u, nullptr, nullptr);
      uint32_t rbEn = 0u, rbFl = 0u, rbHib = 0u;
      if (!enumaUfsQueryReadFlag (ENUMA_UFS_FLAG_WRITE_BOOSTER_EN, &rbEn)) rbEn = 0u;
      if (!enumaUfsQueryReadFlag (ENUMA_UFS_FLAG_WB_FLUSH_EN, &rbFl)) rbFl = 0u;
      if (!enumaUfsQueryReadFlag (ENUMA_UFS_FLAG_WB_FLUSH_HIBERN, &rbHib)) rbHib = 0u;
      enuma_ufs_ext_diag[7] = enuma_ufs_wb_flag_diag (e1, e2, e3, rbEn, rbFl, rbHib);
      enuma_ufs_link_diag[4] = rbEn ? 1u : 0u;
    }
  }

  /* Opt-in HS-Gear4 x2 PMC (default OFF: enuma-ufs-gear4=0). */
  uint32_t g4Arg = 0u;
  PE_parse_boot_argn ("enuma-ufs-gear4", &g4Arg, sizeof (g4Arg));
  int g4rc = 0;
  if (g4Arg && read32 (gHost.hc, ENUMA_UFS_REG_UTRLDBR) == 0u && read32 (gHost.hc, 0x78u) == 0u) {
    g4rc = enuma_ufs_pmc_to_gear4 (&ops, reinterpret_cast<void *> (gHost.hc), 2000u, 10u);
    if (g4rc == 0) {
      if (enumaUfsDmeGet (ENUMA_UFS_MIB_PA_TX_GEAR, &v)) enuma_ufs_link_diag[0] = v;
      if (enumaUfsDmeGet (ENUMA_UFS_MIB_PA_RX_GEAR, &v)) enuma_ufs_link_diag[1] = v;
    }
  }
  enuma_ufs_ext_diag[6] = static_cast<uint32_t> (g4rc);
  enuma_ufs_link_diag[7] = mask;
  IOLog ("[enuma ufs] link diag mask=0x%x txG=%u rxG=%u lanes=%u hs=%u wb=%u maxG=%u/%u wb_t/a/l=%u/%u/%u g4=%d\n",
         mask, enuma_ufs_link_diag[0], enuma_ufs_link_diag[1],
         enuma_ufs_link_diag[2], enuma_ufs_link_diag[3], enuma_ufs_link_diag[4],
         enuma_ufs_ext_diag[0], enuma_ufs_ext_diag[1],
         enuma_ufs_ext_diag[2], enuma_ufs_ext_diag[3], enuma_ufs_ext_diag[4], g4rc);
}

static uint64_t enumaUfsVtophysCb (void *, uint64_t va) {
  return static_cast<uint64_t> (ml_vtophys (static_cast<vm_offset_t> (va)));
}

static inline void enumaUfsCacheCleanRange (const void *va, size_t len) {
  if (!va || !len) return;
  const uintptr_t start = reinterpret_cast<uintptr_t> (va) & ~uintptr_t (63u);
  const uintptr_t end = (reinterpret_cast<uintptr_t> (va) + len + 63u) & ~uintptr_t (63u);
  for (uintptr_t p = start; p < end; p += 64u) {
    __asm__ volatile ("dc cvac, %0" :: "r"(p) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

static void enumaUfsWakeAllSlots (void) {
  for (uint32_t s = 1u; s < ENUMA_UFS_MAX_SLOTS; ++s) {
    __atomic_add_fetch (&gUfsSlotGen[s], 1u, __ATOMIC_RELEASE);
    thread_wakeup (const_cast<uint32_t *> (&gUfsSlotGen[s]));
  }
  thread_wakeup (const_cast<uint32_t *> (&gAsyncReadyMask));
}

/* Thread-context only: wake every waiter node parked on its stack address `&w`. */
static void enumaUfsWakeAllSlotWaiters (void) {
  if (!gSlotLock) return;
  IOLockLock (gSlotLock);
  UfsSlotWaiter *cur = gSlotWaitHead;
  while (cur) {
    UfsSlotWaiter *next = cur->next;
    thread_wakeup (cur);
    cur = next;
  }
  IOLockUnlock (gSlotLock);
}

/* Lockless GICv3 SPI 297 level-high ISR. Never allocates, never locks, never logs. */
static void enumaUfsIsr (void *) {
  if (!gHost.hc) return;
  const uint32_t is = read32 (gHost.hc, 0x20);
  if (is & ENUMA_UFS_FATAL_IS_MASK) {
    write32 (gHost.hc, 0x24, 0u); // Mask IE immediately to stop level storm.
    __asm__ volatile ("dsb sy" ::: "memory");
    gHost.poisoned = true;
    gHost.ready = false;
    enumaUfsWakeAllSlots ();
    return;
  }
  if ((is & 1u) == 0u) return;
  // Level-triggered order invariant: W1C IS.UTRCS + dsb sy BEFORE reading UTRLDBR.
  write32 (gHost.hc, 0x20, 1u);
  if (__atomic_load_n (&gUfsIaEnabled, __ATOMIC_RELAXED)) {
    write32 (gHost.hc, 0x4c, enuma_ufs_utriacr_reset ());
    __atomic_add_fetch (&enuma_ufs_link_diag[6], 1u, __ATOMIC_RELAXED);
  }
  __asm__ volatile ("dsb sy" ::: "memory");
  const uint32_t dbr = read32 (gHost.hc, 0x58);
  const uint32_t outstanding = __atomic_load_n (&gUfsOutstanding, __ATOMIC_ACQUIRE);
  const uint32_t asyncSub = __atomic_load_n (&gAsyncSubmittedMask, __ATOMIC_ACQUIRE);
  uint32_t done = enuma_ufs_irq_done_mask (outstanding, dbr);
  uint32_t asyncDone = done & asyncSub;
  uint32_t syncDone = done & ~asyncDone;
  if (asyncDone && gUfsWcVirt) {
    uint32_t scan = asyncDone;
    while (scan) {
      const uint32_t s = static_cast<uint32_t> (__builtin_ctz (scan));
      scan &= ~(1u << s);
      const uint32_t ocsPre = *reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + s * 32u + 8u) & 0xffu;
      if (ocsPre == 0x0fu) {
        asyncDone &= ~(1u << s); // Pre-doorbell or OCS-not-visible guard.
      }
    }
  }
  __atomic_add_fetch (&native_ufs_irq_count, 1u, __ATOMIC_RELAXED);
  if (asyncDone) {
    // Never clear gUfsOutstanding in ISR (avoids wiping a reused slot's bit); worker clears under gSlotLock.
    __atomic_or_fetch (&gAsyncReadyMask, asyncDone, __ATOMIC_RELEASE);
    thread_wakeup (const_cast<uint32_t *> (&gAsyncReadyMask));
  }
  while (syncDone) {
    const uint32_t s = static_cast<uint32_t> (__builtin_ctz (syncDone));
    syncDone &= ~(1u << s);
    __atomic_add_fetch (&gUfsSlotGen[s], 1u, __ATOMIC_RELEASE);
    if (enuma_ufs_should_wake_sync (__atomic_load_n (&gSyncWaitMask, __ATOMIC_ACQUIRE), s)) {
      thread_wakeup (const_cast<uint32_t *> (&gUfsSlotGen[s]));
    }
  }
}

static void enumaUfsAsyncWorkerThread (void *, wait_result_t);

static void enumaUfsInitConcurrentLocked (uint32_t entries) {
  if (!gSlotLock) {
    gSlotLock = IOLockAlloc ();
    if (!gSlotLock) return;
  }
  enuma_ufs_slot_pool_init (&gSlotPool, entries);
  enuma_ufs_async_tracker_init (&gAsyncTracker);
  __atomic_store_n (&gUfsPoolActive, true, __ATOMIC_RELEASE);

  if (gUfsIrqTried) return;
  gUfsIrqTried = true;
  enumaUfsProbeLinkTelemetry ();
  uint32_t irqArg = 1u;
  PE_parse_boot_argn ("enuma-ufs-irq", &irqArg, sizeof (irqArg));
  if (!irqArg || !&armcpu_spi_attach) return;

  uint32_t rb = 0u;
  uint64_t router = 0u;
  const IOReturn irc = armcpu_spi_attach (kEnumaUfsIrq, false, enumaUfsIsr, nullptr, &rb, &router);
  if (irc != kIOReturnSuccess) {
    IOLog ("[enuma ufs] SPI %u attach failed rc=0x%x, using poll fallback\n", kEnumaUfsIrq, irc);
    return;
  }
  uint32_t iaArg = 0u; /* Default OFF: SM8250 UFSHCI 3.0 UTRIACR CTR re-asserts SPI 297 (2.7-6.9x IRQ/op). */
  PE_parse_boot_argn ("enuma-ufs-ia", &iaArg, sizeof (iaArg));
  const uint32_t iaCfg = iaArg ? enuma_ufs_utriacr_cfg (6u, 2u) : 0u;
  hostWrite (0x4c, iaCfg); // UTRIACR: IAEN|IAPWEN|CTR|IACTH=6|IATOVAL=2 (~80us)
  __atomic_store_n (&gUfsIaEnabled, iaArg != 0u, __ATOMIC_RELEASE);
  enuma_ufs_link_diag[5] = iaCfg;
  hostWrite (0x20, 1u); // Clear stale UTRCS before unmask
  hostWrite (0x24, 1u); // IE = UTRCE only
  __asm__ volatile ("dsb sy" ::: "memory");
  if (&armcpu_spi_mask) (void)armcpu_spi_mask (kEnumaUfsIrq, false);
  __atomic_store_n (&gUfsIrqMode, true, __ATOMIC_RELEASE);
  __atomic_store_n (&native_ufs_irq_mode, 1u, __ATOMIC_RELEASE);
  uint32_t spinArg = 200u;
  PE_parse_boot_argn ("enuma-ufs-spin-us", &spinArg, sizeof (spinArg));
  if (spinArg > 2000u) spinArg = 2000u;
  __atomic_store_n (&gUfsSpinUs, spinArg, __ATOMIC_RELEASE);
  uint32_t asyncArg = 1u;
  PE_parse_boot_argn ("enuma-ufs-async", &asyncArg, sizeof (asyncArg));
  __atomic_store_n (&native_ufs_async_enabled, asyncArg ? 1u : 0u, __ATOMIC_RELEASE);
  if (asyncArg && !gUfsAsyncWorkerStarted) {
    thread_t worker = nullptr;
    if (kernel_thread_start (enumaUfsAsyncWorkerThread, nullptr, &worker) == KERN_SUCCESS) {
      gUfsAsyncWorkerStarted = true;
      __atomic_store_n (&gUfsAsyncWorkerReady, true, __ATOMIC_RELEASE);
      thread_deallocate (worker);
    }
  }
  IOLog ("[enuma ufs] async 31-slot IRQ mode enabled: SPI %u (level-high) rb=0x%x router=0x%llx ia=0x%x async=%u\n",
         kEnumaUfsIrq, rb, static_cast<unsigned long long> (router), iaCfg,
         __atomic_load_n (&gUfsAsyncWorkerReady, __ATOMIC_ACQUIRE) ? 1u : 0u);
}

static bool enumaUfsTryInitWcPoolLocked () {
  if (gUfsWcReady) {
    if (!__atomic_load_n (&gUfsPoolActive, __ATOMIC_ACQUIRE)) {
      enumaUfsInitConcurrentLocked (gUfsTotalSlots);
    }
    return true;
  }
  (void)gUfsWcBuf; (void)gUfsWcDevMem; (void)gUfsWcMap;
  if (gUfsWcTried) return false;
  uint32_t zcArg = 1u;
  PE_parse_boot_argn ("enuma-ufs-zc", &zcArg, sizeof (zcArg));
  if (!zcArg) { gUfsWcTried = 1u; return false; }
  if (!gHost.ready || gHost.poisoned || !gHost.hc || !gHost.phys) return false;
  if (read32 (gHost.hc, 0x58) != 0) return false;
  gUfsWcTried = 1u;

  const uint32_t cap = read32 (gHost.hc, 0x00);
  uint32_t entries = (cap & 0x1fu) + 1u;
  if (entries > ENUMA_UFS_MAX_SLOTS) entries = ENUMA_UFS_MAX_SLOTS;
  if (entries <= 8u) return false;
  const uint64_t capLimit = (cap & (1u << 24)) ? 0x1000000000ULL : 0x100000000ULL;
  if (capLimit < gUfsDmaLimit) gUfsDmaLimit = capLimit;

  IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask (
      kernel_task,
      static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous),
      kZcPoolBytes,
      (gUfsDmaLimit - 1ULL) & ~4095ULL);
  if (!buf) return false;
  if (buf->prepare () != kIOReturnSuccess) { buf->release (); return false; }
  IOByteCount segLen = 0;
  const uint64_t pa = static_cast<uint64_t> (buf->getPhysicalSegment (0, &segLen, kIOMemoryMapperNone));
  if (!pa || (pa & 4095ULL) || segLen < kZcPoolBytes || pa >= gUfsDmaLimit || gUfsDmaLimit - pa < kZcPoolBytes) {
    buf->complete (); buf->release (); return false;
  }
  void *cachedVa = buf->getBytesNoCopy ();
  if (!cachedVa) { buf->complete (); buf->release (); return false; }
  bzero (cachedVa, kZcPoolBytes);
  cacheCivac (cachedVa, kZcPoolBytes);
  __asm__ volatile ("dsb sy" ::: "memory");

  IOMemoryDescriptor *dm = IODeviceMemory::withRange (pa, kZcPoolBytes);
  IOMemoryMap *mp = dm ? dm->map (kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
  if (!mp || !mp->getVirtualAddress ()) {
    if (mp) mp->release ();
    if (dm) dm->release ();
    buf->complete (); buf->release ();
    return false;
  }
  uint8_t *wcVa = reinterpret_cast<uint8_t *> (mp->getVirtualAddress ());

  // Safely switch UTRLBA/UTRLBAU while controller queue is completely idle.
  const uint32_t oldLo = read32 (gHost.hc, 0x50);
  const uint32_t oldHi = read32 (gHost.hc, 0x54);
  hostWrite (0x60, 0); // UTRLRSR = 0
  IODelay (10);
  hostWrite (0x50, static_cast<uint32_t> (pa & 0xffffffffULL));
  hostWrite (0x54, static_cast<uint32_t> (pa >> 32));
  __asm__ volatile ("dsb sy" ::: "memory");
  hostWrite (0x60, 1); // UTRLRSR = 1
  if (read32 (gHost.hc, 0x50) != static_cast<uint32_t> (pa & 0xffffffffULL) ||
      read32 (gHost.hc, 0x54) != static_cast<uint32_t> (pa >> 32)) {
    hostWrite (0x60, 0);
    hostWrite (0x50, oldLo);
    hostWrite (0x54, oldHi);
    hostWrite (0x60, 1);
    mp->release (); dm->release (); buf->complete (); buf->release ();
    return false;
  }

  gUfsWcBuf = buf;
  gUfsWcDevMem = dm;
  gUfsWcMap = mp;
  gUfsWcVirt = wcVa;
  gUfsWcPhys = pa;
  gUfsTotalSlots = entries;
  gUfsPoolSlots = entries - 1u;
  gUfsWcReady = true;
  __atomic_store_n (&native_ufs_slots, gUfsPoolSlots, __ATOMIC_RELEASE);
  IOLog ("[enuma ufs] WC zero-copy pool ready: %u slots (132 KiB pa=0x%llx)\n",
         gUfsPoolSlots, static_cast<unsigned long long> (pa));
  enumaUfsInitConcurrentLocked (entries);
  return true;
}

static bool enumaUfsEnsureConcurrent (void) {
  if (__atomic_load_n (&gUfsPoolActive, __ATOMIC_ACQUIRE)) return true;
  StoreTransportGuard guard (publishedStoreLock ());
  if (!guard || !gHost.ready || gHost.poisoned) return false;
  if (!enumaUfsTryInitWcPoolLocked ()) return false;
  return __atomic_load_n (&gUfsPoolActive, __ATOMIC_ACQUIRE);
}

static uint32_t enumaUfsSlotTake (bool isWrite, bool wait) {
  if (!gSlotLock) return 0u;
  IOLockLock (gSlotLock);
  if (gHost.poisoned || !gHost.ready) {
    IOLockUnlock (gSlotLock);
    return 0u;
  }
  if (!gSlotWaitHead) {
    const uint32_t s = enuma_ufs_slot_try_take (&gSlotPool, isWrite);
    if (s) {
      const uint32_t pk = gSlotPool.peak_busy;
      if (pk > __atomic_load_n (&native_ufs_peak_busy, __ATOMIC_RELAXED)) {
        __atomic_store_n (&native_ufs_peak_busy, pk, __ATOMIC_RELAXED);
      }
      IOLockUnlock (gSlotLock);
      return s;
    }
  }
  if (!wait) {
    IOLockUnlock (gSlotLock);
    return 0u;
  }
  UfsSlotWaiter w = { isWrite, false, 0u, nullptr };
  if (gSlotWaitTail) gSlotWaitTail->next = &w;
  else gSlotWaitHead = &w;
  gSlotWaitTail = &w;
  while (!w.granted && !gHost.poisoned && gHost.ready) {
    assert_wait (&w, THREAD_UNINT);
    IOLockUnlock (gSlotLock);
    thread_block (THREAD_CONTINUE_NULL);
    IOLockLock (gSlotLock);
  }
  if (!w.granted) {
    // Unlink waiter on poison/failure.
    UfsSlotWaiter **pp = &gSlotWaitHead;
    UfsSlotWaiter *prev = nullptr;
    while (*pp) {
      if (*pp == &w) {
        *pp = w.next;
        if (gSlotWaitTail == &w) gSlotWaitTail = prev;
        break;
      }
      prev = *pp;
      pp = &(*pp)->next;
    }
  }
  IOLockUnlock (gSlotLock);
  return w.granted ? w.slot : 0u;
}

static void enumaUfsWakeWaitersLocked (void) {
  // Wake FIFO waiters whose acquire succeeds under write fairness cap.
  UfsSlotWaiter **pp = &gSlotWaitHead;
  UfsSlotWaiter *prev = nullptr;
  while (*pp) {
    UfsSlotWaiter *cur = *pp;
    const uint32_t ns = enuma_ufs_slot_try_take (&gSlotPool, cur->isWrite);
    if (ns == 0u) {
      prev = cur;
      pp = &cur->next;
      continue;
    }
    const uint32_t pk = gSlotPool.peak_busy;
    if (pk > __atomic_load_n (&native_ufs_peak_busy, __ATOMIC_RELAXED)) {
      __atomic_store_n (&native_ufs_peak_busy, pk, __ATOMIC_RELAXED);
    }
    *pp = cur->next;
    if (gSlotWaitTail == cur) gSlotWaitTail = prev;
    cur->slot = ns;
    cur->granted = true;
    thread_wakeup (cur);
  }
}

static void enumaUfsSlotGive (uint32_t slot, bool isWrite, bool quarantine) {
  if (!gSlotLock || slot == 0u) return;
  IOLockLock (gSlotLock);
  if (quarantine) (void)enuma_ufs_slot_quarantine (&gSlotPool, slot, isWrite);
  else (void)enuma_ufs_slot_free (&gSlotPool, slot, isWrite);
  enumaUfsWakeWaitersLocked ();
  IOLockUnlock (gSlotLock);
}

static uint32_t enumaUfsBusySlots (void) {
  const uint32_t m = __atomic_load_n (&gUfsOutstanding, __ATOMIC_RELAXED);
  return static_cast<uint32_t> (__builtin_popcount (m));
}

static IOReturn enumaUfsSlotPrepareUtrd (uint32_t slot, uint8_t lun, uint32_t dir, uint8_t opcode,
                                         uint64_t lba, uint32_t blocks, void *buf, bool fua) {
  if (slot == 0u || slot >= gUfsTotalSlots) return kIOReturnBadArgument;
  if (gHost.poisoned || !gHost.ready) return kIOReturnNotReady;
  const bool isWrite = (dir == ENUMA_UFS_DIR_WRITE);
  const bool hasData = (dir != ENUMA_UFS_DIR_NONE && blocks > 0u);
  const uint32_t dataBytes = hasData ? (blocks * 4096U) : 0u;

  uint8_t *ucd = gUfsWcVirt + (slot + 1u) * ENUMA_UFS_UCD_STRIDE;
  const uint64_t ucdPhys = gUfsWcPhys + (slot + 1u) * ENUMA_UFS_UCD_STRIDE;
  uint32_t prds = 0u;
  if (hasData) {
    if (!buf || dataBytes > ENUMA_UFS_XFER_MAX_BYTES || lba > 0xffffffffULL - (blocks - 1u)) {
      return kIOReturnBadArgument;
    }
    const struct enuma_ufs_dma_limits lim = { 0x80000000ULL, 0x400000000ULL, gUfsDmaLimit };
    volatile uint32_t *prdtWords = reinterpret_cast<volatile uint32_t *> (ucd + ENUMA_UFS_PRDT_OFFSET);
    prds = enuma_ufs_build_prdt (reinterpret_cast<uint64_t> (buf), dataBytes, &lim,
                                 enumaUfsVtophysCb, nullptr, prdtWords);
    if (prds == 0u) return kIOReturnNotAligned;
  }

  volatile uint32_t *u32 = reinterpret_cast<volatile uint32_t *> (ucd);
  for (unsigned w = 0; w < 16u; ++w) u32[w] = 0u;
  volatile uint32_t *r32 = reinterpret_cast<volatile uint32_t *> (ucd + ENUMA_UFS_RSP_OFFSET);
  for (unsigned w = 0; w < 16u; ++w) r32[w] = 0u;

  ucd[0] = 0x01; // COMMAND UPIU
  ucd[1] = (dir == ENUMA_UFS_DIR_WRITE) ? 0x20 : (dir == ENUMA_UFS_DIR_READ) ? 0x40 : 0x00;
  ucd[2] = lun;
  ucd[3] = static_cast<uint8_t> (slot);
  putBe32 (ucd + 12, dataBytes);
  ucd[16] = opcode;
  if (opcode == 0x2A && fua) ucd[17] = 0x08; // WRITE(10) FUA bit
  if (opcode == 0x28 || opcode == 0x2A || opcode == 0x35) {
    ucd[18] = static_cast<uint8_t> (lba >> 24);
    ucd[19] = static_cast<uint8_t> (lba >> 16);
    ucd[20] = static_cast<uint8_t> (lba >> 8);
    ucd[21] = static_cast<uint8_t> (lba);
    ucd[23] = static_cast<uint8_t> (blocks >> 8);
    ucd[24] = static_cast<uint8_t> (blocks);
  }

  const bool irqMode = __atomic_load_n (&gUfsIrqMode, __ATOMIC_ACQUIRE);
  const bool iaMode = __atomic_load_n (&gUfsIaEnabled, __ATOMIC_RELAXED);
  const bool wantIrq = irqMode && (!iaMode || enuma_ufs_utrd_want_irq (enumaUfsBusySlots () + 1u, fua || opcode == 0x35u));
  volatile uint32_t *utrd = reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + slot * 32u);
  utrd[0] = 0x10000000U | (dir << 25) | (wantIrq ? (1u << 24) : 0u);
  utrd[1] = 0u;
  utrd[2] = 0x0fU;
  utrd[3] = 0u;
  utrd[4] = static_cast<uint32_t> (ucdPhys);
  utrd[5] = static_cast<uint32_t> (ucdPhys >> 32);
  utrd[6] = (512U >> 2) | ((ENUMA_UFS_RSP_OFFSET >> 2) << 16);
  utrd[7] = prds | ((ENUMA_UFS_PRDT_OFFSET >> 2) << 16);

  if (hasData) {
    if (isWrite) enumaUfsCacheCleanRange (buf, dataBytes);
    else cacheCivac (buf, dataBytes);
  }
  __asm__ volatile ("dsb sy" ::: "memory");
  return kIOReturnSuccess;
}

static IOReturn enumaUfsSlotIssue (uint32_t slot, uint8_t lun, uint32_t dir, uint8_t opcode,
                                   uint64_t lba, uint32_t blocks, void *buf, bool fua,
                                   uint64_t *outDeadline) {
  const IOReturn prc = enumaUfsSlotPrepareUtrd (slot, lun, dir, opcode, lba, blocks, buf, fua);
  if (prc != kIOReturnSuccess) return prc;
  const uint32_t bit = (1u << slot);
  clock_interval_to_deadline (2000000, kMicrosecondScale, outDeadline);
  __atomic_or_fetch (&gUfsOutstanding, bit, __ATOMIC_RELEASE);
  write32 (gHost.hc, 0x58, bit);
  __asm__ volatile ("dsb sy" ::: "memory");
  return kIOReturnSuccess;
}

static bool enumaUfsAsyncReady (void) {
  return __atomic_load_n (&native_ufs_async_enabled, __ATOMIC_ACQUIRE) != 0u &&
         __atomic_load_n (&gUfsPoolActive, __ATOMIC_ACQUIRE) &&
         __atomic_load_n (&gUfsIrqMode, __ATOMIC_ACQUIRE) &&
         __atomic_load_n (&gUfsAsyncWorkerReady, __ATOMIC_ACQUIRE) &&
         gHost.ready && !gHost.poisoned;
}

/* True non-blocking async slot submit: prepares UTRD, publishes tracker state, rings doorbell, returns immediately. */
static IOReturn enumaUfsSlotIssueAsync (uint32_t slot, uint8_t lun, uint32_t dir, uint8_t opcode,
                                        uint64_t lba, uint32_t blocks, void *buf, bool fua,
                                        void *reqCtx, enuma_ufs_async_complete_fn completeFn) {
  if (!completeFn || !gSlotLock) return kIOReturnBadArgument;
  const IOReturn prc = enumaUfsSlotPrepareUtrd (slot, lun, dir, opcode, lba, blocks, buf, fua);
  if (prc != kIOReturnSuccess) return prc;

  uint64_t deadline = 0u;
  clock_interval_to_deadline (2000000, kMicrosecondScale, &deadline);
  const bool isWrite = (dir == ENUMA_UFS_DIR_WRITE);
  const uint32_t dataBytes = (dir != ENUMA_UFS_DIR_NONE && blocks > 0u) ? (blocks * 4096U) : 0u;

  const uint32_t bit = (1u << slot);
  IOLockLock (gSlotLock);
  if ((read32 (gHost.hc, 0x58) & bit) != 0u) {
    IOLockUnlock (gSlotLock);
    return kIOReturnBusy;
  }
  const bool ok = enuma_ufs_async_submit (&gAsyncTracker, slot, lun, static_cast<uint8_t> (dir),
                                          opcode, isWrite, fua, lba, blocks, dataBytes,
                                          deadline, buf, reqCtx, completeFn);
  const uint32_t pk = gAsyncTracker.async_peak_inflight;
  IOLockUnlock (gSlotLock);
  if (!ok) return kIOReturnBusy;

  __atomic_and_fetch (&gAsyncReadyMask, ~bit, __ATOMIC_ACQ_REL);
  const uint32_t prevSub = __atomic_fetch_or (&gAsyncSubmittedMask, bit, __ATOMIC_ACQ_REL);
  __atomic_or_fetch (&gUfsOutstanding, bit, __ATOMIC_RELEASE);
  write32 (gHost.hc, 0x58, bit);
  __asm__ volatile ("dsb sy" ::: "memory");
  if (enuma_ufs_async_need_wake (prevSub)) {
    thread_wakeup (const_cast<uint32_t *> (&gAsyncReadyMask));
  }

  if (pk > __atomic_load_n (&native_ufs_async_peak, __ATOMIC_RELAXED)) {
    __atomic_store_n (&native_ufs_async_peak, pk, __ATOMIC_RELAXED);
  }
  return kIOReturnSuccess;
}

static void enumaUfsAsyncCompleteOne (uint32_t slot, bool timedOut, bool hostPoisoned) {
  const uint32_t bit = (1u << slot);
  if (!timedOut && !hostPoisoned) {
    if (!gHost.hc || (read32 (gHost.hc, 0x58) & bit) != 0u) {
      return;
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    const uint32_t ocsPre = *reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + slot * 32u + 8u) & 0xffu;
    if (ocsPre == 0x0fu) {
      return;
    }
  }
  // Slot ownership is exclusive until finish_slot; read tracker snapshot lock-free.
  const struct enuma_ufs_async_slot snap = gAsyncTracker.slots[slot];
  if (snap.state != ENUMA_UFS_ASYNC_SUBMITTED) return;

  IOReturn status = kIOReturnSuccess;
  uint64_t actualBytes = 0u;
  bool quarantine = false;

  if (timedOut || hostPoisoned) {
    status = timedOut ? kIOReturnTimeout : kIOReturnIOError;
    quarantine = true;
  } else {
    if ((read32 (gHost.hc, 0x58) & bit) != 0u) {
      return;
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    const uint32_t ocs = *reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + slot * 32u + 8u) & 0xffu;
    if (ocs == 0x0fu) {
      return;
    }
    const uint8_t *rsp = gUfsWcVirt + (slot + 1u) * ENUMA_UFS_UCD_STRIDE + ENUMA_UFS_RSP_OFFSET;
    struct enuma_ufs_rsp_info ri;
    if (!enuma_ufs_validate_response (ocs, rsp, 512u, ENUMA_UFS_UPIU_CMD_RSP,
                                      snap.lun, static_cast<uint8_t> (slot), &ri)) {
      const bool protoQuarantine = (ocs == 0u && ri.upiu_type != ENUMA_UFS_UPIU_CMD_RSP);
      if (!protoQuarantine && enuma_ufs_scsi_should_retry (ri.scsi_status, snap.retries, kUfsMaxScsiRetries)) {
        // Non-blocking retry on the same slot.
        const IOReturn rrc = enumaUfsSlotPrepareUtrd (slot, snap.lun, snap.dir, snap.opcode,
                                                      snap.lba, snap.blocks, snap.dma_buf, snap.fua != 0u);
        if (rrc == kIOReturnSuccess) {
          uint64_t newDeadline = 0u;
          clock_interval_to_deadline (2000000, kMicrosecondScale, &newDeadline);
          IOLockLock (gSlotLock);
          gAsyncTracker.slots[slot].retries = static_cast<uint8_t> (snap.retries + 1u);
          gAsyncTracker.slots[slot].deadline = newDeadline;
          __atomic_and_fetch (&gAsyncReadyMask, ~bit, __ATOMIC_ACQ_REL);
          __atomic_or_fetch (&gAsyncSubmittedMask, bit, __ATOMIC_RELEASE);
          __atomic_or_fetch (&gUfsOutstanding, bit, __ATOMIC_RELEASE);
          write32 (gHost.hc, 0x58, bit);
          __asm__ volatile ("dsb sy" ::: "memory");
          IOLockUnlock (gSlotLock);
          return;
        }
      }
      quarantine = protoQuarantine;
      status = kIOReturnIOError;
      const uint32_t logged = __atomic_fetch_add (&gUfsAsyncErrLogs, 1u, __ATOMIC_RELAXED);
      if (logged < kUfsMaxAsyncErrLogs) {
        IOLog ("[enuma ufs] async slot=%u err ocs=0x%x type=0x%x scsi=0x%x res=%u sense=%u/%02x/%02x/%02x\n",
               slot, ocs, ri.upiu_type, ri.scsi_status, ri.residual,
               ri.has_sense ? 1u : 0u, ri.sense_key, ri.asc, ri.ascq);
      }
    } else {
      // Strict non-coherent DMA: invalidate only after successful READ; NEVER invalidate after WRITE.
      if (snap.dir == ENUMA_UFS_DIR_READ && snap.data_bytes && snap.dma_buf) {
        cacheInvalidate (snap.dma_buf, snap.data_bytes);
      }
      status = kIOReturnSuccess;
      actualBytes = snap.data_bytes;
    }
  }

  enuma_ufs_async_complete_fn cb = nullptr;
  void *reqCtx = nullptr;
  IOLockLock (gSlotLock);
  __atomic_and_fetch (&gAsyncSubmittedMask, ~bit, __ATOMIC_ACQ_REL);
  __atomic_and_fetch (&gUfsOutstanding, ~bit, __ATOMIC_ACQ_REL);
  const bool finished = enuma_ufs_async_finish_slot (
      &gAsyncTracker, &gSlotPool, slot, status == kIOReturnSuccess, quarantine, &cb, &reqCtx);
  if (finished) enumaUfsWakeWaitersLocked ();
  IOLockUnlock (gSlotLock);

  if (finished) {
    __atomic_add_fetch (&native_ufs_async_ops, 1u, __ATOMIC_RELAXED);
    if (snap.is_write) __atomic_add_fetch (&native_ufs_async_writes, 1u, __ATOMIC_RELAXED);
    else __atomic_add_fetch (&native_ufs_async_reads, 1u, __ATOMIC_RELAXED);
    if (status != kIOReturnSuccess) {
      __atomic_add_fetch (&native_ufs_async_errors, 1u, __ATOMIC_RELAXED);
    }
    if (cb) {
      cb (reqCtx, slot, static_cast<int> (status), actualBytes, quarantine);
    }
  }
}

static void enumaUfsAsyncWorkerThread (void *, wait_result_t) {
  bool checkTimeouts = false;
  uint64_t scanIntervalTicks = 0u;
  nanoseconds_to_absolutetime (200ULL * NSEC_PER_MSEC, &scanIntervalTicks);
  uint64_t lastTimeoutScan = mach_absolute_time ();
  for (;;) {
    uint32_t ready = __atomic_exchange_n (&gAsyncReadyMask, 0u, __ATOMIC_ACQ_REL);
    while (ready) {
      const uint32_t s = static_cast<uint32_t> (__builtin_ctz (ready));
      ready &= ~(1u << s);
      enumaUfsAsyncCompleteOne (s, false, gHost.poisoned);
    }

    const uint64_t nowScan = mach_absolute_time ();
    if (checkTimeouts || gHost.poisoned || (nowScan - lastTimeoutScan >= scanIntervalTicks)) {
      checkTimeouts = false;
      lastTimeoutScan = nowScan;
      uint32_t sub = __atomic_load_n (&gAsyncSubmittedMask, __ATOMIC_ACQUIRE);
      if (sub) {
        if (gHost.poisoned) {
          enumaUfsWakeAllSlotWaiters ();
          __atomic_and_fetch (&gUfsOutstanding, ~sub, __ATOMIC_ACQ_REL);
          while (sub) {
            const uint32_t s = static_cast<uint32_t> (__builtin_ctz (sub));
            sub &= ~(1u << s);
            enumaUfsAsyncCompleteOne (s, false, true);
          }
          continue;
        }
        const uint64_t now = mach_absolute_time ();
        const uint32_t dbr = gHost.hc ? read32 (gHost.hc, 0x58) : 0xffffffffu;
        uint32_t scan = sub;
        bool progressed = false;
        while (scan) {
          const uint32_t s = static_cast<uint32_t> (__builtin_ctz (scan));
          const uint32_t bit = (1u << s);
          scan &= ~bit;
          if ((dbr & bit) == 0u && gUfsWcVirt) {
            __asm__ volatile ("dsb sy" ::: "memory");
            const uint32_t ocsPre = *reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + s * 32u + 8u) & 0xffu;
            if (ocsPre != 0x0fu) {
              enumaUfsAsyncCompleteOne (s, false, false);
              progressed = true;
              continue;
            }
          }
          IOLockLock (gSlotLock);
          const uint64_t dl = (gAsyncTracker.slots[s].state == ENUMA_UFS_ASYNC_SUBMITTED)
                                  ? gAsyncTracker.slots[s].deadline
                                  : 0u;
          IOLockUnlock (gSlotLock);
          if (dl && now >= dl) {
            if (gHost.hc) {
              write32 (gHost.hc, 0x24, 0u);
              write32 (gHost.hc, 0x5c, ~bit); // UTRLCLR active-low clear request
              __asm__ volatile ("dsb sy" ::: "memory");
              for (unsigned q = 0u; q < 100u && (read32 (gHost.hc, 0x58) & bit) != 0u; ++q) {
                IODelay (10u);
              }
            }
            gHost.poisoned = true;
            gHost.ready = false;
            __atomic_and_fetch (&gUfsOutstanding, ~bit, __ATOMIC_ACQ_REL);
            enumaUfsWakeAllSlots ();
            enumaUfsWakeAllSlotWaiters ();
            enumaUfsAsyncCompleteOne (s, true, true);
            progressed = true;
          }
        }
        if (progressed) continue;
      } else if (gHost.poisoned) {
        enumaUfsWakeAllSlotWaiters ();
        __atomic_store_n (&gUfsAsyncWorkerReady, false, __ATOMIC_RELEASE);
        return;
      }
    }

    const bool hadSubmitted = (__atomic_load_n (&gAsyncSubmittedMask, __ATOMIC_ACQUIRE) != 0u);
    if (hadSubmitted) {
      assert_wait_timeout (const_cast<uint32_t *> (&gAsyncReadyMask), THREAD_UNINT, 200u, NSEC_PER_MSEC);
    } else {
      assert_wait (const_cast<uint32_t *> (&gAsyncReadyMask), THREAD_UNINT);
      if (__atomic_load_n (&gAsyncSubmittedMask, __ATOMIC_ACQUIRE) != 0u) {
        clear_wait (current_thread (), THREAD_AWAKENED);
        if (__atomic_load_n (&gAsyncReadyMask, __ATOMIC_ACQUIRE) != 0u || gHost.poisoned) {
          continue;
        }
        assert_wait_timeout (const_cast<uint32_t *> (&gAsyncReadyMask), THREAD_UNINT, 200u, NSEC_PER_MSEC);
      }
    }
    if (__atomic_load_n (&gAsyncReadyMask, __ATOMIC_ACQUIRE) != 0u || gHost.poisoned) {
      clear_wait (current_thread (), THREAD_AWAKENED);
    } else {
      const wait_result_t wr = thread_block (THREAD_CONTINUE_NULL);
      if (wr == THREAD_TIMED_OUT) checkTimeouts = true;
    }
  }
}

static IOReturn enumaUfsSlotAwait (uint32_t slot, uint8_t lun, uint32_t dir,
                                   uint32_t dataBytes, void *buf, uint64_t deadline,
                                   uint8_t *outScsi, bool *outQuarantine) {
  const uint32_t bit = (1u << slot);
  if (outScsi) *outScsi = 0u;
  if (outQuarantine) *outQuarantine = false;

  uint64_t baseTicks = 0u;
  nanoseconds_to_absolutetime (static_cast<uint64_t> (__atomic_load_n (&gUfsSpinUs, __ATOMIC_RELAXED)) * NSEC_PER_USEC, &baseTicks);
  const uint64_t t0 = mach_absolute_time ();
  const bool irqMode = __atomic_load_n (&gUfsIrqMode, __ATOMIC_ACQUIRE);

  for (;;) {
    if (gHost.poisoned) {
      __atomic_and_fetch (&gUfsOutstanding, ~bit, __ATOMIC_RELEASE);
      if (outQuarantine) *outQuarantine = true;
      return kIOReturnIOError;
    }
    if (!irqMode && (read32 (gHost.hc, 0x20) & ENUMA_UFS_FATAL_IS_MASK)) {
      gHost.poisoned = true;
      gHost.ready = false;
      __atomic_and_fetch (&gUfsOutstanding, ~bit, __ATOMIC_RELEASE);
      if (outQuarantine) *outQuarantine = true;
      return kIOReturnIOError;
    }
    if ((read32 (gHost.hc, 0x58) & bit) == 0u) {
      __asm__ volatile ("dsb sy" ::: "memory");
      const uint32_t ocsPre = *reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + slot * 32u + 8u) & 0xffu;
      if (ocsPre != 0x0fu) break;
    }
    const uint64_t now = mach_absolute_time ();
    if (now >= deadline) {
      write32 (gHost.hc, 0x24, 0u);
      write32 (gHost.hc, 0x5c, ~bit); // UTRLCLR active-low clear request
      __asm__ volatile ("dsb sy" ::: "memory");
      for (unsigned q = 0u; q < 100u && (read32 (gHost.hc, 0x58) & bit) != 0u; ++q) {
        IODelay (10u);
      }
      gHost.poisoned = true;
      gHost.ready = false;
      __atomic_and_fetch (&gUfsOutstanding, ~bit, __ATOMIC_RELEASE);
      if (outQuarantine) *outQuarantine = true;
      enumaUfsWakeAllSlots ();
      enumaUfsWakeAllSlotWaiters ();
      return kIOReturnTimeout;
    }
    const uint32_t syncBusy = enuma_ufs_sync_busy_count (
        __atomic_load_n (&gUfsOutstanding, __ATOMIC_ACQUIRE),
        __atomic_load_n (&gAsyncSubmittedMask, __ATOMIC_ACQUIRE));
    const uint64_t effSpin = enuma_ufs_adaptive_spin_ticks (baseTicks, syncBusy);
    const enum enuma_ufs_wait_step step = enuma_ufs_wait_decide (
        ENUMA_UFS_WAIT_MODE_PACED, irqMode, true, false, now - t0, effSpin);
    if (step == ENUMA_UFS_WAIT_SLEEP) {
      __atomic_or_fetch (&gSyncWaitMask, bit, __ATOMIC_RELEASE);
      const uint32_t seen = __atomic_load_n (&gUfsSlotGen[slot], __ATOMIC_ACQUIRE);
      assert_wait_timeout (const_cast<uint32_t *> (&gUfsSlotGen[slot]),
                           THREAD_UNINT, 1000u, NSEC_PER_USEC);
      if (__atomic_load_n (&gUfsSlotGen[slot], __ATOMIC_ACQUIRE) != seen ||
          (read32 (gHost.hc, 0x58) & bit) == 0u ||
          gHost.poisoned) {
        clear_wait (current_thread (), THREAD_AWAKENED);
      } else {
        __atomic_add_fetch (&native_ufs_sleep_count, 1u, __ATOMIC_RELAXED);
        thread_block (THREAD_CONTINUE_NULL);
      }
      __atomic_and_fetch (&gSyncWaitMask, ~bit, __ATOMIC_RELEASE);
    } else if (step == ENUMA_UFS_WAIT_SPIN) {
      __asm__ volatile ("yield" ::: "memory");
    } else {
      __asm__ volatile ("yield" ::: "memory");
    }
  }

  __atomic_and_fetch (&gUfsOutstanding, ~bit, __ATOMIC_RELEASE);
  __asm__ volatile ("dsb sy" ::: "memory");
  const uint32_t ocs = *reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + slot * 32u + 8u) & 0xffu;
  const uint8_t *rsp = gUfsWcVirt + (slot + 1u) * ENUMA_UFS_UCD_STRIDE + ENUMA_UFS_RSP_OFFSET;
  struct enuma_ufs_rsp_info ri;
  if (!enuma_ufs_validate_response (ocs, rsp, 512u, ENUMA_UFS_UPIU_CMD_RSP,
                                    lun, static_cast<uint8_t> (slot), &ri)) {
    if (outScsi) *outScsi = ri.scsi_status;
    if (ocs == 0u && ri.upiu_type != ENUMA_UFS_UPIU_CMD_RSP) {
      if (outQuarantine) *outQuarantine = true;
    }
    const uint32_t logged = __atomic_fetch_add (&gUfsAsyncErrLogs, 1u, __ATOMIC_RELAXED);
    if (logged < kUfsMaxAsyncErrLogs) {
      IOLog ("[enuma ufs] slot=%u err ocs=0x%x type=0x%x scsi=0x%x res=%u sense=%u/%02x/%02x/%02x\n",
             slot, ocs, ri.upiu_type, ri.scsi_status, ri.residual,
             ri.has_sense ? 1u : 0u, ri.sense_key, ri.asc, ri.ascq);
    }
    return kIOReturnIOError;
  }
  // Strict non-coherent DMA: invalidate only after successful READ; NEVER invalidate after WRITE.
  if (dir == ENUMA_UFS_DIR_READ && dataBytes && buf) {
    cacheInvalidate (buf, dataBytes);
  }
  return kIOReturnSuccess;
}

static bool enumaUfsBounceTransfer (StoreWindow window, uint64_t rel, uint32_t blocks,
                                    void *dst, const void *src, bool fua) {
  __atomic_add_fetch (&native_ufs_bounce_ops, 1u, __ATOMIC_RELAXED);
  return windowTransfer (window, rel, blocks, dst, src, fua);
}

static bool enumaUfsExecIo (uint64_t rel, uint32_t blocks, void *dst, const void *src, bool fua) {
  if ((!dst && !src) || !blocks) return false;
  if (!enumaUfsEnsureConcurrent ()) {
    return enumaUfsBounceTransfer (StoreWindow::Data, rel, blocks, dst, src, fua);
  }
  const bool isWrite = (src != nullptr);
  const uint32_t dir = isWrite ? ENUMA_UFS_DIR_WRITE : ENUMA_UFS_DIR_READ;
  const uint8_t opcode = isWrite ? 0x2Au : 0x28u;
  const uint32_t maxChunk = ENUMA_UFS_XFER_MAX_BYTES / 4096U;
  const uint64_t epoch0 = __atomic_load_n (&gStoreEpoch, __ATOMIC_ACQUIRE);

  uint8_t *curDst = static_cast<uint8_t *> (dst);
  const uint8_t *curSrc = static_cast<const uint8_t *> (src);
  while (blocks) {
    if (epoch0 != __atomic_load_n (&gStoreEpoch, __ATOMIC_ACQUIRE) ||
        !gStoreGeometry.valid || !gStoreGeometry.ownerVerified ||
        (isWrite && (!gStoreGeometry.storeBound || !gStoreOpen)) ||
        rel >= gStoreRegionBlocks) {
      return false;
    }
    uint32_t chunk = (blocks > maxChunk) ? maxChunk : blocks;
    if (chunk > gStoreRegionBlocks - rel) return false;
    const uint64_t lba = gStoreRegionFirst + rel;
    void *buf = isWrite ? const_cast<uint8_t *> (curSrc) : curDst;

    IOReturn rc = kIOReturnIOError;
    for (uint32_t attempt = 0u; attempt <= kUfsMaxScsiRetries; ++attempt) {
      const uint32_t slot = enumaUfsSlotTake (isWrite, true);
      if (!slot) return false;
      uint64_t deadline = 0u;
      rc = enumaUfsSlotIssue (slot, 0u, dir, opcode, lba, chunk, buf, fua, &deadline);
      if (rc == kIOReturnNotAligned) {
        enumaUfsSlotGive (slot, isWrite, false);
        break;
      }
      if (rc != kIOReturnSuccess) {
        enumaUfsSlotGive (slot, isWrite, false);
        return false;
      }
      uint8_t scsi = 0u;
      bool quarantine = false;
      rc = enumaUfsSlotAwait (slot, 0u, dir, chunk * 4096U, buf, deadline, &scsi, &quarantine);
      enumaUfsSlotGive (slot, isWrite, quarantine);
      if (rc == kIOReturnSuccess) break;
      if (quarantine || !enuma_ufs_scsi_should_retry (scsi, attempt, kUfsMaxScsiRetries)) {
        return false;
      }
      const uint32_t shift = (attempt < 4u) ? attempt : 4u;
      IODelay (50u << shift);
    }
    if (rc == kIOReturnNotAligned) {
      if (!enumaUfsBounceTransfer (StoreWindow::Data, rel, chunk,
                                   isWrite ? nullptr : curDst,
                                   isWrite ? curSrc : nullptr, fua)) {
        return false;
      }
    } else if (rc == kIOReturnSuccess) {
      __atomic_add_fetch (&native_ufs_zc_ops, 1u, __ATOMIC_RELAXED);
      if (isWrite) __atomic_add_fetch (&native_ufs_write_zc_ops, 1u, __ATOMIC_RELAXED);
    } else {
      return false;
    }
    rel += chunk;
    if (isWrite) curSrc += chunk * 4096ULL;
    else curDst += chunk * 4096ULL;
    blocks -= chunk;
  }
  return true;
}

static bool enumaUfsExecSync (void) {
  if (!enumaUfsEnsureConcurrent ()) {
    StoreTransportGuard guard (publishedStoreLock ());
    return guard && gStoreGeometry.valid && gStoreGeometry.ownerVerified &&
           storeWriteAllowedLocked () && hostSyncCacheLocked () == kIOReturnSuccess;
  }
  if (!gStoreGeometry.valid || !gStoreGeometry.ownerVerified ||
      !gStoreGeometry.storeBound || !gStoreOpen) {
    return false;
  }
  for (uint32_t attempt = 0u; attempt <= kUfsMaxScsiRetries; ++attempt) {
    const uint32_t slot = enumaUfsSlotTake (true, true);
    if (!slot) return false;
    uint64_t deadline = 0u;
    IOReturn rc = enumaUfsSlotIssue (slot, 0u, ENUMA_UFS_DIR_NONE, 0x35u, 0u, 0u, nullptr, false, &deadline);
    if (rc != kIOReturnSuccess) {
      enumaUfsSlotGive (slot, true, false);
      return false;
    }
    uint8_t scsi = 0u;
    bool quarantine = false;
    rc = enumaUfsSlotAwait (slot, 0u, ENUMA_UFS_DIR_NONE, 0u, nullptr, deadline, &scsi, &quarantine);
    enumaUfsSlotGive (slot, true, quarantine);
    if (rc == kIOReturnSuccess) return true;
    if (quarantine || !enuma_ufs_scsi_should_retry (scsi, attempt, kUfsMaxScsiRetries)) return false;
    IODelay (50u << ((attempt < 4u) ? attempt : 4u));
  }
  return false;
}

extern "C" int native_ufs_store_readv (const NativeUfsStoreRun *runs, uint32_t count)
{
  if (!gStoreRegionBlocks || !runs || !count || count > 31) return 0;
  if (!__atomic_load_n (&native_ufs_readv_enabled, __ATOMIC_ACQUIRE) || count == 1 ||
      !enumaUfsEnsureConcurrent ()) {
    for (uint32_t i = 0; i < count; ++i) {
      if (!enumaUfsExecIo (runs[i].rel, runs[i].blocks, runs[i].dst, nullptr, false)) return 0;
    }
    return 1;
  }

  const uint32_t maxChunk = ENUMA_UFS_XFER_MAX_BYTES / 4096U;
  uint32_t slots[ENUMA_UFS_MAX_SLOTS] = {};
  uint64_t deadlines[ENUMA_UFS_MAX_SLOTS] = {};
  uint64_t rels[ENUMA_UFS_MAX_SLOTS] = {};
  uint32_t blks[ENUMA_UFS_MAX_SLOTS] = {};
  void *dsts[ENUMA_UFS_MAX_SLOTS] = {};
  bool issued[ENUMA_UFS_MAX_SLOTS] = {};
  bool needFallback[ENUMA_UFS_MAX_SLOTS] = {};
  uint32_t n = 0u;

  for (uint32_t i = 0; i < count; ++i) {
    uint64_t rel = runs[i].rel;
    uint32_t rem = runs[i].blocks;
    uint8_t *dst = static_cast<uint8_t *> (runs[i].dst);
    if (!dst || !rem || rel >= gStoreRegionBlocks || rem > gStoreRegionBlocks - rel) return 0;
    while (rem && n < ENUMA_UFS_MAX_SLOTS - 1u) {
      const uint32_t chunk = (rem > maxChunk) ? maxChunk : rem;
      rels[n] = rel;
      blks[n] = chunk;
      dsts[n] = dst;
      ++n;
      rel += chunk; dst += chunk * 4096ULL; rem -= chunk;
    }
    if (rem) {
      if (!enumaUfsExecIo (rel, rem, dst, nullptr, false)) return 0;
    }
  }

  /* Acquire whole batch under a single gSlotLock; guarantee slot 0-th forward progress. */
  uint32_t gotSlots = 0u;
  if (n > 0u && gSlotLock) {
    IOLockLock (gSlotLock);
    gotSlots = enuma_ufs_slot_try_take_batch (&gSlotPool, n, slots);
    IOLockUnlock (gSlotLock);
  }
  if (n > 0u && gotSlots == 0u) {
    slots[0] = enumaUfsSlotTake (false, true);
    if (slots[0]) gotSlots = 1u;
  }

  uint32_t batchMask = 0u;
  uint64_t batchDeadline = 0u;
  clock_interval_to_deadline (2000000, kMicrosecondScale, &batchDeadline);
  for (uint32_t i = 0u; i < n; ++i) {
    if (!slots[i]) { needFallback[i] = true; continue; }
    if (enumaUfsSlotPrepareUtrd (slots[i], 0u, ENUMA_UFS_DIR_READ, 0x28u,
                                 gStoreRegionFirst + rels[i], blks[i], dsts[i], false) == kIOReturnSuccess) {
      issued[i] = true;
      deadlines[i] = batchDeadline;
      batchMask |= (1u << slots[i]);
    } else {
      needFallback[i] = true;
    }
  }
  if (batchMask) {
    __atomic_or_fetch (&gUfsOutstanding, batchMask, __ATOMIC_RELEASE);
    write32 (gHost.hc, 0x58, batchMask);
    __asm__ volatile ("dsb sy" ::: "memory");
  }

  /* Out-of-order completion drain: invalidate completed buffers while remaining slots DMA. */
  uint32_t remaining = 0u;
  uint32_t inflight = 0u;
  for (uint32_t i = 0u; i < n; ++i) {
    if (issued[i]) { ++remaining; ++inflight; }
  }
  bool allOk = true;
  bool quarantined[ENUMA_UFS_MAX_SLOTS] = {};
  uint64_t baseTicks = 0u;
  nanoseconds_to_absolutetime (static_cast<uint64_t> (__atomic_load_n (&gUfsSpinUs, __ATOMIC_RELAXED)) * NSEC_PER_USEC, &baseTicks);
  const uint64_t t0 = mach_absolute_time ();
  const bool irqMode = __atomic_load_n (&gUfsIrqMode, __ATOMIC_ACQUIRE);

  while (remaining > 0u) {
    uint32_t progressed = 0u;
    const uint32_t dbr = gHost.hc ? read32 (gHost.hc, 0x58) : 0xffffffffu;
    for (uint32_t i = 0u; i < n; ++i) {
      if (!issued[i]) continue;
      const uint32_t s = slots[i];
      const uint32_t bit = (1u << s);
      if (gHost.poisoned) {
        __atomic_and_fetch (&gUfsOutstanding, ~bit, __ATOMIC_RELEASE);
        issued[i] = false; quarantined[i] = true; allOk = false; --remaining; ++progressed;
        continue;
      }
      if ((dbr & bit) != 0u) continue;
      __asm__ volatile ("dsb sy" ::: "memory");
      const uint32_t ocs = *reinterpret_cast<volatile uint32_t *> (gUfsWcVirt + s * 32u + 8u) & 0xffu;
      if (ocs == 0x0fu) continue;
      __atomic_and_fetch (&gUfsOutstanding, ~bit, __ATOMIC_RELEASE);
      issued[i] = false; --remaining; ++progressed;
      const uint8_t *rsp = gUfsWcVirt + (s + 1u) * ENUMA_UFS_UCD_STRIDE + ENUMA_UFS_RSP_OFFSET;
      struct enuma_ufs_rsp_info ri;
      if (!enuma_ufs_validate_response (ocs, rsp, 512u, ENUMA_UFS_UPIU_CMD_RSP,
                                        0u, static_cast<uint8_t> (s), &ri)) {
        if (ocs == 0u && ri.upiu_type != ENUMA_UFS_UPIU_CMD_RSP) {
          quarantined[i] = true; allOk = false;
        } else {
          needFallback[i] = true;
        }
      } else if (blks[i] && dsts[i]) {
        cacheInvalidate (dsts[i], blks[i] * 4096U);
      }
    }
    if (remaining == 0u || progressed > 0u) continue;
    const uint64_t now = mach_absolute_time ();
    if (now >= batchDeadline) {
      gHost.poisoned = true; gHost.ready = false; allOk = false;
      for (uint32_t i = 0u; i < n; ++i) {
        if (issued[i]) {
          __atomic_and_fetch (&gUfsOutstanding, ~(1u << slots[i]), __ATOMIC_RELEASE);
          issued[i] = false; quarantined[i] = true; --remaining;
        }
      }
      enumaUfsWakeAllSlots ();
      break;
    }
    const uint32_t syncBusy = enuma_ufs_sync_busy_count (
        __atomic_load_n (&gUfsOutstanding, __ATOMIC_ACQUIRE),
        __atomic_load_n (&gAsyncSubmittedMask, __ATOMIC_ACQUIRE));
    const uint64_t effSpin = enuma_ufs_adaptive_spin_ticks (baseTicks, syncBusy);
    const enum enuma_ufs_wait_step step = enuma_ufs_wait_decide (
        ENUMA_UFS_WAIT_MODE_PACED, irqMode, true, false, now - t0, effSpin);
    if (step == ENUMA_UFS_WAIT_SLEEP) {
      uint32_t wmask = 0u;
      uint32_t firstS = 0u;
      for (uint32_t i = 0u; i < n; ++i) {
        if (issued[i]) { wmask |= (1u << slots[i]); if (!firstS) firstS = slots[i]; }
      }
      __atomic_or_fetch (&gSyncWaitMask, wmask, __ATOMIC_RELEASE);
      const uint32_t seen = __atomic_load_n (&gUfsSlotGen[firstS], __ATOMIC_ACQUIRE);
      assert_wait_timeout (const_cast<uint32_t *> (&gUfsSlotGen[firstS]),
                           THREAD_UNINT, 1000u, NSEC_PER_USEC);
      if (__atomic_load_n (&gUfsSlotGen[firstS], __ATOMIC_ACQUIRE) != seen ||
          (read32 (gHost.hc, 0x58) & wmask) != wmask || gHost.poisoned) {
        clear_wait (current_thread (), THREAD_AWAKENED);
      } else {
        __atomic_add_fetch (&native_ufs_sleep_count, 1u, __ATOMIC_RELAXED);
        thread_block (THREAD_CONTINUE_NULL);
      }
      __atomic_and_fetch (&gSyncWaitMask, ~wmask, __ATOMIC_RELEASE);
    } else {
      __asm__ volatile ("yield" ::: "memory");
    }
  }

  /* Release all acquired slots under a single lock acquisition. */
  if (gSlotLock) {
    IOLockLock (gSlotLock);
    for (uint32_t i = 0u; i < n; ++i) {
      if (!slots[i]) continue;
      if (quarantined[i]) (void)enuma_ufs_slot_quarantine (&gSlotPool, slots[i], false);
      else (void)enuma_ufs_slot_free (&gSlotPool, slots[i], false);
    }
    IOLockUnlock (gSlotLock);
    enumaUfsSlotGive (0u, false, false);
  }
  if (inflight) {
    __atomic_add_fetch (&native_ufs_readv_batches, 1u, __ATOMIC_RELAXED);
    __atomic_add_fetch (&native_ufs_readv_ops, inflight, __ATOMIC_RELAXED);
    __atomic_add_fetch (&native_ufs_zc_ops, inflight, __ATOMIC_RELAXED);
    uint32_t prevPk = __atomic_load_n (&native_ufs_peak_batch, __ATOMIC_RELAXED);
    if (inflight > prevPk) __atomic_store_n (&native_ufs_peak_batch, inflight, __ATOMIC_RELAXED);
  }
  if (!allOk) return 0;
  for (uint32_t i = 0u; i < n; ++i) {
    if (needFallback[i] && !enumaUfsExecIo (rels[i], blks[i], dsts[i], nullptr, false)) return 0;
  }
  return 1;
}

extern "C" int native_ufs_store_writev (const NativeUfsStoreRun *runs, uint32_t count)
{
  if (!gStoreRegionBlocks || !runs || !count || count > 31) return 0;
  // No StoreTransportGuard here: eliminates self-deadlock on bounce fallback.
  for (uint32_t i = 0; i < count; ++i) {
    if (!enumaUfsExecIo (runs[i].rel, runs[i].blocks, nullptr, runs[i].dst, true)) return 0;
    __atomic_add_fetch (&native_ufs_writev_ops, 1u, __ATOMIC_RELAXED);
  }
  return 1;
}

typedef void (*native_ufs_async_cb_t) (void *ctx, int ok, uint32_t bytes, int quarantined);
struct UfsStoreAsyncReq {
  native_ufs_async_cb_t cb;
  void *ctx;
  bool isWrite;
};

static void enumaUfsStoreAsyncComplete (void *ctx, uint32_t, int status,
                                        uint64_t actualBytes, bool quarantine) {
  UfsStoreAsyncReq *req = static_cast<UfsStoreAsyncReq *> (ctx);
  if (!req) return;
  const native_ufs_async_cb_t cb = req->cb;
  void *userCtx = req->ctx;
  const bool isWrite = req->isWrite;
  IOFree (req, sizeof (*req));
  if (status == kIOReturnSuccess) {
    __atomic_add_fetch (&native_ufs_zc_ops, 1u, __ATOMIC_RELAXED);
    if (isWrite) __atomic_add_fetch (&native_ufs_write_zc_ops, 1u, __ATOMIC_RELAXED);
  }
  if (cb) {
    cb (userCtx, status == kIOReturnSuccess ? 1 : 0, static_cast<uint32_t> (actualBytes),
        quarantine ? 1 : 0);
  }
}

/* True non-blocking async Data-store read/write submit. Returns 1 if submitted (cb will fire asynchronously), 0 to fall back. */
extern "C" int native_ufs_store_async_rw (uint64_t rel, uint32_t blocks, void *buf,
                                          int isWrite, int fua,
                                          native_ufs_async_cb_t cb, void *ctx)
{
  if (!buf || !blocks || !cb) return 0;
  if (!enumaUfsEnsureConcurrent () || !enumaUfsAsyncReady ()) return 0;
  const uint32_t maxChunk = ENUMA_UFS_XFER_MAX_BYTES / 4096U;
  if (blocks > maxChunk) return 0;
  if (!gStoreGeometry.valid || !gStoreGeometry.ownerVerified ||
      (isWrite && (!gStoreGeometry.storeBound || !gStoreOpen)) ||
      rel >= gStoreRegionBlocks || blocks > gStoreRegionBlocks - rel) {
    return 0;
  }
  const uint32_t slot = enumaUfsSlotTake (isWrite != 0, false);
  if (!slot) return 0;
  UfsStoreAsyncReq *req = static_cast<UfsStoreAsyncReq *> (IOMalloc (sizeof (*req)));
  if (!req) {
    enumaUfsSlotGive (slot, isWrite != 0, false);
    return 0;
  }
  req->cb = cb;
  req->ctx = ctx;
  req->isWrite = (isWrite != 0);
  const uint32_t dir = isWrite ? ENUMA_UFS_DIR_WRITE : ENUMA_UFS_DIR_READ;
  const uint8_t opcode = isWrite ? 0x2Au : 0x28u;
  const IOReturn rc = enumaUfsSlotIssueAsync (slot, 0u, dir, opcode,
                                              gStoreRegionFirst + rel, blocks, buf,
                                              fua != 0, req, enumaUfsStoreAsyncComplete);
  if (rc != kIOReturnSuccess) {
    IOFree (req, sizeof (*req));
    enumaUfsSlotGive (slot, isWrite != 0, false);
    return 0;
  }
  return 1;
}

/* Strictly read-only UFS benchmark via READ(10) inside [0, min(gStoreRegionBlocks, 65536)). */
extern "C" int enuma_ufs_bench_run (struct enuma_ufs_bench_result *out)
{
  if (!out) return 0;
  bzero (out, sizeof (*out));
  if (!gHost.ready || gHost.poisoned || !gStoreRegionBlocks || gStoreRegionBlocks < 2048u) return 0;
  const uint64_t span = (gStoreRegionBlocks < 65536u) ? gStoreRegionBlocks : 65536u;
  constexpr uint32_t kBufBytes = 16u * 65536u; // 1 MiB page-aligned
  uint8_t *buf = static_cast<uint8_t *> (IOMallocAligned (kBufBytes, 4096u));
  if (!buf) return 0;

  uint64_t tStart = mach_absolute_time (), t0 = 0u, t1 = 0u, ns = 0u;
  bool ok = true;

  // 1) Seq 64 KiB QD=1 (16 MiB)
  t0 = mach_absolute_time ();
  for (uint32_t i = 0; i < 256u && ok; ++i) {
    const uint64_t rel = (uint64_t (i) * 16u) % (span - 16u);
    ok = enumaUfsExecIo (rel, 16u, buf, nullptr, false);
  }
  t1 = mach_absolute_time ();
  absolutetime_to_nanoseconds (t1 - t0, &ns);
  if (ok && ns >= 1000ULL) out->seq_mbps_x10 = static_cast<uint32_t> (160000000ULL / (ns / 1000ULL));

  // 2) Seq 64 KiB QD=8 (16 MiB)
  t0 = mach_absolute_time ();
  for (uint32_t b = 0; b < 32u && ok; ++b) {
    NativeUfsStoreRun runs[8];
    for (uint32_t j = 0; j < 8u; ++j) {
      runs[j].rel = (uint64_t (b * 8u + j) * 16u) % (span - 16u);
      runs[j].blocks = 16u;
      runs[j].dst = buf + j * 65536u;
    }
    ok = (native_ufs_store_readv (runs, 8u) != 0);
  }
  t1 = mach_absolute_time ();
  absolutetime_to_nanoseconds (t1 - t0, &ns);
  if (ok && ns >= 1000ULL) out->seq_qd8_mbps_x10 = static_cast<uint32_t> (160000000ULL / (ns / 1000ULL));

  // 3) Rand 4K QD=1 (512 ops)
  uint32_t rng = 0x51a7c3d9u;
  t0 = mach_absolute_time ();
  for (uint32_t i = 0; i < 512u && ok; ++i) {
    rng = rng * 1664525u + 1013904223u;
    ok = enumaUfsExecIo (rng % (span - 1u), 1u, buf, nullptr, false);
  }
  t1 = mach_absolute_time ();
  absolutetime_to_nanoseconds (t1 - t0, &ns);
  if (ok && ns) {
    out->rand4k_qd1_iops = static_cast<uint32_t> ((512ULL * 1000000000ULL) / ns);
    out->rand4k_qd1_avg_us = static_cast<uint32_t> (ns / (512ULL * 1000ULL));
  }

  // 4) Rand 4K QD=16 (1024 ops)
  t0 = mach_absolute_time ();
  for (uint32_t b = 0; b < 64u && ok; ++b) {
    NativeUfsStoreRun runs[16];
    for (uint32_t j = 0; j < 16u; ++j) {
      rng = rng * 1664525u + 1013904223u;
      runs[j].rel = rng % (span - 1u);
      runs[j].blocks = 1u;
      runs[j].dst = buf + j * 4096u;
    }
    ok = (native_ufs_store_readv (runs, 16u) != 0);
  }
  t1 = mach_absolute_time ();
  absolutetime_to_nanoseconds (t1 - t0, &ns);
  if (ok && ns >= 1000ULL) {
    out->rand4k_qd16_iops = static_cast<uint32_t> ((1024ULL * 1000000000ULL) / ns);
    out->rand4k_qd16_mbps_x10 = static_cast<uint32_t> (40000000ULL / (ns / 1000ULL));
  }

  absolutetime_to_nanoseconds (mach_absolute_time () - tStart, &ns);
  out->elapsed_ms = static_cast<uint32_t> (ns / 1000000ULL);
  out->ok = ok ? 1u : 0u;
  if (!gHost.poisoned) {
    IOFreeAligned (buf, kBufBytes);
  }
  return ok ? 1 : 0;
}
'''
    text = replace_once(
        text,
        "    rel += chunk;\n"
        "    blocks -= chunk;\n"
        "  }\n"
        "  return true;\n"
        "}\n",
        "    rel += chunk;\n"
        "    blocks -= chunk;\n"
        "  }\n"
        "  return true;\n"
        "}\n"
        "static bool enumaUfsExecIo (uint64_t rel, uint32_t blocks, void *dst, const void *src, bool fua);\n",
    )
    anchor = 'extern "C" int native_ufs_store_write_cached (uint64_t rel, uint32_t blocks, const void *src)'
    text = replace_once(text, anchor, readv_code + "\n" + anchor)
    # Route read/write/write_cached/sync through concurrent enumaUfsExecIo / enumaUfsExecSync.
    text = replace_once(
        text,
        "  return windowTransfer (StoreWindow::Data, rel, blocks, dst, nullptr);\n",
        "  return enumaUfsExecIo (rel, blocks, dst, nullptr, false);\n",
    )
    text = replace_once(
        text,
        "  const bool ok = windowTransfer (StoreWindow::Data, rel, blocks, nullptr, src, true);\n",
        "  const bool ok = enumaUfsExecIo (rel, blocks, nullptr, src, true);\n",
    )
    text = replace_once(
        text,
        "  return windowTransfer (StoreWindow::Data, rel, blocks, nullptr, src, false);\n",
        "  return enumaUfsExecIo (rel, blocks, nullptr, src, false);\n",
    )
    text = replace_once(
        text,
        'extern "C" int native_ufs_store_sync (void)\n'
        '{\n'
        '  StoreTransportGuard guard (publishedStoreLock ());\n'
        '  const bool ok = guard && gStoreGeometry.valid && gStoreGeometry.ownerVerified &&\n'
        '                  storeWriteAllowedLocked () && hostSyncCacheLocked () == kIOReturnSuccess;\n',
        'extern "C" int native_ufs_store_sync (void)\n'
        '{\n'
        '  const bool ok = enumaUfsExecSync ();\n',
    )
    return text


def patch_ufs_async_block(text, replace_once):
    """Enable true non-blocking async doAsyncReadWrite -> IOStorage::complete on NativeUfsBlock."""
    text = replace_once(
        text,
        "  IOReturn doAsyncReadWrite (IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;\n",
        "  IOReturn doAsyncReadWrite (IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;\n"
        "  IOReturn completeAsyncRead (uint64_t lba, uint32_t ufsBlocks, uint32_t skip, uint64_t totalBytes,\n"
        "                              const uint8_t *dmaBuf, IOMemoryDescriptor *buffer, uint64_t *outDone);\n",
    )
    async_helpers = r'''
#if !NATIVE_UFS_OBSERVATION_ONLY
struct UfsBlockAsyncReq {
  NativeUfsBlock *self;
  IOMemoryDescriptor *buffer;
  IOStorageCompletion completion;
  uint8_t *dmaBuf;
  uint64_t lba;
  uint32_t ufsBlocks;
  uint32_t skip;
  uint64_t totalBytes;
  uint32_t dmaBytes;
  int8_t poolReqIdx;
  int8_t poolBufClass;
  int8_t poolBufIdx;
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  uint64_t t0;
#endif
};

/* Wave 11 #6: Bounded runtime-allocated request & 4/16/64 KiB DMA buffer pool (<= 1.28 MiB). */
static constexpr uint32_t kUfsPoolReqs = 32u;
static constexpr uint32_t kUfsPoolC0 = 32u; // 4 KiB  -> 128 KiB
static constexpr uint32_t kUfsPoolC1 = 24u; // 16 KiB -> 384 KiB
static constexpr uint32_t kUfsPoolC2 = 12u; // 64 KiB -> 768 KiB
static struct {
  IOLock *lock;
  uint32_t initState;
  UfsBlockAsyncReq reqs[kUfsPoolReqs];
  uint32_t reqFreeMask;
  uint8_t *buf0[kUfsPoolC0];
  uint32_t buf0FreeMask;
  uint8_t *buf1[kUfsPoolC1];
  uint32_t buf1FreeMask;
  uint8_t *buf2[kUfsPoolC2];
  uint32_t buf2FreeMask;
} gUfsAsyncPool = {};

static bool enumaUfsPoolEnsureInit (void)
{
  const uint32_t st = __atomic_load_n (&gUfsAsyncPool.initState, __ATOMIC_ACQUIRE);
  if (st == 2u) return true;
  uint32_t exp = 0u;
  if (!__atomic_compare_exchange_n (&gUfsAsyncPool.initState, &exp, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    return false;
  IOLock *lk = IOLockAlloc ();
  if (!lk) {
    __atomic_store_n (&gUfsAsyncPool.initState, 0u, __ATOMIC_RELEASE);
    return false;
  }
  gUfsAsyncPool.lock = lk;
  gUfsAsyncPool.reqFreeMask = 0xFFFFFFFFu;
  for (uint32_t i = 0u; i < kUfsPoolC0; ++i) {
    gUfsAsyncPool.buf0[i] = static_cast<uint8_t *> (IOMallocAligned (4096u, 4096u));
    if (gUfsAsyncPool.buf0[i]) gUfsAsyncPool.buf0FreeMask |= (1u << i);
  }
  for (uint32_t i = 0u; i < kUfsPoolC1; ++i) {
    gUfsAsyncPool.buf1[i] = static_cast<uint8_t *> (IOMallocAligned (16384u, 4096u));
    if (gUfsAsyncPool.buf1[i]) gUfsAsyncPool.buf1FreeMask |= (1u << i);
  }
  for (uint32_t i = 0u; i < kUfsPoolC2; ++i) {
    gUfsAsyncPool.buf2[i] = static_cast<uint8_t *> (IOMallocAligned (65536u, 4096u));
    if (gUfsAsyncPool.buf2[i]) gUfsAsyncPool.buf2FreeMask |= (1u << i);
  }
  __atomic_store_n (&gUfsAsyncPool.initState, 2u, __ATOMIC_RELEASE);
  return true;
}

static UfsBlockAsyncReq *enumaUfsPoolAllocReq (uint32_t dmaBytes, uint8_t **outBuf)
{
  *outBuf = nullptr;
  if (enumaUfsPoolEnsureInit ()) {
    IOLockLock (gUfsAsyncPool.lock);
    if (gUfsAsyncPool.reqFreeMask != 0u) {
      int ridx = __builtin_ctz (gUfsAsyncPool.reqFreeMask);
      gUfsAsyncPool.reqFreeMask &= ~(1u << ridx);
      UfsBlockAsyncReq *r = &gUfsAsyncPool.reqs[ridx];
      r->poolReqIdx = static_cast<int8_t> (ridx);
      r->poolBufClass = -1;
      r->poolBufIdx = -1;
      if (dmaBytes <= 4096u && gUfsAsyncPool.buf0FreeMask != 0u) {
        int b = __builtin_ctz (gUfsAsyncPool.buf0FreeMask);
        gUfsAsyncPool.buf0FreeMask &= ~(1u << b);
        r->poolBufClass = 0; r->poolBufIdx = static_cast<int8_t> (b);
        *outBuf = gUfsAsyncPool.buf0[b];
      } else if (dmaBytes <= 16384u && gUfsAsyncPool.buf1FreeMask != 0u) {
        int b = __builtin_ctz (gUfsAsyncPool.buf1FreeMask);
        gUfsAsyncPool.buf1FreeMask &= ~(1u << b);
        r->poolBufClass = 1; r->poolBufIdx = static_cast<int8_t> (b);
        *outBuf = gUfsAsyncPool.buf1[b];
      } else if (dmaBytes <= 65536u && gUfsAsyncPool.buf2FreeMask != 0u) {
        int b = __builtin_ctz (gUfsAsyncPool.buf2FreeMask);
        gUfsAsyncPool.buf2FreeMask &= ~(1u << b);
        r->poolBufClass = 2; r->poolBufIdx = static_cast<int8_t> (b);
        *outBuf = gUfsAsyncPool.buf2[b];
      }
      IOLockUnlock (gUfsAsyncPool.lock);
      if (!*outBuf) *outBuf = static_cast<uint8_t *> (IOMallocAligned (dmaBytes, 4096u));
      if (*outBuf) return r;
      IOLockLock (gUfsAsyncPool.lock);
      gUfsAsyncPool.reqFreeMask |= (1u << ridx);
      IOLockUnlock (gUfsAsyncPool.lock);
      return nullptr;
    }
    IOLockUnlock (gUfsAsyncPool.lock);
  }
  UfsBlockAsyncReq *r = static_cast<UfsBlockAsyncReq *> (IOMalloc (sizeof (*r)));
  if (!r) return nullptr;
  r->poolReqIdx = -1; r->poolBufClass = -1; r->poolBufIdx = -1;
  *outBuf = static_cast<uint8_t *> (IOMallocAligned (dmaBytes, 4096u));
  if (!*outBuf) { IOFree (r, sizeof (*r)); return nullptr; }
  return r;
}

static void enumaUfsPoolFreeReq (UfsBlockAsyncReq *req, uint8_t *dmaBuf, uint32_t dmaBytes, bool quarantine)
{
  const int8_t ridx = req->poolReqIdx;
  const int8_t bcls = req->poolBufClass;
  const int8_t bidx = req->poolBufIdx;
  if (ridx >= 0 || bcls >= 0) {
    IOLockLock (gUfsAsyncPool.lock);
    if (bcls == 0 && bidx >= 0) {
      if (quarantine) gUfsAsyncPool.buf0[bidx] = nullptr;
      else gUfsAsyncPool.buf0FreeMask |= (1u << bidx);
    } else if (bcls == 1 && bidx >= 0) {
      if (quarantine) gUfsAsyncPool.buf1[bidx] = nullptr;
      else gUfsAsyncPool.buf1FreeMask |= (1u << bidx);
    } else if (bcls == 2 && bidx >= 0) {
      if (quarantine) gUfsAsyncPool.buf2[bidx] = nullptr;
      else gUfsAsyncPool.buf2FreeMask |= (1u << bidx);
    } else if (!quarantine && dmaBuf) {
      IOLockUnlock (gUfsAsyncPool.lock);
      IOFreeAligned (dmaBuf, dmaBytes);
      IOLockLock (gUfsAsyncPool.lock);
    }
    if (ridx >= 0) gUfsAsyncPool.reqFreeMask |= (1u << ridx);
    IOLockUnlock (gUfsAsyncPool.lock);
    if (ridx < 0) IOFree (req, sizeof (*req));
    return;
  }
  if (!quarantine && dmaBuf) IOFreeAligned (dmaBuf, dmaBytes);
  IOFree (req, sizeof (*req));
}

IOReturn NativeUfsBlock::completeAsyncRead (uint64_t lba, uint32_t ufsBlocks, uint32_t skip,
                                            uint64_t totalBytes, const uint8_t *dmaBuf,
                                            IOMemoryDescriptor *buffer, uint64_t *outDone)
{
  if (outDone) *outDone = 0;
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  const uint64_t baseBlock = absolute / 4096u;
  for (uint32_t index = 0u; index < ufsBlocks; ++index) {
    const uint64_t windowBlock = lba + index - baseBlock;
    const uint64_t offset = windowBlock * 4096u;
    if (offset >= bytes) return kIOReturnBadArgument;
    const uint64_t length = (bytes - offset < 4096u) ? (bytes - offset) : 4096u;
    const uint8_t mask = static_cast<uint8_t> (1u << (windowBlock & 7u));
    if (verifiedBits && windowBlock < verified.block_count &&
        (__atomic_load_n (&verifiedBits[windowBlock >> 3], __ATOMIC_ACQUIRE) & mask) != 0u) {
      continue;
    }
    const uint64_t tv0 = timerTicks ();
    const int st = vr_verify_block (&verified, windowBlock, dmaBuf + index * 4096u,
                                    static_cast<size_t> (length), &vr_xnu_crypto);
    __atomic_fetch_add (&native_ufs_verify_ticks, timerTicks () - tv0, __ATOMIC_RELAXED);
    if (st != VR_OK) {
      gRootDiagnostic.stage = "read block integrity";
      gRootDiagnostic.verify = static_cast<uint32_t> (st);
      __atomic_fetch_add (&native_ufs_integrity_failures, 1, __ATOMIC_RELAXED);
      return kIOReturnNotPrivileged;
    }
    if (verifiedBits && windowBlock < verified.block_count) {
      __atomic_or_fetch (&verifiedBits[windowBlock >> 3], mask, __ATOMIC_RELEASE);
    }
    __atomic_fetch_add (&native_ufs_verified_blocks, 1, __ATOMIC_RELAXED);
#if defined(XNU_BOOT_PROGRESS) && XNU_BOOT_PROGRESS
    if (boot_progress_poll) boot_progress_poll ();
#endif
  }
#else
  (void)lba; (void)ufsBlocks;
#endif
  const uint64_t copied = buffer->writeBytes (0, dmaBuf + skip, totalBytes);
  if (copied == totalBytes) {
    __atomic_fetch_add (&native_ufs_block_reads, 1, __ATOMIC_RELAXED);
    if (outDone) *outDone = copied;
    return kIOReturnSuccess;
  }
  if (outDone) *outDone = (copied <= totalBytes) ? copied : 0u;
  return kIOReturnIOError;
}

static void enumaUfsBlockAsyncComplete (void *ctx, uint32_t, int status,
                                        uint64_t actualBytes, bool quarantine)
{
  UfsBlockAsyncReq *req = static_cast<UfsBlockAsyncReq *> (ctx);
  if (!req) return;
  NativeUfsBlock *self = req->self;
  IOMemoryDescriptor *buffer = req->buffer;
  IOStorageCompletion comp = req->completion;
  uint8_t *dmaBuf = req->dmaBuf;
  const uint32_t dmaBytes = req->dmaBytes;
  uint64_t done = 0u;
  IOReturn result = static_cast<IOReturn> (status);
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  __atomic_fetch_add (&native_ufs_read_ticks, timerTicks () - req->t0, __ATOMIC_RELAXED);
#endif
  if (result == kIOReturnSuccess && actualBytes == dmaBytes) {
    result = self->completeAsyncRead (req->lba, req->ufsBlocks, req->skip,
                                      req->totalBytes, dmaBuf, buffer, &done);
  } else if (result == kIOReturnSuccess) {
    result = kIOReturnIOError;
  }
  buffer->complete (kIODirectionIn);
  enumaUfsPoolFreeReq (req, dmaBuf, dmaBytes, quarantine);
  if (result != kIOReturnSuccess) {
    __atomic_fetch_add (&native_ufs_block_failures, 1, __ATOMIC_RELAXED);
    gRootDiagnostic.result = static_cast<uint32_t> (result);
    rootDiagnosticFailure ("root window read failed");
  }
  if (comp.action) comp.action (comp.target, comp.parameter, result, done);
  buffer->release ();
  self->release ();
}
#endif

'''
    text = replace_once(
        text,
        "IOReturn NativeUfsBlock::doAsyncReadWrite (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count,\n",
        async_helpers +
        "IOReturn NativeUfsBlock::doAsyncReadWrite (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count,\n",
    )
    async_fastpath = r'''  if (!online) {
    return kIOReturnNotReady;
  }
  if (enumaUfsEnsureConcurrent () && enumaUfsAsyncReady ()) {
    const uint64_t start = absolute + block * 512ULL;
    const uint64_t totalBytes = count * 512ULL;
    const uint64_t lba = start / 4096ULL;
    const uint32_t skip = static_cast<uint32_t> (start % 4096ULL);
    const uint64_t ufsBlocks64 = (skip + totalBytes + 4095ULL) / 4096ULL;
    if (ufsBlocks64 > 0ULL && ufsBlocks64 * 4096ULL <= ENUMA_UFS_XFER_MAX_BYTES) {
      const uint32_t ufsBlocks = static_cast<uint32_t> (ufsBlocks64);
      const uint32_t dmaBytes = ufsBlocks * 4096u;
      const uint32_t slot = enumaUfsSlotTake (false, false);
      if (slot) {
        uint8_t *dmaBuf = nullptr;
        UfsBlockAsyncReq *req = enumaUfsPoolAllocReq (dmaBytes, &dmaBuf);
        if (req && dmaBuf && buffer->prepare (kIODirectionIn) == kIOReturnSuccess) {
          this->retain ();
          buffer->retain ();
          req->self = this;
          req->buffer = buffer;
          req->completion = *completion;
          req->dmaBuf = dmaBuf;
          req->lba = lba;
          req->ufsBlocks = ufsBlocks;
          req->skip = skip;
          req->totalBytes = totalBytes;
          req->dmaBytes = dmaBytes;
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
          req->t0 = timerTicks ();
#endif
          const IOReturn irc = enumaUfsSlotIssueAsync (
              slot, 0u, ENUMA_UFS_DIR_READ, 0x28u, lba, ufsBlocks, dmaBuf, false,
              req, enumaUfsBlockAsyncComplete);
          if (irc == kIOReturnSuccess) {
            return kIOReturnSuccess;
          }
          buffer->complete (kIODirectionIn);
          buffer->release ();
          this->release ();
        }
        if (req) enumaUfsPoolFreeReq (req, dmaBuf, dmaBytes, false);
        enumaUfsSlotGive (slot, false, false);
      }
    }
  }'''
    text = replace_once(
        text,
        "  if (!online) {\n"
        "    return kIOReturnNotReady;\n"
        "  }",
        async_fastpath,
    )
    text = replace_once(
        text,
        "      if (verifiedBits && index < verifiedBlockCount &&\n"
        "          (verifiedBits[index >> 3] & (1u << (index & 7)))) {\n",
        "      if (verifiedBits && index < verifiedBlockCount &&\n"
        "          (__atomic_load_n (&verifiedBits[index >> 3], __ATOMIC_ACQUIRE) & (1u << (index & 7)))) {\n",
    )
    text = replace_once(
        text,
        "      if (verifiedBits && index < verifiedBlockCount) {\n"
        "        verifiedBits[index >> 3] |= static_cast<uint8_t> (1u << (index & 7));\n"
        "      }\n",
        "      if (verifiedBits && index < verifiedBlockCount) {\n"
        "        __atomic_or_fetch (&verifiedBits[index >> 3], static_cast<uint8_t> (1u << (index & 7)), __ATOMIC_RELEASE);\n"
        "      }\n",
    )
    text = replace_once(
        text,
        "  completion->action (completion->target, completion->parameter, result, done);\n",
        "  if (completion && completion->action) completion->action (completion->target, completion->parameter, result, done);\n",
    )
    return text


def stage(source):
    candidate = runpy.run_path(str(STORE / "build.py"))
    live = runpy.run_path(str(STORE / "live.py"))
    native = source / "native/NativeUfs.cpp"
    commands = source / "headers/RootCommands.h"
    native_text = live["stage_ufs"](candidate["stage"](native.read_text()),
                                    candidate["replace_once"])
    # Forward declarations for RootCommands.h slot-0 WC pool redirection (defined by patch_ufs_readv_4slot).
    native_text = candidate["replace_once"](
        native_text,
        '#include "RootCommands.h"',
        'static bool gUfsWcReady = false;\n'
        'static volatile bool gUfsPoolActive = false;\n'
        'static volatile bool gUfsIrqMode = false;\n'
        'static uint8_t *gUfsWcVirt = nullptr;\n'
        'static uint64_t gUfsWcPhys = 0;\n'
        'static inline uint8_t *enumaUfsSlot0Utrd () { return gUfsWcReady ? gUfsWcVirt : gHost.virt; }\n'
        'static inline uint8_t *enumaUfsSlot0Ucd () { return gUfsWcReady ? (gUfsWcVirt + 4096u) : (gHost.virt + kUcdOffset); }\n'
        'static inline uint64_t enumaUfsSlot0UcdPhys () { return gUfsWcReady ? (gUfsWcPhys + 4096u) : (gHost.phys + kUcdOffset); }\n'
        '#include "RootCommands.h"',
    )
    native_text = patch_ufs_part_readonly(native_text, candidate["replace_once"])
    native_text = patch_ufs_readv_4slot(native_text, candidate["replace_once"])
    native_text = patch_ufs_async_block(native_text, candidate["replace_once"])
    native.write_text(native_text)
    commands.write_text(patch_ufs_poll_spin(
        candidate["stage_commands"](commands.read_text()),
        candidate["replace_once"]))


def build(headers, output):
    core = load_core()
    work = output.parent / "store-ufs-work"
    work.mkdir()
    header_dir = work / "headers"
    core.unpack_headers(headers, header_dir)
    storage = core.storage_headers(work, header_dir)
    source = work / "Source"
    shutil.copytree(SOURCE, source)
    stage(source)
    verified = BASE / "kits/VerifiedRoot/include"
    policy = BASE / "drivers/VirtioMmioBlock"
    flags = [*core.stable_flags(output.parent),
             "-DXNU_ENUMA_DATA_STORE=1", "-I", str(STORE)]
    core.run([sys.executable, "-B", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py",
              "--xnu-source", header_dir / "source", "--headers", header_dir,
              "--source", source, "--toolchain", core.CLANG, "--ar", core.AR,
              "--storage-headers", storage, "--include", verified, "--include", policy,
              "--include", DEVICE / "package/storage",
              "--cflags", shlex.join(flags), "--no-expect-sha256", "--output-dir", output])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
