// Host-side tests for firmware/love_face.h, with a bitmap in place of M5Canvas.
#include "../firmware/love_face.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d  %s\n", __func__, __LINE__, #cond);        \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

struct Bitmap {
  static const int W = 320, H = 240;
  unsigned char px[H][W];
  Bitmap() { memset(px, 0, sizeof px); }
  void set(int x, int y) {
    if (x >= 0 && x < W && y >= 0 && y < H) px[y][x] = 1;
  }
  void fillCircle(int cx, int cy, int r, unsigned short) {
    for (int y = -r; y <= r; y++)
      for (int x = -r; x <= r; x++)
        if (x * x + y * y <= r * r) set(cx + x, cy + y);
  }
  void fillTriangle(int x0, int y0, int x1, int y1, int x2, int y2, unsigned short) {
    auto edge = [](int ax, int ay, int bx, int by, int px_, int py_) {
      return (bx - ax) * (py_ - ay) - (by - ay) * (px_ - ax);
    };
    for (int y = 0; y < H; y++)
      for (int x = 0; x < W; x++) {
        int a = edge(x0, y0, x1, y1, x, y), b = edge(x1, y1, x2, y2, x, y), c = edge(x2, y2, x0, y0, x, y);
        if ((a >= 0 && b >= 0 && c >= 0) || (a <= 0 && b <= 0 && c <= 0)) set(x, y);
      }
  }
  void drawLine(int x0, int y0, int x1, int y1, unsigned short) {
    int n = abs(x1 - x0) > abs(y1 - y0) ? abs(x1 - x0) : abs(y1 - y0);
    for (int i = 0; i <= n; i++) set(x0 + (x1 - x0) * i / (n ? n : 1), y0 + (y1 - y0) * i / (n ? n : 1));
  }
  // measures the heart only (blush lines are below yMax)
  void bbox(int yMax, int *x0, int *x1, int *y0, int *y1) const {
    *x0 = W; *x1 = -1; *y0 = H; *y1 = -1;
    for (int y = 0; y < H && y <= yMax; y++)
      for (int x = 0; x < W; x++)
        if (px[y][x]) {
          if (x < *x0) *x0 = x;
          if (x > *x1) *x1 = x;
          if (y < *y0) *y0 = y;
          if (y > *y1) *y1 = y;
        }
  }
};

static const int CX = 94, CY = 98;   // right eye of the default face
static const int IDLE_EYE = 46;      // its size

static void heart_is_no_smaller_than_idle_eye_but_not_double() {
  Bitmap b;
  drawHeartEye(&b, CX, CY, HEART_SCALE, 1);
  int x0, x1, y0, y1;
  b.bbox(CY + heartBottom(HEART_SCALE), &x0, &x1, &y0, &y1);
  int w = x1 - x0 + 1, h = y1 - y0 + 1;
  CHECK(w < 2 * 36 - 2);
  CHECK(w * 10 >= IDLE_EYE * 9 && h * 10 >= IDLE_EYE * 9);
}

static void heart_is_symmetric_and_centered_on_the_eye() {
  Bitmap b;
  drawHeartEye(&b, CX, CY, HEART_SCALE, 1);
  int x0, x1, y0, y1;
  b.bbox(CY + heartBottom(HEART_SCALE), &x0, &x1, &y0, &y1);
  CHECK(CX - x0 == x1 - CX);
  CHECK(abs((y0 + y1) / 2 - CY) <= 3);
}

// the hearts must not touch, and the blush must stay above the subtitle bar (y>=168)
static void two_hearts_fit_on_the_face() {
  Bitmap b;
  drawHeartEye(&b, 94, 98, HEART_SCALE, 1);
  drawHeartEye(&b, 226, 98, HEART_SCALE, 1);
  for (int y = 0; y < Bitmap::H; y++) {
    for (int x = 150; x <= 170; x++) CHECK(!b.px[y][x]);   // room for the mouth
    if (y >= 168)
      for (int x = 0; x < Bitmap::W; x++) CHECK(!b.px[y][x]);
  }
}

static void scale_one_is_36_wide() {
  Bitmap b;
  drawHeartEye(&b, CX, CY, 1.0f, 1);
  int x0, x1, y0, y1;
  b.bbox(CY + heartBottom(1.0f), &x0, &x1, &y0, &y1);
  CHECK(x1 - x0 + 1 >= 35 && x1 - x0 + 1 <= 37);
}

static void love_mouth_yields_to_lipsync() {
  CHECK(loveCoversMouth(0.0f));          // silent: the fixed smile
  CHECK(loveCoversMouth(0.05f));         // between syllables
  CHECK(!loveCoversMouth(0.1f));         // the library opens the mouth from here
  CHECK(!loveCoversMouth(0.6f));
  CHECK(!loveCoversMouth(1.0f));
}

int main() {
  heart_is_no_smaller_than_idle_eye_but_not_double();
  heart_is_symmetric_and_centered_on_the_eye();
  two_hearts_fit_on_the_face();
  scale_one_is_36_wide();
  love_mouth_yields_to_lipsync();
  puts("ok");
  return 0;
}
