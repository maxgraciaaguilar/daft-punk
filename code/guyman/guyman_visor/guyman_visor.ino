/*
  guyman_visor.ino  -  Guy-Man sound-reactive visor (show sketch)
  Board: Classic Nano (ATmega328P). Library: Adafruit NeoPixel (no FFT library needed).

  Same panels and wiring as guyman_side_test.ino. Both panels together form one
  8-column x NUM_BARS-row grid across the face:

        LEFT panel        RIGHT panel
     x: 0  1  2  3   |   4  5  6  7          row 0 = top bar, last row = bottom bar
        outer -> center    center -> outer

  EQ modes are center-out: bass in the middle columns (x 3,4), treble at the edges (x 0,7).

  Wiring:
    LEFT  side: D6 -> 330 ohm -> DIN          RIGHT side: D5 -> 330 ohm -> DIN
    3.3V -> MAX9814 VDD + AREF, MAX9814 OUT -> A0
    Encoder A -> D2, B -> D3, C (middle) -> GND, button -> D7 (other leg GND)

  Controls:
    Turn encoder       = mic gain down / up (0.25x .. 4x). A gold meter shows the level.
    Short press (D7)   = next mode
    Long press (D7)    = brightness step (20 / 35 / 50 / 60)
    Serial 115200: 'n' next, 'p' prev, '0'-'9' jump, '+'/'-' gain, 'b' brightness, 'd' mic debug
  The last mode, brightness and gain are saved to EEPROM (3 s after the last change).

  Modes
  Sound-reactive (the mic drives these):
    0 Center EQ     4-band spectrum, mirrored: bass bars in the two center columns, treble at
                    the outer edges. Bars jump up on sound and fall smoothly; colors drift slowly.
    1 Peak caps     Center EQ plus a white "cap" LED above each bar. The cap holds at the
                    highest point for a moment, then drifts down slowly.
    2 Beat flash    Dim gold EQ in the background. Each bass hit flashes the whole visor,
                    fading out over ~150 ms; the flash color changes on every beat.
    3 Volume color  Center EQ in a single color set by loudness: cool blue when quiet,
                    gold at moderate volume, red when loud.
    4 Ripple        Each bass hit sends a ring from the middle of the visor outward to the
                    edges, fading as it travels. Up to 4 rings at once; faint gold base.
  Ambient (no audio, good for photos and battery):
    5 Scanner       Knight Rider: a gold pulse sweeps left <-> right with a fading tail.
    6 Rain          Drops fall down the 8 columns at random speeds, leaving fading trails
                    (gold; set RAIN_HUE = 21845 for Matrix green).
    7 Breathe       The whole visor slowly pulses gold (~4 s), never fully off.
    8 Sparkle       Random LEDs twinkle white-gold over a faint gold base.
    9 Fire          Flickering flames rising from the bottom bar (red -> orange -> yellow).
  In sound modes, ~10 s of silence switches to the Breathe glow until sound returns.

  Gain multiplies the mic signal (after the noise floor is removed) before the bars are
  scaled. Higher gain = quiet music fills the bars and triggers beats more easily.
  Very loud music still auto-ranges so it doesn't sit maxed out.

  Audio runs in the background: the ADC free-runs on an interrupt and fills a
  64-sample buffer (~4.8 kHz, ~13 ms). Each full buffer = one frame: FFT -> render -> show,
  so the loop never blocks and the encoder stays responsive.
*/

#include <Adafruit_NeoPixel.h>
#include <EEPROM.h>
typedef Adafruit_NeoPixel NP;

// ---------------- Pins ----------------
const uint8_t LEFT_PIN  = 6;
const uint8_t RIGHT_PIN = 5;
const uint8_t BTN_PIN   = 7;
const uint8_t ENC_A_PIN = 2;                // must be D2/D3 (interrupt pins)
const uint8_t ENC_B_PIN = 3;
// Mic is fixed on A0 (ADC channel 0, set in startADC()).

