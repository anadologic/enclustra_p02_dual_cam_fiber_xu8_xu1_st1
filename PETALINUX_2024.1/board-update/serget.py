#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
"""Copy a file from a board over its serial console: gzip | od on the board, hex text back.

usage: serget.py <port> <remote file> <local file>
"""
import gzip
import hashlib
import re
import sys
import time

import serial

port, src, dst = sys.argv[1:4]
s = serial.Serial(port, 115200, timeout=0.5)
s.write(b"\n")
time.sleep(0.3)
s.reset_input_buffer()
s.write(f'md5sum {src}; echo __B""EGIN__; gzip -c {src} | od -An -v -tx1; echo __E""ND__\n'.encode())
buf = b""
t0 = time.time()
while time.time() - t0 < 600:
    buf += s.read(65536)
    if b"__END__" in buf:
        break
s.close()
text = buf.decode(errors="replace")
md5 = re.search(r"\b([0-9a-f]{32})\b", text.split("__BEGIN__")[0])
body = text.split("__BEGIN__")[-1].split("__END__")[0]
data = gzip.decompress(bytes.fromhex("".join(re.findall(r"\b[0-9a-f]{2}\b", body))))
open(dst, "wb").write(data)
ok = md5 and hashlib.md5(data).hexdigest() == md5.group(1)
print(f"serget: {src} -> {dst}: {len(data)} bytes in {time.time() - t0:.1f} s, md5 {'OK' if ok else 'MISMATCH'}")
sys.exit(0 if ok else 1)
