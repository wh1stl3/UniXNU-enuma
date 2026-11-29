// SPDX-License-Identifier: BSD-2-Clause-Patent
// Offline contract validation only. No producer of these claims exists on enuma.
#ifndef UFS_ENUMA_READ_CONTRACT_H
#define UFS_ENUMA_READ_CONTRACT_H
#include <stddef.h>
#include <stdint.h>

#ifndef NATIVE_UFS_ENUMA_HCI30_LEGACY
#define NATIVE_UFS_ENUMA_HCI30_LEGACY 0
#endif
#if NATIVE_UFS_ENUMA_HCI30_LEGACY != 0 && NATIVE_UFS_ENUMA_HCI30_LEGACY != 1
#error NATIVE_UFS_ENUMA_HCI30_LEGACY must be 0 or 1
#endif

namespace UfsEnumaRead {
enum class Error { Ok, NoContract, Boot, Resource, Stream, Mapping, Retention,
                   Lun, Expected, Dma, Overlap, Evidence, Access, Layout };
enum class AddressRule { Unknown, Identity, Linear };
enum class CacheRule { Unknown, ExplicitMaintenance };
enum class Translation { Unknown, Stage1 };
struct Range { uint64_t base, length; };
struct Board {
  Range hc, gcc, smmu;
  uint32_t sid, sidMask, cb, sidBits, deviceBits, physicalBits;
  CacheRule cache;
  uint32_t cacheLineBytes;
};
struct Mapping {
  uint64_t boot;
  uint32_t sid, cb;
  Translation stage;
  AddressRule rule;
  Range device, physical;
  bool read, write, pageTablesRetained;
};
struct Lifetime {
  uint64_t boot;
  bool controllerExclusive, streamExclusive, mappingRetained, oldBackingRetained,
       oldProducersExcluded, dmaExclusionEstablishedBeforeAllocator;
  const Range *oldPhysical;
  size_t oldCount;
};
struct Profile {
  uint64_t boot;
  Board board;
  Mapping mapping;
  Lifetime lifetime;
  uint32_t lun, blockSize, lastBlock, readBlock;
  const uint8_t *expected;
  size_t expectedBytes;
  bool lunBound;
};
struct ActualDma { uint64_t va, pa, device, bytes; };
enum class Access { Unknown, Attested };
enum class Layout { Unknown, Hci21, Hci30Legacy };
// A compiled layout is not evidence of board access, ownership or DMA safety.
static inline Layout selectLayout (uint32_t version) {
  if (version == 0x210) return Layout::Hci21;
#if NATIVE_UFS_ENUMA_HCI30_LEGACY
  if (version == 0x300) return Layout::Hci30Legacy;
#endif
  return Layout::Unknown;
}
struct SelectedController { uint64_t base, size; bool sm8250; };
// Data-only fixture/check input. This is NOT an admission token.
struct BindingFacts {
  uint64_t issuedBoot;
  SelectedController controller;
  Access access;
  Layout layout;
  uint32_t observedVersion;
  const void *sourceEvidence;
  const void *mappingBackingEvidence;
};
// No issuer exists. Construction, copy and assignment are unavailable even to
// Profile/BindingFacts callers. Any future issuer requires separate review.
class AdmittedContext final {
  const Profile profile_;
  const BindingFacts binding_;
  AdmittedContext() = delete;
  AdmittedContext(const AdmittedContext &) = delete;
  AdmittedContext &operator=(const AdmittedContext &) = delete;
public:
  const Profile &profile() const { return profile_; }
  const BindingFacts &binding() const { return binding_; }
};

static inline bool validRange (Range r) { return r.length && r.base <= UINT64_MAX - (r.length - 1); }
static inline bool contains (Range outer, Range inner) {
  return validRange (outer) && validRange (inner) && inner.base >= outer.base &&
         inner.base - outer.base <= outer.length && inner.length <= outer.length - (inner.base - outer.base);
}
static inline bool overlaps (Range a, Range b) {
  return validRange (a) && validRange (b) && a.base <= b.base + b.length - 1 && b.base <= a.base + a.length - 1;
}
static inline bool fits (Range r, uint32_t bits) {
  return validRange (r) && bits && bits <= 64 &&
         (bits == 64 || (r.base + r.length - 1) < (uint64_t (1) << bits));
}
static inline Error preflight (const Profile *p) {
  if (!p) return Error::NoContract;
  const Board &b = p->board; const Mapping &m = p->mapping; const Lifetime &l = p->lifetime;
  if (!p->boot || p->boot != m.boot || p->boot != l.boot) return Error::Boot;
  if (!validRange (b.hc) || !validRange (b.gcc) || !validRange (b.smmu) ||
      b.cache != CacheRule::ExplicitMaintenance || b.cacheLineBytes != 64 || !b.physicalBits || b.physicalBits > 64 ||
      !b.deviceBits || b.deviceBits > 64) return Error::Resource;
  if (!b.sidBits || b.sidBits > 31 || b.sid >= (uint32_t (1) << b.sidBits) ||
      b.sidMask || m.sid != b.sid || m.cb != b.cb) return Error::Stream;
  if (m.stage != Translation::Stage1 || (m.rule != AddressRule::Identity && m.rule != AddressRule::Linear) ||
      !m.read || !m.write || !m.pageTablesRetained || !validRange (m.device) || !validRange (m.physical) ||
      m.device.length != m.physical.length || (m.rule == AddressRule::Identity && m.device.base != m.physical.base) ||
      !fits (m.device, b.deviceBits) || !fits (m.physical, b.physicalBits)) return Error::Mapping;
  if (!l.controllerExclusive || !l.streamExclusive || !l.mappingRetained || !l.oldBackingRetained ||
      !l.oldProducersExcluded || !l.dmaExclusionEstablishedBeforeAllocator ||
      !l.oldPhysical || !l.oldCount || l.oldCount > 128) return Error::Retention;
  for (size_t i = 0; i < l.oldCount; ++i) if (!validRange (l.oldPhysical[i])) return Error::Retention;
  // UFS well-known LUNs are excluded; a producer must bind an ordinary LU.
  if (!p->lunBound || p->lun > 0x7f || p->lastBlock == UINT32_MAX || p->readBlock > p->lastBlock) return Error::Lun;
  if (!p->expected || !p->blockSize || p->blockSize > 4096 || (p->blockSize & 3) ||
      p->expectedBytes != p->blockSize) return Error::Expected;
  return Error::Ok;
}
static inline Error validateDma (const Profile *p, ActualDma d) {
  Error e = preflight (p); if (e != Error::Ok) return e;
  // Complete UTRL, command/response/PRDT and data allocation of RootTransportLayout.
  constexpr uint64_t total = 8192 + 131072;
  Range physical {d.pa, d.bytes}, device {d.device, d.bytes}, virt {d.va, d.bytes};
  if (d.bytes != total || !d.va || !d.pa || (d.va & 4095) || (d.pa & 4095) || (d.device & 4095) ||
      !validRange (virt) || !fits (physical, p->board.physicalBits) || !fits (device, p->board.deviceBits) ||
      !contains (p->mapping.physical, physical) || !contains (p->mapping.device, device) ||
      d.pa - p->mapping.physical.base != d.device - p->mapping.device.base ||
      (p->mapping.rule == AddressRule::Identity && d.pa != d.device)) return Error::Dma;
  for (size_t i = 0; i < p->lifetime.oldCount; ++i)
    if (overlaps (physical, p->lifetime.oldPhysical[i])) return Error::Overlap;
  return Error::Ok;
}
static inline Error validateBinding (const Profile &p, const BindingFacts &b,
                                     uint64_t independentBoot, SelectedController actual) {
  Error e=preflight(&p); if(e!=Error::Ok) return e;
  if(!independentBoot || b.issuedBoot!=independentBoot || p.boot!=independentBoot) return Error::Boot;
  if(!b.sourceEvidence || !b.mappingBackingEvidence) return Error::Evidence;
  if(!actual.sm8250 || !b.controller.sm8250 || !actual.base || !actual.size ||
     actual.base!=b.controller.base || actual.size!=b.controller.size ||
     p.board.hc.base!=actual.base || p.board.hc.length!=actual.size) return Error::Resource;
  if(b.access!=Access::Attested) return Error::Access;
  if(b.layout==Layout::Unknown || selectLayout(b.observedVersion)!=b.layout) return Error::Layout;
  return Error::Ok;
}
}
#endif
