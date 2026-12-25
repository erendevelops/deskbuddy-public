#include "settings.h"
#include <Preferences.h>

Settings g_set;
static Preferences prefs;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

void settingsLoad() {
  prefs.begin("dragon", true);
  g_set.brightness = (uint8_t)clampi(prefs.getUChar("bright", BRIGHTNESS_DEFAULT), 10, 100);
  g_set.volume = (uint8_t)clampi(prefs.getUChar("vol", VOLUME_DEFAULT), 1, 100);
  uint8_t r = prefs.getUChar("rot", ROTATION_DEFAULT);
  g_set.rotation = (r == ROTATION_FLIPPED) ? ROTATION_FLIPPED : ROTATION_DEFAULT;
  g_set.voice = prefs.getUChar("voice", 0);
  g_set.sleepMin = prefs.getUChar("sleep", 0);
  g_set.eyeColor = (uint8_t)clampi(prefs.getUChar("eyec", 0), 0, 5);
  g_set.firstBootDone = prefs.getBool("boot", false);
  g_set.calRotation = prefs.getUChar("calrot", 0);
  g_set.calValid = false;
  Affine a;
  if (prefs.getBytesLength("cal") == sizeof(Affine) && prefs.getBytes("cal", &a, sizeof(a)) == sizeof(a) &&
      affineSane(a) && (g_set.calRotation == 1 || g_set.calRotation == 3)) {
    g_set.cal = a;
    g_set.calValid = true;
  }
  prefs.end();
}

void settingsSave() {
  prefs.begin("dragon", false);
  prefs.putUChar("bright", g_set.brightness);
  prefs.putUChar("vol", g_set.volume);
  prefs.putUChar("rot", g_set.rotation);
  prefs.putUChar("voice", g_set.voice);
  prefs.putUChar("sleep", g_set.sleepMin);
  prefs.putUChar("eyec", g_set.eyeColor);
  prefs.putBool("boot", g_set.firstBootDone);
  if (g_set.calValid) {
    prefs.putUChar("calrot", g_set.calRotation);
    prefs.putBytes("cal", &g_set.cal, sizeof(Affine));
  }
  prefs.end();
}

void settingsSaveCal() { settingsSave(); }
