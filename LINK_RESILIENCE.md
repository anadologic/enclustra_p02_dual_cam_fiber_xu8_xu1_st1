# Link loss and recovery

Training log of the link-resilience work: what the system does when the fibre link goes down, how
the times are measured, and the results. Hardware 0.2
([VIVADO_2024.1/VIDEO_TRANSPORT.md](VIVADO_2024.1/VIDEO_TRANSPORT.md)), applications `p02-tx`
(Node A) and `p02-rx` (Node B).

Goal: *a fibre disconnection is detected and reported; the display recovers by itself within a
documented time after reconnection.*

## 1. What the design does at a link loss

| Place | Behaviour |
|-------|-----------|
| Aurora core (both nodes) | `channel_up` goes low. The core starts its link again by itself when it receives valid data; no software reset is used |
| Node A, PL | The mux throws the packets away while the link is down (counter). There is no back-pressure to the DMAs |
| Node A, `p02-tx` | The cameras keep their 30 fps. The log gets the time of the loss and the number of packets thrown away |
| Node B, PL | The depacketiser closes a frame that was cut by the loss with the status "link down" in its trailer |
| Node B, `p02-rx` | Only frames with the status "complete" are shown, so a cut frame never reaches the screen. After 500 ms without a new frame the view keeps its last picture, darker, with the text NO SIGNAL. The first complete frame after the loss is shown at once |

## 2. How the times are measured

Both programs start a small thread (`LinkWatch` in `p02_hw.hpp`) that reads the link status word
once a millisecond and keeps the time of every change of `channel_up`. The log (journal of the
service) then has:

```
p02-tx: link DOWN (status 0x144)                                   Node A
p02-tx: link UP after 4000 ms; 117096 packets were thrown away

p02-rx: link DOWN (loss 2, status 0x046)                           Node B
p02-rx: link UP after 4000 ms
p02-rx: stream 0: picture back 18 ms after link up, 4033 ms without a picture, 120 frames missing
```

| Value | Meaning | Accuracy |
|-------|---------|----------|
| link UP after … ms | Time `channel_up` was low | about 1 ms |
| picture back … ms after link up | From `channel_up` high to the first complete frame of the stream | up to 17 ms late (the main loop of `p02-rx` waits for the screen refresh) |
| … ms without a picture | From the last complete frame before the loss to the first one after it. Without a loss this is 33 ms (30 fps) | the same |
| frames missing | From the frame numbers that the sender writes into every frame | exact |

The monitor shows the same in its status line: `LINK UP … link-down 7   last loss: 15.17 s without picture`.

```bash
journalctl -u p02-rx | grep -E "link|picture"      # Node B
journalctl -u p02-tx | grep "link"                  # Node A
sudo p02-link watch                                 # live: every change of the link with its time
```

**What software cannot see.** The status pins of the SFP+ cage (loss of signal, module present)
do not reach the FPGA on the ME-ST1. The programs see `channel_up`, not the moment the fibre is
plugged in. "Time after reconnection" is therefore measured in two parts: link up → picture
(measured by `p02-rx`), and plug-in → link up (section 4, from the outside).

## 3. Link losses made by software

Two test commands were added to `p02-link`. They run on Node A next to the `p02-tx` service:

| Command | What it does | What Node B sees |
|---------|--------------|------------------|
| `p02-link hold <s>` | Holds the Aurora core of this node in reset (its `power_down` input). The transmitter keeps sending | `channel_up` low, the lane stays up |
| `p02-link dark <s>` | Holds the GT of this node in reset (`pma_init`), then the normal reset sequence: no data on the fibre from this node | The receiver gets no data: the nearest that software gets to a pulled fibre. The laser of the SFP+ stays on |

Both cameras were running at 30 fps, both services as started at boot.

### `hold`: core reset on Node A

| Time held | Node A: link down | Node A: packets thrown away | Node B: link down | Node B: picture back after link up (stream 0 / 1) | Without a picture | Frames missing |
|-----------|-------------------|-----------------------------|-------------------|--------------------------------------------------|-------------------|----------------|
| 1 s | 1000 ms | 27 552 | 1000 ms | 11 / 8 ms | 1033 / 1033 ms | 30 / 30 |
| 4 s | 4000 ms | 117 096 | 4000 ms | 18 / 15 ms | 4033 / 4033 ms | 120 / 120 |
| 15 s | 15 000 ms | 442 012 | 15 000 ms | 22 / 19 ms | 15 031 / 15 032 ms | 450 / 450 |
| 60 s | 60 000 ms | 1 771 200 | 60 001 ms | 19 / 17 ms | 60 029 / 60 029 ms | 1800 / 1800 |

### `dark`: GT reset on Node A

| Time held | Node A: link down | Node A: packets thrown away | Node B: link down | Node B: picture back after link up (stream 0 / 1) | Without a picture | Frames missing |
|-----------|-------------------|-----------------------------|-------------------|--------------------------------------------------|-------------------|----------------|
| 1 s | 1110 ms | 29 860 | 1111 ms | 15 / 22 ms | 1133 / 1133 ms | 33 / 33 |
| 4 s | 4111 ms | 119 064 | 4111 ms | 3 / 10 ms | 4133 / 4130 ms | 123 / 123 |
| 15 s | 15 111 ms | 445 260 | 15 110 ms | 32 / 6 ms | 15 166 / 15 133 ms | 454 / 453 |

The 110 ms more than the time held are the reset sequence itself (10 ms before and 100 ms after
the GT reset). `p02-link dark` printed `channel up 101 ms after the GT reset was released`: the
channel was up 1 ms after the end of the sequence, so the GT and the lane need less than the
100 ms that the sequence waits.

### What the numbers say

