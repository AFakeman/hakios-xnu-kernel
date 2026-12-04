/* SPDX-License-Identifier: APSL-2.0
 * F22 Pro: the kernel's log over USB (boot-arg f22_usb=1).
 *
 * The MT6768's USB 2.0 device controller is MediaTek's Mentor MUSB ("mediatek,mt6768-usb20", 0x11200000,
 * SPI 97) behind a T-PHY v1 USB 2.0 port (0x11cc0800). Android drives it with musb-hdrc; nothing of Apple's
 * runs on it, so this file is a small device-side stack of its own: one full-speed CDC-ACM serial port
 * (VID 0x1209, PID 0x0001: pid.codes' test pair), which macOS shows as /dev/cu.usbmodem* with its own driver.
 * Everything the kernel's log gets (loader_log_put_locked, osfmk/arm64/loader_return.c) is copied into an 8 MiB
 * ring here, from the first line after this file starts, and sent out of bulk IN endpoint 1 while the Mac has the
 * port open (DTR set): what macOS reads before then is thrown away. What the Mac sends (bulk OUT endpoint 2) is
 * read and dropped.
 *
 * Register facts: the MUSB core's map (Linux drivers/usb/musb/musb_regs.h), MediaTek's wrapper (L1 interrupt
 * status 0xa0 and mask 0xa4; INTRUSB/INTRTX/INTRRX cleared by writing back what was read, drivers/usb/musb/
 * mediatek.c) and the T-PHY's USB 2.0 bank (drivers/phy/mediatek/phy-mtk-tphy.c: USBPHYACR0/4/5/6, U2PHYDTM0/1).
 * The clocks (infracfg's gates, topckgen's usb_top_sel) are logged before the controller is touched: this
 * first version only reads them, and goes no further if the controller does not answer.
 *
 * The controller is polled every millisecond from a kernel thread; its interrupt is not used yet.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <kern/startup.h>
#include <kern/sched_prim.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/systm.h>
#include <os/atomic_private.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void (*volatile loader_log_tap)(char c);
extern char loader_log[];
extern uint32_t loader_log_len;

#define USB_PHYS        0x11200000u
#define SIF_PHYS        0x11cc0000u         /* the T-PHY; its USB 2.0 port at + 0x800 */
#define INFRA_PHYS      0x10001000u
#define TOPCK_PHYS      0x10000000u

/* MUSB core */
#define M_FADDR         0x00
#define M_POWER         0x01
#define M_INTRTX        0x02
#define M_INTRRX        0x04
#define M_INTRTXE       0x06
#define M_INTRRXE       0x08
#define M_INTRUSB       0x0a
#define M_INTRUSBE      0x0b
#define M_FRAME         0x0c
#define M_INDEX         0x0e
#define M_TESTMODE      0x0f
#define M_TXMAXP        0x10
#define M_CSR0          0x12                /* TXCSR for endpoints 1 and up */
#define M_RXMAXP        0x14
#define M_RXCSR         0x16
#define M_COUNT0        0x18                /* RXCOUNT for endpoints 1 and up */
#define M_FIFO(n)       (0x20 + 4 * (n))
#define M_DEVCTL        0x60
#define M_TXFIFOSZ      0x62
#define M_RXFIFOSZ      0x63
#define M_TXFIFOADD     0x64
#define M_RXFIFOADD     0x66
#define M_HWVERS        0x6c
#define M_EPINFO        0x78
#define M_RAMINFO       0x79
#define M_L1INTS        0xa0
#define M_L1INTM        0xa4

#define POWER_HSMODE    0x10
#define POWER_HSENAB    0x20
#define POWER_SOFTCONN  0x40
#define INTR_SUSPEND    0x01
#define INTR_RESUME     0x02
#define INTR_RESET      0x04
#define INTR_DISCON     0x20

