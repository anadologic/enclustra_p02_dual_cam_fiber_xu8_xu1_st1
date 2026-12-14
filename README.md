# Dual GigE Vision Camera Transport over Fibre on Enclustra ME-XU8-4CG and ME-XU1-6EG

Two industrial GigE Vision cameras, two Zynq UltraScale+ boards and one optical fibre pair between
them. **Node A** takes the frames of both cameras and sends them, uncompressed, over an SFP+ link
with the AMD Aurora 64B/66B core. **Node B** checks every packet, writes the frames into memory and
draws both cameras with its Mali GPU on a DisplayPort monitor: side by side or picture-in-picture,
changed while the video runs.

The hardware (Vivado 2024.1) and the Linux images of both nodes are built from this repository with
the commands below. The Linux images can be built with **PetaLinux 2024.1** or with **plain Yocto**
(AMD rel-v2024.1); both use the same layers from `layers/`. The applications and their systemd
services are part of the images: with both boards powered, the fibre connected and a monitor on
Node B, the two camera pictures appear without a command. File, block and application names use the
prefix `p02`.

---

## Hardware

| Item | Node A (transmitter) | Node B (receiver) |
|------|----------------------|-------------------|
| Module | **Enclustra Mercury+ ME-XU8-4CG-1I-D11E** | **Enclustra Mercury+ ME-XU1-6EG-1I-D12E** |
| Device | XCZU4CG (dual-core Cortex-A53, no GPU) | XCZU6EG (quad-core Cortex-A53, Mali-400 MP2) |
| Base board | **Enclustra Mercury+ ST1** | **Enclustra Mercury+ ST1** |
| Cameras | 2 x **Omron Sentech STC-MBS202POE** (GigE Vision, PoE, mono, 1624 × 1240), each on its own Gigabit Ethernet port of the ST1 through a PoE switch or injector (the ST1 ports are not PoE sources) | - |
| Optics | 10G SFP+ module in the SFP+ cage of the ST1 | 10G SFP+ module in the SFP+ cage of the ST1 |
| Link | one duplex optical patch cable between the two modules | ← |
| Display | - (serial console only) | monitor on the **mini DisplayPort** of the ST1 |
| Folders | `*/nodeA_tx_XU8-4CG/` | `*/nodeB_rx_XU1-6EG/` |

### Network

| Node | Port | Addresses | Connected |
|------|------|-----------|-----------|
| A | eth0 | 192.168.10.1/24 (+ IPv4 link-local, to configure a new camera) | camera 1 = 192.168.10.2 |
| A | eth1 | 192.168.2.11/24 + 192.168.11.1/24 | camera 2 = 192.168.11.2; a PC for SSH, e.g. 192.168.2.100 |
| B | eth1 | 192.168.2.10/24 | a PC for SSH (optional) |
| B | eth0 | IPv4 link-local only | not used |

Each camera gets its persistent IP address once
([CAMERAS.md](PETALINUX_2024.1/nodeA_tx_XU8-4CG/CAMERAS.md)). One camera per port, because one
camera already fills almost half of a Gigabit link (1624 × 1240 Mono8 at 30 fps = 483 Mbit/s).

## Tools

| Tool | Version |
|------|---------|
| AMD Vivado | 2024.1 |
| AMD PetaLinux | 2024.1 |
| Yocto (alternative to PetaLinux) | AMD rel-v2024.1 (langdale) |
| Host | Ubuntu 22.04 |

---

## Design

```
NODE A: ME-XU8-4CG + ST1                                    NODE B: ME-XU1-6EG + ST1
────────────────────────                                    ────────────────────────────────────
Camera 1 ─1 GbE─► GEM0 ─► Aravis stream 1 ─┐                SFP+ ─► GTH ─► Aurora 64B/66B RX
Camera 2 ─1 GbE─► GEM3 ─► Aravis stream 2 ─┤                                    │
                                           ▼                        depacketiser + demultiplexer
                       frames in CMA memory (no copy)             (sync word, CRC, sequence, frame ID)
                                           │                          │                    │
        PL: 2 x frame-read DMA ─► packetiser ─► multiplexer     ring of buffers      ring of buffers
                  (camera number, frame ID, sequence, CRC)        (camera 1)           (camera 2)
                                           │                          └─────────┬──────────┘
                           Aurora 64B/66B TX ─► GTH ─► SFP+      Mali-400: the buffers are the textures
                                           │                                    │
                                           └════ fibre pair ════►   mini DisplayPort: side by side / PiP
```

