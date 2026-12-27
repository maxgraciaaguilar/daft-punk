/*
  thomas_ble_test.ino  -  Thomas helmet test (visor + ears + Bluetooth)
  Board: Arduino Nano 33 BLE Rev2  (Boards Manager: "Arduino Mbed OS Nano Boards")
  Libraries: Adafruit NeoPixel, Adafruit GFX, Adafruit NeoMatrix, ArduinoBLE

  Wiring (Sept 23 plan, 3.3 V logic -> 74AHCT125 -> 5 V data):
    D6 -> 74AHCT125 ch.1 -> 330 ohm -> visor DIN   (20 x 5 = 100 LEDs, zigzag, starts top-left)
    D5 -> 74AHCT125 ch.2 -> 330 ohm -> ear ring 1 DIN, ring 1 DOUT -> ring 2 DIN (48 LEDs)
    74AHCT125 VCC = 5 V, OE pins 1/4/10/13 -> GND, unused inputs -> GND
    Bench: Agilent +6V ch. at 5.00 V, limit 1.0 A. Nano powered from USB only.

  Controls:
    Serial 115200: 'n' next, 'b' back, 'p' pause/resume auto-cycle, '0'-'9' jump
    Bluefruit LE Connect app -> device "Thomas":
      UART tab       : type text -> scrolls on visor (jumps to mode 9)
      Color Picker   : sets mode 9 text + ear color
      Control Pad    : Up = next, Down = back, 1 = BLE mode, 2 = pause/resume,
                       3 = brighter, 4 = dimmer (capped at 60)

  Modes:
    0 Visor pixel walk   raw chain order 0-99 (finds breaks / dead LEDs)
    1 Layout check       corners (TL red, TR green, BL blue, BR white), row sweep, column sweep
    2 Ear ring walk      ring 1 then ring 2; pixel 0 of each ring flashes red first
    3 Color fills        R, G, B, W, off on all 148 LEDs (read current; x3 = draw at brightness 60)
    4 "DAFT PUNK" scroll
    5 Rainbow            visor rainbow + spinning ear rainbows
    6 Scanner            red Larson sweep, ears breathe red
    7 Heartbeat          ECG trace across the visor, ears pulse on each beat
    8 Sparkle            twinkles on the visor, comets chase around the ears
    9 Bluetooth text     scrolls the last text sent from the app
*/

#include <Adafruit_GFX.h>
#include <Adafruit_NeoMatrix.h>
#include <Adafruit_NeoPixel.h>
#include <Fonts/TomThumb.h>
#include <ArduinoBLE.h>

typedef Adafruit_NeoPixel NP;

// ---------------- Pins / layout ----------------
const uint8_t VISOR_PIN = 6;
const uint8_t EAR_PIN   = 5;
const uint8_t VIS_W = 20, VIS_H = 5;
const uint8_t RING_LEN = 24, NUM_EAR = 2 * RING_LEN;

// ---------------- Settings ----------------
uint8_t brightness = 20;                 // bench test; final cap 60
const uint8_t  MAX_BRIGHT = 60;
const uint16_t FRAME_MS   = 20;

// (int) casts are required: with uint8_t args the compiler picks the TILED constructor
// (mW, mH, tX, tY, pin, ...) -> 120 x 40 matrix on pin 82, malloc fails, show() does nothing.
Adafruit_NeoMatrix matrix((int)VIS_W, (int)VIS_H, VISOR_PIN,
  NEO_MATRIX_TOP + NEO_MATRIX_LEFT + NEO_MATRIX_ROWS + NEO_MATRIX_ZIGZAG,
  NEO_GRB + NEO_KHZ800);
NP ears(NUM_EAR, EAR_PIN, NEO_GRB + NEO_KHZ800);

