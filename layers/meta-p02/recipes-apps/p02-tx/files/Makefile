# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# p02-tx - built by the PetaLinux / Yocto recipe (p02-tx.bb): CXX, CXXFLAGS, LDFLAGS and pkg-config
# come from the recipe environment (aravis-0.8 from the aravis recipe of meta-p02).
# Shared headers p02_format.h / p02_hw.hpp: next to this Makefile in the recipe build
# (../p02-common/files in the layer).
# ----------------------------------------------------------------------------------------------------
TARGET := p02-tx
SRCS   := $(wildcard src/*.cpp)

P02_COMMON ?= .

CXXFLAGS += -std=c++17 -O2 -Wall -Wextra -I$(P02_COMMON) $(shell pkg-config --cflags aravis-0.8)
LDLIBS   += $(shell pkg-config --libs aravis-0.8) -lpthread

HDRS   := $(wildcard $(P02_COMMON)/*.h $(P02_COMMON)/*.hpp)

$(TARGET): $(SRCS) $(HDRS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(SRCS) $(LDLIBS)

clean:
	rm -f $(TARGET)

.PHONY: clean
