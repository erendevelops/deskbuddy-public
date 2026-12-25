#include "screen_deck.h"
#include <Arduino.h>
#include <math.h>
#include "screen_menu.h"
#include "net.h"

namespace {
const int N = 3;
const int ICON = 76, COL_W = 104, ICON_Y = 70, LABEL_GAP = 8, LABEL_H = 16;
const float TOAST_SECONDS = 1.6f;
const char *const NAMES[N] = {"Claude", "Instagram", "Spotify"};
const char *const TITLES[N] = {"Claude", "Instagram", "Spotify"};
inline int colCx(int i) { return 160 + (i - 1) * 104; }   // icon centres: 56 / 160 / 264

// Claude sunburst: 12 tapered rays of uneven length, thick near the centre, round tips.
void logoClaude(Canvas &c, int cx, int cy, RGB col) {
  static const int LEN[12] = {29, 21, 27, 19, 29, 23, 26, 20, 29, 22, 27, 20};
  for (int i = 0; i < 12; i++) {
    float a = (i * 30 + 8) * 0.0174533f;
    float ca = cosf(a), sa = -sinf(a);
    int l = LEN[i], m = l * 55 / 100;
    c.wline(cx + (int)(ca * 3), cy + (int)(sa * 3), cx + (int)(ca * m), cy + (int)(sa * m), 3.3f, col);
    c.wline(cx + (int)(ca * m), cy + (int)(sa * m), cx + (int)(ca * l), cy + (int)(sa * l), 2.0f, col);
  }
  c.circle(cx, cy, 6, col);
}
// Instagram camera glyph: rounded square outline, lens ring, flash dot.
void logoInsta(Canvas &c, int cx, int cy, RGB col) {
  c.rrectLine(cx - 19, cy - 19, 38, 38, 11, 3, col);
  c.donut(cx, cy, 10, 7, col);
  c.circle(cx + 11, cy - 11, 3, col);
}
// Instagram gradient tile: yellow (bottom-left) -> orange -> pink -> purple -> blue (top-right).
RGB instaAt(float t, float br) {
  static const RGB S[5] = {{254, 218, 117}, {250, 126, 30}, {214, 41, 118}, {150, 47, 191}, {79, 91, 213}};
  static const float P[5] = {0.0f, 0.30f, 0.55f, 0.78f, 1.0f};
  int k = 0;
  while (k < 3 && t > P[k + 1]) k++;
  RGB m = uiMix(S[k], S[k + 1], (t - P[k]) / (P[k + 1] - P[k]));
  return uiMix(m, {255, 255, 255}, br);
}
void instaTile(Canvas &c, int x, int y, int w, int h, int r, float br) {
  const int SEG = 4;
  for (int row = 0; row < h; row++) {
    if (!c.visibleY(y + row, y + row + 1)) continue;
    int d = row < r ? r - row : (row >= h - r ? row - (h - 1 - r) : 0);
    int inset = 0;
    if (d > 0) {
      float dd = (float)d - 0.5f, q = (float)r * r - dd * dd;
      inset = r - (int)(q > 0 ? sqrtf(q) + 0.5f : 0.0f);
    }
    float ty = 1.0f - (float)row / (float)(h - 1);
    for (int sx = inset; sx < w - inset; sx += SEG) {
      int sw = SEG;
      if (sx + sw > w - inset) sw = w - inset - sx;
      float t = ((float)(sx + sw / 2) / (float)w + ty) * 0.5f;
      c.rect(x + sx, y + row, sw, 1, instaAt(t, br));
    }
  }
}
// Spotify: green disc with three black upward-convex bars, centred on the vertical axis.
void logoSpotify(Canvas &c, int cx, int cy, RGB disc, RGB bars) {
  c.circle(cx, cy, 30, disc);
  // Each arc: half-span 30 deg centred on 90 deg (straight up), so its midpoint sits on x = cx.
  // r = 2*halfWidth (sin30 = 0.5); arc centre y = apexY + r. Group centre ~3 px above the disc centre.
  c.arc(cx, cy - 14 + 42, 42, 60, 120, 3.5f, bars);   // apex cy-14, half-width 21
  c.arc(cx, cy - 3 + 36, 36, 60, 120, 3.0f, bars);    // apex cy-3,  half-width 18
  c.arc(cx, cy + 8 + 29, 29, 60, 120, 2.5f, bars);    // apex cy+8,  half-width 14.5
}
}  // namespace

