/* SPDX-License-Identifier: MIT
 *
 * Small glue layer between the controller core and the web front end.
 */

#include <string.h>

#include "fridge.h"
#include "fridge_api.h"

void fridge_request_redraw(void)
{
	ui_dirty = true;
}

/* ------------------------------------------------------------------------- */

void fridge_snapshot_get(struct fridge_snapshot *out)
{
	out->temp_c10 = state.temperature_c10;
	out->hum_x10 = state.humidity_x10;
	out->rate_c10_h = state.rate_c10_per_h;
	out->rate_valid = state.rate_valid;
	out->setpoint_c10 = state.cfg.setpoint_c10;
	out->graph_min = state.cfg.graph_min;
	out->hyst_c10 = state.cfg.hysteresis_c10;
	out->rotation = state.cfg.rotation;
	out->ctrl_algo = state.cfg.ctrl_algo;
	out->air_sp_c10 = state.cfg.air_sp_c10;
	out->cold_rate_c10_h = state.cold_rate_c10_h;
	out->cold_rate_valid = state.cold_rate_valid;
	out->evap_rate_c10_h = state.evap_rate_c10_h;
	out->evap_rate_valid = state.evap_rate_valid;
	out->evap_on_c10 = state.cfg.evap_on_c10;
	out->evap_off_c10 = state.cfg.evap_off_c10;
	out->cold_c10 = state.cold_c10;
	out->cold_hum_x10 = state.cold_hum_x10;
	out->evap_c10 = state.evap_c10;
	out->evap_valid = state.evap_valid;
	out->mcu_c10 = state.mcu_c10;
	out->mcu_valid = state.mcu_valid;
	out->cold_valid = state.cold_valid;
	out->min_on_s = state.cfg.min_on_s;
	out->min_off_s = state.cfg.min_off_s;
	out->protection_s = (uint32_t)protection_remaining_s();
	out->enabled = state.cfg.enabled != 0;
	out->relay_on = state.relay_on;
	out->relay_auto = state.relay_auto;
	out->sensor_ok = state.sensor_valid;
}

/* Flash writes must happen on the main thread, the HTTP threads have a much
 * smaller stack.
 */
int fridge_save_config(void)
{
	state.save_requested = true;
	return 0;
}
