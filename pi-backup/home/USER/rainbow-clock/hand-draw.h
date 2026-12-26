// Drawing hands and skulls on a 64x32 panel, shared by hand-mirror and rps.

#pragma once

#include "hand-gestures.h"
#include "led-matrix.h"

#include <math.h>

#include <algorithm>
#include <array>

static const int W = 64, H = 32;

struct Px { float r, g, b; };
static inline Px Mix(Px a, Px b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}
static inline Px Rainbow(double h) {  // each whole number is once around the colour circle
  auto c = [h](double shift) {
    const double k = h + shift;
    return 255 * std::clamp(fabsf(float(k - floor(k)) * 6 - 3) - 1, 0.0f, 1.0f);
  };
  return {c(0), c(2 / 3.0), c(1 / 3.0)};
}

typedef std::array<cv::Point2f, 21> Hand;  // landmarks, y downwards

// Float frame buffer with smooth lines and dots.
class Frame {
 public:
  void Clear() { p_.fill({0, 0, 0}); }
  void Line(cv::Point2f a, cv::Point2f b, Px c, float alpha) {
    const cv::Point2f d = b - a;
    const float len2 = std::max(1e-6f, d.dot(d));
    const int x0 = std::max(0, int(std::min(a.x, b.x)) - 1), x1 = std::min(W - 1, int(std::max(a.x, b.x)) + 2);
    const int y0 = std::max(0, int(std::min(a.y, b.y)) - 1), y1 = std::min(H - 1, int(std::max(a.y, b.y)) + 2);
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) {
        const cv::Point2f q(x, y);
        const float t = std::clamp((q - a).dot(d) / len2, 0.0f, 1.0f);
        const float k = std::clamp(1.15f - float(cv::norm(q - a - d * t)), 0.0f, 1.0f);
        if (k > 0) Blend(x, y, c, k * alpha);
      }
  }
  void Disc(cv::Point2f a, float r, Px c, float alpha) {
    for (int y = std::max(0, int(a.y - r) - 1); y <= std::min(H - 1, int(a.y + r) + 1); ++y)
      for (int x = std::max(0, int(a.x - r) - 1); x <= std::min(W - 1, int(a.x + r) + 1); ++x) {
        const float k = std::clamp(r + 0.5f - float(cv::norm(cv::Point2f(x, y) - a)), 0.0f, 1.0f);
        if (k > 0) Blend(x, y, c, k * alpha);
      }
  }
  void Put(int x, int y, Px c, float alpha) { Blend(x, y, c, alpha); }
  void Heart(cv::Point2f at, float r, Px c, float alpha) {
    const int m = int(r * 1.4f) + 2;
    for (int y = std::max(0, int(at.y) - m); y <= std::min(H - 1, int(at.y) + m); ++y)
      for (int x = std::max(0, int(at.x) - m); x <= std::min(W - 1, int(at.x) + m); ++x) {
        int in = 0;  // 16 samples per pixel, for smooth edges
        for (int s = 0; s < 16; ++s) {
          const float u = (x + (s % 4 - 1.5f) / 4 - at.x) / r;
          const float v = 0.1f - (y + (s / 4 - 1.5f) / 4 - at.y) / r;
          const float k = u * u + v * v - 1;
          in += k * k * k - u * u * v * v * v <= 0;
        }
        // Lighter towards the top left, like a balloon
        const float shine = r > 5 ? std::clamp(1 - float(cv::norm(cv::Point2f(x, y) - at + cv::Point2f(r, r) * 0.5f)) / (r * 0.6f), 0.0f, 1.0f) : 0;
        if (in) Blend(x, y, Mix(c, {255, 170, 190}, 0.6f * shine), alpha * in / 16);
      }
  }
  void Dot(cv::Point2f a, Px c, float alpha) { Line(a, a, c, alpha); }
  void Show(rgb_matrix::FrameCanvas *canvas) const {
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const Px &c = p_[y * W + x];
        canvas->SetPixel(x, y, c.r, c.g, c.b);
      }
  }

 private:
  void Blend(int x, int y, Px c, float k) { p_[y * W + x] = Mix(p_[y * W + x], c, k); }
  std::array<Px, W * H> p_;
};

