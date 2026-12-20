// Fire effect for an RGB matrix (hzeller/rpi-rgb-led-matrix).
//
// A heat field rises from a flickering bed of embers at the bottom. Each row
// averages the heat below it, then loses heat according to a scrolling noise
// "cooling map" so that the flames break up into tongues. Heat is mapped
// through a black -> red -> orange -> yellow -> white palette. Sparks rise out
// of the hottest spots.
//
// With -t, a clock glows behind the flames and itself gives off heat, so
// small flames rise from the digits as if they were burning. When the time
// changes, the old digits explode (flash, shockwave, burning debris) before the
// new time glows back in.
//
// Usage: ./fire [-f fps] [-c cooling] [-i intensity] [-w wind] [-s sparks]
//               [-t time-fmt] [-F font.bdf] [-k digit-heat]
//               [-C r,g,b] [-y top] [-x 0|1] [-D seconds]
//               [--led-... options]

#include "led-matrix.h"
#include "graphics.h"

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

struct RGB { uint8_t r, g, b; };

// Colour themes. A palette maps heat 0..1 through five colour stops
// (at 0, 0.2, 0.45, 0.75, 1): black, dark, mid, bright, hottest. The clock
// colour goes with it.
struct Theme {
  const char *name;
  float stops[5][3];
  float clock[3];
  bool rainbow;  // hue follows position and time instead of the palette
};
static const float kStopPos[5] = {0.0f, 0.2f, 0.45f, 0.75f, 1.0f};
static const Theme kThemes[] = {
  {"fire",  {{0, 0, 0}, {0.55f, 0, 0.02f}, {1, 0.18f, 0}, {1, 0.85f, 0}, {1, 1, 0.65f}},
            {255, 200, 0}},
  {"blue",  {{0, 0, 0}, {0, 0.02f, 0.5f}, {0.05f, 0.3f, 1}, {0.3f, 0.8f, 1}, {0.85f, 0.97f, 1}},
            {110, 210, 255}},
  {"green", {{0, 0, 0}, {0, 0.4f, 0.02f}, {0.15f, 1, 0.1f}, {0.7f, 1, 0.2f}, {0.92f, 1, 0.75f}},
            {190, 255, 60}},
  {"pink",  {{0, 0, 0}, {0.5f, 0, 0.12f}, {1, 0.08f, 0.4f}, {1, 0.45f, 0.75f}, {1, 0.88f, 0.96f}},
            {255, 120, 190}},
  {"white", {{0, 0, 0}, {0.22f, 0.22f, 0.24f}, {0.5f, 0.5f, 0.53f}, {0.82f, 0.82f, 0.85f}, {1, 1, 1}},
            {235, 235, 235}},
  // Stops/clock here only matter while fading in or out of the rainbow.
  {"rainbow", {{0, 0, 0}, {0.22f, 0.22f, 0.22f}, {0.5f, 0.5f, 0.5f}, {0.82f, 0.82f, 0.82f}, {1, 1, 1}},
            {235, 235, 235}, true},
};
static const int kNumThemes = sizeof(kThemes) / sizeof(kThemes[0]);

// Heat -> colour lookup table (floats, 0..1) for one theme.
static std::vector<float> BuildPalette(const Theme &th) {
  std::vector<float> pal(256 * 3);
  for (int i = 0; i < 256; ++i) {
    const float t = i / 255.0f;
    int seg = 0;
    while (seg < 3 && t > kStopPos[seg + 1]) ++seg;
    float k = (t - kStopPos[seg]) / (kStopPos[seg + 1] - kStopPos[seg]);
    if (seg == 0) k = k * k;  // ease out of black so the tips fade softly
    for (int c = 0; c < 3; ++c)
      pal[i * 3 + c] = th.stops[seg][c] + (th.stops[seg + 1][c] - th.stops[seg][c]) * k;
  }
  return pal;
}

struct Spark { float x, y, vx, vy, life; };

// Canvas that only records which pixels a draw call touched: used to turn the
// clock text into a mask.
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

