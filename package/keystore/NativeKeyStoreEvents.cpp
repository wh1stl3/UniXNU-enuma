// SPDX-License-Identifier: BSD-2-Clause-Patent
// AppleKeyStore with EnumaPasscodeCore integration for enuma (iPadOS 17.7.11 21H461).
// Adapted from UniXNU/drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp (read-only upstream).
//
// Preserves 100% of existing deviceKey()/wrapKey()/unwrapKey()/bagUuid() Keychain semantics
// while wiring EnumaPasscodeCore (soft keybag state machine, 60s backoff cap, sls=7 BioUnlocked,
// non-destructive enuma-aks-bypass=1 and enuma-passcode-reset=1 escape switches).
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include "EnumaPasscodeCore.h"
#include "EnumaMiniAcmCore.h"
#include "EnumaFaceIdCore.h"

extern "C" void native_keyevents_open_refused(void);
extern "C" bool native_aks_state_enabled(void);
extern "C" bool native_aks_bypass_enabled(void);
extern "C" uint32_t native_aks_lock_state(void);
extern "C" void native_aks_call(uint32_t selector, int32_t result);
extern "C" void native_aks_opened(void);
extern "C" size_t native_aks_device_id(uint8_t *out, size_t capacity);

namespace {
// Exact 21H461 AppleKeyStoreUserClient selector numbers.
constexpr uint32_t kSelCreateBag = 0x02, kSelSaveBag = 0x03, kSelUnloadBag = 0x04, kSelSetSystem = 0x05, kSelLoadBag = 0x06;
constexpr uint32_t kSelLockState = 0x07, kSelLockDevice = 0x08, kSelUnlockDevice = 0x09;
constexpr uint32_t kSelWrapKey = 0x0a, kSelUnwrapKey = 0x0b, kSelUnlockBag = 0x0c, kSelLockBag = 0x0d;
constexpr uint32_t kSelGetSystem = 0x0e, kSelChangeSecretOpts = 0x0f, kSelDeviceState = 0x11;
constexpr uint32_t kSelBagUuid = 0x17, kSelSetConfig = 0x1e, kSelGetConfig = 0x1f, kSelLockDevice20 = 0x20;
constexpr uint32_t kSelExtendedDeviceState = 0x23, kSelGeneration = 0x28, kSelVerifyPassword = 0x2a;
constexpr uint32_t kSelChangeSecretEpilogue = 0x69, kSelCacheFlow = 160;
constexpr uint32_t kAksMsgStateChanged = 0xe3ffd00du;
constexpr uint32_t kAksMsgFirstUnlock  = 0xe3ffd00fu;
constexpr size_t kTagBytes = 8, kMaxKeyBytes = 256;
constexpr uint64_t kSystemHandle = 0;
constexpr uint32_t kMaxBags = 16u;
constexpr size_t kMaxBagBlob = 65536u;
constexpr IOReturn kAksError = (IOReturn)0xe00002bc;
constexpr IOReturn kAksBadArg = (IOReturn)0xe00002c2;
constexpr IOReturn kAksBadPassword = (IOReturn)0xe00002ce;
constexpr IOReturn kAksBackoff = (IOReturn)0xe00002d8;
constexpr IOReturn kAksNotFound = (IOReturn)0xe00002f0;
constexpr IOReturn kAksUnsupported = (IOReturn)0xe00002c7;

struct KeybagSlot {
    uint8_t in_use;
    uint8_t from_load;
    struct enuma_keybag_state kb;
};

static struct KeybagSlot g_bags[kMaxBags] = {};
#define g_kb (g_bags[0].kb)
static uint32_t g_sys_loaded = 0u;
static uint32_t g_sys_probed_by_keybagd = 0u;
static uint32_t g_reset_seen = 0u;
static IOLock *g_aks_lock = nullptr;
static IOLock *g_acm_lock = nullptr;
static IOService *g_aks_service = nullptr;
static IOService *g_acm_service = nullptr;
static MiniACMState *g_acm_state = nullptr;
static uint64_t g_acm_rng_ctr = 1u;

static uint64_t g_acm_cmd_mask = 0ULL;
static uint32_t g_acm_cmds = 0u;
static uint32_t g_acm_miss = 0u;
static uint32_t g_acm_miss_reason = 0u;
static uint32_t g_acm_last_cmd = 0u;
static int32_t  g_acm_last_rc = 0;
static uint32_t g_acm_last_dtype = 0u;
static uint32_t g_acm_last_ctype = 0u;

static struct KeybagSlot *getBagSlotLocked(uint64_t handle) {
    if (handle >= kMaxBags || !g_bags[handle].in_use) return nullptr;
    return &g_bags[handle];
}

static int allocTempBagSlotLocked() {
    for (uint32_t i = 1u; i < kMaxBags; ++i) {
        if (!g_bags[i].in_use) {
            memset(&g_bags[i], 0, sizeof(g_bags[i]));
            g_bags[i].in_use = 1u;
            g_bags[i].from_load = 0u;
            return (int)i;
        }
    }
    return -1;
}

static uint64_t monotonicSeconds() {
    uint64_t abs = 0, ns = 0;
    clock_get_uptime(&abs);
    absolutetime_to_nanoseconds(abs, &ns);
    return ns / 1000000000ULL;
}

static void broadcastAksEvent(uint32_t type) {
    IOService *svc = g_aks_service;
    if (svc) {
        svc->messageClients(type, reinterpret_cast<void *>(static_cast<uintptr_t>(0)));
    }
}

static void ensureLocks() {
    if (!g_acm_lock) g_acm_lock = IOLockAlloc();
    if (!g_aks_lock) g_aks_lock = IOLockAlloc();
}

static void zeroBuf(void *p, size_t n) {
    volatile uint8_t *b = static_cast<volatile uint8_t *>(p);
    while (n--) *b++ = 0u;
}

static bool isKeybagdCaller() {
    char name[32] = {};
    proc_selfname(name, sizeof(name));
    return strncmp(name, "keybagd", sizeof(name)) == 0;
}

static IOReturn readStructInput(IOExternalMethodArguments *args, uint8_t **outBuf, bool *outFree, size_t *outLen, size_t maxLen) {
    *outBuf = nullptr;
    *outFree = false;
    *outLen = 0u;
    if (args->structureInput && args->structureInputSize > 0u) {
        if (args->structureInputSize > maxLen) return kAksBadArg;
        *outBuf = const_cast<uint8_t *>(static_cast<const uint8_t *>(args->structureInput));
        *outLen = args->structureInputSize;
        return kIOReturnSuccess;
    }
    if (args->structureInputDescriptor) {
        size_t len = args->structureInputDescriptor->getLength();
        if (len == 0u || len > maxLen) return kAksBadArg;
        uint8_t *buf = static_cast<uint8_t *>(IOMallocData(len));
        if (!buf) return kIOReturnNoMemory;
        IOReturn prc = args->structureInputDescriptor->prepare(kIODirectionOut);
        if (prc != kIOReturnSuccess) {
            IOFreeData(buf, len);
            return prc;
        }
        IOByteCount got = args->structureInputDescriptor->readBytes(0, buf, len);
        args->structureInputDescriptor->complete(kIODirectionOut);
        if (got != len) {
            IOFreeData(buf, len);
            return kIOReturnVMError;
        }
        *outBuf = buf;
        *outFree = true;
        *outLen = len;
        return kIOReturnSuccess;
    }
    return kAksBadArg;
}

static IOReturn resolveAksSecret(uint64_t ptr, uint64_t len, bool isACM, uint32_t purpose,
                                 bool allowEmptyOnACMMiss, uint8_t *out, size_t cap, size_t *outLen) {
    if (!out || !outLen) return kAksError;
    *outLen = 0u;
    // Only explicit len == 0 means empty secret / delete passcode.
    if (len == 0u) {
        return kIOReturnSuccess;
    }
    if (isACM) {
        if (ptr == 0u || len != kACMHandleSize) {
            __atomic_fetch_add(&g_acm_miss, 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&g_acm_miss_reason, 1u, __ATOMIC_RELAXED);
            return kAksBadArg;
        }
        uint8_t handle[kACMHandleSize];
        if (copyin((user_addr_t)ptr, handle, kACMHandleSize) != 0) {
            zeroBuf(handle, sizeof(handle));
            return kAksError;
        }
        size_t sz = cap;
        bool found = false;
        if (g_acm_lock) IOLockLock(g_acm_lock);
        if (g_acm_state) {
            found = mini_acm_lookup_passphrase(g_acm_state, handle, purpose, out, &sz);
        }
        if (g_acm_lock) IOLockUnlock(g_acm_lock);
        zeroBuf(handle, sizeof(handle));
        if (found) {
            *outLen = sz;
            return kIOReturnSuccess;
        }
        __atomic_fetch_add(&g_acm_miss, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_acm_miss_reason, g_acm_state ? 3u : 2u, __ATOMIC_RELAXED);
        return allowEmptyOnACMMiss ? kIOReturnSuccess : kAksBadPassword;
    }
    if (ptr == 0u || len > cap) return kAksBadArg;
    if (copyin((user_addr_t)ptr, out, (size_t)len) != 0) return kAksError;
    *outLen = (size_t)len;
    return kIOReturnSuccess;
}

static bool passcodeResetEnabled() {
    unsigned rst = 0;
    return PE_parse_boot_argn("enuma-passcode-reset", &rst, sizeof(rst)) && rst != 0;
}

static void ensureKeybagInit() {
    if (g_bags[0].in_use && g_kb.initialized) return;
    g_bags[0].in_use = 1u;
    g_bags[0].from_load = 0u;
    uint8_t devId[8] = {};
    uint8_t raw[32] = {};
    size_t n = native_aks_device_id(raw, sizeof(raw));
    for (size_t i = 0; i < 8 && i < n; ++i) devId[i] = raw[i];
    const int bypass = native_aks_bypass_enabled() ? 1 : 0;
    enuma_pkb_init(&g_kb, devId, bypass);
    if (passcodeResetEnabled()) {
        enuma_pkb_apply_reset_escape(&g_kb);
        g_reset_seen = 1u;
    }
}

static void fillSaltFromBag(const struct enuma_keybag_state *kb, uint8_t salt[ENUMA_PKB_SALT_LEN]) {
    uint32_t gen = kb->generation + 1u;
    for (size_t i = 0; i < ENUMA_PKB_SALT_LEN; ++i) {
        salt[i] = (uint8_t)(kb->device_key_id[i & 7] ^ (uint8_t)(i * 17u + 0x5Au) ^ (uint8_t)(gen >> ((i & 3u) * 8u)));
    }
}

// Self-contained so wrapping does not depend on when the kernel's crypto provider registers.
class Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t buffer[64];
    uint64_t total = 0;
    size_t fill = 0;
    static uint32_t rotate(uint32_t v, unsigned n) { return (v >> n) | (v << (32 - n)); }
    void block(const uint8_t *p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (unsigned i = 0; i < 16; ++i)
            w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
        for (unsigned i = 16; i < 64; ++i) {
            uint32_t s0 = rotate(w[i - 15], 7) ^ rotate(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotate(w[i - 2], 17) ^ rotate(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t s[8];
        for (unsigned i = 0; i < 8; ++i) s[i] = h[i];
        for (unsigned i = 0; i < 64; ++i) {
            uint32_t t1 = s[7] + (rotate(s[4], 6) ^ rotate(s[4], 11) ^ rotate(s[4], 25)) +
                          ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
            uint32_t t2 = (rotate(s[0], 2) ^ rotate(s[0], 13) ^ rotate(s[0], 22)) +
                          ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
            for (unsigned j = 7; j > 0; --j) s[j] = s[j - 1];
            s[4] += t1;
            s[0] = t1 + t2;
        }
        for (unsigned i = 0; i < 8; ++i) h[i] += s[i];
    }
public:
    void update(const void *data, size_t n) {
        const uint8_t *p = (const uint8_t *)data;
        total += n;
        while (n) {
            if (!fill && n >= sizeof buffer) { block(p); p += sizeof buffer; n -= sizeof buffer; continue; }
            size_t take = sizeof buffer - fill < n ? sizeof buffer - fill : n;
            for (size_t i = 0; i < take; ++i) buffer[fill + i] = p[i];
            fill += take; p += take; n -= take;
            if (fill == sizeof buffer) { block(buffer); fill = 0; }
        }
    }
    void final(uint8_t out[32]) {
        uint64_t bits = total * 8;
        const uint8_t one = 0x80, zero = 0;
        update(&one, 1);
        while (fill != 56) update(&zero, 1);
        uint8_t length[8];
        for (unsigned i = 0; i < 8; ++i) length[i] = (uint8_t)(bits >> (56 - 8 * i));
        update(length, 8);
        for (unsigned i = 0; i < 8; ++i)
            for (unsigned j = 0; j < 4; ++j) out[i * 4 + j] = (uint8_t)(h[i] >> (24 - 8 * j));
    }
};

// The same identity gives the same key at every boot, or existing keychain items could not be opened again.
bool deviceKey(uint8_t key[32]) {
    static uint8_t cached[32];
    static volatile bool ready;
    if (!ready) {
        uint8_t id[32];
        size_t n = native_aks_device_id(id, sizeof id);
        if (!n) return false;
        static const char domain[] = "UniXNU AppleKeyStore v1";
        Sha256 hash;
        hash.update(domain, sizeof domain - 1);
        hash.update(id, n);
        hash.final(cached);
        ready = true;
    }
    for (unsigned i = 0; i < 32; ++i) key[i] = cached[i];
    return true;
}

void wrapTag(const uint8_t key[32], const uint8_t *plain, size_t n, uint8_t tag[kTagBytes]) {
    uint8_t digest[32];
    const uint8_t label = 'T';
    Sha256 hash;
    hash.update(key, 32); hash.update(&label, 1); hash.update(plain, n); hash.final(digest);
    for (size_t i = 0; i < kTagBytes; ++i) tag[i] = digest[i];
}
void wrapStream(const uint8_t key[32], const uint8_t tag[kTagBytes], const uint8_t *in, uint8_t *out, size_t n) {
    const uint8_t label = 'S';
    for (size_t at = 0; at < n; at += 32) {
        uint8_t counter[4] = {(uint8_t)(at >> 5), (uint8_t)(at >> 13), (uint8_t)(at >> 21), (uint8_t)(at >> 29)};
        uint8_t digest[32];
        Sha256 hash;
        hash.update(key, 32); hash.update(&label, 1); hash.update(tag, kTagBytes); hash.update(counter, 4);
        hash.final(digest);
        for (size_t i = 0; i < 32 && at + i < n; ++i) out[at + i] = in[at + i] ^ digest[i];
    }
}
IOReturn writeOutput(IOExternalMethodArguments *args, const uint8_t *data, size_t n) {
    if (args->structureOutputDescriptor) {
        if (n > args->structureOutputDescriptor->getLength()) return kIOReturnNoSpace;
        if (n > 0u) {
            IOReturn prc = args->structureOutputDescriptor->prepare(kIODirectionIn);
            if (prc != kIOReturnSuccess) return prc;
            IOByteCount written = args->structureOutputDescriptor->writeBytes(0, data, n);
            args->structureOutputDescriptor->complete(kIODirectionIn);
            if (written != n) return kIOReturnVMError;
        }
        args->structureOutputDescriptorSize = (uint32_t)n;
        return kIOReturnSuccess;
    }
    if (!args->structureOutput || n > args->structureOutputSize) return kIOReturnNoSpace;
    for (size_t i = 0; i < n; ++i) ((uint8_t *)args->structureOutput)[i] = data[i];
    args->structureOutputSize = (uint32_t)n;
    return kIOReturnSuccess;
}
IOReturn wrapKey(IOExternalMethodArguments *args) {
    size_t n = args->structureInputSize;
    if (args->scalarInputCount != 2 || !args->scalarOutput || args->scalarOutputCount != 1 || !args->structureInput ||
        !n || n > kMaxKeyBytes) return kIOReturnBadArgument;
    uint8_t key[32], blob[kTagBytes + kMaxKeyBytes];
    if (!deviceKey(key)) return kAksError;
    wrapTag(key, (const uint8_t *)args->structureInput, n, blob);
    wrapStream(key, blob, (const uint8_t *)args->structureInput, blob + kTagBytes, n);
    IOReturn rc = writeOutput(args, blob, kTagBytes + n);
    if (rc == kIOReturnSuccess) args->scalarOutput[0] = args->scalarInput[1];
    return rc;
}
IOReturn unwrapKey(IOExternalMethodArguments *args) {
    size_t n = args->structureInputSize;
    if (args->scalarInputCount != 2 || args->scalarOutputCount != 0 || !args->structureInput ||
        n <= kTagBytes || n > kTagBytes + kMaxKeyBytes) return kIOReturnBadArgument;
    uint8_t key[32], plain[kMaxKeyBytes], tag[kTagBytes];
    if (!deviceKey(key)) return kAksError;
    const uint8_t *blob = (const uint8_t *)args->structureInput;
    n -= kTagBytes;
    wrapStream(key, blob, blob + kTagBytes, plain, n);
    wrapTag(key, plain, n, tag);
    uint8_t difference = 0;
    for (size_t i = 0; i < kTagBytes; ++i) difference |= (uint8_t)(tag[i] ^ blob[i]);
    return difference ? kAksError : writeOutput(args, plain, n);
}
IOReturn bagUuid(IOExternalMethodArguments *args) {
    uint8_t key[32], digest[32];
    if (!deviceKey(key)) return kAksError;
    const uint8_t label = 'U';
    Sha256 hash;
    hash.update(key, 32); hash.update(&label, 1); hash.final(digest);
    args->scalarOutputCount = 0;
    return writeOutput(args, digest, 16);
}

struct DerWriter {
    uint8_t *p; size_t cap, n = 0; bool ok = true;
    void put(uint8_t b) { if (n < cap) p[n++] = b; else ok = false; }
    void len(size_t l) { if (l < 0x80) put((uint8_t)l); else { put(0x81); put((uint8_t)l); } }
};
size_t derIntegerContent(uint64_t v, uint8_t out[9]) {
    uint8_t raw[8];
    for (int i = 0; i < 8; ++i) raw[i] = (uint8_t)(v >> (56 - 8 * i));
    size_t start = 0;
    while (start < 7 && raw[start] == 0) ++start;
    size_t n = 0;
    if (raw[start] & 0x80) out[n++] = 0;
    while (start < 8) out[n++] = raw[start++];
    return n;
}
size_t entrySize(const char *key, uint64_t value) {
    uint8_t c[9]; size_t kl = 0; while (key[kl]) ++kl;
    size_t body = (2 + kl) + (2 + derIntegerContent(value, c));
    return 2 + body;
}
}  // namespace

extern "C" void enuma_aks_get_diag(uint32_t out[6]) {
    if (!out) return;
    ensureKeybagInit();
    out[0] = g_kb.initialized;
    out[1] = g_kb.has_passcode;
    out[2] = g_kb.locked;
    out[3] = enuma_pkb_get_sls(&g_kb);
    out[4] = g_kb.bypass_active | (g_reset_seen << 1);
    out[5] = g_kb.generation;
}

extern "C" void enuma_aks_get_ext_diag(uint64_t *acm_mask, uint32_t out_u32[8]) {
    if (acm_mask) *acm_mask = __atomic_load_n(&g_acm_cmd_mask, __ATOMIC_RELAXED);
    if (out_u32) {
        out_u32[0] = __atomic_load_n(&g_acm_cmds, __ATOMIC_RELAXED);
        out_u32[1] = __atomic_load_n(&g_acm_miss, __ATOMIC_RELAXED);
        out_u32[2] = __atomic_load_n(&g_acm_miss_reason, __ATOMIC_RELAXED);
        out_u32[3] = __atomic_load_n(&g_acm_last_cmd, __ATOMIC_RELAXED);
        out_u32[4] = static_cast<uint32_t>(__atomic_load_n(&g_acm_last_rc, __ATOMIC_RELAXED));
        out_u32[5] = __atomic_load_n(&g_acm_last_dtype, __ATOMIC_RELAXED);
        out_u32[6] = __atomic_load_n(&g_acm_last_ctype, __ATOMIC_RELAXED);
        out_u32[7] = __atomic_load_n(&g_sys_loaded, __ATOMIC_RELAXED);
    }
}

extern "C" size_t native_aks_encode_state(uint8_t *out, size_t capacity, uint32_t lockState) {
    uint64_t now_s = monotonicSeconds();
    uint64_t sb = (g_kb.backoff_until_s > now_s) ? (g_kb.backoff_until_s - now_s) : 0u;
    uint32_t ss = enuma_pkb_get_lock_state(&g_kb);
    struct Entry { const char *key; uint64_t value; };
    const Entry entries[] = {{"ss", ss}, {"sls", lockState}, {"sb", sb}, {"sfa", g_kb.failed_attempts},
                             {"sgs", g_kb.generation}, {"sas", 0}, {"sgpe", 0}, {"srcd", 0}, {"sms", 0}, {"bh", 0}};
    size_t total = 0;
    for (const Entry &e : entries) total += entrySize(e.key, e.value);
    DerWriter w{out, capacity};
    w.put(0x31); w.len(total);
    for (const Entry &e : entries) {
        uint8_t c[9]; size_t kl = 0; while (e.key[kl]) ++kl;
        size_t il = derIntegerContent(e.value, c);
        w.put(0x30); w.len((2 + kl) + (2 + il));
        w.put(0x0c); w.put((uint8_t)kl); for (size_t i = 0; i < kl; ++i) w.put((uint8_t)e.key[i]);
        w.put(0x02); w.put((uint8_t)il); for (size_t i = 0; i < il; ++i) w.put(c[i]);
    }
    return w.ok ? w.n : 0;
}

static bool acmCbHasPasscode(void *) {
    return g_kb.has_passcode != 0u;
}
static bool acmCbVerifyPasscode(void *, const uint8_t *secret, size_t len) {
    if (!g_kb.has_passcode) return true;
    if (!secret || len == 0u) return false;
    return enuma_pkb_unlock(&g_kb, secret, len, monotonicSeconds()) == ENUMA_PKB_OK;
}
static void acmCbFillRandom(void *, uint8_t *buf, size_t len) {
    if (!buf || len == 0u) return;
    size_t pos = 0u;
    while (pos < len) {
        uint64_t t = monotonicSeconds();
        uint64_t c = g_acm_rng_ctr++;
        uint8_t dig[32];
        Sha256 h;
        h.update(g_kb.device_key_id, sizeof(g_kb.device_key_id));
        h.update(&t, sizeof(t));
        h.update(&c, sizeof(c));
        h.final(dig);
        for (size_t i = 0u; i < sizeof(dig) && pos < len; ++i) buf[pos++] = dig[i];
    }
}
static void acmCbLogUnknown(void *, uint8_t, uint32_t, size_t) {}
static bool acmCbCanUseBiometry(void *) { return false; }

static const MiniACMCallbacks kAcmCallbacks = {
    acmCbHasPasscode,
    acmCbVerifyPasscode,
    acmCbFillRandom,
    acmCbLogUnknown,
    acmCbCanUseBiometry,
};

class AppleCredentialManagerUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleCredentialManagerUserClient)
public:
    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                            OSObject *, void *) override {
        if (!args) return kAksError;
        if (selector != 0u) {
            args->scalarOutputCount = 0;
            if (args->structureOutput) args->structureOutputSize = 0;
            return kIOReturnUnsupported;
        }
        ensureLocks();
        ensureKeybagInit();

        constexpr size_t kMaxAcmBuf = 4096u;
        uint8_t *inBuf = nullptr;
        bool freeIn = false;
        size_t inLen = 0u;
        if (args->structureInput && args->structureInputSize > 0u) {
            inBuf = const_cast<uint8_t *>(static_cast<const uint8_t *>(args->structureInput));
            inLen = args->structureInputSize;
        } else if (args->structureInputDescriptor) {
            inLen = args->structureInputDescriptor->getLength();
            if (inLen > 0u && inLen <= kMaxAcmBuf) {
                inBuf = static_cast<uint8_t *>(IOMallocData(inLen));
                if (!inBuf) return kIOReturnNoMemory;
                freeIn = true;
                IOReturn prc = args->structureInputDescriptor->prepare(kIODirectionOut);
                if (prc != kIOReturnSuccess) {
                    IOFreeData(inBuf, inLen);
                    return prc;
                }
                IOByteCount got = args->structureInputDescriptor->readBytes(0, inBuf, inLen);
                args->structureInputDescriptor->complete(kIODirectionOut);
                if (got != inLen) {
                    IOFreeData(inBuf, inLen);
                    return kIOReturnVMError;
                }
            }
        }
        if (!inBuf || inLen < 8u || inLen > kMaxAcmBuf) {
            if (freeIn && inBuf) IOFreeData(inBuf, inLen);
            args->scalarOutputCount = 0;
            if (args->structureOutput) args->structureOutputSize = 0;
            return (IOReturn)kACMStatusInvalidParam;
        }

        size_t outCap = 0u;
        if (args->structureOutputDescriptor) outCap = args->structureOutputDescriptor->getLength();
        else if (args->structureOutput) outCap = args->structureOutputSize;
        if (outCap > kMaxAcmBuf) outCap = kMaxAcmBuf;

        uint8_t *outBuf = (outCap > 0u) ? static_cast<uint8_t *>(IOMallocData(outCap)) : nullptr;
        if (outCap > 0u && !outBuf) {
            if (freeIn) IOFreeData(inBuf, inLen);
            return kIOReturnNoMemory;
        }
        size_t outLen = outCap;

        // Lock order invariant: g_acm_lock -> g_aks_lock.
        // Packet header: inBuf[0..3] = 'DRCS' magic (0x53435244), inBuf[4..7] = cmd_id (LE32).
        const uint32_t acm_cmd = (uint32_t)inBuf[4] | ((uint32_t)inBuf[5] << 8) |
                                 ((uint32_t)inBuf[6] << 16) | ((uint32_t)inBuf[7] << 24);
        __atomic_fetch_add(&g_acm_cmds, 1u, __ATOMIC_RELAXED);
        if (acm_cmd < 64u) {
            __atomic_fetch_or(&g_acm_cmd_mask, 1ULL << acm_cmd, __ATOMIC_RELAXED);
        }
        __atomic_store_n(&g_acm_last_cmd, acm_cmd, __ATOMIC_RELAXED);
        if (inLen >= 28u && (acm_cmd == 40u || acm_cmd == 41u)) {
            uint32_t dtype = (uint32_t)inBuf[24] | ((uint32_t)inBuf[25] << 8) |
                             ((uint32_t)inBuf[26] << 16) | ((uint32_t)inBuf[27] << 24);
            __atomic_store_n(&g_acm_last_dtype, dtype, __ATOMIC_RELAXED);
        } else if (inLen >= 28u && (acm_cmd == 5u || acm_cmd == 15u)) {
            uint32_t ctype = (uint32_t)inBuf[24] | ((uint32_t)inBuf[25] << 8) |
                             ((uint32_t)inBuf[26] << 16) | ((uint32_t)inBuf[27] << 24);
            __atomic_store_n(&g_acm_last_ctype, ctype, __ATOMIC_RELAXED);
        }
        if (g_acm_lock) IOLockLock(g_acm_lock);
        if (!g_acm_state) {
            g_acm_state = static_cast<MiniACMState *>(IOMallocData(sizeof(MiniACMState)));
            if (g_acm_state) mini_acm_init(g_acm_state);
        }
        if (g_aks_lock) IOLockLock(g_aks_lock);
        int32_t rc = g_acm_state
            ? mini_acm_dispatch(g_acm_state, &kAcmCallbacks, nullptr, inBuf, inLen, outBuf, &outLen)
            : kACMStatusNoMem;
        if (g_aks_lock) IOLockUnlock(g_aks_lock);
        if (g_acm_lock) IOLockUnlock(g_acm_lock);
        __atomic_store_n(&g_acm_last_rc, rc, __ATOMIC_RELAXED);

        if (freeIn) IOFreeData(inBuf, inLen);
        args->scalarOutputCount = 0;
        IOReturn ret = kIOReturnSuccess;
        if (rc == kACMStatusSuccess) {
            if (outLen > 0u && outBuf) {
                ret = writeOutput(args, outBuf, outLen);
            } else {
                if (args->structureOutputDescriptor) args->structureOutputDescriptorSize = 0;
                if (args->structureOutput) args->structureOutputSize = 0;
            }
        } else {
            if (args->structureOutputDescriptor) args->structureOutputDescriptorSize = 0;
            if (args->structureOutput) args->structureOutputSize = 0;
            ret = (IOReturn)rc;
        }
        if (outBuf) IOFreeData(outBuf, outCap);
        return ret;
    }
};
OSDefineMetaClassAndStructors(AppleCredentialManagerUserClient, IOUserClient)

