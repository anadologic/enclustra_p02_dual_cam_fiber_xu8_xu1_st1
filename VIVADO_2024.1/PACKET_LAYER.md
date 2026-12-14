# Video packet layer (packetiser, mux, depacketiser)

Training log of the PL blocks that carry two video streams over the one Aurora link: what they do,
the packet format, and why they are built this way. This document
describes the blocks on their own; [VIDEO_TRANSPORT.md](VIDEO_TRANSPORT.md) puts them into the block
design with the frame DMAs.

## 1. Place in the data path

```
NODE A (200 MHz data clock)                                        NODE B (200 MHz data clock)

camera 1 frame (DMA MM2S) -> p02_packetiser #0 -+                +-> frame + trailer, stream 0 (DMA S2MM)
                                                +-> p02_mux2 ... -> p02_depacketiser
camera 2 frame (DMA MM2S) -> p02_packetiser #1 -+     |    ^     +-> frame + trailer, stream 1 (DMA S2MM)
                                                      v    |
                                          fifo_tx -> Aurora 64B/66B -> fibre -> Aurora -> fifo_rx
```

A frame is one AXI4-Stream packet of 64-bit words (TLAST at the end). For the PL it is a block of
bytes: the PL does not know the picture size. Node A software puts a 64-byte frame information
block (size, pixel format, camera frame number, time stamp) in front of the pixels; Node B software
reads it from the received buffer. It is defined in `p02_format.h` ([VIDEO_TRANSPORT.md](VIDEO_TRANSPORT.md), section 4).

## 2. Files

| File | Content |
|------|---------|
| `common/hdl/p02_pkg.vhd` | Constants of the format, CRC-32 function (shared by both nodes) |
| `common/hdl/p02_packetiser.vhd` | One stream: frame → packets |
| `common/hdl/p02_mux2.vhd` | Two packet streams → one, round robin; throws packets away while the link is down |
| `common/hdl/p02_depacketiser.vhd` | Packets → two frame streams with a frame trailer; checks, statistics |
| `common/scripts/synth_check.tcl` | Out-of-context synthesis, place and route of each block |

The RTL is VHDL-93 (the block design can take such files as module references; VHDL-2008 files
cannot be used that way).

## 3. Packet format (version 1)

One packet is one Aurora frame of 64-bit words. The default payload is 512 words (4096 bytes); a
camera frame of 1624×1240 Mono8 plus the 64-byte block is 2 013 824 bytes = 492 packets.

| Word | Bits | Field | Description |
|------|------|-------|-------------|
| 0 (H0) | 63:32 | Sync word | `0x50303256` ("P02V") |
| | 31:24 | Stream ID | 0 = camera 1, 1 = camera 2 |
| | 23:16 | Flags | [7:4] format version (1), [2] format change (reserved, 0), [1] EOF, [0] SOF |
| | 15:0 | Payload length | Bytes in this packet, 1 … 4096 |
| 1 (H1) | 63:32 | Frame ID | Counts the frames of the stream from 0 |
| | 31:16 | Packet index | Position of the packet in its frame, 0 for the SOF packet |
| | 15:0 | Sequence number | Counts the packets of the stream; does not restart with a new frame |
| 2 … | | Payload | ceil(length / 8) words; unused bytes of the last word are 0 |
| last | 63:32 | End word | `0x50303245` ("P02E") |
| | 31:0 | CRC-32 | Over all words before this one |

CRC: polynomial `0x04C11DB7`, start value `0xFFFFFFFF`, no reflection, no final XOR (CRC-32/MPEG-2),
each word with bit 63 first. Overhead: 3 words for 512 words of payload (0.6 %).

The fields are those of the table in [README.md](README.md). Two things were decided here: the
header is exactly two words, and the CRC has its own word at the end with an end word next to it.

### Frame trailer (written to memory by the depacketiser)

The depacketiser gives each frame to its DMA as: the frame data in whole 64-bit words, then two
trailer words (TLAST on the second). The DMA reports the number of bytes it wrote; the trailer is
in the last 16 bytes.

| Word | Bits | Field |
|------|------|-------|
| 0 | 63:32 | Trailer word `0x50303246` ("P02F") |
| | 31:24 | Stream ID |
| | 23:16 | Frame status (one bit set, see below) |
| | 15:0 | 0 |
| 1 | 63:32 | Frame ID |
| | 31:0 | Frame bytes received |

| Status | Name | Meaning | Use the frame? |
|--------|------|---------|----------------|
| `0x01` | COMPLETE | SOF … EOF, every packet in order and correct | yes |
| `0x02` | ERR_GAP | A packet of the frame was lost or came out of order | no |
| `0x04` | ERR_RESTART | A new SOF came before the EOF | no |
| `0x08` | ERR_LINK | The link went down inside the frame | no |
| `0x10` | ERR_STALL | The output did not take data (DMA stopped) | no |

