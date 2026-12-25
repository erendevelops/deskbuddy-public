// DragonBuddy: amber dragon eyes + swipe pages (Menu | Dragon | Deck | Clock) + Gemini voice assistant.
// UI loop runs on core 1; WiFi / HTTP / Gemini / audio run on core 0 (see net.h, audio.h).
#include <Arduino.h>
#include "config.h"
#include "gfx.h"
#include "settings.h"
#include "display.h"
#include "touch.h"
#include "gesture.h"
#include "pager.h"
#include "screen_menu.h"
#include "screen_deck.h"
#include "screen_clock.h"
#include "dragon_page.h"
#include "audio.h"
#include "net.h"
#include "serial_link.h"
#include "gemini.h"

SET_LOOP_TASK_STACK_SIZE(5120);   // measured: the UI loop + setup() use < 2.5 KB

static MenuPage menuPage;
static DragonPage dragonPage;
static DeckPage deckPage;
static ClockPage clockPage;
static bool ntpStarted = false;   // configTzTime() once WiFi is up (Turkey: UTC+3, no DST)
static Page *pages[PAGE_COUNT];
static Pager pager;
static Gesture gesture;

static uint32_t lastMicros = 0;
static uint32_t lastStatusMs = 0, lastLogMs = 0;
static int forceFullFrames = 0;   // push the whole screen for this many frames (after wizard / calibration)

// ---- menu hooks ----
static uint32_t volBeepAt = 0;   // preview beep only after the finger stopped moving the slider (no sound during touches)
static void hookVolume(int v) { audioSetVolume(v); volBeepAt = millis() + 600; if (!volBeepAt) volBeepAt = 1; }
static void hookEyeColor(int index) { dragonPage.eyes().setIrisColor((uint8_t)index); }
static void hookSleep(int minutes) { (void)minutes; dragonPage.noteActivity(millis()); }
static void hookRecal() {
  runTouchCalibration();
  gesture.reset();
  forceFullFrames = 2;
}

