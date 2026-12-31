/* SPDX-License-Identifier: MIT
 *
 * In-RAM history: a fast ring (5 s, ~43 min) for compressor behaviour and a
 * slow ring (60 s, ~34 h) for daily trends.  Both live in .noinit (SRAM1 on
 * this board) so they do not compete with the framebuffer for DRAM0.
 *
 * Everything is lost on a power cut by design: this is a diagnostic snapshot,
 * not an archive.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "fridge.h"
#include "history.h"

LOG_MODULE_REGISTER(history, LOG_LEVEL_INF);

#define HIST_MAGIC 0x32485246u /* "FRH2": bumped whenever the layout changes */

struct hist_ring {
	struct hist_rec recs[HIST_FAST_CAP];
};

struct hist_state {
	uint32_t magic;
	uint32_t fast_head;
	uint32_t fast_count;
	uint32_t slow_head;
	uint32_t slow_count;
};

static struct hist_rec fast_recs[HIST_FAST_CAP] __noinit;
static struct hist_rec slow_recs[HIST_SLOW_CAP] __noinit;
static struct hist_state hist __noinit;

static int64_t next_fast_ms;
static int64_t next_slow_ms;
static uint8_t last_flags;
static bool primed;

/* Accumulator for downsampling the fast ring into the slow one. */
static int32_t acc_cab;
static int32_t acc_cold;
static int32_t acc_evap;
static int32_t acc_rh;
static uint32_t acc_n;
static uint8_t acc_cab_n;
static uint8_t acc_cold_n;
static uint8_t acc_evap_n;
static uint8_t acc_rh_n;

static uint8_t current_flags(void)
{
	uint8_t f = 0;

	if (state.relay_on) {
		f |= HIST_F_RELAY;
	}
	if (state.sensor_valid) {
		f |= HIST_F_CAB;
	}
	if (state.cold_valid) {
		f |= HIST_F_COLD;
	}
	if (state.evap_valid) {
		f |= HIST_F_EVAP;
	}
	return f;
}

static void ring_put(struct hist_rec *ring, uint16_t cap, uint32_t *head, uint32_t *count,
		     const struct hist_rec *rec)
{
	ring[*head] = *rec;
	*head = (*head + 1) % cap;
	if (*count < cap) {
		(*count)++;
	}
}

/* Events go to both rings, periodic samples only to the ring they belong to. */
static void record(uint8_t reason, bool to_fast, bool to_slow)
{
	struct hist_rec rec;

	rec.t_s = (uint32_t)(k_uptime_get() / 1000);
	rec.cab = state.sensor_valid ? (int16_t)state.temperature_c10 : INT16_MIN;
	rec.cold = state.cold_valid ? (int16_t)state.cold_c10 : INT16_MIN;
	rec.evap = state.evap_valid ? (int16_t)state.evap_c10 : INT16_MIN;
	rec.rh = state.cold_valid ? (uint8_t)(state.cold_hum_x10 / 10) : 0;
	rec.flags = current_flags() | (uint8_t)(reason << HIST_F_REASON_SHIFT);

	if (to_fast) {
		ring_put(fast_recs, HIST_FAST_CAP, &hist.fast_head, &hist.fast_count, &rec);
	}
	if (to_slow) {
		ring_put(slow_recs, HIST_SLOW_CAP, &hist.slow_head, &hist.slow_count, &rec);
	}
}

void history_init(void)
{
	/* .noinit avoids consuming initialized DRAM, but does not guarantee that
	 * MCUboot left the old contents intact. Uptime also restarts at zero.
	 * Start a new session on every boot instead of trusting a stale magic.
	 */
	hist.magic = HIST_MAGIC;
	hist.fast_head = 0;
	hist.fast_count = 0;
	hist.slow_head = 0;
	hist.slow_count = 0;

	acc_cab = acc_cold = acc_evap = acc_rh = 0;
	acc_n = acc_cab_n = acc_cold_n = acc_evap_n = acc_rh_n = 0;

	next_fast_ms = k_uptime_get();
	next_slow_ms = k_uptime_get();
	primed = false;

	LOG_INF("history: fast %u x %us, slow %u x %us",
		(unsigned int)HIST_FAST_CAP, (unsigned int)HIST_FAST_PERIOD_S,
		(unsigned int)HIST_SLOW_CAP, (unsigned int)HIST_SLOW_PERIOD_S);
}

