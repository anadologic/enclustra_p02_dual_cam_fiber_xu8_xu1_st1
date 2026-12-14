# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Block design of the link bring-up step (release 0.1), the same for both nodes.
#
# KEPT FOR REFERENCE: this is the hardware of the link tests in AURORA_LINK.md. The build
# (common/scripts/create_project.tcl) uses video_bd.tcl (release 0.2) now.
#
#   zynq_ultra_ps_e_0   base PS (ps_config.tcl of the node's base platform) + pl_clk2 + S_AXI_HP0_FPD
#   aurora              AMD Aurora 64B/66B 12.0: 1 lane, 10.3125 Gb/s, 156.25 MHz reference clock
#                       (Si5338 on the ME-ST1), framing, duplex, CRC, shared logic in the core
#   axi_dma             AMD AXI DMA 7.1, simple mode: MM2S = test data to the link, S2MM = data from it
#   fifo_tx / fifo_rx   AXI4-Stream Data FIFO 2.0, independent clocks: data clock <-> Aurora user_clk
#   link_ctrl           AXI GPIO, outputs: [0] pma_init  [1] reset_pb  [4:2] loopback  [5] power_down
#                       (default 0x03: GT and Aurora held in reset until Linux has set up the Si5338)
#   link_status         AXI GPIO, inputs:  [0] channel_up  [1] lane_up  [2] gt_pll_lock  [3] hard_err
#                       [4] soft_err  [5] mmcm_not_locked  [6] gt_powergood  [7] link_reset_out
#                       [8] sys_reset_out  [9] gt_reset_out
#   version_reg         AXI GPIO, ch1 = magic ("P02A" / "P02B"), ch2 = version (read-only)
#   DP AUX / HPD, IIC_FPGA  base ST1 EMIO ports (as in the Enclustra reference designs)
#
# Address map (PS view, M_AXI_HPM0_FPD)
#   0xA000_0000  64 KB  version_reg
#   0xA001_0000  64 KB  link_ctrl
#   0xA002_0000  64 KB  link_status
#   0xA003_0000  64 KB  axi_dma
#
# Clocks
#   pl_clk0  100 MHz  AXI-Lite control, GPIOs, DMA registers, Aurora init_clk (free running)
#   pl_clk2  200 MHz  data clock: DMA data path, S_AXI_HP0_FPD, FIFO side towards the DMA
#   user_clk 161.13 MHz from the Aurora core (10.3125 Gb/s / 64): FIFO side towards the link
# Every AXI-Lite slave is clocked by pl_clk0, so register access never depends on the GT clock:
# without the Si5338 clock there is no user_clk, but Linux can still read the status.
#
# Interrupts (pl_ps_irq0): [0] axi_dma mm2s_introut   [1] axi_dma s2mm_introut
#
# Requires: settings.tcl of the node (part, ps_ddr, bd_name, ps_cell_name, p02_magic, p02_version,
# aurora_quad, aurora_lane) and the base ps_config.tcl sourced.
# ----------------------------------------------------------------------------------------------------

create_bd_design $bd_name

# --- PS ------------------------------------------------------------------------------------------
set ps [create_bd_cell -type ip -vlnv xilinx.com:ip:zynq_ultra_ps_e:3.5 $ps_cell_name]
apply_ps_config $ps $ps_ddr
set_property -dict [list \
  CONFIG.PSU__FPGA_PL2_ENABLE {1} \
  CONFIG.PSU__CRL_APB__PL2_REF_CTRL__FREQMHZ {200} \
  CONFIG.PSU__USE__S_AXI_GP2 {1} CONFIG.PSU__SAXIGP2__DATA_WIDTH {128} \
  CONFIG.PSU__USE__IRQ0 {1} \
] $ps

# --- Resets ----------------------------------------------------------------------------------------
set rst_ctrl [create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset rst_ctrl]
set rst_data [create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset rst_data]
connect_bd_net [get_bd_pins $ps_cell_name/pl_resetn0] \
               [get_bd_pins rst_ctrl/ext_reset_in] [get_bd_pins rst_data/ext_reset_in]