// ---------------- Layout ----------------
const uint8_t NUM_BARS = 7;                 // bars per side (bar 0 = top). Set 8 if each side has 8.
const uint8_t BAR_LEN  = 4;
const uint8_t NUM_LEDS = NUM_BARS * BAR_LEN; // per side
const uint8_t W = 2 * BAR_LEN;              // grid columns across the face
const uint8_t H = NUM_BARS;                 // grid rows
const bool FIRST_BAR_REVERSED_L = false;    // same values as guyman_side_test.ino
const bool FIRST_BAR_REVERSED_R = false;
const bool MIRROR_RIGHT    = true;          // same as the test sketch
const bool LEFT_COL0_INNER = true;          // flip if the boot wipe runs edges -> center

// ---------------- Settings ----------------
const uint8_t  BRIGHT_LEVELS[] = { 20, 35, 50, 60 };   // 60 = power-budget cap
const uint8_t  NUM_BRIGHT = sizeof(BRIGHT_LEVELS);
const bool     USE_AREF   = true;           // false if MAX9814 runs on 5V without AREF
const uint16_t GOLD_HUE   = 7000;
const uint16_t RAIN_HUE   = GOLD_HUE;       // 21845 = Matrix green
const bool     AUTO_IDLE  = true;           // sound modes fall back to Breathe in silence
const uint16_t SILENCE_MS = 10000;
const int8_t   ENC_STEPS  = 4;              // quadrature steps per detent (Adafruit 377 = 4)
const bool     ENC_REVERSE = false;
const uint8_t  GAIN_STEPS  = 17;            // gain = 2^((idx - 8) / 4): 0.25x .. 1x (idx 8) .. 4x
const uint8_t  GAIN_DEFAULT = 8;
const uint16_t GAIN_SHOW_MS = 900;          // how long the gain meter stays up

// Mic tuning (watch the 'd' debug print to set these)
const int      MIC_NOISE      = 12;         // p2p ADC counts in silence
const float    MIC_MIN_RANGE  = 80;
const int      BAND_NOISE     = 10;         // FFT magnitude in silence
const float    BAND_MIN_RANGE = 90;         // raise so quiet sounds don't fill the bars
const float    BEAT_RATIO     = 1.45f;      // bass must jump this far over its average
const int      BEAT_MIN       = 40;
const uint16_t BEAT_GAP_MS    = 180;

NP leftSide (NUM_LEDS, LEFT_PIN,  NEO_GRB + NEO_KHZ800);
NP rightSide(NUM_LEDS, RIGHT_PIN, NEO_GRB + NEO_KHZ800);

// ---------------- Modes ----------------
enum { M_CENTER_EQ, M_PEAKS, M_FLASH, M_VOLCOLOR, M_RIPPLE,
       M_SCANNER, M_RAIN, M_BREATHE, M_SPARKLE, M_FIRE, NUM_MODES };
const uint8_t FIRST_AMBIENT = M_SCANNER;
const char* const MODE_NAMES[NUM_MODES] = {
  "Center EQ", "Peak caps", "Beat flash", "Volume color", "Ripple",
  "Scanner", "Rain", "Breathe", "Sparkle", "Fire"
};

uint8_t  mode = 0, brightIdx = 0, gainIdx = GAIN_DEFAULT;
float    gain = 1.0f;
bool     saveDirty = false, micDebug = false;
uint32_t saveTime = 0, gainShowUntil = 0;

// ---------------- Audio ----------------
const uint8_t FFT_N = 64;                   // bin width ~75 Hz at ~4.8 kHz
const uint8_t BANDS = BAR_LEN;              // one band per column, mirrored
const uint8_t BAND_LO[BANDS] = { 1, 3,  6, 12 };   // ~75-225 Hz (bass) ...
const uint8_t BAND_HI[BANDS] = { 2, 5, 11, 31 };   // ... ~0.9-2.4 kHz (treble)

volatile uint16_t samp[FFT_N];
volatile uint8_t  sIdx = 0;
volatile bool     sReady = false;
int16_t  re[FFT_N], im[FFT_N];
int16_t  sinT[FFT_N * 3 / 4];               // Q15 sine, cos(k) = sinT[k + FFT_N/4]
uint8_t  hann[FFT_N];

