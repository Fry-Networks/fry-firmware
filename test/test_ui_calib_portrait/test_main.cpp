// Track 2A portrait CALIB_TEST & edge-clamping guard (SPEC.md §4.1).
// Verifies fry::ui::calibSamplePoints(W, H, pts) across all 4 rotations (rot 0/2 portrait 240x320,
// rot 1/3 landscape 320x240) under boot-landscape-fitted A_ (cal=True), portrait-fitted A_ (cal=True),
// and identity passthrough (cal=False), enforcing the unweakened <= 2.5 raw-unit round-trip tolerance
// plus permanent negative-control tests proving why old landscape/boundary points failed.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unity.h>

#include "../../lib/fry_ui/touch_cal.h"

namespace {

struct RotDims {
  int rot;
  int W;
  int H;
};

const RotDims kAllRots[4] = {
    {0, 240, 320},
    {1, 320, 240},
    {2, 240, 320},
    {3, 320, 240},
};

struct CalProfile {
  const char* name;
  double sx;
  double skewXy;
  double ox;
  double skewYx;
  double sy;
  double oy;
};

const CalProfile kCalProfiles[] = {
    {"scale_1.10_0.90_pos18", 1.10, 0.01, 18.0, -0.01, 0.90, -18.0},
    {"scale_0.90_1.10_neg18", 0.90, -0.01, -18.0, 0.01, 1.10, 18.0},
    {"scale_1.10_1.10_pos18", 1.10, 0.01, 18.0, 0.01, 1.10, 18.0},
    {"scale_0.90_0.90_neg18", 0.90, -0.01, -18.0, -0.01, 0.90, -18.0},
    {"scale_1.10_0.90_neg18", 1.10, -0.01, -18.0, 0.01, 0.90, 18.0},
    {"scale_0.90_1.10_pos18", 0.90, 0.01, 18.0, -0.01, 1.10, -18.0},
};

double det3(const double m[3][3]) {
  return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
         m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
         m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

// Exact mirror of tools/bench/fry_test_bench.py fit_affine() (3x3 normal equations via Cramer's rule).
bool solveAxis9(const double pairs[9][4], int targetIdx, double out[3]) {
  double sxx = 0, sxy = 0, sx = 0, syy = 0, sy = 0, sxt = 0, syt = 0, st = 0;
  const double n = 9.0;
  for (int i = 0; i < 9; i++) {
    const double x = pairs[i][0];
    const double y = pairs[i][1];
    const double t = pairs[i][targetIdx];
    sxx += x * x;
    sxy += x * y;
    sx += x;
    syy += y * y;
    sy += y;
    sxt += x * t;
    syt += y * t;
    st += t;
  }
  const double M[3][3] = {{sxx, sxy, sx}, {sxy, syy, sy}, {sx, sy, n}};
  const double R[3] = {sxt, syt, st};
  const double d = det3(M);
  if (fabs(d) < 1e-9) return false;
  for (int col = 0; col < 3; col++) {
    double Mc[3][3];
    for (int r = 0; r < 3; r++)
      for (int k = 0; k < 3; k++) Mc[r][k] = (k == col) ? R[r] : M[r][k];
    out[col] = det3(Mc) / d;
  }
  return true;
}

bool fitAffine9(const double pairs[9][4], double aff[6], double* outLinearDet) {
  double a[3], b[3];
  if (!solveAxis9(pairs, 2, a) || !solveAxis9(pairs, 3, b)) return false;
  aff[0] = a[0];
  aff[1] = a[1];
  aff[2] = a[2];
  aff[3] = b[0];
  aff[4] = b[1];
  aff[5] = b[2];
  if (outLinearDet) *outLinearDet = aff[0] * aff[4] - aff[1] * aff[3];
  return true;
}

// Exact mirror of tools/bench/fry_test_bench.py raw_for_screen().
void rawForScreen(const double aff[6], int sx, int sy, int* rx, int* ry) {
  const double a = aff[0], b = aff[1], c = aff[2], d = aff[3], e = aff[4], f = aff[5];
  const double det = a * e - b * d;
  if (fabs(det) < 1e-12) {
    *rx = sx;
    *ry = sy;
    return;
  }
  const double x = (e * (sx - c) - b * (sy - f)) / det;
  const double y = (-d * (sx - c) + a * (sy - f)) / det;
  *rx = (int)llround(x);
  *ry = (int)llround(y);
}

bool buildFittedCal(int fitW, int fitH, const CalProfile& p, float A[6]) {
  const double det = p.sx * p.sy - p.skewXy * p.skewYx;
  if (fabs(det) < 1e-9) return false;
  int16_t cal[8];
  for (int i = 0; i < 4; i++) {
    int16_t tx = 0, ty = 0;
    fry::ui::calTarget(i, fitW, fitH, &tx, &ty);
    const double rx = (p.sy * (tx - p.ox) - p.skewXy * (ty - p.oy)) / det;
    const double ry = (-p.skewYx * (tx - p.ox) + p.sx * (ty - p.oy)) / det;
    cal[i * 2] = (int16_t)llround(rx);
    cal[i * 2 + 1] = (int16_t)llround(ry);
  }
  return fry::ui::calFit(cal, fitW, fitH, A);
}

// Exact pre-fix ui_test_cmd.cpp boundary+quarter sample table (for permanent negative controls).
void oldBoundarySamplePoints(int W, int H, int16_t pts[9][2]) {
  const int16_t g[9][2] = {
      {0, 0},
      {(int16_t)(W - 1), 0},
      {(int16_t)(W - 1), (int16_t)(H - 1)},
      {0, (int16_t)(H - 1)},
      {(int16_t)(W / 2), (int16_t)(H / 2)},
      {(int16_t)(W / 4), (int16_t)(H / 4)},
      {(int16_t)(3 * W / 4), (int16_t)(H / 4)},
      {(int16_t)(3 * W / 4), (int16_t)(3 * H / 4)},
      {(int16_t)(W / 4), (int16_t)(3 * H / 4)},
  };
  for (int i = 0; i < 9; i++) {
    pts[i][0] = g[i][0];
    pts[i][1] = g[i][1];
  }
}

struct RoundTripResult {
  bool fitOk;
  bool allInBounds;
  bool zeroClamping;
  double linearDet;
  double maxErr;
};

RoundTripResult evaluateCalibPoints(const int16_t pts[9][2], const float* A, int W, int H) {
  RoundTripResult res = {false, true, true, 0.0, 1e9};
  double pairs[9][4];
  for (int i = 0; i < 9; i++) {
    int16_t sx = pts[i][0];
    int16_t sy = pts[i][1];
    if (A) {
      const float fx = A[0] * sx + A[1] * sy + A[2];
      const float fy = A[3] * sx + A[4] * sy + A[5];
      const int unclampedX = (int)(fx + (fx < 0 ? -0.5f : 0.5f));
      const int unclampedY = (int)(fy + (fy < 0 ? -0.5f : 0.5f));
      fry::ui::calApply(A, &sx, &sy, W, H);
      if (unclampedX != sx || unclampedY != sy) res.zeroClamping = false;
    }
    if (sx < 0 || sx >= W || sy < 0 || sy >= H) res.allInBounds = false;
    pairs[i][0] = pts[i][0];
    pairs[i][1] = pts[i][1];
    pairs[i][2] = sx;
    pairs[i][3] = sy;
  }
  double aff[6];
  res.fitOk = fitAffine9(pairs, aff, &res.linearDet);
  if (!res.fitOk) return res;
  double maxErr = 0.0;
  for (int i = 0; i < 9; i++) {
    int rx = 0, ry = 0;
    rawForScreen(aff, (int)pairs[i][2], (int)pairs[i][3], &rx, &ry);
    const double ex = fabs((double)rx - pairs[i][0]);
    const double ey = fabs((double)ry - pairs[i][1]);
    if (ex > maxErr) maxErr = ex;
    if (ey > maxErr) maxErr = ey;
  }
  res.maxErr = maxErr;
  return res;
}

void assertCalibPasses(const char* label, const float* A, int rot, int W, int H) {
  int16_t pts[9][2];
  fry::ui::calibSamplePoints(W, H, pts);
  const RoundTripResult r = evaluateCalibPoints(pts, A, W, H);
  char msg[160];
  snprintf(msg, sizeof(msg), "%s rot=%d (%dx%d): fitOk=%d inBounds=%d noClamp=%d det=%.5f max_err=%.2f", label, rot, W,
           H, (int)r.fitOk, (int)r.allInBounds, (int)r.zeroClamping, r.linearDet, r.maxErr);
  TEST_ASSERT_TRUE_MESSAGE(r.allInBounds, msg);
  TEST_ASSERT_TRUE_MESSAGE(r.zeroClamping, msg);
  TEST_ASSERT_TRUE_MESSAGE(r.fitOk, msg);
  TEST_ASSERT_TRUE_MESSAGE(fabs(r.linearDet) > 1e-9, msg);
  TEST_ASSERT_TRUE_MESSAGE(r.maxErr <= 2.5, msg);
}

}  // namespace

void setUp(void) {}
void tearDown(void) {}

void test_calib_sample_points_exact_geometry() {
  int16_t portrait[9][2];
  fry::ui::calibSamplePoints(240, 320, portrait);
  const int16_t expectP[9][2] = {
      {48, 64}, {191, 64}, {191, 255}, {48, 255}, {120, 160}, {80, 106}, {160, 106}, {160, 213}, {80, 213},
  };
  for (int i = 0; i < 9; i++) {
    TEST_ASSERT_EQUAL_INT16(expectP[i][0], portrait[i][0]);
    TEST_ASSERT_EQUAL_INT16(expectP[i][1], portrait[i][1]);
  }

  int16_t landscape[9][2];
  fry::ui::calibSamplePoints(320, 240, landscape);
  const int16_t expectL[9][2] = {
      {64, 48}, {255, 48}, {255, 191}, {64, 191}, {160, 120}, {106, 80}, {213, 80}, {213, 160}, {106, 160},
  };
  for (int i = 0; i < 9; i++) {
    TEST_ASSERT_EQUAL_INT16(expectL[i][0], landscape[i][0]);
    TEST_ASSERT_EQUAL_INT16(expectL[i][1], landscape[i][1]);
  }
}

void test_negative_control_old_landscape_points_fail_on_portrait() {
  int16_t oldPts[9][2];
  oldBoundarySamplePoints(320, 240, oldPts);

  // Even a near-identity calibration fitted at landscape boot clips x=319 -> 239 on portrait 240x320.
  const CalProfile nearId = {"near_identity", 1.0, 0.0, 0.0, 0.0, 1.0, 0.0};
  float Aid[6];
  TEST_ASSERT_TRUE(buildFittedCal(320, 240, nearId, Aid));
  const RoundTripResult rId = evaluateCalibPoints(oldPts, Aid, 240, 320);
  TEST_ASSERT_FALSE_MESSAGE(rId.zeroClamping, "old landscape points must clamp on portrait");
  TEST_ASSERT_TRUE_MESSAGE(rId.maxErr > 2.5, "old landscape points on portrait must exceed 2.5 raw units");

  // And under realistic resistive calibration (1.10/0.90, +-18 px), error is severe.
  float Areal[6];
  TEST_ASSERT_TRUE(buildFittedCal(320, 240, kCalProfiles[0], Areal));
  const RoundTripResult rReal = evaluateCalibPoints(oldPts, Areal, 240, 320);
  TEST_ASSERT_FALSE_MESSAGE(rReal.zeroClamping, "old landscape points must clamp on portrait under real cal");
  TEST_ASSERT_TRUE_MESSAGE(rReal.maxErr > 2.5, "old landscape points on portrait must exceed 2.5 raw units");
}

void test_negative_control_boundary_points_clip_under_realistic_cal() {
  float A[6];
  TEST_ASSERT_TRUE(buildFittedCal(320, 240, kCalProfiles[2], A));  // 1.10x, +18 px

  int16_t boundP[9][2];
  oldBoundarySamplePoints(240, 320, boundP);
  const RoundTripResult rP = evaluateCalibPoints(boundP, A, 240, 320);
  TEST_ASSERT_FALSE_MESSAGE(rP.zeroClamping, "un-inset portrait boundary points must clip under 1.10x/+18px");
  TEST_ASSERT_TRUE_MESSAGE(rP.maxErr > 2.5, "un-inset portrait boundary points must exceed 2.5 raw units");

  int16_t boundL[9][2];
  oldBoundarySamplePoints(320, 240, boundL);
  const RoundTripResult rL = evaluateCalibPoints(boundL, A, 320, 240);
  TEST_ASSERT_FALSE_MESSAGE(rL.zeroClamping, "un-inset landscape boundary points must clip under 1.10x/+18px");
  TEST_ASSERT_TRUE_MESSAGE(rL.maxErr > 2.5, "un-inset landscape boundary points must exceed 2.5 raw units");
}

void test_boot_landscape_cal_all_four_rotations() {
  const size_t nProfiles = sizeof(kCalProfiles) / sizeof(kCalProfiles[0]);
  for (size_t p = 0; p < nProfiles; p++) {
    float A[6];
    TEST_ASSERT_TRUE(buildFittedCal(320, 240, kCalProfiles[p], A));
    for (int r = 0; r < 4; r++) {
      assertCalibPasses(kCalProfiles[p].name, A, kAllRots[r].rot, kAllRots[r].W, kAllRots[r].H);
    }
  }
}

void test_portrait_fitted_cal_all_portrait_rotations() {
  const size_t nProfiles = sizeof(kCalProfiles) / sizeof(kCalProfiles[0]);
  for (size_t p = 0; p < nProfiles; p++) {
    float A[6];
    TEST_ASSERT_TRUE(buildFittedCal(240, 320, kCalProfiles[p], A));
    // Portrait rotations rot 0 and rot 2 (plus landscape rot 1 and rot 3 for completeness).
    for (int r = 0; r < 4; r++) {
      assertCalibPasses(kCalProfiles[p].name, A, kAllRots[r].rot, kAllRots[r].W, kAllRots[r].H);
    }
  }
}

void test_identity_passthrough_all_four_rotations() {
  for (int r = 0; r < 4; r++) {
    assertCalibPasses("identity_cal_false", nullptr, kAllRots[r].rot, kAllRots[r].W, kAllRots[r].H);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_calib_sample_points_exact_geometry);
  RUN_TEST(test_negative_control_old_landscape_points_fail_on_portrait);
  RUN_TEST(test_negative_control_boundary_points_clip_under_realistic_cal);
  RUN_TEST(test_boot_landscape_cal_all_four_rotations);
  RUN_TEST(test_portrait_fitted_cal_all_portrait_rotations);
  RUN_TEST(test_identity_passthrough_all_four_rotations);
  return UNITY_END();
}
