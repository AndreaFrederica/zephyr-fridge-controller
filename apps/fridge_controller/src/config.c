/* SPDX-License-Identifier: MIT
 *
 * Configuration model, validation and LittleFS JSON persistence.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/fs/fs.h>
#include <zephyr/fs/littlefs.h>
#include <zephyr/data/json.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>

#include "fridge.h"

LOG_MODULE_DECLARE(fridge, LOG_LEVEL_INF);

#define STORAGE_PARTITION storage_partition
#define STORAGE_PARTITION_ID PARTITION_ID(STORAGE_PARTITION)
#define CONFIG_PATH "/lfs1/fridge.json"
#define TEMP_PATH "/lfs1/fridge.tmp"

static struct fs_mount_t littlefs_mnt;
FS_LITTLEFS_DECLARE_DEFAULT_CONFIG(littlefs_storage);

bool ui_dirty;

struct fridge_state state = {
	.cfg = {
		.setpoint_c10 = 40,
		.hysteresis_c10 = 10,
		.min_on_s = 30,
		.min_off_s = 180,
		.enabled = 1,
		.rotation = 180,
		.graph_min = 2,
		.ctrl_algo = CTRL_ALGO_DUAL,
		.evap_on_c10 = -120,
		.evap_off_c10 = -260,
		.air_sp_c10 = 30,
	},
	.relay_auto = true,
	.swap_bytes = true,
};

static const struct json_obj_descr config_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct fridge_config, setpoint_c10, JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, hysteresis_c10, JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, min_on_s, JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, min_off_s, JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, enabled, JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, rotation, JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, graph_min, JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, ctrl_algo, JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, evap_on_c10, JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, evap_off_c10, JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct fridge_config, air_sp_c10, JSON_TOK_INT),
};

/* ------------------------------------------------------------------------- */

int  config_validate(const struct fridge_config *cfg)
{
	if (cfg->setpoint_c10 < SETPOINT_MIN_C10 ||
	    cfg->setpoint_c10 > SETPOINT_MAX_C10 ||
	    cfg->hysteresis_c10 < HYST_MIN_C10 || cfg->hysteresis_c10 > HYST_MAX_C10 ||
	    cfg->min_on_s > TIME_MAX_S || cfg->min_off_s > TIME_MAX_S ||
	    cfg->min_off_s < MIN_OFF_FLOOR_S ||
	    cfg->enabled > 1) {
		return -EINVAL;
	}

	if (cfg->rotation != 0 && cfg->rotation != 90 &&
	    cfg->rotation != 180 && cfg->rotation != 270) {
		return -EINVAL;
	}
	if (cfg->graph_min < GRAPH_MIN_MINUTES || cfg->graph_min > GRAPH_MAX_MINUTES) {
		return -EINVAL;
	}
	if (cfg->air_sp_c10 < SETPOINT_MIN_C10 || cfg->air_sp_c10 > SETPOINT_MAX_C10) {
		return -EINVAL;
	}
	if (cfg->ctrl_algo < CTRL_ALGO_WALL || cfg->ctrl_algo > CTRL_ALGO_TRIPLE) {
		return -EINVAL;
	}
	if (cfg->evap_on_c10 < -4000 || cfg->evap_on_c10 > 500 ||
	    cfg->evap_off_c10 < -4000 || cfg->evap_off_c10 > 500 ||
	    cfg->evap_off_c10 > cfg->evap_on_c10) {
		return -EINVAL;
	}
	return 0;
}

