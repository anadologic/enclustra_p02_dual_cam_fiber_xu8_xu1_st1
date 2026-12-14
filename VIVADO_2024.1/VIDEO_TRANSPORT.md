# Video transport in the block design (hardware 0.2)

Training log of the second hardware release: the packet layer of [PACKET_LAYER.md](PACKET_LAYER.md)
in the block design, with the frame DMAs and the registers, and the software that drives it. The
link itself (Aurora, GT, Si5338) is unchanged from hardware 0.1 ([AURORA_LINK.md](AURORA_LINK.md)).

## 1. Architecture

The block design is the same on both nodes and has both directions. Node A uses the transmit path
and Node B the receive path; with both on every board, the whole video path can be tested on one
board with the GT loopback.

```
                     pl_clk2 200 MHz (data)                                 user_clk 161.13 MHz
PS S_AXI_HP0_FPD ─► dma_tx0 (MM2S) ─► pkt0 ─┐
   (frame read)  ─► dma_tx1 (MM2S) ─► pkt1 ─┴► pkt_mux ─► fifo_tx ════► Aurora TX ─► GTH ─► SFP+ TX

PS S_AXI_HP1_FPD ◄─ dma_rx0 (S2MM) ◄─ efifo0 ◄─┐
   (frame write) ◄─ dma_rx1 (S2MM) ◄─ efifo1 ◄─┴─ depkt ◄─ fifo_rx ◄════ Aurora RX ◄─ GTH ◄─ SFP+ RX
   + descriptors

PS M_AXI_HPM0_FPD ─► axi_smc_ctrl ─► version_reg, link_ctrl, link_status, the four DMAs (pl_clk0 100 MHz)
                                  └► regs: statistics and soft reset of the packet layer (pl_clk2)
channel_up ─► pkt_mux (throw packets away), depkt (close open frames)
```

## 2. What was used

| Component | Version | Configuration |
|-----------|---------|---------------|
| `dma_tx0`, `dma_tx1`: AXI DMA | 7.1 | MM2S only, simple mode (no scatter-gather), 26-bit length, AXI-MM 128 bit, stream 64 bit, bursts 64, 40-bit addresses |
| `dma_rx0`, `dma_rx1`: AXI DMA | 7.1 | S2MM only, **scatter-gather** (no status / control stream), 26-bit length, AXI-MM 128 bit, stream 64 bit, bursts 64, 40-bit addresses; used in **cyclic mode** |
| `pkt0`, `pkt1`, `pkt_mux`, `depkt`, `regs` | `common/hdl/*.vhd` | Module references (RTL in the project, no packaged IP). Packet of 512 payload words, packet FIFO 4096 words, stall timeout 2048 clocks |
| `efifo0`, `efifo1`: AXI4-Stream Data FIFO | 2.0 | 4096 words, one clock: 32 KB of room in front of each frame-write DMA |
| `fifo_tx`, `fifo_rx`, Aurora 64B/66B, AXI GPIOs, PS | as in 0.1 | PS: `S_AXI_HP1_FPD` (128 bit) added |
| `axi_smc_ctrl` (SmartConnect) | | 8 masters, two clocks (pl_clk0, and pl_clk2 for `regs`) |
| `axi_smc_tx` / `axi_smc_rx` (SmartConnect) | | 2 / 4 slaves (frame data, and the descriptors of the two receive DMAs) |

Why these DMA modes:

- **Transmit, simple mode:** software starts one transfer per frame, when the camera library has a
  frame. If software is late, the frame waits in the camera buffer queue; nothing is lost.
- **Receive, scatter-gather in cyclic mode:** the Aurora receive side has no flow control, so the
  PL must have a place for a frame whether software is ready or not. In cyclic mode the DMA walks a
  ring of descriptors (one buffer each) without software: it fills one buffer per frame and goes on.
  Software only looks which buffers are complete. With a ring of four buffers the display always
  has a complete frame while the PL writes the next one.

## 3. Address map and registers

