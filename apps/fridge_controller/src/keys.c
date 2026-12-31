/* SPDX-License-Identifier: MIT
 *
 * Interrupt driven key handling: every edge schedules a short debounce work
 * item which re-reads the pins and forwards real transitions to the UI.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#include "fridge.h"

LOG_MODULE_DECLARE(fridge, LOG_LEVEL_INF);

#define KEY_DEBOUNCE_MS 25
#define KEY_MAX_PORTS 2

static const struct gpio_dt_spec keys[] = {
	GPIO_DT_SPEC_GET(DT_ALIAS(key1), gpios),
	GPIO_DT_SPEC_GET(DT_ALIAS(key2), gpios),
	GPIO_DT_SPEC_GET(DT_ALIAS(key3), gpios),
	GPIO_DT_SPEC_GET(DT_ALIAS(key4), gpios),
};

static bool key_stable[ARRAY_SIZE(keys)];
static struct k_sem key_sem;
static struct k_work_delayable key_debounce;

struct key_port {
	const struct device *port;
	struct gpio_callback cb;
	gpio_port_pins_t mask;
};

static struct key_port key_ports[KEY_MAX_PORTS];
static int key_port_count;

/* K3 + K4 held together for REBOOT_COMBO_MS restarts the controller. The
 * remaining time is published for the UI overlay.
 */
#define COMBO_TICK_MS 100

static struct k_work_delayable combo_work;
static int64_t combo_start_ms;
static bool combo_running;

int keys_reboot_countdown_ms(void)
{
	int32_t left;

	if (!combo_running) {
		return 0;
	}
	left = (int32_t)(REBOOT_COMBO_MS - (k_uptime_get() - combo_start_ms));
	return left > 0 ? left : 0;
}

static void combo_tick(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!combo_running) {
		return;
	}
	if (!(key_stable[2] && key_stable[3])) {
		combo_running = false;
		combo_start_ms = 0;
		ui_dirty = true;
		return;
	}
	if (k_uptime_get() - combo_start_ms >= REBOOT_COMBO_MS) {
		LOG_WRN("K3+K4 held, restarting");
		sys_reboot(SYS_REBOOT_COLD);
		return;
	}
	ui_dirty = true;
	(void)k_work_reschedule(&combo_work, K_MSEC(COMBO_TICK_MS));
}

static void key_apply(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		bool pressed = gpio_pin_get_dt(&keys[i]) > 0;

		if (pressed == key_stable[i]) {
			continue;
		}
		key_stable[i] = pressed;

		/* While K3 and K4 are held together the pair is a reboot gesture,
		 * not two menu presses.
		 */
		bool combo = key_stable[2] && key_stable[3];

		if (pressed && !(combo && (i == 2 || i == 3))) {
			ui_key((int)i);
			ui_dirty = true;
			k_sem_give(&key_sem);
		}
	}

	if (key_stable[2] && key_stable[3]) {
		if (!combo_running) {
			combo_running = true;
			combo_start_ms = k_uptime_get();
			(void)k_work_reschedule(&combo_work, K_MSEC(COMBO_TICK_MS));
		}
	} else if (combo_running) {
		combo_running = false;
		combo_start_ms = 0;
	}
}

static void key_debounce_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Re-read the pins after the bounce window instead of trusting the ISR. */
	key_apply();
}

static void key_isr(const struct device *port, struct gpio_callback *cb,
		    gpio_port_pins_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	(void)k_work_reschedule(&key_debounce, K_MSEC(KEY_DEBOUNCE_MS));
}

/* Interrupt driven: every key edge only schedules a short delayed work item,
 * which samples all keys and reports a change.  The physical pull-ups on the
 * key board keep the lines idle high, so ACTIVE_LOW means "pressed" is low.
 */
int  keys_init(void)
{
	int rc = 0;

	k_sem_init(&key_sem, 0, 1);
	k_work_init_delayable(&combo_work, combo_tick);
	k_work_init_delayable(&key_debounce, key_debounce_handler);

	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		const struct gpio_dt_spec *key = &keys[i];
		int slot = -1;

		if (!device_is_ready(key->port)) {
			LOG_ERR("key %u: gpio device not ready", (unsigned int)i);
			rc = -ENODEV;
			continue;
		}

		(void)gpio_pin_configure_dt(key, GPIO_INPUT);
		/* A key already held at boot must not count as the first press. */
		key_stable[i] = gpio_pin_get_dt(key) > 0;

		for (int p = 0; p < key_port_count; p++) {
			if (key_ports[p].port == key->port) {
				slot = p;
				break;
			}
		}
		if (slot < 0) {
			if (key_port_count == KEY_MAX_PORTS) {
				LOG_ERR("too many gpio ports for keys");
				rc = -ENOMEM;
				continue;
			}
			slot = key_port_count++;
			key_ports[slot].port = key->port;
			key_ports[slot].mask = 0;
		}

		key_ports[slot].mask |= (gpio_port_pins_t)BIT(key->pin);
	}

	for (int p = 0; p < key_port_count; p++) {
		gpio_init_callback(&key_ports[p].cb, key_isr, key_ports[p].mask);
		(void)gpio_add_callback(key_ports[p].port, &key_ports[p].cb);
	}

	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		if (!device_is_ready(keys[i].port)) {
			continue;
		}
		if (gpio_pin_interrupt_configure_dt(&keys[i], GPIO_INT_EDGE_BOTH) < 0) {
			LOG_ERR("key %u: cannot configure interrupt", (unsigned int)i);
			rc = -ENOTSUP;
		}
	}

	return rc;
}
/* Block the main loop until a key interrupts it or the timeout expires. */
void keys_wait(int32_t wait_ms)
{
	(void)k_sem_take(&key_sem, K_MSEC(wait_ms));
}
