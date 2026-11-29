// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef UFS_ENUMA_READ_ENTRY_H
#define UFS_ENUMA_READ_ENTRY_H
#include "UfsPlatformResources.h"
#include "UfsEnumaReadContract.h"
namespace UfsEnumaReadEntry {
// PE_parse_boot_argn truncates numeric values and also accepts bare names.
// The diagnostic requires one literal name=1 token, with no duplicates.
static inline bool exactArgument (const char *args)
{
  if (!args) return false;
  const char key[] = "native-ufs-enuma-read";
  unsigned found = 0; size_t at = 0;
  while (at < 4096 && args[at]) {
    while (at < 4096 && (args[at] == ' ' || args[at] == '\t')) ++at;
    if (at == 4096) return false;
    if (!args[at]) break;
    size_t begin = at;
    while (at < 4096 && args[at] && args[at] != ' ' && args[at] != '\t') ++at;
    if (at == 4096) return false;
    size_t n = at - begin, k = sizeof (key) - 1;
    bool same = n >= k;
    for (size_t i = 0; same && i < k; ++i) same = args[begin + i] == key[i];
    if (same && (n == k || args[begin + k] == '=')) {
      if (++found != 1 || n != k + 2 || args[begin + k] != '=' || args[begin + k + 1] != '1') return false;
    }
  }
  return found == 1;
}
static inline UfsPlatform::Request request (bool compiled, bool exact, bool conflict)
{
  if (!compiled) return {UfsPlatform::Mode::Disabled, false, "enuma read not compiled"};
  if (!exact || conflict) return {UfsPlatform::Mode::Disabled, false, "enuma read argument conflict"};
  return {UfsPlatform::Mode::EnumaRead, true, "enuma read"};
}
// No ADT, boot argument, synthetic profile or user-provided claim is a provider.
// preflight's null input returns the typed NoContract result, before allocation.
static inline UfsEnumaRead::Error productionContract () { return UfsEnumaRead::preflight (nullptr); }
static inline bool rejectResult (UfsEnumaRead::Error result) { return result != UfsEnumaRead::Error::Ok; }
// No mechanism exists to issue this nonconstructible capability or obtain an
// independent current-boot epoch. Evidence strings are not authorization.
static inline const UfsEnumaRead::AdmittedContext *productionContext () { return nullptr; }
static inline uint64_t productionCurrentBoot () { return 0; }
}
#endif
