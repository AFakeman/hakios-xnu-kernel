/* SPDX-License-Identifier: MIT
 * Host regression checks for the real matrix decoder and virtual key sender.
 * No Apple headers, kernel or phone required. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#define REDWOOD_BUTTON_VOLUME_DOWN 3
#define REDWOOD_BUTTON_HOME 4
#include "../../xnu/files/bsd/dev/redwood_f22_keypad.h"
#include "redwood_keyboard.h"
struct redwood_touch { uint64_t time; uint32_t type, finger, x, y; };
_Static_assert(sizeof(struct redwood_touch) == 24, "protocol size");
typedef int Boolean;
typedef void *IOHIDServiceClientRef;
typedef void *CFMutableDictionaryRef;
typedef void *CFDataRef;
typedef void *CFNumberRef;
typedef struct event { uint64_t time; unsigned page, usage, down, built_in; } *IOHIDEventRef;
#define FIELD_IS_BUILT_IN 4
#define CFSTR(x) (x)
static const void *kCFBooleanTrue = (void *)1;
static struct event made, sent[1024];
static unsigned count;
static bool fail_create, fail_dispatch;
static void say(const char *format, ...) { (void)format; }
static int sysctlbyname(const char *name, void *old, void *size, void *value, size_t n) {
    (void)name; (void)old; (void)size; (void)value; (void)n; return 0;
}
static uint64_t mach_absolute_time(void) { return 1234; }
static IOHIDEventRef IOHIDEventCreateKeyboardEvent(void *allocator, uint64_t time, unsigned page, unsigned usage, Boolean down, unsigned options) {
    (void)allocator; (void)options;
    made = (struct event){.time=time, .page=page, .usage=usage, .down=down};
    return fail_create ? NULL : &made;
}
static void IOHIDEventSetIntegerValue(IOHIDEventRef event, unsigned field, unsigned value) {
    assert(field == FIELD_IS_BUILT_IN); event->built_in = value;
}
static Boolean IOHIDVirtualServiceClientDispatchEvent(IOHIDServiceClientRef service, IOHIDEventRef event) {
    assert(service); if (fail_dispatch) return false;
    assert(count < 1024); sent[count++] = *event; return true;
}
static void CFRelease(const void *ref) { assert(ref); }
static CFDataRef CFDataCreate(void *allocator, const uint8_t *data, size_t size) {
    (void)allocator;
    assert(size > 40 && data[0] == 5 && data[1] == 1 && data[2] == 9 && data[3] == 6 && data[size-1] == 0xc0);
    return (void *)data;
}
static CFNumberRef number(int value) { return (void *)(uintptr_t)(value + 1); }
static unsigned properties;
static void CFDictionarySetValue(CFMutableDictionaryRef dict, const char *key, const void *value) {
    assert(dict && key && value); properties++;
}
#include "f22_virtual_keyboard.h"

static void key(unsigned usage, bool down) {
    struct redwood_touch t = {.time=42, .type=down ? REDWOOD_KEY_DOWN : REDWOOD_KEY_UP, .finger=usage};
    f22_send_keyboard((void *)1, &t);
}
int main(void) {
    const unsigned indices[] = {71,70,66,62,61,57,34,33,29,58};
    for (unsigned i=0; i<10; i++) assert(f22_bindings[indices[i]].usage == 0x1e + i);
    assert(f22_bindings[15].button == REDWOOD_BUTTON_HOME && !f22_bindings[15].usage);
    assert(!f22_bindings[16].button && f22_bindings[16].usage == 0x2c);
    assert(f22_bindings[12].usage == 0x29);
    assert(f22_bindings[30].usage == 0x2b);
    assert(f22_bindings[2].usage == 0x51 && f22_bindings[3].usage == 0x4f);
    assert(f22_bindings[6].usage == 0x50 && f22_bindings[7].usage == 0x52);
    for (unsigned i=0; i<F22_MATRIX_KEYS; i++) {
        uint32_t mem[5] = {0xffff,0xffff,0xffff,0xffff,0xffff};
        mem[i/16] &= ~(1u << (i%16));
        for (unsigned j=0; j<F22_MATRIX_KEYS; j++) assert(f22_matrix_down(mem,j) == (i==j));
        assert(!f22_matrix_down(mem,72));
    }
    struct f22_key_state state = {0};
    assert(!f22_key_changed(&state,true));
    assert(!f22_key_changed(&state,false)); /* bounce */
    assert(!f22_key_changed(&state,true));
    assert(f22_key_changed(&state,true) && state.down);
    for (int i=0;i<100;i++) assert(!f22_key_changed(&state,true));
    assert(!f22_key_changed(&state,false));
    assert(f22_key_changed(&state,false) && !state.down);
    key(0x52,true); key(0x52,true); key(0x2c,true);
    assert(count==2 && sent[0].page==7 && sent[0].usage==0x52 && sent[0].down && sent[0].built_in && sent[0].time==42);
    key(0x52,false); key(0x52,false);
    assert(count==3 && !sent[2].down && sent[2].usage==0x52 && f22_keys_held[0x2c]);
    f22_release_keyboard((void *)1);
    assert(count==4 && !sent[3].down && sent[3].usage==0x2c && !f22_keys_held[0x2c]);
    f22_release_keyboard(NULL); f22_release_keyboard((void *)1);
    key(0,true); key(3,true); key(256,true); key(0x29,false);
    struct redwood_touch invalid = {.type=4,.finger=0x29};
    f22_send_keyboard((void *)1,&invalid); f22_send_keyboard(NULL,&invalid);
    assert(count==4);
    fail_create=true; key(0x29,true); assert(!f22_keys_held[0x29]);
    fail_create=false; fail_dispatch=true; key(0x29,true); assert(!f22_keys_held[0x29]);
    fail_dispatch=false; key(0x29,true); assert(f22_keys_held[0x29]);
    fail_dispatch=true; key(0x29,false); assert(f22_keys_held[0x29]);
    fail_dispatch=false; f22_release_keyboard((void *)1); assert(!f22_keys_held[0x29]);
    f22_keyboard_properties((void *)1); assert(properties==4);
    puts("PASS: matrix banks, mapping, debounce, independent held keys, releases, invalid input and dispatch failures");
}
