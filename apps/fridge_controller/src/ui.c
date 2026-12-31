/* SPDX-License-Identifier: MIT
 *
 * Screens, navigation and the on screen keyboard.  Everything here composes
 * into the framebuffer; display.c owns the pixels and ui_render() flushes.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/logging/log.h>

#include "fridge.h"
#include "fridge_api.h"
#include "keyboard.h"
#include "wifi.h"

LOG_MODULE_DECLARE(fridge, LOG_LEVEL_INF);

static const char *const field_names[] = {
	"SETPOINT", "HYST", "MIN ON", "MIN OFF", "ENABLED", "GRAPH",
	"WIFI SSID", "WIFI PASS",
};

#define FIELD_COUNT ARRAY_SIZE(field_names)

static const char *const field_desc[] = {
	"TARGET TEMPERATURE",
	"ON/OFF BAND WIDTH",
	"MIN RUN TIME (SEC)",
	"MIN REST TIME (SEC)",
	"MASTER ON/OFF",
	"CURVE WINDOW (MIN)",
	"WIFI NETWORK NAME",
	"WIFI PASSWORD",
};

/* ------------------------------------------------------------------------- */

static int graph_y(int32_t temp_c10)
{
	int32_t base = state.cfg.setpoint_c10 - GRAPH_SPAN_C10;
	int32_t span = 2 * GRAPH_SPAN_C10;
	int32_t y = GRAPH_Y1 - ((temp_c10 - base) * (GRAPH_Y1 - GRAPH_Y0)) / span;

	return CLAMP(y, GRAPH_Y0, GRAPH_Y1);
}

/* Time axis under the plot: the left edge is the oldest stored sample and the
 * right edge is "now", the span follows the configured window.
 */
static void draw_time_axis(void)
{
	char label[16];
	int mid = (GRAPH_X0 + GRAPH_X1) / 2;
	int y = GRAPH_Y1 + 5;
	int half = state.cfg.graph_min / 2;

	snprintk(label, sizeof(label), "-%dM", (int)state.cfg.graph_min);
	draw_text(GRAPH_X0, y, label, C_GREY, 1);

	if (half < 1) {
		half = 1;
	}
	snprintk(label, sizeof(label), "-%dM", half);
	draw_text(mid - text_width(label, 1) / 2, y, label, C_GREY, 1);
	draw_text(GRAPH_X1 + 1 - text_width("NOW", 1), y, "NOW", C_GREY, 1);
}

static void draw_graph(void)
{
	int width = GRAPH_X1 - GRAPH_X0 + 1;
	int last_y = 0;
	bool have_last = false;
	int sp_y = graph_y(state.cfg.setpoint_c10);

	/* Legend: solid green = measured temperature, dashed grey = setpoint. */
	px(2, 121, C_GREEN);
	px(3, 121, C_GREEN);
	px(4, 121, C_GREEN);
	draw_text(7, 118, "TEMP", C_GREEN, 1);
	px(46, 121, C_GREY);
	px(49, 121, C_GREY);
	px(52, 121, C_GREY);
	draw_text(56, 118, "SET", C_GREY, 1);

	/* Plot frame plus the time axis underneath it. */
	draw_rect(GRAPH_X0 - 2, GRAPH_Y0 - 3, width + 4, GRAPH_Y1 - GRAPH_Y0 + 6,
		  C_DKGREY);
	draw_time_axis();

	/* Vertical axis is relative to the setpoint. */
	draw_text(GRAPH_X1 + 3, GRAPH_Y0 - 3, "+5", C_GREY, 1);
	draw_text(GRAPH_X1 + 3, GRAPH_Y1 - 4, "-5", C_GREY, 1);
	px(GRAPH_X1 + 1, GRAPH_Y0, C_DKGREY);
	px(GRAPH_X1 + 1, GRAPH_Y1, C_DKGREY);

	/* Setpoint reference line, dashed. */
	for (int x = GRAPH_X0; x <= GRAPH_X1; x += 4) {
		px(x, sp_y, C_GREY);
		px(x + 1, sp_y, C_GREY);
	}

	if (state.hist_count < 2) {
		draw_text_center(GRAPH_Y0 + 14, "WAIT", C_GREY, 1);
		return;
	}

	for (int x = 0; x < width; x++) {
		int idx = (x * (state.hist_count - 1)) / (width - 1);
		int16_t sample = history_at(idx);
		int y;

		if (sample == INT16_MIN) {
			have_last = false;
			continue;
		}

		y = graph_y(sample);
		px(GRAPH_X0 + x, y, C_GREEN);
		if (have_last) {
			int from = MIN(y, last_y);
			int to = MAX(y, last_y);

			for (int yy = from; yy <= to; yy++) {
				px(GRAPH_X0 + x, yy, C_GREEN);
			}
		}
		last_y = y;
		have_last = true;
	}
}

