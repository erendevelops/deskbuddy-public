// DragonEyes renderer. Pure C++ (no Arduino / LovyanGFX), compiles on ESP32 and the PC.
//
// Rendering model (everything float32 + small integer maths, no per-pixel sqrt):
//  * Per eye, per frame, update() builds column tables: for every screen column the top / bottom
//    of the eye opening (ellipse clipped by animated eyelid curves) and of the lid socket, plus the
//    edge slope normalisation used for analytic anti-aliasing (signed distance in pixels).
//  * render() fills the strip black, then per row/eye walks the columns: socket / lid / lash rim,
//    or eyeball = iris texture (8-bit, 128x128) -> palette -> pupil (analytic rounded ellipse) -> lid shadow ->
//    fixed specular highlights.
//  * Colours are native RGB565 internally, byte swapped on store (gfx.h convention).
#include "eyes.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

namespace {

const float PI_F = 3.14159265f;

// ---- geometry (content space 320x240) ----
const float CX_L = 82.0f, CX_R = 238.0f, CY = 120.0f;
const float EYE_A = 64.0f, EYE_B = 60.0f;      // eye opening half axes
const float SOCK_A = 74.0f, SOCK_B = 70.0f;    // lid socket half axes
const float IRIS_R = 54.0f;                    // iris radius on screen
const int TEXN = 128;                          // iris texture size
const float TEX_IRIS_R = 60.0f;                // iris radius in texels
const float RIM_EXT = 14.0f;
const int NDOT = 8;                            // THINKING spinner dots
const float SPIN_RING = 23.0f, SPIN_DOT = 5.8f; // ring radius / lead dot radius (px, at scale 1)
const float SPIN_MORPH = 0.25f, SPIN_PERIOD = 1.2f;                   // lid rim / shading falloff in px

enum { P_UP = 0, P_TILTU, P_CURVEU, P_LOW, P_TILTL, P_BOWL, P_PW, P_PHF, P_SCALE, P_WARM, P_BRIGHT, P_SHINE, P_YOFF };

static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline float smooth01(float e0, float e1, float x) {
  float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

// native RGB565
static inline uint16_t pk(float r, float g, float b) {
  int ri = (int)(clampf(r, 0.0f, 255.0f) + 0.5f), gi = (int)(clampf(g, 0.0f, 255.0f) + 0.5f), bi = (int)(clampf(b, 0.0f, 255.0f) + 0.5f);
  return (uint16_t)(((ri & 0xF8) << 8) | ((gi & 0xFC) << 3) | (bi >> 3));
}
static inline uint16_t swp(uint16_t c) { return (uint16_t)((c << 8) | (c >> 8)); }
static const uint32_t MASK565 = 0x07E0F81Fu;
// c * f / 32, f in 0..32
static inline uint16_t shade565(uint16_t c, int f) {
  uint32_t x = ((uint32_t)c | ((uint32_t)c << 16)) & MASK565;
  x = (x * (uint32_t)f) >> 5;
  x &= MASK565;
  return (uint16_t)(x | (x >> 16));
}
// a * al / 32 + b * (32 - al) / 32, al in 0..32
static inline uint16_t mix565(uint16_t a, uint16_t b, int al) {
  uint32_t xa = ((uint32_t)a | ((uint32_t)a << 16)) & MASK565;
  uint32_t xb = ((uint32_t)b | ((uint32_t)b << 16)) & MASK565;
  uint32_t x = (xa * (uint32_t)al + xb * (uint32_t)(32 - al)) >> 5;
  x &= MASK565;
  return (uint16_t)(x | (x >> 16));
}

static float atan2fast(float y, float x) {
  float ax = fabsf(x), ay = fabsf(y);
  float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
  float a = mn / (mx + 1e-9f);
  float s = a * a;
  float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
  if (ay > ax) r = 1.57079637f - r;
  if (x < 0) r = PI_F - r;
  if (y < 0) r = -r;
  return r;
}

// cyclic value noise (cosine interpolated)
static float vnoise(const uint8_t *tbl, int n, float pos) {
  float fl = floorf(pos);
  float f = pos - fl;
  int i0 = ((int)fl) % n;
  if (i0 < 0) i0 += n;
  int i1 = i0 + 1;
  if (i1 >= n) i1 = 0;
  float t = 0.5f - 0.5f * cosf(f * PI_F);
  return (tbl[i0] * (1.0f - t) + tbl[i1] * t) * (1.0f / 255.0f);
}

struct Key { float t, r, g, b; };
// Iris colour presets: 6 gradient stops each (limbal dark -> mid fibres -> bright inner glow at the pupil)
// plus the glow tint that bleeds from the pupil. Index 0 is the original amber look.
struct IrisPreset { Key k[6]; uint8_t glow[3]; };
static const IrisPreset PRESETS[DragonEyes::NCOLORS] = {
  /* 0 Amber   */ {{{0.00f, 26, 10, 3}, {0.16f, 118, 44, 6}, {0.38f, 205, 92, 5}, {0.60f, 245, 148, 12}, {0.80f, 255, 198, 42}, {1.00f, 255, 236, 128}}, {255, 205, 90}},
  /* 1 Emerald */ {{{0.00f, 3, 16, 8}, {0.16f, 8, 66, 30}, {0.38f, 16, 128, 58}, {0.60f, 40, 188, 92}, {0.80f, 110, 236, 138}, {1.00f, 204, 255, 190}}, {120, 245, 150}},
  /* 2 Ice     */ {{{0.00f, 4, 12, 26}, {0.16f, 18, 56, 112}, {0.38f, 38, 122, 196}, {0.60f, 84, 190, 240}, {0.80f, 170, 232, 255}, {1.00f, 240, 255, 255}}, {150, 225, 255}},
  /* 3 Violet  */ {{{0.00f, 14, 5, 26}, {0.16f, 58, 24, 118}, {0.38f, 114, 52, 198}, {0.60f, 168, 96, 240}, {0.80f, 212, 154, 255}, {1.00f, 246, 222, 255}}, {205, 150, 255}},
  /* 4 White   */ {{{0.00f, 14, 15, 18}, {0.16f, 70, 74, 82}, {0.38f, 150, 155, 165}, {0.60f, 208, 212, 220}, {0.80f, 240, 242, 246}, {1.00f, 255, 255, 255}}, {235, 240, 255}},
  /* 5 Cream   */ {{{0.00f, 22, 16, 8}, {0.16f, 96, 74, 44}, {0.38f, 176, 148, 104}, {0.60f, 222, 200, 158}, {0.80f, 244, 230, 198}, {1.00f, 255, 248, 230}}, {255, 240, 205}},
};
static void ramp(const Key *K, float t, float &r, float &g, float &b) {
  const int n = 6;
  if (t <= K[0].t) { r = K[0].r; g = K[0].g; b = K[0].b; return; }
  for (int i = 1; i < n; i++) {
    if (t <= K[i].t) {
      float u = (t - K[i - 1].t) / (K[i].t - K[i - 1].t);
      r = K[i - 1].r + (K[i].r - K[i - 1].r) * u;
      g = K[i - 1].g + (K[i].g - K[i - 1].g) * u;
      b = K[i - 1].b + (K[i].b - K[i - 1].b) * u;
      return;
    }
  }
  r = K[n - 1].r; g = K[n - 1].g; b = K[n - 1].b;
}

}  // namespace

// ---------------------------------------------------------------- lifecycle

DragonEyes::DragonEyes()
    : tex_(0), pal_(0), tab_(0), palWarm_(99.0f), palBright_(99.0f), colorIdx_(0), lidBase_(0),
      base_(MOOD_NEUTRAL), mood_(MOOD_NEUTRAL), tmpTimer_(0), rng_(0x1234567u), time_(0),
      gx_(0), gy_(0), gvx_(0), gvy_(0), tgx_(0), tgy_(0), omega_(30.0f), sacTimer_(1.0f),
      fingerOn_(false), fingerX_(0), fingerY_(0), fingerHold_(0), pokeT_(10.0f), pokeX_(0), pokeY_(0),
      autoBlink_(true), autoGaze_(true), blinkTimer_(2.0f), blinkT_(0), blinking_(false), blinkDouble_(false),
      blinkSlow_(1.0f), blinkC_(0),
      quirksOn_(true), qCancel_(false), quirkId_(-1), lastQuirk_(-1), quirkT_(0), quirkDur_(1), quirkTimer_(45.0f), qW_(0), fingerAge_(100.0f),
      qrng_(0x9E3779B9u), qNextSac_(0), qTHold_(0), qGw_(0), qClose_(0), qUp_(0), qPup_(1.0f), qShake_(0), qSquash_(0), qHeat_(0), palHeatQ_(-1),
      spinM_(0), spinPh_(0), talkTarget_(0), talk_(0), baseClose_(0) {
  memset(rimLut_, 0, sizeof(rimLut_));
  memset(edgeLut_, 0, sizeof(edgeLut_));
  memset(topLut_, 0, sizeof(topLut_));
  memset(glowLut_, 0, sizeof(glowLut_));
  memset(cur_, 0, sizeof(cur_));
  memset(tgt_, 0, sizeof(tgt_));
  memset(eye_, 0, sizeof(eye_));
  memset(qph_, 0, sizeof(qph_));
  memset(qsx_, 0, sizeof(qsx_)); memset(qsy_, 0, sizeof(qsy_)); memset(qvx_, 0, sizeof(qvx_)); memset(qvy_, 0, sizeof(qvy_));
  memset(qGx_, 0, sizeof(qGx_)); memset(qGy_, 0, sizeof(qGy_));
}

DragonEyes::~DragonEyes() { freeMemory(); }

size_t DragonEyes::heapBytes() const {
  return (size_t)TEXN * TEXN + 768 * sizeof(uint16_t) + 2 * sizeof(Tab);
}

void DragonEyes::freeMemory() {
  free(tex_); tex_ = 0;
  free(pal_); pal_ = 0;
  free(tab_); tab_ = 0;
}

bool DragonEyes::begin() {
  freeMemory();
  tex_ = (uint8_t *)malloc((size_t)TEXN * TEXN);
  pal_ = (uint16_t *)malloc(768 * sizeof(uint16_t));
  tab_ = (Tab *)malloc(2 * sizeof(Tab));
  if (!tex_ || !pal_ || !tab_) { freeMemory(); return false; }
  memset(tab_, 0, 2 * sizeof(Tab));
  bakeTexture();
  bakeLuts();
  palWarm_ = 99.0f; palHeatQ_ = -1;
  retarget();
  for (int e = 0; e < 2; e++) memcpy(cur_[e], tgt_[e], sizeof(cur_[e]));
  baseClose_ = (mood_ == MOOD_ASLEEP) ? 1.0f : 0.0f;
  update(0.0f);
  return true;
}

void DragonEyes::setIrisColor(uint8_t index) {
  if (index >= NCOLORS) index = 0;
  if (index == colorIdx_) return;
  colorIdx_ = index;
  bakeLuts();                  // rim tint follows the colour (cheap)
  palWarm_ = 99.0f;            // palette is rebuilt at the start of the next update(), i.e. between frames
}

void DragonEyes::irisSwatch(uint8_t index, uint8_t &r, uint8_t &g, uint8_t &b) {
  if (index >= NCOLORS) index = 0;
  float fr, fg, fb;
  ramp(PRESETS[index].k, 0.66f, fr, fg, fb);
  r = (uint8_t)(fr + 0.5f); g = (uint8_t)(fg + 0.5f); b = (uint8_t)(fb + 0.5f);
}

// ---------------------------------------------------------------- baking

void DragonEyes::bakeTexture() {
  uint8_t n1[256], n2[512], n3[64];
  uint32_t s = 0xC0FFEEu;
  for (int i = 0; i < 256; i++) { s = s * 1664525u + 1013904223u; n1[i] = (uint8_t)(s >> 24); }
  for (int i = 0; i < 512; i++) { s = s * 1664525u + 1013904223u; n2[i] = (uint8_t)(s >> 24); }
  for (int i = 0; i < 64; i++) { s = s * 1664525u + 1013904223u; n3[i] = (uint8_t)(s >> 24); }
  const float c0 = (TEXN - 1) * 0.5f;
  for (int y = 0; y < TEXN; y++) {
    for (int x = 0; x < TEXN; x++) {
      float dx = (x - c0) / TEX_IRIS_R, dy = (y - c0) / TEX_IRIS_R;
      float r = sqrtf(dx * dx + dy * dy);
      uint8_t v;
      if (r >= 1.0f) {
        v = 0;
      } else {
        float th = (atan2fast(dy, dx) + PI_F) * (1.0f / (2.0f * PI_F));
        float tw = th + 0.010f * sinf(r * 9.0f + th * 31.0f);
        float f1 = vnoise(n1, 256, tw * 150.0f);
        float f2 = vnoise(n2, 512, tw * 256.0f + r * 3.0f);
        float f = (f1 * 0.62f + f2 * 0.38f - 0.5f) * 2.0f;                 // -1..1 radial streaks
        float amp = 0.24f * smooth01(0.10f, 0.35f, r) * (1.0f - 0.55f * smooth01(0.80f, 1.0f, r));
        float base = 0.93f - 0.64f * smooth01(0.16f, 0.95f, r);
        float t = base + amp * f;
        // collarette ring + crypts
        float ringR = 0.42f + 0.035f * (vnoise(n3, 64, th * 64.0f) - 0.5f) * 2.0f;
        float rr = (r - ringR) / 0.030f;
        t += 0.10f * expf(-rr * rr);
        float cr = vnoise(n2, 512, th * 160.0f + 11.0f);
        if (cr > 0.72f) t -= 0.22f * smooth01(0.72f, 0.92f, cr) * smooth01(0.45f, 0.62f, r) * (1.0f - smooth01(0.78f, 0.92f, r));
        // soft caustic on the lower half
        t += 0.14f * smooth01(0.1f, 0.8f, dy) * smooth01(0.45f, 0.85f, r);
        // limbal ring
        t *= 1.0f - 0.90f * smooth01(0.80f, 1.0f, r);
        t = clampf(t, 0.0f, 1.0f);
        v = (uint8_t)(1 + (int)(t * 253.0f));
      }
      tex_[y * TEXN + x] = v;
    }
  }
}

void DragonEyes::bakeLuts() {
  lidBase_ = pk(6, 3, 1);
  for (int n = 0; n < 48; n++) {
    float d = n / 3.0f;
    // no amber lash line and no brown halo: the eye ends directly against the dark lid
    float ar = fmaxf(0.0f, 1.0f - d / 4.0f);
    ar = ar * ar * 0.55f;
    float tr = 44, tg = 19, tb = 6;                       // amber rim tint
    if (colorIdx_ != 0) {                                  // other presets: rim follows the limbal colour
      const Key &k = PRESETS[colorIdx_].k[1];
      tr = k.r * 0.37f; tg = k.g * 0.37f; tb = k.b * 0.37f;
    }
    float r = 6 + (tr - 6) * ar, g = 3 + (tg - 3) * ar, b = 1 + (tb - 1) * ar;
    rimLut_[n] = pk(r, g, b);
  }
  for (int i = 0; i < 24; i++) edgeLut_[i] = (uint8_t)(32.0f * (0.52f + 0.48f * smooth01(0.0f, 9.0f, i * 0.5f)) + 0.5f);
  for (int i = 0; i < 32; i++) topLut_[i] = (uint8_t)(32.0f * (0.42f + 0.58f * smooth01(0.0f, 14.0f, i * 0.5f)) + 0.5f);
  for (int i = 0; i < 20; i++) {
    float e = i * 0.5f;
    float k = fmaxf(0.0f, 1.0f - e / 9.0f);
    glowLut_[i] = (uint8_t)(32.0f * 0.62f * k * k + 0.5f);
  }
}

void DragonEyes::buildPalette() {
  float warm = cur_[0][P_WARM], bright = cur_[0][P_BRIGHT];
  const bool rebuilt = !(fabsf(warm - palWarm_) < 0.004f && fabsf(bright - palBright_) < 0.004f);
  uint16_t *pn = pal_ + 256, *ph = pal_ + 512;
  if (rebuilt) {
    palWarm_ = warm; palBright_ = bright;
    float gS = 1.0f + 0.16f * warm, bS = 1.0f + 0.5f * warm;
    float r, g, b;
    const Key *K = PRESETS[colorIdx_].k;
    pn[0] = pk(K[0].r * bright, K[0].g * bright, K[0].b * bright);
    ph[0] = pn[0];
    for (int i = 1; i < 256; i++) {
      ramp(K, (i - 1) / 254.0f, r, g, b);
      float nr = r * bright, ng = g * gS * bright, nb = b * bS * bright;
      pn[i] = pk(nr, ng, nb);
      // fire flare palette: ~1.5x brighter and pushed towards glowing embers, whatever the iris colour
      float l = (0.30f * nr + 0.59f * ng + 0.11f * nb) * (1.0f / 255.0f);
      if (l > 1.0f) l = 1.0f;
      float er = 255.0f * clampf(l * 2.0f, 0.0f, 1.0f), eg = 255.0f * clampf(l * l * 1.7f, 0.0f, 1.0f), eb = 255.0f * l * l * l * 0.30f;
      ph[i] = pk(1.5f * nr + 0.25f * (er - nr), 1.5f * ng + 0.25f * (eg - ng), 1.5f * nb + 0.25f * (eb - nb));
    }
  }
  int hq = (int)(clampf(qHeat_, 0.0f, 1.0f) * 32.0f + 0.5f);
  if (rebuilt || hq != palHeatQ_) {
    palHeatQ_ = hq;
    if (hq == 0) memcpy(pal_, pn, 256 * sizeof(uint16_t));
    else for (int i = 0; i < 256; i++) pal_[i] = mix565(ph[i], pn[i], hq);
  }
}

// ---------------------------------------------------------------- moods / params

//             up    tiltU curveU low   tiltL bowL  pw(ratio) phf   scale warm  bright shine yoff
void DragonEyes::targetParams(Mood m, int eye, float *p) const {
  static const float T[MOOD_COUNT][NP] = {
    /* NEUTRAL   */ {0.05f, 0.16f, 0.20f, 0.00f, 0.00f, 0.15f, 0.40f, 0.90f, 1.00f, 0.0f, 1.00f, 1.0f, 0.0f},
    /* HAPPY     */ {0.00f, 0.00f, 0.10f, 0.60f, 0.00f, 0.28f, 0.60f, 0.88f, 1.00f, 0.3f, 1.06f, 1.0f, 11.0f},
    /* SLEEPY    */ {0.42f, 0.05f, 0.30f, 0.08f, 0.00f, 0.00f, 0.50f, 0.90f, 1.00f, -0.1f, 0.82f, 0.8f, 6.0f},
    /* ASLEEP    */ {0.30f, 0.05f, 0.30f, 0.08f, 0.00f, 0.00f, 0.50f, 0.90f, 1.00f, -0.1f, 0.70f, 0.0f, 6.0f},
    /* SURPRISED */ {-0.12f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.26f, 0.80f, 1.08f, 0.0f, 1.06f, 1.0f, 0.0f},
    /* ANGRY     */ {0.16f, 0.88f, 0.06f, 0.10f, -0.15f, 0.00f, 0.25f, 0.92f, 1.00f, -0.7f, 1.00f, 0.9f, 0.0f},
    /* CURIOUS   */ {0.00f, -0.05f, 0.15f, 0.00f, 0.00f, 0.00f, 0.58f, 0.90f, 1.05f, 0.1f, 1.04f, 1.0f, 0.0f},
    /* LISTENING */ {0.00f, 0.05f, 0.15f, 0.00f, 0.00f, 0.00f, 0.64f, 0.90f, 1.05f, 0.2f, 1.05f, 1.0f, 0.0f},
    /* THINKING  */ {0.12f, 0.22f, 0.20f, 0.06f, 0.00f, 0.00f, 0.40f, 0.90f, 1.00f, 0.0f, 1.00f, 1.0f, 0.0f},
    /* TALKING   */ {0.05f, 0.12f, 0.20f, 0.04f, 0.00f, 0.00f, 0.46f, 0.90f, 1.00f, 0.1f, 1.02f, 1.0f, 0.0f},
    /* SAD       */ {0.12f, -0.50f, 0.15f, 0.06f, 0.00f, 0.10f, 0.56f, 0.90f, 1.00f, -0.3f, 0.88f, 1.0f, 5.0f},
  };
  int mi = (int)m;
  if (mi < 0 || mi >= (int)MOOD_COUNT) mi = 0;
  for (int i = 0; i < NP; i++) p[i] = T[mi][i];
  if (m == MOOD_CURIOUS) {
    if (eye == 0) { p[P_UP] = -0.05f; p[P_TILTU] = -0.12f; p[P_PW] = 0.62f; p[P_SCALE] = 1.07f; }
    else { p[P_UP] = 0.20f; p[P_TILTU] = 0.22f; p[P_PW] = 0.50f; p[P_SCALE] = 1.00f; }
  } else if (m == MOOD_THINKING) {
    if (eye == 1) { p[P_UP] = 0.02f; p[P_TILTU] = 0.05f; p[P_SCALE] = 1.04f; }
  }
}

void DragonEyes::retarget() {
  for (int e = 0; e < 2; e++) targetParams(mood_, e, tgt_[e]);
}

void DragonEyes::setMood(Mood m) {
  if (m != base_) cancelQuirk();
  base_ = m;
  if (tmpTimer_ <= 0.0f) { mood_ = m; retarget(); }
  pickGaze();
}

void DragonEyes::setMoodFor(Mood m, float seconds) {
  cancelQuirk();
  mood_ = m;
  tmpTimer_ = seconds;
  retarget();
  pickGaze();
}

void DragonEyes::lookAt(float nx, float ny) {
  cancelQuirk();
  fingerAge_ = 0.0f;
  fingerOn_ = true;
  fingerX_ = clampf(nx, -1.0f, 1.0f);
  fingerY_ = clampf(ny, -1.0f, 1.0f);
  fingerHold_ = 0.6f;
}

void DragonEyes::clearLook() { fingerOn_ = false; }

void DragonEyes::poke(float nx, float ny) {
  cancelQuirk();
  fingerAge_ = 0.0f;
  pokeT_ = 0.0f;
  pokeX_ = clampf(nx, -1.0f, 1.0f);
  pokeY_ = clampf(ny, -1.0f, 1.0f);
  setMoodFor(MOOD_SURPRISED, 0.9f);
}

void DragonEyes::setTalkLevel(float level) {
  talkTarget_ = clampf(level, 0.0f, 1.0f);
  if (talkTarget_ > 0.05f) cancelQuirk();
}

void DragonEyes::blink() { if (!blinking_) startBlink(); }

void DragonEyes::setAuto(bool autoBlink, bool autoGaze) { autoBlink_ = autoBlink; autoGaze_ = autoGaze; }

void DragonEyes::seed(uint32_t s) {
  rng_ = s ? s : 1u;
  qrng_ = (s ? s : 1u) * 2654435761u + 0x9E3779B9u;
  if (!qrng_) qrng_ = 1u;
  quirkTimer_ = 30.0f + 60.0f * qrnd();
}

void DragonEyes::dirtyBand(int &y0, int &y1) const {
  // socket top >= 120-70-4 = 46, bottom <= 120+3.3+4+1.5+11+70+2 = 212 (max y offset of any mood)
  y0 = 40;
  y1 = 216;
}

float DragonEyes::rnd() {
  rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
  return (float)(rng_ & 0xFFFFFFu) * (1.0f / 16777216.0f);
}
float DragonEyes::qrnd() {
  qrng_ ^= qrng_ << 13; qrng_ ^= qrng_ >> 17; qrng_ ^= qrng_ << 5;
  return (float)(qrng_ & 0xFFFFFFu) * (1.0f / 16777216.0f);
}
float DragonEyes::rndRange(float a, float b) { return a + (b - a) * rnd(); }

void DragonEyes::startBlink() {
  blinking_ = true;
  blinkT_ = 0.0f;
  blinkSlow_ = (mood_ == MOOD_SLEEPY) ? 1.9f : 1.0f;
}

// choose the next autonomous gaze target
void DragonEyes::pickGaze() {
  float x = 0, y = 0, hold = 2.0f;
  omega_ = 42.0f;
  switch (mood_) {
    case MOOD_THINKING:
      x = (rnd() < 0.5f ? -1.0f : 1.0f) * rndRange(0.45f, 0.8f); y = -rndRange(0.5f, 0.8f);
      hold = rndRange(1.6f, 3.2f); omega_ = 9.0f; break;
    case MOOD_SAD:
      x = rndRange(-0.35f, 0.35f); y = rndRange(0.30f, 0.55f); hold = rndRange(1.5f, 3.5f); omega_ = 12.0f; break;
    case MOOD_SLEEPY:
      x = rndRange(-0.4f, 0.4f); y = rndRange(0.1f, 0.4f); hold = rndRange(2.0f, 4.0f); omega_ = 12.0f; break;
    case MOOD_ASLEEP:
      x = 0; y = 0.1f; hold = 3.0f; omega_ = 8.0f; break;
    case MOOD_SURPRISED:
      x = rndRange(-0.12f, 0.12f); y = rndRange(-0.12f, 0.05f); hold = rndRange(0.6f, 1.5f); omega_ = 30.0f; break;
    case MOOD_ANGRY:
      x = rndRange(-0.18f, 0.18f); y = rndRange(-0.05f, 0.12f); hold = rndRange(1.2f, 2.8f); omega_ = 50.0f; break;
    case MOOD_LISTENING:
      x = rndRange(-0.25f, 0.25f); y = rndRange(-0.15f, 0.1f); hold = rndRange(1.0f, 2.2f); omega_ = 18.0f; break;
    case MOOD_TALKING:
      x = rndRange(-0.45f, 0.45f); y = rndRange(-0.25f, 0.25f); hold = rndRange(0.8f, 2.0f); omega_ = 36.0f; break;
    default: {
      float r = rnd();
      if (r < 0.22f) { x = 0; y = 0; hold = rndRange(1.4f, 3.0f); }               // look at the viewer
      else if (r < 0.40f) { x = tgx_ + rndRange(-0.12f, 0.12f); y = tgy_ + rndRange(-0.1f, 0.1f); hold = rndRange(0.3f, 0.9f); }  // micro saccade
      else { x = rndRange(-0.9f, 0.9f); y = rndRange(-0.55f, 0.5f); hold = rndRange(0.8f, 3.2f); }
      break;
    }
  }
  tgx_ = clampf(x, -1.0f, 1.0f);
  tgy_ = clampf(y, -1.0f, 1.0f);
  sacTimer_ = hold;
}

// ---------------------------------------------------------------- quirks

static inline float blinkPulse(float t, float t0, float cd, float hd, float od) {
  float u = t - t0;
  if (u <= 0.0f) return 0.0f;
  if (u < cd) { float k = u / cd; return k * k * (3.0f - 2.0f * k); }
  if (u < cd + hd) return 1.0f;
  if (u < cd + hd + od) { float k = (u - cd - hd) / od; return 1.0f - k * k * (3.0f - 2.0f * k); }
  return 0.0f;
}

void DragonEyes::playQuirk(uint8_t id) {
  if (id >= NQUIRKS) return;
  quirkId_ = id; lastQuirk_ = id;
  quirkT_ = 0.0f; qW_ = 0.0f; qCancel_ = false;
  static const float DUR[NQUIRKS] = {5.4f, 2.0f, 1.6f, 1.8f};
  quirkDur_ = DUR[id];
  for (int i = 0; i < 8; i++) qph_[i] = qrnd() * 2.0f * PI_F;
  qNextSac_ = 0.0f; qTHold_ = 0.0f;
  for (int e = 0; e < 2; e++) { qsx_[e] = gx_; qsy_[e] = gy_; qvx_[e] = gvx_; qvy_[e] = gvy_; }
}

void DragonEyes::setQuirksEnabled(bool on) {
  quirksOn_ = on;
  if (!on) cancelQuirk();
}

void DragonEyes::cancelQuirk() { if (quirkId_ >= 0) qCancel_ = true; }

// raw (unweighted) quirk effects at time t; also steps the per-eye gaze springs
void DragonEyes::evalQuirk(float t, float dt) {
  float tx[2] = {0, 0}, ty[2] = {0, 0}, om = 30.0f;
  float gw = 0, close = 0, up = 0, pup = 1.0f, shake = 0, squash = 0, heat = 0;
  switch (quirkId_) {
    case 0: {   // fly chase, lands on the nose
      const float LAND = 3.5f, CROSS_END = 4.7f;
      gw = 1.0f - smooth01(4.9f, 5.4f, t);
      if (t < LAND) {
        if (t >= qNextSac_) { qTHold_ = t; qNextSac_ = t + 0.20f + 0.25f * qrnd(); }
        float xs = 0, ys = 0;
        for (int k = 0; k < 2; k++) {
          float tt = k == 0 ? t : qTHold_;
          float px = 0.55f * sinf(1.9f * tt + qph_[0]) + 0.30f * sinf(3.3f * tt + qph_[1]) + 0.15f * sinf(5.7f * tt + qph_[2]);
          float py = 0.50f * sinf(1.5f * tt + qph_[3]) + 0.30f * sinf(2.9f * tt + qph_[4]) + 0.20f * sinf(4.7f * tt + qph_[5]);
          xs += 0.5f * px; ys += 0.5f * py;
        }
        tx[0] = tx[1] = 0.95f * xs; ty[0] = ty[1] = 0.80f * ys - 0.05f;
        om = 24.0f;
      } else if (t < CROSS_END) {
        tx[0] = 1.10f; tx[1] = -1.10f; ty[0] = ty[1] = 0.85f;     // cross-eyed on the nose
        om = 34.0f;
      } else {
        float u = t - CROSS_END;
        float jx = u < 0.7f ? 0.45f * expf(-3.5f * u) * sinf(2.0f * PI_F * 3.2f * u) : 0.0f;   // head-shake jiggle
        tx[0] = tx[1] = jx; ty[0] = ty[1] = 0.05f;
        om = 30.0f;
      }
      pup = 1.0f + 0.24f * (1.0f - 0.55f * smooth01(3.4f, 3.7f, t)) * (1.0f - smooth01(4.4f, 4.9f, t));
      close = fmaxf(blinkPulse(t, 4.15f, 0.05f, 0.02f, 0.09f), blinkPulse(t, 4.40f, 0.05f, 0.02f, 0.09f));
      break;
    }
    case 1: {   // sneeze
      float fl = 0.0f;
      static const float FT[3] = {0.27f, 0.37f, 0.47f};
      for (int k = 0; k < 3; k++) {
        float u = (t - FT[k]) / 0.07f;
        if (u > 0.0f && u < 1.0f) fl += 0.08f * sinf(PI_F * u);
      }
      close = 0.45f * smooth01(0.0f, 0.3f, t) + fl + 0.55f * smooth01(0.55f, 0.67f, t);
      close *= 1.0f - smooth01(0.95f, 1.22f, t);
      close = fmaxf(close, blinkPulse(t, 1.30f, 0.17f, 0.03f, 0.22f));
      if (close > 1.0f) close = 1.0f;
      pup = 1.0f - 0.22f * smooth01(0.05f, 0.4f, t) * (1.0f - smooth01(0.9f, 1.3f, t));
      squash = smooth01(0.55f, 0.67f, t) * (1.0f - smooth01(0.95f, 1.12f, t));
      float u = t - 0.67f;
      if (u > 0.0f && u < 0.28f) shake = 6.0f * (1.0f - smooth01(0.0f, 0.28f, u)) * sinf(2.0f * PI_F * 12.0f * u);
      gw = 1.0f - smooth01(1.7f, 2.0f, t);
      if (t < 0.67f) { tx[0] = tx[1] = 0.0f; ty[0] = ty[1] = -0.30f; om = 12.0f; }
      else if (t < 1.25f) { tx[0] = tx[1] = 0.0f; ty[0] = ty[1] = 0.45f; om = 25.0f; }
      else { tx[0] = -0.42f; tx[1] = 0.42f; ty[0] = ty[1] = 0.12f; om = 9.0f; }   // dazed, eyes drift apart
      break;
    }
    case 2: {   // eye roll: up -> left -> down -> right -> up (viewer's view), sassy lids
      float th = 2.0f * PI_F * smooth01(0.25f, 1.2f, t);
      float k = 1.0f - smooth01(1.12f, 1.45f, t);
      tx[0] = tx[1] = -0.95f * sinf(th) * k;
      ty[0] = ty[1] = -0.85f * cosf(th) * k;
      om = 34.0f;
      gw = 1.0f - smooth01(1.35f, 1.6f, t);
      up = 0.26f * smooth01(0.05f, 0.35f, t) * (1.0f - smooth01(1.15f, 1.5f, t));
      break;
    }
    default: {  // fire flare: embers flicker, pupils narrow a little
      float env = smooth01(0.0f, 0.5f, t) * (1.0f - smooth01(1.2f, 1.8f, t));
      float f = 0.5f * sinf(2.0f * PI_F * 3.1f * t + qph_[0]) + 0.3f * sinf(2.0f * PI_F * 5.9f * t + qph_[1]) + 0.2f * sinf(2.0f * PI_F * 8.3f * t + qph_[2]);
      heat = clampf(env * (0.86f + 0.22f * f), 0.0f, 1.0f);
      pup = 1.0f - 0.14f * env;
      break;
    }
  }
  // per-eye critically damped gaze springs (exact solution)
  if (om > 0.0f) {
    float ex = expf(-om * dt);
    for (int e = 0; e < 2; e++) {
      float dx = qsx_[e] - tx[e], ax = (qvx_[e] + om * dx) * dt;
      qsx_[e] = tx[e] + (dx + ax) * ex; qvx_[e] = (qvx_[e] - om * ax) * ex;
      float dy = qsy_[e] - ty[e], ay = (qvy_[e] + om * dy) * dt;
      qsy_[e] = ty[e] + (dy + ay) * ex; qvy_[e] = (qvy_[e] - om * ay) * ex;
    }
  }
  float w = qW_ * qW_ * (3.0f - 2.0f * qW_);
  qGw_ = gw * w; qGx_[0] = qsx_[0]; qGx_[1] = qsx_[1]; qGy_[0] = qsy_[0]; qGy_[1] = qsy_[1];
  qClose_ = close * w; qUp_ = up * w; qPup_ = 1.0f + (pup - 1.0f) * w;
  qShake_ = shake * w; qSquash_ = squash * w; qHeat_ = heat * w;
}

void DragonEyes::updateQuirk(float dt, float &closeAmt) {
  fingerAge_ += dt;
  if (fingerAge_ > 1000.0f) fingerAge_ = 1000.0f;
  const bool calm = base_ == MOOD_NEUTRAL && mood_ == MOOD_NEUTRAL && tmpTimer_ <= 0.0f;
  if (quirkId_ < 0) {
    qGw_ = 0; qClose_ = 0; qUp_ = 0; qPup_ = 1.0f; qShake_ = 0; qSquash_ = 0; qHeat_ = 0;
    const bool idle = quirksOn_ && calm && !fingerOn_ && fingerAge_ > 3.0f && pokeT_ > 3.0f && talk_ < 0.05f && talkTarget_ < 0.05f;
    if (idle) {
      quirkTimer_ -= dt;
      if (quirkTimer_ <= 0.0f) {
        int id;
        do { id = (int)(qrnd() * (float)NQUIRKS); if (id >= NQUIRKS) id = NQUIRKS - 1; } while (id == lastQuirk_);
        playQuirk((uint8_t)id);
      }
    }
    if (quirkId_ < 0) return;
  }
  if (!qCancel_ && (!calm || talk_ > 0.1f)) qCancel_ = true;
  quirkT_ += dt;
  if (qCancel_) qW_ -= dt / 0.15f; else { qW_ += dt / 0.15f; if (qW_ > 1.0f) qW_ = 1.0f; }
  if (quirkT_ >= quirkDur_ || (qCancel_ && qW_ <= 0.0f)) {
    quirkId_ = -1; qCancel_ = false; qW_ = 0.0f;
    qGw_ = 0; qClose_ = 0; qUp_ = 0; qPup_ = 1.0f; qShake_ = 0; qSquash_ = 0; qHeat_ = 0;
    quirkTimer_ = 30.0f + 60.0f * qrnd();
    return;
  }
  evalQuirk(quirkT_, dt);
  if (qClose_ > closeAmt) closeAmt = qClose_;
}

// ---------------------------------------------------------------- update

void DragonEyes::update(float dt) {
  if (!(dt >= 0.0f)) dt = 0.0f;
  if (dt > 0.1f) dt = 0.1f;
  time_ += dt;

  // temporary mood
  if (tmpTimer_ > 0.0f) {
    tmpTimer_ -= dt;
    if (tmpTimer_ <= 0.0f) { tmpTimer_ = 0.0f; mood_ = base_; retarget(); pickGaze(); }
  }

  // look parameters
  float kL = 1.0f - expf(-dt * 13.0f), kP = 1.0f - expf(-dt * 9.0f);
  for (int e = 0; e < 2; e++)
    for (int i = 0; i < NP; i++) {
      float k = (i == P_PW || i == P_PHF || i == P_WARM || i == P_BRIGHT) ? kP : kL;
      cur_[e][i] += (tgt_[e][i] - cur_[e][i]) * k;
    }
  float closeTarget = (mood_ == MOOD_ASLEEP) ? 1.0f : 0.0f;
  baseClose_ += (closeTarget - baseClose_) * (1.0f - expf(-dt * 5.0f));

  // THINKING spinner: pupil <-> ring of dots morph, constant rotation
  {
    float tgtM = (mood_ == MOOD_THINKING) ? 1.0f : 0.0f;
    float stp = dt / SPIN_MORPH;
    if (spinM_ < tgtM) { spinM_ += stp; if (spinM_ > tgtM) spinM_ = tgtM; }
    else if (spinM_ > tgtM) { spinM_ -= stp; if (spinM_ < tgtM) spinM_ = tgtM; }
    spinPh_ += dt * (2.0f * PI_F / SPIN_PERIOD);
    if (spinPh_ > 2.0f * PI_F) spinPh_ -= 2.0f * PI_F;
  }

  // talk envelope: fast attack, slower release
  float kt = 1.0f - expf(-dt * (talkTarget_ > talk_ ? 30.0f : 9.0f));
  talk_ += (talkTarget_ - talk_) * kt;

  // gaze target
  float om;
  if (fingerOn_ || fingerHold_ > 0.0f) {
    if (!fingerOn_) fingerHold_ -= dt;
    tgx_ = fingerX_; tgy_ = fingerY_; om = 16.0f;
    sacTimer_ = 0.5f;
  } else if (pokeT_ < 0.7f) {
    tgx_ = pokeX_; tgy_ = pokeY_; om = 34.0f;
    sacTimer_ = 0.4f;
  } else {
    if (autoGaze_) {
      sacTimer_ -= dt;
      if (sacTimer_ <= 0.0f) pickGaze();
    }
    om = omega_;
  }
  pokeT_ += dt;
  if (mood_ == MOOD_LISTENING) tgx_ = tgx_ * 0.6f + 0.18f * sinf(time_ * 1.1f);

  // critically damped spring (exact solution, stable for any dt)
  {
    float ex = expf(-om * dt);
    float dx = gx_ - tgx_, tx = (gvx_ + om * dx) * dt;
    gx_ = tgx_ + (dx + tx) * ex;
    gvx_ = (gvx_ - om * tx) * ex;
    float dy = gy_ - tgy_, ty = (gvy_ + om * dy) * dt;
    gy_ = tgy_ + (dy + ty) * ex;
    gvy_ = (gvy_ - om * ty) * ex;
  }

  // blinking
  if (autoBlink_ && !blinking_ && mood_ != MOOD_ASLEEP && quirkId_ < 0) {
    blinkTimer_ -= dt;
    if (blinkTimer_ <= 0.0f) {
      startBlink();
      blinkDouble_ = rnd() < 0.15f;
    }
  }
  blinkC_ = 0.0f;
  if (blinking_) {
    blinkT_ += dt;
    float cd = 0.07f * blinkSlow_, hd = 0.025f * blinkSlow_, od = 0.12f * blinkSlow_;
    if (blinkT_ < cd) { float u = blinkT_ / cd; blinkC_ = u * u * (3.0f - 2.0f * u); }
    else if (blinkT_ < cd + hd) blinkC_ = 1.0f;
    else if (blinkT_ < cd + hd + od) { float u = (blinkT_ - cd - hd) / od; blinkC_ = 1.0f - u * u * (3.0f - 2.0f * u); }
    else {
      blinking_ = false; blinkC_ = 0.0f;
      if (blinkDouble_) { blinkDouble_ = false; blinkTimer_ = 0.10f; }
      else blinkTimer_ = rndRange(2.5f, 6.0f);
    }
  }
  float squint = 0.0f;
  if (pokeT_ < 0.12f) squint = 0.62f * sinf(pokeT_ / 0.12f * PI_F);
  float c = blinkC_;
  if (squint > c) c = squint;
  float closeAmt = 1.0f - (1.0f - c) * (1.0f - baseClose_);
  updateQuirk(dt, closeAmt);

  buildPalette();
  for (int e = 0; e < 2; e++) {
    float p[NP];
    memcpy(p, cur_[e], sizeof(p));
    p[P_UP] += qUp_;
    p[P_LOW] += 0.07f * talk_;
    p[P_PW] += 0.08f * talk_;
    p[P_SCALE] += 0.025f * talk_;
    buildEye(e, p, closeAmt);
  }
}

void DragonEyes::buildEye(int e, const float *p, float closeAmt) {
  EyeS &E = eye_[e];
  float ampB = (mood_ == MOOD_ASLEEP) ? 0.022f : 0.010f;
  float breath = 1.0f + ampB * sinf(time_ * (2.0f * PI_F / (mood_ == MOOD_ASLEEP ? 5.0f : 4.4f)));
  float sc = p[P_SCALE] * breath;
  float gdx = 0.030f * sinf(time_ * 1.7f + e) + 0.018f * sinf(time_ * 3.1f + 1.3f);
  float gdy = 0.025f * sinf(time_ * 1.3f + 0.7f) + 0.015f * sinf(time_ * 2.7f + e);
  float gxb = gx_, gyb = gy_;
  if (qGw_ > 0.0f) { gxb += (qGx_[e] - gx_) * qGw_; gyb += (qGy_[e] - gy_) * qGw_; }
  float gx = clampf(gxb + gdx, -1.15f, 1.15f), gy = clampf(gyb + gdy, -1.15f, 1.15f);
  E.sgn = e == 0 ? 1.0f : -1.0f;
  E.a = EYE_A * sc * (1.0f + 0.04f * qSquash_);
  E.b = EYE_B * sc * (1.0f - 0.08f * qSquash_);
  E.ecx = (e == 0 ? CX_L : CX_R) + gx * 4.0f + qShake_;
  E.ecy = CY + gy * 3.0f + 4.0f * closeAmt + 1.5f * talk_ + p[P_YOFF] + 2.0f * qSquash_;
  E.R = IRIS_R * sc;
  E.ts = TEX_IRIS_R / E.R;
  E.ix = E.ecx + gx * 11.0f;
  E.iy = E.ecy + gy * 9.0f;
  const float pmh = 1.0f + (qPup_ - 1.0f) * 0.4f;            // quirk pupil dilation: width fully, height a bit
  E.ph = E.R * p[P_PHF] * pmh;
  E.pw = E.ph * p[P_PW] * (qPup_ / pmh);            // P_PW = half-width / half-height of the oval pupil
  E.px = E.ix + gx * 3.0f;
  E.py = E.iy + gy * 2.5f;
  {
    // spinner morph: the pupil shrinks away while dots grow out of its centre onto a ring
    const float m = smooth01(0.0f, 1.0f, spinM_);
    const float ps = 1.0f - smooth01(0.0f, 0.75f, spinM_);
    E.pOn = ps > 0.02f;
    if (E.pOn) { E.pw *= ps; E.ph *= ps; }
    E.nd = 0;
    if (m > 0.01f) {
      const float ring = SPIN_RING * sc * m, dotR = SPIN_DOT * sc * smooth01(0.05f, 0.9f, spinM_);
      for (int k = 0; k < NDOT; k++) {
        float f = (float)k / (float)(NDOT - 1);          // 0 = leading dot, 1 = tail end
        float ang = spinPh_ - k * (2.0f * PI_F / NDOT) - 1.5707963f;
        E.dcx[k] = E.px + ring * cosf(ang);
        E.dcy[k] = E.py + ring * sinf(ang);
        E.dr[k] = dotR * (1.0f - 0.40f * f);
        E.da[k] = 1.0f - 0.50f * f;   // darkness fade along the tail
        E.nd++;
      }
    }
  }
  E.glowK = 1.0f + 0.6f * clampf(qHeat_, 0.0f, 1.0f);
  E.shine = p[P_SHINE] * (1.0f - closeAmt);
  E.x0 = (int)floorf(E.ecx) - NCOL / 2;
  E.yMin = (int)floorf(E.ecy - SOCK_B - 2.0f);
  E.yMax = (int)ceilf(E.ecy + SOCK_B + 2.0f);

  buildTables(e, p, closeAmt);

  // fixed highlights (parallax only a little), kept inside the visible opening
  const Tab &T = tab_[e];
  const float hdx[2] = {-0.30f * EYE_A, 0.375f * EYE_A};
  const float hdy[2] = {-0.40f * EYE_B, 0.34f * EYE_B};
  const float hrr[2] = {11.5f, 4.8f};
  for (int k = 0; k < 2; k++) {
    float hx = E.ecx + hdx[k] * sc + gx * 2.2f;
    float hy = E.ecy + hdy[k] * sc + gy * 1.8f;
    int ci = (int)(hx - E.x0);
    if (ci < 0) ci = 0;
    if (ci >= NCOL) ci = NCOL - 1;
    float top = T.oT[ci], bot = T.oB[ci];
    float R = hrr[k] * sc;
    float room = bot - top;
    if (room < 1e4f && room > -1e4f) {
      float fit = clampf((room - 3.0f) / (2.0f * R + 6.0f), 0.0f, 1.0f);
      R *= fit;
      float lo = top + R + 3.0f, hi = bot - R - 3.0f;
      if (hi < lo) hy = 0.5f * (top + bot);
      else hy = clampf(hy, lo, hi);
    } else R = 0.0f;
    E.hx[k] = hx; E.hy[k] = hy; E.hr[k] = R;
  }
}

void DragonEyes::buildTables(int e, const float *p, float closeAmt) {
  EyeS &E = eye_[e];
  Tab &T = tab_[e];
  const float up = p[P_UP], tiltU = p[P_TILTU], curveU = p[P_CURVEU];
  const float low = p[P_LOW], tiltL = p[P_TILTL], bowL = p[P_BOWL];
  const float cU = closeAmt, cL = closeAmt * closeAmt;
  const float a = E.a, b = E.b, sgn = E.sgn, ba = b / a;
  const float sbr = SOCK_B / SOCK_A;
  for (int i = 0; i < NCOL; i++) {
    float xc = (float)(E.x0 + i) + 0.5f;
    float dx = xc - E.ecx;
    // socket
    float us = dx / SOCK_A;
    if (fabsf(us) < 1.0f) {
      float s2 = 1.0f - us * us, s = sqrtf(s2);
      float h = SOCK_B * s;
      T.sT[i] = E.ecy - h; T.sB[i] = E.ecy + h;
      float sl = sbr * fabsf(us) / (s > 0.05f ? s : 0.05f);
      T.sk[i] = 1.0f / sqrtf(1.0f + sl * sl);
      T.sLo[i] = (int16_t)floorf(E.ecy - h - 1.0f);
      T.sHi[i] = (int16_t)ceilf(E.ecy + h + 1.0f);
    } else {
      T.sT[i] = 1e5f; T.sB[i] = -1e5f; T.sk[i] = 1.0f; T.sLo[i] = 32767; T.sHi[i] = -32768;
    }
    // opening
    float u = dx / a;
    if (fabsf(u) < 1.0f) {
      float s2 = 1.0f - u * u, s = sqrtf(s2);
      float ey = b * s;
      float ellTop = E.ecy - ey, ellBot = E.ecy + ey;
      float sl = ba * fabsf(u) / (s > 0.05f ? s : 0.05f);
      float kE = 1.0f / sqrtf(1.0f + sl * sl);
      float uIn = u * sgn;
      float upN = -1.0f + 2.0f * up + tiltU * uIn + curveU * u * u;
      float loN = 1.0f - 2.0f * low + tiltL * uIn + bowL * u * u;
      float S = 0.34f - 0.30f * u * u;
      float Uy = E.ecy + b * (upN + (S - upN) * cU);
      float Ly = E.ecy + b * (loN + (S - loN) * cL);
      float dUdu = (1.0f - cU) * (tiltU * sgn + 2.0f * curveU * u) + cU * (-0.6f * u);
      float dLdu = (1.0f - cL) * (tiltL * sgn + 2.0f * bowL * u) + cL * (-0.6f * u);
      float sU = ba * dUdu, sLw = ba * dLdu;
      float kU = 1.0f / sqrtf(1.0f + sU * sU), kL = 1.0f / sqrtf(1.0f + sLw * sLw);
      // smooth max / min: rounds the corners where an eyelid meets the eye outline
      const float KS2 = 64.0f;
      float dtp = Uy - ellTop, sqt = sqrtf(dtp * dtp + KS2);
      float top = 0.5f * (Uy + ellTop + sqt);
      float wt = 0.5f + 0.5f * dtp / sqt;
      float kt = kE + (kU - kE) * wt;
      float dbt = Ly - ellBot, sqb = sqrtf(dbt * dbt + KS2);
      float bot = 0.5f * (Ly + ellBot - sqb);
      float wb = 0.5f - 0.5f * dbt / sqb;
      float kb = kE + (kL - kE) * wb;
      if (kt < 0.12f) kt = 0.12f;
      if (kb < 0.12f) kb = 0.12f;
      T.oT[i] = top; T.oB[i] = bot; T.okT[i] = kt; T.okB[i] = kb;
      T.oh[i] = clampf(a - fabsf(dx) + 0.5f, 0.0f, 1.0f);
      T.ofade[i] = (uint8_t)(32.0f * smooth01(0.0f, 20.0f, a - fabsf(dx)) + 0.5f);
      float lo = top < bot ? top : bot, hi = top < bot ? bot : top;
      T.oLo[i] = (int16_t)floorf(lo - RIM_EXT - 1.0f);
      T.oHi[i] = (int16_t)ceilf(hi + RIM_EXT + 1.0f);
    } else {
      T.oT[i] = 1e5f; T.oB[i] = -1e5f; T.okT[i] = 1.0f; T.okB[i] = 1.0f; T.oh[i] = 0.0f; T.ofade[i] = 0;
      T.oLo[i] = 32767; T.oHi[i] = -32768;
    }
  }
}

// ---------------------------------------------------------------- render

void DragonEyes::render(const Strip &s) {
  for (int r = 0; r < s.h; r++) memset(s.px + (size_t)r * s.stride, 0, (size_t)s.w * sizeof(uint16_t));
  if (!tex_) return;
  renderEye(0, s);
  renderEye(1, s);
}

void DragonEyes::renderEye(int e, const Strip &s) const {
  const EyeS &E = eye_[e];
  const Tab &T = tab_[e];
  const int sx0 = E.x0 + s.xOff;
  int i0 = -sx0;
  if (i0 < 0) i0 = 0;
  int i1 = s.w - sx0;
  if (i1 > NCOL) i1 = NCOL;
  if (i0 >= i1) return;

  const int duFix = (int)(E.ts * 65536.0f);
  const int uFix0 = (int)(((E.x0 + 0.5f - E.ix) * E.ts + 64.0f) * 65536.0f);
  const float xcBase = (float)E.x0 + 0.5f;
  const uint16_t pupC = pk(5, 2, 1);
  const uint16_t glowC = pk(PRESETS[colorIdx_].glow[0], PRESETS[colorIdx_].glow[1], PRESETS[colorIdx_].glow[2]);
  const uint16_t white = pk(255, 252, 240);
  int glowQ = (int)(E.glowK * 32.0f);
  if (glowQ > 51) glowQ = 51;
  const int shineQ = (int)(clampf(E.shine, 0.0f, 1.0f) * 30.0f);
  const uint16_t edgeCol = rimLut_[0];

  for (int ry = 0; ry < s.h; ry++) {
    const int y = s.y0 + ry;
    if (y < E.yMin || y > E.yMax) continue;
    const float yc = (float)y + 0.5f;
    uint16_t *row = s.px + (size_t)ry * s.stride;

    // iris texture row
    const uint8_t *trow = 0;
    {
      float v = (yc - E.iy) * E.ts + 64.0f;
      if (v >= 0.0f && v < (float)TEXN) trow = tex_ + (int)v * TEXN;
    }
    // pupil row
    bool pRow = false;
    float hw = 0, kx = 1, rowA = 1;
    if (E.pOn) {
      float dyp = yc - E.py;
      float ady = fabsf(dyp);
      if (ady < E.ph + 0.5f) {
        float t = dyp / E.ph;
        float s2 = 1.0f - t * t;
        if (s2 < 0.0f) s2 = 0.0f;
        hw = E.pw * sqrtf(s2);
        float sl = E.pw * E.pw * ady / (E.ph * E.ph * (hw > 0.3f ? hw : 0.3f));
        kx = 1.0f / sqrtf(1.0f + sl * sl);
        rowA = clampf(E.ph - ady + 0.5f, 0.0f, 1.0f);
        pRow = true;
      }
    }
    // spinner dots touching this row
    int act[NDOT], nAct = 0;
    float dY2[NDOT], dXlo = 1e9f, dXhi = -1e9f;
    for (int k = 0; k < E.nd; k++) {
      float dy = yc - E.dcy[k], rr = E.dr[k] + 1.0f;
      if (dy < rr && dy > -rr) {
        act[nAct] = k; dY2[nAct] = dy * dy; nAct++;
        if (E.dcx[k] - rr < dXlo) dXlo = E.dcx[k] - rr;
        if (E.dcx[k] + rr > dXhi) dXhi = E.dcx[k] + rr;
      }
    }
    // highlight rows
    bool hOn[2];
    float hdy2[2], hR2[2], hH2[2], hInv[2];
    for (int k = 0; k < 2; k++) {
      float R = E.hr[k];
      float dy = yc - E.hy[k];
      float RH = R * 1.55f + 1.0f;
      hOn[k] = (R > 0.5f) && (shineQ > 0) && (fabsf(dy) < RH);
      hdy2[k] = dy * dy;
      hR2[k] = R * R;
      hH2[k] = RH * RH;
      hInv[k] = 0.5f / (R > 0.5f ? R : 0.5f);
    }

    for (int i = i0; i < i1; i++) {
      const int sLoi = T.sLo[i], sHii = T.sHi[i];
      if (y < sLoi || y > sHii) continue;
      uint16_t col;
      if (y >= T.oLo[i] && y <= T.oHi[i]) {
        const float dT = (yc - T.oT[i]) * T.okT[i];
        const float dB = (T.oB[i] - yc) * T.okB[i];
        const float dO = dT < dB ? dT : dB;
        if (dO > -0.5f) {
          // ---------------- eyeball pixel
          const float xc = xcBase + (float)i;
          uint8_t pi = 0;
          if (trow) {
            int tx = (uFix0 + i * duFix) >> 16;
            if ((unsigned)tx < (unsigned)TEXN) pi = trow[tx];
          }
          uint16_t c = pal_[pi];
          if (pRow) {
            float dxp = xc - E.px;
            if (dxp < 0.0f) dxp = -dxp;
            float ee = dxp - hw;
            if (ee < 9.0f) {
              if (ee < -1.5f && rowA >= 1.0f) {
                c = pupC;
              } else {
                int gi = ee <= 0.0f ? 0 : (int)(ee * 2.0f);
                int ga = (glowLut_[gi < 19 ? gi : 19] * glowQ) >> 5;
                if (ga > 0) c = mix565(glowC, c, ga);
                float al = (0.5f - ee * kx);
                al = (al < 0.0f ? 0.0f : (al > 1.0f ? 1.0f : al)) * rowA;
                int a32 = (int)(al * 32.0f);
                if (a32 > 0) c = mix565(pupC, c, a32);
              }
            }
          }
          if (nAct && xc > dXlo && xc < dXhi) {
            for (int j = 0; j < nAct; j++) {
              const int k = act[j];
              const float ddx = xc - E.dcx[k];
              const float d2 = ddx * ddx + dY2[j];
              const float rk = E.dr[k], ro = rk + 0.5f;
              if (d2 >= ro * ro) continue;
              float cv = 1.0f;
              if (d2 > (rk - 0.5f) * (rk - 0.5f)) cv = rk + 0.5f - sqrtf(d2);
              int a32 = (int)(cv * E.da[k] * 32.0f);
              if (a32 > 0) c = mix565(pupC, c, a32 > 32 ? 32 : a32);
            }
          }
          // lid shadow on the eyeball
          {
            int it = (int)(dT * 2.0f);
            if (it > 31) it = 31;
            if (it < 0) it = 0;
            int ie = (int)(dO * 2.0f);
            if (ie > 23) ie = 23;
            if (ie < 0) ie = 0;
            int f = (edgeLut_[ie] * topLut_[it]) >> 5;
            if (f < 32) c = shade565(c, f);
          }
          // specular highlights (fixed light source)
          if (hOn[0] | hOn[1]) {
            for (int k = 0; k < 2; k++) {
              if (!hOn[k]) continue;
              float dxh = xc - E.hx[k];
              float r2 = dxh * dxh + hdy2[k];
              if (r2 < hH2[k]) {
                float d = (hR2[k] - r2) * hInv[k];
                float core = d + 0.5f;
                core = core < 0.0f ? 0.0f : (core > 1.0f ? 1.0f : core);
                float tH = (hH2[k] - r2) / (hH2[k] - hR2[k] + 1.0f);
                tH = tH < 0.0f ? 0.0f : (tH > 1.0f ? 1.0f : tH);
                float al = core + (1.0f - core) * (0.20f * tH * tH);
                int a32 = (int)(al * (float)shineQ);
                if (a32 > 0) c = mix565(white, c, a32);
              }
            }
          }
          float cov = (dO + 0.5f) * T.oh[i];
          if (cov >= 0.999f) col = c;
          else {
            int a32 = (int)(cov * 32.0f);
            col = mix565(c, edgeCol, a32);
          }
          row[sx0 + i] = swp(col);
          continue;
        }
        if (dO > -RIM_EXT) {
          col = rimLut_[(int)(-dO * 3.0f)];
          if (dO < -3.6f && T.ofade[i] < 32) col = mix565(col, lidBase_, T.ofade[i]);   // ridge fades out towards the eye corners
        } else {
          col = lidBase_;
        }
      } else {
        col = lidBase_;
      }
      // socket edge anti-aliasing (against black)
      if (y <= sLoi + 1 || y >= sHii - 1) {
        float ds = ((yc - T.sT[i]) < (T.sB[i] - yc) ? (yc - T.sT[i]) : (T.sB[i] - yc)) * T.sk[i] + 0.5f;
        if (ds <= 0.0f) continue;
        if (ds < 1.0f) col = shade565(col, (int)(ds * 32.0f));
      }
      row[sx0 + i] = swp(col);
    }
  }
}
