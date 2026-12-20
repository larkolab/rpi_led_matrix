// Rainbow clock for a 64x32 RGB matrix (hzeller/rpi-rgb-led-matrix).
// Two centred lines (time + date), coloured with a rainbow gradient that
// flows across the panel.
//
// Usage: ./rainbow-clock [-f font.bdf] [-t time-fmt] [-d date-fmt]
//                        [-p hue-speed] [-w hue-width] [--led-... options]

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

using namespace rgb_matrix;

static volatile bool interrupted = false;
static void InterruptHandler(int) { interrupted = true; }

// Hue in [0,1) -> fully saturated RGB colour.
static Color Hue(float h) {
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
  return Color(r * 255, g * 255, b * 255);
}

// Canvas wrapper: ignores the requested colour and paints each pixel with a
// rainbow hue that depends on its position plus a time-based phase.
class RainbowCanvas : public Canvas {
 public:
  RainbowCanvas(Canvas *dest, float phase, float width)
      : dest_(dest), phase_(phase), width_(width) {}
  int width() const override { return dest_->width(); }
  int height() const override { return dest_->height(); }
  void SetPixel(int x, int y, uint8_t, uint8_t, uint8_t) override {
    const Color c = Hue(phase_ + (x + 0.5f * y) / width_);
    dest_->SetPixel(x, y, c.r, c.g, c.b);
  }
  void Clear() override { dest_->Clear(); }
  void Fill(uint8_t r, uint8_t g, uint8_t b) override { dest_->Fill(r, g, b); }

 private:
  Canvas *dest_;
  float phase_, width_;
};

static int TextWidth(const Font &font, const char *text) {
  int w = 0;
  for (const char *p = text; *p; ++p) w += font.CharacterWidth(*p);
  return w;
}

static void Usage(const char *prog) {
  fprintf(stderr,
          "usage: %s [options]\n"
          "  -f <font.bdf>  font (default ../rpi-rgb-led-matrix/fonts/7x13B.bdf)\n"
          "  -t <fmt>       time line, strftime (default %%H:%%M:%%S)\n"
          "  -d <fmt>       date line, strftime, empty to hide (default %%d/%%m/%%y)\n"
          "  -p <speed>     rainbow cycles per second (default 0.15)\n"
          "  -w <pixels>    pixels per full rainbow (default 64)\n",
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

  const char *font_file = "../rpi-rgb-led-matrix/fonts/7x13B.bdf";
  const char *time_fmt = "%H:%M:%S";
  const char *date_fmt = "%d/%m/%y";
  float speed = 0.15f, hue_width = 64.0f;

  int opt;
  while ((opt = getopt(argc, argv, "f:t:d:p:w:h")) != -1) {
    switch (opt) {
      case 'f': font_file = optarg; break;
      case 't': time_fmt = optarg; break;
      case 'd': date_fmt = optarg; break;
      case 'p': speed = atof(optarg); break;
      case 'w': hue_width = atof(optarg); break;
      default: Usage(argv[0]); return 1;
    }
  }
  if (hue_width <= 0) hue_width = 64.0f;

  Font font;
  if (!font.LoadFont(font_file)) {
    fprintf(stderr, "Couldn't load font '%s'\n", font_file);
    return 1;
  }

  RGBMatrix *matrix = RGBMatrix::CreateFromOptions(matrix_options, runtime_opt);
  if (matrix == nullptr) return 1;

  signal(SIGTERM, InterruptHandler);
  signal(SIGINT, InterruptHandler);

  FrameCanvas *offscreen = matrix->CreateFrameCanvas();
  const bool two_lines = date_fmt[0] != '\0';
  const int gap = 2;
  const int block_h = two_lines ? 2 * font.height() + gap : font.height();
  const int top = (matrix->height() - block_h) / 2;

  struct timespec start;
  clock_gettime(CLOCK_MONOTONIC, &start);

  char line1[64], line2[64];
  while (!interrupted) {
    struct timespec now_mono;
    clock_gettime(CLOCK_MONOTONIC, &now_mono);
    const float t = (now_mono.tv_sec - start.tv_sec) +
                    (now_mono.tv_nsec - start.tv_nsec) / 1e9f;

    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(line1, sizeof(line1), time_fmt, &tm);
    if (two_lines) strftime(line2, sizeof(line2), date_fmt, &tm);

    offscreen->Clear();
    RainbowCanvas rainbow(offscreen, -t * speed, hue_width);
    const Color unused(255, 255, 255);
    const int w = matrix->width();
    DrawText(&rainbow, font, (w - TextWidth(font, line1)) / 2,
             top + font.baseline(), unused, nullptr, line1);
    if (two_lines) {
      DrawText(&rainbow, font, (w - TextWidth(font, line2)) / 2,
               top + font.height() + gap + font.baseline(), unused, nullptr,
               line2);
    }
    offscreen = matrix->SwapOnVSync(offscreen);
    usleep(30 * 1000);  // ~30 fps is plenty for a smooth colour flow
  }

  matrix->Clear();
  delete matrix;
  return 0;
}
