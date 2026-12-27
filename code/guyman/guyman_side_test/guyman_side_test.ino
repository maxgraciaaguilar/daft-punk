/*
  guyman_side_test.ino  -  Guy-Man BOTH side panels, separate data pins
  Board: Classic Nano (ATmega328P). Library: Adafruit NeoPixel.

  Each side: 7 bars x 4 LEDs = 28 WS2812B, snake wiring, starting at the TOP bar.
    Bar 0 (top)    : px 0  1  2  3   ->
    Bar 1          : px 7  6  5  4   <-
    ...
    Bar 6 (bottom) : px 24 25 26 27  ->   (bass bar)

  Wiring:
    LEFT  side: D6 -> 330 ohm -> DIN
    RIGHT side: D5 -> 330 ohm -> DIN
    Both sides 5V/GND -> same 5V/GND junction (1000 uF across it), shared GND with Nano.
    3.3V -> MAX9814 VDD + AREF, MAX9814 OUT -> A0
    Encoder button -> D7 (other leg GND)

  Controls:
    Encoder button (D7) = next mode
    Serial 115200: 'n' next, 'p' pause/resume auto-cycle, '0'-'9' jump to mode

  Modes:
    0 Pixel walk      left chain, then right chain (finds dead LEDs / breaks)
    1 Snake check     fills bar by bar; every bar must fill from the SAME side
    2 Color fills     R, G, B, W, off  (read bench current; x3 = draw at brightness 60)
    3 Rainbow bars
    4 Fake EQ pulse   120 BPM beat, bass at bottom, peak-hold dots (no mic needed)
    5 Scanner         gold bar sweeping top <-> bottom
    6 Rain            drops fall down the 4 columns
    7 Breathe         gold breathing glow
    8 Mic VU          loudness fills the panels bottom -> top (prints mic level)
    9 Mic beat pulse  bars flash + change color on detected beats
*/

#include <Adafruit_NeoPixel.h>
typedef Adafruit_NeoPixel NP;

// ---------------- Pins ----------------
const uint8_t LEFT_PIN  = 6;
const uint8_t RIGHT_PIN = 5;
const uint8_t MIC_PIN   = A0;
const uint8_t BTN_PIN   = 7;

// ---------------- Layout ----------------
const uint8_t NUM_BARS = 7;                 // bar 0 = top
const uint8_t BAR_LEN  = 4;
const uint8_t NUM_LEDS = NUM_BARS * BAR_LEN; // per side
const bool FIRST_BAR_REVERSED_L = false;    // true if left pixel 0 sits at the far end of its top bar
const bool FIRST_BAR_REVERSED_R = false;    // same for the right side
const bool MIRROR_RIGHT    = true;          // right panel draws as a mirror image of the left
const bool FILL_FROM_START = true;          // which end the bars grow from

// ---------------- Settings ----------------
const uint8_t  BRIGHTNESS = 20;             // bench test; final cap ~60
const bool     USE_AREF   = true;           // false if MAX9814 runs on 5V without AREF
const uint16_t FRAME_MS   = 20;             // ~50 fps
const uint16_t GOLD_HUE   = 7000;
const int      MIC_NOISE  = 12;             // raise if LEDs react to silence
const float    MIC_MIN_RANGE = 80;          // raise so quiet sounds don't fill the bars

NP leftSide (NUM_LEDS, LEFT_PIN,  NEO_GRB + NEO_KHZ800);
NP rightSide(NUM_LEDS, RIGHT_PIN, NEO_GRB + NEO_KHZ800);

// ---------------- Modes ----------------
enum { M_WALK, M_SNAKE, M_FILLS, M_RAINBOW, M_EQ, M_SCAN, M_RAIN, M_BREATHE, M_MIC_VU, M_MIC_PULSE, NUM_MODES };
const char* const MODE_NAMES[NUM_MODES] = {
  "Pixel walk", "Snake check", "Color fills", "Rainbow bars", "Fake EQ pulse",
  "Scanner", "Rain", "Breathe", "Mic VU", "Mic beat pulse"
};
const uint16_t MODE_MS[NUM_MODES] = { 9000, 4000, 7500, 8000, 10000, 8000, 8000, 6000, 12000, 12000 };

