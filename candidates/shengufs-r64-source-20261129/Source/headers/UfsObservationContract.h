// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef UFS_OBSERVATION_CONTRACT_H
#define UFS_OBSERVATION_CONTRACT_H
#include "UfsPlatformResources.h"
#include <stddef.h>
#include <stdint.h>
namespace UfsObservation {
enum class Level : unsigned { IdsOnly=1, VisibleRoutes=2, AllowedContexts=3 };
enum class Result { Ok, NoAccessPolicy, NoBankPolicy, BadResource, NoSession };
// Policy version zero denotes the absence of an observation policy, not access.
struct Binding {
  bool recognized, diagnosticSupported, takeoverSupported;
  UfsPlatform::Soc soc;
  uint64_t hcBase, hcSize;
  UfsPlatform::Policy policy;
  uint64_t smmuBase, smmuSize;
  unsigned policyVersion;
};
static inline Binding binding(const UfsPlatform::Resources &r, uint64_t base, uint64_t size) {
  return {r.recognized,r.diagnosticSupported,r.takeoverSupported,r.soc,r.hcBase,r.hcSize,
          r.policy,base,size,0};
}
static inline bool sameBinding(const Binding &a, const Binding &b) {
  return a.recognized==b.recognized && a.diagnosticSupported==b.diagnosticSupported &&
    a.takeoverSupported==b.takeoverSupported && a.soc==b.soc && a.hcBase==b.hcBase &&
    a.hcSize==b.hcSize && a.policy==b.policy && a.smmuBase==b.smmuBase &&
    a.smmuSize==b.smmuSize && a.policyVersion==b.policyVersion;
}
static inline bool validLevel(Level l) {
  return l==Level::IdsOnly || l==Level::VisibleRoutes || l==Level::AllowedContexts;
}
// Pure validation of values, not a capability constructor or issuer.
static inline bool validBinding(const Binding &expected, uint64_t current, Level requested,
                                const Binding &actual, uint64_t issued, Level savedRequest, Level granted) {
  return current && current==issued && sameBinding(expected,actual) && validLevel(requested) &&
    validLevel(savedRequest) && requested==savedRequest && validLevel(granted) &&
    static_cast<unsigned>(granted)<=static_cast<unsigned>(requested);
}
// No public constructor, copy or claim-based producer; no bank policy exists.
class ObservationContext final {
  friend struct ThreeIdIssuer;
  const Binding binding_;
  const uint64_t session_;
  const Level requested_, level_;
  const uint32_t sid_[2]; const unsigned sidCount_;
  constexpr ObservationContext(Binding resources, uint64_t session, Level requested, Level level,
                     uint32_t s0, uint32_t s1, unsigned n)
    : binding_(resources), session_(session), requested_(requested), level_(level),
      sid_{s0,s1}, sidCount_(n) {}
  ObservationContext(const ObservationContext &) = delete;
  ObservationContext &operator=(const ObservationContext &) = delete;
public:
  const Binding &resources() const { return binding_; }
  uint64_t base() const { return binding_.smmuBase; }
  uint64_t size() const { return binding_.smmuSize; }
  uint64_t session() const { return session_; }
  Level requested() const { return requested_; }
  Level level() const { return level_; }
  const uint32_t *sids() const { return sid_; }
  unsigned sidCount() const { return sidCount_; }
  const bool *banks() const { return nullptr; }
  size_t bankCount() const { return 0; }
};
struct Issuance { Result result; const ObservationContext *context; };
static inline bool validIssuance(const Issuance &i, const Binding &expected, uint64_t current, Level requested) {
  if (i.result!=Result::Ok || !i.context) return false;
  const auto &c=*i.context;
  return validBinding(expected,current,requested,c.resources(),c.session(),c.requested(),c.level());
}
// No ADT, boot argument, fixture or detected route grants NS-CPU access.
__attribute__((used, noinline, optnone)) static Issuance production(const Binding &, uint64_t, Level) {
  return {Result::NoAccessPolicy, nullptr};
}
}
#endif