uint16_t bandRaw[BANDS], micRaw = 0;
float    band[BANDS];                       // 0..1 per band, auto-ranged
float    bandPeak[BANDS];
float    vol = 0, volSmooth = 0, micPeak = MIC_MIN_RANGE, bassAvg = 0;
bool     beat = false;                      // true for the one frame a beat lands
uint32_t lastBeat = 0, lastSound = 0, lastPrint = 0;

// ---------------- Animation state ----------------
float    eqLvl[BANDS];
float    capLvl[BANDS];
uint32_t capTime[BANDS];
uint8_t  buf[H][W];
float    dropY[W], dropSpd[W];
uint16_t eqHue = 0, flashHue = 0;
const uint8_t MAX_RIPPLES = 4;
uint32_t ripT[MAX_RIPPLES];
uint16_t ripHue[MAX_RIPPLES];
uint8_t  ripNext = 0;

// ---------------- Encoder (interrupt) ----------------
volatile int8_t  encAcc = 0;
volatile uint8_t encState = 0;
void encISR() {
  static const int8_t T[16] = { 0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0 };
  encState = ((encState << 2) | ((PIND >> 2) & 3)) & 0x0F;   // D2 = bit0, D3 = bit1
  encAcc += T[encState];
}

// ---------------- ADC (interrupt, free-running) ----------------
ISR(ADC_vect) {
  static uint8_t dec = 0;
  uint16_t v = ADC;
  if (sReady || (++dec & 1)) return;        // keep every 2nd sample: 9.6 kHz -> 4.8 kHz
  samp[sIdx] = v;
  if (++sIdx >= FFT_N) sReady = true;
}
void startADC() {
  ADMUX  = USE_AREF ? 0 : _BV(REFS0);       // channel A0; REFS=00 -> AREF pin
  ADCSRB = 0;                               // free-running
  DIDR0 |= _BV(ADC0D);
  ADCSRA = _BV(ADEN) | _BV(ADATE) | _BV(ADIE) | _BV(ADSC) | 7;   // /128 -> 9.6 kHz
}
void startCapture() { sIdx = 0; sReady = false; }

// ---------------- Grid helpers ----------------
uint8_t idx(uint8_t row, uint8_t col, bool firstRev) {
  bool rev = ((row & 1) != 0) ^ firstRev;
  return row * BAR_LEN + (rev ? (BAR_LEN - 1 - col) : col);
}
// distance from the center gap: 0 = innermost column, BAR_LEN-1 = outer edge
uint8_t centerDist(uint8_t x) { return x < BAR_LEN ? BAR_LEN - 1 - x : x - BAR_LEN; }

void setXY(uint8_t x, uint8_t y, uint32_t c) {
  uint8_t d = centerDist(x);
  uint8_t col = LEFT_COL0_INNER ? d : BAR_LEN - 1 - d;      // left-panel column
  if (x < BAR_LEN) leftSide.setPixelColor(idx(y, col, FIRST_BAR_REVERSED_L), c);
  else rightSide.setPixelColor(idx(y, MIRROR_RIGHT ? BAR_LEN - 1 - col : col, FIRST_BAR_REVERSED_R), c);
}
void clearAll()          { leftSide.clear(); rightSide.clear(); }
void fillAll(uint32_t c) { leftSide.fill(c); rightSide.fill(c); }
void showAll()           { leftSide.show(); rightSide.show(); }

uint32_t hsv(uint16_t h, uint8_t s, uint8_t v) { return NP::gamma32(NP::ColorHSV(h, s, v)); }
uint32_t gold(uint8_t v) { return hsv(GOLD_HUE, 230, v); }
uint32_t maxRGB(uint32_t a, uint32_t b) {
  uint32_t r = 0;
  for (uint8_t s = 0; s < 24; s += 8) {
    uint32_t ca = (a >> s) & 0xFF, cb = (b >> s) & 0xFF;
    r |= (ca > cb ? ca : cb) << s;
  }
  return r;
}
uint8_t qsub(uint8_t a, uint8_t b) { return a > b ? a - b : 0; }
uint8_t qadd(uint8_t a, uint8_t b) { uint16_t s = a + b; return s > 255 ? 255 : s; }

