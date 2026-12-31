/* SPDX-License-Identifier: MIT
 *
 * Wi-Fi station: credential storage, association, address tracking and the
 * SSID scan used by the on screen picker.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_event.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/wifi_mgmt.h>

#include "fridge.h"
#include "wifi.h"

LOG_MODULE_REGISTER(wifi, LOG_LEVEL_INF);

#define WIFI_CRED_PATH "/lfs1/wifi.txt"

static char ssid[33];
static char psk[65];
static bool wifi_connected;
static bool have_ip;
static char ip_text[16] = "0.0.0.0";

static struct net_mgmt_event_callback wifi_cb;
static struct net_mgmt_event_callback ipv4_cb;
static struct net_mgmt_event_callback scan_cb;

/* Association is retried on a timer: at boot the network stack may not be
 * ready yet, and an access point can simply be out of range for a while.
 */
#define WIFI_RETRY_MS 10000
#define WIFI_RETRY_FAST_MS 3000

static struct k_work_delayable connect_work;

/* --- scan ---------------------------------------------------------------- */

#define SCAN_MAX 12

struct scan_entry {
	char ssid[33];
	int8_t rssi;
};

static struct scan_entry scan_list[SCAN_MAX];
static int scan_count;
static bool scan_running;

void wifi_credentials(char *out_ssid, size_t ssid_len,
			     char *out_psk, size_t psk_len)
{
	strncpy(out_ssid, ssid, ssid_len - 1);
	out_ssid[ssid_len - 1] = '\0';
	strncpy(out_psk, psk, psk_len - 1);
	out_psk[psk_len - 1] = '\0';
}

/* ------------------------------------------------------------------------- */

static void credentials_load(void)
{
	struct fs_file_t file;
	char buf[128];
	ssize_t len;
	char *nl;

	ssid[0] = '\0';
	psk[0] = '\0';

	fs_file_t_init(&file);
	if (fs_open(&file, WIFI_CRED_PATH, FS_O_READ) < 0) {
		return;
	}
	len = fs_read(&file, buf, sizeof(buf) - 1);
	(void)fs_close(&file);
	if (len <= 0) {
		return;
	}
	buf[len] = '\0';

	nl = strchr(buf, '\n');
	if (nl == NULL) {
		return;
	}
	*nl = '\0';
	strncpy(ssid, buf, sizeof(ssid) - 1);
	strncpy(psk, nl + 1, sizeof(psk) - 1);

	nl = strchr(psk, '\n');
	if (nl != NULL) {
		*nl = '\0';
	}
}