void history_tick(void)
{
	int64_t now = k_uptime_get();
	uint8_t flags = current_flags();

	if (!primed) {
		record(HIST_R_BOOT, true, true);
		last_flags = flags;
		primed = true;
		next_fast_ms = now + HIST_FAST_PERIOD_S * 1000;
		next_slow_ms = now + HIST_SLOW_PERIOD_S * 1000;
		return;
	}

	/* Transitions get their own record in both rings: the exact moment the
	 * compressor switched is what makes a short cycling fault diagnosable.
	 */
	if (flags != last_flags) {
		uint8_t reason;

		if ((flags ^ last_flags) & HIST_F_RELAY) {
			reason = (flags & HIST_F_RELAY) ? HIST_R_RELAY_ON : HIST_R_RELAY_OFF;
		} else if ((flags ^ last_flags) & HIST_F_CAB) {
			reason = (flags & HIST_F_CAB) ? HIST_R_SENSOR_OK : HIST_R_SENSOR_FAULT;
		} else {
			reason = HIST_R_PROBE;
		}

		record(reason, true, true);
		last_flags = flags;
		next_fast_ms = now + HIST_FAST_PERIOD_S * 1000;
		next_slow_ms = now + HIST_SLOW_PERIOD_S * 1000;
		return;
	}

	if (now >= next_fast_ms) {
		next_fast_ms = now + HIST_FAST_PERIOD_S * 1000;

		record(HIST_R_SAMPLE, true, false);

		if (state.sensor_valid) {
			acc_cab += state.temperature_c10;
			acc_cab_n++;
		}
		if (state.cold_valid) {
			acc_cold += state.cold_c10;
			acc_rh += state.cold_hum_x10 / 10;
			acc_cold_n++;
		}
		if (state.evap_valid) {
			acc_evap += state.evap_c10;
			acc_evap_n++;
		}
		acc_n++;
	}

	if (now >= next_slow_ms) {
		struct hist_rec rec;

		next_slow_ms = now + HIST_SLOW_PERIOD_S * 1000;

		rec.t_s = (uint32_t)(now / 1000);
		rec.cab = acc_cab_n ? (int16_t)(acc_cab / acc_cab_n) : INT16_MIN;
		rec.cold = acc_cold_n ? (int16_t)(acc_cold / acc_cold_n) : INT16_MIN;
		rec.evap = acc_evap_n ? (int16_t)(acc_evap / acc_evap_n) : INT16_MIN;
		rec.rh = acc_cold_n ? (uint8_t)(acc_rh / acc_cold_n) : 0;
		rec.flags = current_flags() | (HIST_R_SAMPLE << HIST_F_REASON_SHIFT);
		ring_put(slow_recs, HIST_SLOW_CAP, &hist.slow_head, &hist.slow_count, &rec);

		acc_cab = acc_cold = acc_evap = acc_rh = 0;
		acc_n = acc_cab_n = acc_cold_n = acc_evap_n = acc_rh_n = 0;
	}
}

size_t history_count(bool fast)
{
	uint32_t count;

	if (hist.magic != HIST_MAGIC) {
		return 0;
	}

	count = fast ? hist.fast_count : hist.slow_count;
	return count > (fast ? HIST_FAST_CAP : HIST_SLOW_CAP) ? (fast ? HIST_FAST_CAP : HIST_SLOW_CAP)
							    : count;
}

bool history_get(bool fast, size_t index, struct hist_rec *out)
{
	size_t count = history_count(fast);
	size_t pos;
	uint32_t head;

	if (index >= count) {
		return false;
	}

	head = fast ? hist.fast_head : hist.slow_head;
	pos = (head + (size_t)(fast ? HIST_FAST_CAP : HIST_SLOW_CAP) - count + index) %
	      (fast ? HIST_FAST_CAP : HIST_SLOW_CAP);

	*out = fast ? fast_recs[pos] : slow_recs[pos];
	return true;
}

uint16_t history_period_s(bool fast)
{
	return fast ? HIST_FAST_PERIOD_S : HIST_SLOW_PERIOD_S;
}
