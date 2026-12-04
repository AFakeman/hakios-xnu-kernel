/* SPDX-License-Identifier: MIT
 * F22 Pro bootstrap derived from HakiOS mtk a962798. Kernel-only: no storage, touch, GPU or PLL access.
 */
/* A one-shot, kernel-only F22 Pro bootstrap. Android is the default boot.
 * The validated pmsg request is consumed before XNU runs. Kernel log output
 * is copied to the F22 Pro ramoops console, then Android is entered directly.
 */
#include <stdint.h>
#include <stddef.h>
#include "f22dbg.h"
#include "f22fdt.h"
#include "f22identity.h"
#include "f22iphone_values.h"    /* mkf22iphone.py: the iPhone X's names, from xnuloader/identity.h */

/* XNU's view of memory: one contiguous range that nothing else (LK, Android, TEE, ATF, the
 * framebuffer) uses. Measured from the live reserved-memory nodes: above 0xc0000000 only the
 * dramc-rk1 page at 0x13ffff000 is reserved before Android runs (guarded in mtkloader_main). */
#define XNU_PHYS_BASE       0xc0000000ULL
#ifndef XNU_MEM_SIZE
#define XNU_MEM_SIZE        0x30000000ULL       /* F22 Pro: 768 MiB entirely inside verified free DRAM */
#endif
/* Where the system image is put, clear of the kernel, as xnuloader does it (RESIDENT_RD_OFFSET). */
#define SYSTEM_PA           (XNU_PHYS_BASE + 0x08000000ULL)
#define SYSTEM_PART         "xnusys"
/* 0: all of it. Smaller is for trying the path out: a half image will not mount. */
#ifndef SYSTEM_MAX_MB
#define SYSTEM_MAX_MB       0
#endif
/* boot_args.virtBase, as xnuloader/loader.c has it: the kernel's text is 48 MB above it. */
#define KERNEL_VIRT_BASE    0xfffffff004000000ULL
#define XNU_SLIDE           (XNU_PHYS_BASE - KERNEL_VIRT_BASE)
#define PAGE_SIZE_MAX       0x4000ULL

/* Bring-up starts on core 0; later ports can expose the remaining CPUs. */
#ifndef XNU_CORES
#define XNU_CORES 1
#endif
_Static_assert(XNU_CORES >= 1 && XNU_CORES <= 8, "F22 Pro has eight CPUs");
/* Which physical cores, in order (MPIDR Aff1 = n, live FDT reg n<<8): 0-5 Cortex-A55, 6-7 A75.
 * Override with -DXNU_CORE_ORDER={...} to test clusters separately. */
#ifndef XNU_CORE_ORDER
#define XNU_CORE_ORDER {0, 7, 6, 1, 2, 3, 4, 5}
#endif
static const uint8_t core_order[8] = XNU_CORE_ORDER;
/* Checkpoint for XNU to return at (osfmk/arm/arm_init.c LOADER_CHECKPOINT), 0 = none. */
#ifndef XNU_CHECKPOINT
#define XNU_CHECKPOINT      0
#endif
/* loader_return_after: XNU comes back by itself after that long, with its log (loader_return.c) */
#ifndef XNU_RETURN_AFTER
#define XNU_RETURN_AFTER    "0"
#endif
/*
 * 1: the kernel's text console on the screen (-v). It is a slow way to run -- scrolling reads
 * the whole framebuffer back -- and iOS cannot draw while it is on, so a real boot goes without
 * it and the log comes back through the loader instead (v_display = 1 says "graphics mode").
 */
#ifndef XNU_VERBOSE
#define XNU_VERBOSE         0
#endif
/* More for the kernel's command line: cores, the clock (epoch=), whatever a run wants to try. */
#ifndef XNU_EXTRA_ARGS
#define XNU_EXTRA_ARGS      "cpus=1"
#endif
/* The serial number iOS is told (the device tree's serial-number): a placeholder, not any real device's.
 * A real build sets its own with -DXNU_SERIAL=..., which is never committed. */
#ifndef XNU_SERIAL
#define XNU_SERIAL          "HAKIOS0000000000"
#endif
/*
 * 1: the system image stays on the eMMC and the kernel reads it as it needs it (emmc_root=1,
 * bsd/dev/redwood_emmc.c), the default; 0: it is read into DRAM here as md0 -- 2.4 GB of the kernel's 4 GB,
 * wired from the start, and three and a half minutes of every boot (run 320).
 */
#ifndef XNU_ROOT_EMMC
#define XNU_ROOT_EMMC       0
#endif
#if XNU_ROOT_EMMC
#define XNU_ROOT_ARG        "rd=md0 emmc_root=1"     /* (rd=md0 for libignition's "ramdisk" boot) */
#else
#define XNU_ROOT_ARG        "rd=md0"
#endif
#if XNU_VERBOSE
#define XNU_BOOT_ARGS       "debug=0x8 serial=3 " XNU_ROOT_ARG " -v " XNU_EXTRA_ARGS " loader_return_after=" XNU_RETURN_AFTER
#define XNU_BOOT_ARGS_STAY  "debug=0x8 serial=3 " XNU_ROOT_ARG " -v " XNU_EXTRA_ARGS " loader_return_after=0"
#else
#define XNU_BOOT_ARGS       "debug=0x8 serial=3 " XNU_ROOT_ARG " " XNU_EXTRA_ARGS " loader_return_after=" XNU_RETURN_AFTER
#define XNU_BOOT_ARGS_STAY  "debug=0x8 serial=3 " XNU_ROOT_ARG " " XNU_EXTRA_ARGS " loader_return_after=0"
#endif

#define CHAIN_OFFSET        0x40000u





#define MH_MAGIC_64         0xfeedfacfu
#define LC_SEGMENT_64       0x19
#define LC_SYMTAB           0x2
#define LC_UNIXTHREAD       0x5
#define PAYLOAD_MAGIC       0x50554e58u /* "XNUP" */

struct boot_video {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};

#define BOOT_LINE_LENGTH 608

/* pexpert/pexpert/arm64/boot.h: virtBase comes first (start.s reads BA_VIRT_BASE, BA_PHYS_BASE). */
struct boot_args {
	uint16_t revision;
	uint16_t version;
	uint64_t virtBase;
	uint64_t physBase;
	uint64_t memSize;
	uint64_t topOfKernelData;
	struct boot_video video;
	uint32_t machineType;
	uint64_t deviceTreeP;
	uint32_t deviceTreeLength;
	char commandLine[BOOT_LINE_LENGTH];
	uint64_t bootFlags;
	uint64_t memSizeActual;
};

_Static_assert(__builtin_offsetof(struct boot_args, virtBase) == 8, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, physBase) == 16, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, video) == 40, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, deviceTreeP) == 96, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, commandLine) == 108, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, bootFlags) == 720, "boot_args");

struct mach_header_64 {
	uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved;
};

struct load_command {
	uint32_t cmd, cmdsize;
};

struct segment_command_64 {
	uint32_t cmd, cmdsize;
	char segname[16];
	uint64_t vmaddr, vmsize, fileoff, filesize;
	uint32_t maxprot, initprot, nsects, flags;
};

struct symtab_command {
	uint32_t cmd, cmdsize, symoff, nsyms, stroff, strsize;
};

struct nlist_64 {
	uint32_t n_strx;
	uint8_t n_type, n_sect;
	uint16_t n_desc;
	uint64_t n_value;
};

