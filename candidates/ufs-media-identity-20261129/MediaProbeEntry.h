// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace EnumaMediaProbe {
enum class Mode { Off, Run, Refuse };

// Token scan adapted from r64 UfsEnumaReadEntry.h:9–28. Explicit decimal
// spellings and uniqueness prevent PE_parse_boot_argn numeric truncation.
static inline Mode request (const char *args)
{
  if (!args) return Mode::Off;
  const char *const keys[] = {
    "enuma-media-id", "native-ufs-root", "sheng-data-persist", "native-ufs-probe",
    "native-ufs-enuma-read", "native-ufs-observe-reuse", "native-ufs-version-diagnostic",
    "native-ufs-diagnostics", "sheng-log", "sheng-data-reset"
  };
  struct Value { unsigned count; char value; };
  Value found[sizeof (keys) / sizeof (keys[0])] = {};
  size_t at = 0;
  while (at < 4096 && args[at]) {
    while (at < 4096 && (args[at] == ' ' || args[at] == '\t')) ++at;
    if (at == 4096) return Mode::Refuse;
    if (!args[at]) break;
    const size_t begin = at;
    while (at < 4096 && args[at] && args[at] != ' ' && args[at] != '\t') ++at;
    if (at == 4096) return Mode::Refuse;
    const size_t n = at - begin;
    for (unsigned key = 0; key < sizeof (keys) / sizeof (keys[0]); ++key) {
      size_t k = 0;
      while (k < n && keys[key][k] && args[begin + k] == keys[key][k]) ++k;
      if (!keys[key][k] && (k == n || args[begin + k] == '=')) {
        ++found[key].count;
        found[key].value = n == k + 2 ? args[begin + k + 1] : '\0';
        break;
      }
    }
  }
  if (!found[0].count || (found[0].count == 1 && found[0].value == '0')) return Mode::Off;
  if (found[0].count != 1 || found[0].value != '1' ||
      found[1].count != 1 || found[1].value != '1' ||
      (found[2].count && (found[2].count != 1 || found[2].value != '0'))) return Mode::Refuse;
  for (unsigned key = 3; key < sizeof (keys) / sizeof (keys[0]); ++key)
    if (found[key].count) return Mode::Refuse;
  return Mode::Run;
}

// A normal boot never evaluates a media command. The selected branch never
// continues into GPT/root publication, including when the warm bring-up fails.
template<class Inspect, class Unavailable>
static inline bool terminal (Mode mode, bool ready, Inspect inspect, Unavailable unavailable)
{
  if (mode != Mode::Run) return false;
  if (ready) inspect ();
  else unavailable ();
  return true;
}
}
