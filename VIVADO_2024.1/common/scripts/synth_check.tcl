# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Out-of-context build of the packet-layer blocks, to check that they synthesise, that
# the memories become block RAM and that they meet the 200 MHz data clock on the slower device.
#
#   vivado -mode batch -source common/scripts/synth_check.tcl     (run in VIVADO_2024.1)
#
# Each block is synthesised, placed and routed alone (no I/O buffers). The ports get 1 ns of input /
# output delay, so paths through the ports are checked with 3 ns left for the block itself.
# Output: common/work/synth_check/<block>_{utilization,timing}.rpt and summary.txt (not in the repository).
# ----------------------------------------------------------------------------------------------------
set script_dir [file dirname [file normalize [info script]]]
set hdl_dir    [file normalize [file join $script_dir .. hdl]]
set out_dir    [file normalize [file join $script_dir .. work synth_check]]
file mkdir $out_dir

set part   xczu4cg-fbvb900-1-i   ;# Node A; Node B (xczu6eg-ffvc900-1-i) has the same speed grade
set period 5.000                 ;# pl_clk2 = 200 MHz

set blocks {p02_packetiser p02_mux2 p02_depacketiser}
set summary {}

foreach top $blocks {
    create_project -in_memory -part $part
    read_vhdl [list [file join $hdl_dir p02_pkg.vhd] [file join $hdl_dir $top.vhd]]
    synth_design -top $top -part $part -mode out_of_context

    create_clock -name aclk -period $period [get_ports aclk]
    set ins  [filter [all_inputs]  {NAME != aclk && NAME != link_up}]
    set_input_delay  -clock aclk 1.0 $ins
    set_output_delay -clock aclk 1.0 [all_outputs]
    if {[llength [get_ports -quiet link_up]]} {
        set_false_path -from [get_ports link_up]      ;# asynchronous, goes to a two-flop synchroniser
    }

    opt_design
    place_design
    route_design

    report_utilization    -file [file join $out_dir ${top}_utilization.rpt]
    report_timing_summary -file [file join $out_dir ${top}_timing.rpt] -max_paths 5

    set wns  [get_property SLACK [get_timing_paths -setup -max_paths 1]]
    set whs  [get_property SLACK [get_timing_paths -hold  -max_paths 1]]
    set luts [llength [get_cells -hier -filter {PRIMITIVE_GROUP == CLB && PRIMITIVE_SUBGROUP == LUT}]]
    set ffs  [llength [get_cells -hier -filter {PRIMITIVE_GROUP == REGISTER}]]
    set bram [llength [get_cells -hier -filter {PRIMITIVE_GROUP == BLOCKRAM}]]
    set lram [llength [get_cells -hier -filter {PRIMITIVE_GROUP == CLB && PRIMITIVE_SUBGROUP == LUTRAM}]]
    lappend summary [format "%-18s LUT %5d  FF %5d  block RAM %2d  LUT RAM %3d  setup slack %6.3f ns  hold slack %6.3f ns" \
                         $top $luts $ffs $bram $lram $wns $whs]
    close_project
}

set fh [open [file join $out_dir summary.txt] w]
puts $fh "part $part, clock period $period ns, out of context, placed and routed"
foreach l $summary { puts $fh $l }
close $fh
puts "SYNTH_CHECK_SUMMARY"
puts "part $part, clock period $period ns, out of context, placed and routed"
foreach l $summary { puts $l }
