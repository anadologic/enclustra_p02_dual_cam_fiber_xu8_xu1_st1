# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# Image content of the two nodes: the packages PetaLinux selects in project-spec/configs/rootfs_config
# on top of petalinux-image-minimal and the Enclustra refdes additions. The node is chosen with the
# machine override that the Enclustra machine file sets (refdes-xu8-st1 = Node A, refdes-xu1-st1 = Node B).
IMAGE_INSTALL:append = " \
    e2fsprogs-mke2fs \
    dosfstools \
    i2c-tools \
    p02-network \
    p02-si5338 \
    p02-link \
"
# Not in the PetaLinux images: the test tools that meta-enclustra-refdes adds to its reference image.
IMAGE_INSTALL:remove = "htop iperf3 meson"
IMAGE_INSTALL:append:refdes-xu8-st1 = " aravis p02-tx"
IMAGE_INSTALL:append:refdes-xu1-st1 = " p02-rx"

# No SD card image (wic, added by meta-enclustra-refdes for enclustra-sd; wic.qemu-sd, added by
# zynqmp-generic for QEMU): the boot files and the ext4 rootfs are copied to the SD card by hand, as
# in the PetaLinux flow. No JFFS2 image either (raw flash file system; the rootfs is on the SD card).
IMAGE_FSTYPES:remove = "wic wic.gz wic.bmap wic.qemu-sd jffs2"

# Users: petalinux sets its password at the first login and may use sudo; root stays locked.
inherit extrausers plnx-useradd-sudoers
EXTRA_USERS_PARAMS = " \
    groupadd -r aie; \
    useradd -p '' petalinux; \
    passwd-expire petalinux; \
    usermod -a -G audio,video,aie,input petalinux; \
"
EXTRA_USERS_SUDOERS = "petalinux ALL=(ALL) ALL;"