void draw_header(const char *title, const char *badge)
{
	fill_rect(0, 0, ui_w, 13, C_NAVY);
	draw_text(3, 3, title, C_WHITE, 1);
	if (badge != NULL) {
		draw_text(ui_w - 3 - text_width(badge, 1), 3, badge, C_YELLOW, 1);
	}
}

/* The big number changes colour with the deviation from the setpoint, so the
 * cabinet state is readable from across the room: red = far too warm, orange /
 * yellow = warming up, white = on target, cyan / blue = getting too cold.
 * Thresholds are in 0.1 C, the same unit as the stored configuration.
 */
static uint16_t temperature_color(int32_t temp_c10)
{
	int32_t dev = temp_c10 - state.cfg.setpoint_c10;

	if (dev >= 20) {
		return C_RED;
	}
	if (dev >= 10) {
		return C_ORANGE;
	}
	if (dev >= 5) {
		return C_YELLOW;
	}
	if (dev > -5) {
		return C_WHITE;
	}
	if (dev > -10) {
		return C_CYAN;
	}
	return C_BLUE;
}

/* Wi-Fi state in the corner of the setpoint line: green text when associated,
 * grey with a slash when there is no link.
 */
static void draw_wifi_badge(int x, int y)
{
	bool up = wifi_is_connected();

	if (up) {
		draw_text(x, y, "WIFI", C_GREEN, 1);
		return;
	}

	if (wifi_is_connecting()) {
		/* Blink while associating so "no link yet" is visible. */
		if (((k_uptime_get() / 400) & 1) == 0) {
			draw_text(x, y, "WIFI", C_YELLOW, 1);
		}
		return;
	}

	draw_text(x, y, "WIFI", C_DKGREY, 1);
	for (int i = 0; i < 26; i++) {
		px(x - 1 + i, y + 6 - (i * 7) / 26, C_RED);
	}
}

static void draw_main_screen(void)
{
	char line[32];
	char value[12];

	/* Header: title, Wi-Fi state and the enable badge. */
	fill_rect(0, 0, ui_w, 13, C_NAVY);
	draw_text(3, 3, "FRIDGE", C_WHITE, 1);
	draw_wifi_badge(ui_w - 3 - text_width("RUN", 1) - 8 - text_width("WIFI", 1), 3);
	draw_text(ui_w - 3 - text_width("RUN", 1), 3, state.cfg.enabled ? "RUN" : "OFF",
		  C_YELLOW, 1);

	/* Big temperature, coloured by the deviation from the setpoint. */
	if (state.sensor_valid) {
		uint16_t temp_color = temperature_color(state.temperature_c10);

		format_c10(value, sizeof(value), state.temperature_c10);
		draw_text(4, 14, value, temp_color, 3);
		draw_text(4 + text_width(value, 3), 24, "C", temp_color, 2);
	} else {
		draw_text(4, 14, "--.-", C_GREY, 3);
	}

	snprintk(line, sizeof(line), "RH %d%%", (int)(state.humidity_x10 / 10));
	draw_text(4, 35, line, C_CYAN, 2);

	/* Cold compartment, from the DHT22 on its own pin: temperature and
	 * relative humidity from the same sample.
	 */
	draw_text(2, 53, "COLD", C_GREEN, 1);
	if (state.cold_valid) {
		format_c10(value, sizeof(value), state.cold_c10);
		snprintk(line, sizeof(line), "%sC %d%%", value,
			 (int)(state.cold_hum_x10 / 10));
		draw_text(26, 49, line, C_GREEN, 2);
	} else {
		draw_text(26, 49, "--.-C --%", C_GREY, 2);
	}

	/* Evaporator, from the MAX31865 on the second SPI bus. */
	draw_text(2, 67, "EVAP", C_ORANGE, 1);
	if (state.evap_valid) {
		format_c10(value, sizeof(value), state.evap_c10);
		snprintk(line, sizeof(line), "%sC", value);
		draw_text(26, 63, line, C_ORANGE, 2);
	} else {
		draw_text(26, 63, "--.-C", C_GREY, 2);
	}

	if (state.rate_valid) {
		char rate[12];

		format_c10(rate, sizeof(rate), state.rate_c10_per_h);
		snprintk(line, sizeof(line), "%s%sC/H",
			 state.rate_c10_per_h > 0 ? "+" : "", rate);
		draw_text(4, 77, line, C_YELLOW, 2);
	} else {
		draw_text(4, 77, "--.-C/H", C_YELLOW, 2);
	}

	format_c10(value, sizeof(value), state.cfg.setpoint_c10);
	snprintk(line, sizeof(line), "SET %s", value);
	draw_text(4, 91, line, C_WHITE, 2);

		/* Compressor bar: state on the left, protection countdown on the right. */
	const char *comp;
	char timer[14];

	if (!state.relay_auto) {
		comp = state.relay_on ? "MANUAL ON" : "MANUAL OFF";
	} else {
		comp = state.relay_on ? "COMP ON" : "COMP OFF";
	}
	fill_rect(2, 105, ui_w - 4, 13, state.relay_on ? C_RED : C_DKGREY);
	draw_text(6, 108, comp, C_WHITE, 1);

	if (state.cfg.enabled && state.relay_auto && state.sensor_valid) {
		int32_t rem = protection_remaining_s();

		if (rem > 0) {
			snprintk(timer, sizeof(timer), state.relay_on ? "STOP %d:%02d" : "START %d:%02d",
				 (int)(rem / 60), (int)(rem % 60));
		} else {
			strcpy(timer, state.relay_on ? "STOP NOW" : "READY");
		}
		draw_text(ui_w - 5 - text_width(timer, 1), 108, timer, C_YELLOW, 1);
	}

	draw_graph();
}

