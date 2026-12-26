// Evil eyes for a 64x32 RGB matrix (hzeller/rpi-rgb-led-matrix) and a Pi camera.
//
// Two glowing demon eyes with slit pupils, in a dark room. They sleep with
// their lids shut, now and then peek through a crack, and snap wide open
// when the camera sees a face. Then they follow it around the room, glow
// brighter and narrow to a squint when you come close. Movement without a
// face (a body in the dark) gets a suspicious half-open stare. When everyone
// has gone they search the room, then slowly close again.
//
// Faces: OpenCV Haar cascade on the camera's 640x480 grey picture;
// movement: frame differencing on a coarse grid.
// With -p a web page shows what the camera sees and why the eyes do what they
// do (see eyes-view.sh).
//
// Usage: ./evil-eyes [-P red|amber|green|violet] [-S seconds] [-R 0|1] [-X]
//                    [-m pixels] [-r fps] [-D] [-p port] [-v] [--led-... options]

#include "eyes-view.h"
#include "led-matrix.h"
#include "view-server.h"

#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <fcntl.h>
#include <sys/types.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect.hpp>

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

struct Px { float r, g, b; };
static Px Mix(Px a, Px b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}
static Px Scale(Px a, float k) { return {a.r * k, a.g * k, a.b * k}; }
static float Smooth(float e0, float e1, float x) {
  const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
  return t * t * (3 - 2 * t);
}
// Moves v towards target at `rate` per second (exponential).
static void Approach(float &v, float target, float rate, float dt) {
  v += (target - v) * (1.0f - expf(-rate * dt));
}

// --- Colour schemes ------------------------------------------------------------

struct Scheme {
  const char *name;
  Px core, mid, outer, rim;  // iris from the pupil outwards
  Px sclera, vein;           // dark eyeball and its blood vessels
};
static const Scheme kSchemes[] = {
    {"red",    {255, 210, 60}, {255, 70, 0},  {150, 8, 0},   {30, 0, 0},  {22, 4, 2},  {70, 0, 0}},
    {"amber",  {255, 250, 150}, {255, 170, 0}, {170, 60, 0}, {35, 10, 0}, {20, 10, 2}, {60, 8, 0}},
    {"green",  {230, 255, 130}, {90, 255, 0},  {10, 120, 0}, {0, 25, 0},  {6, 14, 3},  {50, 0, 0}},
    {"violet", {255, 180, 255}, {190, 0, 255}, {80, 0, 150}, {18, 0, 35}, {12, 3, 14}, {60, 0, 20}},
};

// --- Camera: face and movement tracking -------------------------------------------

struct Sighting {
  double when = -1e9;   // last time something was seen
  bool face = false;    // a face (rather than only movement)
  float x = 0, y = 0;   // where, -1..1 in panel orientation (x: panel left..right)
  float size = 0;       // face width / picture width
};

static const int kCamW = 640, kCamH = 480;

// Width of the face in the picture where the squint starts and where it is full:
// about 40 cm and 25 cm from the camera.
static const float kSquintFrom = 0.33f, kSquintFull = 0.53f;

class Watcher {
 public:
  Watcher(bool rotate, bool mirror, int min_face, int cam_fps, bool verbose)
      : rotate_(rotate), mirror_(mirror), min_face_(min_face), cam_fps_(cam_fps),
        verbose_(verbose) {}

  ViewServer *view = nullptr;  // set before Start() to show every look

