#include "touch.h"
#include <Arduino.h>
#include <SPI.h>
#include "config.h"
#include "settings.h"

static SPIClass tpSpi(VSPI);  // SPI3
static const SPISettings tpCfg(1000000, MSBFIRST, SPI_MODE0);

static const int Z_ON = 50, Z_OFF = 30;   // measured on the user's board: normal finger presses read z = 45..190 (300 ignored most)
// Position is only trusted at firm pressure: as a press fades (start/end of a touch) the XPT2046 readings slide toward
// one edge, which looked like a fast swipe and flipped the page to the menu by itself. Weak or scattered samples keep the
// touch down but hold the last good position.
static const int Z_POS = 45, SPREAD_MAX = 60;     // raw units: max-min of the 3 X (and Y) conversions
static bool lastPosOk = true;
static const uint8_t START_HITS = 3;            // ~18 ms at the 6 ms poll: taps need 25 ms anyway
static const int START_JUMP_MAX = 150;          // raw units between consecutive start readings (~10 px)
static const uint32_t POLL_MS = 6, RELEASE_DEBOUNCE_MS = 80;   // light presses flicker: bridge short drop-outs

static Affine calMap = {0.0889f, 0, -26.7f, 0, 0.0667f, -13.3f};  // rough guess; replaced by calibration
static bool haveCal = false;

static bool pressed = false;       // debounced state
static uint32_t lastPressMs = 0;
static float fx = 0, fy = 0;       // smoothed position
static TouchPoint last = {false, false, 0, 0, 0, 0, 0};

static uint16_t xfer(uint8_t cmd) {
  uint8_t tx[3] = {cmd, 0, 0}, rx[3];
  tpSpi.transferBytes(tx, rx, 3);
  return (uint16_t)((((uint16_t)rx[1] << 8) | rx[2]) >> 3) & 0x0FFF;
}

static uint16_t med3(uint16_t a, uint16_t b, uint16_t c) {
  if (a > b) { uint16_t t = a; a = b; b = t; }
  if (b > c) { b = c; }
  return a > b ? a : b;
}

void touchBegin() {
  pinMode(PIN_TP_CS, OUTPUT);
  digitalWrite(PIN_TP_CS, HIGH);
  pinMode(PIN_TP_IRQ, INPUT);
  tpSpi.begin(PIN_TP_SCK, PIN_TP_MISO, PIN_TP_MOSI, -1);
}

static bool rawRead(uint16_t *rx, uint16_t *ry, uint16_t *z) {
  tpSpi.beginTransaction(tpCfg);
  digitalWrite(PIN_TP_CS, LOW);
  uint16_t z1 = xfer(0xB1), z2 = xfer(0xC1);
  int zz = (int)z1 + 4095 - (int)z2;
  if (zz < 0) zz = 0;
  uint16_t xs[3] = {0, 0, 0}, ys[3] = {0, 0, 0};
  bool sampled = pressed || zz > Z_ON;
  if (sampled) {
    xfer(0x91); xfer(0xD1);  // discard first conversion after the pressure measurement
    for (int i = 0; i < 3; i++) { xs[i] = xfer(0x91); ys[i] = xfer(0xD1); }
  }
  xfer(0x90);  // power down, enable PENIRQ
  digitalWrite(PIN_TP_CS, HIGH);
  tpSpi.endTransaction();
  int sx = max(xs[0], max(xs[1], xs[2])) - min(xs[0], min(xs[1], xs[2]));
  int sy = max(ys[0], max(ys[1], ys[2])) - min(ys[0], min(ys[1], ys[2]));
  uint16_t mx = med3(xs[0], xs[1], xs[2]), my = med3(ys[0], ys[1], ys[2]);
  // The panel reads phantom pressure (z 20..190, same range as a finger) with nothing on it. A new press therefore needs
  // START_HITS readings in a row that each have firm pressure, agreeing X/Y conversions and nearly the same position.
  static uint8_t hits = 0;
  static uint16_t hx = 0, hy = 0;
  bool good = zz > Z_ON && sx <= SPREAD_MAX && sy <= SPREAD_MAX && mx >= 8 && mx <= 4087 && my >= 8 && my <= 4087;
  if (pressed) hits = 0;
  else if (!good) hits = 0;
  else if (hits && (abs((int)mx - (int)hx) > START_JUMP_MAX || abs((int)my - (int)hy) > START_JUMP_MAX)) hits = 1;
  else if (hits < START_HITS) hits++;
  if (good) { hx = mx; hy = my; }
  bool on = pressed ? (zz > Z_OFF) : (hits >= START_HITS);
  {                                    // pressure log for tuning: every 250 ms while something presses the panel
    static uint32_t lastZLog = 0;
    if (zz > 20 && millis() - lastZLog > 250) {
      lastZLog = millis();
      Serial.printf("[TOUCH] z=%d x=%u y=%u sx=%d sy=%d %s\n", zz, mx, my, sx, sy, on ? "on" : "IGNORED");
    }
  }
  if (!on) { if (z) *z = (uint16_t)zz; return false; }
  lastPosOk = zz >= Z_POS && sx <= SPREAD_MAX && sy <= SPREAD_MAX;
  *rx = mx;
  *ry = my;
  if (z) *z = (uint16_t)zz;
  if (*rx < 8 || *rx > 4087 || *ry < 8 || *ry > 4087) return false;  // rail values = garbage
  return true;
}

