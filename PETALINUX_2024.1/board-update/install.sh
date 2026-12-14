#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Installs the applications of the last PetaLinux build on a running board, without
# writing the SD card again, and enables their services (start at boot). Copied to the board by
# push.sh, next to the folder p02-update with the files.
#
#   on the board, as root:   sudo ~/dev/p02-install.sh
#
# Node A: p02-tx, p02-link, p02-tx.service.
# Node B: p02-rx, p02-rx-run.sh, p02-link, p02-rx.service, the fbdev libMali and the Mali kernel
#         module (an image built with p02-rx has the last two already).
# Every file below p02-update/root goes to the same path below /.
# ----------------------------------------------------------------------------------------------------
set -e
D=$(cd "$(dirname "$0")" && pwd)
R=$D/p02-update/root

if [ "$(id -u)" != 0 ]; then
  echo "run as root:  sudo $0"
  exit 1
fi
[ -d "$R" ] || { echo "no files in $R: run push.sh on the PC first"; exit 1; }
(cd "$R" && sha256sum -c ../SHA256SUMS > /dev/null) || { echo "the copied files are damaged, run push.sh again"; exit 1; }

for s in p02-tx p02-rx; do
  systemctl stop "$s" 2>/dev/null || true
done
(cd "$R" && find . -type f) | while read -r f; do
  f=${f#./}
  install -D -m "$(stat -c %a "$R/$f")" "$R/$f" "/$f"
  echo "  /$f"
done
if [ -f "$R/lib/modules/$(uname -r)/updates/mali.ko" ]; then
  depmod -a
  modprobe mali || echo "the Mali module did not load (kernel $(uname -r))"
fi
systemctl daemon-reload
for s in p02-tx p02-rx; do
  if [ -f "$R/lib/systemd/system/$s.service" ]; then
    systemctl enable "$s"
    systemctl restart "$s"
    echo "$s.service: enabled, $(systemctl is-active "$s")"
  fi
done
sync
