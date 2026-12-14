#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# Shows the journal of a service (the journal needs root). Copied to ~/dev on the board:
#   sudo ~/dev/p02-logs.sh p02-tx [lines]        (p02-tx, p02-rx, p02-link-init, p02-si5338)
exec journalctl -b -u "${1:-p02-tx}" --no-pager -o cat -n "${2:-40}"
