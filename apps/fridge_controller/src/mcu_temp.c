/* SPDX-License-Identifier: MIT */

#include "fridge.h"
#include "wifi.h"

/* Legacy ESP32 PHY entry point, exported by Espressif's libphy.a. Unlike
 * newer ESP32 variants, this target has no supported Zephyr TSENS driver.
 * The legacy reading is Fahrenheit-like and uncalibrated: expose only an
 * estimate of die temperature, never use it for refrigerator control.
 */
extern uint8_t temprature_sens_read(void);

void mcu_temperature_update(void)
{
	static int64_t next_ms;
	int64_t now = k_uptime_get();

	/* The PHY powers the sensor. Do not touch it before Wi-Fi is active. */
	if (!wifi_is_connected()) {
		state.mcu_valid = false;
		return;
	}
	if (now < next_ms) {
		return;
	}
	next_ms = now + 5000;

	uint8_t raw = temprature_sens_read();

	state.mcu_valid = raw != 0 && raw != UINT8_MAX;
	if (state.mcu_valid) {
		state.mcu_c10 = ((int32_t)raw - 32) * 50 / 9;
	}
}
