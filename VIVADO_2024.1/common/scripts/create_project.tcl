# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Creates the Vivado 2024.1 project of one node in <node>/work/. Called by
# <node>/scripts/create_project.tcl after the node settings are loaded.
#
# Requires (from <node>/scripts/settings.tcl): root_dir, common_dir, base_dir, board_name, part,
# project_name, bd_name, top_name.
# ----------------------------------------------------------------------------------------------------

source [file join $base_dir bd ps_config.tcl]

create_project $project_name [file join $root_dir work] -part $part -force
set_property target_language    VHDL  [current_project]
set_property simulator_language Mixed [current_project]

# Packet-layer blocks (VHDL-93): used as module references in the block design, so they must be in
# the project before the block design is built.
add_files -norecurse [glob [file join $common_dir hdl *.vhd]]
update_compile_order -fileset sources_1

source [file join $common_dir bd video_bd.tcl]

set bd_file [get_files ${bd_name}.bd]
generate_target all $bd_file
add_files -norecurse [make_wrapper -files $bd_file -top]

add_files -norecurse [file join $root_dir hdl ${top_name}.vhd]
add_files -fileset constrs_1 -norecurse [file join $base_dir constraints ${board_name}.xdc]
add_files -fileset constrs_1 -norecurse [file join $common_dir constraints p02_common.xdc]
add_files -fileset constrs_1 -norecurse [file join $root_dir constraints ${project_name}.xdc]
set_property top $top_name [current_fileset]
update_compile_order -fileset sources_1

puts "INFO: ${project_name} project created in [file join $root_dir work]"
