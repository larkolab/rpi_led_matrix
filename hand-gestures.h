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
#include <array>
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
enum class Pose { kNoHand, kOther, kOpen, kThumbUp, kThumbDown, kMiddleFinger, kHorns };

static inline const char *PoseName(Pose p) {
  static const char *names[] = {"no hand", "hand", "open hand", "thumb up", "thumb down",
                                "middle finger", "horns"};
  return names[int(p)];
}

// What the last look measured, for the logs and the viewer in gesture-test.
struct Reading {
  struct Check { const char *name; float value; const char *need; bool ok; };
  float palm = 0, sure = 0;          // confidence of the two models, 0..1
  bool has_points = false;
  float reach[4] = {};               // index to little finger, see Seen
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

  // The most obvious hand in the picture.
  Pose Read(const cv::Mat &rgb) {
    reading_ = Reading();
    const std::vector<Palm> palms = FindPalms(rgb, 1, 0.5f);
    return palms.empty() ? Pose::kNoHand : ReadHand(rgb, palms[0]);
  }

  // Follows up to two hands. Known ones are looked for around their last place,
  // which is about three times as fast as finding them; `search` also looks for
  // a second hand while one is known.
  struct Seen {
    int id;  // stays the same while the hand is followed
    Pose pose;
    cv::Point2f points[21];
    std::string details;  // the measurements behind the pose
    // Index to little finger: tip to wrist against middle joint to wrist, above
    // about 1.1 when stretched and below when folded.
    float reach[4] = {};
  };
  std::vector<Seen> Follow(const cv::Mat &rgb, bool search) {
    std::vector<Seen> seen;
    std::vector<Track> tracks;
    search_log_.clear();
    auto taken = [&](const Palm &p) {  // is this one of the hands already seen?
      for (const Track &t : tracks)
        if (cv::norm(Middle(p) - Middle(t.palm)) < 0.6 * cv::norm(t.palm[2] - t.palm[0])) return true;
      return false;
    };
    std::vector<Track> lost;
    auto look = [&](const Palm &p, const Track *known) {
      const Pose pose = ReadHand(rgb, p, known ? 0.5f : 0.7f);
      if (!found_ || taken(last_palm_)) return false;
      if (!known)  // a hand lost a moment ago keeps its number
        for (const Track &t : lost)
          if (cv::norm(Middle(t.palm) - Middle(last_palm_)) < 3 * cv::norm(t.palm[2] - t.palm[0]) &&
              (tracks.empty() || tracks[0].id != t.id))
            known = &t;
      const int id = known ? known->id : next_id_++;
      Track now = {id, last_palm_, {}, 0};
      if (known && known->missed == 0) now.speed = Middle(last_palm_) - Middle(known->palm);
      tracks.push_back(now);
      seen.push_back({id, pose, {}, details_});
      std::copy(reading_.reach, reading_.reach + 4, seen.back().reach);
      std::copy(reading_.points, reading_.points + 21, seen.back().points);
      return true;
    };
    reading_ = Reading();
    for (const Track &t : tracks_) {
      if (t.missed == 0) {
        // Where it should be now if it kept moving; if it stopped, where it was.
        Palm ahead = t.palm;
        for (cv::Point2f &p : ahead) p += t.speed;
        if (look(ahead, &t)) continue;
        if (cv::norm(t.speed) > 0.3 * cv::norm(t.palm[2] - t.palm[0]) && look(t.palm, &t)) continue;
      }
      if (t.missed < 6) {
        lost.push_back(t);
        ++lost.back().missed;
      }
    }
    search = search || !lost.empty();
    if (tracks.empty() || (search && tracks.size() < 2))
      // Unsure palms are fine here: the landmark model has the last word.
      for (const Palm &p : FindPalms(rgb, 4, 0.25f)) {
        char b[80];
        const cv::Point2f m = Middle(p);
        const bool known = taken(p);
        const size_t before = tracks.size();
        if (!known && before < 2) look(p, nullptr);
        snprintf(b, sizeof(b), " [%.0f,%.0f size %.0f: %s, sure %.0f%%]", m.x, m.y,
                 cv::norm(p[2] - p[0]), known ? "known" : tracks.size() > before ? "new" : "refused",
                 known ? 0.0f : 100 * reading_.sure);
        search_log_ += b;
      }
    tracks_ = tracks;
    for (const Track &l : lost)  // not found again: keep looking for a while
      if (tracks_.size() < 2 &&
          std::none_of(tracks.begin(), tracks.end(), [&](const Track &t) { return t.id == l.id; }))
        tracks_.push_back(l);
    return seen;
  }

