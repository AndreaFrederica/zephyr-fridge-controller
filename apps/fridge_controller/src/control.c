/* SPDX-License-Identifier: MIT
 *
 * Sensor sampling, temperature history, rate estimation and the compressor
 * thermostat with its minimum on/off protection.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>

#include "fridge.h"
#include "history.h"

LOG_MODULE_DECLARE(fridge, LOG_LEVEL_INF);

static const struct device *const sht = DEVICE_DT_GET_ANY(sensirion_sht4x);
static const struct device *const sht_bus = DEVICE_DT_GET(DT_BUS(DT_NODELABEL(sht4x)));
static const struct device *const cold = DEVICE_DT_GET(DT_NODELABEL(cold_probe));
static const struct device *const evap = DEVICE_DT_GET(DT_NODELABEL(evap_probe));

/* A glitched transfer can leave the sensor holding SDA low, after which every
 * access fails until the bus is clocked free and the sensor is reset.
 */
static uint32_t sensor_fail_count;
static int sensor_last_err;

uint32_t control_sensor_fail_count(void)
{
	return sensor_fail_count;
}

int control_sensor_last_error(void)
{
	return sensor_last_err;
}

/* SHT4x soft reset (command 0x94) clears a stuck measurement state. */
static void sensor_soft_reset(void)
{
	uint8_t cmd = 0x94;
	struct i2c_msg msg = {
		.buf = &cmd,
		.len = 1,
		.flags = I2C_MSG_WRITE | I2C_MSG_STOP,
	};

	(void)i2c_transfer(sht_bus, &msg, 1, 0x44);
	k_msleep(2);
}
static const struct gpio_dt_spec relay = GPIO_DT_SPEC_GET(DT_ALIAS(relay0), gpios);

/* ------------------------------------------------------------------------- */

int control_init(void)
{
	if (!device_is_ready(relay.port)) {
		LOG_ERR("relay gpio device not ready");
		return -ENODEV;
	}
	/* The pin must be an output before relay_set() can drive it. */
	return gpio_pin_configure_dt(&relay, GPIO_OUTPUT_INACTIVE);
}

/* Physical level of the relay pin, -1 if the port is not ready. This is what
 * the hardware actually sees, not what the state machine believes.
 */
int control_relay_level(void)
{
	if (!device_is_ready(relay.port)) {
		return -1;
	}
	return gpio_pin_get_raw(relay.port, relay.pin);
}

void relay_set(bool on)
{
	int rc;

	if (state.relay_on == on) {
		return;
	}

	rc = gpio_pin_set_dt(&relay, on ? 1 : 0);
	if (rc < 0) {
		LOG_ERR("relay write failed: %d", rc);
		return;
	}

	state.relay_on = on;
	state.relay_changed_ms = k_uptime_get();
	LOG_INF("compressor %s", on ? "on" : "off");
}

