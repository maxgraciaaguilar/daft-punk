/*
  led_basic_check.ino  -  bare-minimum WS2812B check (Classic Nano)
  Library: Adafruit NeoPixel

  Wiring: D6 -> 330 ohm -> DIN (arrows pointing away)
          Supply + -> LED 5V, supply - -> LED GND, Nano GND -> LED GND
          Supply 5.00 V, current limit 0.5 A. Nano on USB.

  What it does (repeats):
    1. Lights LED 0 only (red)          -> proves data reaches the first LED
    2. All red, all green, all blue     -> checks color order + every LED
    3. Walks one white pixel down chain -> finds where data stops
  The Nano's onboard LED (D13) blinks each step = sketch is running.
*/

#include <Adafruit_NeoPixel.h>

#define LED_PIN    6
#define NUM_LEDS   100      // 5 for a spare piece, 100 for the visor
#define BRIGHTNESS 20

Adafruit_NeoPixel strip(NUM_LEDS, LED_PIN, NEO_GRB + NEO_KHZ800);

void step(const __FlashStringHelper* msg) {
  Serial.println(msg);
  digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));
}

void showAll(uint32_t c, const __FlashStringHelper* msg) {
  step(msg);
  strip.fill(c);
  strip.show();
  delay(1500);
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_BUILTIN, OUTPUT);
  strip.begin();
  strip.setBrightness(BRIGHTNESS);
  strip.clear();
  strip.show();
  Serial.println(F("LED basic check started"));
}

void loop() {

  // 2. Solid colors
  showAll(strip.Color(255, 0, 0), F("All RED"));
  showAll(strip.Color(0, 255, 0), F("All GREEN"));
  showAll(strip.Color(0, 0, 255), F("All BLUE"));

  // 3. Pixel walk
  step(F("Pixel walk"));
  for (int i = 0; i < NUM_LEDS; i++) {
    strip.clear();
    strip.setPixelColor(i, strip.Color(255, 255, 255));
    strip.show();
    Serial.print(F("  pixel ")); Serial.println(i);
    delay(50);
  }

  strip.clear();
  strip.show();
  step(F("Off"));
  delay(1000);
}
