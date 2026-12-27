/*
  thomas_visor_test.ino  -  Thomas VISOR ONLY test on a CLASSIC Nano (no ear rings, no Bluetooth)
  Board: Arduino Nano (ATmega328P). If upload fails: Processor -> "ATmega328P (Old Bootloader)".
  Libraries: Adafruit NeoPixel, Adafruit GFX, Adafruit NeoMatrix

  Wiring (bench):
    D6 -> 330 ohm -> visor DIN   (20 x 5 = 100 LEDs, zigzag, starts top-left)
    Agilent +6V ch. 5.00 V, limit 1.0 A -> LED 5V/GND, 1000 uF across it
    Nano GND -> LED GND. Nano powered from USB only.

  Serial Monitor 115200, line ending "Newline":
    n = next, b = back, p = pause/resume auto-cycle, 0-8 = jump to mode
    + / - = brightness (capped at 60)
    #RRGGBB = text color for mode 8 (e.g. #FF0000)
    any other text = scrolls on the visor (jumps to mode 8)

  Modes:
    0 Pixel walk     raw chain order 0-99 (finds breaks / dead LEDs)
    1 Layout check   corners (TL red, TR green, BL blue, BR white), row sweep, column sweep
    2 Color fills    R, G, B, W, off (read current; x3 = draw at brightness 60)
    3 "DAFT PUNK" scroll
    4 Rainbow
    5 Scanner        red Larson sweep
    6 Heartbeat      ECG trace
    7 Sparkle        twinkles
    8 Serial text    scrolls the last text typed in Serial Monitor
*/

#include <Adafruit_GFX.h>
#include <Adafruit_NeoMatrix.h>
#include <Adafruit_NeoPixel.h>
#include <Fonts/TomThumb.h>

typedef Adafruit_NeoPixel NP;

// ---------------- Pins / layout ----------------
const uint8_t VISOR_PIN = 6;
const uint8_t VIS_W = 20, VIS_H = 5;

// ---------------- Settings ----------------
uint8_t brightness = 20;                 // bench test; final cap 60
const uint8_t  MAX_BRIGHT = 60;
const uint16_t FRAME_MS   = 20;

// (int) casts are required: with uint8_t args the compiler picks the TILED constructor
// (mW, mH, tX, tY, pin, ...) -> 120 x 40 matrix on pin 82, malloc fails, show() does nothing.
Adafruit_NeoMatrix matrix((int)VIS_W, (int)VIS_H, VISOR_PIN,
  NEO_MATRIX_TOP + NEO_MATRIX_LEFT + NEO_MATRIX_ROWS + NEO_MATRIX_ZIGZAG,
  NEO_GRB + NEO_KHZ800);

// ---------------- Modes ----------------
enum { M_WALK, M_LAYOUT, M_FILLS, M_SCROLL, M_RAINBOW, M_SCAN, M_HEART, M_SPARKLE, M_TEXT, NUM_MODES };
const char* const MODE_NAMES[NUM_MODES] = {
  "Pixel walk", "Layout check", "Color fills", "DAFT PUNK scroll",
  "Rainbow", "Scanner", "Heartbeat", "Sparkle", "Serial text"
};
const uint16_t MODE_MS[NUM_MODES] = { 8500, 6500, 7500, 10000, 8000, 8000, 8000, 8000, 15000 };

uint8_t  mode = 0;
bool     autoCycle = true;
uint32_t modeStart = 0, lastFrame = 0;
int8_t   lastPhase = -1;

// ---------------- State ----------------
char     msgText[48] = "TYPE TEXT IN SERIAL";
char     inBuf[48];
uint8_t  inLen = 0;
uint32_t lastRx = 0;
uint8_t  txtR = 0, txtG = 120, txtB = 255;   // default text color (mode 8)

int16_t  scrollX = VIS_W;
uint32_t lastScroll = 0;
int8_t   trace[VIS_W];
uint8_t  beatIdx = 0;
uint32_t lastTrace = 0;
uint8_t  spark[VIS_W * VIS_H];

const int8_t BEAT[] = { 3,3,3,3,3,3,2,3,4,0,4,3,3,2,2,3,3,3,3,3,3,3,3,3 };
const uint8_t BEAT_LEN = sizeof(BEAT);

