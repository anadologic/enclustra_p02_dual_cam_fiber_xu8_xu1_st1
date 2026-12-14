# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
SUMMARY = "Network settings of both nodes"
DESCRIPTION = "systemd-networkd files for eth0 / eth1 of Node A (two camera ports, one shared \
with the PC) and Node B (eth1 = PC, eth0 unused), and larger socket receive buffers for the GigE \
Vision streams. The node is chosen with the machine override refdes-xu8-st1 (Node A: set by the \
Enclustra machine file, which the PetaLinux machine refdes-xu8-st1-xczu4cg requires through \
CONFIG_YOCTO_INCLUDE_MACHINE_NAME, and by the Yocto machine of the same name); every other \
machine is Node B."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

P02_NODE = "nodeb"
P02_NODE:refdes-xu8-st1 = "nodea"

FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI = "file://${P02_NODE} file://70-p02-net.conf"
S = "${WORKDIR}"

PACKAGE_ARCH = "${MACHINE_ARCH}"

do_install() {
    install -d ${D}${systemd_unitdir}/network ${D}${sysconfdir}/sysctl.d
    install -m 0644 ${S}/${P02_NODE}/*.network ${D}${systemd_unitdir}/network/
    install -m 0644 ${S}/70-p02-net.conf ${D}${sysconfdir}/sysctl.d/
}

FILES:${PN} = "${systemd_unitdir}/network ${sysconfdir}/sysctl.d"
