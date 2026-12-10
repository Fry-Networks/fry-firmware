// Touch calibration: the Calibrate screen stores the four points the panel reported for four known
// targets (touch_layout.h calTarget); the device TouchHal fits an affine correction from them.
// An all-zero set means "no correction".
#ifndef FRY_UI_TOUCH_CAL_H
#define FRY_UI_TOUCH_CAL_H

#include <stdint.h>

#include "touch_layout.h"

namespace fry {
namespace ui {

// A = {a,b,c,d,e,f}: x' = a*x + b*y + c, y' = d*x + e*y + f. False for an all-zero or degenerate set.
bool calFit(const int16_t cal[8], int W, int H, float A[6]);
void calApply(const float A[6], int16_t* x, int16_t* y, int W, int H);

// 9 well-conditioned sample points strictly inside [0..W-1] x [0..H-1] with W/5, H/5 outer inset
// and W/3..2W/3, H/3..2H/3 inner ring (portrait [48..191] x [64..255], landscape [64..255] x [48..191])
// so even 1.12x / +-18 px resistive touch calibration never clips at screen edges in any rotation.
inline void calibSamplePoints(int W, int H, int16_t pts[9][2]) {
  const int mx = W / 5;
  const int my = H / 5;
  const int x0 = mx, x1 = W - 1 - mx;
  const int y0 = my, y1 = H - 1 - my;
  const int ix0 = W / 3, ix1 = (2 * W) / 3;
  const int iy0 = H / 3, iy1 = (2 * H) / 3;
  const int16_t g[9][2] = {
      {(int16_t)x0, (int16_t)y0},         {(int16_t)x1, (int16_t)y0},
      {(int16_t)x1, (int16_t)y1},         {(int16_t)x0, (int16_t)y1},
      {(int16_t)(W / 2), (int16_t)(H / 2)},
      {(int16_t)ix0, (int16_t)iy0},       {(int16_t)ix1, (int16_t)iy0},
      {(int16_t)ix1, (int16_t)iy1},       {(int16_t)ix0, (int16_t)iy1},
  };
  for (int i = 0; i < 9; i++) {
    pts[i][0] = g[i][0];
    pts[i][1] = g[i][1];
  }
}

}  // namespace ui
}  // namespace fry

#endif  // FRY_UI_TOUCH_CAL_H
