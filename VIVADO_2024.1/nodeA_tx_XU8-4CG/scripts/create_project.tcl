# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Re-creates the Node A Vivado 2024.1 project in ../work/
#
#   cd VIVADO_2024.1/nodeA_tx_XU8-4CG
#   vivado -mode batch -source scripts/create_project.tcl
# ----------------------------------------------------------------------------------------------------

set root_dir [file dirname [file dirname [file normalize [info script]]]]
source [file join $root_dir scripts settings.tcl]
source [file join $common_dir scripts create_project.tcl]
