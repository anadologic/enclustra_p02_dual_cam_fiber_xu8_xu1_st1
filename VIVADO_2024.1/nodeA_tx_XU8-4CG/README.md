# Node A: Transmitter FPGA Design (XU8-ST1)

| Target | Value |
|--------|-------|
| Module | **ME-XU8-4CG-1I-D11E**, Vivado part **`xczu4cg-fbvb900-1-i`** |
| Base board | **ME-ST1** |
| Tool | Vivado 2024.1 |
| Output | `export/p02_nodeA_xu8_st1.xsa` (with bitstream) |
| Role | Reads the frames of two cameras from memory, packetises and multiplexes them, sends them over the SFP+ |

The XCZU4CG is a **CG** device: dual-core Cortex-A53 and no GPU. Node A needs no display.

```bash
XILINX_ROOT=/tools/Xilinx scripts/build_all.sh     # create_project.tcl + build.tcl -> export/p02_nodeA_xu8_st1.xsa
```

## What is in the design

| Part | Content |
|------|---------|
| Board base, [platform/](platform/) | Zynq UltraScale+ PS configuration of the ME-XU8-4CG on the ME-ST1 (`bd/ps_config.tcl`), pin constraints (`constraints/ME_XU8_4CG_ST1.xdc`), the Enclustra pinout file in `constraints/reference/` |
| Camera ports | The two Gigabit Ethernet ports are PS GEMs over MIO: GEM0 (MIO 26-37, PHY address 3) and GEM3 (MIO 64-75, PHY address 7). No Ethernet logic in the PL |
| Block design | `../common/bd/video_bd.tcl`, the same as on Node B ([../VIDEO_TRANSPORT.md](../VIDEO_TRANSPORT.md)). Node A uses the transmit path: `dma_tx0` / `dma_tx1` (frame read) → `pkt0` / `pkt1` (packetiser) → `pkt_mux` → `fifo_tx` → Aurora 64B/66B TX |
| SFP+ | `GTHE4_CHANNEL_X0Y7` (GTH quad 224, channel 3), reference clock `MGTREFCLK0_224` (pins L8 / L7) from Si5338 output **CLK3**; pins in `constraints/p02_nodeA_xu8_st1.xdc` |
| Registers | Version (`"P02A"`, 0.2.0), link control and status, the four DMAs, the statistics of the packet layer: address map in [../VIDEO_TRANSPORT.md](../VIDEO_TRANSPORT.md), section 3 |
| Settings | `scripts/settings.tcl` (part, Aurora quad and lane, version) |

The receive path is in the bitstream too, so the whole video path can be tested on this board
alone with the transceiver loopback (`p02-link loopback near-pma`, `p02-link loop`).

## Build result

Timing met (worst setup slack +0.674 ns, hold +0.010 ns), no critical warning; 17 202 LUTs
(19.6 %), 28 135 registers (16.0 %), 35.5 block RAM tiles (27.7 %), one GTH channel.
