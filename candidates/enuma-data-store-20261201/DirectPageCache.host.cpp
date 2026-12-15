// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "DirectPageCache.h"
#include "DirectDisk.h"

namespace {

struct MockStore {
  std::vector<uint8_t> blocks;
  DirectPageCache<> *cache = nullptr;
  uint64_t pageBase = 0;
  uint64_t lastWriteBlock = 0;
  uint32_t lastWriteCount = 0;
  uint32_t hwReads = 0;
  uint32_t hwWrites = 0;
  uint32_t failWriteCall = 0;

  explicit MockStore (uint64_t totalBlocks) : blocks (totalBlocks * 4096, 0) {}

  bool rawRead (uint64_t b, uint32_t n, void *d)
  {
    ++hwReads;
    if (b + n > blocks.size () / 4096) return false;
    memcpy (d, blocks.data () + b * 4096, size_t (n) * 4096);
    return true;
  }

  bool rawWrite (uint64_t b, uint32_t n, const void *s)
  {
    ++hwWrites;
    if (hwWrites == failWriteCall) return false;
    if (b + n > blocks.size () / 4096) return false;
    memcpy (blocks.data () + b * 4096, s, size_t (n) * 4096);
    return true;
  }

  bool read (uint64_t b, uint32_t n, void *d)
  {
    if (cache && b >= pageBase) {
      uint32_t i = 0;
      uint8_t *dst = static_cast<uint8_t *> (d);
      while (i < n) {
        if (const uint8_t *hit = cache->lookup (b + i)) {
          memcpy (dst + size_t (i) * 4096, hit, 4096);
          ++i;
          continue;
        }
        uint32_t run = 1;
        bool trailingHit = false;
        while (i + run < n) {
          if (const uint8_t *hit = cache->lookup (b + i + run)) {
            memcpy (dst + size_t (i + run) * 4096, hit, 4096);
            trailingHit = true;
            break;
          }
          ++run;
        }
        if (!rawRead (b + i, run, dst + size_t (i) * 4096)) return false;
        cache->putRange (b + i, run, dst + size_t (i) * 4096);
        i += run + (trailingHit ? 1 : 0);
      }
      return true;
    }
    return rawRead (b, n, d);
  }

  bool write (uint64_t b, uint32_t n, const void *s)
  {
    if (cache && b >= pageBase) {
      lastWriteBlock = b;
      lastWriteCount = n;
      const bool ok = rawWrite (b, n, s);
      if (ok) {
        cache->putRange (b, n, s);
      } else {
        cache->invalidateRange (b, n);
        lastWriteCount = 0;
      }
      return ok;
    }
    const bool ok = rawWrite (b, n, s);
    if (!ok && cache && lastWriteCount) {
      cache->invalidateRange (lastWriteBlock, lastWriteCount);
      lastWriteCount = 0;
    }
    return ok;
  }

