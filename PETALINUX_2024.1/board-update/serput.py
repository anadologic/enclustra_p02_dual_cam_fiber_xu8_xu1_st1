#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
"""Copy a file to a board over its serial console (a logged-in shell, no network).

usage: serput.py <port> <local file> <remote path>

The board image has no base64 / uudecode, so the gzip-compressed file goes as octal escapes of the
shell's printf, 150 bytes per command line (the busybox line editor takes 1024 characters), each
line acknowledged by the board before the next one is sent. At the end gunzip and an md5sum check.
About 0.75 KB of compressed data per second: fine for programs, too slow for libraries.
"""
import gzip
import hashlib
import re
import sys
import time

import serial

port, src, dst = sys.argv[1:4]
data = open(src, "rb").read()
gz = gzip.compress(data, 9)
want = hashlib.md5(data).hexdigest()
tmp = "/tmp/.serput.gz"

s = serial.Serial(port, 115200, timeout=0.2)


def run(cmd, timeout=30.0):
    s.reset_input_buffer()
    s.write((cmd + '; echo __A""CK__$?\n').encode())
    buf = b""
    t0 = time.time()
    while time.time() - t0 < timeout:
        buf += s.read(4096)
        m = re.search(rb"__ACK__(\d+)", buf)
        if m:
            return int(m.group(1)), buf.decode(errors="replace")
    raise SystemExit(f"serput: no answer to: {cmd[:60]}...")


s.write(b"\n")
time.sleep(0.3)
rc, _ = run(f"rm -f {tmp}; : > {tmp}")
if rc:
    raise SystemExit("serput: cannot create the temporary file")
t0 = time.time()
for off in range(0, len(gz), 150):
    chunk = "".join("\\%03o" % b for b in gz[off:off + 150])
    rc, _ = run(f"printf '{chunk}' >> {tmp}")
    if rc:
        raise SystemExit(f"serput: printf failed at offset {off}")
rc, out = run(f"gunzip -c {tmp} > {dst} && chmod 755 {dst} && rm -f {tmp} && md5sum {dst}")
ok = rc == 0 and want in out
print(f"serput: {src} -> {dst}: {len(data)} bytes ({len(gz)} compressed) in {time.time() - t0:.1f} s, md5 "
      + ("OK" if ok else f"MISMATCH (want {want})"))
s.close()
sys.exit(0 if ok else 1)
