// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Bounded clean-page LRU read cache (default 4096 x 4096-byte pages = 16 MiB) for DirectDisk.
// Caller owns the backing page pool (Capacity * 4096 bytes) and serializes all accesses.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

template <uint32_t Capacity = 4096, uint32_t HashBuckets = Capacity * 2>
struct DirectPageCache {
  static_assert (Capacity > 0, "Capacity must be non-zero");
  static_assert ((HashBuckets & (HashBuckets - 1)) == 0, "HashBuckets must be a power of two");

  static constexpr uint32_t kPageBytes = 4096;
  static constexpr uint32_t kCapacity = Capacity;
  static constexpr size_t kPoolBytes = size_t (Capacity) * kPageBytes;
  static constexpr uint32_t kNone = UINT32_MAX;

  struct Slot {
    uint64_t page;
    uint32_t prev;
    uint32_t next;
    uint32_t hashNext;
    bool valid;
  };

  uint8_t *pool = nullptr;
  uint32_t used = 0;
  uint32_t live = 0;
  uint32_t head = kNone;
  uint32_t tail = kNone;
  uint32_t freeHead = kNone;
  uint32_t buckets[HashBuckets];
  Slot slots[Capacity];

  static uint32_t bucketOf (uint64_t page)
  {
    uint64_t mixed = page ^ (page >> 17) ^ (page >> 33);
    return static_cast<uint32_t> (mixed) & (HashBuckets - 1);
  }

  void clear ()
  {
    used = 0;
    live = 0;
    head = kNone;
    tail = kNone;
    freeHead = kNone;
    for (uint32_t i = 0; i < HashBuckets; ++i) buckets[i] = kNone;
    for (uint32_t i = 0; i < Capacity; ++i) slots[i] = {};
  }

  void init (uint8_t *dataPool)
  {
    pool = dataPool;
    clear ();
  }

  uint32_t count () const { return live; }

  const uint8_t *lookup (uint64_t page)
  {
    if (!pool) return nullptr;
    uint32_t idx = findSlot (page);
    if (idx == kNone) return nullptr;
    moveToHead (idx);
    return pool + size_t (idx) * kPageBytes;
  }

  void put (uint64_t page, const void *src)
  {
    if (!pool || !src) return;
    uint32_t idx = findSlot (page);
    if (idx != kNone) {
      memcpy (pool + size_t (idx) * kPageBytes, src, kPageBytes);
      moveToHead (idx);
      return;
    }
    if (freeHead != kNone) {
      idx = freeHead;
      freeHead = slots[idx].hashNext;
    } else if (used < Capacity) {
      idx = used++;
    } else {
      idx = tail;
      removeSlot (idx);
    }
    uint32_t b = bucketOf (page);
    slots[idx].page = page;
    slots[idx].valid = true;
    slots[idx].hashNext = buckets[b];
    buckets[b] = idx;
    attachHead (idx);
    ++live;
    memcpy (pool + size_t (idx) * kPageBytes, src, kPageBytes);
  }

  void putRange (uint64_t firstPage, uint32_t pageCount, const void *src)
  {
    if (!pool || !src || !pageCount) return;
    const uint8_t *bytes = static_cast<const uint8_t *> (src);
    uint32_t start = pageCount > Capacity ? pageCount - Capacity : 0;
    for (uint32_t i = start; i < pageCount; ++i) {
      put (firstPage + i, bytes + size_t (i) * kPageBytes);
    }
  }

  void invalidate (uint64_t page)
  {
    if (!pool || !live) return;
    uint32_t idx = findSlot (page);
    if (idx == kNone) return;
    removeSlot (idx);
    slots[idx].hashNext = freeHead;
    freeHead = idx;
  }

  void invalidateRange (uint64_t firstPage, uint64_t pageCount)
  {
    if (!pool || !live || !pageCount) return;
    if (pageCount <= Capacity) {
      for (uint64_t i = 0; i < pageCount; ++i) {
        invalidate (firstPage + i);
      }
      return;
    }
    for (uint32_t idx = 0; idx < used; ++idx) {
      if (slots[idx].valid && slots[idx].page >= firstPage && slots[idx].page - firstPage < pageCount) {
        removeSlot (idx);
        slots[idx].hashNext = freeHead;
        freeHead = idx;
      }
    }
  }

private:
  uint32_t findSlot (uint64_t page) const
  {
    uint32_t idx = buckets[bucketOf (page)];
    while (idx != kNone) {
      if (slots[idx].valid && slots[idx].page == page) return idx;
      idx = slots[idx].hashNext;
    }
    return kNone;
  }

  void attachHead (uint32_t idx)
  {
    slots[idx].prev = kNone;
    slots[idx].next = head;
    if (head != kNone) slots[head].prev = idx;
    else tail = idx;
    head = idx;
  }

  void detachList (uint32_t idx)
  {
    uint32_t p = slots[idx].prev;
    uint32_t n = slots[idx].next;
    if (p != kNone) slots[p].next = n;
    else head = n;
    if (n != kNone) slots[n].prev = p;
    else tail = p;
    slots[idx].prev = kNone;
    slots[idx].next = kNone;
  }

  void moveToHead (uint32_t idx)
  {
    if (head == idx) return;
    detachList (idx);
    attachHead (idx);
  }

  void removeSlot (uint32_t idx)
  {
    uint32_t b = bucketOf (slots[idx].page);
    uint32_t *cur = &buckets[b];
    while (*cur != kNone) {
      if (*cur == idx) {
        *cur = slots[idx].hashNext;
        break;
      }
      cur = &slots[*cur].hashNext;
    }
    detachList (idx);
    slots[idx].valid = false;
    slots[idx].hashNext = kNone;
    --live;
  }
};
