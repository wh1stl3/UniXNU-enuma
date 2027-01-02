// SPDX-License-Identifier: BSD-2-Clause
// The cellular bridge: the IOKit side of Apple's PCIe baseband (AppleBaseband, AppleBasebandPCIControl and one
// AppleBasebandPCIInterface per channel, with the user-client classes the sandbox knows them by) over this SoC's modem. ABM and
// BBUpdater talk to these as to an MHI modem; the QMUX channels go to the modem's QMI services over QRTR (coachz_bb_qmux.h), the
// sahara channel is answered by a device end that reads and drops the firmware it is offered (coachz_bb_sahara.h), and the board
// methods are answered by coachz_bb_control.h. Started only with /chosen/coachz-baseband (tools/xnu_screen.py --baseband).
//
// Threads: the Wi-Fi thread owns QRTR (bsd/dev/coachz_wifi.c): it hands modem messages to coachz_baseband_qrtr and sends what
// coachz_baseband_poll gives it. User threads only queue. One lock covers the bridge state and the queues; user memory is copied
// outside it, and asynchronous reads complete on a thread call.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>

#include "coachz_bb_qmux.h"
#include "coachz_bb_sahara.h"
#include "coachz_bb_control.h"
#include "coachz_bb_channels.h"
#include "EnumaBbData.h"
#include "coachz_bb_pdp.h"
#include "coachz_bb_esim.h"

extern "C" void enuma_bb_request_online_recovery(void) __attribute__((weak_import));

#define BB_FRAME_MAX (64u * 1024u)       // one read or write: a QMUX frame, a SAHARA packet or a READ_DATA answer
// Frames waiting for ABM, per channel. At boot the 53 clients' registrations and indications arrive faster than ABM reads; with 64 the
// queue overflowed every boot (5 to 22 frames), a lost VOICE answer made CommCenter reset the baseband (ATCS_TIMEOUT) and lost UIM and
// NAS frames left the SIM and registration state stale until the SIM was reinserted. A dropped frame is a lost answer: keep room.
#define BB_QUEUE 1024u
#define BB_READS 8u                      // asynchronous reads waiting for a frame, per channel
#define BB_TX 256u                       // QMI messages waiting for the baseband thread
#define BB_SYNC_READ_SECONDS 30u

// Which SAHARA images the device end asks for. SBL1 (Qualcomm image id 0x15) is the first image a boot loader requests; the rest of
// a Mav16 boot (rpm, tz, apps, acdb, mba, qdsp6sw in the bbfw) follow once BBUpdater's log shows how it takes this one.
static const uint32_t bb_sahara_images[] = { 0x15 };

namespace {
struct bb_frame { uint32_t len; uint8_t *data; };
struct bb_read { OSAsyncReference64 reference; IOMemoryDescriptor *memory; uint32_t len; void *owner; };
struct bb_channel {
  bb_frame frames[BB_QUEUE];
  uint32_t head, count;
  bb_read reads[BB_READS];
  uint32_t reads_waiting;
  void *owner;
  uint32_t opens, frames_in, frames_out, frames_dropped, bytes_in, bytes_out;
};
struct bb_tx { uint32_t local_port, node, port, len; uint8_t *data; };
}

static IOLock *bb_lock;
static thread_call_t bb_complete_call;
static struct cbq_bridge bb_qmux;
static struct cbs_device bb_sahara;
static struct cbc_state bb_control;
static bb_channel bb_ch[CBH_PUBLISHED];
static bb_tx bb_txq[BB_TX];
static uint32_t bb_tx_head, bb_tx_count, bb_tx_dropped, bb_cc_qrtr_rx;
static uint32_t g_cc_nas_reg = 0, g_cc_nas_rat = 0;
static int32_t g_enuma_bb_rat = 0;
static uint32_t g_enuma_bb_rat_reads = 0;
static uint16_t g_cc_plmn_mcc = 0u, g_cc_plmn_mnc = 0u; /* RAM-only, NEVER logged (zero PII) */
static uint32_t g_cc_nas_4d_lte = 0, g_cc_nas_4d_nr = 0;
static uint32_t g_cc_nas_4f_lte = 0, g_cc_nas_4f_nr = 0;
static uint32_t g_cc_wds_start = 0, g_cc_wds_err = 0;
static uint32_t g_cc_nas_fix_cnt = 0, g_cc_nas_4d_cnt = 0;
static uint64_t g_cc_nas_4d_tlvs = 0;
static uint32_t g_cc_wms_tx = 0, g_cc_wms_rx = 0;
struct cc_qmi_hist_entry { uint8_t type; uint16_t msg; uint16_t err; };
static cc_qmi_hist_entry g_cc_wds_hist[12], g_cc_wms_hist[12];
static uint32_t g_cc_wds_hidx = 0, g_cc_wms_hidx = 0;
static inline void cc_hist_rec(cc_qmi_hist_entry *ring, uint32_t *idx, const uint8_t *sdu, uint32_t n)
{
  if (!cbd_sdu_ok(sdu, n)) return;
  const uint16_t msg = cbd_rd16(sdu + 3);
  const uint16_t err = (sdu[0] == 2u) ? cbd_error(sdu, n) : 0u;
  const uint32_t i = (*idx)++ % 12u;
  ring[i].type = sdu[0];
  ring[i].msg = msg;
  ring[i].err = err;
}
static void (*bb_send)(uint32_t local_port, uint32_t node, uint32_t port, const void *message, uint32_t length);
static void (*bb_del_client)(uint32_t local_port);
static int bb_published;
static uint32_t bb_private_seen[64], bb_private_count, bb_ctl_logged;
static uint8_t bb_out[BB_FRAME_MAX];     // answers built under the lock
static struct cbp_client bb_pdp_clients[CBQ_MAX_CLIENTS];
static uint32_t bb_pdp_owners[CBQ_MAX_CLIENTS];
static struct cbd_setup bb_data;         // the data port setup ModemManager runs for IPA (coachz_bb_data.h)
static int bb_data_slot[2] = { -1, -1 }; // the bridge's own DPM and WDA clients
static uint32_t bb_endpoint_fixes, bb_activations;
static uint8_t bb_fix[2048];
static struct cbe bb_esim;
static int bb_esim_slot = -1;
static bb_tx bb_uim_held[BB_TX];
static uint32_t bb_uim_head, bb_uim_count;
static uint8_t bb_uim_cid[BB_TX];
static uint8_t *bb_esim_in, *bb_esim_resp;
#define BB_ESIM_BYTES (1024u * 1024u)

static uint32_t bb_now_ms(void)
{
  uint64_t ticks, ns;
  clock_get_uptime(&ticks);
  absolutetime_to_nanoseconds(ticks, &ns);
  return (uint32_t)(ns / 1000000u);
}

extern "C" {
int coachz_baseband_enabled(void);
void coachz_baseband_configure(void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), void (*del_client)(uint32_t));
void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port);
void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port);
int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t src_port, const void *body, uint32_t size);
void coachz_baseband_poll(void);
uint32_t enuma_bb_cc_poll(void);
void coachz_baseband_report(unsigned second);
}

// ------------------------------------------------------------------ device tree
static OSData *bb_chosen(const char *path, const char *key)
{
  IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
  if (!entry) return nullptr;
  OSData *value = OSDynamicCast(OSData, entry->getProperty(key));
  if (value) value->retain();
  entry->release();
  return value;
}

extern "C" int coachz_baseband_enabled(void)
{
  static int cached = -1;
  if (cached < 0) {
    OSData *value = bb_chosen("/chosen", "coachz-baseband");
    uint32_t on = 0;
    if (value && value->getLength() == 4) memcpy(&on, value->getBytesNoCopy(), 4);
    OSSafeReleaseNULL(value);
    uint32_t boot_cc = 0;
    if (!on && PE_parse_boot_argn("enuma-bb-cc", &boot_cc, sizeof(boot_cc)) && boot_cc != 0) on = 1;
    cached = on != 0;
  }
  return cached;
}

#define ENUMA_MAV20_CHIP_ID 0x000E50E1u

static volatile uint32_t g_bb_bhi_reg_mask = 0;
static volatile uint32_t g_bb_sah_max_st = 0, g_bb_sah_wlen = 0, g_bb_sah_w0 = 0, g_bb_sah_w1 = 0;
static volatile uint32_t g_bb_pbl_simg = 0, g_bb_pbl_simg_bytes = 0;
static volatile uint32_t g_bb_sah_sel_mask = 0, g_bb_sah_rd_calls = 0, g_bb_sah_rd_err = 0, g_bb_iface_unsup = 0;

static int enuma_bb_mav20_enabled(void)
{
  static int cached = -1;
  if (cached < 0) {
    uint32_t on = 0;
    (void)PE_parse_boot_argn("enuma-bb-mav20", &on, sizeof(on));
    cached = on != 0;
  }
  return cached;
}

static inline uint32_t enuma_bb_chip_id(void)
{
  return enuma_bb_mav20_enabled() ? ENUMA_MAV20_CHIP_ID : CBS_CHIP_ID;
}

// 21H461 BBUEUR20Loader @ 0x4ae3463 unfused OEMPkHash (48 bytes)
static const uint8_t kMav20UnfusedPkHash[48] = {
  0xd4, 0x0e, 0xee, 0x56, 0xf3, 0x19, 0x46, 0x65, 0x57, 0x41, 0x09, 0xa3, 0x92, 0x67, 0x72, 0x4a,
  0xe7, 0x94, 0x41, 0x34, 0xcd, 0x53, 0xcb, 0x76, 0x7e, 0x29, 0x3d, 0x3c, 0x40, 0x49, 0x79, 0x55,
  0xbc, 0x8a, 0x45, 0x19, 0xff, 0x99, 0x2b, 0x03, 0x1f, 0xad, 0xc6, 0x35, 0x50, 0x15, 0xac, 0x87
};

static void enuma_bb_read_register(uint32_t reg, uint8_t *out, uint32_t size)
{
  if (!enuma_bb_mav20_enabled()) {
    cbs_read_register(reg, out, size);
    return;
  }
  memset(out, 0, size);
  if (reg == 0u && size >= 4u) {
    cbs_put32(out, CBS_SERIAL);
  } else if (reg == 3u && size >= 8u) {
    cbs_put32(out + 4, ENUMA_MAV20_CHIP_ID);
  } else if (reg == 4u) {
    memcpy(out, kMav20UnfusedPkHash, size < sizeof(kMav20UnfusedPkHash) ? size : sizeof(kMav20UnfusedPkHash));
  }
}

// ------------------------------------------------------------------ queues (bb_lock held)
static void bb_complete(thread_call_param_t, thread_call_param_t);

static void bb_init(void)
{
  if (bb_lock) return;
  bb_lock = IOLockAlloc();
  bb_complete_call = thread_call_allocate(bb_complete, nullptr);
  cbq_init(&bb_qmux);
  bb_esim_in = static_cast<uint8_t *>(IOMallocData(BB_ESIM_BYTES));
  bb_esim_resp = static_cast<uint8_t *>(IOMallocData(BB_ESIM_BYTES));
  cbe_init(&bb_esim, bb_esim_in, bb_esim_in ? BB_ESIM_BYTES : 0,
           bb_esim_resp, bb_esim_resp ? BB_ESIM_BYTES : 0);
  // Read-only eUICC answers (coachz_bb_esim.h): preserve 16 KiB per entry.
  const uint32_t cache_bytes = CBE_CACHE_ENTRIES * 16384u;
  uint8_t *cache = static_cast<uint8_t *>(IOMallocData(cache_bytes));
  cbe_set_cache(&bb_esim, cache, cache ? cache_bytes : 0);
  cbc_init(&bb_control);
  cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
}

