# Node A: PetaLinux 2024.1 Transmitter Image (XU8-ST1)

| Target | Value |
|--------|-------|
| Module | **ME-XU8-4CG-1I-D11E** (XCZU4CG, dual-core Cortex-A53, no GPU) |
| Base board | **ME-ST1** |
| Tool | PetaLinux 2024.1 |
| Input | `../../VIVADO_2024.1/nodeA_tx_XU8-4CG/export/p02_nodeA_xu8_st1.xsa` |
| Project | `p02-nodea-xu8-st1` (also the host name), machine `refdes-xu8-st1` |

A small image without a GPU or display stack: the two A53 cores handle two GigE Vision streams.
Build, SD card and first start: [../README.md](../README.md).

## What is in the image

| Part | Content |
|------|---------|
| Board settings | From the Enclustra machine `refdes-xu8-st1` (see "Machine settings" in [../README.md](../README.md)) |
| Ethernet | **Two interfaces**: GEM0 and GEM3 with KSZ9031 PHYs at MDIO addresses 3 / 7 on the shared MDIO bus. Each camera has its own port and its own subnet (192.168.10.2 on eth0, 192.168.11.2 on eth1), so no policy routing is needed; MTU 9000; larger socket receive buffers (`p02-network`) |
| Memory for the frames | CMA of 256 MB (`cma=256M` in `p02-bootargs.dtsi`) and the DMA-heap allocator (`/dev/dma_heap/reserved`): 2 cameras × 6 buffers of 2 MB use about 24 MB of it |
| PL blocks | No kernel driver: the DMA and GPIO nodes are disabled in the device tree (`p02-link.dtsi`) and the programs use them from user space |
| Aravis 0.8.31 | Library and tools (`arv-tool-0.8`, `arv-camera-test-0.8`); set-up of the two cameras: [CAMERAS.md](CAMERAS.md) |
| `p02-tx` | Both cameras to the fibre, started at boot (`p02-tx.service`, restart on failure): [p02-tx README](../../layers/meta-p02/recipes-apps/p02-tx/README.md) |
| `p02-link`, `p02-si5338` | Link bring-up and test tool; Si5338 set-up (SFP+ reference clock) |

## What `p02-tx` does

- One Aravis stream and one thread per camera; stream 0 and the eth0 interrupt on CPU 0, stream 1
  and eth1 on CPU 1.
- Aravis writes each frame into a buffer of DMA-able memory, behind the 64-byte frame information
  block (size, pixel format, frame number, time stamp: `p02_format.h`). The program gives the
  address of the complete buffer to the frame-read DMA of that camera and takes the buffer back
  when the DMA is done. No copy.
- Statistics per stream: frames, dropped frames, resent and missing camera packets.
- A camera that sends no frame for 3 s is closed and opened again, without stopping the other one.
- Every link change is written to the journal with its time and the number of packets that the
  multiplexer threw away: [LINK_RESILIENCE.md](../../LINK_RESILIENCE.md).
