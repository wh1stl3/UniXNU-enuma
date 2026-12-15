// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using IOReturn = uint32_t;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnBadArgument = 1;
constexpr IOReturn kIOReturnNotReady = 2;
constexpr IOReturn kIOReturnBusy = 3;
constexpr IOReturn kIOReturnIOError = 4;
constexpr IOReturn kIOReturnTimeout = 5;
constexpr IOReturn kIOReturnError = 6;
constexpr uint32_t kMicrosecondScale = 1000;

struct CacheOp {
  uintptr_t offset;
  size_t length;
};

#include "../RootTransportLayout.h"
#include "../RootDiagnostics.h"
#include "../TransferPoll.h"

struct HostState {
  uint8_t *virt = nullptr;
  uint64_t phys = 0x100000000ULL;
  uintptr_t hc = 0;
  void *lock = nullptr;
  bool ready = true;
  bool poisoned = false;
  uint32_t doorbell = 0;
  uint32_t interrupt = 0;
  uint32_t nextOcs = 0;
  std::vector<CacheOp> civacs;
  std::vector<CacheOp> invalidates;
};

static HostState gHost;
static UfsRootDiagnostics gRootDiagnostic;
static uint64_t gNow = 0;

static uint32_t read32 (uintptr_t, uint32_t offset)
{
  if (offset == 0x58) return gHost.doorbell;
  if (offset == 0x20) return gHost.interrupt;
  return 0;
}

static void hostWrite (uint32_t offset, uint32_t value)
{
  if (offset == 0x58 && value == 1) {
    // Simulate immediate completion: controller writes OCS into UTRD[8..11] and clears DB.
    *reinterpret_cast<uint32_t *> (gHost.virt + 8) = gHost.nextOcs;
    gHost.doorbell = 0;
  } else if (offset == 0x20) {
    gHost.interrupt &= ~value;
  }
}

static void cacheCivac (const void *start, size_t length)
{
  uintptr_t off = reinterpret_cast<const uint8_t *> (start) - gHost.virt;
  gHost.civacs.push_back ({off, length});
}

static void cacheInvalidate (const void *start, size_t length)
{
  uintptr_t off = reinterpret_cast<const uint8_t *> (start) - gHost.virt;
  gHost.invalidates.push_back ({off, length});
}

static void clock_interval_to_deadline (uint32_t interval, uint32_t, uint64_t *deadline)
{
  *deadline = gNow + interval;
}

static uint64_t mach_absolute_time () { return ++gNow; }
static void IODelay (uint32_t) {}
static void IOLockLock (void *) {}
static void IOLockUnlock (void *) {}

static IOReturn recordTransport (IOReturn status, uint32_t ocs)
{
  gRootDiagnostic.ocs = ocs;
  gRootDiagnostic.result = status;
  return status;
}

#include "../RootCommands.h"

static bool rangeCovered (const std::vector<CacheOp> &ops, uintptr_t start, size_t length)
{
  uintptr_t end = start + length;
  for (const auto &op : ops) {
    if (op.offset <= start && op.offset + op.length >= end) return true;
  }
  return false;
}

static bool anyOverlapsData (const std::vector<CacheOp> &ops)
{
  for (const auto &op : ops) {
    if (op.offset + op.length > kDataOffset) return true;
  }
  return false;
}