DeckPage::DeckPage() {
  pressed_ = downId_ = -1;
  armed_ = false;
  for (float &h : hl_) h = 0;
  toast_ = 0;
  toastSlot_ = 0;
}

int DeckPage::hitTest(int x, int y) const {
  for (int i = 0; i < N; i++)
    if (x >= colCx(i) - COL_W / 2 && x < colCx(i) + COL_W / 2 && y >= ICON_Y - 6 && y < ICON_Y + ICON + LABEL_GAP + LABEL_H + 6) return i;
  return -1;
}

void DeckPage::onTouchDown(int x, int y) {
  downId_ = hitTest(x, y);
  armed_ = touchArmed && downId_ >= 0;   // Pager: false right after a swipe settled
}
void DeckPage::onTouchMove(int x, int y) { pressed_ = (armed_ && hitTest(x, y) == downId_) ? downId_ : -1; }
void DeckPage::onTouchUp() { pressed_ = -1; }
void DeckPage::onHide() { pressed_ = downId_ = -1; armed_ = false; toast_ = 0; }
void DeckPage::onTap(int x, int y) {
  int i = hitTest(x, y);
  bool ok = armed_ && i >= 0 && i == downId_;
  armed_ = false;
  if (!ok) return;
  hl_[i] = 1.0f;
  if (netPcConnected()) { netDeckEvent((uint8_t)i); toastSlot_ = i; }
  else toastSlot_ = -1;
  toast_ = TOAST_SECONDS;
}

void DeckPage::update(float dt) {
  if (dt > 0.1f) dt = 0.1f;
  float k = dt * 18.0f;
  if (k > 1) k = 1;
  for (int i = 0; i < N; i++) {
    float t = (i == pressed_) ? 1.0f : 0.0f;
    hl_[i] += (t - hl_[i]) * k;
    if (fabsf(hl_[i] - t) < 0.01f) hl_[i] = t;
  }
  if (toast_ > 0) { toast_ -= dt; if (toast_ < 0) toast_ = 0; }
}

void DeckPage::render(const Strip &st) {
  Canvas c;
  if (!c.begin(st, composeXOff)) return;
  const RGB WHITE = {255, 255, 255}, BLACK = {0, 0, 0};
  c.fill(BLACK);
  for (int i = 0; i < N; i++) {
    float p = hl_[i];
    int inset = (int)(4.0f * p + 0.5f);
    int cx = colCx(i), cy = ICON_Y + ICON / 2;
    int x = cx - ICON / 2 + inset, y = ICON_Y + inset, w = ICON - 2 * inset;
    float br = 0.16f * p;   // brighten while pressed
    if (c.visibleY(y, y + w)) {
      if (i == 0) {
        c.rrect(x, y, w, w, 18, uiMix({217, 119, 87}, WHITE, br));
        logoClaude(c, cx, cy, uiMix({255, 245, 234}, WHITE, br));
      } else if (i == 1) {
        instaTile(c, x, y, w, w, 18, br);
        logoInsta(c, cx, cy, WHITE);
      } else {
        c.rrect(x, y, w, w, 18, uiMix({0, 0, 0}, WHITE, br));
        logoSpotify(c, cx, cy, uiMix({29, 185, 84}, WHITE, br), {0, 0, 0});
      }
    }
    int ly = ICON_Y + ICON + LABEL_GAP + LABEL_H / 2;
    if (c.visibleY(ly - 10, ly + 10)) c.text(TITLES[i], cx, ly, UI_FONT_S, lgfx::middle_center, WHITE);
  }
  if (toast_ > 0) {
    float a = toast_ > TOAST_SECONDS - 0.15f ? (TOAST_SECONDS - toast_) / 0.15f : (toast_ < 0.3f ? toast_ / 0.3f : 1.0f);
    int ty = 202 + (int)((1.0f - a) * 8);
    if (c.visibleY(ty, ty + 30)) {
      c.rrect(30, ty, 260, 30, 15, uiMix(BLACK, UI_AMBER, a));
      char b[40];
      if (toastSlot_ >= 0) snprintf(b, sizeof(b), "Opening %s...", NAMES[toastSlot_]);
      else snprintf(b, sizeof(b), "Start pc_mic.py on your PC");
      c.text(b, 160, ty + 15, UI_FONT_S, lgfx::middle_center, UI_BG);
    }
  }
  c.end();
}
