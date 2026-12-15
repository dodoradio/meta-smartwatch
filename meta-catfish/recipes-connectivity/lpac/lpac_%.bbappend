FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

PR = "r1"
SRC_URI += "file://0001-Add-opt-in-Catshark-driver.patch \
            file://catshark.c \
            file://catshark-codec.h \
            file://catshark-lpac"
EXTRA_OECMAKE += "-DLPAC_WITH_APDU_CATSHARK=ON"

do_configure:prepend() {
    install -m 0644 ${UNPACKDIR}/catshark.c ${S}/driver/apdu/catshark.c
    install -m 0644 ${UNPACKDIR}/catshark-codec.h ${S}/driver/apdu/catshark-codec.h
}

do_install:append() {
    install -d ${D}${bindir}
    install -m 0755 ${UNPACKDIR}/catshark-lpac ${D}${bindir}/catshark-lpac
}

PACKAGES =+ "${PN}-catshark"
FILES:${PN}-catshark = "${bindir}/catshark-lpac ${libdir}/lpac/driver/driver_apdu_catshark.so"
RDEPENDS:${PN}-catshark = "${PN} python3-core python3-fcntl python3-json"
