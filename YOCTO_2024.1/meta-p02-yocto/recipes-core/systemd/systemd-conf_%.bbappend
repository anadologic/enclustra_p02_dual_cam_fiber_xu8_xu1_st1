# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# Static address of the PC port (the same files as PetaLinux configs/systemd-conf): 192.168.2.11/24
# on Node A, 192.168.2.10/24 on Node B. The camera ports are set by p02-network (layers/meta-p02).
P02_NODE = "nodeb"
P02_NODE:refdes-xu8-st1 = "nodea"
FILESEXTRAPATHS:prepend := "${THISDIR}/files/${P02_NODE}:"