  // Call while still root, before the matrix drops privileges.
  bool Start(const char *cascade_file) {
    if (!cascade_.load(cascade_file)) {
      fprintf(stderr, "Couldn't load the face model %s\n", cascade_file);
      return false;
    }
    int fds[2];
    if (pipe(fds) != 0) return false;
    const pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
      dup2(fds[1], 1);
      const int devnull = open("/dev/null", O_WRONLY);
      if (devnull >= 0) dup2(devnull, 2);
      close(fds[0]);
      close(fds[1]);
      char fps[16];
      snprintf(fps, sizeof(fps), "%d", cam_fps_);
      // The mode matters: left to choose, rpicam-vid takes one that only uses the
      // middle of the sensor. This one (camera v2) has the full field of view.
      execlp("rpicam-vid", "rpicam-vid", "-n", "-t", "0", "--mode", "1640:1232:10:P",
             "--width", std::to_string(kCamW).c_str(), "--height", std::to_string(kCamH).c_str(),
             "--framerate", fps, "--rotation", rotate_ ? "180" : "0", "--codec", "yuv420",
             "-o", "-", (char *)nullptr);
      _exit(127);
    }
    close(fds[1]);
    in_ = fdopen(fds[0], "rb");
    if (!in_) return false;
    std::thread([this] { ReadFrames(); }).detach();
    std::thread([this] { Run(); }).detach();
    return true;
  }

  Sighting Get() {
    std::lock_guard<std::mutex> l(mu_);
    return seen_;
  }

 private:
  // Keeps only the newest frame: looking for faces can be slower than the
  // camera, and the eyes must not lag behind.
  void ReadFrames() {
    std::vector<uint8_t> buf(kCamW * kCamH * 3 / 2);
    while (fread(buf.data(), 1, buf.size(), in_) == buf.size()) {
      {
        std::lock_guard<std::mutex> l(frame_mu_);
        latest_.swap(buf);
        fresh_ = true;
      }
      buf.resize(kCamW * kCamH * 3 / 2);
      frame_cv_.notify_one();
    }
    std::lock_guard<std::mutex> l(frame_mu_);
    ended_ = true;
    frame_cv_.notify_one();
  }

  bool NextFrame(std::vector<uint8_t> *buf) {
    std::unique_lock<std::mutex> l(frame_mu_);
    frame_cv_.wait(l, [this] { return fresh_ || ended_; });
    if (!fresh_) return false;
    buf->swap(latest_);
    fresh_ = false;
    return true;
  }

  void Run() {
    const int kW = kCamW, kH = kCamH, kCell = kCamW / 40, kGW = kW / kCell, kGH = kH / kCell;
    cv::setNumThreads(1);
    std::vector<uint8_t> buf(kW * kH * 3 / 2);
    std::vector<float> grid(kGW * kGH), prev(kGW * kGH);
    cv::Mat eq;
    cv::Rect known;  // the face found by the last look
    double near_at = -1e9, stirred_at = -1e9;  // last very close face, last movement
    double searched_at = 0;  // last look at the whole picture
    int face_streak = 0, n_faces = 0, n_moves = 0, n_looks = 0, n_near = 0;
    const double started = Now();
    float bright = 0;
    double last_log = Now();
    while (NextFrame(&buf)) {
      ++n_looks;
      const double t = Now();
      cv::Mat grey(kH, kW, CV_8UC1, buf.data());  // the Y plane of the YUV420 frame
      bright = cv::mean(grey)[0];

      // Faces
      cv::equalizeHist(grey, eq);
      std::vector<cv::Rect> faces;
      cv::Rect area;  // where we looked, empty = everywhere
      // The whole picture takes about 1/3 s, so a known face is followed by
      // looking around its last place; now and then look everywhere again, in
      // case someone else is closer.
      if (known.width > 0 && t - searched_at < 2) {
        const int m = known.width;
        const cv::Rect around = cv::Rect(known.x - m, known.y - m, 3 * m, 3 * m) &
                                cv::Rect(0, 0, kW, kH);
        cascade_.detectMultiScale(eq(around), faces, 1.15, 5, 0,
                                  cv::Size(std::max(min_face_, m * 7 / 10),
                                           std::max(min_face_, m * 7 / 10)),
                                  cv::Size(m * 3 / 2, m * 3 / 2));
        for (cv::Rect &f : faces) f += around.tl();
        if (!faces.empty()) area = around;
      }
      if (faces.empty()) {
        cascade_.detectMultiScale(eq, faces, 1.15, 5, 0, cv::Size(min_face_, min_face_));
        searched_at = Now();
      }
      const cv::Rect *best = nullptr;
      for (const cv::Rect &f : faces)
        if (!best || f.area() > best->area()) best = &f;
      face_streak = best ? face_streak + 1 : 0;
      known = best ? *best : cv::Rect();

      // Movement: mean brightness of the cells of a 40x30 grid compared with the previous frame
      for (int gy = 0; gy < kGH; ++gy)
        for (int gx = 0; gx < kGW; ++gx) {
          int sum = 0;
          for (int y = 0; y < kCell; ++y) {
            const uint8_t *row = &buf[(gy * kCell + y) * kW + gx * kCell];
            for (int x = 0; x < kCell; ++x) sum += row[x];
          }
          grid[gy * kGW + gx] = sum / float(kCell * kCell);
        }
      int changed = 0;
      std::string cells;  // for the viewer
      const bool watched = view && view->Watched();
      float cx = 0, cy = 0;
      for (int gy = 0; gy < kGH; ++gy)
        for (int gx = 0; gx < kGW; ++gx) {
          const int i = gy * kGW + gx;
          if (fabsf(grid[i] - prev[i]) > 14.0f) {
            ++changed;
            if (watched) cells += (cells.empty() ? "" : ",") + std::to_string(i);
            cx += gx + 0.5f;
            cy += gy + 0.5f;
          }
        }
      prev.swap(grid);
      const float frac = float(changed) / (kGW * kGH);
      // Skip the first seconds while the exposure settles, and whole-picture changes
      // (lights switched on or off).
      const bool moving = t - started > 4 && frac > 0.006f && frac < 0.6f;

      // The camera looks at you, so what is on its left is on the panel's right.
      auto to_panel_x = [this](float fx) { return (mirror_ ? 1 : -1) * (fx * 2 - 1); };
      if (frac > 0.004f) stirred_at = t;
      const char *found = best ? "once" : "nothing";
      std::unique_lock<std::mutex> l(mu_);
      if (best && face_streak >= 2) {  // 2 frames in a row: fewer false faces
        seen_.when = t;
        seen_.face = true;
        seen_.x = to_panel_x((best->x + best->width * 0.5f) / kW);
        seen_.y = ((best->y + best->height * 0.45f) / kH) * 2 - 1;
        seen_.size = float(best->width) / kW;
        near_at = seen_.size > 0.3f ? t : -1e9;
        ++n_faces;
        found = "face";
      } else if (!best && t - near_at < 10 && t - stirred_at < 2) {
        // A face that was very close is now too big for the picture: as long as
        // something stirs there, it is still in front of the camera.
        seen_.when = t;
        seen_.face = true;
        seen_.size = std::max(seen_.size, 0.55f);
        ++n_near;
        found = "close";
      } else if (moving && !(seen_.face && t - seen_.when < 1.0)) {
        seen_.when = t;
        seen_.face = false;
        seen_.x = to_panel_x(cx / changed / kGW);
        seen_.y = (cy / changed / kGH) * 2 - 1;
        seen_.size = 0;
        ++n_moves;
        found = "movement";
      }
      if (verbose_ && t - last_log >= 2) {
        fprintf(stderr, "camera: brightness %3.0f, looks %d, with a face %d, too close to see %d, with movement %d%s\n",
                bright, n_looks, n_faces, n_near, n_moves,
                n_faces + n_near ? (" (last face size " + std::to_string(int(seen_.size * 100)) + "%)").c_str()
                        : "");
        n_faces = n_moves = n_looks = n_near = 0;
        last_log = t;
      }
      const Sighting now = seen_;
      l.unlock();
      if (watched) Show(buf, best, area, cells, frac, found, now);
    }
    fprintf(stderr, "camera stream ended: the eyes can no longer see\n");
  }

  // One look for the viewer, in picture pixels.
  void Show(std::vector<uint8_t> &buf, const cv::Rect *face, const cv::Rect &area,
            const std::string &cells, float moved, const std::string &found,
            const Sighting &now) {
    auto rect = [](const cv::Rect &r) {
      return "[" + std::to_string(r.x) + "," + std::to_string(r.y) + "," +
             std::to_string(r.width) + "," + std::to_string(r.height) + "]";
    };
    const bool aiming = found == "face" || found == "close" || found == "movement";
    const float fx = ((mirror_ ? now.x : -now.x) + 1) / 2, fy = (now.y + 1) / 2;
    char b[160];
    snprintf(b, sizeof(b), "\"found\":\"%s\",\"size\":%.3f,\"moved\":%.4f,", found.c_str(),
             found == "face" || found == "close" ? now.size : 0.0f, moved);
    std::string j = b;
    j += "\"face\":" + (face ? rect(*face) : "null");
    j += ",\"area\":" + (area.width ? rect(area) : "null");
    j += ",\"aim\":" + (aiming ? "[" + std::to_string(int(fx * kCamW)) + "," +
                                     std::to_string(int(fy * kCamH)) + "]" : "null");
    j += ",\"cells\":[" + cells + "]";
    cv::Mat bgr;
    cv::cvtColor(cv::Mat(kCamH * 3 / 2, kCamW, CV_8UC1, buf.data()), bgr, cv::COLOR_YUV2BGR_I420);
    view->AddLook(bgr, j);
  }

  bool rotate_, mirror_;
  int min_face_, cam_fps_;
  bool verbose_;
  FILE *in_ = nullptr;
  std::mutex frame_mu_;  // guards the next three
  std::vector<uint8_t> latest_;
  bool fresh_ = false, ended_ = false;
  std::condition_variable frame_cv_;
  cv::CascadeClassifier cascade_;
  std::mutex mu_;
  Sighting seen_;
};