void touchSetCal(const Affine &m) { calMap = m; haveCal = true; }
bool touchHasCal() { return haveCal; }

void touchSetRotation(uint8_t rotation) {
  if (!g_set.calValid) { haveCal = false; return; }
  if (g_set.calRotation != rotation) {
    // rotation 1 <-> 3 is a 180 degree flip of the screen; the touch panel stays where it is
    g_set.cal = affineFlip180(g_set.cal, SCREEN_W, SCREEN_H);
    g_set.calRotation = rotation;
    settingsSaveCal();
  }
  touchSetCal(g_set.cal);
}

static TouchPoint sampleOnce(uint32_t now) {
  uint16_t rx = 0, ry = 0, z = 0;
  bool on = rawRead(&rx, &ry, &z);
  TouchPoint o = last;
  o.fresh = false;
  if (on && pressed && !lastPosOk) {   // weak / noisy reading mid-touch: still down, position held
    lastPressMs = now;
    o.down = true;
  } else if (on) {
    float sx, sy;
    affineApply(calMap, (float)rx, (float)ry, &sx, &sy);
    if (sx < 0) sx = 0; if (sx > SCREEN_W - 1) sx = SCREEN_W - 1;
    if (sy < 0) sy = 0; if (sy > SCREEN_H - 1) sy = SCREEN_H - 1;
    if (!pressed) { fx = sx; fy = sy; }
    else { fx += (sx - fx) * 0.6f; fy += (sy - fy) * 0.6f; }  // light IIR
    pressed = true;
    lastPressMs = now;
    o.down = true; o.fresh = true;
    o.x = (int)(fx + 0.5f); o.y = (int)(fy + 0.5f);
    o.rx = rx; o.ry = ry; o.z = z;
  } else if (pressed && (now - lastPressMs) < RELEASE_DEBOUNCE_MS) {
    o.down = true;  // hold last point through the debounce window
  } else {
    pressed = false;
    o.down = false;
    o.z = z;
  }
  return o;
}

// ---- background sampler: the frame loop runs at ~20 fps (45 ms), far too slow for quick taps, so the panel is read
// every 5 ms in its own task and every sample (with its time) is queued for the gesture recogniser.
struct TouchSample { TouchPoint p; uint32_t t; };
static const int QN = 64;
static TouchSample q[QN];
static volatile int qHead = 0, qTail = 0;          // head = next write, tail = next read
static portMUX_TYPE qMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t spiLock = nullptr;
static volatile uint32_t lastExternalRaw = 0;      // calibration / wizard reading raw values: sampler stays quiet

static void touchTask(void *) {
  bool wasDown = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    uint32_t now = millis();
    if (now - lastExternalRaw < 300) continue;
    xSemaphoreTake(spiLock, portMAX_DELAY);
    TouchPoint o = sampleOnce(now);
    xSemaphoreGive(spiLock);
    portENTER_CRITICAL(&qMux);
    last = o;
    if (o.down || wasDown) {                       // queue while touched + the release sample
      q[qHead] = {o, now};
      qHead = (qHead + 1) % QN;
      if (qHead == qTail) qTail = (qTail + 1) % QN;  // full: drop the oldest
    }
    portEXIT_CRITICAL(&qMux);
    wasDown = o.down;
  }
}

static void startSampler() {
  static bool started = false;
  if (started) return;
  started = true;
  if (!spiLock) spiLock = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(touchTask, "touch", 3072, nullptr, 2, nullptr, 1);
}

bool touchNext(TouchPoint &p, uint32_t &t) {
  startSampler();
  bool got = false;
  portENTER_CRITICAL(&qMux);
  if (qTail != qHead) { p = q[qTail].p; t = q[qTail].t; qTail = (qTail + 1) % QN; got = true; }
  portEXIT_CRITICAL(&qMux);
  return got;
}

bool touchPoll(TouchPoint &p) {
  startSampler();
  portENTER_CRITICAL(&qMux);
  p = last;
  portEXIT_CRITICAL(&qMux);
  p.fresh = false;
  return p.down;
}

bool touchReadRaw(uint16_t *rx, uint16_t *ry, uint16_t *z) {
  lastExternalRaw = millis();
  if (!spiLock) spiLock = xSemaphoreCreateMutex();
  xSemaphoreTake(spiLock, portMAX_DELAY);
  bool r = rawRead(rx, ry, z);
  xSemaphoreGive(spiLock);
  lastExternalRaw = millis();
  return r;
}
