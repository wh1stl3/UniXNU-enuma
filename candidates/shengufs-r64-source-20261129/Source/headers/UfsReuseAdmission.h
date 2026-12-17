// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef NATIVE_UFS_REUSE_ADMISSION_H
#define NATIVE_UFS_REUSE_ADMISSION_H
#include "UfsPlatformResources.h"

namespace UfsReuse {
enum class HcLayout { Unknown, Hci21 };
enum class SmmuLayout { Unknown, V2_4k };
enum class GccLayout { Unknown, Sm8250 };
enum class Verdict { Incomplete, Refused, ObservedReuseShape };
enum class Domain { None, Gcc, Hc, Smmu };
// Software collection steps only: Complete is NOT DMA completion.
enum class Step { None, Gcc, Hc, Id, Table, Complete };
enum class Reason { None, Profile, Read, Power, Clock, Version, Geometry, Busy,
                    Fatal, NotReady, NoMatch, Multiple, Masked, Shared, Bypass, Changed };
struct AccessProfile {
  HcLayout hcLayout;
  SmmuLayout smmuLayout;
  GccLayout gccLayout;
  uint64_t gccBase, gccSize, smmuBase, smmuSize;
};
// Candidate metadata, NOT established physical-access eligibility.
static inline AccessProfile candidateProfile ()
{ return {HcLayout::Hci21,SmmuLayout::V2_4k,GccLayout::Sm8250,0x100000,0x78000,0x15000000,0xd0000}; }
struct CandidateResources {
  const bool valid;
  const uint64_t hcBase, hcSize, gccBase, gccSize, smmuBase, smmuSize;
};
static inline CandidateResources validateProfileShape (const UfsPlatform::Resources &r, AccessProfile p)
{
  bool valid=r.recognized && r.diagnosticSupported && !r.takeoverSupported &&
    r.soc==UfsPlatform::Soc::Sm8250 && r.hcBase==0x1d84000 && r.hcSize==0x3000 &&
    p.hcLayout==HcLayout::Hci21 && p.smmuLayout==SmmuLayout::V2_4k && p.gccLayout==GccLayout::Sm8250 &&
    p.gccBase==0x100000 && p.gccSize==0x78000 && p.smmuBase==0x15000000 && p.smmuSize==0xd0000 &&
    r.hcBase<=UINT64_MAX-r.hcSize && p.gccBase<=UINT64_MAX-p.gccSize && p.smmuBase<=UINT64_MAX-p.smmuSize;
  return {valid,r.hcBase,r.hcSize,p.gccBase,p.gccSize,p.smmuBase,p.smmuSize};
}
struct Stream {
  uint32_t slot=UINT32_MAX, bank=UINT32_MAX, references=0, cbar=0, cba2r=0, sctlr=0;
  bool slotKnown=false, bankKnown=false, referencesKnown=false;
  unsigned contextMask=0;
};
struct Snapshot {
  uint32_t gcc[4]={}, hc[14]={}, global[4]={}; // global: sCR0, IDR0/1/2 ONLY
  unsigned gccMask=0, hcMask=0, globalMask=0, smrRead=0, s2crRead=0;
  uint32_t count=0, banks=0, pages=0, s2banks=0;
  uint32_t smr[128]={}, s2cr[128]={};
  Stream stream[2];
  Step completed=Step::None;
};
struct Observation {
  Snapshot first, second;
  Verdict verdict=Verdict::Incomplete;
  Reason reason=Reason::None;
  unsigned stage=0;
  Domain domain=Domain::None;
  uint32_t offset=0, raw=0;
  bool rawRead=false;
};
// SM8250 offsets, deliberately independent of SM8550 GccUfs.h.
// Linux v6.1 gcc-sm8250.c / gdsc.c / clk-branch.c at 830b3c68...
static constexpr uint32_t gccOffsets[4]={0x77004,0x77010,0x77018,0x770cc};
static constexpr uint32_t hcOffsets[14]={0x00,0x08,0x20,0x24,0x30,0x34,0x50,0x54,0x58,0x60,0x70,0x74,0x78,0x80};
static constexpr uint32_t globalOffsets[4]={0x00,0x20,0x24,0x28};
static constexpr uint16_t candidates[2]={0xe0,0x4e0}; // NOT established routes
// Linux v6.1 arm-smmu.h field facts. EXIDS capability != EXIDENABLE mode.
static constexpr uint32_t id0S1ts=1U<<30, id0Sms=1U<<27, id0Exids=1U<<8;
static constexpr uint32_t cr0ExidEnable=1U<<3, id1Page64k=1U<<31, id2Ptfs4k=1U<<12;
static inline const char *reasonText (Reason reason)
{
  switch(reason) {
    case Reason::None: return "visible shape only";
    case Reason::Profile: return "invalid candidate profile shape";
    case Reason::Read: return "bounded read incomplete";
    case Reason::Power: return "GCC GDSC PWR_ON clear";
    case Reason::Clock: return "GCC enable/CLK_OFF refused";
    case Reason::Version: return "unsupported HC version";
    case Reason::Geometry: return "unsupported SMMU mode/geometry";
    case Reason::Busy: return "request outstanding";
    case Reason::Fatal: return "HC IS fatal status";
    case Reason::NotReady: return "HC not ready";
    case Reason::NoMatch: return "candidate stream absent";
    case Reason::Multiple: return "multiple matches";
    case Reason::Masked: return "masked match";
    case Reason::Shared: return "visible context shared";
    case Reason::Bypass: return "unsupported bypass shape";
    case Reason::Changed: return "snapshot changed";
  }
  return "unknown";
}
static inline bool fail(Observation &o,Reason reason,Domain domain,uint32_t offset,uint32_t raw,bool read=true)
{
  o.reason=reason; o.domain=domain; o.offset=offset; o.raw=raw; o.rawRead=read;
  o.verdict=reason==Reason::Profile || reason==Reason::Read || reason==Reason::Version ||
    reason==Reason::Geometry || reason==Reason::Changed ? Verdict::Incomplete : Verdict::Refused;
  return false;
}
template<class Read32>
static bool boundedRead(Read32 read,uint64_t span,unsigned offset,uint32_t &value,Observation &o,Domain domain)
{
  if((offset&3) || span<4 || offset>span-4 || !read(offset,value))
    return fail(o,Reason::Read,domain,offset,0,false);
  return true;
}
template<class ReadGcc,class ReadHC,class ReadSmmu>
static bool capture(ReadGcc gcc,ReadHC hc,ReadSmmu smmu,const CandidateResources &r,Snapshot &s,Observation &o)
{
  // No HC/SMMU reads on ANY failing GCC branch. Repeated for snapshot two.
  for(unsigned i=0;i<4;++i) {
    if(!boundedRead(gcc,r.gccSize,gccOffsets[i],s.gcc[i],o,Domain::Gcc)) return false;
    s.gccMask|=1U<<i;
    if(i==0) {
      if(!(s.gcc[i]&(1U<<31))) return fail(o,Reason::Power,Domain::Gcc,gccOffsets[i],s.gcc[i]);
    } else if(!(s.gcc[i]&1) || (s.gcc[i]&(1U<<31))) {
      // HWCG bit1 never excuses CLK_OFF in this strict diagnostic.
      return fail(o,Reason::Clock,Domain::Gcc,gccOffsets[i],s.gcc[i]);
    }
  }
  s.completed=Step::Gcc;
  if(!boundedRead(hc,r.hcSize,0x08,s.hc[1],o,Domain::Hc)) return false;
  s.hcMask|=1U<<1;
  if(s.hc[1]!=0x210) {
    if(s.hc[1]!=0x300) return fail(o,Reason::Version,Domain::Hc,0x08,s.hc[1]);
    uint32_t hwVer=0;
    if(!boundedRead(hc,r.hcSize,0x0e4,hwVer,o,Domain::Hc)) return false;
    if(hwVer==0 || hwVer==UINT32_MAX || ((hwVer>>28)&15U)!=2)
      return fail(o,Reason::Version,Domain::Hc,0x0e4,hwVer);
  }
  for(unsigned i=0;i<14;++i) {
    if(i!=1) {
      if(!boundedRead(hc,r.hcSize,hcOffsets[i],s.hc[i],o,Domain::Hc)) return false;
      s.hcMask|=1U<<i;
    }
  }
  if(s.hc[2]&0x71880) return fail(o,Reason::Fatal,Domain::Hc,0x20,s.hc[2]);
  if(s.hc[8] || s.hc[12]) return fail(o,Reason::Busy,Domain::Hc,s.hc[8]?0x58:0x78,s.hc[8]?s.hc[8]:s.hc[12]);
  if(s.hc[5]!=1) return fail(o,Reason::NotReady,Domain::Hc,0x34,s.hc[5]);
  if((s.hc[4]&15)!=15) return fail(o,Reason::NotReady,Domain::Hc,0x30,s.hc[4]);
  if(s.hc[9]>1) return fail(o,Reason::NotReady,Domain::Hc,0x60,s.hc[9]);
  if(s.hc[13]>1) return fail(o,Reason::NotReady,Domain::Hc,0x80,s.hc[13]);
  s.completed=Step::Hc;
  for(unsigned i=0;i<4;++i) {
    if(!boundedRead(smmu,r.smmuSize,globalOffsets[i],s.global[i],o,Domain::Smmu)) return false;
    s.globalMask|=1U<<i;
  }
  uint32_t cr0=s.global[0],id0=s.global[1],id1=s.global[2],id2=s.global[3];
  s.count=id0&255; s.banks=id1&255; s.s2banks=(id1>>16)&255;
  s.pages=1U<<(((id1>>28)&7)+1);
  // Require stage1 + stream matching, not an unexplained high-bit equality.
  // Other advertised capabilities (S2TS/NTS/CTTW/interrupts etc.) are not vetoes.
  if(!(id0&id0S1ts) || !(id0&id0Sms) || !s.count || s.count>128)
    return fail(o,Reason::Geometry,Domain::Smmu,0x20,id0);
  // Legacy mode uses SMR.VALID[31]. Extended mode instead uses S2CR.EXIDVALID;
  // it is not implemented here. Capability alone is accepted if mode is off.
  if(cr0&cr0ExidEnable) return fail(o,Reason::Geometry,Domain::Smmu,0x00,cr0);
  unsigned sidBits=(id0&id0Exids)?16:((id0>>9)&15);
  if(sidBits<11) return fail(o,Reason::Geometry,Domain::Smmu,0x20,id0);
  if((id1&id1Page64k) || !s.banks || s.banks>128 || s.s2banks>=s.banks || s.pages>128 ||
     uint64_t(s.pages+s.banks)*4096>r.smmuSize)
    return fail(o,Reason::Geometry,Domain::Smmu,0x24,id1);
  if(!(id2&id2Ptfs4k)) return fail(o,Reason::Geometry,Domain::Smmu,0x28,id2);
  // IAS/OAS/UBS encodings0..5 supported; no actual DMA extent is admitted.
  // Additional PTFS16K/64K and VMID16 capabilities do not change this 4K layout.
  for(unsigned shift=0;shift<=8;shift+=4)
    if(((id2>>shift)&15)>5) return fail(o,Reason::Geometry,Domain::Smmu,0x28,id2);
  s.completed=Step::Id;
  for(unsigned i=0;i<s.count;++i) {
    if(!boundedRead(smmu,r.smmuSize,0x800+4*i,s.smr[i],o,Domain::Smmu)) return false;
    ++s.smrRead;
    if(!boundedRead(smmu,r.smmuSize,0xc00+4*i,s.s2cr[i],o,Domain::Smmu)) return false;
    ++s.s2crRead;
  }
  s.completed=Step::Table;
  for(unsigned c=0;c<2;++c) {
    Stream &t=s.stream[c];
    for(unsigned i=0;i<s.count;++i) {
      uint32_t mask=(s.smr[i]>>16)&0x7fff;
      if(!(s.smr[i]&0x80000000U) || (((s.smr[i]^candidates[c])&0xffffU)&~mask)) continue;
      if(mask) return fail(o,Reason::Masked,Domain::Smmu,0x800+4*i,s.smr[i]);
      if(t.slot!=UINT32_MAX) return fail(o,Reason::Multiple,Domain::Smmu,0x800+4*i,s.smr[i]);
      t.slot=i;
    }
    if(t.slot==UINT32_MAX) return fail(o,Reason::NoMatch,Domain::Smmu,0x800,0,false);
    t.slotKnown=true;
    uint32_t s2=s.s2cr[t.slot]; t.bank=s2&255; t.bankKnown=true;
    if(t.bank>=s.banks || t.bank<s.s2banks || s2!=t.bank)
      return fail(o,Reason::Bypass,Domain::Smmu,0xc00+4*t.slot,s2);
    for(unsigned i=0;i<s.count;++i)
      if((s.smr[i]&0x80000000U) && ((s.s2cr[i]>>16)&3)==0 && (s.s2cr[i]&255)==t.bank) ++t.references;
    t.referencesKnown=true;
    if(t.references!=1) return fail(o,Reason::Shared,Domain::Smmu,0xc00+4*t.slot,s2);
    if(!boundedRead(smmu,r.smmuSize,0x1000+4*t.bank,t.cbar,o,Domain::Smmu)) return false;
    t.contextMask|=1;
    if(!boundedRead(smmu,r.smmuSize,0x1800+4*t.bank,t.cba2r,o,Domain::Smmu)) return false;
    t.contextMask|=2;
    if(!boundedRead(smmu,r.smmuSize,(s.pages+t.bank)*4096,t.sctlr,o,Domain::Smmu)) return false;
    t.contextMask|=4;
    if(t.cbar!=0x10000) return fail(o,Reason::Bypass,Domain::Smmu,0x1000+4*t.bank,t.cbar);
    if(t.cba2r!=1) return fail(o,Reason::Bypass,Domain::Smmu,0x1800+4*t.bank,t.cba2r);
    if(t.sctlr!=0) return fail(o,Reason::Bypass,Domain::Smmu,(s.pages+t.bank)*4096,t.sctlr);
  }
  s.completed=Step::Complete; return true;
}
template<class ReadGcc,class ReadHC,class ReadSmmu>
static Observation observeReuse(ReadGcc gcc,ReadHC hc,ReadSmmu smmu,const CandidateResources &r)
{
  Observation o;
  if(!r.valid || r.hcBase!=0x1d84000 || r.hcSize!=0x3000 || r.gccBase!=0x100000 || r.gccSize!=0x78000 ||
     r.smmuBase!=0x15000000 || r.smmuSize!=0xd0000) {
    fail(o,Reason::Profile,Domain::None,0,0,false); return o;
  }
  o.stage=1; if(!capture(gcc,hc,smmu,r,o.first,o)) return o;
  o.stage=2; if(!capture(gcc,hc,smmu,r,o.second,o)) return o;
  for(unsigned i=0;i<4;++i) if(o.first.gcc[i]!=o.second.gcc[i]) {
    fail(o,Reason::Changed,Domain::Gcc,gccOffsets[i],o.second.gcc[i]); return o;
  }
  for(unsigned i=0;i<14;++i) if(o.first.hc[i]!=o.second.hc[i]) {
    fail(o,Reason::Changed,Domain::Hc,hcOffsets[i],o.second.hc[i]); return o;
  }
  for(unsigned i=0;i<4;++i) if(o.first.global[i]!=o.second.global[i]) {
    fail(o,Reason::Changed,Domain::Smmu,globalOffsets[i],o.second.global[i]); return o;
  }
  for(unsigned i=0;i<o.first.count;++i) {
    if(o.first.smr[i]!=o.second.smr[i] || o.first.s2cr[i]!=o.second.s2cr[i]) {
      bool smr=o.first.smr[i]!=o.second.smr[i];
      fail(o,Reason::Changed,Domain::Smmu,(smr?0x800:0xc00)+4*i,smr?o.second.smr[i]:o.second.s2cr[i]); return o;
    }
  }
  for(unsigned c=0;c<2;++c) {
    const Stream &a=o.first.stream[c],&b=o.second.stream[c];
    if(a.cbar!=b.cbar || a.cba2r!=b.cba2r || a.sctlr!=b.sctlr) {
      fail(o,Reason::Changed,Domain::Smmu,0x1000+4*b.bank,b.cbar); return o;
    }
  }
  o.verdict=Verdict::ObservedReuseShape; return o;
}
}
#endif
