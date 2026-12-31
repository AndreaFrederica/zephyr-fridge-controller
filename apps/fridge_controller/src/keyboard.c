/* SPDX-License-Identifier: MIT
 *
 * Text entry on the panel: the on screen keyboard used for the Wi-Fi
 * credentials and the nearby network picker it can open.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "fridge.h"
#include "keyboard.h"
#include "wifi.h"

LOG_MODULE_DECLARE(fridge, LOG_LEVEL_INF);

#define KB_ROWS 5
#define KB_COLS 10

static const char *const kb_map[KB_ROWS] = {
	"1234567890",
	"qwertyuiop",
	"asdfghjkl-",
	"zxcvbnm._@",
	"          ",
};

static void keyboard_done(void)
{
	if (state.kb_mode == 1) {
		strncpy(state.wifi_ssid, state.kb_buf, sizeof(state.wifi_ssid) - 1);
		state.wifi_ssid[sizeof(state.wifi_ssid) - 1] = '\0';
		LOG_INF("wifi ssid: %s", state.wifi_ssid);
	} else {
		strncpy(state.wifi_psk, state.kb_buf, sizeof(state.wifi_psk) - 1);
		state.wifi_psk[sizeof(state.wifi_psk) - 1] = '\0';
		wifi_apply(state.wifi_ssid, state.wifi_psk);
		LOG_INF("wifi credentials submitted");
	}
	state.kb_mode = 0;
	ui_dirty = true;
}

void  keyboard_open(uint8_t field)
{
	state.kb_mode = field == 6 ? 1 : 2;
	strncpy(state.kb_buf, state.kb_mode == 1 ? state.wifi_ssid : state.wifi_psk,
		sizeof(state.kb_buf) - 1);
	state.kb_buf[sizeof(state.kb_buf) - 1] = '\0';
	state.kb_len = (uint8_t)strlen(state.kb_buf);
	state.kb_row = 0;
	state.kb_col = 0;
	ui_dirty = true;
}

void  keyboard_key(int index)
{
	char ch;

	switch (index) {
	case 0: /* left */
		if (state.kb_col == 0) {
			state.kb_col = KB_COLS - 1;
			state.kb_row = (uint8_t)((state.kb_row + KB_ROWS - 1) % KB_ROWS);
		} else {
			state.kb_col--;
		}
		break;
	case 1: /* right */
		if (state.kb_col == KB_COLS - 1) {
			state.kb_col = 0;
			state.kb_row = (uint8_t)((state.kb_row + 1) % KB_ROWS);
		} else {
			state.kb_col++;
		}
		break;
	case 2: /* select */
		if (state.kb_row == 4) {
			if (state.kb_col == 3) {
				if (state.kb_mode == 1) {
					wifi_scan_start();
					state.scan_view = true;
					state.scan_sel = 0;
					ui_dirty = true;
				}
				return;
			}
			if (state.kb_col == 0) {
				if (state.kb_len > 0) {
					state.kb_len--;
					state.kb_buf[state.kb_len] = '\0';
				}
			} else if (state.kb_col == 9) {
				keyboard_done();
				return;
			}
			break;
		}
		ch = kb_map[state.kb_row][state.kb_col];
		if (state.kb_len + 1 < sizeof(state.kb_buf)) {
			state.kb_buf[state.kb_len++] = ch;
			state.kb_buf[state.kb_len] = '\0';
		}
		break;
	default: /* backspace */
		if (state.kb_len > 0) {
			state.kb_len--;
			state.kb_buf[state.kb_len] = '\0';
		}
		break;
	}
	ui_dirty = true;
}

