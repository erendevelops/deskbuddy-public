// Persistent settings (NVS namespace "dragon"). Arduino only.
#pragma once
#include <stdint.h>
#include "config.h"
#include "touchcal.h"

struct Settings {
  uint8_t brightness;    // 10..100
  uint8_t volume;        // 1..100 (default 5)
  uint8_t rotation;      // 1 or 3
  uint8_t voice;         // index into the net module's voice list
  uint8_t eyeColor;      // iris colour preset 0..5 (0 = amber)
  uint8_t sleepMin;      // 0 = off, else minutes (1/5/15/30)
  bool firstBootDone;
  bool calValid;
  uint8_t calRotation;   // rotation the stored calibration belongs to
  Affine cal;            // raw -> screen for calRotation
};

extern Settings g_set;

void settingsLoad();                 // fills g_set (defaults when missing)
void settingsSave();                 // writes everything except nothing else needed
void settingsSaveCal();              // same as save (kept for clarity at call sites)