// ---------------- BLE (Nordic UART service, used by Bluefruit Connect) ----------------
BLEService        uartService("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
BLECharacteristic rxChar("6E400002-B5A3-F393-E0A9-E50E24DCCA9E", BLEWrite | BLEWriteWithoutResponse, 64);
BLECharacteristic txChar("6E400003-B5A3-F393-E0A9-E50E24DCCA9E", BLENotify, 20);
bool bleOK = false;

// ---------------- Modes ----------------
enum { M_WALK, M_LAYOUT, M_EARS, M_FILLS, M_SCROLL, M_RAINBOW, M_SCAN, M_HEART, M_SPARKLE, M_BLE, NUM_MODES };
const char* const MODE_NAMES[NUM_MODES] = {
  "Visor pixel walk", "Layout check", "Ear ring walk", "Color fills", "DAFT PUNK scroll",
  "Rainbow", "Scanner", "Heartbeat", "Sparkle", "Bluetooth text"
};
const uint16_t MODE_MS[NUM_MODES] = { 8500, 6500, 5000, 7500, 10000, 8000, 8000, 8000, 8000, 15000 };

uint8_t  mode = 0;
bool     autoCycle = true;
uint32_t modeStart = 0, lastFrame = 0;
int8_t   lastPhase = -1;

// ---------------- State ----------------
char     bleText[64] = "SEND TEXT FROM THE APP";
char     inBuf[64];
uint8_t  inLen = 0;
uint32_t lastRx = 0;
uint8_t  bleR = 0, bleG = 120, bleB = 255;   // default text color

int16_t  scrollX = VIS_W;
uint32_t lastScroll = 0;
int8_t   trace[VIS_W];
uint8_t  beatIdx = 0;
uint32_t lastTrace = 0;
float    earPulse = 0;
uint8_t  spark[VIS_W * VIS_H];

const int8_t BEAT[] = { 3,3,3,3,3,3,2,3,4,0,4,3,3,2,2,3,3,3,3,3,3,3,3,3 };
const uint8_t BEAT_LEN = sizeof(BEAT);

// ---------------- Helpers ----------------
uint32_t hsv(uint16_t h, uint8_t s = 255, uint8_t v = 255) { return NP::gamma32(NP::ColorHSV(h, s, v)); }
uint16_t to565(uint32_t c) { return matrix.Color((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); }
void earSet(uint8_t ring, uint8_t i, uint32_t c) { ears.setPixelColor(ring * RING_LEN + (i % RING_LEN), c); }

void clearAll() { matrix.fillScreen(0); ears.clear(); }

void setBrightnessAll(uint8_t b) {
  brightness = b > MAX_BRIGHT ? MAX_BRIGHT : b;
  matrix.setBrightness(brightness);
  ears.setBrightness(brightness);
  Serial.print(F("Brightness ")); Serial.println(brightness);
}

void setMode(int8_t m) {
  mode = (m + NUM_MODES) % NUM_MODES;
  modeStart = millis();
  lastPhase = -1;
  scrollX = VIS_W;
  earPulse = 0;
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

void earWalk(uint32_t t) {
  ears.clear();
  if (t < 600) {                                          // mark pixel 0 of each ring
    if ((t / 150) % 2 == 0) { earSet(0, 0, NP::Color(255, 0, 0)); earSet(1, 0, NP::Color(255, 0, 0)); }
    return;
  }
  uint8_t step = ((t - 600) / 80) % (NUM_EAR + 5);
  if (step < NUM_EAR) ears.setPixelColor(step, NP::Color(255, 255, 255));
}

void colorFills(uint32_t t) {
  int8_t phase = (t / 1500) % 5;
  const uint32_t cols[5] = { NP::Color(255, 0, 0), NP::Color(0, 255, 0), NP::Color(0, 0, 255),
                             NP::Color(255, 255, 255), 0 };
  const char* const labels[5] = { "Red", "Green", "Blue", "White", "Off" };
  matrix.fill(cols[phase]);
  ears.fill(cols[phase]);
  if (phase != lastPhase) {
    lastPhase = phase;
    Serial.print(F("  Fill ")); Serial.print(labels[phase]);
    Serial.println(F(" - read current (x3 = draw at brightness 60; must stay under 2.4 A)"));
  }
}

// ---------------- Animations ----------------
void rainbow(uint32_t now) {
  uint16_t off = now * 25;
  for (uint8_t y = 0; y < VIS_H; y++)
    for (uint8_t x = 0; x < VIS_W; x++)
      matrix.drawPixel(x, y, to565(hsv(off + x * 3000 + y * 1500)));
  for (uint8_t i = 0; i < RING_LEN; i++) {
    uint32_t c = hsv(off + i * (65536 / RING_LEN));
    earSet(0, i, c);
    earSet(1, RING_LEN - 1 - i, c);                       // mirrored spin
  }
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
  uint8_t b = 20 + (uint16_t)NP::sine8((uint8_t)(t / 10)) * 200 / 255;
  ears.fill(hsv(0, 255, b));
}

void heartbeat(uint32_t now) {
  if (now - lastTrace >= 70) {
    lastTrace = now;
    for (uint8_t x = 0; x < VIS_W - 1; x++) trace[x] = trace[x + 1];
    trace[VIS_W - 1] = BEAT[beatIdx];
    if (BEAT[beatIdx] == 0) earPulse = 255;                // R-wave peak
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
  earPulse *= 0.9f;
  ears.fill(hsv(0, 255, 10 + (uint8_t)(earPulse * 245 / 255)));
}

void sparkle(uint32_t t) {
  for (uint8_t i = 0; i < VIS_W * VIS_H; i++) spark[i] = ((uint16_t)spark[i] * 215) >> 8;
  for (uint8_t k = 0; k < 2; k++) spark[random(VIS_W * VIS_H)] = 255;
  for (uint8_t y = 0; y < VIS_H; y++)
    for (uint8_t x = 0; x < VIS_W; x++) {
      uint8_t v = spark[y * VIS_W + x];
      matrix.drawPixel(x, y, v ? to565(hsv(32000, 120, v)) : 0);
    }
  ears.clear();
  uint8_t head = (t / 40) % RING_LEN;
  for (uint8_t k = 0; k < 7; k++) {
    uint8_t v = 255 - k * 36;
    earSet(0, (head + RING_LEN - k) % RING_LEN, hsv(43000, 200, v));
    earSet(1, (RING_LEN * 2 - head + k) % RING_LEN, hsv(43000, 200, v));
  }
}

void bleMode(uint32_t now) {
  scrollText(bleText, matrix.Color(bleR, bleG, bleB), now);
  ears.fill(NP::Color(bleR, bleG, bleB));
}

// ---------------- BLE input ----------------
bool checksumOK(const uint8_t* d, int len) {
  uint8_t sum = 0;
  for (int i = 0; i < len - 1; i++) sum += d[i];
  return (uint8_t)~sum == d[len - 1];
}

void bleSend(const char* s) { if (bleOK && BLE.connected()) txChar.writeValue((const uint8_t*)s, strlen(s)); }

void finishText() {
  inBuf[inLen] = 0;
  for (uint8_t i = 0; i < inLen; i++) inBuf[i] = toupper(inBuf[i]);
  if (inLen) {
    strncpy(bleText, inBuf, sizeof(bleText) - 1);
    bleText[sizeof(bleText) - 1] = 0;
    Serial.print(F("BLE text: ")); Serial.println(bleText);
    autoCycle = false;
    setMode(M_BLE);
    bleSend("OK\n");
  }
  inLen = 0;
}

void controlPacket(const uint8_t* d, int len) {
  if (len >= 6 && d[1] == 'C' && checksumOK(d, 6)) {
    bleR = d[2]; bleG = d[3]; bleB = d[4];
    Serial.print(F("BLE color ")); Serial.print(bleR); Serial.print(' ');
    Serial.print(bleG); Serial.print(' '); Serial.println(bleB);
  } else if (len >= 5 && d[1] == 'B' && checksumOK(d, 5) && d[3] == '1') {   // press only
    switch (d[2]) {
      case '5': setMode(mode + 1); break;                                 // Up
      case '6': setMode(mode - 1); break;                                 // Down
      case '1': autoCycle = false; setMode(M_BLE); break;
      case '2': autoCycle = !autoCycle; Serial.println(autoCycle ? F("Auto-cycle ON") : F("Auto-cycle PAUSED")); break;
      case '3': setBrightnessAll(brightness + 10); break;
      case '4': setBrightnessAll(brightness > 10 ? brightness - 10 : 5); break;
    }
  }
}

void handleBLE() {
  if (!bleOK) return;
  BLE.poll();
  if (rxChar.written()) {
    int len = rxChar.valueLength();
    const uint8_t* d = rxChar.value();
    if (len >= 2 && d[0] == '!') { controlPacket(d, len); return; }
    for (int i = 0; i < len; i++) {
      char ch = d[i];
      if (ch == '\n' || ch == '\r') finishText();
      else if (inLen < sizeof(inBuf) - 1) inBuf[inLen++] = ch;
    }
    lastRx = millis();
  }
  if (inLen && millis() - lastRx > 300) finishText();     // app sent no line ending
}

void onConnect(BLEDevice c)    { Serial.print(F("BLE connected: ")); Serial.println(c.address()); }
void onDisconnect(BLEDevice c) { Serial.println(F("BLE disconnected, advertising again")); }

// ---------------- Serial input ----------------
void handleSerial() {
  if (!Serial.available()) return;
  char c = Serial.read();
  if (c == 'n') setMode(mode + 1);
  else if (c == 'b') setMode(mode - 1);
  else if (c == 'p') { autoCycle = !autoCycle; Serial.println(autoCycle ? F("Auto-cycle ON") : F("Auto-cycle PAUSED")); }
  else if (c >= '0' && c <= '9') setMode(c - '0');
}

// ---------------- Main ----------------
void setup() {
  Serial.begin(115200);                  // no while(!Serial): must run on battery too
  matrix.begin();
  matrix.setTextWrap(false);
  matrix.setFont(&TomThumb);
  ears.begin();
  setBrightnessAll(brightness);
  clearAll();
  matrix.show(); ears.show();

  if (BLE.begin()) {
    BLE.setLocalName("Thomas");
    BLE.setAdvertisedService(uartService);
    uartService.addCharacteristic(rxChar);
    uartService.addCharacteristic(txChar);
    BLE.addService(uartService);
    BLE.setEventHandler(BLEConnected, onConnect);
    BLE.setEventHandler(BLEDisconnected, onDisconnect);
    BLE.advertise();
    bleOK = true;
    Serial.println(F("BLE advertising as \"Thomas\""));
  } else {
    Serial.println(F("BLE failed to start - LED tests still run"));
  }

  randomSeed(analogRead(A1));
  Serial.println(F("Thomas test: 'n' next, 'b' back, 'p' pause, '0'-'9' jump"));
  setMode(0);
}

void loop() {
  handleBLE();
  handleSerial();
  uint32_t now = millis();
  if (autoCycle && now - modeStart >= MODE_MS[mode]) setMode(mode + 1);
  if (now - lastFrame < FRAME_MS) return;
  lastFrame = now;
  uint32_t t = now - modeStart;

  switch (mode) {
    case M_WALK:    visorWalk(t);   break;
    case M_LAYOUT:  layoutCheck(t); break;
    case M_EARS:    earWalk(t);     break;
    case M_FILLS:   colorFills(t);  break;
    case M_SCROLL:  scrollText("DAFT PUNK", matrix.Color(255, 255, 255), now);
                    ears.fill(NP::Color(0, 60, 255)); break;
    case M_RAINBOW: rainbow(now);   break;
    case M_SCAN:    scanner(t);     break;
    case M_HEART:   heartbeat(now); break;
    case M_SPARKLE: sparkle(t);     break;
    case M_BLE:     bleMode(now);   break;
  }
  matrix.show();
  ears.show();
}
