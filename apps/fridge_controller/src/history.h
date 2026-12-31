/* SPDX-License-Identifier: MIT */

#ifndef HISTORY_H_
#define HISTORY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Two rings: a short high resolution one for compressor behaviour and a long
 * coarse one for daily trends.
 */
#define HIST_FAST_CAP 512
#define HIST_SLOW_CAP 2048
#define HIST_FAST_PERIOD_S 5
#define HIST_SLOW_PERIOD_S 60

struct hist_rec {
	uint32_t t_s;   /* seconds since boot */
	int16_t cab;    /* cabinet temperature, 0.1 C, INT16_MIN when invalid */
	int16_t cold;   /* cold compartment, 0.1 C */
	int16_t evap;   /* evaporator, 0.1 C */
	uint8_t rh;     /* cold compartment relative humidity, % */
	uint8_t flags;  /* validity in the low nibble, reason in the high nibble */
} __packed;

#define HIST_F_RELAY 0x01u
#define HIST_F_CAB 0x02u
#define HIST_F_COLD 0x04u
#define HIST_F_EVAP 0x08u
#define HIST_F_REASON_SHIFT 4

#define HIST_R_SAMPLE 0u
#define HIST_R_BOOT 1u
#define HIST_R_RELAY_ON 2u
#define HIST_R_RELAY_OFF 3u
#define HIST_R_SENSOR_FAULT 4u
#define HIST_R_SENSOR_OK 5u
#define HIST_R_PROBE 6u

void history_init(void);
void history_tick(void);

/* true selects the fast ring, false the slow one. */
size_t history_count(bool fast);
bool history_get(bool fast, size_t index, struct hist_rec *out);
uint16_t history_period_s(bool fast);

#endif /* HISTORY_H_ */