// --- The eyes ---------------------------------------------------------------------

static const int W = 64, H = 32;
static const float kHalfW = 13.5f, kHalfH = 9.5f, kIrisR = 7.0f;
static const float kEyeX[2] = {15.5f, 47.5f}, kEyeY = 16.0f;
static const float kInner[2] = {+1, -1};  // direction of the nose for each eye

struct Look {
  float open = 0;     // 0 closed .. 1 open, >1 wide with surprise
  float lower = 1;    // lower lid: 1 relaxed, <1 raised (squint)
  float anger = 1;    // how much the upper lids drop towards the nose
  float gx = 0, gy = 0;  // gaze, -1..1
  float conv = 0;     // irises pulled towards the nose (something close)
  float slit = 1.2f;  // pupil half-width in pixels
  float glow = 0.8f;  // iris brightness
  float shake_x = 0, shake_y = 0;
};

// Lid edges at horizontal offset dx from the eye centre (y grows downwards).
static void Lids(const Look &k, float inner, float dx, float *top, float *bottom) {
  const float u = dx / kHalfW;
  const float s = std::max(0.0f, 1 - u * u);
  const float hh = kHalfH * powf(s, 0.6f);
  const float slant = 2.2f * u * inner;                  // inner corners lower
  const float close_y = slant + hh * 0.45f;              // where the lids meet
  const float drop = k.anger * 4.5f * powf(std::max(0.0f, 0.5f + 0.5f * u * inner), 1.6f);
  const float open = std::max(0.0f, k.open);
  *top = close_y + ((slant - hh * 1.05f) + drop - close_y) * std::min(open, 1.25f);
  *bottom = close_y + (slant + hh * 0.8f - close_y) * std::min(1.0f, k.lower * std::min(1.0f, open * 2));
}

