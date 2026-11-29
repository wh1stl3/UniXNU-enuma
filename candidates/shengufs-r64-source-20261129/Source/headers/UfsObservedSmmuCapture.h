// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef UFS_OBSERVED_SMMU_CAPTURE_H
#define UFS_OBSERVED_SMMU_CAPTURE_H
#include "UfsObservedSmmu.h"
#include "UfsObservationContract.h"
namespace ObservedSmmuCapture {
using namespace ObservedSmmu;
using UfsObservation::Level;
enum class Phase : unsigned { Empty, Ids, Routes, Contexts };
struct Inputs { uint64_t aperture, source, capture; const uint32_t *sids; unsigned sidCount;
                const bool *allowed; size_t allowCount; };
struct Snapshot {
  Record records[3+256+6]; unsigned count, s2banks; uint32_t scr0;
  Geometry geometry; Table table; Routes routes; ObservedBypassIdentity observed; Phase phase;
};
// One preallocated record, not crash persistence or a synchronous-abort handler.
struct Breadcrumb { volatile uint32_t sample, domain, stage, offset, attempted, completed; };
static inline void barrier() {
#if defined(__aarch64__)
  __asm__ volatile("dsb sy" ::: "memory");
#else
  __asm__ volatile("" ::: "memory");
#endif
}
template<class Load> static bool markedRead(Breadcrumb &b, unsigned sample, unsigned domain, unsigned stage,
                                            uint64_t off, uint32_t &value, Load &load) {
  if (off > UINT32_MAX || (off & 3)) return false;
  b.completed=0; b.sample=sample; b.domain=domain; b.stage=stage; b.offset=static_cast<uint32_t>(off);
  b.attempted=1; barrier();
  if (!load(off,value)) return false;
  barrier(); b.completed=1; barrier(); return true;
}
template<class Read> static Status idsOnly(Read &read, const Inputs &in, Snapshot &s) {
  s = {};
  if (!in.source || !in.capture || !inside(0x28,in.aperture)) return Status::Failure;
  Word id[3] {}; const uint64_t offsets[] = {0x20,0x24,0x28};
  for (unsigned i=0;i<3;++i) {
    uint32_t v=0; if (!read(Level::IdsOnly,offsets[i],v)) return Status::Unknown;
    id[i]={true,v}; s.records[s.count++]={offsets[i],id[i]};
  }
  Status e=decodeGeometry(id[0],id[1],id[2],in.aperture,128,s.geometry);
  if (e!=Status::Observed) return e;
  s.s2banks=(id[1].value>>16)&255;
  if (s.s2banks>=s.geometry.banks) return Status::Failure;
  s.phase=Phase::Ids; return Status::Observed;
}
template<class Read> static Status visibleRoutes(Read &read,const Inputs &in,Snapshot &s) {
  if (s.phase!=Phase::Ids || !in.sids || !in.sidCount || in.sidCount>2) return Status::Failure;
  uint32_t value=0; if (!read(Level::VisibleRoutes,0,value)) return Status::Unknown;
  s.scr0=value; if (value & (1U<<3)) return Status::Failure;
  for (unsigned i=0;i<s.geometry.slots;++i) {
    uint64_t off=0x800+4U*i; if (!read(Level::VisibleRoutes,off,value)) return Status::Unknown;
    Word smr {true,value}; s.records[s.count++]={off,smr};
    if (value&0x80000000U) { off=0xc00+4U*i;
      if (!read(Level::VisibleRoutes,off,value)) return Status::Unknown;
      s.records[s.count++]={off,{true,value}};
    }
  }
  RecordReader r {s.records,s.count,0};
  Status e=collectVisibleStreams(r,s.geometry,s.table); if(e!=Status::Observed) return e;
  e=resolveExactStreams(s.geometry,s.table,in.sids,in.sidCount,s.routes);
  if(e==Status::Observed) s.phase=Phase::Routes;
  return e;
}
template<class Read> static Status allowedContexts(Read &read,const Inputs &in,Snapshot &s) {
  if (s.phase!=Phase::Routes || !in.allowed || !in.allowCount) return Status::Failure;
  const Geometry &g=s.geometry;
  for(unsigned i=0;i<s.routes.count;++i) {
    unsigned b=s.routes.entries[i].bank;
    if(!b || b<s.s2banks || b>=g.banks || b>=in.allowCount || !in.allowed[b] ||
       !inside(0x1000+4U*b,g.aperture) || !inside(0x1800+4U*b,g.aperture) ||
       !inside(uint64_t(g.pages+b)*4096,g.aperture)) return Status::Failure;
  }
  for(unsigned i=0;i<s.routes.count;++i) {
    unsigned b=s.routes.entries[i].bank;
    const uint64_t offsets[]={0x1000+4U*b,0x1800+4U*b,uint64_t(g.pages+b)*4096};
    for(uint64_t off:offsets) { uint32_t v=0; if(!read(Level::AllowedContexts,off,v)) return Status::Unknown;
      s.records[s.count++]={off,{true,v}}; }
  }
  RecordReader r{s.records,s.count,0};
  Status e=collectAllowedContexts(r,g,s.routes,in.allowed,in.allowCount,in.source,in.capture,s.observed);
  if(e==Status::Observed) s.phase=Phase::Contexts;
  return e;
}
// Compatibility for the earlier synthetic host fixture; production uses stages.
template<class Read> static Status sample(Read &read,const Inputs &in,Snapshot &s) {
  if (!in.allowed || !in.allowCount) return Status::Failure;
  auto stageRead=[&](Level,uint64_t off,uint32_t &v) { return read(off,v); };
  Status e=idsOnly(stageRead,in,s); if(e!=Status::Observed) return e;
  e=visibleRoutes(stageRead,in,s); if(e!=Status::Observed) return e;
  return allowedContexts(stageRead,in,s);
}
static inline bool equal(const Snapshot &a,const Snapshot &b) {
  if(a.phase!=b.phase || a.scr0!=b.scr0 || a.count!=b.count || a.s2banks!=b.s2banks) return false;
  for(unsigned i=0;i<a.count;++i)
    if(a.records[i].offset!=b.records[i].offset || a.records[i].word.value!=b.records[i].word.value) return false;
  return true;
}
}
#endif
