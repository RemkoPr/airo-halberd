// ============================================================================
// halberd_test.h - shared board + command-engine contract for the HALBERD_V3
// production-test firmware. Both roles (dut / helper) build the same engine;
// the difference is the HALBERD_ROLE_* define from platformio.ini.
//
// Pin indices are the HALBERD_V3 variant's Arduino pin numbers.
// ============================================================================
#pragma once
#include <Arduino.h>

#define HAL_FW_VERSION   "1.0.0"
#ifndef HAL_BOARD_NAME            // set per variant in platformio.ini
#define HAL_BOARD_NAME   "HALBERD_V3"
#endif
#define HAL_HOST_BAUD    115200
#define HAL_PINS         NUM_DIGITAL_PINS   // g_APinDescription rows of the variant

// ---------------------------------------------------------------- pin groups
#define HAL_STR(sym) #sym      // pin name = the variant symbol, never retyped
// Names/positions are the pin tables. [[maybe_unused]]
// because this header is included by several translation units.
[[maybe_unused]] static const uint8_t J8_DIG_N = 7;
[[maybe_unused]] static const char*   J8_DIG_NAME[J8_DIG_N] = {HAL_STR(D7), HAL_STR(D8), HAL_STR(D9), HAL_STR(D10), HAL_STR(D11), HAL_STR(D12), HAL_STR(D13)};
[[maybe_unused]] static const char*   J8_DIG_HDR[J8_DIG_N]  = {"J8.13","J8.4","J8.9","J8.14","J8.5","J8.10","J8.15"};
[[maybe_unused]] static const uint8_t J8_DIG_PIN[J8_DIG_N]  = {D7, D8, D9, D10, D11, D12, D13};

[[maybe_unused]] static const uint8_t J8_ANA_N = 8;
[[maybe_unused]] static const char*   J8_ANA_NAME[J8_ANA_N] = {HAL_STR(A0), HAL_STR(A1), HAL_STR(A2), HAL_STR(A3), HAL_STR(A4), HAL_STR(A5), HAL_STR(A6), HAL_STR(A7)};
[[maybe_unused]] static const char*   J8_ANA_HDR[J8_ANA_N]  = {"J8.1","J8.6","J8.11","J8.2","J8.7","J8.12","J8.3","J8.8"};
[[maybe_unused]] static const uint8_t J8_ANA_PIN[J8_ANA_N]  = {A0, A1, A2, A3, A4, A5, A6, A7};

// S0..S3 == the 3.3 V side of D0..D3; J15.1..4 carry the 5 V shifted copy (U3/U4).
[[maybe_unused]] static const uint8_t SERVO_N = 4;
[[maybe_unused]] static const char*   SERVO_NAME[SERVO_N]   = {"S0","S1","S2","S3"};
[[maybe_unused]] static const uint8_t SERVO_PIN[SERVO_N]    = {SERVO1, SERVO2, SERVO3, SERVO4};
[[maybe_unused]] static const char*   SERVO_HDR[SERVO_N]    = {"J15.1","J15.2","J15.3","J15.4"};

[[maybe_unused]] static const uint8_t SPARE_N = 5;
[[maybe_unused]] static const char*   SPARE_NAME[SPARE_N]   = {HAL_STR(SPARE_4), HAL_STR(SPARE_8), HAL_STR(SPARE_29), HAL_STR(SPARE_35), HAL_STR(SPARE_36)};
[[maybe_unused]] static const uint8_t SPARE_PIN[SPARE_N]    = {SPARE_4, SPARE_8, SPARE_29, SPARE_35, SPARE_36};

[[maybe_unused]] static const uint8_t LED_N = 3;
[[maybe_unused]] static const char*   LED_NAME[LED_N]       = {HAL_STR(LED_R), HAL_STR(LED_G), HAL_STR(LED_B)};
[[maybe_unused]] static const uint8_t LED_PIN[LED_N]        = {LED_R, LED_G, LED_B};