class Eyes {
 public:
  Eyes(const Scheme &s, std::mt19937 &rng) : s_(s) {
    // Blood vessels: random walks from the corners towards the iris.
    std::uniform_real_distribution<float> uni(0, 1);
    for (int e = 0; e < 2; ++e) {
      veins_[e].assign(W * H, 0.0f);
      for (int v = 0; v < 7; ++v) {
        const float side = v % 2 ? 1 : -1;
        float x = kEyeX[e] + side * kHalfW * (0.9f + 0.1f * uni(rng));
        float y = kEyeY + (uni(rng) - 0.5f) * 8;
        float dir = side > 0 ? float(M_PI) : 0;
        dir += (uni(rng) - 0.5f) * 0.9f;
        const float len = 4 + uni(rng) * 5, strength = 0.5f + 0.5f * uni(rng);
        for (float d = 0; d < len; d += 0.5f) {
          const int ix = int(x), iy = int(y);
          if (ix >= 0 && ix < W && iy >= 0 && iy < H)
            veins_[e][iy * W + ix] = std::max(veins_[e][iy * W + ix], strength * (1 - d / len));
          dir += (uni(rng) - 0.5f) * 0.7f;
          x += cosf(dir) * 0.5f;
          y += sinf(dir) * 0.5f;
        }
      }
    }
    for (float &n : streak_) n = uni(rng);
  }

