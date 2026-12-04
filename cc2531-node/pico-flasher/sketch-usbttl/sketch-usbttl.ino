// Pico = USB-TTL 9600 8N1: USB CDC <-> UART0 (GP0 TX, GP1 RX)
// Dung thay CH340 de gõ text vao CC2531 qua IO pin 8 (P1.4).
#include <Arduino.h>

void setup() {
  Serial.begin(9600);      // USB -> PC
  Serial1.begin(9600);     // UART0: GP0 = TX, GP1 = RX
}

void loop() {
  while (Serial1.available()) Serial.write(Serial1.read());
  while (Serial.available())  Serial1.write(Serial.read());
}
