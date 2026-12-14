# p02-rx: two camera streams from the fibre to the monitor (Node B)

Training log of the Node B application. It shows the two camera streams that
hardware 0.2 writes into memory ([VIDEO_TRANSPORT.md](../../../../VIVADO_2024.1/VIDEO_TRANSPORT.md))
on the DisplayPort monitor: side by side or picture in picture, changed while it runs.

```
fibre ─► Aurora ─► depacketiser ─┬► dma_rx0 ─► ring of 6 buffers ─┐   newest complete frame
                                 └► dma_rx1 ─► ring of 6 buffers ─┴─► of each stream ─► Mali-400 ─► mini DP
          hardware 0.2 (PL), no software in the data path         p02-rx        OpenGL ES 2.0
```

## 1. What was used

| Item | Version / value |
|------|-----------------|
| Hardware | P02 0.2.0 on ME-XU1-6EG + ME-ST1 (`dma_rx0`, `dma_rx1` in scatter-gather cyclic mode, packet layer) |
| GPU | Mali-400 MP2 of the XCZU6EG, `libmali-xlnx` r9p0, **fbdev** backend (`/usr/lib/fbdev/libMali.so.9.0`), kernel module `mali` |
| Display | PS DisplayPort, `/dev/fb0` 1920×1080, 16 bit per pixel |
| Shared code | `../p02-common/files/p02_format.h` (frame information block, trailer), `p02_hw.hpp` (`Pl`, `CmaBuffer`, `RxRing`) |
| Renderer | EGL on fbdev, dma-buf import, text; made for Mono8 pictures |

## 2. How it works

- **The PL receives without software.** Each frame-write DMA walks a ring of 6 buffers (CMA memory,
  4 MB each) and writes one frame into each: the frame, then the 16-byte trailer of the
  depacketiser. `RxRing` looks at the descriptors to see which buffers are complete.
- **Only good frames are shown.** A frame is used when its trailer says `COMPLETE` and its frame
  information block is a Mono8 picture of this stream. Frames that the depacketiser closed with an
  error are counted and not shown. Missing frames are counted from the frame numbers of the sender.
- **No copy.** Each ring buffer is given to the GPU once as a texture
  (`EGL_EXT_image_dma_buf_import`). The CPU reads only the 64-byte information block and the
  trailer of a frame; the picture goes from the DMA to the screen through the GPU.
- **Mono8 as a texture.** The buffer is imported as ABGR8888 (a format the Mali-400 driver takes
  from a dma-buf) with a quarter of the width: one texel holds four pixels. A second small texture
  tells the shader which of the four bytes belongs to the screen pixel. The texture coordinates
  are calculated in the vertex shader: the fragment shader of the Mali-400 works with 16-bit
  numbers, too few for 1624 pixels.
- **Two passes.** Pass 1 draws the picture 1:1 into an offscreen texture (full size, or half size
  with 2 × 2 pixels averaged). Pass 2 scales that texture to its place on the screen with bilinear
  filtering. `--quality auto` uses the half size for views up to about half the picture size.
- **Draw on demand.** The screen is drawn when a new frame arrived or something changed, and at
  least five times a second. With two cameras that are not synchronised this is 60 draws a second.
- **"NO SIGNAL".** A stream without a new frame for 500 ms keeps its last picture, darker, with
  the text NO SIGNAL. It comes back by itself with the next good frame.
- **Ring overrun.** When the program stops for longer than the ring holds frames (6 frames =
  200 ms), the DMA writes over buffers that were not read. `RxRing` sees that, counts an overrun
  and continues with the next new frame (section 6).
- **Link losses are measured.** A thread looks at the link once a millisecond. For every loss the
  log gets the time the link was down and, for each stream, the time from "link up" to the first
  picture, the time without a picture and the frames missing. The status line on the monitor
  shows the last one (`last loss: 4.03 s without picture`). Tests and results:
  [LINK_RESILIENCE.md](../../../../LINK_RESILIENCE.md).

## 3. Files

