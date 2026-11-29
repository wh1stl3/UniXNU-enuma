// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared SM8250 warm adoption execution body, bound to host or ARM64 target primitives.
#ifndef NATIVE_UFS_ENUMA_WARM_ADOPT
#define NATIVE_UFS_ENUMA_WARM_ADOPT 0
#endif
#ifndef NATIVE_UFS_WARM_HOST_FIXTURE
#define NATIVE_UFS_WARM_HOST_FIXTURE 0
#endif
#if (NATIVE_UFS_ENUMA_WARM_ADOPT != 0 && NATIVE_UFS_ENUMA_WARM_ADOPT != 1) || (NATIVE_UFS_WARM_HOST_FIXTURE != 0 && NATIVE_UFS_WARM_HOST_FIXTURE != 1)
#error Warm adoption switches must be zero or one
#endif
#if NATIVE_UFS_WARM_HOST_FIXTURE && (!defined(__linux__) || !defined(__x86_64__))
#error Warm fixtures are Linux x86_64 host-only, never a target issuer
#endif
#if NATIVE_UFS_WARM_HOST_FIXTURE && !NATIVE_UFS_ENUMA_WARM_ADOPT
#error Warm fixture requires the isolated warm branch
#endif
#if NATIVE_UFS_WARM_HOST_FIXTURE && NATIVE_UFS_WARM_TARGET_BACKEND
#error Host fixtures cannot be combined with the target backend
#endif

struct UfsWarmDmaDiagnostic {
  uint64_t dmaPhys = 0;
  uint64_t dmaBytes = 0;
  uint64_t contiguous = 0;
  uint64_t ownedBase = 0;
  uint64_t ownedSize = 0;
  uint64_t usableBase = 0;
  uint64_t oldUtrl = 0;
  uint64_t oldUtmrl = 0;
  uint32_t excludedCount = 0;
  const char *status = "NOT_CHECKED";
};
static UfsWarmDmaDiagnostic gWarmDmaDiag;

#if (NATIVE_UFS_WARM_HOST_FIXTURE || NATIVE_UFS_WARM_TARGET_BACKEND) && !NATIVE_UFS_OBSERVATION_ONLY
#include "UfsEnumaReadContract.h"
#include "RootWarmCapture.h"

// Reuse UfsEnumaRead::{Range,validRange,contains,overlaps} from UfsEnumaReadContract.h.
// Live FDT /memory physical DRAM banks for enuma (docs/ufs-reserved-memory-audit.md §1.3,
// dts/enuma.dts:21-25): excludes MMIO <0x80000000, the 0xbbb00000..0xc0000000 hole, and >=0x280000000.
static constexpr UfsEnumaRead::Range kEnumaDramBanks[] = {
  {0x80000000ULL,  0x3bb00000ULL}, // [0x80000000, 0xbbb00000)
  {0xc0000000ULL,  0xc0000000ULL}, // [0xc0000000, 0x180000000)
  {0x180000000ULL, 0x100000000ULL} // [0x180000000, 0x280000000)
};

