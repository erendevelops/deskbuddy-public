#include "screen_clock.h"
#include <Arduino.h>
#include <string.h>
#include <time.h>
#include "audio.h"
#include "screen_menu.h"

namespace {
// Layout (content coords, 320x240). DejaVu72 digits are ~54 px tall, tabular (no jitter between minutes).
const int TIME_BASE_Y = 120;        // baseline of HH:MM
const int SEP_Y = 142, SEP_HALF = 56;
const int DATE_Y = 172;             // middle of the date line
const int BAND_MAIN_Y0 = 56, BAND_MAIN_Y1 = 196;    // time + separator + date
const int MINI_Y = 196;                             // tiny "running timer" line under the date
const int MINI_BAND_Y0 = 186, MINI_BAND_Y1 = 207;
const int ICON_CX = 160, ICON_CY = 222;             // bottom-centre toggle icon
const int ICON_HIT_X0 = 136, ICON_HIT_X1 = 184, ICON_HIT_Y0 = 196;   // 48 x 44 hit area (to the screen bottom)
const int ICON_BAND_Y0 = 198, ICON_BAND_Y1 = SCREEN_H - 1;

// Pomodoro ring
const int RING_CX = 160, RING_CY = 106, RING_RO = 89, RING_RI = 86;
const int POMO_HIT_R = 78;                          // tap / long-press area around the time
const int POMO_BAND_Y0 = 12, POMO_BAND_Y1 = 200;

const lgfx::IFont *const FONT_TIME = &lgfx::fonts::DejaVu72;
const lgfx::IFont *const FONT_POMO = &lgfx::fonts::DejaVu40;
const lgfx::IFont *const FONT_DATE = &lgfx::fonts::FreeSans12pt7b;

const RGB WHITE = {255, 255, 255};
const RGB DIM_TIME = {64, 62, 60};      // "--:--" before the first sync
const RGB SEP_COL = {52, 50, 48};       // thin dark-grey separator
const RGB GREY = {138, 138, 138};       // icons, labels, mini line
const RGB GREY_DIM = {96, 96, 96};
const RGB RING_BG = {40, 40, 40};
const RGB AMBER_SOFT = {226, 168, 72};  // focus accent
const RGB TEAL_SOFT = {96, 196, 184};   // break accent

// ASCII-safe Turkish (the built-in LovyanGFX fonts have no dotless i, s/g cedilla/breve).
const char *const MONTHS[12] = {"Ocak", "Subat", "Mart", "Nisan", "Mayis", "Haziran",
                                "Temmuz", "Agustos", "Eylul", "Ekim", "Kasim", "Aralik"};
const char *const DAYS[7] = {"Pazar", "Pazartesi", "Sali", "Carsamba", "Persembe", "Cuma", "Cumartesi"};

// ---- Pomodoro state (global: keeps running while another page is shown) ----------------------------------------------
const uint32_t POMO_DUR_MS[3] = {25UL * 60000UL, 5UL * 60000UL, 15UL * 60000UL};   // focus, break, long break
const uint8_t POMO_CYCLE = 4;                                                       // focus sessions before the long break

struct PomoState {
  uint8_t phase;       // PomoPhase
  bool running;
  bool fresh;          // nothing started since reset
  uint8_t done;        // completed focus sessions in this cycle (0..4)
  uint32_t deadline;   // millis() when the running phase ends
  uint32_t remMs;      // remaining time while paused
};
PomoState pomo = {POMO_FOCUS, false, true, 0, 0, POMO_DUR_MS[0]};

uint32_t pomoRemMs(uint32_t now) {
  if (!pomo.running) return pomo.remMs;
  int32_t d = (int32_t)(pomo.deadline - now);
  return d > 0 ? (uint32_t)d : 0;
}

void pomoReset() {
  pomo.phase = POMO_FOCUS;
  pomo.running = false;
  pomo.fresh = true;
  pomo.done = 0;
  pomo.remMs = POMO_DUR_MS[POMO_FOCUS];
}

void pomoToggle(uint32_t now) {
  if (pomo.running) {
    pomo.remMs = pomoRemMs(now);
    pomo.running = false;
  } else {
    if (pomo.remMs == 0) pomo.remMs = POMO_DUR_MS[pomo.phase];
    pomo.deadline = now + pomo.remMs;
    pomo.running = true;
    pomo.fresh = false;
  }
}

// Next phase, auto-continue. The new deadline chains off the old one (no drift); after a long stall it restarts from now.
void pomoAdvance(uint32_t now) {
  if (pomo.phase == POMO_FOCUS) {
    pomo.done++;
    pomo.phase = pomo.done >= POMO_CYCLE ? POMO_LONG : POMO_BREAK;
    audioBeep(BEEP_POMO_FOCUS_END);
  } else {
    if (pomo.phase == POMO_LONG) pomo.done = 0;
    pomo.phase = POMO_FOCUS;
    audioBeep(BEEP_POMO_BREAK_END);
  }
  uint32_t nd = pomo.deadline + POMO_DUR_MS[pomo.phase];
  if ((int32_t)(now - nd) >= 0) nd = now + POMO_DUR_MS[pomo.phase];
  pomo.deadline = nd;
}

const char *phaseLabel(uint8_t p) { return p == POMO_FOCUS ? "FOCUS" : p == POMO_BREAK ? "BREAK" : "LONG BREAK"; }
const char *phaseWord(uint8_t p) { return p == POMO_FOCUS ? "focus" : p == POMO_BREAK ? "break" : "long break"; }
RGB phaseColor(uint8_t p) { return p == POMO_FOCUS ? AMBER_SOFT : TEAL_SOFT; }

// Small grey text with extra letter spacing, centred on cx (middle of the line at y).
void spacedText(Canvas &c, const char *s, int cx, int y, const lgfx::IFont *font, int spacing, RGB col) {
  int n = (int)strlen(s);
  char one[2] = {0, 0};
  int total = 0;
  for (int i = 0; i < n; i++) { one[0] = s[i]; total += c.textW(one, font) + (i ? spacing : 0); }
  int x = cx - total / 2;
  for (int i = 0; i < n; i++) {
    one[0] = s[i];
    c.text(one, x, y, font, lgfx::middle_left, col);
    x += c.textW(one, font) + spacing;
  }
}

void fmtMMSS(char *buf, size_t n, int sec) {
  if (sec < 0) sec = 0;
  snprintf(buf, n, "%02d:%02d", sec / 60, sec % 60);
}

// Stopwatch glyph (clock view: "go to timer").
void iconStopwatch(Canvas &c, int cx, int cy, RGB col) {
  c.donut(cx, cy + 2, 10, 8, col);
  c.rect(cx - 4, cy - 12, 8, 2, col);      // top cap
  c.rect(cx - 1, cy - 10, 2, 3, col);      // stem
  c.wline(cx, cy + 2, cx + 4, cy - 3, 1.0f, col);   // hand
}
// Plain clock glyph (pomodoro view: "back to clock").
void iconClock(Canvas &c, int cx, int cy, RGB col) {
  c.donut(cx, cy, 11, 9, col);
  c.wline(cx, cy, cx, cy - 6, 1.0f, col);
  c.wline(cx, cy, cx + 5, cy + 2, 1.0f, col);
}

bool miniVisible(bool running, bool fresh) { return running || !fresh; }
}  // namespace

