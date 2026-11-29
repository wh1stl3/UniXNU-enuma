// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef NATIVE_UFS_PLATFORM_ENTRY_H
#define NATIVE_UFS_PLATFORM_ENTRY_H

#include <IOKit/IODeviceTreeSupport.h>
#include "UfsPlatformResources.h"

// Read only OSData with its explicit length. ADT registry properties are OSData
// (IODeviceTreeSupport::MakeReferenceTable); no OSString strlen fallback.
static UfsPlatform::Bytes ufsProperty (IORegistryEntry *entry, const char *key)
{
  OSData *data = entry ? OSDynamicCast (OSData, entry->getProperty (key)) : nullptr;
  return data ? UfsPlatform::Bytes {data->getBytesNoCopy (), data->getLength ()} : UfsPlatform::Bytes {nullptr, 0};
}

static UfsPlatform::Resources ufsPlatformResources (IOService *provider)
{
  using namespace UfsPlatform;
  if (!provider) { return reject (); }
  // IOPlatformExpertDevice::init imports the ADT before root matching starts.
  // Keep the registry entry retained while the bounded properties are parsed.
  IORegistryEntry *root = IORegistryEntry::fromPath ("IODeviceTree:/");
  if (!root) { return reject (); }
  Identity soc = identity (ufsProperty (root, "compatible"));
  IORegistryEntry *bus = root->childFromPath ("arm-io", gIODTPlane);
  bool valid = soc.valid && soc.soc != Soc::Unknown && bus &&
               twoCells (ufsProperty (root, "#address-cells")) && twoCells (ufsProperty (root, "#size-cells")) &&
               twoCells (ufsProperty (bus, "#address-cells")) && twoCells (ufsProperty (bus, "#size-cells"));
  const bool rootProvider = OSDynamicCast (IOPlatformExpertDevice, provider) != nullptr;
  Identity supplied = identity (ufsProperty (provider, "compatible"), !rootProvider);
  valid = valid && supplied.valid && supplied.soc == soc.soc &&
          (!rootProvider || supplied.enuma == soc.enuma);
  OSIterator *iterator = valid ? bus->getChildIterator (gIODTPlane) : nullptr;
  bool recognized = false, supported = false;
  uint64_t base = 0, size = 0;
  Policy policy = Policy::None;
  unsigned visited = 0, controllers = 0;
  if (!iterator) { valid = false; }
  IORegistryEntry *entry;
  while (iterator && (entry = OSDynamicCast (IORegistryEntry, iterator->getNextObject ()))) {
    if (++visited > 128) { valid = false; break; }
    Bytes compatible = ufsProperty (entry, "compatible");
    if (!compatible.data) { continue; }
    Identity hc = identity (compatible, true);
    if (!hc.valid) { valid = false; break; }
    if (hc.soc == Soc::Unknown) { continue; }
    if (++controllers != 1) { valid = false; break; }
    const Resources resource = select (soc, hc, ufsProperty (entry, "reg"), ufsProperty (bus, "ranges"));
    valid = valid && resource.recognized;
    if (!rootProvider) {
      const Resources direct = select (soc, supplied, ufsProperty (provider, "reg"), ufsProperty (bus, "ranges"));
      valid = valid && direct.recognized && direct.hcBase == resource.hcBase &&
              direct.hcSize == resource.hcSize && direct.policy == resource.policy;
    }
    recognized = resource.recognized;
    supported = resource.takeoverSupported;
    base = resource.hcBase;
    size = resource.hcSize;
    policy = resource.policy;
  }
  if (iterator) { iterator->release (); }
  if (bus) { bus->release (); }
  root->release ();
  if (!valid || controllers != 1 || !recognized) { return reject (); }
  return {true, soc.soc == Soc::Sm8250, supported, soc.soc, base, size, policy};
}
#endif