# --- Aurora 64B/66B ----------------------------------------------------------------------------------
set au [create_bd_cell -type ip -vlnv xilinx.com:ip:aurora_64b66b:12.0 aurora]
set_property -dict [list \
  CONFIG.C_AURORA_LANES {1} \
  CONFIG.C_LINE_RATE {10.3125} \
  CONFIG.C_REFCLK_FREQUENCY {156.25} \
  CONFIG.C_INIT_CLK {100} \
  CONFIG.C_START_QUAD Quad_$aurora_quad \
  CONFIG.C_START_LANE $aurora_lane \
  CONFIG.C_REFCLK_SOURCE MGTREFCLK0_of_Quad_$aurora_quad \
  CONFIG.interface_mode {Framing} \
  CONFIG.dataflow_config {Duplex} \
  CONFIG.flow_mode {None} \
  CONFIG.crc_mode {true} \
  CONFIG.drp_mode {Native} \
  CONFIG.SupportLevel {1} \
  CONFIG.SINGLEEND_INITCLK {true} \
] $au

# --- AXI DMA (simple mode), 64-bit streams ------------------------------------------------------------
# Register clock (pl_clk0) and data clock (pl_clk2) differ: the block design sets the DMA to
# asynchronous clock mode by itself (C_PRMRY_IS_ACLK_ASYNC = 1, read-only parameter).
set dma [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_dma axi_dma]
set_property -dict [list \
  CONFIG.c_include_sg {0} \
  CONFIG.c_sg_length_width {26} \
  CONFIG.c_m_axi_mm2s_data_width {128} \
  CONFIG.c_m_axis_mm2s_tdata_width {64} \
  CONFIG.c_m_axi_s2mm_data_width {128} \
  CONFIG.c_s_axis_s2mm_tdata_width {64} \
  CONFIG.c_mm2s_burst_size {64} \
  CONFIG.c_s2mm_burst_size {64} \
  CONFIG.c_addr_width {40} \
] $dma

# --- Clock-domain crossing FIFOs ------------------------------------------------------------------
# fifo_rx: the Aurora RX interface has no TREADY, so the FIFO must absorb the DMA write latency.
foreach {name depth} {fifo_tx 1024 fifo_rx 4096} {
  set f [create_bd_cell -type ip -vlnv xilinx.com:ip:axis_data_fifo $name]
  set_property -dict [list \
    CONFIG.FIFO_DEPTH $depth \
    CONFIG.IS_ACLK_ASYNC {1} \
    CONFIG.TDATA_NUM_BYTES {8} \
    CONFIG.HAS_TKEEP {1} \
    CONFIG.HAS_TLAST {1} \
  ] $f
}

connect_bd_intf_net [get_bd_intf_pins axi_dma/M_AXIS_MM2S] [get_bd_intf_pins fifo_tx/S_AXIS]
connect_bd_intf_net [get_bd_intf_pins fifo_tx/M_AXIS]      [get_bd_intf_pins aurora/USER_DATA_S_AXIS_TX]
connect_bd_intf_net [get_bd_intf_pins aurora/USER_DATA_M_AXIS_RX] [get_bd_intf_pins fifo_rx/S_AXIS]
connect_bd_intf_net [get_bd_intf_pins fifo_rx/M_AXIS]      [get_bd_intf_pins axi_dma/S_AXIS_S2MM]

# DMA data to DDR through S_AXI_HP0_FPD
set smc_data [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect axi_smc_data]
set_property -dict [list CONFIG.NUM_SI {2} CONFIG.NUM_MI {1} CONFIG.NUM_CLKS {1}] $smc_data
connect_bd_intf_net [get_bd_intf_pins axi_dma/M_AXI_MM2S] [get_bd_intf_pins axi_smc_data/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_dma/M_AXI_S2MM] [get_bd_intf_pins axi_smc_data/S01_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_data/M00_AXI] [get_bd_intf_pins $ps_cell_name/S_AXI_HP0_FPD]

# --- Link control / status / version (AXI GPIO) -------------------------------------------------------
set ctrl [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio link_ctrl]
set_property -dict [list \
  CONFIG.C_GPIO_WIDTH {6} CONFIG.C_ALL_OUTPUTS {1} CONFIG.C_DOUT_DEFAULT {0x00000003} \
] $ctrl
foreach {name from to} {sl_pma_init 0 0 sl_reset_pb 1 1 sl_loopback 4 2 sl_power_down 5 5} {
  set s [create_bd_cell -type ip -vlnv xilinx.com:ip:xlslice $name]
  set_property -dict [list CONFIG.DIN_WIDTH {6} CONFIG.DIN_FROM $from CONFIG.DIN_TO $to] $s
  connect_bd_net [get_bd_pins link_ctrl/gpio_io_o] [get_bd_pins $name/Din]
}
connect_bd_net [get_bd_pins sl_pma_init/Dout]   [get_bd_pins aurora/pma_init]
connect_bd_net [get_bd_pins sl_reset_pb/Dout]   [get_bd_pins aurora/reset_pb]
connect_bd_net [get_bd_pins sl_loopback/Dout]   [get_bd_pins aurora/loopback]
connect_bd_net [get_bd_pins sl_power_down/Dout] [get_bd_pins aurora/power_down]

