-- SPDX-License-Identifier: MIT
-- Copyright (c) 2026 ANADOLOGIC
----------------------------------------------------------------------------------------------------
-- Shared definitions of the video packet layer (both nodes).
--
-- One packet = one Aurora 64B/66B frame of 64-bit words:
--
--   word 0  H0  [63:32] sync word "P02V"   [31:24] stream ID   [23:16] flags   [15:0] payload bytes
--   word 1  H1  [63:32] frame ID           [31:16] packet index in the frame   [15:0] sequence number
--   ...         payload, ceil(payload bytes / 8) words, unused bytes of the last word are 0
--   last    T   [63:32] end word "P02E"    [31:0]  CRC-32 over all words before this one   (TLAST)
--
--   flags   [7:4] format version   [2] format change (reserved, 0)   [1] EOF   [0] SOF
--
-- The depacketiser writes each frame to memory followed by a two-word frame trailer:
--
--   word 0  [63:32] trailer word "P02F"    [31:24] stream ID   [23:16] frame status   [15:0] 0
--   word 1  [63:32] frame ID               [31:0]  frame bytes received             (TLAST)
--
-- Documentation: VIVADO_2024.1/PACKET_LAYER.md
----------------------------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

package p02_pkg is

  constant C_SYNC_WORD      : std_logic_vector(31 downto 0) := x"50303256";  -- "P02V"
  constant C_END_WORD       : std_logic_vector(31 downto 0) := x"50303245";  -- "P02E"
  constant C_TRAILER_WORD   : std_logic_vector(31 downto 0) := x"50303246";  -- "P02F"
  constant C_FORMAT_VERSION : std_logic_vector(3 downto 0)  := x"1";

  -- bits of the flags field
  constant C_FLAG_SOF : natural := 0;
  constant C_FLAG_EOF : natural := 1;
  constant C_FLAG_FMT : natural := 2;

  -- bits of the frame status in the frame trailer
  constant C_ST_COMPLETE    : natural := 0;  -- SOF ... EOF, every packet in order
  constant C_ST_ERR_GAP     : natural := 1;  -- a packet of the frame was lost or out of order
  constant C_ST_ERR_RESTART : natural := 2;  -- a new SOF came before the EOF
  constant C_ST_ERR_LINK    : natural := 3;  -- the link went down inside the frame
  constant C_ST_ERR_STALL   : natural := 4;  -- the frame output did not take data (DMA stopped)

  constant C_CRC_INIT : std_logic_vector(31 downto 0) := x"FFFFFFFF";

  -- CRC-32, polynomial 0x04C11DB7, no reflection, no final XOR (CRC-32/MPEG-2), over one 64-bit
  -- word, bit 63 first.
  function crc32_d64(crc : std_logic_vector(31 downto 0);
                     d   : std_logic_vector(63 downto 0)) return std_logic_vector;

end package p02_pkg;

package body p02_pkg is

  function crc32_d64(crc : std_logic_vector(31 downto 0);
                     d   : std_logic_vector(63 downto 0)) return std_logic_vector is
    constant C_POLY : std_logic_vector(31 downto 0) := x"04C11DB7";
    variable c      : std_logic_vector(31 downto 0);
    variable fb     : std_logic;
  begin
    c := crc;
    for i in 63 downto 0 loop
      fb := c(31) xor d(i);
      c  := c(30 downto 0) & '0';
      for b in 0 to 31 loop
        c(b) := c(b) xor (C_POLY(b) and fb);
      end loop;
    end loop;
    return c;
  end function crc32_d64;

end package body p02_pkg;
