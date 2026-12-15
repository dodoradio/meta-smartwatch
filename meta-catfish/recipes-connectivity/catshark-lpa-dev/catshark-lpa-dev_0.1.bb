SUMMARY = "Experimental Catshark vendor LPA HTTPS bridge"
PR = "r4"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"
SRC_URI = "file://catshark-lpa-dev.c file://catshark-lpa-mock.c file://lpa-http.c file://lpa-http.h file://lpa-wire.c file://lpa-wire.h file://lpa-download.c file://lpa-download.h"
S = "${UNPACKDIR}"

inherit pkgconfig

DEPENDS = "libgbinder glib-2.0 curl"
RDEPENDS:${PN} += "ca-certificates"
COMPATIBLE_MACHINE = "catfish"

do_compile() {
    dev_pkg_flags=$(pkg-config --cflags --libs libgbinder glib-2.0 libcurl) || bbfatal "Cannot resolve bridge dependencies"
    ${CC} ${CFLAGS} ${CPPFLAGS} -Wall -Wextra -Werror \
        ${S}/catshark-lpa-dev.c ${S}/lpa-http.c ${S}/lpa-wire.c ${S}/lpa-download.c \
        -o ${B}/catshark-lpa-dev $dev_pkg_flags ${LDFLAGS}
    ${CC} ${CFLAGS} ${CPPFLAGS} -Wall -Wextra -Werror \
        ${S}/catshark-lpa-mock.c ${S}/lpa-wire.c ${S}/lpa-http.c \
        -o ${B}/catshark-lpa-mock $dev_pkg_flags ${LDFLAGS}
}

do_install() {
    install -d ${D}${bindir}
    install -m 0755 ${B}/catshark-lpa-dev ${D}${bindir}/
    install -m 0755 ${B}/catshark-lpa-mock ${D}${bindir}/
}
