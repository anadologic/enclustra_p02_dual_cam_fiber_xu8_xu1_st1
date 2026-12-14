# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# ----------------------------------------------------------------------------------------------------
# Block design of the video transport (release 0.2), the same for both nodes.
#
# Both nodes have the transmit and the receive path, so the whole video path can be tested on one
# board with the GT loopback. Node A uses the transmit path, Node B the receive path.
#
#   zynq_ultra_ps_e_0   base PS + pl_clk2 + S_AXI_HP0_FPD (frame read) + S_AXI_HP1_FPD (frame write)
#   aurora              AMD Aurora 64B/66B 12.0, as in release 0.1 (link_bd.tcl)
#   dma_tx0 / dma_tx1   AXI DMA 7.1, MM2S only, simple mode: one camera frame per transfer
#   pkt0 / pkt1         p02_packetiser (stream 0 / 1): frame -> packets
#   pkt_mux             p02_mux2: two packet streams -> fifo_tx; throws packets away while the link is down
#   fifo_tx / fifo_rx   AXI4-Stream Data FIFO, independent clocks: data clock <-> Aurora user_clk
#   depkt               p02_depacketiser: packets -> two frame streams, each frame with a trailer
#   efifo0 / efifo1     AXI4-Stream Data FIFO (4096 words): short pauses of the DMA are not a stall
#   dma_rx0 / dma_rx1   AXI DMA 7.1, S2MM only, scatter-gather: used in cyclic mode, so the PL writes
#                       the frames to a ring of buffers without software in the loop
#   regs                p02_regs: statistics and soft reset of the packet layer
#   link_ctrl, link_status, version_reg   AXI GPIO, as in release 0.1
#
# Address map (PS view, M_AXI_HPM0_FPD), 64 KB each
#   0xA000_0000  version_reg     0xA004_0000  dma_tx1
#   0xA001_0000  link_ctrl       0xA005_0000  dma_rx0
#   0xA002_0000  link_status     0xA006_0000  dma_rx1
#   0xA003_0000  dma_tx0         0xA007_0000  regs
#
# Clocks
#   pl_clk0  100 MHz  AXI-Lite of the GPIOs and the DMAs, Aurora init_clk
#   pl_clk2  200 MHz  data clock: DMA data and scatter-gather, packet layer, regs, HP0 / HP1
#   user_clk 161.13 MHz from the Aurora core: link side of fifo_tx / fifo_rx
#
# Interrupts (pl_ps_irq0): [0] dma_tx0  [1] dma_tx1  [2] dma_rx0  [3] dma_rx1 (not used by software yet)
#
# Requires: settings.tcl of the node, the base ps_config.tcl sourced, and the packet-layer sources
# (common/hdl/*.vhd) in the project (module references).
# ----------------------------------------------------------------------------------------------------

create_bd_design $bd_name

