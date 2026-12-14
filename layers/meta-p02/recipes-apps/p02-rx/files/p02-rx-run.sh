#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# p02-rx-run.sh - starts p02-rx (run as root: /dev/mem, framebuffer):
#   * libMali fbdev backend first in the library path (the rootfs default is another backend);
#     the links live in /run/p02/lib (tmpfs)
#   * framebuffer console unbound, so the console does not draw over the video
# Usage: p02-rx-run.sh [p02-rx options]     (p02-rx is taken from the folder of this script)
# ----------------------------------------------------------------------------------------------------
D=$(cd "$(dirname "$0")" && pwd)
L=/run/p02/lib
mkdir -p "$L"
for l in libMali.so.9 libEGL.so.1 libGLESv2.so.2; do
  ln -sf /usr/lib/fbdev/libMali.so.9.0 "$L/$l"
done
for v in /sys/class/vtconsole/vtcon*; do
  grep -q "frame buffer" "$v/name" 2>/dev/null && echo 0 > "$v/bind"
done
export LD_LIBRARY_PATH="$L${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$D/p02-rx" "$@"
