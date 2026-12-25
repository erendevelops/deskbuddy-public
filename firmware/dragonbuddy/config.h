// Shared pins and constants. Owned by the lead; agents read, don't redefine.
#pragma once
#include <stdint.h>

constexpr int SCREEN_W = 320;
constexpr int SCREEN_H = 240;
constexpr int STRIP_H  = 10;                    // 24 strips per frame (2 x 6.4 KB: TLS needs the heap)
constexpr int STRIPS   = SCREEN_H / STRIP_H;

// LCD (SPI2 / HSPI)
constexpr int PIN_LCD_SCK = 14, PIN_LCD_MOSI = 13, PIN_LCD_MISO = 12;
constexpr int PIN_LCD_DC = 2, PIN_LCD_CS = 15, PIN_LCD_BL = 21;
// Touch XPT2046 (SPI3 / VSPI)
constexpr int PIN_TP_SCK = 25, PIN_TP_MOSI = 32, PIN_TP_MISO = 39, PIN_TP_CS = 33, PIN_TP_IRQ = 36;
// Other
constexpr int PIN_SPEAKER = 26;                 // DAC
constexpr int PIN_BOOT_BTN = 0;                 // active low
constexpr int PIN_LED_R = 4, PIN_LED_G = 16, PIN_LED_B = 17;  // active low, keep off

// USB/charging port on the LEFT of the case = rotation 3 (checked on the board). Flippable to 1.
constexpr uint8_t ROTATION_DEFAULT = 3;
constexpr uint8_t ROTATION_FLIPPED = 1;

constexpr int VOLUME_DEFAULT = 5;               // 1..100, user wants quiet
constexpr int BRIGHTNESS_DEFAULT = 80;          // 10..100

constexpr const char *MDNS_NAME = "deskbuddy";  // http://deskbuddy.local/audio (pc/pc_mic.py)

// Pages, left -> right
enum PageId : uint8_t { PAGE_MENU = 0, PAGE_DRAGON = 1, PAGE_DECK = 2, PAGE_CLOCK = 3, PAGE_COUNT = 4 };
