/* SPDX-License-Identifier: MIT
 * F22 Pro live kp@10010000/kpd-hw-init-map, expressed as HID keyboard usages
 * (USB HID Usage Tables, Keyboard/Keypad page 7). The Menu softkey is top left.
 * Keep consumer Home separate: keyboard Home moves the insertion point instead.
 */
#ifndef REDWOOD_F22_KEYPAD_H
#define REDWOOD_F22_KEYPAD_H
#include <stdbool.h>
#include <stdint.h>

#define F22_MATRIX_KEYS 72
struct f22_key_binding { uint16_t button, usage; };
static const struct f22_key_binding f22_bindings[F22_MATRIX_KEYS] = {
    [0]  = {REDWOOD_BUTTON_VOLUME_DOWN, 0},
    [2]  = {0, 0x51}, /* down */
    [3]  = {0, 0x4f}, /* right */
    [6]  = {0, 0x50}, /* left */
    [7]  = {0, 0x52}, /* up */
    [12] = {0, 0x29}, /* Back -> Escape */
    [15] = {REDWOOD_BUTTON_HOME, 0}, /* top-left Menu -> system Home */
    [16] = {0, 0x2c}, /* OK -> Space (Full Keyboard Access activate) */
    [29] = {0, 0x26}, /* 9 */
    [30] = {0, 0x2b}, /* * -> Tab: enter focus / advance between groups */
    [33] = {0, 0x25}, /* 8 */
    [34] = {0, 0x24}, /* 7 */
    [57] = {0, 0x23}, /* 6 */
    [58] = {0, 0x27}, /* 0 */
    [61] = {0, 0x22}, /* 5 */
    [62] = {0, 0x21}, /* 4 */
    [66] = {0, 0x20}, /* 3 */
    [70] = {0, 0x1f}, /* 2 */
    [71] = {0, 0x1e}, /* 1 */
};

/* Two equal samples to change state; a held key emits one down, then one up.
 * Repeat belongs to iOS's keyboard service, not the keypad poller. */
struct f22_key_state { bool down, seen; };
static inline bool f22_key_changed(struct f22_key_state *key, bool down) {
    bool changed = down == key->seen && down != key->down;
    if (changed) key->down = down;
    key->seen = down;
    return changed;
}
static inline bool f22_matrix_down(const uint32_t mem[5], unsigned index) {
    return index < F22_MATRIX_KEYS && !(mem[index / 16] & (1u << (index % 16)));
}
#endif
