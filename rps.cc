// Rock, paper, scissors against a skeleton, for a 64x32 RGB matrix
// (hzeller/rpi-rgb-led-matrix) and a Pi camera.
//
// Show a hand to start. After 3, 2, 1, GO! your hand (left) meets the
// skeleton's (right). It picks its move before looking at yours. The first to
// reach 5 points wins the match. Between matches it is a clock made of bones,
// with a skull for every 0.
//
// Finding the hand: see hand-gestures.h.
//
// Usage: ./rps [-w points] [-R 0|1] [-m model dir] [-f fps] [-D] [-v]
//              [--led-... options]

#include "hand-draw.h"
#include "hand-gestures.h"
#include "led-matrix.h"

#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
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

// --- The game --------------------------------------------------------------------

enum class Move { kNone, kRock, kPaper, kScissors };
static const char *kMoveNames[] = {"none", "rock", "paper", "scissors"};

// 1 if a beats b, -1 if b beats a, 0 for a draw.
static int Winner(Move a, Move b) {
  const int d = (int(a) - int(b) + 3) % 3;
  return d == 1 ? 1 : d == 2 ? -1 : 0;
}

// r: how stretched the index to little fingers are.
static Move ToMove(const float r[4]) {
  const float two = std::min(r[0], r[1]), others = std::max(r[2], r[3]);
  if (two > 1.05f && two - others > 0.15f) return Move::kScissors;
  int up = 0, down = 0;
  for (int i = 0; i < 4; ++i) {
    up += r[i] > 1.15f;
    down += r[i] < 1.12f;
  }
  if (up >= 3) return Move::kPaper;
  if (down == 4) return Move::kRock;
  return Move::kNone;
}

static Hand MoveHand(Move m, double t) {
  if (m == Move::kPaper) return WavingHand(0);
  return FoldedHand(t, m == Move::kScissors ? 1 << 1 | 1 << 2 : 0);
}

// --- Text: 3x5 letters, one bit per pixel from the top left --------------------------

static const struct { char c; uint16_t bits; } kTiny[] = {
    {'0', 0b111101101101111}, {'1', 0b010110010010111}, {'2', 0b111001111100111},
    {'3', 0b111001111001111}, {'4', 0b101101111001001}, {'5', 0b111100111001111},
    {'6', 0b111100111101111}, {'7', 0b111001001010010}, {'8', 0b111101111101111},
    {'9', 0b111101111001111}, {'G', 0b111100101101111}, {'O', 0b111101101101111},
    {'B', 0b110101110101110}, {'R', 0b110101110101101}, {'A', 0b010101111101101},
    {'V', 0b101101101101010}, {'H', 0b101101111101101}, {'!', 0b010010010000010},
    {'?', 0b111001011000010}, {'=', 0b000111000111000}, {'<', 0b001010100010001},
    {'>', 0b100010001010100}, {'-', 0b000000111000000}, {'+', 0b000010111010000}, {'.', 0b000000000000010},
};
static int TextWidth(const char *s, int scale) { return (4 * int(strlen(s)) - 1) * scale; }
static void Text(Frame *f, float x, float y, int scale, const char *s, Px c, float alpha = 1) {
  const int x0 = lroundf(x), y0 = lroundf(y);
  for (int i = 0; s[i]; ++i)
    for (const auto &g : kTiny) {
      if (g.c != s[i]) continue;
      for (int b = 0; b < 15; ++b)
        if (g.bits >> (14 - b) & 1)
          for (int k = 0; k < scale * scale; ++k) {
            const int px = x0 + (4 * i + b % 3) * scale + k % scale;
            const int py = y0 + b / 3 * scale + k / scale;
            if (px >= 0 && px < W && py >= 0 && py < H) f->Put(px, py, c, alpha);
          }
    }
}
static void Centred(Frame *f, float cx, float y, int scale, const char *s, Px c, float alpha = 1) {
  Text(f, cx - TextWidth(s, scale) / 2.0f + 0.01f, y, scale, s, c, alpha);
}