| Decision | Reason |
|----------|--------|
| **The processor touches a frame once.** Aravis writes the camera frame into DMA-able memory; from there the PL reads it. On Node B the PL writes into the buffers that the GPU uses as textures. | Two cameras are about 120 MB of pixels every second. Inside a board a frame is never copied. |
| **Aurora 64B/66B v12.0**, one lane, 10.3125 Gb/s, framing, full duplex | AMD IP for a point-to-point transceiver link, in the Vivado 2024.1 IP catalogue without an extra licence. Two cameras need about 1 Gb/s: no compression is needed. |
| **Own packet layer** on top of Aurora (packetiser, multiplexer, depacketiser, register block, in VHDL) | Aurora is a pipe: it does not know cameras or frames and has no flow control here. Every packet has a sync word, the camera number, a frame number, a sequence number and a CRC; a frame is shown only when it arrived complete and correct. |
| **The transmitter does not wait** when the link is down: the multiplexer throws packets away | The cameras and the software keep running, and the first complete frame after the link is back goes through, without a restart or a command. |
| **One block design for both nodes**, built for each device | Both directions are in every bitstream, so the whole video path can be tested on one board with the transceiver loopback. |
| **SFP+ reference clock 156.25 MHz from the Si5338 of the ST1**, programmed by Linux at every start | The Si5338 has no clock at power-up; it has to be configured over I2C. |
| **One display output: mini DisplayPort of Node B** (PS DisplayPort) | The PS DisplayPort uses the PS-GTR transceivers and shares nothing with the SFP+. |
| Cameras through **Aravis 0.8.31**, Mono8, one stream per camera | Open-source GigE Vision library; its recipe is in `meta-p02`. |

Documents, in the order of the design:

| Topic | Document |
|-------|----------|
| The link: Aurora, transceiver, Si5338, first boot problems | [VIVADO_2024.1/AURORA_LINK.md](VIVADO_2024.1/AURORA_LINK.md), [SI5338.md](layers/meta-p02/recipes-bsp/p02-si5338/files/SI5338.md) |
| Two cameras on Node A | [PETALINUX_2024.1/nodeA_tx_XU8-4CG/CAMERAS.md](PETALINUX_2024.1/nodeA_tx_XU8-4CG/CAMERAS.md) |
| Packet format and the VHDL blocks | [VIVADO_2024.1/PACKET_LAYER.md](VIVADO_2024.1/PACKET_LAYER.md) |
| Block design, address map, registers, board tests | [VIVADO_2024.1/VIDEO_TRANSPORT.md](VIVADO_2024.1/VIDEO_TRANSPORT.md) |
| Transmit application `p02-tx` | [layers/meta-p02/recipes-apps/p02-tx/README.md](layers/meta-p02/recipes-apps/p02-tx/README.md) |
| Display application `p02-rx` | [layers/meta-p02/recipes-apps/p02-rx/README.md](layers/meta-p02/recipes-apps/p02-rx/README.md) |
| Link loss, recovery, latency, long run | [LINK_RESILIENCE.md](LINK_RESILIENCE.md) |

## Repository

```
VIVADO_2024.1/
  common/                       the same for both nodes: block design (bd/), VHDL blocks (hdl/),
                                constraints, project and build scripts
  nodeA_tx_XU8-4CG/             Node A: settings, top level, pins, build scripts
  nodeB_rx_XU1-6EG/             Node B: the same
    platform/                   board base of the node: part, PS configuration, pin constraints
                                (values from the Enclustra reference designs)
    export/                     written by the hardware build, not in the repository:
                                <project>.xsa = hardware description with bitstream
  README.md                     link configuration, board facts, packet format
layers/
  meta-p02/                     product layer: p02-tx, p02-rx, p02-link, Si5338 set-up, network,
                                device-tree additions, Aravis recipe
  meta-enclustra-amd/           Enclustra module / base board / reference-design layers (ported to 2024.1)
PETALINUX_2024.1/
  nodeA_tx_XU8-4CG/             PetaLinux project of Node A (project-spec/ and .petalinux/metadata)
  nodeB_rx_XU1-6EG/             PetaLinux project of Node B
  board-update/                 scripts that update a running board without writing its SD card again
  README.md                     image build, SD card, services, first start
YOCTO_2024.1/
  meta-p02-yocto/               Yocto-only settings (machines of both nodes, users, network, image content)
  README.md                     Yocto build step by step
LINK_RESILIENCE.md              what happens at a link loss, measured times
LICENSE                         MIT licence of the project files (see Licence below)
```

---

## Build

The order is fixed: **hardware first, then Linux**, for each node. The hardware build writes the
XSA (the hardware description with the bitstream); it is not part of the repository, and the
Linux builds start from it.

### 1. Hardware (always first: it writes the XSA)

```bash
cd VIVADO_2024.1/nodeA_tx_XU8-4CG                  # then the same in nodeB_rx_XU1-6EG
XILINX_ROOT=/tools/Xilinx scripts/build_all.sh     # folder that contains Vivado/2024.1
```

