// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

struct GptMemoryReceipt {
  uint32_t lastLba;
  uint64_t packedBytes, logicalBytes;
  const uint8_t *runTag, *media, *gpt, *root, *os, *systemos, *packed, *seed;
};

struct GptMemoryBundle {
  static constexpr unsigned Header = 512, Maximum = 41472;
  uint32_t publishedBytes;
  uint8_t digest[32];
  uint8_t bytes[Maximum];
  uint32_t used, count;

  static void put (uint8_t *p, uint64_t n, unsigned width)
  {
    for (unsigned i = 0; i < width; ++i) p[i] = uint8_t (n >> (8 * i));
  }

  const uint8_t *append (unsigned index, uint64_t lba, const uint8_t *data, uint32_t len)
  {
    if (index != count || index >= 4) return nullptr;
    const bool header = !(index & 1);
    if (len < (header ? 92U : 128U) || len > (header ? 4096U : 16384U)) return nullptr;
    const uint32_t offset = count ? used : Header;
    if (offset > Maximum || len > Maximum - offset) return nullptr;
    uint8_t *entry = bytes + 112 + 16 * index;
    put (entry, lba, 8);
    put (entry + 8, offset, 4);
    put (entry + 12, len, 4);
    memcpy (bytes + offset, data, len);
    used = offset + len;
    ++count;
    return bytes + offset;
  }

  bool seal (const GptMemoryReceipt &r, int (*hash)(const void *, size_t, uint8_t *))
  {
    if (count != 4 || publishedBytes || !r.lastLba || r.lastLba == UINT32_MAX ||
        r.packedBytes < 32 || r.packedBytes > 0x10000000ULL ||
        !r.logicalBytes || r.logicalBytes > 0x80000000ULL || (r.logicalBytes & 4095)) return false;
    const struct { unsigned offset, width; const uint8_t *data; } fields[] = {
      {64, 32, r.media}, {96, 16, r.runTag}, {176, 32, r.media}, {208, 32, r.gpt},
      {240, 32, r.root}, {272, 48, r.os}, {320, 48, r.systemos}, {368, 32, r.packed},
      {400, 32, r.seed}
    };
    for (const auto &field : fields) {
      unsigned seen = 0;
      for (unsigned i = 0; i < field.width; ++i) seen |= field.data[i];
      if (!seen) return false;
      memcpy (bytes + field.offset, field.data, field.width);
    }
    memcpy (bytes, "ENUGPTR1", 8);
    put (bytes + 8, 1, 2);
    put (bytes + 10, Header, 2);
    put (bytes + 12, used, 4);
    put (bytes + 16, 2, 4);
    put (bytes + 20, 0, 4);
    put (bytes + 24, 4096, 4);
    put (bytes + 28, r.lastLba, 8);
    put (bytes + 36, 1, 4);
    put (bytes + 40, 1, 4);
    put (bytes + 48, r.packedBytes, 8);
    put (bytes + 56, r.logicalBytes, 8);
    if (!hash (bytes, used, digest)) return false;
    __atomic_store_n (&publishedBytes, used, __ATOMIC_RELEASE);
    return true;
  }
};
