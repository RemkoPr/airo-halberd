// HALBERD_V3 - "tested" image: the runner leaves this on the board when it is done.
// Green LED blinks. Serial.begin() keeps the USB CDC port alive so the next test run
// can still find the board and re-flash it (the 1200 baud touch needs a CDC port).
#include <Arduino.h>

void setup() {
  Serial.begin(115200);
  pinMode(LED_R, OUTPUT);
  pinMode(LED_B, OUTPUT);
  digitalWrite(LED_R, LOW);
  digitalWrite(LED_B, LOW);
  pinMode(LED_G, OUTPUT);
}

void loop() {
  digitalWrite(LED_G, HIGH);   // LEDs are active-HIGH on this board
  delay(500);
  digitalWrite(LED_G, LOW);
  delay(500);
}
