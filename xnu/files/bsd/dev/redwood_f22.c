/* SPDX-License-Identifier: APSL-2.0
 * F22 Pro native UI transport. Explicit boot args gate every hardware access.
 * Display geometry comes from the boot console, validated by the F22 loader.
 * Keypad facts: phone's live kp@10010000 node; register offsets independently
 * documented by MediaTek's hal_kpd.h (android.googlesource.com/kernel/mediatek,
 * android-mtk-3.18/drivers/input/keyboard/mediatek/mt8173/hal_kpd.h).
 * No PMIC, pin, clock or keypad configuration is changed in this first step.
 */
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <kern/startup.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <sys/redwood_input.h>
#include <sys/redwood_keyboard.h>
#include "redwood_f22_keypad.h"
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <console/video_console.h>
extern struct vc_info vinfo;
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define F22_WIDTH 640u
#define F22_HEIGHT 960u
#define F22_STRIDE (F22_WIDTH * 4u)
#define F22_BYTES (F22_STRIDE * F22_HEIGHT)
#define F22_FRAME_MAGIC 0x31463232u
static LCK_GRP_DECLARE(f22_group, "redwood-f22");
static LCK_MTX_DECLARE(f22_mutex, &f22_group);
static uint32_t frames, last_hash;
static vm_offset_t keypad, watchdog;
extern void loader_return(void);
static thread_call_t exit_call;
static void f22_exit_call(__unused thread_call_param_t a, __unused thread_call_param_t b) { loader_return(); }

/* The F22 Pro: darwin-board "f22pro" in /chosen (its loader puts it there). The shared X6826B drivers ask this before
 * doing anything only the F22 Pro needs. */
