// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef UFS_WARM_INPUT_H
#define UFS_WARM_INPUT_H
#include <stddef.h>
#include <stdint.h>
#include "UfsPlatformResources.h"
#ifndef NATIVE_UFS_WARM_TARGET_BACKEND
#define NATIVE_UFS_WARM_TARGET_BACKEND 0
#endif
#if NATIVE_UFS_WARM_TARGET_BACKEND != 0 && NATIVE_UFS_WARM_TARGET_BACKEND != 1
#error Target backend switch must be zero or one
#endif
// Storage commands are read-only; execution includes HC writes and DMA.
// Explicit diagnostic inputs, NOT access/ownership or an issuer.
// A future admitted caller must provide real LU/capacity/known-block provenance
// and keep these expected bytes alive. There are no default/synthetic target inputs.
enum class UfsWarmOperation { KnownBlock, CapacityOnly };
struct UfsWarmDiagnosticInput {
  uint32_t version, lun, blockBytes, lastBlock, readBlock;
  const uint8_t *expected;
  size_t expectedBytes;
  UfsWarmOperation operation = UfsWarmOperation::KnownBlock;
};
#endif