struct payload_header {
	uint32_t magic;
	uint32_t size;
};

struct payload_entry {
	char name[16];
	uint32_t size;
	uint32_t reserved;
};

struct payload_info {
	const uint8_t *kernel;
	uint32_t kernel_size;
	const uint8_t *ramdisk;
	uint32_t ramdisk_size;
};

/* The XNU symbols the loader works with (kernel virtual addresses, 0 if absent). */
struct xnu_syms {
	uint64_t stub_slot, vc_colors, log, log_len, log_ring_at, log_wrapped, panic_str, panic_args, iso_font,
	    msgbufp, cpu_ttep, live, uart_tx_ready, uart_tx_data, uart_rx_ready, uart_putc, uart_putc_options, log_putc,
	    nprocs, tasks_count, initproc, gic_cpu_init,
	    gic_unhandled_count, gic_last_unhandled, gic_active_iar, host_keep, host_keep_len, host_keep_dropped,
	    hk_keep, hk_keep_len, hk_keep_dropped;
};

static struct xnu_syms xsyms; /* of the kernel that was started; kept for when it comes back */
static const uint8_t *xkernel;  /* its Mach-O file, for symbols */
/* XNU's x29, x30, TCR_EL1 and TTBR1_EL1 when it came back (start.S) */
uint64_t xnu_fp[4];


struct dt_writer {
	uint8_t *base, *cur;
	uint32_t *counts[16];
	int depth;
};

extern char _start[];
extern char chain_stub[], chain_stub_end[];
extern char xnu_return_stub[];
extern void jump_to_kernel(uint64_t entry_pa, uint64_t boot_args_pa);
extern void psci_system_reset(void);
extern int64_t psci_cpu_on(uint64_t mpidr, uint64_t entry, uint64_t context);
extern int64_t psci_affinity_info(uint64_t mpidr);
extern void watcher_entry(void);
extern void mmu_on(uint64_t l1_table);
extern void dcache_clean_range(uint64_t va, uint64_t len);
extern uint64_t irq_wait(uint64_t until_ticks);

/* set by the IRQ handler in start.S */
uint64_t irq_count, irq_intid;

static uint64_t lk_dtb;

/* ---- small libc (device memory: plain loops, word copies when aligned) ---- */

void *memset(void *dst, int c, size_t n)
{
	uint8_t *d = dst;
	if (c == 0 && !((uintptr_t)d & 7)) {
		for (; n >= 8; n -= 8, d += 8) {
			*(volatile uint64_t *)d = 0;
		}
	}
	while (n--) {
		*(volatile uint8_t *)d++ = (uint8_t)c;
	}
	return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = dst;
	const uint8_t *s = src;
	if (!(((uintptr_t)d | (uintptr_t)s) & 7)) {
		for (; n >= 8; n -= 8, d += 8, s += 8) {
			*(volatile uint64_t *)d = *(const volatile uint64_t *)s;
		}
	}
	while (n--) {
		*(volatile uint8_t *)d++ = *(const volatile uint8_t *)s++;
	}
	return dst;
}

size_t strlen(const char *s)
{
	size_t len = 0;
	while (*s++) {
		len++;
	}
	return len;
}

int strcmp(const char *s1, const char *s2)
{
	while (*s1 && *s1 == *s2) {
		s1++;
		s2++;
	}
	return *(const unsigned char *)s1 - *(const unsigned char *)s2;
}

/* ---- output to the validated framebuffer and pstore only ---- */
static void out(const char *s) { dbg_puts(s); }
static void out_dec(uint64_t v) { dbg_dec(v); }
static void out_hex(uint64_t v) { dbg_puts("0x"); dbg_hex(v, 16); }
static uint64_t fb_base;
static uint32_t fb_pitch;
/* ---- payload and the kernel's symbols ---- */

static const struct payload_header *payload_find(void)
{
	const volatile uint64_t *hdr = (const volatile uint64_t *)_start;
	uint64_t off = hdr[6]; /* res3 */
	const struct payload_header *ph = (const struct payload_header *)((uint64_t)_start + off);

	if (off == 0 || (off & 15) || ph->magic != PAYLOAD_MAGIC) {
		return NULL;
	}
	return ph;
}

static int parse_payload(struct payload_info *pi)
{
	const struct payload_header *ph = payload_find();

	memset(pi, 0, sizeof(*pi));
	if (!ph) {
		return 0;
	}
	const uint8_t *p = (const uint8_t *)(ph + 1), *pend = p + ph->size;
	while (p + sizeof(struct payload_entry) <= pend) {
		const struct payload_entry *e = (const struct payload_entry *)p;
		if (e->name[0] == 0) {
			break;
		}
		if (strcmp(e->name, "kernel") == 0) {
			pi->kernel = p + sizeof(*e);
			pi->kernel_size = e->size;
		} else if (strcmp(e->name, "ramdisk") == 0) {
			pi->ramdisk = p + sizeof(*e);
			pi->ramdisk_size = e->size;
		}
		p += sizeof(*e) + ((e->size + 15) & ~15u);
	}
	return pi->kernel != NULL && ((const struct mach_header_64 *)pi->kernel)->magic == MH_MAGIC_64;
}

static void find_syms(const uint8_t *kernel, struct xnu_syms *s)
{
	/* in the order of struct xnu_syms: the loop below fills it field by field */
	static const char *const names[] = {
		"_loader_stub_slot", "_vc_colors", "_loader_log", "_loader_log_len", "_loader_log_ring_at",
		"_loader_log_wrapped", "_debugger_panic_str", "_debugger_panic_args", "_iso_font",
		"_msgbufp", "_cpu_ttep", "_loader_live",
		"_vmapple_uart_transmit_ready", "_vmapple_uart_transmit_data",
		"_vmapple_uart_receive_ready", "_uart_putc", "_uart_putc_options", "_loader_log_putc",
		"_nprocs", "_tasks_count", "_initproc", "_gic_v3_irq_cpu_init",
		"_gic_unhandled_count", "_gic_last_unhandled", "_gic_active_iar",
		"_redwood_host_keep", "_redwood_host_keep_len", "_redwood_host_keep_dropped",
		/* (the same in a kernel of the common tree, hakios-xnu-kernel's mtk/mt6768/drivers/gpu/hakios.mali.c) */
		"_hakios_host_keep", "_hakios_host_keep_len", "_hakios_host_keep_dropped",
	};
	_Static_assert(sizeof(struct xnu_syms) == sizeof(names), "every field needs its name, in order");
	uint64_t *slots = (uint64_t *)s;
	const struct mach_header_64 *mh = (const struct mach_header_64 *)kernel;
	const struct load_command *lc = (const struct load_command *)(mh + 1);
	const struct symtab_command *st = NULL;

	memset(s, 0, sizeof(*s));
	for (uint32_t i = 0; i < mh->ncmds; i++, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
		if (lc->cmd == LC_SYMTAB) {
			st = (const void *)lc;
		}
	}
	if (!st) {
		return;
	}
	const struct nlist_64 *sym = (const struct nlist_64 *)(kernel + st->symoff);
	const char *strs = (const char *)(kernel + st->stroff);
	for (uint32_t i = 0; i < st->nsyms; i++) {
		const char *n = strs + sym[i].n_strx;
		if (n[0] != '_' || (n[1] != 'l' && n[1] != 'v' && n[1] != 'd' && n[1] != 'i' && n[1] != 'm' && n[1] != 'c' && n[1] != 'g' && n[1] != 'n' && n[1] != 't' && n[1] != 'r' && n[1] != 'h')) {
			continue;
		}
		for (unsigned k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
			if (!slots[k] && strcmp(n, names[k]) == 0) {
				slots[k] = sym[i].n_value;
			}
		}
	}
}

