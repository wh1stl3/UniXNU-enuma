// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ROOT_WARM_DIAGNOSTIC_H
#define ROOT_WARM_DIAGNOSTIC_H
#include "RootWarmInput.h"
#include "UfsReuseAdmission.h"
#include "UfsObservationContract.h"
#ifndef NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC
#define NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC 0
#endif
#if NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC != 0 && NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC != 1
#error Warm capacity switch must be zero or one
#endif
#ifndef NATIVE_UFS_WARM_CAPACITY_CANDIDATE
#define NATIVE_UFS_WARM_CAPACITY_CANDIDATE 0
#endif
#if NATIVE_UFS_WARM_CAPACITY_CANDIDATE != 0 && NATIVE_UFS_WARM_CAPACITY_CANDIDATE != 1
#error Warm capacity candidate switch must be zero or one
#endif
#if NATIVE_UFS_WARM_CAPACITY_CANDIDATE && !NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC
#error Warm capacity issuer requires the independent diagnostic
#endif
namespace UfsWarmDiagnostic {
// Independent recipe identity, not cross-boot permission or a hardware lease.
// External CreateNew protocol binds the final boot+manifest+FD before one boot.
constexpr uint64_t session=0x454e554d41435032ULL;
constexpr uint64_t candidateIdentity=0x5741524d43415032ULL;
constexpr UfsObservation::Binding binding {true,true,false,UfsPlatform::Soc::Sm8250,
  0x1d84000,0x3000,UfsPlatform::Policy::None,0x15000000,0xd0000,0x261114c2};
constexpr uint32_t expectedBlockBytes=4096, expectedBlocks=61880320;
static const char candidateFdSha256[] __attribute__((used))=
  "e524988b8a05f15847ffc991170de8a5e0ead607400421e0835084497a71bf1e";
static const char payloadBindingId[] __attribute__((used))=
  "enuma-warm-capacity-r2-HC-write-DMA-NOP-LU0-RC10-terminal";
struct Request { bool valid; unsigned lun; };
// Strict bounded tokens, adapted from UfsEnumaReadEntry::exactArgument.
// A LU is a user-selected probe destination, NOT verified disk/partition identity.
static inline Request request(const char *args) {
  if (!args) return {false,0};
  bool enabled=false, haveLun=false; unsigned lun=0;
  for (size_t at=0; at<4096;) {
    while (at<4096 && (args[at]==' ' || args[at]=='\t')) ++at;
    if (at==4096) return {false,0};
    if (!args[at]) return {enabled && haveLun,lun};
    size_t begin=at;
    while (at<4096 && args[at] && args[at]!=' ' && args[at]!='\t') ++at;
    if (at==4096) return {false,0};
    const char *p=args+begin; size_t n=at-begin, k=0;
    while (k<n && p[k]!='=') ++k;
    if (UfsPlatform::equal(p,k,"native-ufs-warm-capacity")) {
      if (enabled || n!=k+2 || p[k+1]!='1') return {false,0};
      enabled=true;
    } else if (UfsPlatform::equal(p,k,"native-ufs-warm-lun")) {
      if (haveLun || n==k+1 || n==k) return {false,0};
      haveLun=true;
      for (size_t i=k+1;i<n;++i) {
        if (p[i]<'0' || p[i]>'9') return {false,0};
        lun=lun*10+unsigned(p[i]-'0');
        if (lun>127) return {false,0};
      }
    } else {
      // No other native-UFS branch or persistent-store argument may coexist.
      if ((k>=11 && UfsPlatform::equal(p,11,"native-ufs-")) ||
          UfsPlatform::equal(p,k,"sheng-data-persist") ||
          UfsPlatform::equal(p,k,"sheng-log") ||
          UfsPlatform::equal(p,k,"sheng-log-reserve")) return {false,0};
    }
  }
  return {false,0};
}
static inline bool selected(UfsPlatform::Bytes board, UfsPlatform::Resources r) {
  static const char compatible[]="xiaomi,enuma\0qcom,sm8250";
  if (!board.data || board.size!=sizeof(compatible)) return false;
  const char *p=static_cast<const char *>(board.data);
  for (size_t i=0;i<sizeof(compatible);++i) if (p[i]!=compatible[i]) return false;
  return r.recognized && r.diagnosticSupported && !r.takeoverSupported &&
    r.soc==UfsPlatform::Soc::Sm8250 && r.policy==UfsPlatform::Policy::None &&
    r.hcBase==0x1d84000 && r.hcSize==0x3000;
}
class Session final {
  friend struct Issuer;
  const UfsObservation::Binding binding_;
  const uint64_t session_,candidate_;
  // Scope is immutable: HC writes + DMA NOP and LU0 RC10, no READ10/store.
  const unsigned lun_=0;
  constexpr Session():binding_(binding),session_(session),candidate_(candidateIdentity) {}
  Session(const Session &)=delete;
  Session &operator=(const Session &)=delete;
public:
  bool valid(const UfsObservation::Binding &b,uint64_t s,unsigned lun) const {
    return s==session && s==session_ && candidate_==candidateIdentity && lun==lun_ &&
      UfsObservation::sameBinding(b,binding_) && UfsObservation::sameBinding(b,binding);
  }
};
struct Issuer {
  // Same binding/issuer shape as the reviewed six-read candidate, new identity.
  // FD/boot/manifest authenticity is external; ADT cannot attest firmware bytes.
  __attribute__((noinline)) static const Session *issue(const UfsObservation::Binding &b,
      uint64_t s,UfsPlatform::Bytes board,UfsReuse::AccessProfile profile,unsigned lun) {
#if NATIVE_UFS_WARM_CAPACITY_CANDIDATE
    const UfsPlatform::Resources r {b.recognized,b.diagnosticSupported,b.takeoverSupported,
      b.soc,b.hcBase,b.hcSize,b.policy};
    if (lun || s!=session || !selected(board,r) || !UfsObservation::sameBinding(b,binding) ||
        !UfsReuse::validateProfileShape(r,profile).valid) return nullptr;
    static constexpr Session context;
    return &context;
#else
    (void)board; (void)profile; (void)lun; return production(b,s);
#endif
  }
  static const Session *production(const UfsObservation::Binding &,uint64_t) { return nullptr; }
};
// Local invocation guard only; never claimed as a cross-boot authorization.
// External atomic CreateNew marker is required by the separately pinned template.
inline bool claim() {
  static unsigned consumed;
  return !__atomic_exchange_n(&consumed,1U,__ATOMIC_ACQ_REL);
}
static inline UfsObservation::Binding actualBinding(UfsPlatform::Resources r) {
  const auto board=UfsReuse::validateProfileShape(r,UfsReuse::candidateProfile());
  auto actual=UfsObservation::binding(r,board.smmuBase,board.smmuSize);
  actual.policyVersion=binding.policyVersion;
  return actual;
}
}
#endif