# --- PS ------------------------------------------------------------------------------------------
set ps [create_bd_cell -type ip -vlnv xilinx.com:ip:zynq_ultra_ps_e:3.5 $ps_cell_name]
apply_ps_config $ps $ps_ddr
set_property -dict [list \
  CONFIG.PSU__FPGA_PL2_ENABLE {1} \
  CONFIG.PSU__CRL_APB__PL2_REF_CTRL__FREQMHZ {200} \
  CONFIG.PSU__USE__S_AXI_GP2 {1} CONFIG.PSU__SAXIGP2__DATA_WIDTH {128} \
  CONFIG.PSU__USE__S_AXI_GP3 {1} CONFIG.PSU__SAXIGP3__DATA_WIDTH {128} \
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

# --- Frame DMAs ---------------------------------------------------------------------------------------
# Register clock (pl_clk0) and data clock (pl_clk2) differ: asynchronous clock mode, set by the block
# design itself.
foreach name {dma_tx0 dma_tx1} {
  set d [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_dma $name]
  set_property -dict [list \
    CONFIG.c_include_sg {0} \
    CONFIG.c_sg_length_width {26} \
    CONFIG.c_include_mm2s {1} \
    CONFIG.c_include_s2mm {0} \
    CONFIG.c_m_axi_mm2s_data_width {128} \
    CONFIG.c_m_axis_mm2s_tdata_width {64} \
    CONFIG.c_mm2s_burst_size {64} \
    CONFIG.c_addr_width {40} \
  ] $d
}
foreach name {dma_rx0 dma_rx1} {
  set d [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_dma $name]
  set_property -dict [list \
    CONFIG.c_include_sg {1} \
    CONFIG.c_sg_include_stscntrl_strm {0} \
    CONFIG.c_sg_length_width {26} \
    CONFIG.c_include_mm2s {0} \
    CONFIG.c_include_s2mm {1} \
    CONFIG.c_m_axi_s2mm_data_width {128} \
    CONFIG.c_s_axis_s2mm_tdata_width {64} \
    CONFIG.c_s2mm_burst_size {64} \
    CONFIG.c_addr_width {40} \
  ] $d
}

# --- Packet layer (module references, common/hdl) ------------------------------------------------------
set pk0 [create_bd_cell -type module -reference p02_packetiser pkt0]
set_property CONFIG.G_STREAM_ID {0} $pk0
set pk1 [create_bd_cell -type module -reference p02_packetiser pkt1]
set_property CONFIG.G_STREAM_ID {1} $pk1
create_bd_cell -type module -reference p02_mux2         pkt_mux
create_bd_cell -type module -reference p02_depacketiser depkt
create_bd_cell -type module -reference p02_regs         regs

# --- FIFOs ---------------------------------------------------------------------------------------------
# fifo_tx / fifo_rx cross between the data clock and the Aurora user clock.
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
# efifo0 / efifo1: 32 KB of room between the depacketiser and each frame-write DMA.
foreach name {efifo0 efifo1} {
  set f [create_bd_cell -type ip -vlnv xilinx.com:ip:axis_data_fifo $name]
  set_property -dict [list \
    CONFIG.FIFO_DEPTH {4096} \
    CONFIG.IS_ACLK_ASYNC {0} \
    CONFIG.TDATA_NUM_BYTES {8} \
    CONFIG.HAS_TKEEP {1} \
    CONFIG.HAS_TLAST {1} \
  ] $f
}

# --- Stream connections ----------------------------------------------------------------------------------
connect_bd_intf_net [get_bd_intf_pins dma_tx0/M_AXIS_MM2S] [get_bd_intf_pins pkt0/s_axis]
connect_bd_intf_net [get_bd_intf_pins dma_tx1/M_AXIS_MM2S] [get_bd_intf_pins pkt1/s_axis]
connect_bd_intf_net [get_bd_intf_pins pkt0/m_axis]         [get_bd_intf_pins pkt_mux/s0_axis]
connect_bd_intf_net [get_bd_intf_pins pkt1/m_axis]         [get_bd_intf_pins pkt_mux/s1_axis]
connect_bd_intf_net [get_bd_intf_pins pkt_mux/m_axis]      [get_bd_intf_pins fifo_tx/S_AXIS]
connect_bd_intf_net [get_bd_intf_pins fifo_tx/M_AXIS]      [get_bd_intf_pins aurora/USER_DATA_S_AXIS_TX]

connect_bd_intf_net [get_bd_intf_pins aurora/USER_DATA_M_AXIS_RX] [get_bd_intf_pins fifo_rx/S_AXIS]
connect_bd_intf_net [get_bd_intf_pins fifo_rx/M_AXIS]      [get_bd_intf_pins depkt/s_axis]
connect_bd_intf_net [get_bd_intf_pins depkt/m0_axis]       [get_bd_intf_pins efifo0/S_AXIS]
connect_bd_intf_net [get_bd_intf_pins depkt/m1_axis]       [get_bd_intf_pins efifo1/S_AXIS]
connect_bd_intf_net [get_bd_intf_pins efifo0/M_AXIS]       [get_bd_intf_pins dma_rx0/S_AXIS_S2MM]
connect_bd_intf_net [get_bd_intf_pins efifo1/M_AXIS]       [get_bd_intf_pins dma_rx1/S_AXIS_S2MM]

# Link state for the mux (throw packets away) and the depacketiser (close open frames)
connect_bd_net [get_bd_pins aurora/channel_up] [get_bd_pins pkt_mux/link_up] [get_bd_pins depkt/link_up]

# --- Statistics to the registers --------------------------------------------------------------------------
foreach {src dst} {
  pkt0/frames_sent          tx0_frames     pkt0/packets_sent      tx0_packets
  pkt1/frames_sent          tx1_frames     pkt1/packets_sent      tx1_packets
  pkt_mux/packets_sent      mux_sent       pkt_mux/packets_discarded mux_discarded
  depkt/stat_crc_err        rx_crc_err     depkt/stat_fmt_err     rx_fmt_err
  depkt/stat_ovf_drop       rx_ovf_drop    depkt/stat_link_down   rx_link_down
} {
  connect_bd_net [get_bd_pins $src] [get_bd_pins regs/$dst]
}
foreach s {0 1} {
  foreach stat {packets frames_ok frames_err lost_packets dropped last_frame stalls} {
    connect_bd_net [get_bd_pins depkt/s${s}_${stat}] [get_bd_pins regs/rx${s}_${stat}]
  }
}

# --- Frame data to DDR: HP0 = frame read (transmit), HP1 = frame write + descriptors (receive) -----------
set smc_tx [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect axi_smc_tx]
set_property -dict [list CONFIG.NUM_SI {2} CONFIG.NUM_MI {1} CONFIG.NUM_CLKS {1}] $smc_tx
connect_bd_intf_net [get_bd_intf_pins dma_tx0/M_AXI_MM2S] [get_bd_intf_pins axi_smc_tx/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins dma_tx1/M_AXI_MM2S] [get_bd_intf_pins axi_smc_tx/S01_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_tx/M00_AXI] [get_bd_intf_pins $ps_cell_name/S_AXI_HP0_FPD]

set smc_rx [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect axi_smc_rx]
set_property -dict [list CONFIG.NUM_SI {4} CONFIG.NUM_MI {1} CONFIG.NUM_CLKS {1}] $smc_rx
connect_bd_intf_net [get_bd_intf_pins dma_rx0/M_AXI_S2MM] [get_bd_intf_pins axi_smc_rx/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins dma_rx0/M_AXI_SG]   [get_bd_intf_pins axi_smc_rx/S01_AXI]
connect_bd_intf_net [get_bd_intf_pins dma_rx1/M_AXI_S2MM] [get_bd_intf_pins axi_smc_rx/S02_AXI]
connect_bd_intf_net [get_bd_intf_pins dma_rx1/M_AXI_SG]   [get_bd_intf_pins axi_smc_rx/S03_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_rx/M00_AXI] [get_bd_intf_pins $ps_cell_name/S_AXI_HP1_FPD]

# --- Link control / status / version (AXI GPIO), as in release 0.1 ----------------------------------------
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

# --- Control fabric on HPM0_FPD: pl_clk0, and pl_clk2 for regs ----------------------------------------------
set smc [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect axi_smc_ctrl]
set_property -dict [list CONFIG.NUM_SI {1} CONFIG.NUM_MI {8} CONFIG.NUM_CLKS {2}] $smc
connect_bd_intf_net [get_bd_intf_pins $ps_cell_name/M_AXI_HPM0_FPD] [get_bd_intf_pins axi_smc_ctrl/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M00_AXI] [get_bd_intf_pins version_reg/S_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M01_AXI] [get_bd_intf_pins link_ctrl/S_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M02_AXI] [get_bd_intf_pins link_status/S_AXI]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M03_AXI] [get_bd_intf_pins dma_tx0/S_AXI_LITE]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M04_AXI] [get_bd_intf_pins dma_tx1/S_AXI_LITE]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M05_AXI] [get_bd_intf_pins dma_rx0/S_AXI_LITE]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M06_AXI] [get_bd_intf_pins dma_rx1/S_AXI_LITE]
connect_bd_intf_net [get_bd_intf_pins axi_smc_ctrl/M07_AXI] [get_bd_intf_pins regs/s_axi]

