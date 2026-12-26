// Hand mirror for a 64x32 RGB matrix (hzeller/rpi-rgb-led-matrix) and a Pi camera.
//
// Draws the skeleton of one or two hands the camera sees, live and mirrored: blue
// fingers, yellow thumb, white finger tips, zoomed to fill the panel (two hands
// get half of it each). A thumb
// up turns it green with an arrow and rising sparks, a thumb down red with
// falling ones, and a wave makes rainbow colours run through the fingers. Two
// hands making a heart get a big beating one. A rude middle finger grows into a
// flower, and the sign of the horns calls a headbanging skeleton. When
// there is no hand, a dim one waves to invite you.
//
// Finding the hand: see hand-gestures.h.
//
// Usage: ./hand-mirror [-R 0|1] [-m model dir] [-f fps] [-D] [-v] [--led-... options]

#include "hand-gestures.h"
#include "led-matrix.h"

#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>

#include <algorithm>
#include <array>
#include <mutex>
#include <random>
#include <vector>

using rgb_matrix::FrameCanvas;
using rgb_matrix::RGBMatrix;
using rgb_matrix::RuntimeOptions;

static volatile bool interrupted = false;
static void InterruptHandler(int) { interrupted = true; }

static double Now() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static const int W = 64, H = 32;

struct Px { float r, g, b; };
static Px Mix(Px a, Px b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}
static Px Rainbow(double h) {  // each whole number is once around the colour circle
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
  void Show(FrameCanvas *canvas) const {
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
static Hand WavingHand(double t) {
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

// The waving hand with some fingers folded (1 = index .. 4 = little finger).
static Hand FoldedHand(double t, bool middle) {
  Hand h = WavingHand(sin(t) * 0.3);
  for (int f = 0; f < 5; ++f) {
    if (f && (middle ? f == 2 : f == 1 || f == 4)) continue;
    const cv::Point2f base = f ? h[f * 4 + 1] : h[2], to = f ? h[0] - base : h[9] - base;
    if (f) h[f * 4 + 2] = base - to * 0.15f;
    h[f * 4 + 3] = base + to * (f ? 0.02f : 0.35f);
    h[f * 4 + 4] = base + to * (f ? 0.18f : 0.65f);
  }
  return h;
}

// A thumb up (or down) for the demo, as measured on a photo.
static Hand ThumbHand(bool up) {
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
    const float scale = std::min((H - 4) / std::max(20.0f, hi.y - lo.y), std::min(44.0f, right - left - 3) / std::max(20.0f, hi.x - lo.x));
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
    return {at_ - (p.x - mid_.x) * scale_, (H - 1) / 2.0f + (p.y - mid_.y) * scale_};
  }

 private:
  float scale_ = 0, at_ = W / 2, left_ = 0, right_ = W;
  cv::Point2f mid_;
};

static cv::Point2f ArrowTip(const Hand &h) {
  const cv::Point2f d = h[4] - h[2];
  const float palm = cv::norm(h[9] - h[0]);
  return h[4] + d * (0.65f * palm / std::max(1.0f, float(cv::norm(d))));
}

// Where the flower on the middle finger ends, for the fitter.
static cv::Point2f FlowerTop(const Hand &h) {
  const cv::Point2f d = h[12] - h[11];
  return h[12] + d * (0.5f * float(cv::norm(h[9] - h[0])) / std::max(1.0f, float(cv::norm(d))));
}

// The middle finger as a flower; bloom 0..1 grows it.
static void DrawFlower(Frame *f, const Fitter &fit, const Hand &h, float bloom, double t, float alpha) {
  const Px kStem = {20, 190, 30}, kLeaf = {60, 230, 40}, kCentre = {255, 200, 0};
  const Px kPetal = {255, 50, 150}, kPetal2 = {255, 110, 190};
  const float a = alpha * std::min(1.0f, bloom * 2);
  f->Line(fit(h[0]), fit(h[9]), kStem, a);
  for (int i = 9; i < 12; ++i) f->Line(fit(h[i]), fit(h[i + 1]), kStem, a);
  const cv::Point2f mid = fit(h[10]), tip = fit(h[12]);
  cv::Point2f d = tip - mid;
  d *= 1 / std::max(0.01f, float(cv::norm(d)));
  const cv::Point2f n(-d.y, d.x);
  f->Line(mid, mid + (n * 3.5f + d * 2) * bloom, kLeaf, a);
  f->Line(mid + d, mid + d + (n * -3.5f + d * 2) * bloom, kLeaf, a);
  const float r = std::clamp(0.5f * float(cv::norm(h[9] - h[0])) * fit.scale(), 3.5f, 5.5f) * bloom;
  for (int i = 0; i < 6; ++i) {
    const float w = i * 1.0472f + t * 0.6f;
    const cv::Point2f p = tip + cv::Point2f(cosf(w), sinf(w)) * (r * 0.62f);
    f->Disc(p, r * 0.42f, i % 2 ? kPetal : kPetal2, a);
  }
  f->Disc(tip, r * 0.34f, kCentre, a);
}

// The skeleton: a long-haired skull banging to the beat, arms up with horns.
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
static void DrawMetal(Frame *f, double t, float alpha) {
  const double beat = t * 2.4;  // 144 a minute
  const float phase = float(beat - floor(beat));
  const float side = int64_t(floor(beat)) % 2 ? 1 : -1;
  const float down = phase < 0.25f ? sinf(phase * 6.2832f) : 0.5f + 0.5f * cosf((phase - 0.25f) * 4.1888f);
  const Px kBone = {225, 215, 185}, kDim = {130, 122, 100}, kHair = {190, 85, 10}, kEye = {255, 20, 0};
  // Red stage light, stronger on the beat
  for (int y = 18; y < H; ++y)
    f->Line({0, float(y)}, {W - 1.0f, float(y)}, {90, 0, 0}, alpha * (y - 17) / 28.0f * (0.4f + 0.6f * down));

  // Body
  const float cx = (W - 1) / 2.0f, neck = 20 + 1.5f * down;
  f->Line({cx, neck}, {cx, H}, kBone, alpha);
  f->Line({cx - 9, neck + 2}, {cx + 9, neck + 2}, kBone, alpha);
  for (int i = 0; i < 3; ++i) {
    const float w = 7 - i, y = neck + 4.7f + i * 2.6f;
    f->Line({cx - w, y + 0.6f}, {cx + w, y + 0.6f}, kDim, alpha);
  }
  for (int s : {-1, 1}) {  // arms, pumping in turn
    const float up = 2.5f * (s == side ? down : 1 - down);
    const cv::Point2f shoulder(cx + s * 9, neck + 2), elbow(cx + s * 17, 25 - up * 0.5f), fist(cx + s * 21, 14 - up);
    f->Line(shoulder, elbow, kBone, alpha);
    f->Line(elbow, fist, kBone, alpha);
    f->Line(fist + cv::Point2f(-2, 0), fist + cv::Point2f(2, 0), kBone, alpha);
    f->Line(fist + cv::Point2f(-2, -1), fist + cv::Point2f(2, -1), kBone, alpha);
    f->Line(fist + cv::Point2f(-2, -2), fist + cv::Point2f(-2.5f, -6), kBone, alpha);
    f->Line(fist + cv::Point2f(2, -2), fist + cv::Point2f(2.5f, -6), kBone, alpha);
  }

  // The head swings down around the neck, to one side then the other
  const float tilt = side * 0.5f * down, c = cosf(tilt), s = sinf(tilt), size = 1.05f;
  const cv::Point2f pivot(cx, neck + 1 + 3.5f * down);
  auto place = [&](float x, float y) {  // skull drawing -> panel
    x = (x - 7) * size;
    y = (y - 16) * size;
    return pivot + cv::Point2f(c * x - s * y, s * x + c * y);
  };
  // Hair flies up while the head goes down, and sideways
  const float fly = phase < 0.25f ? 1 - 4 * phase : phase < 0.5f ? 4 * phase - 1 : std::max(0.0f, 1.5f - phase);
  for (int i = 0; i < 5; ++i)
    for (int k : {-1, 1}) {
      const cv::Point2f root = place(7 + k * (3.5f + i), 0.5f + i * i * 0.3f);
      const cv::Point2f bend = root + cv::Point2f(k * (2.5f + i * 0.4f) - side * 3 * down, 4 - 7 * down * fly);
      const cv::Point2f end = bend + cv::Point2f(k * 1.0f - side * 4 * down, 9 - 13 * down);
      f->Line(root, bend, Mix(kHair, {110, 40, 0}, i % 2), alpha);
      f->Line(bend, end, Mix(kHair, {110, 40, 0}, i % 2), alpha);
    }
  const float jaw = 1.0f + 2.0f * down;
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
      const cv::Point2f p(x, y);
      if (bone + eye + hole) f->Put(x, y, {0, 0, 0}, alpha * (bone + eye + hole) / 4);
      if (bone) f->Put(x, y, kBone, alpha * bone / 4);
      if (eye) f->Put(x, y, kEye, alpha * eye / 4);
    }
}

static void DrawHand(Frame *f, const Fitter &fit, const Hand &h, Pose pose, float rainbow,
                     double t, float alpha) {
  const Px kBlue = {40, 140, 255}, kYellow = {255, 190, 20}, kWhite = {255, 255, 255};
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

static void Usage(const char *prog) {
  fprintf(stderr,
          "usage: %s [options]\n"
          "  -R <0|1>   the camera is mounted upside down (default 1)\n"
          "  -m <dir>   hand models, see get-models.sh (default models)\n"
          "  -f <fps>   panel frames per second (default 40)\n"
          "  -D         demo: no camera, a few poses in turn\n"
          "  -v         print what the camera sees\n",
          prog);
  rgb_matrix::PrintMatrixFlags(stderr);
}

int main(int argc, char *argv[]) {
  RGBMatrix::Options matrix_options;
  RuntimeOptions runtime_opt;
  if (!ParseOptionsFromFlags(&argc, &argv, &matrix_options, &runtime_opt)) {
    Usage(argv[0]);
    return 1;
  }
  bool rotate = true, demo = false, verbose = false;
  const char *model_dir = "models";
  float fps = 40;
  int opt;
  while ((opt = getopt(argc, argv, "R:m:f:Dvh")) != -1) {
    switch (opt) {
      case 'R': rotate = atoi(optarg) != 0; break;
      case 'm': model_dir = optarg; break;
      case 'f': fps = std::clamp(float(atof(optarg)), 10.0f, 120.0f); break;
      case 'D': demo = true; break;
      case 'v': verbose = true; break;
      default: Usage(argv[0]); return 1;
    }
  }

  // What the camera thread last saw.
  std::mutex mu;
  std::vector<HandReader::Seen> seen;
  double seen_at = -100, waved_at = -100, heart_at = -100;
  int heart_looks = 0;  // in a row

  GestureDetector camera(0.02f, rotate, verbose);
  camera.follow = true;
  camera.on_hands = [&](const std::vector<HandReader::Seen> &hands, Gesture g) {
    if (verbose)
      for (const HandReader::Seen &h : hands)
      {
        // Also as seen in the picture: finger reach, direction, size, place
        auto far = [&](int i) { return float(cv::norm(h.points[i] - h.points[0])); };
        const cv::Point2f up = h.points[9] - h.points[0];
        fprintf(stderr, "hand %d: %s (%s) flat %.2f %.2f %.2f %.2f, %.0f deg, size %.0f at %.0f,%.0f\n",
                h.id, PoseName(h.pose), h.details.c_str(), far(8) / far(6), far(12) / far(10),
                far(16) / far(14), far(20) / far(18), atan2f(up.x, -up.y) * 57.3f, far(9),
                h.points[9].x, h.points[9].y);
      }
    char log[120];
    bool heart = false;
    if (hands.size() == 2) {
      heart = HandReader::IsHeart(hands[0], hands[1], log, sizeof(log));
      if (verbose) fprintf(stderr, "heart: %s (%s)\n", heart ? "YES" : "no", log);
    }
    std::lock_guard<std::mutex> l(mu);
    heart_looks = heart ? heart_looks + 1 : 0;
    if (heart_looks >= 2) heart_at = Now();
    seen = hands;
    seen_at = Now();
    if (g == Gesture::kWave) waved_at = Now();
  };
  if (!demo && !camera.Start(model_dir)) {
    fprintf(stderr, "Couldn't start the camera: running as a demo instead\n");
    demo = true;
  }

  RGBMatrix *matrix = RGBMatrix::CreateFromOptions(matrix_options, runtime_opt);
  if (matrix == nullptr) return 1;
  signal(SIGTERM, InterruptHandler);
  signal(SIGINT, InterruptHandler);

  std::mt19937 rng(time(nullptr));
  std::uniform_real_distribution<float> uni(0.0f, 1.0f);
  FrameCanvas *canvas = matrix->CreateFrameCanvas();
  Frame frame;
  Fitter ghost_fit;
  struct Spark { float x, y, vy, life; Px col; };
  std::vector<Spark> sparks;
  struct Shown {  // a hand on the panel
    int id;
    Hand hand;
    Pose pose = Pose::kNoHand;
    float bloom = 0;      // the flower on the middle finger, 0..1
    double at = -100;     // when it was last seen
    float alpha = 0;      // how visible it is, 0..1
    Fitter fit;
  };
  std::vector<Shown> shown;
  float ghost = 0, rainbow = 0, love = 0;
  std::vector<Spark> hearts;  // small ones floating up
  float metal = 0;
  double any_at = -100, horns_at = -100, horns_since = -100;
  const double start = Now();
  double last = start;

  while (!interrupted) {
    const double t = Now();
    const float dt = std::min(0.1f, float(t - last));
    last = t;

    // Newest hands, or the demo's
    std::vector<HandReader::Seen> hands;
    double at, waved, hearted;
    if (demo) {
      const double p = fmod(t - start, 37.0);
      auto add = [&](int id, const Hand &h, Pose pose, float shift) {
        hands.push_back({id, pose, {}, ""});
        for (int i = 0; i < 21; ++i) hands.back().points[i] = h[i] + cv::Point2f(shift, 0);
      };
      const bool two = p >= 13 && p < 25;
      if (p >= 3) {
        const bool up = p >= 7 && p < 10, down = p >= 10 && p < 13;
        const bool middle = p >= 25 && p < 31, horns = p >= 31;
        add(1, up || down ? ThumbHand(up) : middle || horns ? FoldedHand(t, middle) : WavingHand(t),
            middle ? Pose::kMiddleFinger : horns ? Pose::kHorns : up ? Pose::kThumbUp : down ? Pose::kThumbDown : Pose::kOpen, two ? 150 : 0);
      }
      if (two) add(2, ThumbHand(p < 16.5), p < 16.5 ? Pose::kThumbUp : Pose::kThumbDown, -150);
      at = t;
      waved = p >= 4.5 && p < 6 ? t : -100;
      hearted = p >= 20 && p < 25 ? t : -100;
    } else {
      std::lock_guard<std::mutex> l(mu);
      hands = seen;
      at = seen_at;
      waved = waved_at;
      hearted = heart_at;
    }

    for (const HandReader::Seen &h : hands) {
      if (t - at > 0.8) break;  // the camera has stopped looking
      auto it = std::find_if(shown.begin(), shown.end(), [&](const Shown &s) { return s.id == h.id; });
      if (it == shown.end()) {
        shown.push_back(Shown());
        it = shown.end() - 1;
        it->id = h.id;
        std::copy(h.points, h.points + 21, it->hand.begin());
      }
      // Looks come about 5 to 10 times a second: glide between them
      const float k = 1 - expf(-16 * dt);
      for (int i = 0; i < 21; ++i) it->hand[i] += (h.points[i] - it->hand[i]) * k;
      it->pose = h.pose;
      it->at = any_at = t;
    }
    auto approach = [dt](float &v, float to, float rate) { v += (to - v) * (1 - expf(-rate * dt)); };
    for (Shown &s : shown) approach(s.alpha, t - s.at < 0.6 ? 1 : 0, t - s.at < 0.6 ? 14 : 8);
    shown.erase(std::remove_if(shown.begin(), shown.end(),
                               [&](const Shown &s) { return s.at < t && s.alpha < 0.03f; }),
                shown.end());
    approach(ghost, t - any_at > 3 ? 0.35f : 0, t - any_at > 3 ? 1 : 12);
    approach(rainbow, t - waved < 2 ? 1 : 0, 6);
    approach(love, t - hearted < 1.2 ? 1 : 0, 7);  // hands that touch are easily lost: hold on

    // The horns have to last a moment, then the skeleton stays a while
    bool horns = false;
    for (Shown &s : shown) {
      const bool here = t - s.at < 0.6;
      horns = horns || (here && s.pose == Pose::kHorns);
      approach(s.bloom, here && s.pose == Pose::kMiddleFinger ? 1 : 0, 4);
    }
    if (!horns) horns_since = t;
    if (t - horns_since > 0.3) horns_at = t;
    approach(metal, t - horns_at < 1.5 && t - hearted > 1.2 ? 1 : 0, 9);

    // Two hands present: the one further left on the panel gets the left half
    std::vector<Shown *> live;
    for (Shown &s : shown)
      if (t - s.at < 0.6) live.push_back(&s);
    std::sort(live.begin(), live.end(),
              [](const Shown *a, const Shown *b) { return a->hand[9].x > b->hand[9].x; });

    frame.Clear();
    if (ghost > 0.01f) {
      const Hand h = WavingHand(t);
      ghost_fit.Update(WavingHand(0), nullptr, dt);
      DrawHand(&frame, ghost_fit, h, Pose::kOpen, 0, t, ghost * (0.8f + 0.2f * sinf(t * 1.7)));
    }

    for (size_t i = 0; i < live.size() && i < 2; ++i) {
      Shown &s = *live[i];
      const bool half = live.size() > 1;
      const float left = half && i == 1 ? W / 2 : 0, right = half && i == 0 ? W / 2 : W;
      const bool up = s.pose == Pose::kThumbUp, down = s.pose == Pose::kThumbDown;
      const bool flower = s.pose == Pose::kMiddleFinger;
      const cv::Point2f tip = flower ? FlowerTop(s.hand) : ArrowTip(s.hand);
      s.fit.Update(s.hand, up || down || flower ? &tip : nullptr, dt, left, right);
      // Sparks fly the way the thumb points
      if ((up || down) && uni(rng) < 30 * dt * (right - left) / W)
        sparks.push_back({left + uni(rng) * (right - left), up ? H : -1.0f,
                          (up ? -1 : 1) * (14 + 16 * uni(rng)), 1,
                          up ? Px{60, 255, 90} : Px{255, 60, 10}});
    }
    for (Spark &s : sparks) {
      s.y += s.vy * dt;
      s.life -= 0.7f * dt;
      if (s.life > 0) frame.Dot({s.x, s.y}, s.col, 0.75f * s.life);
    }
    sparks.erase(std::remove_if(sparks.begin(), sparks.end(),
                                [](const Spark &s) { return s.life <= 0 || s.y < -3 || s.y > H + 3; }),
                 sparks.end());

    for (const Shown &s : shown) {
      DrawHand(&frame, s.fit, s.hand, s.pose, s.pose == Pose::kOpen ? rainbow : 0, t,
               s.alpha * (1 - love) * (1 - metal) * (1 - 0.7f * s.bloom));
      if (s.bloom > 0.02f)
        DrawFlower(&frame, s.fit, s.hand, s.bloom, t, s.alpha * (1 - love) * (1 - metal));
    }
    if (metal > 0.02f) DrawMetal(&frame, t, metal);

    if (love > 0.4f && uni(rng) < 5 * dt)
      hearts.push_back({3 + uni(rng) * (W - 6), H + 2.0f, -(7 + 8 * uni(rng)), 1,
                        Mix({255, 0, 40}, {255, 70, 170}, uni(rng))});
    for (Spark &s : hearts) {
      s.y += s.vy * dt;
      frame.Heart({s.x + 1.5f * sinf(t * 2 + s.vy), s.y}, 2.6f, s.col, 0.6f * love);
    }
    hearts.erase(std::remove_if(hearts.begin(), hearts.end(),
                                [&](const Spark &s) { return s.y < -4 || love < 0.02f; }),
                 hearts.end());
    if (love > 0.02f) {  // the big one, beating
      const float beat = fmodf(float(t - start), 0.9f);
      const float pulse = expf(-beat * beat * 120) + 0.6f * expf(-(beat - 0.2f) * (beat - 0.2f) * 120);
      frame.Heart({(W - 1) / 2.0f, (H - 1) / 2.0f}, love * (11.5f + 1.8f * pulse),
                  Mix({210, 0, 20}, {255, 30, 60}, pulse), love);
    }

    frame.Show(canvas);
    canvas = matrix->SwapOnVSync(canvas);
    const double spare = 1.0 / fps - (Now() - t);
    if (spare > 0) usleep(int(spare * 1e6));
  }

  matrix->Clear();
  delete matrix;
  _exit(0);  // not a return: the camera threads still use the detector
}