// Complete static reservation union for enuma (docs/ufs-reserved-memory-audit.md §2.1 & §2.5):
// - all 22 fixed-reg reserved-memory nodes in sm8250-xiaomi-enuma.dtb / fdt.stdout;
// - all firmware DDR rows in uefi-enuma MemoryMapLib.c:48-75 (including DXE heaps, FD, stack,
//   RtData log/info, Kernel/initrd 0xa0000000+0x10000000 and RAMOOPS 0xb0000000+0x400000);
// - the live-FDT physical DRAM hole [0xbbb00000, 0xc0000000).
static constexpr UfsEnumaRead::Range kEnumaStaticReservedRanges[] = {
  // 22 fixed-reg DT reserved-memory nodes (.dts:39889-40063):
  {0x80000000ULL, 0x00600000ULL}, // hyp_region@80000000
  {0x80600000ULL, 0x00260000ULL}, // xbl_aop_region@80700000 (reg base 0x80600000)
  {0x80860000ULL, 0x00020000ULL}, // reserved-memory@80860000 (qcom,cmd-db)
  {0x80880000ULL, 0x00014000ULL}, // res_xbl_uefi_log_region@80880000
  {0x80900000ULL, 0x00200000ULL}, // smem_region@80900000
  {0x80b00000ULL, 0x05300000ULL}, // removed_region@80b00000 (covers TZApps)
  {0x86200000ULL, 0x00500000ULL}, // pil_camera_region@86200000
  {0x86700000ULL, 0x00100000ULL}, // pil_wlan_fw_region@86700000
  {0x86800000ULL, 0x00010000ULL}, // pil_ipa_fw_region@86800000
  {0x86810000ULL, 0x0000a000ULL}, // pil_ipa_gsi_region@86810000
  {0x8681a000ULL, 0x00002000ULL}, // pil_gpu_region@8681a000
  {0x86900000ULL, 0x00500000ULL}, // pil_npu_region@86900000
  {0x86e00000ULL, 0x00500000ULL}, // pil_video_region@86e00000
  {0x87300000ULL, 0x00500000ULL}, // pil_cvp_region@87300000
  {0x87800000ULL, 0x01400000ULL}, // pil_cdsp_region@87800000
  {0x88c00000ULL, 0x02f00000ULL}, // pil_slpi_region@88c00000
  {0x8bb00000ULL, 0x02500000ULL}, // pil_adsp_region@8bb00000
  {0x8e000000ULL, 0x00100000ULL}, // pil_spss_region@8e000000
  {0x8e100000ULL, 0x04600000ULL}, // cdsp_secure_heap@8e100000
  {0x9c000000ULL, 0x02300000ULL}, // cont_splash_region@9c000000
  {0xb0400000ULL, 0x01000000ULL}, // disp_rdump_region@9c000000 (reg base 0xb0400000)
  {0x9e300000ULL, 0x00100000ULL}, // dfps_data_region@9e300000
  // Additional firmware DDR regions in MemoryMapLib.c:56-75 & live-FDT hole:
  {0x86000000ULL, 0x0d200000ULL}, // PIL Reserved (MemoryMapLib.c:56)
  {0x93200000ULL, 0x05700000ULL}, // DXE Heap 2 (MemoryMapLib.c:57)
  {0x98900000ULL, 0x03300000ULL}, // DXE Heap (MemoryMapLib.c:58)
  {0x9bc00000ULL, 0x00400000ULL}, // Sched Heap (MemoryMapLib.c:59)
  {0x9e400000ULL, 0x00f00000ULL}, // DBI Dump (MemoryMapLib.c:61)
  {0x9f800000ULL, 0x00200000ULL}, // FV Region (MemoryMapLib.c:62)
  {0x9fa00000ULL, 0x00200000ULL}, // ABOOT FV (MemoryMapLib.c:63)
  {0x9fc00000ULL, 0x00300000ULL}, // UEFI FD (MemoryMapLib.c:64)
  {0x9ff00000ULL, 0x0008c000ULL}, // SEC Heap (MemoryMapLib.c:65)
  {0x9ff8c000ULL, 0x00001000ULL}, // CPU Vectors (MemoryMapLib.c:66)
  {0x9ff8d000ULL, 0x00003000ULL}, // MMU PageTables (MemoryMapLib.c:67)
  {0x9ff90000ULL, 0x00040000ULL}, // UEFI Stack (MemoryMapLib.c:68)
  {0x9fff7000ULL, 0x00008000ULL}, // Log Buffer RtData (MemoryMapLib.c:69)
  {0x9ffff000ULL, 0x00001000ULL}, // Info Blk RtData (MemoryMapLib.c:70)
  {0xa0000000ULL, 0x10000000ULL}, // Kernel / initrd reservation (MemoryMapLib.c:71)
  {0xb0000000ULL, 0x00400000ULL}, // RAMOOPS (MemoryMapLib.c:75)
  {0xbbb00000ULL, 0x04500000ULL}, // Live FDT DRAM hole (dts/enuma.dts:21-25)
};

