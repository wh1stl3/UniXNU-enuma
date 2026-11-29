// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the frozen production command/UTRD path with synthetic MMIO only.
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <openssl/evp.h>

#include "../../candidates/shengufs-r64-source-20261129/Source/headers/RootTransportLayout.h"
#include "../../candidates/shengufs-r64-source-20261129/Source/headers/TransferPoll.h"

using IOReturn = int;
enum { kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnNotReady = 2,
       kIOReturnBusy = 3, kIOReturnIOError = 4, kIOReturnTimeout = 5, kIOReturnError = 6 };
enum { kMicrosecondScale = 1 };
struct Host {
  uintptr_t hc = 0;
  uint8_t *virt = nullptr;
  uint64_t phys = 0;
  void *lock = nullptr;
  bool ready = false, poisoned = false;
} gHost;
struct Diagnostic {
  uint32_t command = 0, type = 0, lun = 0, opcode = 0, scsi = 0, response = 0, protocol = 0;
  uint32_t residual = 0, sense = 0, polls = 0, dbSeen = 0, isSeen = 0, ocs = 0, result = 0;
  uint64_t lba = 0;
} gRootDiagnostic;

alignas(64) static uint8_t arena[kDmaBytes];
struct Step {
  std::array<uint8_t, 512> rsp = {};
  uint8_t opcode = 1, idn = 0, index = 0;
  uint32_t ocs = 0;
  bool timeout = false;
};
static std::vector<Step> steps;
static unsigned submitted;
static uint32_t doorbell;
static uint64_t ticks;

static IOReturn recordTransport (IOReturn status, uint32_t ocs)
{
  gRootDiagnostic.result = status;
  gRootDiagnostic.ocs = ocs;
  return status;
}
static uint32_t read32 (uintptr_t, unsigned offset)
{
  assert (offset == 0x58 || offset == 0x20);
  return offset == 0x58 ? doorbell : 0;
}
static void cacheInvalidate (const void *, size_t) {}
static void cacheCivac (const void *, size_t) {}
static uint64_t mach_absolute_time () { return ticks; }
static void IODelay (unsigned) { ticks += 100000; }
static void clock_interval_to_deadline (uint32_t interval, int, uint64_t *deadline)
{
  *deadline = ticks + interval;
}
static void IOLockLock (void *) { assert (false); }
static void IOLockUnlock (void *) { assert (false); }

static void hostWrite (unsigned offset, uint32_t value)
{
  if (offset == 0x20) { assert (value == 1); return; }
  assert (offset == 0x58 && value == 1 && submitted < steps.size ());
  const Step &step = steps[submitted++];
  auto *words = reinterpret_cast<uint32_t *> (arena);
  const uint8_t *req = arena + kUcdOffset;
  // Assert the actual UTRD, zero PRDT and every request-header byte on each query.
  assert (words[0] == 0x10000000U);
  assert (words[6] == ((512U >> 2) | ((kRspOffset >> 2) << 16)));
  assert ((words[7] & 0xffffU) == 0);
  for (unsigned i = 0; i < 16; ++i) assert (arena[kUcdOffset + kPrdtOffset + i] == 0);
  std::array<uint8_t, 32> expected = {};
  expected[0] = 0x16; expected[3] = 1; expected[5] = 1;
  expected[12] = step.opcode; expected[13] = step.idn; expected[14] = step.index;
  if (step.opcode == 1) expected[19] = 0xff;
  assert (std::memcmp (req, expected.data (), expected.size ()) == 0);
  doorbell = step.timeout ? 1 : 0;
  if (!step.timeout) {
    std::memcpy (arena + kUcdOffset + kRspOffset, step.rsp.data (), step.rsp.size ());
    words[2] = step.ocs;
  }
}

#include "../../candidates/shengufs-r64-source-20261129/Source/headers/RootCommands.h"
#include "../../candidates/ufs-media-identity-20261129/RootMediaIdentity.h"
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC && !NATIVE_UFS_OBSERVATION_ONLY
#include "../../candidates/ufs-media-identity-20261129/MediaProbeEntry.h"
#endif

#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
static std::vector<uint8_t> shaInput;
static int fixtureSha256 (const void *input, size_t len, uint8_t out[32])
{
  const auto *data = static_cast<const uint8_t *> (input);
  shaInput.assign (data, data + len);
  unsigned written = 0;
  return EVP_Digest (data, len, out, &written, EVP_sha256 (), nullptr) == 1 && written == 32;
}
static int failingSha256 (const void *, size_t, uint8_t[32]) { return 0; }