class AppleCredentialManager final : public IOService {
    OSDeclareDefaultStructors(AppleCredentialManager)
    IOReturn open(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) {
        if (out) *out = nullptr;
        if (!out) return kIOReturnBadArgument;
        AppleCredentialManagerUserClient *client = new AppleCredentialManagerUserClient;
        if (!client) return kIOReturnNoMemory;
        if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        *out = client;
        return kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setName("AppleCredentialManager");
        setProperty("IOClass", "AppleCredentialManager");
        g_acm_service = this;
        registerService();
        return true;
    }
    void stop(IOService *provider) override {
        if (g_acm_service == this) g_acm_service = nullptr;
        IOService::stop(provider);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override {
        return open(t, s, type, p, out);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override {
        return open(t, s, type, nullptr, out);
    }
};
OSDefineMetaClassAndStructors(AppleCredentialManager, IOService)

class AppleKeyStoreUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleKeyStoreUserClient)
public:
    IOReturn registerNotificationPort(mach_port_t port, UInt32, io_user_reference_t) override {
        if (port != MACH_PORT_NULL) releaseNotificationPort(port);
        return kIOReturnSuccess;
    }
    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                            OSObject *, void *) override {
        ensureLocks();
        ensureKeybagInit();
        IOReturn rc = kAksUnsupported;
        bool emitState = false;
        bool emitFirst = false;
        if (!args) rc = kAksError;
        else switch (selector) {
        case 0: case 26: case 27: case kSelSetConfig: case kSelGetConfig: case 55: case 101: case 102: case kSelCacheFlow:
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        case kSelUnloadBag: {
            if (args->scalarInputCount >= 1 && args->scalarInput) {
                uint64_t h = args->scalarInput[0];
                if (g_aks_lock) IOLockLock(g_aks_lock);
                if (h >= 1u && h < kMaxBags) {
                    zeroBuf(&g_bags[h], sizeof(g_bags[h]));
                }
                if (g_aks_lock) IOLockUnlock(g_aks_lock);
            }
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelCreateBag: {
            if (args->scalarOutputCount < 1 || !args->scalarOutput) {
                rc = kAksBadArg;
                break;
            }
            uint8_t secret[kACMMaxPassphraseLen];
            size_t secretLen = 0u;
            if (args->scalarInputCount >= 4 && args->scalarInput && args->scalarInput[2] && args->scalarInput[3]) {
                rc = resolveAksSecret(args->scalarInput[2], args->scalarInput[3], false, 0u, false,
                                      secret, sizeof(secret), &secretLen);
                if (rc != kIOReturnSuccess) {
                    zeroBuf(secret, sizeof(secret));
                    break;
                }
            }
            if (g_aks_lock) IOLockLock(g_aks_lock);
            int slot = allocTempBagSlotLocked();
            if (slot < 0) {
                rc = kIOReturnNoSpace;
            } else {
                enuma_pkb_init(&g_bags[slot].kb, g_kb.device_key_id, native_aks_bypass_enabled() ? 1 : 0);
                if (secretLen > 0u) {
                    uint8_t salt[ENUMA_PKB_SALT_LEN];
                    fillSaltFromBag(&g_bags[slot].kb, salt);
                    (void)enuma_pkb_set_passcode(&g_bags[slot].kb, nullptr, 0u, secret, secretLen, salt, monotonicSeconds());
                }
                args->scalarOutput[0] = (uint64_t)slot;
                args->scalarOutputCount = 1;
                rc = kIOReturnSuccess;
            }
            if (g_aks_lock) IOLockUnlock(g_aks_lock);
            zeroBuf(secret, sizeof(secret));
            break;
        }
        case kSelSaveBag: {
            uint64_t h = (args->scalarInputCount >= 1 && args->scalarInput) ? args->scalarInput[0] : kSystemHandle;
            if (args->structureOutput || args->structureOutputDescriptor) {
                uint8_t wire[ENUMA_PKB_WIRE_SIZE];
                size_t wlen = 0u;
                int prc = ENUMA_PKB_ERR_PARAM;
                if (g_aks_lock) IOLockLock(g_aks_lock);
                struct KeybagSlot *slot = getBagSlotLocked(h);
                if (slot) {
                    prc = enuma_pkb_serialize(&slot->kb, wire, sizeof(wire), &wlen);
                }
                if (g_aks_lock) IOLockUnlock(g_aks_lock);
                rc = (prc == ENUMA_PKB_OK) ? writeOutput(args, wire, wlen) : kAksNotFound;
            } else {
                rc = kIOReturnSuccess;
            }
            args->scalarOutputCount = 0;
            break;
        }
        case kSelSetSystem: {
            if (args->scalarInputCount < 2 || !args->scalarInput) {
                rc = kAksBadArg;
                break;
            }
            const uint64_t srcH = args->scalarInput[0];
            const int64_t targetUid = (int64_t)args->scalarInput[1];
            if (targetUid != 0) {
                rc = kIOReturnSuccess;
                args->scalarOutputCount = 0;
                break;
            }
            uint8_t secret[kACMMaxPassphraseLen];
            size_t secretLen = 0u;
            bool hasSecret = (args->scalarInputCount >= 4 && args->scalarInput[2] && args->scalarInput[3]);
            if (hasSecret) {
                bool isACM = (args->scalarInputCount >= 5 && args->scalarInput[4] != 0u);
                rc = resolveAksSecret(args->scalarInput[2], args->scalarInput[3], isACM, 0u, false,
                                      secret, sizeof(secret), &secretLen);
                if (rc != kIOReturnSuccess) {
                    zeroBuf(secret, sizeof(secret));
                    break;
                }
            }
            if (g_aks_lock) IOLockLock(g_aks_lock);
            struct KeybagSlot *src = getBagSlotLocked(srcH);
            if (!src) {
                rc = kAksNotFound;
            } else {
                uint8_t wasFromLoad = src->from_load;
                struct enuma_keybag_state next = src->kb;
                if (wasFromLoad && next.has_passcode && !next.bypass_active) {
                    if (secretLen > 0u) {
                        int urc = enuma_pkb_unlock(&next, secret, secretLen, monotonicSeconds());
                        if (urc != ENUMA_PKB_OK) {
                            next.locked = 1u;
                            next.unlocked_since_boot = 0u;
                            next.sls = ENUMA_AKS_SLS_LOCKED;
                        }
                    } else {
                        next.locked = 1u;
                        next.unlocked_since_boot = 0u;
                        next.sls = ENUMA_AKS_SLS_LOCKED;
                    }
                } else {
                    next.locked = 0u;
                    next.unlocked_since_boot = 1u;
                    next.sls = next.has_passcode ? ENUMA_AKS_SLS_UNLOCKED : ENUMA_AKS_SLS_DISABLED;
                    next.failed_attempts = 0u;
                    next.backoff_until_s = 0ULL;
                }
                g_bags[0].kb = next;
                g_bags[0].in_use = 1u;
                g_bags[0].from_load = 0u;
                __atomic_store_n(&g_sys_loaded, 1u, __ATOMIC_RELEASE);
                emitState = true;
                rc = kIOReturnSuccess;
            }
            if (g_aks_lock) IOLockUnlock(g_aks_lock);
            zeroBuf(secret, sizeof(secret));
            args->scalarOutputCount = 0;
            break;
        }
        case kSelLoadBag: {
            uint8_t *inBuf = nullptr;
            bool freeIn = false;
            size_t inLen = 0u;
            IOReturn rrc = readStructInput(args, &inBuf, &freeIn, &inLen, kMaxBagBlob);
            if (rrc != kIOReturnSuccess) {
                rc = rrc;
                args->scalarOutputCount = 0;
                break;
            }
            if (inLen < ENUMA_PKB_WIRE_SIZE) {
                if (freeIn) IOFreeData(inBuf, inLen);
                rc = kAksError;
                args->scalarOutputCount = 0;
                break;
            }
            if (g_aks_lock) IOLockLock(g_aks_lock);
            int slot = allocTempBagSlotLocked();
            if (slot < 0) {
                rc = kIOReturnNoSpace;
            } else {
                const int bypass = native_aks_bypass_enabled() ? 1 : 0;
                int drc = enuma_pkb_deserialize(&g_bags[slot].kb, inBuf, inLen, bypass);
                if (drc != ENUMA_PKB_OK) {
                    zeroBuf(&g_bags[slot], sizeof(g_bags[slot]));
                    rc = kAksError;
                } else {
                    if (passcodeResetEnabled()) {
                        enuma_pkb_apply_reset_escape(&g_bags[slot].kb);
                        g_reset_seen = 1u;
                    }
                    g_bags[slot].from_load = 1u;
                    if (args->scalarOutputCount >= 1 && args->scalarOutput) {
                        args->scalarOutput[0] = (uint64_t)slot;
                        args->scalarOutputCount = 1;
                    } else {
                        args->scalarOutputCount = 0;
                    }
                    rc = kIOReturnSuccess;
                }
            }
            if (g_aks_lock) IOLockUnlock(g_aks_lock);
            if (freeIn) IOFreeData(inBuf, inLen);
            break;
        }
        case kSelChangeSecretOpts: {
            if (args->scalarInputCount >= 7 && args->scalarInput) {
                const uint64_t *in = args->scalarInput;
                const uint64_t handle = in[0];
                const uint64_t oldPtr = in[3];
                const uint64_t oldLen = in[4];
                const uint64_t newPtr = in[5];
                const uint64_t newLen = in[6];
                const uint32_t opts = (args->scalarInputCount >= 12) ? (uint32_t)in[11] : 0u;
                const bool isACM = (opts & 0x04u) != 0u;
                uint8_t oldSecret[kACMMaxPassphraseLen];
                uint8_t newSecret[kACMMaxPassphraseLen];
                size_t oldSecretLen = 0u, newSecretLen = 0u;
                bool allowOldEmpty = false;
                if (g_aks_lock) IOLockLock(g_aks_lock);
                struct KeybagSlot *curSlot = getBagSlotLocked(handle);
                if (curSlot) allowOldEmpty = !curSlot->kb.has_passcode;
                if (g_aks_lock) IOLockUnlock(g_aks_lock);
                if (!curSlot) {
                    rc = kAksNotFound;
                    break;
                }
                rc = resolveAksSecret(oldPtr, oldLen, isACM, 0u, allowOldEmpty,
                                      oldSecret, sizeof(oldSecret), &oldSecretLen);
                if (rc == kIOReturnSuccess) {
                    // CRITICAL: never allow ACM lookup miss to silently delete passcode!
                    rc = resolveAksSecret(newPtr, newLen, isACM, UINT32_MAX, false,
                                          newSecret, sizeof(newSecret), &newSecretLen);
                }
                if (rc == kIOReturnSuccess) {
                    uint64_t now_s = monotonicSeconds();
                    if (g_aks_lock) IOLockLock(g_aks_lock);
                    struct KeybagSlot *src = getBagSlotLocked(handle);
                    if (!src) {
                        rc = kAksNotFound;
                    } else {
                        int dstIdx = allocTempBagSlotLocked();
                        if (dstIdx < 0) {
                            rc = kIOReturnNoSpace;
                        } else {
                            struct enuma_keybag_state next = src->kb;
                            uint8_t salt[ENUMA_PKB_SALT_LEN];
                            fillSaltFromBag(&next, salt);
                            int prc = (newSecretLen == 0u)
                                ? enuma_pkb_delete_passcode(&next, oldSecret, oldSecretLen, now_s)
                                : enuma_pkb_set_passcode(&next, oldSecret, oldSecretLen, newSecret, newSecretLen, salt, now_s);
                            if (prc != ENUMA_PKB_OK) {
                                // Persist failed attempt / backoff updates back to source bag.
                                src->kb.failed_attempts = next.failed_attempts;
                                src->kb.backoff_until_s = next.backoff_until_s;
                                zeroBuf(&g_bags[dstIdx], sizeof(g_bags[dstIdx]));
                                rc = (prc == ENUMA_PKB_ERR_BACKOFF) ? kAksBackoff : kAksBadPassword;
                            } else {
                                g_bags[dstIdx].kb = next;
                                g_bags[dstIdx].from_load = 0u;
                                // If caller expects 1 scalar output (21H461 two-phase), return tempHandle;
                                // otherwise commit directly to slot 0 for compatibility.
                                if (args->scalarOutputCount >= 1 && args->scalarOutput) {
                                    args->scalarOutput[0] = (uint64_t)dstIdx;
                                    args->scalarOutputCount = 1;
                                } else {
                                    g_bags[0].kb = next;
                                    g_bags[0].in_use = 1u;
                                    g_bags[0].from_load = 0u;
                                    zeroBuf(&g_bags[dstIdx], sizeof(g_bags[dstIdx]));
                                    __atomic_store_n(&g_sys_loaded, 1u, __ATOMIC_RELEASE);
                                    emitState = true;
                                }
                                rc = kIOReturnSuccess;
                            }
                        }
                    }
                    if (g_aks_lock) IOLockUnlock(g_aks_lock);
                }
                zeroBuf(oldSecret, sizeof(oldSecret));
                zeroBuf(newSecret, sizeof(newSecret));
            } else {
                args->scalarOutputCount = 0;
                rc = kIOReturnSuccess;
            }
            break;
        }
        case kSelChangeSecretEpilogue: {
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelLockDevice:
        case kSelLockDevice20:
        case kSelLockBag: {
            uint64_t h = (args->scalarInputCount >= 1 && args->scalarInput) ? args->scalarInput[0] : kSystemHandle;
            if (g_aks_lock) IOLockLock(g_aks_lock);
            struct KeybagSlot *slot = getBagSlotLocked(h);
            if (slot) {
                uint32_t wasLocked = slot->kb.locked;
                (void)enuma_pkb_lock(&slot->kb);
                if (h == kSystemHandle) {
                    emitState = (slot->kb.has_passcode && !wasLocked && slot->kb.locked);
                }
            }
            if (g_aks_lock) IOLockUnlock(g_aks_lock);
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelUnlockDevice:
        case kSelUnlockBag: {
            if (args->scalarInputCount >= 3 && args->scalarInput) {
                const uint64_t *in = args->scalarInput;
                const uint64_t h = in[0];
                const uint64_t secPtr = in[1];
                const uint64_t secLen = in[2];
                const bool isACM = (args->scalarInputCount >= 4 && in[3] != 0u);
                uint8_t secret[kACMMaxPassphraseLen];
                size_t secretLen = 0u;
                bool allowEmpty = false;
                if (g_aks_lock) IOLockLock(g_aks_lock);
                struct KeybagSlot *cur = getBagSlotLocked(h);
                if (cur) allowEmpty = !cur->kb.has_passcode;
                if (g_aks_lock) IOLockUnlock(g_aks_lock);
                if (!cur) {
                    rc = kAksNotFound;
                    break;
                }
                rc = resolveAksSecret(secPtr, secLen, isACM, 0u, allowEmpty,
                                      secret, sizeof(secret), &secretLen);
                if (rc == kIOReturnSuccess) {
                    uint64_t now_s = monotonicSeconds();
                    if (g_aks_lock) IOLockLock(g_aks_lock);
                    struct KeybagSlot *slot = getBagSlotLocked(h);
                    if (!slot) {
                        rc = kAksNotFound;
                    } else {
                        uint32_t wasLocked = slot->kb.locked;
                        uint32_t hadFirst = slot->kb.first_unlock_fired;
                        int prc = enuma_pkb_unlock(&slot->kb, secret, secretLen, now_s);
                        if (prc == ENUMA_PKB_OK && h == kSystemHandle) {
                            if (wasLocked && !slot->kb.locked) emitState = true;
                            if (!hadFirst && slot->kb.first_unlock_fired) emitFirst = true;
                        }
                        rc = (prc == ENUMA_PKB_OK) ? kIOReturnSuccess :
                             (prc == ENUMA_PKB_ERR_BACKOFF ? kAksBackoff : kAksBadPassword);
                    }
                    if (g_aks_lock) IOLockUnlock(g_aks_lock);
                }
                zeroBuf(secret, sizeof(secret));
            } else {
                args->scalarOutputCount = 0;
                rc = kIOReturnSuccess;
            }
            break;
        }
        case kSelVerifyPassword: {
            // 21H461 sends 4 scalars: [handle, isACM, packedPtr, packedLen].
            // iOS 26 sends 5 scalars: [handle, isMemento, packedPtr, packedLen, isACM].
            if (args->scalarInputCount >= 4 && args->scalarInput) {
                const uint64_t h = args->scalarInput[0];
                const bool is5 = (args->scalarInputCount >= 5);
                const bool isACM = is5 ? (args->scalarInput[4] != 0u) : (args->scalarInput[1] != 0u);
                const uint64_t packedPtr = is5 ? args->scalarInput[2] : args->scalarInput[2];
                const uint64_t packedLen = is5 ? args->scalarInput[3] : args->scalarInput[3];
                if (packedPtr == 0u || packedLen < 8u || packedLen > 512u) {
                    rc = kAksBadArg;
                    break;
                }
                uint8_t packed[512];
                if (copyin((user_addr_t)packedPtr, packed, (size_t)packedLen) != 0) {
                    zeroBuf(packed, sizeof(packed));
                    rc = kAksError;
                    break;
                }
                uint32_t count = (uint32_t)packed[0] | ((uint32_t)packed[1] << 8) |
                                 ((uint32_t)packed[2] << 16) | ((uint32_t)packed[3] << 24);
                size_t off = 4u;
                const uint8_t *itemPtr = nullptr;
                uint32_t itemLen = 0u;
                const uint8_t *acmPtr = nullptr;
                uint32_t acmLen = 0u;
                if (count >= 1u && count <= 8u && off + 4u <= (size_t)packedLen) {
                    itemLen = (uint32_t)packed[off] | ((uint32_t)packed[off + 1u] << 8) |
                              ((uint32_t)packed[off + 2u] << 16) | ((uint32_t)packed[off + 3u] << 24);
                    off += 4u;
                    if (off + itemLen <= (size_t)packedLen) {
                        itemPtr = packed + off;
                        off += (itemLen + 3u) & ~3u;
                    } else {
                        itemLen = 0u;
                    }
                    if (count >= 2u && off + 4u <= (size_t)packedLen) {
                        acmLen = (uint32_t)packed[off] | ((uint32_t)packed[off + 1u] << 8) |
                                 ((uint32_t)packed[off + 2u] << 16) | ((uint32_t)packed[off + 3u] << 24);
                        off += 4u;
                        if (off + acmLen <= (size_t)packedLen && acmLen > 0u) {
                            acmPtr = packed + off;
                        } else {
                            acmLen = 0u;
                        }
                    }
                }
                if (!itemPtr) {
                    zeroBuf(packed, sizeof(packed));
                    rc = kAksBadArg;
                    break;
                }
                uint8_t secret[kACMMaxPassphraseLen];
                size_t secretLen = 0u;
                if (isACM) {
                    if (itemLen != kACMHandleSize) {
                        zeroBuf(packed, sizeof(packed));
                        rc = kAksBadArg;
                        break;
                    }
                    size_t sz = sizeof(secret);
                    bool found = false;
                    if (g_acm_lock) IOLockLock(g_acm_lock);
                    if (g_acm_state) {
                        found = mini_acm_lookup_passphrase(g_acm_state, itemPtr, 0u, secret, &sz);
                    }
                    if (g_acm_lock) IOLockUnlock(g_acm_lock);
                    if (!found) {
                        __atomic_fetch_add(&g_acm_miss, 1u, __ATOMIC_RELAXED);
                        __atomic_store_n(&g_acm_miss_reason, g_acm_state ? 3u : 2u, __ATOMIC_RELAXED);
                        if (!g_kb.has_passcode) {
                            secretLen = 0u;
                        } else {
                            zeroBuf(packed, sizeof(packed));
                            zeroBuf(secret, sizeof(secret));
                            rc = kAksBadPassword;
                            break;
                        }
                    } else {
                        secretLen = sz;
                    }
                } else {
                    if (itemLen > sizeof(secret)) {
                        zeroBuf(packed, sizeof(packed));
                        rc = kAksBadArg;
                        break;
                    }
                    if (itemLen > 0u) memcpy(secret, itemPtr, itemLen);
                    secretLen = itemLen;
                }
                uint64_t now_s = monotonicSeconds();
                if (g_aks_lock) IOLockLock(g_aks_lock);
                struct KeybagSlot *slot = getBagSlotLocked(h);
                int prc = slot ? enuma_pkb_verify_only(&slot->kb, secret, secretLen, now_s) : ENUMA_PKB_ERR_PARAM;
                if (g_aks_lock) IOLockUnlock(g_aks_lock);
                rc = (prc == ENUMA_PKB_OK) ? kIOReturnSuccess :
                     (prc == ENUMA_PKB_ERR_BACKOFF ? kAksBackoff : kAksBadPassword);
                if (rc == kIOReturnSuccess && !isACM && acmPtr && acmLen == kACMHandleSize) {
                    if (g_acm_lock) IOLockLock(g_acm_lock);
                    if (g_acm_state) {
                        (void)mini_acm_stash_passphrase(g_acm_state, acmPtr, 0u, secret, secretLen);
                    }
                    if (g_acm_lock) IOLockUnlock(g_acm_lock);
                }
                zeroBuf(packed, sizeof(packed));
                zeroBuf(secret, sizeof(secret));
            } else {
                args->scalarOutputCount = 0;
                rc = kAksBadArg;
            }
            break;
        }
        case kSelGetSystem: {
            if (args->scalarOutputCount < 1 || !args->scalarOutput) { rc = kIOReturnBadArgument; break; }
            if (__atomic_load_n(&g_sys_loaded, __ATOMIC_ACQUIRE) == 0u &&
                isKeybagdCaller() &&
                __atomic_load_n(&g_sys_probed_by_keybagd, __ATOMIC_ACQUIRE) == 0u) {
                __atomic_store_n(&g_sys_probed_by_keybagd, 1u, __ATOMIC_RELEASE);
                rc = kAksNotFound;
                break;
            }
            __atomic_store_n(&g_sys_loaded, 1u, __ATOMIC_RELEASE);
            args->scalarOutput[0] = kSystemHandle;
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelLockState: {
            if (args->scalarInputCount == 1 && args->scalarOutputCount == 1 && args->scalarOutput) {
                uint64_t h = args->scalarInput[0];
                if (g_aks_lock) IOLockLock(g_aks_lock);
                struct KeybagSlot *slot = getBagSlotLocked(h);
                if (slot) {
                    args->scalarOutput[0] = enuma_pkb_get_lock_state(&slot->kb);
                    rc = kIOReturnSuccess;
                } else {
                    rc = kAksNotFound;
                }
                if (g_aks_lock) IOLockUnlock(g_aks_lock);
            } else {
                rc = kIOReturnBadArgument;
            }
            break;
        }
        case kSelDeviceState:
        case kSelExtendedDeviceState: {
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0) { rc = kIOReturnBadArgument; break; }
            uint8_t der[160];
            uint32_t sls;
            if (g_aks_lock) IOLockLock(g_aks_lock);
            struct KeybagSlot *slot = (args->scalarInputCount == 1 && args->scalarInput)
                ? getBagSlotLocked(args->scalarInput[0])
                : nullptr;
            sls = enuma_pkb_get_sls(slot ? &slot->kb : &g_kb);
            if (g_aks_lock) IOLockUnlock(g_aks_lock);
            size_t n = native_aks_encode_state(der, sizeof der, sls);
            if (!n) { rc = kIOReturnNoSpace; break; }
            rc = writeOutput(args, der, n);
            break;
        }
        case kSelWrapKey: rc = wrapKey(args); break;
        case kSelUnwrapKey: rc = unwrapKey(args); break;
        case kSelBagUuid: rc = bagUuid(args); break;
        case kSelGeneration: {
            if (args->scalarInputCount < 1 || !args->scalarOutput || args->scalarOutputCount != 1) { rc = kIOReturnBadArgument; break; }
            uint64_t h = args->scalarInput[0];
            if (g_aks_lock) IOLockLock(g_aks_lock);
            struct KeybagSlot *slot = getBagSlotLocked(h);
            args->scalarOutput[0] = slot ? slot->kb.generation : g_kb.generation;
            if (g_aks_lock) IOLockUnlock(g_aks_lock);
            rc = kIOReturnSuccess;
            break;
        }
        default: break;
        }
        native_aks_call(selector, (int32_t)rc);
        if (emitState) broadcastAksEvent(kAksMsgStateChanged);
        if (emitFirst) broadcastAksEvent(kAksMsgFirstUnlock);
        return rc;
    }
};
OSDefineMetaClassAndStructors(AppleKeyStoreUserClient, IOUserClient)

class AppleKeyStore final : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore)
    IOReturn open(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) {
        if (out) *out = nullptr;
        if (!native_aks_state_enabled() || !out) { native_keyevents_open_refused(); return kIOReturnNotReady; }
        AppleKeyStoreUserClient *client = new AppleKeyStoreUserClient;
        if (!client) return kIOReturnNoMemory;
        if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
            client->release(); return kIOReturnError;
        }
        if (!client->start(this)) { client->detach(this); client->release(); return kIOReturnError; }
        ensureLocks();
        ensureKeybagInit();
        native_aks_opened();
        *out = client;
        return kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        ensureLocks();
        ensureKeybagInit();
        // Ensure IODeviceTree:/defaults advertises no-effaceable-storage so keybagd saves systembag.kb to disk.
        if (IORegistryEntry *defaults = IORegistryEntry::fromPath("/defaults", gIODTPlane)) {
            if (!defaults->getProperty("no-effaceable-storage")) {
                const uint32_t kOne = 1u;
                OSData *d = OSData::withBytes(&kOne, sizeof(kOne));
                if (d) {
                    defaults->setProperty("no-effaceable-storage", d);
                    d->release();
                }
            }
            defaults->release();
        }
        g_aks_service = this;
        setName("Native keystore state service");
        if (!setProperty("NativeKeyStoreEvents", true) ||
            !setProperty("KeyOperationsAvailable", true)) {
            g_aks_service = nullptr;
            IOService::stop(provider);
            return false;
        }
        // Publish sibling AppleCredentialManager (MiniACM) in the same TU so __DATA,__mod_init_func stays 8B.
        if (!g_acm_service) {
            AppleCredentialManager *acm = new AppleCredentialManager;
            if (acm) {
                if (acm->init() && acm->attach(provider) && acm->start(provider)) {
                    // retained by registry
                } else {
                    acm->detach(provider);
                    acm->release();
                }
            }
        }
        registerService();
        return true;
    }
    void stop(IOService *provider) override {
        if (g_aks_service == this) g_aks_service = nullptr;
        IOService::stop(provider);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override {
        return open(t, s, type, p, out);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override {
        return open(t, s, type, nullptr, out);
    }
};
OSDefineMetaClassAndStructors(AppleKeyStore, IOService)
static struct enuma_faceid_state g_faceid_core = {};

extern "C" void enuma_faceid_get_diag(uint32_t out[4]) {
    if (!out) return;
    out[0] = g_faceid_core.enabled;
    out[1] = enuma_faceid_lockout_state(&g_faceid_core);
    out[2] = g_faceid_core.has_template;
    out[3] = g_faceid_core.fail_count;
}

extern "C" IOService *native_keyevents_allocate(void) { return new AppleKeyStore; }
