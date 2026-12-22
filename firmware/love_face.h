// The "love" expression: shape of the heart eyes, and who draws the mouth while talking.
// No Arduino: the canvas is a template parameter, tested on the host by ../tests/test_love_face.cpp.
#pragma once

#include <math.h>

// 1.3 = 47x43 px, about the size of the default face's eyes
static const float HEART_SCALE = 1.3f;

static inline int heartPx(float v, float k) { return (int)lroundf(v * k); }

// Lowest point of the heart relative to the eye center (blush lines go below it)
static inline int heartBottom(float k) { return heartPx(17, k); }

// A heart centered on (cx,cy): two circles and a triangle, with three blush lines below
template <class Canvas>
void drawHeartEye(Canvas *g, int cx, int cy, float k, unsigned short col) {
  int lobe = heartPx(8, k), r = heartPx(10, k), up = heartPx(5, k);
  g->fillCircle(cx - lobe, cy - up, r, col);
  g->fillCircle(cx + lobe, cy - up, r, col);
  int half = heartPx(17, k);
  g->fillTriangle(cx - half, cy - heartPx(2, k), cx + half, cy - heartPx(2, k), cx, cy + heartBottom(k), col);
  int top = cy + heartPx(21, k), bot = cy + heartPx(27, k), run = heartPx(5, k), thick = heartPx(2, k);
  for (int i = 0; i < 3; i++) {
    int bx = cx - heartPx(10, k) + i * heartPx(7, k);
    for (int t = 0; t < thick; t++) g->drawLine(bx + t, bot, bx + run + t, top, col);
  }
}

// "love" normally covers the mouth with a fixed gentle smile. While talking, let the lip-synced
// mouth show: ParamFace draws an open mouth from mouthOpen >= 0.1.
static inline bool loveCoversMouth(float mouthOpen) { return mouthOpen < 0.1f; }
