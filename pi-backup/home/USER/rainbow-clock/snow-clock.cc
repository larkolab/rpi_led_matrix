// Christmas snow clock for a 64x32 RGB matrix (hzeller/rpi-rgb-led-matrix).
//
// A night scene: snow falls in three depth layers and sways in the wind,
// piles up on the digits and on a snowbank that slowly grows, while a small
// log fire burns in the bottom-left corner (warming the snow around it and
// melting the flakes that fall into it) and a little Christmas tree twinkles
// in the bottom-right corner.
//
// At each minute change a gust of wind blows the snow off the digits before
// the new time appears. Every 15 minutes Santa's sleigh crosses the sky
// behind the clock, at a slightly different height each time; now and then
// it dives into the fireplace instead, crashes with a small explosion, and a
// tiny Santa on fire runs off to the right. A
// snowman is built in the middle over 10 minutes and blown apart by the gust
// of every 10th minute.
//
// With -M the scene reacts to hands in front of the Pi camera (see
// hand-gestures.h): thumb down makes Santa come and crash, a wave raises a
// burst of wind, and thumb up gives the reindeer a noisy case of rainbow gas.
//
// Usage: ./snow-clock [-t fmt] [-F font.bdf] [-C r,g,b] [-y top] [-n density]
//                     [-w wind] [-f fps] [-D seconds] [-S seconds] [-K chance]
//                     [-M] [-R 0|1] [-m dir] [-T fraction] [-E seconds] [-v]
//                     [--led-... options]

#include "led-matrix.h"
#include "graphics.h"
#include "hand-gestures.h"

#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <random>
#include <vector>

using namespace rgb_matrix;

static volatile bool interrupted = false;
static void InterruptHandler(int) { interrupted = true; }

// ---------------------------------------------------------------------------
// Small helpers

struct Px { float r, g, b; };

// Float frame buffer, so layers can be blended before going to the panel.
class Frame {
 public:
  Frame(int w, int h) : w_(w), h_(h), p_(w * h) {}
  bool In(int x, int y) const { return x >= 0 && x < w_ && y >= 0 && y < h_; }
  void Set(int x, int y, Px c) { if (In(x, y)) p_[y * w_ + x] = c; }
  void Add(int x, int y, Px c, float k = 1.0f) {
    if (!In(x, y)) return;
    Px &d = p_[y * w_ + x];
    d.r += c.r * k; d.g += c.g * k; d.b += c.b * k;
  }
  void Mix(int x, int y, Px c, float a) {  // alpha blend
    if (!In(x, y)) return;
    Px &d = p_[y * w_ + x];
    d.r += (c.r - d.r) * a; d.g += (c.g - d.g) * a; d.b += (c.b - d.b) * a;
  }
  void Lighten(int x, int y, Px c) {  // per-channel max
    if (!In(x, y)) return;
    Px &d = p_[y * w_ + x];
    d.r = std::max(d.r, c.r); d.g = std::max(d.g, c.g); d.b = std::max(d.b, c.b);
  }
  void Show(FrameCanvas *canvas) const {
    for (int y = 0; y < h_; ++y)
      for (int x = 0; x < w_; ++x) {
        const Px &c = p_[y * w_ + x];
        canvas->SetPixel(x, y, std::clamp(c.r, 0.0f, 255.0f),
                         std::clamp(c.g, 0.0f, 255.0f),
                         std::clamp(c.b, 0.0f, 255.0f));
      }
  }

 private:
  int w_, h_;
  std::vector<Px> p_;
};

// Canvas that records which pixels a text draw touched.
class MaskCanvas : public Canvas {
 public:
  MaskCanvas(int w, int h) : w_(w), h_(h), mask_(w * h, 0) {}
  int width() const override { return w_; }
  int height() const override { return h_; }
  void SetPixel(int x, int y, uint8_t, uint8_t, uint8_t) override {
    if (x >= 0 && x < w_ && y >= 0 && y < h_) mask_[y * w_ + x] = 1;
  }
  void Clear() override { std::fill(mask_.begin(), mask_.end(), 0); }
  void Fill(uint8_t, uint8_t, uint8_t) override {
    std::fill(mask_.begin(), mask_.end(), 1);
  }
  const std::vector<uint8_t> &mask() const { return mask_; }

 private:
  int w_, h_;
  std::vector<uint8_t> mask_;
};

static int TextWidth(const Font &font, const char *text) {
  int w = 0;
  for (const char *p = text; *p; ++p) w += font.CharacterWidth(*p);
  return w;
}

// Heat 0..1 -> fire colour (same ramp as the fire clock).
static Px FireColor(float t) {
  static const float pos[5] = {0.0f, 0.2f, 0.45f, 0.75f, 1.0f};
  static const float col[5][3] = {{0, 0, 0}, {0.55f, 0, 0.02f}, {1, 0.18f, 0},
                                  {1, 0.85f, 0}, {1, 1, 0.65f}};
  t = std::clamp(t, 0.0f, 1.0f);
  int s = 0;
  while (s < 3 && t > pos[s + 1]) ++s;
  float k = (t - pos[s]) / (pos[s + 1] - pos[s]);
  if (s == 0) k *= k;
  return {255 * (col[s][0] + (col[s + 1][0] - col[s][0]) * k),
          255 * (col[s][1] + (col[s + 1][1] - col[s][1]) * k),
          255 * (col[s][2] + (col[s + 1][2] - col[s][2]) * k)};
}

// ---------------------------------------------------------------------------
// Pixel art

// Christmas tree, bottom-right corner. '*' star, '^' branches, '#' trunk.
static const char *kTree[] = {
  "     *     ",
  "     ^     ",
  "    ^^^    ",
  "   ^^^^^   ",
  "    ^^^    ",
  "   ^^^^^   ",
  "  ^^^^^^^  ",
  "   ^^^^^   ",
  "  ^^^^^^^  ",
  " ^^^^^^^^^ ",
  "^^^^^^^^^^^",
  "     #     ",
};
static const int kTreeW = 11, kTreeH = 12;

// Snowman, bottom middle. o snow, e coal eyes, b coal buttons, c carrot,
// s scarf, a stick arms, h hat, H hat brim.
static const char *kSnowman[] = {
  "    hhh    ",
  "   HHHHH   ",
  "   oeoeo   ",
  "   oocco   ",
  "   ooooo   ",
  "   sssss   ",
  "a ooobooo a",
  " aoooboooa ",
  "  ooooooo  ",
  " ooooooooo ",
  " ooooooooo ",
  "  ooooooo  ",
};
static const int kSnowmanW = 11, kSnowmanH = 12;
// Details appear one group at a time once the snow is built.
static const char *kSnowmanDeco[] = {"b", "a", "s", "e", "c", "hH"};
static const int kNumDeco = 6;