// Probe: QMI header fields of each message (service, type, message, transaction, length, QMI error), never TLV contents, so no APN,
// ICCID, APDU or address reaches the log. UIM, VINYL and WDS print every message; other services the first 6 of a kind, then each
// power of two. A budget keeps the log ring from filling; the periodic report says how many lines it held back.
#define BB_TRACE_KINDS 512u
#define BB_TRACE_BUDGET 6000u
static uint64_t bb_trace_key[BB_TRACE_KINDS];
static uint32_t bb_trace_count[BB_TRACE_KINDS], bb_trace_lines, bb_trace_held;
static void bb_trace(const char *dir, uint32_t channel, uint32_t service, uint32_t cid, const uint8_t *sdu, uint32_t n)
{
  if (!service || n < 7u) return;   // CTL has its own SDU layout and its own lines
  const uint32_t type = sdu[0], txn = cbd_rd16(sdu + 1), message = cbd_rd16(sdu + 3);
  const uint32_t error = type == 2u ? (cbd_sdu_ok(sdu, n) ? cbd_error(sdu, n) : 0xfffeu) : 0u;
  const uint64_t key = 1u + ((uint64_t)((uint32_t)dir[0] << 8 | (uint32_t)dir[4]) << 48 |(uint64_t)service << 40 | (uint64_t)type << 32 |
    (uint64_t)message << 16 | error);
  uint32_t count = 0;
  for (uint32_t i = 0, at = (uint32_t)(key * 0x9e3779b97f4a7c15ull >> 55) % BB_TRACE_KINDS; i < BB_TRACE_KINDS; i++, at = (at + 1) % BB_TRACE_KINDS) {
    if (bb_trace_key[at] != key && bb_trace_key[at]) continue;
    bb_trace_key[at] = key;
    count = ++bb_trace_count[at];
    break;
  }
  const bool always = service == CBE_SVC_UIM || service == CBE_SVC_VINYL || service == CBD_SVC_WDS;
  if (!always && count > 6u && (count & (count - 1u))) return;
  static int bb_trace_on = -1;
  if (bb_trace_on < 0) {
    uint32_t v = 0u;
    bb_trace_on = (PE_parse_boot_argn("enuma-bb-trace", &v, sizeof(v)) && v != 0u) ? 1 : 0;
  }
  if (bb_trace_on == 0) { bb_trace_held++; return; }
  if (bb_trace_lines >= BB_TRACE_BUDGET) { bb_trace_held++; return; }
  bb_trace_lines++;
  printf("COACHZ qmi: %s ch %u svc 0x%x cid %u type %u msg 0x%x txn %u len %u err 0x%x n %u t %u\n",
         dir, channel, service, cid, type, message, txn, n, error, count, bb_now_ms());
}
// A QMUX frame (I/F type 1, length, flags, service, client id, then the SDU).
static void bb_trace_frame(const char *dir, uint32_t channel, const uint8_t *frame, uint32_t len)
{
  if (len >= CBQ_HDR + 7u && frame[0] == 1u) bb_trace(dir, channel, frame[4], frame[5], frame + CBQ_HDR, len - CBQ_HDR);
}

static void bb_push(uint32_t channel, const uint8_t *data, uint32_t len)
{
  if (channel == CBH_QMUX1 || channel == CBH_QMUX2) bb_trace_frame("to-host", channel == CBH_QMUX1 ? 1u : 2u, data, len);
  bb_channel *c = &bb_ch[channel];
  uint8_t *copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
  if (!copy || c->count == BB_QUEUE) {
    if (copy) IOFreeData(copy, len);
    // Probe: which answer was lost (header fields only).
    if (c->frames_dropped < 32u)
      printf("COACHZ baseband: dropped frame for ABM on channel %u (%s, %u queued, %u bytes) svc 0x%x type %u msg 0x%x\n", channel,
             copy ? "queue full" : "no memory", c->count, len, len > 4 ? data[4] : 0u, len > CBQ_HDR ? data[CBQ_HDR] : 0u,
             len > CBQ_HDR + 4 ? (uint32_t)(data[CBQ_HDR + 3] | data[CBQ_HDR + 4] << 8) : 0u);
    c->frames_dropped++;
    return;
  }
  memcpy(copy, data, len);
  c->frames[(c->head + c->count++) % BB_QUEUE] = { len, copy };
  c->frames_out++;
  c->bytes_out += len;
  IOLockWakeup(bb_lock, c, false);
  if (c->reads_waiting && bb_complete_call) thread_call_enter(bb_complete_call);
}

static bb_frame bb_pop(uint32_t channel)
{
  bb_channel *c = &bb_ch[channel];
  bb_frame f = { 0, nullptr };
  if (!c->count) return f;
  f = c->frames[c->head];
  c->head = (c->head + 1) % BB_QUEUE;
  c->count--;
  return f;
}

static void bb_flush(uint32_t channel)
{
  for (bb_frame f = bb_pop(channel); f.data; f = bb_pop(channel)) IOFreeData(f.data, f.len);
}

// A QMI message for the modem, sent by the Wi-Fi thread from coachz_baseband_poll.
static void bb_queue_tx(uint32_t local_port, uint32_t node, uint32_t port, const uint8_t *data, uint32_t len)
{
  uint8_t *copy = len ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
  if (!copy || bb_tx_count == BB_TX) {
    if (copy) IOFreeData(copy, len);
    bb_tx_dropped++;
    return;
  }
  memcpy(copy, data, len);
  bb_txq[(bb_tx_head + bb_tx_count++) % BB_TX] = { local_port, node, port, len, copy };
  const uint32_t slot = local_port - CBQ_PORT_BASE;
  if (slot < CBQ_MAX_CLIENTS && bb_qmux.client[slot].used && bb_qmux.client[slot].channel == CBQ_INTERNAL)
    bb_trace("int-tx", 0, bb_qmux.client[slot].service, bb_qmux.client[slot].cid, data, len);
}

// BBUEUR13Loader pushes the SBL with SendImage on pbl, frees that transport, opens sahara and waits 40 s for the loaded SBL's HELLO there. So the
// HELLO goes out when sahara opens after a SendImage.
static bool bb_boot_image_sent;

static void bb_sahara_restart(void)
{
  struct cbs_out o;
  bb_flush(CBH_SAHARA);
  cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
  cbs_start(&bb_sahara, &o);
  for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
  printf("COACHZ baseband: sahara hello\n");
}

static void bb_private_note(uint32_t service, uint32_t message)
{
  const uint32_t key = service << 16 | (message & 0xffff);
  for (uint32_t i = 0; i < bb_private_count; i++)
    if (bb_private_seen[i] == key) return;
  if (bb_private_count < 64) bb_private_seen[bb_private_count++] = key;
  printf("COACHZ baseband: private QMI service 0x%x message 0x%x answered not supported\n", service, message);
}

// ------------------------------------------------------------------ data port setup (bb_lock held)
static void bb_data_step(void)
{
  uint8_t sdu[128];
  uint32_t service = 0;
  const uint32_t n = cbd_next(&bb_data, sdu, sizeof sdu, &service);
  if (!n) {
    printf("COACHZ baseband: data port: DPM open %s 0x%x; WDA set data format error 0x%x, link %d, uplink %d, downlink %d (asked %u), %d datagrams, %d bytes\n",
           bb_data.has_dpm ? "error" : "skipped, no service,", bb_data.dpm_error, bb_data.wda_error, (int)bb_data.llp, (int)bb_data.ul_dap,
           (int)bb_data.dl_dap, cbd_daps[bb_data.dap_index], (int)bb_data.dl_datagrams, (int)bb_data.dl_size);
    return;
  }
  int *slot = &bb_data_slot[service == CBD_SVC_DPM ? 0 : 1];
  if (*slot < 0) *slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, service);
  const struct cbq_server *server = cbq_server_find(&bb_qmux, service);
  if (*slot < 0 || !server) {
    printf("COACHZ baseband: data port: no client for service %u\n", service);
    bb_data.step = CBD_DONE;
    return;
  }
  bb_queue_tx(CBQ_PORT_BASE + (uint32_t)*slot, server->node, server->port, sdu, n);
}

static void bb_data_start(void)
{
  if (bb_data.step != CBD_IDLE) return;
  bb_data.has_dpm = cbq_server_find(&bb_qmux, CBD_SVC_DPM) != nullptr;
  bb_data.has_wda = cbq_server_find(&bb_qmux, CBD_SVC_WDA) != nullptr;
  bb_data_step();
}

// WDS is still entirely owned by CommCenter. Observe only wire lifecycle facts, never credentials or addresses.
static void bb_pdp_note(uint32_t local_port, uint32_t cid, uint32_t channel, const uint8_t *sdu, uint32_t n)
{
  const uint32_t slot = local_port - CBQ_PORT_BASE;
  if (slot >= CBQ_MAX_CLIENTS || !cbd_sdu_ok(sdu, n)) return;
  const uint32_t owner = 1u + cid + (channel << 8);
  if (bb_pdp_owners[slot] != owner) {
    bzero(&bb_pdp_clients[slot], sizeof bb_pdp_clients[slot]);
    bb_pdp_clients[slot].family = 4; // WDS default family, overridden by Set IP Family or Start Network
    bb_pdp_owners[slot] = owner;
  }
  cbp_client &c = bb_pdp_clients[slot];
  if (sdu[0] == 0 && cbd_rd16(sdu + 3) == CBP_START) g_cc_wds_start++;
  if (sdu[0] == 2 && cbd_rd16(sdu + 3) == CBP_START) g_cc_wds_err = cbd_error(sdu, n);
  if (cbp_observe(&c, sdu, n))
    printf("COACHZ pdp: WDS type %u message 0x%x txn %u mux %u family %u active %u error %u address-fields %u\n",
      sdu[0], cbd_rd16(sdu + 3), cbd_rd16(sdu + 1), c.mux, c.family, c.active,
      sdu[0] == 2 ? cbd_error(sdu, n) : 0, c.settings);
  const bool start_failed = sdu[0] == 2 && cbd_rd16(sdu + 3) == CBP_START && cbd_error(sdu, n);
  if (start_failed || (sdu[0] == 4 && cbd_rd16(sdu + 3) == CBP_STATUS && !c.active)) {
    // libqmi WDS 0x20 responses and 0x22 indications use the same call-end TLVs.
    uint32_t reason_size = 0, verbose_size = 0;
    const uint8_t *reason = cbd_find(sdu, n, 0x10, &reason_size);
    const uint8_t *verbose = cbd_find(sdu, n, 0x11, &verbose_size);
    printf("COACHZ pdp: %s cid %u channel %u mux %u family %u reason-present %u reason %u verbose-present %u type %u code %d\n",
      start_failed ? "start failed" : "disconnected", cid, channel, c.mux, c.family, reason && reason_size == 2u,
      reason && reason_size == 2u ? cbd_rd16(reason) : 0u, verbose && verbose_size == 4u,
      verbose && verbose_size == 4u ? cbd_rd16(verbose) : 0u,
      verbose && verbose_size == 4u ? static_cast<int16_t>(cbd_rd16(verbose + 2)) : 0);
  }
}

static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu);

// A request for the modem, with the data port named as this modem has it.
static void bb_to_modem(const struct cbq_result &r, const uint8_t *sdu)
{
  if (r.service == CBD_SVC_WDS) {
    bb_pdp_note(r.local_port, r.cid, r.channel, sdu, r.len);
    if (cbd_sdu_ok(sdu, r.len) && cbd_rd16(sdu + 3) != CBD_VENDOR_REPORTING)
      cc_hist_rec(g_cc_wds_hist, &g_cc_wds_hidx, sdu, r.len);
  }
  if (r.service == 0x05u) {
    g_cc_wms_tx++;
    cc_hist_rec(g_cc_wms_hist, &g_cc_wms_hidx, sdu, r.len);
  }
  bb_sim_request(r, sdu);
  if (r.service == CBE_SVC_UIM && bb_esim.route_failed) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_INTERNAL, nullptr, 0, bb_out, sizeof bb_out);
    if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
    return;
  }
  if (r.service == CBE_SVC_UIM && bb_esim_in && bb_esim_resp &&
      (bb_esim.freeze || (!bb_esim.slots.known && r.len >= 7 && cbd_rd16(sdu + 3) == CBE_UIM_GET_CARD_STATUS))) {
    uint8_t *copy = bb_uim_count < BB_TX ? static_cast<uint8_t *>(IOMallocData(r.len)) : nullptr;
    if (copy) {
      memcpy(copy, sdu, r.len);
      const uint32_t slot = (bb_uim_head + bb_uim_count++) % BB_TX;
      bb_uim_held[slot] = { r.local_port, r.node, r.port, r.len, copy };
      bb_uim_cid[slot] = r.cid;
    } else {
      const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_DEVICE_IN_USE, nullptr, 0, bb_out, sizeof bb_out);
      if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
    }
    return;
  }
  const struct cbd_fix f = cbd_endpoint_fix(r.service, sdu, r.len, bb_fix, sizeof bb_fix);
  if (!f.len) {
    bb_queue_tx(r.local_port, r.node, r.port, sdu, r.len);
    return;
  }
  if (bb_endpoint_fixes++ < 8)
    printf("COACHZ baseband: data port: service %u message 0x%x endpoint %u/%u %s %u/%u\n", r.service, (uint32_t)(sdu[3] | sdu[4] << 8),
           f.before_type, f.before_interface, f.inserted ? "added as" : "now", CBD_EP_EMBEDDED, CBD_EP_INTERFACE);
  bb_queue_tx(r.local_port, r.node, r.port, bb_fix, f.len);
}

