-- SPDX-License-Identifier: MIT
-- Copyright (c) 2026 ANADOLOGIC
----------------------------------------------------------------------------------------------------
-- Depacketiser and demultiplexer of the two video streams (Node B).
--
-- Input:  packets from the Aurora RX FIFO (format in p02_pkg.vhd). The Aurora receive interface has
--         no flow control, so this block takes every word (s_axis_tready is always 1).
-- Output: one AXI4-Stream packet per frame and stream (to an AXI DMA S2MM): the frame data in whole
--         64-bit words, then the two-word frame trailer with the frame status (TLAST).
--
-- 1. Receive side (store and check): a packet is written to a FIFO and only becomes visible to the
--    read side when its TLAST has come and everything is right: sync word, format version, stream
--    ID, length, number of words, end word, CRC. A wrong packet is removed again (the write pointer
--    goes back). So the read side only sees correct packets and can trust every header field.
--    A packet that does not fit in the FIFO is removed in the same way.
-- 2. Read side (frame logic per stream): a frame starts with a SOF packet and must continue with
--    the same frame ID and the next packet index. A removed packet shows as a gap; the frame is
--    then closed at once with an error status in its trailer and the stream waits for the next SOF.
--    Link down with an open frame and nothing left to read closes the frame as well.
-- 3. One stream must not stop the other: when a frame output takes no data for
--    2**G_STALL_TIMEOUT_BITS clocks (its DMA is stopped), the stream is marked as stalled and its
--    packets are skipped. When the output takes data again, the open frame is closed with the
--    status ERR_STALL and the stream continues with the next SOF.
--
-- Software reads the trailer of each frame and only uses frames with status COMPLETE.
----------------------------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.p02_pkg.all;

entity p02_depacketiser is
  generic (
    G_PAYLOAD_WORDS  : positive := 512;   -- largest payload per packet, in words
    G_FIFO_ADDR_BITS : positive := 12;    -- packet FIFO depth = 2**G_FIFO_ADDR_BITS words
    G_STALL_TIMEOUT_BITS : positive := 11 -- an output is stalled after 2**n clocks without TREADY
  );
  port (
    aclk    : in std_logic;
    aresetn : in std_logic;

    link_up : in std_logic;                        -- Aurora channel_up (any clock domain)

    -- packets in
    s_axis_tdata  : in  std_logic_vector(63 downto 0);
    s_axis_tlast  : in  std_logic;
    s_axis_tvalid : in  std_logic;
    s_axis_tready : out std_logic;

    -- frames out, stream 0
    m0_axis_tdata  : out std_logic_vector(63 downto 0);
    m0_axis_tkeep  : out std_logic_vector(7 downto 0);
    m0_axis_tlast  : out std_logic;
    m0_axis_tvalid : out std_logic;
    m0_axis_tready : in  std_logic;

    -- frames out, stream 1
    m1_axis_tdata  : out std_logic_vector(63 downto 0);
    m1_axis_tkeep  : out std_logic_vector(7 downto 0);
    m1_axis_tlast  : out std_logic;
    m1_axis_tvalid : out std_logic;
    m1_axis_tready : in  std_logic;

    -- statistics: packets removed on the receive side
    stat_crc_err   : out std_logic_vector(31 downto 0);  -- CRC wrong
    stat_fmt_err   : out std_logic_vector(31 downto 0);  -- sync / version / stream / length / end word wrong
    stat_ovf_drop  : out std_logic_vector(31 downto 0);  -- packet FIFO full
    stat_link_down : out std_logic_vector(31 downto 0);  -- link-down events

    -- statistics per stream
    s0_packets      : out std_logic_vector(31 downto 0);  -- correct packets
    s0_frames_ok    : out std_logic_vector(31 downto 0);  -- frames with status COMPLETE
    s0_frames_err   : out std_logic_vector(31 downto 0);  -- frames closed with an error status
    s0_lost_packets : out std_logic_vector(31 downto 0);  -- packets missing by sequence number
    s0_dropped      : out std_logic_vector(31 downto 0);  -- correct packets outside a frame
    s0_last_frame   : out std_logic_vector(31 downto 0);  -- frame ID of the last complete frame
    s0_stalls       : out std_logic_vector(31 downto 0);  -- times the frame output was stalled

    s1_packets      : out std_logic_vector(31 downto 0);
    s1_frames_ok    : out std_logic_vector(31 downto 0);
    s1_frames_err   : out std_logic_vector(31 downto 0);
    s1_lost_packets : out std_logic_vector(31 downto 0);
    s1_dropped      : out std_logic_vector(31 downto 0);
    s1_last_frame   : out std_logic_vector(31 downto 0);
    s1_stalls       : out std_logic_vector(31 downto 0)
  );
