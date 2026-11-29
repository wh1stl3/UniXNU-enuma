// SPDX-License-Identifier: BSD-2-Clause-Patent
// Caller supplies snprintf, as with RootDiagnostics.h. No hardware access.
#ifndef NATIVE_UFS_REUSE_REPORT_H
#define NATIVE_UFS_REUSE_REPORT_H
#include "UfsReuseAdmission.h"
namespace UfsReuse {
namespace {
static constexpr size_t summaryCapacity=1536;
struct Token {
  char text[9];
  bool valid;
  Token(uint32_t value,bool read) {
    valid=(read?snprintf(text,sizeof(text),"%08x",value):snprintf(text,sizeof(text),"%s","NOT_READ"))==8;
  }
};
struct Summary {
  char *text;
  size_t capacity,used=0;
  bool good;
  Summary(char *p,size_t n):text(p),capacity(n),good(p && n) { if(good) text[0]=0; }
  template<class... Args> void line(const char *format,Args... args) {
    if(!good) return;
    int n=snprintf(text+used,capacity-used,format,args...);
    if(n<0 || size_t(n)>=capacity-used) { good=false; text[0]=0; return; }
    used+=size_t(n);
  }
};
static inline bool formatSummary(char *buffer,size_t capacity,const Observation &o)
{
  if(capacity>summaryCapacity) capacity=summaryCapacity;
  Summary b(buffer,capacity);
  const Snapshot &s=o.stage==2?o.second:o.first;
  Token raw(o.raw,o.rawRead);
  b.good=b.good && raw.valid;
  b.line("UFS_REUSE %s %s\n",o.verdict==Verdict::ObservedReuseShape?"OBSERVED_REUSE_SHAPE":
         o.verdict==Verdict::Refused?"REFUSED":"INCOMPLETE",reasonText(o.reason));
  b.line("sample=%u completed_step=%u domain=%u off=%x raw=%s\n",o.stage,unsigned(s.completed),unsigned(o.domain),o.offset,raw.text);
  Token gcc[4]={Token(s.gcc[0],s.gccMask&1),Token(s.gcc[1],s.gccMask&2),Token(s.gcc[2],s.gccMask&4),Token(s.gcc[3],s.gccMask&8)};
  Token h[14]={Token(s.hc[0],s.hcMask&1),Token(s.hc[1],s.hcMask&2),Token(s.hc[2],s.hcMask&4),Token(s.hc[3],s.hcMask&8),
    Token(s.hc[4],s.hcMask&16),Token(s.hc[5],s.hcMask&32),Token(s.hc[6],s.hcMask&64),Token(s.hc[7],s.hcMask&128),
    Token(s.hc[8],s.hcMask&256),Token(s.hc[9],s.hcMask&512),Token(s.hc[10],s.hcMask&1024),Token(s.hc[11],s.hcMask&2048),
    Token(s.hc[12],s.hcMask&4096),Token(s.hc[13],s.hcMask&8192)};
  Token g[4]={Token(s.global[0],s.globalMask&1),Token(s.global[1],s.globalMask&2),Token(s.global[2],s.globalMask&4),Token(s.global[3],s.globalMask&8)};
  for(const auto &t:gcc) b.good=b.good && t.valid;
  for(const auto &t:h) b.good=b.good && t.valid;
  for(const auto &t:g) b.good=b.good && t.valid;
  b.line("GCC gdsc=%s axi=%s ahb=%s aggr=%s\n",gcc[0].text,gcc[1].text,gcc[2].text,gcc[3].text);
  b.line("HC cap=%s ver=%s is=%s ie=%s\n",h[0].text,h[1].text,h[2].text,h[3].text);
  b.line("HC hcs=%s hce=%s trdb=%s trrs=%s\n",h[4].text,h[5].text,h[8].text,h[9].text);
  b.line("HC trlo=%s trhi=%s tmlo=%s tmhi=%s\n",h[6].text,h[7].text,h[10].text,h[11].text);
  b.line("HC tmdb=%s tmrs=%s\n",h[12].text,h[13].text);
  b.line("SMMU cr0=%s id0=%s id1=%s id2=%s\n",g[0].text,g[1].text,g[2].text,g[3].text);
  Token count(s.count,unsigned(s.completed)>=unsigned(Step::Id)),banks(s.banks,unsigned(s.completed)>=unsigned(Step::Id));
  b.good=b.good && count.valid && banks.valid;
  b.line("groups=%s banks=%s table_reads=%u/%u\n",count.text,banks.text,s.smrRead,s.s2crRead);
  for(unsigned c=0;c<2;++c) {
    const Stream &t=s.stream[c];
    bool slot=t.slotKnown && t.slot<128;
    Token index(t.slot,slot),bank(t.bank,t.bankKnown),refs(t.references,t.referencesKnown);
    Token smr(slot?s.smr[t.slot]:0,slot && t.slot<s.smrRead),s2(slot?s.s2cr[t.slot]:0,slot && t.slot<s.s2crRead);
    Token cbar(t.cbar,t.contextMask&1),cba2r(t.cba2r,t.contextMask&2),sctlr(t.sctlr,t.contextMask&4);
    b.good=b.good && index.valid && bank.valid && refs.valid && smr.valid && s2.valid && cbar.valid && cba2r.valid && sctlr.valid;
    b.line("candidate=%x slot=%s bank=%s refs=%s\n",unsigned(candidates[c]),index.text,bank.text,refs.text);
    b.line("smr=%s s2cr=%s cbar=%s cba2r=%s sctlr=%s\n",smr.text,s2.text,cbar.text,cba2r.text,sctlr.text);
  }
  b.line("%s","shape only; NOT ownership/DMA drain/LUN; terminal CPU, no reboot requested\n");
  if(!b.good && buffer && capacity) buffer[0]=0;
  return b.good;
}
}
}
#endif