// Hue in [0,1) -> fully saturated colour, channels 0..1.
static void HueRGB(float h, float out[3]) {
  h -= floorf(h);
  const float s = h * 6.0f;
  const int i = static_cast<int>(s);
  const float f = s - i, q = 1.0f - f;
  float r, g, b;
  switch (i % 6) {
    case 0:  r = 1; g = f; b = 0; break;
    case 1:  r = q; g = 1; b = 0; break;
    case 2:  r = 0; g = 1; b = f; break;
    case 3:  r = 0; g = q; b = 1; break;
    case 4:  r = f; g = 0; b = 1; break;
    default: r = 1; g = 0; b = q; break;
  }
  out[0] = r; out[1] = g; out[2] = b;
}

static float SmoothStep(float a, float b, float x) {
  const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
  return t * t * (3 - 2 * t);
}

static void Usage(const char *prog) {
  fprintf(stderr,
          "usage: %s [options]\n"
          "  -f <fps>        frames per second (default 30)\n"
          "  -c <cooling>    how fast flames die; higher = shorter (default 0.075)\n"
          "  -i <intensity>  ember heat 0.5..1.2 (default 1.0)\n"
          "  -w <wind>       sideways drift -1..1 (default 0)\n"
          "  -s <sparks>     spark rate 0..1 (default 0.35)\n"
          "  -t <fmt>        show a burning clock, strftime format, e.g. %%H:%%M\n"
          "  -F <font.bdf>   clock font (default ../rpi-rgb-led-matrix/fonts/9x18B.bdf)\n"
          "  -k <heat>       heat given off by the digits 0..1 (default 0.45)\n"
          "  -C <r,g,b>      fixed clock colour (default: follows the theme)\n"
          "  -y <row>        clock top row, -1 = centred (default 3)\n"
          "  -x <0|1>        explode the digits when the time changes (default 1)\n"
          "  -D <seconds>    demo: also explode every N seconds (default off);\n"
          "                  in hourly mode each demo explosion also moves to the next theme\n"
          "  -P <theme>      hourly (default), or one of: fire blue green pink white rainbow\n",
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

  float fps = 30, cooling = 0.075f, intensity = 1.0f, wind = 0, spark_rate = 0.35f;
  const char *time_fmt = nullptr;
  const char *font_file = "../rpi-rgb-led-matrix/fonts/9x18B.bdf";
  float digit_heat = 0.45f;
  int clock_r = -1, clock_g = -1, clock_b = -1;  // -1: use the theme's colour
  int fixed_theme = -1;                          // -1: change every hour
  int clock_top = 3;
  bool explode = true;
  int demo_secs = 0;
  int opt;
  while ((opt = getopt(argc, argv, "f:c:i:w:s:t:F:k:C:y:x:D:P:h")) != -1) {
    switch (opt) {
      case 'f': fps = atof(optarg); break;
      case 'c': cooling = atof(optarg); break;
      case 'i': intensity = atof(optarg); break;
      case 'w': wind = atof(optarg); break;
      case 's': spark_rate = atof(optarg); break;
      case 't': time_fmt = optarg; break;
      case 'F': font_file = optarg; break;
      case 'k': digit_heat = atof(optarg); break;
      case 'C':
        if (sscanf(optarg, "%d,%d,%d", &clock_r, &clock_g, &clock_b) != 3) {
          fprintf(stderr, "-C expects r,g,b\n");
          return 1;
        }
        break;
      case 'y': clock_top = atoi(optarg); break;
      case 'x': explode = atoi(optarg) != 0; break;
      case 'D': demo_secs = atoi(optarg); break;
      case 'P':
        fixed_theme = -2;
        if (strcmp(optarg, "hourly") == 0) fixed_theme = -1;
        for (int t = 0; t < kNumThemes; ++t)
          if (strcmp(optarg, kThemes[t].name) == 0) fixed_theme = t;
        if (fixed_theme == -2) {
          fprintf(stderr, "Unknown theme '%s'\n", optarg);
          return 1;
        }
        break;
      default: Usage(argv[0]); return 1;
    }
  }
  fps = std::clamp(fps, 5.0f, 120.0f);
  wind = std::clamp(wind, -1.0f, 1.0f);

  Font font;
  if (time_fmt && !font.LoadFont(font_file)) {
    fprintf(stderr, "Couldn't load font '%s'\n", font_file);
    return 1;
  }

  RGBMatrix *matrix = RGBMatrix::CreateFromOptions(matrix_options, runtime_opt);
  if (matrix == nullptr) return 1;
  signal(SIGTERM, InterruptHandler);
  signal(SIGINT, InterruptHandler);

  const int W = matrix->width(), H = matrix->height();
  std::mt19937 rng(time(nullptr));
  std::uniform_real_distribution<float> uni(0.0f, 1.0f);

  // Heat field: rows 0..H-1 are visible, rows H and H+1 are the ember bed.
  std::vector<float> heat(W * (H + 2), 0.0f), next(W * H, 0.0f);

  // Cooling map: smooth value noise, taller than the panel, scrolled upward so
  // the cold pockets travel with the flames and carve them into tongues.
  const int CH = H * 4;
  std::vector<float> cool(W * CH);
  for (float &v : cool) v = uni(rng);
  std::vector<float> tmp(cool.size());
  for (int pass = 0; pass < 4; ++pass) {
    for (int y = 0; y < CH; ++y)
      for (int x = 0; x < W; ++x) {
        float s = 0;
        for (int dy = -1; dy <= 1; ++dy)
          for (int dx = -1; dx <= 1; ++dx)
            s += cool[((y + dy + CH) % CH) * W + (x + dx + W) % W];
        tmp[y * W + x] = s / 9.0f;
      }
    cool.swap(tmp);
  }
  {  // Stretch to the full 0..1 range after blurring.
    auto [mn, mx] = std::minmax_element(cool.begin(), cool.end());
    const float lo = *mn, span = std::max(1e-6f, *mx - lo);
    for (float &v : cool) v = (v - lo) / span;
  }

  // Per-column ember level, drifting slowly so the base breathes.
  std::vector<float> ember(W);
  for (float &e : ember) e = 0.75f + 0.25f * uni(rng);

  std::vector<Spark> sparks;
  // Current colours (float, blended toward the target theme each frame so a
  // theme change fades over ~2 s) and their 8-bit lookup table.
  std::vector<std::vector<float>> theme_pals;
  for (const Theme &th : kThemes) theme_pals.push_back(BuildPalette(th));
  int theme = fixed_theme >= 0 ? fixed_theme : 0;
  int theme_shift = 0;  // advanced by demo explosions
  {
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    if (fixed_theme < 0) theme = tm.tm_hour % kNumThemes;
  }
  std::vector<float> pal_f = theme_pals[theme];
  std::vector<RGB> pal(256);
  const bool clock_override = clock_r >= 0;
  float clock_f[3] = {
      clock_override ? float(clock_r) : kThemes[theme].clock[0],
      clock_override ? float(clock_g) : kThemes[theme].clock[1],
      clock_override ? float(clock_b) : kThemes[theme].clock[2]};
  float rainbow_w = kThemes[theme].rainbow ? 1.0f : 0.0f;  // 0..1 rainbow mix
  float rainbow_phase = 0.0f;

  // Colour of heat h at pixel (x,y), 0..255 per channel: the palette colour,
  // mixed with the rainbow colour when the rainbow theme is (fading) in.
  struct Cf { float r, g, b; };
  auto shade = [&](float h, int x, int y) -> Cf {
    const RGB &p = pal[std::clamp(static_cast<int>(h * 255.0f), 0, 255)];
    Cf c{float(p.r), float(p.g), float(p.b)};
    if (rainbow_w > 0.002f) {
      float hue[3];
      HueRGB(rainbow_phase - (x + 0.5f * y) / 64.0f, hue);
      const float lum = powf(std::min(1.0f, h / 0.6f), 1.5f) * 255.0f;
      const float white = 0.7f * SmoothStep(0.7f, 1.0f, h);  // hot cores whiten
      const float rr = (hue[0] * (1 - white) + white) * lum;
      const float rg = (hue[1] * (1 - white) + white) * lum;
      const float rb = (hue[2] * (1 - white) + white) * lum;
      c.r += (rr - c.r) * rainbow_w;
      c.g += (rg - c.g) * rainbow_w;
      c.b += (rb - c.b) * rainbow_w;
    }
    return c;
  };
  // Clock colour at pixel (x,y): the theme colour, or the rainbow hue.
  auto clock_shade = [&](int x, int y) -> Cf {
    Cf c{clock_f[0], clock_f[1], clock_f[2]};
    if (!clock_override && rainbow_w > 0.002f) {
      float hue[3];
      HueRGB(rainbow_phase - (x + 0.5f * y) / 64.0f, hue);
      c.r += (hue[0] * 255 - c.r) * rainbow_w;
      c.g += (hue[1] * 255 - c.g) * rainbow_w;
      c.b += (hue[2] * 255 - c.b) * rainbow_w;
    }
    return c;
  };
  FrameCanvas *offscreen = matrix->CreateFrameCanvas();
  const useconds_t frame_us = static_cast<useconds_t>(1e6f / fps);
  int scroll = 0;
  float wind_acc = 0;

  MaskCanvas text(W, H);
  char clock_str[64] = "", shown_str[64] = "";
  std::vector<float> glow(W * H, 1.0f);  // per-pixel ember flicker of digits

  auto render_text = [&](const char *str) {
    text.Clear();
    const Color unused(255, 255, 255);
    DrawText(&text, font, (W - TextWidth(font, str)) / 2,
             (clock_top < 0 ? (H - font.height()) / 2 : clock_top) +
                 font.baseline(),
             unused, nullptr, str);
  };

  // Explosion state. boom counts frames since the blast, -1 when idle.
  const int kHide = 36;     // frames the digits stay gone (~1.2 s at 30 fps)
  const int kAppear = 20;   // frames for the new time to glow back in
  std::vector<Spark> debris;
  int boom = -1;
  float boom_cx = W / 2.0f, boom_cy = H / 2.0f;
  float appear = 1.0f;      // 0..1 brightness of the digits
  char pending[64] = "";
  bool have_text = false;
  time_t last_boom = time(nullptr);

  auto start_boom = [&](time_t now) {
    const std::vector<uint8_t> &m = text.mask();
    float sx = 0, sy = 0;
    int n = 0;
    for (int i = 0; i < W * H; ++i)
      if (m[i]) { sx += i % W; sy += i / W; ++n; }
    if (n == 0) return false;
    boom_cx = sx / n;
    boom_cy = sy / n;
    // Every lit pixel of the old time becomes a piece of burning debris,
    // thrown away from the centre with a bit of upward kick.
    for (int i = 0; i < W * H; ++i) {
      if (!m[i]) continue;
      const float x = i % W, y = i / W;
      float dx = x - boom_cx, dy = y - boom_cy;
      const float len = std::max(0.5f, sqrtf(dx * dx + dy * dy));
      const float speed = 0.6f + uni(rng) * 1.8f;
      dx = dx / len * speed + (uni(rng) - 0.5f) * 0.8f;
      dy = dy / len * speed + (uni(rng) - 0.5f) * 0.8f - 0.5f;
      debris.push_back({x, y, dx, dy, 1.0f});
    }
    text.Clear();
    boom = 0;
    appear = 0.0f;
    last_boom = now;
    return true;
  };

  while (!interrupted) {
    // 0. Clock text -> mask, re-rendered only when the string changes. With
    //    explosions on, a change first blows up the old digits.
    if (time_fmt) {
      time_t now = time(nullptr);
      struct tm tm;
      localtime_r(&now, &tm);
      strftime(clock_str, sizeof(clock_str), time_fmt, &tm);
      const bool changed = strcmp(clock_str, shown_str) != 0;
      const bool demo_due = demo_secs > 0 && now - last_boom >= demo_secs;
      if (changed) {
        strcpy(shown_str, clock_str);
        if (boom < 0 && explode && have_text && start_boom(now)) {
          strcpy(pending, clock_str);
        } else if (boom >= 0 && boom < kHide) {
          strcpy(pending, clock_str);  // still hidden: show this one later
        } else {
          render_text(clock_str);
          have_text = true;
        }
      } else if (demo_due && boom < 0 && explode && have_text) {
        if (start_boom(now)) {
          strcpy(pending, clock_str);
          ++theme_shift;
        }
      }

      if (boom >= 0) {
        ++boom;
        if (boom == kHide) render_text(pending);
        if (boom >= kHide) appear = std::min(1.0f, float(boom - kHide) / kAppear);
        if (boom > kHide + kAppear && debris.empty()) {
          boom = -1;
          appear = 1.0f;
        }
      }
      for (float &g : glow)
        g = std::clamp(g + (uni(rng) - 0.5f) * 0.08f, 0.8f, 1.0f);
    }

    // Theme: pick the target (by the hour unless fixed), then ease the
    // current colours toward it.
    {
      if (fixed_theme < 0) {
        time_t now = time(nullptr);
        struct tm tm;
        localtime_r(&now, &tm);
        theme = (tm.tm_hour + theme_shift) % kNumThemes;
      }
      const std::vector<float> &target = theme_pals[theme];
      const float blend = 0.05f;
      for (int i = 0; i < 256 * 3; ++i) pal_f[i] += (target[i] - pal_f[i]) * blend;
      for (int i = 0; i < 256; ++i)
        pal[i] = {static_cast<uint8_t>(pal_f[i * 3] * 255 + 0.5f),
                  static_cast<uint8_t>(pal_f[i * 3 + 1] * 255 + 0.5f),
                  static_cast<uint8_t>(pal_f[i * 3 + 2] * 255 + 0.5f)};
      if (!clock_override)
        for (int c = 0; c < 3; ++c)
          clock_f[c] += (kThemes[theme].clock[c] - clock_f[c]) * blend;
      rainbow_w += ((kThemes[theme].rainbow ? 1.0f : 0.0f) - rainbow_w) * blend;
      rainbow_phase += 0.1f / fps;  // one full rainbow cycle every 10 s
    }

    // 1. Ember bed: random walk per column, smoothed with neighbours.
    for (int x = 0; x < W; ++x)
      ember[x] = std::clamp(ember[x] + (uni(rng) - 0.5f) * 0.25f, 0.55f, 1.0f);
    for (int x = 0; x < W; ++x) {
      const float l = ember[std::max(0, x - 1)], r = ember[std::min(W - 1, x + 1)];
      float e = (l + 2 * ember[x] + r) / 4.0f;
      if (uni(rng) < 0.02f) e = 1.0f;  // occasional flare
      if (boom >= 0 && boom < 25) e *= 1.0f + 0.35f * (1.0f - boom / 25.0f);
      heat[H * W + x] = heat[(H + 1) * W + x] = std::min(1.0f, e * intensity);
    }

    // 2. Rise: each cell takes the average of the cells below it, shifted by
    //    the wind, then cools according to the scrolling noise map.
    wind_acc += wind * 0.5f;
    const int shift = static_cast<int>(roundf(wind_acc));
    wind_acc -= shift;
    for (int y = 0; y < H; ++y) {
      const float *row1 = &heat[(y + 1) * W];
      const float *row2 = &heat[(y + 2) * W];
      const float *crow = &cool[((y + scroll) % CH) * W];
      for (int x = 0; x < W; ++x) {
        const int xs = std::clamp(x - shift, 0, W - 1);
        const int xl = std::max(0, xs - 1), xr = std::min(W - 1, xs + 1);
        const float avg = (row1[xl] + row1[xs] + row1[xr] + row2[xs]) * 0.25f;
        next[y * W + x] = std::max(0.0f, avg - crow[x] * cooling * 2.0f);
      }
    }
    // Burning digits: each lit pixel of the clock adds heat, so flames rise
    // from the top of the numbers.
    if (time_fmt) {
      const std::vector<uint8_t> &m = text.mask();
      for (int i = 0; i < W * H; ++i)
        if (m[i])
          next[i] = std::max(next[i], appear * digit_heat * (0.5f + 0.5f * uni(rng)));
    }
    // Explosion: a fireball and an expanding shockwave ring of heat, plus a
    // burning trail behind every piece of debris.
    if (boom >= 0 && boom < 14) {
      const float radius = boom * 3.5f;
      const float strength = 1.0f - boom / 14.0f;
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
          const float d = hypotf(x - boom_cx, (y - boom_cy) * 1.4f);
          float h = 0;
          if (boom < 4 && d < 7) h = 1.0f - d / 14.0f;            // fireball
          if (fabsf(d - radius) < 1.5f) h = std::max(h, strength);  // ring
          if (h > 0) next[y * W + x] = std::max(next[y * W + x], h);
        }
    }
    for (const Spark &d : debris) {
      const int x = static_cast<int>(d.x), y = static_cast<int>(d.y);
      if (x >= 0 && x < W && y >= 0 && y < H)
        next[y * W + x] = std::max(next[y * W + x], 0.75f * d.life);
    }
    std::copy(next.begin(), next.end(), heat.begin());
    scroll = (scroll + 1) % CH;

    // 3. Sparks: born near hot spots low in the flame, drift up and fade.
    if (uni(rng) < spark_rate && sparks.size() < 24) {
      const int x = static_cast<int>(uni(rng) * W);
      const int y = H - 4 - static_cast<int>(uni(rng) * 6);
      if (heat[y * W + x] > 0.6f)
        sparks.push_back({static_cast<float>(x), static_cast<float>(y),
                          (uni(rng) - 0.5f) * 0.3f + wind * 0.3f,
                          -(0.35f + uni(rng) * 0.45f), 1.0f});
    }
    for (Spark &s : sparks) {
      s.x += s.vx + (uni(rng) - 0.5f) * 0.25f;
      s.y += s.vy;
      s.life -= 0.02f + uni(rng) * 0.02f;
    }
    sparks.erase(std::remove_if(sparks.begin(), sparks.end(),
                                [&](const Spark &s) {
                                  return s.life <= 0 || s.y < 0 || s.x < 0 || s.x >= W;
                                }),
                 sparks.end());
    for (Spark &d : debris) {  // ballistic: drag + gravity
      d.x += d.vx;
      d.y += d.vy;
      d.vx *= 0.985f;
      d.vy += 0.045f;
      d.life -= 0.015f + uni(rng) * 0.015f;
    }
    debris.erase(std::remove_if(debris.begin(), debris.end(),
                                [&](const Spark &d) {
                                  return d.life <= 0 || d.x < 0 || d.x >= W ||
                                         d.y >= H || d.y < -8;
                                }),
                 debris.end());

    // 4. Render the heat field. Clock digits sit behind it: where the fire is
    //    dark they glow orange-yellow, where it is hot the flames cover them.
    //    Then the sparks go on top.
    const std::vector<uint8_t> &m = text.mask();
    // Brief white flash at the moment of the blast.
    const float flash = (boom >= 0 && boom < 4) ? 150.0f * (1.0f - boom / 4.0f) : 0.0f;
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const int i = y * W + x;
        const float h = heat[i];
        const Cf c = shade(h, x, y);
        float r = c.r, g = c.g, b = c.b;
        if (time_fmt && m[i]) {
          const float a = SmoothStep(0.45f, 0.9f, h);  // fire opacity
          // Flicker dims all channels equally, so the hue stays put.
          const float k = glow[i] * appear;
          const Cf d = clock_shade(x, y);
          r = d.r * k * (1 - a) + c.r * a;
          g = d.g * k * (1 - a) + c.g * a;
          b = d.b * k * (1 - a) + c.b * a;
        }
        offscreen->SetPixel(x, y, std::min(255.0f, r + flash),
                            std::min(255.0f, g + flash),
                            std::min(255.0f, b + flash));
      }
    for (const Spark &d : debris) {  // white-hot at first, cooling to red
      const int x = static_cast<int>(d.x), y = static_cast<int>(d.y);
      if (x < 0 || x >= W || y < 0 || y >= H) continue;
      const Cf c = shade(0.4f + 0.6f * d.life, x, y);
      offscreen->SetPixel(x, y, c.r, c.g, c.b);
    }
    for (const Spark &s : sparks) {
      const int x = static_cast<int>(s.x), y = static_cast<int>(s.y);
      const float under = heat[y * W + x];
      const Cf c = shade(std::max(under, 0.55f + 0.4f * s.life), x, y);
      offscreen->SetPixel(x, y, c.r, c.g, c.b);
    }

    offscreen = matrix->SwapOnVSync(offscreen);
    usleep(frame_us);
  }

  matrix->Clear();
  delete matrix;
  return 0;
}
