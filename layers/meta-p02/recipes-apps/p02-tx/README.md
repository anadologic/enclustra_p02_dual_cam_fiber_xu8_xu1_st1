# p02-tx: two GigE Vision cameras to the fibre (Node A)

Training log of the Node A application. It takes the frames of two cameras
with Aravis and gives them to the video transport of hardware 0.2
([VIDEO_TRANSPORT.md](../../../../VIVADO_2024.1/VIDEO_TRANSPORT.md)).

```
camera 1 ─GVSP─► eth0 ─► Aravis stream ─► CMA buffer ─► dma_tx0 ─► packetiser 0 ─┐
camera 2 ─GVSP─► eth1 ─► Aravis stream ─► CMA buffer ─► dma_tx1 ─► packetiser 1 ─┴► mux ─► Aurora ─► fibre
              one thread per camera                 hardware 0.2 (PL)
```

## 1. What was used

| Item | Version / value |
|------|-----------------|
| Cameras | 2x Omron Sentech STC-MBS202POE, Mono8 1624×1240; set-up in [CAMERAS.md](../../../../PETALINUX_2024.1/nodeA_tx_XU8-4CG/CAMERAS.md) |
| Aravis | 0.8.31 (`recipes-multimedia/aravis`), C API from C++ |
| Hardware | P02 0.2.0 on ME-XU8-4CG + ME-ST1 (`dma_tx0`, `dma_tx1`, packet layer); the XCZU4CG has two A53 cores |
| Shared code | `../p02-common/files/p02_format.h` (frame information block), `p02_hw.hpp` (`Pl`, `CmaBuffer`, `TxDma`) |

## 2. How it works

- **One thread per camera**, each with its own `ArvCamera`, `ArvStream` and frame-read DMA. The
  thread of stream *n* is bound to CPU *n*; the Aravis receive thread is created by it and stays on
  the same core. The interrupt of the Ethernet port of that camera is moved to the same core
  (`/proc/irq/<n>/smp_affinity`).
- **No copy.** Each Aravis buffer is CMA memory (dma-buf heap) with 64 bytes of room in front of
  the image: `arv_buffer_new_full(payload, memory + 64, …)`. Aravis writes the image there, the
  program writes the frame information block into the 64 bytes, and the DMA reads both as one frame
  (64 + 1624 × 1240 = 2 013 824 bytes).
- **Per frame:** take a buffer from the stream (`arv_stream_timeout_pop_buffer`), check that it is a
  complete image, write the information block, clean the CPU cache for the frame (the image came
  through the CPU; the DMA reads DDR), start the DMA transfer, wait for it, give the buffer back.
- **Normal UDP socket**, not the Aravis packet socket
  (`ARV_GV_STREAM_OPTION_PACKET_SOCKET_DISABLED`). The reason is section 6.
- **Link down:** the PL throws the packets away, so the DMA transfers still complete and the
  cameras keep their rate. The status line shows the link state and the packets thrown away.
  Every change of the link is written to the log with its time (a thread looks at the link once
  a millisecond): `p02-tx: link DOWN (status 0x144)`, then
  `p02-tx: link UP after 4000 ms; 117096 packets were thrown away`. Tests:
  [LINK_RESILIENCE.md](../../../../LINK_RESILIENCE.md).
- **Camera lost:** no frame for 3 s → the camera is closed and opened again every 2 s, without
  stopping the other camera.

## 3. Files

| File | Content |
|------|---------|
| `p02-tx.bb` | Recipe: `DEPENDS = "aravis glib-2.0"`, installs `/usr/bin/p02-tx` and `p02-tx.service`, **enabled** (`SYSTEMD_AUTO_ENABLE = "enable"`) |
| `files/src/p02-tx.cpp` | The program |
| `files/Makefile` | Build with `pkg-config aravis-0.8` |
| `files/p02-tx.service` | systemd unit, after `p02-link-init.service`: `p02-tx --stats 10`, restart on failure |

## 4. Use

The service starts the program at boot. By hand (stop the service first):

```bash
sudo systemctl stop p02-tx
sudo p02-tx                         # both cameras, 30 fps, exposure and gain automatic
sudo p02-tx --mask 1 --fps 20       # camera 1 only
sudo p02-tx --exposure 8000 --gain 0
journalctl -u p02-tx -n 20          # status lines of the service
```

