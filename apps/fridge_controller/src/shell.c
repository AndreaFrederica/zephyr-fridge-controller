/* SPDX-License-Identifier: MIT
 *
 * Shell commands: fridge status/get/set/save/load/relay/display/rgb/page.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/shell/shell.h>

#include "fridge.h"
#include "httpd.h"
#include "history.h"
#include "ota_serial.h"
#include "wifi.h"



/* ------------------------------------------------------------------------- */

static void shell_print_config(const struct shell *sh)
{
	shell_print(sh, "setpoint=%d.%d C hysteresis=%d.%d C min_on=%u s min_off=%u s "
		    "enabled=%u rotation=%d graph=%d min",
		    state.cfg.setpoint_c10 / 10, abs(state.cfg.setpoint_c10 % 10),
		    state.cfg.hysteresis_c10 / 10, abs(state.cfg.hysteresis_c10 % 10),
		    state.cfg.min_on_s, state.cfg.min_off_s, state.cfg.enabled,
		    state.cfg.rotation, state.cfg.graph_min);
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	char rate[12];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print_config(sh);
	if (state.rate_valid) {
		format_c10(rate, sizeof(rate), state.rate_c10_per_h);
	} else {
		strcpy(rate, "n/a");
	}
	shell_print(sh, "temperature=%d.%d C humidity=%d.%d %% rate=%s C/h sensor=%s "
		    "cold=%d.%d C %d.%d %% cold_ok=%d cold_err=%u evap=%d.%d C evap_ok=%d evap_err=%u (%s) "
		    "sensor_err=%u sensor_last=%d relay=%s "
		    "pin=%d mode=%s protection=%d s ui=%u/%u ms wifi=%s ip=%s page=%s",
		    state.temperature_c10 / 10, abs(state.temperature_c10 % 10),
		    state.humidity_x10 / 10, abs(state.humidity_x10 % 10), rate,
		    state.sensor_valid ? "ok" : "error",
		    state.cold_c10 / 10, abs(state.cold_c10 % 10),
		    state.cold_hum_x10 / 10, abs(state.cold_hum_x10 % 10),
		    state.cold_valid ? 1 : 0, control_cold_fail_count(),
		    state.evap_c10 / 10, abs(state.evap_c10 % 10), state.evap_valid ? 1 : 0,
		    control_evap_fail_count(), control_evap_config(),
		    control_sensor_fail_count(),
		    control_sensor_last_error(), state.relay_on ? "on" : "off",
		    control_relay_level(), state.relay_auto ? "auto" : "manual",
		    protection_remaining_s(), ui_last_frame_ms(), ui_max_frame_ms(),
		    wifi_is_connected() ? "ok" : "off",
		    wifi_ip() != NULL ? wifi_ip() : "-",
		    state.colortest ? "colortest" : (state.settings ? "settings" : "main"));
	return 0;
}

static int cmd_get(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print_config(sh);
	return 0;
}

static int cmd_save(const struct shell *sh, size_t argc, char **argv)
{
	int rc;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	rc = config_save();
	if (rc != 0) {
		shell_print(sh, "save failed: %d", rc);
	} else {
		shell_print(sh, "saved %s", CONFIG_PATH);
	}
	return rc;
}

static int cmd_load(const struct shell *sh, size_t argc, char **argv)
{
	int rc;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	rc = config_load();
	if (rc != 0) {
		shell_print(sh, "load failed: %d", rc);
	} else {
		shell_print(sh, "loaded %s", CONFIG_PATH);
	}
	return rc;
}

static int cmd_set(const struct shell *sh, size_t argc, char **argv)
{
	char *end;
	long long raw;
	struct fridge_config next = state.cfg;
	int32_t c10;

	if (argc != 3) {
		return -EINVAL;
	}

	if (!strcmp(argv[1], "setpoint") || !strcmp(argv[1], "hysteresis")) {
		if (parse_c10(argv[2], &c10) < 0) {
			return -EINVAL;
		}
		if (!strcmp(argv[1], "setpoint")) {
			next.setpoint_c10 = c10;
		} else {
			next.hysteresis_c10 = c10;
		}
	} else {
		raw = strtoll(argv[2], &end, 10);
		if (*end != '\0') {
			return -EINVAL;
		}
		if (!strcmp(argv[1], "min-on")) {
			next.min_on_s = (uint32_t)raw;
		} else if (!strcmp(argv[1], "min-off")) {
			next.min_off_s = (uint32_t)raw;
		} else if (!strcmp(argv[1], "enabled")) {
			next.enabled = (raw != 0);
		} else if (!strcmp(argv[1], "graph")) {
			next.graph_min = (int32_t)raw;
		} else {
			return -EINVAL;
		}
	}

	if (config_validate(&next) < 0) {
		return -ERANGE;
	}
	state.cfg = next;
	shell_print(sh, "updated; use 'fridge save' to persist");
	return 0;
}

static int cmd_relay(const struct shell *sh, size_t argc, char **argv)
{
	if (argc != 2) {
		return -EINVAL;
	}
	if (!strcmp(argv[1], "auto")) {
		state.relay_auto = true;
	} else if (!strcmp(argv[1], "on")) {
		state.relay_auto = false;
		relay_set(true);
	} else if (!strcmp(argv[1], "off")) {
		state.relay_auto = false;
		relay_set(false);
	} else {
		return -EINVAL;
	}
	shell_print(sh, "relay=%s mode=%s", state.relay_on ? "on" : "off",
		    state.relay_auto ? "auto" : "manual");
	return 0;
}

