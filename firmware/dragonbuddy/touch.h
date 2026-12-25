// XPT2046 touch: raw reads on its own SPI3 bus (never touches the LCD bus), median + IIR + debounce,
// affine calibration. Arduino only.
#pragma once
#include <stdint.h>
#include "touchcal.h"

struct TouchPoint {
  bool down;        // finger on glass (held through the 40 ms release debounce)
  bool fresh;       // a new position was measured this call (false while debouncing / rate-limited)
  int x, y;         // calibrated screen coordinates in the current rotation
  uint16_t rx, ry;  // filtered raw values (12 bit)
  uint16_t z;       // pressure
};

void touchBegin();
// The panel is sampled every 5 ms in a background task (started on first use).
// touchNext pops the next queued sample (while touched + the release) with its millis() time; false = queue empty.
bool touchNext(TouchPoint &p, uint32_t &t);
// Latest state (no queue). Returns p.down.
bool touchPoll(TouchPoint &p);
// Immediate filtered raw read (median of 3) for calibration. Returns true when pressed.
bool touchReadRaw(uint16_t *rx, uint16_t *ry, uint16_t *z);
// Use the calibration stored in g_set for the given display rotation (derives the 180 deg flip
// when the stored calibration was made for the other rotation; persists the derived map).
void touchSetRotation(uint8_t rotation);
void touchSetCal(const Affine &m);   // use this map now (does not save)
bool touchHasCal();
