/* SPDX-License-Identifier: MIT
 *
 * Glue exposed by the controller core to the web front end.
 */

#ifndef FRIDGE_API_H_
#define FRIDGE_API_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct fridge_snapshot {
	int32_t temp_c10;
	int32_t hum_x10;
	int32_t rate_c10_h;
	int32_t setpoint_c10;
	int32_t hyst_c10;
	int32_t graph_min;
	int32_t rotation;
	int32_t ctrl_algo;
	int32_t air_sp_c10;
	int32_t cold_rate_c10_h;
	bool cold_rate_valid;
	int32_t evap_rate_c10_h;
	bool evap_rate_valid;
	int32_t evap_on_c10;
	int32_t evap_off_c10;
	int32_t cold_c10;
	int32_t cold_hum_x10;
	bool cold_valid;
	int32_t evap_c10;
	bool evap_valid;
	int32_t mcu_c10;
	bool mcu_valid;
	uint32_t min_on_s;
	uint32_t min_off_s;
	uint32_t protection_s;
	bool enabled;
	bool relay_on;
	bool relay_auto;
	bool sensor_ok;
	bool rate_valid;
};

void fridge_snapshot_get(struct fridge_snapshot *out);

/* key is one of: setpoint, hysteresis, min-on, min-off, enabled, graph.
 * value uses the same text syntax as the shell.
 */
int fridge_set_value(const char *key, const char *value);

int fridge_save_config(void);
void fridge_request_redraw(void);

#endif /* FRIDGE_API_H_ */
