# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Builds Node B (synthesis -> bitstream), checks timing and exports
# ../export/p02_nodeB_xu1_st1.xsa
#
#   cd VIVADO_2024.1/nodeB_rx_XU1-6EG
#   vivado -mode batch -source scripts/build.tcl
# ----------------------------------------------------------------------------------------------------

set root_dir [file dirname [file dirname [file normalize [info script]]]]
source [file join $root_dir scripts settings.tcl]
source [file join $common_dir scripts build.tcl]