// An open hand waving, for the invitation and the demo.
static inline Hand WavingHand(double t) {
  static const float k[21][2] = {
      {0, 0}, {-.22, .12}, {-.38, .28}, {-.50, .42}, {-.60, .55},
      {-.20, .55}, {-.26, .75}, {-.29, .88}, {-.32, 1.0}, {-.02, .58}, {-.03, .82}, {-.03, .97},
      {-.03, 1.1}, {.14, .54}, {.19, .75}, {.21, .89}, {.23, 1.01}, {.28, .46}, {.36, .62},
      {.40, .72}, {.44, .82}};
  const float a = 0.25f * sinf(t * 3), c = cosf(a), s = sinf(a);
  Hand h;
  for (int i = 0; i < 21; ++i)
    h[i] = {320 + 200 * (k[i][0] * c + k[i][1] * s), 340 - 200 * (k[i][1] * c - k[i][0] * s)};
  return h;
}

// The waving hand with only some fingers up: bit 1 = index .. bit 4 = little one.
static inline Hand FoldedHand(double t, int up) {
  Hand h = WavingHand(sin(t) * 0.3);
  for (int f = 0; f < 5; ++f) {
    if (f && (up >> f & 1)) continue;
    const cv::Point2f base = f ? h[f * 4 + 1] : h[2], to = f ? h[0] - base : h[9] - base;
    if (f) h[f * 4 + 2] = base - to * 0.15f;
    h[f * 4 + 3] = base + to * (f ? 0.02f : 0.35f);
    h[f * 4 + 4] = base + to * (f ? 0.18f : 0.65f);
  }
  return h;
}

// A thumb up (or down) for the demo, as measured on a photo.
static inline Hand ThumbHand(bool up) {
  static const float k[21][2] = {
      {196, 159}, {191, 128}, {179, 103}, {164, 82}, {155, 64}, {138, 117}, {127, 114},
      {148, 119}, {154, 120}, {135, 135}, {126, 134}, {154, 137}, {154, 135}, {135, 152},
      {126, 151}, {150, 152}, {149, 150}, {136, 167}, {127, 167}, {144, 164}, {147, 163}};
  Hand h;
  for (int i = 0; i < 21; ++i) h[i] = {2 * k[i][0], up ? 2 * k[i][1] : 480 - 2 * k[i][1]};
  return h;
}

// Fits a hand into its part of the panel: as big as possible, moving sideways
// with the hand.
class Fitter {
 public:
  float top = 0;  // rows kept free at the top
  void Reset() { scale_ = 0; }
  // tip: end of the arrow, or nullptr. left, right: its part of the panel.
  void Update(const Hand &h, const cv::Point2f *tip, float dt, float left = 0, float right = W) {
    if (scale_ == 0) { left_ = left; right_ = right; }
    left_ += (left - left_) * (1 - expf(-6 * dt));
    right_ += (right - right_) * (1 - expf(-6 * dt));
    cv::Point2f lo = h[0], hi = h[0];
    auto grow = [&](cv::Point2f p) {
      lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
      hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
    };
    for (const cv::Point2f &p : h) grow(p);
    if (tip) grow(*tip);
    const float scale = std::min((H - 4 - top) / std::max(20.0f, hi.y - lo.y), std::min(44.0f, right - left - 3) / std::max(20.0f, hi.x - lo.x));
    const cv::Point2f mid = (lo + hi) * 0.5f;
    const float k = scale_ == 0 ? 1 : 1 - expf(-8 * dt);
    scale_ += (scale - scale_) * k;
    mid_ += (mid - mid_) * (scale_ == scale ? 1.0f : std::min(1.0f, 2 * k));
    const float half = (hi.x - lo.x) * scale_ / 2 + 1.5f;
    at_ = half * 2 >= right_ - left_ - 1
              ? (left_ + right_ - 1) / 2
              : std::clamp((1 - mid_.x / 640) * W, left_ + half, right_ - 1 - half);
  }
  float scale() const { return scale_; }
  cv::Point2f operator()(cv::Point2f p) const {  // mirrored
    return {at_ - (p.x - mid_.x) * scale_, (H - 1 + top) / 2.0f + (p.y - mid_.y) * scale_};
  }

 private:
  float scale_ = 0, at_ = W / 2, left_ = 0, right_ = W;
  cv::Point2f mid_;
};

static inline cv::Point2f ArrowTip(const Hand &h) {
  const cv::Point2f d = h[4] - h[2];
  const float palm = cv::norm(h[9] - h[0]);
  return h[4] + d * (0.65f * palm / std::max(1.0f, float(cv::norm(d))));
}