# --- Clocks and resets ------------------------------------------------------------------------------
connect_bd_net [get_bd_pins $ps_cell_name/pl_clk0] \
               [get_bd_pins $ps_cell_name/maxihpm0_fpd_aclk] [get_bd_pins $ps_cell_name/maxihpm0_lpd_aclk] \
               [get_bd_pins rst_ctrl/slowest_sync_clk] [get_bd_pins axi_smc_ctrl/aclk] \
               [get_bd_pins version_reg/s_axi_aclk] [get_bd_pins link_ctrl/s_axi_aclk] \
               [get_bd_pins link_status/s_axi_aclk] \
               [get_bd_pins dma_tx0/s_axi_lite_aclk] [get_bd_pins dma_tx1/s_axi_lite_aclk] \
               [get_bd_pins dma_rx0/s_axi_lite_aclk] [get_bd_pins dma_rx1/s_axi_lite_aclk] \
               [get_bd_pins aurora/init_clk]
connect_bd_net [get_bd_pins rst_ctrl/peripheral_aresetn] \
               [get_bd_pins axi_smc_ctrl/aresetn] [get_bd_pins version_reg/s_axi_aresetn] \
               [get_bd_pins link_ctrl/s_axi_aresetn] [get_bd_pins link_status/s_axi_aresetn] \
               [get_bd_pins dma_tx0/axi_resetn] [get_bd_pins dma_tx1/axi_resetn] \
               [get_bd_pins dma_rx0/axi_resetn] [get_bd_pins dma_rx1/axi_resetn]