// lights `n` LEDs of column x from the bottom up
void drawCol(uint8_t x, uint8_t n, uint32_t c) {
  for (uint8_t k = 0; k < H; k++) setXY(x, H - 1 - k, k < n ? c : 0);
}

bool isSoundMode(uint8_t m) { return m < FIRST_AMBIENT; }

void markDirty() { saveDirty = true; saveTime = millis(); }

void setMode(int8_t m) {
  mode = (m + NUM_MODES) % NUM_MODES;
  clearAll();
  memset(buf, 0, sizeof(buf));
  for (uint8_t d = 0; d < BANDS; d++) { eqLvl[d] = 0; capLvl[d] = 0; capTime[d] = 0; }
  for (uint8_t x = 0; x < W; x++) dropY[x] = -1;
  for (uint8_t i = 0; i < MAX_RIPPLES; i++) ripT[i] = 0;
  markDirty();
  Serial.print(F("Mode ")); Serial.print(mode); Serial.print(F(": ")); Serial.println(MODE_NAMES[mode]);
}

void setBrightIdx(uint8_t i) {
  brightIdx = i % NUM_BRIGHT;
  leftSide.setBrightness(BRIGHT_LEVELS[brightIdx]);
  rightSide.setBrightness(BRIGHT_LEVELS[brightIdx]);
  markDirty();
  Serial.print(F("Brightness ")); Serial.println(BRIGHT_LEVELS[brightIdx]);
}

void setGainIdx(int8_t i, bool show = true) {
  gainIdx = constrain(i, 0, GAIN_STEPS - 1);
  gain = pow(2.0f, ((int8_t)gainIdx - (int8_t)GAIN_DEFAULT) / 4.0f);
  if (show) { gainShowUntil = millis() + GAIN_SHOW_MS; markDirty(); }
  Serial.print(F("Gain ")); Serial.print(gain, 2); Serial.println('x');
}

// ---------------- EEPROM ----------------
const uint8_t EE_MAGIC = 0xD8;
void loadSettings() {
  if (EEPROM.read(0) == EE_MAGIC) {
    mode = EEPROM.read(1) % NUM_MODES;
    brightIdx = EEPROM.read(2) % NUM_BRIGHT;
    gainIdx = EEPROM.read(3) % GAIN_STEPS;
  }
}
void saveIfDirty(uint32_t now) {            // waits so spinning the encoder doesn't wear EEPROM
  if (!saveDirty || now - saveTime < 3000) return;
  saveDirty = false;
  EEPROM.update(0, EE_MAGIC);
  EEPROM.update(1, mode);
  EEPROM.update(2, brightIdx);
  EEPROM.update(3, gainIdx);
  Serial.println(F("Saved"));
}

