// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef NATIVE_UFS_PLATFORM_RESOURCES_H
#define NATIVE_UFS_PLATFORM_RESOURCES_H

#include <stddef.h>
#include <stdint.h>

namespace UfsPlatform {
enum class Soc { Unknown, Sm8550, Sm8250 };
enum class Policy { None, ExistingSm8550, Sm8250Warm };
enum class Mode { Disabled, ObserveReuse, Takeover, EnumaRead };
struct Request { Mode mode; bool valid; const char *reason; };
static inline Request request (bool compiled, bool observePresent, unsigned observe,
                               bool rootPresent, unsigned root, bool probePresent, unsigned probe)
{
  if (observePresent) {
    if (!compiled) { return {Mode::Disabled, false, "diagnostic not compiled"}; }
    if (observe != 1 || rootPresent || probePresent) {
      return {Mode::Disabled, false, "diagnostic argument conflict"};
    }
    return {Mode::ObserveReuse, true, "observe only"};
  }
  return {root || probe ? Mode::Takeover : Mode::Disabled, true, "legacy admission"};
}
struct Bytes { const void *data; size_t size; };
struct Identity { bool valid; Soc soc; bool enuma = false; };
struct Resources {
  const bool recognized;
  const bool diagnosticSupported;
  const bool takeoverSupported;
  const Soc soc;
  const uint64_t hcBase;
  const uint64_t hcSize;
  const Policy policy;
};

static inline bool equal (const char *p, size_t n, const char *literal)
{
  size_t i = 0;
  while (i < n && literal[i] && p[i] == literal[i]) { ++i; }
  return i == n && literal[i] == 0;
}

// Full, bounded NUL list. Empty elements (including extra trailing NUL),
// duplicate strings, unterminated strings and multiple defined SoC identities
// are invalid. Exact enuma board admission requires a two-entry hardware list
// ("xiaomi,enuma" followed by "qcom,sm8250" or "qcom,sm8250-ac").
static inline Identity identity (Bytes bytes, bool controller = false)
{
  if (!bytes.data || !bytes.size || bytes.size > 4096) { return {false, Soc::Unknown, false}; }
  const char *p = static_cast<const char *> (bytes.data);
  Soc soc = Soc::Unknown;
  bool firstEnuma = false;
  size_t count = 0;
  for (size_t at = 0; at < bytes.size;) {
    size_t end = at;
    while (end < bytes.size && p[end]) { ++end; }
    if (end == at || end == bytes.size || ++count > 64) { return {false, Soc::Unknown, false}; }
    for (size_t old = 0; old < at;) {
      size_t stop = old;
      while (stop < at && p[stop]) { ++stop; }
      bool same = stop - old == end - at;
      for (size_t i = 0; same && i < end - at; ++i) { same = p[old + i] == p[at + i]; }
      if (same) { return {false, Soc::Unknown, false}; }
      old = stop + 1;
    }
    if (!controller && at == 0 && equal (p + at, end - at, "xiaomi,enuma")) {
      firstEnuma = true;
    }
    Soc found = Soc::Unknown;
    if (equal (p + at, end - at, controller ? "qcom,sm8550-ufshc" : "qcom,sm8550")) {
      found = Soc::Sm8550;
    } else if (equal (p + at, end - at, controller ? "qcom,sm8250-ufshc" : "qcom,sm8250") ||
               (!controller && equal (p + at, end - at, "qcom,sm8250-ac"))) {
      found = Soc::Sm8250;
    }
    if (found != Soc::Unknown) {
      if (soc != Soc::Unknown) { return {false, Soc::Unknown, false}; }
      soc = found;
    }
    at = end + 1;
  }
  const bool exactEnuma = !controller && count == 2 && firstEnuma && soc == Soc::Sm8250;
  return {true, soc, exactEnuma};
}

static inline uint64_t little (const unsigned char *p, size_t n)
{
  uint64_t value = 0;
  for (size_t i = 0; i < n; ++i) { value |= uint64_t (p[i]) << (i * 8); }
  return value;
}

// This is the generator's ADT encoding, NOT big-endian source FDT cells.
static inline bool twoCells (Bytes bytes)
{
  return bytes.data && bytes.size == 4 && little (static_cast<const unsigned char *> (bytes.data), 4) == 2;
}

static inline Resources reject () { return {false, false, false, Soc::Unknown, 0, 0, Policy::None}; }

// Exactly one HC tuple and one arm-io translation. Multiple windows, missing
// cells, truncated data, overflow and conflicting node/root identity fail shut.
static inline Resources select (Identity root, Identity hc, Bytes reg, Bytes ranges)
{
  if (!root.valid || !hc.valid || root.soc == Soc::Unknown || root.soc != hc.soc ||
      !reg.data || reg.size != 16 || !ranges.data || ranges.size != 24) { return reject (); }
  const auto *r = static_cast<const unsigned char *> (reg.data);
  const auto *t = static_cast<const unsigned char *> (ranges.data);
  uint64_t offset = little (r, 8), length = little (r + 8, 8);
  uint64_t child = little (t, 8), parent = little (t + 8, 8), span = little (t + 16, 8);
  if (!length || !span || child > UINT64_MAX - span || parent > UINT64_MAX - span ||
      offset < child || offset - child > span || length > span - (offset - child)) { return reject (); }
  uint64_t address = parent + (offset - child);
  if (address > UINT64_MAX - length || address != 0x01d84000ULL || length != 0x3000) { return reject (); }
  bool supported = root.soc == Soc::Sm8250 && root.enuma;
  // Only exact enuma (SM8250-AC/SM8250 + ADT xiaomi,enuma + ufshc 0x01d84000/0x3000)
  // is admitted under Sm8250Warm; all other boards and SoCs are rejected here.
  return {true, root.soc == Soc::Sm8250, supported, root.soc, address, length,
          supported ? Policy::Sm8250Warm : Policy::None};
}
}
#endif
