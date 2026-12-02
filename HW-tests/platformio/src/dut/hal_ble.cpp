// ============================================================================
// hal_ble.cpp - HALBERD_V3 DUT BLE: a LEGACY CONNECTABLE ADVERTISER driven
// through the mbed-os `ble::` API (Cordio host+controller), linked out of
// libmbed.a of the HALBERD_V3 variant (framework-arduino-mbed 4.6.0).
//
// Whole file is inside #ifdef HALBERD_ROLE_DUT so the helper image is untouched.
//
// Symbols verified exported (arm-none-eabi-nm -C libmbed.a, "T"):
//   ble::BLE::Instance()                       ble::BLE::initImplementation(...)
//   ble::BLE::hasInitialized() const           ble::BLE::processEvents()
//   ble::BLE::gap()                            ble::Gap::setEventHandler(EventHandler*)
//   ble::Gap::setAdvertisingParameters(u8, AdvertisingParameters const&)
//   ble::Gap::setAdvertisingPayload(u8, Span<const uint8_t>)
//   ble::Gap::startAdvertising(u8, adv_duration_t, u8)   ble::Gap::stopAdvertising(u8)
//   ble::Gap::isAdvertisingActive(u8)          ble::Gap::getAddress(own_address_type_t&, address_t&)
//   (+ controller side: RADIO_IRQHandler, LlSetBdAddr, HciReadBdAddrCmd, NRFCordioHCIDriver...)
// No GATT server is built (task scope; `ble write/read/notify` answer
// ERR gatt-not-built honestly). No dynamic memory: every buffer below is
// static, the AdvertisingDataBuilder is handed a static 31-byte arena per call.
// The event pump runs only from halBleBackground() (never an ISR), guarded to
// <= 200 Hz. RSSI: this Cordio release exposes no readRemoteRssi anywhere in
// include/ble nor in libmbed.a -> halBleRssi() returns 0 and `ble rssi` says so.
// ============================================================================
#ifdef HALBERD_ROLE_DUT

#include <Arduino.h>
#include <string.h>
#include "../common/halberd_test.h"

#include "ble/BLE.h"
#include "ble/Gap.h"