// ---------------- Helpers ----------------
uint32_t hsv(uint16_t h, uint8_t s = 255, uint8_t v = 255) { return NP::gamma32(NP::ColorHSV(h, s, v)); }
uint16_t to565(uint32_t c) { return matrix.Color((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); }

void clearAll() { matrix.fillScreen(0); }

void setBrightnessAll(uint8_t b) {
  brightness = b > MAX_BRIGHT ? MAX_BRIGHT : b;
  matrix.setBrightness(brightness);
  Serial.print(F("Brightness ")); Serial.println(brightness);
}

void setMode(int8_t m) {
  mode = (m + NUM_MODES) % NUM_MODES;
  modeStart = millis();
  lastPhase = -1;
  scrollX = VIS_W;
  beatIdx = 0;
  for (uint8_t x = 0; x < VIS_W; x++) trace[x] = -1;
  memset(spark, 0, sizeof(spark));
  clearAll();
  Serial.print(F("Mode ")); Serial.print(mode); Serial.print(F(": ")); Serial.println(MODE_NAMES[mode]);
}

uint16_t textWidth(const char* s) {
  int16_t x1, y1; uint16_t w, h;
  matrix.getTextBounds(s, 0, 5, &x1, &y1, &w, &h);
  return w;
}

void scrollText(const char* s, uint16_t color, uint32_t now) {
  if (now - lastScroll >= 70) {
    lastScroll = now;
    if (--scrollX < -(int16_t)textWidth(s)) scrollX = VIS_W;
  }
  matrix.fillScreen(0);
  matrix.setTextColor(color);
  matrix.setCursor(scrollX, 5);          // TomThumb baseline: caps fill rows 0-4
  matrix.print(s);
}

// ---------------- Tests ----------------
void visorWalk(uint32_t t) {
  uint8_t step = (t / 80) % (VIS_W * VIS_H + 5);
  clearAll();
  if (step < VIS_W * VIS_H) matrix.setPixelColor(step, NP::Color(255, 255, 255));
}

void layoutCheck(uint32_t t) {
  matrix.fillScreen(0);
  if (t < 2000) {                                         // corners
    matrix.drawPixel(0, 0, matrix.Color(255, 0, 0));
    matrix.drawPixel(VIS_W - 1, 0, matrix.Color(0, 255, 0));
    matrix.drawPixel(0, VIS_H - 1, matrix.Color(0, 0, 255));
    matrix.drawPixel(VIS_W - 1, VIS_H - 1, matrix.Color(255, 255, 255));
    if (lastPhase != 0) { lastPhase = 0; Serial.println(F("  Corners: TL red, TR green, BL blue, BR white")); }
  } else if (t < 3500) {                                  // row sweep
    matrix.drawFastHLine(0, ((t - 2000) / 300) % VIS_H, VIS_W, matrix.Color(255, 255, 255));
    if (lastPhase != 1) { lastPhase = 1; Serial.println(F("  Row sweep: top -> bottom")); }
  } else {                                                // column sweep
    matrix.drawFastVLine(((t - 3500) / 120) % VIS_W, 0, VIS_H, matrix.Color(255, 255, 255));
    if (lastPhase != 2) { lastPhase = 2; Serial.println(F("  Column sweep: left -> right")); }
  }
}

void colorFills(uint32_t t) {
  int8_t phase = (t / 1500) % 5;
  const uint32_t cols[5] = { NP::Color(255, 0, 0), NP::Color(0, 255, 0), NP::Color(0, 0, 255),
                             NP::Color(255, 255, 255), 0 };
  const char* const labels[5] = { "Red", "Green", "Blue", "White", "Off" };
  matrix.fill(cols[phase]);
  if (phase != lastPhase) {
    lastPhase = phase;
    Serial.print(F("  Fill ")); Serial.print(labels[phase]);
    Serial.println(F(" - read current (x3 = draw at brightness 60)"));
  }
}

// ---------------- Animations ----------------
void rainbow(uint32_t now) {
  uint16_t off = now * 25;
  for (uint8_t y = 0; y < VIS_H; y++)
    for (uint8_t x = 0; x < VIS_W; x++)
      matrix.drawPixel(x, y, to565(hsv(off + x * 3000 + y * 1500)));
}

void scanner(uint32_t t) {
  const uint16_t period = 1600;
  float ph = (float)(t % period) / period;
  float p = (ph < 0.5f ? ph * 2 : (1 - ph) * 2) * (VIS_W - 1);
  matrix.fillScreen(0);
  for (uint8_t x = 0; x < VIS_W; x++) {
    int v = 255 - (int)(fabs(x - p) * 70);
    if (v > 0) matrix.drawFastVLine(x, 0, VIS_H, to565(hsv(0, 255, v)));
  }
}

void heartbeat(uint32_t now) {
  if (now - lastTrace >= 70) {
    lastTrace = now;
    for (uint8_t x = 0; x < VIS_W - 1; x++) trace[x] = trace[x + 1];
    trace[VIS_W - 1] = BEAT[beatIdx];
    beatIdx = (beatIdx + 1) % BEAT_LEN;
  }
  matrix.fillScreen(0);
  for (uint8_t x = 0; x < VIS_W; x++) {
    if (trace[x] < 0) continue;
    uint8_t v = 30 + 225 * x / (VIS_W - 1);                // brightest at the head
    uint16_t c = to565(hsv(21800, 255, v));                // green
    matrix.drawPixel(x, trace[x], c);
    if (x > 0 && trace[x - 1] >= 0) {                      // join steep jumps
      int8_t a = trace[x - 1], b = trace[x];
      matrix.drawFastVLine(x, min(a, b), abs(a - b) + 1, c);
    }
  }
}

void sparkle() {
  for (uint8_t i = 0; i < VIS_W * VIS_H; i++) spark[i] = ((uint16_t)spark[i] * 215) >> 8;
  for (uint8_t k = 0; k < 2; k++) spark[random(VIS_W * VIS_H)] = 255;
  for (uint8_t y = 0; y < VIS_H; y++)
    for (uint8_t x = 0; x < VIS_W; x++) {
      uint8_t v = spark[y * VIS_W + x];
      matrix.drawPixel(x, y, v ? to565(hsv(32000, 120, v)) : 0);
    }
}

void textMode(uint32_t now) {
  scrollText(msgText, matrix.Color(txtR, txtG, txtB), now);
}

// ---------------- Serial input ----------------
uint8_t hexByte(const char* p) {
  char tmp[3] = { p[0], p[1], 0 };
  return (uint8_t)strtol(tmp, NULL, 16);
}

void handleLine() {
  inBuf[inLen] = 0;
  if (inLen == 1) {                                        // single-key commands
    char c = inBuf[0];
    bool cmd = true;
    if (c == 'n') setMode(mode + 1);
    else if (c == 'b') setMode(mode - 1);
    else if (c == 'p') { autoCycle = !autoCycle; Serial.println(autoCycle ? F("Auto-cycle ON") : F("Auto-cycle PAUSED")); }
    else if (c == '+') setBrightnessAll(brightness + 10);
    else if (c == '-') setBrightnessAll(brightness > 10 ? brightness - 10 : 5);
    else if (c >= '0' && c < '0' + NUM_MODES) setMode(c - '0');
    else cmd = false;
    if (cmd) { inLen = 0; return; }
  }
  if (inLen == 7 && inBuf[0] == '#') {                     // #RRGGBB color
    txtR = hexByte(inBuf + 1); txtG = hexByte(inBuf + 3); txtB = hexByte(inBuf + 5);
    Serial.print(F("Color ")); Serial.print(txtR); Serial.print(' ');
    Serial.print(txtG); Serial.print(' '); Serial.println(txtB);
    inLen = 0;
    return;
  }
  for (uint8_t i = 0; i < inLen; i++) inBuf[i] = toupper(inBuf[i]);   // anything else = text
  strncpy(msgText, inBuf, sizeof(msgText) - 1);
  msgText[sizeof(msgText) - 1] = 0;
  Serial.print(F("Text: ")); Serial.println(msgText);
  autoCycle = false;
  setMode(M_TEXT);
  inLen = 0;
}

void handleSerial() {
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') { if (inLen) handleLine(); }
    else if (inLen < sizeof(inBuf) - 1) inBuf[inLen++] = ch;
    lastRx = millis();
  }
  if (inLen && millis() - lastRx > 300) handleLine();     // "No line ending" setting
}