uint8_t  mode = 0;
bool     autoCycle = true;
uint32_t modeStart = 0, lastFrame = 0;

// ---------------- Animation state ----------------
float    lvl[NUM_BARS];
uint8_t  pk[NUM_BARS];
uint32_t pkTime[NUM_BARS];
float    noiseT[NUM_BARS];
uint32_t lastNoise = 0;
uint8_t  buf[NUM_BARS][BAR_LEN];
int8_t   drop[BAR_LEN];
uint32_t lastDrop = 0;
float    vu = 0, micPeak = MIC_MIN_RANGE, micAvg = 0, pulse = 0;
uint16_t micRaw = 0, hueShift = 0;
uint32_t lastBeat = 0, lastPrint = 0;
int8_t   lastPhase = -1;

// ---------------- Helpers ----------------
// row 0 = top, col measured from the start side of the top bar
uint8_t idx(uint8_t row, uint8_t col, bool firstRev) {
  bool rev = ((row & 1) != 0) ^ firstRev;
  return row * BAR_LEN + (rev ? (BAR_LEN - 1 - col) : col);
}
// draws the same (row, col) on both sides
void setRC(uint8_t row, uint8_t col, uint32_t c) {
  leftSide.setPixelColor(idx(row, col, FIRST_BAR_REVERSED_L), c);
  uint8_t rc = MIRROR_RIGHT ? (BAR_LEN - 1 - col) : col;
  rightSide.setPixelColor(idx(row, rc, FIRST_BAR_REVERSED_R), c);
}
void clearAll()          { leftSide.clear(); rightSide.clear(); }
void fillAll(uint32_t c) { leftSide.fill(c); rightSide.fill(c); }
void showAll()           { leftSide.show(); rightSide.show(); }

uint8_t fillCol(uint8_t i) { return FILL_FROM_START ? i : (BAR_LEN - 1 - i); }

uint32_t barColor(uint8_t row, uint8_t v = 255) {
  return NP::gamma32(NP::ColorHSV((uint32_t)row * 65536UL / NUM_BARS, 255, v));
}
uint32_t gold(uint8_t v) { return NP::gamma32(NP::ColorHSV(GOLD_HUE, 230, v)); }

void drawBar(uint8_t row, uint8_t level, uint32_t c) {
  for (uint8_t i = 0; i < BAR_LEN; i++) setRC(row, fillCol(i), i < level ? c : 0);
}

void setMode(uint8_t m) {
  mode = m % NUM_MODES;
  modeStart = millis();
  lastPhase = -1;
  clearAll();
  for (uint8_t r = 0; r < NUM_BARS; r++) { lvl[r] = 0; pk[r] = 0; pkTime[r] = 0; noiseT[r] = 0; }
  for (uint8_t c = 0; c < BAR_LEN; c++) drop[c] = -1;
  memset(buf, 0, sizeof(buf));
  vu = 0; pulse = 0;
  Serial.print(F("Mode ")); Serial.print(mode); Serial.print(F(": ")); Serial.println(MODE_NAMES[mode]);
}

// ---------------- Mic ----------------
uint16_t micP2P() {                         // ~5 ms burst of samples
  uint16_t lo = 1023, hi = 0;
  for (uint8_t i = 0; i < 48; i++) {
    uint16_t s = analogRead(MIC_PIN);
    if (s < lo) lo = s;
    if (s > hi) hi = s;
  }
  return hi - lo;
}

float micLevel(uint32_t now) {              // 0..1, auto-ranging
  micRaw = micP2P();
  micPeak *= 0.995f;
  if (micRaw > micPeak) micPeak = micRaw;
  if (micPeak < MIC_MIN_RANGE) micPeak = MIC_MIN_RANGE;
  float l = (float)((int)micRaw - MIC_NOISE) / (micPeak - MIC_NOISE);
  if (l < 0) l = 0;
  if (l > 1) l = 1;
  if (now - lastPrint > 250) {
    lastPrint = now;
    Serial.print(F("mic p2p ")); Serial.print(micRaw);
    Serial.print(F("  range ")); Serial.println((int)micPeak);
  }
  return l;
}

