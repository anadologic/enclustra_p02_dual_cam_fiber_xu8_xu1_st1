# PetaLinux 2024.1 Images

Two PetaLinux 2024.1 projects, one per node.

| Folder | Node | Target | Machine | Applications |
|--------|------|--------|---------|--------------|
| [nodeA_tx_XU8-4CG/](nodeA_tx_XU8-4CG/) | Node A | ME-XU8-4CG + ME-ST1 | `refdes-xu8-st1` | `p02-tx`: two Aravis streams → the frame-read DMAs of the PL; `p02-link` |
| [nodeB_rx_XU1-6EG/](nodeB_rx_XU1-6EG/) | Node B | ME-XU1-6EG + ME-ST1 | `refdes-xu1-st1` | `p02-rx`: the receive rings → Mali GPU, side by side / picture-in-picture on the mini DisplayPort; `p02-link` |
| [board-update/](board-update/) | both | - | - | Scripts that update a running board without writing its SD card again |

Both projects take the layers in [../layers](../layers/) (`meta-p02`, `meta-enclustra-amd`) as
`CONFIG_USER_LAYER_x`. Shared by both images:

- the Si5338 set-up at every start (`p02-si5338.service`: SFP+ reference clock 156.25 MHz, CLK3 on
  Node A, CLK2 on Node B), before the link service;
- `p02-link-init.service` (reset of the transceiver and the Aurora core) and the tool `p02-link`;
- a C header with the packet format and the registers of the PL:
  `layers/meta-p02/recipes-apps/p02-common/files/p02_format.h`;
- link diagnostics inside the two applications: `p02-tx` and `p02-rx` write every link change with
  its time to the journal, `p02-rx` also the time until the picture is back
  ([LINK_RESILIENCE.md](../LINK_RESILIENCE.md)).

Not in the images: watchdog supervision, and the hardware release is not written to
`/etc/os-release` (the tools read it from the version register of the PL).

## Build

**Hardware first.** The XSA files and the PetaLinux `project-spec/hw-description/` folders are not
in the repository: build each node in Vivado first ([../VIVADO_2024.1](../VIVADO_2024.1/README.md),
`<node>/scripts/build_all.sh` writes `<node>/export/*.xsa`), then import the XSA.

```bash
source <petalinux-2024.1-install>/settings.sh
cd PETALINUX_2024.1/nodeA_tx_XU8-4CG/p02-nodea-xu8-st1            # Node B: nodeB_rx_XU1-6EG/p02-nodeb-xu1-st1
# import the XSA (before the first build, and again after every new hardware build):
petalinux-config --get-hw-description=../../../VIVADO_2024.1/nodeA_tx_XU8-4CG/export/p02_nodeA_xu8_st1.xsa --silentconfig
petalinux-build
petalinux-package --boot --u-boot --fpga --force                  # BOOT.BIN with the PL bitstream
```

Node B: `--get-hw-description=../../../VIVADO_2024.1/nodeB_rx_XU1-6EG/export/p02_nodeB_xu1_st1.xsa`.

**Machine settings** in `project-spec/configs/config`. Both lines are needed:

| Setting | Node A | Node B |
|---------|--------|--------|
| `CONFIG_YOCTO_MACHINE_NAME` | `refdes-xu8-st1` | `refdes-xu1-st1` |
| `CONFIG_YOCTO_INCLUDE_MACHINE_NAME` | `refdes-xu8-st1` | `refdes-xu1-st1` |
| Resulting `MACHINE` (`build/conf/plnxtool.conf`) | `refdes-xu8-st1-xczu4cg` | `refdes-xu1-st1-xczu6eg` |

With the include name, PetaLinux writes `build/conf/machine/<machine>-<device>.conf`, and that file
`require`s the Enclustra machine file (`refdes-xu*-st1.conf` → `xu*-module` + `st1-generic`). These
overrides add the module and ST1 device-tree files: Ethernet PHY delays, PS-GTR reference clocks for
DisplayPort / USB 3, and `no-1-8-v` on the SD card controller. If the include name is empty,
PetaLinux writes its own `refdes-xu*-st1.conf` in `build/conf/machine`, which hides the Enclustra
file. The kernel then cannot start the SD card (`mmc1: error -110 whilst initialising SD card`,
then `Waiting for root device /dev/mmcblk1p2...`). Fix: set the include name, move the generated
`build/conf/machine/refdes-xu*-st1.conf` away, and run `petalinux-config --silentconfig` again.

## SD card (both nodes)

Two partitions: FAT32 boot and ext4 root file system. `/dev/sdX` is the SD card on the host (check with `lsblk`; all data on
it is erased). Run in the project folder (`p02-nodea-xu8-st1` or `p02-nodeb-xu1-st1`):