static void reset ()
{
  std::memset (arena, 0, sizeof (arena));
  gHost = Host {};
  gHost.virt = arena;
  gHost.phys = 0x100000;
  gHost.ready = true;
  gRootDiagnostic = Diagnostic {};
  submitted = 0; doorbell = 0; ticks = 0;
  steps.clear (); shaInput.clear ();
}

static std::vector<uint8_t> device (uint8_t index = 42, unsigned length = 0x1a)
{
  std::vector<uint8_t> d (length);
  d[0] = static_cast<uint8_t> (length);
  d[1] = 0;
  if (length >= 0x1a) {
    d[0x10] = 0x03; d[0x11] = 0x10; d[0x16] = index;
    d[0x18] = 0x01; d[0x19] = 0x23;
  }
  return d;
}
static std::vector<uint8_t> serial ()
{
  return { 0x0a, 0x05, 0x4f, 0x60, 0x00, 0x00, 0x00, 0x58, 0x00, 0x20 };
}
static Step response (uint8_t idn, uint8_t index, const std::vector<uint8_t> &data)
{
  Step step;
  step.idn = idn; step.index = index;
  step.rsp[0] = 0x36; step.rsp[3] = 1; step.rsp[5] = 1;
  step.rsp[12] = 1; step.rsp[13] = idn; step.rsp[14] = index;
  step.rsp[10] = static_cast<uint8_t> (data.size () >> 8);
  step.rsp[11] = static_cast<uint8_t> (data.size ());
  step.rsp[18] = step.rsp[10]; step.rsp[19] = step.rsp[11];
  assert (data.size () <= 480);
  if (!data.empty ()) std::memcpy (step.rsp.data () + 32, data.data (), data.size ());
  return step;
}
static void pair (uint8_t index = 42)
{
  steps.push_back (response (0, 0, device (index)));
  steps.push_back (response (5, index, serial ()));
}
static void unchangedOnFailure (unsigned calls)
{
  UfsMediaIdentity output;
  std::memset (&output, 0xa5, sizeof (output));
  UfsMediaIdentity before = output;
  assert (hostInspectMediaIdentity (fixtureSha256, &output) != kIOReturnSuccess);
  assert (submitted == calls);
  assert (std::memcmp (&output, &before, sizeof (output)) == 0);
  assert (shaInput.empty ());
}

static void testSuccess ()
{
  const uint8_t digest[32] = {
    0x04,0x18,0x69,0x1e,0x93,0x4b,0x21,0xc8,0xf8,0xc3,0x6b,0x64,0x21,0xd5,0x46,0xea,
    0x1c,0x25,0x3c,0xd4,0x40,0x93,0x98,0x17,0xaf,0xaf,0xc6,0xcc,0x94,0xa7,0xfd,0x34
  };
  for (uint8_t index : {uint8_t (0), uint8_t (42)}) {
    reset (); pair (index);
    UfsMediaIdentity out = {};
    assert (hostInspectMediaIdentity (fixtureSha256, &out) == kIOReturnSuccess);
    assert (submitted == 2 && out.serialIndex == index && out.specVersion == 0x0310);
    assert (out.manufacturerId == 0x0123 && out.serialLength == serial ().size ());
    assert (std::memcmp (out.serialDescriptor, serial ().data (), serial ().size ()) == 0);
    assert (std::memcmp (out.mediaIDHash, digest, sizeof (digest)) == 0);
    std::vector<uint8_t> input = { 'E','N','U','U','F','S','0','1',0x01,0x23 };
    const auto s = serial ();
    input.insert (input.end (), s.begin (), s.end ());
    assert (shaInput == input);
  }
  reset ();
  std::vector<uint8_t> largest (254, 0x41);
  largest[0] = 254; largest[1] = 5;
  steps.push_back (response (0, 0, device (255)));
  steps.push_back (response (5, 255, largest));
  UfsMediaIdentity out = {};
  assert (hostInspectMediaIdentity (fixtureSha256, &out) == kIOReturnSuccess);
  assert (out.serialLength == 254 && std::memcmp (out.serialDescriptor, largest.data (), 254) == 0);
  assert (shaInput.size () == 264);
  reset ();
  steps.push_back (response (0, 0, device (7, 255)));
  steps.push_back (response (5, 7, { 4, 5, 0, 'A' }));
  assert (hostInspectMediaIdentity (fixtureSha256, &out) == kIOReturnSuccess);
  assert (out.serialIndex == 7 && out.serialLength == 4 && submitted == 2);
  reset (); pair ();
  std::memset (&out, 0xa5, sizeof (out));
  UfsMediaIdentity before = out;
  assert (hostInspectMediaIdentity (failingSha256, &out) == kIOReturnError);
  assert (submitted == 2 && std::memcmp (&out, &before, sizeof (out)) == 0);
}

