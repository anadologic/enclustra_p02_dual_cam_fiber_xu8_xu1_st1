// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ANADOLOGIC
/*
 * Definitions shared by the PL (release 0.2) and the software of both nodes.
 *
 *   - address map and registers of the block design (VIVADO_2024.1/common/bd/video_bd.tcl)
 *   - frame information block: 64 bytes that Node A software puts in front of the pixel data
 *   - frame trailer: 16 bytes that the depacketiser (PL) writes behind every received frame
 *
 * The packet format on the fibre itself is handled in the PL only:
 * VIVADO_2024.1/common/hdl/p02_pkg.vhd, VIVADO_2024.1/PACKET_LAYER.md.
 * All fields are little endian (the byte order of the Cortex-A53 and of the AXI DMA).
 */
#ifndef P02_FORMAT_H
#define P02_FORMAT_H

#include <stdint.h>

/* ---- address map (PS view, M_AXI_HPM0_FPD), 64 KB per block ------------------------------------ */
#define P02_ADDR_VERSION      0xA0000000u /* AXI GPIO: ch1 magic, ch2 hardware version */
#define P02_ADDR_LINK_CTRL    0xA0010000u /* AXI GPIO out: pma_init, reset_pb, loopback, power_down */
#define P02_ADDR_LINK_STATUS  0xA0020000u /* AXI GPIO in: channel_up, lane_up, ... */
#define P02_ADDR_DMA_TX0      0xA0030000u /* AXI DMA, MM2S, simple mode: frames of stream 0 */
#define P02_ADDR_DMA_TX1      0xA0040000u /* AXI DMA, MM2S, simple mode: frames of stream 1 */
#define P02_ADDR_DMA_RX0      0xA0050000u /* AXI DMA, S2MM, scatter-gather: frames of stream 0 */
#define P02_ADDR_DMA_RX1      0xA0060000u /* AXI DMA, S2MM, scatter-gather: frames of stream 1 */
#define P02_ADDR_REGS         0xA0070000u /* p02_regs: statistics, soft reset */
#define P02_MAP_SIZE          0x10000u

#define P02_MAGIC_NODE_A      0x50303241u /* "P02A" */
#define P02_MAGIC_NODE_B      0x50303242u /* "P02B" */
#define P02_HW_VERSION(major, minor, patch) (((major) << 16) | ((minor) << 8) | (patch))

/* ---- link_ctrl / link_status bits ---------------------------------------------------------------- */
#define P02_CTRL_PMA_INIT       (1u << 0)
#define P02_CTRL_RESET_PB       (1u << 1)
#define P02_CTRL_LOOPBACK_SHIFT 2
#define P02_CTRL_LOOPBACK_MASK  (7u << 2)
#define P02_CTRL_POWER_DOWN     (1u << 5)

#define P02_LINK_CHANNEL_UP     (1u << 0)
#define P02_LINK_LANE_UP        (1u << 1)
#define P02_LINK_PLL_LOCK       (1u << 2)
#define P02_LINK_HARD_ERR       (1u << 3)
#define P02_LINK_SOFT_ERR       (1u << 4)

/* ---- p02_regs (VIVADO_2024.1/common/hdl/p02_regs.vhd) --------------------------------------------- */
#define P02_REGS_ID_VALUE       0x50303252u /* "P02R" */
#define P02_REGS_CTRL_RESET     (1u << 0)   /* 1 = packet layer in reset (counters, frame IDs cleared) */

enum p02_regs_offset {
  P02_REG_ID               = 0x00,
  P02_REG_FORMAT           = 0x04, /* [31:16] payload words per packet, [3:0] packet format version */
  P02_REG_CTRL             = 0x08,
  P02_REG_TX0_FRAMES       = 0x10,
  P02_REG_TX0_PACKETS      = 0x14,
  P02_REG_TX1_FRAMES       = 0x18,
  P02_REG_TX1_PACKETS      = 0x1C,
  P02_REG_MUX_SENT         = 0x20,
  P02_REG_MUX_DISCARDED    = 0x24, /* packets thrown away while the link was down */
  P02_REG_RX_CRC_ERR       = 0x30,
  P02_REG_RX_FMT_ERR       = 0x34,
  P02_REG_RX_OVF_DROP      = 0x38,
  P02_REG_RX_LINK_DOWN     = 0x3C,
  P02_REG_RX0_PACKETS      = 0x40, /* stream 1: + P02_REG_RX_STREAM_STEP */
  P02_REG_RX0_FRAMES_OK    = 0x44,
  P02_REG_RX0_FRAMES_ERR   = 0x48,
  P02_REG_RX0_LOST_PACKETS = 0x4C,
  P02_REG_RX0_DROPPED      = 0x50,
  P02_REG_RX0_LAST_FRAME   = 0x54,
  P02_REG_RX0_STALLS       = 0x58,
  P02_REG_RX_STREAM_STEP   = 0x20
};

/* ---- frame information block ------------------------------------------------------------------------ */
#define P02_INFO_MAGIC          0x50303249u /* "P02I" */
#define P02_INFO_VERSION        1
#define P02_INFO_BYTES          64

#define P02_PIXFMT_MONO8        0x01080001u /* GenICam PFNC Mono8 */
#define P02_PIXFMT_TEST         0x50303254u /* "P02T": test pattern of p02-link, not a picture */

struct p02_frame_info {
  uint32_t magic;               /* P02_INFO_MAGIC */
  uint16_t version;             /* P02_INFO_VERSION */
  uint16_t info_bytes;          /* P02_INFO_BYTES: where the payload starts */
  uint32_t payload_bytes;       /* pixel data bytes behind this block */
  uint32_t pixel_format;        /* P02_PIXFMT_* */
  uint16_t width;               /* pixels */
  uint16_t height;              /* lines */
  uint32_t stride;              /* bytes per line */
  uint32_t camera;              /* 0 or 1, the stream ID */
  uint32_t frame_number;        /* counted by the sending software, per camera */
  uint64_t camera_timestamp_ns; /* time stamp of the camera */
  uint64_t tx_time_ns;          /* CLOCK_MONOTONIC of the sender when the frame went to the DMA */
  uint64_t camera_frame_id;     /* frame ID that the camera gave */
  uint8_t  reserved[8];
};

/* ---- frame trailer: the last 16 bytes of every frame transfer of dma_rx0 / dma_rx1 ----------------- */
#define P02_TRAILER_MAGIC       0x50303246u /* "P02F" */
#define P02_TRAILER_BYTES       16

#define P02_ST_COMPLETE         0x01 /* the only status with a usable frame */
#define P02_ST_ERR_GAP          0x02 /* a packet of the frame was lost */
#define P02_ST_ERR_RESTART      0x04 /* a new frame started before this one ended */
#define P02_ST_ERR_LINK         0x08 /* the link went down inside the frame */
#define P02_ST_ERR_STALL        0x10 /* the DMA did not take the data */

struct p02_frame_trailer {
  uint16_t zero;
  uint8_t  status;              /* P02_ST_* */
  uint8_t  stream;              /* 0 or 1 */
  uint32_t magic;               /* P02_TRAILER_MAGIC */
  uint32_t frame_bytes;         /* frame bytes received (information block + payload) */
  uint32_t frame_id;            /* frame ID of the packet layer: counts the frames of the stream */
};

#ifdef __cplusplus
static_assert(sizeof(p02_frame_info) == P02_INFO_BYTES, "p02_frame_info must be 64 bytes");
static_assert(sizeof(p02_frame_trailer) == P02_TRAILER_BYTES, "p02_frame_trailer must be 16 bytes");
#endif

#endif /* P02_FORMAT_H */
