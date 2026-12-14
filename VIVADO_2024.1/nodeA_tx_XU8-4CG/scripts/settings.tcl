# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Node A (p02_nodeA_xu8_st1) - Vivado 2024.1 settings
#
# Board settings (part, PS DDR preset, Vivado version check), the PS configuration and the pin
# constraints of the ME_XU8_4CG_ST1 base platform are in platform/ of this node folder.
# Requires: root_dir (this node folder) set by the calling script.
# ----------------------------------------------------------------------------------------------------

set base_dir   [file join $root_dir platform]
set common_dir [file normalize [file join $root_dir .. common]]
source [file join $base_dir scripts settings.tcl]

set project_name p02_nodeA_xu8_st1
set bd_name      ${project_name}_bd
set top_name     ${project_name}_top
set ps_cell_name zynq_ultra_ps_e_0

# Release identification, read by Linux from version_reg (AXI GPIO, both channels inputs)
set p02_magic    0x50303241   ;# "P02A"
set p02_version  0x00000200   ;# 0.2.0 (major << 16 | minor << 8 | patch): video transport (packet layer, 4 frame DMAs)

# SFP+ cage of the ME-ST1 on this module: GTH quad 224 channel 3, reference clock MGTREFCLK0_224
# from Si5338 output CLK3 (156.25 MHz once Linux has programmed the Si5338)
set aurora_quad  X0Y1
set aurora_lane  X0Y7
