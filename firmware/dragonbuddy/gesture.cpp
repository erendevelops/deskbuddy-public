#include "gesture.h"
#include <stdlib.h>

void Gesture::reset() {
  st_ = IDLE; x0_ = y0_ = lx_ = ly_ = maxd_ = 0; t0_ = 0; hn_ = 0; hh_ = 0;
}

void Gesture::push(uint32_t t, int x, int y) {
  hist_[hh_] = {t, x, y};
  hh_ = (hh_ + 1) % HIST;
  if (hn_ < HIST) hn_++;
}

void Gesture::velocity(float *vx, float *vy) const {
  *vx = *vy = 0;
  if (hn_ < 2) return;
  int last = (hh_ + HIST - 1) % HIST;
  Sample L = hist_[last];
  // oldest sample inside the window; if only the last one is inside, step back one more
  int first = last;
  for (int i = 1; i < hn_; i++) {
    int idx = (last + HIST - i) % HIST;
    if (L.t - hist_[idx].t <= GESTURE_VEL_WINDOW_MS) first = idx; else break;
  }
  if (first == last) first = (last + HIST - 1) % HIST;
  Sample F = hist_[first];
  uint32_t dt = L.t - F.t;
  if (dt < 1) return;
  *vx = (float)(L.x - F.x) * 1000.0f / (float)dt;
  *vy = (float)(L.y - F.y) * 1000.0f / (float)dt;
}

int Gesture::feed(uint32_t now, bool down, bool fresh, int x, int y, GestureEvent *out) {
  int n = 0;
  auto emit = [&](GestureType t) {
    GestureEvent e;
    e.type = t; e.x = lx_; e.y = ly_; e.dx = lx_ - x0_; e.dy = ly_ - y0_;
    e.vx = e.vy = 0; e.t = now;
    if (t == G_DRAG_MOVE || t == G_VDRAG_MOVE || t == G_DRAG_END || t == G_VDRAG_END || t == G_UP)
      velocity(&e.vx, &e.vy);
    out[n++] = e;
  };

  if (!down) {
    if (st_ == IDLE) return 0;
    State s = st_;
    if (s == HDRAG) emit(G_DRAG_END);
    else if (s == VDRAG) emit(G_VDRAG_END);
    else if (s == PRESSED) {
      uint32_t dur = now - t0_;
      if (maxd_ < GESTURE_TAP_SLOP_PX && dur >= GESTURE_TAP_MIN_MS && dur <= GESTURE_TAP_MAX_MS) emit(G_TAP);
    }
    st_ = IDLE;
    emit(G_UP);
    return n;
  }

  if (st_ == IDLE) {
    st_ = PRESSED; x0_ = lx_ = x; y0_ = ly_ = y; maxd_ = 0; t0_ = now; hn_ = 0; hh_ = 0;
    push(now, x, y);
    emit(G_DOWN);
    return n;
  }

  bool moved = false;
  if (fresh && (x != lx_ || y != ly_)) {
    lx_ = x; ly_ = y; moved = true;
    push(now, x, y);
  } else if (fresh) {
    push(now, x, y);  // stationary sample keeps velocity honest
  }

  int dx = lx_ - x0_, dy = ly_ - y0_;
  { int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy); if (d > maxd_) maxd_ = d; }
  switch (st_) {
    case PRESSED:
      if (abs(dx) > GESTURE_DRAG_PX && abs(dx) > abs(dy)) {
        st_ = HDRAG; emit(G_DRAG_START);
      } else if (abs(dy) > GESTURE_DRAG_PX && abs(dy) >= abs(dx)) {
        st_ = VDRAG; emit(G_VDRAG_START);
      } else if (now - t0_ >= GESTURE_LONGPRESS_MS) {
        st_ = LONG; emit(G_LONGPRESS);
      } else if (moved) {
        emit(G_MOVE);
      }
      break;
    case LONG:
      if (moved) emit(G_MOVE);
      break;
    case HDRAG:
      if (moved) emit(G_DRAG_MOVE);
      break;
    case VDRAG:
      if (moved) emit(G_VDRAG_MOVE);
      break;
    default: break;
  }
  return n;
}