void clockPageTick(uint32_t nowMs) {
  if (pomo.running && (int32_t)(nowMs - pomo.deadline) >= 0) pomoAdvance(nowMs);
}

ClockPage::ClockPage() {
  cur_ = {};
  lastPushed_ = {};
  pomoView_ = false;
  pressed_ = downId_ = -1;
  armed_ = false;
}

void ClockPage::sample() {
  time_t t = time(nullptr);
  Snap n = {};
  n.valid = true;
  n.synced = t > 1700000000;   // after Nov 2023 = SNTP delivered (epoch 0 / 1970 before)
  if (n.synced) {
    struct tm tmv;
    localtime_r(&t, &tmv);
    n.hh = (int8_t)tmv.tm_hour; n.mm = (int8_t)tmv.tm_min; n.ss = (int8_t)tmv.tm_sec;
    n.day = (int8_t)tmv.tm_mday; n.mon = (int8_t)tmv.tm_mon; n.wday = (int8_t)tmv.tm_wday;
  }
  uint32_t now = millis();
  n.pomoView = pomoView_;
  n.running = pomo.running;
  n.fresh = pomo.fresh;
  n.phase = pomo.phase;
  n.done = pomo.done;
  n.remSec = (int16_t)((pomoRemMs(now) + 999) / 1000);
  n.pressed = pressed_;
  cur_ = n;
}

