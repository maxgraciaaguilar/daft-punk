/*
  thomas_scroll.ino  -  minimal "DAFT PUNK" scroll on the Thomas visor (20 x 5), Classic Nano
  Libraries: Adafruit NeoPixel, Adafruit GFX, Adafruit NeoMatrix
  Wiring: D6 -> 330 ohm -> DIN (top-left), supply 5.00 V / 1.0 A limit, shared GND
*/

#include <Adafruit_GFX.h>
#include <Adafruit_NeoMatrix.h>
#include <Adafruit_NeoPixel.h>
#include <Fonts/TomThumb.h>

#define PIN        6
#define BRIGHTNESS 20

Adafruit_NeoMatrix matrix(20, 5, PIN,
  NEO_MATRIX_TOP + NEO_MATRIX_LEFT + NEO_MATRIX_ROWS + NEO_MATRIX_ZIGZAG,
  NEO_GRB + NEO_KHZ800);

int x = 20;

void setup() {
  matrix.begin();
  matrix.setFont(&TomThumb);
  matrix.setTextWrap(false);
  matrix.setRotation(2);      // flip 180 deg (visor DIN is at the other corner)
  matrix.setBrightness(BRIGHTNESS);
  matrix.setTextColor(matrix.Color(255, 0, 0));
}

void loop() {
  matrix.fillScreen(0);
  matrix.setCursor(x, 5);
  matrix.print(F("DAFT PUNK"));
  matrix.show();
  if (--x < -40) x = 20;      // 9 chars x 4 px = ~36 px wide
  delay(80);
}
