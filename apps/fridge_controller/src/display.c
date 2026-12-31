/* SPDX-License-Identifier: MIT
 *
 * Framebuffer helpers: rotation, colour byte order, font rendering and the
 * dirty row bookkeeping used for partial refresh.
 */

#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>

#include "fridge.h"
#include "font5x7.h"

static uint16_t fb[PANEL_W * PANEL_H];
static uint8_t dirty_row[PANEL_H];
int ui_w = PANEL_W;
int ui_h = PANEL_H;

static const struct device *const display = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));

int ui_width(void)
{
	return ui_w;
}

int ui_height(void)
{
	return ui_h;
}

bool display_ready(void)
{
	return device_is_ready(display);
}

/* Leave blanking mode once the panel driver is ready. */
void ui_init(void)
{
	if (device_is_ready(display)) {
		(void)display_blanking_off(display);
	}
}

void  ui_set_rotation(int32_t rotation)
{
	switch (rotation) {
	case 90:
	case 270:
		ui_w = PANEL_H;
		ui_h = PANEL_W;
		break;
	default:
		ui_w = PANEL_W;
		ui_h = PANEL_H;
		break;
	}
}

/* This panel latches RGB565 pixels with the opposite byte order: a pure green
 * 0x07e0 reaches the glass as 0xe007 (red), cyan as yellow and mid grey as
 * dark blue.  Swapping the two bytes fixes all of them at once.  Kept as a
 * run time switch so it can be toggled from the shell.
 */
static inline uint16_t fix_color(uint16_t color)
{
	if (!state.swap_bytes) {
		return color;
	}
	return (uint16_t)((color >> 8) | (color << 8));
}

inline void  px(int x, int y, uint16_t color)
{
	int fx, fy;

	if (x < 0 || y < 0 || x >= ui_w || y >= ui_h) {
		return;
	}

	switch (state.cfg.rotation) {
	case 90:
		fx = y;
		fy = x;
		break;
	case 180:
		fx = PANEL_W - 1 - x;
		fy = PANEL_H - 1 - y;
		break;
	case 270:
		fx = PANEL_W - 1 - y;
		fy = PANEL_H - 1 - x;
		break;
	default:
		fx = x;
		fy = y;
		break;
	}
	color = fix_color(color);
	if (fb[fy * PANEL_W + fx] == color) {
		return;
	}
	fb[fy * PANEL_W + fx] = color;
	dirty_row[fy] = 1;
}

void  fill_rect(int x, int y, int w, int h, uint16_t color)
{
	for (int j = 0; j < h; j++) {
		for (int i = 0; i < w; i++) {
			px(x + i, y + j, color);
		}
	}
}

void  draw_rect(int x, int y, int w, int h, uint16_t color)
{
	for (int i = 0; i < w; i++) {
		px(x + i, y, color);
		px(x + i, y + h - 1, color);
	}
	for (int j = 0; j < h; j++) {
		px(x, y + j, color);
		px(x + w - 1, y + j, color);
	}
}

void  draw_char(int x, int y, char ch, uint16_t color, int scale)
{
	const uint8_t *glyph;
	unsigned char c = (unsigned char)ch;

	if (c < 0x20 || c > 0x7e) {
		c = ' ';
	}
	glyph = font5x7[c - 0x20];

	for (int col = 0; col < 5; col++) {
		for (int row = 0; row < 7; row++) {
			if (glyph[col] & BIT(row)) {
				if (scale == 1) {
					px(x + col, y + row, color);
				} else {
					fill_rect(x + col * scale, y + row * scale,
						  scale, scale, color);
				}
			}
		}
	}
}

void  draw_text(int x, int y, const char *text, uint16_t color, int scale)
{
	while (*text) {
		draw_char(x, y, *text++, color, scale);
		x += 6 * scale;
	}
}

int  text_width(const char *text, int scale)
{
	return (int)strlen(text) * 6 * scale;
}

void  draw_text_center(int y, const char *text, uint16_t color, int scale)
{
	draw_text((ui_w - text_width(text, scale)) / 2, y, text, color, scale);
}

/* Format a value scaled by ten as "-12.3".  Written by hand instead of with
 * printf so the fixed size buffers cannot trigger a truncation warning.
 */
void  format_c10(char *buf, size_t len, int32_t value)
{
	int32_t whole = value / 10;
	int32_t frac = value % 10;
	int32_t mag = whole < 0 ? -whole : whole;
	size_t pos = 0;

	if (frac < 0) {
		frac = -frac;
	}
	if (len < 8) {
		if (len > 0) {
			buf[0] = '\0';
		}
		return;
	}

	if (value < 0) {
		buf[pos++] = '-';
	}
	if (mag >= 100) {
		buf[pos++] = (char)('0' + (mag / 100) % 10);
	}
	if (mag >= 10) {
		buf[pos++] = (char)('0' + (mag / 10) % 10);
	}
	buf[pos++] = (char)('0' + mag % 10);
	buf[pos++] = '.';
	buf[pos++] = (char)('0' + frac);
	buf[pos] = '\0';
}

/* Push only the rows whose pixels actually changed.  The whole UI is still
 * composed in RAM every frame (cheap), but a static screen now costs a few
 * hundred bytes of SPI traffic instead of 40 KB.
 */
void flush_dirty(void)
{
	static bool first_frame = true;
	int y = 0;

	/* The panel holds random contents after power on while our framebuffer
	 * starts all black, so a partial diff would never write those rows.
	 * Push the whole screen once.
	 */
	if (first_frame) {
		first_frame = false;
		memset(dirty_row, 1, sizeof(dirty_row));
	}

	while (y < PANEL_H) {
		int start;
		struct display_buffer_descriptor desc;

		while (y < PANEL_H && dirty_row[y] == 0) {
			y++;
		}
		if (y >= PANEL_H) {
			break;
		}
		start = y;
		while (y < PANEL_H && dirty_row[y] != 0) {
			y++;
		}

		desc.buf_size = (uint32_t)(y - start) * PANEL_W * sizeof(uint16_t);
		desc.width = PANEL_W;
		desc.height = (uint32_t)(y - start);
		desc.pitch = PANEL_W;
		desc.frame_incomplete = false;

		(void)display_write(display, 0, start, &desc, &fb[start * PANEL_W]);
	}

	memset(dirty_row, 0, sizeof(dirty_row));
}
