#include "eyes.h"
#include "screen_menu.h"
#include <Arduino.h>
#include <math.h>
#include <string.h>
#include "settings.h"
#include "touch.h"

const lgfx::IFont *const UI_FONT_S = &lgfx::fonts::FreeSans9pt7b;
const lgfx::IFont *const UI_FONT_M = &lgfx::fonts::FreeSansBold12pt7b;
const lgfx::IFont *const UI_FONT_L = &lgfx::fonts::FreeSansBold18pt7b;

// ============================== Canvas ==============================
bool Canvas::begin(const Strip &st, int pageXOff) {
  c0 = pageXOff - st.xOff;
  s = displaySpriteFor(st.px - c0);
  cw = st.w;
  ox = pageXOff;
  oy = -st.y0;
  if (!s) return false;
  s->setClipRect(c0, 0, cw, st.h);
  return true;
}
void Canvas::end() {
  if (s) s->clearClipRect();
}
static inline uint32_t col(const Canvas &c, RGB v) { return c.s->color888(v.r, v.g, v.b); }
void Canvas::fill(RGB c) { s->fillRect(c0, 0, cw, 40, col(*this, c)); }
void Canvas::rect(int x, int y, int w, int h, RGB c) { s->fillRect(x + ox, y + oy, w, h, col(*this, c)); }
void Canvas::rrect(int x, int y, int w, int h, int r, RGB c) { s->fillRoundRect(x + ox, y + oy, w, h, r, col(*this, c)); }
void Canvas::circle(int x, int y, int r, RGB c) { s->fillCircle(x + ox, y + oy, r, col(*this, c)); }
void Canvas::ring(int x, int y, int r, RGB c) { s->drawCircle(x + ox, y + oy, r, col(*this, c)); }
void Canvas::line(int x0, int y0, int x1, int y1, RGB c) { s->drawLine(x0 + ox, y0 + oy, x1 + ox, y1 + oy, col(*this, c)); }
void Canvas::tri(int x0, int y0, int x1, int y1, int x2, int y2, RGB c) {
  s->fillTriangle(x0 + ox, y0 + oy, x1 + ox, y1 + oy, x2 + ox, y2 + oy, col(*this, c));
}
void Canvas::text(const char *str, int x, int y, const lgfx::IFont *font, int datum, RGB c) {
  s->setFont(font);
  s->setTextDatum((lgfx::textdatum_t)datum);
  s->setTextColor(col(*this, c));
  s->drawString(str, x + ox, y + oy);
}
void Canvas::wline(int x0, int y0, int x1, int y1, float halfW, RGB c) {
  s->drawWideLine(x0 + ox, y0 + oy, x1 + ox, y1 + oy, halfW, lgfx::rgb888_t(c.r, c.g, c.b));
}
void Canvas::arc(int cx, int cy, int r, float a0, float a1, float halfW, RGB c) {
  const float D2R = 0.0174533f;
  int n = (int)((a1 - a0) / 12.0f);
  if (n < 1) n = 1;
  float px = cx + r * cosf(a0 * D2R), py = cy - r * sinf(a0 * D2R);
  for (int i = 1; i <= n; i++) {
    float a = a0 + (a1 - a0) * i / n;
    float x = cx + r * cosf(a * D2R), y = cy - r * sinf(a * D2R);
    wline((int)floorf(px + 0.5f), (int)floorf(py + 0.5f), (int)floorf(x + 0.5f), (int)floorf(y + 0.5f), halfW, c);
    px = x; py = y;
  }
}
void Canvas::donut(int x, int y, int rOut, int rIn, RGB c) { s->fillArc(x + ox, y + oy, rOut, rIn, 0.0f, 360.0f, col(*this, c)); }
void Canvas::rrectLine(int x, int y, int w, int h, int r, int thick, RGB c) {
  uint32_t k = col(*this, c);
  for (int i = 0; i < thick; i++) s->drawRoundRect(x + ox + i, y + oy + i, w - 2 * i, h - 2 * i, r > i ? r - i : 0, k);
}
void Canvas::vgrad(int x, int y, int w, int h, int r, RGB top, RGB mid, RGB bot) {
  for (int row = 0; row < h; row++) {
    int sy = y + row + oy;
    if (sy < 0 || sy >= 40) continue;
    float t = (float)row / (float)(h - 1);
    RGB k = t < 0.55f ? uiMix(top, mid, t / 0.55f) : uiMix(mid, bot, (t - 0.55f) / 0.45f);
    int d = row < r ? r - row : (row >= h - r ? row - (h - 1 - r) : 0);  // distance into the corner band
    int inset = 0;
    if (d > 0) {
      float dd = (float)d - 0.5f;
      float q = (float)r * r - dd * dd;
      inset = r - (int)(q > 0 ? sqrtf(q) + 0.5f : 0.0f);
    }
    s->drawFastHLine(x + ox + inset, sy, w - 2 * inset, col(*this, k));
  }
}
void Canvas::textFit(const char *str, int x, int y, const lgfx::IFont *font, int datum, int maxW, RGB c) {
  s->setFont(font);
  s->setTextSize(1.0f);
  int w = s->textWidth(str);
  float sc = w > maxW ? (float)maxW / (float)w : 1.0f;
  s->setTextSize(sc);
  s->setTextDatum((lgfx::textdatum_t)datum);
  s->setTextColor(col(*this, c));
  s->drawString(str, x + ox, y + oy);
  s->setTextSize(1.0f);
}
int Canvas::textW(const char *str, const lgfx::IFont *font) {
  s->setFont(font);
  return s->textWidth(str);
}

