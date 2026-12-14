# ----------------------------------------------------------------------------------------------------
# ME_XU8_4CG_ST1 - constraints for the PS-only base design
# Pin locations and I/O standards: Enclustra Mercury_XU8_ST1_Reference_Design 2024.1_v1.1.3,
# reference_design/src/Mercury_XU8_ST1.tcl (full ST1 pinout: constraints/reference/).
# Note: on XU8 the DisplayPort pins sit in a 1.2 V bank (LVCMOS12), unlike XU1 (LVCMOS18).
# ----------------------------------------------------------------------------------------------------

# PL over-temperature shutdown (as in the Enclustra reference design)
set_property BITSTREAM.CONFIG.OVERTEMPSHUTDOWN ENABLE [current_design]

# Important! Do not remove: keeps every unused PL pin high impedance (Enclustra requirement).
set_property BITSTREAM.CONFIG.UNUSEDPIN PULLNONE [current_design]

# DisplayPort AUX / HPD (PS EMIO)
set_property -dict {PACKAGE_PIN AG19  IOSTANDARD LVCMOS12} [get_ports {DP_HPD}]
set_property -dict {PACKAGE_PIN AF17  IOSTANDARD LVCMOS12} [get_ports {DP_AUX_IN}]
set_property -dict {PACKAGE_PIN AH16  IOSTANDARD LVCMOS12} [get_ports {DP_AUX_OE}]
set_property -dict {PACKAGE_PIN AC19  IOSTANDARD LVCMOS12} [get_ports {DP_AUX_OUT}]

# I2C FPGA bus (PS I2C1 EMIO)
set_property -dict {PACKAGE_PIN K15   IOSTANDARD LVCMOS18} [get_ports {I2C_SCL_FPGA}]
set_property -dict {PACKAGE_PIN K14   IOSTANDARD LVCMOS18} [get_ports {I2C_SDA_FPGA}]
