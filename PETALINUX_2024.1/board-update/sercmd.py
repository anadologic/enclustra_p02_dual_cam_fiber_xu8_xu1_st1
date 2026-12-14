#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
"""Run one shell command on a board's serial console (already logged in) and print the output.

usage: sercmd.py <port> "<command>" [timeout_s]

For a board that is not on the network (the PC has one Ethernet port; Node B is reached through
the USB-UART of the ME-ST1, e.g. /dev/ttyUSB1). Log in on the console first (picocom), then leave
the terminal program without logging out (picocom: Ctrl-A Ctrl-Q).

The command is followed by an end marker with the exit code. The marker is written as __E""ND__
so that the echo of the typed line does not match; only the real output "__END__<code>" ends the
read. Nothing else is sent (no Ctrl-C), so background jobs started earlier keep running.
"""
import re
import sys
import time

import serial

port, cmd = sys.argv[1], sys.argv[2]
timeout = float(sys.argv[3]) if len(sys.argv) > 3 else 30.0

s = serial.Serial(port, 115200, timeout=0.2)
s.write(b"\n")
time.sleep(0.5)
s.reset_input_buffer()
s.write((cmd + '; echo __E""ND__$?\n').encode())

buf = b""
t0 = time.time()
code = None
while time.time() - t0 < timeout:
    buf += s.read(4096)
    m = re.search(rb"__END__(\d+)", buf)
    if m:
        code = int(m.group(1))
        buf += s.read(4096)
        break
s.close()

text = buf.decode(errors="replace").replace("\r", "")
out = [l for l in text.split("\n") if '__E""ND__' not in l and "__END__" not in l]
print("\n".join(out).strip())
if code is None:
    print(f"[sercmd] no end marker within {timeout:.0f} s (not logged in, or the command is still running)")
    sys.exit(124)
sys.exit(code)
