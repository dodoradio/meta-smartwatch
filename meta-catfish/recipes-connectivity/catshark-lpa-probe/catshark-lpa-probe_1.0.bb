SUMMARY = "Read-only Catshark vendor LPA diagnostic"
PR = "r1"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"
SRC_URI = "file://catshark-lpa-probe.c"
S = "${UNPACKDIR}"

inherit pkgconfig

DEPENDS = "libgbinder glib-2.0"
COMPATIBLE_MACHINE = "catfish"

do_compile() {
    probe_pkg_flags=$(pkg-config --cflags --libs libgbinder glib-2.0) || bbfatal "Cannot resolve probe dependencies"
    ${CC} ${CFLAGS} ${CPPFLAGS} ${S}/catshark-lpa-probe.c -o ${B}/catshark-lpa-probe \
        $probe_pkg_flags ${LDFLAGS}
}

do_install() {
    install -d ${D}${bindir}
    install -m 0755 ${B}/catshark-lpa-probe ${D}${bindir}/
}
