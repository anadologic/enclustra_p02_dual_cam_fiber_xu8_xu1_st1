-- SPDX-License-Identifier: MIT
-- Copyright (c) 2026 ANADOLOGIC
----------------------------------------------------------------------------------------------------
-- AXI4-Lite registers of the video packet layer (both nodes).
--
-- Gives Linux the statistics of the packetisers, the mux and the depacketiser, and one control
-- register. The block runs on the data clock (200 MHz), the clock of those blocks, so the counters
-- are read without a clock-domain crossing.
--
-- Offset  Access  Register
--  0x00    R      ID "P02R" (0x50303252)
--  0x04    R      [31:16] payload words per packet   [3:0] packet format version
--  0x08    R/W    control: [0] 1 = packet layer in reset (counters, frame IDs and state cleared)
--  0x10    R      TX stream 0: frames sent              0x14  packets sent
--  0x18    R      TX stream 1: frames sent              0x1C  packets sent
--  0x20    R      mux: packets sent                     0x24  packets thrown away (link down)
--  0x30    R      RX: packets removed, CRC wrong        0x34  format wrong
--  0x38    R      RX: packets removed, FIFO full        0x3C  link-down events
--  0x40    R      RX stream 0: correct packets          0x44  frames complete
--  0x48    R      RX stream 0: frames closed with error 0x4C  packets missing by sequence number
--  0x50    R      RX stream 0: packets skipped          0x54  ID of the last complete frame
--  0x58    R      RX stream 0: output stalls
--  0x60 .. 0x78   RX stream 1: as 0x40 .. 0x58
-- Other offsets read 0. A write to a read-only register is accepted and has no effect.
----------------------------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.p02_pkg.all;

entity p02_regs is
  generic (
    G_PAYLOAD_WORDS : positive := 512
  );
  port (
    s_axi_aclk    : in  std_logic;
    s_axi_aresetn : in  std_logic;

    s_axi_awaddr  : in  std_logic_vector(15 downto 0);
    s_axi_awprot  : in  std_logic_vector(2 downto 0);
    s_axi_awvalid : in  std_logic;
    s_axi_awready : out std_logic;
    s_axi_wdata   : in  std_logic_vector(31 downto 0);
    s_axi_wstrb   : in  std_logic_vector(3 downto 0);
    s_axi_wvalid  : in  std_logic;
    s_axi_wready  : out std_logic;
    s_axi_bresp   : out std_logic_vector(1 downto 0);
    s_axi_bvalid  : out std_logic;
    s_axi_bready  : in  std_logic;
    s_axi_araddr  : in  std_logic_vector(15 downto 0);
    s_axi_arprot  : in  std_logic_vector(2 downto 0);
    s_axi_arvalid : in  std_logic;
    s_axi_arready : out std_logic;
    s_axi_rdata   : out std_logic_vector(31 downto 0);
    s_axi_rresp   : out std_logic_vector(1 downto 0);
    s_axi_rvalid  : out std_logic;
    s_axi_rready  : in  std_logic;

    -- reset of the packet-layer blocks (active low): system reset or control bit 0
    pl_resetn : out std_logic;

    tx0_frames  : in std_logic_vector(31 downto 0);
    tx0_packets : in std_logic_vector(31 downto 0);
    tx1_frames  : in std_logic_vector(31 downto 0);
    tx1_packets : in std_logic_vector(31 downto 0);

    mux_sent      : in std_logic_vector(31 downto 0);
    mux_discarded : in std_logic_vector(31 downto 0);

    rx_crc_err   : in std_logic_vector(31 downto 0);
    rx_fmt_err   : in std_logic_vector(31 downto 0);
    rx_ovf_drop  : in std_logic_vector(31 downto 0);
    rx_link_down : in std_logic_vector(31 downto 0);

    rx0_packets      : in std_logic_vector(31 downto 0);
    rx0_frames_ok    : in std_logic_vector(31 downto 0);
    rx0_frames_err   : in std_logic_vector(31 downto 0);
    rx0_lost_packets : in std_logic_vector(31 downto 0);
    rx0_dropped      : in std_logic_vector(31 downto 0);
    rx0_last_frame   : in std_logic_vector(31 downto 0);
    rx0_stalls       : in std_logic_vector(31 downto 0);

    rx1_packets      : in std_logic_vector(31 downto 0);
    rx1_frames_ok    : in std_logic_vector(31 downto 0);
    rx1_frames_err   : in std_logic_vector(31 downto 0);
    rx1_lost_packets : in std_logic_vector(31 downto 0);
    rx1_dropped      : in std_logic_vector(31 downto 0);
    rx1_last_frame   : in std_logic_vector(31 downto 0);
    rx1_stalls       : in std_logic_vector(31 downto 0)
  );
