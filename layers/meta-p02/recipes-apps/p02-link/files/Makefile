# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# p02-link - built by the PetaLinux / Yocto recipe (p02-link.bb): CXX, CXXFLAGS and LDFLAGS come from
# the recipe environment. On a PC: make CXX=aarch64-linux-gnu-g++
# ----------------------------------------------------------------------------------------------------
TARGET := p02-link
SRCS   := $(wildcard src/*.cpp)

# Shared headers p02_format.h / p02_hw.hpp: next to this Makefile in the recipe build; on a PC
#   make CXX=aarch64-linux-gnu-g++ P02_COMMON=../../p02-common/files
P02_COMMON ?= .

CXXFLAGS += -std=c++17 -O2 -Wall -Wextra -I$(P02_COMMON)
LDLIBS   += -lpthread

HDRS   := $(wildcard $(P02_COMMON)/*.h $(P02_COMMON)/*.hpp)

$(TARGET): $(SRCS) $(HDRS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(SRCS) $(LDLIBS)

clean:
	rm -f $(TARGET)

.PHONY: clean
