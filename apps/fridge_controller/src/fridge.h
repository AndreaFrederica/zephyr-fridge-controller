/* SPDX-License-Identifier: MIT
 *
 * Shared types, limits and cross module entry points of the fridge controller.
 */

#ifndef FRIDGE_H_
#define FRIDGE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

/* --- panel geometry ------------------------------------------------------ */
#define PANEL_W 128
#define PANEL_H 160

/* --- control limits ------------------------------------------------------ */
#define SENSOR_FAILSAFE_MS (120 * 1000)
#define SETPOINT_MIN_C10 (-300)
#define SETPOINT_MAX_C10 1500
#define HYST_MIN_C10 1
#define HYST_MAX_C10 200
#define TIME_MAX_S 3600
/* A compressor needs its pressures to equalise; below this it stalls. */
#define MIN_OFF_FLOOR_S 120

/* --- sampling / history -------------------------------------------------- */
#define SENSOR_PERIOD_MS 100 /* 10 Hz sampling */
#define DRAW_PERIOD_MS 250   /* 4 Hz display refresh */
#define HIST_LEN 128
#define HIST_PERIOD_MS 1000 /* minimum spacing of history points */
#define RATE_WINDOW_S 300   /* slope is fitted over the last five minutes */
#define REBOOT_COMBO_MS 5000 /* K3+K4 held this long restarts the device */
#define GRAPH_MIN_MINUTES 1
#define GRAPH_MAX_MINUTES 30

/* --- curve geometry ------------------------------------------------------ */
#define GRAPH_X0 2
#define GRAPH_X1 110
#define GRAPH_Y0 129
#define GRAPH_Y1 147
#define GRAPH_SPAN_C10 50 /* +/- 5.0 C around the setpoint */

/* --- RGB565 palette ------------------------------------------------------ */
#define C_BLACK 0x0000
#define C_WHITE 0xffff
#define C_GREY 0x8410
#define C_DKGREY 0x3186
#define C_RED 0xf800
#define C_GREEN 0x07e0
#define C_CYAN 0x07ff
#define C_YELLOW 0xffe0
#define C_MAGENTA 0xf81f
#define C_BLUE 0x001f
#define C_NAVY 0x0010
#define C_ORANGE 0xfd20

/* Control algorithms, matching what a mechanical direct cool thermostat does. */
#define CTRL_ALGO_WALL 0  /* liner temperature only */
#define CTRL_ALGO_AIR 1   /* compartment air only */
#define CTRL_ALGO_EVAP 2  /* evaporator only, classic single bulb cycling */
#define CTRL_ALGO_DUAL 3  /* evaporator cut-in + air cut-out (Ranco style) */
#define CTRL_ALGO_TRIPLE 4 /* wall thermostat + air and evaporator limits */

struct fridge_config {
	int32_t setpoint_c10;
	int32_t hysteresis_c10;
	uint32_t min_on_s;
	uint32_t min_off_s;
	uint32_t enabled;
	int32_t rotation;
	int32_t graph_min;
	int32_t ctrl_algo;
	int32_t evap_on_c10;   /* cut-in: evaporator warm enough to restart */
	int32_t evap_off_c10;  /* protection: evaporator too cold, stop */
	int32_t air_sp_c10;    /* target for the compartment air (food) */
};

struct fridge_state {
	struct fridge_config cfg;
	int32_t temperature_c10;
	int32_t humidity_x10;
	bool sensor_valid;
	int64_t sensor_ok_ms;
	int64_t cold_ok_ms;
	int64_t evap_ok_ms;
	bool relay_on;
	bool relay_auto;
	int64_t relay_changed_ms;

	int16_t hist[HIST_LEN];
	uint8_t hist_pos;
	uint8_t hist_count;
	int64_t hist_ms;
	int32_t rate_c10_per_h;
	bool rate_valid;

	/* Rates for the other two probes, fitted over the fast history ring. */
	int32_t cold_rate_c10_h;
	bool cold_rate_valid;
	int32_t evap_rate_c10_h;
	bool evap_rate_valid;

	/* Cold compartment probe (DHT22), independent of the SHT4x. */
	int32_t cold_c10;
	int32_t cold_hum_x10;
	bool cold_valid;

	/* Evaporator probe (MAX31865 / PT100), negative temperatures. */
	int32_t evap_c10;
	bool evap_valid;

	/* Classic ESP32 internal die temperature: uncalibrated diagnostic only. */
	int32_t mcu_c10;
	bool mcu_valid;

	bool swap_bytes;
	bool settings;
	bool colortest;
	bool save_requested;
	bool scan_view;
	uint8_t scan_sel;
	uint8_t field;

	char wifi_ssid[33];
	char wifi_psk[65];
	uint8_t kb_mode;
	uint8_t kb_row;
	uint8_t kb_col;
	char kb_buf[65];
	uint8_t kb_len;
};

extern struct fridge_state state;
extern bool ui_dirty;

#define CONFIG_PATH "/lfs1/fridge.json"

/* --- config.c ------------------------------------------------------------ */
int config_validate(const struct fridge_config *cfg);
int config_save(void);
int config_load(void);
int storage_init(void);
int parse_c10(const char *text, int32_t *out);
int fridge_set_value(const char *key, const char *value);

/* --- control.c ----------------------------------------------------------- */
int control_init(void);
int control_relay_level(void);
uint32_t control_sensor_fail_count(void);
int control_sensor_last_error(void);
uint32_t control_cold_fail_count(void);
uint32_t control_evap_fail_count(void);
const char *control_evap_config(void);
void relay_set(bool on);
void thermostat_update(void);
void read_sensor(void);
void read_cold_sensor(void);
void read_evap_sensor(void);
uint32_t hist_period_ms(void);
void history_sample(void);
int16_t history_at(int i);
void rate_update(void);
void rate_update_probes(void);
void mcu_temperature_update(void);
int32_t protection_remaining_s(void);

/* --- display.c (pure framebuffer helpers) -------------------------------- */
void ui_set_rotation(int32_t rotation);
void px(int x, int y, uint16_t color);
void fill_rect(int x, int y, int w, int h, uint16_t color);
void draw_rect(int x, int y, int w, int h, uint16_t color);
void draw_char(int x, int y, char ch, uint16_t color, int scale);
void draw_text(int x, int y, const char *text, uint16_t color, int scale);
int text_width(const char *text, int scale);
void draw_text_center(int y, const char *text, uint16_t color, int scale);
void format_c10(char *buf, size_t len, int32_t value);
int ui_width(void);
void flush_dirty(void);
uint32_t ui_last_frame_ms(void);
uint32_t ui_max_frame_ms(void);
int ui_height(void);

/* --- ui.c ---------------------------------------------------------------- */
void ui_render(void);
void ui_key(int index);
void ui_init(void);
void draw_header(const char *title, const char *badge);

extern int ui_w;
extern int ui_h;
bool display_ready(void);

/* --- keys.c -------------------------------------------------------------- */
int keys_init(void);
void keys_wait(int32_t wait_ms);
int keys_reboot_countdown_ms(void);


#endif /* FRIDGE_H_ */
