#pragma once
// Pin names for the test firmware, HALBERD_V3. The variant itself lives in the
// airo-nrf52840-boards repo (see scripts/boards_repo.py); only the names the tests use are kept here.

// One row per pin: the symbol defined by the variant's pins_arduino.h (its name is the
// primary pin name, its value the pin index) plus up to two alternative names, 0 when unused.
// The test firmware builds its name table from this list, so a renumbered or renamed pin only
// needs to be changed here. Every pin of g_APinDescription must appear exactly once.
#define HAL_PIN_TABLE(X) \
  X(D0, "S0", "SERVO1") X(D1, "S1", "SERVO2") X(D2, "S2", "SERVO3") X(D3, "S3", "SERVO4") \
  X(D4, 0, 0) X(D5, "SCL2", 0) X(D6, "SDA2", 0) X(D7, 0, 0) X(D8, 0, 0) X(D9, 0, 0) \
  X(D10, 0, 0) X(D11, "CS", 0) X(D12, 0, 0) X(D13, 0, 0) X(D14, "SCK", 0) \
  X(D15, "MOSI", "SCL1") X(D16, "MISO", "SDA1") \
  X(A0, 0, 0) X(A1, 0, 0) X(A2, 0, 0) X(A3, 0, 0) X(A4, 0, 0) X(A5, 0, 0) X(A6, 0, 0) X(A7, 0, 0) \
  X(LED_R, "LR", "RED") X(LED_G, "LG", "GRN") X(LED_B, "LB", "BLU") \
  X(EN_I2C1, "EN1", 0) X(EN_I2C2, "EN2", 0) \
  X(RS485_TX, "485TX", "TX") X(RS485_RX, "485RX", "RX") X(RS485_DE, "DE", 0) \
  X(RS485_TERM, "TERM", 0) X(SERVO_BUS_TX, "SBUS", 0) \
  X(SPARE_4, "SP0", "SPARE4") X(SPARE_8, "SP1", "SPARE8") X(SPARE_29, "SP2", "SPARE29") \
  X(SPARE_35, "SP3", "SPARE35") X(SPARE_36, "SP4", "SPARE36")
