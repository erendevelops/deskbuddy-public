#include "pager.h"
#include <math.h>
#include <string.h>

static float restOffset(int page) { return (float)((1 - page) * SCREEN_W); }

void Pager::begin(int startPage) {
  if (startPage < 0) startPage = 0;
  if (startPage >= PAGE_COUNT) startPage = PAGE_COUNT - 1;
  cur_ = startPage;
  pos_ = target_ = restOffset(cur_);
  vel_ = 0; dragBase_ = pos_;
  dragging_ = false; settled_ = true;
  guard_.reset();
}

int Pager::roundedOffset() const { return (int)floorf(pos_ + 0.5f); }

void Pager::dragStart() {
  dragging_ = true;
  settled_ = false;
  dragBase_ = pos_;  // grab the page wherever it is (also while still springing)
  vel_ = 0;
}

void Pager::dragMove(float dx) {
  if (!dragging_) return;
  float raw = dragBase_ + dx;
  const float hi = restOffset(0), lo = restOffset(PAGE_COUNT - 1);  // +320 .. -320
  if (raw > hi) raw = hi + (raw - hi) * PAGER_RUBBER;
  else if (raw < lo) raw = lo + (raw - lo) * PAGER_RUBBER;
  pos_ = raw;
}

void Pager::dragEnd(float vx) {
  if (!dragging_) return;
  dragging_ = false;
  settled_ = false;
  float disp = pos_ - restOffset(cur_);  // finger displacement relative to the page we started on
  int dir = 0;  // page index delta
  if (fabsf(vx) > PAGER_SNAP_VELOCITY && fabsf(disp) >= PAGER_FLICK_MIN_PX) {  // a fast jitter jump is not a flick
    int vdir = vx > 0 ? -1 : 1;
    int ddir = disp > 0 ? -1 : (disp < 0 ? 1 : vdir);
    dir = (vdir == ddir || fabsf(disp) < 1.0f) ? vdir : 0;
  } else if (fabsf(disp) > PAGER_SNAP_FRACTION * SCREEN_W) {
    dir = disp > 0 ? -1 : 1;
  }
  int np = cur_ + dir;
  if (np < 0) np = 0;
  if (np >= PAGE_COUNT) np = PAGE_COUNT - 1;
  cur_ = np;
  target_ = restOffset(cur_);
  // Rubber-banded region moves at reduced speed.
  const float hi = restOffset(0), lo = restOffset(PAGE_COUNT - 1);
  vel_ = (pos_ > hi || pos_ < lo) ? vx * PAGER_RUBBER : vx;
  // Flinging further out while already stretched: don't stretch more, just spring back.
  if ((pos_ - target_) * vel_ > 0 && (pos_ > hi || pos_ < lo)) vel_ = 0;
}

void Pager::goTo(int page) {
  if (page < 0) page = 0;
  if (page >= PAGE_COUNT) page = PAGE_COUNT - 1;
  cur_ = page;
  target_ = restOffset(page);
  dragging_ = false;
  settled_ = false;
}

void Pager::update(float dt) {
  guard_.tick(dt > 0 ? dt : 0, dragging_ || !settled_);
  if (dragging_ || settled_) return;
  if (dt <= 0) return;
  if (dt > 0.1f) dt = 0.1f;
  const float w = PAGER_OMEGA;
  float d0 = pos_ - target_;
  float v0 = vel_;
  float c2 = v0 + w * d0;
  // Never let the spring cross the target: if the initial velocity is strong enough to overshoot
  // (c2 opposite to d0), drop the velocity to the exact critical value so the curve is monotonic.
  if (c2 * d0 < 0) { v0 = -w * d0; c2 = 0; }
  float e = expf(-w * dt);
  float x = (d0 + c2 * dt) * e;
  float v = (c2 - w * (d0 + c2 * dt)) * e;
  pos_ = target_ + x;
  vel_ = v;
  if (fabsf(x) < 0.3f && fabsf(v) < 4.0f) {
    pos_ = target_; vel_ = 0; settled_ = true;
  }
}