set status [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio link_status]
set_property -dict [list CONFIG.C_GPIO_WIDTH {10} CONFIG.C_ALL_INPUTS {1}] $status
set st_cat [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat status_concat]
set_property CONFIG.NUM_PORTS {10} $st_cat
set i 0
foreach pin {channel_up lane_up gt_pll_lock hard_err soft_err mmcm_not_locked_out gt_powergood \
             link_reset_out sys_reset_out gt_reset_out} {
  connect_bd_net [get_bd_pins aurora/$pin] [get_bd_pins status_concat/In$i]
  incr i
}
connect_bd_net [get_bd_pins status_concat/dout] [get_bd_pins link_status/gpio_io_i]

set ver [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio version_reg]
set_property -dict [list \
  CONFIG.C_IS_DUAL {1} \
  CONFIG.C_ALL_INPUTS {1}   CONFIG.C_GPIO_WIDTH {32} \
  CONFIG.C_ALL_INPUTS_2 {1} CONFIG.C_GPIO2_WIDTH {32} \
] $ver
set c_magic [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant version_magic]
set_property -dict [list CONFIG.CONST_WIDTH {32} CONFIG.CONST_VAL $p02_magic] $c_magic
set c_ver   [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant version_value]
set_property -dict [list CONFIG.CONST_WIDTH {32} CONFIG.CONST_VAL $p02_version] $c_ver
connect_bd_net [get_bd_pins version_magic/dout] [get_bd_pins version_reg/gpio_io_i]
connect_bd_net [get_bd_pins version_value/dout] [get_bd_pins version_reg/gpio2_io_i]

# --- Control fabric on HPM0_FPD (pl_clk0) --------------------------------------------------------------
set smc [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect axi_smc_ctrl]
set_property -dict [list CONFIG.NUM_SI {1} CONFIG.NUM_MI {4} CONFIG.NUM_CLKS {1}] $smc
connect_bd_intf_net [get_bd_intf_pins $ps_cell_name/M_AXI_HPM0_FPD] [get_bd_intf_pins axi_smc_ctrl/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M00_AXI] [get_bd_intf_pins version_reg/S_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M01_AXI] [get_bd_intf_pins link_ctrl/S_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M02_AXI] [get_bd_intf_pins link_status/S_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M03_AXI] [get_bd_intf_pins axi_dma/S_AXI_LITE]

# --- Clocks and resets ------------------------------------------------------------------------------
connect_bd_net [get_bd_pins $ps_cell_name/pl_clk0] \
               [get_bd_pins $ps_cell_name/maxihpm0_fpd_aclk] [get_bd_pins $ps_cell_name/maxihpm0_lpd_aclk] \
               [get_bd_pins rst_ctrl/slowest_sync_clk] [get_bd_pins axi_smc_ctrl/aclk] \
               [get_bd_pins version_reg/s_axi_aclk] [get_bd_pins link_ctrl/s_axi_aclk] \
               [get_bd_pins link_status/s_axi_aclk] [get_bd_pins axi_dma/s_axi_lite_aclk] \
               [get_bd_pins aurora/init_clk]
connect_bd_net [get_bd_pins rst_ctrl/peripheral_aresetn] \
               [get_bd_pins axi_smc_ctrl/aresetn] [get_bd_pins version_reg/s_axi_aresetn] \
               [get_bd_pins link_ctrl/s_axi_aresetn] [get_bd_pins link_status/s_axi_aresetn] \
               [get_bd_pins axi_dma/axi_resetn]

connect_bd_net [get_bd_pins $ps_cell_name/pl_clk2] \
               [get_bd_pins $ps_cell_name/saxihp0_fpd_aclk] [get_bd_pins rst_data/slowest_sync_clk] \
               [get_bd_pins axi_dma/m_axi_mm2s_aclk] [get_bd_pins axi_dma/m_axi_s2mm_aclk] \
               [get_bd_pins axi_smc_data/aclk] \
               [get_bd_pins fifo_tx/s_axis_aclk] [get_bd_pins fifo_rx/m_axis_aclk]