| Address | Block | Clock |
|---------|-------|-------|
| 0xA000_0000 | `version_reg` (ch1 magic "P02A" / "P02B", ch2 version 0.2.0) | pl_clk0 |
| 0xA001_0000 | `link_ctrl` ([0] pma_init, [1] reset_pb, [4:2] loopback, [5] power_down) | pl_clk0 |
| 0xA002_0000 | `link_status` | pl_clk0 |
| 0xA003_0000 | `dma_tx0` | pl_clk0 (data: pl_clk2) |
| 0xA004_0000 | `dma_tx1` | pl_clk0 (data: pl_clk2) |
| 0xA005_0000 | `dma_rx0` | pl_clk0 (data, descriptors: pl_clk2) |
| 0xA006_0000 | `dma_rx1` | pl_clk0 (data, descriptors: pl_clk2) |
| 0xA007_0000 | `regs` | pl_clk2 |

`regs` (`common/hdl/p02_regs.vhd`):

| Offset | Register |
|--------|----------|
| 0x00 | ID "P02R" (`0x50303252`) |
| 0x04 | [31:16] payload words per packet, [3:0] packet format version |
| 0x08 | Control, read / write: [0] 1 = packet layer in reset (state, counters and frame IDs cleared) |
| 0x10 … 0x1C | Transmit stream 0 / 1: frames sent, packets sent |
| 0x20, 0x24 | Mux: packets sent, packets thrown away while the link was down |
| 0x30 … 0x3C | Receive: packets removed (CRC, format, FIFO full), link-down events |
| 0x40 … 0x58 | Receive stream 0: correct packets, frames complete, frames closed with an error, packets missing by sequence number, packets skipped, ID of the last complete frame, output stalls |
| 0x60 … 0x78 | Receive stream 1: the same |

Interrupts on `pl_ps_irq0`: [0] `dma_tx0`, [1] `dma_tx1`, [2] `dma_rx0`, [3] `dma_rx1`. Software
polls; the interrupts are not used yet.

The same definitions for software: `layers/meta-p02/recipes-apps/p02-common/files/p02_format.h`.

## 4. Frame formats for software

In memory a frame is: **frame information block** (64 bytes, written by the sending software),
then the pixel data. The PL carries both as one block of bytes. On the receive side the DMA writes
this block in whole 64-bit words and the depacketiser adds the **frame trailer** (16 bytes) with the
frame status. Both structures are in `p02_format.h` (`struct p02_frame_info`,
`struct p02_frame_trailer`); the trailer is described in [PACKET_LAYER.md](PACKET_LAYER.md).

| Field of the information block | Content |
|--------------------------------|---------|
| `magic`, `version`, `info_bytes` | "P02I", 1, 64 |
| `payload_bytes` | Pixel data bytes behind the block |
| `pixel_format` | `0x01080001` = Mono8 (GenICam PFNC); "P02T" = test pattern of `p02-link` |
| `width`, `height`, `stride` | Picture size |
| `camera`, `frame_number` | Stream ID; frame number counted by the sending software |
| `camera_timestamp_ns`, `camera_frame_id` | From the camera |
| `tx_time_ns` | Clock of the sender when the frame went to the DMA |

## 5. Steps

1. `common/hdl/p02_regs.vhd`: AXI4-Lite registers.
2. `common/bd/video_bd.tcl`: the block design. The RTL blocks are **module references**
   (`create_bd_cell -type module -reference p02_packetiser pkt0`), so `create_project.tcl` adds
   `common/hdl/*.vhd` to the project before it builds the block design. `link_bd.tcl` (hardware
   0.1) is kept for reference.
3. First validation: critical warning `BD 41-1347`, "reset pin … is connected to asynchronous reset
   source /regs/pl_resetn". The block design did not know that this output of `p02_regs` is
   synchronous to its clock. Solved with `X_INTERFACE_INFO` / `X_INTERFACE_PARAMETER` attributes in
   the VHDL file (reset output, active low, `ASSOCIATED_RESET` of `s_axi_aclk`).
4. `common/constraints/p02_common.xdc`: false path to the first flop of the two `channel_up`
   synchronisers.