int Pager::visible(PageView out[PAGE_COUNT]) const {
  int n = 0, o = roundedOffset();
  for (int p = 0; p < PAGE_COUNT; p++) {
    int x = pageXOff(p, o);
    int c0 = x < 0 ? 0 : x;
    int c1 = x + SCREEN_W > SCREEN_W ? SCREEN_W : x + SCREEN_W;
    if (c1 > c0) out[n++] = {p, x, c0, c1};
  }
  return n;
}

void Pager::render(Page *const pages[PAGE_COUNT], const Strip &full, uint16_t bg) const {
  PageView v[PAGE_COUNT];
  int n = visible(v);
  // Fill columns not covered (rubber-band gap). Covered span is contiguous.
  int cov0 = SCREEN_W, cov1 = 0;
  for (int i = 0; i < n; i++) { if (v[i].c0 < cov0) cov0 = v[i].c0; if (v[i].c1 > cov1) cov1 = v[i].c1; }
  if (n == 0) { cov0 = cov1 = 0; }
  if (cov0 > 0 || cov1 < SCREEN_W) {
    for (int y = 0; y < full.h; y++) {
      uint16_t *row = full.px + (size_t)y * full.stride;
      for (int x = 0; x < cov0; x++) row[x] = bg;
      for (int x = cov1; x < SCREEN_W; x++) row[x] = bg;
    }
  }
  for (int i = 0; i < n; i++) {
    Page *pg = pages[v[i].page];
    if (!pg) continue;
    Strip sub = full;
    sub.px = full.px + v[i].c0;
    sub.w = v[i].c1 - v[i].c0;
    sub.xOff = v[i].xOff - v[i].c0;
    pg->composeXOff = v[i].xOff;
    pg->render(sub);
  }
}

void Pager::dirtyBand(Page *const pages[PAGE_COUNT], int &y0, int &y1) const {
  y0 = 0; y1 = SCREEN_H - 1;
  if (settled() && pages[cur_]) pages[cur_]->dirtyBand(y0, y1);
}

void Pager::handle(const GestureEvent &e, Page *const pages[PAGE_COUNT]) {
  Page *pg = pages[cur_];
  bool ok = settled() && pg;
  switch (e.type) {
    case G_DOWN:
      guard_.down();
      if (pg) pg->touchArmed = guard_.tapAllowed();
      if (ok) { pg->onTouchDown(e.x, e.y); pg->onTouchMove(e.x, e.y); }
      break;
    case G_MOVE:
      if (ok) pg->onTouchMove(e.x, e.y);
      break;
    case G_TAP:
      if (ok && guard_.tapAllowed()) pg->onTap(e.x, e.y);
      break;
    case G_LONGPRESS:
      if (ok) pg->onLongPress(e.x, e.y);
      break;
    case G_UP:
      if (pg) pg->onTouchUp();
      break;
    case G_DRAG_START:
      if (pg) pg->onTouchUp();  // cancel press highlight
      guard_.cancel();
      dragStart();
      break;
    case G_DRAG_MOVE:
      dragMove((float)e.dx);
      break;
    case G_DRAG_END: {
      int before = cur_;
      dragEnd(e.vx);
      if (cur_ != before) {
        if (pages[before]) pages[before]->onHide();
        if (pages[cur_]) pages[cur_]->onShow();
      }
      break;
    }
    case G_VDRAG_START:
      if (ok) pg->onVDrag(0, (float)e.dy, 0);
      break;
    case G_VDRAG_MOVE:
      if (ok) pg->onVDrag(1, (float)e.dy, e.vy);
      break;
    case G_VDRAG_END:
      if (ok) pg->onVDrag(2, (float)e.dy, e.vy);
      break;
    default: break;
  }
}
