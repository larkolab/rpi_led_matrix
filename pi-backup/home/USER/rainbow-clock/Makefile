# Build on the Pi, next to ~/rpi-rgb-led-matrix
RGB_LIB_DISTRIBUTION ?= ../rpi-rgb-led-matrix
RGB_INCDIR = $(RGB_LIB_DISTRIBUTION)/include
RGB_LIBDIR = $(RGB_LIB_DISTRIBUTION)/lib

CXXFLAGS = -Wall -O3 -g -std=c++17 -I$(RGB_INCDIR)
LDFLAGS = -L$(RGB_LIBDIR) -lrgbmatrix -lrt -lm -lpthread

PROGRAMS = rainbow-clock fire snow-clock

all: $(PROGRAMS)

%: %.cc $(RGB_LIBDIR)/librgbmatrix.a
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

$(RGB_LIBDIR)/librgbmatrix.a:
	$(MAKE) -C $(RGB_LIBDIR)

clean:
	rm -f $(PROGRAMS)

.PHONY: all clean
