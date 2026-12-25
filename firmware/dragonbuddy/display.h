// Panel + 2x 320x40 strip sprites with DMA ping-pong. Arduino only.
#pragma once
#include <LovyanGFX.hpp>
#include "config.h"
#include "gfx.h"

typedef void (*StripFn)(Strip &s, void *ctx);

void displayBegin(uint8_t rotation);          // init panel, DMA, backlight (rotation 1 or 3)
void displaySetRotation(uint8_t rotation);
void displaySetBrightness(int percent);       // 10..100 (PWM on pin 21)
// Render and push every strip that intersects rows [yDirty0, yDirty1] (inclusive). Only the
// rows inside the band are sent to the panel. fn is called once per strip with a Strip whose
// px points at a 320x40 RGB565 (swapped) buffer; fn must write all 320x40 pixels.
void displayFrame(StripFn fn, void *ctx, int yDirty0, int yDirty1);
float displayFps();                           // displayFrame() calls per second (1 s average)
uint32_t displayFrameUs();                    // duration of the last displayFrame() in us
// The LGFX_Sprite that owns a strip buffer (for text/primitives). base = start of the 320x40
// buffer (Strip.px with the column offset removed). Returns nullptr if base is unknown.
lgfx::LGFX_Sprite *displaySpriteFor(const uint16_t *base);