// eSIM control runs on the same QRTR owner as the other QMI traffic (bb_lock held).
// Only explicit VINYL commands may switch slots or send an APDU. Idle discovery reads slot status.
static void bb_esim_step(void)
{
  if (!bb_esim_in || !bb_esim_resp) return;
  const struct cbq_server *server = cbq_server_find(&bb_qmux, CBE_SVC_UIM);
  if (!server) return;
  if (bb_esim_slot < 0) bb_esim_slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, CBE_SVC_UIM);
  if (bb_esim_slot < 0) return;
  const uint32_t now = bb_now_ms();
  while (!bb_esim.freeze && !bb_esim.route_failed && (bb_esim.slots.known || (bb_esim.step == CBE_S_IDLE && bb_esim.txn)) &&
         bb_uim_count && bb_tx_count < BB_TX) {
    bb_tx &held = bb_uim_held[bb_uim_head];
    const uint32_t index = held.local_port - CBQ_PORT_BASE;
    if (index < CBQ_MAX_CLIENTS && bb_qmux.client[index].used && bb_qmux.client[index].service == CBE_SVC_UIM &&
        bb_qmux.client[index].cid == bb_uim_cid[bb_uim_head]) {
      bb_txq[(bb_tx_head + bb_tx_count++) % BB_TX] = held;
    } else IOFreeData(held.data, held.len);
    bb_uim_head = (bb_uim_head + 1) % BB_TX; bb_uim_count--;
  }
  for (uint32_t i = 0; i < CBE_JOBS; i++) {
    struct cbe_job *j = &bb_esim.job[i];
    if (j->state && cbq_client_find(&bb_qmux, j->channel, CBE_SVC_VINYL, j->cid) < 0) {
      if ((int)i == bb_esim.active) cbe_finish(&bb_esim, 1, CBE_R_INACTIVE, 0, now);
      else j->state = CBE_J_FREE;
    }
  }
  if (bb_esim.session && bb_esim.active < 0 &&
      cbq_client_find(&bb_qmux, bb_esim.session_channel, CBE_SVC_VINYL, bb_esim.session_cid) < 0)
    cbe_session_release(&bb_esim, now, 2);
  cbe_tick(&bb_esim, now);
  if (bb_esim.req_len) {
    const uint32_t queued = bb_tx_count;
    bb_queue_tx(CBQ_PORT_BASE + (uint32_t)bb_esim_slot, server->node, server->port, bb_esim.req, bb_esim.req_len);
    if (bb_tx_count != queued) bb_esim.req_len = 0;
  }
  for (uint32_t i = 0; i < 4 && bb_esim.done_pending; i++) {
    const struct cbe_job *done = &bb_esim.done;
    if (cbq_client_find(&bb_qmux, done->channel, CBE_SVC_VINYL, done->cid) < 0) {
      if (bb_esim.step == CBE_S_IDLE) bb_esim.done_pending = 0;
      break;
    }
    const uint32_t channel = done->channel ? CBH_QMUX2 : CBH_QMUX1;
    if (bb_ch[channel].count == BB_QUEUE) break;
    const uint32_t chunk = bb_esim.done_chunk, pending = bb_esim.done_pending, queued = bb_ch[channel].count;
    uint8_t qmux = 0;
    const uint32_t n = cbe_output(&bb_esim, &qmux, bb_out, sizeof bb_out);
    if (!n) break;
    bb_push(channel, bb_out, n);
    if (bb_ch[channel].count == queued) { bb_esim.done_chunk = chunk; bb_esim.done_pending = (uint8_t)pending; break; }
  }
  struct cbe_event event;
  while (cbe_take_event(&bb_esim, &event))
    printf("COACHZ baseband: esim event %u a%u b%u c%u d%u e%u\n", event.kind, event.a, event.b, event.c, event.d, event.e);
}

// The activation indication (coachz_bb_data.h) to the BSP client that registered, with slot one's ICCID and IMSI once the card gave them.
static uint8_t bb_iccid[CBD_ICCID_BYTES], bb_imsi[CBD_IMSI_BYTES], bb_iccid_known, bb_imsi_known, bb_act_known, bb_act_channel, bb_act_cid;
static void bb_activation_indicate(void)
{
  if (!bb_act_known) return;
  uint8_t tlvs[CBD_ACTIVATION_SIM_TLVS];
  const uint32_t t = cbd_activation_state(tlvs, sizeof tlvs, bb_iccid_known ? bb_iccid : nullptr, bb_imsi_known ? bb_imsi : nullptr);
  const uint32_t n = cbq_private_indication(CBD_BSP_ACTIVATION_REGISTER, CBD_SVC_BSP, bb_act_cid, tlvs, t, bb_out, sizeof bb_out);
  if (n) bb_push(bb_act_channel, bb_out, n);
}

// CommCenter's own EF_ICCID and EF_IMSI reads: the request's client, transaction and file, so the answer can be recognized. Never logged.
struct bb_sim_read { uint8_t used, channel, cid; uint16_t txn, file; };
static bb_sim_read bb_sim_reads[8];
static uint32_t bb_sim_next;
static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu)
{
  if (r.service != CBD_SVC_UIM) return;
  const uint32_t file = cbd_uim_read_file(sdu, r.len);
  if (file != CBD_EF_ICCID && file != CBD_EF_IMSI) return;
  bb_sim_reads[bb_sim_next++ % 8] = { 1, r.channel, r.cid, cbd_rd16(sdu + 1), (uint16_t)file };
}
static void bb_sim_answer(const struct cbq_result &r, const uint8_t *sdu, uint32_t n)
{
  if (r.service != CBD_SVC_UIM || n < 7u || sdu[0] != 2u || cbd_rd16(sdu + 3) != CBD_UIM_READ_TRANSPARENT) return;
  for (auto &q : bb_sim_reads) {
    if (!q.used || q.channel != r.channel || q.cid != r.cid || q.txn != cbd_rd16(sdu + 1)) continue;
    q.used = 0;
    uint8_t ef[16], value[CBD_ICCID_BYTES];
    const uint32_t len = cbd_uim_read_content(sdu, n, ef, sizeof ef);
    const bool iccid = q.file == CBD_EF_ICCID;
    if (iccid ? !cbd_iccid_from_ef(ef, len, value) : !cbd_imsi_from_ef(ef, len, value)) return;
    uint8_t *have = iccid ? bb_iccid : bb_imsi, *known = iccid ? &bb_iccid_known : &bb_imsi_known;
    const uint32_t size = iccid ? CBD_ICCID_BYTES : CBD_IMSI_BYTES;
    if (*known && !memcmp(value, have, size)) return;
    memcpy(have, value, size); *known = 1;
    printf("COACHZ baseband: slot one %s read from the card, activation indication %s\n", iccid ? "ICCID" : "IMSI",
           bb_act_known ? "sent again with it" : "waits for registration");
    bb_activation_indicate();
    return;
  }
}

// A private request the bridge answers itself: 1 when it did.
static int bb_private_answer(uint32_t channel, const struct cbq_result &r, const uint8_t *sdu)
{
  const uint32_t message = (uint32_t)(sdu[3] | sdu[4] << 8);
  if (r.service == CBE_SVC_VINYL) {
    const uint32_t n = bb_esim_in && bb_esim_resp ?
      cbe_host(&bb_esim, r.channel, r.cid, sdu, r.len, bb_out, sizeof bb_out, bb_now_ms()) :
      cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_NO_MEMORY, nullptr, 0, bb_out, sizeof bb_out);
    if (!n) return 0;
    if (n != CBE_DEFERRED) bb_push(channel, bb_out, n);
    return 1;
  }
  // Carrier bundle files (coachz_bb_data.h): accepted and dropped, each segment acknowledged with the next segment number.
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_SEND_FILE) {
    struct cbd_file_segment f;
    if (!cbd_bsp_file_segment(sdu, r.len, &f)) return 0;
    uint8_t tlvs[8];
    const uint32_t t = cbd_bsp_file_answer(&f, tlvs, sizeof tlvs);
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, tlvs, t, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    if (f.segment + 1u == f.count) {
      // The file is complete: report it received as an Apple modem does (FileTransferStatus), or CommCenter times out after 22 s.
      uint8_t done[12];
      const uint32_t d = cbd_bsp_file_done(&f, done, sizeof done);
      const uint32_t m = cbq_private_indication(CBD_BSP_FILE_TRANSFER_STATUS, r.service, r.cid, done, d, bb_out, sizeof bb_out);
      if (m) bb_push(channel, bb_out, m);
      printf("COACHZ baseband: carrier file type %u taken (%u segments, last %u bytes), dropped, transfer status sent\n", f.type, f.count, f.bytes);
    }
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_CHIP_INFO) {
    uint8_t tlvs[12];
    const uint32_t t = cbd_bsp_chip_info(enuma_bb_chip_id(), CBS_SERIAL, tlvs, sizeof tlvs);
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, tlvs, t, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_SET_CONFIG) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, nullptr, 0, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    printf("COACHZ baseband: baseband config (SetConfig) taken\n");
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_ACTIVATION_REGISTER) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, 0, 0, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    bb_act_known = 1; bb_act_channel = (uint8_t)channel; bb_act_cid = r.cid;
    bb_activation_indicate();
    if (bb_activations++ < 4)
      printf("COACHZ baseband: activation register answered, state activated, slot one ICCID %s, IMSI %s\n", bb_iccid_known ? "included" : "not read yet",
             bb_imsi_known ? "included" : "not read yet");
    return 1;
  }
  return 0;
}