static void bootLog(const char *stage) {
  Serial.printf("[BOOT] %-10s free8=%u largest=%u\n", stage, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

static void stripFn(Strip &s, void *ctx) {
  (void)ctx;
  pager.render(pages, s, uiBgPacked());
}

void setup() {
  Serial.setRxBufferSize(4096);   // USB serial link (serial_link.cpp): must be set before begin()
  Serial.begin(921600);
  pinMode(PIN_LED_R, OUTPUT); digitalWrite(PIN_LED_R, HIGH);
  pinMode(PIN_LED_G, OUTPUT); digitalWrite(PIN_LED_G, HIGH);
  pinMode(PIN_LED_B, OUTPUT); digitalWrite(PIN_LED_B, HIGH);
  delay(200);
  Serial.println("\n[BOOT] DragonBuddy starting");
  bootLog("start");

  settingsLoad();
  displayBegin(g_set.rotation);
  bootLog("display");
  touchBegin();
  touchSetRotation(g_set.rotation);
  displaySetBrightness(g_set.brightness);

  audioBegin();
  audioSetVolume(g_set.volume);
  bootLog("audio");

  if (!dragonPage.begin()) Serial.println("[BOOT] eyes begin FAILED (out of memory)");
  dragonPage.eyes().setIrisColor(g_set.eyeColor);   // saved eye colour
  bootLog("eyes");

  if (setupWizardNeeded()) {
    Serial.println("[BOOT] setup wizard");
    runSetupWizard();
    bootLog("wizard");
  }
  gesture.reset();

  netSetVoice(g_set.voice);
  netBegin();
  serialLinkBegin();
  bootLog("net");

  MenuHooks h = {};
  h.onVolume = hookVolume;
  h.onSleep = hookSleep;
  h.onEyeColor = hookEyeColor;
  h.onRecalibrate = hookRecal;
  menuSetHooks(h);

  pages[PAGE_MENU] = &menuPage;
  pages[PAGE_DRAGON] = &dragonPage;
  pages[PAGE_DECK] = &deckPage;
  pages[PAGE_CLOCK] = &clockPage;
  pager.begin(PAGE_DRAGON);

  forceFullFrames = 2;
  uint32_t now = millis();
  dragonPage.noteActivity(now);
  lastMicros = micros();
  lastStatusMs = lastLogMs = now;
  audioBeep(BEEP_STARTUP);
  bootLog("ready");
}

static void feedTouch(const TouchPoint &tp, uint32_t t) {
  if (tp.down) dragonPage.noteActivity(t);
  GestureEvent ev[4];
  int n = gesture.feed(t, tp.down, tp.fresh, tp.x, tp.y, ev);
  for (int i = 0; i < n; i++) {
    if (dragonPage.holdLocked() && pager.settled()) {
      // Push-to-talk is running: no page swipes until the finger lifts; the eyes just follow the finger.
      GestureType gt = ev[i].type;
      if (gt == G_DRAG_START || gt == G_DRAG_END || gt == G_VDRAG_START || gt == G_VDRAG_END) continue;
      if (gt == G_DRAG_MOVE || gt == G_VDRAG_MOVE) ev[i].type = G_MOVE;
    }
    pager.handle(ev[i], pages);
  }
}

void loop() {
  uint32_t nowUs = micros();
  float dt = (float)(uint32_t)(nowUs - lastMicros) * 1e-6f;
  lastMicros = nowUs;
  if (dt > 0.1f) dt = 0.1f;
  uint32_t nowMs = millis();
  clockPageTick(nowMs);   // pomodoro phase changes + chimes, whatever page is shown

  // ---- touch -> gestures -> pager / pages ----
  // Every 5 ms touch sample is fed in order (the frame loop itself is too slow to catch quick taps).
  TouchPoint tp;
  uint32_t ts;
  bool gotSample = false;
  for (int k = 0; k < 64; k++) {
    if (!touchNext(tp, ts)) break;
    gotSample = true;
    feedTouch(tp, ts);
  }
  if (!gotSample) {
    touchPoll(tp);
    feedTouch(tp, nowMs);   // keeps long-press timing running
  }
  if (volBeepAt && !tp.down && (int32_t)(nowMs - volBeepAt) >= 0) { volBeepAt = 0; audioBeep(BEEP_TAP); }

  if (!ntpStarted && netWifiUp()) {
    configTzTime("<+03>-3", "pool.ntp.org", "time.google.com");
    ntpStarted = true;
  }

  pager.update(dt);

  // ---- animate: dragon always (keeps moving while thinking), others only while visible ----
  dragonPage.update(dt);
  PageView pv[PAGE_COUNT];
  int nv = pager.visible(pv);
  for (int i = 0; i < nv; i++) if (pv[i].page != PAGE_DRAGON) pages[pv[i].page]->update(dt);

  // ---- status line for the menu (about once a second, not per frame) ----
  if (nowMs - lastStatusMs >= 1000) {
    lastStatusMs = nowMs;
    char w[48], a[48];
    netStatusText(w, sizeof(w), a, sizeof(a));
    menuSetStatus(w, a);
  }

  // ---- draw ----
  int y0, y1;
  pager.dirtyBand(pages, y0, y1);
  if (forceFullFrames > 0) { forceFullFrames--; y0 = 0; y1 = SCREEN_H - 1; }
  displayFrame(stripFn, nullptr, y0, y1);

  if (nowMs - lastLogMs >= 5000) {
    lastLogMs = nowMs;
    Serial.printf("[UI] fps=%.1f frame=%uus free8=%u largest=%u loopStack=%u state=%d%s\n", displayFps(), (unsigned)displayFrameUs(),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                  (unsigned)uxTaskGetStackHighWaterMark(nullptr), (int)netState(),
                  dragonPage.asleep() ? " asleep" : "");
  }

  if (dragonPage.asleep() && pager.settled()) delay(30);  // eyes are closed: save power
  else delay(1);                                           // let lower-priority tasks / WDT breathe
}
