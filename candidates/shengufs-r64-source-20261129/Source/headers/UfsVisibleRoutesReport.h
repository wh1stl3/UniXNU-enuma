// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef UFS_VISIBLE_ROUTES_REPORT_H
#define UFS_VISIBLE_ROUTES_REPORT_H
#include "UfsVisibleRoutesDiagnostic.h"
namespace UfsVisibleRoutes {
enum class Decode { Rejected, Partial, Complete };
enum class Type : unsigned { Trans=0, Bypass=1, Fault=2, Reserved=3 };
struct Route {
  bool valid, decoded, cbValid;
  unsigned matches; // bit0=e0, bit1=4e0; both may match the SAME masked slot
  uint32_t id, mask;
  Type type;
  unsigned cb, visibleReferences;
};
struct Report {
  ObservedSmmu::Geometry geometry;
  bool capture_complete; // software completion, NOT an atomic snapshot
  Decode decode_result;
  Route routes[slots];
  unsigned matchCount[2]; // aggregate the per-slot bits; no duplicate raw/first hit
  unsigned transReferences[banks];
};
// Pure cached-only report; no reader/callback, capability, owner or admission.
// Raw words remain in Cache, including unparsed/reserved/out-of-range entries.
static inline void decode(const Cache &c,Report &out) {
  out={}; out.capture_complete=c.capture_complete; out.decode_result=Decode::Rejected;
  for (unsigned i=0;i<3;++i) if (!c.ids[i].read || c.ids[i].value!=expectedIds[i]) return;
  if (ObservedSmmu::decodeGeometry(c.ids[0],c.ids[1],c.ids[2],binding.smmuSize,
      slots,out.geometry)!=ObservedSmmu::Status::Observed ||
      out.geometry.slots!=slots || out.geometry.banks!=banks || c.table.count!=slots) return;
  bool complete=c.capture_complete;
  for (unsigned i=0;i<slots;++i) {
    const auto &smr=c.table.slots[i].smr; const auto &s2cr=c.table.slots[i].s2cr; auto &r=out.routes[i];
    if (!smr.read) { complete=false; continue; }
    r.valid=legacyValid(smr.value);
    if (!r.valid) continue;
    // IHI 0062D.c 9.6.25, EXIDENABLE=0: ID[14:0], bit15 reserved.
    // Linux's generic 16-bit ID macro also covers EXIDS mode; do not copy that
    // wider interpretation into this fixed legacy report. Preserve raw in Cache.
    r.id=smr.value&0x7fffU; r.mask=(smr.value>>16)&0x7fffU;
    for (unsigned t=0;t<2;++t) if (legacyMatch(r.id,r.mask,UfsReuse::candidates[t])) {
      r.matches|=1U<<t;
    }
    if (!s2cr.read) { complete=false; continue; }
    r.decoded=true; r.type=static_cast<Type>((s2cr.value>>16)&3U);
    if (r.type==Type::Trans) {
      r.cb=s2cr.value&255U; r.cbValid=r.cb<out.geometry.banks; // CB0 is reportable
      if (r.cbValid) ++out.transReferences[r.cb];
    }
  }
  for (unsigned i=0;i<slots;++i) {
    auto &r=out.routes[i];
    for (unsigned t=0;t<2;++t) out.matchCount[t]+=(r.matches>>t)&1U;
    if (r.decoded && r.type==Type::Trans && r.cbValid)
      r.visibleReferences=out.transReferences[r.cb];
  }
  // Partial counts are lower bounds; NEVER conclude uniqueness from this report.
  out.decode_result=complete?Decode::Complete:Decode::Partial;
}
}
#endif