int main ()
{
  std::vector<uint8_t> dma (kDmaBytes, 0);
  gHost.virt = dma.data ();

  // 1. 0-byte command: 0 PRDT entries, no data cache ops.
  {
    assert (hostClearUcd ());
    gHost.civacs.clear ();
    gHost.invalidates.clear ();
    uint32_t ocs = 15;
    assert (hostSubmit (0, 0, 1000, &ocs) == kIOReturnSuccess);
    assert (ocs == 0);
    const uint32_t *utrd = reinterpret_cast<const uint32_t *> (gHost.virt);
    assert ((utrd[7] & 0xffffU) == 0);
    assert (rangeCovered (gHost.civacs, 0, 32));
    assert (rangeCovered (gHost.civacs, kUcdOffset, kPrdtOffset + 32));
    assert (!anyOverlapsData (gHost.civacs));
    assert (rangeCovered (gHost.invalidates, kUcdOffset + kRspOffset, 512));
    assert (!anyOverlapsData (gHost.invalidates));
  }

  // 2. 256 KiB read (direction 2): 1 PRDT entry, civac skips data, invalidate covers data.
  {
    assert (hostClearUcd ());
    gHost.civacs.clear ();
    gHost.invalidates.clear ();
    uint32_t ocs = 15;
    assert (hostSubmit (2, 262144, 1000, &ocs) == kIOReturnSuccess);
    const uint32_t *utrd = reinterpret_cast<const uint32_t *> (gHost.virt);
    assert ((utrd[7] & 0xffffU) == 1);
    const uint32_t *prd = reinterpret_cast<const uint32_t *> (gHost.virt + kUcdOffset + kPrdtOffset);
    assert (prd[0] == static_cast<uint32_t> (gHost.phys + kDataOffset));
    assert (prd[1] == static_cast<uint32_t> ((gHost.phys + kDataOffset) >> 32));
    assert (prd[3] == 262144U - 1U);
    assert (!anyOverlapsData (gHost.civacs));
    assert (rangeCovered (gHost.invalidates, kUcdOffset + kRspOffset, 512));
    assert (rangeCovered (gHost.invalidates, kDataOffset, 262144));
  }

  // 3. 512 KiB read (direction 2): 2 PRDT entries of 256 KiB each.
  {
    assert (hostClearUcd ());
    gHost.civacs.clear ();
    gHost.invalidates.clear ();
    uint32_t ocs = 15;
    assert (hostSubmit (2, 524288, 1000, &ocs) == kIOReturnSuccess);
    const uint32_t *utrd = reinterpret_cast<const uint32_t *> (gHost.virt);
    assert ((utrd[7] & 0xffffU) == 2);
    const uint32_t *prd = reinterpret_cast<const uint32_t *> (gHost.virt + kUcdOffset + kPrdtOffset);
    uint64_t p0 = gHost.phys + kDataOffset;
    uint64_t p1 = p0 + 262144ULL;
    assert (prd[0] == static_cast<uint32_t> (p0) && prd[1] == static_cast<uint32_t> (p0 >> 32) && prd[3] == 262143U);
    assert (prd[4] == static_cast<uint32_t> (p1) && prd[5] == static_cast<uint32_t> (p1 >> 32) && prd[7] == 262143U);
    assert (!anyOverlapsData (gHost.civacs));
    assert (rangeCovered (gHost.invalidates, kDataOffset, 524288));

    // hostClearUcd clears both PRDT entries (all 32 bytes).
    assert (hostClearUcd ());
    for (unsigned i = 0; i < 8; ++i) assert (prd[i] == 0);
  }

  // 4. 512 KiB write (direction 1): 2 PRDT entries, civac covers data, invalidate skips data.
  {
    assert (hostClearUcd ());
    gHost.civacs.clear ();
    gHost.invalidates.clear ();
    uint32_t ocs = 15;
    assert (hostSubmit (1, 524288, 1000, &ocs) == kIOReturnSuccess);
    const uint32_t *utrd = reinterpret_cast<const uint32_t *> (gHost.virt);
    assert ((utrd[7] & 0xffffU) == 2);
    assert (rangeCovered (gHost.civacs, kDataOffset, 524288));
    assert (rangeCovered (gHost.invalidates, kUcdOffset + kRspOffset, 512));
    assert (!anyOverlapsData (gHost.invalidates));
  }

  (void) &hostNop;
  (void) &hostQueryRead;
  (void) &hostRead4k;
  (void) &hostLogOpen;
  (void) &hostStoreOpen;
  (void) &hostWrite4k;
  (void) &hostSyncCache;

  puts ("PASS: 2-entry 512 KiB PRDT split, hostClearUcd 32B clear, directional D-cache civac/invalidate");
  return 0;
}