5. Version register 0.2.0 in both `settings.tcl` files.
6. Device tree (`layers/meta-p02/recipes-bsp/device-tree/files/p02-link.dtsi`): the four DMA nodes
   `dma_tx0` … `dma_rx1` and the three GPIO nodes are disabled, so no Linux driver touches the PL
   clocks (the lesson of hardware 0.1). The file belongs to the hardware release: a label that the
   bitstream does not have stops the device-tree build.

```bash
cd VIVADO_2024.1/nodeA_tx_XU8-4CG   # or nodeB_rx_XU1-6EG
scripts/build_all.sh        # create_project.tcl + build.tcl -> export/<project>.xsa
```

## 6. Software

`layers/meta-p02/recipes-apps/`:

| File | Content |
|------|---------|
| `p02-common/files/p02_format.h` | Address map, registers, frame information block, frame trailer (C header) |
| `p02-common/files/p02_hw.hpp` | `Pl` (register access with the clock check), `CmaBuffer`, `TxDma`, `RxRing`, `LinkWatch` (time of every link change, 1 ms) |
| `p02-link/files/src/p02-link.cpp` | Test tool: `status`, `reset`, `loopback`, `clear`, `loop`, `send`, `recv`; for the link-loss tests `watch`, `hold`, `dark` ([LINK_RESILIENCE.md](../LINK_RESILIENCE.md)) |
| `p02-tx/` | Node A application: two cameras to the two frame-read DMAs ([README](../layers/meta-p02/recipes-apps/p02-tx/README.md)) |
| `p02-rx/` | Node B application: the two receive rings on the monitor ([README](../layers/meta-p02/recipes-apps/p02-rx/README.md)) |

Transmit (`TxDma`): reset, run; per frame write the buffer address and the length, wait for the
"transfer complete" bit.

Receive (`RxRing`), the cyclic ring:

1. Reset the DMA. Build N descriptors in CMA memory (64 bytes each, each pointing to the next, the
   last one to the first), each with its buffer address and buffer size.
2. Write the first descriptor address to `S2MM_CURDESC`, set run + cyclic in `S2MM_DMACR`.
3. Write `S2MM_TAILDESC` with the address of a descriptor that is **not** in the ring: the DMA
   never reaches it and never stops (PG021, cyclic mode).
4. Poll: when the status word of the next descriptor has the "complete" bit, the buffer holds a
   frame; the low 26 bits are the number of bytes. Read the trailer in the last 16 bytes. Then
   write 0 to the status word and go to the next descriptor.
5. Overrun check: the DMA never waits. When software pauses for longer than the ring holds frames,
   the DMA goes around and writes over buffers that were not read; the ring is then no longer in
   the order of arrival. Before a buffer is taken, the descriptor **before** it is read: software
   released it, so its status must be 0. When it is complete again, this is an overrun: write 0 to
   the status of every descriptor and wait for the first one that completes (that is where the DMA
   is now). `S2MM_CURDESC` is not used for this: on the board it was one descriptor ahead of the
   buffer that was being filled.

Cache rule (the PL reads and writes DDR behind the CPU cache): clean + invalidate (`dc civac`)
after the CPU wrote a frame or a descriptor and before the PL reads it, and before the CPU reads
what the PL wrote. A descriptor is exactly one cache line (64 bytes), and software writes its
status word and flushes it at once, so the CPU never writes an old copy over a new status from
the DMA.

`p02-link` refuses hardware older than 0.2.0: the version register is at the same address in every
release and is read first, because an access to an address that the bitstream does not have would
stop the kernel.

## 7. Build results

| | Node A (`xczu4cg-fbvb900-1-i`) | Node B (`xczu6eg-ffvc900-1-i`) |
|-|--------------------------------|--------------------------------|
| Worst setup / hold slack | +0.674 ns / +0.010 ns | +1.019 ns / +0.010 ns |
| Critical warnings | none | none |
| Unsafe clock crossings (`report_clock_interaction`) | none | none |
| CLB LUTs | 17 202 (19.6 %) | 17 217 (8.0 %) |
| CLB registers | 28 135 (16.0 %) | 27 988 (6.5 %) |
| Block RAM tiles | 35.5 (27.7 %) | 52.5 (7.4 %) |
| GTHE4_CHANNEL | 1 | 1 |
| XSA | `nodeA_tx_XU8-4CG/export/p02_nodeA_xu8_st1.xsa` | `nodeB_rx_XU1-6EG/export/p02_nodeB_xu1_st1.xsa` |