// --- The clock of bones, shown between matches ----------------------------------------

// The 0. The jaw (last 5 rows) moves on its own.
static const char *kZero[] = {
    "...#######...",
    "..#########..",
    ".###########.",
    "#############",
    "#############",
    "#############",
    "#############",
    "##...###...##",
    "#.....#.....#",
    "#..e..#..e..#",
    "#.....#.....#",
    "##...###...##",
    "######.######",
    ".####...####.",
    "..#########..",
    "..#########..",
    "..#.#.#.#.#..",
    "..#.#.#.#.#..",
    ".............",
    "..#.#.#.#.#..",
    ".##.#.#.#.##.",
    ".###########.",
    "..#########..",
    "...#######...",
};
static const int kZeroRows = 24, kJawRow = 19;

class BoneClock {
 public:
  // Lets every digit fall into place again.
  void Restart() { std::fill(shown_, shown_ + 4, ' '); }

  void Draw(Frame *f, double t) {
    const time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    char text[16];
    snprintf(text, sizeof(text), "%02d%02d", tm.tm_hour, tm.tm_min);
    static const int kLeft[4] = {1, 15, 36, 50};
    for (int i = 0; i < 4; ++i) {
      if (text[i] != shown_[i]) {
        before_[i] = shown_[i];
        shown_[i] = text[i];
        changed_[i] = t;
      }
      const float age = float(t - changed_[i]);
      if (age < 1.2f) Digit(f, before_[i], kLeft[i], i, age, true, t);
      Digit(f, shown_[i], kLeft[i], i, age - 0.45f, false, t);
    }
    // Two red eyes blink between the hours and the minutes
    const float glow = 0.35f + 0.65f * (0.5f + 0.5f * cosf(t * 6.2832));
    for (int y : {11, 19})
      for (int k = 0; k < 4; ++k) f->Put(31 + k % 2, y + k / 2, {255, 20, 0}, glow);
  }

 private:
  // Where a piece is: moved by dy, dx and turned around its own centre.
  struct Place { float dx, dy, turn; };

  // age: seconds since the piece started to fall away (out) or into place.
  static Place Fall(float age, int seed, bool out) {
    const float a = sinf(seed * 12.9898f) * 43758.547f, r = a - floorf(a);  // 0..1
    if (out) {
      const float u = std::max(0.0f, age - 0.25f * r);
      return {(r - 0.5f) * 16 * u, 70 * u * u - 8 * u, (r - 0.5f) * 14 * u};
    }
    const float u = age - 0.35f * r, land = 0.45f;
    if (u < land) return {0, -36 * (1 - std::max(0.0f, u) * std::max(0.0f, u) / (land * land)), 0};
    const float v = (u - land) / 0.25f;  // one small bounce
    return {0, v < 1 ? -10 * v * (1 - v) : 0, 0};
  }

  // Paints look(u, v), given from the centre of the piece, u to the right.
  template <class Look>
  static void Piece(Frame *f, cv::Point2f at, float reach, Place p, Look look) {
    at += cv::Point2f(p.dx, p.dy);
    const float c = cosf(p.turn), s = sinf(p.turn);
    for (int y = std::max(0, int(at.y - reach)); y <= std::min(H - 1, int(at.y + reach) + 1); ++y)
      for (int x = std::max(0, int(at.x - reach)); x <= std::min(W - 1, int(at.x + reach) + 1); ++x) {
        Px sum = {0, 0, 0};
        int in = 0;
        for (int k = 0; k < 4; ++k) {
          const float dx = x + (k % 2 - 0.5f) / 2 - at.x, dy = y + (k / 2 - 0.5f) / 2 - at.y;
          Px col;
          if (!look(c * dx + s * dy, c * dy - s * dx, &col)) continue;
          sum = {sum.r + col.r, sum.g + col.g, sum.b + col.b};
          ++in;
        }
        if (in) f->Put(x, y, {sum.r / in, sum.g / in, sum.b / in}, in / 4.0f);
      }
  }

