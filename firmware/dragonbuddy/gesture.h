// Touch gesture recogniser. Pure C++ (host-tested), time passed in by the caller (ms).
#pragma once
#include <stdint.h>

enum GestureType : uint8_t {
  G_NONE = 0,
  G_DOWN, G_MOVE, G_UP,       // raw finger events (Up is always the last event of a touch)
  G_TAP,                      // short press, small movement (delivered just before Up)
  G_LONGPRESS,                // held >= GESTURE_LONGPRESS_MS without moving (fires while held)
  G_DRAG_START, G_DRAG_MOVE, G_DRAG_END,     // horizontal drag
  G_VDRAG_START, G_VDRAG_MOVE, G_VDRAG_END   // vertical drag (menu scroll)
};

constexpr int GESTURE_DRAG_PX = 12;
constexpr uint32_t GESTURE_LONGPRESS_MS = 600;
constexpr uint32_t GESTURE_VEL_WINDOW_MS = 80;
// A tap needs: total movement < GESTURE_TAP_SLOP_PX and a press of GESTURE_TAP_MIN_MS..MAX_MS.
constexpr int GESTURE_TAP_SLOP_PX = 8;
constexpr uint32_t GESTURE_TAP_MIN_MS = 25;
constexpr uint32_t GESTURE_TAP_MAX_MS = 600;
// No taps until the UI has been quiet (no swipe settling / scroll / coasting) for this long.
constexpr float TAP_QUIET_S = 0.30f;

struct GestureEvent {
  GestureType type;
  int x, y;       // current finger position
  int dx, dy;     // displacement from the touch-down point
  float vx, vy;   // px/s, valid on DRAG_END / VDRAG_END (also filled on moves)
  uint32_t t;     // ms
};

class Gesture {
 public:
  Gesture() { reset(); }
  void reset();
  // Feed one touch sample. 'fresh' = a real new position (false while the touch layer is holding
  // the last point during release debounce). out must hold >= 4 events. Returns event count.
  int feed(uint32_t nowMs, bool down, bool fresh, int x, int y, GestureEvent *out);
  bool active() const { return st_ != IDLE; }
  bool dragging() const { return st_ == HDRAG || st_ == VDRAG; }

 private:
  enum State : uint8_t { IDLE, PRESSED, LONG, HDRAG, VDRAG };
  struct Sample { uint32_t t; int x, y; };
  static constexpr int HIST = 16;
  State st_;
  int x0_, y0_, lx_, ly_, maxd_;
  uint32_t t0_;
  Sample hist_[HIST];
  int hn_, hh_;
  void push(uint32_t t, int x, int y);
  void velocity(float *vx, float *vy) const;
};

// Decides whether a finished touch may fire a tap. Time is accumulated from the frame dt, so it
// is independent of the clock source. Call tick() every frame with busy = "something is moving"
// (page swipe in progress / settling, finger scroll, scroll coasting). A touch that starts within
// TAP_QUIET_S of the last busy frame, or during which anything was busy, never taps.
class TapGuard {
 public:
  TapGuard() { reset(); }
  void reset() { quiet_ = 1e6f; ok_ = false; }
  void tick(float dt, bool busy) {
    if (busy) { quiet_ = 0; ok_ = false; }
    else if (quiet_ < 1e6f) quiet_ += dt;
  }
  void down() { ok_ = quiet_ >= TAP_QUIET_S; }  // call on finger-down
  void cancel() { ok_ = false; }
  bool tapAllowed() const { return ok_; }
 private:
  float quiet_;
  bool ok_;
};