int  config_save(void)
{
	char json[256];
	struct fs_file_t file;
	int len;
	int rc;

	len = json_obj_encode_buf(config_descr, ARRAY_SIZE(config_descr),
				  &state.cfg, json, sizeof(json));
	if (len < 0) {
		return len;
	}
	len = (int)strlen(json);

	fs_file_t_init(&file);
	rc = fs_open(&file, TEMP_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (rc < 0) {
		return rc;
	}
	rc = fs_write(&file, json, len);
	if (rc >= 0) {
		rc = fs_sync(&file);
	}
	(void)fs_close(&file);
	if (rc < 0) {
		(void)fs_unlink(TEMP_PATH);
		return rc;
	}
	(void)fs_unlink(CONFIG_PATH);
	return fs_rename(TEMP_PATH, CONFIG_PATH);
}

int  config_load(void)
{
	char json[256];
	struct fs_file_t file;
	ssize_t len;
	struct fridge_config loaded = state.cfg;
	int rc;

	fs_file_t_init(&file);
	rc = fs_open(&file, CONFIG_PATH, FS_O_READ);
	if (rc < 0) {
		return rc;
	}
	len = fs_read(&file, json, sizeof(json) - 1);
	(void)fs_close(&file);
	if (len < 0) {
		return (int)len;
	}
	json[len] = '\0';
	rc = json_obj_parse(json, len, config_descr, ARRAY_SIZE(config_descr), &loaded);
	if (rc < 0 || config_validate(&loaded) < 0) {
		return -EINVAL;
	}
	state.cfg = loaded;
	ui_set_rotation(state.cfg.rotation);
	return 0;
}

int  storage_init(void)
{
	int rc;

	littlefs_mnt.type = FS_LITTLEFS;
	littlefs_mnt.fs_data = &littlefs_storage;
	littlefs_mnt.storage_dev = (void *)STORAGE_PARTITION_ID;
	littlefs_mnt.mnt_point = "/lfs1";

	rc = fs_mount(&littlefs_mnt);
	if (rc < 0) {
		LOG_ERR("LittleFS mount failed: %d", rc);
		return rc;
	}

	rc = config_load();
	if (rc == -ENOENT || rc == -EINVAL) {
		LOG_INF("Using default fridge configuration");
		return config_save();
	}
	return rc;
}

/* Parse "<int>", "<int>.<digit>" or "-<int>.<digit>" into tenths. */
int  parse_c10(const char *text, int32_t *out)
{
	char *end;
	long value = strtol(text, &end, 10);
	bool negative = text[0] == '-';

	if (*end == '\0') {
		value *= 10;
	} else if (*end == '.' && end[1] >= '0' && end[1] <= '9' && end[2] == '\0') {
		value = value * 10 + (negative ? -(end[1] - '0') : (end[1] - '0'));
	} else {
		return -EINVAL;
	}
	*out = (int32_t)value;
	return 0;
}

int fridge_set_value(const char *key, const char *value)
{
	struct fridge_config next = state.cfg;
	char *end;
	long long raw;
	int32_t c10;

	if (!strcmp(key, "setpoint-tenths")) {
		raw = strtoll(value, &end, 10);
		if (*end != '\0') {
			return -EINVAL;
		}
		next.setpoint_c10 = (int32_t)raw;
	} else if (!strcmp(key, "setpoint") || !strcmp(key, "hysteresis")) {
		if (parse_c10(value, &c10) < 0) {
			return -EINVAL;
		}
		if (!strcmp(key, "setpoint")) {
			next.setpoint_c10 = c10;
		} else {
			next.hysteresis_c10 = c10;
		}
	} else if (!strcmp(key, "mode")) {
		/* Runtime only, never persisted: "auto", "on" or "off". */
		if (!strcmp(value, "auto")) {
			state.relay_auto = true;
		} else if (!strcmp(value, "on") || !strcmp(value, "off")) {
			state.relay_auto = false;
			relay_set(!strcmp(value, "on"));
		} else {
			return -EINVAL;
		}
		ui_dirty = true;
		return 0;
	} else {
		raw = strtoll(value, &end, 10);
		if (*end != '\0') {
			return -EINVAL;
		}
		if (!strcmp(key, "ctrl-algo")) {
			next.ctrl_algo = (int32_t)raw;
		} else if (!strcmp(key, "air-sp")) {
			next.air_sp_c10 = (int32_t)raw;
		} else if (!strcmp(key, "evap-on")) {
			next.evap_on_c10 = (int32_t)raw;
		} else if (!strcmp(key, "evap-off")) {
			next.evap_off_c10 = (int32_t)raw;
		} else if (!strcmp(key, "rotation")) {
			next.rotation = (int32_t)raw;
		} else if (!strcmp(key, "min-on")) {
			next.min_on_s = (uint32_t)raw;
		} else if (!strcmp(key, "min-off")) {
			next.min_off_s = (uint32_t)raw;
		} else if (!strcmp(key, "enabled")) {
			next.enabled = (raw != 0);
		} else if (!strcmp(key, "graph")) {
			next.graph_min = (int32_t)raw;
		} else {
			return -EINVAL;
		}
	}

	if (config_validate(&next) < 0) {
		return -ERANGE;
	}
	state.cfg = next;
	ui_dirty = true;
	return 0;
}
