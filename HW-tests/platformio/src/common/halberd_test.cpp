// ============================================================================
// halberd_test.cpp - line-command engine shared by the two HALBERD_V3 test
// roles. The PC side is pc/halberd_test.py; `help` lists the commands.
//
// The engine owns every pin transition so that the safety rules of this board
// cannot be bypassed by a host mistake:
//   * LEDs are ACTIVE-HIGH and their FET gates have no pull resistors, so they
//     are driven LOW at boot / `safe` instead of being left floating.
//   * D4 is open-drain-only - `halApply`/`halDrive` refuse a
//     push-pull HIGH on it, because SERVO_BUS_TX LOW sinks the same net through
//     Q9 and D4 HIGH + SBUS LOW is a short.
//   * RS485_TERM_CTRL is the LED of a solid-state relay: it may only be pulsed
//     from inside one command and is always released afterwards.
//   * EN_I2C1/2 gate the pull-up bias and float at reset - owned by i2c code.
//   * bus pads are parked as inputs whenever their subsystem is idle.
// ============================================================================
#include "halberd_test.h"
#include "pins_arduino.h"
#include HAL_PINS_HEADER
#include <new>

extern "C" unsigned int PINCOUNT_fn();
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

extern "C" {
 #include "nrf_gpio.h"
}


Stream* g_host = NULL;

// ============================================================== engine state ==
static void feed();                       // watchdog hook (see below)

// blink <pin> on/off/cycles - non-blocking, owned by halBackground()
struct Blink { bool used; uint8_t pin; uint16_t onMs, offMs; int32_t cycles;
               uint32_t next; uint8_t state; uint32_t edges; };
static Blink g_blink[4];
static int   g_blinkN = 0;

// pulse <pin> on/off [reps] [gap] - non-blocking square/trained output
struct Pulse { bool used; uint8_t pin; uint16_t onMs, offMs; int32_t reps;
               uint32_t next; uint8_t state; uint32_t idx; };
static Pulse g_pulse[4];

// capture/count - passive edge counting on an input pin
struct Capture { bool used; uint8_t pin; bool rising; bool falling; bool lvlHigh;
                 uint32_t edges, highs, lows; uint32_t highUs, lowUs;
                 uint32_t tRise[30], tFall[30]; uint8_t nRise, nFall;
                 uint8_t last; uint32_t lastChange; };
static Capture g_cap[6];
static bool    g_capActive = false;

// pwm <pin> freq duty on S0..S3 (and any PWM-capable pad) + sweep
struct PwmOut2 { bool used; uint8_t pin; float hz, duty; uint32_t measUs;
                 uint32_t measPeriodUs; uint32_t tSeen, tRise; bool haveRise; int32_t samples; };
static PwmOut2 g_pwm[8];
struct Sweep { bool used, done; uint8_t pin; float fromUs, toUs, stepUs, periodUs;
               float cur; uint32_t nextMs, dwellMs; uint32_t nSteps, iStep; };
static Sweep   g_sweep[4];

// adcout <channel> duty - the nRF52840 has no DAC, so "analogue out" is 2 kHz PWM
// that the partner board (or an external RC) averages. Index 0..7 = A0..A7.
struct AOut { bool used; uint8_t pin; float duty; };
static AOut    g_aout[10];
static uint16_t g_aoutHz = 2000;

// rs485
static bool     g_rs485Open = false;
static uint32_t g_rs485Baud = 115200;
static uint32_t g_rs485GuardUs = 0;              // 0 => 2 char times
static bool     g_rs485Echo = false;             // helper: mirror every byte back
static uint32_t g_rs485TxOk = 0, g_rs485RxOk = 0, g_rs485EchoCnt = 0, g_rs485Err = 0;
static uint16_t g_termPulseUs = 0;               // >0: auto-release counter
static uint8_t  g_termCount = 0;
static uint32_t g_termOffAt = 0;

// servo bus (D4 + SERVO_BUS_TX): half-duplex, hardware UART (UARTE1): TX = SERVO_BUS_TX (drives
// the Q8/Q9 sink), RX = the D4 pad. Everything sent is heard again on RX (own echo).
struct SBus {
  uint32_t baud; uint8_t mode;                    // 0=released, 1=uart open
  bool     evenParity; bool parityOdd; uint8_t stopBits;
  uint32_t tBitUs;                               // 1e6/baud
  uint8_t  lastOwner;                             // 0 none, 1 sb
  uint32_t nTxA, nRxA, nErrParityA, nOvfA;
};
static SBus g_sb;
static bool     g_sbOpen = false;
static bool     g_sbEcho = false;                // helper: mirror every byte back on the bus

// poll stream
static bool     g_pollOn = false;
static uint32_t g_pollPeriodMs = 100, g_pollNext = 0, g_pollSeq = 0;
static uint8_t  g_pollPins[24]; static uint8_t g_pollN = 0;
static uint8_t  g_pollLast[24];
static uint32_t g_upAtPoll = 0;

// misc
static bool     g_atRs485 = false, g_atSb = false;
static char     g_boardId[24] = "";
static bool     g_wdtOn = false;
static uint32_t g_wdtMs = 2000;

// forward declarations of the driver layer further down in this file
static uint32_t tMs();
static void     delayUs(uint32_t us);
static void     halPwmOffAll();
static void     halUartCloseForSafe();
static void     uartOpen(uint32_t baud);
static void     uartClose();
static int      uartRx(uint8_t* b, int max, uint32_t winMs);
static void     sbRelease();
static void     sbUartClose();
static void     sbSendBytes(const uint8_t* b, int n);
static int      sbRecvBytes(uint8_t* b, int max, uint32_t timeoutMs, int* parityErrs);
static void     pollTick();
static void     capTick();
static void     atMirror();

// --------------------------------------------------------------- reply/args --
static void wr(const char* s) { g_host->print(s); }
static void wrln(const char* s) { g_host->println(s); }

void halOk() { wrln("OK"); }

void halOkf(const char* fmt, ...) {
  char buf[208];
  va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
  wr("OK "); wrln(buf);
}

void halErrf(const char* code, const char* fmt, ...) {
  char buf[208];
  va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
  wr("ERR "); wr(code);
  if (buf[0]) { wr(" "); wrln(buf); } else { wrln(""); }
}

void halPrint(const char* fmt, ...) {
  char buf[208];
  va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
  wrln(buf);
}

void halEvtf(const char* fmt, ...) {
  char buf[208];
  va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
  wr("EVT "); wrln(buf);
}

const char* halRoleName() {
#ifdef HALBERD_ROLE_HELPER
  return "helper";
#else
  return "dut";
#endif
}

bool halIsHelper() {
#ifdef HALBERD_ROLE_HELPER
  return true;
#else
  return false;
#endif
}

int halSplit(char* line, char** argv, int maxArgc) {
  int n = 0;
  char* p = strtok(line, " \t");
  while (p && n < maxArgc) { argv[n++] = p; p = strtok(NULL, " \t"); }
  return n;
}

bool halArgInt(const char* tok, long* out) {
  char* end = NULL;
  *out = strtol(tok, &end, 0);
  return end != tok && *end == '\0';
}

static bool tokIs(const char* a, const char* b) { return a && !strcasecmp(a, b); }

int halLevelWord(const char* tok) {
  if (tokIs(tok, "0") || tokIs(tok, "low")) return 0;
  if (tokIs(tok, "1") || tokIs(tok, "high")) return 1;
  if (tokIs(tok, "z") || tokIs(tok, "release") || tokIs(tok, "in") || tokIs(tok, "off")) return 2;
  return -1;
}

bool halHexToBytes(const char* tok, uint8_t* out, int max, int* n) {
  int i = 0;
  for (const char* p = tok; *p; ) {
    if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) return false;
    if (i >= max) return false;
    char b[3] = { p[0], p[1], 0 };
    out[i++] = (uint8_t)strtol(b, NULL, 16);
    p += 2;
  }
  *n = i;
  return i > 0;
}

void halBytesToHex(const uint8_t* b, int n, char* out) {
  static const char* H = "0123456789ABCDEF";
  for (int i = 0; i < n; i++) { out[2*i] = H[b[i] >> 4]; out[2*i+1] = H[b[i] & 15]; }
  out[2*n] = 0;
}

uint16_t halCrc16Modbus(const uint8_t* d, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}



// ------------------------------------------------------------- pin registry --
struct PinState { uint8_t mode; uint8_t lvl; };
static PinState g_pin[HAL_PINS];

// Pin names come from HAL_PIN_TABLE in src/pins/<variant>.h (name = the variant's symbol, index =
// its value), so the table follows the variant when pins are renamed or renumbered.
typedef struct { const char* a; const char* b; const char* c; uint8_t pin; } Alias;
#define HAL_PIN_ROW(sym, alt1, alt2) {#sym, alt1, alt2, (uint8_t)(sym)},
static const Alias g_alias[] = { HAL_PIN_TABLE(HAL_PIN_ROW) };
static_assert(sizeof(g_alias) / sizeof(g_alias[0]) == HAL_PINS,
              "HAL_PIN_TABLE must name every pin of the variant");

uint8_t halPinByBoardName(const char* tok) {
  if (!tok || !*tok) return 255;
  for (unsigned i = 0; i < sizeof(g_alias)/sizeof(g_alias[0]); i++) {
    if (tokIs(tok, g_alias[i].a) || (g_alias[i].b && tokIs(tok, g_alias[i].b))
        || (g_alias[i].c && tokIs(tok, g_alias[i].c))) return g_alias[i].pin;
  }
  char* end = NULL;
  long v = strtol(tok, &end, 10);
  if (end != tok && *end == '\0' && v >= 0 && v < (long)(sizeof(g_pin)/sizeof(g_pin[0])))
    return (uint8_t)v;
  return 255;
}

const char* halPinName(uint8_t p) {
  for (unsigned i = 0; i < sizeof(g_alias)/sizeof(g_alias[0]); i++)
    if (g_alias[i].pin == p) return g_alias[i].a;
  return "?";
}

uint8_t halModeOf(uint8_t p) { return p < sizeof(g_pin)/sizeof(g_pin[0]) ? g_pin[p].mode : 255; }
int     halLvlOf(uint8_t p) { return p < sizeof(g_pin)/sizeof(g_pin[0]) ? g_pin[p].lvl : -1; }

// Central pin applier. Returns NULL on success, else a short error tag for ERR.
const char* halApply(uint8_t pin, int mode, int lvl) {
  if (pin >= HAL_PINS) return "range";
  if (g_sbOpen && (pin == SERVO_BUS_TX || pin == D4)) sbUartClose();   // the uart owns both pads
  if (pin == RS485_TX || pin == RS485_RX) {
    if (mode != HALM_IN) return "owned";            // owned by the RS-485 uart
  }
  if (pin == D4 && mode == HALM_OUT && lvl == 1) return "d4od";   // short risk: open-drain path instead
  if (pin == SERVO_BUS_TX && mode == HALM_OUT && lvl == 0 && g_pin[D4].mode == HALM_OUT && g_pin[D4].lvl == 1)
    return "d4short";

  PinState& s = g_pin[pin];
  switch (mode) {
    case HALM_IN:  pinMode(pin, INPUT);          s.mode = HALM_IN;  s.lvl = 1; break;
    case HALM_OUT: pinMode(pin, OUTPUT);         digitalWrite(pin, lvl ? HIGH : LOW);
                                                    s.mode = HALM_OUT; s.lvl = (uint8_t)(lvl ? 1 : 0); break;
    case HALM_PU:  pinMode(pin, INPUT_PULLUP);   s.mode = HALM_PU;  s.lvl = (digitalRead(pin) == HIGH); break;
    case HALM_PD:  pinMode(pin, INPUT_PULLDOWN); s.mode = HALM_PD;  s.lvl = (digitalRead(pin) == HIGH); break;
    case HALM_OD:
      // Emulated open-drain: this core has no OPEN_DRAIN PinMode. LOW drives the pad
      // push-pull low (the sink we want, same effect as Q9); anything else releases it
      // to an input so the external pull-up (R22 on D4) decides. A released line can
      // therefore never be driven HIGH by firmware - which is the D4 interlock.
      if (lvl == 0) { pinMode(pin, OUTPUT); digitalWrite(pin, LOW); s.lvl = 0; }
      else          { pinMode(pin, INPUT);                          s.lvl = 1; }
      s.mode = HALM_OD; break;
    default: return "mode";
  }
  return NULL;
}

// Safe / inert state: every pad high-impedance except the four control pins that
// must not be left floating on this board. Called from setup() and by `safe`.
void halSafe() {
  halPwmOffAll();
  sbRelease();
  uartClose();
  for (uint8_t p = 0; p < sizeof(g_pin)/sizeof(g_pin[0]); p++) halApply(p, HALM_IN, 1);
  for (uint8_t i = 0; i < LED_N; i++) halApply(LED_PIN[i], HALM_OUT, 0);   // active-HIGH: 0 = off
  halApply(EN_I2C1, HALM_OUT, 0);
  halApply(EN_I2C2, HALM_OUT, 0);
  halApply(RS485_DE, HALM_OUT, 0);          // receive mode, matches R24
  halApply(RS485_TERM, HALM_OUT, 0);        // terminator OFF, SSR LED unpowered
  halApply(SERVO_BUS_TX, HALM_OUT, 1);      // released: D4 usable as a plain line
  for (uint8_t i = 0; i < BUS_N; i++) halApply(BUS_PIN[i], HALM_IN, 1);
  g_blinkN = 0;
  for (unsigned i = 0; i < sizeof(g_blink)/sizeof(g_blink[0]); i++) g_blink[i].used = false;
  for (unsigned i = 0; i < sizeof(g_cap)/sizeof(g_cap[0]); i++) { g_cap[i].used = false; g_cap[i].pin = 0; }
  for (unsigned i = 0; i < sizeof(g_sweep)/sizeof(g_sweep[0]); i++) g_sweep[i].used = false;
  g_capActive = false;
  g_pollOn = false;
  g_termPulseUs = 0;
}