| File | Content |
|------|---------|
| `p02-rx.bb` | Recipe: `DEPENDS = "virtual/egl virtual/libgles2"`, `RDEPENDS` `libmali-xlnx`; installs `/usr/bin/p02-rx`, `p02-rx-run.sh` and `p02-rx.service`, **enabled** |
| `files/src/p02-rx.cpp` | Rings, frame checks, layouts, control FIFO, status |
| `files/src/renderer.cpp`, `renderer.hpp` | EGL / OpenGL ES 2.0: textures on the ring buffers, two-pass drawing, text |
| `files/src/font_atlas.hpp` | Font texture for the text (DejaVu Sans Mono), made by `scripts/gen_font_atlas.py` |
| `files/p02-rx-run.sh` | Start script: fbdev `libMali` first in the library path (links in `/run/p02/lib`), framebuffer console off |
| `files/p02-rx.service` | systemd unit, after `p02-link-init.service`: `modprobe mali`, then `p02-rx-run.sh --stats 10`; restart every 5 s on failure |

The image also needs the Mali kernel module and `libmali-xlnx` (PetaLinux root file system
configuration of Node B) and a monitor that is connected when the board starts: without a monitor
there is no `/dev/fb0`, and the service tries again every 5 s.

## 4. Use

The service starts the program at boot. The picture is changed through the control FIFO, one
command per line:

```bash
echo "layout pip"         > /tmp/p02.ctl    # picture in picture
echo "layout sbs"         > /tmp/p02.ctl    # side by side
echo "layout single"      > /tmp/p02.ctl    # one camera
echo "swap"               > /tmp/p02.ctl    # change the places of the two cameras
echo "pip 0.05 0.55 0.40" > /tmp/p02.ctl    # inset: left edge, top edge, width (parts of the screen)
```

| Command | Meaning |
|---------|---------|
| `layout sbs\|pip\|single` | Side by side, picture in picture, one camera |
| `main 0\|1`, `swap` | Camera that is the large picture (pip, single) or the left one (sbs) |
| `pip <x> <y> <w>` | Place and width of the inset, as parts of the screen (default 0.70 0.05 0.27) |
| `quality auto\|full\|half` | Size of the offscreen texture (section 2) |
| `stats on\|off` | Text on the screen: a tag in each view and the status bar at the bottom (see "Text on the screen" below) |
| `shot <file.ppm> [N]` | Save the next screen frame (every N-th pixel and line) |
| `dump <prefix>` | Test: save what the GPU made of the newest buffer of each camera, before scaling (`<prefix><cam>-full.pgm`, `-half.pgm`) |
| `latency [N]` | Test: time from the screen, through a camera that looks at the monitor, back to the screen (N flips of the screen between black and white, default 40). The result goes to the log. Measured: about 130 ms |
| `quit` | Stop the program (the service does not start it again after a clean stop) |

`/tmp/p02.ctl` is a FIFO: write to it, never read it (`cat` would take the commands away from the
program).

By hand, with the same options as start values (stop the service first):

```bash
sudo systemctl stop p02-rx
sudo p02-rx-run.sh --layout pip --main 1 --pip 0.05,0.55,0.40
journalctl -u p02-rx -n 20          # status lines of the service
```

| Option | Meaning | Default |
|--------|---------|---------|
| `--layout`, `--main`, `--pip x,y,w`, `--quality` | As the commands above | `sbs`, 0, `0.70,0.05,0.27`, `auto` |
| `--buffers` | Buffers in each receive ring (3 to 16) | 6 |
| `--ctl` | Control FIFO | `/tmp/p02.ctl` |
| `--stats` | Seconds between two status lines | 2 |
| `--frames`, `--shot` | Test: stop after N screen frames; save screen frame 60 | off |

### Text on the screen

Dark panels that let the picture through; labels in grey, values in white. The green of the
ANADOLOGIC logo (`#00D068`) is the accent and the colour for "good". The values are taken once a
second, the link state at every draw; they do not depend on `--stats` (that is only the log).

| Part | Content |
|------|---------|
| Tag in the top left corner of each view | State dot (green = frames arrive, red = no frame for 0.5 s), `CAM 1` / `CAM 2`, frame rate |
| Status bar at the bottom | `LINK` UP / DOWN with a dot (the line on top of the bar is green or red with it), `DISPLAY` frame rate, `LOST FRAMES`, `FRAME ERRORS` (stream 1 / stream 2), `CRC ERRORS`, `FORMAT ERRORS`, `LINK LOSSES`, after the first link loss `LAST LOSS` (time without a picture); on the right the node and the hardware version |
| `NO SIGNAL` | Red text on a panel in the middle of a view without a new frame; the last picture stays behind it, darker |
| Inset (pip) | Thin green border |

A counter that is not 0 is shown in amber. The drawing is in `draw_view()` and `draw_bar()` of
`p02-rx.cpp`; the colours are the constants above them.

Status line of the log:

```
p02-rx: display 60.1 fps, draw 0.6 ms | cam0 30.0 fps good 16780 closed 0 broken 0 missing 0 | cam1 30.0 fps good 16689 closed 0 broken 0 missing 0 | ring overruns 0 / 0 | link UP, removed CRC 0 format 0 full 0, link-down 0
```

| Field | Meaning |
|-------|---------|
| `display`, `draw` | Screen frames a second; mean time to draw one screen frame. It includes the wait of `eglSwapBuffers` for the next refresh of the monitor (swap interval 1), so it is between 0.5 ms and 16.7 ms |
| `good` | Complete camera frames |
| `closed` | Frames that the depacketiser closed with an error (gap, restart, link down, stall) |
| `broken` | Buffers without a valid trailer |
| `missing` | Frames missing by the frame number of the sender |
| `ring overruns` | Times the program was too late for the ring (stream 0 / stream 1) |
| `removed CRC / format / full`, `link-down` | Counters of the depacketiser in the PL: packets removed, link losses |

## 5. Results

### GPU path, Node B alone

Node B sent itself the test picture of `p02-link send -p` (Mono8 1624×1240, both streams, 30 fps)
through the GT in near-end loopback. The `dump` command saved what the GPU made of a buffer, and a
script on the PC compared it with the picture that was sent.

| Check | Result |
|-------|--------|
| Full-size pass, both streams | All 2 013 760 pixels equal to the picture that was sent |
| Half-size pass | Every pixel within 1.5 grey levels of the mean of its 2 × 2 pixels |
| Display rate | 30 fps in every layout (side by side, picture in picture, single, quality full) |
| Layout, main camera, inset place and size | Changed while running, through the FIFO |
| Start without re-writing the SD card | Kernel module and library copied to the running board ([board-update](../../../../PETALINUX_2024.1/board-update/)) |

### Two cameras through the fibre

| Test | Result |
|------|--------|
| 90 s, both cameras 30 fps | 2687 / 2445 frames shown, 0 closed with an error, 0 packets removed. Missing 13 / 12: the two pauses of the program while a screen shot was saved over the serial console (2 ring overruns), not transport errors. Camera 2 stopped once for 3 s on Node A ([p02-tx](../p02-tx/README.md), open points); its view showed NO SIGNAL and came back |
| Both boards as services, about 18 minutes | Over 32 000 frames of each camera shown (32 503 / 32 324), `missing 0`, `closed 0`, `ring overruns 0 / 0`, no packet removed, 60 draws a second |
| Sender stopped and started again (several times in these 18 minutes) | `p02-rx` keeps running: 0 fps and five draws a second (the NO SIGNAL state), then 30 fps again with the first frames of the sender; `missing` stays 0 |

## 6. Finding: the ring after a pause

**What was seen.** After the program had paused once (a screen shot over the serial console took
longer than 200 ms), the `missing` counter grew with every frame, although nothing was lost on the
fibre.

**The cause.** In cyclic mode the DMA never waits for software. During the pause it went once
around the ring and wrote over buffers the program had not read. The program still read the ring
at its old place: every buffer there was "complete", but they were no longer in the order of
arrival, so the frame numbers jumped back and forth.

**First try.** Read the place of the DMA from its register `S2MM_CURDESC` and continue there. On
the board this register was one descriptor ahead of the buffer that was being filled, so the
program was wrong by one buffer and counted two overruns for one pause.

**The fix** (`RxRing::poll()` in `p02_hw.hpp`):

1. Before a buffer is taken, the descriptor **before** it is checked. It was released by the
   program, so its status must be empty. When it is complete again, the DMA has gone around: an
   overrun.
2. After an overrun the status of every descriptor is cleared, and the program waits for the first
   descriptor that completes: this is where the DMA is now.

Result: one overrun per pause, and the count is exact. Test: 560 frames sent = 542 shown + 18
counted as missing.

## 7. Open points

- A camera with another picture size is handled (the textures are made again), but it was only
  tested with 1624×1240.
- Link losses made by software end by themselves and are measured
  ([LINK_RESILIENCE.md](../../../../LINK_RESILIENCE.md)); one pull of the fibre by hand is recorded
  there too.
- The Aurora error counters of the core are not read yet; the status line shows the counters of
  the packet layer.
- End-to-end latency, measured with the `latency` command (the head of `p02-rx.cpp`
  says how it measures): about 130 ms screen to screen for both cameras, at most 150 to 167 ms.
  Table in [LINK_RESILIENCE.md](../../../../LINK_RESILIENCE.md), section 5.