// ---------------- Tests ----------------
void pixelWalk(uint32_t t) {                // left chain 0-27, then right chain 0-27
  uint8_t step = (t / 150) % (2 * NUM_LEDS + 4);
  clearAll();
  uint32_t w = NP::Color(255, 255, 255);
  if (step < NUM_LEDS)          leftSide.setPixelColor(step, w);
  else if (step < 2 * NUM_LEDS) rightSide.setPixelColor(step - NUM_LEDS, w);
  int8_t side = step < NUM_LEDS ? 0 : (step < 2 * NUM_LEDS ? 1 : 2);
  if (side != lastPhase) {
    lastPhase = side;
    if (side == 0) Serial.println(F("  Walk: LEFT (D6)"));
    if (side == 1) Serial.println(F("  Walk: RIGHT (D5)"));
  }
}

void snakeCheck(uint32_t t) {
  uint8_t step = (t / 120) % (NUM_LEDS + 6);
  clearAll();
  for (uint8_t k = 0; k < step && k < NUM_LEDS; k++) setRC(k / BAR_LEN, k % BAR_LEN, barColor(k / BAR_LEN));
}

void colorFills(uint32_t t) {
  int8_t phase = (t / 1500) % 5;
  const uint32_t cols[5] = { NP::Color(255, 0, 0), NP::Color(0, 255, 0), NP::Color(0, 0, 255),
                             NP::Color(255, 255, 255), 0 };
  const char* const labels[5] = { "Red", "Green", "Blue", "White", "Off" };
  fillAll(cols[phase]);
  if (phase != lastPhase) {
    lastPhase = phase;
    Serial.print(F("  Fill ")); Serial.print(labels[phase]);
    Serial.println(F(" - read current (x3 = draw at brightness 60)"));
  }
}

// ---------------- Animations ----------------
void rainbowBars(uint32_t now) {
  uint16_t off = now * 20;
  for (uint8_t r = 0; r < NUM_BARS; r++) {
    uint32_t c = NP::gamma32(NP::ColorHSV(off + (uint32_t)r * 65536UL / NUM_BARS, 255, 255));
    drawBar(r, BAR_LEN, c);
  }
}

void fakeEQ(uint32_t now) {
  if (now - lastNoise > 80) {
    lastNoise = now;
    for (uint8_t r = 0; r < NUM_BARS; r++) noiseT[r] = random(0, 100) / 100.0f;
  }
  float beat = 1.0f - (float)(now % 500) / 500.0f;   // 120 BPM
  beat = beat * beat * beat;
  for (uint8_t r = 0; r < NUM_BARS; r++) {
    float w = 0.35f + 0.65f * r / (NUM_BARS - 1);       // bottom bar = most bass
    float target = w * beat * 4.5f + noiseT[r] * (1.0f + (1.0f - w) * 2.0f);
    if (target > BAR_LEN) target = BAR_LEN;
    if (target > lvl[r]) lvl[r] = target; else lvl[r] -= 0.12f;
    if (lvl[r] < 0) lvl[r] = 0;
    uint8_t n = (uint8_t)(lvl[r] + 0.5f);
    if (n >= pk[r]) { pk[r] = n; pkTime[r] = now; }
    else if (now - pkTime[r] > 300 && pk[r] > 0) { pk[r]--; pkTime[r] = now; }
    drawBar(r, n, barColor(r));
    if (pk[r] > n) setRC(r, fillCol(pk[r] - 1), NP::Color(90, 90, 90));
  }
}

void scanner(uint32_t t) {
  const uint16_t period = 1400;
  float ph = (float)(t % period) / period;
  float p = (ph < 0.5f ? ph * 2 : (1 - ph) * 2) * (NUM_BARS - 1);
  for (uint8_t r = 0; r < NUM_BARS; r++) {
    int v = 255 - (int)(fabs(r - p) * 120);
    if (v < 0) v = 0;
    drawBar(r, BAR_LEN, v ? gold(v) : 0);
  }
}