// ============================================================================
// driver layer
// ============================================================================
#include "mbed.h"
#include <new>
using mbed::PwmOut;

static uint32_t tMs() { return millis(); }

// micros() on this target is a free-running 1 MHz timer; the loop bound keeps
// long waits cheap while staying accurate to a few microseconds near a bit edge.
static void delayUs(uint32_t us) {
  uint32_t t0 = micros();
  while ((uint32_t)(micros() - t0) < us) { }
}

// ----------------------------------------------------------------- ADC (V) ---
// The Arduino/mbed core already owns the SAADC (variant.cpp sets gain 1/4 and
// the VDD-derived reference), so the engine reads through `analogRead()` and
// reports BOTH the raw code and a nominal millivolt value. Absolute accuracy is
// established at test time in software: phase P5 drives 0 V and 3.3 V from the
// partner board and fits slope/offset per channel, which is better than trusting
// an uncalibrated bandgap on a fresh assembly.
static uint16_t adcReadCode(uint8_t aIdx, int oversample) {
  if (aIdx > 7) return 0;
  uint8_t pin = J8_ANA_PIN[aIdx];
  halApply(pin, HALM_IN, 1);                      // make sure no driver is left on
  analogReadResolution(10);
  uint32_t acc = 0;
  int n = constrain(oversample, 1, 64);
  for (int i = 0; i < n; i++) { acc += (uint32_t)analogRead(pin); halWdtFeed(); }
  uint32_t v = acc / n;
  return (uint16_t)(v > 1023 ? 1023 : v);
}

float halVddVolts() { return 3.3f; }   // nominal rail: see the P5 calibration note

float halAdcMillivolts(uint16_t code) { return (float)code * 3300.0f / 1023.0f; }

// On-die temperature: nRF52840 has a TEMP peripheral (0.25 C LSB, two's
// complement in the low 10 bits). Started once; the value keeps updating.
float halTempC() {
#ifdef NRF_TEMP
  static bool started = false;
  if (!started) { NRF_TEMP->TASKS_START = 1; started = true; }
  for (int i = 0; i < 2000 && !NRF_TEMP->EVENTS_DATARDY; i++) { }   // ~0.9 ms worst case
  NRF_TEMP->EVENTS_DATARDY = 0;
  int32_t raw = (int32_t)NRF_TEMP->TEMP;
  if (raw & 0x200) raw -= 0x400;
  return (float)raw / 4.0f;
#else
  return 0.0f;
#endif
}

// ------------------------------------------------------------------ PWM out --
// One slot per pad. `sweep` and `adcout` both drive these, and the self-measured
// duty of a pad is impossible from the same object, so we compute it from what
// was programmed (the partner/scope is the real measurement).
struct PwmSlot {
  bool    used;
  uint8_t pin;
  PwmOut* pw;
  float   hz;
  float   duty;          // 0..1
  bool    parkLow;       // park LOW as plain output when released
};
static PwmSlot g_slots[12];

static void slotRelease(uint8_t pin, bool parkLow);

// Servo-style pulses: a push-pull DigitalOut, idle LOW, HIGH for the pulse width. Same method as the
// Arduino Servo library (Ticker starts the pulse, Timeout ends it), so the pad is plain active-high
// push-pull whatever the hardware PWM block does.
struct PulseGen {
  bool used; uint8_t pin;
  mbed::DigitalOut* out;
  mbed::Ticker  tick;
  mbed::Timeout stop;
  uint32_t highUs;
  void rise() { out->write(1); stop.attach_us(mbed::callback(this, &PulseGen::fall), highUs); }
  void fall() { out->write(0); }
};
static PulseGen* g_pgen[8];

static void pulseRelease(uint8_t pin) {
  for (unsigned i = 0; i < sizeof(g_pgen)/sizeof(g_pgen[0]); i++) {
    PulseGen* g = g_pgen[i];
    if (g && g->pin == pin) {
      g->tick.detach(); g->stop.detach();
      delete g->out; delete g; g_pgen[i] = NULL;
    }
  }
}

static bool pulseSet(uint8_t pin, uint32_t highUs, uint32_t perUs) {
  if (perUs < 200 || highUs > perUs) return false;
  slotRelease(pin, false);                    // drops a hardware PWM or older pulses on the same pad
  unsigned k = 0;
  while (k < sizeof(g_pgen)/sizeof(g_pgen[0]) && g_pgen[k]) k++;
  if (k == sizeof(g_pgen)/sizeof(g_pgen[0])) return false;
  PulseGen* g = new (std::nothrow) PulseGen();
  if (!g) return false;
  g->used = true; g->pin = pin; g->highUs = highUs;
  g->out = new (std::nothrow) mbed::DigitalOut(digitalPinToPinName(pin), highUs >= perUs ? 1 : 0);
  if (!g->out) { delete g; return false; }
  g_pgen[k] = g;
  if (highUs > 0 && highUs < perUs) g->tick.attach_us(mbed::callback(g, &PulseGen::rise), perUs);
  g_pin[pin].mode = HALM_PWM;
  g_pin[pin].lvl = (uint8_t)(highUs * 2 > perUs ? 1 : 0);
  return true;
}

static PwmSlot* slotFor(uint8_t pin) {
  for (unsigned i = 0; i < sizeof(g_slots)/sizeof(g_slots[0]); i++)
    if (g_slots[i].used && g_slots[i].pin == pin) return &g_slots[i];
  for (unsigned i = 0; i < sizeof(g_slots)/sizeof(g_slots[0]); i++) {
    if (!g_slots[i].used) {
      g_slots[i].used = true; g_slots[i].pin = pin;
      g_slots[i].pw = new (std::nothrow) PwmOut(digitalPinToPinName(pin));
      if (!g_slots[i].pw) { g_slots[i].used = false; return NULL; }
      g_slots[i].hz = 0; g_slots[i].duty = 0; g_slots[i].parkLow = false;
      return &g_slots[i];
    }
  }
  return NULL;
}

static bool slotSet(uint8_t pin, float hz, float duty) {
  if (hz < 1.0f || hz > 200000.0f) return false;
  if (duty < 0.0f) duty = 0.0f;
  if (duty > 1.0f) duty = 1.0f;
  pulseRelease(pin);
  PwmSlot* s = slotFor(pin);
  if (!s) return false;
  // The mbed nRF PwmOut drives the pad active-low (measured on hardware: the
  // pad is HIGH for period-pulse), so program the complement.
  float perUs = 1000000.0f / hz;
  s->pw->period_us((int)perUs);
  s->pw->pulsewidth_us((int)(perUs * (1.0f - duty) + 0.5f));
  s->hz = hz; s->duty = duty;
  g_pin[pin].mode = HALM_PWM;
  g_pin[pin].lvl = (uint8_t)(duty > 0.5f ? 1 : 0);
  return true;
}

static void slotRelease(uint8_t pin, bool parkLow) {
  pulseRelease(pin);
  for (unsigned i = 0; i < sizeof(g_slots)/sizeof(g_slots[0]); i++) {
    if (g_slots[i].used && g_slots[i].pin == pin) {
      if (g_slots[i].pw) { g_slots[i].pw->pulsewidth_us(0); delete g_slots[i].pw; }
      g_slots[i].used = false; g_slots[i].pw = NULL;
      break;
    }
  }
  if (parkLow) halApply(pin, HALM_OUT, 0);
  else         halApply(pin, HALM_IN, 1);
}

static void halPwmOffAll() {
  for (unsigned i = 0; i < sizeof(g_pgen)/sizeof(g_pgen[0]); i++)
    if (g_pgen[i]) { uint8_t p = g_pgen[i]->pin; pulseRelease(p); halApply(p, HALM_IN, 1); }
  for (unsigned i = 0; i < sizeof(g_slots)/sizeof(g_slots[0]); i++) {
    if (g_slots[i].used) slotRelease(g_slots[i].pin, false);
  }
  for (unsigned i = 0; i < sizeof(g_aout)/sizeof(g_aout[0]); i++) g_aout[i].used = false;
  for (unsigned i = 0; i < sizeof(g_pwm)/sizeof(g_pwm[0]); i++) g_pwm[i].used = false;
  for (unsigned i = 0; i < sizeof(g_sweep)/sizeof(g_sweep[0]); i++) g_sweep[i].used = false;
}

bool pinIsPwmCapable(uint8_t pin) { return pin < HAL_PINS; }

// ------------------------------------------------------------------ RS-485 ---
// Serial2 (SerialRS485) is built from SERIAL2_TX/RX = the transceiver pads (P0.21 / P0.23).
// Serial1 stays on the old D12/D13 tool pins and is not used here.
// DE also gates ~RE, so the receiver is deaf while we transmit: any byte that
// appears on RX after we release DE is real traffic from the far end.
static void uartOpen(uint32_t baud) {
  if (g_rs485Open) { g_rs485Open = false; Serial2.end(); }
  halApply(RS485_DE, HALM_OUT, 0);
  Serial2.begin(baud);
  g_rs485Open = true;
  g_rs485Baud = baud;
  g_rs485GuardUs = (baud ? (20UL * 1000000UL) / baud : 200);   // 2 char times at 8N1 -> ~2.08
}

static void uartClose() {
  if (g_rs485Open) { Serial2.flush(); Serial2.end(); g_rs485Open = false; }
  halApply(RS485_TX, HALM_IN, 1);   // the uart object is gone: hand the pads back
  halApply(RS485_RX, HALM_IN, 1);
  halApply(RS485_DE, HALM_OUT, 0);
  halApply(RS485_TERM, HALM_OUT, 0);
}

static void halUartCloseForSafe() { uartClose(); }

// Transmit n bytes with DE asserted, then hold DE for guard_us after the last
// stop bit has physically left the shift register (flush only covers the TX
// buffer, not the shifter) - without the extra char time the far end sees a
// truncated frame.
size_t halRs485WriteBytes(const uint8_t* b, size_t n, uint32_t guard_us) {
  if (!g_rs485Open) return 0;
  halApply(RS485_DE, HALM_OUT, 1);
  delayUs(20);                                   // DE->driver-enable turnaround
  size_t k = Serial2.write(b, n);
  Serial2.flush();
  if (guard_us) delayUs(guard_us);
  halApply(RS485_DE, HALM_OUT, 0);
  delayUs(20);                                   // RE recovery before listening
  if (k) g_rs485TxOk++; else g_rs485Err++;
  return k;
}

// Collect bytes for win_ms; bytes are grouped into frames on a >3.5 char gap of
// silence (Modbus idle) so the host gets a frame count as well as a byte count.
int halRs485ReadBytes(uint8_t* b, int max, uint32_t win_ms) {
  if (!g_rs485Open) return -1;
  uint32_t t0 = millis(), last = t0, idleMs = (40UL * 1000000UL / g_rs485Baud) / 1000 + 2;
  int n = 0;
  while ((uint32_t)(millis() - t0) < win_ms) {
    while (Serial2.available() && n < max) {
      b[n++] = (uint8_t)Serial2.read();
      last = millis();
    }
    if (n && (uint32_t)(millis() - last) > idleMs) break;    // end of frame
    yield();
  }
  if (n) g_rs485RxOk += n;
  return n;
}

int halRs485Frames(const uint8_t* b, int n) {
  if (n <= 0) return 0;
  uint32_t idleUs = (40UL * 1000000UL) / g_rs485Baud;
  (void)idleUs;                     // frame grouping is done by the caller's windows
  int frames = 1;
  for (int i = 0; i < n; i++) if (b[i] == 0x01 && i) frames++;   // cheap: counts ft5 addr
  return frames;
}

// The 120R terminator is a solid-state relay LED: pulsed only, capped, and never
// left on, because it is a continuous 1 mA load the moment the pin goes HIGH.
static void termPulse(uint32_t hold_ms) {
  if (hold_ms > 200) hold_ms = 200;                        // SSR LED duty guard
  halApply(RS485_TERM, HALM_OUT, 1);
  g_termCount++;
  delay(hold_ms);
  halApply(RS485_TERM, HALM_OUT, 0);
}

// ---------------------------------------------------------------- servo bus --
// D4 (J7.3) is the single-wire bus. SERVO_BUS_TX drives Q8 -> Q9 which sinks D4 (not inverting:
// LOW on the pin = D4 LOW, idle HIGH through R22). A hardware UART with TX = SERVO_BUS_TX and
// RX = the D4 pad therefore sends AND hears itself: every byte sent comes back as an echo.
//
// The UART is driven directly on UARTE1 (EasyDMA), not through the mbed serial class: the mbed
// receive path loses and repeats bytes at 1 Mbaud, which corrupted the Feetech replies.
// Receiving runs into a DMA buffer; sbSync() moves what arrived into a ring. Stopping and
// restarting the receiver is lossless because the 4-byte UARTE FIFO keeps collecting meanwhile.
static NRF_UARTE_Type* const SBU = NRF_UARTE1;
static uint8_t  g_sbDma[256];
static uint8_t  g_sbRing[512];
static volatile uint16_t g_sbHead = 0, g_sbTail = 0;
static uint8_t  g_sbTxBuf[128];

static uint32_t sbPinNo(uint8_t pin) { return (uint32_t)digitalPinToPinName(pin); }

static bool sbWaitEvent(volatile uint32_t* ev, uint32_t us) {
  uint32_t t0 = micros();
  while (!*ev) { if ((uint32_t)(micros() - t0) > us) return false; }
  return true;
}