// ============================== Menu ==============================
static MenuHooks hooks = {};
static char wifiText[48] = "WiFi: offline";
static char aiText[96] = "AI: -";

void menuSetHooks(const MenuHooks &h) { hooks = h; }
void menuSetStatus(const char *wifi, const char *ai) {
  if (wifi) { strncpy(wifiText, wifi, sizeof(wifiText) - 1); wifiText[sizeof(wifiText) - 1] = 0; }
  if (ai) { strncpy(aiText, ai, sizeof(aiText) - 1); aiText[sizeof(aiText) - 1] = 0; }
}

namespace {
enum Row { R_VOLUME, R_EYES, R_SLEEP, R_FLIP, R_RECAL, R_NET, R_ABOUT, R_COUNT };
// Cards are 12 px apart (dead space); hit zones are exactly the visible controls.
const int ROW_Y[R_COUNT] = {44, 126, 226, 326, 394, 462, 550};
const int ROW_H[R_COUNT] = {70, 88, 88, 56, 56, 76, 44};
const int CONTENT_H = 606;
const int SCROLL_MAX = CONTENT_H - SCREEN_H;
const int CARD_X = 8, CARD_W = 304;
// volume buttons: 56x46, 16 px apart
const int VBTN_X[2] = {176, 248}, VBTN_W = 56, VBTN_H = 46, VBTN_DY = 12;
// sleep chips: 48x36, 10 px apart
const int CHIP_X0 = 20, CHIP_STEP = 58, CHIP_W = 48, CHIP_H = 36, CHIP_DY = 42;
// eye colour swatches: 36 px discs, 10 px apart (266 px wide, centred in the 304 px card)
const int SW_X0 = 27, SW_STEP = 46, SW_D = 36, SW_DY = 42;
const int SLEEP_OPTS[5] = {0, 1, 5, 15, 30};
const float CONFIRM_S = 3.0f;      // confirmation window
const float CONFIRM_ARM_S = 0.35f; // a second tap this soon after the first is ignored
inline int hid(int row, int part) { return row * 8 + part; }
inline bool inRect(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }
inline RGB tint(RGB accent, float a) { return uiMix(UI_CARD, accent, a); }

void iconDisc(Canvas &c, int cx, int cy, RGB accent) { c.circle(cx, cy, 16, tint(accent, 0.28f)); }

void iconSpeaker(Canvas &c, int cx, int cy, RGB a) {
  c.rect(cx - 10, cy - 4, 5, 8, a);
  c.tri(cx - 5, cy - 4, cx + 2, cy - 10, cx + 2, cy + 10, a);
  c.tri(cx - 5, cy - 4, cx - 5, cy + 4, cx + 2, cy + 10, a);
  c.arc(cx + 2, cy, 6, -45, 45, 1.2f, a);
  c.arc(cx + 2, cy, 11, -45, 45, 1.2f, a);
}
void iconEye(Canvas &c, int cx, int cy, RGB a) {
  RGB disc = tint(a, 0.28f);
  c.circle(cx, cy, 10, a);                       // eye almond: disc with flattened lids
  c.rect(cx - 11, cy - 11, 23, 5, disc);
  c.rect(cx - 11, cy + 7, 23, 5, disc);
  c.circle(cx, cy, 5, disc);                     // iris ring
  c.circle(cx, cy, 3, a);                        // pupil
}
void iconMoon(Canvas &c, int cx, int cy, RGB a) {
  RGB disc = tint(a, 0.28f);
  c.circle(cx - 1, cy, 9, a);
  c.circle(cx + 4, cy - 3, 8, disc);
  c.circle(cx + 7, cy + 7, 1, a);
}
void arrowArc(Canvas &c, int cx, int cy, int r, float a0, float a1, RGB col) {
  c.arc(cx, cy, r, a0, a1, 1.4f, col);
  const float D2R = 0.0174533f;
  float ca = cosf(a1 * D2R), sa = sinf(a1 * D2R);
  float px = cx + r * ca, py = cy - r * sa;
  float dx = -sa, dy = -ca;     // direction of travel (increasing angle)
  float rx = ca, ry = -sa;      // radial
  c.tri((int)(px + dx * 5), (int)(py + dy * 5), (int)(px + rx * 4.5f), (int)(py + ry * 4.5f), (int)(px - rx * 4.5f), (int)(py - ry * 4.5f), col);
}
void iconRotate(Canvas &c, int cx, int cy, RGB a) {
  arrowArc(c, cx, cy, 8, 25, 150, a);
  arrowArc(c, cx, cy, 8, 205, 330, a);
}
void iconCross(Canvas &c, int cx, int cy, RGB a) {
  c.donut(cx, cy, 8, 6, a);
  c.rect(cx - 12, cy, 7, 1, a); c.rect(cx + 6, cy, 7, 1, a);
  c.rect(cx, cy - 12, 1, 7, a); c.rect(cx, cy + 6, 1, 7, a);
  c.circle(cx, cy, 1, a);
}
void iconWifi(Canvas &c, int cx, int cy, RGB a) {
  c.circle(cx, cy + 8, 2, a);
  for (int i = 0; i < 3; i++) c.arc(cx, cy + 8, 6 + i * 5, 48, 132, 1.2f, a);
}
void iconInfo(Canvas &c, int cx, int cy, RGB a) {
  c.circle(cx, cy - 8, 2, a);
  c.rrect(cx - 2, cy - 3, 4, 12, 1, a);
}
}  // namespace