// One write from ABM on a channel, after its bytes were copied in.
static void bb_host_write(uint32_t channel, const uint8_t *data, uint32_t len)
{
  bb_channel *c = &bb_ch[channel];
  c->frames_in++;
  c->bytes_in += len;
  if (channel == CBH_SAHARA) {
    const enum cbs_state before = bb_sahara.state;
    g_bb_sah_wlen = len;
    g_bb_sah_w0 = len >= 4 ? cbs_get32(data) : 0u;
    g_bb_sah_w1 = len >= 8 ? cbs_get32(data + 4) : 0u;
    for (uint32_t at = 0; at < len && bb_sahara.state != CBS_FAILED;) {
      struct cbs_out o;
      const uint32_t used = cbs_receive(&bb_sahara, data + at, len - at, &o);
      if ((uint32_t)bb_sahara.state > g_bb_sah_max_st) g_bb_sah_max_st = (uint32_t)bb_sahara.state;
      if (enuma_bb_mav20_enabled() &&
          bb_sahara.last_command == CBS_EXECUTE_DATA &&
          bb_sahara.last_execute == CBS_EXEC_HW_ID &&
          o.count == 1 && o.len[0] == 8) {
        cbs_put32(o.data[0] + 4, ENUMA_MAV20_CHIP_ID);
      }
      for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
      if (!used) break;
      at += used;
    }
    if (bb_sahara.state != before && bb_sahara.state == CBS_COMMAND)
      printf("COACHZ baseband: sahara command mode\n");
    if (bb_sahara.state != before && (bb_sahara.state == CBS_FINISHED || bb_sahara.state == CBS_FAILED || bb_sahara.state == CBS_WAIT_DONE))
      printf("COACHZ baseband: sahara %s, image %u of %u (id 0x%x), host mode %u status %u, last command %u, %u requests, %llu bytes\n",
             bb_sahara.state == CBS_FINISHED ? "finished" : bb_sahara.state == CBS_FAILED ? "failed" : "image read",
             bb_sahara.image_index + 1, bb_sahara.image_count, bb_sahara.images[bb_sahara.image_index], bb_sahara.host_mode,
             bb_sahara.host_status, bb_sahara.last_command, bb_sahara.requests, bb_sahara.bytes);
    return;
  }
  if (channel != CBH_QMUX1 && channel != CBH_QMUX2) return;   // counted above, nothing behind it yet
  const uint32_t qmux = channel == CBH_QMUX1 ? 0 : 1;
  bb_trace_frame("host", qmux + 1u, data, len);
  const struct cbq_result r = cbq_from_host(&bb_qmux, qmux, data, len, bb_out, sizeof bb_out);
  switch (r.kind) {
  case CBQ_TO_HOST:
    bb_push(channel, bb_out, r.len);
    // The first WDS client ABM takes: set the data port up as ModemManager does before its first bind.
    if (r.service == CBD_SVC_WDS && r.local_port && cbq_rd16(data + CBQ_HDR + 2) == CBQ_CTL_GET_CLIENT_ID) bb_data_start();
    if (bb_qmux.ctl_other != bb_ctl_logged) {
      bb_ctl_logged = bb_qmux.ctl_other;
      printf("COACHZ baseband: CTL message 0x%x accepted without action\n", (uint32_t)(data[CBQ_HDR + 2] | data[CBQ_HDR + 3] << 8));
    }
    break;
  case CBQ_TO_MODEM:
    // Apple's report configuration this modem's firmware does not know (coachz_bb_data.h): accepted here, not forwarded.
    if (cbd_vendor_reporting(r.service, data + CBQ_HDR, r.len)) {
      const uint32_t n = cbq_private_answer(data + CBQ_HDR, r.service, r.cid, 0, nullptr, 0, bb_out, sizeof bb_out);
      if (n) bb_push(channel, bb_out, n);
      break;
    }
    bb_to_modem(r, data + CBQ_HDR);
    break;
  case CBQ_PRIVATE: {
    const uint8_t *sdu = data + CBQ_HDR;
    if (bb_private_answer(channel, r, sdu)) break;
    bb_private_note(r.service, (uint32_t)(sdu[3] | sdu[4] << 8));
    const uint32_t n = cbq_private_unsupported(sdu, r.service, r.cid, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    break;
  }
  case CBQ_DROP:
    break;
  }
}

// ------------------------------------------------------------------ asynchronous completions
// IOUserClient::sendAsyncResult64 is a protected static; this never-instantiated subclass only forwards to it.
class CoachzBasebandAsync : public IOUserClient {
public:
  static IOReturn send(OSAsyncReference64 reference, IOReturn result, io_user_reference_t *args, UInt32 count)
  {
    return sendAsyncResult64(reference, result, args, count);
  }
};

static void bb_finish_read(bb_read *read, IOReturn result, const uint8_t *data, uint32_t len)
{
  io_user_reference_t args[1] = { 0 };
  if (data && read->memory) {
    const uint32_t n = len < read->len ? len : read->len;
    args[0] = read->memory->writeBytes(0, data, n);
    if (len > read->len) result = kIOReturnOverrun;
  }
  if (read->memory) {
    read->memory->complete();
    read->memory->release();
    read->memory = nullptr;
  }
  CoachzBasebandAsync::send(read->reference, result, args, 1);
}

static void bb_complete(thread_call_param_t, thread_call_param_t)
{
  for (;;) {
    bb_read read;
    bb_frame frame = { 0, nullptr };
    bool found = false;
    IOLockLock(bb_lock);
    for (uint32_t c = 0; c < CBH_PUBLISHED && !found; c++) {
      bb_channel *ch = &bb_ch[c];
      if (!ch->reads_waiting || !ch->count) continue;
      read = ch->reads[0];
      memmove(&ch->reads[0], &ch->reads[1], (--ch->reads_waiting) * sizeof ch->reads[0]);
      frame = bb_pop(c);
      found = true;
    }
    IOLockUnlock(bb_lock);
    if (!found) return;
    bb_finish_read(&read, kIOReturnSuccess, frame.data, frame.len);
    IOFreeData(frame.data, frame.len);
  }
}

// Every read a client has waiting ends with `result` (close, abort).
static void bb_abort_reads(uint32_t channel, void *owner, IOReturn result)
{
  bb_read ended[BB_READS];
  uint32_t n = 0;
  IOLockLock(bb_lock);
  bb_channel *ch = &bb_ch[channel];
  for (uint32_t i = 0; i < ch->reads_waiting;) {
    if (!owner || ch->reads[i].owner == owner) {
      ended[n++] = ch->reads[i];
      memmove(&ch->reads[i], &ch->reads[i + 1], (--ch->reads_waiting - i) * sizeof ch->reads[0]);
    } else {
      i++;
    }
  }
  IOLockWakeup(bb_lock, ch, false);
  IOLockUnlock(bb_lock);
  for (uint32_t i = 0; i < n; i++) bb_finish_read(&ended[i], result, nullptr, 0);
}

// ------------------------------------------------------------------ user memory
static uint8_t *bb_copy_in(task_t task, mach_vm_address_t address, uint32_t len)
{
  if (!len || len > BB_FRAME_MAX) return nullptr;
  IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(address, len, kIODirectionOut, task);
  uint8_t *copy = static_cast<uint8_t *>(IOMallocData(len));
  bool ok = memory && copy && memory->prepare() == kIOReturnSuccess;
  if (ok) {
    ok = memory->readBytes(0, copy, len) == len;
    memory->complete();
  }
  OSSafeReleaseNULL(memory);
  if (!ok && copy) {
    IOFreeData(copy, len);
    copy = nullptr;
  }
  return copy;
}

static bool bb_async(IOExternalMethodArguments *args) { return args->asyncWakePort != MACH_PORT_NULL && args->asyncReference; }

static void bb_reply(IOExternalMethodArguments *args, IOReturn result, uint32_t count, uint64_t a = 0, uint64_t b = 0)
{
  io_user_reference_t values[2] = { a, b };
  OSAsyncReference64 reference;
  memset(reference, 0, sizeof reference);
  memcpy(reference, args->asyncReference, sizeof(io_user_reference_t) *
         (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
  CoachzBasebandAsync::send(reference, result, values, count);
}

// ------------------------------------------------------------------ AppleBasebandPCIInterface
static volatile uint32_t g_bb_iface_cli_mask = 0, g_bb_iface_open_mask = 0;
static volatile uint32_t g_bb_acipc_ctl_opens = 0, g_bb_acipc_if_opens = 0, g_bb_ppm_opens = 0;
static volatile uint32_t g_bb_match_calls = 0, g_bb_match_hits = 0;
static char g_bb_last_match[24] = "-";
static volatile uint32_t g_bb_sel_hist[8] = { 0 };
static volatile uint32_t g_bb_sel_idx = 0;
static char g_bb_self_id[48] = "-";

class AppleBasebandPCIUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandPCIUserClient)
  task_t fTask;
  uint32_t fChannel;
public:
  bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override
  {
    fTask = task;
    return IOUserClient::initWithTask(task, security, type, properties);
  }
  void setChannel(uint32_t channel) { fChannel = channel; }
  IOReturn clientClose() override
  {
    closeChannel();
    terminate();
    return kIOReturnSuccess;
  }
  void closeChannel()
  {
    bb_abort_reads(fChannel, this, kIOReturnAborted);
    IOLockLock(bb_lock);
    if (bb_ch[fChannel].owner == this) bb_ch[fChannel].owner = nullptr;
    IOLockUnlock(bb_lock);
  }
  IOReturn write(IOExternalMethodArguments *args);
  IOReturn read(IOExternalMethodArguments *args);
  IOReturn readRegister(IOExternalMethodArguments *args);
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
};
OSDefineMetaClassAndStructors(AppleBasebandPCIUserClient, IOUserClient)

IOReturn AppleBasebandPCIUserClient::write(IOExternalMethodArguments *args)
{
  uint8_t *copy = nullptr;
  uint32_t len = 0;
  if (bb_async(args)) {
    if (args->scalarInputCount < 2) return kIOReturnBadArgument;
    len = (uint32_t)args->scalarInput[1];
    copy = bb_copy_in(fTask, args->scalarInput[0], len);
  } else if (args->structureInputDescriptor) {
    IOMemoryDescriptor *memory = args->structureInputDescriptor;
    len = (uint32_t)memory->getLength();
    copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    bool ok = copy && memory->prepare() == kIOReturnSuccess;
    if (ok) {
      ok = memory->readBytes(0, copy, len) == len;
      memory->complete();
    }
    if (!ok && copy) {
      IOFreeData(copy, len);
      copy = nullptr;
    }
  } else if (args->structureInput && args->structureInputSize) {
    len = args->structureInputSize;
    copy = len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    if (copy) memcpy(copy, args->structureInput, len);
  }
  if (!copy) return kIOReturnBadArgument;
  IOLockLock(bb_lock);
  bb_host_write(fChannel, copy, len);
  IOLockUnlock(bb_lock);
  IOFreeData(copy, len);
  if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 1, len);
  return kIOReturnSuccess;
}

IOReturn AppleBasebandPCIUserClient::read(IOExternalMethodArguments *args)
{
  if (bb_async(args)) {
    if (args->scalarInputCount < 2 || !args->scalarInput[1]) return kIOReturnBadArgument;
    bb_read r;
    memset(&r, 0, sizeof r);
    memcpy(r.reference, args->asyncReference, sizeof(io_user_reference_t) *
           (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
    r.len = (uint32_t)args->scalarInput[1];
    r.owner = this;
    r.memory = IOMemoryDescriptor::withAddressRange(args->scalarInput[0], r.len, kIODirectionIn, fTask);
    if (!r.memory || r.memory->prepare() != kIOReturnSuccess) {
      OSSafeReleaseNULL(r.memory);
      return kIOReturnVMError;
    }
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    const bool queued = ch->reads_waiting < BB_READS;
    if (queued) ch->reads[ch->reads_waiting++] = r;
    if (queued && ch->count && bb_complete_call) thread_call_enter(bb_complete_call);
    IOLockUnlock(bb_lock);
    if (!queued) {
      r.memory->complete();
      r.memory->release();
      return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
  }
  // synchronous: the next frame, waiting up to BB_SYNC_READ_SECONDS
  uint64_t deadline = 0;
  clock_interval_to_deadline(BB_SYNC_READ_SECONDS, kSecondScale, &deadline);
  IOLockLock(bb_lock);
  bb_channel *ch = &bb_ch[fChannel];
  int waited = THREAD_AWAKENED;
  while (!ch->count && ch->owner == this && waited == THREAD_AWAKENED)
    waited = IOLockSleepDeadline(bb_lock, ch, deadline, THREAD_INTERRUPTIBLE);
  bb_frame frame = bb_pop(fChannel);
  IOLockUnlock(bb_lock);
  if (!frame.data) return waited == THREAD_TIMED_OUT ? kIOReturnTimeout : kIOReturnAborted;
  IOReturn result = kIOReturnSuccess;
  if (args->structureOutputDescriptor) {
    IOMemoryDescriptor *memory = args->structureOutputDescriptor;
    const uint32_t room = (uint32_t)memory->getLength(), n = frame.len < room ? frame.len : room;
    if (memory->prepare() == kIOReturnSuccess) {
      memory->writeBytes(0, frame.data, n);
      memory->complete();
      args->structureOutputDescriptorSize = n;
    } else {
      result = kIOReturnVMError;
    }
    if (frame.len > room) result = kIOReturnOverrun;
  } else if (args->structureOutput) {
    const uint32_t n = frame.len < args->structureOutputSize ? frame.len : args->structureOutputSize;
    memcpy(args->structureOutput, frame.data, n);
    if (frame.len > args->structureOutputSize) result = kIOReturnOverrun;
    args->structureOutputSize = n;
  } else {
    result = kIOReturnBadArgument;
  }
  IOFreeData(frame.data, frame.len);
  return result;
}

// IOABPClass::readRegister: one scalar, the register, and a structure output of the size asked for.
IOReturn AppleBasebandPCIUserClient::readRegister(IOExternalMethodArguments *args)
{
  if (args->scalarInputCount < 1) return kIOReturnBadArgument;
  const uint32_t reg = (uint32_t)args->scalarInput[0];   // pbl
  if (reg < 32) __atomic_fetch_or(&g_bb_bhi_reg_mask, 1u << reg, __ATOMIC_RELAXED);
  static uint32_t seen;
  if (reg < 32 && !(__atomic_fetch_or(&seen, 1u << reg, __ATOMIC_RELAXED) & (1u << reg)))
    printf("COACHZ baseband: %s register %u read, %u bytes\n", cbh_published[fChannel], reg,
           args->structureOutputDescriptor ? (uint32_t)args->structureOutputDescriptor->getLength() : args->structureOutputSize);
  if (args->structureOutput && args->structureOutputSize) {
    enuma_bb_read_register(reg, static_cast<uint8_t *>(args->structureOutput), args->structureOutputSize);
    return kIOReturnSuccess;
  }
  if (IOMemoryDescriptor *memory = args->structureOutputDescriptor) {
    const uint32_t size = (uint32_t)memory->getLength();
    if (!size || size > BB_FRAME_MAX) return kIOReturnBadArgument;
    uint8_t *data = static_cast<uint8_t *>(IOMallocData(size));
    if (!data) return kIOReturnNoMemory;
    enuma_bb_read_register(reg, data, size);
    IOReturn result = memory->prepare();
    if (result == kIOReturnSuccess) {
      memory->writeBytes(0, data, size);
      memory->complete();
      args->structureOutputDescriptorSize = size;
    }
    IOFreeData(data, size);
    return result;
  }
  return kIOReturnBadArgument;
}

// Selectors and shapes: coachz_bb_channels.h (libIOABP's IOConnectCall* sites).
IOReturn AppleBasebandPCIUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                                                    OSObject *, void *)
{
  if (!args) return kIOReturnBadArgument;
  if (fChannel == CBH_SAHARA && selector < 32u)
    __atomic_fetch_or(&g_bb_sah_sel_mask, 1u << selector, __ATOMIC_RELAXED);
  switch (selector) {
  case 0: {   // open
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    const bool free_channel = !ch->owner || ch->owner == this;
    if (free_channel) {
      ch->owner = this;
      __atomic_fetch_or(&g_bb_iface_open_mask, 1u << fChannel, __ATOMIC_RELAXED);
      if (!ch->opens++) printf("COACHZ baseband: %s opened\n", cbh_published[fChannel]);
      if (fChannel == CBH_SAHARA && bb_boot_image_sent) {
        bb_boot_image_sent = false;
        bb_sahara_restart();
      }
    }
    IOLockUnlock(bb_lock);
    return free_channel ? kIOReturnSuccess : kIOReturnExclusiveAccess;
  }
  case 1:     // close
    closeChannel();
    return kIOReturnSuccess;
  case 2:
    return write(args);
  case 3: {
    if (fChannel == CBH_SAHARA) __atomic_fetch_add(&g_bb_sah_rd_calls, 1u, __ATOMIC_RELAXED);
    IOReturn r = read(args);
    if (fChannel == CBH_SAHARA && r != kIOReturnSuccess)
      __atomic_store_n(&g_bb_sah_rd_err, (uint32_t)r, __ATOMIC_RELAXED);
    return r;
  }
  case 4:     // sendImage (BHI): the modem is already running; the image is accepted and dropped
    printf("COACHZ baseband: %s sendImage %llu bytes dropped\n", cbh_published[fChannel], args->scalarInputCount > 1 ? args->scalarInput[1] : 0ull);
    IOLockLock(bb_lock);
    if (fChannel == CBH_PBL) {
      bb_boot_image_sent = true;
      g_bb_pbl_simg++;
      g_bb_pbl_simg_bytes = args->scalarInputCount > 1 ? (uint32_t)args->scalarInput[1] : 0u;
    }
    IOLockUnlock(bb_lock);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 2, args->scalarInputCount > 1 ? args->scalarInput[1] : 0, 0);
    return kIOReturnSuccess;
  case 5:
    return readRegister(args);
  case 6:     // abort channel: pending reads end
    bb_abort_reads(fChannel, this, kIOReturnAborted);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 7:     // start channel
  case 9:     // map shared memory: nothing here reads it
  case 10:    // unmap
  case 12:    // deregister time event
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 11:    // register time event: none is ever sent
    return kIOReturnSuccess;
  default:    // 8 time sync: no time base behind this channel
    __atomic_store_n(&g_bb_iface_unsup, selector, __ATOMIC_RELAXED);
    printf("COACHZ baseband: channel %s selector %u unsupported\n", cbh_published[fChannel], selector);
    return kIOReturnUnsupported;
  }
}

class AppleBasebandPCIInterface : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIInterface)
  uint32_t fChannel;
