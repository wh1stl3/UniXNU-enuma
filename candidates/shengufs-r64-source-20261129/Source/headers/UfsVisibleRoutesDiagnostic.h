// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef UFS_VISIBLE_ROUTES_DIAGNOSTIC_H
#define UFS_VISIBLE_ROUTES_DIAGNOSTIC_H
#include "UfsObservedSmmuCapture.h"
#include "UfsReuseAdmission.h"
#include "UfsVisibleRouteFields.h"
#ifndef NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC
#define NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC 0
#endif
#if NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC != 0 && NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC != 1
#error NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC must be 0 or 1
#endif
#if defined(UFS_VISIBLE_ROUTES_HOST_TEST) && (defined(__aarch64__) || defined(__arm64__) || defined(KERNEL))
#error VisibleRoutes fixture is host-only, never a target permission
#endif
namespace UfsVisibleRoutes {
constexpr unsigned slots=87, banks=74, maxReads=177;
constexpr unsigned idOffsets[3]={0x20,0x24,0x28};
constexpr uint32_t expectedIds[3]={0x4c017e57,0x6000004a,0x00005111};
constexpr uint64_t session=0x454e554d41565231ULL;
constexpr UfsObservation::Binding binding {true,true,false,UfsPlatform::Soc::Sm8250,
  0x1d84000,0x3000,UfsPlatform::Policy::None,0x15000000,0xd0000,0x20261113};
enum class Result { Denied, BadBinding, AlreadyClaimed, MapFailed, ReadFailed,
                    IdChanged, Complete };
using ObservedSmmu::Word;
struct Attempt { unsigned offset; bool completed; };
// Caller preallocates this storage. No allocation or logging between reads.
struct Cache {
  Word ids[3];
  ObservedSmmu::Table table;
  ObservedSmmuCapture::Breadcrumb breadcrumb;
  Attempt addresses[maxReads];
  unsigned attempted, completed, validCount;
  bool capture_complete;
  Result result;
};
class Session final {
  friend struct Issuer;
  const UfsObservation::Binding binding_;
  const uint64_t identity_;
  constexpr Session():binding_(binding),identity_(session) {}
  Session(const Session &)=delete;
  Session &operator=(const Session &)=delete;
public:
  bool valid(const UfsObservation::Binding &b,uint64_t s) const {
    return s==session && s==identity_ && UfsObservation::sameBinding(b,binding_) &&
      UfsObservation::sameBinding(b,binding);
  }
};
struct Issuer {
  // Ordinary production is unchanged and cannot issue a visible-route session.
  __attribute__((noinline)) static const Session *production(
      const UfsObservation::Binding &,uint64_t) { return nullptr; }
  static const Session *issue(const UfsObservation::Binding &b,uint64_t s,
      UfsPlatform::Bytes board,UfsReuse::AccessProfile profile) {
#if NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC
    // Exact hardware identity, not an FD self-attestation. The fixed FD SHA-256
    // is bound externally in this isolated source/compile evidence only.
    static const char compatible[]="xiaomi,enuma\0qcom,sm8250";
    if (!board.data || board.size!=sizeof(compatible)) return nullptr;
    const auto *p=static_cast<const char *>(board.data);
    for (size_t i=0;i<sizeof(compatible);++i) if (p[i]!=compatible[i]) return nullptr;
    const UfsPlatform::Resources r {b.recognized,b.diagnosticSupported,b.takeoverSupported,
      b.soc,b.hcBase,b.hcSize,b.policy};
    if (s!=session || !UfsObservation::sameBinding(b,binding) ||
        !UfsReuse::validateProfileShape(r,profile).valid) return nullptr;
    static constexpr Session context;
    return &context;
#else
    (void)board; (void)profile; return production(b,s);
#endif
  }
#ifdef UFS_VISIBLE_ROUTES_HOST_TEST
  static const Session *approvedFixture() { static constexpr Session s; return &s; }
#endif
};
// External inline linkage gives one local static across instances AND TUs.
// Never reset. An approved attempt consumes it before map, including map failure.
inline bool claim() {
  static unsigned consumed;
  return !__atomic_exchange_n(&consumed,1U,__ATOMIC_ACQ_REL);
}
static inline void reset(Cache &c) {
  // Do not assign Cache{}: its volatile Breadcrumb would force a table-sized
  // temporary onto the kernel stack. Clear preallocated fields in place.
  for (auto &w:c.ids) w={false,0};
  for (auto &s:c.table.slots) s={};
  c.table.count=slots;
  for (auto &a:c.addresses) a={0,false};
  c.breadcrumb.sample=0; c.breadcrumb.domain=0; c.breadcrumb.stage=0;
  c.breadcrumb.offset=0; c.breadcrumb.attempted=0; c.breadcrumb.completed=0;
  c.attempted=0; c.completed=0; c.validCount=0;
  c.capture_complete=false; c.result=Result::MapFailed;
}
// IHI 0062D.c 9.6.3/9.6.25: exact ID0 has EXIDS=0, SMS=1; EXIDENABLE
// is RAZ/WI. Legacy VALID[31] thus needs NO sCR0 read or invented observation.
// Linux v6.1 arm-smmu.h supplies ID/SMR/S2CR offset facts. A real MMIO abort
// need not return here. This fixed schedule is not a general access capability.
template<class Read32> static bool readWord(Read32 &read,unsigned offset,Word &w,Cache &c) {
  const unsigned n=c.attempted++;
  c.addresses[n]={offset,false};
  uint32_t raw=0;
  // Reuse the existing read/abort breadcrumb primitive, not a second sampler.
  if (!ObservedSmmuCapture::markedRead(c.breadcrumb,0,1,
      offset<0x800?1:2,offset,raw,read)) return false;
  w={true,raw}; c.addresses[n].completed=true; ++c.completed;
  ObservedSmmuCapture::barrier();
  return true;
}
template<class Read32> __attribute__((noinline)) static void capture(Read32 &read,Cache &c) {
  // execute() has reset this preallocated cache before mapping.
  c.result=Result::ReadFailed;
  for (unsigned i=0;i<3;++i) {
    if (!readWord(read,idOffsets[i],c.ids[i],c)) return;
    if (c.ids[i].value!=expectedIds[i]) { c.result=Result::IdChanged; return; }
  }
  // Cache the ENTIRE SMR table first, then read each cached VALID S2CR once.
  for (unsigned i=0;i<slots;++i) {
    if (!readWord(read,0x800+4*i,c.table.slots[i].smr,c)) return;
    if (legacyValid(c.table.slots[i].smr.value)) ++c.validCount;
  }
  for (unsigned i=0;i<slots;++i)
    if (legacyValid(c.table.slots[i].smr.value) &&
        !readWord(read,0xc00+4*i,c.table.slots[i].s2cr,c)) return;
  c.capture_complete=true; c.result=Result::Complete;
}
// Map returns bool; Read32 takes only a relative offset and an output reference.
// Session validation and global claim precede ALL map/read activity.
template<class Map,class Read32> static Result execute(const Session *permit,
    const UfsObservation::Binding &b,uint64_t s,Map &map,Read32 &read,Cache &cache) {
  if (!permit) return Result::Denied;
  if (!permit->valid(b,s)) return Result::BadBinding;
  if (!claim()) return Result::AlreadyClaimed;
  reset(cache);
  if (!map(binding.smmuBase,binding.smmuSize)) return cache.result;
  capture(read,cache); return cache.result;
}
}
#endif
