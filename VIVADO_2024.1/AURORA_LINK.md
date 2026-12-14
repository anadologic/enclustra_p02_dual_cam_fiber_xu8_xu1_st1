# Aurora 64B/66B link bring-up (hardware 0.1)

Training log of the first hardware release: the same block design on both nodes, with the AMD
Aurora 64B/66B core on the SFP+ cage of the ME-ST1, an AXI DMA as test data source / sink, and
control / status registers for Linux. The camera path (frame read, packetiser, display) is built on
top of this: [PACKET_LAYER.md](PACKET_LAYER.md), [VIDEO_TRANSPORT.md](VIDEO_TRANSPORT.md).

## 1. Architecture

```
            pl_clk0 100 MHz (registers, Aurora init_clk)          user_clk 161.13 MHz (Aurora)
PS  M_AXI_HPM0_FPD ─► SmartConnect ─► version_reg / link_ctrl / link_status / AXI DMA (S_AXI_LITE)

            pl_clk2 200 MHz (data)
PS  S_AXI_HP0_FPD ◄─ SmartConnect ◄─ AXI DMA MM2S ─► fifo_tx ═══════► Aurora TX ─► GTH ─► SFP+ TX
                                    AXI DMA S2MM ◄─ fifo_rx ◄═══════ Aurora RX ◄─ GTH ◄─ SFP+ RX
                                                  (independent clocks)
link_ctrl  ─► pma_init, reset_pb, loopback[2:0], power_down
link_status ◄─ channel_up, lane_up, gt_pll_lock, hard_err, soft_err, mmcm_not_locked,
               gt_powergood, link_reset_out, sys_reset_out, gt_reset_out
GT reference clock: Si5338 of the ME-ST1 -> MGTREFCLK0 of the SFP quad (156.25 MHz once programmed)
```

Every AXI-Lite slave is in the `pl_clk0` domain. Without the Si5338 clock the GT has no reference,
so there is no `user_clk`; register access must not depend on it (Linux would hang on a bus access
to a block without clock).

## 2. What was used

| Component | Version | Configuration | Licence |
|-----------|---------|---------------|---------|
| Aurora 64B/66B (`xilinx.com:ip:aurora_64b66b`) | 12.0 (Vivado 2024.1) | 1 lane, 10.3125 Gb/s, reference clock 156.25 MHz (`MGTREFCLK0` of the SFP quad), framing, duplex, no flow control, CRC on, native DRP (unused), shared logic in the core (`SupportLevel 1`), init_clk 100 MHz single-ended | AMD IP, no licence fee |
| AXI DMA (`axi_dma`) | 7.1 | simple mode (no scatter-gather), 26-bit length (64 MB per transfer), AXI-MM 128 bit, streams 64 bit, bursts 64, 40-bit addresses; asynchronous clock mode set by the block design (register clock 100 MHz, data clock 200 MHz) | AMD IP |
| AXI4-Stream Data FIFO (`axis_data_fifo`) | 2.0 | independent clocks, 8 bytes + TKEEP + TLAST; `fifo_tx` 1024 deep, `fifo_rx` 4096 deep (the Aurora RX interface has no TREADY) | AMD IP |
| AXI GPIO (`axi_gpio`) | 2.0 | `link_ctrl` 6 outputs (default 0x03 = GT and Aurora in reset), `link_status` 10 inputs, `version_reg` 2x32 inputs | AMD IP |
| SmartConnect, Processor System Reset, Concat, Slice, Constant, Utility Vector Logic | Vivado 2024.1 | control / data interconnects, resets, wiring | AMD IP |
| Zynq UltraScale+ PS (`zynq_ultra_ps_e`) | 3.5 | board base configuration (`<node>/platform/bd/ps_config.tcl`) + `pl_clk2` 200 MHz + `S_AXI_HP0_FPD` 128 bit + `pl_ps_irq0` | |

Documentation: Aurora 64B/66B LogiCORE IP product guide PG074; AXI DMA PG021; AXI4-Stream
Infrastructure IP suite PG085; AXI GPIO PG144; UltraScale+ GTH transceivers UG576 (loopback modes).

## 3. Node-specific settings

