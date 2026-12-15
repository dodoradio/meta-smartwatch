/* SPDX-License-Identifier: MIT */
#ifndef TEST_DRIVER_H
#define TEST_DRIVER_H
struct euicc_driver { int type; const char *name; int (*init)(void *); int (*main)(void *, int, char **); void (*fini)(void *); };
#define DRIVER_APDU 0
#define DRIVER_INTERFACE const struct euicc_driver driver_if
#endif