static inline bool warmPageSpan (uint64_t base, uint64_t bytes, UfsEnumaRead::Range &span)
{
  if (!bytes || base > UINT64_MAX - bytes) return false;
  const uint64_t end = base + bytes;
  if (end > UINT64_MAX - 4095ULL) return false;
  const uint64_t startPage = base & ~4095ULL;
  const uint64_t endPage = (end + 4095ULL) & ~4095ULL;
  span = {startPage, endPage - startPage};
  return UfsEnumaRead::validRange (span);
}

struct UfsDmaOwnership {
  static constexpr unsigned kMaxBanks = 4;
  static constexpr unsigned kMaxExcluded = 72;
  bool valid = false;
  const char *invalidReason = "DMA owned window unavailable";
  UfsEnumaRead::Range owned {0, 0};
  UfsEnumaRead::Range usable {0, 0};
  uint64_t oldUtrl = 0;
  uint64_t oldUtmrl = 0;
  unsigned bankCount = 0;
  UfsEnumaRead::Range banks[kMaxBanks] {};
  unsigned excludedCount = 0;
  UfsEnumaRead::Range excluded[kMaxExcluded] {};
  bool addExcluded (uint64_t base, uint64_t bytes) {
    UfsEnumaRead::Range span {};
    if (!warmPageSpan (base, bytes, span) || excludedCount >= kMaxExcluded) return false;
    excluded[excludedCount++] = span;
    return true;
  }
};

#if NATIVE_UFS_WARM_HOST_FIXTURE
// These data/callbacks do not exist in a target build. Records are supplied by
// one host invocation; no historical capture/claim is an execution capability.
struct UfsWarmFixture {
  UfsPlatform::Resources selected;
  ObservedSmmu::RecordReader records;
  uint64_t aperture;
  unsigned accessibleSlots;
  uint32_t version, lastBlock, readBlock;
  const uint8_t *expected;
  uintptr_t (*mapController) (uint64_t, uint64_t);
  bool (*allocate) (); // supplies retained gHost DMA/virt/phys/lock; never clears
  uint64_t contiguous;
  bool policyMode = false;
  void (*onSleepMs) (unsigned) = nullptr;
  UfsDmaOwnership (*dmaOwnership) (uint64_t, uint64_t) = nullptr;
};
static UfsWarmFixture *gWarmFixture;
#endif
enum class UfsWarmState { Idle, Entered, Stopped, Allocated, Published, Complete, Failed };
static UfsWarmState gWarmState = UfsWarmState::Idle;
static UfsWarmCapture gWarmCapture;
// Cached CPU-owned response fields, never a root geometry/publication contract.
static struct { bool complete; uint32_t lastBlock, blockBytes; } gWarmCapacity;

static bool hostWarmFailure (const char **why, const char *reason)
{
  // Terminal for this invocation, including failures before ready became true.
  // No free/unmap/zero/retry; partial base publication also retains everything.
  gHost.ready = false;
  gHost.poisoned = true;
  gWarmState = UfsWarmState::Failed;
  *why = reason;
  return false;
}