// Tiny Santa running right, two leg frames. W white, r red, s skin,
// k belt, b boots.
static const char *kSantaRun[2][6] = {
  {"Wr.", "rrr", ".ss", "rWr", "rkr", "b.b"},
  {"Wr.", "rrr", ".ss", "rWr", "rkr", ".b."},
};
static const int kSantaW = 3, kSantaH = 6;

static Px SantaColor(char c) {
  switch (c) {
    case 'W': return {240, 240, 240};
    case 'r': return {220, 0, 0};
    case 's': return {255, 170, 130};
    case 'k': return {45, 30, 20};
    case 'b': return {80, 45, 25};
    default:  return {0, 0, 0};
  }
}

static Px SnowmanColor(char c) {
  switch (c) {
    case 'e': case 'b': case 'O': return {15, 15, 20};
    case 'c': return {255, 110, 0};
    case 's': return {220, 0, 0};
    case 'a': return {120, 65, 20};
    case 'h': return {50, 45, 65};
    case 'H': return {70, 65, 85};
    default:  return {235, 240, 252};
  }
}

// Santa's sleigh flying left. A antlers, B reindeer, N red nose, ~ reins,
// h hat, W white trim, S Santa, R sleigh, G gold runners.
static const char *kSleigh[] = {
  "A.A.....A.A............",
  ".A.......A........hW...",
  "NBBB....BBB.......SSS..",
  "..BBBB~~~~BBBB~~RRRRRRR",
  "..B..B....B..B...RRRRR.",
  "................GGGGGGG",
};
static const int kSleighW = 23, kSleighH = 6;


static Px SleighColor(char c) {
  switch (c) {
    case 'A': return {150, 95, 40};
    case 'B': return {120, 65, 25};
    case 'N': return {255, 20, 0};
    case '~': return {110, 110, 110};
    case 'h': return {230, 0, 0};
    case 'W': return {240, 240, 240};
    case 'S': return {210, 0, 0};
    case 'R': return {190, 10, 10};
    case 'G': return {235, 175, 0};
    default:  return {0, 0, 0};
  }
}

// Letters for the rude noise, 3x5, one bit per pixel from the top left.
static const struct { char c; uint16_t bits; } kTiny[] = {
  {'P', 0b110101110100100},
  {'R', 0b110101110101101},
  {'T', 0b111010010010010},
  {'!', 0b010010010000010},
};
static const Px kRainbow[] = {{255, 0, 0},   {255, 110, 0}, {255, 220, 0},
                              {0, 200, 30},  {0, 90, 255},  {150, 0, 220}};

// ---------------------------------------------------------------------------

struct Flake { float x, y, vy, phase; int layer; };   // layer 0 far .. 2 near
struct Bit { float x, y, vx, vy, life; };              // blown snow, steam, sparkles
struct Piece { float x, y, vx, vy, life; Px col; };    // bits of a blown snowman