```bash
sudo parted -s /dev/sdX mklabel msdos mkpart primary fat32 4MiB 260MiB mkpart primary ext4 260MiB 100% set 1 boot on
sudo mkfs.vfat -F 32 -n BOOT /dev/sdX1
sudo dd if=images/linux/rootfs.ext4 of=/dev/sdX2 bs=4M conv=fsync status=progress
sudo e2fsck -f /dev/sdX2 && sudo resize2fs /dev/sdX2        # rootfs uses the whole partition
sudo mount /dev/sdX1 /mnt
sudo cp images/linux/BOOT.BIN images/linux/boot.scr images/linux/image.ub /mnt/
sudo umount /mnt
```

`boot.scr` boots `image.ub` (kernel + device tree in one FIT image) when it is on the card, and
only otherwise `Image` + `system.dtb`. When the card already has `Image` / `system.dtb` from an
earlier image, copy `image.ub` or replace both files: an old `system.dtb` keeps the old device
tree.

The kernel mounts the rootfs from `/dev/mmcblk1p2` (the SD card; `mmcblk0` is the eMMC of the
module): `layers/meta-p02/recipes-bsp/device-tree/files/p02-bootargs.dtsi`.

## Services at boot

Both images start their part of the video path by themselves: with both boards powered, the fibre
connected and a monitor on Node B, the two camera pictures appear without a command.

| Order | Service | Node | What it does |
|-------|---------|------|--------------|
| 1 | `p02-si5338.service` | both | Programs the Si5338: 156.25 MHz reference clock for the GT |
| 2 | `p02-link-init.service` | both | Resets the GT and the Aurora core |
| 3 | `p02-tx.service` | A | `p02-tx --stats 10`: the two cameras to the fibre ([README](../layers/meta-p02/recipes-apps/p02-tx/README.md)) |
| 3 | `p02-rx.service` | B | `p02-rx-run.sh --stats 10`: the two streams on the monitor ([README](../layers/meta-p02/recipes-apps/p02-rx/README.md)) |

```bash
systemctl status p02-tx             # Node A (p02-rx on Node B)
journalctl -u p02-tx -n 20          # one status line every 10 s
sudo systemctl stop p02-tx          # to run the program or p02-link by hand
```

Both services start again after a failure (`Restart=on-failure`). `p02-tx` waits for the cameras
and opens a camera again when it stops. `p02-rx` needs the monitor at boot (`/dev/fb0`); without
it the service tries again every 5 s.

## Update a running board

[board-update/](board-update/) brings the applications of the last build to a board that is
running, so the SD card does not have to be written for every change.

```bash
cd p02-nodea-xu8-st1 && petalinux-build -c p02-tx -c p02-link     # Node B: -c p02-rx -c p02-link
cd ../../board-update
./push.sh a                                        # Node A; "b" for Node B. Copies to ~/dev on the board
ssh -t petalinux@192.168.2.11 'sudo dev/p02-install.sh'           # installs, enables and restarts the service
```

| Script | Where | What it does |
|--------|-------|--------------|
| `push.sh a\|b [user@board]` | PC | Takes the files out of the newest packages (`build/tmp/deploy/rpm`), copies them with their SHA-256 sums to `~/dev/p02-update` on the board, and the three scripts below to `~/dev` |
| `install.sh` → `~/dev/p02-install.sh` | board, root | Checks the sums, copies every file to its place below `/`, loads the Mali module when it was copied, enables and restarts `p02-tx` / `p02-rx` |
| `logs.sh` → `~/dev/p02-logs.sh <service> [lines]` | board, root | Journal of a service |
| `svc.sh` → `~/dev/p02-svc.sh stop\|start\|restart\|status <service>` | board, root | Service control |
| `sercmd.py`, `serput.py`, `serget.py` | PC | One command, a file to the board, a file from the board over the **serial console** (a logged-in shell): for a board that has no network cable to the PC, through the USB-UART of its ME-ST1 |

The update is written to the SD card of the board and stays after a restart. It does not change
the image files on the PC: an SD card written later comes from `images/linux/`, so build the image
too (`petalinux-build`) when a change should stay.

The scripts in `~/dev` need root. A sudo rule that lets the `petalinux` user run them without a
password is not in the image; if you add one by hand (`/etc/sudoers.d/`), it is the same as root
access for that user: only for boards on a lab network.

## First start

- Log in on the serial console (UART, 115200) as `petalinux`: the password is set at the first
  login (`passwd-expire`); root login is locked. Then the PC key for SSH:
  `ssh-copy-id petalinux@192.168.2.11` (Node A) / `petalinux@192.168.2.10` (Node B).
- At every start `p02-si5338.service` programs the Si5338 (156.25 MHz GT reference clock) and
  `p02-link-init.service` resets the GT / Aurora core. Check:

```bash
systemctl status p02-si5338 p02-link-init
sudo p02-si5338 status        # input clock, PLL lock, CLK2 / CLK3 = 156.25 MHz LVDS
sudo p02-link status          # gt_pll_lock = 1 once the reference clock runs
sudo p02-link loopback near-pma && sudo p02-link loop -n 1000     # one board, inside the GT
sudo p02-link loopback none                                       # back to the SFP+
```
