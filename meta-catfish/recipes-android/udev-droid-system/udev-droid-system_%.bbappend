FILESEXTRAPATHS:prepend:catfish := "${THISDIR}/files:"
SRC_URI:append:catfish = " file://999-catshark-radio.rules"

do_install:append:catfish() {
    install -m 0644 ${UNPACKDIR}/999-catshark-radio.rules ${D}${nonarch_base_libdir}/udev/rules.d/
}