void ClockPage::update(float dt) {
  (void)dt;
  sample();
}

int ClockPage::hitTest(int x, int y) const {
  if (x >= ICON_HIT_X0 && x < ICON_HIT_X1 && y >= ICON_HIT_Y0) return 0;
  if (pomoView_) {
    int dx = x - RING_CX, dy = y - RING_CY;
    if (dx * dx + dy * dy < POMO_HIT_R * POMO_HIT_R) return 1;
  }
  return -1;
}

void ClockPage::onTouchDown(int x, int y) {
  downId_ = (int8_t)hitTest(x, y);
  armed_ = touchArmed && downId_ >= 0;   // Pager: false right after a swipe settled
}
void ClockPage::onTouchMove(int x, int y) { pressed_ = (armed_ && hitTest(x, y) == downId_) ? downId_ : -1; }
void ClockPage::onTap(int x, int y) {
  bool ok = armed_ && downId_ >= 0 && hitTest(x, y) == downId_;
  int id = downId_;
  armed_ = false;
  pressed_ = -1;
  if (!ok) return;
  if (id == 0) {
    pomoView_ = !pomoView_;
    lastPushed_.valid = false;           // repaint the whole page
  } else if (id == 1) {
    pomoToggle(millis());
  }
}
void ClockPage::onLongPress(int x, int y) {
  (void)x; (void)y;
  if (!armed_ || !pomoView_ || downId_ != 1) return;
  armed_ = false;                        // the release must not also count as a tap
  pressed_ = -1;
  pomoReset();
}

void ClockPage::dirtyBand(int &y0, int &y1) {
  const Snap &a = cur_, &b = lastPushed_;
  y0 = SCREEN_H; y1 = -1;
  auto add = [&](int p0, int p1) { if (p0 < y0) y0 = p0; if (p1 > y1) y1 = p1; };
  if (!b.valid || a.pomoView != b.pomoView) {
    add(0, SCREEN_H - 1);
  } else if (a.pomoView) {
    if (a.running != b.running || a.fresh != b.fresh || a.phase != b.phase || a.done != b.done || a.remSec != b.remSec) add(POMO_BAND_Y0, POMO_BAND_Y1);
  } else {
    if (a.synced != b.synced || a.hh != b.hh || a.mm != b.mm || a.day != b.day || a.mon != b.mon) add(BAND_MAIN_Y0, BAND_MAIN_Y1);
    bool va = miniVisible(a.running, a.fresh), vb = miniVisible(b.running, b.fresh);
    if (va != vb || (va && (a.running != b.running || a.phase != b.phase || a.remSec != b.remSec))) add(MINI_BAND_Y0, MINI_BAND_Y1);
  }
  if ((a.pressed == 0) != (b.pressed == 0)) add(ICON_BAND_Y0, ICON_BAND_Y1);
  if (y1 < 0) return;                    // nothing to push
  lastPushed_ = cur_;
}

