/*
  guyman_visor_v2.ino  -  Guy-Man visor, v2
  Board: Classic Nano (ATmega328P). Library: Adafruit NeoPixel.

  Each side: 7 bars x 4 LEDs = 28 WS2812B, snake wiring, starting at the TOP bar.
    Bar 0 (top)    : px 0  1  2  3   ->
    Bar 1          : px 7  6  5  4   <-
    ...
    Bar 6 (bottom) : px 24 25 26 27  ->

  Wiring (same as guyman_side_test.ino):
    LEFT  side: D6 -> 330 ohm -> DIN
    RIGHT side: D5 -> 330 ohm -> DIN
    Both sides 5V/GND -> same 5V/GND junction (1000 uF across it), shared GND with Nano.
    Button -> D7 (other leg GND)
    3.3V -> MAX9814 VDD + AREF, MAX9814 OUT -> A0

  Controls:
    Button (D7) = next mode
    Serial 115200: 'n' next, '0'-'9' jump to mode, 'd' print the 7 FFT bands
  The last mode is saved to EEPROM (3 s after the last change) and restored at boot.

  Modes:
    0 Rainbow bars  Every bar a solid color; the rainbow scrolls through the bars.
    1 Scanner       A gold band sweeps top <-> bottom, fading into the neighbouring bars.
    2 Breathe       The whole visor slowly pulses gold (~3 s), never fully off.
    3 Tetris        Self-playing Tetris on both panels as one 8 x 7 matrix. Random pieces
                    (7-bag), a slightly random AI, and random garbage rows at the start, so
                    every game differs. Full lines flash (rainbow for 3+ lines) and wipe
                    from the center out; on game over the board fills with gray and fades,
                    then a new game starts.
    4 Band glow     Sound EQ: each bar is one FFT band (bottom bar = bass, top bar = treble).
                    Fully lit; the louder its band, the brighter the bar. Bars never go
                    below a dim glow (EQ_MIN_GLOW). Rainbow colors drift slowly like mode 0.
    5 Volume meter  Overall loudness fills the bars from the bottom up (the top lit bar
                    fades in smoothly). Unlit bars keep the same dim glow as Band glow;
                    same slow rainbow colors.
    6 EQ bars       Classic EQ meter: each panel is one bar, the full 4 pixels wide (the same
                    on both sides), driven by the loudest band. EQB_BAR_W / EQB_BAND_* split it
                    into narrower bars. Bars grow from the bottom: green, then yellow, red at
                    the top. Unlit pixels keep a dim green/yellow/red glow, and a peak dot
                    hangs above each bar for a moment before falling.

  One-matrix mapping (Tetris and future 2D modes), as seen from the front:
        x: 0 1 2 3 | 4 5 6 7       y: 0 = top bar, 6 = bottom bar
           LEFT    | RIGHT
    If pieces look scrambled inside each panel, flip LEFT_COL0_INNER.
    If the whole picture is mirrored left/right, flip SWAP_SIDES.

  Audio / FFT:
    The ADC free-runs on an interrupt at ~9.6 kHz and fills a 128-sample buffer (~13 ms)
    in the background. readBands() runs a 128-point fixed-point FFT on it (75 Hz per bin)
    and splits the spectrum into 7 bands, roughly log-spaced like an MSGEQ7:
      band:   0        1        2        3        4          5          6
      Hz:     75-190   190-340  340-560  560-940  940-1.5k   1.5k-2.6k  2.6k-4.8k
    bandAmp[i] = strongest bin in band i (raw FFT magnitude, ~0 in silence, ~1000+ loud).
    Capture is paused while the LEDs update (show() blocks interrupts), so samples stay evenly spaced.
*/

#include <Adafruit_NeoPixel.h>
#include <EEPROM.h>
typedef Adafruit_NeoPixel NP;

// ---------------- Pins ----------------
const uint8_t LEFT_PIN  = 6;
const uint8_t RIGHT_PIN = 5;
const uint8_t BTN_PIN   = 7;
// Mic is fixed on A0 (ADC channel 0, set in startADC()).

// ---------------- Layout ----------------
const uint8_t NUM_BARS = 7;                 // bar 0 = top
const uint8_t BAR_LEN  = 4;
const uint8_t NUM_LEDS = NUM_BARS * BAR_LEN; // per side
const bool FIRST_BAR_REVERSED_L = false;    // true if left pixel 0 sits at the far end of its top bar
const bool FIRST_BAR_REVERSED_R = false;    // same for the right side
const bool MIRROR_RIGHT = true;             // right panel draws as a mirror image of the left
const bool LEFT_COL0_INNER = false;          // left panel's column 0 is next to the center gap
const bool SWAP_SIDES = true;              // true if the D5 chain is on the viewer's left
const uint8_t GW = 2 * BAR_LEN;             // one-matrix width  (8)
const uint8_t GH = NUM_BARS;                // one-matrix height (7)

