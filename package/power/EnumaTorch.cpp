// SPDX-License-Identifier: BSD-2-Clause-Patent
// enuma flashlight: the PM8150L flash LED module (SID 5, peripheral 0xd300) in torch mode.
// Adapted from shinyquagsire23-UniXNU-pdx203/package/Pdx203Torch.cpp (BSD-2-Clause-Patent).
//
// Channels 0 and 1 drive the rear LEDs (channel 2 unused per enuma DTS). Register map and
// torch sequence follow mainline Linux drivers/leds/flash/leds-qcom-flash.c (mvflash_3ch_regs).
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSMetaClass.h>
#include <stdint.h>

extern "C" int enuma_spmi_read(uint32_t ppid, uint8_t addr, uint8_t *val);
extern "C" int enuma_spmi_write(uint32_t ppid, uint8_t addr, uint8_t val);
extern "C" int enuma_spmi_writable(uint32_t ppid);

// [0] state (0 never set, 1 off, 2 on; -1 failure), [1] level asked (0..1000),
// [2] mA per channel, [3] sets, [4] failures, [5] last rc, [6] TYPE, [7] SUBTYPE,
// [8] STATUS1..3 packed at last probe/change, [9] write APID
extern "C" {
volatile int32_t enuma_torch_stats[10] = {};
}

namespace {

constexpr uint32_t kPpid = 0x5d3u;          // SID 5, 0xd300 (PM8150L 3-ch flash)
enum : uint8_t {
    kType       = 0x04u,
    kSubtype    = 0x05u,
    kStatus1    = 0x08u,
    kStatus2    = 0x09u,
    kStatus3    = 0x0au,
    kChanTimer  = 0x40u,
    kItarget    = 0x43u,
    kModuleEn   = 0x46u,
    kIres       = 0x47u,
    kChanStrobe = 0x49u,
    kChanEn     = 0x4cu,
};
constexpr uint8_t kTypeFlash         = 0x18u;
constexpr uint8_t kSubtype3ch        = 0x04u;
constexpr unsigned kChannels         = 2u;   // channels 0 & 1; channel 2 unused per enuma DTS
constexpr uint8_t kChanMask          = 0x03u;
constexpr unsigned kMaxMaPerChannel  = 160u; // safe capped torch current (level 1000)
constexpr uint8_t kStrobeSwLevelHigh = 0x01u;
constexpr uint8_t kIres5mA           = 0x03u;

IOLock *volatile gLock = nullptr;
bool gChecked = false;

void lockTorch()
{
    if (!gLock) {
        IOLock *lock = IOLockAlloc();
        if (!OSCompareAndSwapPtr(nullptr, lock, reinterpret_cast<void *volatile *>(&gLock)))
            IOLockFree(lock);
    }
    IOLockLock(gLock);
}

int rmw(uint8_t addr, uint8_t mask, uint8_t value)
{
    uint8_t old = 0u;
    int rc = enuma_spmi_read(kPpid, addr, &old);
    if (!rc)
        rc = enuma_spmi_write(kPpid, addr, static_cast<uint8_t>((old & ~mask) | (value & mask)));
    return rc;
}

uint32_t readStatusPacked(uint8_t *s1, uint8_t *s2, uint8_t *s3)
{
    uint8_t b1 = 0u, b2 = 0u, b3 = 0u;
    enuma_spmi_read(kPpid, kStatus1, &b1);
    enuma_spmi_read(kPpid, kStatus2, &b2);
    enuma_spmi_read(kPpid, kStatus3, &b3);
    if (s1) *s1 = b1;
    if (s2) *s2 = b2;
    if (s3) *s3 = b3;
    return static_cast<uint32_t>(b1) |
           (static_cast<uint32_t>(b2) << 8) |
           (static_cast<uint32_t>(b3) << 16);
}

// Read-only hardware identity & write-ownership check (no LED writes).
int probeHardware(bool log_identity)
{
    uint8_t type = 0u, subtype = 0u;
    int rc = 0;
    for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
        type = 0u;
        subtype = 0u;
        rc = enuma_spmi_read(kPpid, kType, &type);
        if (!rc)
            rc = enuma_spmi_read(kPpid, kSubtype, &subtype);
        if (!rc && type == kTypeFlash && subtype == kSubtype3ch)
            break;
        if (attempt + 1u < 3u)
            IODelay(50);
    }
    enuma_torch_stats[6] = type;
    enuma_torch_stats[7] = subtype;
    const int apid = enuma_spmi_writable(kPpid);
    enuma_torch_stats[9] = apid;
    if (rc)
        return rc;
    if (log_identity)
        printf("ENUMA TORCH flash module type %02x subtype %02x write apid %d\n", type, subtype, apid);
    if (type != kTypeFlash || subtype != kSubtype3ch)
        return -10;
    if (apid < 0)
        return (apid == -2) ? -1 : -3;
    return 0;
}