static void Usage(const char *prog) {
  fprintf(stderr,
          "usage: %s [options]\n"
          "  -t <fmt>        time format, strftime (default %%H:%%M)\n"
          "  -F <font.bdf>   clock font (default ../rpi-rgb-led-matrix/fonts/9x18B.bdf)\n"
          "  -C <r,g,b>      clock colour (default 190,220,255, icy white)\n"
          "  -y <row>        clock top row (default 1)\n"
          "  -n <density>    amount of snow, 0.2..3 (default 1)\n"
          "  -w <wind>       wind strength 0..2 (default 1)\n"
          "  -f <fps>        frames per second (default 30)\n"
          "  -D <seconds>    demo: gust + sleigh every N seconds (default off)\n"
          "                  (normally the sleigh comes every 15 minutes)\n"
          "  -S <seconds>    snowman build time before it is blown away (default 600)\n"
          "  -K <chance>     chance that a sleigh crashes into the fire, 0..1 (default 0.25)\n"
          "  -M              react to hands in front of the Pi camera: thumb down, thumb up, wave\n"
          "  -R <0|1>        the camera is mounted upside down (default 1)\n"
          "  -m <dir>        hand models, see get-models.sh (default models)\n"
          "  -T <fraction>   part of the picture that must move to count as a wave (default 0.02)\n"
          "  -E <seconds>    demo: play the three gesture reactions in turn (default off)\n"
          "  -v              print motion levels and what the camera sees\n",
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

  const char *time_fmt = "%H:%M";
  const char *font_file = "../rpi-rgb-led-matrix/fonts/9x18B.bdf";
  Px clock_col = {190, 220, 255};
  int clock_top = 1;
  float density = 1.0f, wind_strength = 1.0f, fps = 30;
  int demo_secs = 0;
  int snowman_secs = 600;
  float crash_chance = 0.25f;
  bool use_camera = false, verbose = false, rotate_camera = true;
  const char *model_dir = "models";
  float wave_threshold = 0.02f;
  int react_secs = 0;
  int opt;
  while ((opt = getopt(argc, argv, "t:F:C:y:n:w:f:D:S:K:MR:m:T:E:vh")) != -1) {
    switch (opt) {
      case 't': time_fmt = optarg; break;
      case 'F': font_file = optarg; break;
      case 'C': {
        int r, g, b;
        if (sscanf(optarg, "%d,%d,%d", &r, &g, &b) != 3) {
          fprintf(stderr, "-C expects r,g,b\n");
          return 1;
        }
        clock_col = {float(r), float(g), float(b)};
        break;
      }
      case 'y': clock_top = atoi(optarg); break;
      case 'n': density = atof(optarg); break;
      case 'w': wind_strength = atof(optarg); break;
      case 'f': fps = atof(optarg); break;
      case 'D': demo_secs = atoi(optarg); break;
      case 'S': snowman_secs = std::max(20, atoi(optarg)); break;
      case 'K': crash_chance = std::clamp(float(atof(optarg)), 0.0f, 1.0f); break;
      case 'M': use_camera = true; break;
      case 'R': rotate_camera = atoi(optarg) != 0; break;
      case 'm': model_dir = optarg; break;
      case 'E': react_secs = atoi(optarg); break;
      case 'T': wave_threshold = std::clamp(float(atof(optarg)), 0.01f, 0.8f); break;
      case 'v': verbose = true; break;
      default: Usage(argv[0]); return 1;
    }
  }
  density = std::clamp(density, 0.2f, 3.0f);
  wind_strength = std::clamp(wind_strength, 0.0f, 2.0f);
  fps = std::clamp(fps, 5.0f, 120.0f);

  Font font;
  if (!font.LoadFont(font_file)) {
    fprintf(stderr, "Couldn't load font '%s'\n", font_file);
    return 1;
  }

  GestureDetector camera(wave_threshold, rotate_camera, verbose);
  if (use_camera && !camera.Start(model_dir)) {
    fprintf(stderr, "Couldn't start the camera; continuing without gestures\n");
    use_camera = false;
  }

  RGBMatrix *matrix = RGBMatrix::CreateFromOptions(matrix_options, runtime_opt);
  if (matrix == nullptr) return 1;
  signal(SIGTERM, InterruptHandler);
  signal(SIGINT, InterruptHandler);

  const int W = matrix->width(), H = matrix->height();
  std::mt19937 rng(time(nullptr));
  std::uniform_real_distribution<float> uni(0.0f, 1.0f);
  auto wrapx = [W](int x) { return ((x % W) + W) % W; };

  // --- Scene layout -------------------------------------------------------
  // Fire: bottom-left. Logs on rows H-3..H-2, hearth stones on row H-1,
  // flames above the logs.
  const int kFireW = 12, kFireH = 13;
  const int fire_top = H - 3 - kFireH;   // first flame row
  const float fire_cx = 6, fire_cy = H - 6;
  // Tree: bottom-right, trunk on row H-2.
  const int tree_x0 = W - kTreeW, tree_y0 = H - 1 - kTreeH;
  // Snowman: centred, standing in the snow with its base on row H-2.
  const int sm_x0 = (W - kSnowmanW) / 2, sm_y0 = H - 1 - kSnowmanH;

  std::vector<uint8_t> tree_mask(W * H, 0);
  struct Light { int x, y; Px col; float phase, speed; };
  std::vector<Light> lights;
  const Px kLightCols[] = {{255, 0, 0}, {255, 160, 0}, {0, 90, 255}, {255, 0, 170},
                           {255, 255, 255}};
  for (int ty = 0; ty < kTreeH; ++ty)
    for (int tx = 0; tx < kTreeW; ++tx) {
      const char c = kTree[ty][tx];
      if (c == ' ') continue;
      const int x = tree_x0 + tx, y = tree_y0 + ty;
      if (x < 0 || x >= W || y < 0 || y >= H) continue;
      tree_mask[y * W + x] = 1;
      if (c == '^' && ty >= 2 && (tx + 2 * ty) % 4 == 0)
        lights.push_back({x, y, kLightCols[lights.size() % 5], uni(rng) * 6.3f,
                          1.5f + uni(rng) * 2.0f});
    }

  // Stars in the upper sky.
  struct Star { int x, y; float phase, speed; };
  std::vector<Star> stars;
  for (int i = 0; i < 14; ++i)
    stars.push_back({int(uni(rng) * W), int(uni(rng) * (H / 2 - 2)),
                     uni(rng) * 6.3f, 0.8f + uni(rng) * 2.0f});

  // --- Clock --------------------------------------------------------------
  MaskCanvas text(W, H);
  auto render_text = [&](const char *str) {
    text.Clear();
    const Color unused(255, 255, 255);
    DrawText(&text, font, (W - TextWidth(font, str)) / 2,
             clock_top + font.baseline(), unused, nullptr, str);
  };
  char clock_str[64] = "", shown_str[64] = "";
  float appear = 1.0f;

  // --- Snow ---------------------------------------------------------------
  // settled[i]: depth of snow resting at pixel i (0 = none). base[i]: what
  // the pile sits on, 1 = digits, 2 = tree.
  std::vector<uint8_t> settled(W * H, 0), base(W * H, 0);
  const uint8_t kMaxDepth[4] = {0, 2, 1, 1};  // digits: 2 deep, tree/snowman: 1
  // Snowman build order: snow pixels bottom-up (the hat and the arms aren't
  // snow), then the detail groups. sm_mask = what is built so far.
  struct SmPx { int x, y; char c; };
  std::vector<SmPx> sm_snow;
  std::vector<std::vector<SmPx>> sm_deco(kNumDeco);
  for (int r = kSnowmanH - 1; r >= 0; --r)
    for (int c = 0; c < kSnowmanW; ++c) {
      const char ch = kSnowman[r][c];
      if (ch == ' ') continue;
      const SmPx px{sm_x0 + c, sm_y0 + r, ch};
      if (ch != 'a' && ch != 'h' && ch != 'H') sm_snow.push_back(px);
      for (int g = 0; g < kNumDeco; ++g)
        if (strchr(kSnowmanDeco[g], ch)) sm_deco[g].push_back(px);
    }
  std::vector<uint8_t> sm_mask(W * H, 0);
  std::vector<Px> sm_col(W * H);
  std::vector<float> sm_alpha(W * H, 0.0f);
  long sm_cycle = -1;
  std::vector<Piece> pieces;
  std::vector<float> ground(W, 1.0f);       // snowbank height per column
  for (int x = 0; x < kFireW; ++x) ground[x] = 0;  // hearth: no snow
  auto ground_h = [&](int x) { return int(ground[x] + 0.5f); };

  auto solid = [&](int x, int y) -> bool {
    if (y >= H) return true;
    if (y < 0) return false;
    x = wrapx(x);
    if (y >= H - ground_h(x)) return true;
    const int i = y * W + x;
    return text.mask()[i] || tree_mask[i] || settled[i] || sm_mask[i];
  };

  std::vector<Flake> flakes;
  const float kSpeedLo[3] = {0.05f, 0.11f, 0.19f}, kSpeedHi[3] = {0.09f, 0.17f, 0.30f};
  const int kCount[3] = {int(30 * density), int(20 * density), int(14 * density)};
  auto spawn = [&](Flake &f, int layer, bool anywhere) {
    f.layer = layer;
    f.x = uni(rng) * W;
    f.y = anywhere ? uni(rng) * H : -uni(rng) * 4;
    f.vy = kSpeedLo[layer] + uni(rng) * (kSpeedHi[layer] - kSpeedLo[layer]);
    f.phase = uni(rng) * 6.3f;
  };
  for (int layer = 0; layer < 3; ++layer)
    for (int i = 0; i < kCount[layer]; ++i) {
      Flake f;
      spawn(f, layer, true);
      flakes.push_back(f);
    }

  std::vector<Bit> blown, steam, sparkles;

  // --- Fire simulation (as in the fire clock, smaller) ---------------------
  std::vector<float> fheat(kFireW * (kFireH + 2), 0.0f), fnext(kFireW * kFireH);
  const int CH = kFireH * 4;
  std::vector<float> fcool(kFireW * CH);
  for (float &v : fcool) v = uni(rng);
  {
    std::vector<float> tmp(fcool.size());
    for (int pass = 0; pass < 3; ++pass) {
      for (int y = 0; y < CH; ++y)
        for (int x = 0; x < kFireW; ++x) {
          float s = 0;
          for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
              s += fcool[((y + dy + CH) % CH) * kFireW + (x + dx + kFireW) % kFireW];
          tmp[y * kFireW + x] = s / 9.0f;
        }
      fcool.swap(tmp);
    }
    auto [mn, mx] = std::minmax_element(fcool.begin(), fcool.end());
    const float lo = *mn, span = std::max(1e-6f, *mx - lo);
    for (float &v : fcool) v = (v - lo) / span;
  }
  int fscroll = 0;
  float fire_flicker = 1.0f;
  auto fire_heat_at = [&](int x, int y) -> float {
    if (x < 0 || x >= kFireW || y < fire_top || y >= fire_top + kFireH) return 0;
    return fheat[(y - fire_top) * kFireW + x];
  };

  // --- Wind, gusts, sleigh ------------------------------------------------
  // A gust builds up over 0.5 s, blows for 2 s, then calms down over ~1 s.
  float wind = 0, wind_target = 0, gust = 0, gust_peak = 0;
  int gust_frame = -1;  // frames since the gust started, -1 = calm
  int wind_timer = 0;
  float sleigh_x = 0, sleigh_y = 2, sleigh_y0 = 2, sleigh_dive_x0 = 0;
  bool sleigh_on = false, sleigh_crash = false;
  // Crash: the sleigh dives so its front reaches x=2 with its runners just
  // above the logs, then explodes; Santa climbs out of the fire and runs.
  const float kCrashX = 2, kCrashY = H - 4 - (kSleighH - 1);
  const float impact_x = 6, impact_y = H - 5;
  std::vector<Piece> crash_bits;      // sleigh pieces and fire sparks
  std::vector<Bit> santa_flames;
  int flash_frame = -1, santa_delay = -1, santa_frame = 0;
  float fire_boost = 0, santa_x = 0;
  bool santa_on = false;
  // The sleigh with gas: fart_frame counts frames since it appeared, -1 = none.
  int fart_frame = -1, loop_frame = -1, noise_frame = -1;
  float fart_x = 0, fart_y = 0;
  struct Trail { float x, y, life; };
  std::vector<Trail> rainbow;
  std::vector<Bit> gas;
  auto launch_sleigh = [&](bool force_crash) {
    if (sleigh_on || santa_on || santa_delay >= 0 || fart_frame >= 0) return;
    sleigh_crash = force_crash || uni(rng) < crash_chance;
    sleigh_dive_x0 = W;
    sleigh_y0 = sleigh_y = int(uni(rng) * (sleigh_crash ? 5 : 7));  // vary the height
    sleigh_x = W;
    sleigh_on = true;
  };
  time_t last_demo = time(nullptr);

  // Minute change: the snow on the digits blows away, new time fades in.
  auto blow_off = [&]() {
    const float dir = uni(rng) < 0.5f ? -1.0f : 1.0f;
    gust_peak = 1.8f * dir * std::max(0.4f, wind_strength);
    gust_frame = 0;
    for (int i = 0; i < W * H; ++i) {
      if (!settled[i] || base[i] != 1) continue;
      blown.push_back({float(i % W), float(i / W), dir * (0.6f + uni(rng) * 1.0f),
                       -0.25f + uni(rng) * 0.3f, 1.0f});
      settled[i] = 0;
      base[i] = 0;
    }
    appear = 0.15f;
  };

  // A wave: a much stronger gust that strips the snow off everything and
  // throws up the snowbank, with wind streaks and leaning flames and tree.
  int burst_frame = -1;
  float burst_dir = 1;
  struct Streak { float x, y, v; int len; };
  std::vector<Streak> streaks;
  auto wind_burst = [&]() {
    burst_dir = uni(rng) < 0.5f ? -1.0f : 1.0f;
    burst_frame = 0;
    gust_peak = 4.0f * burst_dir;
    gust_frame = 0;
    for (int i = 0; i < W * H; ++i) {
      if (!settled[i]) continue;
      blown.push_back({float(i % W), float(i / W), burst_dir * (0.8f + uni(rng) * 1.5f),
                       -0.4f + uni(rng) * 0.3f, 1.0f});
      settled[i] = 0;
      base[i] = 0;
    }
  };

  auto fart = [&]() {
    if (fart_frame >= 0 || santa_on || santa_delay >= 0 || (sleigh_on && sleigh_crash)) return;
    // A sleigh already in the sky is the one that gets it.
    fart_x = sleigh_on ? std::max(sleigh_x, 30.0f) : W;
    fart_y = sleigh_on ? std::clamp(sleigh_y + 10, 12.0f, 14.0f) : 13;
    sleigh_on = false;
    fart_frame = 0;
    loop_frame = noise_frame = -1;
  };

  // A thumb down: Santa comes and crashes. A sleigh already flying turns into
  // a crash dive from where it is.
  auto crash_santa = [&]() {
    if (sleigh_on && !sleigh_crash) {
      if (sleigh_x > kCrashX + 8) {  // still far enough from the fire to dive
        sleigh_crash = true;
        sleigh_y0 = sleigh_y;
        sleigh_dive_x0 = sleigh_x;
      }
    } else {
      launch_sleigh(true);
    }
  };
  time_t last_react = time(nullptr);
  int react_step = 0;

  Frame frame(W, H);
  FrameCanvas *offscreen = matrix->CreateFrameCanvas();
  const useconds_t frame_us = static_cast<useconds_t>(1e6f / fps);
  float t = 0;

  while (!interrupted) {
    t += 1.0f / fps;

    // 1. Clock ------------------------------------------------------------
    {
      time_t now = time(nullptr);
      struct tm tm;
      localtime_r(&now, &tm);
      strftime(clock_str, sizeof(clock_str), time_fmt, &tm);
      const bool first = shown_str[0] == '\0';
      if (strcmp(clock_str, shown_str) != 0) {
        strcpy(shown_str, clock_str);
        if (!first) {
          blow_off();
          if (tm.tm_min % 15 == 0) launch_sleigh(false);
        }
        render_text(clock_str);
        // Snow left resting on pixels that are no longer digits falls away.
        for (int i = 0; i < W * H; ++i)
          if (settled[i] && base[i] == 1) { settled[i] = 0; base[i] = 0; }
      } else if (demo_secs > 0 && now - last_demo >= demo_secs) {
        last_demo = now;
        blow_off();
        launch_sleigh(false);
      }
      appear = std::min(1.0f, appear + 1.0f / (0.6f * fps));
    }

    // 1a. Gestures in front of the camera (or the -E demo).
    {
      Gesture g = use_camera ? camera.Take() : Gesture::kNone;
      if (react_secs > 0 && time(nullptr) - last_react >= react_secs) {
        last_react = time(nullptr);
        const Gesture demo[] = {Gesture::kThumbDown, Gesture::kWave, Gesture::kThumbUp};
        g = demo[react_step++ % 3];
      }
      if (g == Gesture::kThumbDown) crash_santa();
      if (g == Gesture::kWave) wind_burst();
      if (g == Gesture::kThumbUp) fart();
    }

    // 1b. Snowman: how far it is built follows the clock (10 minutes by
    //     default); when a new cycle starts the gust blows it apart.
    {
      time_t now = time(nullptr);
      struct tm tm;
      localtime_r(&now, &tm);
      const long sod = tm.tm_hour * 3600L + tm.tm_min * 60L + tm.tm_sec;
      const long cycle = sod / snowman_secs;
      if (cycle != sm_cycle) {
        if (sm_cycle >= 0) {
          if (gust_frame < 0) {  // no minute gust right now: start one
            gust_peak = 1.8f * (uni(rng) < 0.5f ? -1.0f : 1.0f) * std::max(0.4f, wind_strength);
            gust_frame = 0;
          }
          const float dir = gust_peak < 0 ? -1.0f : 1.0f;
          for (int i = 0; i < W * H; ++i) {
            if (sm_alpha[i] > 0.05f)
              pieces.push_back({float(i % W), float(i / W), dir * (0.4f + uni(rng) * 1.2f),
                                -0.5f + uni(rng) * 0.4f, 1.0f, sm_col[i]});
            if (settled[i] && base[i] == 3) { settled[i] = 0; base[i] = 0; }
          }
        }
        sm_cycle = cycle;
      }
      const float p = float(sod % snowman_secs) / snowman_secs;
      std::fill(sm_alpha.begin(), sm_alpha.end(), 0.0f);
      // Snow over the first 85 % of the cycle, details over the next 12 %.
      const float snow_n = std::clamp(p / 0.85f, 0.0f, 1.0f) * sm_snow.size();
      for (size_t k = 0; k < sm_snow.size() && k < snow_n + 1; ++k) {
        const SmPx &px = sm_snow[k];
        const int i = px.y * W + px.x;
        sm_alpha[i] = std::min(1.0f, snow_n - k);
        const bool edge = px.x + 1 >= sm_x0 + kSnowmanW ||
                          kSnowman[px.y - sm_y0][px.x - sm_x0 + 1] == ' ';
        sm_col[i] = edge ? Px{195, 205, 232} : Px{235, 240, 252};
      }
      const float deco_n = std::clamp((p - 0.85f) / 0.12f, 0.0f, 1.0f) * kNumDeco;
      for (int g = 0; g < kNumDeco && g < deco_n + 1; ++g) {
        const float a = std::min(1.0f, deco_n - g);
        if (a <= 0) continue;
        for (const SmPx &px : sm_deco[g]) {
          const int i = px.y * W + px.x;
          const Px under = sm_alpha[i] > 0 ? sm_col[i] : Px{0, 0, 0};
          const Px dc = SnowmanColor(px.c);
          sm_col[i] = {under.r + (dc.r - under.r) * a, under.g + (dc.g - under.g) * a,
                       under.b + (dc.b - under.b) * a};
          sm_alpha[i] = std::max(sm_alpha[i], a);
        }
      }
      for (int i = 0; i < W * H; ++i) {
        sm_mask[i] = sm_alpha[i] > 0.5f;
        if (sm_mask[i] && settled[i] && base[i] != 3) { settled[i] = 0; base[i] = 0; }
      }
    }

    // 2. Wind: drifts toward a new random target every few seconds; gusts
    //    decay back to calm.
    if (--wind_timer <= 0) {
      wind_target = (uni(rng) - 0.5f) * 0.3f * wind_strength;
      wind_timer = int(fps * (4 + uni(rng) * 6));
    }
    wind += (wind_target - wind) * 0.01f;
    if (gust_frame >= 0) {
      const float gt = gust_frame / fps;  // seconds since the gust started
      float env;
      if (gt < 0.5f) env = gt / 0.5f;                       // build up
      else if (gt < 2.5f) env = 1.0f;                        // blow
      else env = expf(-(gt - 2.5f) * 3.0f);                 // calm down
      gust = gust_peak * env;
      if (++gust_frame > fps * 4.5f) { gust_frame = -1; gust = 0; }
    }
    const float w_now = wind + gust;
    const bool gusting = fabsf(gust) > 0.5f;

    float lean = 0;  // how far the burst bends flames and tree, -1..1
    if (burst_frame >= 0) {
      const float bt = burst_frame / fps;
      lean = burst_dir * std::clamp(std::min(bt / 0.3f, (3.5f - bt) / 0.8f), 0.0f, 1.0f);
      if (bt < 2.5f) {
        for (int i = 0; i < 2; ++i)
          if (uni(rng) < 0.6f)
            streaks.push_back({burst_dir > 0 ? -8.0f : W + 8.0f, uni(rng) * (H - 4),
                               burst_dir * (2.0f + uni(rng) * 1.5f), 3 + int(uni(rng) * 6)});
        for (int i = 0; i < 3; ++i) {  // snow torn off the snowbank
          const int x = kFireW + int(uni(rng) * (W - kFireW));
          if (ground_h(x) < 1) continue;
          blown.push_back({float(x), float(H - 1 - ground_h(x)),
                           burst_dir * (0.5f + uni(rng)), -0.3f - uni(rng) * 0.4f, 1.0f});
          ground[x] = std::max(1.0f, ground[x] - 0.15f);
        }
      }
      if (++burst_frame > fps * 3.5f) burst_frame = -1;
    }
    for (Streak &s : streaks) s.x += s.v;
    streaks.erase(std::remove_if(streaks.begin(), streaks.end(),
                                 [&](const Streak &s) { return s.x < -12 || s.x > W + 12; }),
                  streaks.end());

    // 3. Fire --------------------------------------------------------------
    for (int x = 0; x < kFireW; ++x) {
      float e = 0;
      if (x >= 2 && x <= 9) e = (0.65f + 0.35f * uni(rng)) * ((x == 2 || x == 9) ? 0.7f : 1.0f);
      if (fire_boost > 0 && x >= 1 && x <= 10) e = std::max(e, 0.6f) * (1.0f + 0.5f * fire_boost);
      fheat[kFireH * kFireW + x] = fheat[(kFireH + 1) * kFireW + x] = e;
    }
    for (int y = 0; y < kFireH; ++y) {
      const float *r1 = &fheat[(y + 1) * kFireW];
      const float *r2 = &fheat[(y + 2) * kFireW];
      const float *cr = &fcool[((y + fscroll) % CH) * kFireW];
      for (int x = 0; x < kFireW; ++x) {
        const int xl = std::max(0, x - 1), xr = std::min(kFireW - 1, x + 1);
        const float avg = (r1[xl] + r1[x] + r1[xr] + r2[x]) * 0.25f;
        fnext[y * kFireW + x] = std::max(0.0f, avg - cr[x] * 0.17f * (1.0f - 0.45f * fire_boost));
      }
    }
    std::copy(fnext.begin(), fnext.end(), fheat.begin());
    fscroll = (fscroll + 1) % CH;
    fire_flicker += ((0.75f + 0.25f * uni(rng)) - fire_flicker) * 0.3f;
    auto warmth = [&](int x, int y) {
      const float d = hypotf(x - fire_cx, (y - fire_cy) * 1.2f);
      const float w = std::max(0.0f, 1.0f - d / 20.0f);
      return w * w * fire_flicker;
    };

    // 4. Snow ---------------------------------------------------------------
    for (Flake &f : flakes) {
      const float wind_k = 0.25f + 0.375f * f.layer;  // far flakes move less
      float nx = f.x + sinf(t * 1.3f + f.phase) * 0.04f * (f.layer + 1) + w_now * wind_k;
      const float ny = f.y + f.vy;
      if (nx < 0) nx += W;
      if (nx >= W) nx -= W;

      if (f.layer == 0) {  // far layer: behind everything, never settles
        f.x = nx;
        f.y = ny;
        if (f.y >= H - ground_h(wrapx(int(f.x)))) spawn(f, 0, false);
        continue;
      }

      const int cy = int(floorf(f.y));
      int ix = wrapx(int(floorf(nx)));
      if (cy >= 0 && solid(ix, cy)) {  // drifted sideways into something
        nx = f.x;
        ix = wrapx(int(floorf(nx)));
      }
      const int ty = int(floorf(ny));

      // Flakes that reach the fire melt with a puff of steam.
      if (ix < kFireW && ty >= fire_top &&
          (ty >= H - 3 || fire_heat_at(ix, ty) > 0.12f)) {
        steam.push_back({nx, ny, 0, -0.25f, 1.0f});
        spawn(f, f.layer, false);
        continue;
      }

      if (ty > cy && ty >= 0 && solid(ix, ty)) {
        if (ty >= H - ground_h(ix)) {  // landed on the snowbank
          ground[ix] = std::min(7.0f, ground[ix] + 0.12f);
          spawn(f, f.layer, false);
          continue;
        }
        // Landed on the digits, the tree or a pile: slide off sideways if
        // there's room, like sand, otherwise settle here.
        const int d = uni(rng) < 0.5f ? -1 : 1;
        bool slid = false;
        for (int dd : {d, -d}) {
          const int sx = wrapx(ix + dd);
          if (!solid(sx, ty) && (cy < 0 || !solid(sx, cy))) {
            f.x = sx + 0.5f;
            f.y = ny;
            slid = true;
            break;
          }
        }
        if (slid) continue;
        if (cy >= 0) {
          const int i = cy * W + ix, below = ty * W + ix;
          uint8_t b = 0, depth = 1;
          if (text.mask()[below]) b = 1;
          else if (tree_mask[below]) b = 2;
          else if (sm_mask[below]) b = 3;
          else if (settled[below]) { b = base[below]; depth = settled[below] + 1; }
          // No snow sticks to the digits while the gust blows.
          if (b && depth <= kMaxDepth[b] && !(b == 1 && gusting)) {
            settled[i] = depth;
            base[i] = b;
          }
        }
        spawn(f, f.layer, false);
        continue;
      }
      f.x = nx;
      f.y = ny;
      if (f.y >= H) spawn(f, f.layer, false);
    }

    // Snowbank: smooth steep steps, melt slowly (faster near the fire).
    for (int x = kFireW; x < W; ++x) {
      for (int nb : {x - 1, x + 1}) {
        if (nb < kFireW || nb >= W) continue;
        if (ground[x] - ground[nb] > 1.5f) { ground[x] -= 0.1f; ground[nb] += 0.1f; }
      }
      const float near_fire = std::max(0.0f, 1.0f - (x - kFireW) / 6.0f);
      ground[x] -= 0.00025f * ground[x] * (1.0f + 6.0f * near_fire);
      ground[x] = std::max(ground[x], near_fire > 0.5f ? 0.0f : 1.0f);
    }

    // Particles: blown snow, steam, sleigh sparkles.
    for (Bit &b : blown) {  // carried along by the gust
      b.vx += (gust * 1.2f - b.vx) * 0.08f;
      b.x += b.vx;
      b.y += b.vy;
      b.vy += 0.008f;
      b.life -= 0.012f;
    }
    for (Bit &b : steam) { b.y += b.vy; b.x += (uni(rng) - 0.5f) * 0.3f; b.life -= 0.06f; }
    for (Bit &b : sparkles) { b.y += 0.04f; b.life -= 0.035f; }
    auto dead = [&](const Bit &b) { return b.life <= 0 || b.x < -1 || b.x > W || b.y > H; };
    blown.erase(std::remove_if(blown.begin(), blown.end(), dead), blown.end());
    for (Piece &pc : pieces) {  // snowman bits: heavier, tumble with the gust
      pc.vx += (gust * 1.1f - pc.vx) * 0.06f;
      pc.x += pc.vx;
      pc.y += pc.vy;
      pc.vy += 0.02f;
      pc.life -= 0.01f;
    }
    pieces.erase(std::remove_if(pieces.begin(), pieces.end(),
                                [&](const Piece &pc) {
                                  return pc.life <= 0 || pc.x < -1 || pc.x > W || pc.y >= H;
                                }),
                 pieces.end());
    steam.erase(std::remove_if(steam.begin(), steam.end(), dead), steam.end());
    sparkles.erase(std::remove_if(sparkles.begin(), sparkles.end(), dead), sparkles.end());

    if (sleigh_on) {
      if (sleigh_crash) {  // level at first, then a steepening dive
        sleigh_x -= 0.55f;
        const float prog = std::clamp((sleigh_dive_x0 - sleigh_x) / (sleigh_dive_x0 - kCrashX),
                                      0.0f, 1.0f);
        sleigh_y = sleigh_y0 + (kCrashY - sleigh_y0) * prog * prog;
      } else {
        sleigh_x -= 0.45f;
      }
      if (uni(rng) < 0.8f)  // sparkle trail behind the sleigh
        sparkles.push_back({sleigh_x + kSleighW - 1 + uni(rng) * 3,
                            sleigh_y + 3 + (uni(rng) - 0.5f) * 3, 0, 0, 1.0f});
      if (!sleigh_crash && sleigh_x < -kSleighW - 4) sleigh_on = false;
      if (sleigh_crash && sleigh_x <= kCrashX) {
        // Boom: the sleigh breaks into its coloured pixels, sparks fly, the
        // fire flares up, and Santa comes out a second later.
        sleigh_on = false;
        const int sx = int(floorf(sleigh_x)), sy = int(floorf(sleigh_y));
        for (int r = 0; r < kSleighH; ++r)
          for (int c = 0; c < kSleighW; ++c) {
            const char ch = kSleigh[r][c];
            if (ch == '.') continue;
            crash_bits.push_back({float(sx + c), float(sy + r),
                                  (uni(rng) - 0.5f) * 1.4f + (c - 8) * 0.03f,
                                  -0.4f - uni(rng) * 1.0f, 1.0f, SleighColor(ch)});
          }
        for (int i = 0; i < 25; ++i) {
          const float a = 3.1416f * (1.0f + uni(rng));  // upward half circle
          const float v = 0.4f + uni(rng) * 1.0f;
          crash_bits.push_back({impact_x, impact_y, cosf(a) * v, sinf(a) * v, 1.0f,
                                FireColor(0.6f + 0.4f * uni(rng))});
        }
        flash_frame = 0;
        fire_boost = 1.0f;
        santa_delay = int(fps * 1.0f);
      }
    }
    // The gassy sleigh: flies to the middle, "PRRT!", a loop on the rainbow,
    // then off at full speed.
    float fart_sx = 0, fart_sy = 0;
    if (fart_frame >= 0) {
      const float step = 30.0f / fps;
      ++fart_frame;
      const int loop_len = int(1.6f * fps);
      if (loop_frame < 0) {
        fart_x -= 0.6f * step;
        if (fart_x <= 30) { loop_frame = 0; noise_frame = 0; }
      } else if (loop_frame < loop_len) {
        ++loop_frame;
        fart_x -= 0.1f * step;
      } else {
        fart_x -= 1.3f * step;
      }
      const float a = loop_frame > 0 ? 6.2832f * std::min(loop_frame, loop_len) / loop_len : 0;
      fart_sx = fart_x - 10 * sinf(a);
      fart_sy = fart_y - 6 * (1 - cosf(a));
      if (loop_frame >= 0) {
        rainbow.push_back({fart_sx + kSleighW - 2, fart_sy + 1, 1.0f});
        if (loop_frame < fps * 0.5f)
          for (int i = 0; i < 3; ++i)
            gas.push_back({fart_sx + kSleighW - 2, fart_sy + 4, 0.2f + uni(rng) * 0.7f,
                           (uni(rng) - 0.5f) * 0.6f, 1.0f});
      }
      if (fart_sx < -kSleighW - 4) fart_frame = -1;
    }
    if (noise_frame >= 0 && ++noise_frame > fps * 1.6f) noise_frame = -1;
    for (Trail &tr : rainbow) tr.life -= 0.02f;
    rainbow.erase(std::remove_if(rainbow.begin(), rainbow.end(),
                                 [](const Trail &tr) { return tr.life <= 0; }),
                  rainbow.end());
    for (Bit &b : gas) { b.x += b.vx; b.y += b.vy; b.vx *= 0.95f; b.life -= 0.025f; }
    gas.erase(std::remove_if(gas.begin(), gas.end(), dead), gas.end());

    for (Piece &pc : crash_bits) {  // ballistic
      pc.x += pc.vx;
      pc.y += pc.vy;
      pc.vy += 0.05f;
      pc.vx *= 0.99f;
      pc.life -= 0.012f;
    }
    crash_bits.erase(std::remove_if(crash_bits.begin(), crash_bits.end(),
                                    [&](const Piece &pc) {
                                      return pc.life <= 0 || pc.y >= H || pc.x < -1 || pc.x > W;
                                    }),
                     crash_bits.end());
    if (flash_frame >= 0 && ++flash_frame > 8) flash_frame = -1;
    fire_boost = std::max(0.0f, fire_boost - 1.0f / (3.0f * fps));
    if (santa_delay >= 0 && --santa_delay < 0) {
      santa_on = true;
      santa_x = 7;
      santa_frame = 0;
    }
    if (santa_on) {  // runs right along the top of the snow, trailing flames
      santa_x += 0.55f;
      ++santa_frame;
      const int cx = std::clamp(int(santa_x) + 1, 0, W - 1);
      const float top = H - 1 - ground_h(cx) - (kSantaH - 1);
      for (int i = 0; i < 2; ++i)
        santa_flames.push_back({santa_x + 1 - uni(rng) * 2, top + uni(rng) * 2,
                                -0.15f - uni(rng) * 0.25f, -0.3f - uni(rng) * 0.3f, 1.0f});
      if (santa_x > W + 2) santa_on = false;
    }
    for (Bit &b : santa_flames) { b.x += b.vx; b.y += b.vy; b.life -= 0.08f; }
    santa_flames.erase(std::remove_if(santa_flames.begin(), santa_flames.end(), dead),
                       santa_flames.end());

    // 5. Render ---------------------------------------------------------------
    // Night sky with a warm halo around the fire.
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const float k = float(y) / H;
        const float w = warmth(x, y);
        frame.Set(x, y, {0 + 70 * w, 3 + 4 * k + 22 * w, 12 + 16 * k});
      }
    for (const Star &s : stars) {
      if (text.mask()[s.y * W + s.x]) continue;
      const float b = 25 + 75 * (0.5f + 0.5f * sinf(t * s.speed + s.phase));
      frame.Lighten(s.x, s.y, {b, b, b + 15});
    }
    // Far snow behind the clock.
    for (const Flake &f : flakes)
      if (f.layer == 0) frame.Lighten(int(f.x), int(f.y), {55, 60, 85});
    // Santa's sleigh and its trail, behind the clock.
    for (const Bit &b : sparkles) {
      const float v = b.life * (0.6f + 0.4f * uni(rng));
      frame.Lighten(int(b.x), int(b.y), {255 * v, 200 * v, 60 * v});
    }
    if (sleigh_on) {
      const int sx = int(floorf(sleigh_x)), sy = int(floorf(sleigh_y));
      for (int r = 0; r < kSleighH; ++r)
        for (int c = 0; c < kSleighW; ++c) {
          const char ch = kSleigh[r][c];
          if (ch == '.') continue;
          Px col = SleighColor(ch);
          if (ch == 'N') {  // Rudolph's nose glows
            const float g = 0.7f + 0.3f * sinf(t * 8);
            col = {255 * g, 20 * g, 0};
          }
          frame.Set(sx + c, sy + r, col);
        }
    }
    // Clock.
    for (int i = 0; i < W * H; ++i)
      if (text.mask()[i])
        frame.Set(i % W, i / W,
                  {clock_col.r * appear, clock_col.g * appear, clock_col.b * appear});
    // Tree, its lights and star. A burst of wind bends its top.
    auto sway = [&](int row) { return int(lroundf(lean * std::max(0, 9 - row) / 4.0f)); };
    for (int ty = 0; ty < kTreeH; ++ty)
      for (int tx = 0; tx < kTreeW; ++tx) {
        const char c = kTree[ty][tx];
        const int x = tree_x0 + tx + sway(ty), y = tree_y0 + ty;
        if (c == '^') frame.Set(x, y, {0, float(60 + 25 * ((tx + ty) % 2)), 12});
        else if (c == '#') frame.Set(x, y, {90, 45, 15});
        else if (c == '*') {
          const float b = 0.75f + 0.25f * sinf(t * 3.0f);
          frame.Set(x, y, {255 * b, 210 * b, 40 * b});
        }
      }
    for (const Light &l : lights) {
      const float s = sinf(t * l.speed + l.phase);
      const float b = s > 0.2f ? 1.0f : 0.15f;
      frame.Set(l.x + sway(l.y - tree_y0), l.y, {l.col.r * b, l.col.g * b, l.col.b * b});
    }
    // Snow resting on the digits and on the tree, warmed by the fire light.
    for (int i = 0; i < W * H; ++i)
      if (settled[i]) {
        const int x = i % W, y = i / W;
        frame.Set(x, y, {225, 232, 250});
        frame.Add(x, y, {255, 120, 30}, 0.5f * warmth(x, y));
      }
    // Near snow.
    for (const Flake &f : flakes) {
      if (f.layer == 0) continue;
      const Px c = f.layer == 2 ? Px{235, 240, 255} : Px{140, 150, 185};
      const int x = int(f.x), y = int(f.y);
      frame.Lighten(x, y, c);
      frame.Add(x, y, {255, 120, 30}, 0.4f * warmth(x, y));
    }
    // Snowbank.
    for (int x = kFireW; x < W; ++x) {
      const int gh = ground_h(x);
      for (int k = 0; k < gh; ++k) {
        const int y = H - 1 - k;
        const Px c = (k == gh - 1) ? Px{220, 228, 248} : Px{170, 182, 215};
        frame.Set(x, y, c);
        frame.Add(x, y, {255, 120, 30}, 0.55f * warmth(x, y));
      }
    }
    // Snowman, standing in front of the snowbank, newest part fading in.
    for (int i = 0; i < W * H; ++i)
      if (sm_alpha[i] > 0) frame.Mix(i % W, i / W, sm_col[i], sm_alpha[i]);
    for (const Piece &pc : pieces)
      frame.Mix(int(pc.x), int(pc.y), pc.col, std::min(1.0f, pc.life * 1.5f));
    // Fireplace: flames, logs with glowing embers, hearth stones.
    for (int y = fire_top; y < fire_top + kFireH; ++y)
      for (int x = 0; x < kFireW; ++x) {
        const float h = fire_heat_at(x, y);
        if (h > 0.03f)
          frame.Lighten(x + int(lroundf(lean * (fire_top + kFireH - y) / 2.5f)), y, FireColor(h));
      }
    for (int x = 1; x <= 10; ++x)
      frame.Set(x, H - 2, (x == 1 || x == 10) ? Px{150, 100, 55} : Px{95, 45, 15});
    for (int x = 3; x <= 8; ++x) {
      Px c = (x == 3 || x == 8) ? Px{140, 92, 50} : Px{80, 38, 12};
      if (x > 3 && x < 8) {
        const float e = 0.3f + 0.7f * uni(rng);
        c = {c.r + 170 * e, c.g + 45 * e, c.b};
      }
      frame.Set(x, H - 3, c);
    }
    for (int x = 0; x < kFireW; ++x)
      frame.Set(x, H - 1, (x % 4 == 3) ? Px{35, 35, 40} : Px{70, 66, 64});
    for (const Bit &b : steam) {
      const float v = 90 * b.life;
      frame.Lighten(int(b.x), int(b.y), {v, v, v});
    }
    for (const Bit &b : blown)
      frame.Mix(int(b.x), int(b.y), {230, 235, 250}, std::min(1.0f, b.life * 1.5f));
    // Crash: flash, flying pieces, then Santa running with his flames.
    if (flash_frame >= 0)
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
          const float d = hypotf(x - impact_x, y - impact_y);
          const float k = (1.0f - flash_frame / 8.0f) * std::max(0.0f, 1.0f - d / 14.0f);
          if (k > 0) frame.Add(x, y, {255, 200, 120}, k);
        }
    for (const Piece &pc : crash_bits)
      frame.Mix(int(pc.x), int(pc.y), pc.col, std::min(1.0f, pc.life * 1.5f));
    if (santa_on) {
      const int fr = (santa_frame / 4) % 2;
      const int sx = int(santa_x), cx = std::clamp(sx + 1, 0, W - 1);
      const int sy = H - 1 - ground_h(cx) - (kSantaH - 1);
      for (int r = 0; r < kSantaH; ++r)
        for (int c = 0; c < kSantaW; ++c) {
          const char ch = kSantaRun[fr][r][c];
          if (ch != '.') frame.Set(sx + c, sy + r, SantaColor(ch));
        }
    }
    for (const Bit &b : santa_flames)
      frame.Lighten(int(b.x), int(b.y), FireColor(0.3f + 0.65f * b.life));

    // Wind streaks.
    for (const Streak &s : streaks)
      for (int i = 0; i < s.len; ++i)
        frame.Mix(int(s.x - (s.v > 0 ? i : -i)), int(s.y), {170, 200, 255},
                  0.7f * (1.0f - float(i) / s.len));
    // The rainbow, the gas, the sleigh that made them, and the noise.
    for (const Trail &tr : rainbow)
      for (int k = 0; k < 6; ++k)
        frame.Mix(int(tr.x), int(tr.y) + k, kRainbow[k], std::min(1.0f, tr.life * 2));
    for (const Bit &b : gas)
      frame.Mix(int(b.x), int(b.y), {110, 170, 20}, std::min(1.0f, b.life * 1.5f));
    if (fart_frame >= 0)
      for (int r = 0; r < kSleighH; ++r)
        for (int c = 0; c < kSleighW; ++c) {
          const char ch = kSleigh[r][c];
          if (ch != '.')
            frame.Set(int(floorf(fart_sx)) + c, int(floorf(fart_sy)) + r, SleighColor(ch));
        }
    if (noise_frame >= 0) {  // "PRRT!", shaking, on a dark box
      const char *word = "PRRT!";
      const int x0 = 34 + (noise_frame / 2) % 2, y0 = H - 9;
      for (int y = -1; y <= 5; ++y)
        for (int x = -1; x <= 19; ++x) frame.Mix(x0 + x, y0 + y, {0, 0, 0}, 0.75f);
      for (int i = 0; word[i]; ++i)
        for (const auto &glyph : kTiny) {
          if (glyph.c != word[i]) continue;
          for (int b = 0; b < 15; ++b)
            if (glyph.bits & (1 << (14 - b)))
              frame.Set(x0 + 4 * i + b % 3, y0 + b / 3, {150, 255, 40});
        }
    }

    frame.Show(offscreen);
    offscreen = matrix->SwapOnVSync(offscreen);
    usleep(frame_us);
  }

  matrix->Clear();
  delete matrix;
  // Not a return: destroying the gesture detector would wait forever for its
  // camera threads.
  _exit(0);
}