// ---------------- Main ----------------
void setup() {
  Serial.begin(115200);
  matrix.begin();
  matrix.setTextWrap(false);
  matrix.setFont(&TomThumb);
  setBrightnessAll(brightness);
  clearAll();
  matrix.show();

  randomSeed(analogRead(A1));
  Serial.println(F("Thomas Nano test: n next, b back, p pause, 0-8 jump, +/- brightness, #RRGGBB color, or type text"));
  setMode(0);
}

void loop() {
  handleSerial();
  uint32_t now = millis();
  if (autoCycle && now - modeStart >= MODE_MS[mode]) setMode(mode + 1);
  if (now - lastFrame < FRAME_MS) return;
  lastFrame = now;
  uint32_t t = now - modeStart;

  switch (mode) {
    case M_WALK:    visorWalk(t);   break;
    case M_LAYOUT:  layoutCheck(t); break;
    case M_FILLS:   colorFills(t);  break;
    case M_SCROLL:  scrollText("DAFT PUNK", matrix.Color(255, 255, 255), now);
                    break;
    case M_RAINBOW: rainbow(now);   break;
    case M_SCAN:    scanner(t);     break;
    case M_HEART:   heartbeat(now); break;
    case M_SPARKLE: sparkle();     break;
    case M_TEXT:    textMode(now);  break;
  }
  matrix.show();
}