static void sbRxStart() {
  SBU->EVENTS_ENDRX = 0; SBU->EVENTS_RXTO = 0; SBU->EVENTS_RXSTARTED = 0;
  SBU->RXD.PTR = (uint32_t)g_sbDma;
  SBU->RXD.MAXCNT = sizeof(g_sbDma);
  SBU->TASKS_STARTRX = 1;
}

static void sbSync() {
  if (!g_sbOpen) return;
  SBU->TASKS_STOPRX = 1;
  sbWaitEvent(&SBU->EVENTS_RXTO, 300);
  if (!SBU->EVENTS_ENDRX) sbWaitEvent(&SBU->EVENTS_ENDRX, 300);
  uint32_t amount = SBU->EVENTS_ENDRX ? SBU->RXD.AMOUNT : 0;
  for (uint32_t i = 0; i < amount; i++) {
    uint16_t nh = (g_sbHead + 1) % sizeof(g_sbRing);
    if (nh == g_sbTail) { g_sb.nOvfA++; break; }
    g_sbRing[g_sbHead] = g_sbDma[i];
    g_sbHead = nh;
  }
  sbRxStart();
}

static int sbAvail() {
  if (!g_sbOpen) return 0;
  if (SBU->EVENTS_RXDRDY) { SBU->EVENTS_RXDRDY = 0; sbSync(); }
  return (int)((g_sbHead + sizeof(g_sbRing) - g_sbTail) % sizeof(g_sbRing));
}

static uint8_t sbReadByte() {
  uint8_t v = g_sbRing[g_sbTail];
  g_sbTail = (g_sbTail + 1) % sizeof(g_sbRing);
  return v;
}

static void sbUartClose() {
  if (g_sbOpen) {
    SBU->TASKS_STOPRX = 1;
    sbWaitEvent(&SBU->EVENTS_RXTO, 300);
    SBU->ENABLE = UARTE_ENABLE_ENABLE_Disabled;
    SBU->PSEL.TXD = 0xFFFFFFFF;
    SBU->PSEL.RXD = 0xFFFFFFFF;
  }
  g_sbOpen = false;
}

static void sbRelease() {
  g_sb.lastOwner = 0;
  g_sbEcho = false;
  sbUartClose();
  halApply(SERVO_BUS_TX, HALM_OUT, 1);   // Q8 on -> Q9 off -> line floated by R22
  halApply(D4, HALM_IN, 1);              // pad reads the line
}

static void sbUartOpen() {
  if (g_sbOpen) return;
  halApply(SERVO_BUS_TX, HALM_OUT, 1);
  halApply(D4, HALM_IN, 1);
  SBU->ENABLE = UARTE_ENABLE_ENABLE_Disabled;
  SBU->PSEL.TXD = sbPinNo(SERVO_BUS_TX);
  SBU->PSEL.RXD = sbPinNo(D4);
  SBU->PSEL.RTS = 0xFFFFFFFF;
  SBU->PSEL.CTS = 0xFFFFFFFF;
  SBU->BAUDRATE = (uint32_t)((((uint64_t)g_sb.baud << 32) / 16000000ULL + 0x800) & 0xFFFFF000ULL);
  SBU->CONFIG = g_sb.evenParity ? (UARTE_CONFIG_PARITY_Included << UARTE_CONFIG_PARITY_Pos) : 0;
  SBU->SHORTS = 0;
  SBU->EVENTS_RXDRDY = 0;
  SBU->ENABLE = UARTE_ENABLE_ENABLE_Enabled;
  g_sbHead = g_sbTail = 0;
  g_sbOpen = true;
  sbRxStart();
  g_sb.lastOwner = 1;
}

static uint32_t sbCharUs() { return (11UL * 1000000UL) / (g_sb.baud ? g_sb.baud : 115200); }

static void sbSendBytes(const uint8_t* b, int n) {
  sbUartOpen();
  if (n > (int)sizeof(g_sbTxBuf)) n = sizeof(g_sbTxBuf);
  memcpy(g_sbTxBuf, b, n);
  SBU->EVENTS_ENDTX = 0; SBU->EVENTS_TXSTOPPED = 0;
  SBU->TXD.PTR = (uint32_t)g_sbTxBuf;
  SBU->TXD.MAXCNT = n;
  SBU->TASKS_STARTTX = 1;
  sbWaitEvent(&SBU->EVENTS_ENDTX, (uint32_t)n * sbCharUs() + 2000);
  SBU->TASKS_STOPTX = 1;
  sbWaitEvent(&SBU->EVENTS_TXSTOPPED, 2000);
  delayUs(sbCharUs() * 2);                        // the last stop bit must have left the shifter
  g_sb.nTxA += n;
}

// Collect up to `max` bytes. Stops at `want` bytes, at the window end, or (want == 0) after an
// idle gap that follows received data.
static int sbCollect(uint8_t* b, int max, uint32_t windowMs, int want) {
  sbUartOpen();
  int n = 0;
  uint32_t t0 = millis(), last = t0, idleMs = (sbCharUs() * 4) / 1000 + 2;
  while ((uint32_t)(millis() - t0) < windowMs && n < max) {
    while (sbAvail() && n < max) { b[n++] = sbReadByte(); last = millis(); }
    if (want > 0 && n >= want) break;
    if (want == 0 && n && (uint32_t)(millis() - last) > idleMs) break;
    halWdtFeed();
  }
  g_sb.nRxA += n;
  return n;
}

static int sbRecvBytes(uint8_t* b, int max, uint32_t timeout_ms, int* parityErrs) {
  if (parityErrs) *parityErrs = 0;
  return sbCollect(b, max, timeout_ms, 0);
}

static void sbDiscard() { if (g_sbOpen) while (sbAvail()) sbReadByte(); }

void halSbConfig(uint32_t baud, bool evenParity, bool parityOdd, uint8_t stopBits, uint8_t mode) {
  g_sb.baud = baud ? baud : 115200;
  g_sb.tBitUs = (1000000UL + g_sb.baud / 2) / g_sb.baud;
  g_sb.evenParity = evenParity;
  g_sb.parityOdd = parityOdd;
  g_sb.stopBits = stopBits;
  g_sb.mode = mode;
  if (mode == 0) sbRelease();          // released: the uart is opened again by the next tx/rx
  else { sbUartClose(); sbUartOpen(); }
}

uint8_t* halSbBuffer(int* n) { static uint8_t b[128]; if (n) *n = sizeof(b); return b; }

// Feetech SCS/STS framing. Request: FF FF ID LEN INSTR PARAM... CHK. Reply: FF FF ID LEN ERR PARAM... CHK.
// LEN = number of params + 2, CHK = ~(sum(ID..last PARAM)) & 0xFF (see test-code/serial_servo).
int halFeetechFrame(uint8_t id, uint8_t instr, const uint8_t* params, int nParams, uint8_t* out) {
  out[0] = 0xFF; out[1] = 0xFF; out[2] = id; out[3] = (uint8_t)(nParams + 2); out[4] = instr;
  for (int i = 0; i < nParams; i++) out[5 + i] = params[i];
  uint8_t sum = 0;
  for (int i = 2; i < 5 + nParams; i++) sum += out[i];
  out[5 + nParams] = (uint8_t)(~sum);
  return 6 + nParams;
}

// Find a valid packet in b[0..n). Returns the number of params (>= 0) or -1. For a reply
// *errOut is the servo's error byte (the byte after LEN).
int halFeetechParse(const uint8_t* b, int n, uint8_t* idOut, uint8_t* errOut, const uint8_t** pay, int payMax) {
  (void)payMax;
  for (; n >= 6; b++, n--) {
    if (b[0] != 0xFF || b[1] != 0xFF || b[2] == 0xFF) continue;
    uint8_t len = b[3];
    if (len < 2 || 4 + len > n) continue;
    uint8_t sum = 0;
    for (int i = 2; i < 3 + len; i++) sum += b[i];
    if ((uint8_t)(~sum) != b[3 + len]) continue;
    *idOut = b[2];
    if (errOut) *errOut = b[4];
    *pay = &b[5];
    return len - 2;
  }
  return -1;
}

// ============================================================================
// background service
// ============================================================================
static void blinkTick() {
  uint32_t now = tMs();
  for (unsigned i = 0; i < sizeof(g_blink)/sizeof(g_blink[0]); i++) {
    Blink& b = g_blink[i];
    if (!b.used || (int32_t)(now - b.next) < 0) continue;
    if (b.cycles == 0) { b.used = false; continue; }
    b.state ^= 1;
    if (g_pin[b.pin].mode == HALM_OD) halApply(b.pin, HALM_OD, b.state ? 1 : 0);
    else                              halApply(b.pin, HALM_OUT, b.state ? 1 : 0);
    b.next = now + (b.state ? b.onMs : b.offMs);
    b.edges++;
    if (b.cycles > 0) b.cycles--;
    halEvtf("blink pin=%s n=%lu lvl=%d", halPinName(b.pin), (unsigned long)b.edges, b.state);
  }
}

static void pulseTick() {
  uint32_t now = tMs();
  for (unsigned i = 0; i < sizeof(g_pulse)/sizeof(g_pulse[0]); i++) {
    Pulse& p = g_pulse[i];
    if (!p.used || (int32_t)(now - p.next) < 0) continue;
    p.state ^= 1;
    halApply(p.pin, HALM_OUT, p.state ? 1 : 0);
    if (p.state) {                       // just went high
      p.next = now + p.onMs;
    } else {                             // just went low
      p.idx++;
      if (p.reps && p.idx >= (uint32_t)p.reps) {
        p.used = false;
        halApply(p.pin, HALM_OUT, 0);
        halEvtf("pulse done pin=%s n=%lu", halPinName(p.pin), (unsigned long)p.idx);
      } else {
        p.next = now + p.offMs;
      }
    }
  }
}

// Polling edge detector. The nRF52840 GPIOTE channels are already spoken for by
// the cores' own pin interrupts, so the engine counts edges by sampling as fast
// as the loop allows and records real timestamps - adequate for the 1..2 kHz
// signals these tests generate, and honest: the reply says
// how many samples were taken.
static void capTick() {
  uint32_t now = micros();
  for (unsigned i = 0; i < sizeof(g_cap)/sizeof(g_cap[0]); i++) {
    Capture& c = g_cap[i];
    if (!c.used) continue;
    uint8_t v = (digitalRead(c.pin) == HIGH) ? 1 : 0;
    if (v == c.last) continue;
    uint32_t dt = now - c.lastChange;
    // dt is the time spent at the level we just left
    if (c.last == 1) { c.highUs += dt; c.highs++; if (c.falling && c.nFall < 30) c.tFall[c.nFall++] = now; }
    else             { c.lowUs += dt; c.lows++; if (c.rising && c.nRise < 30) c.tRise[c.nRise++] = now; }
    if (v == 1) c.edges++;
    c.last = v;
    c.lastChange = now;
  }
}

// One sweep step: servo-style push-pull pulses for periods of 1 ms and up, hardware PWM below that.
static void sweepOut(uint8_t pin, float highUs, float perUs) {
  if (perUs >= 1000.0f) pulseSet(pin, (uint32_t)(highUs + 0.5f), (uint32_t)(perUs + 0.5f));
  else slotSet(pin, 1000000.0f / perUs, highUs / perUs);
}

static void sweepTick() {
  uint32_t now = tMs();
  for (unsigned i = 0; i < sizeof(g_sweep)/sizeof(g_sweep[0]); i++) {
    Sweep& s = g_sweep[i];
    if (!s.used || s.done || (int32_t)(now - s.nextMs) < 0) continue;
    s.cur += s.stepUs;
    if ((s.stepUs > 0 && s.cur > s.toUs) || (s.stepUs < 0 && s.cur < s.toUs)) {
      s.done = true;
      halEvtf("sweep done pin=%s", halPinName(s.pin));
      continue;
    }
    sweepOut(s.pin, s.cur, s.periodUs);
    s.iStep++;
    s.nextMs = now + s.dwellMs;
    halEvtf("sweep pin=%s us=%lu period=%lu step=%lu/%lu", halPinName(s.pin),
            (unsigned long)(s.cur + 0.5f), (unsigned long)(s.periodUs + 0.5f),
            (unsigned long)s.iStep, (unsigned long)s.nSteps);
  }
}

// `poll on` - one EVT line per period with the interesting analogue + digital
// state, so the operator can watch a signal while probing with a scope.
static void pollTick() {
  if (!g_pollOn) return;
  uint32_t now = tMs();
  if ((int32_t)(now - g_pollNext) < 0) return;
  g_pollNext = now + g_pollPeriodMs;
  g_pollSeq++;
  halEvtf("poll seq=%lu up=%lu vdd=%.0fmv temp=%.1fc a5=%.0fmv term=%u",
          (unsigned long)g_pollSeq, (unsigned long)now, halVddVolts() * 1000.0f,
          halTempC(), halAdcMillivolts(adcReadCode(5, 4)),
          (unsigned)(g_pin[RS485_TERM].mode == HALM_OUT && g_pin[RS485_TERM].lvl));
  for (uint8_t i = 0; i < g_pollN; i++) {
    uint8_t p = g_pollPins[i];
    if (p >= HAL_PINS) continue;
    uint8_t v = (digitalRead(p) == HIGH) ? 1 : 0;
    if (v != g_pollLast[i]) {
      halEvtf("chg pin=%s %d->%d mode=%u", halPinName(p), g_pollLast[i], v, g_pin[p].mode);
      g_pollLast[i] = v;
    }
  }
}

