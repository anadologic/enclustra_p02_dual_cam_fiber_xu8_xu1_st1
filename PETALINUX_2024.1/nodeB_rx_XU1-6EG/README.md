# Node B: PetaLinux 2024.1 Receiver and Display Image (XU1-ST1)

| Target | Value |
|--------|-------|
| Module | **ME-XU1-6EG-1I-D12E** (XCZU6EG, Mali-400 MP2) |
| Base board | **ME-ST1** |
| Tool | PetaLinux 2024.1 |
| Input | `../../VIVADO_2024.1/nodeB_rx_XU1-6EG/export/p02_nodeB_xu1_st1.xsa` |
| Project | `p02-nodeb-xu1-st1` (also the host name), machine `refdes-xu1-st1` |

The image has `libmali-xlnx` (fbdev) and the PS DisplayPort output; no Aravis. One display: the
mini DisplayPort of the ME-ST1. Build, SD card and first start: [../README.md](../README.md).

## What is in the image

| Part | Content |
|------|---------|
| Board settings | From the Enclustra machine `refdes-xu1-st1` (see "Machine settings" in [../README.md](../README.md)) |
| Display | PS DisplayPort, `/dev/fb0` 1920 × 1080; Mali-400 MP2 with `libmali-xlnx` (OpenGL ES 2.0, fbdev) |
| Memory for the frames | CMA of 256 MB for the receive rings (dma-buf heap) |
| PL blocks | No kernel driver: the DMA and GPIO nodes are disabled in the device tree and the programs use them from user space, with the PL clocks kept on by `fclk` nodes (`p02-link.dtsi`; the reason is in [AURORA_LINK.md](../../VIVADO_2024.1/AURORA_LINK.md)) |
| `p02-rx` | The two streams on the monitor, started at boot (`p02-rx.service`, restart on failure): [p02-rx README](../../layers/meta-p02/recipes-apps/p02-rx/README.md) |
| `p02-link`, `p02-si5338` | Link bring-up and test tool; Si5338 set-up (I2C address 0x70 on PS I2C0, CLK2 = 156.25 MHz for the SFP+ quad) before the link service |

## What `p02-rx` does

- Sets up the two receive rings (the PL fills one buffer per frame, without software), takes the
  newest complete frame of each camera and gives it to the GPU. The buffers of the rings are the
  textures (dma-buf / EGLImage): no copy.
- Reads size and pixel format from the frame information block of each frame and makes the
  textures again when they change (tested with 1624 × 1240 only).
- Layouts, changed while the video runs through the control FIFO `/tmp/p02.ctl`: **side by side**,
  **picture-in-picture** (place and size of the small picture can be set), one camera; the two
  cameras can change places.
- A stream without a good frame for 500 ms is marked: the last frame stays, darker, with
  "NO SIGNAL".
- Link changes and the time until the picture is back are written to the journal:
  [LINK_RESILIENCE.md](../../LINK_RESILIENCE.md).