static void testFirstResponseFailures ()
{
  // Each corruption must stop before the string query.
  const std::array<std::pair<unsigned, uint8_t>, 15> fields = {{
    {0,0x20}, {2,1}, {3,2}, {5,0x81}, {6,0xfc}, {7,1}, {8,1},
    {10,1}, {11,0x19}, {12,3}, {13,5}, {14,1}, {15,1}, {19,0x19}, {32,0x19}
  }};
  for (auto field : fields) {
    reset (); pair (); steps[0].rsp[field.first] = field.second; unchangedOnFailure (1);
  }
  reset (); pair (); steps[0].rsp[33] = 5; unchangedOnFailure (1);
  for (unsigned len : {2U, 0x18U, 0x19U}) {
    reset (); steps.push_back (response (0, 0, device (42, len)));
    steps.push_back (response (5, 42, serial ())); unchangedOnFailure (1);
  }
  for (auto shortData : std::vector<std::vector<uint8_t>> { {}, {1} }) {
    reset (); steps.push_back (response (0, 0, shortData));
    steps.push_back (response (5, 42, serial ())); unchangedOnFailure (1);
  }
  reset (); pair (); steps[0].ocs = 1; unchangedOnFailure (1);
  reset (); pair (); steps[0].timeout = true; unchangedOnFailure (1);
  assert (gHost.poisoned && !gHost.ready);
}

static void testSecondResponseFailures ()
{
  const std::array<std::pair<unsigned, uint8_t>, 15> fields = {{
    {0,0x20}, {2,1}, {3,2}, {5,0x81}, {6,0xfc}, {7,1}, {8,1},
    {10,1}, {11,9}, {12,3}, {13,0}, {14,43}, {15,1}, {19,9}, {32,9}
  }};
  for (auto field : fields) {
    reset (); pair (); steps[1].rsp[field.first] = field.second; unchangedOnFailure (2);
  }
  reset (); pair (); steps[1].ocs = 1; unchangedOnFailure (2);
  reset (); pair (); steps[1].timeout = true; unchangedOnFailure (2);
  assert (gHost.poisoned && !gHost.ready);
  std::vector<uint8_t> oddMaximum (255, 'A');
  oddMaximum[0] = 255; oddMaximum[1] = 5;
  reset (); steps.push_back (response (0, 0, device (42)));
  steps.push_back (response (5, 42, oddMaximum)); unchangedOnFailure (2);
  for (auto raw : std::vector<std::vector<uint8_t>> {
      {2,5}, {3,5,0}, {4,0,0,0x41}, {4,5,0,0}, {4,5,0,0x20},
      {6,5,0,0x30,0,0x30}, {6,5,0,0,0,0x30}, {4,5,0xff,0xff},
      {8,5,0,0x6e,0,0x2f,0,0x61} }) {
    reset (); steps.push_back (response (0, 0, device (42)));
    steps.push_back (response (5, 42, raw)); unchangedOnFailure (2);
  }
  // Explicit placeholder with outer spaces and mixed case.
  std::vector<uint8_t> unknown = { 0,5 };
  for (char c : std::string (" uNkNoWn ")) { unknown.push_back (0); unknown.push_back (c); }
  unknown[0] = static_cast<uint8_t> (unknown.size ());
  reset (); steps.push_back (response (0, 0, device (42)));
  steps.push_back (response (5, 42, unknown)); unchangedOnFailure (2);
}

static void testCapacityAndEntry ()
{
  reset (); pair ();
  uint8_t output[4] = { 0xaa, 0xaa, 0xaa, 0xaa };
  unsigned length = 77;
  assert (hostReadIdentityDescriptor (0, 0, output, sizeof (output), &length) != kIOReturnSuccess);
  assert (submitted == 1 && length == 77 && output[0] == 0xaa && output[3] == 0xaa);
  reset (); pair ();
  steps[0].rsp[10] = 2; steps[0].rsp[11] = 0;
  steps[0].rsp[18] = 2; steps[0].rsp[19] = 0;
  unchangedOnFailure (1); // exceeds 512-byte response slot including header
  reset (); pair (); gHost.ready = false; unchangedOnFailure (0);
  reset (); pair ();
  UfsMediaIdentity result = {};
  assert (hostInspectMediaIdentity (nullptr, &result) == kIOReturnBadArgument && submitted == 0);
  assert (hostInspectMediaIdentity (fixtureSha256, nullptr) == kIOReturnBadArgument && submitted == 0);
}