| | Node A (`nodeA_tx_XU8-4CG`) | Node B (`nodeB_rx_XU1-6EG`) |
|-|-----------------------------|-----------------------------|
| Part | `xczu4cg-fbvb900-1-i` | `xczu6eg-ffvc900-1-i` |
| Aurora `C_START_QUAD` / `C_START_LANE` | `Quad_X0Y1` / `X0Y7` (GTH quad 224, channel 3) | `Quad_X1Y1` / `X1Y7` (GTH quad 228, channel 3) |
| `C_REFCLK_SOURCE` | `MGTREFCLK0_of_Quad_X0Y1` | `MGTREFCLK0_of_Quad_X1Y1` |
| Reference clock pins | L8 / L7 (Si5338 CLK3) | R8 / R7 (Si5338 CLK2) |
| SFP+ pins TX P/N, RX P/N | K6 / K5, J4 / J3 | K6 / K5, L4 / L3 |
| `version_reg` magic | `0x50303241` "P02A" | `0x50303242` "P02B" |

The settings are in `<node>/scripts/settings.tcl`; the block design is shared
(`common/bd/link_bd.tcl`), so both nodes stay identical apart from these values.

## 4. Address map and interrupts

| Address | Size | Block |
|---------|------|-------|
| 0xA000_0000 | 64 KB | `version_reg` (ch1 magic, ch2 version 0.1.0) |
| 0xA001_0000 | 64 KB | `link_ctrl` ([0] pma_init, [1] reset_pb, [4:2] loopback, [5] power_down) |
| 0xA002_0000 | 64 KB | `link_status` (bits in section 1, in that order) |
| 0xA003_0000 | 64 KB | `axi_dma` |

`pl_ps_irq0[0]` = DMA MM2S, `[1]` = DMA S2MM (not used by `p02-link`, which polls).

## 5. Steps

1. Aurora parameters checked in Vivado batch mode (`create_ip` in memory, `list_property`) for both
   parts: the GT site names (`Quad_X0Y1`/`X0Y7`, `Quad_X1Y1`/`X1Y7`) come from the module pinout,
   the package files and a Vivado site query. `drp_mode Disabled` is not a valid value in 12.0
   (`AXI4_LITE` or `Native`): `Native`, left unconnected.
2. Block design script `common/bd/link_bd.tcl`, project scripts `common/scripts/`, node wrappers in
   `<node>/scripts/`.
3. `create_project.tcl`: block design validated without errors. The AXI DMA parameter
   `c_prmry_is_aclk_async` is read-only (the block design derives it from the clocks: 1).
4. First synthesis failed: the wrapper ports of the 1-lane GT interface are
   `std_logic_vector(0 to 0)`; the top level maps them element-wise (`SFP_TX_txp(0) => SFP_TX_P`).
5. `build.tcl`: implementation, timing check, XSA export.

```bash
cd VIVADO_2024.1/nodeA_tx_XU8-4CG   # or nodeB_rx_XU1-6EG
scripts/build_all.sh        # create_project.tcl + build.tcl -> export/<project>.xsa
```

## 6. Results

| | Node A | Node B |
|-|--------|--------|
| Worst setup / hold slack | +1.558 ns / +0.010 ns | +1.838 ns / +0.004 ns |
| Critical warnings | none | none |
| Unsafe clock crossings (`report_clock_interaction`) | none | none |
| CLB LUTs / registers | 7023 (8.0 %) / 12487 (7.1 %) | 7023 (3.3 %) / 12487 (2.9 %) |
| Block RAM tiles | 21 (16.4 %) | 21 (2.9 %) |
| GTHE4_CHANNEL | 1 (X0Y7) | 1 (X1Y7) |
| XSA | `nodeA_tx_XU8-4CG/export/p02_nodeA_xu8_st1.xsa` | `nodeB_rx_XU1-6EG/export/p02_nodeB_xu1_st1.xsa` |
| `PL2_REF_CTRL` actual frequency | 200.000000 MHz | 200.000000 MHz |

## 7. Linux side (layers/meta-p02)

| Recipe | What |
|--------|------|
| `p02-si5338` | programs the Si5338 at every start (`p02-si5338.service`): GT reference clock 156.25 MHz. See `recipes-bsp/p02-si5338/files/SI5338.md`. |
| `p02-link` | `p02-link status / reset / loopback / loop / send / recv`: reset sequence, GT loopback, test frames through the AXI DMA (`/dev/mem`, CMA dma-buf heap). `p02-link-init.service` resets the link after the Si5338 set-up. |
| `device-tree.bbappend` | `p02-link.dtsi` keeps the Linux DMA / GPIO drivers off `axi_dma`, `link_ctrl`, `link_status`; `p02-bootargs.dtsi`: `cma=256M`, root on the SD card |
| `p02-network` | eth0 / eth1 network files per node (two camera ports on Node A) and socket buffer sizes |

### First boot of Node B

