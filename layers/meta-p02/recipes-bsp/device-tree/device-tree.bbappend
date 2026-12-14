# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
# Device-tree additions (both nodes): PL blocks driven from user space (p02-link.dtsi) and
# the kernel command line (p02-bootargs.dtsi). meta-enclustra-baseboard supplies the system-user.dtsi
# that is used and adds its includes to it in do_configure; these files are added the same way, at
# the end.
FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

SRC_URI:append = " file://p02-link.dtsi file://p02-bootargs.dtsi"
do_configure:append() {
    echo "#include \"p02-link.dtsi\"" >> ../system-user.dtsi
    echo "#include \"p02-bootargs.dtsi\"" >> ../system-user.dtsi
}