  void Draw(const Look &k, rgb_matrix::Canvas *c) {
    std::vector<Px> img(W * H, Px{0, 0, 0});
    std::vector<float> glow(W * H, 0.0f), cover(W * H, 0.0f);
    for (int e = 0; e < 2; ++e) {
      const float ex = kEyeX[e] + k.shake_x, ey = kEyeY + k.shake_y, inner = kInner[e];
      const float ix = ex + k.gx * 6.0f + k.conv * 2.0f * inner;
      const float iy = ey + k.gy * 3.5f;
      for (int y = 0; y < H; ++y)
        for (int x = int(ex - kHalfW - 1); x <= int(ex + kHalfW + 1); ++x) {
          if (x < 0 || x >= W) continue;
          // Coverage by the open lids, 4x4 samples per pixel
          int in = 0;
          float top_c = 0, bot_c = 0;
          for (int sx = 0; sx < 4; ++sx) {
            const float dx = x + (sx + 0.5f) / 4 - ex;
            float top, bottom;
            Lids(k, inner, dx, &top, &bottom);
            if (sx == 1) { top_c = top; bot_c = bottom; }
            for (int sy = 0; sy < 4; ++sy) {
              const float dy = y + (sy + 0.5f) / 4 - ey;
              if (dy > top && dy < bottom) ++in;
            }
          }
          if (!in) continue;
          const float cov = in / 16.0f;
          const float px = x + 0.5f, py = y + 0.5f, dy = py - ey;

          // Dark eyeball, shaded near the lids, with blood vessels
          const float depth = std::min(dy - top_c, bot_c - dy);
          const float shade = 0.25f + 0.75f * Smooth(0.0f, 3.0f, depth);
          Px col = Scale(s_.sclera, shade);
          col = Mix(col, s_.vein, veins_[e][y * W + x] * 0.8f * shade);

          // Iris
          const float ux = px - ix, uy = py - iy;
          const float r = sqrtf(ux * ux + uy * uy), t = r / kIrisR;
          float lum = 0;
          if (t < 1.08f) {
            Px ir;
            if (t < 0.45f) ir = Mix(s_.core, s_.mid, t / 0.45f);
            else if (t < 0.85f) ir = Mix(s_.mid, s_.outer, (t - 0.45f) / 0.4f);
            else ir = Mix(s_.outer, s_.rim, std::min(1.0f, (t - 0.85f) / 0.15f));
            const float ang = atan2f(uy, ux);
            const int si = int((ang + M_PI) / (2 * M_PI) * 24) % 24;
            ir = Scale(ir, (0.78f + 0.3f * streak_[si]) * k.glow);
            // Slit pupil: a narrow vertical ellipse
            const float pw = k.slit, ph = kIrisR * 0.92f;
            const float pe = (ux / pw) * (ux / pw) + (uy / ph) * (uy / ph);
            const float pupil = 1 - Smooth(0.6f, 1.4f, pe);
            ir = Scale(ir, 1 - pupil);
            const float edge = 1 - Smooth(0.95f, 1.08f, t);
            col = Mix(col, ir, edge * (0.35f + 0.65f * shade));
            lum = edge * (1 - pupil) * (1 - t * 0.5f);
          }
          img[y * W + x] = Scale(col, cov);
          glow[y * W + x] += lum * cov;
          cover[y * W + x] = std::max(cover[y * W + x], cov);
        }
    }
    // Halo: the irises' light spilling around the eyes
    std::vector<float> tmp(W * H);
    for (int pass = 0; pass < 3; ++pass) {
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
          float s = 0;
          for (int d = -2; d <= 2; ++d) s += glow[y * W + std::clamp(x + d, 0, W - 1)];
          tmp[y * W + x] = s / 5;
        }
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
          float s = 0;
          for (int d = -2; d <= 2; ++d) s += tmp[std::clamp(y + d, 0, H - 1) * W + x];
          glow[y * W + x] = s / 5;
        }
    }
    const float halo = 0.55f * k.glow;
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const int i = y * W + x;
        Px p = img[i];
        const float h = glow[i] * halo * (1 - cover[i]);
        p.r += s_.outer.r * h;
        p.g += s_.outer.g * h;
        p.b += s_.outer.b * h;
        c->SetPixel(x, y, std::min(255, int(p.r)), std::min(255, int(p.g)),
                    std::min(255, int(p.b)));
      }
  }

 private:
  const Scheme &s_;
  std::vector<float> veins_[2];
  float streak_[24];
};

// --- Behaviour ---------------------------------------------------------------------

enum class Mood { kAsleep, kPeek, kWatch, kSuspicious, kSearch, kDrowsy };
static const char *kMoodNames[] = {"asleep", "peek", "watch", "suspicious", "search", "drowsy"};