// ---------------- Settings ----------------
const uint8_t  BRIGHTNESS = 150;             // bench value; final cap ~60
const uint16_t FRAME_MS   = 20;             // ~50 fps
const uint16_t GOLD_HUE   = 7000;
const bool     USE_AREF   = true;           // false if MAX9814 runs on 5V without AREF

NP leftSide (NUM_LEDS, LEFT_PIN,  NEO_GRB + NEO_KHZ800);
NP rightSide(NUM_LEDS, RIGHT_PIN, NEO_GRB + NEO_KHZ800);

// ---------------- Modes ----------------
enum { M_RAINBOW, M_SCAN, M_BREATHE, M_TETRIS, M_BAND_GLOW, M_VOLUME, M_EQ_BARS, NUM_MODES };
const char* const MODE_NAMES[NUM_MODES] = { "Rainbow bars", "Scanner", "Breathe", "Tetris", "Band glow", "Volume meter", "EQ bars" };

uint8_t  mode = 0;
uint32_t modeStart = 0, lastFrame = 0, saveTime = 0;
bool     saveDirty = false;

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
// distance from the center gap: 0 = innermost column, BAR_LEN-1 = outer edge
uint8_t centerDist(uint8_t x) { return x < BAR_LEN ? BAR_LEN - 1 - x : x - BAR_LEN; }
// one big matrix across both panels: x 0..GW-1 left to right, y 0 = top
void setXY(uint8_t x, uint8_t y, uint32_t c) {
  uint8_t col = LEFT_COL0_INNER ? centerDist(x) : BAR_LEN - 1 - centerDist(x);   // left-panel column
  if ((x < BAR_LEN) != SWAP_SIDES) leftSide.setPixelColor(idx(y, col, FIRST_BAR_REVERSED_L), c);
  else rightSide.setPixelColor(idx(y, MIRROR_RIGHT ? BAR_LEN - 1 - col : col, FIRST_BAR_REVERSED_R), c);
}
void clearAll()          { leftSide.clear(); rightSide.clear(); }
void fillAll(uint32_t c) { leftSide.fill(c); rightSide.fill(c); }
void showAll()           { leftSide.show(); rightSide.show(); }

uint32_t hsv(uint16_t h, uint8_t s, uint8_t v) { return NP::gamma32(NP::ColorHSV(h, s, v)); }
uint32_t gold(uint8_t v) { return NP::gamma32(NP::ColorHSV(GOLD_HUE, 230, v)); }

void drawBar(uint8_t row, uint8_t level, uint32_t c) {
  for (uint8_t i = 0; i < BAR_LEN; i++) setRC(row, i, i < level ? c : 0);
}

void tetNewGame(uint32_t now);
void bandGlowReset();
void volumeReset();
void eqBarsReset();

void setMode(uint8_t m) {
  mode = m % NUM_MODES;
  modeStart = millis();
  clearAll();
  saveDirty = true;
  saveTime = millis();
  if (mode == M_TETRIS) tetNewGame(millis());
  if (mode == M_BAND_GLOW) bandGlowReset();
  if (mode == M_VOLUME) volumeReset();
  if (mode == M_EQ_BARS) eqBarsReset();
  Serial.print(F("Mode ")); Serial.print(mode); Serial.print(F(": ")); Serial.println(MODE_NAMES[mode]);
}

// ---------------- EEPROM ----------------
const uint8_t EE_MAGIC = 0xA2;              // v2 layout; different from v1 so old saves are ignored
void loadMode() {
  if (EEPROM.read(0) == EE_MAGIC) mode = EEPROM.read(1) % NUM_MODES;
}
void saveIfDirty(uint32_t now) {            // waits so repeated presses don't wear EEPROM
  if (!saveDirty || now - saveTime < 3000) return;
  saveDirty = false;
  EEPROM.update(0, EE_MAGIC);
  EEPROM.update(1, mode);
}

// ---------------- Audio: capture ----------------
const uint8_t FFT_N    = 128;               // samples per FFT; bin width = 9615 / 128 ~ 75 Hz
const uint8_t NUM_BANDS = 7;
const uint8_t BAND_LO[NUM_BANDS] = { 1, 3, 5,  8, 13, 21, 35 };   // first FFT bin of each band
const uint8_t BAND_HI[NUM_BANDS] = { 2, 4, 7, 12, 20, 34, 63 };   // last FFT bin (inclusive)

volatile uint16_t samp[FFT_N];
volatile uint8_t  sIdx = 0;
volatile bool     sReady = true;            // true = buffer full / capture stopped
int16_t  re[FFT_N], im[FFT_N];
int16_t  sinT[FFT_N * 3 / 4];               // Q15 sine; cos(k) = sinT[k + FFT_N/4]
uint8_t  hann[FFT_N];                       // window, 0..255
uint16_t bandAmp[NUM_BANDS];                // result of readBands()
uint16_t micP2P = 0;                        // loudness: peak-to-peak ADC counts of the last buffer
float    micFloor = 1023;                   // learned background noise level (p2p); starts high, drops fast
const float FLOOR_RISE = 0.005f;            // how fast the floor creeps up to steady noise (~4 s)
bool     micDebug = false;

