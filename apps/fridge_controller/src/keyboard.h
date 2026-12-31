/* SPDX-License-Identifier: MIT
 *
 * On screen keyboard and Wi-Fi network picker.
 */

#ifndef KEYBOARD_H_
#define KEYBOARD_H_

#include <stdint.h>

void keyboard_open(uint8_t field);
void keyboard_key(int index);
void draw_keyboard(void);

void draw_scan_screen(void);
void scan_key(int index);

#endif /* KEYBOARD_H_ */