struct HandColors { Px finger = {40, 140, 255}, thumb = {255, 190, 20}, tip = {255, 255, 255}; };

static inline void DrawHand(Frame *f, const Fitter &fit, const Hand &h, Pose pose, float rainbow,
                            double t, float alpha, HandColors colors = HandColors()) {
  const Px kBlue = colors.finger, kYellow = colors.thumb, kWhite = colors.tip;
  const Px kGreen = {0, 255, 60}, kRed = {255, 20, 0};
  const bool up = pose == Pose::kThumbUp, down = pose == Pose::kThumbDown;
  auto tint = [&](Px c, int finger) {
    if (up) c = Mix(c, kGreen, 0.75f);
    if (down) c = Mix(c, kRed, 0.8f);
    return rainbow > 0 ? Mix(c, Rainbow(finger * 0.17f - t * 1.2), rainbow) : c;
  };
  static const int palm[][2] = {{0, 5}, {5, 9}, {9, 13}, {13, 17}, {17, 0}};
  for (const auto &l : palm) f->Line(fit(h[l[0]]), fit(h[l[1]]), tint(kBlue, 2), alpha * 0.45f);
  for (int finger = 4; finger >= 0; --finger) {  // the thumb last, on top
    const Px c = tint(finger ? kBlue : kYellow, finger);
    const int base = finger * 4 + 1;
    if (finger == 0) f->Line(fit(h[0]), fit(h[1]), c, alpha);
    for (int i = base; i < base + 3; ++i) f->Line(fit(h[i]), fit(h[i + 1]), c, alpha);
    f->Dot(fit(h[base + 3]), kWhite, alpha);
  }
  if (up || down) {  // the arrow, bobbing along its direction
    const cv::Point2f tip = fit(ArrowTip(h)), from = fit(h[4]);
    cv::Point2f d = tip - from;
    d *= 1 / std::max(0.01f, float(cv::norm(d)));
    const cv::Point2f n(-d.y, d.x), end = tip - d * (0.75f + 0.75f * sinf(t * 9));
    const Px pink = {255, 60, 150};
    f->Line(from + d * 2, end, pink, alpha);
    f->Line(end, end - d * 3 + n * 3, pink, alpha);
    f->Line(end, end - d * 3 - n * 3, pink, alpha);
  }
}

static const char *kSkull[] = {
  "....#######....",
  "..###########..",
  ".#############.",
  "###############",
  "###############",
  "##....###....##",
  "##.ee.###.ee.##",
  "##....###....##",
  "###..##.##..###",
  ".#####...#####.",
  "..###########..",
  "...#.#.#.#.#...",
};
static const char *kJaw[] = {
  "...#.#.#.#.#...",
  "...#########...",
  "....#######....",
};
// A skull 15 pixels wide at size 1. pivot: the base of the neck, 16 rows below
// its top; tilt in radians; jaw: how far it is open, in rows.
static inline void DrawSkull(Frame *f, cv::Point2f pivot, float tilt, float size, float jaw,
                             float alpha) {
  const Px kBone = {225, 215, 185}, kEye = {255, 20, 0};
  const float c = cosf(tilt), s = sinf(tilt);
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      int bone = 0, eye = 0, hole = 0;
      for (int k = 0; k < 4; ++k) {
        const float px = x + (k % 2 - 0.5f) / 2 - pivot.x, py = y + (k / 2 - 0.5f) / 2 - pivot.y;
        const int u = lroundf((c * px + s * py) / size + 7);
        const float v = (-s * px + c * py) / size + 16;
        if (u < 0 || u > 14) continue;
        const int row = lroundf(v), low = lroundf(v - 11 - jaw);
        char ch = 0;
        if (row >= 0 && row < 12) ch = kSkull[row][u];
        else if (low >= 0 && low < 3) ch = kJaw[low][u];
        else if (row >= 12 && low < 0 && u > 2 && u < 12) ch = 'm';
        const bool inside = ch == 'm' || (ch == '.' && row > 3 && row < 12 && u > 1 && u < 13);
        bone += ch == '#';
        eye += ch == 'e';
        hole += inside;
      }
      if (bone + eye + hole) f->Put(x, y, {0, 0, 0}, alpha * (bone + eye + hole) / 4);
      if (bone) f->Put(x, y, kBone, alpha * bone / 4);
      if (eye) f->Put(x, y, kEye, alpha * eye / 4);
    }
}
