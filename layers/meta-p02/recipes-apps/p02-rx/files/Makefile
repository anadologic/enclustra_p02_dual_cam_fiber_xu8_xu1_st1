# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# p02-rx - built by the PetaLinux / Yocto recipe (p02-rx.bb): CXX, CXXFLAGS and LDFLAGS come from the
# recipe environment; EGL and GLES2 from libmali-xlnx (Mali-400, ZynqMP EG devices).
# Shared headers p02_format.h / p02_hw.hpp: next to this Makefile in the recipe build
# (../p02-common/files in the layer).
# ----------------------------------------------------------------------------------------------------
TARGET := p02-rx
SRCS   := $(wildcard src/*.cpp)

P02_COMMON ?= .

CXXFLAGS += -std=c++17 -O2 -Wall -Wextra -DEGL_NO_X11 -I$(P02_COMMON)
LDLIBS   += -lEGL -lGLESv2 -lpthread

HDRS   := $(wildcard $(P02_COMMON)/*.h $(P02_COMMON)/*.hpp src/*.hpp)

$(TARGET): $(SRCS) $(HDRS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(SRCS) $(LDLIBS)

clean:
	rm -f $(TARGET)

.PHONY: clean