static uint64_t kva_to_pa(uint64_t va)
{
	return va + XNU_SLIDE;
}


/* Kernel-only bootstrap: no block-device access. */
static uint64_t load_system_image(void) { return 0; }

static void dt_prop(struct dt_writer *w, const char *name, const void *data, uint32_t len)
{
	memset(w->cur, 0, 32);
	memcpy(w->cur, name, strlen(name));
	*(volatile uint32_t *)(w->cur + 32) = len;
	memset(w->cur + 36, 0, (len + 3) & ~3u);
	memcpy(w->cur + 36, data, len);
	w->cur += 36 + ((len + 3) & ~3u);
	w->counts[w->depth - 1][0]++;
}

static void dt_prop_str(struct dt_writer *w, const char *name, const char *value)
{
	dt_prop(w, name, value, (uint32_t)strlen(value) + 1);
}

static void dt_prop_u32(struct dt_writer *w, const char *name, uint32_t value)
{
	dt_prop(w, name, &value, sizeof(value));
}

static void dt_prop_u64(struct dt_writer *w, const char *name, uint64_t value)
{
	dt_prop(w, name, &value, sizeof(value));
}

static void dt_prop_padded(struct dt_writer *w, const char *name, const char *value, uint32_t size)
{
	uint8_t field[64];
	memset(field, 0, sizeof(field));
	memcpy(field, value, strlen(value));
	dt_prop(w, name, field, size);
}

/* whether the boot-args (fixed at build time) hold `want` as one whole argument */
static int args_have(const char *args, const char *want)
{
	for (const char *a = args; *a; a++) {
		if (a != args && a[-1] != ' ') continue;
		const char *p = a, *q = want;
		while (*q && *p == *q) { p++; q++; }
		if (!*q && (*p == ' ' || *p == 0)) return 1;
	}
	return 0;
}

static void dt_begin(struct dt_writer *w, const char *name)
{
	if (w->depth > 0) {
		w->counts[w->depth - 1][1]++;
	}
	w->counts[w->depth++] = (uint32_t *)w->cur;
	memset(w->cur, 0, 8);
	w->cur += 8;
	dt_prop_str(w, "name", name);
}

static void dt_end(struct dt_writer *w)
{
	w->depth--;
}


/* What the iPhone's own device tree says (model, compatible, product ...), from xnuloader. */
static void dt_identity(struct dt_writer *w, const struct identity_prop *props, uint32_t count, const unsigned char *data)
{
	for (uint32_t i = 0; i < count; i++) {
		/* the panel is sRGB, not the iPhone X's P3 (see xnuloader/loader.c) */
		/*
		 * f22_ident=x: the iPhone X's own names instead of this phone's (MobileGestalt's ProductType and HWModelStr,
		 * the hw.model sysctl): what CMCapture and Camera.app pick the camera's setup by. A test of the whole system
		 * as an iPhone X, as the reference ran; the default stays this phone's own identity.
		 */
		if (args_have(XNU_EXTRA_ARGS, "f22_ident=x") && strcmp(props[i].name, "model") == 0) {
			dt_prop(w, "model", iphone_model, sizeof(iphone_model));
			dt_prop(w, "target-type", iphone_target_type, sizeof(iphone_target_type));
			continue;
		}
		if (args_have(XNU_EXTRA_ARGS, "f22_ident=x") && strcmp(props[i].name, "compatible") == 0) {
			dt_prop(w, "compatible", iphone_compatible, sizeof(iphone_compatible));
			continue;
		}
		if (strcmp(props[i].name, "artwork-display-gamut") == 0) {
			dt_prop(w, props[i].name, "sRGB", 5);
			continue;
		}
		/*
		 * The screen class iOS lays itself out for. The identity was generated with the panel's
		 * own height here, 1640, which no iPhone has: iOS takes an unknown class for a phone
		 * with a home button, and the Control Centre came up from the bottom edge as on an
		 * iPhone 8. The display driver reports the iPhone X's 1125 x 2436 whatever the panel,
		 * so the class has to be the iPhone X's too.
		 */
		if (strcmp(props[i].name, "artwork-device-subtype") == 0) {
			static const uint32_t subtype = 2436;

			dt_prop(w, props[i].name, &subtype, sizeof(subtype));
			continue;
		}
		dt_prop(w, props[i].name, data + props[i].offset, props[i].length);
	}
}

/* An empty NVRAM image in CHRP format (iokit/Kernel/IONVRAMCHRPHandler.cpp): IOKit needs one. */
#define NVRAM_BANK_SIZE 0x2000u
static uint8_t nvram_image[NVRAM_BANK_SIZE];

static void nvram_chrp_header(uint8_t *h, uint8_t sig, uint32_t bytes, const char *name)
{
	uint16_t blocks = (uint16_t)(bytes / 16), sum;

	memset(h, 0, 16);
	h[0] = sig;
	h[2] = (uint8_t)blocks;
	h[3] = (uint8_t)(blocks >> 8);
	memcpy(h + 4, name, strlen(name));
	sum = h[0];
	for (int i = 2; i < 16; i++) {
		sum += h[i];
	}
	while (sum > 0xff) {
		sum = (sum & 0xff) + (sum >> 8);
	}
	h[1] = (uint8_t)sum;
}

static void build_nvram_image(uint8_t *image)
{
	uint32_t lo = 1, hi = 0, generation = 1;

	memset(image, 0, NVRAM_BANK_SIZE);
	nvram_chrp_header(image, 0x5a, 0x20, "nvram");
	nvram_chrp_header(image + 0x20, 0x70, NVRAM_BANK_SIZE - 0x20, "common");
	memcpy(image + 20, &generation, 4);
	for (uint32_t i = 20; i < NVRAM_BANK_SIZE; i++) {
		lo = (lo + image[i]) % 65521;
		hi = (hi + lo) % 65521;
	}
	uint32_t adler = (hi << 16) | lo;
	memcpy(image + 16, &adler, 4);
}

/* Panic log region (the device tree's "pram"): DRAM outside XNU's window, kept across a reset. */
#define PANIC_LOG_BASE 0x80100000ULL
#define PANIC_LOG_SIZE 0x80000u

