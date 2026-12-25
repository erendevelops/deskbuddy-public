// DragonEyes: big amber dragon eyes, renderer + animation. Pure C++ (host-testable).
// Content space is 320x240; render() writes one strip (swapped RGB565, see gfx.h).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "gfx.h"

class DragonEyes {
public:
  DragonEyes();
  ~DragonEyes();

  bool begin();                           // allocate + bake iris texture (16 KB) and column tables (~12 KB). false = alloc failure
  void update(float dt);                  // dt seconds (clamped to 0.1); all animation is time based
  void render(const Strip &s);            // writes every pixel of s; content x = screen x - s.xOff, outside content = black
  void dirtyBand(int &y0, int &y1) const; // screen rows [y0, y1) that can change while the page is static (xOff == 0)
  void setMood(Mood m);                   // smooth transition, becomes the base mood
  void setMoodFor(Mood m, float seconds); // temporary mood, then back to the base mood
  void lookAt(float nx, float ny);        // -1..1 gaze target (finger); eyes track smoothly
  void clearLook();                       // back to autonomous gaze
  void poke(float nx, float ny);          // tap reaction: flinch squint, surprised, quick look
  void setTalkLevel(float level);         // 0..1 speech envelope
  void blink();                           // blink now
  void setIrisColor(uint8_t index);       // 0 Amber 1 Emerald 2 Ice 3 Violet 4 White 5 Cream; palette rebakes at the next update()
  // idle "quirks": 0 fly chase, 1 sneeze, 2 eye roll, 3 fire flare. Random one every 30-90 s while idle
  // (neutral base mood, no temp mood, no finger for 3 s, not talking); touch / mood change cancels smoothly.
  void playQuirk(uint8_t id);                   // start a quirk now (tests); ignores the idle conditions
  void setQuirksEnabled(bool on);               // default on; off also cancels a running quirk
  bool quirkActive() const { return quirkId_ >= 0; }
  static const int NQUIRKS = 4;
  uint8_t irisColor() const { return colorIdx_; }
  static void irisSwatch(uint8_t index, uint8_t &r, uint8_t &g, uint8_t &b);   // representative iris colour (for UI)
  void freeMemory();                      // release big buffers (call begin() again afterwards, ~30 ms bake)

  // extras
  void setAuto(bool autoBlink, bool autoGaze);  // disable idle blinking / glances (tests)
  void seed(uint32_t s);                        // deterministic randomness
  Mood mood() const { return mood_; }           // current effective mood
  Mood baseMood() const { return base_; }
  bool ready() const { return tex_ != 0; }
  size_t heapBytes() const;                     // heap used by begin()

  static const int NCOLORS = 6;                 // iris colour presets
  static const int NP = 13;                     // animated look parameters
  static const int NCOL = 152;                  // table columns per eye

private:
  struct Tab {
    float oT[NCOL], oB[NCOL], okT[NCOL], okB[NCOL], oh[NCOL];
    float sT[NCOL], sB[NCOL], sk[NCOL];
    int16_t oLo[NCOL], oHi[NCOL], sLo[NCOL], sHi[NCOL];
    uint8_t ofade[NCOL];
  };
  struct EyeS {
    float ecx, ecy, a, b, sgn;
    float ix, iy, R, ts;
    float px, py, pw, ph;
    float glowK;
    float hx[2], hy[2], hr[2], shine;
    bool pOn;                      // oval pupil visible
    int nd;                        // spinner dots (0 = none)
    float dcx[8], dcy[8], dr[8], da[8];
    int x0, yMin, yMax;
  };

  void targetParams(Mood m, int eye, float *p) const;
  void retarget();
  void buildEye(int e, const float *p, float closeAmt);
  void buildTables(int e, const float *p, float closeAmt);
  void buildPalette();
  void bakeTexture();
  void bakeLuts();
  void renderEye(int e, const Strip &s) const;
  float rnd();
  float rndRange(float a, float b);
  void pickGaze();
  void startBlink();
  void updateQuirk(float dt, float &closeAmt);
  void evalQuirk(float t, float dt);
  void cancelQuirk();
  void applyHeat();

  // iris texture + palette + LUTs
  uint8_t *tex_;
  uint16_t *pal_;                 // 768 entries: [0..255] active, [256..511] normal, [512..767] hot (flare)
  Tab *tab_;
  float palWarm_, palBright_;
  uint8_t colorIdx_;
  uint16_t rimLut_[48];
  uint16_t lidBase_;
  uint8_t edgeLut_[24], topLut_[32], glowLut_[20];

  // look parameters per eye (current / target)
  float cur_[2][NP];
  float tgt_[2][NP];

  Mood base_, mood_;
  float tmpTimer_;
  uint32_t rng_;
  float time_;

  // gaze
  float gx_, gy_, gvx_, gvy_;
  float tgx_, tgy_;
  float omega_;
  float sacTimer_;
  bool fingerOn_;
  float fingerX_, fingerY_;
  float fingerHold_;
  float pokeT_, pokeX_, pokeY_;

  // blink
  bool autoBlink_, autoGaze_;
  float blinkTimer_, blinkT_;
  bool blinking_, blinkDouble_;
  float blinkSlow_;
  float blinkC_;

  // quirks
  bool quirksOn_, qCancel_;
  int quirkId_, lastQuirk_;
  float quirkT_, quirkDur_, quirkTimer_, qW_, fingerAge_;
  uint32_t qrng_;
  float qph_[8], qNextSac_, qTHold_;
  float qsx_[2], qsy_[2], qvx_[2], qvy_[2];     // quirk gaze springs per eye
  float qGw_, qGx_[2], qGy_[2];                 // gaze override weight / absolute gaze per eye
  float qClose_, qUp_, qPup_, qShake_, qSquash_, qHeat_;
  int palHeatQ_;
  float qrnd();

  float spinM_, spinPh_;   // THINKING spinner morph 0..1 and rotation phase (rad)
  float talkTarget_, talk_;
  float baseClose_;
  EyeS eye_[2];
};
