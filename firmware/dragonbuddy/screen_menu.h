// Menu page (page 0), shared drawing helper, touch calibration UI and first-boot wizard.
// Arduino only.
#pragma once
#include <stdint.h>
#include "display.h"
#include "gfx.h"
#include "pager.h"

// ---- palette (dark, warm) ----
struct RGB { uint8_t r, g, b; };
static const RGB UI_BG    = {12, 9, 7};
static const RGB UI_CARD  = {32, 25, 19};
static const RGB UI_CARD2 = {54, 42, 30};
static const RGB UI_AMBER = {255, 176, 32};
static const RGB UI_CREAM = {245, 232, 208};
static const RGB UI_DIM   = {158, 142, 118};
static const RGB UI_RED   = {232, 92, 70};
static const RGB UI_OK    = {120, 200, 120};
// per-card accents
static const RGB UI_TEAL   = {32, 205, 196};
static const RGB UI_VIOLET = {150, 120, 255};
static const RGB UI_ORANGE = {255, 140, 50};
static const RGB UI_PINK   = {255, 95, 160};
static const RGB UI_GREEN  = {80, 210, 120};
static const RGB UI_WARN   = {255, 205, 70};
static inline RGB uiMix(RGB a, RGB b, float t) {
  if (t < 0) t = 0; if (t > 1) t = 1;
  return {(uint8_t)(a.r + (b.r - a.r) * t + 0.5f), (uint8_t)(a.g + (b.g - a.g) * t + 0.5f),
          (uint8_t)(a.b + (b.b - a.b) * t + 0.5f)};
}
// Background colour as stored in strips (pass to Pager::render for the rubber-band gap).
static inline uint16_t uiBgPacked() { return rgb565(UI_BG.r, UI_BG.g, UI_BG.b); }

// Draws page content (content coords: x 0..319, y 0..239) into a strip through its LGFX sprite.
// begin() clips to the sub-strip's columns, so two pages can share one strip buffer.
struct Canvas {
  lgfx::LGFX_Sprite *s = nullptr;
  int ox = 0, oy = 0, c0 = 0, cw = 0;
  bool begin(const Strip &st, int pageXOff);   // pageXOff = Page::composeXOff (0 when not paged)
  void end();
  void fill(RGB c);                            // whole visible area
  void rect(int x, int y, int w, int h, RGB c);
  void rrect(int x, int y, int w, int h, int r, RGB c);
  void circle(int x, int y, int r, RGB c);
  void ring(int x, int y, int r, RGB c);
  void line(int x0, int y0, int x1, int y1, RGB c);
  void tri(int x0, int y0, int x1, int y1, int x2, int y2, RGB c);
  void wline(int x0, int y0, int x1, int y1, float halfW, RGB c);      // anti-aliased, round caps
  // Arc of radius r from angle a0 to a1 (degrees, 0 = right, counter-clockwise = up), thickness 2*halfW.
  void arc(int cx, int cy, int r, float a0, float a1, float halfW, RGB c);
  void donut(int x, int y, int rOut, int rIn, RGB c);                  // ring (filled annulus)
  void rrectLine(int x, int y, int w, int h, int r, int thick, RGB c); // rounded rect outline
  // Vertical 3-stop gradient inside a rounded rect (top -> mid at 55% -> bottom).
  void vgrad(int x, int y, int w, int h, int r, RGB top, RGB mid, RGB bot);
  // Text scaled down (never up) so it fits maxW.
  void textFit(const char *str, int x, int y, const lgfx::IFont *font, int datum, int maxW, RGB c);
  // datum: lgfx::textdatum_t value (top_left, middle_left, middle_center, middle_right ...)
  void text(const char *str, int x, int y, const lgfx::IFont *font, int datum, RGB c);
  int textW(const char *str, const lgfx::IFont *font);
  bool visibleY(int y0, int y1) const { return y1 + oy >= 0 && y0 + oy < 40; }
};
extern const lgfx::IFont *const UI_FONT_S;   // 9pt
extern const lgfx::IFont *const UI_FONT_M;   // bold 12pt
extern const lgfx::IFont *const UI_FONT_L;   // bold 18pt

// ---- Menu ----
struct MenuHooks {
  void (*onVolume)(int vol);            // optional (e.g. play a beep)
  void (*onSleep)(int minutes);         // optional
  void (*onEyeColor)(int index);        // optional; 0..5 iris colour preset
  void (*onRecalibrate)();              // optional; default runs runTouchCalibration()
};
void menuSetHooks(const MenuHooks &h);
// Shown in the Network card. Copied; pass nullptr to leave one unchanged.
void menuSetStatus(const char *wifi, const char *ai);

class MenuPage : public Page {
 public:
  MenuPage();
  void update(float dt) override;
  void render(const Strip &s) override;
  void onTap(int x, int y) override;
  void onTouchDown(int x, int y) override;
  void onTouchMove(int x, int y) override;
  void onTouchUp() override;
  void onHide() override;
  void onVDrag(int phase, float dy, float vy) override;

 private:
  float scroll_, vel_, scrollStart_;
  bool scrolling_;
  int pressId_;      // control currently shown pressed (-1 none)
  int downId_;       // control under the finger at touch-down (-1 none)
  bool armed_;       // this touch may produce a tap
  int confirmRow_;   // row waiting for "tap again to confirm" (-1 none)
  float confirmT_;   // seconds since the confirm prompt appeared
  float hl_[64];
  float dirtyTimer_;
  bool dirty_;
  TapGuard guard_;
  int hitTest(int sx, int sy) const;
  void act(int id);
  void markDirty();
};

// ---- rotation / calibration / wizard ----
void uiSetRotation(uint8_t rotation);        // 1 or 3: display + derived calibration + save
bool runTouchCalibration();                  // blocking; true if a new calibration was stored
bool setupWizardNeeded();                    // first boot, missing calibration, or BOOT held now
bool runSetupWizard();                       // blocking; flip (BOOT) -> calibrate -> save