/* As xnuloader/loader.c builds it for x6826b, minus what needs UEFI. */
static uint32_t build_device_tree(uint64_t dt_pa, uint64_t rd_pa, uint64_t rd_size,
    uint64_t sys_pa, uint64_t sys_size)
{
	struct dt_writer w = { .base = (uint8_t *)dt_pa, .cur = (uint8_t *)dt_pa, .depth = 0 };
	uint64_t cntfrq = dbg_freq();
	uint8_t seed[64];

	for (unsigned i = 0; i < sizeof(seed); i++) {
		seed[i] = (uint8_t)(dbg_ticks() >> (i & 7)) ^ (uint8_t)(i * 37);
	}

	dt_begin(&w, "device-tree");
	dt_identity(&w, identity_root, sizeof(identity_root) / sizeof(identity_root[0]), identity_root_data);
	dt_prop_str(&w, "platform-name", "t8015");
	dt_prop_padded(&w, "serial-number", XNU_SERIAL, 32);
	dt_prop_padded(&w, "mlb-serial-number", XNU_SERIAL "MLB", 32);
	dt_prop_padded(&w, "model-number", "MQAC2", 32);
	dt_prop_padded(&w, "region-info", "LL/A", 32);
	dt_prop_padded(&w, "regulatory-model-number", "A1865", 32);
	dt_prop_u32(&w, "#address-cells", 2);
	dt_prop_u32(&w, "#size-cells", 2);

	dt_begin(&w, "chosen");
	dt_prop_str(&w, "darwin-board", "f22pro");
	dt_prop(&w, "random-seed", seed, sizeof(seed));
	dt_prop_u64(&w, "dram-base", XNU_PHYS_BASE);
	dt_prop_u64(&w, "dram-size", XNU_MEM_SIZE);
	dt_prop_u32(&w, "debug-enabled", 1);
	dt_prop_u32(&w, "display-scale", 2);
	dt_prop_u32(&w, "display-rotation", 0);
	dt_prop_str(&w, "psci-method", "smc");
	static const uint8_t wifi_address[6] = { 0x02, 0x52, 0x44, 0x57, 0x00, 0x01 };
	static const uint8_t bluetooth_address[6] = { 0x02, 0x52, 0x44, 0x57, 0x00, 0x02 };
	static const uint8_t manifest_hash[48] = { 0x72, 0x65, 0x64, 0x77, 0x6f, 0x6f, 0x64 };
	static const uint8_t no_behavior[16];
	dt_prop_u64(&w, "unique-chip-id", 0x000052445730001ULL);
	dt_prop_u32(&w, "chip-id", 0x8015);
	dt_prop_u32(&w, "board-id", 0x06);
	dt_prop(&w, "mac-address-wifi0", wifi_address, sizeof(wifi_address));
	dt_prop(&w, "mac-address-bluetooth0", bluetooth_address, sizeof(bluetooth_address));
	dt_prop(&w, "boot-manifest-hash", manifest_hash, sizeof(manifest_hash));
	dt_prop(&w, "software-behavior", no_behavior, sizeof(no_behavior));
	dt_prop_str(&w, "firmware-version", "iBoot-8422.100.650");
	dt_prop_u32(&w, "certificate-production-status", 1);
	dt_prop_u32(&w, "certificate-security-mode", 1);
	dt_prop_u32(&w, "effective-production-status-ap", 1);
	dt_prop_u32(&w, "effective-security-mode-ap", 1);
	dt_prop_u32(&w, "secure-boot", 1);
	dt_prop_u32(&w, "production-cert", 1);
	dt_prop_u32(&w, "development-cert", 0);
	dt_prop_u32(&w, "embedded-panic-log-size", PANIC_LOG_SIZE);
	build_nvram_image(nvram_image);
	dt_prop_u32(&w, "nvram-bank-size", NVRAM_BANK_SIZE);
	dt_prop_u32(&w, "nvram-bank-count", 1);
	dt_prop_u32(&w, "nvram-current-bank", 0);
	dt_prop(&w, "nvram-proxy-data", nvram_image, sizeof(nvram_image));
	/*
	 * "RAMDisk" becomes /dev/md0, which is the root; "RAMDisk1" becomes /dev/md1. With the big
	 * system image present it is the root, and the payload's small one is the second disk --
	 * the same way round as xnuloader has it.
	 */
	dt_begin(&w, "memory-map");
	if (sys_size != 0) {
		uint64_t sys_reg[2] = { sys_pa, sys_size };
		dt_prop(&w, "RAMDisk", sys_reg, sizeof(sys_reg));
		if (rd_size != 0) {
			uint64_t rd_reg[2] = { rd_pa, rd_size };
			dt_prop(&w, "RAMDisk1", rd_reg, sizeof(rd_reg));
		}
	} else if (rd_size != 0) {
		uint64_t rd_reg[2] = { rd_pa, rd_size };
		/* (with the system image on the eMMC the payload stays md1, where stage0 mounts it) */
		dt_prop(&w, XNU_ROOT_EMMC ? "RAMDisk1" : "RAMDisk", rd_reg, sizeof(rd_reg));
	}
	dt_end(&w);
	dt_end(&w);

	dt_begin(&w, "defaults");
	dt_prop_u32(&w, "kern.vm_compressor", 2);
	dt_end(&w);

	dt_begin(&w, "product");
	dt_identity(&w, identity_product, sizeof(identity_product) / sizeof(identity_product[0]), identity_product_data);
	/* f22_ident=x: the iPhone X's product-id (its own device tree; MobileGestalt's device type, table entry 36) */
	if (args_have(XNU_EXTRA_ARGS, "f22_ident=x")) {
		dt_prop(&w, "product-id", iphone_product_id, sizeof(iphone_product_id));
	}
	dt_begin(&w, "haptics");
	dt_identity(&w, identity_haptics, sizeof(identity_haptics) / sizeof(identity_haptics[0]), identity_haptics_data);
	dt_end(&w);
	/* f22_cam=6: the product's camera node, empty, as the reference's loader gives it with cam=5 (MobileGestalt's video-camera) */
	if (args_have(XNU_EXTRA_ARGS, "f22_cam=6")) {
		dt_begin(&w, "camera");
		dt_end(&w);
	}
	dt_end(&w);

	dt_begin(&w, "options");
	dt_end(&w);

	uint64_t pram_reg[2] = { PANIC_LOG_BASE, PANIC_LOG_SIZE };
	memset((void *)PANIC_LOG_BASE, 0, PANIC_LOG_SIZE);
	dt_begin(&w, "pram");
	dt_prop(&w, "reg", pram_reg, sizeof(pram_reg));
	dt_end(&w);

	dt_begin(&w, "cpus");
	for (int i = 0; i < XNU_CORES; i++) {
		char name[5] = { 'c', 'p', 'u', (char)('0' + i), 0 };
		int core = core_order[i];

		dt_begin(&w, name);
		dt_prop_str(&w, "device_type", "cpu");
		dt_prop_str(&w, "state", i == 0 ? "running" : "waiting");
		dt_prop_u32(&w, "reg", (uint32_t)(core << 8));
		dt_prop_u32(&w, "cpu-id", (uint32_t)i);
		dt_prop_u64(&w, "timebase-frequency", cntfrq);
		dt_prop_u64(&w, "fixed-frequency", cntfrq);
		dt_prop_u64(&w, "clock-frequency", 1800000000ULL);
		dt_prop_u64(&w, "bus-frequency", 100000000ULL);
		dt_prop_u64(&w, "memory-frequency", 100000000ULL);
		dt_prop_u64(&w, "peripheral-frequency", 24000000ULL);
		if (core < 6) { /* cores 0-5 are the Cortex-A55s, 6 and 7 the A75s */
			dt_prop_u32(&w, "small-core", 1);
		}
		dt_end(&w);
	}
	dt_end(&w);

	dt_begin(&w, "arm-io");
	dt_prop_str(&w, "device_type", "f22pro");
	uint64_t ranges[3] = { 0, 0x0c000000, 0x14000000 };
	dt_prop(&w, "ranges", ranges, sizeof(ranges));
	dt_prop_u32(&w, "#address-cells", 2);
	dt_prop_u32(&w, "#size-cells", 2);
	/*
	 * f22_cam=6 (the back camera for iOS, /dev/redwood-camera): where MobileGestalt looks for the cameras, by which
	 * SpringBoard shows Camera.app (IODeviceTree:/arm-io/isp, as the reference loader makes it): the iPhone's ISP
	 * node with only its rear camera. Neither a compatible nor a device_type, so no driver matches it.
	 */
	if (args_have(XNU_EXTRA_ARGS, "f22_cam=6")) {
		dt_begin(&w, "isp");
		dt_prop_u32(&w, "camera-rear", 1);
		dt_end(&w);
	}

	dt_begin(&w, "gic");
	dt_prop_str(&w, "device_type", "interrupt-controller");
	dt_prop_str(&w, "compatible", "arm,gic-v3");
	uint64_t gic_reg[4] = { 0x0c000000 - 0x0c000000, 0x10000, 0x0c040000 - 0x0c000000, 0x100000 };
	dt_prop(&w, "reg", gic_reg, sizeof(gic_reg));
	dt_end(&w);

	/* The console the kernel is told about; its driver is patched in run_xnu(). */
	dt_begin(&w, "uart0");
	dt_prop_str(&w, "device_type", "uart");
	dt_prop_str(&w, "compatible", "mediatek,mt6577-uart");
	uint64_t uart_reg[2] = { 0x11002000 - 0x0c000000, 0x1000 };
	dt_prop(&w, "reg", uart_reg, sizeof(uart_reg));
	dt_prop_u32(&w, "boot-console", 1);
	dt_end(&w);

	dt_end(&w);
	dt_end(&w);
	return (uint32_t)(w.cur - w.base);
}

