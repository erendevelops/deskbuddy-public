#include "dragon_page.h"
#include <Arduino.h>
#include "audio.h"
#include "display.h"
#include "settings.h"

static const uint32_t SLEEPY_TO_ASLEEP_MS = 10000;
static const int SLEEP_DIM_PCT = 15;
static const uint32_t PTT_HOLD_MS = 500;      // finger held still this long = start listening (once; the finger can lift)
static const int PTT_SLOP_PX = 12;
static const uint32_t PTT_FAILSAFE_MS = 16000; // net side times out at 15 s; never stay in "listening" longer than this

DragonPage::DragonPage()
    : stage_(0), lastActivity_(0), lastState_(BUDDY_OFFLINE), errorLeft_(0), baseMood_(-1),
      down_(false), pttLock_(false), listening_(false), tapBlock_(false), downX_(0), downY_(0), downMs_(0), pttStartMs_(0) {}

void DragonPage::setBase(Mood m) {
  if (baseMood_ == (int)m) return;
  baseMood_ = (int)m;
  eyes_.setMood(m);
}

void DragonPage::noteActivity(uint32_t nowMs) {
  lastActivity_ = nowMs;
  if (stage_ != 0) wake();
}

void DragonPage::wake() {
  bool wasAsleep = stage_ == 2;
  stage_ = 0;
  displaySetBrightness(g_set.brightness);
  if (wasAsleep) eyes_.setMoodFor(MOOD_SURPRISED, 1.0f);
}

void DragonPage::dirtyBand(int &y0, int &y1) {
  int e1;
  eyes_.dirtyBand(y0, e1);  // eyes report an EXCLUSIVE end row
  y1 = e1 - 1;              // pager / displayFrame use inclusive rows
}

void DragonPage::pttStop() {   // user cancel while listening
  if (listening_) netPttEnd();
  listening_ = false;
}

void DragonPage::update(float dt) {
  uint32_t now = millis();
  if (down_ && !pttLock_ && now - downMs_ >= PTT_HOLD_MS) {   // held still long enough: start listening ONCE
    down_ = false;
    pttLock_ = true;                                          // no page swipes until this finger lifts
    tapBlock_ = true;
    if (listening_) {
      // already listening: ignore (a tap cancels)
    } else if (netPttBegin()) {
      listening_ = true;
      pttStartMs_ = now;
    } else {
      eyes_.setMoodFor(MOOD_SAD, 1.2f);                       // busy / offline / PC mic not running
    }
  }
  if (listening_ && (!netPttHeld() || now - pttStartMs_ >= PTT_FAILSAFE_MS)) listening_ = false;  // upload started / net timeout
  BuddyState st = netState();

  // AI activity keeps / wakes the buddy. A state change out of IDLE/OFFLINE counts as an event.
  bool aiBusy = st == BUDDY_LISTENING || st == BUDDY_THINKING || st == BUDDY_SPEAKING || st == BUDDY_ERROR;
  if (aiBusy) noteActivity(now);
  if (st == BUDDY_ERROR && lastState_ != BUDDY_ERROR) errorLeft_ = 3.0f;
  lastState_ = st;
  if (errorLeft_ > 0) errorLeft_ -= dt;

  // Sleep timer (0 = never).
  if (g_set.sleepMin > 0 && !aiBusy) {
    uint32_t idle = now - lastActivity_;  // unsigned: safe across millis() wrap
    uint32_t limit = (uint32_t)g_set.sleepMin * 60000u;
    if (stage_ == 0 && idle >= limit) stage_ = 1;
    if (stage_ == 1 && idle >= limit + SLEEPY_TO_ASLEEP_MS) {
      stage_ = 2;
      displaySetBrightness(SLEEP_DIM_PCT);
    }
  } else if (g_set.sleepMin == 0 && stage_ != 0) {
    wake();
  }

  Mood m = MOOD_NEUTRAL;
  switch (st) {
    case BUDDY_LISTENING: m = MOOD_LISTENING; break;
    case BUDDY_THINKING:  m = MOOD_THINKING; break;
    case BUDDY_SPEAKING:  m = MOOD_TALKING; break;
    case BUDDY_ERROR:     m = errorLeft_ > 0 ? MOOD_SAD : MOOD_NEUTRAL; break;
    default:              m = stage_ == 2 ? MOOD_ASLEEP : (stage_ == 1 ? MOOD_SLEEPY : MOOD_NEUTRAL); break;
  }
  setBase(m);
  eyes_.setTalkLevel(st == BUDDY_SPEAKING ? audioLevel() : 0.0f);
  eyes_.update(dt);
}

static float nx(int x) { return ((float)x - SCREEN_W * 0.5f) / (SCREEN_W * 0.5f); }
static float ny(int y) { return ((float)y - SCREEN_H * 0.5f) / (SCREEN_H * 0.5f); }

void DragonPage::onTouchDown(int x, int y) {
  down_ = !listening_;     // while listening no new hold; a tap cancels instead
  pttLock_ = false;
  tapBlock_ = false;
  downX_ = x; downY_ = y;
  downMs_ = millis();
}
void DragonPage::onTouchMove(int x, int y) {
  if (down_ && !pttLock_ && (abs(x - downX_) >= PTT_SLOP_PX || abs(y - downY_) >= PTT_SLOP_PX)) down_ = false;  // moving: no push-to-talk
  eyes_.lookAt(nx(x), ny(y));
}
void DragonPage::onTouchUp() {
  down_ = false;
  pttLock_ = false;      // finger lifted: listening (if started) continues without touch
  eyes_.clearLook();
}
void DragonPage::onTap(int x, int y) {
  if (tapBlock_) return;
  if (listening_) {                       // tap while listening = cancel
    pttStop();
    eyes_.setMoodFor(MOOD_SAD, 0.8f);
    return;
  }
  eyes_.poke(nx(x), ny(y));   // silent: a sound on touch made the backlight flicker (supply dip)
}
void DragonPage::onLongPress(int, int) {
  if (tapBlock_ || listening_) return;
  eyes_.setMoodFor(MOOD_HAPPY, 2.0f);
}
