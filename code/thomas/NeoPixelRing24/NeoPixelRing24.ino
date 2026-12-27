// 24-LED NeoPixel ring on a LAVIN Nano (ATmega328P, Arduino Nano compatible)
// Data -> D6 (through a 300-500 ohm resistor), 5V -> 5V, GND -> GND.
// Add a 470-1000uF cap across the ring's 5V/GND if powering from an external supply.
// Library: Adafruit NeoPixel (Library Manager)

#include <Adafruit_NeoPixel.h>

#define LED_PIN    6
#define LED_COUNT  24
#define BRIGHTNESS 40   // 0-255; keep low when powered over USB

Adafruit_NeoPixel ring(LED_COUNT, LED_PIN, NEO_GRB + NEO_KHZ800);

void setup() {
  ring.begin();
  ring.setBrightness(BRIGHTNESS);
  ring.show();  // all off
}

void loop() {
  colorWipe(ring.Color(255, 0, 0), 30);
  colorWipe(ring.Color(0, 255, 0), 30);
  colorWipe(ring.Color(0, 0, 255), 30);
  spinner(ring.Color(0, 200, 255), 3);
  rainbow(5);
}

// Fill the ring one pixel at a time
void colorWipe(uint32_t color, uint16_t wait) {
  for (uint16_t i = 0; i < LED_COUNT; i++) {
    ring.setPixelColor(i, color);
    ring.show();
    delay(wait);
  }
}

// A single dot with a fading tail running around the ring
void spinner(uint32_t color, uint8_t loops) {
  uint8_t r = color >> 16, g = color >> 8, b = color;
  for (uint8_t l = 0; l < loops; l++) {
    for (uint16_t head = 0; head < LED_COUNT; head++) {
      ring.clear();
      for (uint8_t t = 0; t < 6; t++) {
        uint16_t idx = (head + LED_COUNT - t) % LED_COUNT;
        uint8_t scale = 255 >> t;  // halve brightness each step back
        ring.setPixelColor(idx, (r * scale) >> 8, (g * scale) >> 8, (b * scale) >> 8);
      }
      ring.show();
      delay(40);
    }
  }
}

// Rotating rainbow around the whole ring
void rainbow(uint8_t wait) {
  for (uint32_t firstHue = 0; firstHue < 5 * 65536UL; firstHue += 256) {
    for (uint16_t i = 0; i < LED_COUNT; i++) {
      uint16_t hue = firstHue + (i * 65536UL / LED_COUNT);
      ring.setPixelColor(i, ring.gamma32(ring.ColorHSV(hue)));
    }
    ring.show();
    delay(wait);
  }
}