MenuPage::MenuPage() {
  scroll_ = vel_ = scrollStart_ = 0;
  scrolling_ = false;
  pressId_ = downId_ = -1;
  armed_ = false;
  confirmRow_ = -1;
  confirmT_ = 0;
  for (float &h : hl_) h = 0;
  dirtyTimer_ = 0;
  dirty_ = false;
}

void MenuPage::markDirty() { dirty_ = true; dirtyTimer_ = 0; }

void MenuPage::onHide() {
  pressId_ = downId_ = -1;
  armed_ = false;
  confirmRow_ = -1;
  guard_.reset();
  if (dirty_) { settingsSave(); dirty_ = false; }
}

int MenuPage::hitTest(int sx, int sy) const {
  int cy = sy + (int)(scroll_ + 0.5f);
  if (sx < CARD_X || sx >= CARD_X + CARD_W) return -1;
  for (int r = 0; r < R_COUNT; r++) {
    int y = ROW_Y[r];
    switch (r) {
      case R_VOLUME:
        for (int b = 0; b < 2; b++) if (inRect(sx, cy, VBTN_X[b], y + VBTN_DY, VBTN_W, VBTN_H)) return hid(r, 1 + b);
        break;
      case R_EYES:
        for (int i = 0; i < DragonEyes::NCOLORS; i++) if (inRect(sx, cy, SW_X0 + i * SW_STEP, y + SW_DY, SW_D, SW_D)) return hid(r, 1 + i);
        break;
      case R_SLEEP:
        for (int i = 0; i < 5; i++) if (inRect(sx, cy, CHIP_X0 + i * CHIP_STEP, y + CHIP_DY, CHIP_W, CHIP_H)) return hid(r, 1 + i);
        break;
      case R_FLIP:
      case R_RECAL:
        if (inRect(sx, cy, CARD_X, y, CARD_W, ROW_H[r])) return hid(r, 0);
        break;
      default: break;
    }
  }
  return -1;
}

void MenuPage::onTouchDown(int x, int y) {
  guard_.down();                      // evaluated against the last busy frame (scroll / coasting)
  armed_ = touchArmed && guard_.tapAllowed();
  vel_ = 0;                           // a touch while coasting only stops the scroll
  downId_ = hitTest(x, y);
  if (downId_ < 0) armed_ = false;
}
void MenuPage::onTouchMove(int x, int y) {
  if (scrolling_) return;
  pressId_ = (armed_ && downId_ >= 0 && hitTest(x, y) == downId_) ? downId_ : -1;
}
void MenuPage::onTouchUp() { pressId_ = -1; }