#define CSR0_RXPKTRDY   0x0001
#define CSR0_TXPKTRDY   0x0002
#define CSR0_SENTSTALL  0x0004
#define CSR0_DATAEND    0x0008
#define CSR0_SETUPEND   0x0010
#define CSR0_SENDSTALL  0x0020
#define CSR0_SVDRXPKTRDY 0x0040
#define CSR0_SVDSETUPEND 0x0080
#define CSR0_FLUSHFIFO  0x0100

#define TXCSR_TXPKTRDY  0x0001
#define TXCSR_FIFONOTEMPTY 0x0002
#define TXCSR_UNDERRUN  0x0004
#define TXCSR_FLUSHFIFO 0x0008
#define TXCSR_SENTSTALL 0x0020
#define TXCSR_CLRDATATOG 0x0040
#define TXCSR_MODE      0x2000
#define RXCSR_RXPKTRDY  0x0001
#define RXCSR_FLUSHFIFO 0x0010
#define RXCSR_SENTSTALL 0x0040
#define RXCSR_CLRDATATOG 0x0080

/* T-PHY v1, USB 2.0 port registers (from the port's base) */
#define U2_ACR0         0x00
#define U2_ACR4         0x20
#define U2_ACR5         0x14
#define U2_ACR6         0x18
#define U2_DTM0         0x68
#define U2_DTM1         0x6c

static vm_offset_t usb, sif, infra, topck;
static volatile uint32_t usb_on;
static uint32_t usb_mode;

static inline uint8_t r8(uint32_t o) { return *(volatile uint8_t *)(usb + o); }
static inline uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(usb + o); }
static inline uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(usb + o); }
static inline void w8(uint32_t o, uint8_t v) { *(volatile uint8_t *)(usb + o) = v; }
static inline void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(usb + o) = v; }
static inline void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(usb + o) = v; }
static inline uint32_t phy_rd(uint32_t o) { return *(volatile uint32_t *)(sif + 0x800 + o); }
static inline void phy_wr(uint32_t o, uint32_t v) { *(volatile uint32_t *)(sif + 0x800 + o) = v; }
static inline void phy_set(uint32_t o, uint32_t m) { phy_wr(o, phy_rd(o) | m); }
static inline void phy_clr(uint32_t o, uint32_t m) { phy_wr(o, phy_rd(o) & ~m); }

/* ---- the log's copy: one producer (loader_log_put_locked, under its lock), one consumer (the thread) ---- */
#define RING_SIZE       (8u << 20)
static char ring[RING_SIZE];
static volatile uint32_t ring_head, ring_tail, ring_dropped;

static void
usb_tap(char c)
{
	uint32_t head = ring_head;

	if (head - ring_tail >= RING_SIZE) {
		ring_dropped++;
		return;
	}
	ring[head % RING_SIZE] = c;
	os_atomic_store(&ring_head, head + 1, release);
}

/* ---- descriptors: a full-speed CDC-ACM port ---- */
static const uint8_t dev_desc[18] = {
	18, 1, 0x00, 0x02, 0x02, 0x00, 0x00, 64,
	0x09, 0x12, 0x01, 0x00, 0x00, 0x01, 1, 2, 3, 1,
};
static const uint8_t cfg_desc[67] = {
	9, 2, 67, 0, 2, 1, 0, 0x80, 250,             /* request 500 mA, in USB's 2 mA units */
	9, 4, 0, 0, 1, 0x02, 0x02, 0x01, 0,             /* interface 0: communications, ACM, AT commands */
	5, 0x24, 0x00, 0x10, 0x01,                      /* header, CDC 1.10 */
	5, 0x24, 0x01, 0x00, 0x01,                      /* call management: data interface 1 */
	4, 0x24, 0x02, 0x02,                            /* ACM: line coding and serial state */
	5, 0x24, 0x06, 0x00, 0x01,                      /* union: 0 controls 1 */
	7, 5, 0x83, 0x03, 16, 0, 16,                    /* endpoint 3 IN, interrupt, 16 bytes */
	9, 4, 1, 0, 2, 0x0a, 0x00, 0x00, 0,             /* interface 1: data */
	7, 5, 0x02, 0x02, 64, 0, 0,                     /* endpoint 2 OUT, bulk */
	7, 5, 0x81, 0x02, 64, 0, 0,                     /* endpoint 1 IN, bulk */
};
static const char *const strings[] = { NULL, "HakiOS", "F22 Pro kernel log", "f22pro" };

