/* SPDX-License-Identifier: MIT
 *
 * Minimal HTTP server for the dashboard and the REST API.  Written directly on
 * the socket API: one page, a handful of endpoints, no extra subsystems.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <zephyr/dfu/flash_img.h>
#include <zephyr/devicetree/fixed-partitions.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>

#include "fridge.h"
#include "fridge_api.h"
#include "history.h"

#ifndef FRIDGE_BUILD_ID
#define FRIDGE_BUILD_ID "unknown"
#endif
#include "httpd.h"
#include "web_page.h"
#include "wifi.h"

LOG_MODULE_REGISTER(httpd, LOG_LEVEL_INF);

#define HTTP_PORT 80
#define HTTP_STACK_SIZE 3072
#define HTTP_PRIORITY 7
#define HTTP_HEADER_TIMEOUT_MS 5000
#define HTTP_IO_TIMEOUT_MS 5000
#define HTTP_OTA_TIMEOUT_MS 30000

static char json_buf[700];
static char hdr_buf[192];

static bool httpd_listening;
static int httpd_err;

bool httpd_is_listening(void)
{
	return httpd_listening;
}

int httpd_last_error(void)
{
	return httpd_err;
}

/* One client must never hold the only HTTP worker indefinitely. Use a fixed
 * deadline for headers, and an inactivity deadline for streaming transfers.
 */
