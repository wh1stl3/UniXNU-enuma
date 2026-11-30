// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <openssl/sha.h>
#include <vector>
#include "GptMemoryBundle.h"

static uint64_t get (const uint8_t *p, unsigned n)
{
  uint64_t out = 0;
  for (unsigned i = 0; i < n; ++i) out |= uint64_t (p[i]) << (i * 8);
  return out;
}

static int hash (const void *data, size_t length, uint8_t *out)
{
  return SHA256 (static_cast<const uint8_t *> (data), length, out) != nullptr;
}

int main ()
{
  uint8_t reference[GptMemoryBundle::Maximum];
  const size_t length = fread (reference, 1, sizeof (reference), stdin);
  assert (length >= GptMemoryBundle::Header && get (reference + 12, 4) == length);
  GptMemoryBundle packet {};
  GptMemoryReceipt receipt {static_cast<uint32_t> (get (reference + 28, 8)),
      get (reference + 48, 8), get (reference + 56, 8), reference + 96, reference + 64,
      reference + 208, reference + 240, reference + 272, reference + 320, reference + 368, reference + 400};
  uint8_t scratch[16384];
  std::vector<uint8_t> gpt;
  assert (!packet.seal (receipt, hash) && !packet.publishedBytes);
  assert (!packet.append (1, 2, scratch, 128));
  assert (!packet.append (0, 1, scratch, 91));
  for (unsigned i = 0; i < 4; ++i) {
    const uint8_t *entry = reference + 112 + i * 16;
    const uint64_t lba = get (entry, 8);
    const size_t offset = get (entry + 8, 4), size = get (entry + 12, 4);
    assert (size <= sizeof (scratch) && offset <= length && size <= length - offset);
    memcpy (scratch, reference + offset, size);
    const auto *part = packet.append (i, lba, scratch, size);
    assert (part == packet.bytes + offset);
    memset (scratch, 0xa5, size);
    assert (!packet.publishedBytes);
    assert (!memcmp (part, reference + offset, size));
    uint8_t prefix[4];
    GptMemoryBundle::put (prefix, size, sizeof (prefix));
    gpt.insert (gpt.end (), prefix, prefix + sizeof (prefix));
    gpt.insert (gpt.end (), part, part + size);
  }
  uint8_t gptDigest[32];
  assert (hash (gpt.data (), gpt.size (), gptDigest));
  assert (!memcmp (gptDigest, receipt.gpt, sizeof (gptDigest)));
  receipt.gpt = gptDigest;
  uint8_t invalidTag[16] = {};
  const uint8_t *goodTag = receipt.runTag;
  receipt.runTag = invalidTag;
  assert (!packet.seal (receipt, hash) && !packet.publishedBytes);
  receipt.runTag = goodTag;
  assert (packet.seal (receipt, hash));
  assert (__atomic_load_n (&packet.publishedBytes, __ATOMIC_ACQUIRE) == length);
  assert (!packet.seal (receipt, hash) && !packet.append (4, 0, scratch, 128));
  assert (fwrite (packet.bytes, 1, length, stdout) == length);
  assert (fwrite (packet.digest, 1, sizeof (packet.digest), stdout) == sizeof (packet.digest));
}