static int cmd_display(const struct shell *sh, size_t argc, char **argv)
{
	char *end;
	long rotation;

	if (argc != 2) {
		shell_print(sh, "rotation=%d", state.cfg.rotation);
		return 0;
	}
	rotation = strtol(argv[1], &end, 10);
	if (*end != '\0' ||
	    (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270)) {
		shell_print(sh, "expected 0, 90, 180 or 270");
		return -EINVAL;
	}
	state.cfg.rotation = (int32_t)rotation;
	ui_set_rotation(state.cfg.rotation);
	shell_print(sh, "rotation=%d; use 'fridge save' to persist", state.cfg.rotation);
	return 0;
}

static int cmd_rgb(const struct shell *sh, size_t argc, char **argv)
{
	if (argc != 2) {
		shell_print(sh, "swap_bytes=%d", state.swap_bytes ? 1 : 0);
		return 0;
	}
	if (!strcmp(argv[1], "swap")) {
		state.swap_bytes = !state.swap_bytes;
	} else if (!strcmp(argv[1], "normal")) {
		state.swap_bytes = false;
	} else {
		return -EINVAL;
	}
	shell_print(sh, "swap_bytes=%d", state.swap_bytes ? 1 : 0);
	return 0;
}

static int cmd_colortest(const struct shell *sh, size_t argc, char **argv)
{
	state.colortest = !state.colortest;
	shell_print(sh, "colortest=%s (any key returns)", state.colortest ? "on" : "off");
	return 0;
}

static int cmd_page(const struct shell *sh, size_t argc, char **argv)
{
	if (argc != 2) {
		return -EINVAL;
	}
	if (!strcmp(argv[1], "main")) {
		state.settings = false;
	} else if (!strcmp(argv[1], "settings")) {
		state.settings = true;
	} else {
		return -EINVAL;
	}
	shell_print(sh, "page=%s", state.settings ? "settings" : "main");
	return 0;
}
static int cmd_net(const struct shell *sh, size_t argc, char **argv)
{
	const char *ip = wifi_ip();

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "wifi=%s ip=%s connecting=%d httpd=%s err=%d",
		    wifi_is_connected() ? "ok" : "off", ip != NULL ? ip : "-",
		    wifi_is_connecting() ? 1 : 0,
		    httpd_is_listening() ? "listening" : "down", httpd_last_error());
	return 0;
}

static int cmd_hist(const struct shell *sh, size_t argc, char **argv)
{
	bool fast = false;
	long want = 20;
	size_t count;
	size_t start;

	if (argc >= 2) {
		fast = !strcmp(argv[1], "fast");
	}
	if (argc >= 3) {
		want = strtol(argv[2], NULL, 10);
	}
	if (want <= 0) {
		want = 20;
	}

	count = history_count(fast);
	if (count == 0) {
		shell_print(sh, "history empty");
		return 0;
	}

	shell_print(sh, "%s ring: %u records, %u s each",
		    fast ? "fast" : "slow", (unsigned int)count,
		    (unsigned int)history_period_s(fast));

	start = count > (size_t)want ? count - (size_t)want : 0;
	for (size_t i = start; i < count; i++) {
		struct hist_rec r;

		if (!history_get(fast, i, &r)) {
			break;
		}
		shell_print(sh, "%7us cab=%s%4d.%d cold=%s%4d.%d evap=%s%4d.%d rh=%3u %s",
			    (unsigned int)r.t_s,
			    (r.cab == INT16_MIN) ? "-" : " ", r.cab / 10, abs(r.cab % 10),
			    (r.cold == INT16_MIN) ? "-" : " ", r.cold / 10, abs(r.cold % 10),
			    (r.evap == INT16_MIN) ? "-" : " ", r.evap / 10, abs(r.evap % 10),
			    (unsigned int)r.rh,
			    (r.flags & HIST_F_RELAY) ? "COMP" : "    ");
	}
	return 0;
}

static int cmd_ota(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long size;
	char *end;

	if (argc != 2) {
		shell_print(sh, "usage: fridge ota <bytes>");
		return -EINVAL;
	}

	size = strtoul(argv[1], &end, 10);
	if (*end != '\0' || size == 0) {
		shell_print(sh, "bad size");
		return -EINVAL;
	}
	if (ota_serial_request((size_t)size) < 0) {
		shell_print(sh, "size out of range");
		return -EINVAL;
	}

	shell_print(sh, "OTA READY %lu", size);
	shell_print(sh, "send the image now, %lu bytes", size);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(fridge_cmds,
	SHELL_CMD(status, NULL, "show sensor and control status", cmd_status),
	SHELL_CMD(get, NULL, "show persisted parameters", cmd_get),
	SHELL_CMD(save, NULL, "write parameters to LittleFS JSON", cmd_save),
	SHELL_CMD(load, NULL, "load parameters from LittleFS JSON", cmd_load),
	SHELL_CMD_ARG(set, NULL, "<setpoint|hysteresis|min-on|min-off|enabled|graph> <value>",
		      cmd_set, 3, 0),
	SHELL_CMD_ARG(relay, NULL, "<on|off|auto>", cmd_relay, 2, 0),
	SHELL_CMD_ARG(display, NULL, "[0|90|180|270]", cmd_display, 1, 1),
	SHELL_CMD_ARG(rgb, NULL, "[swap|normal]", cmd_rgb, 1, 1),
	SHELL_CMD(colortest, NULL, "toggle RGB color bar test pattern", cmd_colortest),
	SHELL_CMD_ARG(page, NULL, "<main|settings>", cmd_page, 2, 0),
	SHELL_CMD(net, NULL, "show wifi and http server state", cmd_net),
	SHELL_CMD_ARG(hist, NULL, "[fast|slow] [n]: dump recent history", cmd_hist, 1, 2),
	SHELL_CMD_ARG(ota, NULL, "<bytes>: receive a signed image over this uart", cmd_ota, 2, 0),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(fridge, &fridge_cmds, "refrigerator controller", NULL);
