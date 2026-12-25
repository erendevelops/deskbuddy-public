// Platform-independent strip + colour helpers (also compiled on the host for tests).
#pragma once
#include <stdint.h>

// RGB565 in the byte order LovyanGFX 16-bit sprites store in memory (big-endian / swapped).
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
  return (uint16_t)((c << 8) | (c >> 8));
}
static inline void unpack565(uint16_t swapped, uint8_t &r, uint8_t &g, uint8_t &b) {
  uint16_t c = (uint16_t)((swapped << 8) | (swapped >> 8));
  r = (uint8_t)(((c >> 11) & 0x1F) * 255 / 31);
  g = (uint8_t)(((c >> 5) & 0x3F) * 255 / 63);
  b = (uint8_t)((c & 0x1F) * 255 / 31);
}

// One horizontal band of the screen being rendered.
// px[y * stride + x] covers screen rows y0 .. y0+h-1, columns 0 .. w-1.
// xOff: the page's horizontal pager offset in pixels (page content at screen x = contentX + xOff).
struct Strip {
  uint16_t *px;
  int stride;
  int w, h;
  int y0;
  int xOff;
};

// Eye / face moods (driven by touch and AI state).
enum Mood : uint8_t {
  MOOD_NEUTRAL = 0, MOOD_HAPPY, MOOD_SLEEPY, MOOD_ASLEEP, MOOD_SURPRISED,
  MOOD_ANGRY, MOOD_CURIOUS, MOOD_LISTENING, MOOD_THINKING, MOOD_TALKING, MOOD_SAD,
  MOOD_COUNT
};