void  thermostat_update(void)
{
	int64_t now = k_uptime_get();
	int64_t elapsed_s = (now - state.relay_changed_ms) / 1000;
	int32_t half = state.cfg.hysteresis_c10 / 2;
	bool wall_lost = (now - state.sensor_ok_ms) >= SENSOR_FAILSAFE_MS;
	bool air_lost = (now - state.cold_ok_ms) >= SENSOR_FAILSAFE_MS;
	bool evap_lost = (now - state.evap_ok_ms) >= SENSOR_FAILSAFE_MS;
	bool start_allowed = elapsed_s >= (int64_t)state.cfg.min_off_s;
	bool stop_allowed = elapsed_s >= (int64_t)state.cfg.min_on_s;

	if (!state.cfg.enabled) {
		relay_set(false);
		return;
	}
	if (!state.relay_auto) {
		return;
	}

	switch (state.cfg.ctrl_algo) {
	case CTRL_ALGO_TRIPLE:
		/* Wall demand drives cooling; the air probe may stop cooling early,
		 * and the evaporator must both warm before starting and stay above
		 * its low limit while running. Never start with a missing probe.
		 */
		if (state.relay_on) {
			if ((!state.sensor_valid && wall_lost) ||
			    (!state.cold_valid && air_lost) ||
			    (!state.evap_valid && evap_lost)) {
				LOG_WRN("triple control sensor timeout, compressor off");
				relay_set(false);
				return;
			}
			bool stop = (state.sensor_valid &&
				     state.temperature_c10 <= state.cfg.setpoint_c10 - half) ||
				    (state.cold_valid &&
				     state.cold_c10 <= state.cfg.air_sp_c10 - half) ||
				    (state.evap_valid &&
				     state.evap_c10 <= state.cfg.evap_off_c10);

			if (stop && stop_allowed) {
				relay_set(false);
			}
			return;
		}
		if (state.sensor_valid && state.cold_valid && state.evap_valid &&
		    state.temperature_c10 >= state.cfg.setpoint_c10 + half &&
		    state.cold_c10 > state.cfg.air_sp_c10 - half &&
		    state.evap_c10 >= state.cfg.evap_on_c10 &&
		    state.evap_c10 > state.cfg.evap_off_c10 && start_allowed) {
			relay_set(true);
		}
		return;

	case CTRL_ALGO_AIR:
		if (!state.cold_valid) {
			/* Hold the current state for the grace period, then give up
			 * rather than running the compressor blind.
			 */
			if (state.relay_on && air_lost) {
				LOG_WRN("air sensor timeout, compressor off");
				relay_set(false);
			}
			return;
		}
		if (!state.relay_on && state.cold_c10 >= state.cfg.setpoint_c10 + half &&
		    start_allowed) {
			relay_set(true);
		} else if (state.relay_on && state.cold_c10 <= state.cfg.setpoint_c10 - half &&
			   stop_allowed) {
			relay_set(false);
		}
		return;

	case CTRL_ALGO_EVAP:
		/* Classic single bulb thermostat: cycle straight on the evaporator. */
		if (!state.evap_valid) {
			if (state.relay_on && evap_lost) {
				LOG_WRN("evaporator timeout, compressor off");
				relay_set(false);
			}
			return;
		}
		if (!state.relay_on && state.evap_c10 >= state.cfg.evap_on_c10 && start_allowed) {
			relay_set(true);
		} else if (state.relay_on && state.evap_c10 <= state.cfg.evap_off_c10 &&
			   stop_allowed) {
			relay_set(false);
		}
		return;

	case CTRL_ALGO_DUAL:
	default:
		/* Two bellows behaviour: cut in on the evaporator (which also means
		 * the frost has melted), cut out on the air reaching its target,
		 * with the evaporator acting as a frost limit on the way down.
		 *
		 * If one probe is missing the other one keeps its protection
		 * rather than running without any limit at all.
		 */
		if (!state.evap_valid && !state.cold_valid) {
			if (state.relay_on && air_lost && evap_lost) {
				LOG_WRN("control sensors lost, compressor off");
				relay_set(false);
			}
			return;
		}

		if (state.relay_on) {
			bool stop = false;

			if (state.cold_valid && state.cold_c10 <= state.cfg.air_sp_c10 - half) {
				stop = true;
			}
			if (state.evap_valid && state.evap_c10 <= state.cfg.evap_off_c10) {
				stop = true;
			}
			if (stop && stop_allowed) {
				relay_set(false);
			}
			return;
		}

		if (state.evap_valid && state.evap_c10 < state.cfg.evap_on_c10) {
			return; /* frost has not melted yet */
		}
		if (state.cold_valid && state.cold_c10 < state.cfg.air_sp_c10 - half) {
			return; /* box is already cold enough */
		}
		if (start_allowed) {
			relay_set(true);
		}
		return;

	case CTRL_ALGO_WALL:
		if (!state.sensor_valid) {
			if (state.relay_on && wall_lost) {
				LOG_WRN("liner sensor timeout, compressor off");
				relay_set(false);
			}
			return;
		}
		if (!state.relay_on && state.temperature_c10 >= state.cfg.setpoint_c10 + half &&
		    start_allowed) {
			relay_set(true);
		} else if (state.relay_on &&
			   state.temperature_c10 <= state.cfg.setpoint_c10 - half &&
			   stop_allowed) {
			relay_set(false);
		}
		return;
	}
}