// A copy of the panel for the viewer.
class Snapshot : public rgb_matrix::Canvas {
 public:
  int width() const override { return W; }
  int height() const override { return H; }
  void SetPixel(int x, int y, uint8_t r, uint8_t g, uint8_t b) override {
    if (x < 0 || x >= W || y < 0 || y >= H) return;
    uint8_t *p = &rgb[(y * W + x) * 3];
    p[0] = r; p[1] = g; p[2] = b;
  }
  void Clear() override { std::fill(rgb.begin(), rgb.end(), 0); }
  void Fill(uint8_t r, uint8_t g, uint8_t b) override {
    for (int i = 0; i < W * H; ++i) SetPixel(i % W, i / W, r, g, b);
  }
  std::vector<uint8_t> rgb = std::vector<uint8_t>(W * H * 3);
};

static void Usage(const char *prog) {
  fprintf(stderr,
          "usage: %s [options]\n"
          "  -P <colour>     red (default), amber, green, violet\n"
          "  -S <seconds>    how long the eyes search after everyone left, before closing (default 20)\n"
          "  -R <0|1>        the camera is mounted upside down (default 1)\n"
          "  -X              swap left/right if the eyes look away from you\n"
          "  -m <pixels>     smallest face to notice, in the 640x480 picture (default 24)\n"
          "  -r <fps>        camera frames per second; lower sees better in the dark (default 15)\n"
          "  -f <fps>        panel frames per second (default 40)\n"
          "  -D              demo: no camera, an imaginary visitor comes and goes\n"
          "  -p <port>       web page showing what the camera sees, on 127.0.0.1 only\n"
          "  -v              print what the camera sees\n",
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

  const Scheme *scheme = &kSchemes[0];
  float search_secs = 20, fps = 40;
  int port = 0;
  bool rotate = true, mirror = false, demo = false, verbose = false;
  int min_face = 24, cam_fps = 15;
  int opt;
  while ((opt = getopt(argc, argv, "P:S:R:Xm:r:f:Dvhp:")) != -1) {
    switch (opt) {
      case 'P':
        scheme = nullptr;
        for (const Scheme &s : kSchemes)
          if (strcmp(optarg, s.name) == 0) scheme = &s;
        if (!scheme) {
          fprintf(stderr, "Unknown colour '%s'\n", optarg);
          return 1;
        }
        break;
      case 'S': search_secs = std::max(2.0f, float(atof(optarg))); break;
      case 'R': rotate = atoi(optarg) != 0; break;
      case 'X': mirror = true; break;
      case 'm': min_face = std::clamp(atoi(optarg), 12, 200); break;
      case 'r': cam_fps = std::clamp(atoi(optarg), 2, 30); break;
      case 'f': fps = std::clamp(float(atof(optarg)), 10.0f, 120.0f); break;
      case 'D': demo = true; break;
      case 'p': port = atoi(optarg); break;
      case 'v': verbose = true; break;
      default: Usage(argv[0]); return 1;
    }
  }

  ViewServer view(kEyesPage, 1);
  if (port > 0 && !view.Start(port)) {
    perror("Couldn't open the viewer's port");
    return 1;
  }
  Snapshot snapshot;
  double next_state = 0;

  Watcher watcher(rotate, mirror, min_face, cam_fps, verbose);
  if (port > 0) watcher.view = &view;
  if (!demo && !watcher.Start("/usr/share/opencv4/haarcascades/haarcascade_frontalface_default.xml")) {
    fprintf(stderr, "Couldn't start the camera: running as a demo instead\n");
    demo = true;
  }

  RGBMatrix *matrix = RGBMatrix::CreateFromOptions(matrix_options, runtime_opt);
  if (matrix == nullptr) return 1;
  signal(SIGTERM, InterruptHandler);
  signal(SIGINT, InterruptHandler);

  std::mt19937 rng(time(nullptr));
  std::uniform_real_distribution<float> uni(0.0f, 1.0f);
  Eyes eyes(*scheme, rng);
  FrameCanvas *canvas = matrix->CreateFrameCanvas();

  Look look, want;  // current and target expression
  want.open = 0;
  Mood mood = Mood::kAsleep;
  double mood_since = Now(), next_blink = Now() + 4, blink_start = -10;
  double next_glance = 0, next_peek = Now() + 8 + uni(rng) * 10, next_jitter = 0;
  float open_rate = 3, shake = 0, jx = 0, jy = 0;
  const double start = Now();
  double last = start;

  auto set_mood = [&](Mood m, double t) {
    if (verbose && m != mood) {
      fprintf(stderr, "mood: %s\n", kMoodNames[int(m)]);
    }
    mood = m;
    mood_since = t;
  };

  while (!interrupted) {
    const double t = Now();
    const float dt = std::min(0.1f, float(t - last));
    last = t;

    // What is there?
    Sighting s;
    if (demo) {  // a visitor for 12 s out of every 40 s, walking around
      const double p = fmod(t - start, 40.0);
      if (p > 6 && p < 18) {
        s.when = t;
        s.face = p > 8;
        s.x = sinf((p - 6) * 0.7f) * 0.8f;
        s.y = 0.2f * sinf((p - 6) * 1.3f);
        s.size = p > 14 ? 0.55f : 0.1f;
      }
    } else {
      s = watcher.Get();
    }
    const double since = t - s.when;
    const bool face_now = s.face && since < 0.8;
    const bool something = since < (s.face ? 0.8 : 1.2);

    // Mood changes
    if (face_now) {
      if (mood == Mood::kAsleep || mood == Mood::kPeek || mood == Mood::kDrowsy ||
          (mood == Mood::kSearch && t - mood_since > 3)) {
        // Woken up: eyes snap wide open with a flare and a shudder
        look.open = std::max(look.open, 0.3f);
        want.open = 1.25f;
        look.glow = 1.9f;
        look.slit = 0.6f;
        shake = 0.7f;
        open_rate = 14;
      }
      if (mood != Mood::kWatch) set_mood(Mood::kWatch, t);
    } else if (something) {
      if (mood == Mood::kAsleep || mood == Mood::kDrowsy) {
        open_rate = 2.5f;  // a slow, wary opening
        set_mood(Mood::kSuspicious, t);
      } else if (mood != Mood::kWatch && mood != Mood::kSuspicious) {
        set_mood(Mood::kSuspicious, t);
      }
    } else if (mood == Mood::kWatch || mood == Mood::kSuspicious) {
      if (since > 1.5) set_mood(Mood::kSearch, t);
    } else if (mood == Mood::kSearch && t - mood_since > search_secs) {
      set_mood(Mood::kDrowsy, t);
    } else if (mood == Mood::kDrowsy && look.open < 0.02f) {
      set_mood(Mood::kAsleep, t);
      next_peek = t + 15 + uni(rng) * 30;
    } else if (mood == Mood::kAsleep && t > next_peek) {
      set_mood(Mood::kPeek, t);
      next_glance = t;
    } else if (mood == Mood::kPeek && t - mood_since > 5) {
      set_mood(Mood::kAsleep, t);
      next_peek = t + 15 + uni(rng) * 30;
    }

    // Expression for the mood
    const bool wide = want.open > 1.0f && t - mood_since < 1.2;
    switch (mood) {
      case Mood::kWatch: {
        const float close = Smooth(kSquintFrom, kSquintFull, s.size);
        if (!wide) {
          want.open = 0.85f - 0.4f * close;
          if (open_rate > 6 && t - mood_since > 1.2) open_rate = 6;
        }
        want.lower = 1 - 0.45f * close;
        want.anger = 1 + 0.4f * close;
        want.gx = std::clamp(s.x * 1.2f, -1.0f, 1.0f);
        want.gy = std::clamp(s.y * 1.1f, -1.0f, 1.0f);
        want.conv = close;
        want.slit = 0.9f - 0.4f * close;
        want.glow = 1.15f + 0.5f * close;
        if (close > 0.5f) shake = std::max(shake, 0.15f * close);  // trembling with rage
        break;
      }
      case Mood::kSuspicious:
        want.open = 0.5f;
        want.lower = 0.75f;
        want.anger = 1.2f;
        if (something) {
          want.gx = std::clamp(s.x * 1.2f, -1.0f, 1.0f);
          want.gy = std::clamp(s.y, -1.0f, 1.0f);
        }
        want.conv = 0;
        want.slit = 1.4f;
        want.glow = 1.0f;
        break;
      case Mood::kSearch:
        want.open = 0.75f;
        want.lower = 0.9f;
        want.anger = 1;
        want.conv = 0;
        want.slit = 1.6f;
        want.glow = 0.95f;
        if (t > next_glance) {  // dart around the room
          want.gx = uni(rng) * 2 - 1;
          want.gy = (uni(rng) * 2 - 1) * 0.6f;
          next_glance = t + 0.5 + uni(rng) * 1.5;
        }
        open_rate = 4;
        break;
      case Mood::kDrowsy:
        want.open = 0;
        want.gx *= 0.98f;
        want.gy = 0.3f;
        want.slit = 2.6f;
        want.glow = 0.6f;
        open_rate = 0.5f;
        break;
      case Mood::kPeek: {
        // A crack opens, the eyes slide slowly from side to side, then shut
        const float p = float(t - mood_since);
        want.open = p < 4.2f ? 0.28f : 0;
        want.lower = 1;
        want.anger = 1.3f;
        want.gx = sinf(p * 1.4f) * 0.9f;
        want.gy = 0.1f;
        want.slit = 2.2f;
        want.glow = 0.8f;
        open_rate = 3;
        break;
      }
      case Mood::kAsleep:
        want.open = 0;
        want.glow = 0.6f;
        want.slit = 2.6f;
        open_rate = 1.5f;
        break;
    }

    // Blinks, faster than everything else
    float blink = 1;
    if (mood == Mood::kWatch || mood == Mood::kSearch || mood == Mood::kSuspicious) {
      if (t > next_blink) {
        blink_start = t;
        next_blink = t + 3 + uni(rng) * 6;
        if (uni(rng) < 0.2f) next_blink = t + 0.35;  // a double blink
      }
      const float b = float(t - blink_start) / 0.16f;
      if (b < 1) blink = fabsf(b * 2 - 1);
    }

    // Small eye movements, so they never look frozen
    if (t > next_jitter) {
      jx = (uni(rng) - 0.5f) * 0.12f;
      jy = (uni(rng) - 0.5f) * 0.12f;
      next_jitter = t + 0.3 + uni(rng) * 0.8;
    }

    Approach(look.open, want.open, open_rate, dt);
    Approach(look.lower, want.lower, 5, dt);
    Approach(look.anger, want.anger, 4, dt);
    Approach(look.gx, want.gx + jx, 14, dt);  // quick, like real eye jumps
    Approach(look.gy, want.gy + jy, 14, dt);
    Approach(look.conv, want.conv, 3, dt);
    Approach(look.slit, want.slit, 3, dt);
    Approach(look.glow, want.glow, 2.5f, dt);
    shake = std::max(0.0f, shake - dt);
    look.shake_x = shake > 0 ? (uni(rng) - 0.5f) * 2.2f * std::min(1.0f, shake * 2) : 0;
    look.shake_y = shake > 0 ? (uni(rng) - 0.5f) * 1.2f * std::min(1.0f, shake * 2) : 0;

    // A slow heartbeat in the glow
    const float beat = fmodf(float(t - start), 1.1f);
    const float pulse = expf(-beat * beat * 200) + 0.6f * expf(-(beat - 0.22f) * (beat - 0.22f) * 200);
    Look shown = look;
    shown.open = look.open * blink;
    shown.glow = look.glow * (0.9f + 0.18f * pulse);

    eyes.Draw(shown, canvas);
    canvas = matrix->SwapOnVSync(canvas);
    if (port > 0 && t >= next_state && view.Watched()) {
      next_state = t + 0.09;
      snapshot.Clear();
      eyes.Draw(shown, &snapshot);
      char b[200];
      snprintf(b, sizeof(b),
               "{\"mood\":\"%s\",\"squint\":%.2f,\"open\":%.2f,\"from\":%.2f,\"full\":%.2f,\"panel\":\"",
               kMoodNames[int(mood)],
               mood == Mood::kWatch ? Smooth(kSquintFrom, kSquintFull, s.size) : 0.0f, look.open,
               kSquintFrom, kSquintFull);
      view.SetState(b + ViewServer::Base64(snapshot.rgb) + "\"}");
    }
    const double spare = 1.0 / fps - (Now() - t);
    if (spare > 0) usleep(int(spare * 1e6));
  }

  matrix->Clear();
  delete matrix;
  _exit(0);  // not a return: the camera thread still uses the watcher
}
