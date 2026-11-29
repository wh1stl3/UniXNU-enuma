// SPDX-License-Identifier: BSD-2-Clause-Patent
// Arithmetic precheck only: NEVER an admission or a physical-contiguity proof.
#ifndef UFS_BYPASS_EXTENT_H
#define UFS_BYPASS_EXTENT_H
#include "UfsObservedSmmu.h"
#include "UfsEnumaReadPackets.h"
namespace UfsBypassExtent {
static inline ObservedSmmu::Status check(const ObservedSmmu::ObservedBypassIdentity &observed,
                                        UfsEnumaRead::ActualDma dma) {
  using namespace ObservedSmmu;
  const uint64_t total = sizeof(UfsEnumaPacket::Layout);
  if (!dma.va || !dma.pa || dma.device != dma.pa || dma.bytes != total ||
      (dma.va & 4095) || (dma.pa & 4095) || dma.va > UINT64_MAX-(total-1) ||
      dma.pa > UINT64_MAX-(total-1)) return Status::Failure;
  // UTRL, entire UCD (including response), PRDT subrange, entire data allocation.
  DmaExtents parts {{dma.device,4096}, {dma.device+4096,4096},
                    {dma.device+4096+UfsEnumaPacket::prdtOffset,16},
                    {dma.device+8192,131072}};
  return validateDmaRanges(observed, parts);
}
}
#endif