static bool precheckWarmOwnedWindow (const UfsDmaOwnership &own, const char **statusOut, const char **why)
{
  using namespace UfsEnumaRead;
  if (!own.valid) {
    *statusOut = "FAIL:OWNED_UNAVAILABLE";
    return hostWarmFailure (why, own.invalidReason ? own.invalidReason : "DMA owned window unavailable");
  }
  if (!validRange (own.owned) || !validRange (own.usable) ||
      (own.owned.base & 4095ULL) || (own.owned.length & 4095ULL) ||
      (own.usable.base & 4095ULL) || (own.usable.length & 4095ULL) ||
      !contains (own.owned, own.usable) || own.usable.length < kDmaBytes ||
      own.bankCount > UfsDmaOwnership::kMaxBanks ||
      own.excludedCount > UfsDmaOwnership::kMaxExcluded) {
    *statusOut = "FAIL:OWNED_GEOMETRY";
    return hostWarmFailure (why, "DMA owned window geometry invalid");
  }
  if (own.bankCount > 0) {
    bool inBank = false;
    for (unsigned i = 0; i < own.bankCount; ++i) {
      if (contains (own.banks[i], own.owned)) { inBank = true; break; }
    }
    if (!inBank) {
      *statusOut = "FAIL:OWNED_OUTSIDE_DRAM";
      return hostWarmFailure (why, "XNU owned window outside board DRAM bank");
    }
  }
  if (own.oldUtrl != 0) {
    Range utrlSpan {};
    if (!warmPageSpan (own.oldUtrl, 1024ULL, utrlSpan) || overlaps (own.owned, utrlSpan)) {
      *statusOut = "FAIL:PREDECESSOR_QUEUE_OVERLAP";
      return hostWarmFailure (why, "XNU owned window overlaps predecessor UTRL");
    }
  }
  if (own.oldUtmrl != 0) {
    Range utmrlSpan {};
    if (!warmPageSpan (own.oldUtmrl, 256ULL, utmrlSpan) || overlaps (own.owned, utmrlSpan)) {
      *statusOut = "FAIL:PREDECESSOR_QUEUE_OVERLAP";
      return hostWarmFailure (why, "XNU owned window overlaps predecessor UTMRL");
    }
  }
  return true;
}

__attribute__((noinline)) static bool validateWarmDmaOwnership (const UfsDmaOwnership &own,
                                                                UfsEnumaRead::Range dma,
                                                                const char **statusOut,
                                                                const char **why)
{
  using namespace UfsEnumaRead;
  if (!own.valid) {
    *statusOut = "FAIL:OWNED_UNAVAILABLE";
    return hostWarmFailure (why, own.invalidReason ? own.invalidReason : "DMA owned window unavailable");
  }
  if (!validRange (dma) || dma.length != kDmaBytes || (dma.base & 4095ULL) ||
      own.bankCount > UfsDmaOwnership::kMaxBanks ||
      own.excludedCount > UfsDmaOwnership::kMaxExcluded) {
    *statusOut = "FAIL:DMA_ALIGNMENT_OR_WIDTH";
    return hostWarmFailure (why, "DMA address/complete contiguous allocation");
  }
  if (!contains (own.owned, dma)) {
    *statusOut = "FAIL:OUTSIDE_OWNED";
    return hostWarmFailure (why, "DMA outside XNU owned window");
  }
  if (!contains (own.usable, dma)) {
    *statusOut = "FAIL:KERNEL_STATIC_OVERLAP";
    return hostWarmFailure (why, "DMA overlaps kernel static/handoff prefix");
  }
  if (own.bankCount > 0) {
    bool inBank = false;
    for (unsigned i = 0; i < own.bankCount; ++i) {
      if (contains (own.banks[i], dma)) { inBank = true; break; }
    }
    if (!inBank) {
      *statusOut = "FAIL:OUTSIDE_DRAM_BANK";
      return hostWarmFailure (why, "DMA outside board DRAM bank");
    }
  }
  for (unsigned i = 0; i < sizeof (kEnumaStaticReservedRanges) / sizeof (kEnumaStaticReservedRanges[0]); ++i) {
    if (overlaps (dma, kEnumaStaticReservedRanges[i])) {
      *statusOut = "FAIL:STATIC_RESERVED_OVERLAP";
      return hostWarmFailure (why, "DMA overlaps static reserved memory");
    }
  }
  if (own.oldUtrl != 0) {
    Range utrlSpan {};
    if (!warmPageSpan (own.oldUtrl, 1024ULL, utrlSpan) || overlaps (dma, utrlSpan)) {
      *statusOut = "FAIL:PREDECESSOR_QUEUE_OVERLAP";
      return hostWarmFailure (why, "DMA overlaps predecessor UTRL");
    }
  }
  if (own.oldUtmrl != 0) {
    Range utmrlSpan {};
    if (!warmPageSpan (own.oldUtmrl, 256ULL, utmrlSpan) || overlaps (dma, utmrlSpan)) {
      *statusOut = "FAIL:PREDECESSOR_QUEUE_OVERLAP";
      return hostWarmFailure (why, "DMA overlaps predecessor UTMRL");
    }
  }
  for (unsigned i = 0; i < own.excludedCount; ++i) {
    if (!validRange (own.excluded[i]) || overlaps (dma, own.excluded[i])) {
      *statusOut = "FAIL:DYNAMIC_RESERVED_OVERLAP";
      return hostWarmFailure (why, "DMA overlaps runtime/handoff reserved range");
    }
  }
  *statusOut = "PASS";
  return true;
}

