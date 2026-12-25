#include "touchcal.h"
#include <math.h>
#include <string.h>

// Solve the 3x3 normal equations for one output channel. m: row-major 3x3, r: rhs.
static bool solve3(const double m[9], const double r[3], double out[3]) {
  double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) +
               m[2] * (m[3] * m[7] - m[4] * m[6]);
  if (fabs(det) < 1e-9) return false;
  double inv = 1.0 / det;
  for (int k = 0; k < 3; k++) {
    double t[9];
    memcpy(t, m, sizeof(t));
    t[k] = r[0];
    t[3 + k] = r[1];
    t[6 + k] = r[2];
    double dk = t[0] * (t[4] * t[8] - t[5] * t[7]) - t[1] * (t[3] * t[8] - t[5] * t[6]) +
                t[2] * (t[3] * t[7] - t[4] * t[6]);
    out[k] = dk * inv;
  }
  return true;
}

bool affineFit(const float raw[][2], const float scr[][2], int n, Affine *out, float *maxResidual) {
  if (n < 3 || !out) return false;
  // Centre and scale raw coordinates for conditioning.
  double mx = 0, my = 0;
  for (int i = 0; i < n; i++) { mx += raw[i][0]; my += raw[i][1]; }
  mx /= n; my /= n;
  const double S = 1000.0;
  double sxx = 0, sxy = 0, syy = 0, sx = 0, sy = 0;
  double bx0 = 0, bx1 = 0, bx2 = 0, by0 = 0, by1 = 0, by2 = 0;
  for (int i = 0; i < n; i++) {
    double x = (raw[i][0] - mx) / S, y = (raw[i][1] - my) / S;
    sxx += x * x; sxy += x * y; syy += y * y; sx += x; sy += y;
    bx0 += x * scr[i][0]; bx1 += y * scr[i][0]; bx2 += scr[i][0];
    by0 += x * scr[i][1]; by1 += y * scr[i][1]; by2 += scr[i][1];
  }
  double m[9] = {sxx, sxy, sx, sxy, syy, sy, sx, sy, (double)n};
  double rx[3] = {bx0, bx1, bx2}, ry[3] = {by0, by1, by2};
  double px[3], py[3];
  if (!solve3(m, rx, px) || !solve3(m, ry, py)) return false;
  // Undo centring/scaling: s = p0*(rx-mx)/S + p1*(ry-my)/S + p2
  Affine r;
  r.a = (float)(px[0] / S);
  r.b = (float)(px[1] / S);
  r.c = (float)(px[2] - (px[0] * mx + px[1] * my) / S);
  r.d = (float)(py[0] / S);
  r.e = (float)(py[1] / S);
  r.f = (float)(py[2] - (py[0] * mx + py[1] * my) / S);
  float worst = 0;
  for (int i = 0; i < n; i++) {
    float ox, oy;
    affineApply(r, raw[i][0], raw[i][1], &ox, &oy);
    float e = sqrtf((ox - scr[i][0]) * (ox - scr[i][0]) + (oy - scr[i][1]) * (oy - scr[i][1]));
    if (e > worst) worst = e;
  }
  if (maxResidual) *maxResidual = worst;
  *out = r;
  return true;
}

void affineApply(const Affine &m, float rx, float ry, float *sx, float *sy) {
  *sx = m.a * rx + m.b * ry + m.c;
  *sy = m.d * rx + m.e * ry + m.f;
}

Affine affineFlip180(const Affine &m, int w, int h) {
  Affine r;
  r.a = -m.a; r.b = -m.b; r.c = (float)(w - 1) - m.c;
  r.d = -m.d; r.e = -m.e; r.f = (float)(h - 1) - m.f;
  return r;
}

bool affineSane(const Affine &m) {
  float vals[6] = {m.a, m.b, m.c, m.d, m.e, m.f};
  for (int i = 0; i < 6; i++) if (!(vals[i] == vals[i]) || fabsf(vals[i]) > 1e6f) return false;
  // px per raw unit along each raw axis (column norms) must be plausible for a 12-bit panel.
  float nx = sqrtf(m.a * m.a + m.d * m.d);
  float ny = sqrtf(m.b * m.b + m.e * m.e);
  float det = fabsf(m.a * m.e - m.b * m.d);
  if (nx < 0.03f || nx > 0.3f || ny < 0.03f || ny > 0.3f) return false;
  if (det < 0.0015f) return false;
  return true;
}

bool calibrationSolve(const float raw[][2], const float scr[][2], int n, Affine *out, float *maxResidual) {
  Affine a;
  float res = 1e9f;
  if (!affineFit(raw, scr, n, &a, &res)) return false;
  if (maxResidual) *maxResidual = res;
  if (!(res <= CAL_MAX_RESIDUAL_PX) || !affineSane(a)) return false;
  *out = a;
  return true;
}

float medianOf(const float *v, int n) {
  if (n <= 0) return 0;
  float t[64];
  if (n > 64) n = 64;
  for (int i = 0; i < n; i++) t[i] = v[i];
  for (int i = 1; i < n; i++) {
    float k = t[i]; int j = i - 1;
    while (j >= 0 && t[j] > k) { t[j + 1] = t[j]; j--; }
    t[j + 1] = k;
  }
  return (n & 1) ? t[n / 2] : 0.5f * (t[n / 2 - 1] + t[n / 2]);
}
