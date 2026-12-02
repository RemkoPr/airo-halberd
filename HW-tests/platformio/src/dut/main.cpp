// ============================================================================
// HALBERD_V3 - DEVICE UNDER TEST firmware.
// The whole test surface lives in src/common/halberd_test.cpp; this file only
// picks the role; the DUT `ble` commands route to src/dut/hal_ble.cpp.
// ============================================================================
#include <Arduino.h>
#include "../common/halberd_test.h"

void setup() {
  Serial.begin(115200);      // Serial == USB CDC on this core (SERIAL_CDC)
  delay(200);                // give the host time to bind the port
  halInit(Serial);
  halPrint("# HALBERD_V3 dut up - type 'help'");
}

void loop() { halService(); }

// Strong override of the engine's weak hook: DUT-only commands.
// `ble ...` is implemented for real in src/dut/hal_ble.cpp (mbed-os Cordio
// legacy advertiser; libmbed.a of framework-arduino-mbed 4.6.0 verified to
// export ble::BLE::Instance()/ble::Gap:: advertising symbols - nm -C).
bool halRoleCommand(char** av, int ac) {
#ifdef HALBERD_ROLE_DUT
  if (!strcasecmp(av[0], "ble")) {
    if (halBleCommand(av, ac)) return true;
    halErrf("usage", "ble on|off|name <ascii>|status|rssi|notify|loop|write|read|ping");
    return true;
  }
#else
  (void)av; (void)ac;
#endif
  return false;
}
