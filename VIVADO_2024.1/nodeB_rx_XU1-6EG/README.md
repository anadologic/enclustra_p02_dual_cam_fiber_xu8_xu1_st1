# Node B: Receiver FPGA Design (XU1-ST1)

| Target | Value |
|--------|-------|
| Module | **ME-XU1-6EG-1I-D12E**, Vivado part **`xczu6eg-ffvc900-1-i`** |
| Base board | **ME-ST1** |
| Tool | Vivado 2024.1 |
| Output | `export/p02_nodeB_xu1_st1.xsa` (with bitstream) |
| Role | Receives the packets from the SFP+, checks them and writes complete frames of the two cameras into memory; the display (mini DisplayPort) is driven by the PS |

```bash
XILINX_ROOT=/tools/Xilinx scripts/build_all.sh     # create_project.tcl + build.tcl -> export/p02_nodeB_xu1_st1.xsa
```

## What is in the design

| Part | Content |
|------|---------|
| Board base, [platform/](platform/) | Zynq UltraScale+ PS configuration of the ME-XU1-6EG on the ME-ST1 with the PS DisplayPort output (`bd/ps_config.tcl`), pin constraints (`constraints/ME_XU1_6EG_ST1.xdc`), the Enclustra pinout file in `constraints/reference/` |
| Block design | `../common/bd/video_bd.tcl`, the same as on Node A ([../VIDEO_TRANSPORT.md](../VIDEO_TRANSPORT.md)). Node B uses the receive path: Aurora 64B/66B RX → `fifo_rx` → `depkt` (depacketiser and demultiplexer) → `efifo0` / `efifo1` → `dma_rx0` / `dma_rx1` (frame write, scatter-gather in cyclic mode: a ring of buffers per camera) |
| What the depacketiser checks | Sync word, header, CRC and sequence number of every packet. After a wrong or lost packet or a link loss, the open frame is closed with an error status and data is dropped until the next start of frame ([../PACKET_LAYER.md](../PACKET_LAYER.md)) |
| SFP+ | `GTHE4_CHANNEL_X1Y7` (GTH quad 228, channel 3), reference clock `MGTREFCLK0_228` (pins R8 / R7) from Si5338 output **CLK2**; pins in `constraints/p02_nodeB_xu1_st1.xdc` |
| Display | Nothing in the PL. The frame buffers are shared with Linux; the Mali-400 draws them on the PS DisplayPort (PS-GTR, shares nothing with the SFP+) |
| Registers | Version (`"P02B"`, 0.2.0), link control and status, the four DMAs, the statistics of the packet layer: address map in [../VIDEO_TRANSPORT.md](../VIDEO_TRANSPORT.md), section 3 |
| Settings | `scripts/settings.tcl` (part, Aurora quad and lane, version) |

The transmit path is in the bitstream too, so the whole video path can be tested on this board
alone with the transceiver loopback (`p02-link loopback near-pma`, `p02-link loop`).

> **Vivado licence:** the XCZU6EG is not one of the devices of the free Vivado ML Standard Edition;
> synthesis and implementation need a Vivado ML Enterprise licence (or an evaluation licence).

## Build result

Timing met (worst setup slack +1.019 ns, hold +0.010 ns), no critical warning; 17 217 LUTs
(8.0 %), 27 988 registers (6.5 %), 52.5 block RAM tiles (7.4 %), one GTH channel.
