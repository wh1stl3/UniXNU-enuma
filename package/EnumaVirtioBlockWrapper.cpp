// SPDX-License-Identifier: BSD-2-Clause-Patent
#define native_verified_block_root_authorized enuma_virtio_verified_block_root_authorized
#define native_verified_block_volume_device enuma_virtio_verified_block_volume_device
#define native_verified_block_manifest_sha384 enuma_virtio_verified_block_manifest_sha384
#define native_ufs_block_authenticates enuma_virtio_ufs_not_supported
#include <NativeVirtioBlock.cpp>
#undef native_ufs_block_authenticates
#undef native_verified_block_manifest_sha384
#undef native_verified_block_volume_device
#undef native_verified_block_root_authorized

extern "C" int native_ufs_block_authenticates(IOService *, const char *, uint8_t *) __attribute__((weak));

extern "C" int enuma_virtio_ufs_not_supported(IOService *provider, const char *uuid, uint8_t *)
{
  if (!native_ufs_block_authenticates) return -1;
  return native_ufs_block_authenticates(provider, uuid, nullptr) < 0 ? -1 : 0;
}

extern "C" int enuma_virtio_block_is_provider(IOService *provider)
{
  return OSDynamicCast(NativeVirtioBlock, provider) != nullptr;
}
