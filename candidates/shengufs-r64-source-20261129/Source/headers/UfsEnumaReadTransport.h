// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private single-slot transport. Hardware implementation is gated by NoContract.
#ifndef UFS_ENUMA_READ_TRANSPORT_H
#define UFS_ENUMA_READ_TRANSPORT_H
#include "UfsEnumaReadPackets.h"
namespace UfsEnumaTransport {
enum class Failure { Ok, Input, Version, Capability, HceHcs, TrBusy, TmBusy, Fatal,
                     Stop, Base, Start, Ready };
static constexpr uint32_t fatalMask=0x71884; // includes UIC_ERROR; bit 12 conservatively rejects
// Ops::read/write are ordered HC MMIO; Ops::delay is a bounded pacing step.
template<class Ops> static bool wait(Ops &o,unsigned off,uint32_t mask,uint32_t value) {
  for(unsigned n=0;n<10000;++n) { if((o.read(off)&mask)==value) return true; o.delay(10); }
  return false;
}
template<class Ops> static Failure queue(Ops &o,uint64_t device,uint64_t bytes,
                                         UfsEnumaRead::Layout layout,uint32_t observedVersion) {
  if(!bytes || device>UINT64_MAX-(bytes-1)) return Failure::Input;
  if(layout==UfsEnumaRead::Layout::Unknown ||
     UfsEnumaRead::selectLayout(observedVersion)!=layout ||
     o.read(0x08)!=observedVersion) return Failure::Version;
  // RootCommands uses CAP bit 24 for 64-bit DMA support.
  if(!(o.read(0)&0x01000000U) && device+bytes-1>0xffffffffULL) return Failure::Capability;
  if(!(o.read(0x34)&1) || (o.read(0x30)&15)!=15) return Failure::HceHcs;
  if(o.read(0x58)) return Failure::TrBusy;
  if(o.read(0x78)) return Failure::TmBusy;
  if(o.read(0x20)&fatalMask) return Failure::Fatal;
  o.write(0x24,0); o.write(0x60,0);
  if(!wait(o,0x60,1,0)) return Failure::Stop;
  o.write(0x50,uint32_t(device)); o.write(0x54,uint32_t(device>>32));
  if(o.read(0x50)!=uint32_t(device) || o.read(0x54)!=uint32_t(device>>32)) return Failure::Base;
  uint32_t status=o.read(0x20); if(status&fatalMask) return Failure::Fatal;
  if(status&1U) o.write(0x20,1U); // W1C: acknowledge transfer completion only
  o.write(0x60,1);
  if(!wait(o,0x60,1,1)) return Failure::Start;
  if(!wait(o,0x30,3,3)) return Failure::Ready;
  return Failure::Ok;
}
// Caller constructs the descriptor once; failure poisons it and terminates the
// pipeline. expire() is a bounded monotonic deadline; no retry or cancel.
template<class Ops> static UfsEnumaPacket::Transfer submit(Ops &o,UfsEnumaPacket::Layout *frame,
                                                          uint32_t bytes) {
  using UfsEnumaPacket::Transfer;
  if(o.poisoned || !frame || bytes>4096 || (bytes&3)) return Transfer::Failed;
  if(o.read(0x58) || (o.read(0x20)&fatalMask)) { o.poisoned=true; return Transfer::Failed; }
  o.clean(frame,sizeof(*frame));
  o.write(0x20,1); o.beginDeadline(); o.write(0x58,1);
  for (unsigned iteration=0;iteration<500000;++iteration) {
    uint32_t db=o.read(0x58), is=o.read(0x20);
    if(is&fatalMask) { o.poisoned=true; return Transfer::Failed; }
    if(!(db&1)) {
      o.invalidate(frame,64);
      if(UfsEnumaPacket::ocs(*frame)!=15) { o.invalidate(frame,sizeof(*frame)); return Transfer::Complete; }
    }
    if(o.expired()) { o.poisoned=true; return Transfer::Failed; }
    o.delay(2);
  }
  o.poisoned=true;
  return Transfer::Failed;
}
}
#endif
