# Two GigE Vision cameras on Node A

Training log of the camera set-up on Node A (ME-XU8-4CG + ME-ST1): two Sentech cameras, each on
its own Gigabit Ethernet port, each with its own Aravis stream. Software only: this was done before the PL path existed.

## 1. What was used

| Item | Version / value |
|------|-----------------|
| Cameras | 2x **Omron Sentech STC-MBS202POE** (GigE Vision, PoE, mono, Sony IMX430, 1624×1240, up to 54.6 fps). Aravis names a camera `OMRON SENTECH-STC-MBS202POE-<serial number>` |
| Library | **Aravis 0.8.31**, recipe `layers/meta-p02/recipes-multimedia/aravis`; tools `arv-tool-0.8`, `arv-camera-test-0.8` |
| Image | `p02-nodea-xu8-st1` (PetaLinux 2024.1), machine `refdes-xu8-st1-xczu4cg` |
| Network files | `layers/meta-p02/recipes-connectivity/p02-network` (systemd-networkd, sysctl) |
| PoE | two PoE switches (the ME-ST1 ports give no PoE) |

## 2. Cabling and addresses

| Node A port | PoE switch | On the same switch | Node A address | Camera address |
|-------------|------------|--------------------|----------------|----------------|
| **eth0** (GEM0, PHY 3) | switch 1 | camera 1 | 192.168.10.1/24 + IPv4 link-local | **192.168.10.2/24** (persistent) |
| **eth1** (GEM3, PHY 7) | switch 2 | camera 2 + PC (192.168.2.100) | 192.168.2.11/24 + 192.168.11.1/24 | **192.168.11.2/24** (persistent) |

Both ports: MTU 9000 (jumbo frames). `net.core.rmem_max` = 32 MB, `rmem_default` = 4 MB.

Each camera has its own subnet on its own port, so Linux sends the control traffic (GVCP) of each
camera out of the right port without policy routing. The IPv4 link-local address stays on eth0
only: a new camera starts with a link-local address and can be configured there.

One camera per port: 1624×1240 Mono8 at 30 fps is 60.4 MB/s of picture data (2 013 760 bytes × 30 =
483 Mbit/s; `arv-camera-test` prints this value with the unit "MiB/s"). Two cameras on one cable
would need about 1 Gbit/s, the limit of the port.

## 3. Steps

### 3.1 Find the cameras and their ports

```bash
arv-tool-0.8                                  # list: model-serial (IP)
arv-tool-0.8 -d interface:3 | grep found      # also shows the Node A interface that got the reply
arv-tool-0.8 -n "OMRON SENTECH-STC-MBS202POE-<serial 1>" network    # mode, current / persistent IP
```

The discovery broadcast reaches a camera on any subnet, but control commands only work when Node A
has an address in the camera's subnet on that port. Out of the box both cameras had link-local
addresses (169.254.x.x/16). Node A has a link-local address on eth0 only, so only the camera on
eth0 answered `network` (the camera on eth1 gave `GigEVision read_memory timeout`).

### 3.2 Write the persistent IP (once per camera)

```bash
C="OMRON SENTECH-STC-MBS202POE-<serial 1>"
arv-tool-0.8 -n "$C" network ip=192.168.10.2 mask=255.255.255.0 gateway=0.0.0.0
arv-tool-0.8 -n "$C" network mode=PersistentIP
arv-tool-0.8 -n "$C" network                  # read back: Persistent IP 192.168.10.2
arv-tool-0.8 -n "$C" control DeviceReset      # the camera restarts with the new address (about 20 s)
```

Camera 2 was moved to switch 1 for the time of this step (eth0, link-local), given
`ip=192.168.11.2` the same way, reset, and moved back to switch 2. The address stays in the
camera's own memory after power-off.

### 3.3 Two streams at the same time

```bash
arv-camera-test-0.8 -n "OMRON SENTECH-STC-MBS202POE-<serial 1>" -f 30 -a > /tmp/c1.log 2>&1 &
arv-camera-test-0.8 -n "OMRON SENTECH-STC-MBS202POE-<serial 2>" -f 30 -a > /tmp/c2.log 2>&1 &
sleep 30; kill -INT %1 %2; wait               # the statistics are printed at the end
```

`-a` sets the socket buffer size automatically; the packet size stays as the camera has it
(`GevSCPSPacketSize` = 8164 B, jumbo frames).

## 4. Results

Camera settings during the test: 1624×1240 Mono8, exposure 18 168 µs, gain 0, payload 2 013 760
bytes per frame.

| Test | Camera | Frames | Failures / missing frames | Packets received | Missing packets / resend requests | Rate |
|------|--------|--------|---------------------------|------------------|-----------------------------------|------|
| 30 fps, 30 s, both at once | 1 (eth0) | **900** | 0 / 0 | 225 196 | **0 / 0** | 60.4 MiB/s |
| | 2 (eth1) | **900** | 0 / 0 | 225 193 | **0 / 0** | 60.4 MiB/s |
| 50 fps, 20 s, both at once | 1 (eth0) | **1000** | 0 / 0 | 250 043 | **0 / 0** | 101 MiB/s |
| | 2 (eth1) | **1000** | 0 / 0 | 250 055 | **0 / 0** | 101 MiB/s |

CPU load of the dual-core A53 (`top`): about 19 % at 2x 30 fps, about 56 % at 2x 50 fps (22 % of it
soft interrupts). At the planned 30 fps most of the CPU is free for the transmit software.

## 5. Problems met

- **Swapped Ethernet cables.** Twice after the boards were moved, the PC could not reach Node A.
  The PC still got an ARP answer for 192.168.2.11, but with the MAC address of eth0 instead of
  eth1. Linux answers ARP for any of its addresses on any port,
  but sends the IP reply out of eth1 (the port of 192.168.2.0/24), so ping and SSH fail.
  Check with `ip neigh show dev <PC port>` on the PC.
- **Camera on the wrong switch.** `arv-tool-0.8 -d interface:3` shows which Node A address got the
  discovery reply (`found (interface 169.254.127.100)` = eth0).

## 6. What came next

The transmit application `p02-tx` takes the two streams into DMA-able memory (CMA), so the PL reads the
frames without a copy; it runs one stream and one Ethernet interrupt per CPU core, keeps statistics and
opens a camera again when it stops:
[p02-tx README](../../layers/meta-p02/recipes-apps/p02-tx/README.md).