bool redwood_f22_board(void);
bool redwood_f22_board(void) {
    static int board = -1;
    if (board < 0) {
        DTEntry chosen;
        const void *value;
        unsigned length;
        board = SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
            SecureDTGetProperty(chosen, "darwin-board", &value, &length) == kSuccess &&
            length == sizeof("f22pro") && memcmp(value, "f22pro", sizeof("f22pro")) == 0;
    }
    return board == 1;
}
static bool f22_enabled(const char *arg) {
    uint32_t enabled = 0;
    return PE_parse_boot_argn(arg, &enabled, sizeof(enabled)) && enabled == 1 && redwood_f22_board();
}
extern int redwood_f22_charger_transfer(uint8_t reg,uint8_t *value,bool write);
int redwood_f22_charger_access(uint8_t reg,uint8_t *value,bool write);
int redwood_f22_charger_access(uint8_t reg,uint8_t *value,bool write) {
    if(!redwood_f22_board()||!value||reg>0x0b||(write&&reg>7))return EINVAL;
    lck_mtx_lock(&f22_mutex);
    int error=redwood_f22_charger_transfer(reg,value,write);
    lck_mtx_unlock(&f22_mutex);
    return error;
}
static bool f22_video(void) {
    return f22_enabled("f22_ui") && vinfo.v_baseaddr && vinfo.v_width == F22_WIDTH &&
        vinfo.v_height == F22_HEIGHT && vinfo.v_depth == 32 && vinfo.v_rowbytes == F22_STRIDE;
}
static int f22_info SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    uint32_t info[8] = {1,F22_WIDTH,F22_HEIGHT,F22_STRIDE,32,0,0,0};
    if (!f22_video()) return ENXIO;
    lck_mtx_lock(&f22_mutex); info[5] = frames; info[6] = last_hash; lck_mtx_unlock(&f22_mutex);
    return SYSCTL_OUT(req, info, sizeof(info));
}
static int f22_frame SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    uint32_t header[4], *pixels;
    uint32_t hash = 2166136261u;
    int error;
    if (!f22_video()) return ENXIO;
    if (req->newlen != sizeof(header) + F22_BYTES) return EINVAL;
    error = SYSCTL_IN(req, header, sizeof(header));
    if (error) return error;
    if (header[0] != F22_FRAME_MAGIC || header[1] != F22_WIDTH ||
        header[2] != F22_HEIGHT || header[3] != F22_STRIDE) return EINVAL;
    pixels = kalloc_data(F22_BYTES, Z_WAITOK);
    if (!pixels) return ENOMEM;
    error = SYSCTL_IN(req, pixels, F22_BYTES);
    if (!error) {
        volatile uint32_t *target = (volatile uint32_t *)vinfo.v_baseaddr;
        lck_mtx_lock(&f22_mutex);
        for (uint32_t i = 0; i < F22_BYTES / 4; i++) target[i] = pixels[i] | 0xff000000u;
        __asm__ volatile("dsb sy" ::: "memory");
        /* Read back what the scanout actually sees, not only the submitted buffer. */
        for (uint32_t i = 0; i < F22_BYTES / 4; i++) hash = (hash ^ target[i]) * 16777619u;
        frames++; last_hash = hash;
        if (f22_enabled("f22_feed")) {
            if (!watchdog) watchdog = ml_io_map(0x10007000, 0x1000);
            if (watchdog) *(volatile uint32_t *)(watchdog + 0x08) = 0x1971;
        }
        lck_mtx_unlock(&f22_mutex);
    }
    kfree_data(pixels, F22_BYTES);
    return error;
}
static int f22_keys SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    uint32_t state[8] = {1,0,0,0,0,0,0,0};
    if (!f22_enabled("f22_keypad")) return ENXIO;
    lck_mtx_lock(&f22_mutex);
    if (!keypad) keypad = ml_io_map(0x10010000, 0x1000);
    if (!keypad) { lck_mtx_unlock(&f22_mutex); return ENOMEM; }
    state[1] = *(volatile uint32_t *)(keypad + 0x00);
    for (unsigned i = 0; i < 5; i++) state[2+i] = *(volatile uint32_t *)(keypad + 0x04 + 4*i) & 0xffffu;
    state[7] = *(volatile uint32_t *)(keypad + 0x24);
    lck_mtx_unlock(&f22_mutex);
    return SYSCTL_OUT(req, state, sizeof(state));
}
static int f22_exit SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    uint32_t request = 0;
    int error;
    uint64_t deadline;
    if (!f22_enabled("f22_ui")) return ENXIO;
    if (req->newlen != sizeof(request)) return EINVAL;
    error = SYSCTL_IN(req, &request, sizeof(request));
    if (error || request != 1) return error ? error : EINVAL;
    lck_mtx_lock(&f22_mutex);
    if (!exit_call) exit_call = thread_call_allocate(f22_exit_call, NULL);
    if (!exit_call) { lck_mtx_unlock(&f22_mutex); return ENOMEM; }
    clock_interval_to_deadline(200, NSEC_PER_MSEC, &deadline);
    thread_call_enter_delayed(exit_call, deadline);
    lck_mtx_unlock(&f22_mutex);
    return 0;
}
extern int redwood_f22_touch_read(uint32_t out[24]);
static int f22_touch SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    uint32_t state[24];int error;
    lck_mtx_lock(&f22_mutex);error=redwood_f22_touch_read(state);lck_mtx_unlock(&f22_mutex);
    return error ? error : SYSCTL_OUT(req,state,sizeof(state));
}
extern int redwood_f22_touch_load(const uint8_t *fw, uint32_t len);
static int f22_touchfw SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    uint8_t *fw;int error;
    if (!req->newptr) return EINVAL;
    if (req->newlen < 5 || req->newlen > 65535 || req->newlen % 5) return EINVAL;
    fw = kalloc_data(req->newlen, Z_WAITOK);
    if (!fw) return ENOMEM;
    error = SYSCTL_IN(req, fw, req->newlen);
    if (!error) {lck_mtx_lock(&f22_mutex);error = redwood_f22_touch_load(fw, (uint32_t)req->newlen);lck_mtx_unlock(&f22_mutex);}
    kfree_data(fw, req->newlen);
    return error;
}
/* Display power and brightness for iOS. The panel backlight is the display PWM (live DT: lcd-backlight
 * led_mode 5, MediaTek's BLS/disp_pwm, disp_pwm@1100e000): enable 0x00 bit 0, CON_1 0x1c = high width
 * << 16 | period (LK leaves 0x3ff03ff, full). The register layout is the MT8183 one of Linux's
 * drivers/pwm/pwm-mtk-disp.c (con0 0x18, con1 0x1c, no commit register): writes take effect once
 * BLS_DEBUG (0x80) bits 0..1 bypass the shadow registers.
 * f22_backlight=1: hw.backlight.{level,auto,factor,fade,power,shown,raw,backend}, the interface of the
 * project's brightness library (inject_brightness.c, from components/brightness). The light on the panel is
 * max(level, floor) x factor, ramped by a thread: level changes over 150 ms, factor changes (backboardd's
 * dim, lock and wake) over the fade period backboardd gives. iOS's RequestPowerChange (framebuffer
 * selector 12: 0 off, 1 on) fades to dark and then clears the enable bit, and sets it again on wake.
 * Every register is put back as LK left it on every return to Android.
 * f22_ovlclean=1: LK leaves the "Orange State" warning on a display layer of its own over the
 * framebuffer. Every enabled layer of OVL0 (0x1400b000) and OVL0_2L (0x1400c000) is logged; with the
 * boot-arg, any enabled layer that does not read the console's framebuffer is switched off
 * (OVL_SRC_CON 0x2c, bits 0..3 for layers 0..3, addresses at 0xf40 + 0x20 * layer). */
