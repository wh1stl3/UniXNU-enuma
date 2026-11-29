// SPDX-License-Identifier: BSD-2-Clause-Patent
// Isolated candidate. Include after RootCommands.h, inside its namespace.
// No caller is installed by this file. The caller must already own a ready
// host exclusively; this helper does not initialize, lock, reset or publish it.
#ifndef NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
#define NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC 0
#endif

#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
struct UfsMediaIdentity {
  uint16_t specVersion, manufacturerId;
  uint8_t serialIndex, serialLength;
  uint8_t serialDescriptor[254];
  uint8_t mediaIDHash[32];
};

// The caller supplies an existing one-shot SHA-256 implementation.
typedef int (*UfsMediaSha256)(const void *, size_t, uint8_t[32]);

static IOReturn hostReadIdentityDescriptor (uint8_t idn, uint8_t index, uint8_t *dst,
                                             size_t capacity, unsigned *length)
{
  if (!hostClearUcd ()) return kIOReturnNotReady;
  uint8_t *ucd = gHost.virt + kUcdOffset;
  ucd[0] = 0x16;
  ucd[3] = 1;
  ucd[5] = 0x01; // Standard read; request data segment is empty.
  ucd[12] = 0x01; // READ DESCRIPTOR
  ucd[13] = idn;
  ucd[14] = index;
  ucd[15] = 0;
  ucd[18] = 0;
  ucd[19] = 0xff;

  uint32_t ocs = 15;
  IOReturn status = hostSubmit (0, 0, 200000, &ocs);
  if (status != kIOReturnSuccess) return status;
  if (ocs != 0) return kIOReturnIOError;
  status = hostResponseHeader (0x36, 0, 1);
  if (status != kIOReturnSuccess) return status;
  const uint8_t *rsp = ucd + kRspOffset;
  if (rsp[5] != 0x01 || rsp[7] != 0) return hostProtocolError (5);
  if (rsp[12] != 0x01 || rsp[13] != idn || rsp[14] != index || rsp[15] != 0)
    return hostProtocolError (5);
  if (rsp[6] != 0) {
    gRootDiagnostic.result = static_cast<uint32_t> (kIOReturnError);
    return kIOReturnError;
  }
  const unsigned segment = (unsigned (rsp[10]) << 8) | rsp[11];
  const unsigned descriptor = (unsigned (rsp[18]) << 8) | rsp[19];
  // hostSubmit reserves 512 response bytes. Data begins after the 32-byte UPIU.
  if (segment < 2 || segment != descriptor || segment > 0xff ||
      segment > 512 - 32 || segment > capacity || rsp[32] != segment)
    return hostProtocolError (4);
  for (unsigned i = 0; i < segment; ++i) dst[i] = rsp[32 + i];
  *length = segment;
  return kIOReturnSuccess;
}

static bool identityPlaceholder (const uint8_t *s, unsigned length)
{
  // Compare UTF-16BE code units only for rejection. Hashing never normalizes.
  bool onlyBlank = true, onlyZeroDigits = true, onlyErased = true;
  for (unsigned i = 2; i < length; i += 2) {
    unsigned c = (unsigned (s[i]) << 8) | s[i + 1];
    if (c != 0 && c != 0x20) onlyBlank = false;
    if (c != 0 && c != 0x30 && c != 0x20) onlyZeroDigits = false;
    if (c != 0xffff) onlyErased = false;
  }
  if (onlyBlank || onlyZeroDigits || onlyErased) return true;

  // These explicit ASCII placeholders are matched case-insensitively after
  // ignoring outer U+0020 only; embedded NUL/non-ASCII are never stripped.
  unsigned start = 2, end = length;
  while (start < end && s[start] == 0 && s[start + 1] == 0x20) start += 2;
  while (end > start && s[end - 2] == 0 && s[end - 1] == 0x20) end -= 2;
  const char *const words[] = {
    "UNKNOWN", "NONE", "NULL", "N/A", "NOT SPECIFIED", "NOT AVAILABLE", "NOT SET"
  };
  for (unsigned w = 0; w < sizeof (words) / sizeof (words[0]); ++w) {
    unsigned i = start, j = 0;
    while (i < end && words[w][j] && s[i] == 0) {
      unsigned c = s[i + 1];
      if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
      if (c != unsigned (words[w][j])) break;
      i += 2;
      ++j;
    }
    if (i == end && !words[w][j]) return true;
  }
  return false;
}

static IOReturn hostInspectMediaIdentity (UfsMediaSha256 sha256, UfsMediaIdentity *out)
{
  if (!sha256 || !out) return kIOReturnBadArgument;
  if (!gHost.ready || gHost.poisoned) return kIOReturnNotReady;
  uint8_t device[255], serial[255];
  unsigned deviceLength = 0, serialLength = 0;
  IOReturn status = hostReadIdentityDescriptor (0x00, 0, device, sizeof (device), &deviceLength);
  if (status != kIOReturnSuccess) return status;
  // Byte 0x19 is the second byte of wManufacturerID, so 0x19 is too short.
  if (deviceLength < 0x1a || device[1] != 0x00) return kIOReturnError;
  const uint8_t index = device[0x16];
  status = hostReadIdentityDescriptor (0x05, index, serial, sizeof (serial), &serialLength);
  if (status != kIOReturnSuccess) return status;
  if (serialLength < 4 || serialLength > 254 || (serialLength & 1) ||
      serial[1] != 0x05 || identityPlaceholder (serial, serialLength))
    return kIOReturnError;

  uint8_t input[8 + 2 + 254] = { 'E', 'N', 'U', 'U', 'F', 'S', '0', '1' };
  input[8] = device[0x18];
  input[9] = device[0x19];
  for (unsigned i = 0; i < serialLength; ++i) input[10 + i] = serial[i];
  UfsMediaIdentity result = {};
  if (!sha256 (input, 10 + serialLength, result.mediaIDHash)) return kIOReturnError;
  result.specVersion = (uint16_t (device[0x10]) << 8) | device[0x11];
  result.manufacturerId = (uint16_t (device[0x18]) << 8) | device[0x19];
  result.serialIndex = index;
  result.serialLength = static_cast<uint8_t> (serialLength);
  for (unsigned i = 0; i < serialLength; ++i) result.serialDescriptor[i] = serial[i];
  *out = result;
  return kIOReturnSuccess;
}
#endif
