# SPDX-License-Identifier: MIT
# From meta-openembedded, meta-multimedia/recipes-multimedia/aravis/aravis_0.8.31.bb (MIT licence of that layer),
# changed for this project by ANADOLOGIC: shorter description, no optional parts by default (PACKAGECONFIG).
SUMMARY = "A vision library for genicam based cameras"
DESCRIPTION = "Aravis is a glib/gobject based library for video acquisition using Genicam cameras."
HOMEPAGE = "https://github.com/AravisProject/aravis"
LICENSE = "LGPL-2.1-only"
LIC_FILES_CHKSUM = "file://COPYING;md5=4fbd65380cdd255951079008b364516c"

DEPENDS += "glib-2.0 glib-2.0-native libxml2 zlib"

SRC_URI = "https://github.com/AravisProject/aravis/releases/download/${PV}/${BPN}-${PV}.tar.xz"
SRC_URI[sha256sum] = "9c4ebe6273ed3abe466cb6ed8fa5c132bdd7e9a9298ca43fa0212c4311a084da"

EXTRA_OEMESON += "-Dtests=false"

GIR_MESON_ENABLE_FLAG = 'enabled'
GIR_MESON_DISABLE_FLAG = 'disabled'
GIDOCGEN_MESON_OPTION = "documentation"
GIDOCGEN_MESON_ENABLE_FLAG = "enabled"
GIDOCGEN_MESON_DISABLE_FLAG = "disabled"

inherit meson pkgconfig gi-docgen gobject-introspection

# Library and command-line tools only (GigE Vision): the Node A transmitter links libaravis-0.8.
# The GStreamer plugin, USB3 Vision and the GTK viewer are optional. The recipe lives in the product
# layer, so the PetaLinux projects and the Yocto build get it.
PACKAGECONFIG ?= ""
PACKAGECONFIG[gstreamer] = "-Dgst-plugin=enabled, -Dgst-plugin=disabled,gstreamer1.0 gstreamer1.0-plugins-base,"
PACKAGECONFIG[usb] = "-Dusb=enabled, -Dusb=disabled, libusb1,"
PACKAGECONFIG[viewer] = "-Dviewer=enabled, -Dviewer=disabled, gtk+3 gstreamer1.0-plugins-base,"

FILES:${PN} += "\
    ${datadir} \
    ${libdir}/gstreamer-1.0/libgstaravis*.so \
"