connect_bd_net [get_bd_pins $ps_cell_name/pl_clk2] \
               [get_bd_pins $ps_cell_name/saxihp0_fpd_aclk] [get_bd_pins $ps_cell_name/saxihp1_fpd_aclk] \
               [get_bd_pins rst_data/slowest_sync_clk] [get_bd_pins axi_smc_ctrl/aclk1] \
               [get_bd_pins dma_tx0/m_axi_mm2s_aclk] [get_bd_pins dma_tx1/m_axi_mm2s_aclk] \
               [get_bd_pins dma_rx0/m_axi_s2mm_aclk] [get_bd_pins dma_rx1/m_axi_s2mm_aclk] \
               [get_bd_pins dma_rx0/m_axi_sg_aclk]   [get_bd_pins dma_rx1/m_axi_sg_aclk] \
               [get_bd_pins axi_smc_tx/aclk] [get_bd_pins axi_smc_rx/aclk] \
               [get_bd_pins pkt0/aclk] [get_bd_pins pkt1/aclk] [get_bd_pins pkt_mux/aclk] \
               [get_bd_pins depkt/aclk] [get_bd_pins regs/s_axi_aclk] \
               [get_bd_pins efifo0/s_axis_aclk] [get_bd_pins efifo1/s_axis_aclk] \
               [get_bd_pins fifo_tx/s_axis_aclk] [get_bd_pins fifo_rx/m_axis_aclk]
connect_bd_net [get_bd_pins rst_data/peripheral_aresetn] \
               [get_bd_pins axi_smc_tx/aresetn] [get_bd_pins axi_smc_rx/aresetn] \
               [get_bd_pins fifo_tx/s_axis_aresetn] [get_bd_pins regs/s_axi_aresetn]
# The packet layer and the FIFOs behind it are reset by the system reset or by regs control bit 0
connect_bd_net [get_bd_pins regs/pl_resetn] \
               [get_bd_pins pkt0/aresetn] [get_bd_pins pkt1/aresetn] [get_bd_pins pkt_mux/aresetn] \
               [get_bd_pins depkt/aresetn] \
               [get_bd_pins efifo0/s_axis_aresetn] [get_bd_pins efifo1/s_axis_aresetn]

# Aurora user clock domain; fifo_rx is reset (active low) while the Aurora core is in system reset
connect_bd_net [get_bd_pins aurora/user_clk_out] \
               [get_bd_pins fifo_tx/m_axis_aclk] [get_bd_pins fifo_rx/s_axis_aclk]
set rx_rstn [create_bd_cell -type ip -vlnv xilinx.com:ip:util_vector_logic rx_rstn]
set_property -dict [list CONFIG.C_SIZE {1} CONFIG.C_OPERATION {not}] $rx_rstn
connect_bd_net [get_bd_pins aurora/sys_reset_out] [get_bd_pins rx_rstn/Op1]
connect_bd_net [get_bd_pins rx_rstn/Res] [get_bd_pins fifo_rx/s_axis_aresetn]

# --- Interrupts ----------------------------------------------------------------------------------------
set irq [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat irq_concat]
set_property CONFIG.NUM_PORTS {4} $irq
connect_bd_net [get_bd_pins dma_tx0/mm2s_introut] [get_bd_pins irq_concat/In0]
connect_bd_net [get_bd_pins dma_tx1/mm2s_introut] [get_bd_pins irq_concat/In1]
connect_bd_net [get_bd_pins dma_rx0/s2mm_introut] [get_bd_pins irq_concat/In2]
connect_bd_net [get_bd_pins dma_rx1/s2mm_introut] [get_bd_pins irq_concat/In3]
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
foreach {offset seg} {
  0xA0000000 version_reg/S_AXI/Reg
  0xA0010000 link_ctrl/S_AXI/Reg
  0xA0020000 link_status/S_AXI/Reg
  0xA0030000 dma_tx0/S_AXI_LITE/Reg
  0xA0040000 dma_tx1/S_AXI_LITE/Reg
  0xA0050000 dma_rx0/S_AXI_LITE/Reg
  0xA0060000 dma_rx1/S_AXI_LITE/Reg
  0xA0070000 regs/s_axi/reg0
} {
  assign_bd_address -offset $offset -range 64K -target_address_space $ps_data [get_bd_addr_segs $seg]
}
assign_bd_address   ;# DMA masters -> DDR (low + high), OCM

regenerate_bd_layout
validate_bd_design
save_bd_design
