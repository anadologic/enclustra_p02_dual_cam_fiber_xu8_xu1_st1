# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Builds one node (synthesis -> bitstream), checks timing and exports the XSA to
# <node>/export/. Called by <node>/scripts/build.tcl after the node settings are loaded.
# ----------------------------------------------------------------------------------------------------

if {[catch {current_project}]} {
  open_project [file join $root_dir work ${project_name}.xpr]
}

reset_run synth_1
launch_runs impl_1 -to_step write_bitstream -jobs 8
wait_on_run impl_1

if {[get_property PROGRESS [get_runs impl_1]] ne "100%"} {
  error "${project_name}: implementation failed, see [get_property DIRECTORY [get_runs impl_1]]"
}

open_run impl_1
set report_dir [file join $root_dir work reports]
file mkdir $report_dir
report_utilization    -file [file join $report_dir ${project_name}_utilization.rpt]
report_timing_summary -file [file join $report_dir ${project_name}_timing_summary.rpt]
report_clock_interaction -file [file join $report_dir ${project_name}_clock_interaction.rpt]

set worst_path [get_timing_paths -quiet -max_paths 1 -nworst 1 -setup]
if {[llength $worst_path] == 0} {
  puts "INFO: ${project_name} has no constrained timing paths"
} else {
  set wns [get_property SLACK $worst_path]
  puts "INFO: ${project_name} worst setup slack: $wns ns"
  if {$wns < 0} {
    error "${project_name}: timing not met (WNS $wns ns)"
  }
}
set whs [get_property SLACK [get_timing_paths -quiet -max_paths 1 -nworst 1 -hold]]
puts "INFO: ${project_name} worst hold slack: $whs ns"
if {$whs ne "" && $whs < 0} {
  error "${project_name}: hold timing not met (WHS $whs ns)"
}

file mkdir [file join $root_dir export]
write_hw_platform -fixed -include_bit -force -file [file join $root_dir export ${project_name}.xsa]
puts "INFO: exported [file join $root_dir export ${project_name}.xsa]"