int apply(unsigned ma)
{
    int rc = 0;
    for (unsigned ch = 0u; ch < kChannels && !rc; ++ch)
        rc = rmw(static_cast<uint8_t>(kChanStrobe + ch), 0x07u, kStrobeSwLevelHigh);
    if (!rc)
        rc = rmw(kChanEn, kChanMask, 0u);
    if (!rc)
        rc = rmw(kModuleEn, 0x80u, 0u);
    if (rc || !ma)
        return rc;

    const uint8_t itarget = static_cast<uint8_t>(ma / 5u - 1u);
    for (unsigned ch = 0u; ch < kChannels && !rc; ++ch)
        rc = rmw(static_cast<uint8_t>(kItarget + ch), 0x7fu, itarget);
    if (!rc)
        rc = rmw(kIres, 0x0fu, static_cast<uint8_t>(kIres5mA | (kIres5mA << 2)));
    for (unsigned ch = 0u; ch < kChannels && !rc; ++ch)
        rc = enuma_spmi_write(kPpid, static_cast<uint8_t>(kChanTimer + ch), 0u);
    if (!rc)
        rc = rmw(kModuleEn, 0x80u, 0x80u);
    if (!rc)
        rc = rmw(kChanEn, kChanMask, kChanMask);
    return rc;
}

}  // namespace

// Read TYPE/SUBTYPE/STATUS1..3 and write APID without touching LED enable registers.
extern "C" int enuma_torch_probe_only(void)
{
    lockTorch();
    const int rc = probeHardware(false);
    if (enuma_torch_stats[6] != 0 || rc == 0 || rc == -3 || rc == -10)
        enuma_torch_stats[8] = static_cast<int32_t>(readStatusPacked(nullptr, nullptr, nullptr));
    enuma_torch_stats[5] = rc;
    IOLockUnlock(gLock);
    return rc;
}

// level 0 (off) .. 1000 (full); returns 0, an SPMI result, -1 before SPMI is mapped,
// -3 when EE0 cannot write 0x5d3, or -10 on unexpected peripheral TYPE/SUBTYPE.
extern "C" int enuma_torch_set(int level)
{
    if (level < 0)
        level = 0;
    if (level > 1000)
        level = 1000;

    lockTorch();
    int rc = 0;
    if (!gChecked) {
        rc = probeHardware(true);
        if (!rc)
            gChecked = true;
    }

    unsigned ma = 0u;
    if (!rc) {
        ma = level ? (static_cast<unsigned>(level) * kMaxMaPerChannel / 1000u) : 0u;
        if (level && ma < 10u)
            ma = 10u;
        ma -= ma % 5u;
        rc = apply(ma);
    }

    uint8_t s1 = 0u, s2 = 0u, s3 = 0u;
    uint32_t sts = 0u;
    if (gChecked)
        sts = readStatusPacked(&s1, &s2, &s3);

    enuma_torch_stats[1] = level;
    enuma_torch_stats[2] = static_cast<int32_t>(ma);
    enuma_torch_stats[3] = enuma_torch_stats[3] + 1;
    enuma_torch_stats[5] = rc;
    enuma_torch_stats[8] = static_cast<int32_t>(sts);
    if (rc) {
        enuma_torch_stats[4] = enuma_torch_stats[4] + 1;
        enuma_torch_stats[0] = -1;
    } else {
        enuma_torch_stats[0] = ma ? 2 : 1;
    }
    IOLockUnlock(gLock);

    printf("ENUMA TORCH level %d -> %u mA x %u rc %d status %02x %02x %02x\n",
           level, ma, kChannels, rc, s1, s2, s3);
    return rc;
}