  // A bone of the given length, two knobs at each end.
  static void Bone(Frame *f, cv::Point2f at, int length, bool upright, Place p) {
    const float half = (length - 1) / 2.0f;
    Piece(f, at, half + 3, p, [=](float u, float v, Px *col) {
      const float along = upright ? v : u;
      const int across = abs(int(lroundf(upright ? u : v))), end = lroundf(half - fabsf(along));
      if (end < 0 || across > 1 || (end == 0 && across == 0) || (end > 1 && across > 0)) return false;
      *col = end > 1 ? Px{190, 172, 130} : Px{240, 230, 200};
      return true;
    });
  }

  static void Skull(Frame *f, int left, int seed, Place p, double t) {
    // Now and then it looks aside, and its teeth chatter
    const double w = t / 5 + seed * 0.37, k = w - floor(w);
    const int look = k > 0.55 && k < 0.7 ? 1 : k > 0.75 && k < 0.9 ? -1 : 0;
    const int jaw = k < 0.2 ? int(k * 40) % 2 : 0;
    Piece(f, {left + 6.0f, 15}, 18, p, [=](float u, float v, Px *col) {
      const int x = lroundf(u) + 6, y = lroundf(v + 11);
      if (x < 0 || x > 12 || y < 0) return false;
      char ch = '.';
      if (y < kJawRow) ch = kZero[y][x];
      if (y - jaw >= kJawRow && y - jaw < kZeroRows) ch = kZero[y - jaw][x];
      if (y > 7 && y < 11 && ch != '#') {  // the pupils
        const int e = x - look;
        ch = y == 9 && (e == 3 || e == 9) ? 'e' : '.';
      }
      if (ch == '.') return false;
      *col = ch == 'e' ? Px{255, 20, 0} : Px{225, 215, 185};
      return true;
    });
  }

  static void Digit(Frame *f, char c, int left, int place, float age, bool out, double t) {
    if (c < '0' || c > '9') return;
    if (c == '0') {
      Skull(f, left, place, Fall(age, place + 1, out), t);
      return;
    }
    // Bones: top, top left, top right, middle, bottom left, bottom right, bottom
    static const uint8_t kBones[10] = {0,         0b0010010, 0b1011101, 0b1011011, 0b0111010,
                                       0b1101011, 0b1101111, 0b1010010, 0b1111111, 0b1111011};
    static const struct { float x, y; bool upright; } kAt[7] = {
        {6, 4, false}, {1, 9.5f, true},   {11, 9.5f, true}, {6, 15, false},
        {1, 20.5f, true}, {11, 20.5f, true}, {6, 26, false}};
    for (int b = 0; b < 7; ++b)
      if (kBones[c - '0'] >> (6 - b) & 1)
        Bone(f, {left + (c == '1' ? 6 : kAt[b].x), kAt[b].y}, kAt[b].upright ? 10 : 7, kAt[b].upright,
             Fall(age, place * 7 + b + 5, out));
  }

  char shown_[4] = {' ', ' ', ' ', ' '}, before_[4] = {' ', ' ', ' ', ' '};
  double changed_[4] = {};
};

// --- Main ----------------------------------------------------------------------------

enum class Phase { kIdle, kCount, kShow, kUnclear, kReveal, kReact, kScore, kFinal };