/* ---- endpoint 0 ---- */
enum { EP0_IDLE, EP0_IN, EP0_OUT, EP0_STATUS };
static int ep0_state;
static const uint8_t *ep0_data;
static uint32_t ep0_left;
static uint8_t ep0_buf[64];
static uint8_t pending_addr;
static bool addr_pending, configured;
static bool suspended;
bool redwood_f22_usb_charge_configured(void);
bool redwood_f22_usb_charge_configured(void) {
	return os_atomic_load(&configured, acquire) && !os_atomic_load(&suspended, acquire);
}
bool redwood_f22_usb_charge_suspended(void);
bool redwood_f22_usb_charge_suspended(void) {
	return os_atomic_load(&suspended, acquire);
}
static uint8_t line_coding[7] = { 0x00, 0xc2, 0x01, 0x00, 0, 0, 8 };   /* 115200 8N1 */
static uint16_t line_state;
static uint32_t setups, resets, said_setups, sent_bytes, sent_packets, out_bytes, zlps;
static bool last_full;
static uint32_t pk_short, pk_full;

static void
fifo_write(unsigned ep, const uint8_t *data, uint32_t length)
{
	for (uint32_t i = 0; i < length; i++) {
		w8(M_FIFO(ep), data[i]);
	}
}

static void
fifo_read(unsigned ep, uint8_t *data, uint32_t length)
{
	for (uint32_t i = 0; i < length; i++) {
		data[i] = r8(M_FIFO(ep));
	}
}

static void
ep0_send_next(void)
{
	uint32_t n = ep0_left > 64 ? 64 : ep0_left;

	fifo_write(0, ep0_data, n);
	ep0_data += n;
	ep0_left -= n;
	if (ep0_left == 0) {
		ep0_state = EP0_STATUS;
		w16(M_CSR0, CSR0_TXPKTRDY | CSR0_DATAEND);
	} else {
		ep0_state = EP0_IN;
		w16(M_CSR0, CSR0_TXPKTRDY);
	}
}

static void
eps_configure(void)
{
	/* endpoint 1 IN bulk 64 at FIFO 64; endpoint 2 OUT bulk 64 at 128; endpoint 3 IN interrupt 16 at 192 */
	w8(M_INDEX, 1);
	w8(M_TXFIFOSZ, 3);
	w16(M_TXFIFOADD, 64 / 8);
	w16(M_TXMAXP, 64);
	w16(M_CSR0, TXCSR_MODE | TXCSR_CLRDATATOG | TXCSR_FLUSHFIFO);
	w16(M_CSR0, TXCSR_MODE | TXCSR_CLRDATATOG | TXCSR_FLUSHFIFO);
	w8(M_INDEX, 2);
	w8(M_RXFIFOSZ, 3);
	w16(M_RXFIFOADD, 128 / 8);
	w16(M_RXMAXP, 64);
	w16(M_RXCSR, RXCSR_CLRDATATOG | RXCSR_FLUSHFIFO);
	w16(M_RXCSR, RXCSR_CLRDATATOG | RXCSR_FLUSHFIFO);
	w8(M_INDEX, 3);
	w8(M_TXFIFOSZ, 1);
	w16(M_TXFIFOADD, 192 / 8);
	w16(M_TXMAXP, 16);
	w16(M_CSR0, TXCSR_MODE | TXCSR_CLRDATATOG | TXCSR_FLUSHFIFO);
	w8(M_INDEX, 0);
	last_full = false;
}