| Option | Meaning | Default |
|--------|---------|---------|
| `--cam0`, `--cam1` | Camera of stream 0 / 1: Aravis ID or IP address | 192.168.10.2 / 192.168.11.2 |
| `--mask` | 1 = stream 0, 2 = stream 1, 3 = both | 3 |
| `--fps` | Frame rate | 30 |
| `--exposure` | `auto`, `keep` (leave the camera as it is) or microseconds | `auto` |
| `--gain` | `auto`, `keep` or a value in the unit of the camera | `auto` |
| `--packet-size` | GVSP packet size | largest that reaches the board |
| `--buffers` | Aravis buffers per camera | 6 |
| `--frames` | Stop after N frames per camera (test) | 0 = run |
| `--stats` | Seconds between two status lines | 1 |
| `--no-irq-affinity` | Leave the Ethernet interrupts where they are | moved: eth0 → CPU 0, eth1 → CPU 1 |
| `--packet-socket` | Use the Aravis packet socket (less CPU; see section 6) | UDP socket |
| `--diag` | For the first 6 s after a camera was opened, once a second: the longest wait for a frame, the longest work on a frame (cache flush, DMA) and every counter of the Aravis stream that is not 0 | off |

Status line, one per interval:

```
cam0 ok 30.0 fps sent 849 bad 0 lost-pkt 0 resent 0 underrun 0 dma 2.6 ms | cam1 ok 30.0 fps sent 837 … | link UP, thrown away 0 packets
```

| Field | Meaning |
|-------|---------|
| `bad` | Aravis buffers that were not a complete image |
| `lost-pkt`, `resent` | GVSP packets missing / sent again by the camera |
| `underrun` | The Aravis counter `n_underruns`. It counts **packets**, not frames: every packet of a new frame that found no free buffer |
| `dma` | Mean time of a DMA transfer |

## 5. Results

### First run

Both cameras, 1624×1240 Mono8, 30 fps, through the fibre to Node B. On Node B `p02-link recv`
checked the frame information block and the trailer of every frame.

| | Camera 1 (stream 0) | Camera 2 (stream 1) |
|-|---------------------|---------------------|
| Node A: frames sent | 300, 30.0 fps | 282, 30.0 fps |
| Node A: bad / missing packets / resent / DMA errors | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| Node A: mean DMA transfer | 2.6 ms | 2.6 ms |
| Node B: transfers | 300, all COMPLETE | 282, all COMPLETE |
| Node B: missing by frame number | 0 | 0 |
| Node B: frame rate | 30.00 frames/s | 29.97 frames/s |
| Node B: packets removed (CRC / format) | 0 / 0 | 0 / 0 |

The two threads start together, but the stream of camera 2 is ready about 0.4 to 0.6 s after the
one of camera 1, and a test run stops when one camera reaches the frame limit: that is the
difference of 12 to 18 frames in every test.

Exposure: with the fixed 18 ms and gain 0 of the cameras the pictures were dark in the lab (mean
grey value 3 and 19 of 255). With `--exposure auto --gain auto` (now the default) the mean was 37
and 69.

### As a service, with the display

| Test | Result |
|------|--------|
| 9 minutes as a service (packet socket) | 16 541 / 16 521 frames sent, 0 bad, 0 missing packets, 1 packet sent again, camera never opened again; on Node B `missing 0` |
| Start of both cameras with the UDP socket, 12 starts | No frame lost at the start: `underrun 0`, no ignored packet |
| First second with `--diag` | 31 frames from each camera; longest work on a frame 3.4 ms (cache flush 0.2 ms, DMA 3.2 ms) of the 33 ms between two frames |
| UDP datagrams over 20 s | 272 497 received (2 × 30 × 227 a second), `InErrors` 0, `RcvbufErrors` 0 (`/proc/net/snmp`) |
| CPU of the board, both cameras | 25 % of the two cores, the same on each core |

## 6. Finding: frames lost at the start of the second camera

**What was seen.** With two cameras the stream that started second gave only 20 or 21 frames in its
first second instead of 31, and `underrun` was 16 to 100. After the first second nothing more was
lost. A single camera never showed it.

**How it was measured.** `--diag` (added for this) prints the time the loop needs and all Aravis
counters for the first seconds:

```
diag stream 0: +1.0 s, 31 frames; longest work on a frame 4.2 ms …; Aravis: n_completed_buffers=31 n_underruns=9 n_received_packets=7046 n_ignored_packets=9 n_ignored_bytes=140
diag stream 1: +1.0 s, 21 frames; longest work on a frame 2.8 ms …; Aravis: n_completed_buffers=21 n_underruns=95 n_received_packets=7132 n_ignored_packets=2365 n_ignored_bytes=20995396
```

- The program is not too slow: 3 to 4 ms of work per frame.
- A frame is 227 packets (7037 packets for 31 frames). In the three runs stream 1 ignored
  2365, 2513 and 2597 packets with 95, 16 and 100 underruns. 2365 − 95 = 2270 = **10 × 227** and
  2513 − 16 = 2497 = **11 × 227**: whole frames were thrown away, plus a few packets without a
  buffer.
- Stream 0 ignored 9 packets with 140 bytes together, and once one packet with −28 bytes. A packet
  of the camera has about 9000 bytes: these were not camera packets.

**The cause, from the Aravis source** (`src/arvgvstream.c`, 0.8.31):

1. `_ring_buffer_loop()` creates the packet socket with `socket(PF_PACKET, SOCK_RAW, ETH_P_ALL)`
   and gives it a receive ring. From this moment the ring takes **every packet of every interface**
   of the board. Only after that the socket is bound to the interface of the camera and gets its
   filter (address and port of this camera). The Aravis messages `Packet socket method` and
   `set_socket_filter` were 44 to 60 ms apart on the board.
2. Everything that is in the ring is read as a packet of this stream; there is no other check.
   Other traffic of the board explains the small packets of stream 0.
3. When stream 1 starts, camera 1 is already sending 483 Mbit/s. Its packets land in the ring of
   stream 1. The first one sets `last_frame_id` of stream 1 to the frame ID of **camera 1**
   (`_process_packet()`, `first_packet`). At that time there are no buffers in the stream yet, so
   these packets are the underruns.
4. Camera 2 then starts with frame ID 1. `_find_frame_data()` throws away every frame with an ID
   up to `last_frame_id` ("Discard late frame"). Camera 1 is about 12 frames ahead, so 10 or 11
   frames of camera 2 are lost: the number that was measured.

The message "Discard late frame" itself was not caught: with the Aravis debug output switched on,
two starts with the packet socket did not lose frames. The loss needs packets of the other camera
inside the short window, and it happened in 3 of 5 starts.

**The fix.** `arv_camera_gv_set_stream_options(camera, ARV_GV_STREAM_OPTION_PACKET_SOCKET_DISABLED)`
before the stream is created. The kernel then gives each UDP socket only the packets for its own
port. 12 starts without a lost frame.

**The cost**, measured over 10 s from `/proc/stat`, both cameras at 30 fps:

| | Packet socket | UDP socket (default) |
|-|---------------|----------------------|
| CPU busy, of the two cores | 8 % | 25 % |

The receive buffer of each UDP socket is 8 MB (4 frames; `net.core.rmem_max` of the image is
32 MB), so a short delay of the thread loses no packet.

**A wrong first idea.** The first thought was that both Ethernet interrupts on CPU 0 made that core
too slow, and the interrupts were moved (eth0 → CPU 0, eth1 → CPU 1). The later measurement shows
that this only balances the load: 24 % / 24 % with it, 36 % / 20 % without, and no frame lost in
either case. The setting is kept for the balance. The `underrun` numbers that led to the idea were
packets of the unfiltered window, not lost frames.

## 7. Open points

- **One stop of camera 2 (with the packet socket):** in a 90 s run the stream of
  camera 2 had 134 missing packets and then no frame for 3 s; `p02-tx` opened the camera again and
  the rest of the run was good. Camera 1 was not affected. It did not happen again in the 7-minute
  run. Cause not known; the journal of the service shows it (`camera opened again N times`).
- `macb … not whole frame pointed by descriptor` in the kernel log appears each time a camera is
  opened: Aravis tests the largest packet size with packets that are larger than the board
  accepts. It is not an error of the stream.
- Buffers are allocated once: a camera with another picture size after a reconnect stops the
  program (the service starts it again).
