-- SPDX-License-Identifier: MIT
-- Copyright (c) 2026 ANADOLOGIC
----------------------------------------------------------------------------------------------------
-- Packetiser of one video stream (Node A).
--
-- Input:  one AXI4-Stream packet per frame (AXI DMA MM2S), 64-bit words, TKEEP on the last word.
-- Output: the frame cut into packets of the format in p02_pkg.vhd. A packet is first collected in
--         a block RAM (so its length and the EOF flag are known for the header) and then sent
--         without a gap: header H0, header H1, payload, CRC word (TLAST).
--
-- Frame ID: counts the frames of this stream from 0. Sequence number: counts the packets of this
-- stream and does not restart with a new frame. Packet index: position of the packet in its frame.
----------------------------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.p02_pkg.all;

entity p02_packetiser is
  generic (
    G_STREAM_ID     : natural range 0 to 255 := 0;
    G_PAYLOAD_WORDS : positive               := 512    -- payload words per packet (512 = 4096 bytes)
  );
  port (
    aclk    : in std_logic;
    aresetn : in std_logic;

    -- frame in
    s_axis_tdata  : in  std_logic_vector(63 downto 0);
    s_axis_tkeep  : in  std_logic_vector(7 downto 0);
    s_axis_tlast  : in  std_logic;
    s_axis_tvalid : in  std_logic;
    s_axis_tready : out std_logic;

    -- packets out
    m_axis_tdata  : out std_logic_vector(63 downto 0);
    m_axis_tlast  : out std_logic;
    m_axis_tvalid : out std_logic;
    m_axis_tready : in  std_logic;

    -- statistics
    frames_sent  : out std_logic_vector(31 downto 0);
    packets_sent : out std_logic_vector(31 downto 0)
  );
end entity p02_packetiser;

architecture rtl of p02_packetiser is

  type t_ram is array (0 to G_PAYLOAD_WORDS - 1) of std_logic_vector(63 downto 0);
  signal ram : t_ram;
  attribute ram_style        : string;
  attribute ram_style of ram : signal is "block";

  signal ram_we    : std_logic;
  signal ram_wdata : std_logic_vector(63 downto 0);
  signal ram_raddr : natural range 0 to G_PAYLOAD_WORDS - 1;
  signal ram_q     : std_logic_vector(63 downto 0);

  type t_state is (ST_FILL, ST_H0, ST_H1, ST_PAYLOAD, ST_CRC);
  signal state : t_state;

  signal wr_cnt    : natural range 0 to G_PAYLOAD_WORDS;      -- payload words collected
  signal rd_cnt    : natural range 0 to G_PAYLOAD_WORDS - 1;  -- payload word on the output
  signal pkt_bytes : unsigned(15 downto 0);
  signal sof       : std_logic;
  signal eof       : std_logic;
  signal frame_id  : unsigned(31 downto 0);
  signal pkt_idx   : unsigned(15 downto 0);
  signal seq       : unsigned(15 downto 0);
  signal crc       : std_logic_vector(31 downto 0);

  signal h0, h1    : std_logic_vector(63 downto 0);
  signal out_data  : std_logic_vector(63 downto 0);
  signal out_valid : std_logic;

  signal cnt_frames  : unsigned(31 downto 0);
  signal cnt_packets : unsigned(31 downto 0);

  function popcount(v : std_logic_vector) return natural is
    variable n : natural := 0;
  begin
    for i in v'range loop
      if v(i) = '1' then
        n := n + 1;
      end if;
    end loop;
    return n;
  end function popcount;

