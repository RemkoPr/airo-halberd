// ============================================================================
// HALBERD_V3 - HELPER (partner) firmware.
// Same engine as the DUT. The helper is the board that is assumed good: it
// drives/senses the DUT's pins, can mirror RS-485 and servo-bus traffic so a
// single board can be loop-tested (`rs485 echo on`, `sb loop`), and runs the
// autonomous `app` listeners that make it an independent third measurement
// channel with nobody attached to its USB port.
// ============================================================================
#include <Arduino.h>
#include "../common/halberd_test.h"

void setup() {
  Serial.begin(115200);
  delay(200);
  halInit(Serial);
  halPrint("# HALBERD_V3 helper up - type 'help' or 'app help' (autonomous: app start rs485 sb)");
}

// The autonomous third channel (`app ...`) lives with the engine in
// src/common/halberd_helper_app.cpp: it arms/dismans the RS-485 and servo-bus
// listeners, counts what the boards actually exchange, and generates its own
// RS-485 traffic so P9.4-style checks do not depend on the PC.
//
// The engine only pumps `halBackground()` from `halService()`, and that only runs
// while a host is typing, so the helper services it explicitly every loop. The
// CDC poll inside is harmless (mbed serial readable() is false when detached).
void loop() {
  halService();
  helperAppBackground();
}

// Strong override of the engine's weak hook for words the engine does not know.
// Only `app` exists today; anything else stays unknown so the host still gets
// `ERR unknown <word>` rather than silence.
bool halRoleCommand(char** av, int ac) {
  return halHelperRoleCommand(av, ac);
}
