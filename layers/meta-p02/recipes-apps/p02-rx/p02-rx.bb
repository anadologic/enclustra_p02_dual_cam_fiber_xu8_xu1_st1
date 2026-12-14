# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
SUMMARY = "Node B: two camera streams from the fibre on the DisplayPort monitor"
DESCRIPTION = "p02-rx shows the newest complete frame of the two streams that the P02 0.2 bitstream \
writes into its receive rings (depacketiser, two frame-write DMAs in cyclic mode): side by side or \
picture in picture, switched at runtime through a control FIFO. Mali-400 OpenGL ES 2.0 on the PS \
DisplayPort; the receive buffers are the textures (EGL_EXT_image_dma_buf_import, no copy)."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# p02_format.h and p02_hw.hpp are shared with the other tools (../p02-common/files)
FILESEXTRAPATHS:prepend := "${THISDIR}/files:${THISDIR}/../p02-common/files:"
SRC_URI = "file://src file://Makefile file://p02-rx-run.sh file://p02-rx.service \
           file://p02_format.h file://p02_hw.hpp"
S = "${WORKDIR}"

DEPENDS = "virtual/egl virtual/libgles2"
RDEPENDS:${PN} += "libmali-xlnx"

inherit systemd

# Started at boot
SYSTEMD_SERVICE:${PN} = "p02-rx.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_compile() {
    oe_runmake
}

do_install() {
    install -d ${D}${bindir} ${D}${systemd_system_unitdir}
    install -m 0755 ${S}/p02-rx ${D}${bindir}/p02-rx
    install -m 0755 ${S}/p02-rx-run.sh ${D}${bindir}/p02-rx-run.sh
    install -m 0644 ${S}/p02-rx.service ${D}${systemd_system_unitdir}/
}

FILES:${PN} += "${systemd_system_unitdir}/p02-rx.service"
