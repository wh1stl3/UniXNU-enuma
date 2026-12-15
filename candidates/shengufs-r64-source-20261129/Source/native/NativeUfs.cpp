// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native sheng SM8550 UFS bring-up. Default-off: no MMIO is touched unless
// native-ufs-probe=1 is present. This is a register probe, not a storage driver.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <libkern/crypto/sha2.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
#include <sys/param.h>
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
#include "verified_root.h"
#include "VerifiedBlockPolicy.h"
extern "C" {
extern const struct vr_crypto vr_xnu_crypto;
extern const uint8_t verified_root_key[];
}
#endif
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSIterator.h>
#include <IOKit/IOBSD.h>
#include <kern/thread.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <pexpert/boot.h>
#include <kern/debug.h>
#include "GccUfs.h"
#include "RootDiagnostics.h"
#include "TransferPoll.h"
#if defined(__arm64__) && !(defined(NATIVE_UFS_OBSERVATION_ONLY) && NATIVE_UFS_OBSERVATION_ONLY) && !(defined(NATIVE_UFS_ENUMA_READ_DIAGNOSTIC) && NATIVE_UFS_ENUMA_READ_DIAGNOSTIC) && !(defined(NATIVE_UFS_REUSE_DIAGNOSTIC) && NATIVE_UFS_REUSE_DIAGNOSTIC)
#ifndef NATIVE_UFS_ENUMA_WARM_ADOPT
#define NATIVE_UFS_ENUMA_WARM_ADOPT 1
#endif
#ifndef NATIVE_UFS_WARM_TARGET_BACKEND
#define NATIVE_UFS_WARM_TARGET_BACKEND 1
#endif
#endif
#include "RootWarmInput.h"
#include "RootWarmDiagnostic.h"
#ifndef NATIVE_UFS_ENABLE_SM8550_LEGACY
#define NATIVE_UFS_ENABLE_SM8550_LEGACY 0
#endif
#if NATIVE_UFS_ENABLE_SM8550_LEGACY != 0 && NATIVE_UFS_ENABLE_SM8550_LEGACY != 1
#error NATIVE_UFS_ENABLE_SM8550_LEGACY must be 0 or 1
#endif
#if NATIVE_UFS_ENABLE_SM8550_LEGACY
#include "SmmuTakeover.h"
#endif
#include "UfsPlatformEntry.h"
#include "UfsReuseAdmission.h"
#include "UfsReuseReport.h"
#include "UfsEnumaReadEntry.h"
#include "UfsObservedSmmu.h" // isolated decoder; no production caller
#include "UfsThreeIdDiagnostic.h"
#include "UfsVisibleRoutesReport.h"
#ifndef NATIVE_UFS_SMMU_REVIEW_CANDIDATE
#define NATIVE_UFS_SMMU_REVIEW_CANDIDATE 0
#endif
#if NATIVE_UFS_SMMU_REVIEW_CANDIDATE != 0 && NATIVE_UFS_SMMU_REVIEW_CANDIDATE != 1
#error NATIVE_UFS_SMMU_REVIEW_CANDIDATE must be 0 or 1
#endif
#if NATIVE_UFS_SMMU_REVIEW_CANDIDATE
#include "UfsObservedSmmuCapture.h"
#include "UfsTakeoverGates.h"
#endif
#ifndef NATIVE_UFS_ENUMA_READ_DIAGNOSTIC
#define NATIVE_UFS_ENUMA_READ_DIAGNOSTIC 0
#endif
#if NATIVE_UFS_ENUMA_READ_DIAGNOSTIC != 0 && NATIVE_UFS_ENUMA_READ_DIAGNOSTIC != 1
#error NATIVE_UFS_ENUMA_READ_DIAGNOSTIC must be 0 or 1
#endif
#ifndef NATIVE_UFS_REUSE_DIAGNOSTIC
#define NATIVE_UFS_REUSE_DIAGNOSTIC 0
#endif

#if NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC && (!NATIVE_UFS_WARM_TARGET_BACKEND || !NATIVE_UFS_ENUMA_WARM_ADOPT || NATIVE_UFS_ENUMA_READ_DIAGNOSTIC || NATIVE_UFS_REUSE_DIAGNOSTIC || NATIVE_UFS_OBSERVATION_ONLY || NATIVE_UFS_VERSION_DIAGNOSTIC || NATIVE_UFS_EXTERNAL_STORE_PROVIDER || NATIVE_UFS_SMMU_REVIEW_CANDIDATE || NATIVE_UFS_ENUMA_THREE_ID_DIAGNOSTIC || NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC)
#error Warm capacity requires its independent warm target branch, not another diagnostic/store path
#endif

#ifndef NATIVE_UFS_EXTERNAL_STORE_PROVIDER
#define NATIVE_UFS_EXTERNAL_STORE_PROVIDER 0
#endif

#ifndef NATIVE_UFS_OBSERVATION_ONLY
#define NATIVE_UFS_OBSERVATION_ONLY 0
#endif
#if NATIVE_UFS_OBSERVATION_ONLY != 0 && NATIVE_UFS_OBSERVATION_ONLY != 1
#error NATIVE_UFS_OBSERVATION_ONLY must be 0 or 1
#endif
#if NATIVE_UFS_OBSERVATION_ONLY && (NATIVE_UFS_REUSE_DIAGNOSTIC != 1 || NATIVE_UFS_EXTERNAL_STORE_PROVIDER != 1)
#error Observation-only requires the diagnostic and external store provider
#endif
#if NATIVE_UFS_ENUMA_READ_DIAGNOSTIC && NATIVE_UFS_OBSERVATION_ONLY
#error Enuma read diagnostic cannot be combined with observation-only
#endif
#ifndef NATIVE_UFS_VERSION_DIAGNOSTIC
#define NATIVE_UFS_VERSION_DIAGNOSTIC 0
#endif
#if NATIVE_UFS_VERSION_DIAGNOSTIC != 0 && NATIVE_UFS_VERSION_DIAGNOSTIC != 1
#error NATIVE_UFS_VERSION_DIAGNOSTIC must be 0 or 1
#endif
#if NATIVE_UFS_VERSION_DIAGNOSTIC && !NATIVE_UFS_OBSERVATION_ONLY
#error Version diagnostic requires observation-only
#endif
#if NATIVE_UFS_ENUMA_THREE_ID_DIAGNOSTIC && (!NATIVE_UFS_SMMU_REVIEW_CANDIDATE || !NATIVE_UFS_ENUMA_READ_DIAGNOSTIC || NATIVE_UFS_REUSE_DIAGNOSTIC || NATIVE_UFS_OBSERVATION_ONLY || NATIVE_UFS_VERSION_DIAGNOSTIC || NATIVE_UFS_EXTERNAL_STORE_PROVIDER)
#error Three-ID diagnostic requires isolated candidate/read entry and excludes other diagnostic/store paths
#endif
#if NATIVE_UFS_VERSION_DIAGNOSTIC
#include "UfsVersionDiagnostic.h"
#endif

static UfsPlatform::Request ufsRequest (void)
{
  unsigned observe=0, root=0, probe=0;
  bool hasObserve=PE_parse_boot_argn ("native-ufs-observe-reuse", &observe, sizeof (observe));
  bool hasRoot=PE_parse_boot_argn ("native-ufs-root", &root, sizeof (root));
  bool hasProbe=PE_parse_boot_argn ("native-ufs-probe", &probe, sizeof (probe));
  unsigned enumaRead=0;
  bool hasEnumaRead=PE_parse_boot_argn ("native-ufs-enuma-read", &enumaRead, sizeof (enumaRead));
  if (hasEnumaRead) {
    unsigned extra=0;
    bool conflict = hasObserve || hasRoot || hasProbe;
    // Check every conflicting argument even if an earlier one was present.
    conflict |= PE_parse_boot_argn ("native-ufs-version-diagnostic", &extra, sizeof (extra));
    conflict |= PE_parse_boot_argn ("native-ufs-diagnostics", &extra, sizeof (extra));
    conflict |= PE_parse_boot_argn ("native-ufs-stats-delay", &extra, sizeof (extra));
    conflict |= PE_parse_boot_argn ("sheng-data-persist", &extra, sizeof (extra));
    conflict |= PE_parse_boot_argn ("sheng-log", &extra, sizeof (extra));
    conflict |= PE_parse_boot_argn ("sheng-log-reserve", &extra, sizeof (extra));
    return UfsEnumaReadEntry::request (NATIVE_UFS_ENUMA_READ_DIAGNOSTIC == 1,
                                      UfsEnumaReadEntry::exactArgument (PE_boot_args ()), conflict);
  }
#if NATIVE_UFS_VERSION_DIAGNOSTIC
  unsigned version=0;
  bool hasVersion=PE_parse_boot_argn ("native-ufs-version-diagnostic", &version, sizeof (version));
  if (!hasVersion || version != 1 || hasObserve || hasRoot || hasProbe) {
    return {UfsPlatform::Mode::Disabled, false, "version-diagnostic argument refusal"};
  }
  return UfsPlatform::request (true, true, 1, false, 0, false, 0);
#else
#if NATIVE_UFS_OBSERVATION_ONLY
  if (!hasObserve || observe != 1 || hasRoot || hasProbe) {
    return {UfsPlatform::Mode::Disabled, false, "observation-only argument refusal"};
  }
#endif
  return UfsPlatform::request (NATIVE_UFS_REUSE_DIAGNOSTIC == 1,
                               hasObserve, observe, hasRoot, root, hasProbe, probe);
#endif
}

static UfsRootDiagnostics gRootDiagnostic;
static bool gRootDiagnosticEnabled;
static void rootDiagnosticFailure (const char *reason);

extern "C" {
// Optional passive observer; absent in ordinary builds. It may run while a
// window lock is held, so its contract forbids blocking or transport access.
#if defined(XNU_BOOT_PROGRESS) && XNU_BOOT_PROGRESS
void boot_progress_poll (void) __attribute__((weak));
#endif
volatile uint32_t native_ufs_probe_calls = 0;
volatile uint32_t native_ufs_matched = 0;
volatile uint32_t native_ufs_probe_requested = 0;
volatile uint32_t native_ufs_mapped = 0;
volatile uint32_t native_ufs_status = 0;
// Root start: 1 entered, 2 host up, 3 layout found; the last soft-failure reason (a static string), for the boot page.
volatile uint32_t native_ufs_root_step = 0;
const char *volatile native_ufs_root_failure = nullptr;
volatile uint32_t native_ufs_cap = 0;
volatile uint32_t native_ufs_version = 0;
volatile uint32_t native_ufs_hcs = 0;
volatile uint32_t native_ufs_hce = 0;
volatile uint32_t native_ufs_utrl_ready = 0;
volatile uint32_t native_ufs_uic_status = 0;
volatile uint32_t native_ufs_uic_result = 0;
}

#if NATIVE_UFS_ENUMA_READ_DIAGNOSTIC
#include "UfsEnumaReadPackets.h"
#include "UfsEnumaReadTransport.h"
// POD only: no global OSSharedPtr constructor/destructor. Future acquisition
// must retain each object here before making it hardware-reachable.
struct EnumaReadRetained {
  IOMemoryMap *hcMap;
  IOBufferMemoryDescriptor *dma;
  UfsEnumaPacket::Layout *frame;
  UfsEnumaRead::ActualDma addresses;
  UfsEnumaPacket::ExpectedBlock expected;
  volatile unsigned stage;
  volatile unsigned reason;
  bool poisoned;
};
static EnumaReadRetained gEnumaReadRetained = {};
static unsigned gEnumaReadClaim;
#if NATIVE_UFS_SMMU_REVIEW_CANDIDATE && !NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC
// One identity for this once-only entry, independently owned by the caller.
static constexpr uint64_t gEnumaObservationSession=UfsObservation::threeIdSession;
#endif
// Retain an internal target object body for review/testing even while the
// production provider is a compile-time MissingContract. Not an exported ABI.
__attribute__((used, noinline)) static UfsEnumaPacket::Result
enumaReadPacketPipeline (UfsEnumaPacket::Layout *layout, const UfsEnumaRead::Profile *profile,
                         UfsEnumaRead::ActualDma dma, UfsEnumaPacket::ExpectedBlock *snapshot,
                         UfsEnumaPacket::Port port)
{
  return UfsEnumaPacket::run (layout, profile, dma, snapshot, port);
}
__attribute__((noreturn)) static void enumaReadTerminal (unsigned stage, unsigned reason)
{
  gEnumaReadRetained.stage = stage;
  gEnumaReadRetained.reason = reason;
  // Cached software fields only. No cleanup, MMIO, DMA access, retry or reset.
  for (;;) { __asm__ volatile ("wfe" ::: "memory"); }
}
namespace { __attribute__((noreturn)) static void enumaReadExecute (const UfsEnumaRead::AdmittedContext *, UfsPlatform::Resources, uint64_t); }
#if NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC
#if !NATIVE_UFS_SMMU_REVIEW_CANDIDATE || NATIVE_UFS_ENUMA_THREE_ID_DIAGNOSTIC
#error VisibleRoutes requires its own isolated review branch, not ThreeId
#endif
__attribute__((noreturn)) static void enumaVisibleRoutesExecute(
  const UfsVisibleRoutes::Session *,const UfsObservation::Binding &);
#endif
#if NATIVE_UFS_SMMU_REVIEW_CANDIDATE
__attribute__((noreturn)) static void enumaObserveExecute(const UfsObservation::ObservationContext &);
#endif
static bool enumaReadStart (IOService *provider)
{
  if (__atomic_exchange_n (&gEnumaReadClaim, 1U, __ATOMIC_ACQ_REL)) {
    native_ufs_root_failure = "enuma read already claimed";
    return false;
  }
#if NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC
  const auto resources=ufsPlatformResources(provider);
  const auto selected=UfsReuse::validateProfileShape(resources,UfsReuse::candidateProfile());
  auto actual=UfsObservation::binding(resources,selected.smmuBase,selected.smmuSize);
  actual.policyVersion=UfsVisibleRoutes::binding.policyVersion;
  IORegistryEntry *root=IORegistryEntry::fromPath("IODeviceTree:/");
  const auto *permit=UfsVisibleRoutes::Issuer::issue(actual,UfsVisibleRoutes::session,
    ufsProperty(root,"compatible"),UfsReuse::candidateProfile());
  if (root) root->release();
  if (!selected.valid || !permit || !permit->valid(actual,UfsVisibleRoutes::session)) {
    native_ufs_root_failure="visible routes missing isolated access policy";
    return false;
  }
  enumaVisibleRoutesExecute(permit,actual);
#elif NATIVE_UFS_SMMU_REVIEW_CANDIDATE
  const UfsPlatform::Resources observationResources = ufsPlatformResources (provider);
  const auto selected = UfsReuse::validateProfileShape(observationResources, UfsReuse::candidateProfile());
  const auto expected = UfsObservation::binding(observationResources, selected.smmuBase, selected.smmuSize);
  const uint64_t currentSession = gEnumaObservationSession;
  const auto requested = UfsObservation::Level::IdsOnly;
  // Registry values select only board/resources. External candidate manifest must
  // bind the fixed FD and eventual payload; no ADT/bootarg self-attests firmware.
  auto policyBinding=expected;
#if NATIVE_UFS_ENUMA_THREE_ID_DIAGNOSTIC
  policyBinding.policyVersion=UfsObservation::threeIdPolicyVersion;
#endif
  IORegistryEntry *identityRoot=IORegistryEntry::fromPath("IODeviceTree:/");
  const auto observation=UfsObservation::ThreeIdIssuer::issue(policyBinding,currentSession,requested,
    ufsProperty(identityRoot,"compatible"),UfsReuse::candidateProfile());
  if (identityRoot) identityRoot->release();
  auto logDecision = [&](const char *decision) {
    IOLog("UFSOBS %s result=%u request=%u session=0x%llx soc=%u hc=0x%llx/0x%llx smmu=0x%llx/0x%llx policy=%u version=%u flags=%u%u%u\n",
          decision, static_cast<unsigned>(observation.result), static_cast<unsigned>(requested),
          static_cast<unsigned long long>(currentSession), static_cast<unsigned>(expected.soc),
          static_cast<unsigned long long>(expected.hcBase), static_cast<unsigned long long>(expected.hcSize),
          static_cast<unsigned long long>(expected.smmuBase), static_cast<unsigned long long>(expected.smmuSize),
          static_cast<unsigned>(policyBinding.policy), policyBinding.policyVersion, unsigned(expected.recognized),
          unsigned(expected.diagnosticSupported), unsigned(expected.takeoverSupported));
    if (observation.result == UfsObservation::Result::Ok && observation.context)
      IOLog("UFSOBS granted=%u issued_session=0x%llx\n", static_cast<unsigned>(observation.context->level()),
            static_cast<unsigned long long>(observation.context->session()));
    else IOLog("UFSOBS granted=NOT_AVAILABLE issued_session=NOT_AVAILABLE\n");
  };
  if (observation.result != UfsObservation::Result::Ok || !observation.context) {
    logDecision("REFUSED");
    native_ufs_root_failure = observation.result == UfsObservation::Result::NoBankPolicy ?
      "enuma observation missing bank policy" : "enuma observation missing access policy";
    return false;
  }
  if (!selected.valid || !UfsObservation::validIssuance(observation, policyBinding, currentSession, requested) ||
      observation.context->level()!=UfsObservation::Level::IdsOnly ||
      observation.context->sidCount() || observation.context->bankCount()) {
    logDecision("REFUSED");
    native_ufs_root_failure = "enuma observation resource/session mismatch";
    return false;
  }
  logDecision("GRANTED");
  enumaObserveExecute(*observation.context);
#else
  if (UfsEnumaReadEntry::rejectResult (UfsEnumaReadEntry::productionContract ())) {
    native_ufs_root_failure = "enuma read missing contract";
    return false;
  }
  const auto *context = UfsEnumaReadEntry::productionContext ();
  uint64_t currentBoot = UfsEnumaReadEntry::productionCurrentBoot ();
  if (!context || !currentBoot) { native_ufs_root_failure = "enuma read missing admission"; return false; }
  UfsPlatform::Resources resources = ufsPlatformResources (provider);
  enumaReadExecute (context, resources, currentBoot);
#endif
}
#endif

class NativeUfs : public IOService {
  OSDeclareDefaultStructors (NativeUfs)
  OSSharedPtr<IOMemoryMap> fMap;
  OSSharedPtr<IOBufferMemoryDescriptor> fCmdDesc;
#if NATIVE_UFS_ENABLE_SM8550_LEGACY
  void inspect (void);
  void adoptAndRead (unsigned level);
  void dumpFirmwareList (void);
  void inspectSmmu (void);
  void inspectContextBanks (void);
  static bool waitSet (uintptr_t base, unsigned offset, uint32_t mask, unsigned loops);
#endif
  bool startRoot (IOService *provider);
public:
  IOService *probe (IOService *provider, SInt32 *score) override;
  bool start (IOService *provider) override;
  void stop (IOService *provider) override;
};

OSDefineMetaClassAndStructors (NativeUfs, IOService)

static uint32_t read32 (uintptr_t base, unsigned offset)
{
  return *reinterpret_cast<volatile uint32_t *> (base + offset);
}

static void write32 (uintptr_t base, unsigned offset, uint32_t value)
{
  *reinterpret_cast<volatile uint32_t *> (base + offset) = value;
}

