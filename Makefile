CXX      ?= g++
CXXFLAGS ?= -O2 -g
CXXFLAGS += -shared -fPIC -std=c++2b -Wno-c++11-narrowing -Wall -Wextra

PKGS         = hyprland
PKG_PREFIX  := $(shell pkg-config --variable=prefix $(PKGS))
PKG_CFLAGS  := $(shell pkg-config --cflags $(PKGS))
# Prefer the distro's headers in /usr/include; otherwise use the pkg-config prefix
# (hyprpm's header cache). Override with: make HEADER_ROOT=/path/to/include
HEADER_ROOT ?= $(if $(wildcard /usr/include/hyprland/src/version.h),/usr/include,$(PKG_PREFIX))
INCLUDES     = -I$(HEADER_ROOT) -I$(HEADER_ROOT)/hyprland/protocols -I$(HEADER_ROOT)/hyprland -I$(HEADER_ROOT)/hyprland/src \
               $(filter-out -I$(PKG_PREFIX) -I$(PKG_PREFIX)/%,$(PKG_CFLAGS))

TARGET    = fourfinger-tap.so
SRC       = main.cpp TapDetector.cpp
HEADERS   = TapDetector.hpp
HEADER_DEPS = $(wildcard $(HEADER_ROOT)/hyprland/src/version.h)

TEST_BIN  = tests/test_tap_detector

all: $(TARGET)

$(TARGET): $(SRC) $(HEADERS) $(HEADER_DEPS)
	@test -n "$(HEADER_ROOT)" || { echo "error: Hyprland headers not found. Install them, run 'hyprpm update', or pass HEADER_ROOT=/path/to/include" >&2; exit 1; }
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(SRC) -o $@

$(TEST_BIN): tests/test_tap_detector.cpp TapDetector.cpp TapDetector.hpp
	$(CXX) -O2 -g -std=c++2b -Wall -Wextra tests/test_tap_detector.cpp TapDetector.cpp -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -f $(TARGET) $(TEST_BIN)

.PHONY: all test clean