void ClockPage::renderClock(Canvas &c) {
  const Snap &n = cur_;
  char buf[40];
  if (n.synced) snprintf(buf, sizeof(buf), "%02d:%02d", n.hh, n.mm);
  else snprintf(buf, sizeof(buf), "--:--");
  if (c.visibleY(TIME_BASE_Y - 60, TIME_BASE_Y + 16))
    c.text(buf, 160, TIME_BASE_Y, FONT_TIME, lgfx::baseline_center, n.synced ? WHITE : DIM_TIME);

  if (c.visibleY(SEP_Y, SEP_Y + 1)) c.rect(160 - SEP_HALF, SEP_Y, 2 * SEP_HALF, 1, SEP_COL);

  if (n.synced && c.visibleY(DATE_Y - 14, DATE_Y + 14)) {
    snprintf(buf, sizeof(buf), "%d %s %s", n.day, MONTHS[n.mon % 12], DAYS[n.wday % 7]);
    c.text(buf, 160, DATE_Y, FONT_DATE, lgfx::middle_center, WHITE);
  }

  // tiny remaining-time line while a Pomodoro is running / paused
  if (miniVisible(n.running, n.fresh) && c.visibleY(MINI_Y - 10, MINI_Y + 10)) {
    char t[12];
    fmtMMSS(t, sizeof(t), n.remSec);
    snprintf(buf, sizeof(buf), "%s %s", t, phaseWord(n.phase));
    int w = c.textW(buf, UI_FONT_S) + 12;
    int x0 = 160 - w / 2;
    RGB ac = phaseColor(n.phase);
    if (n.running) c.circle(x0 + 3, MINI_Y, 3, ac);
    else c.ring(x0 + 3, MINI_Y, 3, GREY_DIM);
    c.text(buf, x0 + 12, MINI_Y, UI_FONT_S, lgfx::middle_left, n.running ? GREY : GREY_DIM);
  }

  if (c.visibleY(ICON_CY - 14, ICON_CY + 14)) iconStopwatch(c, ICON_CX, ICON_CY, n.pressed == 0 ? WHITE : GREY);
}

void ClockPage::renderPomo(Canvas &c) {
  const Snap &n = cur_;
  RGB ac = phaseColor(n.phase);
  bool dim = !n.running;
  RGB ringCol = dim ? uiMix(RING_BG, ac, 0.35f) : ac;
  float total = (float)(POMO_DUR_MS[n.phase] / 1000UL);
  float frac = total > 0 ? (float)n.remSec / total : 0.0f;
  if (frac > 1.0f) frac = 1.0f;

  if (c.visibleY(RING_CY - RING_RO - 1, RING_CY + RING_RO + 1)) {
    c.donut(RING_CX, RING_CY, RING_RO, RING_RI, RING_BG);
    if (frac >= 0.999f) {
      c.donut(RING_CX, RING_CY, RING_RO, RING_RI, ringCol);
    } else if (frac > 0.002f) {
      // LovyanGFX arcs: 0 deg = 3 o'clock, clockwise. Start at 12 o'clock (270) and sweep the remaining fraction.
      c.s->fillArc(RING_CX + c.ox, RING_CY + c.oy, RING_RO, RING_RI, 270.0f, 270.0f + 360.0f * frac,
                   c.s->color888(ringCol.r, ringCol.g, ringCol.b));
    }
  }

  if (c.visibleY(RING_CY - 46, RING_CY - 34)) spacedText(c, phaseLabel(n.phase), RING_CX, RING_CY - 40, UI_FONT_S, 3, GREY);

  char buf[12];
  fmtMMSS(buf, sizeof(buf), n.remSec);
  if (c.visibleY(RING_CY - 16, RING_CY + 20)) c.text(buf, RING_CX, RING_CY + 15, FONT_POMO, lgfx::baseline_center, WHITE);

  if (!n.running && c.visibleY(RING_CY + 34, RING_CY + 52))
    c.text(n.fresh ? "tap to start" : "paused", RING_CX, RING_CY + 42, UI_FONT_S, lgfx::middle_center, GREY_DIM);

  const int DOT_Y = RING_CY + 62;
  if (c.visibleY(DOT_Y - 6, DOT_Y + 6)) {
    RGB dotOff = {52, 52, 52};
    for (int i = 0; i < POMO_CYCLE; i++) {
      int x = RING_CX + (i * 2 - 3) * 8;
      if (i < n.done) c.circle(x, DOT_Y, 4, ringCol);
      else if (i == n.done && n.phase == POMO_FOCUS) { c.circle(x, DOT_Y, 4, dotOff); c.ring(x, DOT_Y, 4, ringCol); }
      else c.circle(x, DOT_Y, 4, dotOff);
    }
  }

  if (c.visibleY(ICON_CY - 14, ICON_CY + 14)) iconClock(c, ICON_CX, ICON_CY, n.pressed == 0 ? WHITE : GREY);
}

void ClockPage::render(const Strip &st) {
  Canvas c;
  if (!c.begin(st, composeXOff)) return;
  c.fill(UI_BG);
  if (cur_.pomoView) renderPomo(c);
  else renderClock(c);
  c.end();
}