connect_bd_net [get_bd_pins rst_data/peripheral_aresetn] \
               [get_bd_pins axi_smc_data/aresetn] [get_bd_pins fifo_tx/s_axis_aresetn]

# Aurora user clock domain; fifo_rx is reset (active low) while the Aurora core is in system reset
connect_bd_net [get_bd_pins aurora/user_clk_out] \
               [get_bd_pins fifo_tx/m_axis_aclk] [get_bd_pins fifo_rx/s_axis_aclk]
set rx_rstn [create_bd_cell -type ip -vlnv xilinx.com:ip:util_vector_logic rx_rstn]
set_property -dict [list CONFIG.C_SIZE {1} CONFIG.C_OPERATION {not}] $rx_rstn
connect_bd_net [get_bd_pins aurora/sys_reset_out] [get_bd_pins rx_rstn/Op1]
connect_bd_net [get_bd_pins rx_rstn/Res] [get_bd_pins fifo_rx/s_axis_aresetn]

# --- Interrupts ----------------------------------------------------------------------------------------
set irq [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat irq_concat]
set_property CONFIG.NUM_PORTS {2} $irq
connect_bd_net [get_bd_pins axi_dma/mm2s_introut] [get_bd_pins irq_concat/In0]
connect_bd_net [get_bd_pins axi_dma/s2mm_introut] [get_bd_pins irq_concat/In1]
connect_bd_net [get_bd_pins irq_concat/dout] [get_bd_pins $ps_cell_name/pl_ps_irq0]

# --- External ports: SFP+ (GT serial), GT reference clock, ST1 EMIO ports ------------------------------
make_bd_intf_pins_external [get_bd_intf_pins aurora/GT_DIFF_REFCLK1]
set_property name GT_REFCLK [get_bd_intf_ports GT_DIFF_REFCLK1_0]
make_bd_intf_pins_external [get_bd_intf_pins aurora/GT_SERIAL_TX]
set_property name SFP_TX [get_bd_intf_ports GT_SERIAL_TX_0]
make_bd_intf_pins_external [get_bd_intf_pins aurora/GT_SERIAL_RX]
set_property name SFP_RX [get_bd_intf_ports GT_SERIAL_RX_0]

create_bd_port -dir O DP_AUX_OUT
create_bd_port -dir O DP_AUX_OE_N
create_bd_port -dir I DP_AUX_IN
create_bd_port -dir I DP_HPD
connect_bd_net [get_bd_ports DP_AUX_OUT]  [get_bd_pins $ps_cell_name/dp_aux_data_out]
connect_bd_net [get_bd_ports DP_AUX_OE_N] [get_bd_pins $ps_cell_name/dp_aux_data_oe_n]
connect_bd_net [get_bd_ports DP_AUX_IN]   [get_bd_pins $ps_cell_name/dp_aux_data_in]
connect_bd_net [get_bd_ports DP_HPD]      [get_bd_pins $ps_cell_name/dp_hot_plug_detect]
create_bd_intf_port -mode Master -vlnv xilinx.com:interface:iic_rtl:1.0 IIC_FPGA
connect_bd_intf_net [get_bd_intf_ports IIC_FPGA] [get_bd_intf_pins $ps_cell_name/IIC_1]

# --- Addresses ------------------------------------------------------------------------------------------
set ps_data [get_bd_addr_spaces $ps_cell_name/Data]
assign_bd_address -offset 0xA0000000 -range 64K -target_address_space $ps_data [get_bd_addr_segs version_reg/S_AXI/Reg]
assign_bd_address -offset 0xA0010000 -range 64K -target_address_space $ps_data [get_bd_addr_segs link_ctrl/S_AXI/Reg]
assign_bd_address -offset 0xA0020000 -range 64K -target_address_space $ps_data [get_bd_addr_segs link_status/S_AXI/Reg]
assign_bd_address -offset 0xA0030000 -range 64K -target_address_space $ps_data [get_bd_addr_segs axi_dma/S_AXI_LITE/Reg]
assign_bd_address   ;# DMA masters -> DDR (low + high), OCM

regenerate_bd_layout
validate_bd_design
save_bd_design