// Shared-bus pads (I2C2 on J7, SPI/I2C1 on J3/J4, D4 servo bus): `safe` parks them
// as inputs so an external tool or the partner board is never fought.
[[maybe_unused]] static const uint8_t BUS_PIN[] = {D4, D5, D6, D14, D15, D16, D11};
[[maybe_unused]] static const uint8_t BUS_N    = sizeof(BUS_PIN) / sizeof(BUS_PIN[0]);

// LED polarity is ACTIVE-HIGH on this board (no gate pull-downs -> drive LOW at boot).
#define HAL_LED_ON  HIGH
#define HAL_LED_OFF LOW

// Pin modes as reported to the host.
#define HALM_IN   0
#define HALM_OUT  1
#define HALM_PU   2
#define HALM_PD   3
#define HALM_OD   4
#define HALM_PWM  5

// ------------------------------------------------------------- engine hooks
void halInit(Stream& host);
void halService();                  // readline + background state machines
void halBackground();               // background only (safe to call from BLE code)
const char* halRoleName();          // "dut" | "helper"

void halSafe();                     // the documented inert state
const char* halApply(uint8_t pin, int mode, int lvl);  // -> error tag or NULL
uint8_t halModeOf(uint8_t pin);
int     halLvlOf(uint8_t pin);
uint8_t halPinByBoardName(const char* tok);
const char* halPinName(uint8_t pin);
bool    halIsHelper();

// replies
void halOk();
void halOkf(const char* fmt, ...);
void halErrf(const char* code, const char* fmt, ...);
void halPrint(const char* fmt, ...);
void halEvtf(const char* fmt, ...);

// helpers used by the role applications
int      halLevelWord(const char* tok);
bool     halArgInt(const char* tok, long* out);
int      halSplit(char* line, char** argv, int maxArgc);
bool     halHexToBytes(const char* tok, uint8_t* out, int max, int* n);
void     halBytesToHex(const uint8_t* b, int n, char* out);
uint16_t halCrc16Modbus(const uint8_t* data, size_t len);
float    halVddVolts();
float    halTempC();
uint16_t halAdcCode(uint8_t pin, uint16_t* out);
void     halWdtFeed();
bool     pinIsPwmCapable(uint8_t pin);
size_t   halRs485WriteBytes(const uint8_t* b, size_t n, uint32_t guard_us);
int      halRs485ReadBytes(uint8_t* b, int max, uint32_t win_ms);
int      halRs485Frames(const uint8_t* b, int n);
void     halSbConfig(uint32_t baud, bool evenParity, bool parityOdd, uint8_t stopBits, uint8_t mode);
uint8_t* halSbBuffer(int* n);
int      halFeetechFrame(uint8_t id, uint8_t instr, const uint8_t* params, int nParams, uint8_t* out);
int      halFeetechParse(const uint8_t* b, int n, uint8_t* idOut, uint8_t* errOut, const uint8_t** pay, int payMax);

bool halHandleLine(char* line);   // role mains forward a generated line here

// role command hooks -> true if handled
bool halRoleCommand(char** argv, int argc);
bool halDutRoleCommand(char** argv, int argc);
bool halHelperRoleCommand(char** argv, int argc);

// BLE (dut only, implemented in src/dut/hal_ble.cpp)
#ifdef HALBERD_ROLE_DUT
bool        halBleCommand(char** argv, int argc);   // argv[0]=="ble"
void        halBleBackground();                     // pump events; cheap, call every loop
const char* halBleState();                          // "off"|"adv"|"conn"
int         halBleRssi();                           // 0 when unavailable
bool        halBleConnected();
void        halBleSetLoop(bool on);
void        halBleNotifyPumpStart(uint32_t periodUs, uint32_t durMs);
uint32_t    halBleNotifyCount();
#endif

// helper-side autonomous demo app (src/helper/helper_app.cpp)
#ifdef HALBERD_ROLE_HELPER
void helperAppStart(bool autoRs485, bool autoServo);
void helperAppStop();
void helperAppBackground();
bool helperAppRunning();
void helperAppDump();
#endif
