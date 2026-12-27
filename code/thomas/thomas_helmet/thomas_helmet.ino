/*
  thomas_helmet.ino  -  Thomas helmet SHOW sketch (visor + ears), controlled from the phone
  Board: Arduino Nano 33 BLE Rev2  (Boards Manager: "Arduino Mbed OS Nano Boards")
  Libraries: Adafruit NeoPixel, Adafruit GFX, Adafruit NeoMatrix, ArduinoBLE
  Wiring: same as thomas_ble_test.ino (D6 visor, D5 ears, both through the 74AHCT125).
  For wiring checks / LED tests use thomas_ble_test.ino instead.

  Bluefruit LE Connect app -> device "Thomas":
    Control Pad
      1  Equalizer (fake music bars)
      2  Knight Rider scanner
      3  Pulsing heart (lub-dub heartbeat)
      4  Scroll the last text sent from the phone
      Up    Eyes - round, blinking on a random timer (the default; shown at power-on)
      Down  Loading dots ("." ".." "...")
      Left / Right  step through the EXTRAS:
            All red (visor + ears solid), Rainbow wave, Sparkle (twinkle),
            DAFT PUNK scroll, Heart scroll, Wink, Loading,
            Matrix rain, Fire, Pac-Man (dots, ghost chase, power pellet)
    UART tab
      any text     scrolls on the visor; <3, the word LOVE or a heart emoji (❤️ ♥ 💕 💖 ...)
                   shows as a heart
      ? or !       one-shot reaction pop, then back to the previous animation
      + or -       brightness up / down (capped at 60)
      *            forget the Color Picker color (every animation back to its own color)
    Color Picker   sets the color of every single-color animation (eyes, text, scanner,
                   heart, faces, ...). Rainbow / fire etc. keep their palettes.

  Whatever is showing stays on until the phone changes it - there is no idle auto-switch.

  Serial 115200 (bench): 1-4 = pad buttons, u/d/l/r = arrows, ? / ! reactions, + / - brightness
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
uint8_t brightness = 20;                 // bench; final cap 60
const uint8_t  MAX_BRIGHT   = 60;
const uint16_t FRAME_MS     = 20;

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
enum {
  M_EYES, M_HEART,                                      // Up, 3
  M_TEXT, M_REACT,                                      // UART text / 4, UART "!" / "?"
  M_BARS, M_SCAN,                                       // 1, 2
  M_RED, M_RAINBOW, M_SPARKLE,                          // extras
  M_DAFTPUNK, M_HEARTS, M_WINK, M_LOADING,
  M_RAIN, M_FIRE, M_PACMAN,
  NUM_MODES
};
const char* const MODE_NAMES[NUM_MODES] = {
  "Eyes", "Pulsing heart", "Text", "Reaction",
  "Equalizer", "Scanner",
  "All red", "Rainbow", "Sparkle",
  "DAFT PUNK scroll", "Heart scroll", "Wink", "Loading",
  "Matrix rain", "Fire", "Pac-Man"
};

// Left / Right step through these. To add an animation: add it to the enum, MODE_NAMES,
// the switch in loop(), and this list.
const uint8_t EXTRAS[] = { M_RED, M_RAINBOW, M_SPARKLE,
                           M_DAFTPUNK, M_HEARTS, M_WINK, M_LOADING,
                           M_RAIN, M_FIRE, M_PACMAN };
const uint8_t NUM_EXTRAS = sizeof(EXTRAS);
int8_t extraIdx = -1;                    // -1 = not in an extra yet

uint8_t  mode = M_EYES, prevMode = M_EYES;
uint32_t modeStart = 0, lastFrame = 0;

// ---------------- Colors ----------------
const uint32_t RED    = 0xFF0000;
const uint32_t PINK   = 0xFF143C;        // hearts
const uint32_t YELLOW = 0xFFB400;        // reactions, Pac-Man

bool     picked = false;                 // Color Picker used?
uint32_t pickColor = 0;
uint32_t tint(uint32_t def) { return picked ? pickColor : def; }

// ---------------- State ----------------
char     bleText[64] = "DAFT PUNK";
char     inBuf[64];
uint8_t  inLen = 0;
uint32_t lastRx = 0;
char     reactChar = '!';

int16_t  scrollX = VIS_W;
uint32_t lastScroll = 0, lastStep = 0;
uint8_t  spark[VIS_W * VIS_H];
uint32_t nextBlink = 0;
float    barLvl[VIS_W / 2];
uint8_t  scanLvl[VIS_W];
int8_t   scanPrev = 0;
uint8_t  heat[VIS_W][VIS_H];             // fire, [x][0 = bottom row]
float    dropY[VIS_W], dropV[VIS_W];     // matrix rain


// ---------------- Helpers ----------------
uint32_t hsv(uint16_t h, uint8_t s = 255, uint8_t v = 255) { return NP::gamma32(NP::ColorHSV(h, s, v)); }
uint16_t to565(uint32_t c) { return matrix.Color((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); }
uint32_t dimmed(uint32_t c, uint16_t v) {       // scale a color by v / 255
  return NP::Color(((c >> 16) & 0xFF) * v / 255, ((c >> 8) & 0xFF) * v / 255, (c & 0xFF) * v / 255);
}
void earSet(uint8_t ring, uint8_t i, uint32_t c) { ears.setPixelColor(ring * RING_LEN + (i % RING_LEN), c); }

void clearAll() { matrix.fillScreen(0); ears.clear(); }

void setBrightnessAll(uint8_t b) {
  brightness = b > MAX_BRIGHT ? MAX_BRIGHT : b;
  matrix.setBrightness(brightness);
  ears.setBrightness(brightness);
  Serial.print(F("Brightness ")); Serial.println(brightness);
}

void setMode(uint8_t m) {
  mode = m;
  modeStart = millis();
  scrollX = VIS_W;
  lastStep = 0;
  memset(spark, 0, sizeof(spark));
  memset(scanLvl, 0, sizeof(scanLvl));
  memset(heat, 0, sizeof(heat));
  scanPrev = 0;
  for (uint8_t i = 0; i < VIS_W / 2; i++) barLvl[i] = 0;
  for (uint8_t x = 0; x < VIS_W; x++) dropY[x] = -100;      // no rain drops yet
  nextBlink = modeStart + 1500;
  clearAll();
  Serial.print(F("Mode: ")); Serial.println(MODE_NAMES[mode]);
}

void stepExtra(int8_t dir) {
  if (extraIdx < 0) extraIdx = dir > 0 ? 0 : NUM_EXTRAS - 1;
  else extraIdx = (extraIdx + dir + NUM_EXTRAS) % NUM_EXTRAS;
  setMode(EXTRAS[extraIdx]);
}

// Draws a 5-row bitmap with its top-left corner at x0 (may be off-screen; pixels are clipped).
// '#' = color, '+' = dim edge pixel (rounds off corners), 'w' = white highlight, else off.
void drawShape(const char* const rows[VIS_H], int16_t x0, uint32_t c) {
  uint8_t  r = c >> 16, g = c >> 8, b = c;
  uint8_t  m = max(r, max(g, b));
  uint16_t full = matrix.Color(r, g, b);
  uint16_t dim  = matrix.Color(r / 3, g / 3, b / 3);
  uint16_t hi   = matrix.Color(m, m, m);
  for (uint8_t y = 0; y < VIS_H; y++)
    for (uint8_t x = 0; rows[y][x]; x++) {
      char p = rows[y][x];
      if (p == '#') matrix.drawPixel(x0 + x, y, full);
      else if (p == '+') matrix.drawPixel(x0 + x, y, dim);
      else if (p == 'w') matrix.drawPixel(x0 + x, y, hi);
    }
}

// ---------------- Bitmaps ----------------
const uint8_t EYE_W = 3;
const uint8_t EYE_GAP = 4;                                    // dark columns between the eyes (keep it even)
const int16_t EYE_L = (VIS_W - 2 * EYE_W - EYE_GAP) / 2;     // centered: left eye x 5-7,
const int16_t EYE_R = EYE_L + EYE_W + EYE_GAP;               //           right eye x 12-14
const char* const EYE_OPEN[VIS_H]   = { "...", "###", "#.#", "###", "..." };  // ring, dark center
const char* const EYE_HALF[VIS_H]   = { "...", "...", "###", "...", "..." };
const char* const EYE_CLOSED[VIS_H] = { "...", "...", "+#+", "...", "..." };
const char* const LOAD_DOT[VIS_H] = { "...", "+#+", "###", "+#+", "..." };
const char* const GLYPH_Q[VIS_H]  = { ".###.", "#...#", "..##.", ".....", "..#.." };
const char* const GLYPH_EX[VIS_H] = { "..#..", "..#..", "..#..", ".....", "..#.." };

const uint8_t HEART_W = 7;               // chubby cartoon heart
const char* const HEART_BIG[VIS_H]   = { ".##.##.", "#######", "+#####+", ".+###+.", "...#..." };
const char* const HEART_SMALL[VIS_H] = { ".......", ".+#.#+.", ".#####.", "..+#+..", "......." };
const char* const MINI_HEART[VIS_H]  = { ".#.#.", "#####", "#####", ".###.", "..#.." };

const char* const PAC_R[VIS_H] = { ".###.", "####.", "###..", "####.", ".###." };   // mouth right
const char* const PAC_L[VIS_H] = { ".###.", ".####", "..###", ".####", ".###." };   // mouth left
const char* const PAC_C[VIS_H] = { ".###.", "#####", "#####", "#####", ".###." };   // closed
const char* const GHOST_A[VIS_H]  = { ".###.", "#####", "#w#w#", "#####", "#.#.#" };   // A/B: skirt wiggles
const char* const GHOST_B[VIS_H]  = { ".###.", "#####", "#w#w#", "#####", ".#.#." };
const char* const SCARED_A[VIS_H] = { ".###.", "#####", "#.#.#", "#####", "#.#.#" };   // frightened: hollow eyes
const char* const SCARED_B[VIS_H] = { ".###.", "#####", "#.#.#", "#####", ".#.#." };
const char* const PELLET[VIS_H]   = { "...", ".#.", "###", ".#.", "..." };
const uint32_t GHOST_COLORS[4] = { RED, 0xFF50B4, 0x00FFFF, 0xFF5000 };   // Blinky, Pinky, Inky, Clyde
const uint32_t SCARED_BLUE = 0x1428FF;

// ---------------- Scrolling text ----------------
const char HEART_CH = '\x01';            // stands in for "<3" / a heart emoji inside scroll text

// Draws s starting at x (letters in TomThumb, HEART_CH as a mini heart); returns the x after the end.
int16_t drawRich(const char* s, int16_t x, uint32_t color) {
  matrix.setTextColor(to565(color));
  for (; *s; s++) {
    if (*s == HEART_CH) { drawShape(MINI_HEART, x, tint(PINK)); x += 6; continue; }
    matrix.setCursor(x, 5);              // TomThumb (3x5 font) baseline: caps fill rows 0-4
    matrix.print(*s);
    x = matrix.getCursorX();
  }
  return x;
}

void scrollText(const char* s, uint32_t color, uint32_t now) {
  if (now - lastScroll >= 70) { lastScroll = now; scrollX--; }
  matrix.fillScreen(0);
  if (drawRich(s, scrollX, color) < 0) scrollX = VIS_W;     // all of it has scrolled off: start over
}

// True if p starts with word w (w in caps, p in any case) and no letter follows it.
bool startsWord(const uint8_t* p, const char* w) {
  for (; *w; p++, w++) if (toupper(*p) != *w) return false;
  return !isalpha(*p);
}

// Replaces "<3", the word "love" (on its own, any case) and heart emoji with HEART_CH,
// in place (the result is never longer).
void heartify(char* s) {
  char* out = s;
  for (const uint8_t* p = (const uint8_t*)s; *p; ) {
    if (p[0] == '<' && p[1] == '3') { *out++ = HEART_CH; p += 2; }
    else if (startsWord(p, "LOVE") && (out == s || !isalpha((uint8_t)out[-1]))) { *out++ = HEART_CH; p += 4; }
    else if (p[0] == 0xE2 && ((p[1] == 0x9D && p[2] == 0xA4) || (p[1] == 0x99 && p[2] == 0xA5))) {
      *out++ = HEART_CH; p += 3;                                     // ❤ U+2764, ♥ U+2665
    } else if (p[0] == 0xF0 && p[1] == 0x9F && p[2] == 0x92 && p[3] >= 0x93 && p[3] <= 0x9F) {
      *out++ = HEART_CH; p += 4;                                     // 💓 .. 💟 U+1F493-1F49F
    } else if (p[0] == 0xEF && p[1] == 0xB8 && p[2] == 0x8F) p += 3; // emoji style tag after ❤
    else *out++ = *p++;
  }
  *out = 0;
}

// ---------------- Preset animations (1-4) ----------------
void allRed() {                                            // every visor and ear LED, solid
  uint32_t c = tint(RED);
  matrix.fillScreen(to565(c));
  ears.fill(c);
}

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

// Knight Rider: a bar bounces left/right and leaves a fading tail behind it.
void scanner(uint32_t t) {
  const uint16_t half = 800;                                // ms per sweep
  uint16_t ph = t % (2 * half);
  int8_t head = (ph < half ? ph : 2 * half - ph) * (VIS_W - 1) / half;
  for (uint8_t x = 0; x < VIS_W; x++) scanLvl[x] = scanLvl[x] * 3 / 4;
  for (int8_t x = min(head, scanPrev); x <= max(head, scanPrev); x++) scanLvl[x] = 255;
  scanPrev = head;
  uint32_t c = tint(RED);
  matrix.fillScreen(0);
  for (uint8_t x = 0; x < VIS_W; x++)
    if (scanLvl[x]) matrix.drawFastVLine(x, 0, VIS_H, to565(dimmed(c, scanLvl[x])));
  ears.fill(dimmed(c, 20 + (uint16_t)NP::sine8((uint8_t)(t / 10)) * 200 / 255));
}

// Fake music spectrum, mirrored from the center: bass in the middle, treble at the edges,
// kicking on a ~128 BPM beat. Green at the bottom, yellow in the middle, red on top.
void soundBars(uint32_t now) {
  const uint8_t N = VIS_W / 2;
  if (now - lastStep >= 50) {
    lastStep = now;
    uint16_t ph = now % 470;
    float kick = ph < 120 ? 1.0f - ph / 120.0f : 0;
    for (uint8_t i = 0; i < N; i++) {                      // i = 0 center .. N-1 edge
      float target = 0.5f + random(0, 30) / 10.0f + kick * (4.0f - i * 0.35f);
      barLvl[i] += (target - barLvl[i]) * (target > barLvl[i] ? 0.7f : 0.25f);   // fast up, slow fall
    }
  }
  matrix.fillScreen(0);
  for (uint8_t i = 0; i < N; i++) {
    int h = constrain((int)(barLvl[i] + 0.5f), 0, VIS_H);
    for (int k = 0; k < h; k++) {
      uint16_t hue = k < 2 ? 21800 : k < 4 ? 9000 : 0;     // green, yellow, red
      uint16_t c = to565(hsv(hue));
      matrix.drawPixel(N - 1 - i, VIS_H - 1 - k, c);
      matrix.drawPixel(N + i, VIS_H - 1 - k, c);
    }
  }
  float lvl = constrain(barLvl[0] / VIS_H, 0.0f, 1.0f);    // ears follow the bass
  ears.fill(hsv(21800 - (uint16_t)(lvl * 21800), 255, 30 + (uint8_t)(lvl * 225)));
}

// ---------------- Faces ----------------
void face(const char* const left[VIS_H], const char* const right[VIS_H], uint32_t c) {
  matrix.fillScreen(0);
  drawShape(left, EYE_L, c);
  drawShape(right, EYE_R, c);
  ears.fill(dimmed(c, 85));
}

void eyes(uint32_t now) {
  int32_t p = (int32_t)(now - nextBlink);
  if (p >= 240) { nextBlink = now + random(2500, 5500); p = -1; }
  const char* const* shape = EYE_OPEN;                     // blink: half, closed, closed, half
  if (p >= 0) shape = (p < 60 || p >= 180) ? EYE_HALF : EYE_CLOSED;
  face(shape, shape, tint(RED));
}

void wink(uint32_t t) {                                    // right eye winks every 3 s
  face(EYE_OPEN, (t % 3000) >= 2200 ? EYE_CLOSED : EYE_OPEN, tint(RED));
}

void loading(uint32_t t) {                                 // "." ".." "..." then blank
  uint8_t n = (t / 400) % 4;
  uint32_t c = tint(RED);
  matrix.fillScreen(0);
  for (uint8_t i = 0; i < n; i++) drawShape(LOAD_DOT, 3 + i * 5, c);
  ears.fill(dimmed(c, 30 + n * 40));
}

// "?" / "!" pop: flashes, holds, then returns to whatever was running before.
void reaction(uint32_t t) {
  if (t >= 1800) { setMode(prevMode); return; }
  bool on = t >= 600 || (t / 100) % 2 == 0;
  uint32_t c = tint(YELLOW);
  matrix.fillScreen(0);
  if (on) drawShape(reactChar == '?' ? GLYPH_Q : GLYPH_EX, (VIS_W - 5) / 2, c);
  ears.fill(on ? c : 0);
}

// ---------------- Hearts ----------------
void heart(uint32_t t) {
  uint16_t p = t % 1000;                                   // lub-dub once per second
  int e1 = p < 200 ? 255 - p * 255 / 200 : 0;
  int e2 = (p >= 250 && p < 450) ? 200 - (p - 250) : 0;
  int env = max(e1, e2);
  uint32_t c = dimmed(tint(PINK), 110 + env * 145 / 255);  // never drops below ~40 %
  matrix.fillScreen(0);
  drawShape(env > 90 ? HEART_BIG : HEART_SMALL, (VIS_W - HEART_W) / 2, c);
  ears.fill(c);
}

void heartScroll(uint32_t t) {                             // small hearts drifting right -> left
  int16_t off = (t / 90) % 8;
  uint32_t c = tint(PINK);
  matrix.fillScreen(0);
  for (int16_t x0 = -off; x0 < VIS_W; x0 += 8) drawShape(MINI_HEART, x0, c);
  ears.fill(dimmed(c, 70 + NP::sine8((uint8_t)(t / 8)) / 2));
}

// ---------------- Classic ----------------
void daftPunk(uint32_t now) {
  uint32_t c = tint(RED);
  scrollText("DAFT PUNK", c, now);
  ears.fill(dimmed(c, 120));
}

// ---------------- Ambient ----------------
void matrixRain() {
  matrix.fillScreen(0);
  for (uint8_t x = 0; x < VIS_W; x++) {
    if (dropY[x] < -10) {                                  // column empty: maybe start a drop
      if (random(100) < 4) { dropY[x] = 0; dropV[x] = 0.12f + random(0, 15) / 100.0f; }
      continue;
    }
    dropY[x] += dropV[x];
    int h = (int)dropY[x];
    if (h - 3 >= VIS_H) { dropY[x] = -100; continue; }     // whole tail has left the bottom
    matrix.drawPixel(x, h,     matrix.Color(180, 255, 180));   // bright head
    matrix.drawPixel(x, h - 1, matrix.Color(0, 190, 0));
    matrix.drawPixel(x, h - 2, matrix.Color(0, 70, 0));
    matrix.drawPixel(x, h - 3, matrix.Color(0, 20, 0));
  }
  ears.fill(NP::Color(0, 40, 0));
}

uint32_t heatColor(uint8_t h) {                            // black -> red -> yellow -> white
  if (h < 85)  return NP::Color(h * 3, 0, 0);
  if (h < 170) return NP::Color(255, (h - 85) * 3, 0);
  return NP::Color(255, 255, (h - 170) * 3);
}

void fire(uint32_t now) {
  if (now - lastStep >= 40) {
    lastStep = now;
    for (uint8_t x = 0; x < VIS_W; x++) {
      uint8_t* col = heat[x];
      for (uint8_t k = 0; k < VIS_H; k++) {                // cool, more at the top
        uint8_t cool = random(0, 25 + k * 30);
        col[k] = col[k] > cool ? col[k] - cool : 0;
      }
      for (uint8_t k = VIS_H - 1; k > 0; k--) col[k] = (col[k - 1] * 2 + col[k]) / 3;   // heat rises
      if (random(100) < 55) col[0] = min(255, col[0] + (int)random(120, 255));          // new sparks
    }
  }
  uint16_t sum = 0;
  for (uint8_t x = 0; x < VIS_W; x++) {
    sum += heat[x][0];
    for (uint8_t k = 0; k < VIS_H; k++) matrix.drawPixel(x, VIS_H - 1 - k, to565(heatColor(heat[x][k])));
  }
  ears.fill(heatColor(sum / VIS_W * 2 / 3));
}

// Pac-Man in three acts (110 ms steps, loops every ~8 s):
//   1. eats the dots left -> right and exits
//   2. runs back right -> left with all four ghosts on his tail, toward a blinking power pellet
//   3. eats it, the ghosts turn blue, and he chases them off to the right (they flash white near the end)
void pacman(uint32_t t) {
  const uint8_t BACK = 25, EATEN = 45, CHASE = 49, END = 72;   // act 2, pellet eaten, act 3, loop
  uint16_t step = (t / 110) % END;
  bool open = step % 2 == 0;                               // mouth chomp and ghost skirt share the beat
  uint32_t yellow = tint(YELLOW), earC = yellow;
  matrix.fillScreen(0);
  if (step < BACK) {                                       // 1: dots
    int16_t pac = step - 5;                                // -5 .. 19
    for (int16_t d = 1; d < VIS_W; d += 3)
      if (d > pac + 2) matrix.drawPixel(d, 2, matrix.Color(120, 120, 120));
    drawShape(open ? PAC_R : PAC_C, pac, yellow);
  } else if (step < EATEN) {                               // 2: the ghosts chase him back
    int16_t pac = VIS_W - (step - BACK);                   // 20 .. 1
    if ((t / 220) % 2) drawShape(PELLET, 0, 0xC8C8C8);
    for (uint8_t i = 0; i < 4; i++) drawShape(open ? GHOST_A : GHOST_B, pac + 6 + 6 * i, GHOST_COLORS[i]);
    drawShape(open ? PAC_L : PAC_C, pac, yellow);
    earC = RED;
  } else {                                                 // 3: power pellet - he chases them
    bool turning = step < CHASE;                           // short beat while everyone turns around
    int16_t pac = turning ? 0 : step - CHASE;              // 0 .. 22
    bool flash = pac >= 8 && (step / 2) % 2;               // frightened time running out
    uint32_t c = (turning ? step % 2 : flash) ? 0xFFFFFF : SCARED_BLUE;
    for (uint8_t i = 0; i < 4; i++) drawShape(open ? SCARED_A : SCARED_B, pac + 6 + 6 * i, c);
    drawShape(open && !turning ? PAC_R : PAC_C, pac, yellow);
    earC = c;
  }
  ears.fill(dimmed(earC, 60));
}

// ---------------- Input ----------------
bool checksumOK(const uint8_t* d, int len) {
  uint8_t sum = 0;
  for (int i = 0; i < len - 1; i++) sum += d[i];
  return (uint8_t)~sum == d[len - 1];
}

void bleSend(const char* s) { if (bleOK && BLE.connected()) txChar.writeValue((const uint8_t*)s, strlen(s)); }

void react(char c) {
  if (mode != M_REACT) prevMode = mode;
  reactChar = c;
  setMode(M_REACT);
}

// Shared by the Control Pad and the Serial bench keys.
void button(char b) {
  switch (b) {
    case '1': setMode(M_BARS);    break;                    // fake equalizer
    case '2': setMode(M_SCAN);    break;                    // Knight Rider scanner
    case '3': setMode(M_HEART);   break;                    // pulsing heartbeat
    case '4': setMode(M_TEXT);    break;                    // replay the last phone text
    case '5': setMode(M_EYES);    break;                    // Up
    case '6': setMode(M_LOADING); break;                    // Down
    case '7': stepExtra(-1);      return;                   // Left
    case '8': stepExtra(+1);      return;                   // Right
    default:  return;
  }
  extraIdx = -1;                                            // next Left/Right starts the extras over
}

void finishText() {
  inBuf[inLen] = 0;
  char c = inBuf[0];
  if (inLen == 1 && c == '+') setBrightnessAll(brightness + 10);
  else if (inLen == 1 && c == '-') setBrightnessAll(brightness > 10 ? brightness - 10 : 5);
  else if (inLen == 1 && (c == '?' || c == '!')) react(c);
  else if (inLen == 1 && c == '*') { picked = false; Serial.println(F("Colors back to defaults")); }
  else if (inLen) {
    heartify(inBuf);
    for (uint8_t i = 0; inBuf[i]; i++) inBuf[i] = toupper((uint8_t)inBuf[i]);
    strncpy(bleText, inBuf, sizeof(bleText) - 1);
    bleText[sizeof(bleText) - 1] = 0;
    Serial.print(F("BLE text: ")); Serial.println(bleText);
    setMode(M_TEXT);
    bleSend("OK\n");
  }
  inLen = 0;
}

void controlPacket(const uint8_t* d, int len) {
  if (len >= 6 && d[1] == 'C' && checksumOK(d, 6)) {
    picked = true;
    pickColor = NP::Color(d[2], d[3], d[4]);
    Serial.print(F("BLE color ")); Serial.print(d[2]); Serial.print(' ');
    Serial.print(d[3]); Serial.print(' '); Serial.println(d[4]);
  } else if (len >= 5 && d[1] == 'B' && checksumOK(d, 5) && d[3] == '1') {   // press only
    button(d[2]);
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

void handleSerial() {                                      // bench keys
  if (!Serial.available()) return;
  char c = Serial.read();
  if (c >= '1' && c <= '4') button(c);
  else if (c == 'u') button('5');
  else if (c == 'd') button('6');
  else if (c == 'l') button('7');
  else if (c == 'r') button('8');
  else if (c == '?' || c == '!') react(c);
  else if (c == '+') setBrightnessAll(brightness + 10);
  else if (c == '-') setBrightnessAll(brightness > 10 ? brightness - 10 : 5);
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
    Serial.println(F("BLE failed to start - animations still run"));
  }

  randomSeed(analogRead(A1));
  Serial.println(F("Thomas helmet: 1 equalizer, 2 scanner, 3 heart, 4 scroll text, u eyes, d loading, l/r animations, +/- brightness"));
  setMode(M_EYES);                       // default face
}

void loop() {
  handleBLE();
  handleSerial();
  uint32_t now = millis();

  if (now - lastFrame < FRAME_MS) return;
  lastFrame = now;
  uint32_t t = now - modeStart;

  switch (mode) {
    case M_RED:     allRed();         break;
    case M_RAINBOW: rainbow(now);     break;
    case M_SPARKLE: sparkle(t);       break;
    case M_SCAN:    scanner(t);       break;
    case M_BARS:    soundBars(now);   break;
    case M_EYES:    eyes(now);        break;
    case M_HEART:   heart(t);         break;
    case M_TEXT:    scrollText(bleText, tint(RED), now);
                    ears.fill(dimmed(tint(RED), 120)); break;
    case M_REACT:   reaction(t);      break;
    case M_DAFTPUNK: daftPunk(now);   break;
    case M_HEARTS:  heartScroll(t);   break;
    case M_WINK:    wink(t);          break;
    case M_LOADING: loading(t);       break;
    case M_RAIN:    matrixRain();     break;
    case M_FIRE:    fire(now);        break;
    case M_PACMAN:  pacman(t);        break;
  }
  matrix.show();
  ears.show();
}
