// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after RootCommands.h, in the existing transport namespace.
#include "RootMediaIdentity.h"

static int mediaProbeSha256 (const void *data, size_t bytes, uint8_t out[32])
{
  SHA256_CTX context;
  SHA256_Init (&context);
  SHA256_Update (&context, data, bytes);
  SHA256_Final (out, &context);
  return 1;
}

// The existing startRoot claim spans the whole warm takeover. No IOService
// or root child has started, and no store or log window has been opened.
__attribute__((noinline)) static void enumaMediaIdentityTerminal ()
{
  UfsMediaIdentity identity {};
  const IOReturn status = hostInspectMediaIdentity (mediaProbeSha256, &identity);
  if (status != kIOReturnSuccess || !gHost.ready || gHost.poisoned) {
    native_ufs_root_failure = "media ID probe refused";
    IOLog ("ENUMA_MEDIA_ID TERMINAL denied status=%08x poison=%u protocol=%u ocs=%x\n",
           static_cast<unsigned> (status), unsigned (gHost.poisoned),
           gRootDiagnostic.protocol, gRootDiagnostic.ocs);
    return;
  }
  static const char hex[] = "0123456789abcdef";
  char digest[65] = {};
  for (unsigned i = 0; i < sizeof (identity.mediaIDHash); ++i) {
    digest[2 * i] = hex[identity.mediaIDHash[i] >> 4];
    digest[2 * i + 1] = hex[identity.mediaIDHash[i] & 15];
  }
  native_ufs_root_failure = "media ID probe completed; no root";
  IOLog ("ENUMA_MEDIA_ID TERMINAL complete vid=%04x serial-bytes=%u spec=%04x mediaIDHash=%s\n",
         unsigned (identity.manufacturerId), unsigned (identity.serialLength - 2),
         unsigned (identity.specVersion), digest);
}