namespace {

constexpr uint8_t  ADV_HANDLE   = ble::LEGACY_ADVERTISING_HANDLE;
constexpr uint32_t PUMP_MIN_US  = 5000;      // 200 Hz cap on processEvents()
constexpr size_t   NAME_CAP     = 20;        // protocol limit for `ble name`

// ------------------------------------------------------------ state
bool     sInitIssued   = false;   // BLE::init() called; pump drives completion
bool     sStackUp      = false;   // init completed without error
bool     sInitFailed   = false;   // init completed with error (sErrTag set)
bool     sAdvDesired   = false;   // user wants advertising on (survives init)
bool     sAdvOn        = false;   // last start/stop result (confirmed by pump)
bool     sConnected    = false;
uint32_t sConnHandle   = 0;
bool     sLoopEcho     = false;   // `ble loop <on|off>` - remembered only
uint32_t sNotifyPeriodUs = 0, sNotifyDurMs = 0, sNotifySent = 0;
uint32_t sLastPumpUs   = 0;
char     sErrTag[24]   = "";

// ------------------------------------------------------------ identity
// Task contract: BD_ADDR from NRF_FICR->DEVICEADDR, the same trick as
// the HALBERD_V3 variant's getUniqueSerialNumber (DEVICEADDR[1] is
// the 3 high bytes). Display order is MSB-first, uppercase hex; the default
// advertised name is "HALBERD-" + the last 3 bytes.
char sMac[13]       = "";
char sDefName[24]   = "";
char sUserName[NAME_CAP + 1] = "";   // set by `ble name <ascii>`; "" = use default

void deriveIdentity() {
  uint32_t hi = NRF_FICR->DEVICEADDR[1] & 0xFFFFFFu;   // bytes 0..2 (MSB side)
  uint32_t lo = NRF_FICR->DEVICEADDR[0] & 0xFFFFFFu;   // bytes 3..5 (the last three)
  snprintf(sMac, sizeof(sMac), "%06X%06X", (unsigned)hi, (unsigned)lo);
  snprintf(sDefName, sizeof(sDefName), "HALBERD-%06X", (unsigned)lo);
}

const char* currentName() { return sUserName[0] ? sUserName : sDefName; }

// ------------------------------------------------------------ payload
// flags(3 B) + complete local name(2 + len) <= 31 for NAME_CAP.
bool buildPayload(uint8_t* out, uint8_t cap, uint8_t* lenOut) {
  ble::AdvertisingDataBuilder b(out, cap);
  if (b.setFlags() != BLE_ERROR_NONE) return false;              // default_flags
  if (b.setName(currentName(), true) != BLE_ERROR_NONE) return false;
  mbed::Span<const uint8_t> d = b.getAdvertisingData();
  *lenOut = (uint8_t)d.size();
  return true;
}

uint8_t sPayload[31];
uint8_t sPayloadLen = 0;

// ------------------------------------------------------------ advertising
ble_error_t advStart() {
  ble::Gap& gap = ble::BLE::Instance().gap();

  sPayloadLen = 0;
  if (!buildPayload(sPayload, sizeof(sPayload), &sPayloadLen)) {
    snprintf(sErrTag, sizeof(sErrTag), "payload");
    return BLE_ERROR_INVALID_PARAM;
  }

  ble::AdvertisingParameters params;                       // legacy PDU by default
  params.setType(ble::advertising_type_t::CONNECTABLE_UNDIRECTED, true)
        .setPrimaryInterval(ble::adv_interval_t(160),      // 160*0.625 ms = 100 ms
                            ble::adv_interval_t(160))
        .setOwnAddressType(ble::own_address_type_t::PUBLIC);

  ble_error_t e = gap.setAdvertisingParameters(ADV_HANDLE, params);
  if (e == BLE_ERROR_NONE) {
    e = gap.setAdvertisingPayload(ADV_HANDLE,
                                  mbed::Span<const uint8_t>(sPayload, sPayloadLen));
  }
  if (e == BLE_ERROR_NONE) {
    e = gap.startAdvertising(ADV_HANDLE, ble::adv_duration_t::forever(), 0);
  }
  sAdvOn = (e == BLE_ERROR_NONE);
  if (e != BLE_ERROR_NONE) {
    snprintf(sErrTag, sizeof(sErrTag), "adv-%d", (int)e);
    sAdvDesired = false;
  }
  return e;
}

void advStop() {
  sAdvDesired = false;
  if (sStackUp) {
    ble::BLE::Instance().gap().stopAdvertising(ADV_HANDLE);
  }
  sAdvOn = false;
}

// ------------------------------------------------------------ GAP events
struct GapEvents : public ble::Gap::EventHandler {
  void onConnectionComplete(const ble::ConnectionCompleteEvent& e) override {
    sConnected  = true;
    sConnHandle = (uint32_t)e.getConnectionHandle();
    sAdvOn      = false;                    // a connected legacy adv set goes quiet
  }
  void onDisconnectionComplete(const ble::DisconnectionCompleteEvent&) override {
    sConnected  = false;
    sConnHandle = 0;
    if (sAdvDesired && sStackUp) { advStart(); }   // beacon-like: resume advertising
  }
};
GapEvents sGapEvents;

// ------------------------------------------------------------ init
void onInitDone(ble::BLE::InitializationCompleteCallbackContext* ctx) {
  if (ctx->error != BLE_ERROR_NONE) {
    sInitFailed = true;
    snprintf(sErrTag, sizeof(sErrTag), "init-%d", (int)ctx->error);
    return;
  }
  sStackUp = true;
  ble::BLE::Instance().gap().setEventHandler(&sGapEvents);
  if (sAdvDesired) { advStart(); }          // `ble on` may have beaten us here
}

void stackStart() {
  if (sInitIssued || sInitFailed) return;
  deriveIdentity();
  // BLE::init() runs on the main thread (command context here, never an ISR);
  // completion arrives asynchronously through the processEvents() pump.
  ble_error_t e = ble::BLE::Instance().init(onInitDone);
  if (e == BLE_ERROR_NONE) {
    sInitIssued = true;
  } else {
    sInitFailed = true;
    snprintf(sErrTag, sizeof(sErrTag), "init-%d", (int)e);
  }
}

// ------------------------------------------------------------ state string
// `state` embeds this verbatim (ble=<this>); the PC looks for advertising=yes
// plus name= / mac=  (see t_ble in pc/halberd_test.py).
char sState[128];
const char* stateStr() {
  const char* st;
  if (!sInitIssued)          st = "off";
  else if (sInitFailed)      st = "err";
  else if (!sStackUp)        st = "init";
  else if (sConnected)       st = "conn";
  else                       st = "ready";
  // truth-check the flag against the controller while the stack is up
  if (sStackUp && !sConnected) {
    sAdvOn = ble::BLE::Instance().gap().isAdvertisingActive(ADV_HANDLE);
  }
  if (sAdvOn && st[0] == 'r') { st = "adv"; }   // ready+active => adv
  snprintf(sState, sizeof(sState),
           "advertising=%s st=%s name=%s mac=%s connected=%s%s%s",
           sAdvOn ? "yes" : "no", st, currentName(), sMac,
           sConnected ? "yes" : "no",
           sErrTag[0] ? " err=" : "", sErrTag);
  return sState;
}

} // anonymous namespace

