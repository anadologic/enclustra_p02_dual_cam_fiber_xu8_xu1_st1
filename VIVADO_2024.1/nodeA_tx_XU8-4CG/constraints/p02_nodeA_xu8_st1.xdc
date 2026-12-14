# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Node A (ME-XU8-4CG + ME-ST1): GT pins of the SFP+ link.
# Source: Enclustra pinout ../platform/constraints/reference/*.tcl (SFP_*, CLK_REF*),
# Xilinx package file. The Aurora core places its GTHE4_CHANNEL at X0Y7 from its configuration;
# these package pins must agree with that site (Vivado reports a conflict otherwise).
# ----------------------------------------------------------------------------------------------------

set_property PACKAGE_PIN L8 [get_ports GT_REFCLK_P]   ;# MGTREFCLK0P_224, Si5338 CLK3
set_property PACKAGE_PIN L7 [get_ports GT_REFCLK_N]   ;# MGTREFCLK0N_224
set_property PACKAGE_PIN K6 [get_ports SFP_TX_P]      ;# MGTHTXP3_224
set_property PACKAGE_PIN K5 [get_ports SFP_TX_N]      ;# MGTHTXN3_224
set_property PACKAGE_PIN J4 [get_ports SFP_RX_P]      ;# MGTHRXP3_224
set_property PACKAGE_PIN J3 [get_ports SFP_RX_N]      ;# MGTHRXN3_224
