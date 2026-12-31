/* SPDX-License-Identifier: MIT
 *
 * Fridge controller: boot, periodic scheduling and the main loop.
 *
 * Everything else lives in its own module:
 *   config.c   - configuration model and LittleFS persistence
 *   control.c  - sampling, history, rate and the compressor thermostat
 *   display.c  - framebuffer, rotation, colours and font rendering
 *   ui.c       - screens, navigation and the on screen keyboard
 *   keys.c     - interrupt driven key handling
 *   shell.c    - `fridge` shell commands
 *   bridge.c   - glue for the web front end
 *   net_web.c  - Wi-Fi station, HTTP server and REST API
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/task_wdt/task_wdt.h>

#include "fridge.h"
#include "httpd.h"
#include "ota_serial.h"
#include "history.h"
#include "wifi.h"

#include <zephyr/dfu/mcuboot.h>

LOG_MODULE_REGISTER(fridge, LOG_LEVEL_INF);

static const struct gpio_dt_spec backlight = GPIO_DT_SPEC_GET(DT_ALIAS(backlight0), gpios);

int main(void)
{
	int64_t next_sensor = 0;
	int wdt_channel;
	int64_t next_hist = 0;
	int64_t next_draw = 0;
	int64_t next_cold = 0;
	int64_t next_evap = 0;

	/* Keep the panel dark until the first frame is drawn: the controller RAM
	 * holds random data right after power on.
	 */
	if (device_is_ready(backlight.port)) {
		(void)gpio_pin_configure_dt(&backlight, GPIO_OUTPUT_INACTIVE);
	}

	state.relay_changed_ms = k_uptime_get();
	state.sensor_ok_ms = state.relay_changed_ms;
	state.cold_ok_ms = state.relay_changed_ms;
	state.evap_ok_ms = state.relay_changed_ms;
	state.hist_ms = state.relay_changed_ms;

	(void)control_init();
	ota_serial_start();
	(void)keys_init();

	(void)storage_init();
	history_init();

	/* If this boot came from a freshly swapped slot, confirm it so MCUboot
	 * keeps the new image instead of rolling back on the next reset.
	 */
	if (IS_ENABLED(CONFIG_BOOTLOADER_MCUBOOT)) {
		(void)boot_write_img_confirmed();
	}
	ui_set_rotation(state.cfg.rotation);
	ui_init();

	/* Draw once with the light still off, then reveal the panel. */
	ui_render();
	if (device_is_ready(backlight.port)) {
		(void)gpio_pin_set_dt(&backlight, 1);
	}

	wifi_start();
	httpd_start();
	wifi_credentials(state.wifi_ssid, sizeof(state.wifi_ssid),
				state.wifi_psk, sizeof(state.wifi_psk));


	/* Last resort only: reboot if this loop stops running entirely (deadlock,
	 * driver stuck with interrupts off). Errors are handled where they happen.
	 */
	wdt_channel = task_wdt_add(30000, NULL, NULL);
	if (wdt_channel < 0) {
		LOG_ERR("task watchdog unavailable: %d", wdt_channel);
	}

	while (true) {
		int64_t now = k_uptime_get();

		if (wdt_channel >= 0) {
			(void)task_wdt_feed(wdt_channel);
		history_tick();
		}



		/* Filesystem writes are far too stack hungry for the small
		 * workqueue / HTTP threads, so anything that wants to persist
		 * config only raises this flag.
		 */
		if (state.save_requested) {
			state.save_requested = false;
			(void)config_save();
			ui_dirty = true;
		}

		if (now >= next_sensor) {
			next_sensor = now + SENSOR_PERIOD_MS;
			read_sensor();
			thermostat_update();
			ui_dirty = true;
		}

		/* The DHT22 needs about two seconds between conversions. */
		if (now >= next_cold) {
			next_cold = now + 2000;
			read_cold_sensor();
			ui_dirty = true;
		}

		if (now >= next_evap) {
			next_evap = now + 1000;
			read_evap_sensor();
			rate_update_probes();
			mcu_temperature_update();
			ui_dirty = true;
		}

		if (now >= next_hist) {
			next_hist = now + hist_period_ms();
			history_sample();
			rate_update();
		}

		/* Keypad cursor, scan list and the blinking Wi-Fi badge animate. */
		if (state.kb_mode != 0 || state.scan_view || wifi_is_connecting() ||
		    keys_reboot_countdown_ms() > 0) {
			ui_dirty = true;
		}

		if (ui_dirty && now >= next_draw) {
			next_draw = now + DRAW_PERIOD_MS;
			ui_dirty = false;
			ui_render();
		}

		int64_t wait = MIN(next_sensor, MIN(next_hist, MIN(next_draw, MIN(next_cold, next_evap)))) -
			     k_uptime_get();

		if (wait < 1) {
			wait = 1;
		}
		keys_wait((int32_t)wait);
	}
}