  // Two hands making a heart: thumb tips together at the bottom, index (or
  // middle) finger tips together at the top, knuckles apart. The measurements,
  // in palm lengths, go to `log`.
  static bool IsHeart(const Seen &a, const Seen &b, char *log, size_t size) {
    auto dist = [](cv::Point2f p, cv::Point2f q) { return float(cv::norm(p - q)); };
    const cv::Point2f *p = a.points, *q = b.points;
    const float palm = std::max(1.0f, (dist(p[0], p[9]) + dist(q[0], q[9])) / 2);
    const float thumbs = dist(p[4], q[4]) / palm;
    const float tips = std::min(dist(p[8], q[8]), dist(p[12], q[12])) / palm;
    const float apart = dist(p[5], q[5]) / palm;
    const float tall = ((p[4].y + q[4].y) - (p[8].y + q[8].y)) / 2 / palm;
    snprintf(log, size, "thumbs %.2f, finger tips %.2f, knuckles %.2f, height %.2f", thumbs, tips,
             apart, tall);
    return thumbs < 0.8f && tips < 0.8f && apart > 0.7f && tall > 0.4f;
  }

  // The measurements behind the last pose, for the verbose log.
  const char *details() const { return details_; }
  const Reading &reading() const { return reading_; }
  // The palms considered by the last Follow(), if it searched.
  const std::string &search_log() const { return search_log_; }

 private:
  typedef std::array<cv::Point2f, 7> Palm;  // wrist, base of each finger, thumb
  struct Track {
    int id;
    Palm palm;
    cv::Point2f speed;  // since the look before
    int missed;         // looks since it was last seen
  };
  static cv::Point2f Middle(const Palm &p) { return (p[0] + p[1] + p[2] + p[3] + p[4]) * 0.2f; }