#if !NATIVE_UFS_OBSERVATION_ONLY
static void testProductionEntry ()
{
  using namespace EnumaMediaProbe;
  const char *valid = "-v native-ufs-root=1 enuma-media-id=1";
  for (const char *off : {"native-ufs-root=1", "native-ufs-probe=13 enuma-media-id=0"}) {
    reset ();
    assert (request (off) == Mode::Off);
    assert (!terminal (request (off), true, [] { assert (false); }, [] { assert (false); }));
    assert (!submitted);
  }
  for (const char *extra : {"native-ufs-probe=12", "native-ufs-probe=13", "native-ufs-probe=0",
      "native-ufs-root=1", "native-ufs-observe-reuse=1", "native-ufs-enuma-read=1",
      "sheng-data-persist=1", "sheng-data-persist=2", "sheng-data-reset=1",
      "sheng-log=1", "native-ufs-diagnostics=1", "enuma-media-id=0"}) {
    std::string args = std::string (valid) + " " + extra;
    assert (request (args.c_str ()) == Mode::Refuse);
  }
  assert (request ("enuma-media-id") == Mode::Refuse);
  assert (request ("enuma-media-id=01 native-ufs-root=1") == Mode::Refuse);
  assert (request ("enuma-media-id=1 native-ufs-root=2") == Mode::Refuse);
  assert (request ("enuma-media-id=1 native-ufs-root=1 sheng-data-persist=0") == Mode::Run);
  reset ();
  unsigned unavailable = 0;
  assert (terminal (request (valid), false, [] { assert (false); }, [&] { ++unavailable; }));
  assert (unavailable == 1 && !submitted);
  for (unsigned variant = 0; variant < 4; ++variant) {
    reset (); pair ();
    if (variant == 1) steps[0].rsp[6] = 0xfc;
    if (variant >= 2) steps[variant - 2].timeout = true;
    auto *backing = gHost.virt;
    assert (terminal (request (valid), true, [&] {
      UfsMediaIdentity result {};
      assert ((hostInspectMediaIdentity (fixtureSha256, &result) == kIOReturnSuccess) == (variant == 0));
    }, [] { assert (false); }));
    assert (submitted == (variant == 1 || variant == 2 ? 1 : 2));
    assert (gHost.virt == backing && gHost.poisoned == (variant >= 2));
    if (variant >= 2) assert (!gHost.ready && doorbell == 1);
  }
}

static void testLegacyQuery ()
{
  for (uint8_t opcode : {uint8_t (3), uint8_t (5)}) {
    reset ();
    Step s = response (2, 0, { 2, 5 });
    s.opcode = opcode; s.rsp[12] = opcode;
    steps.push_back (s);
    uint32_t value = 0x12345678;
    assert (hostQueryRead (opcode, 2, &value) != kIOReturnSuccess);
    assert (value == 0x12345678 && submitted == 1);
    reset ();
    s = response (2, 0, {});
    s.opcode = opcode; s.rsp[12] = opcode;
    s.rsp[20] = 0x12; s.rsp[21] = 0x34; s.rsp[22] = 0x56; s.rsp[23] = 0x78;
    steps.push_back (s);
    value = 0;
    assert (hostQueryRead (opcode, 2, &value) == kIOReturnSuccess);
    assert (value == 0x12345678 && submitted == 1);
  }
  reset ();
  uint32_t value = 0;
  assert (hostQueryRead (1, 0, &value) == kIOReturnBadArgument && submitted == 0);
}
#endif
#endif

int main ()
{
#if NATIVE_UFS_MEDIA_IDENTITY_DIAGNOSTIC
  testSuccess ();
  testFirstResponseFailures ();
  testSecondResponseFailures ();
  testCapacityAndEntry ();
#if !NATIVE_UFS_OBSERVATION_ONLY
  testLegacyQuery ();
  testProductionEntry ();
#endif
  std::puts ("synthetic media identity and transport: OK");
#else
  std::puts ("media identity diagnostic: disabled");
#endif
}