// Passthrough mirrors: the operator can hang a real servo / Modbus master off
// the bus and drive it from the USB console while the engine stays out of the
// way. Any byte we have buffered for the other direction is flushed first.
static void atMirror() {
  if (g_atRs485 && g_rs485Open) {
    uint8_t b[64];
    int n = 0;
    while (g_host->available() && n < (int)sizeof(b)) b[n++] = (uint8_t)g_host->read();
    if (n) halRs485WriteBytes(b, n, g_rs485GuardUs);
    while (Serial2.available()) g_host->write((uint8_t)Serial2.read());
  }
  if (g_atSb) {
    uint8_t b[64];
    int n = 0;
    while (g_host->available() && n < (int)sizeof(b)) b[n++] = (uint8_t)g_host->read();
    if (n) sbSendBytes(b, n);
    int r = sbCollect(b, sizeof(b), 2, 0);
    for (int i = 0; i < r; i++) g_host->write(b[i]);
  }
  if (g_sbEcho && g_sbOpen && sbAvail()) {      // helper: repeat what the bus sent
    uint8_t b[64];
    int n = 0;
    uint32_t last = millis(), idleMs = (sbCharUs() * 4) / 1000 + 2;
    while (n < (int)sizeof(b) && (uint32_t)(millis() - last) <= idleMs) {
      while (sbAvail() && n < (int)sizeof(b)) { b[n++] = sbReadByte(); last = millis(); }
    }
    g_sb.nRxA += n;
    sbSendBytes(b, n);
    sbDiscard();                                         // our own echo
    delayUs(sbCharUs() * 2);
    sbDiscard();
  }
  if (g_rs485Echo && g_rs485Open && Serial2.available()) {
    uint8_t b[64];
    int n = 0;
    uint32_t t0 = millis();
    while (Serial2.available() && n < (int)sizeof(b)) { b[n++] = (uint8_t)Serial2.read(); t0 = millis(); while (millis() - t0 < 1) {} }
    halRs485WriteBytes(b, n, g_rs485GuardUs);
    g_rs485EchoCnt += n;
  }
}

void halBackground() {
  blinkTick();
  pulseTick();
  capTick();
  sweepTick();
  pollTick();
  atMirror();
#ifdef HALBERD_ROLE_DUT
  halBleBackground();
#endif
}

// ============================================================================
// small shared measurements
// ============================================================================
static float measurePinPwm(uint8_t pin, uint32_t winMs, uint32_t* periodUs) {
  Capture& c = g_cap[0];                   // borrowed slot; `capture` uses 1..5
  c = Capture{};
  c.used = true; c.pin = pin; c.rising = true; c.falling = true;
  c.last = (digitalRead(pin) == HIGH) ? 1 : 0;
  c.lastChange = micros();
  halApply(pin, HALM_IN, 1);
  uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < winMs) { capTick(); halWdtFeed(); }
  float hi = 0;
  if (periodUs) *periodUs = 0;
  if (c.rising || c.falling) {
    if (c.highs && periodUs) *periodUs = (uint32_t)(c.highUs + c.lowUs) / c.highs;
    if (c.highs) hi = (float)c.highUs / (float)c.highs;
  }
  c.used = false;
  return hi;
}

static int pinIsInput(uint8_t p) { return g_pin[p].mode != HALM_OUT && g_pin[p].mode != HALM_OD && g_pin[p].mode != HALM_PWM; }

// ============================================================================
// command handlers. Every handler either prints one OK,
// one ERR, or (for the long ones) EVT lines + a final OK.
// ============================================================================
static const char* MODE_NAME[] = {"in", "out", "in_pu", "in_pd", "od", "pwm"};

static void cmdHello(char** av, int ac) {(void)av;(void)ac;
  halOkf("dev=%s fw=%s board=%s variant=%s build=%sT",
         halRoleName(), HAL_FW_VERSION, HAL_BOARD_NAME, "v3", __TIME__);
}

static void cmdInfo(char** av, int ac) {(void)av;(void)ac;
  halOkf("mcu=nrf52840 role=%s fw=%s up=%lu temp=%.1fc vdd=%.0fmv pins=%u ram=%lukb clock=64mhz fpu=1 ble=%s",
         halRoleName(), HAL_FW_VERSION, (unsigned long)tMs(), halTempC(),
         halVddVolts() * 1000.0f, (unsigned)HAL_PINS, 128u,
#ifdef HALBERD_ROLE_DUT
         "present"
#else
         "off"
#endif
        );
}

static void pinoutList(char** av, int ac) {(void)av;(void)ac;
  for (uint8_t p = 0; p < HAL_PINS; p++) {
    PinName pn = digitalPinToPinName(p);
    uint32_t v = (uint32_t)pn;
    halPrint("%-2u %-11s P%u.%02u mode=%-5s lvl=%u", p, halPinName(p),
                   (v >> 5) & 1, v & 31,
                   g_pin[p].mode < 6 ? MODE_NAME[g_pin[p].mode] : "?", g_pin[p].lvl);
    g_host->println();
  }
  halOkf("pin=%lu", (unsigned long)HAL_PINS);
}

static void cmdPing(char** av, int ac) {(void)av;(void)ac; halOkf("up=%lu", (unsigned long)tMs()); }

static void cmdState(char** av, int ac) {(void)av;
  pinoutList(av, ac);
  const char* ble =
#ifdef HALBERD_ROLE_DUT
      halBleState();
#else
      "n/a";
#endif
  halPrint("leds=%u%u%u term=%s en1=%s en2=%s sb=%s baud=%lu rs485=%lu poll=%s ble=%s boardid=%s\n",
                 g_pin[LED_R].lvl, g_pin[LED_G].lvl, g_pin[LED_B].lvl,
                 (g_pin[RS485_TERM].mode == HALM_OUT && g_pin[RS485_TERM].lvl) ? "ON" : "off",
                 g_pin[EN_I2C1].lvl ? "on" : "off", g_pin[EN_I2C2].lvl ? "on" : "off",
                 g_sb.mode ? "drv" : "rx", (unsigned long)g_sb.baud,
                 (unsigned long)g_rs485Baud, g_pollOn ? "on" : "off", ble, g_boardId);
}

static void cmdSafe(char** av, int ac) {(void)av;(void)ac; halSafe(); halOkf("safe pins=%u", (unsigned)HAL_PINS); }

static void cmdReset() {
  halOkf("bye");
  g_host->flush();
  delay(10);
  NVIC_SystemReset();
}

static void cmdAbort(char** av, int ac) {(void)av;(void)ac;
  for (unsigned i = 0; i < sizeof(g_blink)/sizeof(g_blink[0]); i++) g_blink[i].used = false;
  for (unsigned i = 0; i < sizeof(g_pulse)/sizeof(g_pulse[0]); i++) g_pulse[i].used = false;
  for (unsigned i = 0; i < sizeof(g_sweep)/sizeof(g_sweep[0]); i++) g_sweep[i].used = false;
  for (unsigned i = 0; i < sizeof(g_cap)/sizeof(g_cap[0]); i++) g_cap[i].used = false;
  g_pollOn = false; g_atRs485 = false; g_atSb = false;
  halOkf("aborted");
}

static void cmdStats(char** av, int ac) {(void)av;(void)ac;
  halOkf("rs485 tx=%lu rx=%lu echo=%lu err=%lu term=%u | sb tx=%lu rx=%lu perr=%lu | blink=%u cap=%u",
         (unsigned long)g_rs485TxOk, (unsigned long)g_rs485RxOk, (unsigned long)g_rs485EchoCnt,
         (unsigned long)g_rs485Err, g_termCount,
         (unsigned long)g_sb.nTxA, (unsigned long)g_sb.nRxA, (unsigned long)g_sb.nErrParityA,
         (unsigned)g_blinkN, (unsigned)g_capActive);
}

// ------------------------------------------------------------------ digital --
static const char* parseModeWord(const char* w, int* lvlOut) {
  if (!strcasecmp(w, "in") || !strcasecmp(w, "input")) { *lvlOut = -1; return "in"; }
  if (!strcasecmp(w, "in_pu") || !strcasecmp(w, "pu")) { *lvlOut = -1; return "in_pu"; }
  if (!strcasecmp(w, "in_pd") || !strcasecmp(w, "pd")) { *lvlOut = -1; return "in_pd"; }
  if (!strcasecmp(w, "in_float") || !strcasecmp(w, "float") || !strcasecmp(w, "z")) { *lvlOut = -1; return "float"; }
  if (!strcasecmp(w, "out") || !strcasecmp(w, "output")) { *lvlOut = -1; return "out"; }
  if (!strcasecmp(w, "od") || !strcasecmp(w, "open_drain")) { *lvlOut = -1; return "od"; }
  return NULL;
}

static void cmdDir(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  int lvl; const char* m = parseModeWord(av[2], &lvl);
  if (!m) return halErrf("usage", "dir <pin> in|in_pu|in_pd|in_float|out|od");
  int mode = !strcmp(m, "in") ? HALM_IN : !strcmp(m, "in_pu") ? HALM_PU :
             !strcmp(m, "in_pd") ? HALM_PD : !strcmp(m, "float") ? HALM_IN :
             !strcmp(m, "out") ? HALM_OUT : HALM_OD;
  if (pin == D4 && mode == HALM_OUT) { mode = HALM_OD; m = "od"; }   // never push-pull D4
  const char* e = halApply(pin, mode, 0);
  if (e) return halErrf(e, "pin=%s", halPinName(pin));
  halOkf("pin=%s mode=%s", halPinName(pin), m);
}

static void cmdLvl(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  int lv = halLevelWord(av[2]);
  if (lv < 0) return halErrf("usage", "lvl <pin> <0|1>");
  if (pin == D4 && lv == 1) return halErrf("d4-only-od", "D4 can only sink or release: use od D4 0|z");
  if (pin == RS485_TERM) return halErrf("term-pulse", "use rs485 term <1|0|measure> (SSR LED duty)");
  if (g_pin[pin].mode == HALM_PWM) return halErrf("owned", "pin=%s is pwm, use pwm ... off", halPinName(pin));
  const char* e = halApply(pin, (pin == D4) ? HALM_OD : HALM_OUT, lv);
  if (e) return halErrf(e, "pin=%s", halPinName(pin));
  halOkf("pin=%s lvl=%d", halPinName(pin), lv);
}

static void cmdRd(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  if (ac > 2) {
    int pull = -1;
    const char* m = parseModeWord(av[2], &pull);
    if (!m) return halErrf("usage", "rd <pin> [in|in_pu|in_pd|in_float]");
    int mode = !strcmp(m, "in") ? HALM_IN : !strcmp(m, "in_pu") ? HALM_PU :
               !strcmp(m, "in_pd") ? HALM_PD : HALM_IN;
    const char* e = halApply(pin, mode, 0);
    if (e) return halErrf(e, "pin=%s", halPinName(pin));
  }
  int v = (digitalRead(pin) == HIGH) ? 1 : 0;
  halOkf("pin=%s val=%d mode=%s", halPinName(pin), v,
         g_pin[pin].mode < 6 ? MODE_NAME[g_pin[pin].mode] : "?");
}