  // The best palms in the picture, most certain first.
  std::vector<Palm> FindPalms(const cv::Mat &rgb, size_t max, float least) {
    // 1. Palm detection on the picture padded to a square.
    const int side = std::max(rgb.cols, rgb.rows);
    const int pad_x = (side - rgb.cols) / 2, pad_y = (side - rgb.rows) / 2;
    cv::Mat square, in;
    cv::copyMakeBorder(rgb, square, pad_y, side - rgb.rows - pad_y, pad_x,
                       side - rgb.cols - pad_x, cv::BORDER_CONSTANT);
    cv::resize(square, in, cv::Size(192, 192));
    std::vector<cv::Mat> out;
    std::vector<Palm> palms;
    Forward(palm_, in, &out);
    const float *boxes = nullptr, *scores = nullptr;
    for (const cv::Mat &m : out)
      (m.total() == anchors_.size() ? scores : boxes) = m.ptr<float>();
    if (!boxes || !scores) return palms;

    std::vector<int> order(anchors_.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::partial_sort(order.begin(), order.begin() + 400, order.end(),
                      [&](int a, int b) { return scores[a] > scores[b]; });
    reading_.palm = 1 / (1 + expf(-scores[order[0]]));
    snprintf(details_, sizeof(details_), "palm %.0f%%", 100 * reading_.palm);
    for (int n = 0; n < 400 && palms.size() < max; ++n) {
      const int i = order[n];
      if (1 / (1 + expf(-scores[i])) < least) break;
      const float *d = boxes + i * 18;
      Palm palm;  // in picture pixels
      for (int k = 0; k < 7; ++k)
        palm[k] = {(d[4 + 2 * k] / 192 + anchors_[i].x) * side - pad_x,
                   (d[5 + 2 * k] / 192 + anchors_[i].y) * side - pad_y};
      bool same = false;  // several anchors see each palm
      for (const Palm &p : palms)
        same = same || cv::norm(Middle(p) - Middle(palm)) < 0.6 * cv::norm(p[2] - p[0]);
      if (!same) palms.push_back(palm);
    }
    return palms;
  }

  Pose ReadHand(const cv::Mat &rgb, const Palm &palm, float least = 0.7f) {
    found_ = false;
    // 2. A square around the hand, turned so that the fingers' base is above
    //    the wrist, resized to 224x224.
    const cv::Point2f axis = palm[2] - palm[0];
    const float angle = atan2f(axis.x, -axis.y);  // 0 = already upright
    const float c = cosf(angle), s = sinf(angle);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < 7; ++i) {  // bounds in the upright frame
      const cv::Point2f p = palm[i];
      const float u = c * p.x + s * p.y, v = -s * p.x + c * p.y;
      x0 = std::min(x0, u); x1 = std::max(x1, u);
      y0 = std::min(y0, v); y1 = std::max(y1, v);
    }
    const float u = (x0 + x1) / 2, v = (y0 + y1) / 2 - 0.4f * (y1 - y0);
    const float size = 3.0f * std::max(x1 - x0, y1 - y0);
    if (size < 8) return Pose::kNoHand;
    const float k = 224 / size;
    cv::Mat in;
    std::vector<cv::Mat> out;
    const cv::Matx23f to_crop(k * c, k * s, k * (size / 2 - u),
                              -k * s, k * c, k * (size / 2 - v));
    cv::warpAffine(rgb, in, to_crop, cv::Size(224, 224));

    // 3. 21 hand landmarks: screen points, confidence, handedness, 3D points.
    Forward(hand_, in, &out);
    if (out.size() < 4) return Pose::kNoHand;
    snprintf(details_, sizeof(details_), "palm %.0f%%, landmarks only %.0f%% sure",
             100 * reading_.palm, 100 * out[1].ptr<float>()[0]);
    reading_.sure = out[1].ptr<float>()[0];
    if (reading_.sure < least) return Pose::kNoHand;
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
    static const int kPalm[7] = {0, 5, 9, 13, 17, 1, 2};  // as the palm detector gives them
    for (int i = 0; i < 7; ++i) last_palm_[i] = q[kPalm[i]];
    found_ = true;
    return Classify(p, q);
  }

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
      reading_.reach[finger] = reach;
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
    // Fingers clearly longer than the folded ones (limits measured on a real hand)
    const float *f = reaches;
    const float folded = std::max({f[0], f[2], f[3]});
    if (f[1] > 1.05f && f[1] - folded > 0.17f) return Pose::kMiddleFinger;
    const float horns = std::min(f[0], f[3]), between = std::max(f[1], f[2]);
    if (horns > 1.0f && between < 1.1f && horns - between > 0.15f) return Pose::kHorns;
    for (const Reading::Check &check : reading_.checks)
      if (!check.ok) return Pose::kOther;
    return up ? Pose::kThumbUp : Pose::kThumbDown;
  }

  Reading reading_;
  bool found_ = false;  // did ReadHand() see a hand, and where
  Palm last_palm_;
  std::vector<Track> tracks_;
  int next_id_ = 0;
  std::string search_log_;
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

  // Follow up to two hands as fast as possible, for as long as they are in view.
  // Set both before Start().
  bool follow = false;
  std::function<void(const std::vector<HandReader::Seen> &, Gesture)> on_hands;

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
    const double period = verbose_ > 1 || follow ? 0 : 0.33;
    cv::setNumThreads(1);
    std::vector<uint8_t> frame(640 * 480 * 3 / 2);
    cv::Mat rgb;
    const double started = Now();
    double searched_at = 0;
    std::vector<HandReader::Seen> hands;
    long seen_no = 0;
    Pose last = Pose::kNoHand, latched = Pose::kNoHand;
    double open_at = -100, thumb_at = -100, quiet_until = 0,
           logged_at = 0;
    for (;;) {
      double waving_at;
      {
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait(l, [&] {
          return frame_no_ != seen_no && (verbose_ > 1 || Now() - moved_at_ < 2 || (follow && last != Pose::kNoHand));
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
        if (follow) {
          const bool search = look_at - searched_at > 1;  // for a second hand
          if (search) searched_at = look_at;
          hands = reader_.Follow(rgb, search);
          if (verbose_ && !reader_.search_log().empty())
            fprintf(stderr, "search: %zu hand(s);%s\n", hands.size(), reader_.search_log().c_str());
          for (const HandReader::Seen &h : hands)
            if (pose != Pose::kOpen) pose = h.pose;
        } else {
          pose = reader_.Read(rgb);
        }
      } catch (const cv::Exception &e) {
        fprintf(stderr, "hand model failed: %s\n", e.what());
        return;
      }
      const double now = Now();
      const bool idle_log = verbose_ > 1 && now - logged_at >= 1;
      if (verbose_ && !follow && (pose != Pose::kNoHand || idle_log)) {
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
      if (on_hands) on_hands(hands, g);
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
