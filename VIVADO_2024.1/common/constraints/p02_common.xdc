# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Constraints shared by both nodes. Board pins, UNUSEDPIN PULLNONE and over-temperature
# shutdown come from the base platform file <base>/constraints/<board>.xdc (added unchanged); the GT
# pins of each node are in <node>/constraints/<project>.xdc. The Aurora core, the AXI DMA and the
# AXI4-Stream FIFOs bring their own clock and clock-crossing constraints.
# ----------------------------------------------------------------------------------------------------

# Smaller bitstream / faster PL configuration
set_property BITSTREAM.GENERAL.COMPRESS TRUE [current_design]

# ----------------------------------------------------------------------------------------------------
# Packet layer (release 0.2): channel_up of the Aurora core (user clock) goes to two-flop
# synchronisers in p02_mux2 and p02_depacketiser (data clock). The first flop is not timed.
# ----------------------------------------------------------------------------------------------------
set_false_path -to [get_pins -hierarchical -filter {NAME =~ */link_meta_reg/D}]
