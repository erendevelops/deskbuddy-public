// Dragon page (page 1): wraps DragonEyes, maps AI state to moods, owns the sleep timer.
// Arduino only (uses net / audio / display / settings).
#pragma once
#include <stdint.h>
#include "eyes.h"
#include "net.h"
#include "pager.h"

class DragonPage : public Page {
 public:
  DragonPage();
  bool begin() { return eyes_.begin(); }
  DragonEyes &eyes() { return eyes_; }

  void update(float dt) override;                 // animation + state -> mood + sleep (call every frame)
  void render(const Strip &s) override { eyes_.render(s); }
  void dirtyBand(int &y0, int &y1) override;      // inclusive rows (pager convention)
  void onTouchDown(int x, int y) override;
  void onTap(int x, int y) override;
  void onLongPress(int x, int y) override;
  void onTouchMove(int x, int y) override;
  void onTouchUp() override;

  // Any user touch / event that should keep the buddy awake (call from the main loop).
  void noteActivity(uint32_t nowMs);
  bool asleep() const { return stage_ == 2; }
  bool sleepy() const { return stage_ != 0; }
  // True from the moment push-to-talk starts while the starting finger is still down: the main loop must not turn drags into page swipes.
  bool holdLocked() const { return pttLock_; }

 private:
  DragonEyes eyes_;
  uint8_t stage_;           // 0 awake, 1 sleepy, 2 asleep
  uint32_t lastActivity_;
  BuddyState lastState_;
  float errorLeft_;         // seconds of MOOD_SAD still to show
  int baseMood_;            // last base mood handed to the eyes (-1 = none yet)
  // push-to-talk (press and hold)
  bool down_, pttLock_, listening_, tapBlock_;
  int downX_, downY_;
  uint32_t downMs_, pttStartMs_;
  void pttStop();
  void wake();
  void setBase(Mood m);
};