end entity p02_depacketiser;

architecture rtl of p02_depacketiser is

  constant C_A : positive := G_FIFO_ADDR_BITS;

  subtype t_ptr is unsigned(C_A - 1 downto 0);
  type t_ram is array (0 to 2 ** C_A - 1) of std_logic_vector(63 downto 0);
  signal ram : t_ram;
  attribute ram_style        : string;
  attribute ram_style of ram : signal is "block";

  signal ram_we    : std_logic;
  signal ram_raddr : t_ptr;
  signal ram_q     : std_logic_vector(63 downto 0);

  signal link_meta : std_logic;
  signal link_ok   : std_logic;
  signal link_ok_d : std_logic;
  attribute async_reg              : string;
  attribute async_reg of link_meta : signal is "true";
  attribute async_reg of link_ok   : signal is "true";

  -- receive side
  signal wr_ptr       : t_ptr;                        -- end of the correct packets
  signal wr_tent      : t_ptr;                        -- write position inside the current packet
  signal in_cnt       : unsigned(15 downto 0);        -- words of the current packet so far
  signal in_exp_words : unsigned(15 downto 0);        -- header + payload words that H0 announces
  signal in_bad       : std_logic;
  signal in_ovf       : std_logic;
  signal in_crc       : std_logic_vector(31 downto 0);
  signal fifo_full    : std_logic;

  signal cnt_crc_err   : unsigned(31 downto 0);
  signal cnt_fmt_err   : unsigned(31 downto 0);
  signal cnt_ovf_drop  : unsigned(31 downto 0);
  signal cnt_link_down : unsigned(31 downto 0);

  -- read side
  type t_rstate is (R_IDLE, R_H0, R_H1, R_DECIDE, R_PAYLOAD, R_TR0, R_TR1);
  signal rstate : t_rstate;
  signal tr_ret : t_rstate;

  signal rd_ptr      : t_ptr;                         -- first word of the next packet to read
  signal pay_ptr     : t_ptr;                         -- payload word on the output
  signal pay_cnt     : unsigned(15 downto 0);         -- payload words still to send
  signal h0, h1      : std_logic_vector(63 downto 0);
  signal first_visit : std_logic;
  signal tr_stream   : natural range 0 to 1;
  signal tr_status   : std_logic_vector(7 downto 0);

  type t_u32x2 is array (0 to 1) of unsigned(31 downto 0);
  type t_u16x2 is array (0 to 1) of unsigned(15 downto 0);

  signal in_frame  : std_logic_vector(1 downto 0);
  signal cur_frame : t_u32x2;                         -- frame ID of the open frame
  signal exp_idx   : t_u16x2;                         -- packet index expected next
  signal fr_bytes  : t_u32x2;                         -- bytes of the open frame so far
  signal last_seq  : t_u16x2;
  signal seq_valid : std_logic_vector(1 downto 0);

  signal cnt_packets    : t_u32x2;
  signal cnt_frames_ok  : t_u32x2;
  signal cnt_frames_err : t_u32x2;
  signal cnt_lost       : t_u32x2;
  signal cnt_dropped    : t_u32x2;
  signal last_frame     : t_u32x2;
  signal cnt_stalls     : t_u32x2;

  signal stalled       : std_logic_vector(1 downto 0);   -- output of the stream takes no data
  signal stall_cnt     : unsigned(G_STALL_TIMEOUT_BITS - 1 downto 0);
  signal stall_timeout : std_logic;

  signal cur_s     : natural range 0 to 1;            -- stream of the packet being read
  signal out_s     : natural range 0 to 1;            -- stream that gets the output word
  signal out_valid : std_logic;
  signal out_ready : std_logic;
  signal out_last  : std_logic;
  signal out_data  : std_logic_vector(63 downto 0);

  function payload_words(len : unsigned(15 downto 0)) return unsigned is
    variable v : unsigned(16 downto 0);
  begin
    v := resize(len, 17) + 7;
    return resize(v(16 downto 3), 16);
  end function payload_words;