void  draw_keyboard(void)
{
	char title[20];
	char shown[24];
	const char *start;

	snprintk(title, sizeof(title), "WIFI %s", state.kb_mode == 1 ? "SSID" : "PASS");
	draw_header(title, "K4 DEL");

	fill_rect(2, 16, ui_w - 4, 14, C_NAVY);
	start = state.kb_buf;
	if (state.kb_len > 18) {
		start = state.kb_buf + (state.kb_len - 18);
	}
	strncpy(shown, start, sizeof(shown) - 1);
	shown[sizeof(shown) - 1] = '\0';
	if (state.kb_mode == 2 && state.kb_len > 0) {
		memset(shown, '*', strlen(shown));
	}
	draw_text(4, 19, shown, C_WHITE, 1);
	if (((k_uptime_get() / 500) & 1) == 0 && state.kb_len < 22) {
		int cx = 4 + text_width(shown, 1);

		fill_rect(cx, 19, 5, 8, C_YELLOW);
	}

	for (int r = 0; r < KB_ROWS; r++) {
		for (int cc = 0; cc < KB_COLS; cc++) {
			int x = 1 + cc * 12;
			int y = 36 + r * 15;
			bool sel = (r == state.kb_row && cc == state.kb_col);
			uint16_t bg = sel ? C_BLUE : C_DKGREY;

			fill_rect(x, y, 11, 13, bg);
			if (r == 4) {
				if (cc == 0) {
					draw_text(x + 1, y + 3, "DEL", sel ? C_WHITE : C_GREY, 1);
				} else if (cc == 3) {
					draw_text(x - 3, y + 3, "SCAN", sel ? C_WHITE : C_YELLOW, 1);
				} else if (cc == 9) {
					draw_text(x + 2, y + 3, "OK", sel ? C_WHITE : C_GREEN, 1);
				}
			} else {
				draw_char(x + 3, y + 3, kb_map[r][cc], C_WHITE, 1);
			}
		}
	}

	draw_text(4, 118, "K1 <  K2 >", C_GREY, 1);
	draw_text(4, 130, "K3 INSERT / OK", C_GREY, 1);
	draw_text(4, 142, "K4 BACKSPACE", C_GREY, 1);
	draw_text(4, 152, state.kb_mode == 1 ? "enter SSID first" : "then connect", C_DKGREY, 1);
}

void  draw_scan_screen(void)
{
	int count = wifi_scan_count();
	char rssi[8];

	draw_header("WIFI SCAN", wifi_scan_busy() ? "..." : "K4 BACK");

	if (count == 0) {
		draw_text_center(70, wifi_scan_busy() ? "SCANNING" : "NO NETWORKS",
				  C_GREY, 2);
	} else {
		for (int i = 0; i < count && i < 8; i++) {
			int y = 18 + i * 15;
			bool sel = ((int)state.scan_sel == i);

			if (sel) {
				fill_rect(2, y - 2, ui_w - 4, 14, C_BLUE);
			}
			draw_text(4, y, wifi_scan_ssid(i), sel ? C_WHITE : C_CYAN, 1);
			snprintk(rssi, sizeof(rssi), "%d", wifi_scan_rssi(i));
			draw_text(ui_w - 4 - text_width(rssi, 1), y, rssi, C_GREY, 1);
		}
	}

	draw_text(4, 138, "K1/K2 MOVE", C_GREY, 1);
	draw_text(4, 150, "K3 PICK  K4 EXIT", C_GREY, 1);
}

/* Scan list: K1/K2 move, K3 picks the SSID and jumps to the password page. */
void  scan_key(int index)
{
	int count = wifi_scan_count();

	switch (index) {
	case 0:
		if (count > 0) {
			state.scan_sel = (uint8_t)((state.scan_sel + count - 1) % count);
		}
		break;
	case 1:
		if (count > 0) {
			state.scan_sel = (uint8_t)((state.scan_sel + 1) % count);
		}
		break;
	case 2:
		if (count > 0) {
			const char *picked = wifi_scan_ssid(state.scan_sel);

			if (picked != NULL) {
				strncpy(state.wifi_ssid, picked, sizeof(state.wifi_ssid) - 1);
				state.wifi_ssid[sizeof(state.wifi_ssid) - 1] = '\0';
				state.scan_view = false;
				keyboard_open(7);
			}
		}
		break;
	default:
		state.scan_view = false;
		break;
	}
	ui_dirty = true;
}
