/* SPDX-License-Identifier: MIT
 * Included in the pinned libredwood input section after make_service/send_button.
 * A Generic Desktop / Keyboard service identifies the attached keyboard; its
 * events carry Keyboard/Keypad page 7 usages (not consumer-control usages).
 */
#include "redwood_keyboard.h"
static bool f22_keys_held[F22_KEY_COUNT];
static unsigned f22_keyboard_logged;

static void f22_keyboard_log(const char *text) {
    say("%s\n", text);
    sysctlbyname("kern.redwood.say", NULL, NULL, (void *)text, strlen(text));
}

static Boolean f22_send_key(IOHIDServiceClientRef keyboard, uint64_t time, unsigned usage, bool down) {
    IOHIDEventRef event = IOHIDEventCreateKeyboardEvent(NULL, time, 7, usage, down, 0);
    if (event == NULL) return false;
    IOHIDEventSetIntegerValue(event, FIELD_IS_BUILT_IN, 1);
    Boolean sent = IOHIDVirtualServiceClientDispatchEvent(keyboard, event);
    CFRelease(event);
    return sent;
}

static void f22_send_keyboard(IOHIDServiceClientRef keyboard, const struct redwood_touch *t) {
    unsigned usage = t->finger;
    bool down = t->type == REDWOOD_KEY_DOWN;
    if (keyboard == NULL || (t->type != REDWOOD_KEY_DOWN && t->type != REDWOOD_KEY_UP) ||
        usage < 4 || usage >= F22_KEY_COUNT || f22_keys_held[usage] == down) return;
    Boolean sent = f22_send_key(keyboard, t->time, usage, down);
    if (sent) f22_keys_held[usage] = down;
    if (f22_keyboard_logged++ < 160) {
        char line[128];
        snprintf(line, sizeof(line), "f22keyboard: usage %#x %s dispatched %u", usage, down ? "down" : "up", sent);
        f22_keyboard_log(line);
    }
}

/* A read failure may have swallowed a release. Let every held key go before reopening. */
static void f22_release_keyboard(IOHIDServiceClientRef keyboard) {
    if (keyboard == NULL) return;
    for (unsigned usage = 4; usage < F22_KEY_COUNT; usage++) {
        if (f22_keys_held[usage] && f22_send_key(keyboard, mach_absolute_time(), usage, false))
            f22_keys_held[usage] = false;
    }
}

/* The descriptor is standard boot-keyboard layout; the virtual service dispatches
 * parsed events directly, so no raw report is passed to the descriptor. */
static void f22_keyboard_properties(CFMutableDictionaryRef properties) {
    static const uint8_t descriptor[] = {
        0x05,0x01, 0x09,0x06, 0xa1,0x01,
        0x05,0x07, 0x19,0xe0, 0x29,0xe7, 0x15,0x00, 0x25,0x01,
        0x75,0x01, 0x95,0x08, 0x81,0x02,
        0x75,0x08, 0x95,0x01, 0x81,0x01,
        0x05,0x08, 0x19,0x01, 0x29,0x05, 0x95,0x05, 0x75,0x01, 0x91,0x02,
        0x95,0x01, 0x75,0x03, 0x91,0x01,
        0x05,0x07, 0x19,0x00, 0x29,0xff, 0x15,0x00, 0x26,0xff,0x00,
        0x75,0x08, 0x95,0x06, 0x81,0x00, 0xc0
    };
    CFDataRef data = CFDataCreate(NULL, descriptor, sizeof(descriptor));
    CFNumberRef type = number(40), country = number(0);
    CFDictionarySetValue(properties, CFSTR("ReportDescriptor"), data);
    CFDictionarySetValue(properties, CFSTR("Keyboard"), kCFBooleanTrue);
    CFDictionarySetValue(properties, CFSTR("KeyboardType"), type);
    CFDictionarySetValue(properties, CFSTR("CountryCode"), country);
    CFRelease(data); CFRelease(type); CFRelease(country);
}