static void format_field(uint8_t field, char *buf, size_t len)
{
	switch (field) {
	case 0:
		format_c10(buf, len, state.cfg.setpoint_c10);
		break;
	case 1:
		format_c10(buf, len, state.cfg.hysteresis_c10);
		break;
	case 2:
		snprintk(buf, len, "%us", state.cfg.min_on_s);
		break;
	case 3:
		snprintk(buf, len, "%us", state.cfg.min_off_s);
		break;
	case 4:
		snprintk(buf, len, "%s", state.cfg.enabled ? "YES" : "NO");
		break;
	case 5:
		snprintk(buf, len, "%uM", state.cfg.graph_min);
		break;
	case 6:
		snprintk(buf, len, "%.12s", state.wifi_ssid[0] != '\0' ? state.wifi_ssid : "-");
		break;
	default:
		snprintk(buf, len, "%s", state.wifi_psk[0] != '\0' ? "********" : "-");
		break;
	}
}

static void draw_settings_screen(void)
{
	char value[16];
	char line[24];
	const char *ip = wifi_ip();

	draw_header("SETTINGS", "K4 SAVE");

	/* Eight rows have to fit above the hint lines, so the values use scale 1. */
	for (uint8_t i = 0; i < FIELD_COUNT; i++) {
		int y = 16 + i * 13;

		if (i == state.field) {
			fill_rect(2, y - 1, ui_w - 4, 13, C_BLUE);
		}
		draw_text(4, y + 3, field_names[i], i == state.field ? C_WHITE : C_CYAN, 1);

		format_field(i, value, sizeof(value));
		draw_text(ui_w - 4 - text_width(value, 1), y + 3, value, C_WHITE, 1);
	}

	snprintk(line, sizeof(line), "WIFI %s", ip != NULL ? ip : "off");
	draw_text(4, 124, line, ip != NULL ? C_GREEN : C_GREY, 1);
	draw_text(4, 136, field_desc[state.field], C_WHITE, 1);
	draw_text(4, 150, "K1+ K2- K3> K4 SAVE", C_GREY, 1);
}

static void draw_colortest(void)
{
	static const struct {
		const char *name;
		uint16_t color;
	} bars[] = {
		{"RED", C_RED},     {"GREEN", C_GREEN}, {"BLUE", C_BLUE},
		{"WHITE", C_WHITE}, {"CYAN", C_CYAN},   {"YELLOW", C_YELLOW},
		{"MAGENTA", C_MAGENTA}, {"GREY", C_GREY},
	};

	for (size_t i = 0; i < ARRAY_SIZE(bars); i++) {
		int y = (int)i * 20;

		fill_rect(0, y, ui_w, 19, bars[i].color);
		draw_text(4, y + 6, bars[i].name, C_BLACK, 1);
		draw_text(ui_w - 4 - 24, y + 6, "WWW", C_WHITE, 1);
	}
}