// ================================================================ public hooks
const char* halBleState() { return stateStr(); }

void halBleBackground() {
  if (!sInitIssued || sInitFailed) return;               // nothing to pump yet
  uint32_t now = micros();
  if ((uint32_t)(now - sLastPumpUs) < PUMP_MIN_US) return;  // <= 200 Hz
  sLastPumpUs = now;
  ble::BLE::Instance().processEvents();                  // non-blocking dispatch
}

bool halBleCommand(char** av, int ac) {
  const char* sub = (ac > 1) ? av[1] : "";
  if (sub[0] == 0 || !strcasecmp(sub, "status") || !strcasecmp(sub, "state")) {
    deriveIdentity();
    return halOkf("%s", stateStr()), true;
  }
  if (!strcasecmp(sub, "on") || !strcasecmp(sub, "start")) {
    sAdvDesired = true;
    sErrTag[0] = 0;
    if (!sInitIssued)  { stackStart(); }
    else if (sStackUp) { advStart(); }
    return halOkf("%s", stateStr()), true;               // st=init until the pump lands it
  }
  if (!strcasecmp(sub, "off") || !strcasecmp(sub, "stop")) {
    advStop();
    return halOkf("%s", stateStr()), true;
  }
  if (!strcasecmp(sub, "name")) {
    if (ac < 3) return halErrf("usage", "ble name <ascii 1..20>"), true;
    // accept spaced names made of several tokens; join with single spaces
    char joined[NAME_CAP + 1];
    int used = 0;
    joined[0] = 0;
    for (int i = 2; i < ac; i++) {
      int l = (int)strlen(av[i]);
      if (used + l + (used ? 1 : 0) > (int)NAME_CAP) {
        return halErrf("usage", "name longer than %u chars", (unsigned)NAME_CAP), true;
      }
      if (used) { joined[used++] = ' '; }
      memcpy(joined + used, av[i], l);
      used += l;
      joined[used] = 0;
    }
    for (int i = 0; i < used; i++) {
      if ((unsigned char)joined[i] < 0x20 || (unsigned char)joined[i] > 0x7E) {
        return halErrf("usage", "name must be printable ascii"), true;
      }
    }
    // exact passthrough: nothing appended, nothing prefixed
    memcpy(sUserName, joined, used + 1);
    if (sAdvOn && sStackUp) {         // refresh a live payload (advStart rebuilds)
      advStart();                     // rebuild + (re)start; sAdvOn updated inside
    }
    return halOkf("advertising=%s name=%s", sAdvOn ? "yes" : "no", currentName()), true;
  }
  if (!strcasecmp(sub, "rssi")) {
    return halErrf("rssi-unavailable",
                   "no readRemoteRssi in this framework-arduino-mbed Cordio release"),
           true;
  }
  if (!strcasecmp(sub, "notify")) {
    return halErrf("gatt-not-built",
                   "advertiser-only build (no GATT server): heartbeat notify unavailable"),
           true;
  }
  if (!strcasecmp(sub, "loop")) {
    bool on = (ac > 2) && !strcasecmp(av[2], "on");
    halBleSetLoop(on);
    return halErrf("gatt-not-built",
                   "echo loop needs the GATT services; advertiser-only build"), true;
  }
  if (!strcasecmp(sub, "write") || !strcasecmp(sub, "read") || !strcasecmp(sub, "ping")) {
    return halErrf("gatt-not-built", "advertiser-only build: ATT access unavailable"), true;
  }
  return false;                                         // engine answers "unknown"
}

// ---------------- small accessors declared in halberd_test.h -----------------
int  halBleRssi()     { return 0; }                    // no RSSI source: see above
bool halBleConnected(){ return sConnected; }
void halBleSetLoop(bool on) { sLoopEcho = on; }
void halBleNotifyPumpStart(uint32_t periodUs, uint32_t durMs) {
  sNotifyPeriodUs = periodUs; sNotifyDurMs = durMs;     // stored; pump needs GATT
}
uint32_t halBleNotifyCount() { return sNotifySent; }

#endif // HALBERD_ROLE_DUT