Software shows only COMPLETE frames. For the other statuses the data in front of the trailer is the
correct start of the frame, never wrong data (except ERR_STALL, where words of the last packet can
be missing).

## 4. The blocks

### p02_packetiser

- Collects up to 512 payload words of the frame in a block RAM, then sends header H0, H1, the
  payload and the CRC word without a gap. The packet is collected first because its length and the
  EOF flag belong in the header, which comes before the payload.
- The frame ID counts frames, the sequence number counts packets; both start at 0 after reset.
- Bytes that TKEEP marks as unused are sent as 0.
- Statistics: frames sent, packets sent.

### p02_mux2

- Takes whole packets from the two packetisers, round robin.
- **Link down:** packets are taken and thrown away instead of waiting. If the mux waited, the DMAs
  and the camera software on Node A would stop whenever the fibre is unplugged. This way they run on,
  and the receiver starts again at the next SOF after the link is back.
- Statistics: packets sent, packets thrown away.

### p02_depacketiser

The Aurora receive interface has no flow control: data that is not taken is lost. The block
therefore always takes the input and is built in two parts.

1. **Receive side: store and check.** Each packet is written to a packet FIFO (4096 words). It
   becomes visible to the read side only when its last word has come and all checks are passed: sync
   word, format version, stream ID 0 or 1, length, number of words, end word, CRC. A wrong packet is
   removed by moving the write pointer back. The same happens when the FIFO is full.
   Result: the read side sees only correct packets and can trust every header field. A bit error in
   the stream ID cannot put data into the other stream.
2. **Read side: frame logic per stream.** A frame starts with a SOF packet (packet index 0) and
   continues with the same frame ID and the next packet index. If this is not the case (a packet was
   removed, or a new SOF comes), the frame is closed at once with an error status in its trailer, and
   the stream waits for the next SOF. Packets outside a frame are skipped and counted.

Other rules:

- **Link down** (`channel_up` = 0): the packet in progress is forgotten and the input ignored. When
  nothing is left to read, open frames are closed with ERR_LINK.
- **One stream must not stop the other.** The read side handles one packet at a time. If the output
  of a stream takes no data for 2048 clocks (10 µs; its DMA is stopped or has an error), the stream is
  marked as stalled and its packets are skipped. When the output takes data again, the open frame is
  closed with ERR_STALL and the stream continues with the next SOF. The other stream runs on.
- **Statistics:** removed packets by reason (CRC, format, FIFO full), link-down events; per stream:
  correct packets, complete frames, frames closed with an error, packets missing by sequence number,
  packets skipped, last complete frame ID, stalls.

### Design rules found on the way

| Rule | Reason |
|------|--------|
| Packet FIFO depth ≥ stall timeout (in clocks) + 2 packets | While the read side waits for a stalled output, the packets of both streams collect in the FIFO. The block checks this rule at elaboration (4096 ≥ 2048 + 1028). |
| The input must be a little slower than the 200 MHz data clock | The read side needs 4 clocks per packet for the header and 2 per frame for the trailer; an input that never pauses is as fast or faster. In the hardware the input comes from the Aurora user clock (161.13 MHz), so at most 81 % of the clocks carry a word. |
| An elastic FIFO between the depacketiser and each DMA | Short pauses of the DMA (memory busy) must not look like a stall. |
| DMA buffer ≥ largest frame + 16 bytes | The trailer follows the frame. |

## 5. Synthesis check

`common/scripts/synth_check.tcl`: each block alone, out of context, placed and routed for
`xczu4cg-fbvb900-1-i` (Node B has the same speed grade) with a 5 ns clock and 1 ns of input / output
delay on the ports.

| Block | LUT | Flip-flops | Block RAM (RAMB36) | Setup slack | Hold slack |
|-------|-----|-----------|--------------------|-------------|------------|
| `p02_packetiser` (one stream) | 674 | 166 | 1 | +1.350 ns | +0.052 ns |
| `p02_mux2` | 79 | 70 | 0 | +2.710 ns | +0.055 ns |
| `p02_depacketiser` | 1253 | 1015 | 8 | +1.104 ns | +0.048 ns |

Both memories became block RAM. Node A needs two packetisers and the mux (about 1430 LUT, 2 block
RAM), Node B the depacketiser.

## 6. In the design, and one known limit

- The blocks are in the block design of hardware 0.2, with the two frame DMAs per direction, the elastic
  FIFOs, AXI-Lite registers for the statistics and the control bit, the 64-byte frame information block
  and the C header for software: [VIDEO_TRANSPORT.md](VIDEO_TRANSPORT.md).
- A packet that the mux cut at link-down stays in `fifo_tx` and joins the first packet after link-up
  on the wire: that one packet is removed by the depacketiser (format error). Accepted: one more frame can be lost after a
  link-down.
