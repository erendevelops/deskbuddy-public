// PAGE_COUNT-page horizontal pager (Menu | Dragon | Deck | Clock). Pure C++ (host-tested).
//
// Coordinates: offset() is the x offset of the Dragon page in px. Page i is drawn at
//   xOff(i) = (i - 1) * 320 + offset()
// Settled on Menu: offset = +320, Dragon: 0, Deck: -320, Clock: -640. Swiping RIGHT increases offset.
//
// Two-page composition (mid swipe): for each visible page the composer builds a SUB-STRIP that
// covers only that page's visible screen columns [c0,c1):
//     sub.px     = full.px + c0          (first visible column)
//     sub.stride = full.stride
//     sub.w      = c1 - c0
//     sub.xOff   = xOff(i) - c0          => page content x = (local column) - sub.xOff
// A page just writes columns 0..sub.w-1 of the strip it is given (content x = col - s.xOff), so
// the same render() works settled (c0 = 0, w = 320) and mid-swipe, and each pixel is drawn
// exactly once. Pages that draw through an LGFX sprite wrapper over the full strip buffer can
// recover the screen geometry from Page::composeXOff (the page's full xOff, set before render):
//     c0 = composeXOff - s.xOff, buffer base = s.px - c0.
// Columns not covered by any page (rubber band) are filled with the background colour.
#pragma once
#include "config.h"
#include "gesture.h"
#include "gfx.h"

class Page {
 public:
  virtual ~Page() {}
  virtual void update(float dt) = 0;
  virtual void render(const Strip &s) = 0;  // must write all pixels of its columns
  virtual void dirtyBand(int &y0, int &y1) { y0 = 0; y1 = SCREEN_H - 1; }
  virtual void onTouchDown(int x, int y) { (void)x; (void)y; }  // finger-down only (before onTouchMove)
  virtual void onTap(int x, int y) { (void)x; (void)y; }
  virtual void onLongPress(int x, int y) { (void)x; (void)y; }
  virtual void onTouchMove(int x, int y) { (void)x; (void)y; }  // also called for finger-down
  virtual void onTouchUp() {}
  virtual void onShow() {}
  virtual void onHide() {}
  // Vertical drag (scroll). phase 0 = start, 1 = move, 2 = end. dy = displacement from touch
  // down, vy = px/s at release (phase 2).
  virtual void onVDrag(int phase, float dy, float vy) { (void)phase; (void)dy; (void)vy; }
  bool touchArmed = true;  // set by Pager on finger-down: false = this touch can never tap (swipe just settled)
  int composeXOff = 0;  // set by Pager::render before each render() call
};

struct PageView {
  int page;
  int xOff;    // full xOff of the page
  int c0, c1;  // visible screen columns [c0, c1)
};

constexpr float PAGER_RUBBER = 0.35f;
constexpr float PAGER_SNAP_FRACTION = 0.30f;
constexpr float PAGER_SNAP_VELOCITY = 600.0f;
constexpr float PAGER_FLICK_MIN_PX = 40.0f;   // a velocity flick must also travel this far (touch noise jumps ~10-30 px)
constexpr float PAGER_OMEGA = 22.0f;  // critically damped spring, ~250 ms settle

class Pager {
 public:
  Pager() { begin(PAGE_DRAGON); }
  void begin(int startPage);

  // Drag input (finger-follow). dx = finger displacement since touch-down.
  void dragStart();
  void dragMove(float dx);
  void dragEnd(float vx);
  void goTo(int page);  // animated, no finger
  void update(float dt);

  float offset() const { return pos_; }
  int current() const { return cur_; }  // page the pager is heading to / resting on
  bool dragging() const { return dragging_; }
  bool settled() const { return !dragging_ && settled_; }
  int pageXOff(int page, int roundedOffset) const { return (page - 1) * SCREEN_W + roundedOffset; }
  int roundedOffset() const;
  // Visible pages (at most 2 while swiping, 1 settled; returns count).
  int visible(PageView out[PAGE_COUNT]) const;
  // Render one strip: composes visible pages and fills uncovered columns with bg (swapped RGB565).
  void render(Page *const pages[PAGE_COUNT], const Strip &full, uint16_t bg) const;
  // Route a gesture event. Calls the page hooks as documented in the header.
  void handle(const GestureEvent &e, Page *const pages[PAGE_COUNT]);
  // Dirty band to push this frame: whole screen unless settled (then the current page's band).
  void dirtyBand(Page *const pages[PAGE_COUNT], int &y0, int &y1) const;

 private:
  float pos_, vel_, target_;
  float dragBase_;
  int cur_;
  bool dragging_, settled_;
  TapGuard guard_;
};