public:
  bool setup(uint32_t channel)
  {
    fChannel = channel;
    return setProperty(CBH_PROTOCOL_KEY, cbh_published[channel]);
  }
  // IOABPClass::start_nl puts ABPInterfaceProtocol straight in the IOServiceMatching dictionary. IOKit does not compare a key it does not know: the
  // family's matchPropertyTable does, and without it every client gets whichever channel comes first.
  bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
  {
    return IOService::matchPropertyTable(table, score) && matchProtocol(table);
  }
  bool matchPropertyTable(OSDictionary *table) override
  {
    return IOService::matchPropertyTable(table) && matchProtocol(table);
  }
  bool matchProtocol(OSDictionary *table) const
  {
    OSString *wanted = OSDynamicCast(OSString, table->getObject(CBH_PROTOCOL_KEY));
    if (wanted) {
      __atomic_fetch_add(&g_bb_match_calls, 1u, __ATOMIC_RELAXED);
      const char *ws = wanted->getCStringNoCopy();
      if (ws) strlcpy(g_bb_last_match, ws, sizeof(g_bb_last_match));
    }
    const bool ok = !wanted || wanted->isEqualTo(cbh_published[fChannel]);
    if (wanted && ok) __atomic_fetch_add(&g_bb_match_hits, 1u, __ATOMIC_RELAXED);
    return ok;
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) override
  {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    __atomic_fetch_or(&g_bb_iface_cli_mask, 1u << fChannel, __ATOMIC_RELAXED);
    static uint32_t seen;
    if (!(__atomic_fetch_or(&seen, 1u << fChannel, __ATOMIC_RELAXED) & (1u << fChannel)))
      printf("COACHZ baseband: first user client on %s\n", cbh_published[fChannel]);
    AppleBasebandPCIUserClient *client = OSTypeAlloc(AppleBasebandPCIUserClient);
    if (!client) return kIOReturnNoMemory;
    client->setChannel(fChannel);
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
  IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(task, security, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIInterface, IOService)

// ------------------------------------------------------------------ AppleBasebandPCIControl
class AppleBasebandPCIControlUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandPCIControlUserClient)
  OSAsyncReference64 fLogs;
  bool fLogsPending;
public:
  void endLogs()
  {
    if (!fLogsPending) return;
    fLogsPending = false;
    io_user_reference_t none[1] = { 0 };
    CoachzBasebandAsync::send(fLogs, kIOReturnAborted, none, 1);
  }
  IOReturn clientClose() override
  {
    endLogs();
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    switch (selector) {
    case 0:   // open
    case 3:   // logger tune
      return kIOReturnSuccess;
    case 1:   // close
      endLogs();
      return kIOReturnSuccess;
    case 2:   // read logs: there are none; the request waits until close
      if (!bb_async(args) || fLogsPending) return kIOReturnBadArgument;
      memset(fLogs, 0, sizeof fLogs);
      memcpy(fLogs, args->asyncReference, sizeof(io_user_reference_t) *
             (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
      fLogsPending = true;
      return kIOReturnSuccess;
    default:
      return kIOReturnUnsupported;
    }
  }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControlUserClient, IOUserClient)

template <class Client>
static IOReturn bb_open(IOService *service, task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
{
  if (!out) return kIOReturnBadArgument;
  *out = nullptr;
  Client *client = OSTypeAlloc(Client);
  if (!client) return kIOReturnNoMemory;
  if (!client->initWithTask(task, security, type, properties) || !client->attach(service)) {
    client->release();
    return kIOReturnError;
  }
  if (!client->start(service)) {
    client->detach(service);
    client->release();
    return kIOReturnError;
  }
  *out = client;
  return kIOReturnSuccess;
}

extern "C" int proc_selfpid(void);
extern "C" void proc_selfname(char *buf, int size);
static volatile uint32_t g_bb_ctl_opens = 0, g_bb_ab_opens = 0, g_bb_app_opens = 0;
static volatile int g_bb_ab_pid = 0;
static char g_bb_ab_name[32] = "-";
static volatile uint32_t g_bb_ab_sel_mask = 0;
static volatile int g_bb_mav16_rc[4] = { -1, -1, -1, -1 };
static char g_bb_hwm[25] = "?";

extern "C" void enuma_cc_set_mav16_rcs(int r0, int r1, int r2, int r3)
{
  __atomic_store_n(&g_bb_mav16_rc[0], r0, __ATOMIC_RELEASE);
  __atomic_store_n(&g_bb_mav16_rc[1], r1, __ATOMIC_RELEASE);
  __atomic_store_n(&g_bb_mav16_rc[2], r2, __ATOMIC_RELEASE);
  __atomic_store_n(&g_bb_mav16_rc[3], r3, __ATOMIC_RELEASE);
}

class AppleBasebandPCIControl : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIControl)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    __atomic_fetch_add(&g_bb_ctl_opens, 1u, __ATOMIC_RELAXED);
    static uint32_t seen;
    if (!__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED)) printf("COACHZ baseband: first user client on AppleBasebandPCIControl\n");
    return bb_open<AppleBasebandPCIControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControl, IOService)

// ------------------------------------------------------------------ AppleBaseband
class AppleBasebandUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    if (selector < 32u) __atomic_fetch_or(&g_bb_ab_sel_mask, 1u << selector, __ATOMIC_RELAXED);
    const uint32_t sidx = __atomic_fetch_add(&g_bb_sel_idx, 1u, __ATOMIC_RELAXED) & 7u;
    __atomic_store_n(&g_bb_sel_hist[sidx], selector, __ATOMIC_RELAXED);
    if (selector == CBC_SELF_IDENTIFY && args->structureInput && args->structureInputSize > 0u) {
      const uint8_t *raw = static_cast<const uint8_t *>(args->structureInput);
      uint32_t n = args->structureInputSize < (sizeof(g_bb_self_id) - 1u) ? args->structureInputSize : (uint32_t)(sizeof(g_bb_self_id) - 1u);
      uint32_t out_n = 0u;
      for (uint32_t i = 0; i < n; i++) {
        uint8_t ch = raw[i];
        if (ch == 0u) break;
        g_bb_self_id[out_n++] = (ch >= 0x20u && ch <= 0x7eu) ? (char)ch : '.';
      }
      g_bb_self_id[out_n] = '\0';
    }
    uint64_t out[4] = { 0 };
    uint32_t nout = args->scalarOutputCount < 4 ? args->scalarOutputCount : 4;
    IOLockLock(bb_lock);
    const int result = cbc_call(&bb_control, selector, args->scalarInput, args->scalarInputCount, out, &nout);
    // A reset or power-on goes back to before SendImage: nothing greets until the next one.
    if (!result && (selector == CBC_RESET_MODEM || selector == CBC_POWERCYCLE || (selector == CBC_POWER && args->scalarInputCount && args->scalarInput[0]))) {
      bb_boot_image_sent = false;
      bb_flush(CBH_SAHARA);
    }
    IOLockUnlock(bb_lock);
    if (!result && (selector == CBC_RESET_MODEM || selector == CBC_POWERCYCLE) &&
        &enuma_bb_request_online_recovery) {
      enuma_bb_request_online_recovery();
    }
    if (result == CBC_UNSUPPORTED) printf("COACHZ baseband: AppleBaseband selector %u unsupported\n", selector);
    for (uint32_t i = 0; i < nout; i++) args->scalarOutput[i] = out[i];
    args->scalarOutputCount = nout;
    return result;
  }
};
OSDefineMetaClassAndStructors(AppleBasebandUserClient, IOUserClient)

class AppleBaseband : public IOService {
  OSDeclareDefaultStructors(AppleBaseband)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    __atomic_fetch_add(&g_bb_ab_opens, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_bb_ab_pid, proc_selfpid(), __ATOMIC_RELEASE);
    proc_selfname(g_bb_ab_name, sizeof(g_bb_ab_name));
    return bb_open<AppleBasebandUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBaseband, IOService)

#include "EnumaCommCenterPdp.cpp"