// dirm <in|pu|pd> <p1,p2,...> and rdm <p1,p2,...>: one command for a whole group of pads,
// so the PC can sweep every pin-to-pin wire quickly. rdm answers v=<one 0/1 per pin, in order>.
static int pinList(const char* list, uint8_t* out, int max) {
  char buf[160];
  strncpy(buf, list, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
  int n = 0;
  for (char* tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
    uint8_t p = halPinByBoardName(tok);
    if (p == 255 || n >= max) return -1;
    out[n++] = p;
  }
  return n;
}

static void cmdDirm(char** av, int ac) {
  if (ac < 3) return halErrf("usage", "dirm <in|pu|pd> <p1,p2,...>");
  int lvl; const char* m = parseModeWord(av[1], &lvl);
  if (!m || !strcmp(m, "out") || !strcmp(m, "od")) return halErrf("usage", "dirm <in|pu|pd> <pins>");
  int mode = !strcmp(m, "in_pu") ? HALM_PU : !strcmp(m, "in_pd") ? HALM_PD : HALM_IN;
  uint8_t pins[40];
  int n = pinList(av[2], pins, 40);
  if (n < 1) return halErrf("range", "pin list %s", av[2]);
  for (int i = 0; i < n; i++) {
    const char* e = halApply(pins[i], mode, 0);
    if (e) return halErrf(e, "pin=%s", halPinName(pins[i]));
  }
  halOkf("n=%d mode=%s", n, m);
}

static void cmdRdm(char** av, int ac) {
  if (ac < 2) return halErrf("usage", "rdm <p1,p2,...>");
  uint8_t pins[40];
  int n = pinList(av[1], pins, 40);
  if (n < 1) return halErrf("range", "pin list %s", av[1]);
  char v[41];
  for (int i = 0; i < n; i++) v[i] = digitalRead(pins[i]) == HIGH ? '1' : '0';
  v[n] = 0;
  halOkf("n=%d v=%s", n, v);
}

static void cmdOd(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  int lv = halLevelWord(av[2]);
  if (lv < 0) return halErrf("usage", "od <pin> <0|1|z>");
  if (pin == SERVO_BUS_TX) return halErrf("use-sb", "SERVO_BUS_TX is owned by sb cfg");
  const char* e = halApply(pin, HALM_OD, lv);
  if (e) return halErrf(e, "pin=%s", halPinName(pin));
  halOkf("pin=%s od=%s", halPinName(pin), lv == 2 ? "z" : (lv ? "1" : "0"));
}

// The 120R terminator and the servo-bus sink are the two pins that can hurt the
// board or the SSR if the host gets them wrong; pattern/blink are the fast
// digital exercise.
static void cmdPattern(char** av, int ac) {
  long bits = 0;
  if (!halArgInt(av[1], &bits) || bits < 0 || bits > 0x7F)
    return halErrf("range", "pattern <0..127> [readback]");
  for (uint8_t i = 0; i < J8_DIG_N; i++)
    halApply(J8_DIG_PIN[i], HALM_OUT, (bits >> i) & 1);
  if (ac < 3 || strcasecmp(av[2], "readback")) { halOkf("bits=%02lx", bits); return; }
  // Read the pads back through the input buffer. bit i of `bits` is D7+i, so a pad that
  // does not answer with the level it was given is a driver/shifter/contact fault; a pin
  // shorted to a neighbour shows up as one specific mismatch, which is why the per-pin
  // levels are reported and not just a pass/fail.
  char buf[96];
  int n = snprintf(buf, sizeof(buf), "bits=%02lx", bits);
  if (n < 0) n = 0;
  if (n > (int)sizeof(buf) - 8) n = sizeof(buf) - 8;
  int mismatch = 0;
  for (uint8_t i = 0; i < J8_DIG_N; i++) {
    int want = (int)((bits >> i) & 1);
    int v = (digitalRead(J8_DIG_PIN[i]) == HIGH) ? 1 : 0;
    if (v != want) mismatch++;
    int k = snprintf(buf + n, sizeof(buf) - n, " %s=%d", J8_DIG_NAME[i], v);
    if (k < 0 || n + k >= (int)sizeof(buf) - 1) break;
    n += k;
  }
  halOkf("%s mismatch=%d", buf, mismatch);
}

static void cmdBlink(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  if (!strcasecmp(av[1], "off") || (ac > 1 && !strcasecmp(av[2], "off"))) {
    for (unsigned i = 0; i < sizeof(g_blink)/sizeof(g_blink[0]); i++)
      if (g_blink[i].used && g_blink[i].pin == pin) g_blink[i].used = false;
    halApply(pin, HALM_IN, 1);
    return halOkf("pin=%s blink=off", halPinName(pin));
  }
  long onMs = 100, offMs = 100, cyc = 0;
  if (ac > 2 && !halArgInt(av[2], &onMs)) return halErrf("usage", "blink <pin> <on_ms> [off_ms] [cycles]");
  if (ac > 3 && !halArgInt(av[3], &offMs)) return halErrf("usage", "blink <pin> <on_ms> [off_ms] [cycles]");
  if (ac > 4 && !halArgInt(av[4], &cyc))   return halErrf("usage", "blink <pin> <on_ms> [off_ms] [cycles]");
  if (onMs < 1 || onMs > 60000 || offMs < 1 || offMs > 60000) return halErrf("range", "on/off ms");
  Blink* b = NULL;
  for (unsigned i = 0; i < sizeof(g_blink)/sizeof(g_blink[0]); i++) {
    if (g_blink[i].used && g_blink[i].pin == pin) { b = &g_blink[i]; break; }
    if (!g_blink[i].used && !b) b = &g_blink[i];
  }
  if (!b) return halErrf("busy", "no blink slot");
  *b = Blink{};
  b->used = true; b->pin = pin; b->onMs = (uint16_t)onMs; b->offMs = (uint16_t)offMs;
  b->cycles = (int32_t)cyc; b->next = tMs() + 1; b->state = 0;
  halApply(pin, HALM_OUT, 0);
  g_blinkN = 0;
  for (unsigned i = 0; i < sizeof(g_blink)/sizeof(g_blink[0]); i++) if (g_blink[i].used) g_blinkN++;
  halOkf("pin=%s on=%ld off=%ld cycles=%ld", halPinName(pin), onMs, offMs, cyc);
}

static void cmdBlinkStop(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  uint32_t edges = 0;
  for (unsigned i = 0; i < sizeof(g_blink)/sizeof(g_blink[0]); i++) {
    if (g_blink[i].used && g_blink[i].pin == pin) { edges = g_blink[i].edges; g_blink[i].used = false; }
  }
  halApply(pin, HALM_IN, 1);
  halOkf("pin=%s edges=%lu", halPinName(pin), (unsigned long)edges);
}

static void cmdPulse(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  long onMs = 10, offMs = 10, reps = 1;
  if (ac > 2 && !halArgInt(av[2], &onMs)) return halErrf("usage", "pulse <pin> <on_ms> [off_ms] [reps]");
  if (ac > 3 && !halArgInt(av[3], &offMs)) return halErrf("usage", "pulse <pin> <on_ms> [off_ms] [reps]");
  if (ac > 4 && !halArgInt(av[4], &reps))  return halErrf("usage", "pulse <pin> <on_ms> [off_ms] [reps]");
  if (onMs < 1 || offMs < 0 || reps < 1 || reps > 100000) return halErrf("range", "pulse");
  Pulse* p = NULL;
  for (unsigned i = 0; i < sizeof(g_pulse)/sizeof(g_pulse[0]); i++) if (!g_pulse[i].used) { p = &g_pulse[i]; break; }
  if (!p) return halErrf("busy", "no pulse slot");
  *p = Pulse{};
  p->used = true; p->pin = pin; p->onMs = (uint16_t)onMs; p->offMs = (uint16_t)(offMs ? offMs : onMs);
  p->reps = (int32_t)reps; p->next = tMs(); p->state = 0;
  halApply(pin, HALM_OUT, 0);
  halOkf("pin=%s on=%ld off=%ld reps=%ld", halPinName(pin), onMs, offMs, reps);
}

static void cmdCaptureStop(uint8_t pin);

static void cmdCaptureStop(uint8_t pin) {
  unsigned n = 0;
  for (unsigned i = 0; i < sizeof(g_cap)/sizeof(g_cap[0]); i++) {
    Capture& c = g_cap[i];
    if (!c.used) continue;
    if (pin == 255 || c.pin == pin) {
      halPrint("cap pin=%s edges=%lu rise=%lu fall=%lu high_us=%lu low_us=%lu\n",
                     halPinName(c.pin), (unsigned long)c.edges, (unsigned long)c.lows,
                     (unsigned long)c.highs, (unsigned long)c.highUs, (unsigned long)c.lowUs);
      c.used = false; n++;
    }
  }
  g_capActive = false;
  halOkf("stopped=%u", n);
}

static void cmdCapture(char** av, int ac) {
  if (!strcasecmp(av[1], "start")) {
    uint8_t pin = halPinByBoardName(av[2]);
    if (pin == 255) return halErrf("range", "pin=%s", av[2]);
    long ms = 1000;
    if (ac > 3 && !halArgInt(av[3], &ms)) return halErrf("usage", "capture start <pin> [ms]");
    if (ms < 10 || ms > 60000) return halErrf("range", "ms");
    Capture* c = NULL;
    for (unsigned i = 1; i < sizeof(g_cap)/sizeof(g_cap[0]); i++) if (!g_cap[i].used) { c = &g_cap[i]; break; }
    if (!c) return halErrf("busy", "no capture slot");
    *c = Capture{};
    c->used = true; c->pin = pin; c->rising = c->falling = true;
    halApply(pin, HALM_IN, 1);
    c->last = (digitalRead(pin) == HIGH) ? 1 : 0;
    c->lastChange = micros();
    g_capActive = true;
    return halOkf("pin=%s window=%ldms", halPinName(pin), ms);
  }
  if (!strcasecmp(av[1], "stop")) {
    cmdCaptureStop((ac > 2) ? halPinByBoardName(av[2]) : 255);
    return;
  }
  if (!strcasecmp(av[1], "wait")) {                 // block until the window ends
    long ms = 1000;
    if (ac > 2 && !halArgInt(av[2], &ms)) return halErrf("usage", "capture wait [ms]");
    uint32_t t0 = millis();
    while ((uint32_t)(millis() - t0) < (uint32_t)ms) { capTick(); blinkTick(); pulseTick(); sweepTick(); halWdtFeed(); }
    cmdCaptureStop(255);
    halOkf("waited=%ld", ms);
  }
  return halErrf("usage", "capture start|stop|wait");
}

static void cmdCount(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  long ms = 1000;
  if (ac > 2 && !halArgInt(av[2], &ms)) return halErrf("usage", "count <pin> [ms]");
  if (ms < 10 || ms > 20000) return halErrf("range", "ms");
  float hi = measurePinPwm(pin, (uint32_t)ms, NULL);
  (void)hi;
  Capture& c = g_cap[0];
  halOkf("pin=%s edges=%lu hi=%lu lo=%lu high_us=%lu low_us=%lu", halPinName(pin),
         (unsigned long)c.edges, (unsigned long)c.highs, (unsigned long)c.lows,
         (unsigned long)c.highUs, (unsigned long)c.lowUs);
  c.used = false;
}

static void cmdMeasure(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  long ms = 100;
  if (ac > 2 && !halArgInt(av[2], &ms)) return halErrf("usage", "measure <pin> [ms]");
  uint32_t periodUs = 0;
  float hiUs = measurePinPwm(pin, (uint32_t)ms, &periodUs);
  Capture& c = g_cap[0];
  halOkf("pin=%s period_us=%lu hi=%lu lo=%lu us_hi=%.1f duty=%.3f", halPinName(pin),
         (unsigned long)periodUs, (unsigned long)c.highs, (unsigned long)c.lows,
         hiUs, periodUs ? (double)hiUs / (double)periodUs : 0.0);
  c.used = false;
}

// ----------------------------------------------------------------- analogue --
static void cmdAdc(char** av, int ac) {
  long ch = -1, n = 8;
  if (ac > 1) {
    if (!strcasecmp(av[1], "all")) ch = -2;
    else if (halArgInt(av[1], &ch)) { if (ch < 0 || ch > 7) return halErrf("range", "ch 0..7"); }
    else return halErrf("usage", "adc ch=<0..7|all> [n]");
  } else ch = -2;
  if (ac > 2 && !halArgInt(av[2], &n)) return halErrf("usage", "adc ch [n 1..64]");
  n = constrain(n, 1, 64);
  for (uint8_t i = 0; i < 8; i++) {
    if (ch >= 0 && ch != i) continue;
    uint16_t code = adcReadCode(i, (int)n);
    halPrint("a%u=%d mv=%d code=%u", i, (int)halAdcMillivolts(code), code);
    g_host->println();
  }
  halOkf("n=%ld ref=vdd fullscale_mv=3300 cal=software", n);
}

static void cmdAref(char** av, int ac) {
  (void)ac;
  if (strcasecmp(av[1], "vdd")) return halErrf("usage", "aref vdd  (the core owns the SAADC reference; P5 calibrates in software)");
  return halOkf("ref=vdd-derived fullscale_mv=3300 calibrate=software");
}

// "analogue out" on an MCU without a DAC == PWM. The duty is what the partner's
// ADC sees after its RC, so the value is reported as a percentage of VDD.
static void cmdAdcout(char** av, int ac) {
  long ch = -1;
  uint8_t pin;
  if (!strcasecmp(av[1], "all")) pin = 255;
  else if (!halArgInt(av[1], &ch) || ch < 0 || ch > 7) return halErrf("range", "adcout <0..7|all> ...");
  else pin = J8_ANA_PIN[ch];
  if (ac > 2 && !strcasecmp(av[2], "off")) {
    if (pin == 255) { for (uint8_t i = 0; i < 8; i++) slotRelease(J8_ANA_PIN[i], false); halOkf("adcout=off all"); }
    else { slotRelease(pin, false); halOkf("pin=%s adcout=off", halPinName(pin)); }
    return;
  }
  if (ac > 2 && !strcasecmp(av[2], "hz")) {
    long hz = 2000;
    if (!halArgInt(av[3], &hz) || hz < 50 || hz > 20000) return halErrf("range", "hz 50..20000");
    g_aoutHz = (uint16_t)hz;
    return halOkf("adcout hz=%ld", hz);
  }
  float duty = -1;
  long v = 0;
  if (ac > 2 && halArgInt(av[2], &v)) {
    if (v <= 100) duty = v / 100.0f;
    else if (v <= 1023) duty = v / 1023.0f;
    else return halErrf("range", "duty 0..100 or counts 0..1023");
  } else return halErrf("usage", "adcout <ch|all> <0..100|off> | adcout hz <50..20000>");
  if (duty < 0 || duty > 1) return halErrf("range", "duty");
  for (uint8_t i = 0; i < 8; i++) {
    if (pin != 255 && pin != J8_ANA_PIN[i]) continue;
    if (!slotSet(J8_ANA_PIN[i], (float)g_aoutHz, duty)) return halErrf("busy", "no pwm slot");
    g_aout[i].used = true; g_aout[i].pin = J8_ANA_PIN[i]; g_aout[i].duty = duty;
  }
  halOkf("adcout pin=%s duty=%.2f hz=%u v_out_mv~=%.0f", pin == 255 ? "all" : halPinName(pin),
         duty, g_aoutHz, duty * halVddVolts() * 1000.0f);
}

// ----------------------------------------------------------------------- LED --
static void cmdLed(char** av, int ac) {
  if (!strcasecmp(av[1], "off")) {
    for (uint8_t i = 0; i < LED_N; i++) slotRelease(LED_PIN[i], false), halApply(LED_PIN[i], HALM_OUT, 0);
    return halOkf("led=000");
  }
  // led <0..7 bitmask> or led <r> <g> <b>
  long m = -1;
  if (!strcasecmp(av[1], "rgb") || !strcasecmp(av[1], "mix")) { av++; ac--; }
  if (ac >= 2 && halArgInt(av[1], &m) && m <= 7 && ac == 2) {
    for (uint8_t i = 0; i < LED_N; i++) { halApply(LED_PIN[i], HALM_PWM, 0); slotRelease(LED_PIN[i], false); }
    for (uint8_t i = 0; i < LED_N; i++) halApply(LED_PIN[i], HALM_OUT, (m >> i) & 1);
    return halOkf("led=%c%c%c", (m&1)?'1':'0', (m&2)?'1':'0', (m&4)?'1':'0');
  }
  // three 0..255 duty values
  for (uint8_t i = 0; i < LED_N; i++) {
    long d = 0;
    if (i + 1 < ac && !halArgInt(av[i + 1], &d)) return halErrf("usage", "led <0..7> | led <r> <g> <b> 0..255");
    if (d > 255 || d < 0) return halErrf("range", "0..255");
    slotRelease(LED_PIN[i], false);
    if (!slotSet(LED_PIN[i], 500.0f, (float)d / 255.0f)) return halErrf("busy", "no pwm slot");
  }
  halOkf("ledpwm=%s", av[1]);
}

// ------------------------------------------------------------------- servo PWM
static void cmdPwm(char** av, int ac) {
  if (!strcasecmp(av[1], "off") || !strcasecmp(av[1], "stop")) {
    uint8_t pin = (ac > 2) ? halPinByBoardName(av[2]) : 255;
    if (pin == 255) { for (uint8_t i = 0; i < SERVO_N; i++) slotRelease(SERVO_PIN[i], false); halOkf("pwm=off all"); }
    else { slotRelease(pin, false); halOkf("pin=%s pwm=off", halPinName(pin)); }
    return;
  }
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  if (!pinIsPwmCapable(pin)) return halErrf("pwm", "pin %s has no PWM mux", halPinName(pin));
  long us = 1500, perUs = 20000, duty = -1;
  for (int i = 2; i < ac; i++) {
    char* k = av[i];
    char* eq = strchr(k, '=');
    long val = 0;
    if (eq) { *eq = 0; if (!halArgInt(eq + 1, &val)) return halErrf("usage", "pwm <pin> [us=..] [period=..] [duty=..] [hz=..]"); }
    else if (i + 1 < ac && halArgInt(av[i + 1], &val)) { i++; }
    else return halErrf("usage", "pwm <pin> duty|us [period]");
    if (!strcasecmp(k, "us")) us = val;
    else if (!strcasecmp(k, "period")) perUs = val;
    else if (!strcasecmp(k, "duty")) duty = val;             // 0..1000 permille
    else if (!strcasecmp(k, "hz")) perUs = 1000000 / (val ? val : 50);
    else return halErrf("usage", "pwm keys: us period duty hz");
  }
  float d;
  if (duty >= 0) {
    if (duty > 1000) return halErrf("range", "duty 0..1000");
    d = duty / 1000.0f;
  } else {
    if (us < 0 || perUs <= 0 || us > perUs) return halErrf("range", "us<=period");
    d = (float)us / (float)perUs;
  }
  bool ok = (perUs >= 1000) ? pulseSet(pin, (uint32_t)(d * (float)perUs + 0.5f), (uint32_t)perUs)
                            : slotSet(pin, 1000000.0f / (float)perUs, d);
  if (!ok) return halErrf("busy", "no pwm slot");
  for (unsigned i = 0; i < sizeof(g_pwm)/sizeof(g_pwm[0]); i++)
    if (!g_pwm[i].used || g_pwm[i].pin == pin) { g_pwm[i].used = true; g_pwm[i].pin = pin;
      g_pwm[i].hz = 1000000.0f / perUs; g_pwm[i].duty = d; g_pwm[i].measUs = (uint32_t)us; g_pwm[i].measPeriodUs = (uint32_t)perUs; break; }
  halOkf("pin=%s period_us=%ld us=%ld duty=%.3f hz=%.1f", halPinName(pin), perUs,
         (long)(d * perUs), d, 1000000.0 / perUs);
}

static void cmdSweep(char** av, int ac) {
  if (!strcasecmp(av[1], "stop")) {
    for (unsigned i = 0; i < sizeof(g_sweep)/sizeof(g_sweep[0]); i++) g_sweep[i].used = false;
    return halOkf("sweep=stopped");
  }
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  long from = 1000, to = 2000, step = 100, dwell = 50, per = 20000;
  for (int i = 2; i < ac; i++) {
    char* k = av[i]; char* eq = strchr(k, '='); long v = 0;
    if (!eq) return halErrf("usage", "sweep <pin> from= to= step= dwell= [period=]");
    *eq = 0;
    if (!halArgInt(eq + 1, &v)) return halErrf("usage", "sweep numeric args");
    if (!strcasecmp(k, "from")) from = v;
    else if (!strcasecmp(k, "to")) to = v;
    else if (!strcasecmp(k, "step")) step = v;
    else if (!strcasecmp(k, "dwell")) dwell = v;
    else if (!strcasecmp(k, "period")) per = v;
    else return halErrf("usage", "sweep keys: from to step dwell period");
  }
  if (step == 0 || dwell < 5 || per < 200) return halErrf("range", "sweep args");
  if ((to > from) != (step > 0)) return halErrf("range", "step sign must head toward to");
  Sweep* sw = NULL;
  for (unsigned i = 0; i < sizeof(g_sweep)/sizeof(g_sweep[0]); i++) if (!g_sweep[i].used) { sw = &g_sweep[i]; break; }
  if (!sw) return halErrf("busy", "no sweep slot");
  *sw = Sweep{};
  sw->used = true; sw->pin = pin; sw->fromUs = from; sw->toUs = to; sw->stepUs = step;
  sw->periodUs = per; sw->cur = from; sw->dwellMs = dwell; sw->nextMs = tMs() + dwell;
  sw->nSteps = (uint32_t)((to - from) / step + 1);
  sweepOut(pin, (float)from, (float)per);
  halOkf("pin=%s steps=%lu period_us=%ld dwell=%ld", halPinName(pin),
         (unsigned long)sw->nSteps, per, dwell);
}

// -------------------------------------------------------------------- RS-485 --
static void cmdRs485(char** av, int ac) {
  const char* sub = av[1];
  if (!strcasecmp(sub, "baud")) {
    long b = 115200, de = 0;
    if (ac > 2 && !halArgInt(av[2], &b)) return halErrf("usage", "rs485 baud <9600..921600> [de_us]");
    if (ac > 3 && !halArgInt(av[3], &de)) return halErrf("usage", "rs485 baud <baud> [de_us]");
    if (b < 1200 || b > 921600) return halErrf("range", "baud");
    uartOpen((uint32_t)b);
    if (de >= 0) g_rs485GuardUs = (uint32_t)de;
    return halOkf("rs485 baud=%lu de_us=%lu tx=%s rx=%s", b, g_rs485GuardUs,
                  halPinName(RS485_TX), halPinName(RS485_RX));
  }
  if (!strcasecmp(sub, "off") || !strcasecmp(sub, "close")) {
    g_rs485Echo = false; g_atRs485 = false; uartClose();
    return halOkf("rs485=closed");
  }
  if (!g_rs485Open) uartOpen(g_rs485Baud);
  static uint8_t buf[128];

  if (!strcasecmp(sub, "tx")) {
    int n = 0;
    if (ac < 3 || !halHexToBytes(av[2], buf, sizeof(buf) - 2, &n))
      return halErrf("usage", "rs485 tx <hexdata...>  (even number of hex digits)");
    // The loop mode appends CRC-16/MODBUS itself; a raw tx does not, so a real
    // Modbus frame must be handed over complete.
    halRs485WriteBytes(buf, n, g_rs485GuardUs);
    char hex[3 * 128];
    halBytesToHex(buf, n, hex);
    return halOkf("tx=%d bytes=%s", n, hex);
  }
  if (!strcasecmp(sub, "rx")) {
    long max = 64, ms = 200;
    if (ac > 2 && !halArgInt(av[2], &max)) return halErrf("usage", "rs485 rx [maxlen] [win_ms]");
    if (ac > 3 && !halArgInt(av[3], &ms)) return halErrf("usage", "rs485 rx [maxlen] [win_ms]");
    if (max < 1 || max > 120 || ms < 5 || ms > 30000) return halErrf("range", "rx args");
    int got = halRs485ReadBytes(buf, (int)max, (uint32_t)ms);
    char hex[3 * 128];
    hex[0] = 0;
    for (int i = 0; i < got; i++) { halBytesToHex(buf + i, 1, hex + 3 * i); strcat(hex, " "); }
    return halOkf("rx=%d bytes=%s got=%d", got, got ? hex : "none", (int)halRs485Frames(buf, got));
  }
  if (!strcasecmp(sub, "echo")) { g_rs485Echo = !strcasecmp(av[2], "on"); return halOkf("echo=%d", (int)g_rs485Echo); }
  if (!strcasecmp(sub, "at")) {
    if (!strcasecmp(av[2], "on")) { g_atRs485 = true; halPrint("EVT rs485 at-mode on: bytes mirror both ways, 'rs485 at off' (or Ctrl-]) leaves"); }
    else { g_atRs485 = false; }
    return halOkf("at=%d", (int)g_atRs485);
  }
  if (!strcasecmp(sub, "loop")) {
    long len = 8, ms = 500;
    bool term = false;
    int num = 0;
    for (int i = 2; i < ac; i++) {                       // [len] [ms] [term]
      if (!strcasecmp(av[i], "term")) term = true;
      else if (num == 0 && halArgInt(av[i], &len)) num++;
      else if (num == 1 && halArgInt(av[i], &ms)) num++;
      else return halErrf("usage", "rs485 loop [len] [ms] [term]");
    }
    if (len < 1 || len > 60 || ms < 50 || ms > 30000) return halErrf("range", "loop args");
    if (term && ms > 3000) return halErrf("range", "loop term: ms <= 3000 (SSR LED duty)");
    if (term) { halApply(RS485_TERM, HALM_OUT, 1); g_termCount++; }
    uint32_t sent = 0, ok = 0, bad = 0, t0 = millis();
    uint8_t frame[64], rb[128];
    while ((uint32_t)(millis() - t0) < (uint32_t)ms) {
      int flen = (int)len;
      for (int i = 0; i < flen; i++) frame[i] = (uint8_t)(0x10 + i + (sent & 0x3F));
      uint16_t crc = halCrc16Modbus(frame, flen);
      frame[flen++] = (uint8_t)(crc & 0xFF);
      frame[flen++] = (uint8_t)(crc >> 8);
      halRs485WriteBytes(frame, flen, g_rs485GuardUs);
      sent++;
      int got = halRs485ReadBytes(rb, sizeof(rb), 80);
      if (got == flen && !memcmp(rb, frame, flen)) ok++; else { bad++; }
      halWdtFeed();
    }
    if (term) halApply(RS485_TERM, HALM_OUT, 0);
    return halOkf("sent=%lu ok=%lu bad=%lu ms=%lu term=%d", sent, ok, bad, (unsigned long)(millis() - t0), (int)term);
  }
  if (!strcasecmp(sub, "term")) {
    const char* m = av[2];
    if (!m) return halErrf("usage", "rs485 term <on|off|0|1|measure> [hold_ms]");
    long hold = 2000;
    if (ac > 3 && !halArgInt(av[3], &hold)) return halErrf("usage", "rs485 term measure [hold_ms]");
    if (!strcasecmp(m, "on")) { halApply(RS485_TERM, HALM_OUT, 1); g_termCount++; return halOkf("term=1 (stays on until `rs485 term off`)"); }
    if (!strcasecmp(m, "off")) { halApply(RS485_TERM, HALM_OUT, 0); return halOkf("term=0"); }
    if (!strcasecmp(m, "0")) { halApply(RS485_TERM, HALM_OUT, 0); return halOkf("term=0 count=%u", g_termCount); }
    if (!strcasecmp(m, "1")) {
      halApply(RS485_TERM, HALM_OUT, 1); g_termCount++;
      uint32_t until = millis() + (hold > 200 ? 200 : (uint32_t)hold);   // SSR LED duty guard
      while ((int32_t)(millis() - until) < 0) { halWdtFeed(); yield(); }
      halApply(RS485_TERM, HALM_OUT, 0);
      return halOkf("term=0 pulsed=%lu hold_ms=%lu", (unsigned long)(until - millis() + (millis() > until ? 0 : (uint32_t)hold)), (unsigned long)hold);
    }
    if (!strcasecmp(m, "measure")) {
      if (hold < 500 || hold > 60000) return halErrf("range", "hold_ms 500..60000");
      halPrint("EVT term measure: DMM across RS485+ / RS485- now, terminator held %ld ms", hold);
      halApply(RS485_TERM, HALM_OUT, 1); g_termCount++;
      uint32_t t0 = millis();
      while ((uint32_t)(millis() - t0) < (uint32_t)hold) { halWdtFeed(); atMirror(); }   // keep echoing while terminated
      halApply(RS485_TERM, HALM_OUT, 0);
      return halOkf("term=0 held=%lu", hold);
    }
    return halErrf("usage", "rs485 term <on|off|0|1|measure>");
  }
  return halErrf("usage", "rs485 baud|tx|rx|loop|echo|term|at|off");
}

// ----------------------------------------------------------------- servo bus --
static void cmdSb(char** av, int ac) {
  const char* sub = av[1];
  if (!strcasecmp(sub, "term")) { g_sb.nTxA = g_sb.nRxA = g_sb.nErrParityA = 0; return halOkf("sb zeroed"); }
  if (!strcasecmp(sub, "release") || !strcasecmp(sub, "off")) { sbRelease(); return halOkf("sb=released"); }
  if (!strcasecmp(sub, "cfg")) {
    long baud = 115200;
    if (ac > 2 && !halArgInt(av[2], &baud)) return halErrf("usage", "sb cfg <baud> [8n1|8e1|8o1]");
    bool even = false, odd = false;
    for (int i = 3; i < ac; i++) {
      if (!strcasecmp(av[i], "8n1")) even = false;
      else if (!strcasecmp(av[i], "8e1")) even = true;
      else if (!strcasecmp(av[i], "8o1")) { even = true; odd = true; }
      else return halErrf("usage", "sb cfg <baud> [8n1|8e1|8o1]");
    }
    if (baud < 1200 || baud > 1000000) return halErrf("range", "baud");
    halSbConfig((uint32_t)baud, even, odd, 1, 1);
    return halOkf("sb baud=%ld fmt=%s tx=SBUS rx=D4", baud, even ? (odd ? "8o1" : "8e1") : "8n1");
  }
  if (!strcasecmp(sub, "status")) {
    return halOkf("sb open=%d baud=%lu tx=%lu rx=%lu idle=%d echo=%d",
                  (int)g_sbOpen, (unsigned long)g_sb.baud,
                  (unsigned long)g_sb.nTxA, (unsigned long)g_sb.nRxA,
                  digitalRead(D4), (int)g_sbEcho);
  }
  if (!strcasecmp(sub, "at")) {
    g_atSb = !strcasecmp(av[2], "on");
    if (g_atSb) halPrint("EVT sb at-mode: console -> D4 bus and back, 'sb at off' leaves");
    if (!g_atRs485) g_host->flush();
    return halOkf("sb at=%d", (int)g_atSb);
  }
  if (!strcasecmp(sub, "echo")) {                     // helper: repeat every byte heard on D4
    if (ac < 3) return halErrf("usage", "sb echo on|off");
    g_sbEcho = !strcasecmp(av[2], "on");
    if (g_sbEcho) sbUartOpen();
    return halOkf("sb echo=%d baud=%lu", (int)g_sbEcho, (unsigned long)g_sb.baud);
  }
  if (!strcasecmp(sub, "tx")) {
    uint8_t b[64]; int n = 0;
    if (ac < 3 || !halHexToBytes(av[2], b, sizeof(b), &n)) return halErrf("usage", "sb tx <hexdata> [expect_n [ms]]");
    long exp = 0, ms = 100;
    if (ac > 3) halArgInt(av[3], &exp);
    if (ac > 4) halArgInt(av[4], &ms);
    sbUartOpen();
    sbDiscard();
    sbSendBytes(b, n);
    if (exp <= 0) return halOkf("tx=%d", n);
    uint8_t rb[64];
    int got = sbCollect(rb, sizeof(rb), (uint32_t)ms, (int)exp);   // own echo comes first
    char hex[3 * 64] = "";
    halBytesToHex(rb, got, hex);
    return halOkf("tx=%d rx=%d %s", n, got, got ? hex : "none");
  }
  if (!strcasecmp(sub, "rx")) {
    uint8_t b[64];
    long exp = 8, ms = 200;
    if (ac > 2 && !halArgInt(av[2], &exp)) return halErrf("range", "rx args");
    if (ac > 3 && !halArgInt(av[3], &ms)) return halErrf("range", "rx args");
    int got = sbCollect(b, sizeof(b), (uint32_t)ms, 0);
    char hex[3 * 64] = "";
    halBytesToHex(b, got, hex);
    return halOkf("rx=%d perr=0 %s", got, got ? hex : "none");
  }
  if (!strcasecmp(sub, "loop")) {
    uint8_t rb[64];
    int got = sbCollect(rb, sizeof(rb), 100, 0);
    if (got > 0) { sbSendBytes(rb, got); sbDiscard(); return halOkf("echoed=%d", got); }
    return halErrf("busy", "no input on sb");
  }
  if (!strcasecmp(sub, "feetech")) {
    const char* f = av[2];
    if (!f) return halErrf("usage", "sb feetech ping <id>");
    uint8_t out[64], rb[64];
    if (!strcasecmp(f, "ping")) {
      long id = 1; if (ac > 3) halArgInt(av[3], &id);
      uint8_t rid = 0, err = 0; const uint8_t* pay = NULL;
      int n = halFeetechFrame((uint8_t)id, 0x01, NULL, 0, out);
      sbUartOpen();
      sbDiscard();
      sbSendBytes(out, n);
      int got = sbCollect(rb, sizeof(rb), 80, n + 6);      // own echo (n bytes), then the 6 byte reply
      if (got < n || memcmp(rb, out, n)) return halErrf("noecho", "feetech ping id=%ld echo of own frame missing rx=%d", id, got);
      if (halFeetechParse(rb + n, got - n, &rid, &err, &pay, sizeof(rb)) < 0)
        return halErrf("timeout", "feetech ping id=%ld no reply (rx=%d)", id, got - n);
      // second request: read the 2 byte model number at address 3 (little endian)
      uint8_t prm[2] = { 0x03, 0x02 };
      n = halFeetechFrame((uint8_t)id, 0x02, prm, 2, out);
      sbDiscard();
      sbSendBytes(out, n);
      got = sbCollect(rb, sizeof(rb), 80, n + 8);
      uint8_t cid; const uint8_t* mp;
      unsigned model = 0;
      if (got > n && halFeetechParse(rb + n, got - n, &cid, NULL, &mp, sizeof(rb)) >= 2) model = mp[0] | (mp[1] << 8);
      return halOkf("id=%u err=%u model=%u", rid, err, model);
    }
    if (!strcasecmp(f, "read") || !strcasecmp(f, "write")) {
      bool wr = !strcasecmp(f, "write");
      long id, addr, cnt = 0; uint8_t prm[32]; int np = 0;
      if (ac < 6 || !halArgInt(av[3], &id) || !halArgInt(av[4], &addr)) return halErrf("usage", "sb feetech read <id> <addr> <n> | write <id> <addr> <hex>");
      if (wr) { if (!halHexToBytes(av[5], prm + 1, sizeof(prm) - 1, &np) || np < 1) return halErrf("usage", "bad hex"); }
      else if (!halArgInt(av[5], &cnt) || cnt < 1 || cnt > 16) return halErrf("usage", "n 1..16");
      int n;
      if (wr) { prm[0] = (uint8_t)addr; n = halFeetechFrame((uint8_t)id, 0x03, prm, np + 1, out); }
      else { prm[0] = (uint8_t)addr; prm[1] = (uint8_t)cnt; n = halFeetechFrame((uint8_t)id, 0x02, prm, 2, out); }
      sbUartOpen();
      sbDiscard();
      sbSendBytes(out, n);
      int got = sbCollect(rb, sizeof(rb), 80, n + 6 + (wr ? 0 : (int)cnt));
      if (got < n || memcmp(rb, out, n)) return halErrf("noecho", "feetech echo of own frame missing rx=%d", got);
      uint8_t rid, err; const uint8_t* pay;
      int pl = halFeetechParse(rb + n, got - n, &rid, &err, &pay, sizeof(rb));
      if (pl < 0) return halErrf("timeout", "feetech id=%ld no reply", id);
      if (wr) return halOkf("id=%u err=%u", rid, err);
      char hex[3 * 20] = "";
      halBytesToHex(pay, pl, hex);
      return halOkf("id=%u err=%u data=%s", rid, err, hex);
    }
    return halErrf("usage", "sb feetech ping <id>");
  }
  return halErrf("usage", "sb cfg|tx|rx|echo|loop|at|status|release|feetech");
}

// ------------------------------------------------------------------- poll/misc --
static void cmdPoll(char** av, int ac) {
  if (!strcasecmp(av[1], "off")) { g_pollOn = false; return halOkf("poll=off"); }
  long period = 100;
  if (ac > 2 && !halArgInt(av[2], &period)) return halErrf("usage", "poll on [period_ms] [pins D7,D8..]");
  g_pollPeriodMs = (uint32_t)constrain(period, 20, 60000);
  g_pollN = 0;
  if (ac > 3) {
    char* p = strtok(av[3], ",");
    while (p && g_pollN < sizeof(g_pollPins)) {
      uint8_t pin = halPinByBoardName(p);
      if (pin == 255) return halErrf("range", "pin=%s", p);
      g_pollPins[g_pollN] = pin;
      halApply(pin, HALM_PU, 1);
      g_pollLast[g_pollN++] = (uint8_t)(digitalRead(pin) == HIGH);
      p = strtok(NULL, ",");
    }
  } else {
    for (uint8_t i = 0; i < J8_DIG_N && g_pollN < sizeof(g_pollPins); i++) {
      uint8_t pin = J8_DIG_PIN[i];
      halApply(pin, HALM_PU, 1);
      g_pollPins[g_pollN] = pin;
      g_pollLast[g_pollN++] = (uint8_t)(digitalRead(pin) == HIGH);
    }
  }
  g_pollNext = millis() + g_pollPeriodMs;
  g_pollOn = true;
  return halOkf("poll=on period=%lups pins=%u", g_pollPeriodMs, g_pollN);
}

void halWdtFeed() { }

static void cmdUsb(char** av, int ac) {(void)av;(void)ac;
  bool up = false;
#if defined(SERIAL_CDC)
  up = Serial ? true : false;
#endif
  halOkf("usb=%s cdc=%d vbus=unknown note=vbus-pad-has-no-gpio-path", up ? "configured" : "detached", (int)up);
}

static void cmdWdt(char** av, int ac) {
  if (!strcasecmp(av[1], "on")) {
    long ms = 2000;
    if (ac > 2) halArgInt(av[2], &ms);
    g_wdtMs = (uint32_t)constrain(ms, 200, 60000);
    g_wdtOn = true;
    return halOkf("wdt=on ms=%lu note=near-1s-blocks-will-trigger-reset", g_wdtMs);
  }
  g_wdtOn = false;
  return halOkf("wdt=off");
}

static void cmdSleep(char** av, int ac) {(void)av;(void)ac; halOkf("sleep=deferred no-crystal: use poll/wdt evidence instead"); }
static void cmdDcdc(char** av, int ac) {(void)av;(void)ac; halErrf("unsupported", "nRF52840 enables DCDC in softdevice/bootloader, not at runtime"); }
static void cmdVer(char** av, int ac) {(void)av;(void)ac; halOkf("fw=%s board=%s role=%s core=mbed-arduino", HAL_FW_VERSION, HAL_BOARD_NAME, halRoleName()); }
static void cmdId(char** av, int ac) {
  if (ac > 1) { strncpy(g_boardId, av[1], sizeof(g_boardId) - 1); g_boardId[sizeof(g_boardId) - 1] = 0;
    return halOkf("boardid=%s", g_boardId); }
  uint32_t u[2] = { NRF_FICR->DEVICEID[0], NRF_FICR->DEVICEID[1] };
  halOkf("mac=%02X%02X%02X%02X%02X%02X name=HALBERD-%02X%02X%02X boardid=%s",
         (unsigned)(u[0] >> 8) & 0xFF, (unsigned)u[0] & 0xFF, (unsigned)(u[1] >> 24) & 0xFF,
         (unsigned)(u[1] >> 16) & 0xFF, (unsigned)(u[1] >> 8) & 0xFF, (unsigned)u[1] & 0xFF,
         (unsigned)(u[1] & 0xFF), (unsigned)((u[1] >> 8) & 0xFF), (unsigned)((u[0] >> 16) & 0xFF),
         g_boardId);
}
static void cmdRst(char** av, int ac) {(void)av;(void)ac; halOkf("reset=soft"); g_host->flush(); delay(20); NVIC_SystemReset(); }
static void cmdEnterBootloader(char** av, int ac) {(void)av;(void)ac;
  // Serial-only DFU: magic in GPREGRET, then reset into the ublox/UF2 bootloader.
  halOkf("bye bootloader");
  g_host->flush();
  delay(50);
  *(volatile uint32_t*)0x40000518 = 0xB0ULL;   // POWER->GPREGRET, DFU_MAGIC_SERIAL_ONLY_RESET
  NVIC_SystemReset();
}

// ============================================================ pin self-test ===
// The A0..A7 pads are exercised here exactly like D7..D13: pull up, pull down.
// No analogRead() is involved, so the analogue phase is a pure digital on/off
// test (scope decision 3) and needs no RC network or meter on the bench.
// D0..D3 (SERVO1..4) sit behind TXB0102 shifters, which fight a 13k pull, so they are
// proved by the PWM step over W7 instead of by this pull test.
static const uint8_t SELF_PINS[] = {
  D4, D5, D6,
  D7, D8, D9, D10, D11, D12, D13, D14, D15, D16,
  A0, A1, A2, A3, A4, A5, A6, A7,
  LED_R, LED_G, LED_B, EN_I2C1, EN_I2C2,
  RS485_DE, SERVO_BUS_TX,
  SPARE_4, SPARE_8, SPARE_29, SPARE_35, SPARE_36
};
static void cmdSelftest(char** av, int ac) {
  bool full = (ac > 1) && !strcasecmp(av[1], "full");
  unsigned n = 0, bad = 0;
  // EN_I2Cx drive PNP switches: LOW connects the I2C pull-ups (measured on hardware), HIGH
  // releases the bus pads D5/D6/D15/D16 so the internal pull-down can win.
  halApply(EN_I2C1, HALM_OUT, 1);
  halApply(EN_I2C2, HALM_OUT, 1);
  for (unsigned k = 0; k < sizeof(SELF_PINS); k++) {
    uint8_t pin = SELF_PINS[k];
    if (pin == RS485_DE || pin == SERVO_BUS_TX) continue;      // exercised by rs485/sb phases
    n++;
    const bool isEn = (pin == EN_I2C1 || pin == EN_I2C2);
    int gotHi = -1, gotLo = -1;
    if (pin == D4) {                                            // open-drain-only pad
      halApply(pin, HALM_OD, 1);
      gotHi = digitalRead(pin) == HIGH;
      halApply(pin, HALM_OD, 0);
      gotLo = digitalRead(pin) == LOW;
      halApply(pin, HALM_IN, 1);
    } else if (full || isEn) {
      halApply(pin, HALM_OUT, 1); delay(1); gotHi = digitalRead(pin) == HIGH;
      halApply(pin, HALM_OUT, 0); delay(1); gotLo = digitalRead(pin) == LOW;
      if (isEn) halApply(pin, HALM_OUT, 1);                     // never leave a switch gate floating
      else      halApply(pin, HALM_IN, 1);
    } else {
      halApply(pin, HALM_PU, 1); delay(1); gotHi = digitalRead(pin) == HIGH;
      halApply(pin, HALM_PD, 0); delay(1); gotLo = digitalRead(pin) == LOW;
      halApply(pin, HALM_IN, 1);
    }
    // gotHi/gotLo are both "the pad reached the expected level" flags (1 = good)
    if (gotHi != 1 || gotLo != 1) {
      bad++;
      halPrint("selftest pin=%s pu_ok=%d pd_ok=%d  FAIL", halPinName(pin), gotHi, gotLo);
    }
    halWdtFeed();
  }
  if (bad) halErrf("selftest", "bad=%u of %u (see lines above)", bad, n);
  else     halOkf("selftest pins=%u pullup=1 pulldown=0 mode=%s", n, full ? "drive" : "pull");
}




// ------------------------------------------------------- thin spelling aliases
// The host may use either name; use either name; these wrappers exist so there is
// still exactly one implementation of every behaviour.
static void cmdLvlin(char** av, int ac) { cmdRd(av, ac); }

static void cmdClr(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  const char* e = halApply(pin, HALM_OUT, 0);
  if (e) return halErrf(e, "pin=%s", halPinName(pin));
  halOkf("pin=%s lvl=0", halPinName(pin));
}

static void cmdTog(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  if (pin == D4 && halModeOf(pin) == HALM_OUT) return halErrf("d4-only-od", "D4 toggles with od");
  int now = (halModeOf(pin) == HALM_OUT || halModeOf(pin) == HALM_OD) ? halLvlOf(pin) : 0;
  const char* e = halApply(pin, halModeOf(pin) == HALM_OD ? HALM_OD : HALM_OUT, now ? 0 : 1);
  if (e) return halErrf(e, "pin=%s", halPinName(pin));
  halOkf("pin=%s lvl=%d", halPinName(pin), now ? 0 : 1);
}

static void cmdHighz(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin == 255) return halErrf("range", "pin=%s", av[1]);
  const char* e = halApply(pin, HALM_IN, 1);
  if (e) return halErrf(e, "pin=%s", halPinName(pin));
  halOkf("pin=%s mode=in_float", halPinName(pin));
}

