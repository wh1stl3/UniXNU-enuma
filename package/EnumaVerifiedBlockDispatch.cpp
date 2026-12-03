// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOBSD.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/param.h>
#include <sys/types.h>

extern "C" {
int native_ufs_block_authenticates(IOService *, const char *, uint8_t *);
int enuma_virtio_block_is_provider(IOService *);
int enuma_virtio_verified_block_root_authorized(dev_t);
int enuma_virtio_verified_block_volume_device(const char *, dev_t *, char *, size_t);
int enuma_virtio_verified_block_manifest_sha384(dev_t, const char *, uint8_t[48]);
int enuma_ufs_verified_block_root_authorized(dev_t);
int enuma_ufs_verified_block_volume_device(const char *, dev_t *, char *, size_t);
int enuma_ufs_verified_block_manifest_sha384(dev_t, const char *, uint8_t[48]);
}

extern "C" int enuma_ufs_provider_filter(IOService *provider, const char *uuid, uint8_t *digest)
{
  if (enuma_virtio_block_is_provider(provider)) return 0;
  return native_ufs_block_authenticates(provider, uuid, digest);
}

enum class EnumaVerifiedProvider { None, Virtio, Ufs };

static EnumaVerifiedProvider enumaProviderFromMatching(OSDictionary *matching, const char *expectedUUID)
{
  OSIterator *iterator = IOService::getMatchingServices(matching);
  matching->release();
  if (!iterator) return EnumaVerifiedProvider::None;
  unsigned matches = 0;
  EnumaVerifiedProvider result = EnumaVerifiedProvider::None;
  while (OSObject *object = iterator->getNextObject()) {
    IOService *media = OSDynamicCast(IOService, object);
    if (!media) continue;
    if (++matches != 1) { result = EnumaVerifiedProvider::None; break; }
    OSString *uuid = OSDynamicCast(OSString, media->getProperty("UUID"));
    if (!uuid || uuid->getLength() != 36 ||
        (expectedUUID && strcmp(expectedUUID, uuid->getCStringNoCopy()))) continue;
    unsigned depth = 0;
    for (IOService *provider = media; provider && depth < 64; provider = provider->getProvider()) {
      ++depth;
      if (enuma_virtio_block_is_provider(provider)) {
        result = EnumaVerifiedProvider::Virtio;
        break;
      }
      if (native_ufs_block_authenticates(provider, uuid->getCStringNoCopy(), nullptr) >= 0) {
        result = EnumaVerifiedProvider::Ufs;
        break;
      }
    }
  }
  iterator->release();
  return matches == 1 ? result : EnumaVerifiedProvider::None;
}

static EnumaVerifiedProvider enumaProviderForDevice(dev_t device, const char *expectedUUID)
{
  OSDictionary *matching = IOService::serviceMatching("IOMedia");
  OSDictionary *properties = OSDictionary::withCapacity(2);
  OSNumber *mjr = OSNumber::withNumber(static_cast<unsigned>(major(static_cast<uint32_t>(device))), 32);
  OSNumber *mnr = OSNumber::withNumber(static_cast<unsigned>(minor(static_cast<uint32_t>(device))), 32);
  if (!matching || !properties || !mjr || !mnr) {
    OSSafeReleaseNULL(mnr); OSSafeReleaseNULL(mjr); OSSafeReleaseNULL(properties); OSSafeReleaseNULL(matching);
    return EnumaVerifiedProvider::None;
  }
  bool ready = properties->setObject(kIOBSDMajorKey, mjr) && properties->setObject(kIOBSDMinorKey, mnr) &&
               matching->setObject("IOPropertyMatch", properties);
  mnr->release(); mjr->release(); properties->release();
  if (!ready) { matching->release(); return EnumaVerifiedProvider::None; }
  return enumaProviderFromMatching(matching, expectedUUID);
}

static EnumaVerifiedProvider enumaProviderForUUID(const char *uuid)
{
  OSDictionary *matching = IOService::serviceMatching("IOMedia");
  OSDictionary *properties = OSDictionary::withCapacity(1);
  OSString *wanted = OSString::withCString(uuid);
  if (!matching || !properties || !wanted) {
    OSSafeReleaseNULL(wanted); OSSafeReleaseNULL(properties); OSSafeReleaseNULL(matching);
    return EnumaVerifiedProvider::None;
  }
  bool ready = properties->setObject("UUID", wanted) && matching->setObject("IOPropertyMatch", properties);
  wanted->release(); properties->release();
  if (!ready) { matching->release(); return EnumaVerifiedProvider::None; }
  return enumaProviderFromMatching(matching, uuid);
}

extern "C" int native_verified_block_root_authorized(dev_t device)
{
  switch (enumaProviderForDevice(device, nullptr)) {
    case EnumaVerifiedProvider::Virtio: return enuma_virtio_verified_block_root_authorized(device);
    case EnumaVerifiedProvider::Ufs: return enuma_ufs_verified_block_root_authorized(device);
    case EnumaVerifiedProvider::None: return 0;
  }
  return 0;
}

extern "C" int native_verified_block_volume_device(const char *uuid, dev_t *device, char *path, size_t size)
{
  if (!uuid || !device || !path || size < 6 || strlen(uuid) != 36) return 0;
  *device = NODEV;
  path[0] = 0;
  switch (enumaProviderForUUID(uuid)) {
    case EnumaVerifiedProvider::Virtio: return enuma_virtio_verified_block_volume_device(uuid, device, path, size);
    case EnumaVerifiedProvider::Ufs: return enuma_ufs_verified_block_volume_device(uuid, device, path, size);
    case EnumaVerifiedProvider::None: return 0;
  }
  return 0;
}

extern "C" int native_verified_block_manifest_sha384(dev_t device, const char *uuid, uint8_t digest[48])
{
  if (!digest) return 0;
  bzero(digest, 48);
  if (!uuid || strlen(uuid) != 36) return 0;
  switch (enumaProviderForDevice(device, uuid)) {
    case EnumaVerifiedProvider::Virtio: return enuma_virtio_verified_block_manifest_sha384(device, uuid, digest);
    case EnumaVerifiedProvider::Ufs: return enuma_ufs_verified_block_manifest_sha384(device, uuid, digest);
    case EnumaVerifiedProvider::None: return 0;
  }
  return 0;
}
