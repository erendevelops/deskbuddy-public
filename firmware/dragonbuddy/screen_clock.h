// Clock page (page 3): big white HH:MM, thin separator, Turkish date, plus a Pomodoro timer view.
// Time comes from SNTP (configTzTime in dragonbuddy.ino once WiFi is up). Arduino only.
//
// Pomodoro: 25 min focus / 5 min break / 15 min long break after 4 focus sessions, auto-continue.
// The timer state is global and millis()-deadline based, so it keeps running while another page is
// shown. dragonbuddy.ino must call clockPageTick(millis()) every loop() so phase changes (and their
// chime) fire even when the clock page is not visible.
#pragma once
#include <stdint.h>
#include "pager.h"

enum PomoPhase : uint8_t { POMO_FOCUS = 0, POMO_BREAK, POMO_LONG };

void clockPageTick(uint32_t nowMs);   // cheap; advances the Pomodoro phase + plays the chime

class ClockPage : public Page {
 public:
  ClockPage();
  void update(float dt) override;
  void render(const Strip &s) override;
  void dirtyBand(int &y0, int &y1) override;   // empty band (y0 > y1) while nothing changed
  void onShow() override { lastPushed_.valid = false; }
  void onHide() override { pressed_ = downId_ = -1; armed_ = false; }
  void onTouchDown(int x, int y) override;
  void onTouchMove(int x, int y) override;
  void onTouchUp() override { pressed_ = -1; }
  void onTap(int x, int y) override;
  void onLongPress(int x, int y) override;

 private:
  struct Snap {
    bool valid;      // false = never pushed / must repaint
    bool synced;     // SNTP delivered a plausible time
    int8_t hh, mm, ss, day, mon, wday;   // day 1..31, mon 0..11, wday 0 = Sunday
    // Pomodoro (what is on screen)
    bool pomoView;   // Pomodoro view shown (else the clock view)
    bool running;
    bool fresh;      // paused, nothing elapsed yet
    uint8_t phase;   // PomoPhase
    uint8_t done;    // completed focus sessions in the cycle (0..4)
    int16_t remSec;  // remaining seconds (rounded up)
    int8_t pressed;  // -1 none, 0 = icon, 1 = centre
  };
  Snap cur_, lastPushed_;
  bool pomoView_;
  int8_t pressed_, downId_;
  bool armed_;
  void sample();
  int hitTest(int x, int y) const;
  void renderClock(struct Canvas &c);
  void renderPomo(struct Canvas &c);
};