  bool sync ()
  {
    return true;
  }
};

struct MockBuf {
  std::vector<uint8_t> data;
  explicit MockBuf (size_t n) : data (n, 0) {}
  uint64_t read (uint64_t at, void *p, uint64_t n)
  {
    memcpy (p, data.data () + at, n);
    return n;
  }
  uint64_t copy (uint64_t at, const void *p, uint64_t n)
  {
    memcpy (data.data () + at, p, n);
    return n;
  }
};

static void fillPage (uint8_t *dst, uint64_t tag)
{
  for (size_t i = 0; i < 4096; ++i) dst[i] = static_cast<uint8_t> ((tag * 31 + i) & 0xff);
}

static void testLruSmall ()
{
  DirectPageCache<4, 8> cache;
  std::vector<uint8_t> pool (4 * 4096, 0);
  cache.init (pool.data ());

  uint8_t page[4096];
  for (uint64_t i = 0; i < 4; ++i) {
    fillPage (page, i + 1);
    cache.put (i, page);
  }
  assert (cache.count () == 4);
  // Touch page 0 so page 1 becomes LRU.
  assert (cache.lookup (0) != nullptr);
  fillPage (page, 5);
  cache.put (4, page);
  assert (cache.count () == 4);
  assert (cache.lookup (1) == nullptr);
  assert (cache.lookup (0) != nullptr);
  assert (cache.lookup (2) != nullptr);
  assert (cache.lookup (3) != nullptr);
  assert (cache.lookup (4) != nullptr);

  // invalidateRange small & large
  cache.invalidateRange (2, 2);
  assert (cache.count () == 2);
  assert (cache.lookup (2) == nullptr && cache.lookup (3) == nullptr);
  cache.invalidateRange (0, 100);
  assert (cache.count () == 0);
  assert (cache.lookup (0) == nullptr && cache.lookup (4) == nullptr);
}

static void testFullCapacity ()
{
  auto cache = std::make_unique<DirectPageCache<4096>> ();
  std::vector<uint8_t> pool (DirectPageCache<4096>::kPoolBytes, 0);
  cache->init (pool.data ());

  uint8_t page[4096];
  for (uint64_t i = 0; i < 4096; ++i) {
    fillPage (page, i + 10);
    cache->put (i, page);
  }
  assert (cache->count () == 4096);
  for (uint64_t i = 0; i < 4096; ++i) {
    const uint8_t *got = cache->lookup (i);
    assert (got != nullptr);
    fillPage (page, i + 10);
    assert (memcmp (got, page, 4096) == 0);
  }
  fillPage (page, 9999);
  cache->put (4096, page);
  assert (cache->count () == 4096);
  assert (cache->lookup (0) == nullptr);
  assert (cache->lookup (4096) != nullptr);
}

static void testDirectDiskWriteThroughAndFailInvalidate ()
{
  constexpr uint64_t kPages = 256;
  constexpr uint32_t kStagePages = 128;
  uint8_t seedHash[32] = {};
  RamSparseDisk seed = {};
  seed.bytes = kPages * 4096;

  std::vector<uint8_t> bitmap (persist::bitmapBlocks (kPages) * 4096, 0);
  std::vector<uint8_t> stage (kStagePages * 4096, 0);
  auto cache = std::make_unique<DirectPageCache<>> ();
  std::vector<uint8_t> pool (DirectPageCache<>::kPoolBytes, 0);
  cache->init (pool.data ());

  MockStore store (persist::windowBlocks (kPages));
  persist::Overlay ov;
  assert (ov.open (store, kPages, seedHash, false, bitmap.data (), true) == persist::Open::Fresh);
  store.cache = cache.get ();
  store.pageBase = 1 + persist::bitmapBlocks (kPages);

  // 1. Write 128 pages (512 KiB) through DirectDisk: populates cache.
  MockBuf wbuf (128 * 4096);
  for (uint64_t i = 0; i < 128; ++i) fillPage (wbuf.data.data () + i * 4096, i + 100);
  bool storeErr = false;
  uint64_t done = directDiskIO (seed, ov, store, stage.data (), kStagePages, true, 0, 128 * 4096, wbuf, &storeErr);
  assert (done == 128 * 4096 && !storeErr);

  // 2. Read back 128 pages: 0 hardware reads (100% cache hit).
  uint32_t readsBefore = store.hwReads;
  MockBuf rbuf (128 * 4096);
  done = directDiskIO (seed, ov, store, stage.data (), kStagePages, false, 0, 128 * 4096, rbuf, &storeErr);
  assert (done == 128 * 4096 && !storeErr);
  assert (store.hwReads == readsBefore);
  assert (memcmp (rbuf.data.data (), wbuf.data.data (), 128 * 4096) == 0);

  // 3. Invalidate a middle subrange [10..20): only missing run hits hwReads.
  cache->invalidateRange (store.pageBase + 10, 10);
  std::fill (rbuf.data.begin (), rbuf.data.end (), 0);
  done = directDiskIO (seed, ov, store, stage.data (), kStagePages, false, 0, 128 * 4096, rbuf, &storeErr);
  assert (done == 128 * 4096 && !storeErr);
  assert (store.hwReads == readsBefore + 1);
  assert (memcmp (rbuf.data.data (), wbuf.data.data (), 128 * 4096) == 0);

  // 4. Write failure on bitmap block after page write: cache must invalidate!
  MockBuf wnew (4096);
  fillPage (wnew.data.data (), 777);
  // Page 200 is not yet in bitmap: writeRun writes page 200 (call +1) then bitmap (call +2).
  // First seed page 200 in cache as if read/written earlier, then fail on bitmap write.
  cache->put (store.pageBase + 200, wbuf.data.data ());
  store.failWriteCall = store.hwWrites + 2;
  done = directDiskIO (seed, ov, store, stage.data (), kStagePages, true, 200 * 4096, 4096, wnew, &storeErr);
  assert (done == 0 && storeErr);
  assert (cache->lookup (store.pageBase + 200) == nullptr);

  // 5. Direct page write failure: cache must invalidate!
  store.failWriteCall = store.hwWrites + 1;
  done = directDiskIO (seed, ov, store, stage.data (), kStagePages, true, 0, 4096, wnew, &storeErr);
  assert (done == 0 && storeErr);
  assert (cache->lookup (store.pageBase + 0) == nullptr);
}

}  // namespace

int main ()
{
  (void) &seedCountNonzero;
  testLruSmall ();
  testFullCapacity ();
  testDirectDiskWriteThroughAndFailInvalidate ();
  puts ("PASS: DirectPageCache 4096-page LRU, eviction, 512K write-through, partial miss-run, write-fail invalidation");
  return 0;
}
