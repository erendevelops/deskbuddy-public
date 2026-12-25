#include "soul.h"
#include <Arduino.h>
#include <Preferences.h>
#include "soul_default.h"

const char *soulLoad(char **heapCopy) {
  *heapCopy = nullptr;
  Preferences p;
  if (!p.begin("soul", true)) return SOUL_DEFAULT;
  size_t n = p.getBytesLength("text");
  const char *res = SOUL_DEFAULT;
  if (n > 0 && n <= SOUL_MAX) {
    char *b = (char *)malloc(n + 1);
    if (b) {
      if (p.getBytes("text", b, n) == n) {
        b[n] = 0;
        *heapCopy = b;
        res = b;
      } else {
        free(b);
      }
    }
  }
  p.end();
  return res;
}

bool soulSave(const char *text, size_t n) {
  Preferences p;
  if (!p.begin("soul", false)) return false;
  bool ok;
  if (n == 0) { p.remove("text"); ok = true; }
  else ok = n <= SOUL_MAX && p.putBytes("text", text, n) == n;
  p.end();
  return ok;
}

bool soulIsCustom() {
  Preferences p;
  if (!p.begin("soul", true)) return false;
  bool c = p.getBytesLength("text") > 0;
  p.end();
  return c;
}