/* ---- bounded return path; no retained-memory markers ---- */
#ifndef XNU_CHAIN_WDT
#define XNU_CHAIN_WDT 0
#endif
/* After XNU ran, XNU_CHAIN_WDT=1 leaves the 30 s watchdog armed into Android: Android's own
 * watchdog driver takes it over, and an Android that hangs early resets warm, with its console in pstore. */
static int chain_keep_wdt;
#ifndef XNU_CORE_PROBE
#define XNU_CORE_PROBE 0
#endif
#if XNU_CORE_PROBE
extern void core_probe_entry(void);
static volatile uint32_t probe_marker[16] __attribute__((aligned(64)));
#endif
static void __attribute__((noreturn)) chain_android(void) {
    const volatile uint64_t *hdr = (const volatile uint64_t *)_start;
    const volatile uint32_t *img = (const volatile uint32_t *)((uint64_t)_start + CHAIN_OFFSET);
    uint64_t length = hdr[5];
    if (chain_keep_wdt) wr32(TOPRGU_RESTART, TOPRGU_RESTART_KEY); else wdt_disable();
    if (length < 64 || length > MAX_ANDROID_IMAGE || img[14] != 0x644d5241u) wdt_reset();
    length = (length + 7) & ~7ULL;
    volatile uint32_t *dst = (volatile uint32_t *)CHAIN_STUB_PA;
    const volatile uint32_t *src = (const volatile uint32_t *)chain_stub;
    for (uint64_t i = 0; i < (uint64_t)(chain_stub_end - chain_stub) / 4; i++) dst[i] = src[i];
    __asm__ volatile("dsb sy; ic iallu; dsb sy; isb" ::: "memory");
    void (*stub)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t) = (void *)CHAIN_STUB_PA;
    stub(lk_dtb, KERNEL_PA, (uint64_t)img, length, KERNEL_PA);
    __builtin_unreachable();
}
void loader_fault(uint64_t vec, uint64_t esr, uint64_t elr, uint64_t far) {
    out("\nF22 loader exception vec="); out_hex(vec); out(" esr="); out_hex(esr);
    out(" elr="); out_hex(elr); out(" far="); out_hex(far); out("\n");
    chain_android();
}
void xnu_returned(uint64_t log_pa, uint64_t len, uint64_t reason, uint64_t code, uint64_t elr, uint64_t far) {
    /* Feed, do not disable: a hang anywhere before the chain now ends in a warm watchdog reset
     * (pstore survives) instead of needing a long Power press. chain_android() disables it last.
     * Re-armed explicitly, the same 30 s as before XNU: the kernel's return path may have changed it. */
    wr32(TOPRGU_LENGTH, ((30u * 32768u / 512u) << 5) | 0x8u);
    wr32(TOPRGU_RESTART, TOPRGU_RESTART_KEY);
    wr32(TOPRGU_MODE, TOPRGU_MODE_KEY | 0x1u);
    out("\nXNU returned: reason="); out_dec(reason); out(" code="); out_hex(code);
    if (reason == 1) { out(" ELR="); out_hex(elr); out(" FAR="); out_hex(far); } out("\n");
    out("return: copying log "); out_hex(log_pa); out("+"); out_hex(len); out("\n");
    if (log_pa >= XNU_PHYS_BASE && log_pa <= XNU_PHYS_BASE + XNU_MEM_SIZE &&
        len <= 1536 * 1024 && len <= XNU_PHYS_BASE + XNU_MEM_SIZE - log_pa) {
        uint64_t screen = fbc.base;
        fbc.base = 0;
        for (uint64_t i = 0; i < len; i++) plog_putc(((const volatile char *)log_pa)[i]);
        fbc.base = screen;
    }
    wr32(TOPRGU_RESTART, TOPRGU_RESTART_KEY);
    out("return: log copied; checking cores\n");
    /* Android must not start beside a core XNU left running (it would execute in memory Linux
     * reuses). Ask the firmware about every secondary core XNU was given; if any is not off,
     * reset through the watchdog instead (a clean boot into Android; pstore keeps this log). */
    int stray = 0;
    for (int i = 1; i < XNU_CORES; i++) {
        int64_t state = psci_affinity_info((uint64_t)core_order[i] << 8);
        out("core "); out_dec((uint64_t)core_order[i]); out(" affinity state "); out_dec((uint64_t)(state < 0 ? 99 : state)); out("\n");
        if (state != 1) stray = 1;
    }
    if (stray) { out("A secondary core is not off: resetting instead of chaining Android\n"); wdt_reset(); }
#if XNU_CORE_PROBE
    /* Can the firmware still start and stop each core XNU used? (Android's first act on them.) */
    /* With one XNU core this probes core_order[1], a core XNU never touched: the control. */
    for (int i = 1; i < (XNU_CORES > 1 ? XNU_CORES : 2); i++) {
        uint64_t mpidr = (uint64_t)core_order[i] << 8;
        volatile uint32_t *m = probe_marker;
        m[0] = 0; m[1] = 0;
        __asm__ volatile("dc civac, %0; dsb sy" :: "r"(m) : "memory");
        wr32(TOPRGU_RESTART, TOPRGU_RESTART_KEY);
        out("probe: CPU_ON core "); out_dec(core_order[i]); out("\n");
        int64_t st = psci_cpu_on(mpidr, (uint64_t)core_probe_entry, (uint64_t)m);
        out("probe: CPU_ON answered "); out_dec((uint64_t)(st < 0 ? 100 - st : st)); out("\n");
        uint32_t seen = 0;
        for (int t = 0; t < 1000 && !seen; t++) {
            __asm__ volatile("dc civac, %0; dsb sy" :: "r"(m) : "memory");
            if (m[0] == 0x50524f42u) seen = m[1];
            dbg_delay_ms(1);
        }
        out("probe: marker "); out_hex(seen); out("\n");
        int64_t state = -1;
        for (int t = 0; t < 1000; t++) { state = psci_affinity_info(mpidr); if (state == 1) break; dbg_delay_ms(1); }
        out("probe: affinity after "); out_dec((uint64_t)(state < 0 ? 99 : state)); out("\n");
    }
#endif
#if XNU_CORES > 1
    /* Measured on the F22 Pro: once a core has been through PSCI CPU_OFF before Android runs (XNU's
     * stop path, or one CPU_ON/CPU_OFF cycle from this loader), the firmware's next CPU_ON for it never
     * returns, and Android hangs bringing that core up. So a multi-core XNU is not chained into Android:
     * a warm watchdog reset boots Android from a clean firmware state, and pstore keeps this log. */
    out("\nXNU used more than one core: warm reset into Android\n");
    wdt_reset();
#endif
    out("\nReturning to Android\n");
    chain_keep_wdt = XNU_CHAIN_WDT;
    chain_android();
}
/* No secondary CPU is started by this bootstrap. Satisfy the unused assembly entry. */
void watcher_main(void) { for (;;) __asm__ volatile("wfe"); }

