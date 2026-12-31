/* SPDX-License-Identifier: MIT
 *
 * Serial firmware update: `fridge ota <bytes>` switches the console into an
 * OTA mode, reads a framed image into slot 1 and reboots through MCUboot.
 *
 * Framing (host -> device, one block at a time):
 *
 *   [len:1][payload:len]         len 0 terminates the image
 *
 * The device answers 'K' when the block is written, or 'N' on failure, so the
 * host never has to guess the UART timing.  On success the device reboots; on
 * timeout or error the shell is started again, so OTA mode is not a one way
 * door.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/devicetree/fixed-partitions.h>
#include <zephyr/dfu/flash_img.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_uart.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>

#include "ota_serial.h"

LOG_MODULE_REGISTER(ota_serial, LOG_LEVEL_INF);

#define OTA_BLOCK_MAX 128
#define OTA_BYTE_TIMEOUT_MS 3000

static const struct device *const console = DEVICE_DT_GET(DT_CHOSEN(zephyr_shell_uart));

static K_SEM_DEFINE(ota_sem, 0, 1);
static size_t ota_expected;

int ota_serial_request(size_t size)
{
	if (size == 0 || size > PARTITION_SIZE(slot1_partition)) {
		return -EINVAL;
	}
	ota_expected = size;
	k_sem_give(&ota_sem);
	return 0;
}

static bool read_exact(uint8_t *dst, size_t len)
{
	size_t got = 0;
	int64_t deadline = k_uptime_get() + OTA_BYTE_TIMEOUT_MS;

	while (got < len) {
		uint8_t ch;

		if (uart_poll_in(console, &ch) == 0) {
			dst[got++] = ch;
			deadline = k_uptime_get() + OTA_BYTE_TIMEOUT_MS;
			continue;
		}
		if (k_uptime_get() > deadline) {
			printk("OTA TIMEOUT %u/%u\n", (unsigned)got, (unsigned)len);
			return false;
		}
		k_msleep(1);
	}
	return true;
}

static void ota_thread(void *a, void *b, void *c)
{
	static uint8_t block[OTA_BLOCK_MAX];
	struct flash_img_context ctx;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		size_t left;
		bool ok = true;
		const struct shell *sh;

		k_sem_take(&ota_sem, K_FOREVER);

		/* Let the shell command print its answer and return first. */
		k_msleep(300);

		/* Take the console over: the shell backend re-arms its RX interrupt
		 * on its own, so it has to be stopped before we can own the UART.
		 * Handing it back on abort keeps OTA mode reversible.
		 */
		sh = shell_backend_uart_get_ptr();
		shell_stop(sh);
		uart_irq_rx_disable(console);

		/* A bare marker byte instead of a text line: the shell's escape
		 * sequences can split a line, a single byte cannot be mangled.
		 */
		uart_poll_out(console, '@');

		if (flash_img_init_id(&ctx, PARTITION_ID(slot1_partition)) < 0) {
			printk("OTA FLASH INIT FAILED\n");
			ok = false;
			goto restore;
		}

		left = ota_expected;

		while (left > 0) {
			uint8_t hdr;
			size_t want;

			if (!read_exact(&hdr, 1)) {
				ok = false;
				break;
			}
			if (hdr == 0) {
				break; /* host finished early */
			}
			want = MIN((size_t)hdr, left);
			if (hdr > OTA_BLOCK_MAX || !read_exact(block, want)) {
				printk("OTA BLOCK ERROR\n");
				ok = false;
				break;
			}
			if (flash_img_buffered_write(&ctx, block, want, false) < 0) {
				printk("OTA WRITE FAILED\n");
				ok = false;
				break;
			}
			left -= want;
			uart_poll_out(console, 'K');
		}

		if (ok && flash_img_buffered_write(&ctx, NULL, 0, true) < 0) {
			printk("OTA FLUSH FAILED\n");
			ok = false;
		}

		if (ok) {
			printk("OTA OK %u\n", (unsigned)ota_expected);
			(void)boot_request_upgrade(BOOT_UPGRADE_TEST);
			k_msleep(200);
			sys_reboot(SYS_REBOOT_COLD);
		}

restore:
		printk("OTA ABORT\n");
		uart_poll_out(console, 'N');
		uart_irq_rx_enable(console);
		shell_start(sh);
	}
}

K_THREAD_STACK_DEFINE(ota_stack, 2560);
static struct k_thread ota_tid_data;

void ota_serial_start(void)
{
	k_thread_create(&ota_tid_data, ota_stack, K_THREAD_STACK_SIZEOF(ota_stack),
			ota_thread, NULL, NULL, NULL, 6, 0, K_NO_WAIT);
	(void)k_thread_name_set(&ota_tid_data, "ota_serial");
}