static int credentials_save(const char *new_ssid, const char *new_psk)
{
	struct fs_file_t file;
	char buf[128];
	int len;
	int rc;

	len = snprintk(buf, sizeof(buf), "%s\n%s\n", new_ssid, new_psk);
	if (len < 0 || len >= (int)sizeof(buf)) {
		return -ENOMEM;
	}

	fs_file_t_init(&file);
	rc = fs_open(&file, WIFI_CRED_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (rc < 0) {
		return rc;
	}
	rc = fs_write(&file, buf, len);
	if (rc >= 0) {
		rc = fs_sync(&file);
	}
	(void)fs_close(&file);
	return rc < 0 ? rc : 0;
}

/* ------------------------------------------------------------------------- */

static void wifi_event_handler(struct net_mgmt_event_callback *cb, uint64_t event,
			       struct net_if *iface)
{
	ARG_UNUSED(iface);

	if (event == NET_EVENT_WIFI_CONNECT_RESULT) {
		const struct wifi_status *status = (const struct wifi_status *)cb->info;

		if (status != NULL && status->status == 0) {
			wifi_connected = true;
			LOG_INF("wifi connected to \"%s\"", ssid);
		} else {
			wifi_connected = false;
			LOG_WRN("wifi connect failed (%d), retrying",
				status != NULL ? status->status : -1);
			(void)k_work_reschedule(&connect_work, K_MSEC(WIFI_RETRY_FAST_MS));
		}
	} else if (event == NET_EVENT_WIFI_DISCONNECT_RESULT) {
		wifi_connected = false;
		have_ip = false;
		strcpy(ip_text, "0.0.0.0");
		LOG_WRN("wifi disconnected, retrying");
		(void)k_work_reschedule(&connect_work, K_MSEC(WIFI_RETRY_FAST_MS));
	}
}

static void ipv4_event_handler(struct net_mgmt_event_callback *cb, uint64_t event,
			       struct net_if *iface)
{
	struct net_if_ipv4 *ipv4;

	ARG_UNUSED(cb);

	if (event != NET_EVENT_IPV4_ADDR_ADD || iface->config.ip.ipv4 == NULL) {
		return;
	}

	ipv4 = iface->config.ip.ipv4;
	(void)net_addr_ntop(AF_INET, &ipv4->unicast[0].ipv4.address.in_addr,
			    ip_text, sizeof(ip_text));
	have_ip = true;
	LOG_INF("ipv4 address: %s", ip_text);
}

static int wifi_connect(const char *new_ssid, const char *new_psk)
{
	struct net_if *iface = net_if_get_default();
	struct wifi_connect_req_params params;
	size_t ssid_len = strlen(new_ssid);
	size_t psk_len = strlen(new_psk);

	if (iface == NULL) {
		return -ENODEV;
	}
	if (ssid_len == 0 || ssid_len > 32 || psk_len > 64) {
		return -EINVAL;
	}

	memset(&params, 0, sizeof(params));
	params.ssid = (const uint8_t *)new_ssid;
	params.ssid_length = (uint8_t)ssid_len;
	params.psk = (const uint8_t *)new_psk;
	params.psk_length = (uint8_t)psk_len;
	params.security = psk_len > 0 ? WIFI_SECURITY_TYPE_PSK : WIFI_SECURITY_TYPE_NONE;
	params.band = WIFI_FREQ_BAND_2_4_GHZ;
	params.channel = WIFI_CHANNEL_ANY;
	params.timeout = 30;

	return net_mgmt(NET_REQUEST_WIFI_CONNECT, iface, &params, sizeof(params));
}

/* One connection attempt; reschedules itself while there is still work to do.
 * The slow heartbeat covers the cases where no event ever arrives (access
 * point out of range, driver busy, connect timeout).
 */
static void connect_work_handler(struct k_work *work)
{
	int rc;

	ARG_UNUSED(work);

	if (wifi_connected || ssid[0] == '\0') {
		return;
	}

	rc = wifi_connect(ssid, psk);
	if (rc < 0 && rc != -EALREADY) {
		LOG_WRN("wifi connect request failed (%d), retrying", rc);
	}

	(void)k_work_reschedule(&connect_work, K_MSEC(WIFI_RETRY_MS));
}

void wifi_apply(const char *new_ssid, const char *new_psk)
{
	strncpy(ssid, new_ssid, sizeof(ssid) - 1);
	strncpy(psk, new_psk, sizeof(psk) - 1);

	(void)credentials_save(ssid, psk);

	wifi_connected = false;
	have_ip = false;
	strcpy(ip_text, "0.0.0.0");

	(void)k_work_reschedule(&connect_work, K_NO_WAIT);
}

const char *wifi_ip(void)
{
	return have_ip ? ip_text : NULL;
}

bool wifi_is_connected(void)
{
	return wifi_connected && have_ip;
}

bool wifi_has_credentials(void)
{
	return ssid[0] != '\0';
}

/* Credentials exist but there is no link yet: association in progress or the
 * retry timer is waiting for the access point to come back.
 */
bool wifi_is_connecting(void)
{
	return ssid[0] != '\0' && !wifi_connected;
}

int wifi_scan_count(void)
{
	return scan_count;
}

const char *wifi_scan_ssid(int index)
{
	if (index < 0 || index >= scan_count) {
		return NULL;
	}
	return scan_list[index].ssid;
}

int wifi_scan_rssi(int index)
{
	if (index < 0 || index >= scan_count) {
		return 0;
	}
	return scan_list[index].rssi;
}

bool wifi_scan_busy(void)
{
	return scan_running;
}

void wifi_scan_start(void)
{
	struct net_if *iface = net_if_get_default();

	if (iface == NULL || scan_running) {
		return;
	}
	scan_count = 0;
	scan_running = true;
	if (net_mgmt(NET_REQUEST_WIFI_SCAN, iface, NULL, 0) < 0) {
		scan_running = false;
		LOG_ERR("scan request failed");
	}
}

static void scan_event_handler(struct net_mgmt_event_callback *cb, uint64_t event,
			       struct net_if *iface)
{
	ARG_UNUSED(iface);

	if (event == NET_EVENT_WIFI_SCAN_DONE) {
		scan_running = false;
		LOG_INF("scan finished, %d networks", scan_count);
		return;
	}
	if (event != NET_EVENT_WIFI_SCAN_RESULT || cb->info == NULL) {
		return;
	}

	const struct wifi_scan_result *res = cb->info;
	char name[33];
	int len = MIN(res->ssid_length, 32);

	if (len == 0) {
		return;
	}
	/* Some drivers repeat one network per BSSID; keep the list readable. */
	memcpy(name, res->ssid, len);
	name[len] = '\0';

	for (int i = 0; i < scan_count; i++) {
		if (!strcmp(scan_list[i].ssid, name)) {
			if (res->rssi > scan_list[i].rssi) {
				scan_list[i].rssi = res->rssi;
			}
			return;
		}
	}

	if (scan_count >= SCAN_MAX) {
		return;
	}
	strncpy(scan_list[scan_count].ssid, name, sizeof(scan_list[0].ssid) - 1);
	scan_list[scan_count].rssi = res->rssi;
	scan_count++;
}

void wifi_start(void)
{
	credentials_load();

	net_mgmt_init_event_callback(&wifi_cb, wifi_event_handler,
				     NET_EVENT_WIFI_CONNECT_RESULT |
					     NET_EVENT_WIFI_DISCONNECT_RESULT);
	net_mgmt_add_event_callback(&wifi_cb);

	net_mgmt_init_event_callback(&scan_cb, scan_event_handler,
				     NET_EVENT_WIFI_SCAN_RESULT | NET_EVENT_WIFI_SCAN_DONE);
	net_mgmt_add_event_callback(&scan_cb);

	net_mgmt_init_event_callback(&ipv4_cb, ipv4_event_handler, NET_EVENT_IPV4_ADDR_ADD);
	net_mgmt_add_event_callback(&ipv4_cb);

	k_work_init_delayable(&connect_work, connect_work_handler);

	if (ssid[0] != '\0') {
		/* Give the network stack a moment to come up, then let the timer
		 * keep trying until we are associated.
		 */
		(void)k_work_reschedule(&connect_work, K_MSEC(500));
	} else {
		LOG_INF("no wifi credentials yet, use the on screen keyboard");
	}
}