end entity p02_regs;

architecture rtl of p02_regs is

  constant C_ID : std_logic_vector(31 downto 0) := x"50303252";  -- "P02R"

  signal awready : std_logic;
  signal bvalid  : std_logic;
  signal arready : std_logic;
  signal rvalid  : std_logic;
  signal rdata   : std_logic_vector(31 downto 0);

  signal ctrl_reset : std_logic;

  -- For the block design: pl_resetn is a reset output, active low, synchronous to s_axi_aclk.
  attribute X_INTERFACE_INFO                    : string;
  attribute X_INTERFACE_PARAMETER               : string;
  attribute X_INTERFACE_INFO of pl_resetn       : signal is "xilinx.com:signal:reset:1.0 pl_resetn RST";
  attribute X_INTERFACE_PARAMETER of pl_resetn  : signal is "POLARITY ACTIVE_LOW";
  attribute X_INTERFACE_INFO of s_axi_aclk      : signal is "xilinx.com:signal:clock:1.0 s_axi_aclk CLK";
  attribute X_INTERFACE_PARAMETER of s_axi_aclk : signal is
    "ASSOCIATED_BUSIF s_axi, ASSOCIATED_RESET s_axi_aresetn:pl_resetn";

begin

  s_axi_awready <= awready;
  s_axi_wready  <= awready;          -- address and data are taken in the same clock
  s_axi_bresp   <= "00";
  s_axi_bvalid  <= bvalid;
  s_axi_arready <= arready;
  s_axi_rdata   <= rdata;
  s_axi_rresp   <= "00";
  s_axi_rvalid  <= rvalid;

  p_axi : process (s_axi_aclk)
    variable v_sel : natural range 0 to 63;
  begin
    if rising_edge(s_axi_aclk) then
      if s_axi_aresetn = '0' then
        awready    <= '0';
        bvalid     <= '0';
        arready    <= '0';
        rvalid     <= '0';
        rdata      <= (others => '0');
        ctrl_reset <= '0';
        pl_resetn  <= '0';
      else
        pl_resetn <= not ctrl_reset;

        -- write: wait for address and data, take both in one clock, then answer
        awready <= '0';
        if s_axi_awvalid = '1' and s_axi_wvalid = '1' and awready = '0' and bvalid = '0' then
          awready <= '1';
        end if;
        if awready = '1' then
          if s_axi_awaddr(7 downto 2) = "000010" and s_axi_wstrb(0) = '1' then
            ctrl_reset <= s_axi_wdata(0);
          end if;
          bvalid <= '1';
        elsif bvalid = '1' and s_axi_bready = '1' then
          bvalid <= '0';
        end if;

        -- read
        arready <= '0';
        if s_axi_arvalid = '1' and arready = '0' and rvalid = '0' then
          arready <= '1';
        end if;
        if arready = '1' then
          v_sel := to_integer(unsigned(s_axi_araddr(7 downto 2)));
          case v_sel is
            when 0      => rdata <= C_ID;
            when 1      => rdata <= std_logic_vector(to_unsigned(G_PAYLOAD_WORDS, 16)) & x"000" & C_FORMAT_VERSION;
            when 2      => rdata <= (0 => ctrl_reset, others => '0');
            when 4      => rdata <= tx0_frames;
            when 5      => rdata <= tx0_packets;
            when 6      => rdata <= tx1_frames;
            when 7      => rdata <= tx1_packets;
            when 8      => rdata <= mux_sent;
            when 9      => rdata <= mux_discarded;
            when 12     => rdata <= rx_crc_err;
            when 13     => rdata <= rx_fmt_err;
            when 14     => rdata <= rx_ovf_drop;
            when 15     => rdata <= rx_link_down;
            when 16     => rdata <= rx0_packets;
            when 17     => rdata <= rx0_frames_ok;
            when 18     => rdata <= rx0_frames_err;
            when 19     => rdata <= rx0_lost_packets;
            when 20     => rdata <= rx0_dropped;
            when 21     => rdata <= rx0_last_frame;
            when 22     => rdata <= rx0_stalls;
            when 24     => rdata <= rx1_packets;
            when 25     => rdata <= rx1_frames_ok;
            when 26     => rdata <= rx1_frames_err;
            when 27     => rdata <= rx1_lost_packets;
            when 28     => rdata <= rx1_dropped;
            when 29     => rdata <= rx1_last_frame;
            when 30     => rdata <= rx1_stalls;
            when others => rdata <= (others => '0');
          end case;
          rvalid <= '1';
        elsif rvalid = '1' and s_axi_rready = '1' then
          rvalid <= '0';
        end if;
      end if;
    end if;
  end process p_axi;

end architecture rtl;
