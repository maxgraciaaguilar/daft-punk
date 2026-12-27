/*
  thomas_visor_diag.ino  -  Thomas visor WIRING DIAGNOSTIC (20 x 5 = 100 WS2812B), Classic Nano
  Use after (re)soldering rows. Complements thomas_visor_test.ino (which runs the animations).
  Board: Arduino Nano (ATmega328P). If upload fails: Processor -> "ATmega328P (Old Bootloader)".
  Library: Adafruit NeoPixel only (layout math is done here, so mapping problems are visible).

  Wiring (bench):
    D6 -> 330 ohm -> visor DIN (top-left LED, arrows pointing away)
    Agilent +6V ch. 5.00 V, limit 1.0 A -> LED 5V/GND, 1000 uF across it
    Nano GND -> LED GND. Nano on USB only.

  On boot: ROW COLORS - row 1 red, 2 yellow, 3 green, 4 blue, 5 purple,
           plus a white dot on the FIRST LED of each row (left side).
    -> Every row lit in its own color = data passes every jumper.
    -> Rows go dark from row N down = bad DO->DI jumper (or dead first LED) at row N.
    -> White dots on the right side of rows 2/4 = zigzag wired as progressive (press z).

  Serial Monitor 115200, "Newline". Commands:
    ?         help
    c         row colors (boot screen)
    w         walk: one LED at a time, prints idx / row / col (ENTER to stop)
    u         build-up: lights 0,1,2... cumulatively; last lit LED = where data stops
    r3        light row 3 only (1-5)
    k12       light column 12 only (1-20)
    p57       light chain pixel 57 only (0-99)
    f r|g|b|w full fill in red / green / blue / white (read current on the Agilent)
    t         power ladder: white at brightness 10..60, 4 s each, prints expected amps
    z         toggle zigzag / progressive mapping
    + / -     brightness (cap 60)
    0         all off
*/

#include <Adafruit_NeoPixel.h>

const uint8_t  PIN   = 6;
const uint8_t  W     = 20, H = 5;
const uint16_t N     = W * H;
const uint8_t  MAX_BRIGHT = 60;
const float    MA_PER_LED_FULL = 60.0;    // WS2812B full white, all channels

Adafruit_NeoPixel strip(N, PIN, NEO_GRB + NEO_KHZ800);

uint8_t brightness = 20;
bool    zigzag = true;

enum Mode { M_ROWS, M_WALK, M_BUILD, M_STATIC, M_LADDER };
Mode     mode = M_ROWS;
uint16_t stepIdx = 0;
uint32_t lastStep = 0;

char     inBuf[16];
uint8_t  inLen = 0;
uint32_t lastRx = 0;

const uint32_t ROW_COL[H] = {
  0xFF0000, 0xFFB000, 0x00FF00, 0x0000FF, 0xB000FF
};

// ---------- layout ----------
uint16_t xy(uint8_t x, uint8_t y) {
  if (zigzag && (y & 1)) return y * W + (W - 1 - x);
  return y * W + x;
}
uint8_t rowOf(uint16_t i) { return i / W; }
uint8_t colOf(uint16_t i) {
  uint8_t y = i / W, p = i % W;
  return (zigzag && (y & 1)) ? (W - 1 - p) : p;
}

// ---------- helpers ----------
float estAmps(uint16_t leds, uint8_t b) { return leds * MA_PER_LED_FULL * b / 255.0 / 1000.0; }

void setBright(int b) {
  if (b > MAX_BRIGHT) b = MAX_BRIGHT;
  if (b < 1) b = 1;
  brightness = b;
  strip.setBrightness(brightness);
  Serial.print(F("Brightness ")); Serial.print(brightness);
  Serial.print(F("  (full white ~")); Serial.print(estAmps(N, brightness), 2); Serial.println(F(" A)"));
}

void printPixel(uint16_t i) {
  Serial.print(F("  idx ")); Serial.print(i);
  Serial.print(F("  row ")); Serial.print(rowOf(i) + 1);
  Serial.print(F("  col ")); Serial.println(colOf(i) + 1);
}

void rowColors() {
  strip.clear();
  for (uint8_t y = 0; y < H; y++) {
    for (uint8_t x = 0; x < W; x++) strip.setPixelColor(xy(x, y), ROW_COL[y]);
    strip.setPixelColor(xy(0, y), 0xFFFFFF);          // white = first (left) LED of row
  }
  strip.show();
}

void help() {
  Serial.println(F("\n--- Thomas visor diag ---"));
  Serial.println(F("c rows | w walk | u build-up | r# row | k# col | p# pixel"));
  Serial.println(F("f r/g/b/w fill | t power ladder | z zigzag | +/- bright | 0 off"));
  Serial.print(F("Mapping: ")); Serial.println(zigzag ? F("ZIGZAG") : F("PROGRESSIVE"));
}

void startMode(uint8_t m) {
  mode = (Mode)m; stepIdx = 0; lastStep = 0;
  strip.setBrightness(brightness);
  strip.clear(); strip.show();
}

