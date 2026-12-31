/* SPDX-License-Identifier: MIT
 *
 * Wi-Fi station, credentials and network scan.
 */

#ifndef WIFI_H_
#define WIFI_H_

#include <stdbool.h>
#include <stddef.h>

void wifi_start(void);
void wifi_apply(const char *ssid, const char *psk);
void wifi_credentials(char *ssid, size_t ssid_len, char *psk, size_t psk_len);
const char *wifi_ip(void);
bool wifi_is_connected(void);
bool wifi_has_credentials(void);
bool wifi_is_connecting(void);

void wifi_scan_start(void);
int wifi_scan_count(void);
const char *wifi_scan_ssid(int index);
int wifi_scan_rssi(int index);
bool wifi_scan_busy(void);

#endif /* WIFI_H_ */