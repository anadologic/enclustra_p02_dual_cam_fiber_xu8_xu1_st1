#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# Starts / stops / restarts a service (needs root). Copied to ~/dev on the board:
#   sudo ~/dev/p02-svc.sh stop|start|restart|status p02-tx        (or p02-rx)
case "$2" in
  p02-tx | p02-rx | p02-link-init | p02-si5338) exec systemctl --no-pager "$1" "$2" ;;
  *) echo "usage: $0 stop|start|restart|status p02-tx|p02-rx|p02-link-init|p02-si5338"; exit 1 ;;
esac