/* iOS chosen in the boot menu: no return to Android after XNU_RETURN_AFTER seconds */
static int chosen_in_menu;
static void __attribute__((noreturn)) run_xnu(void)
{
	struct payload_info pi;
	struct xnu_syms s;

	if (!parse_payload(&pi)) {
		out("ERROR: no XNU payload in this image\n");
		dbg_delay_ms(5000);
		chain_android();
	}
	out("XNU kernel ");
	out_dec(pi.kernel_size);
	out(" bytes, ramdisk ");
	out_dec(pi.ramdisk_size);
	out(" bytes\n");

	const struct mach_header_64 *mh = (const struct mach_header_64 *)pi.kernel;
	uint64_t vm_hi = 0, entry_va = 0;
	const struct load_command *lc = (const struct load_command *)(mh + 1);
	for (uint32_t i = 0; i < mh->ncmds; i++, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
		if (lc->cmd == LC_SEGMENT_64) {
			const struct segment_command_64 *sg = (const void *)lc;
			if (sg->vmsize == 0) {
				continue;
			}
			if (sg->vmaddr + sg->vmsize > vm_hi) {
				vm_hi = sg->vmaddr + sg->vmsize;
			}
			uint64_t dst_pa = kva_to_pa(sg->vmaddr);
			if (sg->filesize > sg->vmsize || sg->fileoff > pi.kernel_size ||
			    sg->filesize > pi.kernel_size - sg->fileoff || dst_pa < XNU_PHYS_BASE ||
			    dst_pa > XNU_PHYS_BASE + XNU_MEM_SIZE ||
			    sg->vmsize > XNU_PHYS_BASE + XNU_MEM_SIZE - dst_pa) {
				out("ERROR: kernel segment outside F22 Pro RAM\n"); chain_android();
			}
			out("load segment "); out_hex(dst_pa); out(" size "); out_hex(sg->vmsize); out("\n");
			memset((void *)dst_pa, 0, sg->vmsize);
			memcpy((void *)dst_pa, pi.kernel + sg->fileoff, sg->filesize);
		} else if (lc->cmd == LC_UNIXTHREAD) {
			entry_va = ((const uint64_t *)((const uint8_t *)lc + 16))[32];
		}
	}
	out("kernel at ");
	out_hex(kva_to_pa(0xfffffff007004000ULL));
	out(", entry ");
	out_hex(kva_to_pa(entry_va));
	out("\n");

	out("Finding kernel symbols\n");
	find_syms(pi.kernel, &s);
	out("Kernel symbols found\n");
	xsyms = s;
	xkernel = pi.kernel;

	/* XNU's console colors (32 bpp column) opaque. */
	if (s.vc_colors) {
		volatile uint32_t *c = (volatile uint32_t *)kva_to_pa(s.vc_colors);
		for (int i = 0; i < 8; i++) {
			c[i * 4 + 2] |= 0xff000000u;
		}
		out("vc_colors: alpha set\n");
	}

	/*
	 * This kernel's serial console is a PL011 driver (vmapple_uart): its transmit_ready waits
	 * for a flag the MediaTek UART does not have, so "serial=3" hangs there forever. Make
	 * transmit_ready return 1 and transmit_data do nothing; kprintf then reaches loader_log
	 * (and mt6577_uart_putc, which the kernel calls as well and which drives this UART right).
	 */
	if (s.uart_tx_ready && s.uart_tx_data) {
		volatile uint32_t *r = (volatile uint32_t *)kva_to_pa(s.uart_tx_ready);
		volatile uint32_t *d = (volatile uint32_t *)kva_to_pa(s.uart_tx_data);
		r[0] = 0x52800020u; /* mov w0, #1 */
		r[1] = 0xd65f03c0u; /* ret        */
		d[0] = 0xd65f03c0u; /* ret        */
		/*
		 * ... and the byte itself goes to loader_log_putc, which keeps it in the kernel's log
		 * buffer: that is how anything the first programs print reaches us at all. (This
		 * build of loader_log_putc calls nothing, so there is no way back round.)
		 */
		if (s.log_putc) {
			int64_t rel = (int64_t)(s.log_putc - s.uart_tx_data) >> 2;

			if (rel >= -(1 << 25) && rel < (1 << 25)) {
				d[0] = 0x14000000u | ((uint32_t)rel & 0x03ffffffu);
			}
		}
		/* and no input: the kernel's serial keyboard would otherwise read this UART's
		 * receive register, which here is another register entirely, for ever. */
		if (s.uart_rx_ready) {
			volatile uint32_t *rx = (volatile uint32_t *)kva_to_pa(s.uart_rx_ready);
			rx[0] = 0x52800000u; /* mov w0, #0 */
			rx[1] = 0xd65f03c0u; /* ret        */
		}
		out("vmapple_uart: transmit_ready patched, transmit_data -> loader_log_putc, receive off\n");
	}

	/*
	 * Everything written to /dev/console -- the kernel's own text and whatever the first
	 * programs print -- goes through uart_putc, and on this phone that is a PL011 driver
	 * writing into nothing. Send it to loader_log_putc instead (same argument, a character in
	 * w0), which keeps it in the kernel's log buffer and puts it out of the MediaTek UART as
	 * well. Without this the only voice userland has is lost.
	 */
	if (s.log_putc) {
		/* uart_putc is kprintf's way out, uart_putc_options the console's (and so userland's) */
		const uint64_t from[2] = { s.uart_putc, s.uart_putc_options };

		for (int i = 0; i < 2; i++) {
			if (!from[i]) {
				continue;
			}
			volatile uint32_t *at = (volatile uint32_t *)kva_to_pa(from[i]);
			int64_t rel = (int64_t)(s.log_putc - from[i]) >> 2;

			if (rel >= -(1 << 25) && rel < (1 << 25)) {
				at[0] = 0x14000000u | ((uint32_t)rel & 0x03ffffffu); /* b loader_log_putc */
			}
		}
		out("uart_putc and uart_putc_options -> loader_log_putc\n");
	}

	/*
	 * EOImode is per processor, and gic_fix_eoimode() below only reaches the one this code runs
	 * on. Every other core comes out of PSCI CPU_ON with the bit set again, takes one timer
	 * interrupt and goes deaf: with four cores iOS crawled on the one that worked, and the
	 * kernel's own heartbeat beat 3 times in 840 seconds.
	 *
	 * Each core calls gic_v3_irq_cpu_init() for itself, and in it writes zero to ICC_BPR1_EL1.
	 * That instruction becomes a write of zero to ICC_CTLR_EL1, which clears EOImode (and CBPR,
	 * which wants to be zero anyway). What is given up is BPR1 = 0, the preemption grouping,
	 * which keeps its reset value -- a small thing beside a core whose timer never fires again.
	 */
	if (s.gic_cpu_init) {
		volatile uint32_t *at = (volatile uint32_t *)kva_to_pa(s.gic_cpu_init);
		int done = 0;

		for (int i = 0; i < 256 && !done; i++) {
			if (at[i] == 0xd518cc7fu) {          /* msr ICC_BPR1_EL1, xzr */
				at[i] = 0xd518cc9fu;         /* msr ICC_CTLR_EL1, xzr */
				done = 1;
			}
		}
		out(done ? "gic_v3_irq_cpu_init: every core clears EOImode\n" :
		    "gic_v3_irq_cpu_init: the BPR1 write is not where it was -- EOImode stays set\n");
	}

	/* Have XNU come back here on a panic or an early exception. */
	if (s.stub_slot) {
		volatile uint64_t *slot = (volatile uint64_t *)kva_to_pa(s.stub_slot);
		if (slot[0] == 0x545352444c554e58ULL) { /* "XNULDRST" */
			slot[1] = (uint64_t)xnu_return_stub;
			slot[2] = XNU_CHECKPOINT;
			slot[3] = XNU_SLIDE;
			out("return stub at ");
			out_hex(slot[1]);
			out("\n");
		}
	}

	uint64_t kern_hi = (kva_to_pa(vm_hi) + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);
	uint64_t rd_pa = kern_hi;
	uint64_t rd_size = (pi.ramdisk_size + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);
	if (rd_size) {
		memset((void *)rd_pa, 0, rd_size);
		memcpy((void *)rd_pa, pi.ramdisk, pi.ramdisk_size);
	}
	/* and the big one off the flash, if it is there (with XNU_ROOT_EMMC the kernel reads it itself) */
	uint64_t sys_size = XNU_ROOT_EMMC ? 0 : load_system_image();
	uint64_t sys_pa = sys_size ? SYSTEM_PA : 0;
	uint64_t sys_span = (sys_size + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);

	uint64_t dt_pa = sys_size ? sys_pa + sys_span : rd_pa + rd_size;
	uint32_t dt_len = build_device_tree(dt_pa, rd_pa, rd_size, sys_pa, sys_span);
	uint64_t ba_pa = (dt_pa + dt_len + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);
	uint64_t top = ba_pa + PAGE_SIZE_MAX;

	struct boot_args *ba = (struct boot_args *)ba_pa;
	memset(ba, 0, sizeof(*ba));
	ba->revision = 2;
	ba->version = 2;
	ba->physBase = XNU_PHYS_BASE;
	ba->virtBase = KERNEL_VIRT_BASE;
	ba->memSize = XNU_MEM_SIZE;
	ba->memSizeActual = XNU_MEM_SIZE;
	ba->topOfKernelData = top;
	ba->deviceTreeP = dt_pa - XNU_SLIDE;
	ba->deviceTreeLength = dt_len;
	ba->video.v_baseAddr = fb_base;
	ba->video.v_display = XNU_VERBOSE ? 0 : 1; /* 0: the kernel's text console, 1: for iOS to draw */
	ba->video.v_rowBytes = fb_pitch;
	ba->video.v_width = PANEL_W;
	ba->video.v_height = PANEL_H;
	ba->video.v_depth = 32;
	if (chosen_in_menu) memcpy(ba->commandLine, XNU_BOOT_ARGS_STAY, sizeof(XNU_BOOT_ARGS_STAY));
	else memcpy(ba->commandLine, XNU_BOOT_ARGS, sizeof(XNU_BOOT_ARGS));

	out("md0 ");
	out_hex(sys_size ? sys_pa : rd_pa);
	out(sys_size ? " (the system image), md1 " : XNU_ROOT_EMMC ? " is none: md1 (root.apfs), the system image on the eMMC" :
	    " (root.apfs only)");
	if (sys_size) {
		out_hex(rd_pa);
	}
	out("\nboot-args: "); out(ba->commandLine); out("\nframebuffer ");
	out_hex(fb_base);
	out(" pitch ");
	out_dec(fb_pitch);
	out(", XNU memory ");
	out_hex(XNU_PHYS_BASE);
	out("+");
	out_hex(XNU_MEM_SIZE);
	out(", LK device tree ");
	out_hex(lk_dtb);
	out("\n");


#if LOADER_ONLY
    out("F22 Pro loader preparation passed; XNU entry deferred\n");
    chain_android();
#endif
    /* Independent timeout. A reset boots Android because the request is already consumed. */
    wr32(TOPRGU_LENGTH, ((30u * 32768u / 512u) << 5) | 0x8u);
    wr32(TOPRGU_RESTART, TOPRGU_RESTART_KEY);
    wr32(TOPRGU_MODE, TOPRGU_MODE_KEY | 0x1u);
    out("Jumping to XNU (30-second watchdog)...\n");
	jump_to_kernel(kva_to_pa(entry_va), ba_pa);
	__builtin_unreachable();
}

