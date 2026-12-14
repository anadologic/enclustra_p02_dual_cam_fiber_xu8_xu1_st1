# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
SUMMARY = "Node A: two GigE Vision cameras to the video transport over the fibre"
DESCRIPTION = "p02-tx takes the frames of two GigE Vision cameras with Aravis (one stream and one \
thread per camera), into CMA memory, and gives each frame to its frame-read DMA of the P02 0.2 \
bitstream (packetiser, mux, Aurora 64B/66B). No copy: Aravis writes the image behind the 64-byte \
frame information block of the same buffer."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# p02_format.h and p02_hw.hpp are shared with the other tools (../p02-common/files)
FILESEXTRAPATHS:prepend := "${THISDIR}/files:${THISDIR}/../p02-common/files:"
SRC_URI = "file://src file://Makefile file://p02-tx.service file://p02_format.h file://p02_hw.hpp"
S = "${WORKDIR}"

DEPENDS = "aravis glib-2.0"

inherit pkgconfig systemd

# Started at boot
SYSTEMD_SERVICE:${PN} = "p02-tx.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_compile() {
    oe_runmake
}

do_install() {
    install -d ${D}${bindir} ${D}${systemd_system_unitdir}
    install -m 0755 ${S}/p02-tx ${D}${bindir}/p02-tx
    install -m 0644 ${S}/p02-tx.service ${D}${systemd_system_unitdir}/
}

FILES:${PN} += "${systemd_system_unitdir}/p02-tx.service"