- **Every loss ended by itself**, 7 of 7, from 1 s to 60 s. No reset from software, no restart of
  a program.
- **Both ends see the same loss** to the millisecond (the two boards have separate clocks; each
  measures its own time).
- **The picture is back 3 to 32 ms after the link**: the wait for the start of the next camera
  frame (one frame every 33 ms) and its transfer. The time without a picture is the time the link
  was down plus about one frame period.
- **The numbers of the two ends agree.** 60 s: 1 771 200 packets thrown away = 3600 frames of
  492 packets = 2 × 1800, the frames missing on Node B. At the shorter times the difference is the
  frames that were cut at the two edges of the loss.
- **No broken picture.** A frame cut by the loss is closed with an error status by the
  depacketiser and not shown (`closed` counter of `p02-rx`). In these 7 losses no frame was cut
  (`closed 0 / 0`, `broken 0 / 0`): at 30 fps a frame is on the fibre for about 3 ms of every
  33 ms. In a first trial by hand one frame was cut, and it was counted and not shown.
- **The sender does not notice.** The cameras stayed at 30.0 fps with `lost-pkt 0`.
- Totals of Node B after the 7 losses: `link-down 7`, packets removed for CRC 0, for format 0.

### What these tests do not show

In both tests the laser of Node A stays on and only one node is disturbed. With the fibre pulled
out, both receivers lose the light, the SFP+ modules may switch their outputs off, and the
receivers must find the clock again from nothing. That is the test of section 4.

## 4. Fibre pulled out and plugged in again

One pull by hand was done (result below the table). The procedure, with both boards running (services as started at boot, both pictures on the monitor):

1. Pull the fibre out of one SFP+ module. The two views must show NO SIGNAL within about a second.
2. Wait about 5 s and plug it in again. The pictures must come back without any command.
3. The same with about 60 s.
4. If possible: pull only one of the two fibres of the pair (first the one from Node A to Node B,
   then the other one).
5. Read the logs of both boards (section 2).

The time from "plugged in" to "link up" cannot be read by software. It is taken from the outside:
the time between the click of the plug and the picture, e.g. from a video of the monitor and the
hand (30 fps video: 33 ms steps).

| Test | Link down (Node A / Node B) | Picture back after link up | Without a picture | Came back by itself |
|------|------------------------------|----------------------------|-------------------|---------------------|
| Fibre pulled by hand, about 4 s | 3931 ms / 4275 ms (two pieces: 4177 ms, then 98 ms) | 30 ms (stream 0) / 36 ms (stream 1) | 4333 ms / 4325 ms | **yes**, no command |

### First pull by hand

Both services were running as started (`p02-rx` restarted 76 minutes before, counters at 0: no frame missing and no
ring overrun in those 76 minutes, about 137 000 frames per camera). Picture-in-picture layout on the monitor.

- **Detected and reported on both nodes.** Node B: `link DOWN (loss 1, status 0x044)`, `link UP after 4177 ms`,
  `link DOWN again` 9 ms later, `link UP after 4275 ms`. Node A: `link DOWN (status 0x044)`,
  `link UP after 3931 ms; 114360 packets were thrown away`.
- **Back by itself.** `stream 0: picture back 30 ms after link up, 4333 ms without a picture, 129 frames missing`,
  `stream 1: picture back 36 ms after link up, 4325 ms without a picture, 129 frames missing`. 129 frames are the
  4.3 s of the loss at 30 fps: no frame more than the loss itself.
- **Contact bounce.** Besides the long loss, Node A logged six short ones of 3 to 72 ms (before and after it) with
  0 packets thrown away, and the link-down counter of the depacketiser went to 14: the connector going out and in.
  The software handled them as part of one loss.
- **Damaged packets were caught.** Packets removed by the depacketiser: 20 for CRC, 4 for format (1 of the 4 was
  there before, from the start of the service); `closed 0`, `broken 0`: no damaged picture was shown.
- **The cameras did not notice:** 30.0 fps and `lost-pkt 0` on Node A throughout.
- Not measured: the time from the plug going in to "link up" (see above: it needs a video of the hand and the
  monitor).

If a loss does not end by itself, `sudo p02-link reset` on one node starts the link again; that
case would need a supervisor in software (a reset after some seconds of "link down"), which is
not there yet because no test needed it.

## 5. Open points

- Not tested (section 4): a pull of about 60 s, a pull of only one fibre of the pair, and the time from the plug to
  "link up".
- Long run: 3 h 47 min after power-up both services still ran as started. Node B: about 408 000 good
  frames per camera, missing 0, closed with an error 0, ring overruns 0, link losses 0. Node A: about 408 000
  frames sent per camera, 0 lost camera packets, 0 packets thrown away.
- The Aurora error signals (`hard_err`, `soft_err`) are in the status word but are not counted.
- End-to-end latency (camera to monitor), measured with the `latency` command of `p02-rx`
  (both cameras looking at the monitor, the screen flips between black and white, the program
  measures the time until the camera picture follows; cameras at 30 fps, exposure 18 ms, both
  pictures side by side at 60 fps):

  | Run | Camera 1: mean (max) | Camera 2: mean (max) |
  |-----|----------------------|----------------------|
  | 40 flips | 133 ms (150 ms), 40 of 40 answered | 120 ms (167 ms), 40 of 40 |
  | 100 flips | 133 ms (150 ms), 99 of 100 | 130 ms (150 ms), 100 of 100 |

  About 130 ms from light out of the monitor to light out of the monitor: camera exposure and
  read-out, Ethernet, Node A, fibre, Node B and one pass of the monitor together. About 17 ms of it
  is the wait in `p02-rx` for the next screen refresh. The smallest values of the long run (33 ms
  and 67 ms, one flip each) are shorter than one camera frame and are taken as false detections.
