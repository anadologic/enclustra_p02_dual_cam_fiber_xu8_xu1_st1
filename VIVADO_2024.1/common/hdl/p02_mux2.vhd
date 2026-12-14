-- SPDX-License-Identifier: MIT
-- Copyright (c) 2026 ANADOLOGIC
----------------------------------------------------------------------------------------------------
-- Packet multiplexer of the two video streams (Node A), towards the Aurora TX FIFO.
--
-- Takes whole packets (up to TLAST) from the two packetisers, round robin: after a packet of one
-- stream the other stream is served first, so both streams share the link fairly.
--
-- Link down (link_up = 0): packets are taken from the packetisers and thrown away instead of
-- waiting for the link. The cameras, the DMAs and the software keep running at their normal rate
-- and the receiver starts again at the next SOF after the link is back. A packet that lost a word
-- this way is thrown away up to its TLAST.
----------------------------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity p02_mux2 is
  port (
    aclk    : in std_logic;
    aresetn : in std_logic;

    link_up : in std_logic;                       -- Aurora channel_up (any clock domain)

    s0_axis_tdata  : in  std_logic_vector(63 downto 0);
    s0_axis_tlast  : in  std_logic;
    s0_axis_tvalid : in  std_logic;
    s0_axis_tready : out std_logic;

    s1_axis_tdata  : in  std_logic_vector(63 downto 0);
    s1_axis_tlast  : in  std_logic;
    s1_axis_tvalid : in  std_logic;
    s1_axis_tready : out std_logic;

    m_axis_tdata  : out std_logic_vector(63 downto 0);
    m_axis_tkeep  : out std_logic_vector(7 downto 0);
    m_axis_tlast  : out std_logic;
    m_axis_tvalid : out std_logic;
    m_axis_tready : in  std_logic;

    -- statistics
    packets_sent      : out std_logic_vector(31 downto 0);
    packets_discarded : out std_logic_vector(31 downto 0)
  );
end entity p02_mux2;

architecture rtl of p02_mux2 is

  signal link_meta : std_logic;
  signal link_ok   : std_logic;
  attribute async_reg              : string;
  attribute async_reg of link_meta : signal is "true";
  attribute async_reg of link_ok   : signal is "true";

  signal busy     : std_logic;   -- a packet is being passed
  signal sel      : std_logic;   -- stream of that packet
  signal last_sel : std_logic;   -- stream of the packet before
  signal discard  : std_logic;   -- a word of this packet was thrown away

  signal in_valid : std_logic;
  signal in_last  : std_logic;
  signal in_ready : std_logic;
  signal drop_now : std_logic;

  signal cnt_sent      : unsigned(31 downto 0);
  signal cnt_discarded : unsigned(31 downto 0);

begin

  p_sync : process (aclk)
  begin
    if rising_edge(aclk) then
      link_meta <= link_up;
      link_ok   <= link_meta;
    end if;
  end process p_sync;

  in_valid <= s1_axis_tvalid when sel = '1' else s0_axis_tvalid;
  in_last  <= s1_axis_tlast  when sel = '1' else s0_axis_tlast;

  drop_now <= busy and (discard or not link_ok);
  in_ready <= busy and (m_axis_tready or drop_now);

  s0_axis_tready <= in_ready and not sel;
  s1_axis_tready <= in_ready and sel;

  m_axis_tdata  <= s1_axis_tdata when sel = '1' else s0_axis_tdata;
  m_axis_tkeep  <= (others => '1');
  m_axis_tlast  <= in_last;
  m_axis_tvalid <= busy and in_valid and not drop_now;

  p_ctrl : process (aclk)
  begin
    if rising_edge(aclk) then
      if aresetn = '0' then
        busy          <= '0';
        sel           <= '0';
        last_sel      <= '1';
        discard       <= '0';
        cnt_sent      <= (others => '0');
        cnt_discarded <= (others => '0');
      elsif busy = '0' then
        -- choose the next packet: the stream that was not served last comes first
        if last_sel = '0' then
          if s1_axis_tvalid = '1' then
            sel  <= '1';
            busy <= '1';
          elsif s0_axis_tvalid = '1' then
            sel  <= '0';
            busy <= '1';
          end if;
        else
          if s0_axis_tvalid = '1' then
            sel  <= '0';
            busy <= '1';
          elsif s1_axis_tvalid = '1' then
            sel  <= '1';
            busy <= '1';
          end if;
        end if;
      elsif in_valid = '1' and in_ready = '1' then
        if drop_now = '1' then
          discard <= '1';
        end if;
        if in_last = '1' then
          busy     <= '0';
          last_sel <= sel;
          discard  <= '0';
          if drop_now = '1' then
            cnt_discarded <= cnt_discarded + 1;
          else
            cnt_sent <= cnt_sent + 1;
          end if;
        end if;
      end if;
    end if;
  end process p_ctrl;

  packets_sent      <= std_logic_vector(cnt_sent);
  packets_discarded <= std_logic_vector(cnt_discarded);

end architecture rtl;