void read_sensor(void)
{
	struct sensor_value temp, hum;
	int rc = -ENODEV;

	if (device_is_ready(sht)) {
		rc = sensor_sample_fetch(sht);
		if (rc == 0) {
			rc = sensor_channel_get(sht, SENSOR_CHAN_AMBIENT_TEMP, &temp);
		}
		if (rc == 0) {
			rc = sensor_channel_get(sht, SENSOR_CHAN_HUMIDITY, &hum);
		}
	}

	if (rc == 0) {
		state.temperature_c10 = (int32_t)(sensor_value_to_double(&temp) * 10.0);
		state.humidity_x10 = (int32_t)(sensor_value_to_double(&hum) * 10.0);
		state.sensor_valid = true;
		state.sensor_ok_ms = k_uptime_get();
		sensor_fail_count = 0;
		sensor_last_err = 0;
		return;
	}

	sensor_fail_count++;
	sensor_last_err = rc;
	state.sensor_valid = false;

	/* A glitched transfer can leave the sensor holding SDA low, after which
	 * every access fails until the bus is clocked free and the sensor is
	 * reset. Try on the third failure, then every ten seconds.
	 */
	if (sensor_fail_count == 3 || (sensor_fail_count % 100) == 0) {
		int rrc = i2c_recover_bus(sht_bus);

		sensor_soft_reset();
		LOG_WRN("sensor read failed (%d), recovery rc=%d, fails=%u",
			rc, rrc, (unsigned int)sensor_fail_count);
	}
}

/* Spacing of history points, derived from the configured graph window so the
 * whole plot always covers graph_min minutes.
 */
uint32_t  hist_period_ms(void)
{
	uint32_t period = (uint32_t)state.cfg.graph_min * 60000U / HIST_LEN;

	if (period < HIST_PERIOD_MS) {
		period = HIST_PERIOD_MS;
	}
	return period;
}

void  history_sample(void)
{
	int64_t now = k_uptime_get();

	if (now - state.hist_ms < hist_period_ms()) {
		return;
	}
	state.hist_ms = now;
	state.hist[state.hist_pos] = state.sensor_valid ? (int16_t)state.temperature_c10
							: INT16_MIN;
	state.hist_pos = (state.hist_pos + 1) % HIST_LEN;
	if (state.hist_count < HIST_LEN) {
		state.hist_count++;
	}
}

int16_t  history_at(int i)
{
	int idx = (state.hist_pos - state.hist_count + i + HIST_LEN) % HIST_LEN;

	return state.hist[idx];
}

/* Least squares slope of the stored samples over the last RATE_WINDOW_S
 * seconds, reported in 0.1 C per hour.  Endpoint differences were far too
 * noisy once the sampling period dropped to a second.
 */