template<class Port>
__attribute__((noinline)) static bool hostWarmSetup (Port &port, uint32_t expectedVersion,
                                                     bool takeoverPolicy, const char **why)
{
  using namespace ObservedSmmu;
  gWarmDmaDiag = {0, kDmaBytes, 0, 0, 0, 0, 0, 0, 0, "NOT_CHECKED"};
  auto selected = port.resources ();
  const bool validBinding = selected.recognized &&
    selected.soc == UfsPlatform::Soc::Sm8250 &&
    selected.hcBase == 0x01d84000ULL && selected.hcSize == 0x3000 &&
    (takeoverPolicy ? (selected.takeoverSupported && selected.policy == UfsPlatform::Policy::Sm8250Warm)
                    : selected.diagnosticSupported);
  if (!validBinding)
    return hostWarmFailure (why, "board controller binding");
  gRootDiagnostic.stage = "controller map";
  gHost.hc = port.mapController (selected.hcBase, selected.hcSize);
  if (!gHost.hc || gHost.poisoned) return hostWarmFailure (why, "controller map/reentry");
  uint32_t cap = read32 (gHost.hc, 0), version = read32 (gHost.hc, 8);
  uint32_t hcs = read32 (gHost.hc, 0x30), hce = read32 (gHost.hc, 0x34);
  if (version != expectedVersion || !(hce & 1) || (hcs & 15) != 15)
    return hostWarmFailure (why, "same-invocation HC state");

  // Read-only dual-stream SMMU verification (0xe0 and 0x4e0). No allocator,
  // configureUfsSmmu, bank fallback, CB0 access or SMMU write exists here.
  gRootDiagnostic.stage = "SMMU dual-stream check";
  Geometry geometry {}; Table table {}; Routes routes {};
  if (!port.mapSmmu () || gHost.poisoned || !gWarmCapture.table (port, geometry, table))
    return hostWarmFailure (why, "incomplete SMMU geometry/visible routes");
  const uint32_t candidates[] = {0xe0, 0x4e0};
  if (resolveExactStreams (geometry, table, candidates, 2, routes) != Status::Observed)
    return hostWarmFailure (why, "dual stream exact/exclusive mapping");
  bool allowed[128] = {};
  for (unsigned i = 0; i < routes.count; ++i) {
    if (routes.entries[i].bank >= 128) return hostWarmFailure (why, "context range");
    allowed[routes.entries[i].bank] = true;
  }
  ObservedBypassIdentity bypass {};
  if (!gWarmCapture.contexts (port, geometry, routes))
    return hostWarmFailure (why, "incomplete derived context capture");
  auto reader = gWarmCapture.reader ();
  if (collectAllowedContexts (reader, geometry, routes, allowed, 128, 0, 0, bypass) != Status::Observed)
    return hostWarmFailure (why, "context stage1/stage2 bypass/VA64");

  // UfsHci.h mu_basecore@cfb93724: UTRLBA 50/54, DBR 58/78, TR RSR60, UTMRLBA 70/74, TM RSR80.
  gRootDiagnostic.stage = "TR/TM stop";
  const uint64_t oldUtrl = uint64_t (read32 (gHost.hc, 0x50)) | (uint64_t (read32 (gHost.hc, 0x54)) << 32);
  const uint64_t oldUtmrl = uint64_t (read32 (gHost.hc, 0x70)) | (uint64_t (read32 (gHost.hc, 0x74)) << 32);
  if (read32 (gHost.hc, 0x58) || read32 (gHost.hc, 0x78))
    return hostWarmFailure (why, "TR/TM pending");
  gRootDiagnostic.isBefore = read32 (gHost.hc, 0x20);
  if (gRootDiagnostic.isBefore & kUfsFatalStatus)
    return hostWarmFailure (why, "fatal HC state");
  hostWrite (0x24, 0);
  hostWrite (0x60, 0);
  hostWrite (0x80, 0);
  if (read32 (gHost.hc, 0x24) != 0 ||
      !hostWaitRegister (0x60, 1, 0) || !hostWaitRegister (0x80, 1, 0) ||
      read32 (gHost.hc, 0x58) || read32 (gHost.hc, 0x78))
    return hostWarmFailure (why, "TR/TM stop/readback");
  gRootDiagnostic.isBefore = read32 (gHost.hc, 0x20);
  if ((gRootDiagnostic.isBefore & kUfsFatalStatus) || gHost.poisoned)
    return hostWarmFailure (why, "TR/TM stop/readback");
  gWarmState = UfsWarmState::Stopped;

  gRootDiagnostic.stage = "DMA ownership precheck";
  const UfsDmaOwnership ownership = port.dmaOwnership (oldUtrl, oldUtmrl);
  gWarmDmaDiag.ownedBase = ownership.owned.base;
  gWarmDmaDiag.ownedSize = ownership.owned.length;
  gWarmDmaDiag.usableBase = ownership.usable.base;
  gWarmDmaDiag.oldUtrl = ownership.oldUtrl;
  gWarmDmaDiag.oldUtmrl = ownership.oldUtmrl;
  gWarmDmaDiag.excludedCount = ownership.excludedCount;
  if (!precheckWarmOwnedWindow (ownership, &gWarmDmaDiag.status, why))
    return false;

  gRootDiagnostic.stage = "DMA allocation";
  if (!port.allocate () || gHost.poisoned) {
    gWarmDmaDiag.status = "FAIL:ALLOCATION";
    return hostWarmFailure (why, "DMA allocation/reentry");
  }
  gWarmState = UfsWarmState::Allocated;
  gRootDiagnostic.dma = gHost.phys;
  gRootDiagnostic.contiguous = port.contiguous ();
  gWarmDmaDiag.dmaPhys = gHost.phys;
  gWarmDmaDiag.contiguous = port.contiguous ();
  if (!gHost.virt || !gHost.phys || !gHost.lock ||
      (reinterpret_cast<uintptr_t> (gHost.virt) & 4095) || (gHost.phys & 4095) ||
      port.contiguous () < kDmaBytes ||
      (!(cap & 0x01000000) && (gHost.phys >= 0x100000000ULL || kDmaBytes > 0x100000000ULL - gHost.phys))) {
    gWarmDmaDiag.status = "FAIL:DMA_ALIGNMENT_OR_WIDTH";
    return hostWarmFailure (why, "DMA address/complete contiguous allocation");
  }
  DmaExtents extent {{gHost.phys, kDmaBytes}, {gHost.phys + kUcdOffset, 4096},
    {gHost.phys + kUcdOffset + kPrdtOffset, 16}, {gHost.phys + kDataOffset, kDataMax}};
  if (gHost.phys > UINT64_MAX - kDmaBytes || validateDmaRanges (bypass, extent) != Status::Observed) {
    gWarmDmaDiag.status = "FAIL:DMA_ALIGNMENT_OR_WIDTH";
    return hostWarmFailure (why, "DMA exceeds observed device widths");
  }
  gRootDiagnostic.stage = "DMA ownership check";
  if (!validateWarmDmaOwnership (ownership, {gHost.phys, kDmaBytes}, &gWarmDmaDiag.status, why))
    return false;
  bzero (gHost.virt, kDmaBytes);
  cacheCivac (gHost.virt, kDmaBytes);

  gRootDiagnostic.stage = "UTRL publication";
  if (gHost.poisoned) return hostWarmFailure (why, "publication reentry");
  gWarmState = UfsWarmState::Published; // BEFORE the first low/high base write
  if (!hostStartQueue (why) || gHost.poisoned) return hostWarmFailure (why, "TR publication/readback");
  gRootDiagnostic.stage = "NOP OUT";
  if (hostNop () != kIOReturnSuccess || gHost.poisoned) return hostWarmFailure (why, "NOP OUT");
  return true;
}