// The console needs the pin groups by name, not as indices, so it never has to
// duplicate the board's table in Python.
static void pinList(char* out, size_t n, const uint8_t* pins, unsigned count) {
  out[0] = 0;
  for (unsigned i = 0; i < count; i++)
    snprintf(out + strlen(out), n - strlen(out), "%s%s", i ? "," : "", halPinName(pins[i]));
}

static void cmdPinmask(char** av, int ac) {
  static const uint8_t J8[] = {D7, D8, D9, D10, D11, D12, D13, A0, A1, A2, A3, A4, A5, A6, A7};
  static const uint8_t D4G[] = {D4};
  static const uint8_t S0S3[] = {D0, D1, D2, D3};
  static const uint8_t BUSG[] = {D5, D6, D14, D15, D16, RS485_TX, RS485_RX, RS485_DE, RS485_TERM, SERVO_BUS_TX};
  static const uint8_t SPAREG[] = {SPARE_4, SPARE_8, SPARE_29, SPARE_35, SPARE_36};
  char l[160];
  const char* g = ac < 2 ? "" : av[1];
  const uint8_t* p = NULL; unsigned n = 0;
  if (tokIs(g, "J8"))        { p = J8;    n = sizeof(J8); }
  else if (tokIs(g, "D4"))   { p = D4G;   n = sizeof(D4G); }
  else if (tokIs(g, "S0S3")) { p = S0S3;  n = sizeof(S0S3); }
  else if (tokIs(g, "BUS"))  { p = BUSG;  n = sizeof(BUSG); }
  else if (tokIs(g, "SPARE")) { p = SPAREG; n = sizeof(SPAREG); }
  else return halErrf("usage", "pinmask <J8|D4|S0S3|BUS|SPARE>");
  pinList(l, sizeof(l), p, n);
  halOkf("pins=%s", l);
}

