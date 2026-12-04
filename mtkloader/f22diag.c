/* SPDX-License-Identifier: MIT
 * F22 Pro first-stage diagnostic. No storage access or memory-retention probes.
 * Output helpers and Linux chaining follow HakiOS's MIT-licensed MTK loader.
 */
#include <stdint.h>
#include "f22board.h"
#include "f22fdt.h"
#include "f22dbg.h"

#define CHAIN_OFFSET 0x40000u
extern char _start[], chain_stub[], chain_stub_end[];
static uint64_t saved_dtb;

static int span_inside(uint64_t base, uint64_t length, uint64_t region, uint64_t size) {
    return base >= region && length <= size && base - region <= size - length;
}
static void __attribute__((noreturn)) chain_android(void) {
    const volatile uint32_t *image = (const volatile uint32_t *)((uint64_t)_start + CHAIN_OFFSET);
    const volatile uint32_t *header = (const volatile uint32_t *)_start;
    uint64_t length = (uint64_t)header[11] << 32 | header[10];
    if (image[14] != 0x644d5241 || length < 64 || length > MAX_ANDROID_IMAGE) wdt_reset();
    length = (length + 7) & ~7ULL;
    volatile uint32_t *dst = (volatile uint32_t *)CHAIN_STUB_PA;
    const volatile uint32_t *src = (const volatile uint32_t *)chain_stub;
    uint64_t stub_length = (uint64_t)(chain_stub_end - chain_stub);
    if (stub_length > 4096 || (stub_length & 3)) wdt_reset();
    for (uint64_t i = 0; i < stub_length / 4; i++) dst[i] = src[i];
    __asm__ volatile("dsb sy; ic iallu; dsb sy; isb" ::: "memory");
    void (*stub)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) = (void *)CHAIN_STUB_PA;
    stub(saved_dtb, KERNEL_PA, (uint64_t)image, length, KERNEL_PA);
    __builtin_unreachable();
}
void fbdiag_fault(uint64_t vector, uint64_t esr, uint64_t elr, uint64_t far) {
    dbg_puts("\nf22pro-diag: exception "); dbg_hex(vector, 3);
    dbg_puts(" ESR="); dbg_hex(esr, 16); dbg_puts(" ELR="); dbg_hex(elr, 16);
    dbg_puts(" FAR="); dbg_hex(far, 16); dbg_putc('\n');
    chain_android();
}
void fbdiag_main(uint64_t dtb) {
    saved_dtb = dtb;
    struct fdt_layout layout;
    if (dtb < 0x40000000 || dtb > 0x13ff00000 || (dtb & 3) ||
        !fdt_layout_read((const void *)dtb, 0x100000, &layout)) chain_android();
    plog_allowed = layout.pstore == PSTORE_BASE && layout.pstore_size == PSTORE_SIZE;
    if (plog_allowed) plog_reset();
    uint32_t pitch = rd32(OVL0_BASE + OVL_L0_PITCH) & 0xffff;
    uint64_t address = rd32(OVL0_BASE + OVL_L0_ADDR);
    int fb_ok = layout.framebuffer == LK_FB_BASE && layout.framebuffer_size == LK_FB_SIZE &&
                layout.tag_framebuffer == layout.framebuffer && layout.tag_size == LK_FB_SIZE &&
                pitch == LK_FB_PITCH && span_inside(address, (uint64_t)pitch * PANEL_H,
                                                    layout.framebuffer, layout.framebuffer_size);
    if (fb_ok) {
        fbcon_init(address, pitch, 176, 2);
        fb_rect(0, 0, PANEL_W, PANEL_H, 0xff000000);
        fb_rect(0, 0, PANEL_W, 40, 0xffff0000);
        fb_rect(0, 48, PANEL_W, 40, 0xff00ff00);
        fb_rect(0, 96, PANEL_W, 40, 0xff0000ff);
    }
    dbg_puts("f22pro-diag: entered\n");
    dbg_puts("HakiOS F22 Pro loader test\n\n");
    uint64_t el, sctlr, mpidr;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el)); el >>= 2;
    if (el == 2) __asm__ volatile("mrs %0, sctlr_el2" : "=r"(sctlr));
    else __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    dbg_puts("EL="); dbg_dec(el); dbg_puts(" SCTLR="); dbg_hex(sctlr, 8);
    dbg_puts("\nMPIDR="); dbg_hex(mpidr, 8);
    dbg_puts(" CNTFRQ="); dbg_dec(dbg_freq());
    dbg_puts("\nFDT="); dbg_hex(dtb, 10);
    dbg_puts("\nFB="); dbg_hex(address, 8);
    dbg_puts(" pitch="); dbg_dec(pitch);
    dbg_puts(fb_ok ? "\nFramebuffer guard: PASS\n" : "\nFramebuffer guard: SKIPPED\n");
    dbg_puts("Storage writes: none\n");
    dbg_puts("Android resumes in 3 seconds\n");
    uint64_t start = dbg_ticks(), frequency = dbg_freq();
    for (uint32_t i = 0; i < 10000000; i++) {
        if (dbg_ticks() - start >= frequency * 3) break;
    }
    dbg_puts("f22pro-diag: chaining Android\n");
    __asm__ volatile("dsb sy" ::: "memory");
    chain_android();
}