begin

  assert G_PAYLOAD_WORDS * 8 <= 65528
    report "p02_depacketiser: G_PAYLOAD_WORDS does not fit the 16-bit payload length"
    severity failure;
  -- While the read side waits for a stalled output, the packets of both streams collect in the
  -- FIFO. It must hold the words of the timeout and two packets, or the other stream loses packets.
  assert 2 ** C_A >= 2 ** G_STALL_TIMEOUT_BITS + 2 * (G_PAYLOAD_WORDS + 2)
    report "p02_depacketiser: packet FIFO too small for the stall timeout plus two packets"
    severity failure;

  s_axis_tready <= '1';

  p_sync : process (aclk)
  begin
    if rising_edge(aclk) then
      link_meta <= link_up;
      link_ok   <= link_meta;
      link_ok_d <= link_ok;
    end if;
  end process p_sync;

  ---------------------------------------------------------------------------------------------
  -- Packet FIFO memory. The CRC word (TLAST) is not stored.
  ---------------------------------------------------------------------------------------------
  fifo_full <= '1' when wr_tent + 1 = rd_ptr else '0';

  ram_we <= '1' when link_ok = '1' and s_axis_tvalid = '1' and s_axis_tlast = '0'
                     and in_cnt < G_PAYLOAD_WORDS + 2 and fifo_full = '0' and in_ovf = '0'
            else '0';

  p_ram : process (aclk)
  begin
    if rising_edge(aclk) then
      if ram_we = '1' then
        ram(to_integer(wr_tent)) <= s_axis_tdata;
      end if;
      ram_q <= ram(to_integer(ram_raddr));
    end if;
  end process p_ram;

  ---------------------------------------------------------------------------------------------
  -- Receive side: store and check
  ---------------------------------------------------------------------------------------------
  p_rx : process (aclk)
    variable v_len : unsigned(15 downto 0);
  begin
    if rising_edge(aclk) then
      if aresetn = '0' then
        wr_ptr        <= (others => '0');
        wr_tent       <= (others => '0');
        in_cnt        <= (others => '0');
        in_exp_words  <= (others => '0');
        in_bad        <= '0';
        in_ovf        <= '0';
        in_crc        <= C_CRC_INIT;
        cnt_crc_err   <= (others => '0');
        cnt_fmt_err   <= (others => '0');
        cnt_ovf_drop  <= (others => '0');
        cnt_link_down <= (others => '0');
      else
        if link_ok = '0' and link_ok_d = '1' then
          cnt_link_down <= cnt_link_down + 1;
        end if;

        if link_ok = '0' then
          -- link down: forget the packet in progress and ignore the input
          wr_tent <= wr_ptr;
          in_cnt  <= (others => '0');
          in_bad  <= '0';
          in_ovf  <= '0';
          in_crc  <= C_CRC_INIT;

        elsif s_axis_tvalid = '1' then
          if s_axis_tlast = '0' then
            -- header or payload word
            if in_cnt = 0 then
              v_len := unsigned(s_axis_tdata(15 downto 0));
              if s_axis_tdata(63 downto 32) /= C_SYNC_WORD
                 or s_axis_tdata(23 downto 20) /= C_FORMAT_VERSION
                 or unsigned(s_axis_tdata(31 downto 24)) > 1
                 or v_len = 0
                 or v_len > G_PAYLOAD_WORDS * 8 then
                in_bad <= '1';
              end if;
              in_exp_words <= payload_words(v_len) + 2;
            end if;

            if in_cnt >= G_PAYLOAD_WORDS + 2 then
              in_bad <= '1';                             -- longer than the largest packet
            elsif fifo_full = '1' or in_ovf = '1' then
              in_ovf <= '1';                             -- no room: the packet will be removed
            else
              wr_tent <= wr_tent + 1;                    -- word stored (ram_we)
            end if;

            in_crc <= crc32_d64(in_crc, s_axis_tdata);
            if in_cnt /= x"FFFF" then
              in_cnt <= in_cnt + 1;
            end if;

          else
            -- CRC word: the packet is complete, keep it or remove it
            if in_ovf = '1' then
              cnt_ovf_drop <= cnt_ovf_drop + 1;
              wr_tent      <= wr_ptr;
            elsif in_bad = '1' or in_cnt < 3 or in_cnt /= in_exp_words
                  or s_axis_tdata(63 downto 32) /= C_END_WORD then
              cnt_fmt_err <= cnt_fmt_err + 1;
              wr_tent     <= wr_ptr;
            elsif s_axis_tdata(31 downto 0) /= in_crc then
              cnt_crc_err <= cnt_crc_err + 1;
              wr_tent     <= wr_ptr;
            else
              wr_ptr <= wr_tent;                         -- correct: visible to the read side
            end if;
            in_cnt <= (others => '0');
            in_bad <= '0';
            in_ovf <= '0';
            in_crc <= C_CRC_INIT;
          end if;
        end if;
      end if;
    end if;
  end process p_rx;

  ---------------------------------------------------------------------------------------------
  -- Read side: frame logic per stream
  ---------------------------------------------------------------------------------------------
  cur_s <= 1 when h0(24) = '1' else 0;

  -- RAM read address. In R_PAYLOAD it runs one word ahead while a word is taken, so the
  -- synchronous RAM gives one payload word per clock.
  p_raddr : process (rstate, rd_ptr, pay_ptr, out_ready)
  begin
    case rstate is
      when R_IDLE    => ram_raddr <= rd_ptr;
      when R_H0      => ram_raddr <= rd_ptr + 1;
      when R_H1      => ram_raddr <= rd_ptr + 2;
      when R_PAYLOAD =>
        if out_ready = '1' then
          ram_raddr <= pay_ptr + 1;
        else
          ram_raddr <= pay_ptr;
        end if;
      when others    => ram_raddr <= pay_ptr;
    end case;
  end process p_raddr;

  out_s     <= cur_s when rstate = R_PAYLOAD else tr_stream;
  out_valid <= '1' when rstate = R_PAYLOAD or rstate = R_TR0 or rstate = R_TR1 else '0';
  out_last  <= '1' when rstate = R_TR1 else '0';
  out_ready <= m1_axis_tready when out_s = 1 else m0_axis_tready;

  stall_timeout <= '1' when out_valid = '1' and out_ready = '0'
                            and stall_cnt = to_unsigned(2 ** G_STALL_TIMEOUT_BITS - 1, G_STALL_TIMEOUT_BITS)
                   else '0';

  with rstate select out_data <=
    ram_q                                                              when R_PAYLOAD,
    C_TRAILER_WORD & std_logic_vector(to_unsigned(tr_stream, 8))
      & tr_status & x"0000"                                            when R_TR0,
    std_logic_vector(cur_frame(tr_stream))
      & std_logic_vector(fr_bytes(tr_stream))                          when others;

  m0_axis_tdata  <= out_data;
  m0_axis_tkeep  <= (others => '1');
  m0_axis_tlast  <= out_last;
  m0_axis_tvalid <= out_valid when out_s = 0 else '0';

  m1_axis_tdata  <= out_data;
  m1_axis_tkeep  <= (others => '1');
  m1_axis_tlast  <= out_last;
  m1_axis_tvalid <= out_valid when out_s = 1 else '0';

  p_rd : process (aclk)
    variable v_sof   : std_logic;
    variable v_eof   : std_logic;
    variable v_len   : unsigned(15 downto 0);
    variable v_words : unsigned(15 downto 0);
    variable v_fid   : unsigned(31 downto 0);
    variable v_idx   : unsigned(15 downto 0);
    variable v_seq   : unsigned(15 downto 0);
    variable v_gap   : unsigned(15 downto 0);
    variable v_start : boolean;
  begin
    if rising_edge(aclk) then
      if aresetn = '0' then
        rstate         <= R_IDLE;
        tr_ret         <= R_IDLE;
        rd_ptr         <= (others => '0');
        pay_ptr        <= (others => '0');
        pay_cnt        <= (others => '0');
        h0             <= (others => '0');
        h1             <= (others => '0');
        first_visit    <= '0';
        tr_stream      <= 0;
        tr_status      <= (others => '0');
        in_frame       <= (others => '0');
        cur_frame      <= (others => (others => '0'));
        exp_idx        <= (others => (others => '0'));
        fr_bytes       <= (others => (others => '0'));
        last_seq       <= (others => (others => '0'));
        seq_valid      <= (others => '0');
        cnt_packets    <= (others => (others => '0'));
        cnt_frames_ok  <= (others => (others => '0'));
        cnt_frames_err <= (others => (others => '0'));
        cnt_lost       <= (others => (others => '0'));
        cnt_dropped    <= (others => (others => '0'));
        last_frame     <= (others => (others => '0'));
        cnt_stalls     <= (others => (others => '0'));
        stalled        <= (others => '0');
        stall_cnt      <= (others => '0');
      else
        -- clocks in a row in which the output has a word and does not take it
        if out_valid = '1' and out_ready = '0' then
          stall_cnt <= stall_cnt + 1;
        else
          stall_cnt <= (others => '0');
        end if;

        case rstate is

          -------------------------------------------------------------------------------------
          when R_IDLE =>
            if stalled(0) = '1' and m0_axis_tready = '1' then
              -- the output takes data again: close the frame that was open when it stalled
              tr_stream                 <= 0;
              tr_status                 <= (others => '0');
              tr_status(C_ST_ERR_STALL) <= '1';
              tr_ret                    <= R_IDLE;
              rstate                    <= R_TR0;
            elsif stalled(1) = '1' and m1_axis_tready = '1' then
              tr_stream                 <= 1;
              tr_status                 <= (others => '0');
              tr_status(C_ST_ERR_STALL) <= '1';
              tr_ret                    <= R_IDLE;
              rstate                    <= R_TR0;
            elsif rd_ptr /= wr_ptr then
              first_visit <= '1';
              rstate      <= R_H0;
            elsif link_ok = '0' and (in_frame and not stalled) /= "00" then
              -- link down, nothing left to read: close the open frames
              if in_frame(0) = '1' and stalled(0) = '0' then
                tr_stream <= 0;
              else
                tr_stream <= 1;
              end if;
              tr_status                <= (others => '0');
              tr_status(C_ST_ERR_LINK) <= '1';
              tr_ret                   <= R_IDLE;
              rstate                   <= R_TR0;
            end if;

          -------------------------------------------------------------------------------------
          when R_H0 =>
            h0     <= ram_q;
            rstate <= R_H1;

          when R_H1 =>
            h1      <= ram_q;
            pay_ptr <= rd_ptr + 2;
            rstate  <= R_DECIDE;

          -------------------------------------------------------------------------------------
          when R_DECIDE =>
            v_sof   := h0(16 + C_FLAG_SOF);
            v_eof   := h0(16 + C_FLAG_EOF);
            v_len   := unsigned(h0(15 downto 0));
            v_words := payload_words(v_len);
            v_fid   := unsigned(h1(63 downto 32));
            v_idx   := unsigned(h1(31 downto 16));
            v_seq   := unsigned(h1(15 downto 0));
            v_start := false;

            -- statistics, once per packet
            if first_visit = '1' then
              first_visit        <= '0';
              cnt_packets(cur_s) <= cnt_packets(cur_s) + 1;
              if seq_valid(cur_s) = '1' and v_seq /= last_seq(cur_s) + 1 then
                v_gap           := v_seq - last_seq(cur_s) - 1;
                cnt_lost(cur_s) <= cnt_lost(cur_s) + resize(v_gap, 32);
              end if;
              last_seq(cur_s)  <= v_seq;
              seq_valid(cur_s) <= '1';
            end if;

            if stalled(cur_s) = '1' then
              -- the output of this stream is stalled: skip its packets
              cnt_dropped(cur_s) <= cnt_dropped(cur_s) + 1;
              rd_ptr             <= rd_ptr + resize(v_words, C_A) + 2;
              rstate             <= R_IDLE;

            elsif in_frame(cur_s) = '1'
               and (v_sof = '1' or v_fid /= cur_frame(cur_s) or v_idx /= exp_idx(cur_s)) then
              -- the open frame cannot continue: close it, then look at this packet again
              tr_stream <= cur_s;
              tr_status <= (others => '0');
              if v_sof = '1' then
                tr_status(C_ST_ERR_RESTART) <= '1';
              else
                tr_status(C_ST_ERR_GAP) <= '1';
              end if;
              tr_ret <= R_DECIDE;
              rstate <= R_TR0;

            elsif in_frame(cur_s) = '0' and v_sof = '1' and v_idx = 0 then
              -- first packet of a new frame
              in_frame(cur_s)  <= '1';
              cur_frame(cur_s) <= v_fid;
              exp_idx(cur_s)   <= to_unsigned(1, 16);
              fr_bytes(cur_s)  <= resize(v_len, 32);
              v_start          := true;

            elsif in_frame(cur_s) = '1' then
              -- next packet of the open frame
              exp_idx(cur_s)  <= v_idx + 1;
              fr_bytes(cur_s) <= fr_bytes(cur_s) + resize(v_len, 32);
              v_start         := true;

            else
              -- correct packet, but no open frame and not a SOF: skip it
              cnt_dropped(cur_s) <= cnt_dropped(cur_s) + 1;
              rd_ptr             <= rd_ptr + resize(v_words, C_A) + 2;
              rstate             <= R_IDLE;
            end if;

            if v_start then
              pay_cnt <= v_words;
              rstate  <= R_PAYLOAD;
            end if;

          -------------------------------------------------------------------------------------
          when R_PAYLOAD =>
            if out_ready = '1' then
              pay_ptr <= pay_ptr + 1;
              pay_cnt <= pay_cnt - 1;
              if pay_cnt = 1 then
                rd_ptr <= pay_ptr + 1;                   -- first word of the next packet
                if h0(16 + C_FLAG_EOF) = '1' then
                  tr_stream                <= cur_s;
                  tr_status                <= (others => '0');
                  tr_status(C_ST_COMPLETE) <= '1';
                  tr_ret                   <= R_IDLE;
                  rstate                   <= R_TR0;
                else
                  rstate <= R_IDLE;
                end if;
              end if;
            elsif stall_timeout = '1' then
              -- give up this packet; the frame stays open until the output takes data again
              stalled(cur_s)    <= '1';
              cnt_stalls(cur_s) <= cnt_stalls(cur_s) + 1;
              rd_ptr            <= rd_ptr + resize(payload_words(unsigned(h0(15 downto 0))), C_A) + 2;
              rstate            <= R_IDLE;
            end if;

          -------------------------------------------------------------------------------------
          when R_TR0 =>
            if out_ready = '1' then
              rstate <= R_TR1;
            elsif stall_timeout = '1' then
              stalled(tr_stream)    <= '1';
              cnt_stalls(tr_stream) <= cnt_stalls(tr_stream) + 1;
              rstate                <= tr_ret;
            end if;

          when R_TR1 =>
            if out_ready = '1' then
              in_frame(tr_stream) <= '0';
              stalled(tr_stream)  <= '0';
              if tr_status(C_ST_COMPLETE) = '1' then
                cnt_frames_ok(tr_stream) <= cnt_frames_ok(tr_stream) + 1;
                last_frame(tr_stream)    <= cur_frame(tr_stream);
              else
                cnt_frames_err(tr_stream) <= cnt_frames_err(tr_stream) + 1;
              end if;
              rstate <= tr_ret;
            elsif stall_timeout = '1' then
              stalled(tr_stream)    <= '1';
              cnt_stalls(tr_stream) <= cnt_stalls(tr_stream) + 1;
              rstate                <= tr_ret;
            end if;

        end case;
      end if;
    end if;
  end process p_rd;

  stat_crc_err   <= std_logic_vector(cnt_crc_err);
  stat_fmt_err   <= std_logic_vector(cnt_fmt_err);
  stat_ovf_drop  <= std_logic_vector(cnt_ovf_drop);
  stat_link_down <= std_logic_vector(cnt_link_down);

  s0_packets      <= std_logic_vector(cnt_packets(0));
  s0_frames_ok    <= std_logic_vector(cnt_frames_ok(0));
  s0_frames_err   <= std_logic_vector(cnt_frames_err(0));
  s0_lost_packets <= std_logic_vector(cnt_lost(0));
  s0_dropped      <= std_logic_vector(cnt_dropped(0));
  s0_last_frame   <= std_logic_vector(last_frame(0));
  s0_stalls       <= std_logic_vector(cnt_stalls(0));

  s1_packets      <= std_logic_vector(cnt_packets(1));
  s1_frames_ok    <= std_logic_vector(cnt_frames_ok(1));
  s1_frames_err   <= std_logic_vector(cnt_frames_err(1));
  s1_lost_packets <= std_logic_vector(cnt_lost(1));
  s1_dropped      <= std_logic_vector(cnt_dropped(1));
  s1_last_frame   <= std_logic_vector(last_frame(1));
  s1_stalls       <= std_logic_vector(cnt_stalls(1));

end architecture rtl;