/* A request is consumed before running XNU. The next boot always defaults to Android. */
static int xnu_requested(void) {
    static const char flag[] = "F22PRO:BOOT-XNU-ONCE";
    volatile struct ramoops_hdr *h = (volatile struct ramoops_hdr *)RAMOOPS_PMSG;
    volatile char *data = (volatile char *)(RAMOOPS_PMSG + sizeof(*h));
    uint32_t cap = RAMOOPS_PMSG_SIZE - sizeof(*h);
    if (h->sig != RAMOOPS_SIG || h->size > cap || h->start >= cap) return 0;
    for (uint32_t at = 0; at + sizeof(flag)-1 <= cap; at++) {
        uint32_t k = 0;
        while (k < sizeof(flag)-1 && data[at+k] == flag[k]) k++;
        if (k == sizeof(flag)-1) {
            for (k = 0; k < sizeof(flag)-1; k++) data[at+k] = '-';
            return 1;
        }
    }
    return 0;
}
/* ---- the boot menu ----
 * Shown on every power-on that is not a one-time XNU request (run_test.py, boot-xnu.sh). Android is
 * the default and starts after MENU_SECONDS untouched; a key press stops the count, and then the
 * menu waits for as long as it takes. Matrix bits are the F22 Pro's kpd-hw-init-map (keymap.h):
 * a key's bit in KP_MEM1..5 is clear while it is down, once LK has started the keypad scan. */