IOService *NativeUfs::probe (IOService *provider, SInt32 *score)
{
#if NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC
  if (!OSDynamicCast (IOPlatformExpertDevice, provider) ||
      !UfsWarmDiagnostic::request (PE_boot_args ()).valid) return nullptr;
  IORegistryEntry *identity = IORegistryEntry::fromPath ("IODeviceTree:/");
  bool selected = UfsWarmDiagnostic::selected (ufsProperty (identity, "compatible"),
                                               ufsPlatformResources (provider));
  auto binding = UfsWarmDiagnostic::actualBinding (ufsPlatformResources (provider));
  auto permit = UfsWarmDiagnostic::Issuer::issue (binding,UfsWarmDiagnostic::session,
    ufsProperty (identity, "compatible"),UfsReuse::candidateProfile (),
    UfsWarmDiagnostic::request (PE_boot_args ()).lun);
  if (identity) identity->release ();
  if (!selected || !permit) return nullptr;
  if (score) *score = 500;
  return this;
#endif
  native_ufs_probe_calls = native_ufs_probe_calls + 1;
  const UfsPlatform::Request request = ufsRequest ();
#if NATIVE_UFS_OBSERVATION_ONLY
  if (!request.valid || request.mode != UfsPlatform::Mode::ObserveReuse) { return nullptr; }
#endif
  if (!request.valid) { return nullptr; }
#if NATIVE_UFS_ENUMA_READ_DIAGNOSTIC
  if (request.mode == UfsPlatform::Mode::EnumaRead) {
    if (!OSDynamicCast (IOPlatformExpertDevice, provider)) return nullptr;
    // Resource registry enumeration allocates an iterator. Refuse the absent
    // contract even before that enumeration, not merely before DMA allocation.
#if !NATIVE_UFS_SMMU_REVIEW_CANDIDATE
    if (UfsEnumaReadEntry::rejectResult (UfsEnumaReadEntry::productionContract ())) {
      native_ufs_root_failure = "enuma read missing contract";
      return nullptr;
    }
#endif
  }
#endif
  const UfsPlatform::Resources resources = ufsPlatformResources (provider);
  bool observe = request.mode == UfsPlatform::Mode::ObserveReuse &&
                 OSDynamicCast (IOPlatformExpertDevice, provider) && resources.diagnosticSupported;
  bool enumaRead = request.mode == UfsPlatform::Mode::EnumaRead &&
                   OSDynamicCast (IOPlatformExpertDevice, provider) &&
                   resources.soc == UfsPlatform::Soc::Sm8250 && resources.diagnosticSupported;
  if (!resources.recognized || !(request.mode == UfsPlatform::Mode::ObserveReuse ?
                                 observe : request.mode == UfsPlatform::Mode::EnumaRead ?
                                 enumaRead : resources.takeoverSupported)) {
    return nullptr;
  }
  if (OSDynamicCast (IOPlatformExpertDevice, provider)) {
    // Second personality (KernelConfigTables: IOMatchCategory NativeUfsRoot): attaches to the
    // root device, which starts before the platform expert publishes IOResources, so the
    // hardware probes run before the original AMFI (whose start panics without a PMGR).
    native_ufs_matched = 1;
    if (score) {
      *score = 500;
    }
    return this;
  }
  native_ufs_matched = 1;
  if (score) {
    *score = 1000;
  }
  return this;
}

#if NATIVE_UFS_ENABLE_SM8550_LEGACY
bool NativeUfs::waitSet (uintptr_t base, unsigned offset, uint32_t mask, unsigned loops)
{
  for (unsigned index = 0; index < loops; index++) {
    if ((read32 (base, offset) & mask) == mask) {
      return true;
    }
    IODelay (1);
  }
  return false;
}
#endif

