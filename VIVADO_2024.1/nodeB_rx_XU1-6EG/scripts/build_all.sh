#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Node B full hardware build: Vivado project -> bitstream + XSA.
#
#   cd VIVADO_2024.1/nodeB_rx_XU1-6EG
#   scripts/build_all.sh
#
# XILINX_ROOT: folder that contains Vivado/2024.1 (default: /tools/Xilinx, the AMD installer default).
# Example: XILINX_ROOT=/opt/Xilinx scripts/build_all.sh
# ----------------------------------------------------------------------------------------------------
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
xroot="${XILINX_ROOT:-/tools/Xilinx}"
cd "$root"
mkdir -p work

# shellcheck disable=SC1091
source "$xroot/Vivado/2024.1/settings64.sh"
vivado -mode batch -nojournal -log work/create_project.log -source scripts/create_project.tcl
vivado -mode batch -nojournal -log work/build.log -source scripts/build.tcl
