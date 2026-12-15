/* SPDX-License-Identifier: MIT */
#ifndef TEST_EUICC_INTERFACE_H
#define TEST_EUICC_INTERFACE_H
#include <stdint.h>
struct euicc_ctx { int unused; };
struct euicc_apdu_interface {
 int (*connect)(struct euicc_ctx *);
 void (*disconnect)(struct euicc_ctx *);
 int (*logic_channel_open)(struct euicc_ctx *, const uint8_t *, uint8_t);
 void (*logic_channel_close)(struct euicc_ctx *, uint8_t);
 int (*transmit)(struct euicc_ctx *, uint8_t **, uint32_t *, const uint8_t *, uint32_t);
};
#endif