Creates the Vivado project in `work/`, builds it and writes `export/p02_nodeA_xu8_st1.xsa`
(Node B: `export/p02_nodeB_xu1_st1.xsa`), with bitstream. The build stops with an error if timing
is not met. Details: [VIVADO_2024.1/README.md](VIVADO_2024.1/README.md).

> **Vivado licence:** the XCZU4CG of Node A is one of the devices of the free Vivado ML Standard
> Edition; the XCZU6EG of Node B is not and needs a Vivado ML Enterprise licence (AMD also offers
> an evaluation licence). The Aurora 64B/66B and AXI DMA cores need no extra licence.

### 2a. Linux images with PetaLinux

```bash
source <petalinux-2024.1-install>/settings.sh
cd PETALINUX_2024.1/nodeA_tx_XU8-4CG/p02-nodea-xu8-st1
# import the XSA of step 1 (before the first build, and again after every new hardware build):
petalinux-config --get-hw-description=../../../VIVADO_2024.1/nodeA_tx_XU8-4CG/export/p02_nodeA_xu8_st1.xsa --silentconfig
petalinux-build
petalinux-package --boot --u-boot --fpga --force       # BOOT.BIN with the PL bitstream
```

Node B the same in `PETALINUX_2024.1/nodeB_rx_XU1-6EG/p02-nodeb-xu1-st1` with
`../../../VIVADO_2024.1/nodeB_rx_XU1-6EG/export/p02_nodeB_xu1_st1.xsa`. Output in `images/linux/`.
`--fpga` is required: the applications use the PL from the first second.

### 2b. Linux images with Yocto (alternative)

The same two images with the AMD Yocto layers (`repo` manifest `rel-v2024.1`), the layers in `layers/`
and `YOCTO_2024.1/meta-p02-yocto`. One build directory, one machine per node
(`p02-nodea-xu8-st1-xczu4cg`, `p02-nodeb-xu1-st1-xczu6eg`). All commands:
[YOCTO_2024.1/README.md](YOCTO_2024.1/README.md). Important points:

- **The XSA files of step 1 must exist:** the machine configurations read them (`HDF_PATH`).
- **Yocto buildtools are required** on Ubuntu 22.04 (the host `tar` breaks the langdale packaging step).
- **Host-specific setting:** `XILINX_SDK_TOOLCHAIN` in `YOCTO_2024.1/build/conf/local.conf` is the path
  of the Vitis 2024.1 installation (XSCT generates the device tree, FSBL and PMU firmware from the XSA).
- The Yocto images were built and compared with the PetaLinux images (identical device tree and
  bitstream, the same packages); they were not booted on the boards. The PetaLinux images are the
  ones tested there.

### 3. SD cards and first boot (summary)

| Partition | Format | PetaLinux (`images/linux/`) | Yocto (`tmp/deploy/images/<machine>/`) |
|-----------|--------|-----------------------------|------------------------------------------|
| 1 | FAT32, ≥ 256 MB | `BOOT.BIN`, `boot.scr`, `image.ub` | `boot.bin` (copied as `BOOT.BIN`), `boot.scr`, `Image`, `system.dtb` |
| 2 | ext4 | `rootfs.ext4` written with `dd` | `petalinux-image-minimal-<machine>.ext4` written with `dd` |

Log in on the serial console (115200 baud) as `petalinux`; the password is set at the first login
(root login is locked, use `sudo`). Commands, the services and the checks of the first start:
[PETALINUX_2024.1/README.md](PETALINUX_2024.1/README.md).

## Run

Both images start their part by themselves. On Node B the picture is changed through a control
FIFO, one command per line:

```bash
echo "layout pip"         > /tmp/p02.ctl    # picture-in-picture
echo "pip 0.05 0.55 0.40" > /tmp/p02.ctl    # small picture: left edge, top edge, width (parts of the screen)
echo "swap"               > /tmp/p02.ctl    # change the places of the two cameras
echo "layout sbs"         > /tmp/p02.ctl    # side by side

journalctl -u p02-rx -n 5                   # Node B: one status line every 10 s (p02-tx on Node A)
sudo p02-link status                        # link state and the counters of the packet layer
```

All commands and options: [p02-rx README](layers/meta-p02/recipes-apps/p02-rx/README.md),
[p02-tx README](layers/meta-p02/recipes-apps/p02-tx/README.md).

---

## Results (hardware release 0.2.0)

