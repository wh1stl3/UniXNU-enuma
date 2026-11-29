// SPDX-License-Identifier: BSD-2-Clause-Patent
// Derived algorithm: FFT-infra/NativeUfs-alioth@355d174c6dcf42abea0bf5bf093fe4af0bbd2cbe,
// SmmuTakeover.h. Copyright (c) 2026, blu-sharky. See LICENSE.
// Offline records only: no MMIO, writes, admission, or lifetime assertions.
#ifndef UFS_OBSERVED_SMMU_H
#define UFS_OBSERVED_SMMU_H
#include <stddef.h>
#include <stdint.h>

namespace ObservedSmmu {
enum class Status { Observed, Unknown, Incomplete, Failure };
struct Word { bool read; uint32_t value; };
struct Record { uint64_t offset; Word word; };
// Deliberately a record lookup, not a general callback or hardware backend.
struct RecordReader {
  const Record *records; size_t count; unsigned bankReads;
  Word lookup(uint64_t offset, bool bank) {
    if (bank) ++bankReads;
    Word result {false, 0}; bool found = false;
    if (!records && count) return result;
    for (size_t i = 0; i < count; ++i) if (records[i].offset == offset) {
      if (found) return {false, 0}; // ambiguous source is not an observation
      result = records[i].word; found = true;
    }
    return result;
  }
};
struct Geometry { unsigned slots, banks, pages, sidBits, widths[3]; uint64_t aperture; };
static inline bool inside(uint64_t offset, uint64_t size) {
  return offset <= size && 4 <= size - offset;
}
static inline unsigned width(unsigned code) {
  switch (code) { case 0: return 32; case 1: return 36; case 2: return 40;
    case 3: return 42; case 4: return 44; case 5: return 48; default: return 0; }
}
static inline Status decodeGeometry(Word id0, Word id1, Word id2,
                                    uint64_t aperture, unsigned accessibleSlots,
                                    Geometry &out) {
  out = {};
  if (!id0.read || !id1.read || !id2.read) return Status::Unknown;
  if (!inside(0x28, aperture)) return Status::Incomplete;
  unsigned slots = id0.value & 255, banks = id1.value & 255;
  unsigned sidBits = (id0.value >> 9) & 15;
  if (!(id0.value & (1U << 30)) || !(id0.value & (1U << 27)) ||
      (id0.value & (1U << 8)) || !sidBits || sidBits > 15 ||
      !(id2.value & (1U << 12)) || (id1.value & (1U << 31))) return Status::Failure;
  if (!slots || slots > 128 || slots > accessibleSlots) return Status::Incomplete;
  if (!banks || banks > 128) return Status::Failure;
  unsigned pages = 1U << (((id1.value >> 28) & 7) + 1);
  if (pages > 128 || !inside(0x800 + 4U * (slots - 1), aperture) ||
      !inside(0xc00 + 4U * (slots - 1), aperture)) return Status::Incomplete;
  unsigned widths[3] = {width(id2.value & 15), width((id2.value >> 4) & 15),
                        width((id2.value >> 8) & 15)};
  if (!widths[0] || !widths[1] || !widths[2]) return Status::Failure;
  out = {slots, banks, pages, sidBits, {widths[0], widths[1], widths[2]}, aperture};
  return Status::Observed;
}
struct Slot { Word smr, s2cr; };
struct Table { Slot slots[128]; unsigned count; };
static inline Status collectVisibleStreams(RecordReader &reader, const Geometry &g, Table &table) {
  table = {}; if (!g.slots || g.slots > 128) return Status::Failure;
  table.count = g.slots;
  for (unsigned i = 0; i < g.slots; ++i) {
    table.slots[i].smr = reader.lookup(0x800 + 4U*i, false);
    if (!table.slots[i].smr.read) return Status::Incomplete;
    if (table.slots[i].smr.value & 0x80000000U) {
      table.slots[i].s2cr = reader.lookup(0xc00 + 4U*i, false);
      if (!table.slots[i].s2cr.read) return Status::Incomplete;
    }
  }
  return Status::Observed;
}
struct Route { uint32_t sid; unsigned slot, bank, visibleReferences; };
struct Routes { Route entries[2]; unsigned count; };
static inline Status resolveExactStreams(const Geometry &g, const Table &table,
                                         const uint32_t *sids, unsigned n, Routes &out) {
  out = {}; if (!sids || !n || n > 2 || table.count != g.slots || !g.sidBits || g.sidBits > 15) return Status::Failure;
  for (unsigned t = 0; t < n; ++t) {
    if (sids[t] >= (1U << g.sidBits)) return Status::Failure;
    if (t && sids[t] == sids[0]) return Status::Failure;
    unsigned matches = 0; Route route {sids[t], 0, 0, 0};
    for (unsigned i = 0; i < table.count; ++i) {
      const Slot &s = table.slots[i]; if (!s.smr.read) return Status::Incomplete;
      uint32_t smr = s.smr.value; if (!(smr & 0x80000000U)) continue;
      if (!s.s2cr.read) return Status::Incomplete;
      uint32_t mask = (smr >> 16) & 0x7fff;
      if ((((smr ^ sids[t]) & 0xffffU) & ~mask) != 0) continue;
      if (mask || ++matches != 1 || ((s.s2cr.value >> 16) & 3) != 0) return Status::Failure;
      route.slot = i; route.bank = s.s2cr.value & 255;
    }
    if (!matches) return Status::Unknown;
    for (unsigned i = 0; i < table.count; ++i) {
      const Slot &s = table.slots[i];
      if ((s.smr.value & 0x80000000U) && ((s.s2cr.value >> 16) & 3) == 0 &&
          (s.s2cr.value & 255) == route.bank) ++route.visibleReferences;
    }
    if (route.visibleReferences != 1) return Status::Failure;
    out.entries[t] = route;
  }
  out.count = n; return Status::Observed;
}
struct Context { Word cbar, cba2r, sctlr; };
struct ObservedBypassIdentity {
  Geometry geometry; Routes routes; Context contexts[2]; uint64_t source, capture;
};
static inline Status collectAllowedContexts(RecordReader &reader, const Geometry &g,
                                            const Routes &routes, const bool *allowed,
                                            size_t allowCount, uint64_t source, uint64_t capture,
                                            ObservedBypassIdentity &out) {
  out = {}; if (!allowed || !routes.count || routes.count > 2) return Status::Failure;
  // Validate every bank and every offset before looking up any bank register.
  for (unsigned i = 0; i < routes.count; ++i) {
    unsigned b = routes.entries[i].bank;
    if (!b || b >= g.banks || b >= allowCount || !allowed[b] ||
        !inside(0x1000 + 4U*b, g.aperture) || !inside(0x1800 + 4U*b, g.aperture) ||
        !inside(uint64_t(g.pages + b)*4096, g.aperture)) return Status::Failure;
  }
  ObservedBypassIdentity tmp {}; tmp.geometry = g; tmp.routes = routes;
  tmp.source = source; tmp.capture = capture; // provenance only, not same-boot evidence
  for (unsigned i = 0; i < routes.count; ++i) {
    unsigned b = routes.entries[i].bank; Context &c = tmp.contexts[i];
    c.cbar = reader.lookup(0x1000 + 4U*b, true);
    c.cba2r = reader.lookup(0x1800 + 4U*b, true);
    c.sctlr = reader.lookup(uint64_t(g.pages+b)*4096, true);
    if (!c.cbar.read || !c.cba2r.read || !c.sctlr.read) return Status::Unknown;
    if (((c.cbar.value >> 16) & 3) != 1 || (c.sctlr.value & 1) || c.cba2r.value != 1) return Status::Failure;
  }
  out = tmp; return Status::Observed;
}
struct Extent { uint64_t base, bytes; };
struct DmaExtents { Extent utrl, commandResponse, prdt, data; };
static inline Status validateDmaRanges(const ObservedBypassIdentity &s, const DmaExtents &dma) {
  if (!s.routes.count || s.routes.count > 2) return Status::Unknown;
  const Extent all[] = {dma.utrl, dma.commandResponse, dma.prdt, dma.data};
  for (unsigned w = 0; w < 3; ++w) {
    unsigned bits = s.geometry.widths[w]; if (bits < 32 || bits > 48) return Status::Failure;
    uint64_t limit = uint64_t(1) << bits;
    for (const Extent &e : all)
      if (!e.bytes || e.base >= limit || e.bytes > limit - e.base) return Status::Failure;
  }
  return Status::Observed;
}
}
#endif