// ---------- commands ----------
void handleLine() {
  inBuf[inLen] = 0;
  char c = tolower(inBuf[0]);
  int  n = atoi(inBuf + 1);
  inLen = 0;

  // ENTER (or any key) stops a running walk / build / ladder
  if (mode == M_WALK || mode == M_BUILD || mode == M_LADDER) {
    Serial.println(F("Stopped."));
    startMode(M_STATIC);
    if (c == 0) return;
  }

  switch (c) {
    case '?': help(); break;
    case 'c': startMode(M_ROWS); rowColors();
              Serial.println(F("Row colors: 1 red, 2 yellow, 3 green, 4 blue, 5 purple; white = row start")); break;
    case 'w': startMode(M_WALK);  Serial.println(F("Walk (ENTER to stop)")); break;
    case 'u': startMode(M_BUILD); Serial.println(F("Build-up (ENTER to stop)")); break;
    case 'r':
      if (n < 1 || n > H) { Serial.println(F("Row 1-5")); break; }
      startMode(M_STATIC);
      for (uint8_t x = 0; x < W; x++) strip.setPixelColor(xy(x, n - 1), ROW_COL[n - 1]);
      strip.show();
      Serial.print(F("Row ")); Serial.print(n); Serial.print(F(" = idx "));
      Serial.print((n - 1) * W); Serial.print('-'); Serial.println(n * W - 1);
      break;
    case 'k':
      if (n < 1 || n > W) { Serial.println(F("Col 1-20")); break; }
      startMode(M_STATIC);
      for (uint8_t y = 0; y < H; y++) strip.setPixelColor(xy(n - 1, y), 0xFFFFFF);
      strip.show();
      Serial.print(F("Column ")); Serial.println(n);
      break;
    case 'p':
      if (inBuf[1] == 0 || n < 0 || n >= N) { Serial.println(F("Pixel 0-99")); break; }
      startMode(M_STATIC);
      strip.setPixelColor(n, 0xFFFFFF); strip.show();
      printPixel(n);
      break;
    case 'f': {
      char k = tolower(inBuf[1]);
      uint32_t col = k == 'r' ? 0xFF0000 : k == 'g' ? 0x00FF00 : k == 'b' ? 0x0000FF : 0xFFFFFF;
      startMode(M_STATIC);
      strip.fill(col); strip.show();
      float a = estAmps(N, brightness) * (col == 0xFFFFFF ? 1.0 : 0.34);
      Serial.print(F("Fill ")); Serial.print(k ? k : 'w');
      Serial.print(F("  expected ~")); Serial.print(a, 2); Serial.println(F(" A - compare to Agilent"));
      break;
    }
    case 't':
      startMode(M_LADDER);
      Serial.println(F("Power ladder: set Agilent limit to 1.5 A for the 50/60 steps (never > 2.4 A)"));
      break;
    case 'z':
      zigzag = !zigzag;
      Serial.print(F("Mapping: ")); Serial.println(zigzag ? F("ZIGZAG") : F("PROGRESSIVE"));
      startMode(M_ROWS); rowColors();
      break;
    case '+': setBright(brightness + 10); if (mode == M_ROWS) rowColors(); break;
    case '-': setBright(brightness - 10); if (mode == M_ROWS) rowColors(); break;
    case '0': startMode(M_STATIC); Serial.println(F("Off")); break;
    default:  if (c) { Serial.print(F("? ")); Serial.println(inBuf); } break;
  }
}

void handleSerial() {
  while (Serial.available()) {
    char ch = Serial.read();
    lastRx = millis();
    if (ch == '\n' || ch == '\r') {
      if (inLen || mode == M_WALK || mode == M_BUILD || mode == M_LADDER) handleLine();
    } else if (inLen < sizeof(inBuf) - 1) inBuf[inLen++] = ch;
  }
  if (inLen && millis() - lastRx > 300) handleLine();     // "No line ending" setting
}

// ---------- running modes ----------
void runModes() {
  uint32_t now = millis();

  if (mode == M_WALK && now - lastStep >= 150) {
    lastStep = now;
    strip.clear();
    strip.setPixelColor(stepIdx, 0xFFFFFF);
    strip.show();
    printPixel(stepIdx);
    if (stepIdx % W == W - 1) Serial.println(F("  -- end of row --"));
    stepIdx = (stepIdx + 1) % N;
  }

  if (mode == M_BUILD && now - lastStep >= 100) {
    lastStep = now;
    if (stepIdx < N) {
      strip.setPixelColor(stepIdx, ROW_COL[rowOf(stepIdx)]);
      strip.show();
      if (stepIdx % W == 0) { Serial.print(F("  entering row ")); Serial.println(rowOf(stepIdx) + 1); }
      stepIdx++;
    } else if (stepIdx == N) {
      Serial.println(F("  all 100 sent - every LED lit? If not, the first dark one is the break."));
      stepIdx++;
    } else if (stepIdx > N + 20) {                          // hold ~2 s, then restart
      strip.clear(); strip.show(); stepIdx = 0;
    } else stepIdx++;
  }

  if (mode == M_LADDER && now - lastStep >= 4000) {
    lastStep = now;
    uint8_t b = 10 * (stepIdx + 1);
    if (b > MAX_BRIGHT) {
      Serial.println(F("Ladder done."));
      startMode(M_STATIC);
      return;
    }
    strip.setBrightness(b);
    strip.fill(0xFFFFFF);
    strip.show();
    Serial.print(F("  White @ ")); Serial.print(b);
    Serial.print(F("  expected ~")); Serial.print(estAmps(N, b), 2);
    Serial.println(F(" A  -> write down Agilent reading"));
    stepIdx++;
  }
}

void setup() {
  Serial.begin(115200);
  strip.begin();
  setBright(brightness);
  rowColors();
  help();
  Serial.println(F("Boot: row colors. All 5 rows lit = data chain OK."));
}

void loop() {
  handleSerial();
  runModes();
}
