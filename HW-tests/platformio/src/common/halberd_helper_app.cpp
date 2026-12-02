// ============================================================================
// halberd_helper_app.cpp - the HELPER's autonomous "app": the third, independent
// measurement channel on the bench.
//
// Everything here runs with NO PC involved: the helper listens on the RS-485
// pair and on the servo bus (D4), counts what physically arrives, and can also
// generate its own RS-485 traffic so a termination-under-traffic check or a
// cross-pin test (P2.2 / P7 partner side) does not depend on the host.
//
// Contract (this file is the only implementation of the hooks in halberd_test.h):
//   app start [rs485 [baud]] [sb [baud] [8n1|8e1|8o1]]  OK app=running ...
//   app stop                                  OK app=stopped rs485=N sb=N
//   app status                                OK app=running|off rs485=N sb=N
//                                                        auto_rs485=0|1 auto_sb=0|1
//   app dump                                  EVT app ... (counters + the last 8
//                                                        burst timestamps per channel)
//   app pulse <pin> <on_ms> <off_ms> <reps>   drive a pad, the partner listens
//   app pulse stop                            engine `abort` equivalent
//   app loop <seconds|0>                      helper-generated RS-485 traffic
//
// Listener evidence line (throttled to one per second per channel, counters
// always bump):
//   EVT app rs485 rx=<burst bytes> total=<cumulative bytes>
//   EVT app sb   rx=<burst bytes> total=<cumulative bytes>
//
// Deliberate constraints, because this runs inside loop():
//   * non-blocking: one background step costs at most ~2.5 ms - a 1.5 ms
//     bit-bang budget on D4 plus a 1 ms drain window on RS-485 (5 ms or more
//     would start to starve the engine's own poll/blink/capture ticks, and a
//     long RS-485 window in the middle of a servo frame would corrupt that
//     frame: the D4 side has to be sampled live, the UART side is buffered).
//   * static buffers only - no malloc, no String;
//   * the RS-485 UART object stays owned by the engine (halberd_test.cpp keeps
//     the only Serial2 lifecycle), so arming/parking goes through the engine's
//     own commands. Those emit one extra framed OK line AFTER this file's
//     reply, never before it, so a host is never handed the wrong reply;
//   * the helper cannot hear its own RS-485 TX (DE also gates the receiver), so
//     rx= here is traffic the FAR END put on the wire - on an open bus it stays
//     0, which is a measurement, not a fault.
// ============================================================================
#ifdef HALBERD_ROLE_HELPER

#include "halberd_test.h"
#include "pins_arduino.h"
#include <string.h>

// ------------------------------------------------------------------ tunables --
#define APP_RS_WIN_MS       1u      // halRs485ReadBytes window per background step
#define APP_SB_BUDGET_US    1500u   // bit-bang budget per background step
#define APP_LOG_PERIOD_MS   1000u   // at most one EVT per channel per second
#define APP_RING            8u      // timestamps kept per channel by `app dump`
#define APP_FRAME_BYTES     9       // generated loop frame: 7 payload + CRC-16
#define APP_LOOP_PERIOD_MS  20u     // one generated frame every 20 ms
#define APP_DEFAULT_RS_BAUD 115200u
#define APP_DEFAULT_SB_BAUD 38400u

// ---------------------------------------------------------------------- state --
struct AppChan {
  uint32_t total;        // bytes drained since the last `app start`
  uint32_t bursts;       // idle-gap separated frames
  uint32_t perr;         // servo-bus parity/framing errors (always 0 on rs485)
  uint32_t lastPrint;    // millis() of this channel's last EVT
  uint32_t lastByte;     // millis() of its last byte (frame grouping)
  uint32_t t[APP_RING];  // ring of burst timestamps, oldest -> newest
  uint8_t  hi;           // ring write index
  uint8_t  filled;       // valid entries in t[]
};

static bool      gAppOn = false;
static bool      gAutoRs485 = false;       // `app start` armed the RS-485 listener
static bool      gAutoSb = false;          // ... and the servo-bus listener
static bool      gRsArmedByApp = false;    // only the app's own arming may disarm
static bool      gSbArmedByApp = false;

static uint32_t  gRsBaud = APP_DEFAULT_RS_BAUD;
static uint32_t  gSbBaud = APP_DEFAULT_SB_BAUD;
static uint32_t  gSbBitUs = 26;            // 1e6/38400 rounded (the engine's formula)
static bool      gSbEven = false;
static bool      gSbOdd = false;
static uint32_t  gStartMs = 0;

