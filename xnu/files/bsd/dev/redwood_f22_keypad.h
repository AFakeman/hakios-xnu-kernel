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
    [0]  = {REDWOOD_BUTTON_VOLUME_DOWN, 0}, /* volume up is the MT6358 home key */
    [2]  = {0, 0x51}, /* down */
    [3]  = {0, 0x4f}, /* right */
    [6]  = {0, 0x50}, /* left */
    [7]  = {0, 0x52}, /* up */
    [12] = {0, 0x2a}, /* top-right Back -> Backspace */
    [15] = {REDWOOD_BUTTON_HOME, 0}, /* top-left Menu -> system Home */
    [16] = {0, 0x2c}, /* OK -> Space (Full Keyboard Access activate) */
    [29] = {0, 0x26}, /* 9 */
    [30] = {0, 0x2b}, /* * -> Tab: enter focus / advance between groups */
    [33] = {0, 0x25}, /* 8 */
    [34] = {0, 0x24}, /* 7 */
    /* The three lower rows answer one index below the device tree's map
     * (its 57/58, 61/62, 66/67, 70/71): seen on the phone, key 1 at 70,
     * 4 at 61, 0 at 57, # at 66; nothing ever came from 71, 62, 58 or 67.
     * # (66) has no key of its own in HID page 7 and stays unbound. */
    [56] = {0, 0x23}, /* 6 */
    [57] = {0, 0x27}, /* 0 */
    [60] = {0, 0x22}, /* 5 */
    [61] = {0, 0x21}, /* 4 */
    [65] = {0, 0x20}, /* 3 */
    [69] = {0, 0x1f}, /* 2 */
    [70] = {0, 0x1e}, /* 1 */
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
