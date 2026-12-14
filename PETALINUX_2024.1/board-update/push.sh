#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Copies the application packages of the last PetaLinux build to a running board
# (~/dev/p02-update), together with install.sh (~/dev/p02-install.sh). Nothing is installed by
# this script: installing needs root on the board.
#
#   ./push.sh a [user@board]        Node A, default petalinux@192.168.2.11
#   ./push.sh b [user@board]        Node B, default petalinux@192.168.2.10
#   then:  ssh -t <board> 'sudo dev/p02-install.sh'
# Also copied: ~/dev/p02-logs.sh (journal of a service) and ~/dev/p02-svc.sh (start / stop).
#
# Needs rpm2cpio and cpio on the PC. Build first, in the PetaLinux project of the node:
#   petalinux-build -c p02-tx -c p02-link        (Node A)
#   petalinux-build -c p02-rx -c p02-link        (Node B; an image build for libmali-xlnx and mali)
# A board without network (Node B on its serial console): the same files with serput.py.
# ----------------------------------------------------------------------------------------------------
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
NODE=${1:-}
case "$NODE" in
  a) PROJ=$HERE/../nodeA_tx_XU8-4CG/p02-nodea-xu8-st1; BOARD=${2:-petalinux@192.168.2.11}; MACH=refdes_xu8_st1_xczu4cg ;;
  b) PROJ=$HERE/../nodeB_rx_XU1-6EG/p02-nodeb-xu1-st1; BOARD=${2:-petalinux@192.168.2.10}; MACH=refdes_xu1_st1_xczu6eg ;;
  *) echo "usage: $0 a|b [user@board]"; exit 1 ;;
esac
RPMS=$PROJ/build/tmp/deploy/rpm
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
SSH="ssh -o BatchMode=yes -o ConnectTimeout=8"
$SSH "$BOARD" true || { echo "the board does not answer: $BOARD (power, Ethernet cable, SSH key)"; exit 1; }

latest() { ls -t "$RPMS"/$1 2>/dev/null | head -1; }
if [ "$NODE" = a ]; then
  PKGS="$(latest 'cortexa72_cortexa53/p02-tx-1.0-*.rpm') $(latest 'cortexa72_cortexa53/p02-link-1.0-*.rpm')"
  FILES="usr/bin/p02-tx usr/bin/p02-link lib/systemd/system/p02-tx.service"
else
  PKGS="$(latest 'cortexa72_cortexa53/p02-rx-1.0-*.rpm') $(latest 'cortexa72_cortexa53/p02-link-1.0-*.rpm')
        $(latest "$MACH/libmali-xlnx-r9p0*.rpm") $(latest "$MACH/kernel-module-mali-6.*.rpm")"
  FILES="usr/bin/p02-rx usr/bin/p02-rx-run.sh usr/bin/p02-link lib/systemd/system/p02-rx.service
         usr/lib/fbdev/libMali.so.9.0"
fi
mkdir -p "$STAGE/unpack" "$STAGE/p02-update/root"
(cd "$STAGE/unpack" && for r in $PKGS; do echo "package: $(basename "$r")"; rpm2cpio "$r" | cpio -idm --quiet; done)
cd "$STAGE/unpack"
[ "$NODE" = b ] && FILES="$FILES $(find lib/modules -name mali.ko)"
for f in $FILES; do
  [ -f "$f" ] || { echo "missing in the packages: $f"; exit 1; }
  install -D -m "$(stat -c %a "$f")" "$f" "$STAGE/p02-update/root/$f"
done
(cd "$STAGE/p02-update/root" && sha256sum $FILES > ../SHA256SUMS)

$SSH "$BOARD" 'mkdir -p dev && rm -rf dev/p02-update'
tar -C "$STAGE" -cf - p02-update | $SSH "$BOARD" 'tar -C dev -xf -'
# install.sh, logs.sh and svc.sh go directly into ~/dev as p02-*.sh (a sudo rule for
# /home/petalinux/dev/* does not match files in sub-folders)
for f in install logs svc; do
  $SSH "$BOARD" "cat > dev/p02-$f.sh && chmod 755 dev/p02-$f.sh" < "$HERE/$f.sh"
done
$SSH "$BOARD" 'cd dev/p02-update/root && sha256sum -c ../SHA256SUMS | grep -v ": OK$"; echo "on the board: $(find ~/dev/p02-update/root -type f | wc -l) files in ~/dev/p02-update"'
echo "install on the board:  ssh -t $BOARD 'sudo dev/p02-install.sh'"