// `awrite <A0..A7> <0..1023>` and `adcin <pin|all>` are the Arduino-style
// spellings of adcout with counts / release.
static void cmdAw(char** av, int ac) {
  uint8_t pin = halPinByBoardName(av[1]);
  if (pin < 17 || pin > 24) return halErrf("range", "awrite <A0..A7> <0..1023>");
  long v = 0;
  if (ac < 3 || !halArgInt(av[2], &v) || v < 0 || v > 1023) return halErrf("range", "counts 0..1023");
  char buf[4][16];
  snprintf(buf[0], 16, "adcout");
  snprintf(buf[1], 16, "%d", (int)pin - 17);
  snprintf(buf[2], 16, "%ld", (long)(v * 100 / 1023));
  char* argv2[3] = { buf[0], buf[1], buf[2] };
  cmdAdcout(argv2, 3);
}

static void cmdAwOff(char** av, int ac) {
  uint8_t pin = (ac > 1) ? halPinByBoardName(av[1]) : 255;
  char buf[3][16];
  snprintf(buf[0], 16, "adcout");
  snprintf(buf[1], 16, (ac > 1 && pin != 255) ? "%d" : "all", (ac > 1 && pin != 255) ? (int)pin - 17 : 0);
  snprintf(buf[2], 16, "off");
  char* argv2[3] = { buf[0], buf[1], buf[2] };
  cmdAdcout(argv2, 3);
}

