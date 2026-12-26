// Hand gestures from the Pi camera: thumb up, thumb down and wave.
//
// rpicam-vid streams 640x480 YUV420 frames into a pipe. One thread reads them
// and measures movement (frame differences on a 40x30 grid); a second one,
// only while something has moved recently, looks for a hand with the MediaPipe
// palm detector and hand landmark model (ONNX files from the OpenCV model zoo,
// run with OpenCV's dnn module, see get-models.sh) and reads its pose:
//
//   thumb up / down: four fingers curled, thumb straight and pointing up/down,
//                    in two looks in a row;
//   wave:            an open hand while much of the picture is moving.

#pragma once

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>

enum class Gesture { kNone, kThumbUp, kThumbDown, kWave };
enum class Pose { kNoHand, kOther, kOpen, kThumbUp, kThumbDown };

static inline const char *PoseName(Pose p) {
  static const char *names[] = {"no hand", "hand", "open hand", "thumb up", "thumb down"};
  return names[int(p)];
}

// What the last look measured, for the logs and the viewer in gesture-test.
struct Reading {
  struct Check { const char *name; float value; const char *need; bool ok; };
  float palm = 0, sure = 0;          // confidence of the two models, 0..1
  bool has_points = false;
  cv::Point2f points[21];            // landmarks, in picture pixels
  std::vector<Check> checks;         // the rules for a thumb up or down
};

// Finds one hand in a picture and tells its pose.
class HandReader {
 public:
  bool Load(const std::string &dir) {
    try {
      palm_ = cv::dnn::readNet(dir + "/palm_detection_mediapipe_2023feb.onnx");
      hand_ = cv::dnn::readNet(dir + "/handpose_estimation_mediapipe_2023feb.onnx");
    } catch (const cv::Exception &e) {
      fprintf(stderr, "Couldn't load the hand models from %s: %s\n", dir.c_str(), e.what());
      return false;
    }
    // The palm detector's anchors: 2 per cell of a 24x24 grid, then 6 per
    // cell of a 12x12 grid.
    for (int grid : {24, 12})
      for (int y = 0; y < grid; ++y)
        for (int x = 0; x < grid; ++x)
          for (int k = 0; k < (grid == 24 ? 2 : 6); ++k)
            anchors_.push_back({(x + 0.5f) / grid, (y + 0.5f) / grid});
    return true;
  }

  Pose Read(const cv::Mat &rgb) {
    reading_ = Reading();
    // 1. Palm detection on the picture padded to a square.
    const int side = std::max(rgb.cols, rgb.rows);
    const int pad_x = (side - rgb.cols) / 2, pad_y = (side - rgb.rows) / 2;
    cv::Mat square, in;
    cv::copyMakeBorder(rgb, square, pad_y, side - rgb.rows - pad_y, pad_x,
                       side - rgb.cols - pad_x, cv::BORDER_CONSTANT);
    cv::resize(square, in, cv::Size(192, 192));
    std::vector<cv::Mat> out;
    Forward(palm_, in, &out);
    const float *boxes = nullptr, *scores = nullptr;
    for (const cv::Mat &m : out)
      (m.total() == anchors_.size() ? scores : boxes) = m.ptr<float>();
    if (!boxes || !scores) return Pose::kNoHand;

    size_t best = 0;
    for (size_t i = 1; i < anchors_.size(); ++i)
      if (scores[i] > scores[best]) best = i;
    reading_.palm = 1 / (1 + expf(-scores[best]));
    snprintf(details_, sizeof(details_), "palm %.0f%%", 100 * reading_.palm);
    if (scores[best] < 0.0f) return Pose::kNoHand;  // logit: probability < 0.5

    // Wrist (point 0) and base of the middle finger (point 2), then all seven
    // palm points, in picture pixels.
    const float *d = boxes + best * 18;
    cv::Point2f palm[7];
    for (int i = 0; i < 7; ++i)
      palm[i] = {(d[4 + 2 * i] / 192 + anchors_[best].x) * side - pad_x,
                 (d[5 + 2 * i] / 192 + anchors_[best].y) * side - pad_y};

    // 2. A square around the hand, turned so that the fingers' base is above
    //    the wrist, resized to 224x224.
    const cv::Point2f axis = palm[2] - palm[0];
    const float angle = atan2f(axis.x, -axis.y);  // 0 = already upright
    const float c = cosf(angle), s = sinf(angle);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const cv::Point2f &p : palm) {  // bounds in the upright frame
      const float u = c * p.x + s * p.y, v = -s * p.x + c * p.y;
      x0 = std::min(x0, u); x1 = std::max(x1, u);
      y0 = std::min(y0, v); y1 = std::max(y1, v);
    }
    const float u = (x0 + x1) / 2, v = (y0 + y1) / 2 - 0.4f * (y1 - y0);
    const float size = 3.0f * std::max(x1 - x0, y1 - y0);
    if (size < 8) return Pose::kNoHand;
    const float k = 224 / size;
    const cv::Matx23f to_crop(k * c, k * s, k * (size / 2 - u),
                              -k * s, k * c, k * (size / 2 - v));
    cv::warpAffine(rgb, in, to_crop, cv::Size(224, 224));