static void Usage(const char *prog) {
  fprintf(stderr,
          "usage: %s [options]\n"
          "  -w <points>  points needed to win the match, 1..9 (default 5)\n"
          "  -R <0|1>     the camera is mounted upside down (default 1)\n"
          "  -m <dir>     hand models, see get-models.sh (default models)\n"
          "  -f <fps>     panel frames per second (default 40)\n"
          "  -D           demo: no camera, plays by itself\n"
          "  -v           print the moves and what the camera sees\n",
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
  int goal = 5;
  int opt;
  while ((opt = getopt(argc, argv, "w:R:m:f:Dvh")) != -1) {
    switch (opt) {
      case 'w': goal = std::clamp(atoi(optarg), 1, 9); break;
      case 'R': rotate = atoi(optarg) != 0; break;
      case 'm': model_dir = optarg; break;
      case 'f': fps = std::clamp(float(atof(optarg)), 10.0f, 120.0f); break;
      case 'D': demo = true; break;
      case 'v': verbose = true; break;
      default: Usage(argv[0]); return 1;
    }
  }

  // What the camera last saw. looks counts them, same how many in a row showed
  // the same move.
  struct View {
    Hand hand = {};
    Move move = Move::kNone;
    int same = 0;
    double at = -100, since = -100;  // last seen, first seen without a break
  };
  std::mutex mu;
  View latest;

  GestureDetector camera(0.02f, rotate, false);
  camera.follow = true;
  camera.on_hands = [&](const std::vector<HandReader::Seen> &hands, Gesture) {
    if (hands.empty()) return;
    // With several hands, the biggest one plays
    const HandReader::Seen *h = &hands[0];
    for (const HandReader::Seen &o : hands)
      if (cv::norm(o.points[9] - o.points[0]) > cv::norm(h->points[9] - h->points[0])) h = &o;
    const Move move = ToMove(h->reach);
    if (verbose)
      fprintf(stderr, "seen: %s (fingers %.2f %.2f %.2f %.2f)\n", kMoveNames[int(move)],
              h->reach[0], h->reach[1], h->reach[2], h->reach[3]);
    const double now = Now();
    std::lock_guard<std::mutex> l(mu);
    if (now - latest.at > 1) latest.since = now;
    latest.same = move == latest.move ? latest.same + 1 : 1;
    latest.move = move;
    latest.at = now;
    std::copy(h->points, h->points + 21, latest.hand.begin());
  };
  if (!demo && !camera.Start(model_dir)) {
    fprintf(stderr, "Couldn't start the camera: running as a demo instead\n");
    demo = true;
  }

  RGBMatrix *matrix = RGBMatrix::CreateFromOptions(matrix_options, runtime_opt);
  if (matrix == nullptr) return 1;
  signal(SIGTERM, InterruptHandler);
  signal(SIGINT, InterruptHandler);

  std::random_device seed;
  std::mt19937 rng(seed());
  std::uniform_real_distribution<float> uni(0.0f, 1.0f);
  auto any_move = [&] { return Move(1 + rng() % 3); };
  FrameCanvas *canvas = matrix->CreateFrameCanvas();
  Frame frame;

  const Px kMine = {40, 140, 255}, kTheirs = {255, 40, 20}, kWin = {40, 255, 80};
  const Px kGold = {255, 190, 20}, kWhite = {255, 255, 255};
  const HandColors kBones = {{225, 215, 185}, {225, 215, 185}, {255, 60, 30}};
  Fitter my_fit, their_fit;
  my_fit.top = their_fit.top = 6;

  struct Spark { float x, y, vx, vy, life; Px col; };
  std::vector<Spark> sparks;
  auto burst = [&](float x, float y, Px col, int n) {
    for (int i = 0; i < n; ++i) {
      const float a = uni(rng) * 6.2832f, v = 8 + 26 * uni(rng);
      sparks.push_back({x, y, cosf(a) * v, sinf(a) * v - 8, 1, Mix(col, kWhite, 0.4f * uni(rng))});
    }
  };

  Phase phase = Phase::kIdle;
  double phase_at = Now(), last = phase_at, left_at = -100;
  int mine = 0, theirs = 0, result = 0, unclear = 0;
  Move my_move = Move::kNone, their_move = Move::kRock, demo_move = Move::kRock;
  Hand my_hand = WavingHand(0);
  BoneClock bone_clock;
  bool stamped = false;  // has the result of this reveal been shown?
  auto go_to = [&](Phase p, double t) {
    phase = p;
    phase_at = t;
    stamped = false;
    if (p == Phase::kIdle) bone_clock.Restart();
  };

  while (!interrupted) {
    const double t = Now();
    const float dt = std::min(0.1f, float(t - last));
    last = t;
    float p = float(t - phase_at);  // seconds in this phase

    View view;
    if (demo) {
      view.at = t;
      view.since = -100;
      view.same = 9;
      view.move = phase == Phase::kShow && p > 0.3f ? demo_move : Move::kRock;
      view.hand = MoveHand(view.move, t);
      if (phase == Phase::kCount)
        for (cv::Point2f &q : view.hand) q.y += 25 * fabsf(sinf(p * 4.19f));
    } else {
      std::lock_guard<std::mutex> l(mu);
      view = latest;
    }
    const bool here = t - view.at < 0.7;
    if (here && phase != Phase::kReveal)  // glide between looks; frozen once played
      for (int i = 0; i < 21; ++i) my_hand[i] += (view.hand[i] - my_hand[i]) * (1 - expf(-18 * dt));

    // --- What happens next
    const float kBeat = 0.75f;
    switch (phase) {
      case Phase::kIdle:
        if (here && t - view.since > 0.8 && p > 1) {
          if (t - left_at > 30) mine = theirs = 0;  // somebody else, probably
          unclear = 0;
          go_to(Phase::kCount, t);
        }
        break;
      case Phase::kCount:
        if (p >= 3 * kBeat) {
          their_move = any_move();  // before looking at the player's hand
          demo_move = any_move();
          go_to(Phase::kShow, t);
        }
        break;
      case Phase::kShow:
        // Leave time to open the hand: a fist right after GO! may not be a rock
        if (p > 1.0f && here && view.same >= 2 && view.move != Move::kNone) {
          my_move = view.move;
          my_hand = view.hand;
          result = Winner(my_move, their_move);
          unclear = 0;
          if (verbose)
            fprintf(stderr, "played: %s against %s: %s\n", kMoveNames[int(my_move)],
                    kMoveNames[int(their_move)], result > 0 ? "won" : result < 0 ? "lost" : "draw");
          go_to(Phase::kReveal, t);
        } else if (p > 2.6f) {
          ++unclear;
          go_to(Phase::kUnclear, t);
        }
        break;
      case Phase::kUnclear:
        if (p > 1.3f) {
          if (here && unclear < 4) {
            go_to(Phase::kCount, t);
          } else {
            left_at = t;
            go_to(Phase::kIdle, t);
          }
        }
        break;
      case Phase::kReveal:
        if (!stamped && p > 0.7f) {
          stamped = true;
          if (result > 0) burst(16, 18, kWin, 30);
          if (result < 0) burst(48, 18, kTheirs, 30);
        }
        if (p > 2.1f) go_to(Phase::kReact, t);
        break;
      case Phase::kReact:
        if (p > 1.6f) go_to(Phase::kScore, t);
        break;
      case Phase::kScore:
        if (!stamped && p > 0.5f) {
          stamped = true;
          if (result > 0) ++mine;
          if (result < 0) ++theirs;
          if (result) burst(result > 0 ? 14 : 50, 16, result > 0 ? kMine : kTheirs, 20);
        }
        if (p > 1.9f) {
          if (mine >= goal || theirs >= goal) {
            go_to(Phase::kFinal, t);
          } else if (here || demo) {
            go_to(Phase::kCount, t);
          } else {
            left_at = t;
            go_to(Phase::kIdle, t);
          }
        }
        break;
      case Phase::kFinal:
        if (p > 6) {
          mine = theirs = 0;
          go_to(Phase::kIdle, t);
        }
        break;
    }
    p = float(t - phase_at);

    // --- Drawing
    frame.Clear();
    char b[16];
    auto small_scores = [&] {
      snprintf(b, sizeof(b), "%d", mine);
      Text(&frame, 1, 0, 1, b, kMine);
      snprintf(b, sizeof(b), "%d", theirs);
      Text(&frame, 60, 0, 1, b, kTheirs);
    };
    // The skull on the right, its neck at row 27
    auto skull = [&](float x, float y, float tilt, float jaw, float alpha) {
      DrawSkull(&frame, {x, y}, tilt, 1.0f, jaw, alpha);
    };
    auto my_side = [&](float alpha, HandColors colors) {
      my_fit.Update(my_hand, nullptr, dt, 0, 28);
      DrawHand(&frame, my_fit, my_hand, Pose::kOther, 0, t, alpha, colors);
    };

    switch (phase) {
      case Phase::kIdle:
        bone_clock.Draw(&frame, t);
        break;
      case Phase::kCount: {
        small_scores();
        const float k = fmodf(p, kBeat) / kBeat;  // the head nods on each beat
        if (here) my_side(1, HandColors());
        skull(49, 25 + 3 * sinf(std::min(1.0f, k * 2) * 3.1416f), 0, 0.5f, 1);
        snprintf(b, sizeof(b), "%d", 3 - std::min(2, int(p / kBeat)));
        Centred(&frame, 32, 11, 2, b, Mix(kGold, kWhite, 1 - k), 1 - 0.6f * k);
        break;
      }
      case Phase::kShow:
        small_scores();
        if (here) my_side(1, HandColors());
        skull(49, 25, 0.06f * sinf(t * 40), 2.5f, 1);
        if (p < 0.9f)
          Centred(&frame, 32, 11, p < 0.12f ? 1 : 2, "GO!", kWin);
        else if (fmodf(p, 0.4f) < 0.25f)
          Centred(&frame, 32, 13, 1, "...", kWhite);
        break;
      case Phase::kUnclear:
        small_scores();
        skull(49, 26, 0.3f, 0.5f, 1);
        Centred(&frame, 16, 9, 3, "?", kGold);
        break;
      case Phase::kReveal: {
        small_scores();
        const float done = std::clamp((p - 0.7f) * 4, 0.0f, 1.0f);
        const float shake = done > 0 && p < 1.3f ? 1.5f * sinf(p * 70) * (1.3f - p) : 0;
        HandColors me, them = kBones;
        const float glow = 0.5f + 0.5f * sinf(p * 12);
        auto paint = [&](HandColors *c, bool won) {
          const Px to = won ? Mix(kWin, kWhite, 0.5f * glow) : Px{90, 0, 0};
          c->finger = Mix(c->finger, to, done);
          c->thumb = Mix(c->thumb, to, done);
          c->tip = Mix(c->tip, to, done);
        };
        if (result) {
          paint(&me, result > 0);
          paint(&them, result < 0);
        }
        Hand mh = my_hand, th = MoveHand(their_move, 0);
        for (cv::Point2f &q : result > 0 ? th : mh)
          if (result) q.x += 8 * shake;
        my_fit.Update(my_hand, nullptr, dt, 0, 29);
        DrawHand(&frame, my_fit, mh, Pose::kOther, 0, t, 1, me);
        if (p < 0.05f) their_fit.Reset();
        their_fit.Update(MoveHand(their_move, 0), nullptr, dt, 35, 64);
        DrawHand(&frame, their_fit, th, Pose::kOther, 0, t, std::min(1.0f, p * 6), them);
        if (done > 0)
          Centred(&frame, 32, 13, 1, result > 0 ? ">" : result < 0 ? "<" : "=", kGold, done);
        break;
      }
      case Phase::kReact:
        small_scores();
        if (result > 0) {  // it loses its head
          const float fall = std::max(0.0f, p - 0.25f);
          frame.Line({31.5f, 25}, {31.5f, H}, {225, 215, 185}, 1);
          skull(31.5f + 16 * fall, 25 - 22 * fall + 45 * fall * fall, 4.5f * fall, 2.5f, 1);
        } else if (result < 0) {  // it laughs
          const float ha = fabsf(sinf(p * 11));
          skull(31.5f, 27 - 2 * ha, 0.12f * sinf(p * 5), 3 * ha, 1);
          if (p > 0.2f) Text(&frame, 4, 12, 1, "HA", kGold, ha);
          if (p > 0.5f) Text(&frame, 53, 17, 1, "HA", kGold, 1 - ha);
        } else {  // it shakes its head
          skull(31.5f + 3 * sinf(p * 9), 27, 0.1f * sinf(p * 9), 0.3f, 1);
          Text(&frame, 8, 12, 2, "=", kGold);
          Text(&frame, 51, 12, 2, "=", kGold);
        }
        break;
      case Phase::kScore: {
        const float pop = stamped ? std::max(0.0f, 1 - (p - 0.5f) * 2) : 0;
        snprintf(b, sizeof(b), "%d", mine);
        Centred(&frame, 14, 5 - (result > 0 ? 3 * pop : 0), 4, b,
                Mix(kMine, kWhite, result > 0 ? pop : 0));
        snprintf(b, sizeof(b), "%d", theirs);
        Centred(&frame, 50, 5 - (result < 0 ? 3 * pop : 0), 4, b,
                Mix(kTheirs, kWhite, result < 0 ? pop : 0));
        Centred(&frame, 32, 10, 2, "-", {120, 120, 120});
        for (int i = 0; i < goal; ++i) {  // points still to win, as dots
          frame.Put(14 - goal + 2 * i, 29, i < mine ? kMine : Px{35, 35, 45}, 1);
          frame.Put(50 - goal + 2 * i, 29, i < theirs ? kTheirs : Px{45, 35, 35}, 1);
        }
        break;
      }
      case Phase::kFinal:
        if (mine >= goal) {
          const char *word = "BRAVO!";
          for (int i = 0; word[i]; ++i) {
            const char c[2] = {word[i], 0};
            Text(&frame, 9 + 8 * i, 7 + 2.5f * sinf(t * 6 - i * 0.8f), 2, c, Rainbow(i * 0.13 - t * 0.7));
          }
          if (uni(rng) < 5 * dt) burst(uni(rng) * W, uni(rng) * 18, Rainbow(uni(rng)), 14);
        } else {
          const float ha = fabsf(sinf(p * 9));
          for (int y = 16; y < H; ++y)
            frame.Line({0, float(y)}, {W - 1.0f, float(y)}, {110, 0, 0}, (y - 15) / 24.0f);
          skull(31.5f, 25 - 2 * ha, 0.25f * sinf(p * 3), 3.5f * ha, 1);
          Text(&frame, 3, 6 + 2 * ha, 2, "HA", kGold);
          Text(&frame, 47, 8 - 2 * ha, 2, "HA", kGold);
        }
        snprintf(b, sizeof(b), "%d-%d", mine, theirs);
        Centred(&frame, 32, 27, 1, b, kWhite);
        break;
    }

    for (Spark &s : sparks) {
      s.x += s.vx * dt;
      s.y += s.vy * dt;
      s.vy += 45 * dt;
      s.life -= 1.3f * dt;
      if (s.life > 0) frame.Dot({s.x, s.y}, s.col, s.life);
    }
    sparks.erase(std::remove_if(sparks.begin(), sparks.end(),
                                [](const Spark &s) { return s.life <= 0 || s.y > H + 2; }),
                 sparks.end());

    frame.Show(canvas);
    canvas = matrix->SwapOnVSync(canvas);
    const double spare = 1.0 / fps - (Now() - t);
    if (spare > 0) usleep(int(spare * 1e6));
  }

  matrix->Clear();
  delete matrix;
  _exit(0);  // not a return: the camera threads still use the detector
}