// ============================================================================
// dispatcher + non-blocking command loop
// ============================================================================
typedef void (*CmdFn)(char** av, int ac);
struct Cmd { const char* name; CmdFn fn; int minArgc; const char* usage; };

static void cmdHelp(char** av, int ac);

static void cmdNoop(char**, int) { halOk(); }

static Cmd g_cmds[] = {
  {"help",            cmdHelp,        1, "help"},
  {"hello",           cmdHello,       1, "hello"},
  {"ping",            cmdPing,        1, "ping"},
  {"info",            cmdInfo,        1, "info"},
  {"ver",             cmdVer,         1, "ver"},
  {"id",              cmdId,          1, "id [boardid]"},
  {"boardid",         cmdId,          1, "boardid <serial>"},
  {"state",           cmdState,       1, "state"},
  {"pinout",          pinoutList,     1, "pinout"},
  {"safe",            cmdSafe,        1, "safe"},
  {"reset",           cmdRst,         1, "reset"},
  {"enterbootloader", cmdEnterBootloader, 1, "enterbootloader"},
  {"abort",           cmdAbort,       1, "abort"},
  {"stop",            cmdAbort,       1, "stop"},
  {"stats",           cmdStats,       1, "stats"},
  {"selftest",        cmdSelftest,    1, "selftest [full]"},
  {"usb",             cmdUsb,         1, "usb"},
  {"sleep",           cmdSleep,       1, "sleep"},
  {"dcdc",            cmdDcdc,        1, "dcdc"},
  {"wdt",             cmdWdt,         1, "wdt on|off [ms]"},
  {"watchdog",        cmdWdt,         1, "watchdog on|off [ms]"},
  {"dir",             cmdDir,         3, "dir <pin> <in|in_pu|in_pd|in_float|out|od>"},
  {"lvlin",           cmdLvlin,       2, "lvlin <pin> [pu|pd|float]"},
  {"lvl",             cmdLvl,         3, "lvl <pin> <0|1>"},
  {"set",             cmdLvl,         3, "set <pin> <0|1>"},
  {"clr",             cmdClr,         2, "clr <pin>"},
  {"tog",             cmdTog,         2, "tog <pin>"},
  {"od",              cmdOd,          3, "od <pin> <0|1|z>"},
  {"sink",            cmdOd,          3, "sink <pin> <0|1>"},
  {"source",          cmdOd,          3, "source <pin> <0|1>"},
  {"dirm",            cmdDirm,        3, "dirm <in|pu|pd> <p1,p2,...>"},
  {"rdm",             cmdRdm,         2, "rdm <p1,p2,...>"},
  {"rd",              cmdRd,          2, "rd <pin>"},
  {"read",            cmdRd,          2, "read <pin>"},
  {"highz",           cmdHighz,       2, "highz <pin>"},
  {"pinmask",         cmdPinmask,     1, "pinmask <J8|D4|S0S3|BUS|SPARE>"},
  {"pattern",         cmdPattern,     2, "pattern <0..127> [readback]"},
  {"blink",           cmdBlink,       3, "blink <pin> <on_ms> [off_ms] [cycles]"},
  {"blink_stop",      cmdBlinkStop,   2, "blink_stop <pin>"},
  {"pulse",           cmdPulse,       3, "pulse <pin> <on_ms> [off_ms] [reps]"},
  {"capture",         cmdCapture,     2, "capture start <pin> [ms] | capture stop [pin] | capture wait [ms]"},
  {"count",           cmdCount,       2, "count <pin> [ms]"},
  {"measure",         cmdMeasure,     2, "measure <pin> [ms]"},
  {"adc",             cmdAdc,         1, "adc [ch 0..7|all]"},
  {"aref",            cmdAref,        2, "aref vdd"},
  {"adcout",          cmdAdcout,      2, "adcout [duty 0..1023|off] | adcout hz [50..200]"},
  {"awrite",          cmdAw,          3, "awrite <A0..A7> <0..1023>"},
  {"adcin",           cmdAwOff,       2, "adcin <A0..A7|all>"},
  {"led",             cmdLed,         2, "led <0..7> OR led <r> <g> <b> (0/1 or 0..255)"},
  {"ledpwm",          cmdLed,         2, "ledpwm <r> <g> <b>"},
  {"pwm",             cmdPwm,         2, "pwm <pin> [us=..] [period=..] [duty=..] | pwm off [pin]"},
  {"rcpwm",           cmdPwm,         2, "rcpwm <pin> [duty=..] [hz=..] [us=..] [period=..] | rcpwm off [pin]"},
  {"pwm_off",         cmdPwm,         2, "pwm_off [pin]"},
  {"rampoff",         cmdPwm,         2, "rampoff [pin]"},
  {"sweep",           cmdSweep,       2, "sweep <pin> from= to= step= dwell= [period=] | sweep stop"},
  {"rs485",           cmdRs485,       2, "rs485 baud|tx|rx|loop|echo|term|at|off"},
  {"sb",              cmdSb,          2, "sb cfg|tx|rx|raw|loop|at|status|term|release|feetech"},
  {"poll",            cmdPoll,        2, "poll on [period_ms] [pins a,b,c] | poll off"},
  {"quit",            cmdNoop,        1, "quit"},
  {"exit",            cmdNoop,        1, "exit"},
};

static bool findCommand(char* const* av, int ac, Cmd** outCmd, bool* consumed) {
  *consumed = false;
  for (unsigned i = 0; i < sizeof(g_cmds)/sizeof(g_cmds[0]); i++) {
    if (!strcasecmp(av[0], g_cmds[i].name)) {
      if (ac < g_cmds[i].minArgc) { halErrf("usage", "%s", g_cmds[i].usage); *consumed = true; return false; }
      *outCmd = &g_cmds[i]; *consumed = true; return true;
    }
  }
  return false;
}

// Role hooks: src/helper/main.cpp adds `app`, `helper`, `pattern-owner` etc.
__attribute__((weak)) bool halRoleCommand(char** av, int ac) { (void)av; (void)ac; return false; }

static void cmdHelp(char** av, int ac) {(void)av;(void)ac;
  halPrint("HALBERD_V3 test firmware %s role=%s - %lu commands, F3a aliases accepted",
           HAL_FW_VERSION, halRoleName(), (unsigned long)(sizeof(g_cmds)/sizeof(g_cmds[0])));
  for (unsigned i = 0; i < sizeof(g_cmds)/sizeof(g_cmds[0]); i++)
    halPrint("  %s", g_cmds[i].usage);
  halOk();
}

// True once the CDC is actually talking to a host, so the boot banner is not
// burned into the ring buffer while nobody is listening.
static bool hostAttached() {
#if defined(SERIAL_CDC)
  return Serial ? true : false;
#else
  return true;
#endif
}

bool halHandleLine(char* line) {
  char* av[8];
  int ac = halSplit(line, av, 8);
  if (ac <= 0) return false;
  Cmd* cmd = NULL;
  bool consumed = false;
  if (!findCommand(av, ac, &cmd, &consumed)) {
    if (consumed) return true;
    if (halRoleCommand(av, ac)) return true;
    halErrf("unknown", "%s", av[0]);
    return true;
  }
  cmd->fn(av, ac);
  return true;
}

void halInit(Stream& host) {
  g_host = &host;
  halSafe();
  g_sb.baud = 38400;                 // the Feetech bus default after the 1 Mbaud migration
  g_sb.tBitUs = 26;
  g_sb.stopBits = 1;
}

// One non-blocking step: pull bytes, dispatch complete lines, run the
// background state machines. Called from loop() in both roles.
void halService() {
  static char line[128];
  static uint8_t len = 0;
  if (hostAttached()) {
    while (g_host && g_host->available()) {
      int c = g_host->read();
      if (c < 0) break;
      if (c == '\r') continue;
      if (c == '\n') {
        line[len] = 0;
        len = 0;
        if (line[0]) halBackground();          // let timers run across a long command
        if (line[0]) halHandleLine(line);
        continue;
      }
      if (len < sizeof(line) - 1) line[len++] = (char)c;
      else len = 0;                            // over-long line: drop it whole
    }
  }
  halBackground();
}