void  rate_update(void)
{
	int period_s = (int)(hist_period_ms() / 1000);
	int n = state.hist_count;
	int start = 0;
	int64_t sx = 0, sy = 0, sxx = 0, sxy = 0;
	int64_t used = 0;
	int64_t denom, num, slope;

	if (period_s < 1) {
		period_s = 1;
	}
	if (n < 4) {
		state.rate_valid = false;
		return;
	}

	while (start < n - 3 && (int64_t)(n - 1 - start) * period_s > RATE_WINDOW_S) {
		start++;
	}
	if ((int64_t)(n - 1 - start) * period_s < 20) {
		state.rate_valid = false;
		return;
	}

	for (int i = start; i < n; i++) {
		int16_t v = history_at(i);
		int64_t x;

		if (v == INT16_MIN) {
			continue;
		}
		x = (int64_t)(i - start) * period_s;
		sx += x;
		sy += v;
		sxx += x * x;
		sxy += x * v;
		used++;
	}

	if (used < 3) {
		state.rate_valid = false;
		return;
	}

	denom = used * sxx - sx * sx;
	num = used * sxy - sx * sy;
	if (denom == 0) {
		state.rate_valid = false;
		return;
	}

	slope = num * 3600 / denom;

	if (state.rate_valid) {
		state.rate_c10_per_h = (int32_t)((state.rate_c10_per_h * 3 + slope) / 4);
	} else {
		state.rate_c10_per_h = (int32_t)slope;
	}
	state.rate_valid = true;
}

/* Seconds left before the compressor may switch again (minimum on/off time). */
int32_t  protection_remaining_s(void)
{
	int64_t elapsed_s = (k_uptime_get() - state.relay_changed_ms) / 1000;
	int32_t limit = state.relay_on ? (int32_t)state.cfg.min_on_s
				     : (int32_t)state.cfg.min_off_s;
	int32_t remaining = limit - (int32_t)elapsed_s;

	return remaining > 0 ? remaining : 0;
}
/* Cold compartment probe.  The DHT22 is a slow one wire part: one sample every
 * couple of seconds, and a failed read simply keeps the old value marked
 * invalid until the next attempt.
 */
static uint32_t cold_fail_count;

uint32_t control_cold_fail_count(void)
{
	return cold_fail_count;
}

void read_cold_sensor(void)
{
	struct sensor_value temp;
	struct sensor_value hum;
	int rc;

	if (!device_is_ready(cold)) {
		cold_fail_count++;
		state.cold_valid = false;
		if (cold_fail_count == 1) {
			LOG_ERR("cold probe device not ready");
		}
		return;
	}

	/* The DHT22 occasionally misses the first handshake, one retry is cheap
	 * compared to waiting two more seconds.
	 */
	for (int attempt = 0; attempt < 2; attempt++) {
		rc = sensor_sample_fetch(cold);
		if (rc == 0) {
			rc = sensor_channel_get(cold, SENSOR_CHAN_AMBIENT_TEMP, &temp);
		}
		if (rc == 0) {
			rc = sensor_channel_get(cold, SENSOR_CHAN_HUMIDITY, &hum);
		}
		if (rc == 0) {
			break;
		}
	}

	if (rc < 0) {
		cold_fail_count++;
		state.cold_valid = false;
		if ((cold_fail_count % 10) == 1) {
			LOG_WRN("cold probe read failed (%d), fails=%u", rc,
				(unsigned int)cold_fail_count);
		}
		return;
	}

	state.cold_c10 = (int32_t)(sensor_value_to_double(&temp) * 10.0);
	state.cold_hum_x10 = (int32_t)(sensor_value_to_double(&hum) * 10.0);
	state.cold_valid = true;
	state.cold_ok_ms = k_uptime_get();
	cold_fail_count = 0;
}
/* Evaporator probe: MAX31865 over SPI.  Read once a second, the part settles
 * much faster than that but there is no reason to hammer it.
 */
static uint32_t evap_fail_count;

uint32_t control_evap_fail_count(void)
{
	return evap_fail_count;
}