    // 3. 21 hand landmarks: screen points, confidence, handedness, 3D points.
    Forward(hand_, in, &out);
    if (out.size() < 4) return Pose::kNoHand;
    snprintf(details_, sizeof(details_), "palm %.0f%%, landmarks only %.0f%% sure",
             100 * reading_.palm, 100 * out[1].ptr<float>()[0]);
    reading_.sure = out[1].ptr<float>()[0];
    if (reading_.sure < 0.7f) return Pose::kNoHand;
    const float *screen = out[0].ptr<float>(), *world = out[3].ptr<float>();
    cv::Point3f p[21];
    cv::Point2f q[21];  // back in picture orientation: y grows downwards
    for (int i = 0; i < 21; ++i) {
      p[i] = {world[3 * i], world[3 * i + 1], world[3 * i + 2]};
      const float cu = screen[3 * i] / k + u - size / 2;
      const float cv = screen[3 * i + 1] / k + v - size / 2;
      q[i] = reading_.points[i] = {c * cu - s * cv, s * cu + c * cv};
    }
    reading_.has_points = true;
    return Classify(p, q);
  }

  // The measurements behind the last pose, for the verbose log.
  const char *details() const { return details_; }
  const Reading &reading() const { return reading_; }

 private:
  static void Forward(cv::dnn::Net &net, const cv::Mat &rgb, std::vector<cv::Mat> *out) {
    // Both models take 1 x height x width x 3, values 0..1.
    cv::Mat f;
    rgb.convertTo(f, CV_32FC3, 1.0 / 255);
    const int shape[4] = {1, f.rows, f.cols, 3};
    net.setInput(cv::Mat(4, shape, CV_32F, f.data));
    net.forward(*out, net.getUnconnectedOutLayersNames());
  }

  // Landmarks: 0 wrist, 1-4 thumb, 5-8 index, 9-12 middle, 13-16 ring,
  // 17-20 little finger (each from its base to its tip).
  Pose Classify(const cv::Point3f p[21], const cv::Point2f q[21]) {
    auto dist = [&](int a, int b) { return float(cv::norm(p[a] - p[b])); };
    int open = 0, curled = 0, finger = 0;
    float reaches[4];
    for (int base : {5, 9, 13, 17}) {
      const float reach = dist(base + 3, 0) / std::max(1e-6f, dist(base + 1, 0));
      reaches[finger++] = reach;
      if (reach > 1.2f) ++open;
      if (reach < 1.1f) ++curled;
    }
    const float palm = dist(0, 9);
    const cv::Point2f thumb = q[4] - q[2];
    snprintf(details_, sizeof(details_),
             "fingers %.2f %.2f %.2f %.2f, thumb-index %.2f, thumb reach %.2f, thumb %.0f deg",
             reaches[0], reaches[1], reaches[2], reaches[3], dist(4, 5) / palm,
             dist(4, 0) / dist(2, 0), atan2f(thumb.x, -thumb.y) * 57.3f);
    const float away = dist(4, 5) / palm, straight = dist(4, 0) / dist(2, 0);
    const float tilt = atan2f(fabsf(thumb.x), fabsf(thumb.y)) * 57.3f;
    const bool up = thumb.y < 0;
    int beyond = 0;  // the tip sticks out above (below) the knuckles
    for (int i : {5, 9, 13, 17})
      if (up ? q[4].y < q[i].y : q[4].y > q[i].y) ++beyond;
    reading_.checks = {
        {"Curled fingers", float(curled), "3 or more", curled >= 3},
        {"Thumb away from the fist", away, "0.6 or more", away >= 0.6f},
        {"Thumb straight", straight, "1.15 or more", straight >= 1.15f},
        {"Thumb tilt from vertical (degrees)", tilt, "51 or less", tilt <= 51},
        {"Knuckles the thumb tip is beyond", float(beyond), "4", beyond == 4},
    };
    if (open >= 4) return Pose::kOpen;
    for (const Reading::Check &check : reading_.checks)
      if (!check.ok) return Pose::kOther;
    return up ? Pose::kThumbUp : Pose::kThumbDown;
  }

  Reading reading_;
  char details_[160] = "";
  cv::dnn::Net palm_, hand_;
  std::vector<cv::Point2f> anchors_;
};

