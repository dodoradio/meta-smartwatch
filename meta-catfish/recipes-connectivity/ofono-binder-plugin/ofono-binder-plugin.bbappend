FILESEXTRAPATHS:prepend:catfish := "${THISDIR}/files:"
SRC_URI:append:catfish = " file://binder.conf"

do_install:append:catfish() {
    install -d ${D}${sysconfdir}/ofono
    install -m 0644 ${UNPACKDIR}/binder.conf ${D}${sysconfdir}/ofono/binder.conf
}