/* a SETUP packet: answered, or the endpoint stalled */
static void
ep0_setup(const uint8_t *s)
{
	const uint8_t type = s[0], request = s[1];
	const uint16_t value = (uint16_t)(s[2] | s[3] << 8), length = (uint16_t)(s[6] | s[7] << 8);
	const uint8_t *data = NULL;
	uint32_t n = 0;
	bool ok = true, in = (type & 0x80) != 0;

	setups++;
	if (said_setups++ < 40) {
		printf("f22usb: setup %02x %02x %04x %04x %04x\n", type, request, value, s[4] | s[5] << 8, length);
	}
	if ((type & 0x60) == 0x00) {                    /* standard */
		switch (request) {
		case 0x06:                              /* GET_DESCRIPTOR */
			switch (value >> 8) {
			case 1: data = dev_desc; n = sizeof(dev_desc); break;
			case 2: data = cfg_desc; n = sizeof(cfg_desc); break;
			case 3:
				if ((value & 0xff) == 0) {
					static const uint8_t lang[4] = { 4, 3, 0x09, 0x04 };
					data = lang;
					n = 4;
				} else if ((value & 0xff) < sizeof(strings) / sizeof(strings[0])) {
					const char *str = strings[value & 0xff];
					uint32_t len = (uint32_t)strlen(str);

					ep0_buf[0] = (uint8_t)(2 + 2 * len);
					ep0_buf[1] = 3;
					for (uint32_t i = 0; i < len; i++) {
						ep0_buf[2 + 2 * i] = (uint8_t)str[i];
						ep0_buf[3 + 2 * i] = 0;
					}
					data = ep0_buf;
					n = ep0_buf[0];
				} else {
					ok = false;
				}
				break;
			default: ok = false; break;     /* (device qualifier and the rest: full speed only) */
			}
			break;
		case 0x05:                              /* SET_ADDRESS: taken once the status stage is over */
			pending_addr = (uint8_t)(value & 0x7f);
			addr_pending = true;
			break;
		case 0x09:                              /* SET_CONFIGURATION */
			os_atomic_store(&configured, value == 1, release);
			if (configured) {
				eps_configure();
			}
			printf("f22usb: configuration %u\n", value);
			break;
		case 0x08:                              /* GET_CONFIGURATION */
			ep0_buf[0] = configured ? 1 : 0;
			data = ep0_buf;
			n = 1;
			break;
		case 0x00:                              /* GET_STATUS */
			ep0_buf[0] = ep0_buf[1] = 0;
			data = ep0_buf;
			n = 2;
			break;
		case 0x0a:                              /* GET_INTERFACE */
			ep0_buf[0] = 0;
			data = ep0_buf;
			n = 1;
			break;
		case 0x01: case 0x03: case 0x0b:        /* CLEAR_FEATURE, SET_FEATURE, SET_INTERFACE */
			break;
		default:
			ok = false;
		}
	} else if ((type & 0x60) == 0x20) {             /* class: CDC-ACM */
		switch (request) {
		case 0x20:                              /* SET_LINE_CODING: 7 bytes follow */
			if (length != 7) {
				ok = false;
				break;
			}
			w16(M_CSR0, CSR0_SVDRXPKTRDY);
			ep0_state = EP0_OUT;
			return;
		case 0x21:                              /* GET_LINE_CODING */
			data = line_coding;
			n = 7;
			break;
		case 0x22:                              /* SET_CONTROL_LINE_STATE */
			line_state = value;
			printf("f22usb: the Mac %s the port (lines %#x)\n", value & 1 ? "opened" : "closed", value);
			break;
		case 0x23:                              /* SEND_BREAK */
			break;
		default:
			ok = false;
		}
	} else {
		ok = false;
	}

	if (!ok) {
		w16(M_CSR0, CSR0_SVDRXPKTRDY | CSR0_SENDSTALL);
		ep0_state = EP0_IDLE;
		return;
	}
	if (in && data != NULL) {
		w16(M_CSR0, CSR0_SVDRXPKTRDY);
		ep0_data = data;
		ep0_left = n < length ? n : length;
		ep0_send_next();
		return;
	}
	w16(M_CSR0, CSR0_SVDRXPKTRDY | CSR0_DATAEND);
	ep0_state = EP0_STATUS;
}

