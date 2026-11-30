// SPDX-License-Identifier: BSD-2-Clause-Patent
namespace {
struct EvidenceSeed {
  uint64_t bytes, logical;
  uint8_t packed[32], raw[32];
};

static bool evidenceSeed (EvidenceSeed &seed)
{
  auto *map = IORegistryEntry::fromPath ("/chosen/memory-map", gIODTPlane);
  if (!map) return false;
  auto *packed = OSDynamicCast (OSData, map->getProperty ("PackedRAMDisk"));
  uint64_t phys = 0;
  if (packed && packed->getLength () == 16 && !map->getProperty ("RAMDisk")) {
    auto *p = static_cast<const uint8_t *> (packed->getBytesNoCopy ());
    phys = evidenceLe (p, 8);
    seed.bytes = evidenceLe (p + 8, 8);
  }
  map->release ();
  if (!seed.bytes || (phys & 4095) || phys < gPhysBase ||
      seed.bytes > gPhysSize || phys - gPhysBase > gPhysSize - seed.bytes) return false;
  auto *p = reinterpret_cast<const uint8_t *> (ml_static_ptovirt (phys));
  if (!ramPackedLayout (p, seed.bytes, &seed.logical) || seed.logical > 0x80000000ULL) return false;

  mediaProbeSha256 (p, seed.bytes, seed.packed);
  static const uint8_t zero[4096] = {};
  const uint64_t regions = ramU64 (p + 24);
  uint64_t cursor = 32 + regions * 16, end = 0;
  SHA256_CTX ctx;
  SHA256_Init (&ctx);
  for (uint64_t i = 0; i < regions; ++i) {
    const uint64_t at = ramU64 (p + 32 + i * 16), len = ramU64 (p + 40 + i * 16);
    for (; end < at; end += 4096) SHA256_Update (&ctx, zero, sizeof (zero));
    SHA256_Update (&ctx, p + cursor, len);
    cursor += len;
    end = at + len;
  }
  for (; end < seed.logical; end += 4096) SHA256_Update (&ctx, zero, sizeof (zero));
  SHA256_Final (seed.raw, &ctx);
  return true;
}

static bool evidenceBackup (EvidenceCapture &e, uint8_t out[32])
{
  if (hostRead4k (0, e.lastLba, 1, gScratch) != kIOReturnSuccess || gHost.poisoned) return false;
  const uint32_t bytes = le32 (gScratch + 12);
  const uint64_t table = le64 (gScratch + 72);
  if (memcmp (gScratch, "EFI PART", 8) || le32 (gScratch + 8) != 0x10000 ||
      bytes < 92 || bytes > 4096 || le32 (gScratch + 20) ||
      rootCrc32 (gScratch, bytes, true) != le32 (gScratch + 16) ||
      le64 (gScratch + 24) != e.lastLba || le64 (gScratch + 32) != 1 ||
      le64 (gScratch + 40) != e.first || le64 (gScratch + 48) != e.last ||
      memcmp (gScratch + 56, e.guid, sizeof (e.guid)) ||
      le32 (gScratch + 80) != e.tableBytes / 128 || le32 (gScratch + 84) != 128 ||
      le32 (gScratch + 88) != e.tableCrc || table <= e.last || table >= e.lastLba ||
      e.lastLba - table < 4) return false;
  evidencePart (e.gpt, gScratch, bytes);
  if (hostRead4k (0, table, (e.tableBytes + 4095) / 4096, gScratch) != kIOReturnSuccess ||
      gHost.poisoned) return false;
  uint8_t digest[32];
  mediaProbeSha256 (gScratch, e.tableBytes, digest);
  if (memcmp (digest, e.entries, sizeof (digest))) return false;
  evidencePart (e.gpt, gScratch, e.tableBytes);
  SHA256_Final (out, &e.gpt);
  return true;
}

static int evidenceRole (const char *name)
{
  if (!strcmp (name, "OS")) return 0;
  if (!strcmp (name, "SystemOS")) return 1;
  return -1;
}

__attribute__((noinline)) static const char *collectStoreEvidence (EvidenceCapture &e, RootLayout &layout, uint8_t gpt[32],
                                         uint8_t (&policy)[2][48], EvidenceSeed &seed)
{
  uint8_t cdb[10] = {0x25};
  uint32_t scsi = 0;
  if (hostScsi (0, cdb, sizeof (cdb), true, 8, 200000, &scsi) != kIOReturnSuccess ||
      !gHost.ready || gHost.poisoned) return "capacity";
  e.lastLba = loadBe32 (gHost.virt + kDataOffset);
  if (!e.lastLba || e.lastLba == UINT32_MAX || loadBe32 (gHost.virt + kDataOffset + 4) != 4096)
    return "capacity-geometry";
  const char *why = "";
  if (!findRootLayout (&layout, &why, &e)) return why;
  if (layout.manifestStatus != 0) return "SHNGROOT";
  if (!evidenceBackup (e, gpt)) return "backup-GPT";
  if (layout.windows != 2) return "root-roles";
  char uuid[2][37] = {};
  for (unsigned i = 0; i < layout.windows; ++i) {
    const auto &w = layout.window[i];
    const int role = evidenceRole (w.name);
    if (role < 0 || uuid[role][0]) return "root-roles";
    auto *block = OSTypeAlloc (NativeUfsBlock);
    if (!block) return "policy-allocation";
    const bool ok = block->init (static_cast<OSDictionary *> (nullptr)) &&
        block->configure (w.name, layout.userdataFirst * 4096ULL + w.offset, w.size) &&
        block->signedVolumeUuid (uuid[role]);
    if (ok) block->evidencePolicy (policy[role]);
    block->release ();
    if (!ok) return "root-policy";
  }
  if (!strcmp (uuid[0], uuid[1])) return "duplicate-root-uuid";
  if (!evidenceSeed (seed)) return "packed-seed";
  return nullptr;
}

static void evidenceLine (const char *name, const uint8_t *bytes, unsigned count)
{
  static const char alphabet[] = "0123456789abcdef";
  char hex[97] = {};
  for (unsigned i = 0; i < count; ++i) {
    hex[2 * i] = alphabet[bytes[i] >> 4];
    hex[2 * i + 1] = alphabet[bytes[i] & 15];
  }
  IOLog ("ENUSTOR1_MAINT %s=%s\n", name, hex);
}

__attribute__((noinline)) static void enumaStoreEvidence (const UfsMediaIdentity &media)
{
  EvidenceCapture capture {};
  EvidenceSeed seed {};
  RootLayout layout {};
  uint8_t gpt[32], policy[2][48];
  const char *why = collectStoreEvidence (capture, layout, gpt, policy, seed);
  if (why || !gHost.ready || gHost.poisoned) {
    IOLog ("ENUSTOR1_MAINT denied stage=%s result=%08x poison=%u\n",
           why ? why : "host", gRootDiagnostic.result, unsigned (gHost.poisoned));
    return;
  }
  IOLog ("ENUSTOR1_MAINT geometry lun=0 last=%u block=4096 seed_bytes=%llu seed_logical=%llu\n",
         capture.lastLba, (unsigned long long) seed.bytes, (unsigned long long) seed.logical);
  evidenceLine ("media", media.mediaIDHash, 32);
  evidenceLine ("gpt", gpt, 32);
  evidenceLine ("root", capture.root, 32);
  evidenceLine ("os", policy[0], 48);
  evidenceLine ("systemos", policy[1], 48);
  evidenceLine ("packed", seed.packed, 32);
  evidenceLine ("seed", seed.raw, 32);
  IOLog ("ENUSTOR1_MAINT terminal acquisition-complete; offline validation required; no grant\n");
}

static void enumaNormalEvidence (const EvidenceCapture &e, const RootLayout &layout, NativeUfsBlock **blocks)
{
  uint8_t policy[2][48] = {};
  for (unsigned i = 0; i < layout.windows; ++i) {
    const int role = evidenceRole (layout.window[i].name);
    if (role >= 0) blocks[i]->evidencePolicy (policy[role]);
  }
  // This capture never survives root preparation; no later host can inherit it.
  IOLog ("ENUSTOR1_NORMAL incomplete primary=%u missing=media,capacity,backup,selected-seed\n", e.tableBytes);
}
}