template<class Port>
__attribute__((noinline)) static bool hostWarmBringUpPolicy (Port &port, const char **why)
{
  if (gHost.poisoned) {
    gHost.ready = false;
    *why = "transport quarantined";
    return false;
  }
  if (gHost.ready && gWarmState == UfsWarmState::Complete) return true;
  if (gWarmState != UfsWarmState::Idle)
    return hostWarmFailure (why, "warm adoption already attempted/quarantined");
  gWarmState = UfsWarmState::Entered;
  gHost.ready = false;
  if (!hostWarmSetup (port, 0x300, true, why)) return false;

  uint32_t power = 0;
  gRootDiagnostic.stage = "power mode query";
  if (hostQueryRead (0x03, 0x02, &power) != kIOReturnSuccess || gHost.poisoned)
    return hostWarmFailure (why, "power mode query");
  gRootDiagnostic.power = power;
  if ((power & 0xffU) != 0x11U) {
    gRootDiagnostic.stage = "device wake";
    // START STOP UNIT (power condition ACTIVE) to UFS Device W-LUN 0xd0; no medium write.
    uint8_t ssu[6] = { 0x1b, 0, 0, 0, 0x10, 0 };
    uint32_t scsi = 0;
    if (hostScsi (0xd0, ssu, sizeof (ssu), false, 0, 500000, &scsi) != kIOReturnSuccess || gHost.poisoned)
      return hostWarmFailure (why, "wake (START STOP UNIT)");
    port.sleepMs (50);
  }
  gRootDiagnostic.stage = "LUN ready";
  for (unsigned attempt = 0; attempt < 20; ++attempt) {
    uint8_t tur[6] = { 0, 0, 0, 0, 0, 0 };
    uint32_t scsi = 0;
    if (hostScsi (0, tur, sizeof (tur), false, 0, 200000, &scsi) == kIOReturnSuccess) {
      if (gHost.poisoned) break;
      gWarmState = UfsWarmState::Complete;
      gHost.ready = true;
      return true;
    }
    if (gHost.poisoned) break;
    port.sleepMs (10);
  }
  return hostWarmFailure (why, "LUN 0 not ready");
}