static void
ep0_irq(void)
{
	uint16_t csr;

	w8(M_INDEX, 0);
	csr = r16(M_CSR0);
	if (csr & CSR0_SENTSTALL) {
		w16(M_CSR0, csr & ~CSR0_SENTSTALL);
		ep0_state = EP0_IDLE;
		csr = r16(M_CSR0);
	}
	if (csr & CSR0_SETUPEND) {
		w16(M_CSR0, CSR0_SVDSETUPEND);
		ep0_state = EP0_IDLE;
		csr = r16(M_CSR0);
	}
	if (ep0_state == EP0_STATUS) {
		/* the status stage is over */
		if (addr_pending) {
			w8(M_FADDR, pending_addr);
			addr_pending = false;
			printf("f22usb: address %u\n", pending_addr);
		}
		ep0_state = EP0_IDLE;
	}
	if (ep0_state == EP0_IN) {
		if (!(csr & CSR0_TXPKTRDY)) {
			ep0_send_next();
		}
		return;
	}
	if (!(csr & CSR0_RXPKTRDY)) {
		return;
	}
	if (ep0_state == EP0_OUT) {
		uint32_t count = r16(M_COUNT0) & 0x7f;

		fifo_read(0, ep0_buf, count > 64 ? 64 : count);
		if (count >= 7) {
			memcpy(line_coding, ep0_buf, 7);
		}
		w16(M_CSR0, CSR0_SVDRXPKTRDY | CSR0_DATAEND);
		ep0_state = EP0_STATUS;
		return;
	}
	if ((r16(M_COUNT0) & 0x7f) != 8) {
		w16(M_CSR0, CSR0_SVDRXPKTRDY | CSR0_SENDSTALL);
		return;
	}
	{
		uint8_t setup[8];

		fifo_read(0, setup, 8);
		ep0_setup(setup);
	}
}

static void
bulk_in(void)
{
	uint16_t csr;
	uint32_t head, tail, n;
	uint8_t packet[64];

	if (!configured || !(line_state & 1)) {
		return;
	}
	w8(M_INDEX, 1);
	csr = r16(M_CSR0);
	if (csr & TXCSR_SENTSTALL) {
		w16(M_CSR0, (uint16_t)(csr & ~TXCSR_SENTSTALL));
	}
	if (csr & (TXCSR_TXPKTRDY | TXCSR_FIFONOTEMPTY)) {
		return;
	}
	head = os_atomic_load(&ring_head, acquire);
	tail = ring_tail;
	n = head - tail;
	if (n == 0) {
		if (last_full) {                        /* a short packet ends the Mac's read */
			w16(M_CSR0, (uint16_t)(TXCSR_MODE | TXCSR_TXPKTRDY));
			last_full = false;
			zlps++;
		}
		return;
	}
	if (n > 64) {
		n = 64;
	}
	for (uint32_t i = 0; i < n; i++) {
		packet[i] = (uint8_t)ring[(tail + i) % RING_SIZE];
	}
	fifo_write(1, packet, n);
	w16(M_CSR0, (uint16_t)(TXCSR_MODE | TXCSR_TXPKTRDY));
	os_atomic_store(&ring_tail, tail + n, release);
	last_full = n == 64;
	if (n == 64) {
		pk_full++;
	} else {
		pk_short++;
	}
	sent_bytes += n;
	sent_packets++;
}

static void
bulk_out(void)
{
	uint16_t csr;
	uint8_t junk[64];
	uint32_t count;

	if (!configured) {
		return;
	}
	w8(M_INDEX, 2);
	csr = r16(M_RXCSR);
	if (csr & RXCSR_SENTSTALL) {
		w16(M_RXCSR, (uint16_t)(csr & ~RXCSR_SENTSTALL));
	}
	if (!(csr & RXCSR_RXPKTRDY)) {
		return;
	}
	count = r16(M_COUNT0) & 0x3ff;
	fifo_read(2, junk, count > 64 ? 64 : count);
	out_bytes += count;
	w16(M_RXCSR, (uint16_t)(csr & ~RXCSR_RXPKTRDY));
}

