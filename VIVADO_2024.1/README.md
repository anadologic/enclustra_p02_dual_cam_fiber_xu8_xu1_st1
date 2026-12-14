# Vivado 2024.1 Hardware Designs

Two Vivado designs, one per node, from **one block design** (`common/bd/video_bd.tcl`) and one set of
VHDL blocks (`common/hdl/`): both nodes use the same packet format and the same Aurora configuration.
Hardware release 0.2.0.

```bash
cd nodeA_tx_XU8-4CG                                # then the same in nodeB_rx_XU1-6EG
XILINX_ROOT=/tools/Xilinx scripts/build_all.sh     # create_project.tcl + build.tcl -> export/<project>.xsa
```

| Folder | Node | SoM / device | Carrier | Role |
|--------|------|--------------|---------|------|
| [nodeA_tx_XU8-4CG/](nodeA_tx_XU8-4CG/) | Node A | ME-XU8-4CG-1I-D11E / XCZU4CG | ME-ST1 | Two frame-read DMAs, packetisers, multiplexer, SFP+ transmitter |
| [nodeB_rx_XU1-6EG/](nodeB_rx_XU1-6EG/) | Node B | ME-XU1-6EG-1I-D12E / XCZU6EG | ME-ST1 | SFP+ receiver, depacketiser, two frame-write DMAs; the display is driven by the PS |

---

## Shared: optical link configuration

| Parameter | Value |
|-----------|-------|
| Protocol  | **Aurora 64B/66B v12.0** (`aurora_64b66b`, Vivado 2024.1 IP catalogue, no licence fee), framing mode, full duplex |
| Lanes     | 1 |
| Line rate | 10.3125 Gb/s with a 156.25 MHz reference clock (the IP accepts 0.5 … 12.5 Gb/s on these -1 devices). Must suit the SFP+ modules (10G). |
| Flow control | None. The bandwidth margin is large: two cameras are about 1 Gb/s on a 10G link. |
| Status signals | `channel_up`, `lane_up`, hard / soft error and the transceiver states: the `link_status` register (bits in [AURORA_LINK.md](AURORA_LINK.md), section 1) |

## Shared: board facts (ME-ST1 with both modules)

Sources: ME-ST1 user manual D-0000-456-001 v03, the Enclustra pinout files in
`<node>/platform/constraints/reference/`, the Xilinx package files, Vivado 2024.1
site queries, the Enclustra device trees in `../layers/meta-enclustra-amd`.

| Item | Node A: ME-XU8-4CG (`xczu4cg-fbvb900-1-i`) | Node B: ME-XU1-6EG (`xczu6eg-ffvc900-1-i`) |
|------|--------------------------------------------|--------------------------------------------|
| SFP+ cage J1100 (connector C-63/65 TX, C-66/68 RX) | GTH quad **224**, channel 3 (`GTHE4_CHANNEL_X0Y7`; Aurora: Quad_X0Y1, lane X0Y7). TX K5/K6, RX J3/J4 | GTH quad **228**, channel 3 (`GTHE4_CHANNEL_X1Y7`; Aurora: Quad_X1Y1, lane X1Y7). TX K5/K6, RX L3/L4 |
| GT reference clock | `MGTREFCLK0_224`, pins L7/L8, from Si5338 output **CLK3** | `MGTREFCLK0_228`, pins R7/R8, from Si5338 output **CLK2** |
| Si5338 clock generator on the ST1 (Si5338B-B-GMR, 100 MHz oscillator on IN3) | I2C address 0x70 on the main I2C bus = PS I2C0 (MIO 10-11). No clock until it is programmed; its NVM is one-time programmable (do not write it). | same |
| SFP module I2C (0x50 / 0x51) | I2C_FPGA bus, PS I2C1 over EMIO (K15 / K14) | I2C_FPGA bus, PS I2C1 over EMIO (C14 / C13) |
| SFP TX_DISABLE, LOS, MOD_ABS, RS0/RS1 | Not in the pinout or the user manual: they seem not to reach the FPGA (schematic needed) | same |
| Ethernet | GEM0 (MIO 26-37, PHY address 3) and GEM3 (MIO 64-75, PHY address 7), MDIO on MIO 76-77; both to RJ45 jacks J1101 / J1102 of the ST1 | same |
| mini DisplayPort | PS-GTR (not used on Node A) | PS-GTR lanes 1 / 0, 27 MHz reference clock (refclk 3): shares nothing with the SFP+ |
| HDMI (not used) | GTH quad 224 channels 0-2, same quad as the SFP+ | GTH quad 228 channels 0-2, same quad as the SFP+ |

The Si5338 output that feeds the SFP quad differs between the nodes (CLK3 on Node A, CLK2 on
Node B), so the Linux set-up of the clock generator has a per-node output.

## Shared: video packet format

Both nodes use one definition: the HDL package `common/hdl/p02_pkg.vhd` (for software:
`layers/meta-p02/recipes-apps/p02-common/files/p02_format.h`). Format version 1, one packet = one Aurora frame of 64-bit words:

| Word | Field | Width | Description |
|------|-------|-------|-------------|
| 0 | Sync word | 32 | `0x50303256` ("P02V"), checked on every packet |
| 0 | Stream ID | 8  | 0 = camera 1, 1 = camera 2 |
| 0 | Flags | 8 | [7:4] format version, [2] format change (reserved), [1] EOF, [0] SOF |
| 0 | Payload length | 16 | Bytes in this packet (1 … 4096) |
| 1 | Frame ID  | 32 | Counts the frames of the stream |
| 1 | Packet index | 16 | Position of the packet inside the frame |
| 1 | Sequence number | 16 | Counts the packets of the stream, detects lost packets |
| 2 … | Payload | ≤ 512 words | Frame bytes, in whole 64-bit words |
| last | End word + CRC | 32 + 32 | `0x50303245` ("P02E") and CRC-32 over all words before (on top of the Aurora CRC) |

For the PL a frame is a block of bytes. The pixel format, resolution and stride are in a 64-byte
frame information block that Node A software puts in front of the pixels, so Node B needs no
separate control channel. The depacketiser adds a two-word trailer with the frame status to every
frame it writes to memory.

Blocks, packet format and rules: [PACKET_LAYER.md](PACKET_LAYER.md).

## Documents

| Document | Content |
|----------|---------|
| [AURORA_LINK.md](AURORA_LINK.md) | Hardware 0.1: the link alone (Aurora, GTH, Si5338, control and status registers), first boots, board tests |
| [PACKET_LAYER.md](PACKET_LAYER.md) | The VHDL blocks: packetiser, multiplexer, depacketiser; packet format, frame trailer, design rules |
| [VIDEO_TRANSPORT.md](VIDEO_TRANSPORT.md) | Hardware 0.2: the block design with the frame DMAs and the register block, address map, software interface, build results, board tests |

## Folders

Each node has its own folder with `scripts/` (settings and the build), `hdl/` (top level),
`constraints/` (GT pins), the board base in `platform/` (part, PS configuration, pin constraints)
and, after a build, `work/` (the Vivado project) and `export/` (the XSA). `common/` holds what both
nodes share. The version register reads the node ("P02A" / "P02B") and the hardware release, so
software can check that the bitstream fits.
