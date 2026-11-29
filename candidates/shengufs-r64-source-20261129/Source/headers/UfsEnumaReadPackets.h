// SPDX-License-Identifier: BSD-2-Clause-Patent
// Offline packet pipeline; transport ownership and cache maintenance are external.
#ifndef UFS_ENUMA_READ_PACKETS_H
#define UFS_ENUMA_READ_PACKETS_H
#include "UfsEnumaReadContract.h"
#include <stddef.h>
#include <stdint.h>
namespace UfsEnumaPacket {
// Layout matches RootTransportLayout.h and RootCommands.h at e2b32cc.
struct Layout { uint8_t utrd[32], padding[4064], ucd[4096], data[131072]; };
static_assert(sizeof(Layout)==139264, "DMA size");
static_assert(offsetof(Layout,ucd)==4096 && offsetof(Layout,data)==8192, "DMA offsets");
static constexpr size_t responseOffset=512, prdtOffset=1024;
static_assert(responseOffset+512<=prdtOffset && prdtOffset+16<=4096, "UCD regions");
enum class Stage { Input, Nop, Query, Tur, Capacity, Read, Compare, Done };
enum class Status { Ok, Input, Transport, Unsupported, Ocs, Response, Power, Geometry, Mismatch };
enum class Transfer { Complete, Unsupported, Failed };
struct Result { Stage stage; Status status; };
// Complete means DMA completion and CPU visibility have been established by the
// port; on Failed/Unsupported the pipeline MUST NOT read or touch the frame again.
using Submit = Transfer (*)(void *, Layout *, uint32_t dataBytes);
struct Port { void *context; Submit submit; };
struct ExpectedBlock { uint8_t bytes[4096]; };
static inline void putLe32(uint8_t *p,uint32_t x) {
  for (unsigned i=0;i<4;++i) p[i]=uint8_t(x>>(8*i));
}
static inline void putBe32(uint8_t *p,uint32_t x) {
  for (unsigned i=0;i<4;++i) p[i]=uint8_t(x>>(24-8*i));
}
static inline uint32_t be32(const uint8_t *p) {
  return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3];
}
static inline void zero(uint8_t *p,size_t n) { for(size_t i=0;i<n;++i) p[i]=0; }
static inline uint8_t ocs(const Layout &f) { return f.utrd[8]&0x0fU; }
static inline bool make(Layout &f, const UfsEnumaRead::ActualDma &dma, Stage stage,
                        uint8_t lun,uint32_t lba,uint32_t bytes) {
  if (dma.device > UINT64_MAX-8192 || bytes>4096 || (bytes&3)) return false;
  if ((stage==Stage::Capacity && bytes!=8) || (stage==Stage::Read && !bytes) ||
      ((stage==Stage::Nop || stage==Stage::Query || stage==Stage::Tur) && bytes)) return false;
  if (stage!=Stage::Nop && stage!=Stage::Query && stage!=Stage::Tur &&
      stage!=Stage::Capacity && stage!=Stage::Read) return false;
  zero(f.utrd,sizeof(f.utrd)); zero(f.ucd,prdtOffset+16); if(bytes) zero(f.data,bytes);
  uint64_t ucd=dma.device+4096, data=dma.device+8192;
  putLe32(f.utrd,0x10000000U | (bytes ? 2U<<25 : 0)); putLe32(f.utrd+8,15);
  putLe32(f.utrd+16,uint32_t(ucd)); putLe32(f.utrd+20,uint32_t(ucd>>32));
  putLe32(f.utrd+24,(512U>>2)|((responseOffset>>2)<<16));
  putLe32(f.utrd+28,(bytes?1U:0U)|((prdtOffset>>2)<<16));
  if(bytes) { putLe32(f.ucd+prdtOffset,uint32_t(data)); putLe32(f.ucd+prdtOffset+4,uint32_t(data>>32));
              putLe32(f.ucd+prdtOffset+12,bytes-1); }
  uint8_t *q=f.ucd;
  if(stage==Stage::Nop) q[3]=1;
  else if(stage==Stage::Query) { q[0]=0x16; q[3]=1; q[5]=1; q[12]=3; q[13]=2; }
  else {
    q[0]=1; q[1]=bytes?0x40:0; q[2]=lun; putBe32(q+12,bytes);
    if(stage==Stage::Capacity) q[16]=0x25;
    if(stage==Stage::Read) { q[16]=0x28; putBe32(q+18,lba); q[24]=1; }
  }
  return true;
}
static inline Status response(const Layout &f,Stage stage,uint8_t lun) {
  if (ocs(f)!=0) return Status::Ocs;
  const uint8_t *r=f.ucd+responseOffset;
  const bool scsi=stage==Stage::Tur || stage==Stage::Capacity || stage==Stage::Read;
  if (r[0]!=(scsi?0x21:stage==Stage::Nop?0x20:0x36) || r[2]!=(scsi?lun:0) ||
      r[3]!=(scsi?0:1) || r[8] || r[10] || r[11] || r[6] || r[7]) return Status::Response;
  if(scsi && ((r[1]&0x60) || be32(r+12))) return Status::Response;
  if(stage==Stage::Query && (r[12]!=3 || r[13]!=2 || r[14] || r[15])) return Status::Response;
  return Status::Ok;
}
static inline Result run(Layout *frame,const UfsEnumaRead::Profile *p,
                         UfsEnumaRead::ActualDma dma,ExpectedBlock *snapshot,Port port) {
  if (!frame || !snapshot || !port.submit || !p || dma.va!=reinterpret_cast<uintptr_t>(frame) ||
      UfsEnumaRead::validateDma(p,dma)!=UfsEnumaRead::Error::Ok) return {Stage::Input,Status::Input};
  UfsEnumaRead::Range expected {reinterpret_cast<uintptr_t>(p->expected), p->expectedBytes};
  UfsEnumaRead::Range memory {dma.va, dma.bytes};
  UfsEnumaRead::Range profileMemory {reinterpret_cast<uintptr_t>(p), sizeof(*p)};
  UfsEnumaRead::Range snapshotMemory {reinterpret_cast<uintptr_t>(snapshot), sizeof(*snapshot)};
  if (!UfsEnumaRead::validRange(expected) || UfsEnumaRead::overlaps(expected,memory) ||
      UfsEnumaRead::overlaps(profileMemory,memory) || UfsEnumaRead::overlaps(snapshotMemory,memory) ||
      UfsEnumaRead::overlaps(snapshotMemory,profileMemory) || UfsEnumaRead::overlaps(snapshotMemory,expected))
    return {Stage::Input,Status::Input};
  for(uint32_t i=0;i<p->blockSize;++i) snapshot->bytes[i]=p->expected[i];
  const Stage stages[]={Stage::Nop,Stage::Query,Stage::Tur,Stage::Capacity,Stage::Read};
  for(Stage s:stages) {
    uint32_t bytes=s==Stage::Capacity?8:s==Stage::Read?p->blockSize:0;
    if(!make(*frame,dma,s,uint8_t(p->lun),p->readBlock,bytes)) return {s,Status::Input};
    Transfer t=port.submit(port.context,frame,bytes); // exactly one submission per stage
    if(t!=Transfer::Complete) return {s,t==Transfer::Unsupported?Status::Unsupported:Status::Transport};
    Status status=response(*frame,s,uint8_t(p->lun));
    if(status!=Status::Ok) return {s,status};
    if(s==Stage::Query && (be32(frame->ucd+responseOffset+20)&0xff)!=0x11) return {s,Status::Power};
    if(s==Stage::Capacity && (be32(frame->data)==UINT32_MAX ||
       be32(frame->data)!=p->lastBlock || be32(frame->data+4)!=p->blockSize)) return {s,Status::Geometry};
  }
  for(uint32_t i=0;i<p->blockSize;++i)
    if(frame->data[i]!=snapshot->bytes[i]) return {Stage::Compare,Status::Mismatch};
  return {Stage::Done,Status::Ok};
}
}
#endif