/* packets back to back while the Mac takes them (one is ~50 us on the wire), up to 256 a poll */
static void
bulk_in_burst(void)
{
	for (unsigned p = 0; p < 256; p++) {
		uint32_t before = sent_packets + zlps;

		bulk_in();
		if (sent_packets + zlps == before) {
			return;
		}
		w8(M_INDEX, 1);
		for (unsigned i = 0; r16(M_CSR0) & TXCSR_TXPKTRDY; i++) {
			if (i >= 200) {
				return;                 /* the Mac is not reading now */
			}
			delay(1);
		}
	}
}

static void
usb_poll(void)
{
	uint8_t intr_usb = r8(M_INTRUSB);
	uint16_t intr_tx = r16(M_INTRTX), intr_rx = r16(M_INTRRX);

	/* MediaTek's: written back to be cleared */
	if (intr_usb) {
		w8(M_INTRUSB, intr_usb);
	}
	if (intr_tx) {
		w16(M_INTRTX, intr_tx);
	}
	if (intr_rx) {
		w16(M_INTRRX, intr_rx);
	}
	if (intr_usb & INTR_RESET) {
		os_atomic_store(&suspended, false, release);
		resets++;
		if (resets <= 8) {
			printf("f22usb: bus reset %u (power %#x, devctl %#x)\n", resets, r8(M_POWER), r8(M_DEVCTL));
		}
		w8(M_FADDR, 0);
		os_atomic_store(&configured, false, release);
		addr_pending = false;
		ep0_state = EP0_IDLE;
		eps_configure();
	}
	if ((intr_usb & INTR_DISCON) && configured) {
		printf("f22usb: disconnected\n");
		os_atomic_store(&configured, false, release);
	}
	if (intr_usb & INTR_SUSPEND) os_atomic_store(&suspended, true, release);
	if (intr_usb & INTR_RESUME) os_atomic_store(&suspended, false, release);
	/* endpoint 0's interrupt, or anything it waits on (its interrupt may be missed between polls) */
	w8(M_INDEX, 0);
	if ((intr_tx & 1) || (r16(M_CSR0) & (CSR0_RXPKTRDY | CSR0_SETUPEND | CSR0_SENTSTALL)) ||
	    (ep0_state == EP0_IN && !(r16(M_CSR0) & CSR0_TXPKTRDY))) {
		ep0_irq();
	}
	bulk_out();
	bulk_in_burst();
	w8(M_INDEX, 0);
}

/* ---- bring-up ---- */
static void
usb_regs(const char *when)
{
	printf("f22usb: %s: power %#x devctl %#x intrusbe %#x txe %#x rxe %#x l1ints %#x l1intm %#x faddr %#x "
	    "hwvers %#x epinfo %#x raminfo %#x frame %u\n", when, r8(M_POWER), r8(M_DEVCTL), r8(M_INTRUSBE), r16(M_INTRTXE),
	    r16(M_INTRRXE), r32(M_L1INTS), r32(M_L1INTM), r8(M_FADDR), r16(M_HWVERS), r8(M_EPINFO), r8(M_RAMINFO),
	    r16(M_FRAME) & 0x7ff);
	printf("f22usb: %s: phy acr0 %#x acr4 %#x acr5 %#x acr6 %#x dtm0 %#x dtm1 %#x\n", when, phy_rd(U2_ACR0),
	    phy_rd(U2_ACR4), phy_rd(U2_ACR5), phy_rd(U2_ACR6), phy_rd(U2_DTM0), phy_rd(U2_DTM1));
}