| Item | Result |
|------|--------|
| Cameras | 2 x 1624 × 1240 Mono8 at 30 fps, uncompressed, 483 Mbit/s each |
| Link | 10.3125 Gb/s; the two cameras use less than 10 % of it |
| Long run | 3 h 47 min, about 408 000 frames per camera: no frame lost, no link loss |
| Camera to screen | about 130 ms (light into the camera to light out of the monitor) |
| Link loss | detected and reported on both nodes; the pictures are back by themselves 3 to 36 ms after the link is up (eight losses: seven made by software, one fibre pull by hand) |
| Display | 1920 × 1080; 60 frames/s side by side, about 48 frames/s in picture-in-picture (the cameras stay at 30 fps in both) |
| Timing | met on both nodes at a 200 MHz data clock (worst setup slack +0.674 ns on Node A, +1.019 ns on Node B) |
| Utilisation, Node A (XCZU4CG) | 17 202 LUTs (19.6 %), 28 135 registers (16.0 %), 35.5 block RAM tiles (27.7 %) |
| Utilisation, Node B (XCZU6EG) | 17 217 LUTs (8.0 %), 27 988 registers (6.5 %), 52.5 block RAM tiles (7.4 %) |

How each number was measured: [VIDEO_TRANSPORT.md](VIVADO_2024.1/VIDEO_TRANSPORT.md) (build and
board tests), [LINK_RESILIENCE.md](LINK_RESILIENCE.md) (link loss, latency, long run).

Not done: no test with a fibre pulled for a minute or with only one fibre of the pair pulled, no
supervisor that resets the link when a loss does not end by itself (no test needed it), and the
watchdog is not used.

## Licence

The files written for this project are released under the **MIT licence** ([LICENSE](LICENSE)):
the Vivado scripts, the block design and the VHDL blocks, the applications `p02-tx`, `p02-rx` and
`p02-link`, the Si5338 tool, the layers `meta-p02` and `meta-p02-yocto`, the PetaLinux project
configuration, the board-update scripts and the documentation. Everyone may use, copy, change and redistribute them,
also in commercial products, as long as the copyright notice and the licence text are kept. Our
source files carry the line `SPDX-License-Identifier: MIT`.

They are provided **"as is", without warranty of any kind**. ANADOLOGIC is not liable for any claim
or damage that results from their use; whoever uses them does so at their own risk.

The components listed below are not covered by this licence: they keep their own.

## Third-party components

| Component | Where | Licence |
|-----------|-------|---------|
| Enclustra Yocto layers (`meta-enclustra-amd`, ported to 2024.1) | `layers/meta-enclustra-amd/` | MIT (`LICENSE` in that folder); upstream and port notes in `port-2024.1/`. The patches in it for U-Boot and the Linux kernel follow the licences of those projects (GPL-2.0) |
| PS configuration and pin constraints of the modules on the ST1 | `VIVADO_2024.1/<node>/platform/` | Values and pinout files from the Enclustra Mercury+ reference designs; Enclustra's notice (MIT style) is in the files |
| PetaLinux project template files (U-Boot `platform-top.h`, `system-user.dtsi`, U-Boot patch, layer files) | `PETALINUX_2024.1/<node>/<project>/project-spec/meta-user/` | MIT (`COPYING.MIT` in that folder), from the AMD PetaLinux 2024.1 template |
| Aravis recipe | `layers/meta-p02/recipes-multimedia/aravis/` | From meta-openembedded (`meta-multimedia`, MIT), changed for this project |
| Aravis 0.8.31 | downloaded at build time by its recipe (not in the repository) | LGPL-2.1 |
| Glyphs of the font DejaVu Sans Mono | rendered into `layers/meta-p02/recipes-apps/p02-rx/files/src/font_atlas.hpp` | Bitstream Vera / DejaVu fonts licence (`DEJAVU_FONT_LICENSE.txt` in the recipe folder) |
| AMD IP cores (Aurora 64B/66B, AXI DMA, AXI GPIO, SmartConnect, FIFOs, Zynq UltraScale+ PS) | generated by Vivado 2024.1 on the build PC (not in the repository) | AMD licence of Vivado |
| AMD PetaLinux / Yocto layers (poky, meta-xilinx, meta-xilinx-tools, meta-petalinux, meta-openembedded, ...), Linux kernel, U-Boot, `libmali-xlnx`, system libraries | downloaded by PetaLinux at build time, or with `repo` to `YOCTO_2024.1/sources/` for the Yocto build (not in the repository) | Licences of the respective projects; the Mali user-space library is under the AMD / Arm licence that PetaLinux shows for it |

AMD, Zynq, UltraScale+, Vivado, PetaLinux and Aurora are trademarks of Advanced Micro Devices, Inc.
Arm, Cortex and Mali are trademarks of Arm Limited. Enclustra and Mercury are names of Enclustra
GmbH. GigE Vision is a trademark of its owner. Other names belong to their owners.
