// SPDX-License-Identifier: BSD-2-Clause-Patent
enum class EvidenceRead { header, table, root };

struct EvidenceCapture {
  uint32_t lastLba;
  uint32_t headerBytes, tableBytes, tableCrc;
  uint64_t first, last;
  uint8_t guid[16], entries[32], root[32];
  SHA256_CTX gpt;
};

static uint64_t evidenceLe (const uint8_t *p, unsigned width)
{
  uint64_t n = 0;
  for (unsigned i = 0; i < width; ++i) n |= uint64_t (p[i]) << (8 * i);
  return n;
}

static void evidencePart (SHA256_CTX &ctx, const uint8_t *p, uint32_t length)
{
  const uint8_t prefix[4] = {uint8_t(length), uint8_t(length >> 8), uint8_t(length >> 16), uint8_t(length >> 24)};
  SHA256_Update (&ctx, prefix, sizeof (prefix));
  SHA256_Update (&ctx, p, length);
}

static IOReturn evidenceRead (EvidenceCapture *e, EvidenceRead kind, uint64_t lba, uint32_t count, uint8_t *buf)
{
  if (e && e->lastLba && (lba >= e->lastLba || count > e->lastLba - lba)) return kIOReturnBadArgument;
  IOReturn status = hostRead4k (0, lba, count, buf);
  if (!e || status != kIOReturnSuccess) return status;
  if (kind == EvidenceRead::header) {
    e->headerBytes = uint32_t (evidenceLe (buf + 12, 4));
    const auto entries = evidenceLe (buf + 80, 4);
    if (e->headerBytes < 92 || e->headerBytes > 4096 || !entries || entries > 128) return status;
    e->tableBytes = uint32_t (entries * 128);
    e->tableCrc = uint32_t (evidenceLe (buf + 88, 4));
    e->first = evidenceLe (buf + 40, 8);
    e->last = evidenceLe (buf + 48, 8);
    memcpy (e->guid, buf + 56, sizeof (e->guid));
    if (e->lastLba && (evidenceLe (buf + 32, 8) != e->lastLba ||
                       e->last >= e->lastLba || evidenceLe (buf + 72, 8) > e->first ||
                       e->first - evidenceLe (buf + 72, 8) < 4)) return kIOReturnBadArgument;
    SHA256_Init (&e->gpt);
    evidencePart (e->gpt, buf, e->headerBytes);
  } else if (kind == EvidenceRead::table) {
    evidencePart (e->gpt, buf, e->tableBytes);
    mediaProbeSha256 (buf, e->tableBytes, e->entries);
  } else {
    mediaProbeSha256 (buf, 4096, e->root);
  }
  return status;
}