Hardware 0.1 used 7023 LUTs: the video transport adds about 10 200 LUTs (three more DMAs, two of
them with scatter-gather, larger SmartConnects, two more FIFOs, and the packet layer, which is
about 2700 LUTs of it).

## 8. Board tests

Both boards with the 0.2 images. Node A over SSH, Node B over its serial console. Test frames of `p02-link`: camera size (1624 × 1240 + 64 = 2 013 824 bytes = 492
packets), both streams at the same time.

| Check, both nodes | Result |
|-------------------|--------|
| Boot | `p02-si5338.service` and `p02-link-init.service` `status=0`; no hang with four DMA nodes in the device tree (all disabled, `fclk0` / `fclk2` bound) |
| `p02-link status` | hardware 0.2.0, `regs` answers (format version 1, 512 payload words), link UP |

| Test | Command | Result |
|------|---------|--------|
| Node B alone, GT near-end PMA loopback | `p02-link loop -n 1000` | **1000 / 1000 good** on both streams, 984 000 packets, 0 CRC / format errors, 0 lost |
| Node A alone, GT near-end PMA loopback | `p02-link loop -n 1000` | **1000 / 1000 good**, the same counters |
| Node A → fibre → Node B, 30 frames/s per stream | A: `send -n 1000 -r 30`, B: `recv -n 1000 -b 8` | **1000 / 1000 good**, 0 closed with error, 0 missing, 0.97 Gbit/s |
| Node A → fibre → Node B, as fast as the software can | A: `send -n 2000`, B: `recv -n 2000 -b 8` | **2000 / 2000 good**, 165 frames/s per stream, 5.33 Gbit/s |
| Link down for about 1 s during a 30 frames/s transfer (GT reset on Node B, `p02-link reset`) | A: `send -n 600 -r 30`, B: `recv -n 600` | see below |

Time from the start of the two frame-read DMAs to both frames in memory (loop test): 3.4 ms to
5.6 ms, average 4.4 ms. Two frames are 4 MB, about 3.3 ms on a 10 Gbit/s line.

The 3.25 Gbit/s of the loop test and the 5.33 Gbit/s of the two-board test are the speed of the test
software (it generates and checks every word of every frame on one core), not of the link.

### Link down during a transfer

| Observation | Value |
|-------------|-------|
| Node A: frames sent | 600 per stream in 19.97 s, 30.0 frames/s: **the sender did not stop** |
| Node A: packets thrown away by the mux | 32 472 = 66 frames (33 per stream) |
| Node B: transfers received | 567 per stream, all good; **no broken frame, none closed with an error** |
| Node B: missing by frame number | 33 per stream |
| Node B: counters | link-down events 1; packets lost by sequence number 16 236 per stream (= 33 × 492) |
| Outage seen by the video | 33 frames = 1.1 s, the time of the GT reset; the stream went on by itself |

The numbers of both ends agree to the packet. No frame was closed with an error here because the
link went down between two frames: at 30 frames/s a frame is a burst of about 3.4 ms every 33 ms.
The fibre unplug test ([LINK_RESILIENCE.md](../LINK_RESILIENCE.md), section 4) also catches frames in flight.

### First-run notes

- The scatter-gather cyclic mode of the frame-write DMAs worked at the first try with the sequence
  of section 6 (current descriptor, run + cyclic, tail pointer outside the ring).
- The overrun check (section 6, point 5) was added with the display application:
  after one pause of the program the frames were read out of order and the "missing" counter grew
  with every frame. With the check one pause is one overrun and the count is exact (560 frames
  sent = 542 shown + 18 missing). Details: [p02-rx README](../layers/meta-p02/recipes-apps/p02-rx/README.md), section 6.
- Idle DMA status words: `0x00000001` (halted) for the transmit DMAs, `0x00010009` (halted,
  scatter-gather included) for the receive DMAs.