void rain(uint32_t now) {
  for (uint8_t r = 0; r < NUM_BARS; r++)
    for (uint8_t c = 0; c < BAR_LEN; c++) buf[r][c] = ((uint16_t)buf[r][c] * 180) >> 8;
  if (now - lastDrop > 90) {
    lastDrop = now;
    for (uint8_t c = 0; c < BAR_LEN; c++) {
      if (drop[c] >= 0) { if (++drop[c] >= NUM_BARS) drop[c] = -1; }
      else if (random(100) < 25) drop[c] = 0;
    }
  }
  for (uint8_t c = 0; c < BAR_LEN; c++) if (drop[c] >= 0) buf[drop[c]][c] = 255;
  for (uint8_t r = 0; r < NUM_BARS; r++)
    for (uint8_t c = 0; c < BAR_LEN; c++) setRC(r, c, buf[r][c] ? barColor(r, buf[r][c]) : 0);
}

void breathe(uint32_t t) {
  uint8_t v = 15 + (uint16_t)NP::sine8((uint8_t)(t / 12)) * 240 / 255;
  fillAll(gold(v));
}

// ---------------- Mic modes ----------------
void micVU(uint32_t now) {
  float l = micLevel(now);
  if (l > vu) vu = l; else vu -= 0.03f;
  if (vu < 0) vu = 0;
  uint8_t n = (uint8_t)(vu * NUM_LEDS + 0.5f);
  clearAll();
  for (uint8_t k = 0; k < n; k++) {
    uint8_t row = NUM_BARS - 1 - k / BAR_LEN;            // bottom -> top
    setRC(row, fillCol(k % BAR_LEN), barColor(row));
  }
}

void micPulse(uint32_t now) {
  micLevel(now);
  micAvg = micAvg * 0.95f + micRaw * 0.05f;
  if (micRaw > micAvg * 1.5f && micRaw > MIC_NOISE + 25 && now - lastBeat > 150) {
    lastBeat = now;
    pulse = 255;
    hueShift += 9000;
  }
  pulse *= 0.88f;
  uint8_t n = 1 + (uint8_t)(pulse * 3 / 255);
  uint8_t v = 12 + (uint8_t)(pulse * 243 / 255);
  for (uint8_t r = 0; r < NUM_BARS; r++) {
    uint32_t c = NP::gamma32(NP::ColorHSV(hueShift + (uint32_t)r * 3000, 255, v));
    drawBar(r, n, c);
  }
}

// ---------------- Input ----------------
void handleInput() {
  static bool lastBtn = HIGH;
  static uint32_t lastChange = 0;
  bool b = digitalRead(BTN_PIN);
  if (b != lastBtn && millis() - lastChange > 30) {
    lastChange = millis();
    lastBtn = b;
    if (b == LOW) setMode(mode + 1);
  }
  if (Serial.available()) {
    char c = Serial.read();
    if (c == 'n') setMode(mode + 1);
    else if (c == 'p') { autoCycle = !autoCycle; Serial.println(autoCycle ? F("Auto-cycle ON") : F("Auto-cycle PAUSED")); }
    else if (c >= '0' && c <= '9') setMode(c - '0');
  }
}

// ---------------- Main ----------------
void setup() {
  if (USE_AREF) analogReference(EXTERNAL);  // MUST come before any analogRead()
  pinMode(BTN_PIN, INPUT_PULLUP);
  Serial.begin(115200);
  leftSide.begin();  leftSide.setBrightness(BRIGHTNESS);
  rightSide.begin(); rightSide.setBrightness(BRIGHTNESS);
  showAll();
  randomSeed(analogRead(A1));
  Serial.println(F("Guy-Man test (L=D6, R=D5): 'n' next, 'p' pause, '0'-'9' jump"));
  setMode(0);
}

void loop() {
  handleInput();
  uint32_t now = millis();
  if (autoCycle && now - modeStart >= MODE_MS[mode]) setMode(mode + 1);
  if (now - lastFrame < FRAME_MS) return;
  lastFrame = now;
  uint32_t t = now - modeStart;

  switch (mode) {
    case M_WALK:      pixelWalk(t);     break;
    case M_SNAKE:     snakeCheck(t);    break;
    case M_FILLS:     colorFills(t);    break;
    case M_RAINBOW:   rainbowBars(now); break;
    case M_EQ:        fakeEQ(now);      break;
    case M_SCAN:      scanner(t);       break;
    case M_RAIN:      rain(now);        break;
    case M_BREATHE:   breathe(t);       break;
    case M_MIC_VU:    micVU(now);       break;
    case M_MIC_PULSE: micPulse(now);    break;
  }
  showAll();
}
