# Build on the Pi, next to ~/rpi-rgb-led-matrix
RGB_LIB_DISTRIBUTION ?= ../rpi-rgb-led-matrix
RGB_INCDIR = $(RGB_LIB_DISTRIBUTION)/include
RGB_LIBDIR = $(RGB_LIB_DISTRIBUTION)/lib

CXXFLAGS = -Wall -O3 -g -std=c++17 -I$(RGB_INCDIR)
LDFLAGS = -L$(RGB_LIBDIR) -lrgbmatrix -lrt -lm -lpthread

PROGRAMS = rainbow-clock fire snow-clock evil-eyes hand-mirror rps gesture-test

# evil-eyes also needs OpenCV (apt install libopencv-objdetect-dev
# libopencv-imgcodecs-dev opencv-data)
OPENCV_CFLAGS = -I/usr/include/opencv4
OPENCV_LIBS = -lopencv_objdetect -lopencv_imgcodecs -lopencv_imgproc -lopencv_core
# snow-clock, hand-mirror, rps, gesture-test: apt install libopencv-dnn-dev libopencv-imgcodecs-dev, then ./get-models.sh
DNN_LIBS = -lopencv_dnn -lopencv_imgproc -lopencv_core

all: $(PROGRAMS)

%: %.cc $(RGB_LIBDIR)/librgbmatrix.a
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

evil-eyes: evil-eyes.cc eyes-view.h view-server.h $(RGB_LIBDIR)/librgbmatrix.a
	$(CXX) $(CXXFLAGS) $(OPENCV_CFLAGS) $< -o $@ $(LDFLAGS) $(OPENCV_LIBS)

gesture-test: gesture-test.cc gesture-view.h view-server.h hand-gestures.h
	$(CXX) $(CXXFLAGS) $(OPENCV_CFLAGS) $< -o $@ $(DNN_LIBS) -lopencv_imgcodecs -lpthread

hand-mirror rps: hand-draw.h
snow-clock hand-mirror rps: %: %.cc hand-gestures.h $(RGB_LIBDIR)/librgbmatrix.a
	$(CXX) $(CXXFLAGS) $(OPENCV_CFLAGS) $< -o $@ $(LDFLAGS) $(DNN_LIBS)

$(RGB_LIBDIR)/librgbmatrix.a:
	$(MAKE) -C $(RGB_LIBDIR)

clean:
	rm -f $(PROGRAMS)

.PHONY: all clean