extern void (*redwood_display_power_hook)(int on);
static LCK_MTX_DECLARE(bl_mutex, &f22_group);
static vm_offset_t dpwm;
static uint32_t bl_en0, bl_con1_0, bl_debug0, bl_period, bl_raw, bl_off;
static int bl_level = 1000, bl_auto, bl_factor = 1000, bl_fade = 185, bl_power = 1, bl_shown = 1000, bl_target = 1000,
    bl_step = 1000, bl_logged;
#define BL_FLOOR 120                    /* the slider's lowest position still lights the panel (1.4% duty) */
static inline uint32_t bl_rd(uint32_t at) { return *(volatile uint32_t *)(dpwm + at); }
static inline void bl_wr(uint32_t at, uint32_t v) { *(volatile uint32_t *)(dpwm + at) = v; __asm__ volatile("dsb sy" ::: "memory"); }
/* with bl_mutex held */
static void bl_retarget(int ms) {
    int light = bl_level < BL_FLOOR ? BL_FLOOR : bl_level;
    bl_target = bl_power ? light * bl_factor / 1000 : 0;
    int ticks = ms / 10 > 0 ? ms / 10 : 1, distance = bl_target > bl_shown ? bl_target - bl_shown : bl_shown - bl_target;
    bl_step = distance / ticks > 0 ? distance / ticks : 1;
    if (bl_target && bl_off) { bl_wr(0x00, bl_en0); bl_off = 0; }
    thread_wakeup(&bl_shown);
}
static void bl_show(void) {
    uint32_t high = (uint32_t)((uint64_t)bl_period * (uint64_t)bl_shown * (uint64_t)bl_shown / 1000000u);
    if (bl_shown && !high) high = 1;
    if (high > bl_period) high = bl_period;
    if (high != bl_raw) { bl_raw = high; bl_wr(0x1c, high << 16 | bl_period); }
    if (!bl_shown && !bl_power && !bl_off) { bl_wr(0x00, bl_en0 & ~1u); bl_off = 1; }
}
static void bl_thread(__unused void *p, __unused wait_result_t w) {
    for (;;) {
        lck_mtx_lock(&bl_mutex);
        if (bl_shown < bl_target) bl_shown = bl_shown + bl_step < bl_target ? bl_shown + bl_step : bl_target;
        else if (bl_shown > bl_target) bl_shown = bl_shown - bl_step > bl_target ? bl_shown - bl_step : bl_target;
        bl_show();
        bool moving = bl_shown != bl_target;
        assert_wait_timeout(&bl_shown, THREAD_UNINT, moving ? 10 : 1000, NSEC_PER_MSEC);
        lck_mtx_unlock(&bl_mutex);
        thread_block(THREAD_CONTINUE_NULL);
    }
}
static void bl_note(const char *what, int value) {
    if (bl_logged < 80) {
        bl_logged++;
        printf("f22display: %s %d: level %d factor %d fade %d power %d -> target %d (shown %d, high %u/%u, enable %#x)\n",
            what, value, bl_level, bl_factor, bl_fade, bl_power, bl_target, bl_shown, bl_raw, bl_period, bl_rd(0));
    }
}
static void f22_display_power(int on) {
    if (!dpwm) return;
    lck_mtx_lock(&bl_mutex);
    bl_power = on != 0;
    bl_retarget(on ? bl_fade : (bl_fade < 200 ? bl_fade : 200));
    bl_note("power", on);
    lck_mtx_unlock(&bl_mutex);
}
static int bl_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
    int *field = (int *)arg1, value, error;
    lck_mtx_lock(&bl_mutex); value = *field; lck_mtx_unlock(&bl_mutex);
    error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (!dpwm) return ENXIO;
    lck_mtx_lock(&bl_mutex);
    if (field == &bl_level) { bl_level = value < 0 ? 0 : value > 1000 ? 1000 : value; bl_retarget(150); bl_note("level", value); }
    else if (field == &bl_factor) { bl_factor = value < 0 ? 0 : value > 1000 ? 1000 : value; bl_retarget(bl_fade); bl_note("factor", value); }
    else if (field == &bl_fade) bl_fade = value < 0 ? 0 : value > 10000 ? 10000 : value;
    else if (field == &bl_auto) bl_auto = value != 0;
    else if (field == &bl_power) { bl_power = value != 0; bl_retarget(bl_fade); bl_note("power", value); }
    lck_mtx_unlock(&bl_mutex);
    return 0;
}
static int bl_backend SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    const char *name = dpwm ? "pwm" : "none";
    return SYSCTL_OUT(req, name, strlen(name) + 1);
}
SYSCTL_NODE(_hw, OID_AUTO, backlight, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "F22 Pro panel backlight (f22_backlight=1)");
SYSCTL_PROC(_hw_backlight, OID_AUTO, level, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &bl_level, 0, bl_sysctl, "I", "slider, 0 to 1000");
SYSCTL_PROC(_hw_backlight, OID_AUTO, auto, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &bl_auto, 0, bl_sysctl, "I", "automatic brightness (kept; no light sensor yet)");
SYSCTL_PROC(_hw_backlight, OID_AUTO, factor, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &bl_factor, 0, bl_sysctl, "I", "backboardd's dim factor, 0 to 1000");
SYSCTL_PROC(_hw_backlight, OID_AUTO, fade, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &bl_fade, 0, bl_sysctl, "I", "fade period of the next factor change, ms");
SYSCTL_PROC(_hw_backlight, OID_AUTO, power, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, &bl_power, 0, bl_sysctl, "I", "display on (1) or off (0)");
SYSCTL_INT(_hw_backlight, OID_AUTO, shown, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_shown, 0, "light on the panel now, 0 to 1000");
SYSCTL_UINT(_hw_backlight, OID_AUTO, raw, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_raw, 0, "PWM high width now");
SYSCTL_PROC(_hw_backlight, OID_AUTO, backend, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, bl_backend, "A", "pwm or none");
void redwood_f22_display_restore(void);
void redwood_f22_display_restore(void) {
    if (!dpwm) return;
    bl_wr(0x1c, bl_con1_0); bl_wr(0x80, bl_debug0); bl_wr(0x00, bl_en0); bl_off = 0;
}
static void f22_backlight_start(void) {
    thread_t thread;
    dpwm = ml_io_map(0x1100e000, 0x1000);
    if (!dpwm) return;
    bl_en0 = bl_rd(0x00); bl_con1_0 = bl_rd(0x1c); bl_debug0 = bl_rd(0x80);
    bl_period = bl_con1_0 & 0x1fffu;
    printf("f22display: PWM en %#x 04 %#x 08 %#x 0c %#x 10 %#x 14 %#x con0 %#x con1 %#x 20 %#x debug %#x\n",
        bl_en0, bl_rd(0x04), bl_rd(0x08), bl_rd(0x0c), bl_rd(0x10), bl_rd(0x14), bl_rd(0x18), bl_con1_0, bl_rd(0x20), bl_debug0);
    if (!(bl_en0 & 1u) || bl_period < 16) {
        printf("f22display: PWM not as LK leaves it: brightness off\n"); dpwm = 0; return;
    }
    (void)PE_parse_boot_argn("bl_level", &bl_level, sizeof(bl_level));
    bl_level = bl_level < 0 ? 0 : bl_level > 1000 ? 1000 : bl_level;
    bl_wr(0x80, bl_debug0 | 3u);        /* no shadow: a CON_1 write takes effect */
    bl_raw = bl_con1_0 >> 16;
    lck_mtx_lock(&bl_mutex); bl_retarget(300); lck_mtx_unlock(&bl_mutex);
    if (kernel_thread_start(bl_thread, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    redwood_display_power_hook = f22_display_power;
}
static void f22_ovl(const char *name, uint64_t phys, bool clean) {
    vm_offset_t o = ml_io_map(phys, 0x1000);
    if (!o) return;
    volatile uint32_t *r = (volatile uint32_t *)o;
    uint32_t src = r[0x2c / 4], off = 0;
    printf("f22display: %s en %#x src_con %#x ext %#x roi %#x\n", name, r[0x0c / 4], src, r[0x324 / 4], r[0x20 / 4]);
    for (unsigned l = 0; l < 4; l++) {
        uint32_t addr = r[(0xf40 + 0x20 * l) / 4];
        printf("f22display: %s layer %u %s con %#x size %#x offset %#x pitch %#x addr %#x\n", name, l,
            (src >> l) & 1 ? "on" : "off", r[(0x30 + 0x20 * l) / 4], r[(0x38 + 0x20 * l) / 4],
            r[(0x3c + 0x20 * l) / 4], r[(0x44 + 0x20 * l) / 4], addr);
        if (((src >> l) & 1) && addr != (uint32_t)vinfo.v_physaddr) off |= 1u << l;
    }
    if (clean && off) {
        r[0x2c / 4] = src & ~off;
        __asm__ volatile("dsb sy" ::: "memory");
        printf("f22display: %s switched off layers %#x: src_con now %#x\n", name, off, r[0x2c / 4]);
    }
}
static void f22_display_setup(void) {
    bool clean = f22_enabled("f22_ovlclean");
    if (f22_enabled("f22_backlight")) f22_backlight_start();
    if (clean || f22_enabled("f22_ovllog")) {
        printf("f22display: console framebuffer at %#llx\n", (unsigned long long)vinfo.v_physaddr);
        f22_ovl("ovl0", 0x1400b000, clean);
        f22_ovl("ovl0_2l", 0x1400c000, clean);
    }
}
/* f22_input=1: iOS input. One kernel thread, every 10 ms:
 *   touch (needs f22_touch=5): the GSL1691 report is read over I2C only when its interrupt line
 *     is high, while a finger is down (to see it lift), and once every 100 ms as a fallback that
 *     also measures how often a report arrives without the line seen high;
 *   keys: the MT6358 power key (TOPSTATUS bit 1) is the lock button, its home key (bit 3) volume up.
 *     The five matrix banks provide Home (top-left Menu), arrows, Space (OK), Backspace (Back), digits
 *     and volume down.
 *     A key counts after reading the same twice in a row.
 * Raw-to-screen mapping as measured for the native UI: sx = y*640/576, sy = 959 - x*960/768. */
extern int redwood_f22_touch_start(uint32_t out[4]);
extern int redwood_f22_touch_poll(int force, uint32_t out[4]);
extern int redwood_f22_pwrkey(void);
void redwood_f22_input_init(void);

/* Touch by interrupt (boot-arg f22_teint=1). The GSL1691's INT is GPIO1, EINT 1, falling edge (Android's device
 * tree: touch interrupts <1 2>, "touch-eint" in /proc/interrupts). MediaTek's EINT controller is at 0x1000b000 and
 * reaches the GIC as SPI 186, level high (eint@1000b000 interrupts <0 0xba 4>). Registers as Linux's mtk-eint.c:
 * a word per 32 EINTs at STA 0x000, ACK 0x040, MASK_SET 0x0c0, MASK_CLR 0x100, SENS_CLR 0x1c0 (edge),
 * POL_CLR 0x380 (falling), DOM_EN 0x400. The handler acknowledges and wakes the input thread, which reads. */
#define EINT_PHYS 0x1000b000
#define EINT_SPI 186u
#define TOUCH_EINT 1u
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context);
static vm_offset_t eint;
static volatile uint32_t teint_count, teint_other, teint_pending;
static void f22_eint_irq(__unused void *context, __unused uint32_t intid) {
    uint32_t st = *(volatile uint32_t *)(eint + 0x000);
    if (st & (1u << TOUCH_EINT)) {
        *(volatile uint32_t *)(eint + 0x040) = 1u << TOUCH_EINT;
        teint_count++; teint_pending = 1;
        thread_wakeup((event_t)&teint_pending);
    }
    if (st & ~(1u << TOUCH_EINT)) {
        *(volatile uint32_t *)(eint + 0x0c0) = st & ~(1u << TOUCH_EINT);  /* not ours: masked */
        teint_other |= st & ~(1u << TOUCH_EINT);
    }
}
static int f22_eint_setup(void) {
    uint32_t on = 0;
    if (!PE_parse_boot_argn("f22_teint", &on, sizeof(on)) || !on) return 0;
    eint = ml_io_map(EINT_PHYS, 0x1000);
    if (!eint) return 0;
    volatile uint32_t *r = (volatile uint32_t *)eint;
    uint32_t bit = 1u << TOUCH_EINT;
    vm_offset_t sysirq = ml_io_map(0xc53a000, 0x1000);
    uint32_t pol = sysirq ? *(volatile uint32_t *)(sysirq + 0x650 + (EINT_SPI / 32) * 4) : 0;
    printf("f22input: eint before: mask %#x sens %#x pol %#x dom %#x sta %#x; sysirq word %#x (bit %u %s)\n",
        r[0x080 / 4], r[0x140 / 4], r[0x300 / 4], r[0x400 / 4], r[0x000 / 4], pol, EINT_SPI % 32,
        pol & (1u << (EINT_SPI % 32)) ? "inverted" : "as is");
    r[0x0c0 / 4] = bit;                 /* masked while set up */
    r[0x1c0 / 4] = bit;                 /* edge */
    r[0x380 / 4] = bit;                 /* falling */
    r[0x400 / 4] |= bit;                /* to this domain (the AP) */
    r[0x040 / 4] = bit;                 /* nothing old pending */
    kern_return_t kr = gic_v3_spi_attach(32 + EINT_SPI, false, f22_eint_irq, NULL);
    r[0x100 / 4] = bit;                 /* unmasked */
    printf("f22input: eint %u on SPI %u: attach %d; mask %#x sens %#x pol %#x dom %#x\n", TOUCH_EINT, EINT_SPI, kr,
        r[0x080 / 4], r[0x140 / 4], r[0x300 / 4], r[0x400 / 4]);
    return kr == KERN_SUCCESS;
}

static void f22_input_thread(__unused void *p, __unused wait_result_t w) {
    uint32_t st[4] = {0}, fingers = 0, x = 0, y = 0, polls = 0, reads = 0, int_reads = 0, fallback_hits = 0,
        flagged = 0, errors = 0, downs = 0, logged = 0;
    int touch, pwr = -1;
    struct f22_key_state keys[F22_MATRIX_KEYS] = {{0}}, power = {0}, volume_up = {0};
    lck_mtx_lock(&f22_mutex);
    touch = redwood_f22_touch_start(st);
    if (!keypad) keypad = ml_io_map(0x10010000, 0x1000);
    if (keypad) pwr = redwood_f22_pwrkey();
    lck_mtx_unlock(&f22_mutex);
    int by_irq = touch == 0 && f22_eint_setup();
    uint32_t irq_reads = 0, idle_wakes = 0;
    printf("f22input: touch start %d power %#x wake %#x firmware %#x status %#x; keypad %#x %#x power key %d\n",
        touch, st[0], st[1], st[2], st[3], keypad ? *(volatile uint32_t *)(keypad + 0x04) : 0,
        keypad ? *(volatile uint32_t *)(keypad + 0x08) : 0, pwr);
    for (uint32_t tick = 1;; tick++) {
        uint32_t mem[5] = {0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
        int r = ENXIO;
        lck_mtx_lock(&f22_mutex);
        int irq = teint_pending;
        teint_pending = 0;
        if (irq) irq_reads++;
        if (!touch) { polls++; r = redwood_f22_touch_poll(fingers || irq || tick % 10 == 0, st); }
        if (keypad) {
            for (unsigned i = 0; i < 5; i++) mem[i] = *(volatile uint32_t *)(keypad + 0x04 + 4*i) & 0xffffu;
            pwr = redwood_f22_pwrkey();
        }
        lck_mtx_unlock(&f22_mutex);
        if (r == 0) {
            reads++;
            if (st[0]) int_reads++; else if (st[1]) fallback_hits++;
            uint32_t n = st[1] <= 10 ? st[1] : 0;
            if (n && st[3] <= 0xfff) {
                uint32_t nx = st[3] * 65535u / 576u, ny = st[2] * 65535u / 768u;
                nx = nx > 65535u ? 65535u : nx; ny = 65535u - (ny > 65535u ? 65535u : ny);
                if (!fingers) {
                    redwood_touch_post(REDWOOD_TOUCH_DOWN, 0, nx, ny); downs++;
                    if (logged < 40) { logged++; printf("f22input: down %u,%u (raw %u,%u int %u)\n", nx, ny, st[2], st[3], st[0]); }
                } else if (nx != x || ny != y) {
                    redwood_touch_post(REDWOOD_TOUCH_MOVE, 0, nx, ny);
                }
                fingers = 1; x = nx; y = ny;
            } else if (n) {
                flagged++;                      /* still down, position not usable */
            } else if (fingers) {
                redwood_touch_post(REDWOOD_TOUCH_UP, 0, x, y); fingers = 0;
                if (logged < 40) { logged++; printf("f22input: up %u,%u\n", x, y); }
            }
        } else if (r == EIO) {
            errors++;
        }
        /* A failed PMIC read is not a release. Keep its last state until a good sample. */
        if (pwr >= 0 && f22_key_changed(&power, pwr & 1)) {
            redwood_touch_post(power.down ? REDWOOD_BUTTON_DOWN : REDWOOD_BUTTON_UP, REDWOOD_BUTTON_LOCK, 0, 0);
        }
        if (pwr >= 0 && f22_key_changed(&volume_up, (pwr & 2) != 0)) {
            redwood_touch_post(volume_up.down ? REDWOOD_BUTTON_DOWN : REDWOOD_BUTTON_UP, REDWOOD_BUTTON_VOLUME_UP, 0, 0);
        }
        for (unsigned i = 0; i < F22_MATRIX_KEYS; i++) {
            const struct f22_key_binding *binding = &f22_bindings[i];
            if (!(binding->button || binding->usage) || !f22_key_changed(&keys[i], f22_matrix_down(mem, i))) continue;
            uint32_t type = binding->button ? (keys[i].down ? REDWOOD_BUTTON_DOWN : REDWOOD_BUTTON_UP) :
                (keys[i].down ? REDWOOD_KEY_DOWN : REDWOOD_KEY_UP);
            redwood_touch_post(type, binding->button ? binding->button : binding->usage, 0, 0);
            /* Bounded, separate from touch logging: early touches must not hide keyboard evidence. */
            static unsigned key_logged;
            if (key_logged < 160) {
                key_logged++;
                printf("f22input: matrix %u type %u usage/button %#x %s\n", i, type,
                    binding->button ? binding->button : binding->usage, keys[i].down ? "down" : "up");
            }
        }
        if (tick % 3000 == 0)
            printf("f22input: polls %u reads %u with interrupt %u fallback-only %u flagged %u errors %u touches %u; "
                "eint %u (read on it %u, woken early %u, others %#x)\n",
                polls, reads, int_reads, fallback_hits, flagged, errors, downs, teint_count, irq_reads, idle_wakes,
                teint_other);
        if (by_irq) {
            /* The same 10 ms (the keys, and the 100 ms fallback read), but the touch interrupt ends it at once. */
            assert_wait_timeout((event_t)&teint_pending, THREAD_UNINT, 10, NSEC_PER_MSEC);
            if (teint_pending) clear_wait(current_thread(), THREAD_AWAKENED);
            else if (thread_block(THREAD_CONTINUE_NULL) == THREAD_AWAKENED) idle_wakes++;
        } else {
            delay(10000);
        }
    }
}
extern void redwood_f22_gpu_init(void);
extern void redwood_f22_camera_init(void);
extern void redwood_f22_audio_init(void);
extern void redwood_f22_mic_init(void);
void redwood_f22_input_init(void) {
    thread_t thread;
    f22_display_setup();
    redwood_f22_gpu_init();              /* f22_gpu=1/2, redwood_f22_gpu.c */
    redwood_f22_camera_init();           /* f22_cam=1, redwood_f22_camera.c */
    redwood_f22_audio_init();            /* f22_audio=N, redwood_f22audio.c */
    redwood_f22_mic_init();              /* f22_mic=N, redwood_f22mic.c */
    if (!f22_enabled("f22_input")) return;
    if (kernel_thread_start(f22_input_thread, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else printf("f22input: cannot start the input thread\n");
}
extern int redwood_f22_emmc_probe(uint32_t out[16]);
static int f22_emmc SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    uint32_t state[16];int error=redwood_f22_emmc_probe(state);
    return error ? error : SYSCTL_OUT(req,state,sizeof(state));
}
extern int redwood_f22_emmc_hash(uint32_t start_mib, uint32_t mibs, uint32_t out[8]);
static int f22_emmchash SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    uint32_t range[2], state[8]; int error;
    if (!req->newptr || req->newlen != sizeof(range)) return EINVAL;
    error = SYSCTL_IN(req, range, sizeof(range));
    if (!error) error = redwood_f22_emmc_hash(range[0], range[1], state);
    return error ? error : SYSCTL_OUT(req, state, sizeof(state));
}
SYSCTL_DECL(_kern_redwood);
SYSCTL_NODE(_kern_redwood, OID_AUTO, f22, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "F22 Pro native UI");
SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, info, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, f22_info, "S", "version, native geometry, frame count and framebuffer readback hash");
SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, frame, CTLTYPE_OPAQUE | CTLFLAG_WR | CTLFLAG_LOCKED, NULL, 0, f22_frame, "S", "bounded native BGRA frame, enabled by f22_ui=1");
SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, keys, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, f22_keys, "S", "read-only keypad state, enabled by f22_keypad=1");

SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, exit, CTLTYPE_OPAQUE | CTLFLAG_WR | CTLFLAG_LOCKED, NULL, 0, f22_exit, "S", "request clean return to Android");

SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, touch, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, f22_touch, "S", "GSL1691 read-only warm-boot reports, f22_touch=1");

SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, touchfw, CTLTYPE_OPAQUE | CTLFLAG_WR | CTLFLAG_LOCKED, NULL, 0, f22_touchfw, "S", "load a private GSL1691 firmware table once, f22_touch=4");

SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, emmc, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, f22_emmc, "S", "read-only check of the F22 system span inside super, f22_emmc=1");

/* f22_wdtfeed=1: restart the loader's armed TOPRGU watchdog every 5 s from a kernel thread call,
 * for boots (such as the full interface) where the native UI is not drawing frames. Only a
 * running scheduler feeds it, so a hung kernel still resets the phone into Android; a slow or
 * stuck user space is ended by loader_return_after instead. */
static thread_call_t wdt_call;
static void f22_wdt_feed(__unused thread_call_param_t a, __unused thread_call_param_t b) {
    uint64_t deadline;
    if (watchdog) *(volatile uint32_t *)(watchdog + 0x08) = 0x1971;
    clock_interval_to_deadline(5, NSEC_PER_SEC, &deadline);
    thread_call_enter_delayed(wdt_call, deadline);
}
__startup_func static void f22_wdt_start(void) {
    if (!f22_enabled("f22_wdtfeed")) return;
    watchdog = ml_io_map(0x10007000, 0x1000);
    wdt_call = thread_call_allocate(f22_wdt_feed, NULL);
    if (watchdog && wdt_call) { printf("F22: kernel watchdog feeder on\n"); f22_wdt_feed(NULL, NULL); }
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, f22_wdt_start);

SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, emmchash, CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, f22_emmchash, "S", "FNV-1a 64 of a MiB range of the F22 system span read natively, f22_emmchash=1");
