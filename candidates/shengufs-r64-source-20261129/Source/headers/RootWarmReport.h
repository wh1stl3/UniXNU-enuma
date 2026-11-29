// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ROOT_WARM_REPORT_H
#define ROOT_WARM_REPORT_H
// Cached software fields only. Print may format/log, never access HC or DMA.
template<class Print> static void ufsWarmCapacityReport(Print &print,bool ok,const char *why,
    const UfsRootDiagnostics &d,bool observed,uint32_t last,uint32_t bytes,bool poisoned) {
  const char *geometry=!observed ? "NOT_OBSERVED" : last==UINT32_MAX ? "RC16_SENTINEL" :
    last==UfsWarmDiagnostic::expectedBlocks-1 && bytes==UfsWarmDiagnostic::expectedBlockBytes ? "MATCH" : "MISMATCH";
  print("WARM-CAP2 %s\n",ok ? "COMPLETE" : "FAILED");
  print("WHY %s\n",why);
  print("CMD n=%u op=%02x LU=%u OCS=%02x SCSI=%04x\n",d.command,d.opcode,d.lun,d.ocs,d.scsi);
  print("PROTO=%u res=%u sense=%06x err=%08x\n",d.protocol,d.residual,d.sense,d.result);
  print("POLL=%u IS=%08x DB=%08x\n",d.polls,d.isSeen,d.dbSeen);
  print("PREIS=%08x published=%u poison=%u\n",d.isBefore,d.publicationPhase,unsigned(poisoned));
  print("RC10 observed=%u last=%08x bytes=%u\n",unsigned(observed),last,bytes);
  print("GEO %s expected=4096x61880320\n",geometry);
  print("%s\n","TERMINAL no retry; retained");
  print("%s\n","NO ROOT / NO BLOCK READ / NO STORE");
}
#endif
