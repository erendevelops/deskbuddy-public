// Touch calibration math: affine fit raw(x,y) -> screen(x,y). Pure C++ (host-tested).
#pragma once
#include <stdint.h>

// sx = a*rx + b*ry + c ; sy = d*rx + e*ry + f   (handles swapped / mirrored axes)
struct Affine {
  float a, b, c, d, e, f;
};

constexpr float CAL_MAX_RESIDUAL_PX = 12.0f;

// Least-squares fit over n >= 3 point pairs. Returns false if degenerate (collinear / too few).
// maxResidual receives the largest point error in screen pixels.
bool affineFit(const float raw[][2], const float scr[][2], int n, Affine *out, float *maxResidual);
void affineApply(const Affine &m, float rx, float ry, float *sx, float *sy);
// Same touch hardware, display rotated by 180 degrees (rotation 1 <-> 3): x -> w-1-x, y -> h-1-y.
Affine affineFlip180(const Affine &m, int w, int h);
// fit + residual + scale sanity (px per raw unit between 0.03 and 0.3 on both axes)
bool affineSane(const Affine &m);
// Convenience: fit and validate in one go.
bool calibrationSolve(const float raw[][2], const float scr[][2], int n, Affine *out, float *maxResidual);
// Median helper used when collecting a target's samples (n <= 64).
float medianOf(const float *v, int n);
