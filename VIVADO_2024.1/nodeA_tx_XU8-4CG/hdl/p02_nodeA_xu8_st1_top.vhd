-- SPDX-License-Identifier: MIT
-- Copyright (c) 2026 ANADOLOGIC
-- ----------------------------------------------------------------------------------------------------
-- Node A (ME-XU8-4CG + ME-ST1) - top level
--
-- Block design wrapper plus the ST1 ports of the base design: DisplayPort AUX output enable
-- (inverted) and the I2C FPGA bus (IOBUFs in the wrapper). The SFP+ lanes and the GT reference
-- clock go straight to the Aurora core (GTH quad 224).
-- ----------------------------------------------------------------------------------------------------

library ieee;
use ieee.std_logic_1164.all;

entity p02_nodeA_xu8_st1_top is
  port (
    DP_HPD       : in    std_logic;
    DP_AUX_IN    : in    std_logic;
    DP_AUX_OE    : out   std_logic;
    DP_AUX_OUT   : out   std_logic;

    I2C_SCL_FPGA : inout std_logic;
    I2C_SDA_FPGA : inout std_logic;

    GT_REFCLK_P  : in    std_logic;   -- MGTREFCLK0P_224, Si5338 CLK3 (CLK_REF on connector C)
    GT_REFCLK_N  : in    std_logic;
    SFP_TX_P     : out   std_logic;   -- SFP+ cage J1100
    SFP_TX_N     : out   std_logic;
    SFP_RX_P     : in    std_logic;
    SFP_RX_N     : in    std_logic
  );
end entity p02_nodeA_xu8_st1_top;

architecture rtl of p02_nodeA_xu8_st1_top is

  signal dp_aux_oe_n : std_logic;

begin

  i_bd : entity work.p02_nodeA_xu8_st1_bd_wrapper
    port map (
      DP_AUX_OUT      => DP_AUX_OUT,
      DP_AUX_OE_N     => dp_aux_oe_n,
      DP_AUX_IN       => DP_AUX_IN,
      DP_HPD          => DP_HPD,
      IIC_FPGA_scl_io => I2C_SCL_FPGA,
      IIC_FPGA_sda_io => I2C_SDA_FPGA,
      GT_REFCLK_clk_p => GT_REFCLK_P,
      GT_REFCLK_clk_n => GT_REFCLK_N,
      SFP_TX_txp(0)   => SFP_TX_P,   -- the wrapper has 1-lane vectors
      SFP_TX_txn(0)   => SFP_TX_N,
      SFP_RX_rxp(0)   => SFP_RX_P,
      SFP_RX_rxn(0)   => SFP_RX_N
    );

  DP_AUX_OE <= not dp_aux_oe_n;

end architecture rtl;