static AppChan   gRs, gSb;

// `app loop <seconds>`: helper-generated RS-485 traffic
static uint32_t  gLoopUntil = 0, gLoopNext = 0;
static uint32_t  gLoopTx = 0, gLoopNoTx = 0, gLoopSeq = 0, gLoopPrint = 0;
static uint8_t   gLoopRearm = 0;        // one recovery attempt per `app loop` run

// ------------------------------------------------------------- tiny helpers --
static uint32_t appNow() { return (uint32_t)millis(); }
static bool     appAfter(uint32_t now, uint32_t t0) { return (int32_t)(now - t0) >= 0; }

// Re-issue an engine command line. halHandleLine owns the dispatcher's tokenising
// rules; it prints its own reply, so always call it AFTER this file has answered.
static bool engineLine(const char* line) {
  char buf[64];
  strncpy(buf, line, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = 0;
  return halHandleLine(buf);
}

static void chanReset(AppChan* c) { memset(c, 0, sizeof(*c)); }

// One "frame" = bytes separated by more than a Modbus idle gap (3.5+ char times),
// the same grouping rule the engine uses for `rs485 rx`.
static void chanBurst(AppChan* c, uint32_t now, int bytes, uint32_t idleMs) {
  bool newBurst = (c->bursts == 0) || appAfter(now, c->lastByte + idleMs);
  if (newBurst) {
    c->bursts++;
    c->t[c->hi] = now;
    c->hi = (uint8_t)((c->hi + 1) % APP_RING);
    if (c->filled < APP_RING) c->filled++;
  }
  c->total += (uint32_t)bytes;
  c->lastByte = now;
}

// One throttle rule for both channels: never more than one line per second,
// while every byte still bumps the counters.
static void chanLog(AppChan* c, const char* tag, uint32_t now, int bytes) {
  if (!appAfter(now, c->lastPrint + APP_LOG_PERIOD_MS)) return;
  c->lastPrint = now;
  halEvtf("app %s rx=%d total=%lu", tag, bytes, (unsigned long)c->total);
}

static uint32_t sbBitUsFor(uint32_t baud) {
  uint32_t bt = (1000000UL + baud / 2) / baud;
  if (bt < 3) bt = 3;                      // same bit-bang floor the engine uses
  return bt;
}

// ------------------------------------------------- channel arm / park paths --
static void armRs485(void) {
  char line[40];
  snprintf(line, sizeof(line), "rs485 baud %lu", (unsigned long)gRsBaud);
  halEvtf("app arm rs485 via engine: %s (DE low, receiver enabled)", line);
  engineLine(line);                        // uartOpen(): DE parked LOW = receive mode
  gRsArmedByApp = true;
}

static void armSb(void) {
  // mode 0 == rx: the engine releases SERVO_BUS_TX and parks D4 as an input,
  // which is exactly the passive listener state wanted here (its own sbRelease).
  halSbConfig(gSbBaud, gSbEven, gSbOdd, 1, 0);
  gSbArmedByApp = true;
  halEvtf("app arm sb: baud=%lu tbit_us=%lu parity=%s (D4 listening)",
          (unsigned long)gSbBaud, (unsigned long)gSbBitUs,
          gSbEven ? (gSbOdd ? "odd" : "even") : "none");
}

static void parkChannels(void) {
  if (gRsArmedByApp) {
    // uartClose(): flush + end the UART, TX/RX pads back to input, DE+TERM LOW.
    halEvtf("app park rs485 via engine: rs485 off");
    engineLine("rs485 off");
    gRsArmedByApp = false;
  }
  if (gSbArmedByApp) {
    halSbConfig(gSbBaud, gSbEven, gSbOdd, 1, 0);   // == sbRelease(): driver let go, D4 input
    gSbArmedByApp = false;
  }
}

// ------------------------------------------------------------- RS-485 listen --
static void scanRs485(uint32_t now) {
  if (!gAutoRs485) return;
  uint8_t buf[32];
  int n = halRs485ReadBytes(buf, (int)sizeof(buf), APP_RS_WIN_MS);
  if (n <= 0) return;                      // -1 = the engine has the uart closed
  uint32_t idleMs = (40UL * 1000000UL) / (gRsBaud ? gRsBaud : APP_DEFAULT_RS_BAUD) / 1000 + 2;
  chanBurst(&gRs, now, n, idleMs);
  chanLog(&gRs, "rs485", now, n);
}

// ---------------------------------------------------------- servo-bus listen --
// The line is open-drain: released = 1, sunk = 0, so a LOW on D4 is a start bit.
// Bit centres: the poll that finds the start bit fires a microsecond or two into
// it, so data bit k is centred at detection + (k + 1.5) bit times. NOTE this is
// deliberately ONE BIT TIME LATER than the engine's own `sb rx`, which starts
// sampling at detection + 0.5 bt and therefore decodes real >> 1 (reported as an
// engine bug; this listener is the independent channel, so it gets it right).
static bool scanSbByte(uint8_t* out, bool* frameErr) {
  if (digitalRead(D4) != LOW) return false;
  *frameErr = false;
  uint32_t bt = gSbBitUs, half = bt / 2 ? bt / 2 : 1;
  uint32_t tb = (uint32_t)micros() + bt + half;    // centre of data bit 0
  uint16_t f = 0;
  for (int k = 0; k < 8; k++) {
    while ((int32_t)((uint32_t)micros() - tb) < 0) { }
    if (digitalRead(D4) == HIGH) f |= (uint16_t)(1u << k);
    tb += bt;                                      // now at the centre of bit 9
  }
  uint8_t par = 0;
  if (gSbEven) {                                   // 8e1/8o1: bit 9 is the parity
    while ((int32_t)((uint32_t)micros() - tb) < 0) { }
    par = (digitalRead(D4) == HIGH) ? 1 : 0;
    tb += bt;
  }
  while ((int32_t)((uint32_t)micros() - tb) < 0) { }   // bit 9 (8n1) / 10 (8ex): the stop
  uint8_t stop = (digitalRead(D4) == HIGH) ? 1 : 0;
  *frameErr = stop ? false : true;
  if (gSbEven) {
    uint8_t p = 0;
    for (int k = 0; k < 8; k++) p ^= (uint8_t)((f >> k) & 1);
    if (p != (uint8_t)(gSbOdd ? (par ^ 1) : par)) return false;   // parity error: byte lost
  }
  if (!stop) return false;                                        // framing error
  *out = (uint8_t)(f & 0xFF);
  return true;
}

static void scanSb(uint32_t now) {
  if (!gAutoSb) return;
  uint32_t per = gSbBitUs * 10u;                   // one whole byte, worst case
  uint32_t budget = APP_SB_BUDGET_US / (per ? per : 1);
  if (budget < 1) budget = 1;                      // very slow baud: one byte per step
  if (budget > 8) budget = 8;                      // and never more than 8, whatever the baud
  int got = 0, err = 0;
  for (uint32_t i = 0; i < budget; i++) {
    if (digitalRead(D4) != LOW) break;             // idle line: stop looking
    uint8_t b = 0; bool ferr = false;
    if (scanSbByte(&b, &ferr)) got++;
    else { err++; if (!ferr) break; }              // framing error: keep scanning the stream
  }
  gSb.perr += (uint32_t)err;
  if (got <= 0) return;
  uint32_t idleMs = (40UL * 1000000UL) / (gSbBaud ? gSbBaud : APP_DEFAULT_SB_BAUD) / 1000 + 2;
  chanBurst(&gSb, now, got, idleMs);
  chanLog(&gSb, "sb", now, got);
}

// ------------------------------------------------- helper-generated traffic --
// A real-looking Modbus/RTU write so the far end (and any probe on A/B) sees
// legitimate frames: addr 0xF8, func 0x06, reg = seq, value = ~seq, CRC-16/MODBUS.
static void loopTick(uint32_t now) {
  if (!gLoopUntil) return;
  if (appAfter(now, gLoopUntil)) {
    halEvtf("app loop done tx=%lu silent=%lu total_rs485=%lu",
            (unsigned long)gLoopTx, (unsigned long)gLoopNoTx, (unsigned long)gRs.total);
    gLoopUntil = 0;
    return;
  }
  if (!appAfter(now, gLoopNext)) return;
  gLoopNext = now + APP_LOOP_PERIOD_MS;
  uint8_t f[APP_FRAME_BYTES];
  f[0] = 0xF8; f[1] = 0x06;
  f[2] = (uint8_t)(gLoopSeq >> 8); f[3] = (uint8_t)(gLoopSeq & 0xFF);
  f[4] = (uint8_t)(~(gLoopSeq >> 8)); f[5] = (uint8_t)(~(gLoopSeq & 0xFF));
  f[6] = (uint8_t)(gLoopSeq & 0x3F);
  uint16_t crc = halCrc16Modbus(f, 7);
  f[7] = (uint8_t)(crc & 0xFF); f[8] = (uint8_t)(crc >> 8);
  gLoopSeq++;
  size_t k = halRs485WriteBytes(f, sizeof(f), 0);   // 0 => the engine's 2-char guard
  if (k) gLoopTx++;
  else {
    gLoopNoTx++;
    // Something closed the uart behind our back (a host `rs485 off`/`safe`). One
    // re-arm, announced: the frame count the operator sees stays honest either way.
    if (gLoopNoTx >= 50u && gLoopRearm == 0) { gLoopRearm = 1; halEvtf("app loop: no TX for %lu frames, re-arming", (unsigned long)gLoopNoTx); armRs485(); }
  }
  if (appAfter(now, gLoopPrint + APP_LOG_PERIOD_MS)) {
    gLoopPrint = now;
    halEvtf("app loop tx=%lu silent=%lu rs485_total=%lu sb_total=%lu up_s=%lu",
            (unsigned long)gLoopTx, (unsigned long)gLoopNoTx, (unsigned long)gRs.total,
            (unsigned long)gSb.total, (unsigned long)((now - gStartMs) / 1000u));
  }
}

// ============================================================================
// public hooks (declared in halberd_test.h, called from src/helper/main.cpp)
// ============================================================================
void helperAppBackground() {
  if (!gAppOn) return;
  uint32_t now = appNow();
  loopTick(now);           // TX first: the frame leaves inside this step
  scanSb(now);             // D4 must be sampled in real time...
  scanRs485(now);          // ...the RS-485 bytes wait in the UART ring meanwhile
}

void helperAppStart(bool autoRs485, bool autoServo) {
  chanReset(&gRs);
  chanReset(&gSb);
  gAutoRs485 = autoRs485;
  gAutoSb = autoServo;
  gStartMs = appNow();
  // Back-date the print clock so the first burst of each channel is visible at once.
  gRs.lastPrint = gSb.lastPrint = gLoopPrint = gStartMs - APP_LOG_PERIOD_MS;
  gLoopUntil = 0;
  gAppOn = true;
  halOkf("app=running rs485=0 sb=0 auto_rs485=%d auto_sb=%d rs485_baud=%lu sb_baud=%lu",
         (int)gAutoRs485, (int)gAutoSb, (unsigned long)gRsBaud, (unsigned long)gSbBaud);
  // Arming AFTER the reply: the engine's own `OK rs485 baud=` line must never
  // overtake this command's reply (F1: exactly one reply per command).
  if (gAutoRs485) armRs485();
  if (gAutoSb) armSb();
}

void helperAppStop() {
  uint32_t rs = gRs.total, sb = gSb.total;
  uint32_t rsf = gRs.bursts, sbf = gSb.bursts;
  bool wasOn = gAppOn;
  gAppOn = false;
  gLoopUntil = 0;
  gAutoRs485 = false;
  gAutoSb = false;
  halOkf("app=stopped rs485=%lu sb=%lu rs485_frames=%lu sb_frames=%lu was_running=%d",
         (unsigned long)rs, (unsigned long)sb, (unsigned long)rsf, (unsigned long)sbf, (int)wasOn);
  parkChannels();          // uartClose() + sbRelease(), through the engine's own paths
}

bool helperAppRunning() { return gAppOn; }

static void dumpChan(AppChan* c, const char* tag) {
  halEvtf("app %s total=%lu frames=%lu err=%lu last_t_ms=%lu up_s=%lu", tag,
          (unsigned long)c->total, (unsigned long)c->bursts, (unsigned long)c->perr,
          (unsigned long)(c->filled ? c->t[(c->hi + APP_RING - 1) % APP_RING] : 0),
          (unsigned long)((appNow() - gStartMs) / 1000u));
  for (uint8_t i = 0; i < c->filled; i++) {              // oldest -> newest
    uint8_t idx = (uint8_t)((c->hi + APP_RING - c->filled + i) % APP_RING);
    halEvtf("app %s t_ms=%lu", tag, (unsigned long)c->t[idx]);
  }
}

void helperAppDump() {
  halEvtf("app state %s up_s=%lu rs485_baud=%lu sb_baud=%lu loop=%s",
          gAppOn ? "running" : "off",
          (unsigned long)((appNow() - gStartMs) / 1000u),
          (unsigned long)gRsBaud, (unsigned long)gSbBaud,
          gLoopUntil ? "on" : "off");
  dumpChan(&gRs, "rs485");
  dumpChan(&gSb, "sb");
  halOkf("app=dumped rs485=%lu sb=%lu loop_tx=%lu loop_silent=%lu",
         (unsigned long)gRs.total, (unsigned long)gSb.total,
         (unsigned long)gLoopTx, (unsigned long)gLoopNoTx);
}

// ============================================================================
// `app ...` verbs. The engine's dispatcher routes any word it does not know to
// the weak halRoleCommand(); src/helper/main.cpp forwards that strongly-typed
// hook here, so `app` needs no change inside the dispatcher itself.
// ============================================================================
static bool parseSbFormat(const char* tok) {
  if (!strcasecmp(tok, "8n1")) { gSbEven = false; gSbOdd = false; return true; }
  if (!strcasecmp(tok, "8e1")) { gSbEven = true;  gSbOdd = false; return true; }
  if (!strcasecmp(tok, "8o1")) { gSbEven = true;  gSbOdd = true;  return true; }
  return false;
}

// True = tok was a baud number (accepted, or rejected with ERR range already sent).
static bool parseBaudTok(const char* tok, uint32_t* out, uint32_t lo, uint32_t hi, bool* bad) {
  long v = 0;
  *bad = false;
  if (!halArgInt(tok, &v)) return false;
  if (v < (long)lo || v > (long)hi) {
    halErrf("range", "baud %lu..%lu", (unsigned long)lo, (unsigned long)hi);
    *bad = true;
    return true;
  }
  *out = (uint32_t)v;
  return true;
}

static void appUsage(int err) {
  const char* u = "app start [rs485 [baud]] [sb [baud] [8n1|8e1|8o1]] | app stop | app status | "
                  "app dump | app pulse <pin> <on_ms> <off_ms> <reps> | app pulse stop | "
                  "app loop <seconds|0>";
  if (err) halErrf("usage", "%s", u);
  else     halPrint(u);
}

static bool appStart(int ac, char** av) {
  if (gAppOn) { halErrf("busy", "app already running: app stop first"); return true; }
  bool rs = false, sb = false;
  // Optional per-channel arguments: a number after `rs485` / `sb` is that
  // channel's baud, and 8n1/8e1/8o1 belongs to `sb`. `app start rs485 sb` with
  // no numbers keeps the defaults (115200 8N1 / 38400 8n1) - the bench contract.
  int i = 2;
  bool bad = false;
  for (; i < ac && !bad; i++) {
    if (!strcasecmp(av[i], "rs485") || !strcasecmp(av[i], "485")) {
      rs = true;
      if (i + 1 < ac) {
        uint32_t b = 0; bool rejected = false;
        if (parseBaudTok(av[i + 1], &b, 1200, 921600, &rejected)) {
          if (rejected) { bad = true; break; }
          gRsBaud = b; i++;
        }
      }
      continue;
    }
    if (!strcasecmp(av[i], "sb") || !strcasecmp(av[i], "servo")) {
      sb = true;
      while (i + 1 < ac) {
        uint32_t b = 0; bool rejected = false;
        if (parseBaudTok(av[i + 1], &b, 1200, 2000000, &rejected)) {
          if (rejected) { bad = true; break; }
          gSbBaud = b; gSbBitUs = sbBitUsFor(b); i++; continue;
        }
        if (parseSbFormat(av[i + 1])) { i++; continue; }
        break;
      }
      if (bad) break;
      continue;
    }
    break;
  }
  if (bad) return true;
  if (i < ac) { halErrf("usage", "app start [rs485 [baud]] [sb [baud] [8n1|8e1|8o1]]"); return true; }
  if (!rs && !sb) { rs = true; sb = true; }     // bare `app start` arms both listeners
  helperAppStart(rs, sb);
  return true;
}

// `app pulse` re-uses the engine's own pulse state machine, verbatim: one
// implementation of the pin transition, of the argument ranges and of the
// `EVT pulse done` line it ends with. The engine's grammar is
// `pulse <pin> <on_ms> [off_ms] [reps]`, so that is what this verb takes.
static bool appPulse(int ac, char** av) {
  if (ac < 3) { halErrf("usage", "app pulse <pin> <on_ms> [off_ms] [reps] | app pulse stop"); return true; }
  char line[72];
  if (!strcasecmp(av[2], "stop")) {
    halOkf("app=pulse stop -> abort (blink/pulse/sweep/capture are engine-wide)");
    engineLine("abort");
    return true;
  }
  uint8_t pin = halPinByBoardName(av[2]);
  if (pin == 255) { halErrf("range", "pin=%s", av[2]); return true; }
  if (ac < 4) { halErrf("usage", "app pulse <pin> <on_ms> [off_ms] [reps]"); return true; }
  for (int i = 3; i < ac && i <= 5; i++) {           // numbers only; the engine owns the limits
    long v = 0;
    if (!halArgInt(av[i], &v) || v < 0 || v > 100000) { halErrf("range", "pulse numbers 0..100000"); return true; }
  }
  snprintf(line, sizeof(line), "pulse %s", halPinName(pin));
  for (int i = 3; i < ac && i <= 5; i++) {
    strncat(line, " ", sizeof(line) - strlen(line) - 1);
    strncat(line, av[i], sizeof(line) - strlen(line) - 1);
  }
  if (ac > 6) { halErrf("usage", "app pulse <pin> <on_ms> [off_ms] [reps]"); return true; }
  halOkf("app=pulse %s -> %s", gAppOn ? "running" : "off", line);
  engineLine(line);              // the engine's own OK/EVT lines follow this reply
  return true;
}

static bool appLoop(int ac, char** av) {
  if (ac < 3) { halErrf("usage", "app loop <seconds|0>"); return true; }
  long secs = 0;
  if (!halArgInt(av[2], &secs) || secs < 0 || secs > 3600) { halErrf("range", "seconds 0..3600"); return true; }
  if (secs == 0) {
    uint32_t tx = gLoopTx;
    if (!gAppOn) { halErrf("busy", "app not running: app start first"); return true; }
    gLoopUntil = 0;
    halOkf("app=loop=off tx=%lu rs485=%lu", (unsigned long)tx, (unsigned long)gRs.total);
    return true;
  }
  if (gLoopUntil) {
    halErrf("busy", "app loop already running (%lu s left)",
            (unsigned long)((gLoopUntil - appNow()) / 1000u + 1));
    return true;
  }
  uint32_t now = appNow();
  gLoopUntil = now + (uint32_t)secs * 1000u;
  gLoopNext = now;
  gLoopTx = gLoopNoTx = gLoopSeq = 0; gLoopRearm = 0;
  gLoopPrint = now - APP_LOG_PERIOD_MS;
  bool needArm = !gRsArmedByApp;
  halOkf("app=loop secs=%ld period_ms=%u len=%u uart=%s", secs,
         (unsigned)APP_LOOP_PERIOD_MS, (unsigned)APP_FRAME_BYTES, needArm ? "arming" : "open");
  if (needArm) armRs485();       // traffic needs the uart open even if nobody listens
  return true;
}

bool halHelperRoleCommand(char** av, int ac) {
  if (!av || !av[0] || strcasecmp(av[0], "app")) return false;
  if (ac < 2 || !strcasecmp(av[1], "help")) { appUsage(1); return true; }
  if (!strcasecmp(av[1], "start"))  return appStart(ac, av);
  if (!strcasecmp(av[1], "stop"))   { helperAppStop(); return true; }
  if (!strcasecmp(av[1], "status")) {
    halOkf("app=%s rs485=%lu sb=%lu auto_rs485=%d auto_sb=%d rs485_frames=%lu sb_frames=%lu "
           "sb_err=%lu loop=%s",
           gAppOn ? "running" : "off",
           (unsigned long)gRs.total, (unsigned long)gSb.total,
           (int)gAutoRs485, (int)gAutoSb,
           (unsigned long)gRs.bursts, (unsigned long)gSb.bursts,
           (unsigned long)gSb.perr, gLoopUntil ? "on" : "off");
    return true;
  }
  if (!strcasecmp(av[1], "dump"))   { helperAppDump(); return true; }
  if (!strcasecmp(av[1], "pulse"))  return appPulse(ac, av);
  if (!strcasecmp(av[1], "loop"))   return appLoop(ac, av);
  appUsage(1);
  return true;
}

#endif  // HALBERD_ROLE_HELPER