The first image stopped at `mmc1: error -110 whilst initialising SD card` / `Waiting for root
device /dev/mmcblk1p2...`. U-Boot had loaded the kernel from the same card, so the card itself was
fine. The decompiled `system.dtb` showed the cause: the SD controller node (`mmc@ff170000`) had no
`no-1-8-v` and no `wp-inverted`. The ST1 has a level shifter on SD1 and cannot switch to 1.8 V, so the
card did not answer after the UHS voltage switch. The Enclustra ST1 and module device-tree files were
missing because `CONFIG_YOCTO_INCLUDE_MACHINE_NAME` was empty. Without it,
PetaLinux writes its own `refdes-xu1-st1.conf`, which hides the Enclustra machine file and its
`xu1-module` / `st1-generic` overrides. The module file also carries the Ethernet PHY delays and the
PS-GTR reference clocks (DisplayPort), so both nodes were rebuilt with the include name set. See
`PETALINUX_2024.1/README.md`, "Machine settings".

The second image booted from the SD card and `p02-si5338.service` finished, but the board froze
when `p02-link-init.service` started. To get the board up again, the service link was removed from
the SD card (`/etc/systemd/system/multi-user.target.wants/p02-link-init.service`). Over SSH:

| Check (no root needed) | Result |
|------------------------|--------|
| `/sys/class/fpga_manager/fpga0/state` | `operating` (bitstream loaded by the FSBL) |
| `/sys/bus/platform/devices/a0000000.gpio/driver` | `gpio-xilinx` (`version_reg` was left enabled in the device tree) |
| `.../a0000000.gpio/power/runtime_status` | `suspended`, 9 ms after the probe |
| `clocks` of that node (`/sys/firmware/devicetree`) | `<&zynqmp_clk 71>` = `PL0_REF` (pl_clk0) |

Cause: `gpio-xilinx` (kernel 6.6, `drivers/gpio/gpio-xilinx.c`) calls `pm_runtime_put()` at the
end of its probe; the runtime-suspend callback calls `clk_disable()` on the node's clock. The other
PL nodes were disabled, so nothing else held `pl0_ref`, and the PS stopped pl_clk0. That clock
drives the whole AXI-Lite control fabric (SmartConnect, GPIOs, DMA registers) and the Aurora
`init_clk`. The first `/dev/mem` read by `p02-link` (`version_reg` at 0xA000_0000) never got a
response and the CPU hung.

Confirmed on the board with `devmem` (PS registers only): `PL0_REF_CTRL` (0xFF5E_00C0) read
`0x00010F00`. The dividers are the FSBL values (IOPLL 1500 MHz / 15 / 1 = 100 MHz), but bit 24
`CLKACT` is 0: the clock is stopped. The FSBL (`psu_init_gpl.c`) writes `CLKACT = 1` for PL0 and PL2 on both
nodes, so Linux stopped it. Writing `on` to `.../a0000000.gpio/power/control` (runtime resume)
failed with `I/O error`, and the clock stayed off.

Fix:
- `p02-link.dtsi` disables `version_reg` as well. With no PL driver, `clk_ignore_unused` keeps the
  PL clocks as the FSBL set them up.
- `p02-link.dtsi` adds `fclk0` / `fclk2` nodes (`compatible = "xlnx,fclk"`, clocks 71 = PL0_REF and
  73 = PL2_REF). The AMD `xilinx_fclk` driver (`drivers/staging/fclk`, `CONFIG_XILINX_FCLK=y` in
  the PetaLinux kernel) enables the clock at probe and keeps it on, so a driver added later cannot
  stop it.
- `p02-link` reads `PL0_REF_CTRL` / `PL2_REF_CTRL` (CRL_APB 0xFF5E_00C0 / 0xFF5E_00C8, bit 24
  `CLKACT`) and the FPGA manager state before the first PL access, and stops with an error message
  instead of hanging.

Lesson: in a design where Linux reaches the PL through `/dev/mem`, a Linux driver bound to any PL
node can gate a PL clock that other blocks share.

## 8. Board tests

### Node B (XU1-ST1)

Image with the fixes above. `p02-si5338.service` and `p02-link-init.service` ran at boot
(`status=0/SUCCESS`); `fclk0` / `fclk2` are bound to `xilinx_fclk`.