static ssize_t recv_until(int fd, char *data, size_t len, int64_t deadline)
{
	while (true) {
		int64_t remaining = deadline - k_uptime_get();
		struct zsock_pollfd pfd = { .fd = fd, .events = ZSOCK_POLLIN };
		int rc;

		if (remaining <= 0) {
			errno = ETIMEDOUT;
			return -1;
		}
		rc = zsock_poll(&pfd, 1, (int)remaining);
		if (rc == 0) {
			errno = ETIMEDOUT;
			return -1;
		}
		if (rc < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		ssize_t got = zsock_recv(fd, data, len, ZSOCK_MSG_DONTWAIT);

		if (got < 0 && (errno == EAGAIN || errno == EINTR)) {
			continue;
		}
		return got;
	}
}

/* Nonblocking writes also bound the time spent inside zsock_send(), not only
 * the delay between retries. Return failure so a history dump stops at once.
 */
static bool send_all(int fd, const char *data, size_t len)
{
	int64_t deadline = k_uptime_get() + HTTP_IO_TIMEOUT_MS;

	while (len > 0) {
		size_t chunk = MIN(len, 512);
		ssize_t sent = zsock_send(fd, data, chunk, ZSOCK_MSG_DONTWAIT);

		if (sent > 0) {
			data += sent;
			len -= (size_t)sent;
			deadline = k_uptime_get() + HTTP_IO_TIMEOUT_MS;
			continue;
		}
		if (sent < 0 && (errno == EAGAIN || errno == ENOMEM ||
				 errno == ENOBUFS || errno == EINTR)) {
			if (k_uptime_get() >= deadline) {
				LOG_ERR("http send stalled, %u bytes left, errno %d",
					(unsigned int)len, errno);
				return false;
			}
			k_sleep(K_MSEC(10));
			continue;
		}
		LOG_ERR("http send failed: %d", errno);
		return false;
	}
	return true;
}

static void respond(int fd, const char *status, const char *type,
		    const char *body, size_t body_len)
{
	int len = snprintk(hdr_buf, sizeof(hdr_buf),
			   "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
			   "Connection: close\r\nCache-Control: no-store\r\n\r\n",
			   status, type, (unsigned int)body_len);

	if (len < 0 || len >= (int)sizeof(hdr_buf)) {
		return;
	}
	if (send_all(fd, hdr_buf, (size_t)len)) {
		(void)send_all(fd, body, body_len);
	}
}

static void build_json(void)
{
	struct fridge_snapshot snap;

	fridge_snapshot_get(&snap);
	snprintk(json_buf, sizeof(json_buf),
		 "{\"t\":%d,\"h\":%d,\"r\":%d,\"rv\":%d,\"sp\":%d,\"d\":%d,"
		 "\"on\":%d,\"man\":%d,\"en\":%d,\"p\":%u,\"ok\":%d,"
		 "\"wifi\":\"%s\",\"ip\":\"%s\",\"build\":\"%s\","
		 "\"ct\":%d,\"ch\":%d,\"cv\":%d,\"ce\":%u,\"et\":%d,\"ev\":%d,\"ee\":%u,"
		 "\"ecfg\":\"%s\",\"hy\":%d,\"mon\":%u,\"moff\":%u,\"gm\":%d,"
		 "\"rot\":%d,\"auto\":%d,\"algo\":%d,\"eon\":%d,\"eoff\":%d,\"asp\":%d,"
		 "\"cr\":%d,\"crv\":%d,\"er\":%d,\"erv\":%d,\"mcu\":%d,\"mcuv\":%d}",
		 (int)snap.temp_c10, (int)snap.hum_x10, (int)snap.rate_c10_h,
		 snap.rate_valid ? 1 : 0, (int)snap.setpoint_c10,
		 (int)(snap.temp_c10 - snap.setpoint_c10),
		 snap.relay_on ? 1 : 0, snap.relay_auto ? 0 : 1,
		 snap.enabled ? 1 : 0, snap.protection_s, snap.sensor_ok ? 1 : 0,
		 wifi_is_connected() ? "ok" : "off",
		 wifi_ip() != NULL ? wifi_ip() : "0.0.0.0", FRIDGE_BUILD_ID,
		 (int)snap.cold_c10, (int)snap.cold_hum_x10,
		 snap.cold_valid ? 1 : 0, control_cold_fail_count(),
		 (int)snap.evap_c10, snap.evap_valid ? 1 : 0, control_evap_fail_count(),
		 control_evap_config(), (int)snap.hyst_c10,
		 (unsigned int)snap.min_on_s, (unsigned int)snap.min_off_s,
		 (int)snap.graph_min, (int)snap.rotation, snap.relay_auto ? 1 : 0,
		 (int)snap.ctrl_algo, (int)snap.evap_on_c10, (int)snap.evap_off_c10,
		 (int)snap.air_sp_c10, (int)snap.cold_rate_c10_h, snap.cold_rate_valid ? 1 : 0,
		 (int)snap.evap_rate_c10_h, snap.evap_rate_valid ? 1 : 0,
		 (int)snap.mcu_c10, snap.mcu_valid ? 1 : 0);
}

static void build_scan_json(void)
{
	int pos = snprintk(json_buf, sizeof(json_buf), "{\"busy\":%d,\"nets\":[",
			     wifi_scan_busy() ? 1 : 0);

	if (pos < 0) {
		return;
	}

	for (int i = 0; i < wifi_scan_count() && pos < (int)sizeof(json_buf) - 48; i++) {
		pos += snprintk(json_buf + pos, sizeof(json_buf) - pos,
				 "%s{\"s\":\"%s\",\"r\":%d}", i > 0 ? "," : "",
				 wifi_scan_ssid(i), wifi_scan_rssi(i));
		if (pos < 0 || pos >= (int)sizeof(json_buf)) {
			return;
		}
	}
	(void)snprintk(json_buf + pos, sizeof(json_buf) - pos, "]}");
}

/* URL decoding for form bodies: "+" and %XX. */
static void url_decode(char *s)
{
	char *out = s;

	while (*s != '\0') {
		if (*s == '+') {
			*out++ = ' ';
			s++;
		} else if (*s == '%' && s[1] != '\0' && s[2] != '\0') {
			char hex[3] = { s[1], s[2], 0 };

			*out++ = (char)strtol(hex, NULL, 16);
			s += 3;
		} else {
			*out++ = *s++;
		}
	}
	*out = '\0';
}

static void api_set(int fd, char *body)
{
	char reply[24];
	char *eq = strchr(body, '=');

	if (eq == NULL) {
		respond(fd, "400 Bad Request", "text/plain", "bad request", 11);
		return;
	}
	*eq = '\0';
	url_decode(eq + 1);

	int rc;

	if (!strcmp(body, "setpoint+") || !strcmp(body, "setpoint-")) {
		struct fridge_snapshot snap;
		char value[12];

		fridge_snapshot_get(&snap);
		snprintk(value, sizeof(value), "%d",
			 (int)(snap.setpoint_c10 + (!strcmp(body, "setpoint+") ? 5 : -5)));
		rc = fridge_set_value("setpoint-tenths", value);
	} else {
		rc = fridge_set_value(body, eq + 1);
	}

	if (rc == 0) {
		(void)fridge_save_config();
		fridge_request_redraw();
		strcpy(reply, "ok");
	} else {
		snprintk(reply, sizeof(reply), "error %d", rc);
	}
	respond(fd, "200 OK", "text/plain", reply, strlen(reply));
}

static void api_wifi(int fd, char *body)
{
	char *sep = NULL;
	char *ssid_arg = NULL;
	char *pass_arg = NULL;

	for (char *tok = strtok_r(body, "&", &sep); tok != NULL;
	     tok = strtok_r(NULL, "&", &sep)) {
		if (!strncmp(tok, "ssid=", 5)) {
			ssid_arg = tok + 5;
		} else if (!strncmp(tok, "pass=", 5)) {
			pass_arg = tok + 5;
		}
	}

	if (ssid_arg == NULL || ssid_arg[0] == '\0') {
		respond(fd, "400 Bad Request", "text/plain", "no ssid", 7);
		return;
	}

	url_decode(ssid_arg);
	if (pass_arg != NULL) {
		url_decode(pass_arg);
	}
	wifi_apply(ssid_arg, pass_arg != NULL ? pass_arg : "");
	respond(fd, "200 OK", "text/plain", "ok", 2);
}

/* ------------------------------------------------------------------------- */
/* firmware upload                                                           */
/* ------------------------------------------------------------------------- */

static struct flash_img_context ota_ctx;
static char ota_chunk[1024];

/* Streams the request body into slot 1 and asks MCUboot to try it next boot.
 * An image that does not confirm itself is rolled back by the bootloader.
 */
static void handle_ota(int fd, char *headers, size_t total, size_t body_off,
			   const char *path_size, long content_length)
{
	size_t received = total > body_off ? total - body_off : 0;
	size_t area_size = PARTITION_SIZE(slot1_partition);
	long length = content_length;
	int rc;
	char msg[32];

	/* Prefer the explicit /api/ota/<bytes> form for clients which put the
	 * image length in the URL. The body is raw binary,
	 * not HTTP chunked encoding. Otherwise use the parsed Content-Length.
	 */
	if (path_size != NULL && path_size[0] == '/') {
		length = strtol(path_size + 1, NULL, 10);
	}

	if (length <= 0) {
		respond(fd, "411 Length Required", "text/plain", "no length", 9);
		return;
	}
	if (length <= 0 || (size_t)length > area_size) {
		LOG_ERR("ota: bad length %ld (slot %u)", length, (unsigned int)area_size);
		respond(fd, "413 Payload Too Large", "text/plain", "too large", 9);
		return;
	}

	if (flash_img_init_id(&ota_ctx, PARTITION_ID(slot1_partition)) < 0) {
		respond(fd, "500 Internal Error", "text/plain", "flash init", 10);
		return;
	}

	LOG_INF("ota: receiving %ld bytes", length);

	if (received > 0) {
		size_t first = MIN(received, (size_t)length);

		if (flash_img_buffered_write(&ota_ctx, (const uint8_t *)headers + body_off,
					     first, false) < 0) {
			goto fail;
		}
		received = first;
	}

	while (received < (size_t)length) {
		size_t want = MIN(sizeof(ota_chunk), (size_t)length - received);
		ssize_t got = recv_until(fd, ota_chunk, want,
					 k_uptime_get() + HTTP_OTA_TIMEOUT_MS);

		if (got <= 0) {
			LOG_ERR("ota: connection dropped at %u/%ld", (unsigned)received, length);
			goto fail;
		}
		if (flash_img_buffered_write(&ota_ctx, ota_chunk, (size_t)got, false) < 0) {
			goto fail;
		}
		received += (size_t)got;
	}

	if (flash_img_buffered_write(&ota_ctx, NULL, 0, true) < 0) {
		goto fail;
	}

	LOG_INF("ota: %u bytes written, requesting upgrade", (unsigned)received);

	/* Writing the trailer can fail (flash busy, bad area); without the magic
	 * MCUboot silently boots the old slot, so check the result and retry.
	 */
	rc = boot_request_upgrade(BOOT_UPGRADE_TEST);
	if (rc < 0) {
		LOG_WRN("ota: request upgrade failed (%d), retrying", rc);
		k_msleep(50);
		rc = boot_request_upgrade(BOOT_UPGRADE_TEST);
	}
	if (rc < 0) {
		LOG_ERR("ota: cannot request upgrade (%d)", rc);
		respond(fd, "500 Internal Error", "text/plain",
			"upgrade request failed", 22);
		return;
	}

	snprintk(msg, sizeof(msg), "ok, rebooting (req %d)", rc);
	respond(fd, "200 OK", "text/plain", msg, strlen(msg));
	k_sleep(K_MSEC(500));
	sys_reboot(SYS_REBOOT_COLD);
	return;
fail:
	LOG_ERR("ota: write failed");
	respond(fd, "500 Internal Error", "text/plain", "write failed", 12);
}

/* Binary dump of one history ring:
 *   16 byte header (magic, ring, record size, period, count, reserved)
 *   followed by `count` records, oldest first.
 */
struct hist_hdr {
	char magic[4];
	uint8_t ring;
	uint8_t rec_size;
	uint16_t period_s;
	uint32_t count;
	uint32_t reserved;
} __packed;

static void handle_hist(int fd, const char *path)
{
	static struct hist_rec batch[32];
	const bool fast = (strstr(path, "fast") != NULL);
	const size_t count = history_count(fast);
	struct hist_hdr hdr;
	char head[160];
	int n;

	memcpy(hdr.magic, "FRH1", 4);
	hdr.ring = fast ? 1 : 0;
	hdr.rec_size = sizeof(struct hist_rec);
	hdr.period_s = history_period_s(fast);
	hdr.count = (uint32_t)count;
	hdr.reserved = 0;

	n = snprintk(head, sizeof(head),
		     "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
		     "Content-Length: %u\r\nConnection: close\r\n"
		     "Cache-Control: no-store\r\n\r\n",
		     (unsigned int)(sizeof(hdr) + count * sizeof(struct hist_rec)));
	if (!send_all(fd, head, (size_t)n) ||
	    !send_all(fd, (const char *)&hdr, sizeof(hdr))) {
		return;
	}

	for (size_t i = 0; i < count;) {
		size_t batch_len = MIN(sizeof(batch) / sizeof(batch[0]), count - i);

		for (size_t k = 0; k < batch_len; k++) {
			(void)history_get(fast, i + k, &batch[k]);
		}
		if (!send_all(fd, (const char *)batch,
			      batch_len * sizeof(struct hist_rec))) {
			return;
		}
		i += batch_len;
	}

	LOG_INF("hist: sent %u %s records", (unsigned int)count, fast ? "fast" : "slow");
}

/* Parse before inserting NULs into the request line, which would otherwise
 * hide all headers from strstr(). HTTP field names are case insensitive.
 */
static long request_content_length(const char *request)
{
	const char *line = strstr(request, "\r\n");
	long length = 0;
	bool found = false;

	while (line != NULL && line[2] != '\0') {
		line += 2;
		if (!strncasecmp(line, "Transfer-Encoding:", 18)) {
			return -1; /* Only raw bodies are supported. */
		}
		if (!strncasecmp(line, "Content-Length:", 15)) {
			char *end;
			const char *value = line + 15;

			while (*value == ' ' || *value == '\t') {
				value++;
			}
			if (found || *value < '0' || *value > '9') {
				return -1;
			}
			errno = 0;
			length = strtol(value, &end, 10);
			while (*end == ' ' || *end == '\t') {
				end++;
			}
			if (errno == ERANGE || (*end != '\r' && *end != '\0')) {
				return -1;
			}
			found = true;
		}
		line = strstr(line, "\r\n");
	}
	return length;
}

static void handle_client(int fd)
{
	static char req[1536];
	ssize_t n;
	char *method;
	char *path;
	char *body = NULL;
	char *hdr_end;
	char *space;
	size_t body_off = 0;
	int64_t deadline = k_uptime_get() + HTTP_HEADER_TIMEOUT_MS;
	long content_length;

	/* The header block may arrive in more than one segment, so keep reading
	 * until the blank line shows up instead of trusting a single recv().
	 */
	n = 0;
	while (n < (ssize_t)sizeof(req) - 1) {
		ssize_t got = recv_until(fd, req + n, sizeof(req) - 1 - (size_t)n,
					 deadline);

		if (got <= 0) {
			LOG_WRN("http request incomplete: %d", got < 0 ? errno : 0);
			return;
		}
		n += got;
		req[n] = '\0';
		if (strstr(req, "\r\n\r\n") != NULL) {
			break;
		}
	}
	if (n <= 0) {
		return;
	}
	req[n] = '\0';

	/* Split header block from body before parsing the request line, otherwise
	 * the NUL we write between method and path would hide the body.
	 */
	hdr_end = strstr(req, "\r\n\r\n");
	if (hdr_end == NULL) {
		respond(fd, "431 Request Header Fields Too Large", "text/plain",
			"headers too large", 17);
		return;
	}
	if (hdr_end != NULL) {
		body = hdr_end + 4;
		body_off = (size_t)(body - req);
		*hdr_end = '\0';
	}
	content_length = request_content_length(req);
	if (content_length < 0) {
		respond(fd, "400 Bad Request", "text/plain", "invalid body framing", 20);
		return;
	}

	method = req;
	space = strchr(req, ' ');
	if (space == NULL) {
		return;
	}
	*space++ = '\0';
	path = space;
	space = strchr(path, ' ');
	if (space != NULL) {
		*space = '\0';
	}

	/* A browser may send form headers and body in separate TCP packets. */
	if (!strcmp(method, "POST") &&
	    (!strcmp(path, "/api/set") || !strcmp(path, "/api/wifi"))) {
		if ((size_t)content_length >= sizeof(req) - body_off) {
			respond(fd, "413 Payload Too Large", "text/plain", "too large", 9);
			return;
		}
		while ((size_t)n - body_off < (size_t)content_length) {
			ssize_t got = recv_until(fd, req + n,
				body_off + (size_t)content_length - (size_t)n, deadline);

			if (got <= 0) {
				return;
			}
			n += got;
		}
		body[content_length] = '\0';
	}

	if (!strcmp(method, "GET") && !strcmp(path, "/")) {
		respond(fd, "200 OK", "text/html; charset=utf-8",
			web_index_html, strlen(web_index_html));
	} else if (!strcmp(method, "GET") && !strcmp(path, "/api/status")) {
		build_json();
		respond(fd, "200 OK", "application/json", json_buf, strlen(json_buf));
	} else if (!strcmp(method, "GET") && !strcmp(path, "/api/scan")) {
		wifi_scan_start();
		build_scan_json();
		respond(fd, "200 OK", "application/json", json_buf, strlen(json_buf));
	} else if (!strcmp(method, "GET") && !strncmp(path, "/api/hist", 9)) {
		handle_hist(fd, path);
	} else if (!strcmp(method, "POST") && !strncmp(path, "/api/ota", 8)) {
		handle_ota(fd, req, (size_t)n, body_off, path + 8, content_length);
	} else if (!strcmp(method, "POST") && !strcmp(path, "/api/set")) {
		if (body != NULL && *body != '\0') {
			api_set(fd, body);
		} else {
			respond(fd, "400 Bad Request", "text/plain", "no body", 7);
		}
	} else if (!strcmp(method, "POST") && !strcmp(path, "/api/wifi")) {
		if (body != NULL && *body != '\0') {
			api_wifi(fd, body);
		} else {
			respond(fd, "400 Bad Request", "text/plain", "no body", 7);
		}
	} else {
		respond(fd, "404 Not Found", "text/plain", "not found", 9);
	}
}

/* Binding before the interface has an address leaves a socket that never
 * accepts anything, so wait for the address and retry transient failures.
 */
static bool iface_ready(void)
{
	struct net_if *iface = net_if_get_default();

	if (iface == NULL || !net_if_is_up(iface)) {
		return false;
	}
	return net_if_ipv4_get_global_addr(iface, NET_ADDR_ANY_STATE) != NULL;
}

static void http_thread(void *a, void *b, void *c)
{
	int listen_fd = -1;
	struct sockaddr_in addr = {
		.sin_family = AF_INET,
		.sin_port = htons(HTTP_PORT),
		.sin_addr.s_addr = htonl(INADDR_ANY),
	};

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		int opt = 1;

		if (!iface_ready()) {
			k_sleep(K_MSEC(500));
			continue;
		}

		listen_fd = zsock_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (listen_fd < 0) {
			httpd_err = errno;
			k_sleep(K_MSEC(1000));
			continue;
		}

		(void)zsock_setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

		if (zsock_bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
			httpd_err = errno;
			(void)zsock_close(listen_fd);
			k_sleep(K_MSEC(1000));
			continue;
		}
		if (zsock_listen(listen_fd, 2) < 0) {
			httpd_err = errno;
			(void)zsock_close(listen_fd);
			k_sleep(K_MSEC(1000));
			continue;
		}

		httpd_err = 0;
		httpd_listening = true;
		break;
	}

	LOG_INF("http server listening on port %d", HTTP_PORT);

	while (true) {
		int client = zsock_accept(listen_fd, NULL, NULL);

		if (client < 0) {
			k_sleep(K_MSEC(50));
			continue;
		}
		handle_client(client);
		(void)zsock_close(client);
	}
}



K_THREAD_STACK_DEFINE(http_stack, HTTP_STACK_SIZE);
static struct k_thread http_thread_data;

void httpd_start(void)
{
	k_thread_create(&http_thread_data, http_stack, K_THREAD_STACK_SIZEOF(http_stack),
			http_thread, NULL, NULL, NULL, HTTP_PRIORITY, 0, K_NO_WAIT);
	(void)k_thread_name_set(&http_thread_data, "httpd");
}
