/* SPDX-License-Identifier: MIT */

#ifndef OTA_SERIAL_H_
#define OTA_SERIAL_H_

#include <stddef.h>

void ota_serial_start(void);

/* Queue a raw image of `size` bytes to be read from the console UART. */
int ota_serial_request(size_t size);

#endif /* OTA_SERIAL_H_ */