| Check | Result |
|-------|--------|
| `PL0_REF_CTRL` / `PL2_REF_CTRL` | `0x01010F00` / `0x01010402`: `CLKACT = 1`, both PL clocks on |
| `p02-si5338 status` | input clock present, PLL locked, CLK2 and CLK3 = 156.250000 MHz LVDS, VCO 2500 MHz, all 234 registers equal to the plan |
| `p02-link status` | `0x047`: `gt_pll_lock`, `gt_powergood`, `lane_up`, `channel_up` = 1, no `hard_err` / `soft_err` |
| `p02-link loopback near-pma` | channel up after 10 ms |
| `p02-link loop -n 1000` (near-end PMA loopback) | 1000 frames x 1 MiB, 1000 good, 0 wrong words, 2450.6 ms, **3.42 Gbit/s** |
| `p02-link loopback none` | channel up after 10 ms through the SFP+ |
| `p02-link loop -s 65536 -n 100` (no loopback) | frame 0: S2MM timeout |

With the loopback off, the channel comes up through the SFP+, but the frames do not come back to
Node B. With a fibre looped from TX to RX on the same board, the data would come back as in the
PMA loopback. So the partner at the far end of the fibre is another Aurora core: Node A, which was
running but not reachable on the network at the time of the test. The 3.42 Gbit/s is the rate of
the test tool, one frame at a time with polling and cache maintenance, not the link limit. Two
cameras need under 1 Gbit/s.

### Node A (XU8-ST1) and both boards over the fibre

Set-up: the PC is on PoE switch 2 with Node A eth1 (SSH to Node A). Node B was reached through
its USB-UART console, with a small script that writes one command and reads the output up to an
end marker (`PETALINUX_2024.1/board-update/sercmd.py`).

| Check (Node A) | Result |
|----------------|--------|
| `fclk0` / `fclk2` | bound to `xilinx_fclk`; `PL0_REF_CTRL` / `PL2_REF_CTRL` = `0x01010F00` / `0x01010402` |
| `p02-si5338 status` | input clock present, PLL locked, CLK2 and CLK3 = 156.250000 MHz LVDS, 234 registers equal to the plan |
| `p02-link-init.service` | `status=2`: link not up within 3 s at boot (Node B not ready yet), not a failure; the Aurora core brought the channel up by itself when Node B came up |
| `p02-link status` | `0x047`: `channel_up`, `lane_up`, `gt_pll_lock`, `gt_powergood` = 1, no errors |

| Transfer (1000 frames x 1 MiB, `send -g 20000`) | Result |
|-------------------------------------------------|--------|
| Node A `send` → Node B `recv` | **1000 good, 0 bad, 0 missing** |
| Node B `send` → Node A `recv` | **1000 good, 0 bad, 0 missing** |

Rate: 0.39 Gbit/s, set by the 20 ms gap between frames (1 MiB takes about 0.85 ms at 10 Gbit/s);
this is a margin for the software receiver, which checks each frame before it re-arms the DMA.

**First try failed, and why.** Earlier, while Node B was not reachable on the network, Node A had
sent 1000 frames that nobody received. The first `recv` on Node B then stopped at frame 0 with
`S2MM_DMASR = 0x00005011` (`DMAIntErr`: packet longer than the programmed length). The Aurora RX
interface has no flow control: a frame that arrives while the S2MM channel is not armed is cut, and
its rest waits in `fifo_rx`. The next armed transfer gets that rest plus the next frame, more than
1 MiB. `recv` only reset the DMA, not `fifo_rx`. A `p02-link reset` before `recv` (reset_pb resets
`fifo_rx` through `sys_reset_out`) cleared it, and the run above followed. The tool is now changed:
`recv` and `loop` start with `rx_flush()` (reset_pb pulse, wait for channel up, DMA reset), and `recv`
counts a DMA error, resets the DMA and goes on instead of stopping. This version is in the
images of hardware 0.2 and was used for its board tests ([VIDEO_TRANSPORT.md](VIDEO_TRANSPORT.md), section 8).

Two more points from this test:

- A program started with `nohup ... &` in an SSH command did not survive the end of the session
  (empty log, no process). Keep the SSH session open for the time of the run instead.
- The real camera path must not depend on the receiver being ready: the depacketiser in the PL
  ([PACKET_LAYER.md](PACKET_LAYER.md)) has to find the frame start in the stream (header sync), and drop and count a cut
  frame.

### Test sequence

1. `p02-si5338 status` before and after `program`: input clock present, PLL locked.
2. `p02-link status`: `gt_pll_lock = 1` once the Si5338 runs.
3. One board: `p02-link loopback near-pma`, then `p02-link loop -n 1000` (data compared).
4. One board, fibre looped from SFP TX to RX: `p02-link loopback none`, `p02-link loop`.
5. Both boards over the fibre: Node B `p02-link recv -n 1000`, Node A `p02-link send -n 1000`, and
   the other direction.