static bool
usb_bring_up(void)
{
	uint32_t *ifr = (uint32_t *)infra;
	uint32_t *top = (uint32_t *)topck;

	printf("f22usb: clocks: infra gated 0x90 %#x 0x94 %#x 0xac %#x 0xc8 %#x; topckgen cfg 0x80 %#x 0x90 %#x 0xa0 %#x\n",
	    ifr[0x90 / 4], ifr[0x94 / 4], ifr[0xac / 4], ifr[0xc8 / 4], top[0x80 / 4], top[0x90 / 4], top[0xa0 / 4]);
	usb_regs("as found");
	if (r16(M_HWVERS) == 0 && r8(M_EPINFO) == 0) {
		printf("f22usb: the controller does not answer (clock off?): stopping here\n");
		return false;
	}
	if (usb_mode < 2) {
		return false;
	}

	/* disconnected first, so the Mac sees a new device */
	w8(M_POWER, 0);
	w8(M_INTRUSBE, 0);
	w16(M_INTRTXE, 0);
	w16(M_INTRRXE, 0);
	w8(M_INTRUSB, r8(M_INTRUSB));
	w16(M_INTRTX, r16(M_INTRTX));
	w16(M_INTRRX, r16(M_INTRRX));
	delay(20000);

	/* the PHY as tphy's u2_phy_instance_init and _power_on, then device mode, its session forced valid */
	phy_clr(U2_DTM0, (1u << 26) | (1u << 18));                     /* FORCE_UART_EN, FORCE_SUSPENDM */
	phy_clr(U2_DTM1, 1u << 16);                                     /* RG_UART_EN */
	phy_set(U2_ACR0, 1u << 5);                                      /* INTR_EN */
	phy_clr(U2_ACR5, 1u << 11);                                     /* HS_100U_U3_EN */
	phy_clr(U2_ACR4, (1u << 9) | (1u << 8));                        /* GPIO_CTL, GPIO_MODE */
	phy_wr(U2_ACR6, (phy_rd(U2_ACR6) & ~((1u << 23) | 0xfu)) | 2u); /* BC11_SW_EN off, SQTH 2 */
	phy_clr(U2_DTM0, (3u << 4) | (0xfu << 10) | (1u << 23) | (1u << 21) | (1u << 20) | (1u << 19) | (1u << 17) |
	    (1u << 7) | (1u << 6) | (1u << 2));                         /* XCVRSEL, DATAIN, the forced parts */
	phy_set(U2_ACR6, 1u << 20);                                     /* OTG_VBUSCMP_EN */
	phy_wr(U2_DTM1, (phy_rd(U2_DTM1) & ~(1u << 4)) |
	    (1u << 13) | (1u << 12) | (1u << 11) | (1u << 10) | (1u << 9) |  /* forced: VBUSVALID SESSEND BVALID AVALID IDDIG */
	    (1u << 5) | (1u << 3) | (1u << 2) | (1u << 1));             /* VBUSVALID, BVALID, AVALID, IDDIG (device); SESSEND 0 */
	delay(1000);
	usb_regs("phy on");

	w8(M_DEVCTL, r8(M_DEVCTL) | 1);                                 /* SESSION */
	w8(M_FADDR, 0);
	eps_configure();
	w8(M_INTRUSBE, INTR_SUSPEND | INTR_RESUME | INTR_RESET | INTR_DISCON);
	w16(M_INTRTXE, 0x1 | 0x2 | 0x8);
	w16(M_INTRRXE, 0x4);
	w32(M_L1INTM, 0x7);                                             /* TX, RX, USB common (polled for now) */
	w8(M_POWER, POWER_SOFTCONN);                                    /* full speed: HSENAB off */
	delay(1000);
	usb_regs("connected");
	return true;
}

static int usb_event;

/* f22_usb=3: numbered lines of 16 bytes ("USBSEQ 00000123\n") once the Mac has the port open: 20 s at 1000 a
 * second, then 10000 at once -- which go missing, and where, tells the bus from the Mac's serial layer */
static uint32_t seq_next, seq_phase;
static uint64_t seq_began;