void MenuPage::onTap(int x, int y) {
  int id = hitTest(x, y);
  bool ok = armed_ && guard_.tapAllowed() && !scrolling_ && id >= 0 && id == downId_;
  armed_ = false;
  if (!ok) return;
  hl_[id] = 1.0f;
  int row = id / 8;
  if (confirmRow_ >= 0 && confirmRow_ != row) confirmRow_ = -1;   // tapping elsewhere cancels the prompt
  act(id);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

void MenuPage::act(int id) {
  int row = id / 8, part = id % 8;
  switch (row) {
    case R_VOLUME: {
      int v = g_set.volume;
      int step = v < 10 ? 1 : (v < 30 ? 5 : 10);   // fine steps when quiet
      if (part == 1) { v -= (v <= 10 ? 1 : (v <= 30 ? 5 : 10)); }
      else v += step;
      g_set.volume = (uint8_t)clampi(v, 1, 100);
      if (hooks.onVolume) hooks.onVolume(g_set.volume);
      markDirty();
      break;
    }
    case R_EYES:
      g_set.eyeColor = (uint8_t)clampi(part - 1, 0, DragonEyes::NCOLORS - 1);
      if (hooks.onEyeColor) hooks.onEyeColor(g_set.eyeColor);
      markDirty();
      break;
    case R_SLEEP:
      g_set.sleepMin = (uint8_t)SLEEP_OPTS[clampi(part - 1, 0, 4)];
      if (hooks.onSleep) hooks.onSleep(g_set.sleepMin);
      markDirty();
      break;
    case R_FLIP:
    case R_RECAL:
      if (confirmRow_ != row) { confirmRow_ = row; confirmT_ = 0; break; }   // first tap: ask
      if (confirmT_ < CONFIRM_ARM_S) break;                                  // too soon: ignore
      confirmRow_ = -1;
      if (row == R_FLIP) {
        uiSetRotation(g_set.rotation == ROTATION_DEFAULT ? ROTATION_FLIPPED : ROTATION_DEFAULT);
        dirty_ = false;  // uiSetRotation already saved everything
      } else {
        if (hooks.onRecalibrate) hooks.onRecalibrate();
        else runTouchCalibration();
        pressId_ = -1;
      }
      break;
    default: break;
  }
}

void MenuPage::onVDrag(int phase, float dy, float vy) {
  if (phase == 0) {
    scrolling_ = true; pressId_ = -1; armed_ = false; guard_.cancel(); scrollStart_ = scroll_; vel_ = 0;
  } else if (phase == 1) {
    float s = scrollStart_ - dy;
    if (s < 0) s *= 0.35f;
    else if (s > SCROLL_MAX) s = SCROLL_MAX + (s - SCROLL_MAX) * 0.35f;
    scroll_ = s;
  } else {
    scrolling_ = false;
    vel_ = -vy;
  }
}

void MenuPage::update(float dt) {
  if (dt > 0.1f) dt = 0.1f;
  bool busy = scrolling_ || vel_ != 0 || scroll_ < 0 || scroll_ > SCROLL_MAX;
  guard_.tick(dt, busy);
  float k = dt * 16.0f;
  if (k > 1) k = 1;
  for (int i = 0; i < 64; i++) {
    float t = (i == pressId_) ? 1.0f : 0.0f;
    hl_[i] += (t - hl_[i]) * k;
    if (fabsf(hl_[i] - t) < 0.01f) hl_[i] = t;
  }
  if (confirmRow_ >= 0) {
    confirmT_ += dt;
    if (confirmT_ >= CONFIRM_S) confirmRow_ = -1;
  }
  if (!scrolling_) {
    if (scroll_ < 0 || scroll_ > SCROLL_MAX) {
      float target = scroll_ < 0 ? 0.0f : (float)SCROLL_MAX;
      float kk = dt * 12.0f;
      if (kk > 1) kk = 1;
      scroll_ += (target - scroll_) * kk;
      if (fabsf(scroll_ - target) < 0.3f) scroll_ = target;
      vel_ = 0;
    } else if (vel_ != 0) {
      scroll_ += vel_ * dt;
      vel_ *= expf(-3.5f * dt);
      if (fabsf(vel_) < 8) vel_ = 0;
      if (scroll_ < 0) { scroll_ = 0; vel_ = 0; }
      if (scroll_ > SCROLL_MAX) { scroll_ = SCROLL_MAX; vel_ = 0; }
    }
  }
  if (dirty_) {
    dirtyTimer_ += dt;
    if (dirtyTimer_ > 1.5f) { settingsSave(); dirty_ = false; }
  }
}

static void truncateToWidth(Canvas &c, char *buf, size_t cap, int maxW) {
  (void)cap;
  if (c.textW(buf, UI_FONT_S) <= maxW) return;
  size_t n = strlen(buf);
  while (n > 3) {
    buf[--n] = 0;
    char tmp[100];
    snprintf(tmp, sizeof(tmp), "%s...", buf);
    if (c.textW(tmp, UI_FONT_S) <= maxW) { strcpy(buf, tmp); return; }
  }
}

void MenuPage::render(const Strip &st) {
  Canvas c;
  if (!c.begin(st, composeXOff)) return;
  c.fill(UI_BG);
  int sc = (int)floorf(scroll_ + 0.5f);
  // Title header: text + a row of accent dashes
  if (c.visibleY(0 - sc, 40 - sc)) {
    c.text("Settings", 16, 17 - sc, UI_FONT_M, lgfx::middle_left, UI_CREAM);
    static const RGB *const dash[5] = {&UI_TEAL, &UI_VIOLET, &UI_ORANGE, &UI_PINK, &UI_GREEN};
    for (int i = 0; i < 5; i++) c.rrect(16 + i * 22, 33 - sc, 18, 4, 2, *dash[i]);
  }
  for (int r = 0; r < R_COUNT; r++) {
    int y = ROW_Y[r] - sc, h = ROW_H[r];
    if (!c.visibleY(y, y + h)) continue;
    int cy = y + h / 2;
    char buf[64];
    switch (r) {
      case R_VOLUME: {
        RGB a = UI_TEAL;
        c.rrect(CARD_X, y, CARD_W, h, 12, UI_CARD);
        iconDisc(c, 34, cy, a);
        iconSpeaker(c, 34, cy, a);
        c.text("Volume", 60, y + 20, UI_FONT_S, lgfx::middle_left, UI_CREAM);
        snprintf(buf, sizeof(buf), "%d", g_set.volume);
        c.text(buf, 166, y + 20, UI_FONT_S, lgfx::middle_right, a);
        c.rrect(60, y + 38, 106, 8, 4, UI_CARD2);
        int fw = (g_set.volume * 106) / 100;
        if (fw < 8) fw = 8;
        c.rrect(60, y + 38, fw, 8, 4, a);
        for (int b = 0; b < 2; b++) {
          float p = hl_[hid(R_VOLUME, 1 + b)];
          int inset = (int)(2.0f * p + 0.5f);
          int bx = VBTN_X[b] + inset, by = y + VBTN_DY + inset, bw = VBTN_W - 2 * inset, bh = VBTN_H - 2 * inset;
          c.rrect(bx, by, bw, bh, 12, uiMix(UI_CARD2, a, p));
          RGB g = uiMix(a, UI_BG, p);
          int gx = bx + bw / 2, gy = by + bh / 2;
          c.rrect(gx - 10, gy - 2, 20, 4, 2, g);
          if (b == 1) c.rrect(gx - 2, gy - 10, 4, 20, 2, g);
        }
        break;
      }
      case R_EYES: {
        RGB a = UI_GREEN;
        c.rrect(CARD_X, y, CARD_W, h, 12, UI_CARD);
        iconDisc(c, 34, y + 24, a);
        iconEye(c, 34, y + 24, a);
        c.text("Eye color", 60, y + 24, UI_FONT_S, lgfx::middle_left, UI_CREAM);
        static const char *const NAMES[DragonEyes::NCOLORS] = {"Amber", "Emerald", "Ice", "Violet", "White", "Cream"};
        c.text(NAMES[clampi(g_set.eyeColor, 0, DragonEyes::NCOLORS - 1)], 296, y + 24, UI_FONT_S, lgfx::middle_right, a);
        for (int i = 0; i < DragonEyes::NCOLORS; i++) {
          float p = hl_[hid(R_EYES, 1 + i)];
          bool sel = g_set.eyeColor == i;
          int inset = (int)(2.0f * p + 0.5f);
          int d = SW_D - 2 * inset, rr = d / 2;
          int sx = SW_X0 + i * SW_STEP + SW_D / 2, sy = y + SW_DY + SW_D / 2;
          uint8_t r8, g8, b8;
          DragonEyes::irisSwatch((uint8_t)i, r8, g8, b8);
          RGB col = {r8, g8, b8};
          if (sel) c.circle(sx, sy, SW_D / 2 + 3, UI_CREAM);              // white selection ring
          c.circle(sx, sy, rr - (sel ? 1 : 0), UI_CARD);                  // gap between ring and disc
          c.circle(sx, sy, rr - (sel ? 3 : 0), col);
          c.circle(sx, sy, 5, uiMix(col, UI_BG, 0.85f));                  // pupil hint
        }
        break;
      }
      case R_SLEEP: {
        RGB a = UI_VIOLET;
        c.rrect(CARD_X, y, CARD_W, h, 12, UI_CARD);
        iconDisc(c, 34, y + 24, a);
        iconMoon(c, 34, y + 24, a);
        c.text("Sleep after", 60, y + 24, UI_FONT_S, lgfx::middle_left, UI_CREAM);
        if (g_set.sleepMin == 0) snprintf(buf, sizeof(buf), "Off");
        else snprintf(buf, sizeof(buf), "%d min", g_set.sleepMin);
        c.text(buf, 296, y + 24, UI_FONT_S, lgfx::middle_right, a);
        for (int i = 0; i < 5; i++) {
          float p = hl_[hid(R_SLEEP, 1 + i)];
          bool sel = g_set.sleepMin == SLEEP_OPTS[i];
          int inset = (int)(2.0f * p + 0.5f);
          int bx = CHIP_X0 + i * CHIP_STEP + inset, by = y + CHIP_DY + inset, bw = CHIP_W - 2 * inset, bh = CHIP_H - 2 * inset;
          RGB fill = sel ? uiMix(a, UI_CREAM, p * 0.5f) : uiMix(UI_CARD2, a, p * 0.8f);
          c.rrect(bx, by, bw, bh, 10, fill);
          if (i == 0) snprintf(buf, sizeof(buf), "Off"); else snprintf(buf, sizeof(buf), "%d", SLEEP_OPTS[i]);
          c.text(buf, bx + bw / 2, by + bh / 2, UI_FONT_S, lgfx::middle_center, sel ? UI_BG : UI_DIM);
        }
        break;
      }
      case R_FLIP:
      case R_RECAL: {
        bool flip = r == R_FLIP;
        RGB a = flip ? UI_ORANGE : UI_PINK;
        float p = hl_[hid(r, 0)];
        bool conf = confirmRow_ == r;
        int inset = (int)(2.0f * p + 0.5f);
        RGB card = conf ? tint(UI_WARN, 0.30f) : uiMix(UI_CARD, uiMix(UI_CARD2, a, 0.25f), p);
        c.rrect(CARD_X + inset, y + inset, CARD_W - 2 * inset, h - 2 * inset, 12, card);
        iconDisc(c, 34, cy, a);
        if (flip) iconRotate(c, 34, cy, a); else iconCross(c, 34, cy, a);
        const char *name = flip ? "Flip screen" : "Recalibrate touch";
        if (conf) {
          c.text("Tap again to confirm", 60, cy - 9, UI_FONT_S, lgfx::middle_left, UI_WARN);
          c.text(name, 60, cy + 10, UI_FONT_S, lgfx::middle_left, UI_DIM);
          int bw = (int)((CARD_W - 40) * (1.0f - confirmT_ / CONFIRM_S));
          if (bw > 4) c.rrect(CARD_X + 20, y + h - 8, bw, 3, 1, UI_WARN);
        } else {
          c.text(name, 60, cy - 9, UI_FONT_S, lgfx::middle_left, UI_CREAM);
          c.text(flip ? "Turn the picture 180 deg" : "Redo the 4-point setup", 60, cy + 10, UI_FONT_S, lgfx::middle_left, UI_DIM);
        }
        break;
      }
      case R_NET: {
        bool ok = strstr(wifiText, "ok") != nullptr;
        RGB a = ok ? UI_GREEN : UI_RED;
        c.rrect(CARD_X, y, CARD_W, h, 12, UI_CARD);
        iconDisc(c, 34, y + 24, a);
        iconWifi(c, 34, y + 24, a);
        c.text("Network", 60, y + 24, UI_FONT_S, lgfx::middle_left, UI_DIM);
        strncpy(buf, wifiText, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
        truncateToWidth(c, buf, sizeof(buf), 170);
        c.text(buf, 298, y + 24, UI_FONT_S, lgfx::middle_right, a);
        c.rect(20, y + 44, 280, 1, UI_CARD2);
        char ai[100];
        strncpy(ai, aiText, sizeof(ai) - 1); ai[sizeof(ai) - 1] = 0;
        truncateToWidth(c, ai, sizeof(ai), 276);
        c.text(ai, 22, y + 60, UI_FONT_S, lgfx::middle_left, UI_CREAM);
        break;
      }
      case R_ABOUT: {
        RGB a = UI_AMBER;
        c.rrect(CARD_X, y, CARD_W, h, 12, UI_CARD);
        iconDisc(c, 34, cy, a);
        iconInfo(c, 34, cy, a);
        c.text("DragonBuddy v1", 60, cy, UI_FONT_S, lgfx::middle_left, UI_CREAM);
        break;
      }
    }
  }
  // thin scroll indicator
  if (SCROLL_MAX > 0) {
    int barH = SCREEN_H * SCREEN_H / CONTENT_H;
    float f = scroll_ / SCROLL_MAX;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    int by = 2 + (int)((SCREEN_H - barH - 4) * f);
    c.rrect(316, by, 3, barH, 1, UI_CARD2);
  }
  c.end();
}

// ============================== rotation ==============================
void uiSetRotation(uint8_t rotation) {
  if (rotation != ROTATION_DEFAULT && rotation != ROTATION_FLIPPED) return;
  g_set.rotation = rotation;
  displaySetRotation(rotation);
  touchSetRotation(rotation);  // derives the 180 deg flip of the stored calibration when needed
  settingsSave();
}

// ============================== calibration UI ==============================
namespace {
struct CalUi {
  int tx, ty;       // crosshair position (-1 = none)
  int idx;          // 0..3
  const char *msg;  // bottom message
  const char *title;
};

void drawCalStrip(Strip &s, void *ctx) {
  CalUi *u = (CalUi *)ctx;
  Canvas c;
  if (!c.begin(s, 0)) return;
  c.oy = -s.y0;
  c.fill(UI_BG);
  if (c.visibleY(100, 140)) {
    c.text(u->title, 160, 104, UI_FONT_M, lgfx::middle_center, UI_AMBER);
    c.text(u->msg, 160, 136, UI_FONT_S, lgfx::middle_center, UI_CREAM);
    char b[16];
    snprintf(b, sizeof(b), "%d / 4", u->idx + 1);
    c.text(b, 160, 160, UI_FONT_S, lgfx::middle_center, UI_DIM);
  }
  if (u->tx >= 0) {
    int x = u->tx, y = u->ty;
    c.ring(x, y, 12, UI_AMBER);
    c.ring(x, y, 11, UI_AMBER);
    c.rect(x - 20, y - 1, 40, 2, UI_AMBER);
    c.rect(x - 1, y - 20, 2, 40, UI_AMBER);
    c.circle(x, y, 2, UI_CREAM);
  }
  c.end();
}

void showCal(CalUi &u) { displayFrame(drawCalStrip, &u, 0, SCREEN_H - 1); }

bool waitRelease(uint32_t maxMs) {
  uint32_t t0 = millis(), quiet = 0;
  uint16_t rx, ry, z;
  while (millis() - t0 < maxMs) {
    if (!touchReadRaw(&rx, &ry, &z)) {
      if (++quiet >= 5) return true;
    } else quiet = 0;
    delay(8);
  }
  return false;
}

// Collect the median raw point of one deliberate press. Returns false on timeout.
bool collectTarget(CalUi &u, float *mx, float *my) {
  float xs[48], ys[48];
  int n = 0;
  bool touching = false;
  int quiet = 0;
  uint32_t t0 = millis();
  u.msg = "Press and hold the cross";
  while (millis() - t0 < 60000) {
    showCal(u);
    for (int j = 0; j < 3; j++) {
      uint16_t rx, ry, z;
      if (touchReadRaw(&rx, &ry, &z)) {
        quiet = 0; touching = true;
        if (n < 48) { xs[n] = rx; ys[n] = ry; n++; }
      } else if (touching) {
        quiet++;
      }
      delay(6);
    }
    if (touching && quiet >= 4) {  // released
      if (n < 14) { u.msg = "Hold a little longer"; n = 0; touching = false; quiet = 0; continue; }
      // drop the settling samples at both ends
      int a = 5, b = n - 5, m = b - a;
      float sx[48], sy[48];
      for (int i = 0; i < m; i++) { sx[i] = xs[a + i]; sy[i] = ys[a + i]; }
      float mnx = sx[0], mxx = sx[0], mny = sy[0], mxy = sy[0];
      for (int i = 1; i < m; i++) {
        if (sx[i] < mnx) mnx = sx[i];
        if (sx[i] > mxx) mxx = sx[i];
        if (sy[i] < mny) mny = sy[i];
        if (sy[i] > mxy) mxy = sy[i];
      }
      if (mxx - mnx > 160 || mxy - mny > 160) { u.msg = "Hold still, try again"; n = 0; touching = false; quiet = 0; continue; }
      *mx = medianOf(sx, m);
      *my = medianOf(sy, m);
      return true;
    }
  }
  return false;
}
}  // namespace

bool runTouchCalibration() {
  static const float TARGET[4][2] = {{20, 20}, {300, 20}, {300, 220}, {20, 220}};
  CalUi u = {-1, -1, 0, "", "Touch calibration"};
  for (int attempt = 0; attempt < 4; attempt++) {
    float raw[4][2];
    bool ok = true;
    for (int i = 0; i < 4 && ok; i++) {
      u.idx = i;
      u.tx = (int)TARGET[i][0];
      u.ty = (int)TARGET[i][1];
      u.msg = "Press and hold the cross";
      showCal(u);
      waitRelease(3000);
      ok = collectTarget(u, &raw[i][0], &raw[i][1]);
      if (ok) {
        u.tx = -1;
        u.msg = "Release";
        showCal(u);
        waitRelease(3000);
      }
    }
    if (!ok) return false;  // timed out: keep the old calibration
    Affine m;
    float res = 0;
    if (calibrationSolve(raw, TARGET, 4, &m, &res)) {
      g_set.cal = m;
      g_set.calRotation = g_set.rotation;
      g_set.calValid = true;
      touchSetCal(m);
      settingsSaveCal();
      Serial.printf("touch cal ok rot=%d residual=%.1fpx\n", g_set.rotation, res);
      u.tx = -1;
      u.title = "Done";
      u.msg = "Touch calibrated";
      showCal(u);
      delay(700);
      return true;
    }
    Serial.printf("touch cal rejected residual=%.1fpx\n", res);
    u.tx = -1;
    u.title = "Try again";
    u.msg = "That did not look right";
    showCal(u);
    delay(1200);
    u.title = "Touch calibration";
  }
  return false;
}

// ============================== wizard ==============================
namespace {
struct WizUi { float timeLeft01; };

void drawWizStrip(Strip &s, void *ctx) {
  WizUi *w = (WizUi *)ctx;
  Canvas c;
  if (!c.begin(s, 0)) return;
  c.fill(UI_BG);
  // arrow pointing up
  if (c.visibleY(8, 70)) {
    c.tri(160, 10, 132, 44, 188, 44, UI_AMBER);
    c.rect(150, 44, 20, 22, UI_AMBER);
  }
  if (c.visibleY(72, 120)) c.text("This side up", 160, 92, UI_FONT_L, lgfx::middle_center, UI_CREAM);
  if (c.visibleY(130, 200)) {
    c.text("Upside down? Press the BOOT button", 160, 142, UI_FONT_S, lgfx::middle_center, UI_DIM);
    c.text("on the back. Otherwise tap or wait.", 160, 164, UI_FONT_S, lgfx::middle_center, UI_DIM);
  }
  if (c.visibleY(214, 226)) {
    c.rrect(40, 216, 240, 6, 3, UI_CARD);
    int fw = (int)(240 * w->timeLeft01);
    if (fw > 6) c.rrect(40, 216, fw, 6, 3, UI_AMBER);
  }
  c.end();
}
}  // namespace

bool setupWizardNeeded() {
  pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
  return !g_set.firstBootDone || !g_set.calValid || digitalRead(PIN_BOOT_BTN) == LOW;
}

bool runSetupWizard() {
  pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
  // BOOT still held from power-on: wait for release before it can mean "flip".
  uint32_t t0 = millis();
  while (digitalRead(PIN_BOOT_BTN) == LOW && millis() - t0 < 5000) delay(10);
  delay(80);
  WizUi w = {1.0f};
  const uint32_t WAIT_MS = 6000;
  uint32_t start = millis();
  bool prevBtn = false;
  uint32_t tapReady = millis() + 700;  // ignore a finger that is still lifting
  while (true) {
    uint32_t now = millis();
    bool btn = digitalRead(PIN_BOOT_BTN) == LOW;
    if (btn && !prevBtn) {
      delay(25);
      if (digitalRead(PIN_BOOT_BTN) == LOW) {
        uiSetRotation(g_set.rotation == ROTATION_DEFAULT ? ROTATION_FLIPPED : ROTATION_DEFAULT);
        start = millis();
        tapReady = millis() + 400;
      }
    }
    prevBtn = btn;
    uint16_t rx, ry, z;
    if (now > tapReady && touchReadRaw(&rx, &ry, &z)) break;
    uint32_t el = now - start;
    if (el >= WAIT_MS) break;
    w.timeLeft01 = 1.0f - (float)el / (float)WAIT_MS;
    displayFrame(drawWizStrip, &w, 0, SCREEN_H - 1);
    delay(10);
  }
  waitRelease(3000);
  bool ok = runTouchCalibration();
  if (!ok && !g_set.calValid) {
    // Could not calibrate: leave the wizard to run again on next boot.
    return false;
  }
  g_set.firstBootDone = true;
  settingsSave();
  return true;
}
