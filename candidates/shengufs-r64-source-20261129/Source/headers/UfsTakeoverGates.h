// SPDX-License-Identifier: BSD-2-Clause-Patent
// Named refusal points, not a source of DMA capabilities.
#ifndef UFS_TAKEOVER_GATES_H
#define UFS_TAKEOVER_GATES_H
namespace UfsTakeoverGates {
enum class Refusal { MissingSession, MissingHandoffProtection, MissingRoutingLease,
                     MissingDmaBinding, MissingQueuePermit };
static inline Refusal beginSession() { return Refusal::MissingSession; }
static inline Refusal handoffProtection() { return Refusal::MissingHandoffProtection; }
static inline Refusal routingLease() { return Refusal::MissingRoutingLease; }
static inline Refusal newDmaBinding() { return Refusal::MissingDmaBinding; }
static inline Refusal queuePermit() { return Refusal::MissingQueuePermit; }
}
#endif
