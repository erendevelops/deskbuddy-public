#include "display.h"
#include <Arduino.h>

// Panel/bus config copied from firmware/eyes/eyes.ino (confirmed on the user's board).
// Touch is NOT attached here: touch.cpp reads the XPT2046 raw on its own SPI3 bus.
#define PANEL_DRIVER 1
#define INVERT_COLORS 0
// SPI write clock. NOTE: the ESP32 SPI divides the 80 MHz APB clock by an integer, so anything
// from 40 MHz up to (but not including) 80 MHz is really 40 MHz; 55 MHz == 40 MHz. The only
// faster choice is 80000000. If the panel shows snow / wrong pixels, build with
// -DLCD_WRITE_HZ=40000000 (or edit this line).
#ifndef LCD_WRITE_HZ
#define LCD_WRITE_HZ 40000000
#endif

class LGFX : public lgfx::LGFX_Device {
#if PANEL_DRIVER == 2
  lgfx::Panel_ST7789 _panel;
#else
  lgfx::Panel_ILI9341 _panel;
#endif
  lgfx::Bus_SPI _bus;

 public:
  LGFX() {
    {
      auto cfg = _bus.config();
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = LCD_WRITE_HZ;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = PIN_LCD_SCK;
      cfg.pin_mosi = PIN_LCD_MOSI;
      cfg.pin_miso = PIN_LCD_MISO;
      cfg.pin_dc = PIN_LCD_DC;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs = PIN_LCD_CS;
      cfg.pin_rst = -1;
      cfg.pin_busy = -1;
      cfg.panel_width = 240;
      cfg.panel_height = 320;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.readable = true;
      cfg.invert = INVERT_COLORS;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;
      _panel.config(cfg);
    }
    setPanel(&_panel);
  }
};

static LGFX lcd;
static lgfx::LGFX_Sprite strip[2](&lcd);
static uint16_t *stripBuf[2] = {nullptr, nullptr};
static float fps = 0;
static uint32_t frameUs = 0, fpsWindowStart = 0;
static int fpsFrames = 0;

void displaySetBrightness(int percent) {
  if (percent < 10) percent = 10;
  if (percent > 100) percent = 100;
  int duty = 25 + (230 * (percent - 10)) / 90;  // 10% -> 25, 100% -> 255
  ledcWrite(PIN_LCD_BL, duty);
}

void displayBegin(uint8_t rotation) {
  ledcAttach(PIN_LCD_BL, 5000, 8);
  ledcWrite(PIN_LCD_BL, 0);
  lcd.init();
  lcd.initDMA();
  lcd.setRotation(rotation);
  lcd.fillScreen(0);
  for (int i = 0; i < 2; i++) {
    strip[i].setColorDepth(16);
    strip[i].setPsram(false);
    strip[i].createSprite(SCREEN_W, STRIP_H);
    stripBuf[i] = (uint16_t *)strip[i].getBuffer();
    if (!stripBuf[i]) Serial.println("display: strip alloc FAILED");
  }
  displaySetBrightness(BRIGHTNESS_DEFAULT);
  fpsWindowStart = millis();
}

void displaySetRotation(uint8_t rotation) {
  lcd.waitDMA();
  lcd.setRotation(rotation);
  lcd.fillScreen(0);
}

lgfx::LGFX_Sprite *displaySpriteFor(const uint16_t *base) {
  for (int i = 0; i < 2; i++) if (stripBuf[i] == base) return &strip[i];
  return nullptr;
}

void displayFrame(StripFn fn, void *ctx, int yDirty0, int yDirty1) {
  if (!stripBuf[0]) return;
  uint32_t t0 = micros();
  if (yDirty0 < 0) yDirty0 = 0;
  if (yDirty1 > SCREEN_H - 1) yDirty1 = SCREEN_H - 1;
  int cur = 0;
  bool any = false;
  lcd.startWrite();
  for (int i = 0; i < STRIPS; i++) {
    int y0 = i * STRIP_H;
    int ya = y0 > yDirty0 ? y0 : yDirty0;
    int yb = (y0 + STRIP_H - 1) < yDirty1 ? (y0 + STRIP_H - 1) : yDirty1;
    if (yb < ya) continue;
    // Render into buffer 'cur' while the DMA of the other buffer may still be running.
    Strip s{stripBuf[cur], SCREEN_W, SCREEN_W, STRIP_H, y0, 0};
    fn(s, ctx);
    lcd.waitDMA();  // previous strip finished -> its buffer is free, bus idle
    lcd.pushImageDMA(0, ya, SCREEN_W, yb - ya + 1, (const lgfx::swap565_t *)(stripBuf[cur] + (ya - y0) * SCREEN_W));
    cur ^= 1;
    any = true;
  }
  lcd.waitDMA();
  lcd.endWrite();
  frameUs = micros() - t0;
  if (any) fpsFrames++;
  uint32_t now = millis();
  if (now - fpsWindowStart >= 1000) {
    fps = fpsFrames * 1000.0f / (float)(now - fpsWindowStart);
    fpsFrames = 0;
    fpsWindowStart = now;
  }
}

float displayFps() { return fps; }
uint32_t displayFrameUs() { return frameUs; }