class EnumaTorchService : public IOService {
    OSDeclareDefaultStructors(EnumaTorchService)

public:
    virtual bool start(IOService *provider) override;
    virtual IOReturn newUserClient(task_t owningTask,
                                   void *securityID,
                                   UInt32 type,
                                   OSDictionary *properties,
                                   IOUserClient **handler) override;
};

class EnumaTorchUserClient : public IOUserClient {
    OSDeclareDefaultStructors(EnumaTorchUserClient)

private:
    EnumaTorchService *m_owner = nullptr;

public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual IOReturn clientClose() override;
    virtual IOReturn externalMethod(uint32_t selector,
                                    IOExternalMethodArguments *arguments,
                                    IOExternalMethodDispatch *dispatch = nullptr,
                                    OSObject *target = nullptr,
                                    void *reference = nullptr) override;
};

OSDefineMetaClassAndStructors(EnumaTorchService, IOService)
OSDefineMetaClassAndStructors(EnumaTorchUserClient, IOUserClient)

bool EnumaTorchService::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;
    setProperty("NativeSandboxGrantProcess", "SpringBoard");
    registerService();
    return true;
}

IOReturn EnumaTorchService::newUserClient(task_t owningTask,
                                          void *securityID,
                                          UInt32 type,
                                          OSDictionary *properties,
                                          IOUserClient **handler)
{
    (void)owningTask;
    (void)securityID;
    (void)type;
    (void)properties;
    if (!handler)
        return kIOReturnBadArgument;
    EnumaTorchUserClient *client = new EnumaTorchUserClient;
    if (!client)
        return kIOReturnNoMemory;
    if (!client->initWithTask(owningTask, securityID, type, properties)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }
    *handler = client;
    return kIOReturnSuccess;
}

bool EnumaTorchUserClient::start(IOService *provider)
{
    if (!IOUserClient::start(provider))
        return false;
    m_owner = OSDynamicCast(EnumaTorchService, provider);
    return m_owner != nullptr;
}

void EnumaTorchUserClient::stop(IOService *provider)
{
    m_owner = nullptr;
    IOUserClient::stop(provider);
}

IOReturn EnumaTorchUserClient::clientClose()
{
    if (!isInactive())
        terminate();
    return kIOReturnSuccess;
}

IOReturn EnumaTorchUserClient::externalMethod(uint32_t selector,
                                              IOExternalMethodArguments *arguments,
                                              IOExternalMethodDispatch *dispatch,
                                              OSObject *target,
                                              void *reference)
{
    (void)dispatch;
    (void)target;
    (void)reference;
    if (!m_owner)
        return kIOReturnNotAttached;
    if (selector != 0u || !arguments || !arguments->scalarInput || arguments->scalarInputCount < 1u)
        return kIOReturnBadArgument;
    uint64_t pct = arguments->scalarInput[0];
    if (pct > 100u)
        pct = 100u;
    const int rc = enuma_torch_set(static_cast<int>(pct * 10u));
    return (rc == 0) ? kIOReturnSuccess : kIOReturnIOError;
}

static EnumaTorchService *gTorchService = nullptr;

extern "C" void enuma_torch_service_start(IOService *provider)
{
    if (gTorchService || !provider)
        return;
    EnumaTorchService *svc = new EnumaTorchService;
    if (!svc)
        return;
    if (!svc->init()) {
        svc->release();
        return;
    }
    if (!svc->attach(provider)) {
        svc->release();
        return;
    }
    if (!svc->start(provider)) {
        svc->detach(provider);
        svc->release();
        return;
    }
    gTorchService = svc;
    printf("ENUMA TORCH IOService registered (NativeSandboxGrantProcess=SpringBoard)\n");
}