static uint32_t ui_last_ms;
static uint32_t ui_max_ms;

uint32_t ui_last_frame_ms(void)
{
	return ui_last_ms;
}

uint32_t ui_max_frame_ms(void)
{
	return ui_max_ms;
}

/* Countdown shown while K3+K4 are held; the device restarts when it runs out. */
static void draw_reboot_overlay(void)
{
	int32_t left = keys_reboot_countdown_ms();
	int secs;
	int bar;
	char line[20];

	if (left <= 0) {
		return;
	}

	secs = (int)((left + 999) / 1000);
	fill_rect(12, 58, ui_w - 24, 40, C_BLACK);
	draw_rect(12, 58, ui_w - 24, 40, C_RED);

	snprintk(line, sizeof(line), "RESTART IN %d", secs);
	draw_text_center(64, line, C_WHITE, 1);
	draw_text_center(74, "release to cancel", C_GREY, 1);

	bar = (int)((REBOOT_COMBO_MS - left) * (ui_w - 32) / REBOOT_COMBO_MS);
	fill_rect(16, 88, ui_w - 32, 4, C_DKGREY);
	fill_rect(16, 88, bar, 4, C_RED);
}

void ui_render(void)
{
	int64_t t0 = k_uptime_get();

	if (!display_ready()) {
		return;
	}

	/* Repaint in place instead of memset, so px() can tell which pixels
	 * really changed and only those rows get transferred.
	 */
	fill_rect(0, 0, ui_w, ui_h, C_BLACK);

	if (state.colortest) {
		draw_colortest();
	} else if (state.scan_view) {
		draw_scan_screen();
	} else if (state.kb_mode != 0) {
		draw_keyboard();
	} else if (state.settings) {
		draw_settings_screen();
	} else {
		draw_main_screen();
	}

	draw_reboot_overlay();

	flush_dirty();

	ui_last_ms = (uint32_t)(k_uptime_get() - t0);
	if (ui_last_ms > ui_max_ms) {
		ui_max_ms = ui_last_ms;
	}
}

/* ------------------------------------------------------------------------- */

static void setpoint_nudge(int32_t delta)
{
	state.cfg.setpoint_c10 =
		CLAMP(state.cfg.setpoint_c10 + delta, SETPOINT_MIN_C10, SETPOINT_MAX_C10);
}

static void field_adjust(int delta)
{
	switch (state.field) {
	case 0:
		setpoint_nudge(delta > 0 ? 5 : -5);
		break;
	case 1:
		state.cfg.hysteresis_c10 =
			CLAMP(state.cfg.hysteresis_c10 + (delta > 0 ? 1 : -1),
			      HYST_MIN_C10, HYST_MAX_C10);
		break;
	case 2:
		state.cfg.min_on_s = CLAMP(state.cfg.min_on_s + (delta > 0 ? 10 : -10),
					   0, TIME_MAX_S);
		break;
	case 3:
		state.cfg.min_off_s = CLAMP(state.cfg.min_off_s + (delta > 0 ? 10 : -10),
					    0, TIME_MAX_S);
		break;
	case 4:
		state.cfg.enabled = state.cfg.enabled ? 0 : 1;
		break;
	case 5:
		state.cfg.graph_min = CLAMP(state.cfg.graph_min + (delta > 0 ? 1 : -1),
					    GRAPH_MIN_MINUTES, GRAPH_MAX_MINUTES);
		break;
	default:
		keyboard_open(state.field);
		break;
	}
}

void ui_key(int index)
{
	if (state.colortest) {
		state.colortest = false;
		return;
	}

	if (state.scan_view) {
		scan_key(index);
		return;
	}

	if (state.kb_mode != 0) {
		keyboard_key(index);
		return;
	}

	if (!state.settings) {
		switch (index) {
		case 0:
			setpoint_nudge(5);
			break;
		case 1:
			setpoint_nudge(-5);
			break;
		case 2:
			state.settings = true;
			state.field = 0;
			break;
		default:
			state.save_requested = true;
			break;
		}
		return;
	}

	switch (index) {
	case 0:
		field_adjust(1);
		break;
	case 1:
		field_adjust(-1);
		break;
	case 2:
		state.field = (state.field + 1) % FIELD_COUNT;
		break;
	default:
		state.settings = false;
		state.save_requested = true;
		break;
	}
}
