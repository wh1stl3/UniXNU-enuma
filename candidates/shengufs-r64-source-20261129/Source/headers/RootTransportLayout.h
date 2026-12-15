// SPDX-License-Identifier: BSD-2-Clause-Patent
enum : uint32_t {
  kUcdOffset = 4096,
  kRspOffset = 512,
  kPrdtOffset = 1024,
  kDataOffset = 8192,
  kDataMax = 524288,
  kMaxPrdtBytes = 262144,
  kMaxPrdtEntries = 2,
  kDmaBytes = kDataOffset + kDataMax,
};