class GestureDetector {
 public:
  // threshold: part of the picture that must move for a wave.
  // verbose: 1 logs movement and hands, 2 looks all the time, even when nothing
  // moves, and logs it.
  GestureDetector(float threshold, bool rotate, int verbose)
      : threshold_(threshold), rotate_(rotate), verbose_(verbose) {}

  // Must be called while still root (before the matrix drops privileges),
  // so the models can be read and the camera opened.
  bool Start(const std::string &model_dir) {
    if (!reader_.Load(model_dir)) return false;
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
      // The mode matters: left to choose, rpicam-vid takes one that only uses the
      // middle of the sensor. This one (camera v2) has the full field of view.
      execlp("rpicam-vid", "rpicam-vid", "-n", "-t", "0", "--mode", "1640:1232:10:P",
             "--width", "640", "--height", "480", "--framerate", "15", "--rotation",
             rotate_ ? "180" : "0", "--codec", "yuv420", "-o", "-", (char *)nullptr);
      _exit(127);
    }
    close(fds[1]);
    in_ = fdopen(fds[0], "rb");
    if (!in_) return false;
    std::thread([this] { Watch(); }).detach();
    std::thread([this] { Look(); }).detach();
    return true;
  }

  // Called after every look, from the camera thread. Set it before Start().
  std::function<void(const cv::Mat &rgb, const Reading &, Pose, Gesture)> on_look;

  bool ended() const { return ended_; }  // the camera stopped
  // The gesture seen since the last call, if any.
  Gesture Take() { return Gesture(gesture_.exchange(int(Gesture::kNone))); }

 private:
  static double Now() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
  }

  // Reads the camera and measures movement.
  void Watch() {
    const int kW = 640, kH = 480, kGW = 40, kGH = 30, kCell = 16;
    std::vector<uint8_t> buf(kW * kH * 3 / 2);
    std::vector<float> grid(kGW * kGH), prev(kGW * kGH);
    int frames = 0, hist = 0;
    latest_.resize(buf.size());
    float peak = 0;
    while (fread(buf.data(), 1, buf.size(), in_) == buf.size()) {
      for (int gy = 0; gy < kGH; ++gy)  // mean brightness of each 16x16 cell
        for (int gx = 0; gx < kGW; ++gx) {
          int sum = 0;
          for (int y = 0; y < kCell; y += 2) {  // every other pixel is enough
            const uint8_t *row = &buf[(gy * kCell + y) * kW + gx * kCell];
            for (int x = 0; x < kCell; x += 2) sum += row[x];
          }
          grid[gy * kGW + gx] = sum / float(kCell * kCell / 4);
        }
      int changed = 0;
      for (int i = 0; i < kGW * kGH; ++i)
        if (fabsf(grid[i] - prev[i]) > 18.0f) ++changed;
      prev.swap(grid);
      const float frac = float(changed) / (kGW * kGH);
      peak = std::max(peak, frac);
      // Skip the first 2 s while the camera settles its exposure. Changes over
      // almost the whole picture (light switched on) are ignored.
      const bool settled = ++frames > 30 && frac < 0.85f;
      hist = ((hist << 1) | (settled && frac > threshold_ ? 1 : 0)) & 0xFFF;
      {
        std::lock_guard<std::mutex> l(mu_);
        const double now = Now();
        if (settled && frac > 0.015f) moved_at_ = now;
        if (__builtin_popcount(hist) >= 5) waving_at_ = now;  // of the last 12
        latest_.swap(buf);  // no copy: spare the memory
        ++frame_no_;
      }
      cv_.notify_one();
      if (verbose_ == 1 && frames % 15 == 0) {
        fprintf(stderr, "motion: peak %.0f%% of the picture in the last second\n", peak * 100);
        peak = 0;
      }
    }
    ended_ = true;
    fprintf(stderr, "camera stream ended: no more gestures\n");
  }

  // Looks for a hand in the latest frame, while something is going on.
  void Look() {
    // Looking for hands loads the memory shared with the core that refreshes the
    // panel, which shows as flashing lines. So: one core, a few looks per
    // second, and only while something moves.
    const double period = verbose_ > 1 ? 0 : 0.33;
    cv::setNumThreads(1);
    std::vector<uint8_t> frame(640 * 480 * 3 / 2);
    cv::Mat rgb;
    const double started = Now();
    long seen_no = 0;
    Pose last = Pose::kNoHand, latched = Pose::kNoHand;
    double open_at = -100, thumb_at = -100, quiet_until = 0,
           logged_at = 0;
    for (;;) {
      double waving_at;
      {
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait(l, [&] {
          return frame_no_ != seen_no && (verbose_ > 1 || Now() - moved_at_ < 2);
        });
        seen_no = frame_no_;
        frame.swap(latest_);
        waving_at = waving_at_;
      }
      const double look_at = Now();
      const cv::Mat yuv(480 * 3 / 2, 640, CV_8UC1, frame.data());
      cv::cvtColor(yuv, rgb, cv::COLOR_YUV2RGB_I420);
      Pose pose = Pose::kNoHand;
      try {
        pose = reader_.Read(rgb);
      } catch (const cv::Exception &e) {
        fprintf(stderr, "hand model failed: %s\n", e.what());
        return;
      }
      const double now = Now();
      const bool idle_log = verbose_ > 1 && now - logged_at >= 1;
      if (verbose_ && (pose != Pose::kNoHand || idle_log)) {
        logged_at = now;
        fprintf(stderr, "%6.1f  seen: %-10s (%s)%s\n", now - started, PoseName(pose),
                reader_.details(), now - waving_at < 1.5 ? " [moving]" : "");
      }
      const bool thumb = pose == Pose::kThumbUp || pose == Pose::kThumbDown;
      if (thumb) thumb_at = now;
      if (pose == Pose::kOpen) open_at = now;

      Gesture g = Gesture::kNone;
      if (thumb && pose == last && pose != latched) {
        g = pose == Pose::kThumbUp ? Gesture::kThumbUp : Gesture::kThumbDown;
      } else if (now - open_at < 1.5 && now - waving_at < 1.5 && now - thumb_at > 1.5) {
        g = Gesture::kWave;
      }
      // A thumb held up counts once: it has to go away before it counts again.
      if (!thumb && now - thumb_at > 2) latched = Pose::kNoHand;
      last = pose;
      if (g != Gesture::kNone && now >= quiet_until) {
        if (thumb) latched = pose;
        quiet_until = now + 6;  // at most one gesture every 6 s
        open_at = -100;
        gesture_ = int(g);
        if (verbose_)
          fprintf(stderr, "gesture: %s\n", g == Gesture::kWave ? "wave" : PoseName(pose));
      } else {
        g = Gesture::kNone;
      }
      if (on_look) on_look(rgb, reader_.reading(), pose, g);
      const double rest = look_at + period - Now();
      if (rest > 0) usleep(useconds_t(rest * 1e6));
    }
  }

  float threshold_;
  bool rotate_;
  int verbose_;
  std::atomic<bool> ended_{false};
  HandReader reader_;
  FILE *in_ = nullptr;
  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<uint8_t> latest_;
  long frame_no_ = 0;
  double moved_at_ = -100, waving_at_ = -100;
  std::atomic<int> gesture_{int(Gesture::kNone)};
};
