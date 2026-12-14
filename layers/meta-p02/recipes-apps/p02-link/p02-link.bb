# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
SUMMARY = "Link and video-transport test tool for the Aurora 64B/66B SFP+ link"
DESCRIPTION = "p02-link reads the link status and the statistics of the packet layer, runs the GT / \
Aurora reset sequence, sets GT loopback modes and sends / receives / loops test frames through the \
video transport of the P02 0.2 bitstream (two frame-read DMAs, packetisers, mux, depacketiser, two \
frame-write DMAs in cyclic mode). p02-link-init.service resets the link at start, after \
p02-si5338.service has set up the GT reference clock."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# p02_format.h and p02_hw.hpp are shared with the other tools (../p02-common/files)
FILESEXTRAPATHS:prepend := "${THISDIR}/files:${THISDIR}/../p02-common/files:"
SRC_URI = "file://src file://Makefile file://p02-link-init.service file://p02_format.h file://p02_hw.hpp"
S = "${WORKDIR}"

inherit systemd

SYSTEMD_SERVICE:${PN} = "p02-link-init.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_compile() {
    oe_runmake
}

do_install() {
    install -d ${D}${bindir} ${D}${systemd_system_unitdir}
    install -m 0755 ${S}/p02-link ${D}${bindir}/p02-link
    install -m 0644 ${S}/p02-link-init.service ${D}${systemd_system_unitdir}/
}

FILES:${PN} += "${systemd_system_unitdir}/p02-link-init.service"