static void
usb_seq(void)
{
	uint64_t now = mach_absolute_time(), ns;

	if (usb_mode != 3 || !(line_state & 1) || seq_phase == 3) {
		return;
	}
	if (seq_phase == 0) {
		clock_get_uptime(&seq_began);
		seq_phase = 1;
		printf("f22usb: test lines begin\n");
	}
	absolutetime_to_nanoseconds(now - seq_began, &ns);
	if (seq_phase == 1) {
		uint32_t want = (uint32_t)(ns / NSEC_PER_MSEC);

		while (seq_next < want && seq_next < 20000) {
			printf("USBSEQ %08u\n", seq_next++);
		}
		if (seq_next >= 20000) {
			seq_phase = 2;
		}
	} else if (seq_phase == 2 && ns > 25 * NSEC_PER_SEC) {
		while (seq_next < 30000) {
			printf("USBSEQ %08u\n", seq_next++);
		}
		seq_phase = 3;
		printf("f22usb: test lines end: %u sent\n", seq_next);
	}
}

static void
usb_thread(__unused void *param, __unused wait_result_t wr)
{
	uint64_t next_say = 0, now;

	if (!usb_bring_up()) {
		usb_on = 0;
		return;                 /* (a kernel thread that returns is ended) */
	}
	usb_on = 2;
	for (;;) {
		usb_seq();
		usb_poll();
		now = mach_absolute_time();
		if (now >= next_say) {
			if (next_say != 0) {
				printf("f22usb: %u setups, %u resets, %s, lines %#x; sent %u bytes in %u packets (%u empty), "
				    "%u in the ring, %u dropped; %u bytes from the Mac; power %#x devctl %#x frame %u; %u full, %u short\n", setups, resets,
				    configured ? "configured" : "not configured", line_state, sent_bytes, sent_packets, zlps,
				    ring_head - ring_tail, ring_dropped, out_bytes, r8(M_POWER), r8(M_DEVCTL), r16(M_FRAME) & 0x7ff, pk_full, pk_short);
			}
			clock_interval_to_deadline(10, NSEC_PER_SEC, &next_say);
		}
		assert_wait_timeout((event_t)&usb_event, THREAD_UNINT, 1, NSEC_PER_MSEC);
		thread_block(THREAD_CONTINUE_NULL);
	}
}

static bool
f22_board(void)
{
	DTEntry chosen;
	const void *value;
	unsigned length;

	return SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	       SecureDTGetProperty(chosen, "darwin-board", &value, &length) == kSuccess &&
	       length == sizeof("f22pro") && memcmp(value, "f22pro", sizeof("f22pro")) == 0;
}

static thread_call_t usb_call;

static void
usb_start(__unused thread_call_param_t a, __unused thread_call_param_t b)
{
	thread_t thread;

	if (kernel_thread_start(usb_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		printf("f22usb: cannot start the thread\n");
	}
}

__startup_func static void
f22_usb_early(void)
{
	if (!PE_parse_boot_argn("f22_usb", &usb_mode, sizeof(usb_mode)) || usb_mode == 0 || !f22_board()) {
		return;
	}
	usb = ml_io_map(USB_PHYS, 0x1000);
	sif = ml_io_map(SIF_PHYS, 0x1000);
	infra = ml_io_map(INFRA_PHYS, 0x1000);
	topck = ml_io_map(TOPCK_PHYS, 0x1000);
	/* what the log already holds, then everything from here on */
	for (uint32_t i = 0; i < loader_log_len && i < RING_SIZE / 2; i++) {
		usb_tap(loader_log[i]);
	}
	loader_log_tap = usb_tap;
	usb_on = 1;
	usb_call = thread_call_allocate(usb_start, NULL);
	printf("f22usb: the log is copied for USB from here on (f22_usb=%u)\n", usb_mode);
	if (usb_call) {
		thread_call_enter(usb_call);
	}
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, f22_usb_early);

/* on the way back to Android: off the bus, the log no longer copied */
void redwood_f22_usb_quiesce(void);
void
redwood_f22_usb_quiesce(void)
{
	loader_log_tap = NULL;
	if (usb_on == 2) {
		w8(M_POWER, 0);
	}
}