// ------------------------------------------------------------------ the data plane's kernel services
// ABM's data::TransportService calls ApplePDPHelperInterface::getInstance()->enableMetadataTrailer() without a null check, and getInstance
// is null without an AppleIPAppender service to open. ApplePDPHelper picks its variant by which PDP manager is registered; this is the Mav
// one. Nothing is behind them until pdp_ip exists: every AppleIPAppender method (0 addFlow ... 20 registerFilterRuleCallBack, libApplePDPHelper)
// succeeds with zeroed outputs, and the first use of each selector is logged.
class AppleIPAppenderUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleIPAppenderUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    // Capture the first call shape for each helper operation, including the traffic gate.
    // Payloads can contain network identities. Record only sizes and counts.
    static uint32_t shapes_seen;
    if (selector < 32 && !(__atomic_fetch_or(&shapes_seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
      printf("COACHZ pdp: appender selector %u scalar-in %u scalar-out %u struct-in %llu struct-out %llu descriptor-in %llu descriptor-out %llu\n",
        selector, args->scalarInputCount, args->scalarOutputCount,
        static_cast<unsigned long long>(args->structureInputSize), static_cast<unsigned long long>(args->structureOutputSize),
        static_cast<unsigned long long>(args->structureInputDescriptor ? args->structureInputDescriptor->getLength() : 0),
        static_cast<unsigned long long>(args->structureOutputDescriptor ? args->structureOutputDescriptor->getLength() : 0));
    if (selector == 16) {
      if (args->scalarInputCount != 2) return kIOReturnBadArgument;
      return bb_pdp_block(static_cast<uint32_t>(args->scalarInput[0]), static_cast<uint32_t>(args->scalarInput[1]));
    }
    static uint32_t seen;
    if (selector < 32 && !(__atomic_fetch_or(&seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
      printf("COACHZ baseband: AppleIPAppender selector %u answered with zeros\n", selector);
    for (uint32_t i = 0; i < args->scalarOutputCount; i++) args->scalarOutput[i] = 0;
    if (args->structureOutput && args->structureOutputSize) bzero(args->structureOutput, args->structureOutputSize);
    if (args->structureOutputDescriptor) args->structureOutputDescriptorSize = 0;
    return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(AppleIPAppenderUserClient, IOUserClient)

class AppleIPAppender : public IOService {
  OSDeclareDefaultStructors(AppleIPAppender)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    __atomic_fetch_add(&g_bb_app_opens, 1u, __ATOMIC_RELAXED);
    return bb_open<AppleIPAppenderUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleIPAppender, IOService)

// libPCITransport's pci::event::PDPListener matches the base class, ApplePDPHelper the leaf and AppleBasebandPCIPDPManager.
class AppleBasebandPCIPDPManagerBase : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIPDPManagerBase)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManagerBase, IOService)

class AppleBasebandPCIPDPManager : public AppleBasebandPCIPDPManagerBase {
  OSDeclareDefaultStructors(AppleBasebandPCIPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManager, AppleBasebandPCIPDPManagerBase)

class AppleBasebandPCIMAVPDPManager : public AppleBasebandPCIPDPManager {
  OSDeclareDefaultStructors(AppleBasebandPCIMAVPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIMAVPDPManager, AppleBasebandPCIPDPManager)

// ------------------------------------------------------------------ ACIPC family (Mav20 / 21H461)
class IOAppleConvergedIPCBBUserClient : public AppleBasebandPCIUserClient {
  OSDeclareDefaultStructors(IOAppleConvergedIPCBBUserClient)
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCBBUserClient, AppleBasebandPCIUserClient)

class IOAppleConvergedIPCControlUserClient : public AppleBasebandPCIControlUserClient {
  OSDeclareDefaultStructors(IOAppleConvergedIPCControlUserClient)
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCControlUserClient, AppleBasebandPCIControlUserClient)

class IOAppleConvergedIPCBBControlUserClient : public IOAppleConvergedIPCControlUserClient {
  OSDeclareDefaultStructors(IOAppleConvergedIPCBBControlUserClient)
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCBBControlUserClient, IOAppleConvergedIPCControlUserClient)

class IOAppleConvergedIPCControl : public IOService {
  OSDeclareDefaultStructors(IOAppleConvergedIPCControl)
public:
  bool init(OSDictionary *dict = nullptr) override
  {
    if (!IOService::init(dict)) return false;
    setProperty("ACIPCControlVariant", "cellular");
    return true;
  }
  bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
  {
    return IOService::matchPropertyTable(table, score) && matchVariant(table);
  }
  bool matchPropertyTable(OSDictionary *table) override
  {
    return IOService::matchPropertyTable(table) && matchVariant(table);
  }
  bool matchVariant(OSDictionary *table) const
  {
    OSString *wanted = table ? OSDynamicCast(OSString, table->getObject("ACIPCControlVariant")) : nullptr;
    return !wanted || wanted->isEqualTo("cellular");
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    __atomic_fetch_add(&g_bb_ctl_opens, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_bb_acipc_ctl_opens, 1u, __ATOMIC_RELAXED);
    static uint32_t seen;
    if (!__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on IOAppleConvergedIPCControl\n");
    return bb_open<IOAppleConvergedIPCControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(t, s, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCControl, IOService)

class AppleConvergedIPCBBControl : public IOAppleConvergedIPCControl {
  OSDeclareDefaultStructors(AppleConvergedIPCBBControl)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    __atomic_fetch_add(&g_bb_ctl_opens, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_bb_acipc_ctl_opens, 1u, __ATOMIC_RELAXED);
    static uint32_t seen;
    if (!__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on AppleConvergedIPCBBControl\n");
    return bb_open<IOAppleConvergedIPCBBControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(t, s, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(AppleConvergedIPCBBControl, IOAppleConvergedIPCControl)

class IOAppleConvergedIPCInterface : public IOService {
  OSDeclareDefaultStructors(IOAppleConvergedIPCInterface)
  uint32_t fChannel;
public:
  bool setup(uint32_t channel)
  {
    fChannel = channel;
    return setProperty("ACIPCInterfaceProtocol", cbh_published[channel]) &&
           setProperty("ACIPCInterfaceProviderDevice", "cellular");
  }
  bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
  {
    return IOService::matchPropertyTable(table, score) && matchProtocol(table);
  }
  bool matchPropertyTable(OSDictionary *table) override
  {
    return IOService::matchPropertyTable(table) && matchProtocol(table);
  }
  bool matchProtocol(OSDictionary *table) const
  {
    OSString *wanted = OSDynamicCast(OSString, table->getObject("ACIPCInterfaceProtocol"));
    OSString *dev = OSDynamicCast(OSString, table->getObject("ACIPCInterfaceProviderDevice"));
    if (dev && !dev->isEqualTo("cellular")) return false;
    if (wanted) {
      __atomic_fetch_add(&g_bb_match_calls, 1u, __ATOMIC_RELAXED);
      const char *ws = wanted->getCStringNoCopy();
      if (ws) strlcpy(g_bb_last_match, ws, sizeof(g_bb_last_match));
    }
    const bool ok = !wanted || wanted->isEqualTo(cbh_published[fChannel]);
    if (wanted && ok) __atomic_fetch_add(&g_bb_match_hits, 1u, __ATOMIC_RELAXED);
    return ok;
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) override
  {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    __atomic_fetch_or(&g_bb_iface_cli_mask, 1u << fChannel, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_bb_acipc_if_opens, 1u, __ATOMIC_RELAXED);
    static uint32_t seen;
    if (!(__atomic_fetch_or(&seen, 1u << fChannel, __ATOMIC_RELAXED) & (1u << fChannel)))
      printf("COACHZ baseband: first ACIPC user client on %s\n", cbh_published[fChannel]);
    IOAppleConvergedIPCBBUserClient *client = OSTypeAlloc(IOAppleConvergedIPCBBUserClient);
    if (!client) return kIOReturnNoMemory;
    client->setChannel(fChannel);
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
  IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(task, security, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCInterface, IOService)

class AppleConvergedIPCPDPManager : public AppleBasebandPCIMAVPDPManager {
  OSDeclareDefaultStructors(AppleConvergedIPCPDPManager)
};
OSDefineMetaClassAndStructors(AppleConvergedIPCPDPManager, AppleBasebandPCIMAVPDPManager)

// ------------------------------------------------------------------ ApplePPM stub (Mav20 / CPMSAgent)
class ApplePPMUserClient : public IOUserClient {
  OSDeclareDefaultStructors(ApplePPMUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    static uint32_t shapes_seen;
    if (selector < 32 && !(__atomic_fetch_or(&shapes_seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
      printf("COACHZ baseband: ApplePPM selector %u scalar-in %u scalar-out %u struct-in %llu struct-out %llu\n",
             selector, args->scalarInputCount, args->scalarOutputCount,
             static_cast<unsigned long long>(args->structureInputSize),
             static_cast<unsigned long long>(args->structureOutputSize));
    for (uint32_t i = 0; i < args->scalarOutputCount; i++) args->scalarOutput[i] = 0;
    if (args->structureOutput && args->structureOutputSize) bzero(args->structureOutput, args->structureOutputSize);
    if (args->structureOutputDescriptor) args->structureOutputDescriptorSize = 0;
    return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(ApplePPMUserClient, IOUserClient)

class ApplePPM : public IOService {
  OSDeclareDefaultStructors(ApplePPM)
public:
  bool init(OSDictionary *dict = nullptr) override
  {
    if (!IOService::init(dict)) return false;
    OSNumber *sup = OSNumber::withNumber(0x00000001ULL, 32);
    if (sup) {
      setProperty("CPMSSupported", sup);
      sup->release();
    }
    return true;
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    char pname[32] = "";
    proc_selfname(pname, sizeof(pname));
    if (strncmp(pname, "CommCenter", 10) != 0) return kIOReturnUnsupported;
    __atomic_fetch_add(&g_bb_ppm_opens, 1u, __ATOMIC_RELAXED);
    static uint32_t seen;
    if (!__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on ApplePPM\n");
    return bb_open<ApplePPMUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(t, s, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(ApplePPM, IOService)

// ------------------------------------------------------------------ publication and the Wi-Fi thread's entry points
template <class Service>
static Service *bb_publish(IOService *provider, uint32_t channel = ~0u)
{
  Service *service = OSTypeAlloc(Service);
  bool ok = service && service->init();
  if (ok && channel != ~0u) {
    AppleBasebandPCIInterface *interface = OSDynamicCast(AppleBasebandPCIInterface, service);
    ok = interface && interface->setup(channel);
  }
  ok = ok && service->attach(provider);
  if (ok && !service->start(provider)) {
    service->detach(provider);
    ok = false;
  }
  if (!ok) {
    OSSafeReleaseNULL(service);
    return nullptr;
  }
  service->registerService();
  return service;
}

static IOAppleConvergedIPCInterface *bb_publish_acipc_if(IOService *provider, uint32_t channel)
{
  IOAppleConvergedIPCInterface *service = OSTypeAlloc(IOAppleConvergedIPCInterface);
  bool ok = service && service->init() && service->setup(channel) && service->attach(provider);
  if (ok && !service->start(provider)) {
    service->detach(provider);
    ok = false;
  }
  if (!ok) {
    OSSafeReleaseNULL(service);
    return nullptr;
  }
  service->registerService();
  return service;
}

static volatile int g_bb_made = 0;

// The modem's QRTR is up (GLINK started): publish the services ABM looks for. `send` and `del_client` run on the Wi-Fi thread only.
extern "C" void coachz_baseband_configure(void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), void (*del_client)(uint32_t))
{
  if (!coachz_baseband_enabled() || bb_published) return;
  bb_init();
  bb_pdp_init();
  bb_send = send;
  bb_del_client = del_client;
  IOService *provider = IOService::getResourceService();
  int made = 0;
  if (enuma_bb_mav20_enabled()) {
    bool attachedDt = false;
    if (provider) {
      IORegistryEntry *dtEntry = IORegistryEntry::fromPath("/baseband", gIODTPlane);
      IOService *dtProvider = OSDynamicCast(IOService, dtEntry);
      IOService *service = dtProvider ? bb_publish<AppleBaseband>(dtProvider) : nullptr;
      if (service) attachedDt = true;
      else service = bb_publish<AppleBaseband>(provider);
      OSSafeReleaseNULL(dtEntry);
      made += service != nullptr;
    }
    made += provider && bb_publish<AppleBasebandPCIControl>(provider);
    made += provider && bb_publish<AppleConvergedIPCBBControl>(provider);
    for (uint32_t c = 0; c < CBH_PUBLISHED; c++) made += provider && bb_publish<AppleBasebandPCIInterface>(provider, c);
    for (uint32_t c = 0; c < CBH_PUBLISHED; c++) made += provider && bb_publish_acipc_if(provider, c);
    made += provider && bb_publish<AppleConvergedIPCPDPManager>(provider);
    made += provider && bb_publish<AppleIPAppender>(provider);
    made += provider && bb_publish<ApplePPM>(provider);
    __atomic_store_n(&g_bb_made, made, __ATOMIC_RELEASE);
    bb_published = 1;
    printf("COACHZ baseband: %d of %u services published (Mav20 ACIPC+PPM, AppleBaseband@%s, %u PCI + %u ACIPC channels, AppleConvergedIPCPDPManager, AppleIPAppender, ApplePPM)\n",
           made, 6u + 2u * CBH_PUBLISHED, attachedDt ? "/baseband" : "IOResources", CBH_PUBLISHED, CBH_PUBLISHED);
    return;
  }
  made += provider && bb_publish<AppleBaseband>(provider);
  made += provider && bb_publish<AppleBasebandPCIControl>(provider);
  for (uint32_t c = 0; c < CBH_PUBLISHED; c++) made += provider && bb_publish<AppleBasebandPCIInterface>(provider, c);
  made += provider && bb_publish<AppleBasebandPCIMAVPDPManager>(provider);
  made += provider && bb_publish<AppleIPAppender>(provider);
  __atomic_store_n(&g_bb_made, made, __ATOMIC_RELEASE);
  bb_published = 1;
  printf("COACHZ baseband: %d of %u services published (AppleBaseband, AppleBasebandPCIControl, %u channels, the PDP manager, AppleIPAppender)\n", made, 4u + CBH_PUBLISHED, CBH_PUBLISHED);
}

extern "C" void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port)
{
  if (!coachz_baseband_enabled()) return;
  bb_init();
  IOLockLock(bb_lock);
  cbq_server_new(&bb_qmux, service, version_instance, node, port);
  IOLockUnlock(bb_lock);
}

extern "C" void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port)
{
  if (!bb_lock) return;
  IOLockLock(bb_lock);
  cbq_server_del(&bb_qmux, service, node, port);
  if (service == CBD_SVC_WDS) bzero(bb_pdp_clients, sizeof bb_pdp_clients);
  IOLockUnlock(bb_lock);
}

// QRTR data for one of the bridge's client ports: 1 when the port is the bridge's.
extern "C" int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t, const void *body, uint32_t size)
{
  if (dst_port < CBQ_PORT_BASE || dst_port >= CBQ_PORT_BASE + CBQ_MAX_CLIENTS) return 0;
  if (!bb_lock) return 1;
  IOLockLock(bb_lock);
  bb_cc_qrtr_rx++;
  const struct cbq_result r = cbq_from_modem(&bb_qmux, dst_port, src_node, static_cast<const uint8_t *>(body), size, bb_out, sizeof bb_out);
  if (r.kind == CBQ_TO_HOST && r.channel == CBQ_INTERNAL) {
    bb_trace("int-rx", 0, r.service, r.cid, static_cast<const uint8_t *>(body), size);
    if (bb_esim_slot >= 0 && dst_port == CBQ_PORT_BASE + (uint32_t)bb_esim_slot) {
      cbe_answer(&bb_esim, static_cast<const uint8_t *>(body), size, bb_now_ms());
    } else if (cbd_answer(&bb_data, r.service, static_cast<const uint8_t *>(body), size)) bb_data_step();
  } else if (r.kind == CBQ_TO_HOST) {
    if (r.service == CBD_SVC_WDS) {
      bb_pdp_note(dst_port, r.cid, r.channel, static_cast<const uint8_t *>(body), size);
      const uint8_t *bsdu = static_cast<const uint8_t *>(body);
      if (cbd_sdu_ok(bsdu, size) && cbd_rd16(bsdu + 3) != CBD_VENDOR_REPORTING)
        cc_hist_rec(g_cc_wds_hist, &g_cc_wds_hidx, bsdu, size);
    }
    if (r.service == 0x05u) {
      g_cc_wms_rx++;
      cc_hist_rec(g_cc_wms_hist, &g_cc_wms_hidx, static_cast<const uint8_t *>(body), size);
    }
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    uint32_t nas_fixed = 0;
    if (r.service == CBD_SVC_NAS && cbd_sdu_ok(sdu, size)) {
      const uint16_t msg = cbd_rd16(sdu + 3);
      uint32_t tlen = 0;
      if (msg == 0x0024u) {
        const uint8_t *v = cbd_find(sdu, size, 0x01u, &tlen);
        if (v && tlen >= 5u) {
          g_cc_nas_reg = v[0];
          g_cc_nas_rat = (tlen >= 6u && v[4] > 0u) ? v[5] : 0u;
          __atomic_store_n(&g_enuma_bb_rat,
              (g_cc_nas_reg == 1u) ? (int32_t)g_cc_nas_rat : 0, __ATOMIC_RELEASE);
        }
        const uint8_t *vp = cbd_find(sdu, size, 0x12u, &tlen);
        if (vp && tlen >= 4u) {
          g_cc_plmn_mcc = cbd_rd16(vp);
          g_cc_plmn_mnc = cbd_rd16(vp + 2u);
        }
      } else if (msg == 0x004du || msg == 0x004eu) {
        g_cc_nas_4d_cnt++;
        for (uint32_t off = 7u; off + 3u <= size; ) {
          const uint8_t t = sdu[off];
          const uint16_t l = cbd_rd16(sdu + off + 1u);
          off += 3u;
          if (off + l > size) break;
          if (t < 0x20u) g_cc_nas_4d_tlvs |= (1ULL << t);
          else if (t >= 0x40u && t < 0x60u) g_cc_nas_4d_tlvs |= (1ULL << (32u + (t - 0x40u)));
          off += l;
        }
        const uint8_t *vl = cbd_find(sdu, size, 0x14u, &tlen);
        if (vl && tlen >= 1u) g_cc_nas_4d_lte = vl[0];
        const uint8_t *vn = cbd_find(sdu, size, 0x4au, &tlen);
        if (vn && tlen >= 1u) g_cc_nas_4d_nr = vn[0];
      } else if (msg == 0x004fu || msg == 0x0051u) {
        if (cbd_find(sdu, size, 0x14u, &tlen)) g_cc_nas_4f_lte = 1u;
        if (cbd_find(sdu, size, 0x17u, &tlen)) g_cc_nas_4f_nr = 1u;
      }
      if (!enuma_bb_mav20_enabled()) {
        nas_fixed = cbd_nas_nr5g_compat_fix_ex(sdu, size,
            (g_cc_nas_reg == 1u && g_cc_nas_rat == CBD_NAS_RAT_NR5G) ? 1u : 0u,
            g_cc_plmn_mcc, g_cc_plmn_mnc,
            bb_fix, sizeof bb_fix);
        if (nas_fixed) g_cc_nas_fix_cnt++;
      }
    }
    // A temporary eUICC card-status indication is not the restored logical SIM.
    if (bb_esim.freeze && r.service == CBE_SVC_UIM && size >= 7 &&
        sdu[0] == CBQ_QMI_INDICATION && cbd_rd16(sdu + 3) == 0x32u) {
      IOLockUnlock(bb_lock);
      return 1;
    }
    const uint32_t fixed = nas_fixed ? nas_fixed :
      cbe_card_status_fix(&bb_esim, r.service, sdu, size, bb_fix, sizeof bb_fix);
    if (fixed) {
      cbq_frame_header(bb_out, fixed, r.service, r.cid);
      memcpy(bb_out + CBQ_HDR, bb_fix, fixed);
      bb_push(r.channel == 0 ? CBH_QMUX1 : CBH_QMUX2, bb_out, CBQ_HDR + fixed);
    } else bb_push(r.channel == 0 ? CBH_QMUX1 : CBH_QMUX2, bb_out, r.len);
    bb_sim_answer(r, sdu, size);   // after the answer itself: bb_activation_indicate reuses bb_out
  }
  IOLockUnlock(bb_lock);
  return 1;
}

// On the baseband thread: QMI requests for the modem, then DEL_CLIENT for released clients.
extern "C" uint32_t enuma_bb_cc_poll(void)
{
  if (!bb_lock || !bb_send) return 0u;
  bb_tx batch[32];
  uint32_t n = 0, released[32], r = 0, port;
  IOLockLock(bb_lock);
  bb_esim_step();
  while (bb_tx_count && n < 32) {
    batch[n++] = bb_txq[bb_tx_head];
    bb_tx_head = (bb_tx_head + 1) % BB_TX;
    bb_tx_count--;
  }
  while (r < 32 && (port = cbq_next_release(&bb_qmux))) released[r++] = port;
  IOLockUnlock(bb_lock);
  for (uint32_t i = 0; i < n; i++) {
    bb_send(batch[i].local_port, batch[i].node, batch[i].port, batch[i].data, batch[i].len);
    IOFreeData(batch[i].data, batch[i].len);
  }
  for (uint32_t i = 0; i < r; i++)
    if (bb_del_client) bb_del_client(released[i]);
  return n + r + bb_pdp_poll();
}

extern "C" void coachz_baseband_poll(void)
{
  (void)enuma_bb_cc_poll();
}

extern "C" void coachz_baseband_report(unsigned second)
{
  if (!bb_lock || !bb_published) return;
  bb_pdp_report(second);
  IOLockLock(bb_lock);
  uint32_t clients = 0, servers = 0;
  for (uint32_t i = 0; i < CBQ_MAX_CLIENTS; i++) clients += bb_qmux.client[i].used;
  for (uint32_t i = 0; i < CBQ_MAX_SERVERS; i++) servers += bb_qmux.server[i].present;
  printf("COACHZ baseband: %u s: %u QMI services, %u clients, dropped %u/%u; sahara state %u, %u executes, %u requests; board calls %u (%u unsupported); data port step %u, %u endpoints named, %u activations\n",
         second, servers, clients, bb_qmux.dropped, bb_tx_dropped, bb_sahara.state, bb_sahara.executes, bb_sahara.requests, bb_control.calls, bb_control.unsupported,
         bb_data.step, bb_endpoint_fixes, bb_activations);
  printf("COACHZ qmi: %u s: %u trace lines, %u held back by the budget\n", second, bb_trace_lines, bb_trace_held);
  for (uint32_t c = 0; c < CBH_PUBLISHED; c++) {
    const bb_channel *ch = &bb_ch[c];
    if (ch->opens)
      printf("COACHZ baseband: %s: opens %u, in %u frames %u bytes, out %u frames %u bytes, dropped %u, queued %u, reads waiting %u\n",
             cbh_published[c], ch->opens, ch->frames_in, ch->bytes_in, ch->frames_out, ch->bytes_out, ch->frames_dropped, ch->count,
             ch->reads_waiting);
  }
  IOLockUnlock(bb_lock);
}

static volatile uint32_t g_bb_dt_published = 0;

extern "C" void enuma_bb_publish_dt_node(void)
{
  if (!coachz_baseband_enabled()) return;
  uint32_t expected = 0;
  if (!__atomic_compare_exchange_n(&g_bb_dt_published, &expected, 2u, false,
                                  __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    return;
  }
  IORegistryEntry *dt_root = IORegistryEntry::fromPath("/", gIODTPlane);
  IORegistryEntry *root = dt_root ? dt_root : IORegistryEntry::getRegistryRoot();
  if (!root) {
    __atomic_store_n(&g_bb_dt_published, 0u, __ATOMIC_RELEASE);
    return;
  }
  const int is_mav20 = enuma_bb_mav20_enabled();
  static const char kRootCompat16[] = "J121AP\0xiaomi,enuma\0qcom,sm8250";
  static const char kRootCompat20[] = "J518AP\0xiaomi,enuma\0qcom,sm8250";
  root->setProperty("compatible", is_mav20
      ? OSData::withBytes(kRootCompat20, sizeof(kRootCompat20))
      : OSData::withBytes(kRootCompat16, sizeof(kRootCompat16)));
  if (OSData *cd = OSDynamicCast(OSData, root->getProperty("compatible"))) {
    const unsigned int clen = cd->getLength();
    const char *cb = static_cast<const char *>(cd->getBytesNoCopy());
    if (cb && clen > 0u) {
      unsigned int n = 0u;
      while (n < clen && n < (sizeof(g_bb_hwm) - 1u) && cb[n] != '\0') {
        g_bb_hwm[n] = cb[n];
        n++;
      }
      g_bb_hwm[n] = '\0';
    }
  }
  IORegistryEntry *existing = IORegistryEntry::fromPath("/baseband", gIODTPlane);
  bool attached = false;
  if (existing) {
    existing->release();
    attached = true;
  } else {
    IOService *bb = OSTypeAlloc(IOService);
    if (bb && bb->init()) {
      bb->setName("baseband");
      static const char kName[] = "baseband";
      static const char kCompat[] = "baseband,n41";
      const uint32_t kClass = 3u;
      const uint32_t kImeisv = 10u;
      bb->setProperty("name", OSData::withBytes(kName, sizeof(kName)));
      bb->setProperty("device_type", OSData::withBytes(kName, sizeof(kName)));
      bb->setProperty("compatible", OSData::withBytes(kCompat, sizeof(kCompat)));
      bb->setProperty("class", OSData::withBytes(&kClass, sizeof(kClass)));
      bb->setProperty("imeisv", OSData::withBytes(&kImeisv, sizeof(kImeisv)));
      attached = bb->attachToParent(root, gIODTPlane);
      bb->release();
    }
  }
  if (dt_root) dt_root->release();
  if (!attached) {
    __atomic_store_n(&g_bb_dt_published, 0u, __ATOMIC_RELEASE);
    printf("ENUMA baseband: failed to attach IODeviceTree:/baseband\n");
    return;
  }
  __atomic_store_n(&g_bb_dt_published, 1u, __ATOMIC_RELEASE);
  IORegistryEntry *product = IORegistryEntry::fromPath("/product", gIODTPlane);
  if (product) {
    static const char kChipset16[] = "mav16";
    static const char kChipset20[] = "mav20";
    product->setProperty("baseband-chipset", is_mav20
        ? OSData::withBytes(kChipset20, sizeof(kChipset20))
        : OSData::withBytes(kChipset16, sizeof(kChipset16)));
    product->release();
  }
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  if (chosen) {
    if (!chosen->getProperty("boot-manifest-hash")) {
      static const uint8_t kManifestHash[48] = { 'e', 'n', 'u', 'm', 'a' };
      chosen->setProperty("boot-manifest-hash", OSData::withBytes(kManifestHash, sizeof(kManifestHash)));
    }
    chosen->release();
  }
  printf("ENUMA baseband: published IODeviceTree:/baseband (%s)\n", is_mav20 ? "Mav20" : "Mav16");
}

extern "C" boolean_t PEGetModelName(char *name, int maxLength);
extern "C" boolean_t PEGetProductName(char *name, int maxLength);

extern "C" int enuma_bb_get_boot_manifest_hash_hex(char *out, size_t cap)
{
  if (!out || cap < 3u) return -1;
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  if (!chosen) return -1;
  OSData *d = OSDynamicCast(OSData, chosen->getProperty("boot-manifest-hash"));
  int rc = -1;
  if (d && d->getLength() > 0u && d->getLength() <= 48u && cap > d->getLength() * 2u) {
    const uint8_t *b = static_cast<const uint8_t *>(d->getBytesNoCopy());
    const unsigned int len = d->getLength();
    for (unsigned int i = 0; i < len; i++) {
      snprintf(out + 2u * i, 3u, "%02X", b[i]);
    }
    out[2u * len] = '\0';
    rc = 0;
  }
  chosen->release();
  return rc;
}

extern "C" int enuma_bb_cc_data_ready(void)
{
  if (!bb_lock) return 0;
  IOLockLock(bb_lock);
  const int rdy = (bb_data.step == CBD_DONE && !bb_data.wda_error && bb_data.llp == CBD_LLP_RAW_IP) ? 1 : 0;
  IOLockUnlock(bb_lock);
  return rdy;
}

extern "C" uint32_t enuma_bb_cc_wds_started(void)
{
  return __atomic_load_n(&g_cc_wds_start, __ATOMIC_RELAXED);
}

extern "C" int enuma_cc_get_diag_line(char *out, size_t cap)
{
  if (!out || cap == 0u) return -1;
  uint32_t servers = 0, clients = 0;
  uint32_t op_pbl = 0, op_sah = 0, op_qmux1 = 0;
  uint32_t sah_in = 0, sah_out = 0, sah_q = 0;
  if (bb_lock) {
    IOLockLock(bb_lock);
    for (uint32_t i = 0; i < CBQ_MAX_CLIENTS; i++) clients += bb_qmux.client[i].used;
    for (uint32_t i = 0; i < CBQ_MAX_SERVERS; i++) servers += bb_qmux.server[i].present;
    op_pbl = bb_ch[CBH_PBL].opens;
    op_sah = bb_ch[CBH_SAHARA].opens;
    op_qmux1 = bb_ch[CBH_QMUX1].opens;
    sah_in = bb_ch[CBH_SAHARA].frames_in;
    sah_out = bb_ch[CBH_SAHARA].frames_out;
    sah_q = bb_ch[CBH_SAHARA].count;
    IOLockUnlock(bb_lock);
  }
  char pe_model[32] = "?", pe_prod[32] = "?";
  (void)PEGetModelName(pe_model, sizeof(pe_model));
  (void)PEGetProductName(pe_prod, sizeof(pe_prod));
  int w = snprintf(out, cap,
                   "BB_CC en=%d m20=%d breg=0x%x ac=%u/%u ppm=%u si=%u/%u/%u:%u/%u/%u/%u/%x/%x pbi=%u/%u ss=0x%x:%u/%x:%u pub=%d(%d) dt=%u srv=%u cli=%u sah=%u data=%u epfix=%u act=%u op=%u/%u/%u icli=0x%x iop=0x%x ctl=%u/%u/%u abp=%d(%s) bcal=%u(0x%x) mav=%d/%d/%d/%d hwm=%s pem=%s pep=%s pdp0=%u/%llu/%llu/%llu/%u mt=%u/%u(%s) ms=%llu bs=%llu sh=%u,%u,%u,%u,%u,%u,%u,%u drop=%u/%u qrx=%u sim=%u/%u/%u esim=%u/%u/%u wd=%x/%x:%d/%d/%d nas=%u/%u:%u/%u:%u/%u nfix=%u 4dc=%u:0x%llx wds=%u/%u wms=%u/%u fb=%u/%d/%d/%d v6=%llu/%llu(u%u:d%u:s%u:b%04x:p%u:t%u) rat=%d/%u sid=[%s]",
                   coachz_baseband_enabled(),
                   enuma_bb_mav20_enabled(),
                   __atomic_load_n(&g_bb_bhi_reg_mask, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_acipc_ctl_opens, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_acipc_if_opens, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_ppm_opens, __ATOMIC_RELAXED),
                   sah_in, sah_out, sah_q,
                   __atomic_load_n(&g_bb_sah_max_st, __ATOMIC_RELAXED),
                   bb_sahara.last_command, bb_sahara.host_mode, bb_sahara.requests,
                   __atomic_load_n(&g_bb_sah_w0, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sah_w1, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_pbl_simg, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_pbl_simg_bytes, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sah_sel_mask, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sah_rd_calls, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sah_rd_err, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_iface_unsup, __ATOMIC_RELAXED),
                   bb_published,
                   __atomic_load_n(&g_bb_made, __ATOMIC_ACQUIRE),
                   __atomic_load_n(&g_bb_dt_published, __ATOMIC_RELAXED),
                   servers, clients,
                   (unsigned)bb_sahara.state, (unsigned)bb_data.step,
                   bb_endpoint_fixes, bb_activations,
                   op_pbl, op_sah, op_qmux1,
                   __atomic_load_n(&g_bb_iface_cli_mask, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_iface_open_mask, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_ctl_opens, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_ab_opens, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_app_opens, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_ab_pid, __ATOMIC_ACQUIRE),
                   g_bb_ab_name,
                   bb_control.calls,
                   __atomic_load_n(&g_bb_ab_sel_mask, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_mav16_rc[0], __ATOMIC_ACQUIRE),
                   __atomic_load_n(&g_bb_mav16_rc[1], __ATOMIC_ACQUIRE),
                   __atomic_load_n(&g_bb_mav16_rc[2], __ATOMIC_ACQUIRE),
                   __atomic_load_n(&g_bb_mav16_rc[3], __ATOMIC_ACQUIRE),
                   g_bb_hwm, pe_model, pe_prod,
                   bb_pdp_ifaces[0].families,
                   (unsigned long long)bb_pdp_ifaces[0].tx,
                   (unsigned long long)bb_pdp_ifaces[0].rx,
                   (unsigned long long)bb_pdp_ifaces[0].dropped,
                   bb_pdp_ifaces[0].blocked,
                   __atomic_load_n(&g_bb_match_calls, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_match_hits, __ATOMIC_RELAXED),
                   g_bb_last_match,
                   (unsigned long long)bb_control.manager_state,
                   (unsigned long long)bb_control.baseband_state,
                   __atomic_load_n(&g_bb_sel_hist[0], __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sel_hist[1], __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sel_hist[2], __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sel_hist[3], __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sel_hist[4], __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sel_hist[5], __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sel_hist[6], __ATOMIC_RELAXED),
                   __atomic_load_n(&g_bb_sel_hist[7], __ATOMIC_ACQUIRE),
                   bb_qmux.dropped, bb_tx_dropped, bb_cc_qrtr_rx,
                   (unsigned)bb_iccid_known, (unsigned)bb_imsi_known, (unsigned)bb_act_known,
                   (unsigned)bb_esim.slots.known, (unsigned)bb_esim.freeze, (unsigned)bb_uim_count,
                   bb_data.dpm_error, bb_data.wda_error,
                   (int)bb_data.llp, (int)bb_data.ul_dap, (int)bb_data.dl_dap,
                   g_cc_nas_reg, g_cc_nas_rat, g_cc_nas_4d_lte, g_cc_nas_4d_nr,
                   g_cc_nas_4f_lte, g_cc_nas_4f_nr,
                   g_cc_nas_fix_cnt, g_cc_nas_4d_cnt, (unsigned long long)g_cc_nas_4d_tlvs,
                   g_cc_wds_start, g_cc_wds_err,
                   g_cc_wms_tx, g_cc_wms_rx,
                   g_pdp0_fb_cfg.active,
                   __atomic_load_n(&g_pdp0_fb_rc, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_pdp0_fb6_rc, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_pdp0_agent_st, __ATOMIC_RELAXED),
                   (unsigned long long)bb_pdp_ifaces[0].tx6,
                   (unsigned long long)bb_pdp_ifaces[0].rx6,
                   bb_pdp_ifaces[0].tx6_udp,
                   bb_pdp_ifaces[0].tx6_dns,
                   bb_pdp_ifaces[0].tx6_src_eq,
                   bb_pdp_ifaces[0].tx6_dns_b01,
                   bb_pdp_ifaces[0].tx6_dns_pfx_eq,
                   bb_pdp_ifaces[0].tx6_dns_dst_eq,
                   __atomic_load_n(&g_enuma_bb_rat, __ATOMIC_RELAXED),
                   __atomic_load_n(&g_enuma_bb_rat_reads, __ATOMIC_RELAXED),
                   g_bb_self_id);
  if (w > 0 && static_cast<size_t>(w) < cap) {
    int n2 = snprintf(out + w, cap - static_cast<size_t>(w), "\r\nBB_CC_WDS");
    if (n2 > 0 && static_cast<size_t>(w + n2) < cap) w += n2;
    const uint32_t wcnt = g_cc_wds_hidx < 12u ? g_cc_wds_hidx : 12u;
    const uint32_t wstart = g_cc_wds_hidx > 12u ? g_cc_wds_hidx - 12u : 0u;
    for (uint32_t k = 0; k < wcnt && static_cast<size_t>(w) + 20u < cap; k++) {
      const auto &e = g_cc_wds_hist[(wstart + k) % 12u];
      int t = snprintf(out + w, cap - static_cast<size_t>(w), " t%u:0x%x/e%u", e.type, e.msg, e.err);
      if (t > 0 && static_cast<size_t>(w + t) < cap) w += t;
    }
    n2 = snprintf(out + w, cap - static_cast<size_t>(w), "\r\nBB_CC_WMS");
    if (n2 > 0 && static_cast<size_t>(w + n2) < cap) w += n2;
    const uint32_t scnt = g_cc_wms_hidx < 12u ? g_cc_wms_hidx : 12u;
    const uint32_t sstart = g_cc_wms_hidx > 12u ? g_cc_wms_hidx - 12u : 0u;
    for (uint32_t k = 0; k < scnt && static_cast<size_t>(w) + 20u < cap; k++) {
      const auto &e = g_cc_wms_hist[(sstart + k) % 12u];
      int t = snprintf(out + w, cap - static_cast<size_t>(w), " t%u:0x%x/e%u", e.type, e.msg, e.err);
      if (t > 0 && static_cast<size_t>(w + t) < cap) w += t;
    }
  }
  return w;
}

extern "C" int enuma_cc_get_wms_wds_diag(char *out, size_t cap) {
  if (!out || cap < 64) {
    return 0;
  }
  int w = snprintf(out, cap, "BB_CC_WDS wds=%u/%u", g_cc_wds_start, g_cc_wds_err);
  if (w < 0 || static_cast<size_t>(w) >= cap) {
    return 0;
  }
  const uint32_t wcnt = g_cc_wds_hidx < 12u ? g_cc_wds_hidx : 12u;
  const uint32_t wstart = g_cc_wds_hidx > 12u ? g_cc_wds_hidx - 12u : 0u;
  for (uint32_t k = 0; k < wcnt && static_cast<size_t>(w) + 24u < cap; k++) {
    const auto &e = g_cc_wds_hist[(wstart + k) % 12u];
    int t = snprintf(out + w, cap - static_cast<size_t>(w), " t%u:0x%x/e%u", e.type, e.msg, e.err);
    if (t > 0 && static_cast<size_t>(w + t) < cap) w += t;
  }
  int n2 = snprintf(out + w, cap - static_cast<size_t>(w), "\r\nBB_CC_WMS wms=%u/%u", g_cc_wms_tx, g_cc_wms_rx);
  if (n2 > 0 && static_cast<size_t>(w + n2) < cap) w += n2;
  const uint32_t scnt = g_cc_wms_hidx < 12u ? g_cc_wms_hidx : 12u;
  const uint32_t sstart = g_cc_wms_hidx > 12u ? g_cc_wms_hidx - 12u : 0u;
  for (uint32_t k = 0; k < scnt && static_cast<size_t>(w) + 24u < cap; k++) {
    const auto &e = g_cc_wms_hist[(sstart + k) % 12u];
    int t = snprintf(out + w, cap - static_cast<size_t>(w), " t%u:0x%x/e%u", e.type, e.msg, e.err);
    if (t > 0 && static_cast<size_t>(w + t) < cap) w += t;
  }
  n2 = snprintf(out + w, cap - static_cast<size_t>(w), "\r\n");
  if (n2 > 0 && static_cast<size_t>(w + n2) < cap) w += n2;
  return w;
}