void read_evap_sensor(void)
{
	struct sensor_value temp;
	int32_t val;
	int rc;

	if (!device_is_ready(evap)) {
		evap_fail_count++;
		state.evap_valid = false;
		if (evap_fail_count == 1) {
			LOG_ERR("evaporator probe device not ready");
		}
		return;
	}

	rc = sensor_sample_fetch(evap);
	if (rc == 0) {
		rc = sensor_channel_get(evap, SENSOR_CHAN_AMBIENT_TEMP, &temp);
	}
	if (rc < 0) {
		evap_fail_count++;
		state.evap_valid = false;
		if ((evap_fail_count % 60) == 1) {
			LOG_WRN("evaporator probe read failed (%d), fails=%u", rc,
				(unsigned int)evap_fail_count);
		}
		return;
	}

	val = (int32_t)(sensor_value_to_double(&temp) * 10.0);

	/* The MAX31865 reports all zeros for an open RTD, which the driver turns
	 * into about -255 C.  Anything outside a plausible evaporator range means
	 * "not connected" or a wiring fault rather than a real reading.
	 */
	if (val < -1000 || val > 3000) {
		evap_fail_count++;
		state.evap_valid = false;
		if ((evap_fail_count % 60) == 1) {
			LOG_WRN("evaporator probe out of range (%d), not connected?", val);
		}
		return;
	}

	state.evap_c10 = val;
	state.evap_valid = true;
	state.evap_ok_ms = k_uptime_get();
	evap_fail_count = 0;
}
/* Compile time configuration of the evaporator front end, reported by the API
 * so a wrong wiring/Rref assumption can be spotted without a serial console.
 */
const char *control_evap_config(void)
{
	static char cfg[32];

	if (cfg[0] == '\0') {
		snprintk(cfg, sizeof(cfg), "%s R0=%u Rref=%u",
			 DT_PROP(DT_NODELABEL(evap_probe), maxim_3_wire) ? "3w" : "2/4w",
			 (unsigned int)DT_PROP(DT_NODELABEL(evap_probe), resistance_at_zero),
			 (unsigned int)DT_PROP(DT_NODELABEL(evap_probe), resistance_reference));
	}
	return cfg;
}
/* Least squares trend over the last five minutes, in 0.1 C/h. Events can
 * add many points within a second, so count each timestamp only once and
 * require both enough samples and a useful time span.
 */
static bool probe_slope(size_t start, size_t count, int which, int32_t *out)
{
	int64_t sx = 0, sy = 0, sxx = 0, sxy = 0, used = 0;
	int64_t denom, num;
	uint32_t now_s = (uint32_t)(k_uptime_get() / 1000);
	uint32_t t0 = 0, last_s = 0;

	for (size_t i = start; i < count; i++) {
		struct hist_rec r;
		int32_t v;

		if (!history_get(true, i, &r)) {
			break;
		}
		if (r.t_s > now_s || now_s - r.t_s > RATE_WINDOW_S ||
		    (used > 0 && r.t_s <= last_s)) {
			continue;
		}
		switch (which) {
		case 0:
			v = r.cab;
			break;
		case 1:
			v = r.cold;
			break;
		default:
			v = r.evap;
			break;
		}
		uint8_t valid_flag = which == 0 ? HIST_F_CAB :
				     which == 1 ? HIST_F_COLD : HIST_F_EVAP;

		if (v == INT16_MIN || !(r.flags & valid_flag)) {
			continue;
		}
		if (used == 0) {
			t0 = r.t_s;
		}
		last_s = r.t_s;

		int64_t x = (int64_t)(r.t_s - t0);
		sx += x;
		sy += v;
		sxx += x * x;
		sxy += x * v;
		used++;
	}

	if (used < 8 || last_s - t0 < 30 || now_s - last_s > 15) {
		return false;
	}

	denom = used * sxx - sx * sx;
	num = used * sxy - sx * sy;
	if (denom == 0) {
		return false;
	}

	*out = (int32_t)(num * 3600 / denom);
	return true;
}

void rate_update_probes(void)
{
	size_t count = history_count(true);
	int32_t v;

	state.cold_rate_valid = state.cold_valid && probe_slope(0, count, 1, &v);
	if (state.cold_rate_valid) {
		state.cold_rate_c10_h = v;
	}
	state.evap_rate_valid = state.evap_valid && probe_slope(0, count, 2, &v);
	if (state.evap_rate_valid) {
		state.evap_rate_c10_h = v;
	}
}
