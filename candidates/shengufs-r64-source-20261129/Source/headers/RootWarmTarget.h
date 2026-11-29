// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real ABI primitives for SM8250 warm takeover and isolated capacity diagnostics.
#if NATIVE_UFS_WARM_TARGET_BACKEND && !NATIVE_UFS_OBSERVATION_ONLY
#if !defined(__arm64__) || NATIVE_UFS_WARM_HOST_FIXTURE
#error Real target backend requires ARM64 and excludes host fixtures
#endif
extern "C" {
extern unsigned long gPhysBase, gPhysSize;
}
static_assert (offsetof (boot_args, physBase) == 0x10 &&
               offsetof (boot_args, memSize) == 0x18 &&
               offsetof (boot_args, topOfKernelData) == 0x20,
               "XNU arm64 boot_args ABI mismatch");

struct UfsWarmTarget {
  const UfsPlatform::Resources selected;
  const UfsReuse::CandidateResources board;
  IOByteCount physicalBytes = 0;
  static UfsReuse::CandidateResources selectBoard (const UfsPlatform::Resources &r) {
    if (r.recognized && r.takeoverSupported && r.soc == UfsPlatform::Soc::Sm8250 &&
        r.policy == UfsPlatform::Policy::Sm8250Warm &&
        r.hcBase == 0x01d84000ULL && r.hcSize == 0x3000) {
      return {true, r.hcBase, r.hcSize, 0x100000ULL, 0x78000ULL, 0x15000000ULL, 0xd0000ULL};
    }
    return UfsReuse::validateProfileShape (r, UfsReuse::candidateProfile ());
  }
  explicit UfsWarmTarget (UfsPlatform::Resources resources) :
    selected (resources), board (selectBoard (resources)) {}
  UfsPlatform::Resources resources () { return selected; }
  __attribute__((noinline)) uintptr_t mapController (uint64_t base, uint64_t bytes) {
    if (!board.valid || base != board.hcBase || bytes != board.hcSize) return 0;
    return mapPhys (base, bytes, gHost.hcMap);
  }
  __attribute__((noinline)) bool mapSmmu () {
    if (!board.valid) return false;
    gHost.smmu = mapPhys (board.smmuBase, board.smmuSize, gHost.smmuMap);
    return gHost.smmu && !(gHost.smmu & 3);
  }
  uint64_t aperture () { return board.smmuSize; }
  unsigned accessibleSlots () { return 128; } // decoder refuses larger tables, never truncates
  __attribute__((noinline)) bool readSmmu (unsigned offset, bool, uint32_t &raw) {
    if (!gHost.smmu || (offset & 3) || !ObservedSmmu::inside (offset, board.smmuSize)) return false;
    raw = read32 (gHost.smmu, offset); // strictly read-only 32-bit MMIO; never writes SMR/S2CR/CB
    return true;
  }
  __attribute__((noinline)) UfsDmaOwnership dmaOwnership (uint64_t oldUtrl, uint64_t oldUtmrl) {
    UfsDmaOwnership out {};
    out.oldUtrl = oldUtrl;
    out.oldUtmrl = oldUtmrl;
    out.bankCount = sizeof (kEnumaDramBanks) / sizeof (kEnumaDramBanks[0]);
    for (unsigned i = 0; i < out.bankCount; ++i) {
      out.banks[i] = kEnumaDramBanks[i];
    }
    if (!PE_state.initialized || !PE_state.bootArgs) {
      out.invalidReason = "PE_state.bootArgs unavailable";
      return out;
    }
    const auto *args = static_cast<const boot_args *> (PE_state.bootArgs);
    if (args->Revision < kBootArgsRevision || args->Version != kBootArgsVersion2 ||
        !args->physBase || (args->physBase & 4095ULL) ||
        args->memSize < 0x10000000ULL || args->physBase > UINT64_MAX - args->memSize) {
      out.invalidReason = "boot_args owned window invalid";
      return out;
    }
    const uint64_t physBase = static_cast<uint64_t> (gPhysBase);
    const uint64_t physSize = static_cast<uint64_t> (gPhysSize);
    const uint64_t expectedSize = ((args->physBase + args->memSize) & ~4095ULL) - args->physBase;
    if (physBase != args->physBase || physSize != expectedSize ||
        physSize < 0x10000000ULL || (physSize & 4095ULL)) {
      out.invalidReason = "gPhysBase/gPhysSize boot_args mismatch";
      return out;
    }
    if (args->topOfKernelData <= physBase ||
        args->topOfKernelData > physBase + physSize ||
        args->topOfKernelData > UINT64_MAX - 4095ULL) {
      out.invalidReason = "boot_args topOfKernelData out of bounds";
      return out;
    }
    const uint64_t usableBase = (args->topOfKernelData + 4095ULL) & ~4095ULL;
    if (usableBase < physBase || usableBase >= physBase + physSize ||
        (physBase + physSize) - usableBase < kDmaBytes) {
      out.invalidReason = "usable XNU dynamic window exhausted";
      return out;
    }
    out.owned = {physBase, physSize};
    out.usable = {usableBase, (physBase + physSize) - usableBase};

    IORegistryEntry *chosen = IORegistryEntry::fromPath ("IODeviceTree:/chosen");
    if (!chosen) {
      out.invalidReason = "ADT /chosen missing";
      return out;
    }
    const UfsPlatform::Bytes chosenWin = ufsProperty (chosen, "darwinboot-memory-size");
    if (!chosenWin.data || chosenWin.size != 8 ||
        UfsPlatform::little (static_cast<const unsigned char *> (chosenWin.data), 8) != args->memSize) {
      chosen->release ();
      out.invalidReason = "ADT darwinboot-memory-size mismatch";
      return out;
    }
    IORegistryEntry *memMap = chosen->childFromPath ("memory-map", gIODTPlane);
    chosen->release ();
    if (!memMap) {
      out.invalidReason = "ADT /chosen/memory-map missing";
      return out;
    }
    static const char *const kMapKeys[] = {
      "RAMDisk", "PackedRAMDisk", "TrustCache", "GpuAddon", "RootPolicies"
    };
    for (unsigned i = 0; i < sizeof (kMapKeys) / sizeof (kMapKeys[0]); ++i) {
      OSObject *rawProp = memMap->getProperty (kMapKeys[i]);
      if (!rawProp) continue;
      OSData *data = OSDynamicCast (OSData, rawProp);
      if (!data || data->getLength () != 16) {
        memMap->release ();
        out.invalidReason = "ADT /chosen/memory-map malformed";
        return out;
      }
      const auto *bytes = static_cast<const unsigned char *> (data->getBytesNoCopy ());
      const uint64_t pa = UfsPlatform::little (bytes, 8);
      const uint64_t len = UfsPlatform::little (bytes + 8, 8);
      if ((pa != 0 || len != 0) && (!pa || !len || !out.addExcluded (pa, len))) {
        memMap->release ();
        out.invalidReason = "ADT /chosen/memory-map range invalid";
        return out;
      }
    }
    memMap->release ();

    IORegistryEntry *resMem = IORegistryEntry::fromPath ("IODeviceTree:/reserved-memory");
    if (resMem) {
      bool ok = UfsPlatform::twoCells (ufsProperty (resMem, "#address-cells")) &&
                UfsPlatform::twoCells (ufsProperty (resMem, "#size-cells"));
      OSIterator *it = ok ? resMem->getChildIterator (gIODTPlane) : nullptr;
      if (!it) ok = false;
      unsigned seen = 0;
      OSObject *obj = nullptr;
      while (ok && it && (obj = it->getNextObject ()) != nullptr) {
        IORegistryEntry *child = OSDynamicCast (IORegistryEntry, obj);
        if (!child || ++seen > 64) { ok = false; break; }
        const UfsPlatform::Bytes reg = ufsProperty (child, "reg");
        if (!reg.data || reg.size < 16 || (reg.size & 15U) != 0) {
          ok = false; // size-only dynamic or malformed reserved-memory child fails closed
          break;
        }
        const auto *bytes = static_cast<const unsigned char *> (reg.data);
        for (size_t off = 0; off < reg.size; off += 16) {
          const uint64_t rBase = UfsPlatform::little (bytes + off, 8);
          const uint64_t rLen = UfsPlatform::little (bytes + off + 8, 8);
          if (!out.addExcluded (rBase, rLen)) { ok = false; break; }
        }
      }
      if (it) it->release ();
      resMem->release ();
      if (!ok) {
        out.invalidReason = "ADT /reserved-memory malformed or dynamic";
        return out;
      }
    }

    const uint64_t fbBase = static_cast<uint64_t> (PE_state.video.v_baseAddr);
    if (fbBase != 0) {
      const uint64_t fbRow = static_cast<uint64_t> (PE_state.video.v_rowBytes);
      const uint64_t fbHeight = static_cast<uint64_t> (PE_state.video.v_height);
      if (!fbRow || !fbHeight || fbRow > UINT64_MAX / fbHeight ||
          !out.addExcluded (fbBase, fbRow * fbHeight)) {
        out.invalidReason = "PE_state.video range invalid";
        return out;
      }
    }
    if (oldUtrl != 0 && !out.addExcluded (oldUtrl, 1024ULL)) {
      out.invalidReason = "predecessor UTRL range invalid";
      return out;
    }
    if (oldUtmrl != 0 && !out.addExcluded (oldUtmrl, 256ULL)) {
      out.invalidReason = "predecessor UTMRL range invalid";
      return out;
    }
    out.valid = true;
    out.invalidReason = nullptr;
    return out;
  }
  __attribute__((noinline)) bool allocate () {
    // Called only after BOTH TR/TM lists stopped/read back and owned window prechecked.
    // Allocation is retained permanently in gHost on every path, including fatal IS poison.
    gHost.dma = IOBufferMemoryDescriptor::inTaskWithOptions (
      kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) |
      static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
      static_cast<IOOptionBits> (kIOMemoryMapperNone), kDmaBytes, 4096);
    if (!gHost.dma) return false;
    gHost.lock = IOLockAlloc ();
    if (!gHost.lock) return false; // retain allocation, including failure paths
    gHost.virt = static_cast<uint8_t *> (gHost.dma->getBytesNoCopy ());
    gHost.phys = gHost.dma->getPhysicalSegment (0, &physicalBytes, kIOMemoryMapperNone);
    return true; // shared function validates full segment/VA/PA/widths/ownership before zero
  }
  uint64_t contiguous () { return physicalBytes; }
  void sleepMs (unsigned ms) { IOSleep (ms); }
};
#endif
