/* SPDX-License-Identifier: MIT
 * /dev/redwood-touch keyboard extension. The existing 24-byte record is unchanged:
 * finger is a USB HID Keyboard/Keypad (page 7) usage; x and y are zero.
 * Shared by the kernel overlay and libredwood.dylib, built independently.
 */
#ifndef REDWOOD_KEYBOARD_H
#define REDWOOD_KEYBOARD_H
#define REDWOOD_KEY_DOWN 6
#define REDWOOD_KEY_UP   7
#define F22_KEY_COUNT   256
#endif
