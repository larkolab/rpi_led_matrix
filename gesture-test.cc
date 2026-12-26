// Prints what the camera sees, using the snow clock's own gesture detection.
// No LED panel involved. Run it through gesture-test.sh, which frees the
// camera first.
//
// With -p it also serves a page showing the camera picture, the hand found in
// it and each rule. The page is only reachable from the Pi itself: open it
// through an SSH tunnel (ssh -L 8090:127.0.0.1:8090 ...).
//
// Usage: ./gesture-test [-R 0|1] [-m model dir] [-T fraction] [-p port]

#include "gesture-view.h"
#include "hand-gestures.h"

#include <getopt.h>
#include <signal.h>
#include <stdlib.h>

static volatile sig_atomic_t interrupted = 0;
static void InterruptHandler(int) { interrupted = 1; }

int main(int argc, char *argv[]) {
  bool rotate = true;
  const char *dir = "models";
  float threshold = 0.02f;
  int port = 0;
  int opt;
  while ((opt = getopt(argc, argv, "R:m:T:p:")) != -1) {
    switch (opt) {
      case 'R': rotate = atoi(optarg) != 0; break;
      case 'm': dir = optarg; break;
      case 'T': threshold = atof(optarg); break;
      case 'p': port = atoi(optarg); break;
      default:
        fprintf(stderr, "usage: %s [-R 0|1] [-m model dir] [-T fraction] [-p port]\n", argv[0]);
        return 1;
    }
  }
  GestureDetector camera(threshold, rotate, 2);
  GestureView view;
  if (port > 0) {
    if (!view.Start(port)) {
      perror("Couldn't open the viewer's port");
      return 1;
    }
    camera.on_look = [&](const cv::Mat &rgb, const Reading &r, Pose pose, Gesture g) {
      view.Add(rgb, r, pose, g);
    };
    fprintf(stderr, "Viewer: http://localhost:%d\n", port);
  }
  if (!camera.Start(dir)) {
    fprintf(stderr, "Couldn't start the camera\n");
    return 1;
  }
  signal(SIGINT, InterruptHandler);
  signal(SIGTERM, InterruptHandler);
  fprintf(stderr, "Show your hand to the camera. Ctrl-C to stop.\n");
  while (!interrupted && !camera.ended()) {
    switch (camera.Take()) {
      case Gesture::kThumbUp: fprintf(stderr, ">>> THUMB UP: rainbow gas\n"); break;
      case Gesture::kThumbDown: fprintf(stderr, ">>> THUMB DOWN: Santa crashes\n"); break;
      case Gesture::kWave: fprintf(stderr, ">>> WAVE: burst of wind\n"); break;
      case Gesture::kNone: break;
    }
    usleep(20000);
  }
  _exit(0);  // the camera threads never end by themselves
}
