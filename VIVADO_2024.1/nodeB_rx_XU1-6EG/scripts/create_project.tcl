# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Re-creates the Node B Vivado 2024.1 project in ../work/
#
#   cd VIVADO_2024.1/nodeB_rx_XU1-6EG
#   vivado -mode batch -source scripts/create_project.tcl
# ----------------------------------------------------------------------------------------------------

set root_dir [file dirname [file dirname [file normalize [info script]]]]
source [file join $root_dir scripts settings.tcl]
source [file join $common_dir scripts create_project.tcl]