// ---------------- FFT (64-pt, fixed point, scaled 1/2 per stage) ----------------
void fft() {
  for (uint8_t i = 1, j = 0; i < FFT_N; i++) {               // bit-reverse
    uint8_t bit = FFT_N >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) { int16_t t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
  }
  for (uint8_t len = 2; len <= FFT_N; len <<= 1) {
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
uint16_t mag(uint8_t k) {                   // |re + j im| ~ max + min/2
  uint16_t a = abs(re[k]), b = abs(im[k]);
  return a > b ? a + (b >> 1) : b + (a >> 1);
}

void analyzeAudio(uint32_t now) {
  uint16_t lo = 1023, hi = 0;
  uint32_t sum = 0;
  for (uint8_t i = 0; i < FFT_N; i++) {
    uint16_t s = samp[i];
    sum += s;
    if (s < lo) lo = s;
    if (s > hi) hi = s;
  }
  int16_t mean = sum / FFT_N;
  for (uint8_t i = 0; i < FFT_N; i++) {
    re[i] = ((int32_t)((int16_t)samp[i] - mean) * hann[i]) >> 4;
    im[i] = 0;
  }
  fft();

  // per band: remove noise floor, apply gain, then auto-range against a slowly falling peak.
  // The peak can't drop below the minimum range, so gain decides how full quiet sounds get.
  float bassG = 0;
  for (uint8_t d = 0; d < BANDS; d++) {
    uint16_t m = 0;
    for (uint8_t k = BAND_LO[d]; k <= BAND_HI[d]; k++) { uint16_t v = mag(k); if (v > m) m = v; }
    bandRaw[d] = m;
    float s = m > BAND_NOISE ? (m - BAND_NOISE) * gain : 0;
    if (d == 0) bassG = s;
    bandPeak[d] *= 0.996f;
    if (s > bandPeak[d]) bandPeak[d] = s;
    if (bandPeak[d] < BAND_MIN_RANGE - BAND_NOISE) bandPeak[d] = BAND_MIN_RANGE - BAND_NOISE;
    float l = s / bandPeak[d];
    band[d] = l > 1 ? 1 : l;
  }

  // overall loudness (peak-to-peak), same treatment
  micRaw = hi - lo;
  float s = micRaw > MIC_NOISE ? (micRaw - MIC_NOISE) * gain : 0;
  micPeak *= 0.995f;
  if (s > micPeak) micPeak = s;
  if (micPeak < MIC_MIN_RANGE - MIC_NOISE) micPeak = MIC_MIN_RANGE - MIC_NOISE;
  vol = s / micPeak;
  if (vol > 1) vol = 1;
  volSmooth = volSmooth * 0.9f + vol * 0.1f;
  if (micRaw > MIC_NOISE + 15) lastSound = now;   // silence check ignores gain

  // beat = bass jumps well above its running average
  beat = bassG > bassAvg * BEAT_RATIO && bassG > BEAT_MIN && now - lastBeat > BEAT_GAP_MS;
  bassAvg = bassAvg * 0.95f + bassG * 0.05f;
  if (beat) {
    lastBeat = now;
    flashHue += 9000;
    ripT[ripNext] = now; ripHue[ripNext] = flashHue; ripNext = (ripNext + 1) % MAX_RIPPLES;
  }

  if (micDebug && now - lastPrint > 250) {
    lastPrint = now;
    Serial.print(F("p2p ")); Serial.print(micRaw);
    Serial.print(F("  bands"));
    for (uint8_t d = 0; d < BANDS; d++) { Serial.print(' '); Serial.print(bandRaw[d]); }
    Serial.println(beat ? F("  BEAT") : F(""));
  }
}

// ---------------- Sound modes ----------------
void updateEQ() {                           // bars jump up, fall smoothly
  for (uint8_t d = 0; d < BANDS; d++) {
    float target = band[d] * H;
    if (target > eqLvl[d]) eqLvl[d] = target; else eqLvl[d] -= 0.25f;
    if (eqLvl[d] < 0) eqLvl[d] = 0;
  }
}
uint8_t eqN(uint8_t d) { return (uint8_t)(eqLvl[d] + 0.5f); }
uint32_t bandColor(uint8_t d, uint8_t v = 255) { return hsv(eqHue + (uint32_t)d * 11000, 255, v); }

void drawCenterEQ(uint8_t v) {              // each band on its mirrored column pair
  for (uint8_t x = 0; x < W; x++) {
    uint8_t d = centerDist(x);
    drawCol(x, eqN(d), bandColor(d, v));
  }
}

void centerEQ(uint32_t now) {
  eqHue = now * 4;
  updateEQ();
  drawCenterEQ(255);
}

void peakCaps(uint32_t now) {               // EQ + a white cap that floats down slowly
  centerEQ(now);
  for (uint8_t d = 0; d < BANDS; d++) {
    if (eqLvl[d] >= capLvl[d]) { capLvl[d] = eqLvl[d]; capTime[d] = now; }
    else if (now - capTime[d] > 250) capLvl[d] -= 0.04f;
    if (capLvl[d] < 0.5f) continue;
    uint8_t n = eqN(d), c = (uint8_t)(capLvl[d] + 0.5f);
    uint8_t row = c > n ? c - 1 : n;        // always sits above the bar
    if (row >= H) row = H - 1;
    uint32_t white = NP::Color(170, 170, 170);
    setXY(BAR_LEN - 1 - d, H - 1 - row, white);
    setXY(BAR_LEN + d,     H - 1 - row, white);
  }
}

void beatFlash(uint32_t now) {              // full flash fading over ~150 ms, dim EQ underneath
  eqHue = GOLD_HUE - 6000;
  updateEQ();
  drawCenterEQ(80);
  uint32_t dt = now - lastBeat;
  if (lastBeat == 0 || dt >= 150) return;
  float f = 1.0f - dt / 150.0f;
  uint32_t flash = hsv(flashHue, 120, (uint8_t)(255 * f * f));
  for (uint8_t y = 0; y < H; y++)
    for (uint8_t x = 0; x < W; x++) {
      uint8_t d = centerDist(x);
      uint32_t under = (H - 1 - y) < eqN(d) ? bandColor(d, 80) : 0;
      setXY(x, y, maxRGB(flash, under));
    }
}

void volumeColor(uint32_t now) {            // cool blue (quiet) -> gold -> red (loud)
  (void)now;
  float v = volSmooth * 1.3f;
  if (v > 1) v = 1;
  uint16_t hue = v < 0.5f ? 43690 - (uint16_t)((43690 - GOLD_HUE) * v * 2)
                          : GOLD_HUE - (uint16_t)(GOLD_HUE * (v - 0.5f) * 2);
  updateEQ();
  for (uint8_t x = 0; x < W; x++) drawCol(x, eqN(centerDist(x)), hsv(hue, 255, 255));
}

void ripple(uint32_t now) {                 // each beat sends a ring outward from the center
  const float cx = (W - 1) / 2.0f, cy = (H - 1) / 2.0f;
  const float MS_PER_COL = 70, LIFE = BAR_LEN + 2.5f;
  for (uint8_t y = 0; y < H; y++)
    for (uint8_t x = 0; x < W; x++) {
      float dx = fabs(x - cx) - 0.5f, dy = (y - cy) * 0.6f;
      float dist = sqrt(dx * dx + dy * dy);
      uint32_t c = gold(6);
      for (uint8_t i = 0; i < MAX_RIPPLES; i++) {
        if (ripT[i] == 0) continue;
        float p = (now - ripT[i]) / MS_PER_COL;
        if (p > LIFE) { ripT[i] = 0; continue; }
        float k = 1.0f - fabs(dist - p);
        if (k <= 0) continue;
        float fade = 1.0f - p / LIFE;
        c = maxRGB(c, hsv(ripHue[i], 220, (uint8_t)(255 * k * fade)));
      }
      setXY(x, y, c);
    }
}

// ---------------- Ambient modes ----------------
void scanner(uint32_t now) {                // Knight Rider sweep with a fading tail
  const uint16_t period = 1600;
  float ph = (float)(now % period) / period;
  float p = (ph < 0.5f ? ph * 2 : (1 - ph) * 2) * (W - 1);
  for (uint8_t x = 0; x < W; x++) {
    buf[0][x] = ((uint16_t)buf[0][x] * 200) >> 8;
    int v = 255 - (int)(fabs(x - p) * 255);
    if (v > buf[0][x]) buf[0][x] = v;
    for (uint8_t y = 0; y < H; y++) setXY(x, y, buf[0][x] ? gold(buf[0][x]) : 0);
  }
}

void rain(uint32_t now) {                   // drops at varied speeds, fading trails
  (void)now;
  for (uint8_t y = 0; y < H; y++)
    for (uint8_t x = 0; x < W; x++) buf[y][x] = ((uint16_t)buf[y][x] * 185) >> 8;
  for (uint8_t x = 0; x < W; x++) {
    if (dropY[x] >= 0) {
      dropY[x] += dropSpd[x];
      if (dropY[x] >= H) dropY[x] = -1;
      else buf[(uint8_t)dropY[x]][x] = 255;
    } else if (random(100) < 4) {
      dropY[x] = 0;
      dropSpd[x] = random(10, 35) / 100.0f;
    }
  }
  for (uint8_t y = 0; y < H; y++)
    for (uint8_t x = 0; x < W; x++) {
      uint8_t v = buf[y][x];
      setXY(x, y, v ? hsv(RAIN_HUE, v > 240 ? 110 : 255, v) : 0);
    }
}

void breathe(uint32_t now) {                // slow gold pulse, never fully off
  uint8_t v = 15 + (uint16_t)NP::sine8((uint8_t)(now >> 4)) * 200 / 255;
  fillAll(gold(v));
}

void sparkle(uint32_t now) {                // white-gold twinkles on a faint gold base
  (void)now;
  for (uint8_t y = 0; y < H; y++)
    for (uint8_t x = 0; x < W; x++) buf[y][x] = ((uint16_t)buf[y][x] * 225) >> 8;
  if (random(100) < 35) buf[random(H)][random(W)] = 255;
  for (uint8_t y = 0; y < H; y++)
    for (uint8_t x = 0; x < W; x++) {
      uint8_t b = buf[y][x], v = b > 20 ? b : 20;
      setXY(x, y, hsv(GOLD_HUE, 230 - (uint16_t)b * 170 / 255, v));
    }
}

uint32_t heatColor(uint8_t t) {             // black -> red -> orange -> yellow
  uint8_t t192 = ((uint16_t)t * 191) >> 8;
  uint8_t ramp = (t192 & 63) << 2;
  if (t192 & 0x80) return NP::Color(255, 255, ramp);
  if (t192 & 0x40) return NP::Color(255, ramp, 0);
  return NP::Color(ramp, 0, 0);
}

void fire(uint32_t now) {                   // Fire2012 per column, rising from the bottom bar
  (void)now;
  const uint8_t COOL = 55 * 10 / H + 2, SPARK = 120;
  for (uint8_t x = 0; x < W; x++) {
    // buf[k][x] with k = 0 at the bottom
    for (uint8_t k = 0; k < H; k++) buf[k][x] = qsub(buf[k][x], random(0, COOL));
    for (uint8_t k = H - 1; k >= 2; k--) buf[k][x] = ((uint16_t)buf[k - 1][x] + buf[k - 2][x] * 2) / 3;
    buf[1][x] = ((uint16_t)buf[0][x] * 3) / 4;
    if (random(255) < SPARK) buf[0][x] = qadd(buf[0][x], random(160, 255));
    for (uint8_t k = 0; k < H; k++) setXY(x, H - 1 - k, heatColor(buf[k][x]));
  }
}

// ---------------- Input ----------------
void handleInput(uint32_t now) {
  // encoder
  noInterrupts();
  int8_t acc = encAcc;
  int8_t steps = acc / ENC_STEPS;
  encAcc -= steps * ENC_STEPS;
  interrupts();
  if (steps) setGainIdx(gainIdx + (ENC_REVERSE ? -steps : steps));

  // button: short = next mode, long = brightness
  static bool lastBtn = HIGH, longDone = false;
  static uint32_t lastChange = 0, pressTime = 0;
  bool b = digitalRead(BTN_PIN);
  if (b != lastBtn && now - lastChange > 30) {
    lastChange = now;
    lastBtn = b;
    if (b == LOW) { pressTime = now; longDone = false; }
    else if (!longDone) setMode(mode + 1);
  }
  if (lastBtn == LOW && !longDone && now - pressTime > 600) {
    longDone = true;
    setBrightIdx(brightIdx + 1);
  }

  if (Serial.available()) {
    char c = Serial.read();
    if (c == 'n') setMode(mode + 1);
    else if (c == 'p') setMode(mode - 1);
    else if (c == '+') setGainIdx(gainIdx + 1);
    else if (c == '-') setGainIdx(gainIdx - 1);
    else if (c == 'b') setBrightIdx(brightIdx + 1);
    else if (c == 'd') { micDebug = !micDebug; Serial.println(micDebug ? F("Mic debug ON") : F("Mic debug OFF")); }
    else if (c >= '0' && c <= '9') setMode(c - '0');
  }
}

// gain meter: fills left -> right; left panel full = 1x, both panels full = 4x
void gainMeter() {
  float level = (float)gainIdx * W / (GAIN_STEPS - 1);
  for (uint8_t x = 0; x < W; x++) {
    float f = level - x;
    uint8_t v = f >= 1 ? 255 : (f > 0 ? (uint8_t)(f * 255) : 0);
    uint32_t c = v ? gold(v) : gold(8);
    for (uint8_t y = 0; y < H; y++) setXY(x, y, c);
  }
}

// ---------------- Main ----------------
void render(uint32_t now) {
  if (now < gainShowUntil) { gainMeter(); return; }
  if (AUTO_IDLE && isSoundMode(mode) && now - lastSound > SILENCE_MS) { breathe(now); return; }
  switch (mode) {
    case M_CENTER_EQ: centerEQ(now);    break;
    case M_PEAKS:     peakCaps(now);    break;
    case M_FLASH:     beatFlash(now);   break;
    case M_VOLCOLOR:  volumeColor(now); break;
    case M_RIPPLE:    ripple(now);      break;
    case M_SCANNER:   scanner(now);     break;
    case M_RAIN:      rain(now);        break;
    case M_BREATHE:   breathe(now);     break;
    case M_SPARKLE:   sparkle(now);     break;
    case M_FIRE:      fire(now);        break;
  }
}

void bootWipe() {                           // columns light center -> edges (check LEFT_COL0_INNER)
  for (uint8_t d = 0; d < BAR_LEN; d++) {
    for (uint8_t y = 0; y < H; y++) { setXY(BAR_LEN - 1 - d, y, gold(200)); setXY(BAR_LEN + d, y, gold(200)); }
    showAll();
    delay(120);
  }
  delay(200);
  clearAll();
  showAll();
}

void setup() {
  if (USE_AREF) analogReference(EXTERNAL);  // MUST come before any analogRead()
  pinMode(BTN_PIN, INPUT_PULLUP);
  pinMode(ENC_A_PIN, INPUT_PULLUP);
  pinMode(ENC_B_PIN, INPUT_PULLUP);
  Serial.begin(115200);
  randomSeed(analogRead(A1));

  for (uint8_t i = 0; i < FFT_N * 3 / 4; i++) sinT[i] = (int16_t)(32767.0 * sin(2 * PI * i / FFT_N));
  for (uint8_t i = 0; i < FFT_N; i++) hann[i] = (uint8_t)(255.0 * 0.5 * (1 - cos(2 * PI * i / (FFT_N - 1))));
  for (uint8_t d = 0; d < BANDS; d++) bandPeak[d] = BAND_MIN_RANGE;

  loadSettings();
  leftSide.begin();
  rightSide.begin();
  setBrightIdx(brightIdx);
  setGainIdx(gainIdx, false);
  bootWipe();

  encState = (PIND >> 2) & 3;
  attachInterrupt(digitalPinToInterrupt(ENC_A_PIN), encISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENC_B_PIN), encISR, CHANGE);

  Serial.println(F("Guy-Man visor: 'n' next, 'p' prev, '0'-'9' jump, '+'/'-' gain, 'b' brightness, 'd' mic debug"));
  setMode(mode);
  saveDirty = false;                        // booting into the saved mode isn't a change
  lastSound = millis();
  startADC();
  startCapture();
}

void loop() {
  uint32_t now = millis();
  handleInput(now);
  saveIfDirty(now);
  if (!sReady) return;                      // a full audio buffer = one frame (~50 fps)
  analyzeAudio(now);
  render(now);
  showAll();                                // blocks interrupts ~1.7 ms, so capture restarts after
  startCapture();
}