begin

  assert G_PAYLOAD_WORDS * 8 <= 65528
    report "p02_packetiser: G_PAYLOAD_WORDS does not fit the 16-bit payload length"
    severity failure;

  ---------------------------------------------------------------------------------------------
  -- Packet buffer: written in ST_FILL, read while the packet is sent.
  -- Bytes that TKEEP marks as unused are stored as 0, so the packet content is defined.
  ---------------------------------------------------------------------------------------------
  ram_we <= '1' when state = ST_FILL and s_axis_tvalid = '1' else '0';

  p_mask : process (s_axis_tdata, s_axis_tkeep)
  begin
    for b in 0 to 7 loop
      if s_axis_tkeep(b) = '1' then
        ram_wdata(8 * b + 7 downto 8 * b) <= s_axis_tdata(8 * b + 7 downto 8 * b);
      else
        ram_wdata(8 * b + 7 downto 8 * b) <= (others => '0');
      end if;
    end loop;
  end process p_mask;

  -- The read address runs one word ahead while a payload word is taken, so the synchronous RAM
  -- gives one word per clock.
  ram_raddr <= rd_cnt + 1 when state = ST_PAYLOAD and m_axis_tready = '1' and rd_cnt < G_PAYLOAD_WORDS - 1
               else rd_cnt;

  p_ram : process (aclk)
  begin
    if rising_edge(aclk) then
      if ram_we = '1' then
        ram(wr_cnt) <= ram_wdata;
      end if;
      ram_q <= ram(ram_raddr);
    end if;
  end process p_ram;

  ---------------------------------------------------------------------------------------------
  -- Header words
  ---------------------------------------------------------------------------------------------
  h0 <= C_SYNC_WORD
        & std_logic_vector(to_unsigned(G_STREAM_ID, 8))
        & C_FORMAT_VERSION & '0' & '0' & eof & sof
        & std_logic_vector(pkt_bytes);
  h1 <= std_logic_vector(frame_id) & std_logic_vector(pkt_idx) & std_logic_vector(seq);

  with state select out_data <=
    h0                 when ST_H0,
    h1                 when ST_H1,
    ram_q              when ST_PAYLOAD,
    C_END_WORD & crc   when others;

  out_valid <= '0' when state = ST_FILL else '1';

  s_axis_tready <= '1' when state = ST_FILL and aresetn = '1' else '0';
  m_axis_tdata  <= out_data;
  m_axis_tvalid <= out_valid;
  m_axis_tlast  <= '1' when state = ST_CRC else '0';

  ---------------------------------------------------------------------------------------------
  -- Control
  ---------------------------------------------------------------------------------------------
  p_ctrl : process (aclk)
  begin
    if rising_edge(aclk) then
      if aresetn = '0' then
        state       <= ST_FILL;
        wr_cnt      <= 0;
        rd_cnt      <= 0;
        pkt_bytes   <= (others => '0');
        sof         <= '1';
        eof         <= '0';
        frame_id    <= (others => '0');
        pkt_idx     <= (others => '0');
        seq         <= (others => '0');
        crc         <= C_CRC_INIT;
        cnt_frames  <= (others => '0');
        cnt_packets <= (others => '0');
      else
        case state is

          when ST_FILL =>
            if s_axis_tvalid = '1' then
              wr_cnt <= wr_cnt + 1;
              if s_axis_tlast = '1' then
                pkt_bytes <= to_unsigned(wr_cnt * 8 + popcount(s_axis_tkeep), 16);
                eof       <= '1';
                state     <= ST_H0;
              elsif wr_cnt = G_PAYLOAD_WORDS - 1 then
                pkt_bytes <= to_unsigned(G_PAYLOAD_WORDS * 8, 16);
                eof       <= '0';
                state     <= ST_H0;
              end if;
            end if;

          when ST_H0 =>
            if m_axis_tready = '1' then
              crc   <= crc32_d64(C_CRC_INIT, out_data);
              state <= ST_H1;
            end if;

          when ST_H1 =>
            if m_axis_tready = '1' then
              crc   <= crc32_d64(crc, out_data);
              state <= ST_PAYLOAD;
            end if;

          when ST_PAYLOAD =>
            if m_axis_tready = '1' then
              crc <= crc32_d64(crc, out_data);
              if rd_cnt = wr_cnt - 1 then
                state <= ST_CRC;
              else
                rd_cnt <= rd_cnt + 1;
              end if;
            end if;

          when ST_CRC =>
            if m_axis_tready = '1' then
              cnt_packets <= cnt_packets + 1;
              seq         <= seq + 1;
              if eof = '1' then
                cnt_frames <= cnt_frames + 1;
                frame_id   <= frame_id + 1;
                pkt_idx    <= (others => '0');
                sof        <= '1';
              else
                pkt_idx <= pkt_idx + 1;
                sof     <= '0';
              end if;
              wr_cnt <= 0;
              rd_cnt <= 0;
              state  <= ST_FILL;
            end if;

        end case;
      end if;
    end if;
  end process p_ctrl;

  frames_sent  <= std_logic_vector(cnt_frames);
  packets_sent <= std_logic_vector(cnt_packets);

end architecture rtl;