template<class Port>
__attribute__((noinline)) static bool hostWarmExecute (Port &port, const UfsWarmDiagnosticInput *input, const char **why)
{
  if (gHost.poisoned || gWarmState != UfsWarmState::Idle)
    return hostWarmFailure (why, "warm adoption already attempted/quarantined");
  gWarmState = UfsWarmState::Entered; // before callbacks: reentry is terminal
  gHost.ready = false;
  if (!input || input->lun > 0x7f ||
      (input->version != 0x210 && input->version != 0x300))
    return hostWarmFailure (why, "missing/invalid explicit diagnostic input");
  const bool capacityOnly = input->operation == UfsWarmOperation::CapacityOnly;
  if (capacityOnly ? (input->expected || input->expectedBytes || input->blockBytes ||
                       input->lastBlock || input->readBlock) :
      (input->operation != UfsWarmOperation::KnownBlock || !input->expected ||
       input->expectedBytes != 4096 || input->blockBytes != 4096 ||
       input->readBlock > input->lastBlock || input->lastBlock == UINT32_MAX))
    return hostWarmFailure (why, "diagnostic operation/input mismatch");
  if (!hostWarmSetup (port, input->version, false, why)) return false;
  uint8_t capacity[10] = {0x25}; uint32_t scsi = 0;
  if (hostScsi (uint8_t(input->lun), capacity, sizeof (capacity), true, 8, 200000, &scsi) != kIOReturnSuccess ||
      gHost.poisoned)
    return hostWarmFailure (why, "capacity response");
  gWarmCapacity.lastBlock = loadBe32 (gHost.virt + kDataOffset);
  gWarmCapacity.blockBytes = loadBe32 (gHost.virt + kDataOffset + 4);
  gWarmCapacity.complete = true;
  if (capacityOnly) {
    if (gWarmCapacity.lastBlock == UINT32_MAX)
      return hostWarmFailure (why, "RC16 sentinel; no followup");
    if (gWarmCapacity.lastBlock != UfsWarmDiagnostic::expectedBlocks - 1 ||
        gWarmCapacity.blockBytes != UfsWarmDiagnostic::expectedBlockBytes)
      return hostWarmFailure (why, "capacity geometry mismatch");
    gWarmState = UfsWarmState::Complete;
    *why = "NOP/capacity complete; no block read or hardware admission";
    return true;
  }
  if (gWarmCapacity.lastBlock != input->lastBlock || gWarmCapacity.blockBytes != 4096)
    return hostWarmFailure (why, "capacity response/binding");
  uint32_t lba = input->readBlock;
  uint8_t read[10] = {0x28, 0, uint8_t(lba >> 24), uint8_t(lba >> 16), uint8_t(lba >> 8), uint8_t(lba), 0, 0, 1, 0};
  if (hostScsi (uint8_t(input->lun), read, sizeof (read), true, 4096, 200000, &scsi) != kIOReturnSuccess ||
      memcmp (gHost.virt + kDataOffset, input->expected, 4096) || gHost.poisoned)
    return hostWarmFailure (why, "known block response/content");
  gWarmState = UfsWarmState::Complete;
  *why = "warm diagnostic complete; no hardware admission";
  return true;
}