ISR(ADC_vect) {
  uint16_t v = ADC;
  if (sReady) return;
  samp[sIdx] = v;
  if (++sIdx >= FFT_N) sReady = true;
}
void startADC() {
  ADMUX  = USE_AREF ? 0 : _BV(REFS0);       // channel A0; REFS=00 -> AREF pin
  ADCSRB = 0;                               // free-running
  DIDR0 |= _BV(ADC0D);
  ADCSRA = _BV(ADEN) | _BV(ADATE) | _BV(ADIE) | _BV(ADSC) | 7;   // clk/128 -> 9615 Hz
}
void startCapture() { sIdx = 0; sReady = false; }
bool captureDone()  { return sReady; }

void initFFT() {
  for (uint8_t i = 0; i < FFT_N * 3 / 4; i++) sinT[i] = (int16_t)(32767.0 * sin(2 * PI * i / FFT_N));
  for (uint8_t i = 0; i < FFT_N; i++) hann[i] = (uint8_t)(255.0 * 0.5 * (1 - cos(2 * PI * i / (FFT_N - 1))));
}

// ---------------- Audio: FFT ----------------
// In-place radix-2 FFT on re[]/im[]. Each stage halves the values so int16 never overflows.
void fft() {
  for (uint8_t i = 1, j = 0; i < FFT_N; i++) {               // bit-reverse reorder
    uint8_t bit = FFT_N >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) { int16_t t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
  }
  for (uint16_t len = 2; len <= FFT_N; len <<= 1) {
    uint8_t half = len >> 1, step = FFT_N / len;
    for (uint8_t i = 0; i < FFT_N; i += len) {
      for (uint8_t k = 0; k < half; k++) {
        int16_t wr = sinT[k * step + FFT_N / 4];
        int16_t wi = -sinT[k * step];
        uint8_t a = i + k, b = a + half;
        int16_t tr = ((int32_t)re[b] * wr - (int32_t)im[b] * wi) >> 15;
        int16_t ti = ((int32_t)re[b] * wi + (int32_t)im[b] * wr) >> 15;
        re[b] = ((int32_t)re[a] - tr) >> 1;  im[b] = ((int32_t)im[a] - ti) >> 1;
        re[a] = ((int32_t)re[a] + tr) >> 1;  im[a] = ((int32_t)im[a] + ti) >> 1;
      }
    }
  }
}
uint16_t binMag(uint8_t k) {                // |re + j im| ~ max + min/2
  uint16_t a = abs(re[k]), b = abs(im[k]);
  return a > b ? a + (b >> 1) : b + (a >> 1);
}

