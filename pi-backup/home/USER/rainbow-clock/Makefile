# Build on the Pi, next to ~/rpi-rgb-led-matrix
RGB_LIB_DISTRIBUTION ?= ../rpi-rgb-led-matrix
RGB_INCDIR = $(RGB_LIB_DISTRIBUTION)/include
RGB_LIBDIR = $(RGB_LIB_DISTRIBUTION)/lib

CXXFLAGS = -Wall -O3 -g -std=c++17 -I$(RGB_INCDIR)
LDFLAGS = -L$(RGB_LIBDIR) -lrgbmatrix -lrt -lm -lpthread

PROGRAMS = rainbow-clock fire snow-clock evil-eyes

# evil-eyes also needs OpenCV (apt install libopencv-objdetect-dev opencv-data)
OPENCV_CFLAGS = -I/usr/include/opencv4
OPENCV_LIBS = -lopencv_objdetect -lopencv_imgproc -lopencv_core

all: $(PROGRAMS)

%: %.cc $(RGB_LIBDIR)/librgbmatrix.a
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

evil-eyes: evil-eyes.cc $(RGB_LIBDIR)/librgbmatrix.a
	$(CXX) $(CXXFLAGS) $(OPENCV_CFLAGS) $< -o $@ $(LDFLAGS) $(OPENCV_LIBS)

$(RGB_LIBDIR)/librgbmatrix.a:
	$(MAKE) -C $(RGB_LIBDIR)

clean:
	rm -f $(PROGRAMS)

.PHONY: all clean