#if NATIVE_UFS_WARM_HOST_FIXTURE
struct UfsWarmHostBackend {
  UfsWarmFixture *fixture;
  UfsPlatform::Resources resources () { return fixture ? fixture->selected : UfsPlatform::reject (); }
  uintptr_t mapController (uint64_t base, uint64_t bytes) { return fixture->mapController (base, bytes); }
  bool mapSmmu () { return true; }
  uint64_t aperture () { return fixture->aperture; }
  unsigned accessibleSlots () { return fixture->accessibleSlots; }
  bool readSmmu (unsigned offset, bool bank, uint32_t &raw) {
    auto word=fixture->records.lookup (offset, bank); raw=word.value; return word.read;
  }
  bool allocate () { return fixture->allocate (); }
  uint64_t contiguous () { return fixture->contiguous; }
  UfsDmaOwnership dmaOwnership (uint64_t oldUtrl, uint64_t oldUtmrl) {
    if (fixture && fixture->dmaOwnership) {
      return fixture->dmaOwnership (oldUtrl, oldUtmrl);
    }
    UfsDmaOwnership fallback {};
    fallback.valid = true;
    fallback.invalidReason = nullptr;
    fallback.owned = {0x8cb000000ULL, 0x20000000ULL};
    fallback.usable = {0x8cb100000ULL, 0x1ff00000ULL};
    fallback.oldUtrl = oldUtrl;
    fallback.oldUtmrl = oldUtmrl;
    return fallback;
  }
  void sleepMs (unsigned ms) { if (fixture && fixture->onSleepMs) fixture->onSleepMs (ms); }
};
#endif
#endif
