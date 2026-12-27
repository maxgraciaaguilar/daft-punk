/*
  Thomas visor - 20x5 WS2812B matrix test (100 LEDs)

  Board:   classic Nano (LAFVIN, "ATmega328P" / "Old Bootloader")
           or Nano 33 BLE Rev2 (needs 74AHCT125 on the data line)
  Wiring:  D6 -> 330 ohm -> DIN (arrows pointing away)
           Strip 5V/GND from Agilent E3631A +6V output @ 5.00 V
           Nano GND tied to strip GND, Nano powered by USB only
  Libs:    Adafruit NeoPixel, Adafruit GFX, Adafruit NeoMatrix
  Serial:  open Serial Monitor @ 115200 to see which test is running

  Tests (loop forever):
    1. Pixel walk   - one LED travels the chain in wiring order
    2. Corners      - TL red, TR green, BL blue, BR white
    3. Row sweep    - each of the 5 rows lights in turn
    4. Column sweep - each of the 20 columns lights in turn
    5. Color fills  - full red/green/blue/white: read current on the Agilent
    6. Scroll text  - "DAFT PUNK" in TomThumb 3x5 font
    7. Rainbow
*/

#include <Adafruit_GFX.h>
#include <Adafruit_NeoMatrix.h>
#include <Adafruit_NeoPixel.h>
#include <Fonts/TomThumb.h>

#define PIN     6
#define W       20
#define H       5
#define NUM     (W * H)
#define BRIGHT  20      // keep 20-40 for testing; final cap ~45-60

// If the corner test shows colors in the wrong corners, change this:
//   first LED at top-right   -> NEO_MATRIX_RIGHT instead of NEO_MATRIX_LEFT
//   first LED at bottom      -> NEO_MATRIX_BOTTOM instead of NEO_MATRIX_TOP
//   every row runs same way  -> NEO_MATRIX_PROGRESSIVE instead of NEO_MATRIX_ZIGZAG
#define LAYOUT (NEO_MATRIX_TOP + NEO_MATRIX_LEFT + NEO_MATRIX_ROWS + NEO_MATRIX_ZIGZAG)

Adafruit_NeoMatrix matrix(W, H, PIN, LAYOUT, NEO_GRB + NEO_KHZ800);

void showAndWait(uint16_t ms) {
  matrix.show();
  delay(ms);
}

void blank() {
  matrix.fillScreen(0);
  matrix.show();
}

// 1. Raw chain order - ignores LAYOUT, shows how the strip is physically wired
void pixelWalk() {
  Serial.println(F("1) Pixel walk (raw chain order)"));
  for (uint16_t i = 0; i < NUM; i++) {
    matrix.fillScreen(0);
    matrix.setPixelColor(i, Adafruit_NeoPixel::Color(0, 255, 0));
    showAndWait(60);
  }
}

// 2. Corners - verifies LAYOUT settings
void corners() {
  Serial.println(F("2) Corners: TL=red TR=green BL=blue BR=white"));
  matrix.fillScreen(0);
  matrix.drawPixel(0,     0,     matrix.Color(255, 0, 0));
  matrix.drawPixel(W - 1, 0,     matrix.Color(0, 255, 0));
  matrix.drawPixel(0,     H - 1, matrix.Color(0, 0, 255));
  matrix.drawPixel(W - 1, H - 1, matrix.Color(255, 255, 255));
  showAndWait(4000);
}

// 3. Rows
void rowSweep() {
  Serial.println(F("3) Row sweep (top -> bottom)"));
  for (int y = 0; y < H; y++) {
    matrix.fillScreen(0);
    matrix.drawFastHLine(0, y, W, matrix.Color(255, 0, 0));
    showAndWait(500);
  }
}

// 4. Columns
void colSweep() {
  Serial.println(F("4) Column sweep (left -> right)"));
  for (int x = 0; x < W; x++) {
    matrix.fillScreen(0);
    matrix.drawFastVLine(x, 0, H, matrix.Color(0, 0, 255));
    showAndWait(150);
  }
}

// 5. Full fills - read current on the Agilent during each
void colorFills() {
  const char* names[] = {"RED", "GREEN", "BLUE", "WHITE"};
  uint16_t cols[] = {
    matrix.Color(255, 0, 0), matrix.Color(0, 255, 0),
    matrix.Color(0, 0, 255), matrix.Color(255, 255, 255)
  };
  for (uint8_t c = 0; c < 4; c++) {
    Serial.print(F("5) Full "));
    Serial.print(names[c]);
    Serial.println(F(" - read current now"));
    matrix.fillScreen(cols[c]);
    showAndWait(3000);
  }
  blank();
  Serial.println(F("   All off - read idle current now"));
  delay(2000);
}

// 6. Scrolling text
void scrollText(const char* msg) {
  Serial.println(F("6) Scroll text"));
  int16_t textW = strlen(msg) * 4;        // TomThumb advance = 4 px
  matrix.setTextColor(matrix.Color(0, 150, 255));
  for (int16_t x = W; x > -textW; x--) {
    matrix.fillScreen(0);
    matrix.setCursor(x, 5);               // baseline at row 5 -> caps fill rows 0-4
    matrix.print(msg);
    showAndWait(70);
  }
}

// 7. Rainbow across the chain
void rainbow() {
  Serial.println(F("7) Rainbow"));
  for (uint16_t frame = 0; frame < 256; frame++) {
    for (uint16_t i = 0; i < NUM; i++) {
      uint16_t hue = (frame * 256) + (i * 65536L / NUM);
      matrix.setPixelColor(i, matrix.gamma32(Adafruit_NeoPixel::ColorHSV(hue)));
    }
    showAndWait(15);
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);                            // no while(!Serial) so it runs without a monitor
  matrix.begin();
  matrix.setBrightness(BRIGHT);
  matrix.setTextWrap(false);
  matrix.setFont(&TomThumb);
  blank();
  Serial.println(F("Thomas 20x5 matrix test start"));
}

void loop() {
  pixelWalk();
  corners();
  rowSweep();
  colSweep();
  colorFills();
  scrollText("DAFT PUNK");
  rainbow();
  blank();
  delay(1000);
}