#define KPD_MEM(i)       (0x10010004ULL + 4 * (i))
#define MENU_SECONDS     3
#define KEY_UP           (1u << 0)
#define KEY_DOWN         (1u << 1)
#define KEY_OK           (1u << 2)
#define KEY_ONE          (1u << 3)
#define KEY_TWO          (1u << 4)
#define KEY_OTHER        (1u << 5)
static uint32_t menu_keys(void) {
    static const uint8_t mapped[] = {0,2,3,6,7,11,12,15,16,29,30,33,34,57,58,61,62,65,66,69,70,71};
    uint32_t mem[5], keys = 0, down = 0;
    for (int i = 0; i < 5; i++) mem[i] = rd32(KPD_MEM(i)) & 0xffffu;
    for (unsigned i = 0; i < sizeof(mapped); i++) {
        unsigned b = mapped[i];
        if (mem[b / 16] & (1u << (b % 16))) continue;
        down++;
        keys |= b == 7 ? KEY_UP : b == 2 ? KEY_DOWN : b == 16 ? KEY_OK :
                b == 71 ? KEY_ONE : b == 70 ? KEY_TWO : KEY_OTHER;
    }
    /* a scan that is not running reads as everything down: then the keys are not there at all,
     * and Android still starts on time */
    return down > 3 ? 0 : keys;
}
static void menu_text(uint32_t y, uint32_t scale, uint32_t fg, uint32_t bg, const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    fbc.scale = scale; fbc.fg = fg; fbc.bg = bg; fbc.y = y;
    fbc.x = n * 8 * scale < PANEL_W ? (uint32_t)(PANEL_W - n * 8 * scale) / 2 : 0;
    while (*s) fbcon_putc(*s++);
}
static void menu_items(int sel) {
    static const char *const name[2] = {"Android", "iOS"};
    for (int i = 0; i < 2; i++) {
        uint32_t y = 330 + i * 130, bg = i == sel ? 0xff2f6fe0u : 0xff262626u;
        fb_rect(80, y, PANEL_W - 160, 100, bg);
        menu_text(y + 18, 4, i == sel ? 0xffffffffu : 0xffb0b0b0u, bg, name[i]);
    }
}
static void menu_status(const char *s) {
    fb_rect(0, 720, PANEL_W, 32, 0xff000000u);
    menu_text(720, 2, 0xffc8c8c8u, 0xff000000u, s);
}
/* LK leaves its "Orange State" warning on a layer of its own over the framebuffer (as f22_ovlclean finds in
 * the kernel): every enabled layer of OVL0 and OVL0_2L that does not read the framebuffer is switched off
 * while the menu shows, and put back as LK left it before Android starts. */
static const uint64_t menu_ovl[2] = {0x1400b000ULL, 0x1400c000ULL};
static uint32_t menu_src_con[2];
static void menu_layers_hide(void) {
    for (int i = 0; i < 2; i++) {
        uint32_t src = rd32(menu_ovl[i] + OVL_SRC_CON), off = 0;
        menu_src_con[i] = src;
        for (unsigned l = 0; l < 4; l++)
            if (((src >> l) & 1) && rd32(menu_ovl[i] + OVL_L0_ADDR + 0x20 * l) != (uint32_t)fb_base) off |= 1u << l;
        if (off) wr32(menu_ovl[i] + OVL_SRC_CON, src & ~off);
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
static void menu_layers_restore(void) {
    for (int i = 0; i < 2; i++) wr32(menu_ovl[i] + OVL_SRC_CON, menu_src_con[i]);
    __asm__ volatile("dsb sy" ::: "memory");
}
/* 0: Android, 1: iOS */
static int boot_menu(void) {
    char count[] = "Android in 3 s - any key waits";
    uint64_t f = dbg_freq(), start = dbg_ticks();
    uint32_t prev = menu_keys(), shown = 0;
    int sel = 0, waiting = 0;
    fb_rect(0, 0, PANEL_W, PANEL_H, 0xff000000u);
    menu_text(140, 4, 0xffffffffu, 0xff000000u, "HakiOS");
    menu_text(230, 2, 0xffc8c8c8u, 0xff000000u, "Choose a system to start");
    menu_items(sel);
    menu_text(640, 2, 0xff909090u, 0xff000000u, "Up/Down to choose, OK to start");
    for (;;) {
        uint32_t left = (uint32_t)((dbg_ticks() - start) / f);
        left = left >= MENU_SECONDS ? 0 : MENU_SECONDS - left;
        if (!waiting && left == 0) return 0;
        if (!waiting && left != shown) { count[11] = (char)('0' + left); menu_status(count); shown = left; }
        dbg_delay_ms(10);
        uint32_t a = menu_keys();
        dbg_delay_ms(10);
        if (menu_keys() != a) continue;             /* still bouncing */
        uint32_t pressed = a & ~prev;
        prev = a;
        if (!pressed) continue;
        if (!waiting) { waiting = 1; menu_status("Waiting for your choice"); }
        if (pressed & KEY_ONE) return 0;
        if (pressed & KEY_TWO) return 1;
        if (pressed & KEY_OK) return sel;
        if ((pressed & KEY_UP) && sel) menu_items(sel = 0);
        if ((pressed & KEY_DOWN) && !sel) menu_items(sel = 1);
    }
}
/* LK starts the boot image for power-off charging too: that one goes straight to Android */
static int charger_boot(uint64_t dtb) {
    static const char flag[] = "androidboot.mode=charger";
    const uint8_t *b = (const uint8_t *)dtb;
    uint32_t size = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7];
    if (size > 0x100000) size = 0x100000;
    for (uint32_t at = 0; at + sizeof(flag) - 1 <= size; at++) {
        uint32_t k = 0;
        while (k < sizeof(flag) - 1 && b[at + k] == (uint8_t)flag[k]) k++;
        if (k == sizeof(flag) - 1) return 1;
    }
    return 0;
}
static int framebuffer_ready(void) {
    fb_base = rd32(OVL0_BASE + OVL_L0_ADDR);
    fb_pitch = rd32(OVL0_BASE + OVL_L0_PITCH) & 0xffff;
    return fb_pitch == LK_FB_PITCH && fb_base >= LK_FB_BASE &&
           fb_base <= LK_FB_BASE + LK_FB_SIZE - fb_pitch * PANEL_H;
}
void mtkloader_main(uint64_t dtb) {
    struct fdt_layout layout;
    lk_dtb = dtb;
    wdt_disable();
    /* XNU's RAM must not hold LK's device tree (needed to chain Android) or the firmware's
     * dramc-rk1 page at 0x13ffff000 (the only static reservation above 0xc0000000). */
    if ((dtb + 0x100000 > XNU_PHYS_BASE && dtb < XNU_PHYS_BASE + XNU_MEM_SIZE) ||
        XNU_PHYS_BASE + XNU_MEM_SIZE > 0x13ffff000ULL) chain_android();
    if (dtb < 0x40000000 || dtb > 0x13ff00000 || (dtb & 3) ||
        !fdt_layout_read((const void *)dtb, 0x100000, &layout) ||
        layout.pstore != PSTORE_BASE || layout.pstore_size != PSTORE_SIZE ||
        layout.framebuffer != LK_FB_BASE || layout.framebuffer_size != LK_FB_SIZE ||
        layout.tag_framebuffer != LK_FB_BASE || layout.tag_size != LK_FB_SIZE) chain_android();
    if (!xnu_requested()) {
        if (charger_boot(dtb) || !framebuffer_ready()) chain_android();
        fbcon_init(fb_base, fb_pitch, 0, 1);
        menu_layers_hide();
        if (!boot_menu()) {
            fb_rect(0, 0, PANEL_W, PANEL_H, 0xff000000u);
            menu_text(440, 3, 0xffffffffu, 0xff000000u, "Starting Android");
            menu_layers_restore();
            chain_android();
        }
        chosen_in_menu = 1;
    }
    plog_allowed = 1;
    plog_reset();
    if (!framebuffer_ready()) chain_android();
    fbcon_init(fb_base, fb_pitch, 0, 1);
    fb_rect(0,0,PANEL_W,PANEL_H,0xff000000);
    out("HakiOS F22 Pro kernel bootstrap\n");
    if (chosen_in_menu) out("boot menu: iOS chosen; it stays until it is shut down\n");
    out("FDT, framebuffer and pstore guards passed\n");
    out("XNU cores=1; RAM=768 MiB; peripheral drivers off\n");
    run_xnu();
}