// Turns the captured samples into 7 band amplitudes (bandAmp[]). Call when captureDone().
void readBands() {
  uint32_t sum = 0;
  uint16_t lo = 1023, hi = 0;
  for (uint8_t i = 0; i < FFT_N; i++) {
    uint16_t v = samp[i];
    sum += v;
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
  micP2P = hi - lo;
  // Adaptive noise floor: drops quickly to quiet moments, creeps up slowly. Steady room noise
  // (and the MAX9814's AGC turning its gain up in silence) becomes the new "zero";
  // music keeps dipping and spiking, so it stays above the floor.
  micFloor += (micP2P - micFloor) * (micP2P < micFloor ? 0.2f : FLOOR_RISE);
  int16_t mean = sum / FFT_N;                                  // remove the mic's DC bias
  for (uint8_t i = 0; i < FFT_N; i++) {
    re[i] = ((int32_t)((int16_t)samp[i] - mean) * hann[i]) >> 4;
    im[i] = 0;
  }
  fft();
  for (uint8_t b = 0; b < NUM_BANDS; b++) {
    uint16_t m = 0;
    for (uint8_t k = BAND_LO[b]; k <= BAND_HI[b]; k++) { uint16_t v = binMag(k); if (v > m) m = v; }
    bandAmp[b] = m;
  }
}

void printBands(uint32_t now) {
  static uint32_t lastPrint = 0;
  if (!micDebug || now - lastPrint < 250) return;
  lastPrint = now;
  Serial.print(F("p2p ")); Serial.print(micP2P);
  Serial.print(F("  floor ")); Serial.print((int)micFloor);
  Serial.print(F("  bands"));
  for (uint8_t b = 0; b < NUM_BANDS; b++) { Serial.print(' '); Serial.print(bandAmp[b]); }
  Serial.println();
}

// ---------------- Animations ----------------
void rainbowBars(uint32_t now) {
  uint16_t off = now * 20;
  for (uint8_t r = 0; r < NUM_BARS; r++) {
    uint32_t c = NP::gamma32(NP::ColorHSV(off + (uint32_t)r * 65536UL / NUM_BARS, 255, 255));
    drawBar(r, BAR_LEN, c);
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

void breathe(uint32_t t) {
  uint8_t v = 15 + (uint16_t)NP::sine8((uint8_t)(t / 12)) * 240 / 255;
  fillAll(gold(v));
}

// ---------------- Tetris ----------------
// Board = one bitmask per row (bit x = column x) plus a color index per cell.
static_assert(GW <= 8, "Tetris rows are uint8_t bitmasks");
const uint8_t FULL_ROW = (1 << GW) - 1;
const int8_t  SPAWN_X  = (GW - 4) / 2;
const uint16_t SPAWN_MS = 150, MOVE_MS = 90;          // pause before a piece appears, AI move speed
const uint16_t FLASH_STEP = 70, FLASH_MS = 6 * FLASH_STEP, WIPE_STEP = 60;
const uint16_t CLEAR_MS = FLASH_MS + 5 * WIPE_STEP;   // line-clear animation length
const uint16_t OVER_ROW_MS = 70, OVER_FADE_MS = 900;
const uint8_t  GRAY = 8;                              // color index for garbage / game-over rows

// 7 tetrominoes x 4 rotations, 4x4 boxes, row-major, MSB = top-left
const uint16_t PIECES[7][4] PROGMEM = {
  { 0x0F00, 0x2222, 0x00F0, 0x4444 },   // I
  { 0x6600, 0x6600, 0x6600, 0x6600 },   // O
  { 0x4E00, 0x4640, 0x0E40, 0x4C40 },   // T
  { 0x6C00, 0x4620, 0x06C0, 0x8C40 },   // S
  { 0xC600, 0x2640, 0x0C60, 0x4C80 },   // Z
  { 0x8E00, 0x6440, 0x0E20, 0x44C0 },   // J
  { 0x2E00, 0x4460, 0x0E80, 0xC440 },   // L
};
//                            I      O      T      S      Z    J      L
const uint16_t PIECE_HUE[7] = { 32768, 10900, 50000, 21845, 0, 43690, 4500 };

enum { T_SPAWN, T_MOVE, T_DROP, T_CLEAR, T_OVER_FILL, T_OVER_FADE };
uint8_t  occ[GH], cellCol[GH][GW];
uint8_t  bag[7], bagPos = 7;
uint8_t  pType, pRot, tRot, tState, clearMask, clearCount, overRow;
int8_t   pX, pY, tX;
uint32_t tTimer, tStart;
uint16_t tLines, tPieces;
uint8_t  aiNoise, blunderPct;                         // per-game randomness of the AI

uint16_t pmask(uint8_t type, uint8_t rot) { return pgm_read_word(&PIECES[type][rot]); }
uint8_t  prow(uint16_t m, uint8_t r) { return (m >> (12 - 4 * r)) & 0xF; }   // bit 3 = left column

bool fits(const uint8_t* o, uint8_t type, uint8_t rot, int8_t x, int8_t y) {
  uint16_t m = pmask(type, rot);
  for (uint8_t r = 0; r < 4; r++) {
    uint8_t rb = prow(m, r);
    for (uint8_t c = 0; c < 4; c++) {
      if (!(rb & (8 >> c))) continue;
      int8_t bx = x + c, by = y + r;
      if (bx < 0 || bx >= GW || by >= GH) return false;
      if (by >= 0 && (o[by] & (1 << bx))) return false;       // above the top is open
    }
  }
  return true;
}

// writes the piece into a board; returns false if any cell is above the top (= top-out)
bool place(uint8_t* o, uint8_t type, uint8_t rot, int8_t x, int8_t y, bool paint) {
  uint16_t m = pmask(type, rot);
  bool ok = true;
  for (uint8_t r = 0; r < 4; r++) {
    uint8_t rb = prow(m, r);
    for (uint8_t c = 0; c < 4; c++) {
      if (!(rb & (8 >> c))) continue;
      int8_t bx = x + c, by = y + r;
      if (by < 0) { ok = false; continue; }
      o[by] |= 1 << bx;
      if (paint) cellCol[by][bx] = type + 1;
    }
  }
  return ok;
}

int8_t spawnY(uint8_t type) {                          // first filled row lands on y = 0
  uint16_t m = pmask(type, 0);
  for (uint8_t r = 0; r < 4; r++) if (prow(m, r)) return -r;
  return 0;
}

// Can the AI reach (rot, x)? Path: rotate at the spawn point, slide sideways, drop straight.
bool simulate(uint8_t type, uint8_t rot, int8_t x, int8_t& yOut) {
  int8_t cx = SPAWN_X, y = spawnY(type);
  for (uint8_t r = 1; r <= rot; r++) if (!fits(occ, type, r, cx, y)) return false;
  while (cx != x) {
    cx += cx < x ? 1 : -1;
    if (!fits(occ, type, rot, cx, y)) return false;
  }
  while (fits(occ, type, rot, x, y + 1)) y++;
  yOut = y;
  return true;
}

// Board score after a placement (classic weights: lines good, height/holes/bumps bad)
float evaluate(uint8_t type, uint8_t rot, int8_t x, int8_t y) {
  uint8_t t[GH];
  memcpy(t, occ, GH);
  if (!place(t, type, rot, x, y, false)) return -1000;
  uint8_t lines = 0;
  int8_t dst = GH - 1;
  for (int8_t r = GH - 1; r >= 0; r--) { if (t[r] == FULL_ROW) lines++; else t[dst--] = t[r]; }
  while (dst >= 0) t[dst--] = 0;
  uint8_t agg = 0, holes = 0, bump = 0, prevH = 0;
  for (uint8_t c = 0; c < GW; c++) {
    uint8_t h = 0;
    for (uint8_t r = 0; r < GH; r++) {
      if (t[r] & (1 << c)) { if (!h) h = GH - r; }
      else if (h) holes++;
    }
    agg += h;
    if (c) bump += h > prevH ? h - prevH : prevH - h;
    prevH = h;
  }
  return -0.51f * agg + 0.76f * lines - 0.36f * holes - 0.18f * bump;
}

void tetPlan() {
  float best = -1e9f;
  tRot = 0; tX = pX;
  bool blunder = random(100) < blunderPct;             // now and then, a deliberately odd move
  float noise = blunder ? 20.0f : aiNoise / 100.0f;
  for (uint8_t rot = 0; rot < 4; rot++) {
    if (rot && pmask(pType, rot) == pmask(pType, 0)) continue;   // O piece: no pointless spins
    for (int8_t x = -3; x < GW; x++) {
      int8_t y;
      if (!simulate(pType, rot, x, y)) continue;
      float s = evaluate(pType, rot, x, y) + noise * random(-1000, 1001) / 1000.0f;
      if (s > best) { best = s; tRot = rot; tX = x; }
    }
  }
}

uint8_t tetNextPiece() {                               // 7-bag: every piece once per 7, shuffled
  if (bagPos >= 7) {
    for (uint8_t i = 0; i < 7; i++) bag[i] = i;
    for (uint8_t i = 6; i > 0; i--) { uint8_t j = random(i + 1), t = bag[i]; bag[i] = bag[j]; bag[j] = t; }
    bagPos = 0;
  }
  return bag[bagPos++];
}

void tetGameOver(uint32_t now) {
  Serial.print(F("Tetris: game over after ")); Serial.print(tPieces);
  Serial.print(F(" pieces, ")); Serial.print(tLines); Serial.println(F(" lines"));
  tState = T_OVER_FILL; overRow = GH; tTimer = now;
}

void tetNewGame(uint32_t now) {
  // fresh randomness every game: mix the old state, the clock and live mic noise
  randomSeed(random(0x7FFFFFFF) ^ micros() ^ ((uint32_t)samp[3] << 8) ^ ((uint32_t)samp[FFT_N - 5] << 20));
  memset(occ, 0, sizeof(occ));
  memset(cellCol, 0, sizeof(cellCol));
  uint8_t garbage = random(0, 3);                      // 0-2 gray rows with 1-2 gaps each
  for (uint8_t i = 0; i < garbage; i++) {
    uint8_t row = GH - 1 - i, bits = FULL_ROW & ~(1 << random(GW));
    if (random(2)) bits &= ~(1 << random(GW));
    occ[row] = bits;
    for (uint8_t x = 0; x < GW; x++) if (bits & (1 << x)) cellCol[row][x] = GRAY;
  }
  aiNoise = random(0, 61);
  blunderPct = random(0, 9);
  tLines = tPieces = 0;
  bagPos = 7;
  tState = T_SPAWN; tTimer = now;
}

void tetSpawn(uint32_t now) {
  pType = tetNextPiece(); pRot = 0; pX = SPAWN_X; pY = spawnY(pType);
  if (!fits(occ, pType, pRot, pX, pY)) { tetGameOver(now); return; }
  tetPlan();
  tPieces++;
  tState = T_MOVE; tTimer = now;
}

void tetLock(uint32_t now) {
  if (!place(occ, pType, pRot, pX, pY, true)) { tetGameOver(now); return; }
  clearMask = 0; clearCount = 0;
  for (uint8_t r = 0; r < GH; r++) if (occ[r] == FULL_ROW) { clearMask |= 1 << r; clearCount++; }
  if (clearCount) { tState = T_CLEAR; tStart = now; }
  else            { tState = T_SPAWN; tTimer = now; }
}

void tetCollapse() {                                   // drop everything above the cleared rows
  int8_t dst = GH - 1;
  for (int8_t r = GH - 1; r >= 0; r--) {
    if (clearMask & (1 << r)) continue;
    occ[dst] = occ[r];
    memcpy(cellCol[dst], cellCol[r], GW);
    dst--;
  }
  for (; dst >= 0; dst--) { occ[dst] = 0; memset(cellCol[dst], 0, GW); }
  tLines += clearCount;
}

void tetUpdate(uint32_t now) {
  switch (tState) {
    case T_SPAWN:
      if (now - tTimer >= SPAWN_MS) tetSpawn(now);
      break;
    case T_MOVE:                                       // AI rotates, then slides, one step per tick
      if (now - tTimer < MOVE_MS) break;
      tTimer = now;
      if (pRot != tRot)    pRot = (pRot + 1) & 3;
      else if (pX != tX)   pX += pX < tX ? 1 : -1;
      else                 tState = T_DROP;
      break;
    case T_DROP: {                                     // gravity speeds up as lines are cleared
      uint16_t dropMs = tLines * 4 < 80 ? 130 - tLines * 4 : 50;
      if (now - tTimer < dropMs) break;
      tTimer = now;
      if (fits(occ, pType, pRot, pX, pY + 1)) pY++;
      else tetLock(now);
      break;
    }
    case T_CLEAR:
      if (now - tStart >= CLEAR_MS) { tetCollapse(); tState = T_SPAWN; tTimer = now; }
      break;
    case T_OVER_FILL:                                  // gray curtain rises from the bottom
      if (now - tTimer < OVER_ROW_MS) break;
      tTimer = now;
      if (overRow == 0) { tState = T_OVER_FADE; tStart = now; break; }
      overRow--;
      occ[overRow] = FULL_ROW;
      memset(cellCol[overRow], GRAY, GW);
      break;
    case T_OVER_FADE:
      if (now - tStart >= OVER_FADE_MS) tetNewGame(now);
      break;
  }
}

uint32_t cellColor(uint8_t ci, uint8_t v) {
  if (ci == GRAY) return hsv(0, 0, (uint16_t)v * 110 / 255);
  return hsv(PIECE_HUE[ci - 1], 255, v);
}

void tetris(uint32_t now) {
  tetUpdate(now);
  uint8_t fade = 255;
  if (tState == T_OVER_FADE) {
    uint32_t el = now - tStart;
    fade = el >= OVER_FADE_MS ? 0 : 255 - el * 255 / OVER_FADE_MS;
  }
  uint32_t el = now - tStart;
  for (uint8_t y = 0; y < GH; y++) {
    bool clearing = tState == T_CLEAR && (clearMask & (1 << y));
    for (uint8_t x = 0; x < GW; x++) {
      uint32_t c = (occ[y] & (1 << x)) ? cellColor(cellCol[y][x], fade) : 0;
      if (clearing) {
        if (el < FLASH_MS) {                           // flash: white, rainbow for 3+ lines
          if ((el / FLASH_STEP) % 2 == 0)
            c = clearCount >= 3 ? hsv(el * 300 + x * 8192, 200, 255) : NP::Color(255, 255, 255);
        } else if (centerDist(x) < 1 + (el - FLASH_MS) / WIPE_STEP) {
          c = 0;                                       // then wipe from the center out
        }
      }
      setXY(x, y, c);
    }
  }
  if (tState == T_MOVE || tState == T_DROP) {          // the falling piece
    uint16_t m = pmask(pType, pRot);
    for (uint8_t r = 0; r < 4; r++)
      for (uint8_t c = 0; c < 4; c++) {
        int8_t by = pY + r;
        if ((prow(m, r) & (8 >> c)) && by >= 0) setXY(pX + c, by, cellColor(pType + 1, 255));
      }
  }
}

// ---------------- Band glow (EQ) ----------------
// Tune with Serial 'd': EQ_NOISE just above the silent band values,
// EQ_MIN_RANGE higher if quiet sounds make the bars too bright.
const int     EQ_NOISE     = 15;            // band amplitude treated as silence
const float   EQ_MIN_RANGE = 120;           // smallest "full brightness" amplitude (auto-range floor)
const uint8_t EQ_MIN_GLOW  = 14;            // brightness floor 0-255; ~13 is the lowest still lit at BRIGHTNESS 20
const float   EQ_FADE      = 0.82f;         // per-frame fade after a hit (lower = snappier)
const uint8_t EQ_HUE_SPEED = 2;             // rainbow drift; Rainbow bars uses 20 (10x faster)
static_assert(NUM_BANDS == NUM_BARS, "one band per bar");

float eqPeak[NUM_BANDS], eqLvl[NUM_BANDS];

void bandGlowReset() {
  for (uint8_t b = 0; b < NUM_BANDS; b++) { eqPeak[b] = EQ_MIN_RANGE; eqLvl[b] = 0; }
}

// scales a color linearly; keeps the floor glow visible even at low brightness settings
uint32_t scaleColor(uint32_t c, uint8_t v) {
  uint8_t r = (uint16_t)((c >> 16) & 0xFF) * v / 255;
  uint8_t g = (uint16_t)((c >> 8) & 0xFF) * v / 255;
  uint8_t b = (uint16_t)(c & 0xFF) * v / 255;
  return NP::Color(r, g, b);
}

void bandGlow(uint32_t now) {
  uint16_t off = now * EQ_HUE_SPEED;
  for (uint8_t r = 0; r < NUM_BARS; r++) {
    uint8_t b = NUM_BARS - 1 - r;                               // bottom bar = band 0 (bass)
    // remove the noise floor, then auto-range against a slowly falling peak
    float s = bandAmp[b] > EQ_NOISE ? bandAmp[b] - EQ_NOISE : 0;
    eqPeak[b] *= 0.995f;
    if (s > eqPeak[b]) eqPeak[b] = s;
    if (eqPeak[b] < EQ_MIN_RANGE) eqPeak[b] = EQ_MIN_RANGE;
    float l = s / eqPeak[b];
    if (l > 1) l = 1;
    eqLvl[b] = l > eqLvl[b] ? l : eqLvl[b] * EQ_FADE;          // jump up, fade down
    // gamma curve: mid levels stay dim, only strong hits go bright
    uint8_t g = NP::gamma8((uint8_t)(eqLvl[b] * 255));
    uint8_t v = EQ_MIN_GLOW + (uint16_t)(255 - EQ_MIN_GLOW) * g / 255;
    uint32_t c = NP::gamma32(NP::ColorHSV(off + (uint32_t)r * 65536UL / NUM_BARS, 255, 255));
    drawBar(r, BAR_LEN, scaleColor(c, v));
  }
}

// ---------------- Volume meter ----------------
// Silence is judged against the learned noise floor (micFloor), not a fixed number.
// If the meter still twitches in a quiet room, raise VOL_GATE / VOL_GATE_PCT.
const float VOL_GATE      = 6;              // p2p counts above the floor before any bar lights
const float VOL_GATE_PCT  = 0.6f;           // plus this fraction of the floor (noisier room = wider gate)
const float VOL_MIN_RANGE = 50;             // smallest "all bars lit" loudness (auto-range floor)
const float VOL_FALL      = 0.60f;          // bars per frame the meter drops after a hit

float volPeak = VOL_MIN_RANGE, volLvl = 0;  // volLvl in bars, 0..NUM_BARS

void volumeReset() { volPeak = VOL_MIN_RANGE; volLvl = 0; }

void volumeMeter(uint32_t now) {
  float gate = micFloor * (1 + VOL_GATE_PCT) + VOL_GATE;
  float s = micP2P > gate ? micP2P - gate : 0;
  volPeak *= 0.98f;
  if (s > volPeak) volPeak = s;
  if (volPeak < VOL_MIN_RANGE) volPeak = VOL_MIN_RANGE;
  float target = s / volPeak * NUM_BARS;
  if (target > NUM_BARS) target = NUM_BARS;
  volLvl = target > volLvl ? target : volLvl - VOL_FALL;     // jump up, fall smoothly
  if (volLvl < 0) volLvl = 0;

  uint16_t off = now * EQ_HUE_SPEED;
  for (uint8_t k = 0; k < NUM_BARS; k++) {                   // k = 0 is the bottom bar
    uint8_t r = NUM_BARS - 1 - k;
    float f = volLvl - k;                                    // how lit this bar is, 0..1
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    uint8_t v = EQ_MIN_GLOW + (uint8_t)((255 - EQ_MIN_GLOW) * f);
    uint32_t c = NP::gamma32(NP::ColorHSV(off + (uint32_t)r * 65536UL / NUM_BARS, 255, 255));
    drawBar(r, BAR_LEN, scaleColor(c, v));
  }
}

// ---------------- EQ bars ----------------
// One bar per panel, the full 4 pixels wide; both panels identical (mirrored around the center gap).
// Each bar merges neighbouring FFT bands and auto-ranges like Band glow (same EQ_NOISE / EQ_MIN_RANGE).
// For 2 bars per panel: EQB_BAR_W = 2 and bands { 0, 3 } / { 2, 6 };
// for 4 thin bars: EQB_BAR_W = 1 and bands { 0, 2, 4, 6 } / { 1, 3, 5, 6 }.
const uint8_t  EQB_BAR_W = 4;                                   // pixels per bar
const uint8_t  EQB_COLS = BAR_LEN / EQB_BAR_W;                  // bars per panel (1)
const uint8_t  EQB_BAND_LO[EQB_COLS] = { 0 };                   // first band of each bar: all bands, 75 Hz-
const uint8_t  EQB_BAND_HI[EQB_COLS] = { 6 };                   // last band (inclusive):  4.8 kHz
const bool     EQB_BASS_INNER = true;       // with several bars: bass bar next to the center gap; false = on the outer edge
const uint8_t  EQB_GREEN_ROWS = 4;          // bottom 4 pixels green,
const uint8_t  EQB_YELLOW_ROWS = 2;         // next 2 yellow, the rest (top 1) red
const uint16_t EQB_GREEN = 21845, EQB_YELLOW = 10900, EQB_RED = 0;   // hues
const float    EQB_FALL = 0.35f;            // pixels per frame a bar drops after a hit
const uint16_t EQB_PEAK_HOLD_MS = 350;      // how long the peak dot hangs before falling
const float    EQB_PEAK_FALL = 0.12f;       // pixels per frame the peak dot falls

// RAM is tight: auto-range peak and bar level borrow Band glow's arrays (only one mode runs at a time)
float* const eqbPeakAmp = eqPeak;
float* const eqbLvl     = eqLvl;            // in pixels, 0..NUM_BARS
float    eqbDot[EQB_COLS];                  // peak dot height, same units
uint16_t eqbDotTime[EQB_COLS];              // low 16 bits of millis() when the dot was last pushed up
static_assert(EQB_COLS <= NUM_BANDS, "eqPeak/eqLvl are shared with Band glow");

void eqBarsReset() {
  for (uint8_t c = 0; c < EQB_COLS; c++) { eqbPeakAmp[c] = EQ_MIN_RANGE; eqbLvl[c] = eqbDot[c] = 0; eqbDotTime[c] = 0; }
}

// full color of pixel k of a bar (k = 0 is the bottom)
uint32_t eqbColor(uint8_t k) {
  uint16_t h = k < EQB_GREEN_ROWS ? EQB_GREEN : k < EQB_GREEN_ROWS + EQB_YELLOW_ROWS ? EQB_YELLOW : EQB_RED;
  return hsv(h, 255, 255);
}

void eqBars(uint32_t now) {
  for (uint8_t c = 0; c < EQB_COLS; c++) {
    uint16_t a = 0;
    for (uint8_t b = EQB_BAND_LO[c]; b <= EQB_BAND_HI[c]; b++) if (bandAmp[b] > a) a = bandAmp[b];
    float s = a > EQ_NOISE ? a - EQ_NOISE : 0;
    eqbPeakAmp[c] *= 0.995f;
    if (s > eqbPeakAmp[c]) eqbPeakAmp[c] = s;
    if (eqbPeakAmp[c] < EQ_MIN_RANGE) eqbPeakAmp[c] = EQ_MIN_RANGE;
    float target = s / eqbPeakAmp[c] * NUM_BARS;
    if (target > NUM_BARS) target = NUM_BARS;
    eqbLvl[c] = target > eqbLvl[c] ? target : eqbLvl[c] - EQB_FALL;   // jump up, fall smoothly
    if (eqbLvl[c] < 0) eqbLvl[c] = 0;

    if (eqbLvl[c] >= eqbDot[c]) { eqbDot[c] = eqbLvl[c]; eqbDotTime[c] = now; }   // peak dot rides the top
    else if ((uint16_t)(now - eqbDotTime[c]) > EQB_PEAK_HOLD_MS) eqbDot[c] -= EQB_PEAK_FALL;
    if (eqbDot[c] < 0) eqbDot[c] = 0;
    int8_t dotK = (int8_t)ceil(eqbDot[c]) - 1;                  // pixel holding the peak dot, -1 = none
    int8_t topK = (int8_t)ceil(eqbLvl[c]) - 1;                  // bar's top (partly lit) pixel

    uint8_t slot = EQB_BASS_INNER ? c : EQB_COLS - 1 - c;       // 0 = next to the center gap
    for (uint8_t k = 0; k < NUM_BARS; k++) {
      float f = eqbLvl[c] - k;                                  // how lit this pixel is, 0..1
      if (f < 0) f = 0;
      if (f > 1) f = 1;
      if (k == dotK && dotK > topK) f = 1;                      // peak dot, only once it's above the bar
      uint8_t v = EQ_MIN_GLOW + (uint8_t)((255 - EQ_MIN_GLOW) * f);
      uint32_t col = scaleColor(eqbColor(k), v);
      uint8_t y = NUM_BARS - 1 - k;
      for (uint8_t w = 0; w < EQB_BAR_W; w++) {
        uint8_t d = slot * EQB_BAR_W + w;                       // distance from the center gap
        setXY(BAR_LEN - 1 - d, y, col);                         // left panel
        setXY(BAR_LEN + d, y, col);                             // right panel, mirrored
      }
    }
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
    else if (c == 'd') { micDebug = !micDebug; Serial.println(micDebug ? F("Band print ON") : F("Band print OFF")); }
    else if (c >= '0' && c < '0' + NUM_MODES) setMode(c - '0');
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
  randomSeed(analogRead(A1) ^ micros());
  Serial.println(F("Guy-Man visor v2: button or 'n' = next mode, '0'-'9' jump, 'd' bands"));
  loadMode();
  setMode(mode);
  saveDirty = false;                        // booting into the saved mode isn't a change
  initFFT();
  startADC();
  startCapture();
}

void loop() {
  handleInput();
  uint32_t now = millis();
  saveIfDirty(now);
  if (captureDone() && sIdx == FFT_N) {     // a fresh buffer: analyze it, but don't restart yet
    readBands();
    printBands(now);
    sIdx = 0;                               // mark as used; next capture starts after show()
  }
  if (now - lastFrame < FRAME_MS || !captureDone()) return;   // never show() mid-capture
  lastFrame = now;
  uint32_t t = now - modeStart;

  switch (mode) {
    case M_RAINBOW: rainbowBars(now); break;
    case M_SCAN:    scanner(t);       break;
    case M_BREATHE: breathe(t);       break;
    case M_TETRIS:  tetris(now);      break;
    case M_BAND_GLOW: bandGlow(now);  break;
    case M_VOLUME:  volumeMeter(now); break;
    case M_EQ_BARS: eqBars(now);      break;
  }
  showAll();
  startCapture();                           // ~13 ms, finishes before the next frame
}