// Read-only inspection (native-ufs-probe=2): reports what firmware left behind.
// The physical windows are the sheng board DT's own GCC (0x100000) and UFS host
// (0x1d84000, 0x3000) ranges. The controller is read only if the GCC says its
// GDSC is powered and the AXI/AHB branches are running; nothing is written.
static uintptr_t mapPhys (uint64_t phys, uint64_t length, OSSharedPtr<IOMemoryMap> &keep)
{
  IODeviceMemory *memory = IODeviceMemory::withRange (phys, length);
  if (!memory) {
    return 0;
  }
  keep = OSSharedPtr<IOMemoryMap> (memory->map (kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
  memory->release ();
  return keep ? static_cast<uintptr_t> (keep->getVirtualAddress ()) : 0;
}

#if NATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC
// Preallocated cached report; no bank access, DMA or ownership capability.
static UfsVisibleRoutes::Cache gVisibleCache;
static UfsVisibleRoutes::Report gVisibleReport;
static IOMemoryMap *gVisibleMap;
__attribute__((used,noinline,noreturn)) static void enumaVisibleRoutesExecute(
    const UfsVisibleRoutes::Session *permit,const UfsObservation::Binding &actual) {
  OSSharedPtr<IOMemoryMap> keep;
  uintptr_t base=0;
  auto map=[&](uint64_t phys,uint64_t size) {
    IOLog("UFSVR BEFORE_MAP base=0x%llx size=0x%llx\n",phys,size);
    base=mapPhys(phys,size,keep);
    if (keep) { keep->retain(); gVisibleMap=keep.operator->(); }
    return base && !(base&3U);
  };
  auto read=[&](unsigned off,uint32_t &raw) { raw=read32(base,off); return true; };
  const auto result=UfsVisibleRoutes::execute(permit,actual,
    UfsVisibleRoutes::session,map,read,gVisibleCache);
  if (result==UfsVisibleRoutes::Result::Denied || result==UfsVisibleRoutes::Result::BadBinding ||
      result==UfsVisibleRoutes::Result::AlreadyClaimed) {
    // A losing instance must not inspect a winner's possibly live cache.
    IOLog("UFSVR REFUSED result=%u cached_report=NOT_AVAILABLE\n",unsigned(result));
    IOLog("UFSVR TERMINAL no retry/no native UFS/no DMA\n");
    for (;;) { __asm__ volatile("wfe" ::: "memory"); }
  }
  UfsVisibleRoutes::decode(gVisibleCache,gVisibleReport);
  // Only cached output below: execute/decode finished and no host lock is held
  // by this diagnostic. Reuse existing IOSleep(ms), not a timer/worker framework.
  // At most 16 short lines per six-slot page; each completed page stays visible.
  constexpr unsigned perPage=6, pages=(UfsVisibleRoutes::slots+perPage-1)/perPage;
  static const char *const types[]={"TRANS","BYPASS","FAULT","RESERVED"};
  auto printSlot=[&](unsigned i) {
    const auto &s=gVisibleCache.table.slots[i]; const auto &r=gVisibleReport.routes[i];
    const char state=!r.decoded?'U':r.type!=UfsVisibleRoutes::Type::Trans?'N':
      !r.cbValid?'B':gVisibleReport.decode_result==UfsVisibleRoutes::Decode::Complete?'V':'L';
    IOLog("UFSVR s%02u SMR R%u=%08x S2CR R%u=%08x V%u\n",i,
      unsigned(s.smr.read),s.smr.value,unsigned(s.s2cr.read),s.s2cr.value,unsigned(r.valid));
    IOLog("UFSVR s%02u D%u id=%04x mask=%04x H%u T%u:%s C%u/%u R%u:%c\n",
      i,unsigned(r.decoded),r.id,r.mask,r.matches,unsigned(r.type),
      r.decoded?types[unsigned(r.type)]:"NOT_READ",r.cb,unsigned(r.cbValid),r.visibleReferences,state);
  };
  for (unsigned page=0;page<pages;++page) {
    const unsigned first=page*perPage;
    const unsigned end=first+perPage<UfsVisibleRoutes::slots?first+perPage:UfsVisibleRoutes::slots;
    IOLog("UFSVR PAGE %02u/%02u slots=%02u..%02u CACHED\n",page+1,pages,first,end-1);
    IOLog("UFSVR D=decoded H=hits(1:e0 2:4e0) C=CB/valid\n");
    IOLog("UFSVR R=refs: V=visible L=lower B=bad-CB N=nonTRANS U=unread\n");
    for (unsigned i=first;i<end;++i) printSlot(i);
    IOLog("UFSVR HOLD page=%02u/%02u 1500ms\n",page+1,pages);
    IOSleep(1500);
  }
  // Address cache is not discarded. All attempts form a deterministic prefix;
  // raw/read flags above reconstruct the VALID-only S2CR portion. Last attempt
  // and last completion preserve the exact returned-failure position, if any.
  IOLog("UFSVR order: ID20/24/28; SMR800..958/4; VALID S2CRc00..d58/4\n");
  IOLog("UFSVR addresses=ordered prefix; mask1=ignore; legacy id15\n");
  static const char *const decodeNames[]={"REJECTED","PARTIAL","COMPLETE"};
  IOLog("UFSVR FINAL result=%u cap=%u:%s decode=%u:%s\n",unsigned(result),
    unsigned(gVisibleReport.capture_complete),gVisibleReport.capture_complete?"COMPLETE":"INCOMPLETE",
    unsigned(gVisibleReport.decode_result),decodeNames[unsigned(gVisibleReport.decode_result)]);
  IOLog("UFSVR FINAL attempted=%u completed=%u valid=%u\n",
    gVisibleCache.attempted,gVisibleCache.completed,gVisibleCache.validCount);
  for (unsigned i=0;i<3;++i)
    IOLog("UFSVR FINAL ID%u R%u=%08x\n",i,unsigned(gVisibleCache.ids[i].read),gVisibleCache.ids[i].value);
  IOLog("UFSVR FINAL hits e0=%u 4e0=%u\n",gVisibleReport.matchCount[0],gVisibleReport.matchCount[1]);
  if (gVisibleCache.attempted) {
    const auto &a=gVisibleCache.addresses[gVisibleCache.attempted-1];
    IOLog("UFSVR FINAL last=%08x done=%u\n",0x15000000+a.offset,unsigned(a.completed));
  } else IOLog("UFSVR FINAL last=NOT_READ\n");
  if (gVisibleCache.completed)
    IOLog("UFSVR FINAL last_ok=%08x\n",0x15000000+gVisibleCache.addresses[gVisibleCache.completed-1].offset);
  else IOLog("UFSVR FINAL last_ok=NOT_READ\n");
  // Final photograph: all small visible tables fit, not just the last page of87.
  // Larger tables are printed IN FULL from cache before a bounded hit-only tail.
  constexpr unsigned tailCapacity=5;
  unsigned validSeen=0,hitSlots=0;
  for (unsigned i=0;i<UfsVisibleRoutes::slots;++i) if (gVisibleReport.routes[i].valid) {
    ++validSeen; if (gVisibleReport.routes[i].matches) ++hitSlots;
  }
  if (validSeen>tailCapacity) {
    unsigned printed=0;
    for (unsigned i=0;i<UfsVisibleRoutes::slots;++i) if (gVisibleReport.routes[i].valid) {
      if (!(printed%perPage))
        IOLog("UFSVR VALID PAGE %u/%u total=%u CACHED\n",printed/perPage+1,
          (validSeen+perPage-1)/perPage,validSeen);
      printSlot(i); ++printed;
      if (!(printed%perPage) || printed==validSeen) {
        IOLog("UFSVR VALID HOLD printed=%u/%u 1500ms\n",printed,validSeen);
        IOSleep(1500);
      }
    }
  }
  const unsigned tailTotal=validSeen<=tailCapacity?validSeen:hitSlots;
  const unsigned shown=tailTotal<tailCapacity?tailTotal:tailCapacity;
  IOLog("UFSVR TAIL valid=%u hits=%u shown=%u hit_overflow=%u\n",
    validSeen,hitSlots,shown,tailTotal-shown);
  IOLog("UFSVR valid_paged=%u Hbits1:e0,2:4e0 C=CB/ok R=refs\n",
    validSeen>tailCapacity?validSeen:0);
  unsigned emitted=0;
  for (unsigned i=0;i<UfsVisibleRoutes::slots && emitted<shown;++i)
    if (gVisibleReport.routes[i].valid && (validSeen<=tailCapacity || gVisibleReport.routes[i].matches)) {
      printSlot(i); ++emitted;
    }
  IOLog("UFSVR END result=%u cap=%u:%s decode=%u:%s\n",unsigned(result),
    unsigned(gVisibleReport.capture_complete),gVisibleReport.capture_complete?"COMPLETE":"INCOMPLETE",
    unsigned(gVisibleReport.decode_result),decodeNames[unsigned(gVisibleReport.decode_result)]);
  IOLog("UFSVR END attempted=%u completed=%u valid=%u\n",
    gVisibleCache.attempted,gVisibleCache.completed,gVisibleCache.validCount);
  IOLog("UFSVR END hits e0=%u 4e0=%u\n",gVisibleReport.matchCount[0],gVisibleReport.matchCount[1]);
  IOLog("UFSVR FINAL sequential; NOT owner/admission/unique\n");
  IOLog("UFSVR TERMINAL no retry/no native UFS/no DMA\n");
  for (;;) { __asm__ volatile("wfe" ::: "memory"); }
}
#endif

#if NATIVE_UFS_SMMU_REVIEW_CANDIDATE
// Static session: no snapshot/table-sized kernel stack allocation, no DMA.
// Once observation starts, the map and this storage are retained through the
// terminal park. This does not freeze other CPUs, producers or mappings.
struct EnumaObservationRetained {
  IOMemoryMap *map;
  UfsThreeId::Report report;
  ObservedSmmuCapture::Breadcrumb breadcrumb;
};
static EnumaObservationRetained gEnumaObservation = {};
__attribute__((used, noinline)) static void
enumaObservationLoad(uintptr_t base)
{
  auto load = [&](unsigned off) {
    return read32(base,off);
  };
  UfsThreeId::read(load,gEnumaObservation.breadcrumb,gEnumaObservation.report);
}
__attribute__((used, noinline, noreturn)) static void
enumaObserveExecute(const UfsObservation::ObservationContext &context)
{
  using namespace ObservedSmmuCapture;
  // Defend the actual executor boundary too: no routes/context path exists here.
  if (!UfsObservation::sameBinding(context.resources(),UfsObservation::threeIdBinding) ||
      context.session()!=UfsObservation::threeIdSession || context.level()!=Level::IdsOnly ||
      context.requested()!=Level::IdsOnly || context.sidCount() || context.bankCount()) {
    IOLog("UFSOBS REFUSED executor binding\n");
    for (;;) { __asm__ volatile("wfe" ::: "memory"); }
  }
  OSSharedPtr<IOMemoryMap> map;
  IOLog("UFSOBS BEFORE_MAP base=0x%llx size=0x%llx\n",
        static_cast<unsigned long long>(context.base()), static_cast<unsigned long long>(context.size()));
  uintptr_t base=mapPhys(context.base(),context.size(),map);
  if (map) { map->retain(); gEnumaObservation.map=map.operator->(); }
  if (base && !(base&3)) {
    IOLog("UFSOBS ATTEMPT addresses=15000020,15000024,15000028 width=32 reads=3\n");
    enumaObservationLoad(base);
    const auto &r=gEnumaObservation.report;
    IOLog("UFSOBS COMPLETE completed_count=%u raw[0]=0x%08x raw[1]=0x%08x raw[2]=0x%08x decode_status=%u\n",
          r.completed_count,r.raw[0],r.raw[1],r.raw[2],static_cast<unsigned>(r.decode_status));
  } else {
    IOLog("UFSOBS INCOMPLETE map/alignment failure completed_count=0 raw=NOT_READ decode_status=NOT_RUN\n");
  }
  IOLog("UFSOBS TERMINAL no retry/no native UFS/no DMA\n");
  barrier();
  for (;;) { __asm__ volatile("wfe" ::: "memory"); }
}
#endif

#if NATIVE_UFS_REUSE_DIAGNOSTIC == 1
// Dedicated terminal path. No panic/reboot request or normal-XNU continuation.
// Parking this CPU does NOT stop other CPUs, firmware or DMA; a watchdog may
// still reset the system. Access eligibility must be reviewed before a candidate.
__attribute__((noreturn)) static void ufsReuseFinish (const char *text)
{
  IOLog ("%s", text);
  for (;;) { __asm__ volatile ("wfe"); }
}

#if NATIVE_UFS_VERSION_DIAGNOSTIC
__attribute__((noreturn)) static void ufsVersionDiagnostic (const UfsPlatform::Resources &resources)
{
  const auto access=UfsReuse::validateProfileShape (resources, UfsReuse::candidateProfile ());
  if (!access.valid) { ufsReuseFinish ("UFS_VERSION UNKNOWN profile\n"); }
  OSSharedPtr<IOMemoryMap> gccMap, hcMap;
  uintptr_t gcc=0, hc=0;
  auto reader = [&](UfsVersionDiagnostic::Register site, uint32_t &value) {
    using UfsVersionDiagnostic::Register;
    unsigned offset=0;
    bool isGcc=true;
    switch (site) {
      case Register::Gdsc: offset=0x004; break;
      case Register::Axi: offset=0x010; break;
      case Register::Ahb: offset=0x018; break;
      case Register::Aggregate: offset=0x0cc; break;
      case Register::Version: isGcc=false; offset=0x008; break;
      case Register::Revision: isGcc=false; offset=0x0e4; break;
    }
    IOLog ("UFS_VERSION BEFORE site=%u\n", unsigned(site));
    uintptr_t &base=isGcc ? gcc : hc;
    if (!base) {
      base=isGcc ? mapPhys (access.gccBase+0x77000,0x1000,gccMap)
                 : mapPhys (access.hcBase,access.hcSize,hcMap);
    }
    if (!base || (base & 3U)) { return false; }
    value=read32 (base, offset);
    IOLog ("UFS_VERSION VALUE site=%u raw=%08x\n", unsigned(site), value);
    return true;
  };
  const auto result=UfsVersionDiagnostic::sample (true, reader);
  IOLog ("UFS_VERSION RESULT stop=%u mask=%x revision_raw=%08x major_field=%u condition=%u\n",
         unsigned(result.stop), result.readMask, result.revision_raw, result.major_field,
         unsigned(result.outcome));
  ufsReuseFinish ("UFS_VERSION terminal; no storage continuation\n");
}
#else
__attribute__((noreturn)) static void ufsReuseDiagnostic (const UfsPlatform::Resources &resources)
{
  const UfsReuse::CandidateResources access = UfsReuse::validateProfileShape (resources, UfsReuse::candidateProfile ());
  if (!access.valid) { ufsReuseFinish ("UFS_REUSE INCOMPLETE access profile\n"); }
  OSSharedPtr<IOMemoryMap> gccMap, hcMap, smmuMap;
  uintptr_t gcc=0, hc=0, smmu=0;
  bool gccTried=false, hcTried=false, smmuTried=false;
  // Markers record reaching a print point only, not display delivery or exact
  // asynchronous-SError attribution. Map lazily, after the preceding gate.
  const UfsReuse::Observation o = UfsReuse::observeReuse (
    [&](unsigned offset,uint32_t &value) {
      if(!gccTried) {
        gccTried=true; IOLog("UFS_REUSE BEFORE_GCC\n");
        gcc=mapPhys(access.gccBase+0x77000,0x1000,gccMap);
      }
      if(!gcc) return false;
      value=read32(gcc,offset-0x77000); return true;
    },
    [&](unsigned offset,uint32_t &value) {
      if(!hcTried) { hcTried=true; IOLog("UFS_REUSE BEFORE_HC\n"); hc=mapPhys(access.hcBase,access.hcSize,hcMap); }
      if(!hc) return false;
      value=read32(hc,offset); return true;
    },
    [&](unsigned offset,uint32_t &value) {
      if(!smmuTried) { smmuTried=true; IOLog("UFS_REUSE BEFORE_SMMU\n"); smmu=mapPhys(access.smmuBase,access.smmuSize,smmuMap); }
      if(!smmu) return false;
      value=read32(smmu,offset); return true;
    }, access);
  char text[UfsReuse::summaryCapacity];
  if(!UfsReuse::formatSummary(text,sizeof(text),o)) { ufsReuseFinish("UFS_REUSE INCOMPLETE summary formatting/truncation\n"); }
  ufsReuseFinish (text);
}
#endif
#endif

#if NATIVE_UFS_ENABLE_SM8550_LEGACY
void NativeUfs::inspect (void)
{
  OSSharedPtr<IOMemoryMap> gccMap, memPhyMap, hcMap;
  uintptr_t gcc = mapPhys (GCC_BASE + 0x77000, 0x1000, gccMap);
  uintptr_t memPhy = mapPhys (GCC_BASE + 0x9e000, 0x1000, memPhyMap);
  if (!gcc || !memPhy) {
    panic ("NATIVE_UFS inspect: GCC map failed gcc=%p memphy=%p", (void *) gcc, (void *) memPhy);
  }
  uint32_t gdsc = read32 (gcc, GCC_UFS_PHY_GDSCR - 0x77000);
  uint32_t axi = read32 (gcc, GCC_UFS_PHY_AXI_ENABLE - 0x77000);
  uint32_t ahb = read32 (gcc, GCC_UFS_PHY_AHB_ENABLE - 0x77000);
  uint32_t unipro = read32 (gcc, GCC_UFS_PHY_UNIPRO_CORE_ENABLE - 0x77000);
  uint32_t txs = read32 (gcc, GCC_UFS_PHY_TX_SYMBOL0_ENABLE - 0x77000);
  uint32_t rxs = read32 (gcc, GCC_UFS_PHY_RX_SYMBOL0_ENABLE - 0x77000);
  uint32_t aux = read32 (gcc, GCC_UFS_PHY_PHY_AUX_ENABLE - 0x77000);
  uint32_t memGdsc = read32 (memPhy, 0);
  // GDSCR bit31 PWR_ON; CBCR bit31 CLK_OFF.
  bool powered = (gdsc & 0x80000000U) != 0;
  // Hardware 2026-10-17: AXI running, AHB enabled but CLK_OFF (bit31). With bit1 (HW gating)
  // set the branch wakes on access, so enable bits, not CLK_OFF, gate the read-only probe.
  bool busClocks = !(axi & 0x80000000U) && (ahb & 0x1U) && (axi & 0x1U);
  uint32_t cap = 0, ver = 0, hcs = 0, hce = 0, utrlba = 0, is = 0;
  unsigned readHc = 0;
  if (powered && busClocks) {
    uintptr_t hc = mapPhys (UFS_HC_BASE, UFS_HC_SIZE, hcMap);
    if (hc) {
      cap = read32 (hc, 0x00);
      ver = read32 (hc, 0x08);
      is = read32 (hc, 0x20);
      hcs = read32 (hc, 0x30);
      hce = read32 (hc, 0x34);
      utrlba = read32 (hc, 0x50);
      readHc = 1;
    }
  }
  panic ("NATIVE_UFS inspect\n"
         "gdsc=%08x memphygdsc=%08x\n"
         "axi=%08x ahb=%08x unipro=%08x\n"
         "txsym=%08x rxsym=%08x aux=%08x\n"
         "hc_read=%u cap=%08x ver=%08x\n"
         "is=%08x hcs=%08x hce=%08x utrlba=%08x",
         gdsc, memGdsc, axi, ahb, unipro, txs, rxs, aux, readHc, cap, ver, is, hcs, hce, utrlba);
}

// Adopt the controller the firmware left running (native-ufs-probe=3) and issue
// read-only SCSI commands through one UTP transfer request slot. Nothing is written
// to the storage. The controller is not reset and the link is not restarted; the
// firmware's request list is stopped (refused if a request is outstanding) and replaced
// by ours. Interrupts stay masked and completion is polled.
namespace {
struct UfsResult {
  uint32_t ocs;      // UTRD overall command status; 0xf = never completed
  uint32_t response; // UPIU response byte
  uint32_t scsi;     // SCSI status byte
  uint32_t sense;    // sense key<<16 | ASC<<8 | ASCQ from the response UPIU's autosense data
  uint32_t senseLen; // sense data length reported by the device
  uint32_t seg;      // UPIU data segment length
};

static void be32 (uint8_t *at, uint32_t value)
{
  at[0] = value >> 24; at[1] = value >> 16; at[2] = value >> 8; at[3] = value;
}

static uint32_t getBe32 (const uint8_t *at)
{
  return (uint32_t (at[0]) << 24) | (uint32_t (at[1]) << 16) | (uint32_t (at[2]) << 8) | at[3];
}
}

static void cacheClean (const void *start, size_t length)
{
  uintptr_t address = reinterpret_cast<uintptr_t> (start) & ~uintptr_t (63);
  uintptr_t end = reinterpret_cast<uintptr_t> (start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile ("dc cvac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

static void cacheCleanInvalidate (const void *start, size_t length)
{
  uintptr_t address = reinterpret_cast<uintptr_t> (start) & ~uintptr_t (63);
  uintptr_t end = reinterpret_cast<uintptr_t> (start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile ("dc civac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

// The region is mapped as device memory: only aligned element-sized stores are allowed
// (bzero's block zeroing faulted on hardware, 2026-10-17).
static void zero32 (void *start, size_t length)
{
  volatile uint32_t *word = static_cast<volatile uint32_t *> (start);
  for (size_t index = 0; index < length / 4; index++) {
    word[index] = 0;
  }
}


// Give the UFS stream a pass-through mapping the way Linux does on this firmware.
// Hardware 2026-10-17: after hand-off apps_smmu has sCR0 = 0x002f0406 (USFCFG=1, unmatched
// streams fault), no stream-match entry for the UFS host (ID 0x60, `iommus = <&apps_smmu 0x60
// 0x0>` in the board DT), a TYPE=BYPASS S2CR reads back as FAULT, and sCR0 writes are ignored.
// Linux (drivers/iommu/arm/arm-smmu/arm-smmu-qcom.c, qcom_smmu_cfg_probe + qcom_smmu_write_s2cr,
// "bypass_quirk") meets exactly this: it reserves the LAST context bank (num_context_banks-1),
// writes SCTLR=0 (stage 1 disabled) and CBAR.TYPE=S1_TRANS_S2_BYPASS there, and maps a bypass
// stream as S2CR TYPE=TRANSLATE with CBNDX = that bank. S2CR is written before SMR
// (arm_smmu_write_sme). ARM IHI 0062D.c table 3-1 additionally requires VA64=1
// for inputs above 32 bits even with SCTLR.M=0. Storage DMA path only; this
// is physical pass-through, not a page-table or Adreno 4 KiB qualification.
static void smmuBypassStream (uint16_t stream, OSSharedPtr<IOMemoryMap> &keep, uint32_t *report,
                              uint64_t dma, uint64_t bytes)
{
  uintptr_t smmu = mapPhys (0x15000000ULL, 0xd0000, keep);
  if (!smmu) {
    panic ("NATIVE_UFS smmu: map failed");
  }
  UfsSmmuPlan plan = planUfsSmmu (stream, dma, bytes, [smmu](unsigned offset) { return read32 (smmu, offset); });
  gRootDiagnostic.smmuId1 = read32 (smmu, 0x24);
  gRootDiagnostic.smmuId2 = read32 (smmu, 0x28);
  gRootDiagnostic.smmuSlot = plan.slot;
  if (plan.error) {
    gRootDiagnostic.stage = "SMMU planning";
    gRootDiagnostic.result = static_cast<uint32_t> (kIOReturnNotReady);
    gRootDiagnostic.smr = plan.smr; gRootDiagnostic.s2cr = plan.s2cr;
    rootDiagnosticFailure (plan.error);
    panic ("NATIVE_UFS smmu: %s slot=%u smr=%x s2cr=%x", plan.error, plan.slot, plan.smr, plan.s2cr);
  }
  unsigned bank = plan.bank, index = plan.slot;
  uintptr_t cb = smmu + (plan.pages + bank) * 4096;
  const char *failure = configureUfsSmmu (plan, stream,
    [smmu](unsigned offset) { return read32 (smmu, offset); },
    [smmu](unsigned offset, uint32_t value) {
      write32 (smmu, offset, value);
      __asm__ volatile ("dsb sy" ::: "memory");
    });
  uint32_t smr = read32 (smmu, 0x800 + 4 * index), s2cr = read32 (smmu, 0xc00 + 4 * index);
  uint32_t cbar = read32 (smmu, 0x1000 + 4 * bank), sctlr = read32 (cb, 0x0);
  gRootDiagnostic.smr = smr; gRootDiagnostic.s2cr = s2cr;
  gRootDiagnostic.cbar = cbar; gRootDiagnostic.sctlr = sctlr;
  gRootDiagnostic.smmuId2 = read32 (smmu, 0x28);
  gRootDiagnostic.cba2r = read32 (smmu, 0x1800 + 4 * bank);
  if (failure) {
    gRootDiagnostic.stage = "SMMU readback";
    gRootDiagnostic.result = static_cast<uint32_t> (kIOReturnNotReady);
    rootDiagnosticFailure (failure);
    panic ("NATIVE_UFS smmu: %s idx=%u bank=%u cba2r=%x", failure, index, bank,
           gRootDiagnostic.cba2r);
  }
  report[0] = index | (bank << 16);
  report[1] = cbar;
  report[2] = sctlr;
}

void NativeUfs::adoptAndRead (unsigned level)
{
  OSSharedPtr<IOMemoryMap> hcMap;
  uintptr_t hc = mapPhys (UFS_HC_BASE, UFS_HC_SIZE, hcMap);
  if (!hc) {
    panic ("NATIVE_UFS adopt: controller map failed");
  }
  // The controller's own request list is the one region its DMA is known to reach
  // (hardware 2026-10-17: a kernel-allocated buffer at 0xf080f000 reset the system when the
  // first command was issued, and nothing below 0xc8000000 is allocatable). The firmware
  // zeroed it; use 16 KiB from UTRLBA as ordinary cached memory (the DT marks the host
  // dma-coherent). Test instrument only: the kernel may also own these pages.
  uint64_t fwList = (uint64_t (read32 (hc, 0x54)) << 32) | read32 (hc, 0x50);
  if (!fwList || (fwList & 0xfff)) {
    panic ("NATIVE_UFS adopt: no usable firmware list base=%llx", fwList);
  }
  IOMemoryDescriptor *region = IOMemoryDescriptor::withPhysicalAddress (fwList, 16384, kIODirectionInOut);
  OSSharedPtr<IOMemoryMap> regionMap;
  if (region) {
    regionMap = OSSharedPtr<IOMemoryMap> (region->map (kIOMapAnywhere), OSNoRetain);
    region->release ();
  }
  if (!regionMap) {
    panic ("NATIVE_UFS adopt: firmware list map failed base=%llx", fwList);
  }
  uint8_t *virt = reinterpret_cast<uint8_t *> (regionMap->getVirtualAddress ());
  uint64_t phys = fwList;
  zero32 (virt, 16384);
  cacheClean (virt, 16384);
  // Layout: [0,4096) request list (slot 0 used), [4096,5120) command + response UPIU +
  // PRDT, [8192,16384) data.
  const uint32_t ucdOffset = 4096, rspOffset = 512, prdtOffset = 1024, dataOffset = 8192;
  uint32_t hcsBefore = read32 (hc, 0x30);
  uint32_t doorbellBefore = read32 (hc, 0x58);
  if (doorbellBefore != 0 || read32 (hc, 0x78) != 0) {
    panic ("NATIVE_UFS adopt: firmware request outstanding doorbell=%08x hcs=%08x", doorbellBefore, hcsBefore);
  }
  OSSharedPtr<IOMemoryMap> smmuMap;
  uint32_t smmuReport[3] = { 0, 0, 0 };
  write32 (hc, 0x24, 0);            // mask interrupts
  write32 (hc, 0x60, 0);            // stop the firmware's request list
  __asm__ volatile ("dsb sy" ::: "memory");
  unsigned stopLoops = 10000;
  while ((read32 (hc, 0x60) & 1) && stopLoops--) IODelay (10);
  if (read32 (hc, 0x60) & 1) panic ("NATIVE_UFS adopt: request list did not stop");
  smmuBypassStream (0x60, smmuMap, smmuReport, phys, 16384);
  write32 (hc, 0x50, static_cast<uint32_t> (phys));
  write32 (hc, 0x54, static_cast<uint32_t> (phys >> 32));
  write32 (hc, 0x20, 0xffffffffU);  // clear stale status
  write32 (hc, 0x60, 1);
  if (!waitSet (hc, 0x30, 0x2, 100000)) {
    panic ("NATIVE_UFS adopt: request list not ready hcs=%08x", read32 (hc, 0x30));
  }
  if (level == 3) {
    panic ("NATIVE_UFS adopt: list replaced\n"
           "phys=%llx hcs=%08x->%08x\n"
           "is=%08x db=%08x rsr=%08x ba=%08x bau=%08x ie=%08x",
           phys, hcsBefore, read32 (hc, 0x30), read32 (hc, 0x20), read32 (hc, 0x58),
           read32 (hc, 0x60), read32 (hc, 0x50), read32 (hc, 0x54), read32 (hc, 0x24));
  }

  auto command = [&] (uint8_t lun, const uint8_t *cdb, unsigned cdbLength, bool toHost, uint32_t length) -> UfsResult {
    uint8_t *utrd = virt;
    uint8_t *ucd = virt + ucdOffset;
    zero32 (utrd, 32);
    zero32 (ucd, 1024 + 16);
    zero32 (virt + dataOffset, 8192);
    ucd[0] = 0x01;                  // COMMAND UPIU
    ucd[1] = toHost ? 0x40 : 0x00;  // flags: read
    ucd[2] = lun;
    ucd[3] = 0;                     // task tag
    be32 (ucd + 12, length);        // expected data transfer length
    for (unsigned index = 0; index < cdbLength; index++) {
      ucd[16 + index] = cdb[index];
    }
    uint64_t ucdPhys = phys + ucdOffset;
    uint32_t direction = length ? (toHost ? 2U : 1U) : 0U;
    *reinterpret_cast<uint32_t *> (utrd + 0) = 0x10000000U | (direction << 25);
    *reinterpret_cast<uint32_t *> (utrd + 8) = 0x0fU;     // OCS: not completed
    *reinterpret_cast<uint32_t *> (utrd + 16) = static_cast<uint32_t> (ucdPhys);
    *reinterpret_cast<uint32_t *> (utrd + 20) = static_cast<uint32_t> (ucdPhys >> 32);
    *reinterpret_cast<uint32_t *> (utrd + 24) = (512U >> 2) | ((rspOffset >> 2) << 16);   // response length | offset (dwords)
    uint32_t prdEntries = length ? 1U : 0U;
    *reinterpret_cast<uint32_t *> (utrd + 28) = prdEntries | ((prdtOffset >> 2) << 16);
    if (length) {
      uint64_t dataPhys = phys + dataOffset;
      uint8_t *prd = ucd + prdtOffset;
      *reinterpret_cast<uint32_t *> (prd + 0) = static_cast<uint32_t> (dataPhys);
      *reinterpret_cast<uint32_t *> (prd + 4) = static_cast<uint32_t> (dataPhys >> 32);
      *reinterpret_cast<uint32_t *> (prd + 12) = length - 1;
    }
    cacheClean (virt, 16384);
    write32 (hc, 0x20, 0xffffffffU);
    write32 (hc, 0x58, 1);          // ring slot 0
    UfsResult result = { 0xf, 0xff, 0xff, 0, 0, 0 };
    bool done = false;
    for (unsigned loops = 0; loops < 100000; loops++) {
      if (!(read32 (hc, 0x58) & 1)) {
        done = true;
        break;
      }
      IODelay (1);
    }
    cacheCleanInvalidate (virt, 16384);
    if (!done) {
      return result;
    }
    result.ocs = *reinterpret_cast<volatile uint32_t *> (utrd + 8) & 0xff;
    const uint8_t *rsp = ucd + rspOffset;
    result.response = rsp[6];
    result.scsi = rsp[7];
    // Response UPIU: 12-byte header, residual count, 16 reserved bytes, then the data segment
    // (2-byte sense length + sense data) at offset 32.
    result.seg = (uint32_t (rsp[10]) << 8) | rsp[11];
    result.senseLen = (uint32_t (rsp[32]) << 8) | rsp[33];
    result.sense = ((rsp[36] & 0xfU) << 16) | (uint32_t (rsp[46]) << 8) | rsp[47];
    return result;
  };

  // NOP OUT (kind 0) and Query read requests (kind 1: opcode 0x05 READ FLAG, 0x03 READ ATTRIBUTE).
  // Read-only: no data segment, no state change on the device. Returns the UPIU response byte and
  // the 32-bit value field (attributes) or flag byte via *value; ocs 0xf means no completion.
  auto query = [&] (unsigned kind, uint8_t opcode, uint8_t idn, uint32_t *value, uint32_t *respByte) -> uint32_t {
    uint8_t *utrd = virt;
    uint8_t *ucd = virt + ucdOffset;
    zero32 (utrd, 32);
    zero32 (ucd, 1024 + 16);
    if (kind == 0) {
      ucd[0] = 0x00;                // NOP OUT
    } else {
      ucd[0] = 0x16;                // QUERY REQUEST
      ucd[5] = 0x01;                // query function (header dword 1, byte 1): standard read request
      ucd[12] = opcode;
      ucd[13] = idn;
    }
    ucd[3] = 1;                     // task tag
    uint64_t ucdPhys = phys + ucdOffset;
    *reinterpret_cast<uint32_t *> (utrd + 0) = 0x10000000U;
    *reinterpret_cast<uint32_t *> (utrd + 8) = 0x0fU;
    *reinterpret_cast<uint32_t *> (utrd + 16) = static_cast<uint32_t> (ucdPhys);
    *reinterpret_cast<uint32_t *> (utrd + 20) = static_cast<uint32_t> (ucdPhys >> 32);
    *reinterpret_cast<uint32_t *> (utrd + 24) = (512U >> 2) | ((rspOffset >> 2) << 16);
    *reinterpret_cast<uint32_t *> (utrd + 28) = (prdtOffset >> 2) << 16;
    cacheClean (virt, 16384);
    write32 (hc, 0x20, 0xffffffffU);
    write32 (hc, 0x58, 1);
    bool done = false;
    for (unsigned loops = 0; loops < 100000; loops++) {
      if (!(read32 (hc, 0x58) & 1)) {
        done = true;
        break;
      }
      IODelay (1);
    }
    cacheCleanInvalidate (virt, 16384);
    if (!done) {
      return 0xf;
    }
    const uint8_t *rsp = ucd + rspOffset;
    *respByte = (uint32_t (rsp[0]) << 8) | rsp[6];     // response type << 8 | query/NOP response
    *value = getBe32 (rsp + 20);
    return *reinterpret_cast<volatile uint32_t *> (utrd + 8) & 0xff;
  };
  // Device state before waking it. Hardware 2026-10-17: NOP OUT answers, fDeviceInit = 0 (done),
  // bCurrentPowerMode = 0x33 (UFS-PowerDown) and every LU returns NOT READY. Linux resumes the
  // device with START STOP UNIT (power condition ACTIVE) to the UFS Device well-known LU 0xD0
  // (ufshcd_set_dev_pwr_mode); no user data is touched.
  uint32_t powerBefore = 0, powerAfter = 0, queryResp = 0, ignoredValue = 0;
  uint32_t wakeStatus = 0xee;
  if (level == 5 || level == 9) {
    query (1, 0x03, 0x02, &powerBefore, &queryResp);     // READ ATTRIBUTE bCurrentPowerMode
    uint8_t ssu[6] = { 0x1b, 0, 0, 0, 0x10, 0 };          // START STOP UNIT, power condition ACTIVE
    UfsResult w = command (0xd0, ssu, 6, false, 0);
    wakeStatus = (w.ocs << 16) | (w.response << 8) | w.scsi;
    for (unsigned settle = 0; settle < 50; settle++) {
      IODelay (1000);
    }
    query (1, 0x03, 0x02, &powerAfter, &queryResp);
    (void) ignoredValue;
  }
  if (level == 4) {
    uint8_t tur0[6] = { 0, 0, 0, 0, 0, 0 };
    UfsResult t = command (0, tur0, 6, false, 0);
    const uint8_t *rsp0 = virt + ucdOffset + rspOffset;
    panic ("NATIVE_UFS adopt: TEST UNIT READY lun0\n"
           "ocs=%x resp=%02x scsi=%02x\n"
           "phys=%llx hcs=%08x->%08x smmu idx/bank=%08x cbar=%08x\n"
           "is=%08x db=%08x rsr=%08x\n"
           "rsp=%08x %08x",
           t.ocs, t.response, t.scsi, phys, hcsBefore, read32 (hc, 0x30), smmuReport[0], smmuReport[1],
           read32 (hc, 0x20), read32 (hc, 0x58), read32 (hc, 0x60), getBe32 (rsp0), getBe32 (rsp0 + 4));
  }
  uint32_t hcsAfter = 0;
  const unsigned maxLun = 6;
  uint32_t status[maxLun], last[maxLun], blockSize[maxLun], senseOf[maxLun];
  for (unsigned lun = 0; lun < maxLun; lun++) {
    status[lun] = 0xee; last[lun] = 0; blockSize[lun] = 0; senseOf[lun] = 0;
    uint8_t tur[6] = { 0x00, 0, 0, 0, 0, 0 };
    UfsResult r = { 0xf, 0xff, 0xff, 0, 0, 0 };
    for (unsigned attempt = 0; attempt < 3; attempt++) {
      r = command (static_cast<uint8_t> (lun), tur, 6, false, 0);
      if (lun == 0 && attempt == 0 && r.ocs == 0xf) {
        // Never completed: stop here and report instead of waiting out every command.
        const uint8_t *rsp = virt + ucdOffset + rspOffset;
        panic ("NATIVE_UFS adopt: first command did not complete\n"
               "phys=%llx hcs=%08x->%08x\n"
               "is=%08x db=%08x rsr=%08x ba=%08x\n"
               "utrd2=%08x rsp=%08x %08x",
               phys, hcsBefore, read32 (hc, 0x30),
               read32 (hc, 0x20), read32 (hc, 0x58), read32 (hc, 0x60), read32 (hc, 0x50),
               *reinterpret_cast<volatile uint32_t *> (virt + 8), getBe32 (rsp), getBe32 (rsp + 4));
      }
      if (r.ocs == 0 && r.scsi == 0) {
        break;
      }
    }
    uint8_t cap[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    r = command (static_cast<uint8_t> (lun), cap, 10, true, 8);
    status[lun] = (r.ocs << 16) | (r.response << 8) | r.scsi;
    senseOf[lun] = r.sense;
    if (r.ocs == 0 && r.scsi == 0) {
      last[lun] = getBe32 (virt + dataOffset);
      blockSize[lun] = getBe32 (virt + dataOffset + 4);
    }
  }
  if (level == 9) {
    // Read-only GPT survey of LUN 0 (4096-byte blocks): header fields and CRCs for before/after
    // comparison, then every non-empty entry among the first 64. Nothing is written.
    if (blockSize[0] != 4096) {
      panic ("NATIVE_UFS gpt: unexpected LUN0 block size %08x", blockSize[0]);
    }
    uint8_t rd[10] = { 0x28, 0, 0, 0, 0, 1, 0, 0, 1, 0 };
    UfsResult h = command (0, rd, 10, true, 4096);
    if (h.ocs != 0 || h.scsi != 0) {
      panic ("NATIVE_UFS gpt: header read failed ocs=%x resp=%x scsi=%x", h.ocs, h.response, h.scsi);
    }
    const uint8_t *hdr = virt + dataOffset;
    auto le32 = [] (const uint8_t *at) -> uint32_t {
      return uint32_t (at[0]) | (uint32_t (at[1]) << 8) | (uint32_t (at[2]) << 16) | (uint32_t (at[3]) << 24);
    };
    auto le64 = [&] (const uint8_t *at) -> uint64_t {
      return uint64_t (le32 (at)) | (uint64_t (le32 (at + 4)) << 32);
    };
    uint32_t sig0 = le32 (hdr), sig1 = le32 (hdr + 4), hdrCrc = le32 (hdr + 16), entCrc = le32 (hdr + 88);
    uint64_t curLba = le64 (hdr + 24), bakLba = le64 (hdr + 32), firstUsable = le64 (hdr + 40), lastUsable = le64 (hdr + 48);
    uint64_t entLba = le64 (hdr + 72);
    uint32_t entCount = le32 (hdr + 80), entSize = le32 (hdr + 84);
    uint32_t guid0 = le32 (hdr + 56), guid1 = le32 (hdr + 60), guid2 = le32 (hdr + 64), guid3 = le32 (hdr + 68);
    if (sig0 != 0x20494645U || sig1 != 0x54524150U || entSize != 128 || entLba > 64) {
      panic ("NATIVE_UFS gpt: unexpected header sig=%08x %08x esz=%u elba=%llx", sig0, sig1, entSize, entLba);
    }
    uint32_t shown = entCount > 64 ? 64 : entCount;
    uint32_t blocks = (shown * 128 + 4095) / 4096;
    uint8_t rd2[10] = { 0x28, 0, 0, 0, 0, uint8_t (entLba), 0, 0, uint8_t (blocks), 0 };
    UfsResult e = command (0, rd2, 10, true, blocks * 4096);
    if (e.ocs != 0 || e.scsi != 0) {
      panic ("NATIVE_UFS gpt: entries read failed ocs=%x scsi=%x", e.ocs, e.scsi);
    }
    const uint8_t *ents = virt + dataOffset;
    static char text[3400];
    int used = snprintf (text, sizeof (text),
                         "NATIVE_UFS gpt LUN0 hdr crc=%08x ents crc=%08x cnt=%u\n"
                         "cur=%llx backup=%llx usable=%llx..%llx elba=%llx\n"
                         "disk guid %08x %08x %08x %08x last=%08x\n",
                         hdrCrc, entCrc, entCount, curLba, bakLba, firstUsable, lastUsable, entLba,
                         guid0, guid1, guid2, guid3, last[0]);
    unsigned column = 0, listed = 0;
    for (uint32_t index = 0; index < shown && used < int (sizeof (text)) - 80; index++) {
      const uint8_t *entry = ents + index * 128;
      bool empty = true;
      for (unsigned b = 0; b < 16; b++) {
        if (entry[b]) { empty = false; break; }
      }
      if (empty) {
        continue;
      }
      char name[14];
      for (unsigned c = 0; c < 13; c++) {
        uint8_t lo = entry[56 + 2 * c], hi = entry[57 + 2 * c];
        name[c] = (hi == 0 && lo >= 32 && lo < 127) ? char (lo) : (lo ? '?' : 0);
        if (!name[c]) { name[c] = 0; break; }
      }
      name[13] = 0;
      used += snprintf (text + used, sizeof (text) - used, "%u:%s %llx-%llx%s", index, name,
                        le64 (entry + 32), le64 (entry + 40), (++column % 3) ? "  " : "\n");
      listed++;
    }
    snprintf (text + used, sizeof (text) - used, "\nlisted=%u", listed);
    panic ("%s", text);
  }
  // INQUIRY of LUN 0: vendor/product bytes 8..23.
  uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
  UfsResult inq = command (0, inquiry, 6, true, 36);
  uint32_t inqWord[4] = { 0, 0, 0, 0 };
  for (unsigned index = 0; index < 4; index++) {
    inqWord[index] = getBe32 (virt + dataOffset + 8 + index * 4);
  }
  // LBA 1 of LUN 0 holds the GPT header when the block size is 4096 (or 512).
  uint32_t gptStatus = 0xee, sig0 = 0, sig1 = 0;
  if (blockSize[0] >= 512 && blockSize[0] <= 4096) {
    uint8_t read10[10] = { 0x28, 0, 0, 0, 0, 1, 0, 0, 1, 0 };
    UfsResult g = command (0, read10, 10, true, blockSize[0]);
    gptStatus = (g.ocs << 16) | (g.response << 8) | g.scsi;
    if (g.ocs == 0 && g.scsi == 0) {
      sig0 = *reinterpret_cast<uint32_t *> (virt + dataOffset);
      sig1 = *reinterpret_cast<uint32_t *> (virt + dataOffset + 4);
    }
  }
  hcsAfter = read32 (hc, 0x30);
  panic ("NATIVE_UFS adopt+read\n"
         "hcs %08x->%08x pwr %08x->%08x ssu=%06x\n"
         "L0 st=%06x last=%08x bs=%08x sns=%06x\n"
         "L1 st=%06x last=%08x bs=%08x sns=%06x\n"
         "L2 st=%06x last=%08x bs=%08x sns=%06x\n"
         "L3 st=%06x last=%08x bs=%08x sns=%06x\n"
         "L4 st=%06x last=%08x bs=%08x sns=%06x\n"
         "L5 st=%06x last=%08x bs=%08x sns=%06x\n"
         "inq st=%06x %08x %08x %08x %08x\n"
         "inq sns=%06x slen=%x seg=%x\n"
         "rsp0 %08x %08x %08x %08x\n"
         "rsp8 %08x %08x %08x %08x\n"
         "gpt st=%06x sig=%08x %08x",
         hcsBefore, hcsAfter, powerBefore, powerAfter, wakeStatus,
         status[0], last[0], blockSize[0], senseOf[0], status[1], last[1], blockSize[1], senseOf[1],
         status[2], last[2], blockSize[2], senseOf[2], status[3], last[3], blockSize[3], senseOf[3],
         status[4], last[4], blockSize[4], senseOf[4], status[5], last[5], blockSize[5], senseOf[5],
         (inq.ocs << 16) | (inq.response << 8) | inq.scsi, inqWord[0], inqWord[1], inqWord[2], inqWord[3],
         inq.sense, inq.senseLen, inq.seg,
         getBe32 (virt + ucdOffset + rspOffset), getBe32 (virt + ucdOffset + rspOffset + 4),
         getBe32 (virt + ucdOffset + rspOffset + 8), getBe32 (virt + ucdOffset + rspOffset + 12),
         getBe32 (virt + ucdOffset + rspOffset + 32), getBe32 (virt + ucdOffset + rspOffset + 36),
         getBe32 (virt + ucdOffset + rspOffset + 40), getBe32 (virt + ucdOffset + rspOffset + 44),
         gptStatus, sig0, sig1);
}

// Read-only dump of the request list the firmware left (native-ufs-probe=6): shows where
// the firmware placed its descriptors, to compare with an allocation the controller's DMA
// is known to reach. Nothing is written and no register is touched except reads.
static uint32_t dumpWord (const volatile uint32_t *base, unsigned index)
{
  return base[index];
}

void NativeUfs::dumpFirmwareList (void)
{
  OSSharedPtr<IOMemoryMap> hcMap, listMap, ucdMap;
  uintptr_t hc = mapPhys (UFS_HC_BASE, UFS_HC_SIZE, hcMap);
  if (!hc) {
    panic ("NATIVE_UFS dump: controller map failed");
  }
  uint64_t listPhys = (uint64_t (read32 (hc, 0x54)) << 32) | read32 (hc, 0x50);
  uint32_t db = read32 (hc, 0x58), rsr = read32 (hc, 0x60), hcs = read32 (hc, 0x30);
  IOMemoryDescriptor *listDesc = IOMemoryDescriptor::withPhysicalAddress (listPhys, 4096, kIODirectionIn);
  if (!listDesc) {
    panic ("NATIVE_UFS dump: list descriptor failed phys=%llx", listPhys);
  }
  listMap = OSSharedPtr<IOMemoryMap> (listDesc->map (kIOMapAnywhere), OSNoRetain);
  listDesc->release ();
  if (!listMap) {
    panic ("NATIVE_UFS dump: list map failed phys=%llx", listPhys);
  }
  const volatile uint32_t *utrd = reinterpret_cast<const volatile uint32_t *> (listMap->getVirtualAddress ());
  uint64_t ucdPhys = (uint64_t (dumpWord (utrd, 5)) << 32) | dumpWord (utrd, 4);
  uint32_t ucd0 = 0, ucd1 = 0, ucd2 = 0, ucd3 = 0;
  if (ucdPhys) {
    IOMemoryDescriptor *ucdDesc = IOMemoryDescriptor::withPhysicalAddress (ucdPhys, 4096, kIODirectionIn);
    if (ucdDesc) {
      ucdMap = OSSharedPtr<IOMemoryMap> (ucdDesc->map (kIOMapAnywhere), OSNoRetain);
      ucdDesc->release ();
      if (ucdMap) {
        const volatile uint32_t *ucd = reinterpret_cast<const volatile uint32_t *> (ucdMap->getVirtualAddress ());
        ucd0 = dumpWord (ucd, 0); ucd1 = dumpWord (ucd, 1); ucd2 = dumpWord (ucd, 2); ucd3 = dumpWord (ucd, 3);
      }
    }
  }
  panic ("NATIVE_UFS dump: firmware list\n"
         "list=%llx hcs=%08x db=%08x rsr=%08x\n"
         "utrd0 %08x %08x %08x %08x\n"
         "utrd0 %08x %08x %08x %08x\n"
         "utrd1 %08x %08x %08x %08x\n"
         "ucd=%llx %08x %08x %08x %08x",
         listPhys, hcs, db, rsr,
         dumpWord (utrd, 0), dumpWord (utrd, 1), dumpWord (utrd, 2), dumpWord (utrd, 3),
         dumpWord (utrd, 4), dumpWord (utrd, 5), dumpWord (utrd, 6), dumpWord (utrd, 7),
         dumpWord (utrd, 8), dumpWord (utrd, 9), dumpWord (utrd, 10), dumpWord (utrd, 11),
         ucdPhys, ucd0, ucd1, ucd2, ucd3);
}

// Read-only dump of the apps SMMU (apps_smmu@15000000) global register space and the stream
// match entry for the UFS stream ID 0x60 (native-ufs-probe=7). SMMUv2 layout: sCR0 0x0,
// IDR0 0x20, sGFSR 0x48, SMR(n) 0x800+4n, S2CR(n) 0xc00+4n. Nothing is written.
void NativeUfs::inspectSmmu (void)
{
  OSSharedPtr<IOMemoryMap> map;
  uintptr_t smmu = mapPhys (0x15000000ULL, 0x1000, map);
  if (!smmu) {
    panic ("NATIVE_UFS smmu: map failed");
  }
  uint32_t scr0 = read32 (smmu, 0x00), idr0 = read32 (smmu, 0x20), idr1 = read32 (smmu, 0x24);
  uint32_t gfsr = read32 (smmu, 0x48);
  unsigned count = idr0 & 0xff;
  if (count > 128) {
    count = 128;
  }
  unsigned match = 0xffff, valid = 0, typeCount[4] = { 0, 0, 0, 0 };
  uint32_t matchSmr = 0, matchS2cr = 0;
  for (unsigned index = 0; index < count; index++) {
    uint32_t smr = read32 (smmu, 0x800 + 4 * index);
    uint32_t s2cr = read32 (smmu, 0xc00 + 4 * index);
    if (smr & 0x80000000U) {
      valid++;
      typeCount[(s2cr >> 16) & 3]++;
      uint32_t mask = (smr >> 16) & 0x7fff;
      if (match == 0xffff && (((smr ^ 0x60U) & 0x7fffU) & ~mask) == 0) {
        match = index;
        matchSmr = smr;
        matchS2cr = s2cr;
      }
    }
  }
  panic ("NATIVE_UFS smmu\n"
         "scr0=%08x idr0=%08x idr1=%08x gfsr=%08x\n"
         "nsmr=%u valid=%u types t0=%u t1=%u t2=%u\n"
         "sid0x60 match=%x smr=%08x s2cr=%08x",
         scr0, idr0, idr1, gfsr, count, valid, typeCount[0], typeCount[1], typeCount[2],
         match, matchSmr, matchS2cr);
}

// Read-only context-bank survey (native-ufs-probe=8): CBAR/CBA2R in gr1 and SCTLR/TTBR0 in the
// context banks, to find a bank the hypervisor leaves to us. Nothing is written.
void NativeUfs::inspectContextBanks (void)
{
  OSSharedPtr<IOMemoryMap> map;
  uintptr_t smmu = mapPhys (0x15000000ULL, 0xd0000, map);
  if (!smmu) {
    panic ("NATIVE_UFS cb: map failed");
  }
  uint32_t idr1 = read32 (smmu, 0x24);
  unsigned numCb = idr1 & 0xff;
  unsigned globalPages = 1U << (((idr1 >> 28) & 7) + 1);
  if (globalPages > 128 || numCb > 128 || (globalPages + numCb) * 0x1000 > 0xd0000) {
    panic ("NATIVE_UFS cb: unexpected geometry idr1=%08x", idr1);
  }
  unsigned cbarZero = 0, sctlrZero = 0, mSet = 0, bothZero = 0;
  uint32_t firstZero = 0xffff;
  for (unsigned index = 0; index < numCb; index++) {
    uint32_t cbar = read32 (smmu, 0x1000 + 4 * index);
    uint32_t sctlr = read32 (smmu + (globalPages + index) * 0x1000, 0x0);
    cbarZero += cbar == 0;
    sctlrZero += sctlr == 0;
    mSet += (sctlr & 1) != 0;
    if (cbar == 0 && sctlr == 0) {
      bothZero++;
      if (firstZero == 0xffff) {
        firstZero = index;
      }
    }
  }
  uintptr_t cb0 = smmu + globalPages * 0x1000, cb1 = cb0 + 0x1000, cbLast = cb0 + (numCb - 1) * 0x1000;
  panic ("NATIVE_UFS cb survey\n"
         "ncb=%u pages=%u cbar0=%u sctlr0=%u msset=%u both0=%u first0=%x\n"
         "cbar[0]=%08x cbar[1]=%08x cbar[%u]=%08x\n"
         "sctlr[0]=%08x sctlr[1]=%08x sctlr[last]=%08x\n"
         "cba2r[0]=%08x cba2r[1]=%08x",
         numCb, globalPages, cbarZero, sctlrZero, mSet, bothZero, firstZero,
         read32 (smmu, 0x1000), read32 (smmu, 0x1004), numCb - 1, read32 (smmu, 0x1000 + 4 * (numCb - 1)),
         read32 (cb0, 0), read32 (cb1, 0), read32 (cbLast, 0),
         read32 (smmu, 0x1800), read32 (smmu, 0x1804));
}
#endif

static IOService *gActiveRootProvider = nullptr;
static UfsPlatform::Policy gActivePolicy = UfsPlatform::Policy::None;

// ======================================================================================
// Root media: the live controller as a read-only block device.
//
// One shared host (a single UTP request slot, polled; interrupts stay masked) serves every
// block device. The DMA region is ordinary cached, physically contiguous kernel memory with
// explicit cache maintenance around each command (the stream is mapped through the reserved
// apps_smmu bypass context bank by smmuBypassStream, so physical addresses are used as-is).
// Nothing here writes to the storage: only INQUIRY-class and READ(10) commands are built, plus
// the single START STOP UNIT that wakes the device from the power-down the firmware left.
// ======================================================================================
namespace {
#include "RootTransportLayout.h"

struct UfsHost {
  OSSharedPtr<IOMemoryMap> hcMap, smmuMap;
  uintptr_t hc;
  IOBufferMemoryDescriptor *dma;
  uint8_t *virt;
  uint64_t phys;
  IOLock *lock;
  bool ready;
  bool poisoned = false;
  uintptr_t smmu = 0, cb = 0;
};
UfsHost gHost = { OSSharedPtr<IOMemoryMap> (), OSSharedPtr<IOMemoryMap> (), 0, nullptr, nullptr, 0, nullptr, false };

static IOReturn recordTransport (IOReturn result, uint32_t ocs)
{
  gRootDiagnostic.result = static_cast<uint32_t> (result);
  gRootDiagnostic.ocs = ocs;
  if (result != kIOReturnSuccess && gRootDiagnosticEnabled) {
    // Read only the already mapped HC's status/registers used by this driver.
    gRootDiagnostic.hcs = read32 (gHost.hc, 0x30);
    gRootDiagnostic.hce = read32 (gHost.hc, 0x34);
    gRootDiagnostic.doorbell = read32 (gHost.hc, 0x58);
    gRootDiagnostic.interrupt = read32 (gHost.hc, 0x20);
    gRootDiagnostic.list = uint64_t (read32 (gHost.hc, 0x50)) |
                          (uint64_t (read32 (gHost.hc, 0x54)) << 32);
    gRootDiagnostic.runStop = read32 (gHost.hc, 0x60);
    gRootDiagnostic.ahit = read32 (gHost.hc, 0x18);
    for (unsigned i = 0; i < 5; ++i) gRootDiagnostic.uic[i] = read32 (gHost.hc, 0x38 + 4 * i);
    if (gHost.smmu && gHost.cb) {
      gRootDiagnostic.gfsr = read32 (gHost.smmu, 0x48);
      gRootDiagnostic.gsyn = read32 (gHost.smmu, 0x54);
      gRootDiagnostic.fsr = read32 (gHost.cb, 0x58);
      gRootDiagnostic.fsyn = read32 (gHost.cb, 0x68);
      gRootDiagnostic.far = uint64_t (read32 (gHost.cb, 0x60)) |
                            (uint64_t (read32 (gHost.cb, 0x64)) << 32);
    }
  }
  return result;
}

static void cacheCivac (const void *start, size_t length)
{
  uintptr_t address = reinterpret_cast<uintptr_t> (start) & ~uintptr_t (63);
  uintptr_t end = reinterpret_cast<uintptr_t> (start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile ("dc civac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

// Device-owned cache lines must not be written back over DMA results. All
// callers use complete 64-byte lines from the dedicated page-aligned buffer.
static void cacheInvalidate (const void *start, size_t length)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  uintptr_t address = reinterpret_cast<uintptr_t> (start) & ~uintptr_t (63);
  uintptr_t end = reinterpret_cast<uintptr_t> (start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile ("dc ivac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

#if NATIVE_UFS_ENUMA_READ_DIAGNOSTIC
namespace {
struct EnumaReadHardwarePort {
  uintptr_t hc;
  bool &poisoned;
  uint64_t deadline;
  uint32_t read (unsigned offset) { return read32 (hc, offset); }
  void write (unsigned offset, uint32_t value) {
    __asm__ volatile ("dsb sy" ::: "memory"); write32 (hc, offset, value);
    __asm__ volatile ("dsb sy" ::: "memory");
  }
  void delay (unsigned us) { IODelay (us); }
  void clean (const void *p, size_t n) { cacheCivac (p, n); }
  void invalidate (const void *p, size_t n) { cacheInvalidate (p, n); }
  void beginDeadline () { clock_interval_to_deadline (1000000, kMicrosecondScale, &deadline); }
  bool expired () { return mach_absolute_time () >= deadline; }
};
static UfsEnumaPacket::Transfer enumaReadSubmit (void *context, UfsEnumaPacket::Layout *frame, uint32_t bytes)
{
  return UfsEnumaTransport::submit (*static_cast<EnumaReadHardwarePort *> (context), frame, bytes);
}
}
// Internal target body intentionally retained for review while production has no
// contract provider. Never releases acquired objects, including on failure.
__attribute__((used, noinline, noreturn)) static void enumaReadExecute (const UfsEnumaRead::AdmittedContext *context,
                                                                       UfsPlatform::Resources resources, uint64_t currentBoot)
{
  using namespace UfsEnumaRead;
  if (!context) enumaReadTerminal (1, static_cast<unsigned> (Error::NoContract));
  const Profile *profile = &context->profile ();
  SelectedController actual {resources.hcBase, resources.hcSize,
                             resources.recognized && resources.diagnosticSupported && resources.soc == UfsPlatform::Soc::Sm8250};
  Error contract = validateBinding (*profile, context->binding (), currentBoot, actual);
  if (contract != Error::Ok) enumaReadTerminal (1, static_cast<unsigned> (contract));
  if (profile->board.hc.length < 0x7c) enumaReadTerminal (2, static_cast<unsigned> (Error::Resource));
  OSSharedPtr<IOMemoryMap> map;
  uintptr_t hc = mapPhys (profile->board.hc.base, profile->board.hc.length, map);
  if (map) { map->retain (); gEnumaReadRetained.hcMap = map.operator-> (); }
  if (!hc) enumaReadTerminal (2, 1);
  // Allocation may clear pages internally. preflight requires old-page exclusion
  // BEFORE this call, not just before the explicit bzero below.
  gEnumaReadRetained.dma = IOBufferMemoryDescriptor::inTaskWithOptions (
    kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) |
    static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) | static_cast<IOOptionBits> (kIOMemoryMapperNone),
    sizeof (UfsEnumaPacket::Layout), 4096);
  if (!gEnumaReadRetained.dma) enumaReadTerminal (3, 1);
  auto *frame = static_cast<UfsEnumaPacket::Layout *> (gEnumaReadRetained.dma->getBytesNoCopy ());
  gEnumaReadRetained.frame = frame;
  IOByteCount contiguous = 0;
  uint64_t pa = gEnumaReadRetained.dma->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone);
  if (!frame || contiguous < sizeof (*frame) || pa < profile->mapping.physical.base)
    enumaReadTerminal (3, 2);
  uint64_t offset = pa - profile->mapping.physical.base;
  if (offset > UINT64_MAX - profile->mapping.device.base) enumaReadTerminal (3, 3);
  ActualDma addresses {reinterpret_cast<uintptr_t> (frame), pa, profile->mapping.device.base + offset, sizeof (*frame)};
  gEnumaReadRetained.addresses = addresses;
  Error dmaError = validateDma (profile, addresses);
  if (dmaError != Error::Ok) enumaReadTerminal (4, static_cast<unsigned> (dmaError));
  bzero (frame, sizeof (*frame));
  cacheCivac (frame, sizeof (*frame));
  EnumaReadHardwarePort port {hc, gEnumaReadRetained.poisoned, 0};
  UfsEnumaTransport::Failure queueResult = UfsEnumaTransport::queue (port, addresses.device, addresses.bytes,
    context->binding ().layout, context->binding ().observedVersion);
  if (queueResult != UfsEnumaTransport::Failure::Ok) enumaReadTerminal (5, static_cast<unsigned> (queueResult));
  UfsEnumaPacket::Result result = enumaReadPacketPipeline (frame, profile, addresses,
    &gEnumaReadRetained.expected, {&port, enumaReadSubmit});
  enumaReadTerminal (static_cast<unsigned> (result.stage) + 16, static_cast<unsigned> (result.status));
}
#endif

static void hostWrite (unsigned offset, uint32_t value)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  write32 (gHost.hc, offset, value);
  __asm__ volatile ("dsb sy" ::: "memory");
}

#include "RootQueue.h"

#include "RootCommands.h"

#include "RootWarmAdopt.h"
#include "RootWarmTarget.h"
#include "RootWarmReport.h"

#if NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC
// Separate candidate policy and new invocation identity, not a hardware lease.
// Real same-invocation HC, full routes and derived CB checks remain in executor.
static bool enumaWarmCapacityStart (IOService *provider)
{
  if (!OSDynamicCast (IOPlatformExpertDevice, provider)) return false;
  auto request = UfsWarmDiagnostic::request (PE_boot_args ());
  if (!request.valid) return false;
  auto resources = ufsPlatformResources (provider);
  IORegistryEntry *identity = IORegistryEntry::fromPath ("IODeviceTree:/");
  bool selected = UfsWarmDiagnostic::selected (ufsProperty (identity, "compatible"), resources);
  const auto binding = UfsWarmDiagnostic::actualBinding (resources);
  const auto *permit = UfsWarmDiagnostic::Issuer::issue (binding,UfsWarmDiagnostic::session,
    ufsProperty (identity, "compatible"),UfsReuse::candidateProfile (),request.lun);
  if (identity) identity->release ();
  if (!selected || !permit || !permit->valid (binding,UfsWarmDiagnostic::session,request.lun) ||
      !UfsWarmDiagnostic::claim ()) return false;
  UfsWarmTarget port {resources};
  UfsWarmDiagnosticInput input {0x300, request.lun, 0, 0, 0, nullptr, 0,
                                UfsWarmOperation::CapacityOnly};
  const char *why = "";
  bool ok = hostWarmExecute (port, &input, &why);
  // Cache fields only, no diagnostic MMIO reads or post-failure DMA accesses.
  auto print=[](const char *format,auto... values) { IOLog (format,values...); };
  ufsWarmCapacityReport (print,ok,why,gRootDiagnostic,gWarmCapacity.complete,
    gWarmCapacity.lastBlock,gWarmCapacity.blockBytes,gHost.poisoned);
  return false; // even COMPLETE cannot register service or publish root/Data
}
#endif

// Bring the live controller up for reading: map, SMMU pass-through for the UFS stream, take over
// the request list, wake the device from UFS-PowerDown and wait for LUN 0 to be ready.
// `why` receives a short reason on failure.
#if !NATIVE_UFS_OBSERVATION_ONLY
static bool hostBringUp (const char **why)
{
#if NATIVE_UFS_WARM_HOST_FIXTURE
  UfsWarmHostBackend port {gWarmFixture};
  if (gWarmFixture && gWarmFixture->policyMode) {
    return hostWarmBringUpPolicy (port, why);
  }
  UfsWarmDiagnosticInput input {};
  if (gWarmFixture) input = {gWarmFixture->version, 0, 4096, gWarmFixture->lastBlock,
                             gWarmFixture->readBlock, gWarmFixture->expected, 4096};
  return hostWarmExecute (port, gWarmFixture ? &input : nullptr, why);
#elif NATIVE_UFS_WARM_TARGET_BACKEND
  (void) &hostStopQueue;
  if (!gActiveRootProvider || !OSDynamicCast (IOPlatformExpertDevice, gActiveRootProvider)) {
    return hostWarmFailure (why, "missing root platform provider");
  }
  const UfsPlatform::Resources resources = ufsPlatformResources (gActiveRootProvider);
  if (!resources.recognized || !resources.takeoverSupported ||
      resources.soc != UfsPlatform::Soc::Sm8250 ||
      resources.policy != UfsPlatform::Policy::Sm8250Warm) {
    return hostWarmFailure (why, "platform policy unsupported");
  }
  UfsWarmTarget port {resources};
  return hostWarmBringUpPolicy (port, why);
#elif NATIVE_UFS_ENABLE_SM8550_LEGACY
  if (gHost.poisoned) {
    *why = "transport quarantined";
    return false;
  }
  if (gHost.ready) {
    return true;
  }
  gRootDiagnostic.stage = "controller map";
  gHost.hc = mapPhys (UFS_HC_BASE, UFS_HC_SIZE, gHost.hcMap);
  if (!gHost.hc) {
    *why = "controller map";
    return false;
  }
  if (gRootDiagnosticEnabled) {
    gRootDiagnostic.cap = read32 (gHost.hc, 0x00);
    gRootDiagnostic.version = read32 (gHost.hc, 0x08);
    gRootDiagnostic.hcs = read32 (gHost.hc, 0x30);
    gRootDiagnostic.hce = read32 (gHost.hc, 0x34);
  }
  gRootDiagnostic.stage = "DMA allocation";
  gHost.dma = IOBufferMemoryDescriptor::inTaskWithOptions (
    kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
    static_cast<IOOptionBits> (kIOMemoryMapperNone),
    kDmaBytes, 4096);
  gHost.lock = IOLockAlloc ();
  if (!gHost.dma || !gHost.lock) {
    *why = "dma buffer";
    return false;
  }
  gHost.virt = static_cast<uint8_t *> (gHost.dma->getBytesNoCopy ());
  IOByteCount contiguous = 0;
  gHost.phys = gHost.dma->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone);
  gRootDiagnostic.dma = gHost.phys;
  gRootDiagnostic.contiguous = contiguous;
  if (!gHost.virt || !gHost.phys || (gHost.phys & 4095) || contiguous < kDmaBytes ||
      (!(read32 (gHost.hc, 0) & 0x01000000) && gHost.phys + kDmaBytes > 0x100000000ULL)) {
    *why = "DMA address/contiguity";
    return false;
  }
  bzero (gHost.virt, kDmaBytes);
  cacheCivac (gHost.virt, kDmaBytes);
  uint32_t report[3] = { 0, 0, 0 };
  gRootDiagnostic.stage = "SMMU and request list";
  if (!hostStopQueue (why)) return false;
  smmuBypassStream (0x60, gHost.smmuMap, report, gHost.phys, kDmaBytes);
  gHost.smmu = gHost.smmuMap->getVirtualAddress ();
  uint32_t idr1 = read32 (gHost.smmu, 0x24);
  gHost.cb = gHost.smmu + ((1U << (((idr1 >> 28) & 7) + 1)) + (report[0] >> 16)) * 4096;
  if (gRootDiagnosticEnabled) {
    gRootDiagnostic.gfsrBefore = read32 (gHost.smmu, 0x48);
    gRootDiagnostic.fsrBefore = read32 (gHost.cb, 0x58);
    gRootDiagnostic.smmuId2 = read32 (gHost.smmu, 0x28);
    gRootDiagnostic.cba2r = read32 (gHost.smmu, 0x1800 + 4 * (report[0] >> 16));
  }
  if (!hostStartQueue (why)) return false;
  gRootDiagnostic.stage = "NOP OUT";
  // NOP OUT proves the transport before touching the SCSI layer.
  if (hostNop () != kIOReturnSuccess) {
    gHost.ready = false;
    *why = "NOP OUT";
    return false;
  }
  uint32_t power = 0;
  gRootDiagnostic.stage = "power mode query";
  if (hostQueryRead (0x03, 0x02, &power) != kIOReturnSuccess) {
    gHost.ready = false;
    *why = "power mode query";
    return false;
  }
  gRootDiagnostic.power = power;
  if ((power & 0xff) != 0x11) {
    gRootDiagnostic.stage = "device wake";
    // START STOP UNIT, power condition ACTIVE, to the UFS Device well-known LU (as Linux resumes).
    uint8_t ssu[6] = { 0x1b, 0, 0, 0, 0x10, 0 };
    uint32_t scsi = 0;
    if (hostScsi (0xd0, ssu, 6, false, 0, 500000, &scsi) != kIOReturnSuccess) {
      gHost.ready = false;
      *why = "wake (START STOP UNIT)";
      return false;
    }
    IOSleep (50);
  }
  gRootDiagnostic.stage = "LUN ready";
  for (unsigned attempt = 0; attempt < 20; attempt++) {
    uint8_t tur[6] = { 0, 0, 0, 0, 0, 0 };
    uint32_t scsi = 0;
    if (hostScsi (0, tur, 6, false, 0, 200000, &scsi) == kIOReturnSuccess) {
      gHost.ready = true;
      return true;
    }
    if (gHost.poisoned) break;
    IOSleep (10);
  }
  gHost.ready = false;
  *why = "LUN 0 not ready";
  return false;
#else
  *why = "warm adoption target backend disabled";
  return false;
#endif
}
#endif
}

#if !NATIVE_UFS_OBSERVATION_ONLY
namespace {
static uint32_t be32w (const uint8_t *at)
{
  return (uint32_t (at[0]) << 24) | (uint32_t (at[1]) << 16) | (uint32_t (at[2]) << 8) | at[3];
}

#include "RootLayout.h"
#include "RootWindowRead.h"
#include "RootPublication.h"

}
#endif

// ---- Persistent Data store window (sheng-data-persist) ----------------------------------------------------------
// The only part of this driver that ever writes. The consumer (NativeRamBlock's overlay) asks for a window of the given
// size at the END of the userdata partition. Mode 1 (boot argument sheng-data-persist=1) only reads: it proves the window and
// lets the consumer inspect its header. Mode 2 additionally opens the write window. A window is refused unless it lies inside
// the partition, clear of the flashed root image plus a 4 MiB guard, and is at most a quarter of the partition.
namespace {
#if !NATIVE_UFS_EXTERNAL_STORE_PROVIDER
uint64_t gStoreRegionFirst, gStoreRegionBlocks;
#endif
uint64_t gLogRegionFirst, gLogRegionBlocks;
struct StoreGeometry {
  bool valid;
  bool ownerVerified;  // the published root windows passed their owner-signed verification
  bool storeBound;     // the write-addressing geometry is bound to an owner-authenticated statement
  uint64_t first, last, imageBytes, entriesLba;
  uint32_t headerCrc, entriesCrc, entryCount;
};
StoreGeometry gStoreGeometry;
StoreGeometry gPendingStoreGeometry;
// Monotonic revocation generation. open snapshots it and revalidates after touching window
// state; write revalidates it per chunk; revoke bumps it before closing windows and clearing
// the published flags. It never resets: publication is one-shot (gStartRootClaim).
static uint64_t gStoreEpoch;

static inline void publishStoreGeometry (const StoreGeometry &geometry)
{
  gStoreGeometry.first = geometry.first;
  gStoreGeometry.last = geometry.last;
  gStoreGeometry.imageBytes = geometry.imageBytes;
  gStoreGeometry.entriesLba = geometry.entriesLba;
  gStoreGeometry.headerCrc = geometry.headerCrc;
  gStoreGeometry.entriesCrc = geometry.entriesCrc;
  gStoreGeometry.entryCount = geometry.entryCount;
  __atomic_store_n (&gStoreGeometry.storeBound, geometry.storeBound, __ATOMIC_RELEASE);
  __atomic_store_n (&gStoreGeometry.ownerVerified, geometry.ownerVerified, __ATOMIC_RELEASE);
  __atomic_store_n (&gStoreGeometry.valid, geometry.valid, __ATOMIC_RELEASE);
}

// Total revocation: linearly closes the published geometry and every open window. The epoch
// bump is the linearization point for open (snapshot + rollback) and for the per-chunk write
// revalidation; the window closes make hostWrite4k/hostSyncCache refuse every command that
// starts afterwards. A write whose own window check already passed completes as in-flight
// drain; no later chunk runs because write revalidates the epoch per chunk.
static inline void revokeStoreGeometry (void)
{
  __atomic_fetch_add (&gStoreEpoch, 1, __ATOMIC_ACQ_REL);
  gStoreOpen = false; gStoreBlocks = 0; gStoreFirst = 0;
  gLogOpen = false; gLogBlocks = 0; gLogFirst = 0;
#if !NATIVE_UFS_EXTERNAL_STORE_PROVIDER
  gStoreRegionFirst = 0; gStoreRegionBlocks = 0;
#endif
  gLogRegionFirst = 0; gLogRegionBlocks = 0;
  __atomic_store_n (&gStoreGeometry.storeBound, false, __ATOMIC_RELEASE);
  __atomic_store_n (&gStoreGeometry.ownerVerified, false, __ATOMIC_RELEASE);
  __atomic_store_n (&gStoreGeometry.valid, false, __ATOMIC_RELEASE);
}
// The diagnostic log (sheng-log=1): always the last 32 MiB of userdata, so the Data store's place does not depend on logging.
constexpr uint64_t kLogReserveBlocks = 8192;
// The log's export region: the 256 MiB just below the log window (the render server's pipeline caches, kits/sheng BootLog.c). It is
// part of the log's write window, so the store ends below both.
constexpr uint64_t kExportBlocks = 65536;
// The reserve at the end of userdata that the Data store stays clear of: the log and its export region sit inside it (sheng-log=1), the rest
// is unused. sheng-log-reserve=<MiB>, default 1024; 0 gives all the room to Data and is only accepted with the log off. The store's place
// depends on it, so an image keeps one value for its whole life (a different value moves the store: the old one is read as blank).
constexpr uint32_t kDefaultReserveMiB = 1024;
static uint64_t readReserveBlocks (void)
{
  uint32_t mib = kDefaultReserveMiB;
  if (!PE_parse_boot_argn ("sheng-log-reserve", &mib, sizeof (mib)) || mib > 16384) mib = kDefaultReserveMiB;
  return static_cast<uint64_t> (mib) * 256;   // 4096-byte blocks
}

static uint64_t reserveBlocks (void)
{
  static int64_t cached = -1;
  if (cached < 0) cached = static_cast<int64_t> (readReserveBlocks ());
  return static_cast<uint64_t> (cached);
}

#if !NATIVE_UFS_EXTERNAL_STORE_PROVIDER
static unsigned storeMode (void)
{
  static int cached = -1;
  if (cached < 0) {
    uint32_t value = 0;
    if (!PE_parse_boot_argn ("sheng-data-persist", &value, sizeof (value)) || value > 2) value = 0;
    cached = static_cast<int> (value);
  }
  return static_cast<unsigned> (cached);
}
#endif
}

#include "EnumaStoreGeometry.inc"

#if !NATIVE_UFS_EXTERNAL_STORE_PROVIDER
extern "C" unsigned native_ufs_store_mode (void) { return storeMode (); }

// Returns 1 and the first absolute 4096-byte LBA of the window, 0 on refusal (reason in *why, may be null).
extern "C" int native_ufs_store_open (uint64_t blocks, uint64_t *firstLba, const char **why)
{
  const char *reason = "";
  int ok = 0;
  const uint64_t epoch = __atomic_load_n (&gStoreEpoch, __ATOMIC_ACQUIRE);
  const bool valid = __atomic_load_n (&gStoreGeometry.valid, __ATOMIC_ACQUIRE);
  const bool ownerVerified = __atomic_load_n (&gStoreGeometry.ownerVerified, __ATOMIC_ACQUIRE);
  const bool storeBound = __atomic_load_n (&gStoreGeometry.storeBound, __ATOMIC_ACQUIRE);
  if (!storeMode ()) reason = "off";
  else if (!valid || !gHost.ready || gHost.poisoned) reason = "no root layout";
  else if (!ownerVerified) reason = "root not owner-verified";
  else if (gStoreGeometry.last < gStoreGeometry.first || gStoreGeometry.last > 0xffffffffULL ||
           gStoreGeometry.imageBytes < 4096 || (gStoreGeometry.imageBytes & 4095ULL)) reason = "no root layout";
  else if (storeMode () == 2 && !storeBound) reason = "store geometry not owner-bound";
  else if (gStoreRegionBlocks) reason = "already open";
  else {
    uint64_t partition = gStoreGeometry.last - gStoreGeometry.first + 1;
    uint64_t imageBlocks = gStoreGeometry.imageBytes / 4096;
    const uint64_t reserve = reserveBlocks ();
    if (!blocks || reserve >= partition || blocks > partition - reserve ||
        imageBlocks > UINT64_MAX - 1024ULL) reason = "size";
    else if (partition - blocks - reserve < imageBlocks + 1024) reason = "overlaps the root image";
    else {
      // The reserve at the end of the partition belongs to the diagnostic log (its last 32 MiB, with the export region below them);
      // the store ends just below it.
      uint64_t first = gStoreGeometry.last + 1 - reserve - blocks;
      const bool writeMode = storeMode () == 2;
      if (writeMode && !hostStoreOpen (first, blocks)) reason = "window refused";
      else {
        gStoreRegionFirst = first;
        gStoreRegionBlocks = blocks;
        // Revalidate the revocation generation after touching window state: a consumer that
        // read the published flags before a revoke and only now completed its window open
        // rolls back here and never gains a write window ("revoked").
        if (__atomic_load_n (&gStoreEpoch, __ATOMIC_ACQUIRE) != epoch) {
          if (writeMode) { gStoreOpen = false; gStoreBlocks = 0; gStoreFirst = 0; }
          gStoreRegionFirst = 0;
          gStoreRegionBlocks = 0;
          reason = "revoked";
        } else {
          if (firstLba) *firstLba = first;
          ok = 1;
        }
      }
    }
  }
  if (why) *why = reason;
  return ok;
}

extern "C" int native_ufs_store_read (uint64_t rel, uint32_t blocks, void *dst)
{
  if (!gStoreRegionBlocks || !dst || !blocks || rel >= gStoreRegionBlocks || blocks > gStoreRegionBlocks - rel) return 0;
  while (blocks) {
    uint32_t chunk = blocks > kDataMax / 4096 ? static_cast<uint32_t> (kDataMax / 4096) : blocks;
    if (hostRead4k (0, gStoreRegionFirst + rel, chunk, dst) != kIOReturnSuccess) return 0;
    dst = static_cast<uint8_t *> (dst) + chunk * 4096ULL;
    rel += chunk;
    blocks -= chunk;
  }
  return 1;
}

extern "C" int native_ufs_store_write (uint64_t rel, uint32_t blocks, const void *src)
{
  // Recheck the published state at entry, not just at open time: a revoked geometry refuses
  // writes even if a consumer still holds a stale window handle.
  if (storeMode () != 2 ||
      !__atomic_load_n (&gStoreGeometry.valid, __ATOMIC_ACQUIRE) ||
      !__atomic_load_n (&gStoreGeometry.ownerVerified, __ATOMIC_ACQUIRE) ||
      !__atomic_load_n (&gStoreGeometry.storeBound, __ATOMIC_ACQUIRE) ||
      !gStoreRegionBlocks || !src || !blocks || rel >= gStoreRegionBlocks ||
      blocks > gStoreRegionBlocks - rel) return 0;
  const uint64_t epoch = __atomic_load_n (&gStoreEpoch, __ATOMIC_ACQUIRE);
  while (blocks) {
    // Revalidate the revocation generation before every chunk: a revoke that lands mid-write
    // stops the remaining chunks; the chunk already past its checks completes as in-flight.
    if (__atomic_load_n (&gStoreEpoch, __ATOMIC_ACQUIRE) != epoch) return 0;
    uint32_t chunk = blocks > kDataMax / 4096 ? static_cast<uint32_t> (kDataMax / 4096) : blocks;
    // Forced unit access: the block is on the medium when the command completes, so the overlay needs no cache flush.
    if (hostWrite4k (0, gStoreRegionFirst + rel, chunk, src, true) != kIOReturnSuccess) return 0;
    src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;
    rel += chunk;
    blocks -= chunk;
  }
  return 1;
}

extern "C" int native_ufs_store_sync (void)
{
  if (storeMode () != 2 ||
      !__atomic_load_n (&gStoreGeometry.valid, __ATOMIC_ACQUIRE) ||
      !__atomic_load_n (&gStoreGeometry.ownerVerified, __ATOMIC_ACQUIRE) ||
      !__atomic_load_n (&gStoreGeometry.storeBound, __ATOMIC_ACQUIRE) ||
      !gStoreRegionBlocks) return 0;
  return hostSyncCache () == kIOReturnSuccess;
}
#endif

// ---- Diagnostic log window (sheng-log=1) --------------------------------------------------------------------------
// The board's log writer (kits/sheng BootLog.c) gets the last kLogReserveBlocks of userdata and the kExportBlocks below them, refused
// unless the partition holds them clear of the flashed root image plus a 4 MiB guard. Off without the boot argument.
static unsigned logMode (void)
{
  if (gActivePolicy == UfsPlatform::Policy::Sm8250Warm) return 0;
  static int cached = -1;
  if (cached < 0) {
    uint32_t value = 0;
    if (!PE_parse_boot_argn ("sheng-log", &value, sizeof (value)) || value > 1) value = 0;
    cached = static_cast<int> (value);
  }
  return static_cast<unsigned> (cached);
}

// Returns 1 with the window's first absolute LBA and size in 4096-byte blocks, 0 on refusal (reason in *why, may be null).
extern "C" int native_ufs_log_open (uint64_t *firstLba, uint64_t *blocks, const char **why)
{
  const char *reason = "";
  int ok = 0;
  const bool valid = __atomic_load_n (&gStoreGeometry.valid, __ATOMIC_ACQUIRE);
  const bool ownerVerified = __atomic_load_n (&gStoreGeometry.ownerVerified, __ATOMIC_ACQUIRE);
  if (!logMode ()) reason = "off";
  else if (!valid || !gHost.ready || gHost.poisoned) reason = "no root layout";
  else if (!ownerVerified) reason = "root not owner-verified";
  else if (gStoreGeometry.last < gStoreGeometry.first || gStoreGeometry.last > 0xffffffffULL ||
           gStoreGeometry.imageBytes < 4096 || (gStoreGeometry.imageBytes & 4095ULL)) reason = "no root layout";
  else if (gLogRegionBlocks) reason = "already open";
  else {
    uint64_t partition = gStoreGeometry.last - gStoreGeometry.first + 1;
    uint64_t imageBlocks = gStoreGeometry.imageBytes / 4096;
    if (reserveBlocks () < kLogReserveBlocks + kExportBlocks) reason = "reserve too small for the log";
    else if (partition - reserveBlocks () < imageBlocks + 1024) reason = "overlaps the root image";
    else {
      uint64_t first = gStoreGeometry.last + 1 - kLogReserveBlocks;
      // One write window covers the export region and the log: [first - kExportBlocks, first + kLogReserveBlocks).
      if (!hostLogOpen (first - kExportBlocks, kExportBlocks + kLogReserveBlocks)) reason = "window refused";
      else {
        gLogRegionFirst = first;
        gLogRegionBlocks = kLogReserveBlocks;
        if (firstLba) *firstLba = first;
        if (blocks) *blocks = kLogReserveBlocks;
        ok = 1;
      }
    }
  }
  if (why) *why = reason;
  return ok;
}

extern "C" int native_ufs_log_write (uint64_t rel, uint32_t blocks, const void *src)
{
  if (!gLogRegionBlocks || !src || !blocks || rel >= gLogRegionBlocks || blocks > gLogRegionBlocks - rel) return 0;
  while (blocks) {
    uint32_t chunk = blocks > kDataMax / 4096 ? static_cast<uint32_t> (kDataMax / 4096) : blocks;
    if (hostWrite4k (0, gLogRegionFirst + rel, chunk, src) != kIOReturnSuccess) return 0;
    src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;
    rel += chunk;
    blocks -= chunk;
  }
  return 1;
}

// The export region below the log window: its size in blocks once the log is open, else 0; writes at a block offset inside it.
extern "C" uint64_t native_ufs_export_blocks (void) { return gLogRegionBlocks ? kExportBlocks : 0; }

extern "C" int native_ufs_export_write (uint64_t rel, uint32_t blocks, const void *src)
{
  if (!gLogRegionBlocks || !src || !blocks || rel >= kExportBlocks || blocks > kExportBlocks - rel) return 0;
  const uint64_t base = gLogRegionFirst - kExportBlocks;
  while (blocks) {
    uint32_t chunk = blocks > kDataMax / 4096 ? static_cast<uint32_t> (kDataMax / 4096) : blocks;
    if (hostWrite4k (0, base + rel, chunk, src) != kIOReturnSuccess) return 0;
    src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;
    rel += chunk;
    blocks -= chunk;
  }
  return 1;
}

extern "C" int native_ufs_log_sync (void)
{
  return gLogRegionBlocks && hostSyncCache () == kIOReturnSuccess;
}

// Re-read the GPT header and entry array and compare their CRCs with what was recorded at root start. 0 = unchanged.
#if !NATIVE_UFS_EXTERNAL_STORE_PROVIDER
extern "C" unsigned native_ufs_store_gpt_check (void)
{
  if (!__atomic_load_n (&gStoreGeometry.valid, __ATOMIC_ACQUIRE) ||
      !__atomic_load_n (&gStoreGeometry.ownerVerified, __ATOMIC_ACQUIRE) ||
      !gHost.ready || gHost.poisoned) return 1;
  static uint8_t block[4096];
  if (hostRead4k (0, 1, 1, block) != kIOReturnSuccess) return 2;
  uint32_t headerBytes = le32 (block + 12);
  if (headerBytes < 92 || headerBytes > 4096 || rootCrc32 (block, headerBytes, true) != le32 (block + 16) ||
      le32 (block + 16) != gStoreGeometry.headerCrc) return 3;
  uint32_t blocks = (gStoreGeometry.entryCount * 128 + 4095) / 4096;
  static uint8_t entries[4096 * 4];
  if (blocks > 4 || hostRead4k (0, gStoreGeometry.entriesLba, blocks, entries) != kIOReturnSuccess) return 4;
  return rootCrc32 (entries, gStoreGeometry.entryCount * 128) == gStoreGeometry.entriesCrc ? 0 : 5;
}
#endif

// One read-only window of the root image as a block device: 512-byte sectors on top of 4096-byte
// UFS blocks, so the unchanged dmg disk images (GPT with 512-byte sectors) parse as they do on
// the virtio path.
class NativeUfsBlock : public IOBlockStorageDevice {
  OSDeclareDefaultStructors (NativeUfsBlock)
  uint64_t absolute = 0;      // byte offset of the window on LUN 0
  uint64_t bytes = 0;
  char label[32] = {};
  uint8_t *bounce = nullptr;
  IOLock *windowLock = nullptr;
  bool online = false;
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  struct vr_view verified = {};
  vm_offset_t verifiedStorage = 0;
  vm_size_t verifiedStorageBytes = 0;
  uint8_t *verifiedBits = nullptr;
  size_t verifiedBitsBytes = 0;
  bool configureVerification ();
#endif
public:
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  bool authenticatesVolume (const char *uuid, uint8_t *manifestDigest = nullptr) const;
  bool signedVolumeUuid (char out[37]) const;
#endif
  const char *windowLabel () const { return label; }
  bool configure (const char *name, uint64_t absoluteOffset, uint64_t size);
  bool start (IOService *provider) override;
  void free () override;
  IOReturn doEjectMedia () override { return kIOReturnUnsupported; }
  IOReturn doFormatMedia (UInt64) override { return kIOReturnNotWritable; }
  UInt32 doGetFormatCapacities (UInt64 *, UInt32) const override { return 0; }
  char *getVendorString () override { return const_cast<char *> ("Native"); }
  char *getProductString () override { return label; }
  char *getRevisionString () override { return const_cast<char *> ("1.0"); }
  char *getAdditionalDeviceInfoString () override { return const_cast<char *> ("UFS LUN 0 userdata window, read-only"); }
  IOReturn reportBlockSize (UInt64 *value) override { *value = 512; return kIOReturnSuccess; }
  IOReturn reportEjectability (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportMaxValidBlock (UInt64 *value) override { *value = bytes / 512 - 1; return kIOReturnSuccess; }
  IOReturn reportMediaState (bool *present, bool *changed) override {
    *present = online; if (changed) *changed = false; return kIOReturnSuccess;
  }
  IOReturn reportRemovability (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportWriteProtection (bool *value) override { *value = true; return kIOReturnSuccess; }
  IOReturn doSynchronizeCache () override { return online ? kIOReturnSuccess : kIOReturnNotReady; }
  IOReturn doSynchronize (UInt64, UInt64, IOOptionBits) override { return doSynchronizeCache (); }
  IOReturn getWriteCacheState (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn setWriteCacheState (bool) override { return kIOReturnUnsupported; }
  IOReturn doAsyncReadWrite (IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;
};
OSDefineMetaClassAndStructors (NativeUfsBlock, IOBlockStorageDevice)

extern "C" {
volatile uint32_t native_ufs_blocks_published = 0;
volatile uint64_t native_ufs_block_reads = 0;
volatile uint64_t native_ufs_block_failures = 0;
}

static char gRootDiagnosticText[2500];
static char gRootMediaText[1000];
// Passive diagnostic reader: cached software values only. It must remain safe
// when called from an IRQ while the transport is busy: no locks, allocations,
// MMIO reads, queue resets, or changes to the command/trust state. Fields can
// represent adjacent updates; this is explicitly not an atomic HW snapshot.
extern "C" void native_ufs_progress_text (char *out, size_t size)
{
  UfsRootDiagnostics sample = gRootDiagnostic;
  sample.published = native_ufs_blocks_published;
  sample.reads = native_ufs_block_reads;
  sample.failures = native_ufs_block_failures;
  formatUfsRootDiagnostics (out, size, sample, "cached values; not a new HW fault sample", "UFS CACHED SNAPSHOT");
}

static void rootDiagnosticFailure (const char *reason)
{
  // Kept even when the panic diagnostic is off, so the boot page can say why nothing was published.
  native_ufs_root_failure = reason;
  if (!gRootDiagnosticEnabled) return;
  gRootDiagnostic.published = native_ufs_blocks_published;
  gRootDiagnostic.reads = native_ufs_block_reads;
  gRootDiagnostic.failures = native_ufs_block_failures;
  formatUfsRootDiagnostics (gRootDiagnosticText, sizeof (gRootDiagnosticText), gRootDiagnostic, reason);
  strlcat (gRootDiagnosticText, gRootMediaText, sizeof (gRootDiagnosticText));
  panic ("%s", gRootDiagnosticText);
}

bool NativeUfsBlock::configure (const char *name, uint64_t absoluteOffset, uint64_t size)
{
#if NATIVE_UFS_OBSERVATION_ONLY
  return false;
#else
  if (!name || !ufsWindowGeometry (absoluteOffset, size)) {
    return false;
  }
  strlcpy (label, name, sizeof (label));
  absolute = absoluteOffset;
  bytes = size;
  windowLock = IOLockAlloc ();
  if (!windowLock) return false;
  bounce = static_cast<uint8_t *> (IOMalloc (kDataMax));
  if (!bounce) {
    return false;
  }
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  // Reads are served only after each 4096-byte integrity block verifies against the owner-signed
  // policy; without a matching policy the device is never published.
  return configureVerification ();
#else
  return true;
#endif
#endif
}

#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
volatile uint64_t native_ufs_verified_blocks = 0;
// Time spent hashing/verifying and reading from the UFS transport, in generic-timer ticks (diagnostic only).
volatile uint64_t native_ufs_verify_ticks = 0, native_ufs_read_ticks = 0;
#if !NATIVE_UFS_OBSERVATION_ONLY
static inline uint64_t timerTicks (void) {uint64_t v; __asm__ volatile ("isb\n\tmrs %0, cntpct_el0" : "=r" (v)); return v;}
#endif
volatile uint32_t native_ufs_integrity_failures = 0;

bool NativeUfsBlock::configureVerification ()
{
#if NATIVE_UFS_OBSERVATION_ONLY
  return false;
#else
  gRootDiagnostic.stage = "policy selection";
  gRootDiagnostic.windowBytes = bytes;
  gRootDiagnostic.policyCount = verified_root_policy_count;
  gRootDiagnostic.verify = 0xffffffff;
  // Select the one policy whose signed image size equals this window; two matches are refused.
  const uint8_t *manifest = nullptr;
  uint64_t manifestBytes = 0;
  if (!verified_root_policy_count || verified_root_policy_count > 16) {
    gRootDiagnostic.stage = "policy count invalid";
    return false;
  }
  for (uint64_t index = 0; index < verified_root_policy_count; ++index) {
    const NativeVerifiedBlockPolicy &policy = verified_root_policies[index];
    if (!policy.manifest || policy.manifestBytes < VR_HEADER_BYTES + VR_SIGNATURE_BYTES) {
      gRootDiagnostic.stage = "policy envelope invalid";
      return false;
    }
    uint64_t imageBytes = 0;
    for (unsigned i = 0; i < 8; ++i) {
      imageBytes |= static_cast<uint64_t> (policy.manifest[24 + i]) << (8 * i);
    }
    if (imageBytes != bytes) {
      continue;
    }
    if (manifest) {
      gRootDiagnostic.stage = "duplicate capacity-matching policy";
      return false;
    }
    manifest = policy.manifest;
    manifestBytes = policy.manifestBytes;
  }
  if (!manifest) {
    gRootDiagnostic.stage = "no capacity-matching policy";
    return false;
  }
  gRootDiagnostic.stage = "policy storage";
  vm_size_t tableBytes = round_page (static_cast<vm_size_t> (manifestBytes));
  if (tableBytes < manifestBytes || tableBytes > UINT64_MAX - 4096) {
    gRootDiagnostic.stage = "policy size overflow";
    return false;
  }
  verifiedStorageBytes = tableBytes + 4096;
  gRootDiagnostic.stage = "policy allocation";
  if (kmem_alloc (kernel_map, &verifiedStorage, verifiedStorageBytes,
                  static_cast<kma_flags_t> (KMA_KOBJECT | KMA_DATA), VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS) {
    return false;
  }
  memcpy (reinterpret_cast<void *> (verifiedStorage), manifest, manifestBytes);
  uint8_t *key = reinterpret_cast<uint8_t *> (verifiedStorage + tableBytes);
  memcpy (key, verified_root_key, VR_KEY_BYTES);
  gRootDiagnostic.stage = "policy read-only protection";
  if (vm_map_protect (kernel_map, verifiedStorage, verifiedStorage + verifiedStorageBytes,
                      VM_PROT_READ, TRUE) != KERN_SUCCESS) {
    return false;
  }
  gRootDiagnostic.stage = "owner signature and hash table";
  int status = vr_open (reinterpret_cast<const uint8_t *> (verifiedStorage), manifestBytes, key, 1,
                        &vr_xnu_crypto, &verified);
  gRootDiagnostic.verify = static_cast<uint32_t> (status);
  if (status != VR_OK || verified.image_bytes != bytes) {
    return false;
  }
  if (verified.block_count > SIZE_MAX - 7) {
    return false;
  }
  verifiedBitsBytes = static_cast<size_t> ((verified.block_count + 7) / 8);
  verifiedBits = static_cast<uint8_t *> (IOMallocZero (verifiedBitsBytes));
  if (!verifiedBits) {
    verifiedBitsBytes = 0;
    return false;
  }
  return true;
#endif
}

bool NativeUfsBlock::authenticatesVolume (const char *uuid, uint8_t *manifestDigest) const
{
#if NATIVE_UFS_OBSERVATION_ONLY
  return false;
#else
  if (!uuid || !online || !verifiedStorage || !verified.hashes) {
    return false;
  }
  static const char hex[] = "0123456789ABCDEF";
  char expected[37];
  unsigned at = 0;
  for (unsigned i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      expected[at++] = '-';
    }
    expected[at++] = hex[verified.volume_uuid[i] >> 4];
    expected[at++] = hex[verified.volume_uuid[i] & 15];
  }
  expected[at] = 0;
  if (strcmp (uuid, expected)) {
    return false;
  }
  if (manifestDigest) {
    // Hash only the authenticated envelope, excluding allocation padding and the key.
    const uint64_t envelope = VR_HEADER_BYTES + VR_SIGNATURE_BYTES + verified.block_count * 32;
    SHA384_CTX context;
    SHA384_Init (&context);
    SHA384_Update (&context, reinterpret_cast<const void *> (verifiedStorage), envelope);
    SHA384_Final (manifestDigest, &context);
  }
  return true;
#endif
}

bool NativeUfsBlock::signedVolumeUuid (char out[37]) const
{
#if NATIVE_UFS_OBSERVATION_ONLY
  return false;
#else
  if (!verifiedStorage || !verified.hashes) {
    return false;
  }
  static const char hex[] = "0123456789ABCDEF";
  unsigned at = 0;
  for (unsigned i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out[at++] = '-';
    }
    out[at++] = hex[verified.volume_uuid[i] >> 4];
    out[at++] = hex[verified.volume_uuid[i] & 15];
  }
  out[at] = 0;
  return true;
#endif
}

// Called from the root authorization query in NativeVirtioBlock: -1 when `provider` is not a
// UFS window, otherwise 1 if its signed volume UUID equals `uuid`, else 0.
extern "C" int native_ufs_block_authenticates (IOService *provider, const char *uuid, uint8_t *digest)
{
  NativeUfsBlock *block = OSDynamicCast (NativeUfsBlock, provider);
  if (!block) {
    return -1;
  }
  return block->authenticatesVolume (uuid, digest) ? 1 : 0;
}
#endif

bool NativeUfsBlock::start (IOService *provider)
{
#if NATIVE_UFS_OBSERVATION_ONLY
  return false;
#else
  if (!bounce || !windowLock || !IOBlockStorageDevice::start (provider)) {
    return false;
  }
  online = true;
  registerService ();
  return true;
#endif
}

IOReturn NativeUfsBlock::doAsyncReadWrite (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count,
                                           IOStorageAttributes *, IOStorageCompletion *completion)
{
#if NATIVE_UFS_OBSERVATION_ONLY
  // Synchronous refusal: no accepted request, completion or buffer access.
  return kIOReturnNotReady;
#else
  if (!buffer || !completion || !completion->action || !count || block >= bytes / 512 ||
      count > bytes / 512 - block || buffer->getLength () < count * 512) {
    return kIOReturnBadArgument;
  }
  if (buffer->getDirection () != kIODirectionIn) {
    return kIOReturnNotWritable;
  }
  if (!online) {
    return kIOReturnNotReady;
  }
  struct Operations {
    IOLock *mutex;
    IOMemoryDescriptor *buffer;
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
    const vr_view *view;
    uint8_t *verifiedBits;
    uint64_t verifiedBlockCount;
#endif
    void lock () { IOLockLock (mutex); }
    void unlock () { IOLockUnlock (mutex); }
    IOReturn read (uint64_t lba, uint32_t blocks, void *out) {
      uint64_t t0 = timerTicks ();
      IOReturn r = hostRead4k (0, lba, blocks, out);
      __atomic_fetch_add (&native_ufs_read_ticks, timerTicks () - t0, __ATOMIC_RELAXED);
      return r;
    }
    IOReturn verify (uint64_t index, const void *data, size_t length) {
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
      if (verifiedBits && index < verifiedBlockCount &&
          (verifiedBits[index >> 3] & (1u << (index & 7)))) {
        return kIOReturnSuccess;
      }
      uint64_t t0 = timerTicks ();
      int status = vr_verify_block (view, index, data, length, &vr_xnu_crypto);
      __atomic_fetch_add (&native_ufs_verify_ticks, timerTicks () - t0, __ATOMIC_RELAXED);
      if (status != VR_OK) {
        gRootDiagnostic.stage = "read block integrity";
        gRootDiagnostic.verify = static_cast<uint32_t> (status);
        __atomic_fetch_add (&native_ufs_integrity_failures, 1, __ATOMIC_RELAXED);
        return kIOReturnNotPrivileged;
      }
      if (verifiedBits && index < verifiedBlockCount) {
        verifiedBits[index >> 3] |= static_cast<uint8_t> (1u << (index & 7));
      }
      __atomic_fetch_add (&native_ufs_verified_blocks, 1, __ATOMIC_RELAXED);
#if defined(XNU_BOOT_PROGRESS) && XNU_BOOT_PROGRESS
      if (boot_progress_poll) boot_progress_poll ();
#endif
#else
      (void) index; (void) data; (void) length;
#endif
      return kIOReturnSuccess;
    }
    uint64_t copy (uint64_t offset, const void *data, uint64_t length) {
      uint64_t copied = buffer->writeBytes (offset, data, length);
      if (copied == length) __atomic_fetch_add (&native_ufs_block_reads, 1, __ATOMIC_RELAXED);
      return copied;
    }
  } operations = { windowLock, buffer
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
    , &verified, verifiedBits, verified.block_count
#endif
  };
  UfsWindowResult outcome = ufsReadWindow (operations, absolute, bytes, block, count, bounce);
  IOReturn result = outcome.status;
  uint64_t done = outcome.done;
  if (result != kIOReturnSuccess) {
    __atomic_fetch_add (&native_ufs_block_failures, 1, __ATOMIC_RELAXED);
    gRootDiagnostic.result = static_cast<uint32_t> (result);
    rootDiagnosticFailure ("root window read failed");
  }
  completion->action (completion->target, completion->parameter, result, done);
  return kIOReturnSuccess;
#endif
}

void NativeUfsBlock::free ()
{
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  if (verifiedBits) {
    IOFree (verifiedBits, verifiedBitsBytes);
    verifiedBits = nullptr;
    verifiedBitsBytes = 0;
  }
  if (verifiedStorage) {
    kmem_free (kernel_map, verifiedStorage, verifiedStorageBytes);
    verifiedStorage = 0;
  }
#endif
  if (bounce) {
    IOFree (bounce, kDataMax);
    bounce = nullptr;
  }
  if (windowLock) {
    IOLockFree (windowLock);
    windowLock = nullptr;
  }
  IOBlockStorageDevice::free ();
}

// Ordered publication of the root windows. The original owner-trust code resolves the SystemOS
// volume by UUID immediately after the root is mounted, so SystemOS must already have published its
// volume media by then; the OS window (whose volume is the root being waited for) goes last.
#if !NATIVE_UFS_OBSERVATION_ONLY
static NativeUfsBlock *gPendingDevice[4];
static unsigned gPending;
static bool gPendingAttached[4];
static char gPendingUuid[4][37];
static UfsRootPlan gPublicationPlan;
static NativeUfs *gPendingProvider;
static unsigned gStartRootClaim;

static bool mediaWithUuidExists (const char *uuid, NativeUfsBlock *window)
{
  OSDictionary *matching = IOService::serviceMatching ("IOMedia");
  OSDictionary *properties = OSDictionary::withCapacity (1);
  OSString *wanted = OSString::withCString (uuid);
  bool found = false;
  if (matching && properties && wanted && properties->setObject ("UUID", wanted) &&
      matching->setObject ("IOPropertyMatch", properties)) {
    OSIterator *iterator = IOService::getMatchingServices (matching);
    if (iterator) {
      for (unsigned matches = 0; matches < 64 && !found; ++matches) {
        IORegistryEntry *media = OSDynamicCast (IORegistryEntry, iterator->getNextObject ());
        if (!media) break;
        IORegistryIterator *parents = IORegistryIterator::iterateOver (
          media, gIOServicePlane, kIORegistryIterateRecursively | kIORegistryIterateParents);
        if (parents) {
          found = ufsMediaHasAncestor (*parents, window);
          parents->release ();
        }
      }
      iterator->release ();
    }
  }
  OSSafeReleaseNULL (wanted);
  OSSafeReleaseNULL (properties);
  OSSafeReleaseNULL (matching);
  return found;
}

static void captureMissingMedia (const char *uuid)
{
  int used = snprintf (gRootMediaText, sizeof (gRootMediaText), "Waiting for signed UUID %s\n", uuid);
  OSDictionary *matching = IOService::serviceMatching ("IOMedia");
  OSIterator *iterator = matching ? IOService::getMatchingServices (matching) : nullptr;
  unsigned count = 0;
  while (iterator && used < int (sizeof (gRootMediaText)) - 180 && count++ < 8) {
    IOService *media = OSDynamicCast (IOService, iterator->getNextObject ());
    if (!media) break;
    OSString *id = OSDynamicCast (OSString, media->getProperty ("UUID"));
    OSString *bsd = OSDynamicCast (OSString, media->getProperty (kIOBSDNameKey));
    OSNumber *size = OSDynamicCast (OSNumber, media->getProperty ("Size"));
    used += snprintf (gRootMediaText + used, sizeof (gRootMediaText) - used,
                      "media %.24s bytes=%llx uuid=%.36s\n",
                      bsd ? bsd->getCStringNoCopy () : "-", size ? size->unsigned64BitValue () : 0ULL,
                      id ? id->getCStringNoCopy () : "-");
  }
  OSSafeReleaseNULL (iterator);
  OSSafeReleaseNULL (matching);
}

// Used only for objects that were never started/published. Started objects
// retain their owner references even on a later failure; clients can have I/O.
static void discardPendingWindow (unsigned index)
{
  NativeUfsBlock *device = gPendingDevice[index];
  if (!device) return;
  if (gPendingAttached[index]) device->detach (gPendingProvider);
  gPendingAttached[index] = false;
  gPendingDevice[index] = nullptr;
  device->release ();
}

static void publishThread (void *, wait_result_t)
{
  struct Operations {
    bool start (unsigned index) {
      NativeUfsBlock *device = gPendingDevice[index];
      gRootDiagnostic.stage = "root window service start";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Start);
      gRootDiagnostic.publicationWindow = index;
      const bool isFinalOsWindow = gPublicationPlan.count >= 2 &&
                                   index == gPublicationPlan.order[gPublicationPlan.count - 1];
      if (isFinalOsWindow) {
        // SystemOS (and any intermediate verified windows) already started and published
        // signed-UUID IOMedia. Publish owner-verified store geometry right before OS
        // registers its service so IOFindBSDRoot -> native_owner_data_prepare never races
        // wait(OS), while earlier window failures never expose gStoreGeometry at all.
        publishStoreGeometry (gPendingStoreGeometry);
      }
      if (!device->start (gPendingProvider)) {
        if (isFinalOsWindow) revokeStoreGeometry ();
        return false;
      }
      native_ufs_blocks_published = native_ufs_blocks_published + 1;
      IOLog ("NativeUfs: published %s\n", device->windowLabel ());
      return true;
    }
    bool wait (unsigned index) {
      NativeUfsBlock *device = gPendingDevice[index];
      const char *uuid = gPendingUuid[index];
      gRootDiagnostic.stage = "media publication";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Media);
      gRootDiagnostic.publicationWindow = index;
      bool ready = false;
      // Diagnostic mode affects reporting only, never the dependency gate.
      for (unsigned tick = 0; tick <= 300; ++tick) {
        ready = mediaWithUuidExists (uuid, device);
        if (ready || tick == 300) break;
        IOSleep (100);
      }
      IOLog ("NativeUfs: %s volume %s %s\n", device->windowLabel (), uuid, ready ? "ready" : "not ready");
      if (!ready) captureMissingMedia (uuid);
      return ready;
    }
    void discard (unsigned index) { discardPendingWindow (index); }
  } operations;
  UfsRootPublicationResult result = ufsPublishRootWindows (operations, gPublicationPlan);
  if (result.phase != UfsRootPhase::Complete) {
    revokeStoreGeometry ();
    gPendingStoreGeometry = {};
    gRootDiagnostic.result = result.phase == UfsRootPhase::Start ? kIOReturnIOError : kIOReturnTimeout;
    const char *reason = result.phase == UfsRootPhase::Start ? "root window service start failed" :
      (!strcmp (gPendingDevice[result.index]->windowLabel (), "SystemOS") ?
       "SystemOS signed volume not found" : "signed root window volume not found");
    IOLog ("NativeUfs: root publisher stopped at window %u; published=%u\n", result.index, result.published);
    // Start failures have already released their unpublished object; do not
    // dereference it here. The media-failure object is deliberately retained.
    rootDiagnosticFailure (reason);
  }
  gPendingProvider->release ();  // Balanced with successful thread dispatch.
}

// Memory snapshot (native-ufs-probe=13): root mode as usual, then, after a delay, the kernel's own
// page counters on the panic screen. Observation only.
extern "C" {
extern unsigned int vm_page_free_count, vm_page_active_count, vm_page_inactive_count,
  vm_page_wire_count, vm_page_speculative_count, vm_page_purgeable_count;
extern uint32_t vm_page_pages;
extern unsigned int memorystatus_available_pages;
extern int nprocs;
}

static void statsThread (void *argument, wait_result_t)
{
  unsigned delay = static_cast<unsigned> (reinterpret_cast<uintptr_t> (argument));
  IOSleep (delay * 1000);
  panic ("NATIVE_UFS memory snapshot after %u s\n"
         "pages total=%u free=%u active=%u inactive=%u wired=%u spec=%u purgeable=%u\n"
         "available=%u max_mem=%llx procs=%d blocks=%llu\n",
         delay, vm_page_pages, vm_page_free_count, vm_page_active_count, vm_page_inactive_count,
         vm_page_wire_count, vm_page_speculative_count, vm_page_purgeable_count,
         memorystatus_available_pages, max_mem, nprocs, native_ufs_block_reads);
}

// Storage discovery report (native-ufs-probe=12): a separate thread waits for the original
// IOStorageFamily to publish IOMedia for the root windows, then shows what exists on the screen.
// It must not run inside the matching thread that is starting NativeUfs.
static char gMediaReport[3000];

static void mediaReportThread (void *, wait_result_t)
{
  unsigned count = 0;
  for (unsigned tick = 0; tick < 200; tick++) {      // up to 20 s
    OSDictionary *matching = IOService::serviceMatching ("IOMedia");
    OSIterator *iterator = matching ? IOService::getMatchingServices (matching) : nullptr;
    count = 0;
    if (iterator) {
      while (iterator->getNextObject ()) {
        count++;
      }
      iterator->release ();
    }
    if (matching) {
      matching->release ();
    }
    if (count >= 4) {
      break;
    }
    IOSleep (100);
  }
  IOSleep (500);
  int used = snprintf (gMediaReport, sizeof (gMediaReport),
                       "NATIVE_UFS media report: published=%u reads=%llu failures=%llu media=%u\n",
                       native_ufs_blocks_published, native_ufs_block_reads, native_ufs_block_failures, count);
  OSDictionary *matching = IOService::serviceMatching ("IOMedia");
  OSIterator *iterator = matching ? IOService::getMatchingServices (matching) : nullptr;
  while (iterator && used < int (sizeof (gMediaReport)) - 200) {
    IOService *media = OSDynamicCast (IOService, iterator->getNextObject ());
    if (!media) {
      break;
    }
    OSString *uuid = OSDynamicCast (OSString, media->getProperty ("UUID"));
    OSString *bsd = OSDynamicCast (OSString, media->getProperty (kIOBSDNameKey));
    OSString *content = OSDynamicCast (OSString, media->getProperty ("Content"));
    OSNumber *size = OSDynamicCast (OSNumber, media->getProperty ("Size"));
    used += snprintf (gMediaReport + used, sizeof (gMediaReport) - used, "%s %s size=%llx uuid=%s\n",
                      bsd ? bsd->getCStringNoCopy () : "-", content ? content->getCStringNoCopy () : "-",
                      size ? size->unsigned64BitValue () : 0ULL, uuid ? uuid->getCStringNoCopy () : "-");
  }
  if (iterator) {
    iterator->release ();
  }
  if (matching) {
    matching->release ();
  }
  panic ("%s", gMediaReport);
}
#endif

bool NativeUfs::start (IOService *provider)
{
#if NATIVE_UFS_WARM_CAPACITY_DIAGNOSTIC
  return enumaWarmCapacityStart (provider);
#endif
  const UfsPlatform::Request request = ufsRequest ();
#if NATIVE_UFS_ENUMA_READ_DIAGNOSTIC
  if (request.valid && request.mode == UfsPlatform::Mode::EnumaRead) {
    if (!OSDynamicCast (IOPlatformExpertDevice, provider)) return false;
    return enumaReadStart (provider);
  }
#endif
#if NATIVE_UFS_OBSERVATION_ONLY
  if (!request.valid || request.mode != UfsPlatform::Mode::ObserveReuse) { return false; }
#endif
  if (!request.valid) {
    native_ufs_root_failure = request.reason;
    return false;
  }
#if NATIVE_UFS_REUSE_DIAGNOSTIC == 1
  if (request.mode == UfsPlatform::Mode::ObserveReuse) {
    if (!OSDynamicCast (IOPlatformExpertDevice, provider)) { return false; }
    const UfsPlatform::Resources diagnostic = ufsPlatformResources (provider);
    if (!diagnostic.recognized || !diagnostic.diagnosticSupported) { return false; }
#if NATIVE_UFS_VERSION_DIAGNOSTIC
    ufsVersionDiagnostic (diagnostic);
#else
    ufsReuseDiagnostic (diagnostic);
#endif
  }
#endif
#if NATIVE_UFS_OBSERVATION_ONLY
  return false;
#else
  unsigned probe = 0, rootMode = 0;
  PE_parse_boot_argn ("native-ufs-probe", &probe, sizeof (probe));
  PE_parse_boot_argn ("native-ufs-root", &rootMode, sizeof (rootMode));
  native_ufs_probe_requested = probe != 0;
  // Default: match for observability only, never touch the controller. Hardware work runs once,
  // from the root-device personality; the ufshc nub match stays observation-only.
  if ((!probe && !rootMode) || !OSDynamicCast (IOPlatformExpertDevice, provider)) {
    return false;
  }
  // Re-evaluate at start as well: neither root personality nor direct start
  // may reach even read-only MMIO diagnostics on an unsupported platform.
  const UfsPlatform::Resources resources = ufsPlatformResources (provider);
  if (!resources.recognized || !resources.takeoverSupported) {
    native_ufs_root_failure = "platform resources absent, conflicting or execution unsupported";
    return false;
  }
  if (resources.policy == UfsPlatform::Policy::Sm8250Warm &&
      (probe != 0 ? (probe < 10 || probe > 14) : rootMode != 1)) {
    native_ufs_root_failure = probe != 0 ? "probe mode unsupported under Sm8250Warm"
                                         : "root mode unsupported under Sm8250Warm";
    return false;
  }
  gActiveRootProvider = provider;
  gActivePolicy = resources.policy;
  unsigned diagnostic = 0;
  PE_parse_boot_argn ("native-ufs-diagnostics", &diagnostic, sizeof (diagnostic));
  gRootDiagnosticEnabled = diagnostic == 1;
#if NATIVE_UFS_ENABLE_SM8550_LEGACY
  if (probe == 2) {
    inspect ();
  }
  if (probe == 8) {
    inspectContextBanks ();
  }
  if (probe == 7) {
    inspectSmmu ();
  }
  if (probe == 6) {
    dumpFirmwareList ();
  }
  if ((probe >= 3 && probe <= 5) || probe == 9) {
    adoptAndRead (probe);
  }
#endif
  if (probe == 10) {
    // Read-only check before anything is flashed: LUN 0 GPT -> "userdata" -> its first block.
    const char *why = "";
    if (!hostBringUp (&why)) {
      IOLog ("NATIVE_UFS root check: bring-up failed: %s\n"
             "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
             "old_utrl=0x%llx old_utmrl=0x%llx excl=%u\n",
             why,
             static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
             static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
             static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
             static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
             gWarmDmaDiag.status,
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
             gWarmDmaDiag.excludedCount);
      panic ("NATIVE_UFS root check: bring-up failed: %s\n"
             "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
             "old_utrl=0x%llx old_utmrl=0x%llx excl=%u",
             why,
             static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
             static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
             static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
             static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
             gWarmDmaDiag.status,
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
             gWarmDmaDiag.excludedCount);
    }
    RootLayout *layout = static_cast<RootLayout *> (IOMalloc (sizeof (RootLayout)));
    if (!layout || !findRootLayout (layout, &why)) {
      const char *reason = layout ? why : "root layout allocation failed";
      IOLog ("NATIVE_UFS root check: %s\n"
             "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
             "old_utrl=0x%llx old_utmrl=0x%llx excl=%u\n",
             reason,
             static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
             static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
             static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
             static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
             gWarmDmaDiag.status,
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
             gWarmDmaDiag.excludedCount);
      panic ("NATIVE_UFS root check: %s\n"
             "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
             "old_utrl=0x%llx old_utmrl=0x%llx excl=%u",
             reason,
             static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
             static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
             static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
             static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
             gWarmDmaDiag.status,
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
             gWarmDmaDiag.excludedCount);
    }
    IOLog ("NATIVE_UFS root check\n"
           "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
           "old_utrl=0x%llx old_utmrl=0x%llx excl=%u\n"
           "userdata first=%llx last=%llx\n"
           "block0 magic %08x %08x ext4magic=%04x ext4blocks=%u\n"
           "manifest status=%u windows=%u\n",
           static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
           static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
           static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
           static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
           gWarmDmaDiag.status,
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
           gWarmDmaDiag.excludedCount,
           layout->userdataFirst, layout->userdataLast, layout->magic0, layout->magic1,
           layout->ext4Magic, layout->ext4Blocks, layout->manifestStatus, layout->windows);
    panic ("NATIVE_UFS root check\n"
           "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
           "old_utrl=0x%llx old_utmrl=0x%llx excl=%u\n"
           "userdata first=%llx last=%llx\n"
           "block0 magic %08x %08x ext4magic=%04x ext4blocks=%u\n"
           "manifest status=%u windows=%u",
           static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
           static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
           static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
           static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
           gWarmDmaDiag.status,
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
           gWarmDmaDiag.excludedCount,
           layout->userdataFirst, layout->userdataLast, layout->magic0, layout->magic1,
           layout->ext4Magic, layout->ext4Blocks, layout->manifestStatus, layout->windows);
  }
  if (probe == 11) {
    // After the root image is flashed: manifest, then each window's own GPT (sector 1 of the
    // attached dmg disk image carries "EFI PART"). Read-only.
    const char *why = "";
    if (!hostBringUp (&why)) {
      IOLog ("NATIVE_UFS root windows: bring-up failed: %s\n"
             "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
             "old_utrl=0x%llx old_utmrl=0x%llx excl=%u\n",
             why,
             static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
             static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
             static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
             static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
             gWarmDmaDiag.status,
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
             gWarmDmaDiag.excludedCount);
      panic ("NATIVE_UFS root windows: bring-up failed: %s\n"
             "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
             "old_utrl=0x%llx old_utmrl=0x%llx excl=%u",
             why,
             static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
             static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
             static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
             static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
             gWarmDmaDiag.status,
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
             gWarmDmaDiag.excludedCount);
    }
    RootLayout *layout = static_cast<RootLayout *> (IOMalloc (sizeof (RootLayout)));
    if (!layout || !findRootLayout (layout, &why)) {
      const char *reason = layout ? why : "root layout allocation failed";
      IOLog ("NATIVE_UFS root windows: %s\n"
             "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
             "old_utrl=0x%llx old_utmrl=0x%llx excl=%u\n",
             reason,
             static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
             static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
             static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
             static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
             gWarmDmaDiag.status,
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
             gWarmDmaDiag.excludedCount);
      panic ("NATIVE_UFS root windows: %s\n"
             "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
             "old_utrl=0x%llx old_utmrl=0x%llx excl=%u",
             reason,
             static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
             static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
             static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
             static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
             static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
             gWarmDmaDiag.status,
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
             static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
             gWarmDmaDiag.excludedCount);
    }
    uint32_t sig[4][2] = {};
    uint32_t seen[4] = {};
    for (uint32_t index = 0; index < layout->windows && index < 4; index++) {
      uint64_t absolute = layout->userdataFirst * 4096ULL + layout->window[index].offset;
      if (hostRead4k (0, absolute / 4096, 1, gScratch) == kIOReturnSuccess) {
        seen[index] = 1;
        sig[index][0] = le32 (gScratch + 512);
        sig[index][1] = le32 (gScratch + 516);
      }
    }
    IOLog ("NATIVE_UFS root windows\n"
           "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
           "old_utrl=0x%llx old_utmrl=0x%llx excl=%u\n",
           static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
           static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
           static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
           static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
           gWarmDmaDiag.status,
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
           gWarmDmaDiag.excludedCount);
    panic ("NATIVE_UFS root windows\n"
           "dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s\n"
           "old_utrl=0x%llx old_utmrl=0x%llx excl=%u\n"
           "userdata first=%llx last=%llx manifest status=%u windows=%u\n"
           "w0 %s off=%llx size=%llx gpt=%08x %08x read=%u\n"
           "w1 %s off=%llx size=%llx gpt=%08x %08x read=%u\n"
           "w0 sha %08x %08x %08x %08x\n"
           "w1 sha %08x %08x %08x %08x",
           static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
           static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
           static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
           static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
           gWarmDmaDiag.status,
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
           gWarmDmaDiag.excludedCount,
           layout->userdataFirst, layout->userdataLast, layout->manifestStatus, layout->windows,
           layout->window[0].name, layout->window[0].offset, layout->window[0].size, sig[0][0], sig[0][1], seen[0],
           layout->window[1].name, layout->window[1].offset, layout->window[1].size, sig[1][0], sig[1][1], seen[1],
           be32w (layout->window[0].sha256), be32w (layout->window[0].sha256 + 4), be32w (layout->window[0].sha256 + 8), be32w (layout->window[0].sha256 + 12),
           be32w (layout->window[1].sha256), be32w (layout->window[1].sha256 + 4), be32w (layout->window[1].sha256 + 8), be32w (layout->window[1].sha256 + 12));
  }
  if (probe == 14) {
    // Immediate memory snapshot at root-device start, before the userspace that triggers jetsam.
    panic ("NATIVE_UFS early memory snapshot\n"
           "pages total=%u free=%u active=%u inactive=%u wired=%u spec=%u purgeable=%u\n"
           "available=%u max_mem=%llx procs=%d",
           vm_page_pages, vm_page_free_count, vm_page_active_count, vm_page_inactive_count,
           vm_page_wire_count, vm_page_speculative_count, vm_page_purgeable_count,
           memorystatus_available_pages, max_mem, nprocs);
  }
  if (probe == 13) {
    unsigned delay = 12;
    PE_parse_boot_argn ("native-ufs-stats-delay", &delay, sizeof (delay));
    if (!startRoot (provider)) {
      panic ("NATIVE_UFS memory snapshot: root start failed");
    }
    thread_t thread = nullptr;
    if (kernel_thread_start (statsThread, reinterpret_cast<void *> (static_cast<uintptr_t> (delay)), &thread) != KERN_SUCCESS) {
      panic ("NATIVE_UFS memory snapshot: cannot start the thread");
    }
    thread_deallocate (thread);
    return true;
  }
  if (probe == 12) {
    bool published = startRoot (provider);
    if (!published) {
      panic ("NATIVE_UFS media report: root start failed (blocks=%u)", native_ufs_blocks_published);
    }
    thread_t thread = nullptr;
    if (kernel_thread_start (mediaReportThread, nullptr, &thread) != KERN_SUCCESS) {
      panic ("NATIVE_UFS media report: cannot start the report thread");
    }
    thread_deallocate (thread);
    return true;
  }
  if (rootMode && !probe) {
    return startRoot (provider);
  }
  return false;
#endif
}

// Boot the root image's windows as block devices. Soft-fails (logs, publishes nothing).
bool NativeUfs::startRoot (IOService *provider)
{
#if NATIVE_UFS_OBSERVATION_ONLY
  return false;
#else
  if (__atomic_exchange_n (&gStartRootClaim, 1U, __ATOMIC_ACQ_REL)) {
    IOLog ("NativeUfs: refusing duplicate startRoot invocation\n");
    rootDiagnosticFailure ("root start already attempted");
    return false;
  }
  revokeStoreGeometry ();
  gPendingStoreGeometry = {};
  const char *why = "";
  native_ufs_root_step = 1;
  if (!hostBringUp (&why)) {
    IOLog ("NativeUfs: root bring-up failed: %s (dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s old_utrl=0x%llx old_utmrl=0x%llx excl=%u)\n",
           why,
           static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
           static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
           static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
           static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
           static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
           gWarmDmaDiag.status,
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
           static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
           gWarmDmaDiag.excludedCount);
    rootDiagnosticFailure (why);
    return false;
  }
  IOLog ("NativeUfs: warm bring-up ready (dma=0x%llx len=0x%llx contig=0x%llx owned=0x%llx+0x%llx usable=0x%llx check=%s old_utrl=0x%llx old_utmrl=0x%llx excl=%u)\n",
         static_cast<unsigned long long> (gWarmDmaDiag.dmaPhys),
         static_cast<unsigned long long> (gWarmDmaDiag.dmaBytes),
         static_cast<unsigned long long> (gWarmDmaDiag.contiguous),
         static_cast<unsigned long long> (gWarmDmaDiag.ownedBase),
         static_cast<unsigned long long> (gWarmDmaDiag.ownedSize),
         static_cast<unsigned long long> (gWarmDmaDiag.usableBase),
         gWarmDmaDiag.status,
         static_cast<unsigned long long> (gWarmDmaDiag.oldUtrl),
         static_cast<unsigned long long> (gWarmDmaDiag.oldUtmrl),
         gWarmDmaDiag.excludedCount);
  native_ufs_root_step = 2;
  RootLayout *layout = static_cast<RootLayout *> (IOMalloc (sizeof (RootLayout)));
  if (!layout || !findRootLayout (layout, &why)) {
    const char *reason = layout ? why : "root layout allocation failed";
    IOLog ("NativeUfs: root layout failed: %s\n", reason);
    if (layout) IOFree (layout, sizeof (RootLayout));
    rootDiagnosticFailure (reason);
    return false;
  }
  enumaStoreGeometryCapture (*layout);
  native_ufs_root_step = 3;
  if (layout->manifestStatus != 0) {
    IOLog ("NativeUfs: no valid root manifest in userdata first=0x%llx last=0x%llx (status %u, magic %08x %08x)\n",
           static_cast<unsigned long long> (layout->userdataFirst),
           static_cast<unsigned long long> (layout->userdataLast),
           layout->manifestStatus, layout->magic0, layout->magic1);
    IOFree (layout, sizeof (RootLayout));
    rootDiagnosticFailure ("root manifest rejected");
    return false;
  }
  const char *names[4] = {};
  for (unsigned i = 0; i < layout->windows; ++i) names[i] = layout->window[i].name;
  if (!ufsBuildRootPlan (names, layout->windows, gPublicationPlan)) {
    IOLog ("NativeUfs: root windows require distinct OS and SystemOS (windows=%u)\n", layout->windows);
    IOFree (layout, sizeof (RootLayout));
    rootDiagnosticFailure ("root windows require distinct OS and SystemOS");
    return false;
  }
  if (!IOService::start (provider)) {
    gPublicationPlan = {};
    IOLog ("NativeUfs: root IOService start failed\n");
    IOFree (layout, sizeof (RootLayout));
    rootDiagnosticFailure ("root IOService start failed");
    return false;
  }
  // Prepare all windows or publish none. Diagnostics never decide policy.
  gPending = 0;
  gPendingProvider = this;
  struct Operations {
    NativeUfs *owner;
    RootLayout *layout;
    bool prepare (unsigned index) {
      gRootDiagnostic.stage = "root window allocation/configuration";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Prepare);
      gRootDiagnostic.publicationWindow = index;
      gRootDiagnostic.windowBytes = layout->window[index].size;
      NativeUfsBlock *device = OSTypeAlloc (NativeUfsBlock);
      gPendingDevice[index] = device;
      gPendingAttached[index] = false;
      gPendingUuid[index][0] = 0;
      uint64_t absolute = layout->userdataFirst * 4096ULL + layout->window[index].offset;
      if (!device || !device->init (static_cast<OSDictionary *> (nullptr)) ||
          !device->configure (layout->window[index].name, absolute, layout->window[index].size)) return false;
      gRootDiagnostic.stage = "root window attachment";
      if (!device->attach (owner)) return false;
      gPendingAttached[index] = true;
      ++gPending;
      gRootDiagnostic.prepared = gPending;
      return true;
    }
    bool validate () {
      gRootDiagnostic.stage = "signed window identities";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Identity);
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
      for (unsigned i = 0; i < gPending; ++i) {
        gRootDiagnostic.publicationWindow = i;
        if (!gPendingDevice[i]->signedVolumeUuid (gPendingUuid[i])) return false;
        for (unsigned j = 0; j < i; ++j) if (!strcmp (gPendingUuid[i], gPendingUuid[j])) return false;
      }
      // Pending geometry is never bound (storeBound=false): no owner-authenticated statement
      // of the write-addressing geometry exists in this chain, so mode-2 store open stays
      // fail-closed ("store geometry not owner-bound") until a real binding is added.
      gPendingStoreGeometry = {
        true, true, false,
        layout->userdataFirst, layout->userdataLast, layout->imageBytes, layout->gptEntriesLba,
        layout->gptHeaderCrc, layout->gptEntriesCrc, layout->gptEntryCount
      };
      return true;
#else
      return false; // Root publication requires owner verification in every build.
#endif
    }
    bool schedule () {
      gRootDiagnostic.stage = "root publisher thread";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Schedule);
      gRootDiagnostic.publicationWindow = 0xffffffff;
      thread_t thread = nullptr;
      owner->retain ();
      if (kernel_thread_start (publishThread, nullptr, &thread) != KERN_SUCCESS) {
        owner->release ();
        return false;
      }
      thread_deallocate (thread);
      return true;
    }
    void discard (unsigned index) { discardPendingWindow (index); }
  } operations = { this, layout };
  UfsRootPublicationResult result = ufsPrepareRootWindows (operations, layout->windows);
  IOFree (layout, sizeof (RootLayout));
  if (result.phase != UfsRootPhase::Complete) {
    revokeStoreGeometry ();
    gPendingStoreGeometry = {};
    gPublicationPlan = {};
    gPending = 0;
    gPendingProvider = nullptr;
    gRootDiagnostic.result = result.phase == UfsRootPhase::Identity ? kIOReturnNotPrivileged :
      result.phase == UfsRootPhase::Schedule ? kIOReturnNoResources : kIOReturnError;
    IOLog ("NativeUfs: root preparation failed phase=%u window=%u stage=%s verify=0x%x policies=%llu; nothing published\n",
           static_cast<unsigned> (result.phase), result.index, gRootDiagnostic.stage,
           gRootDiagnostic.verify, static_cast<unsigned long long> (gRootDiagnostic.policyCount));
    IOService::stop (provider);
    rootDiagnosticFailure (result.phase == UfsRootPhase::Schedule ? "root publisher thread creation failed" :
                          result.phase == UfsRootPhase::Identity ? "signed window identities rejected" :
                          "root window preparation failed");
    return false;
  }
  return true;
#endif
}

void NativeUfs::stop (IOService *provider)
{
  fCmdDesc.reset ();
  fMap.reset ();
  IOService::stop (provider);
}
