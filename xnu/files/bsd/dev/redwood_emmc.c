/*
 * The X6826B's eMMC as a block device: the "xnusys" partition, where the system image lives, read
 * when the kernel asks for it rather than held in memory. Boot-arg emmc_root=1 makes it the root
 * (iokit/bsddev/IOKitBSDInit.cpp asks redwood_emmc_root for it); /dev/emmc0 and /dev/remmc0 are its
 * nodes once devfs is up.
 *
 * Until now the loader read the whole image -- 2.4 GB of it -- into DRAM as the RAM disk md0,
 * in the 4 GB the kernel has: 2.5 GB wired before the first program ran, the rest too little for
 * iOS with its wallpaper (run 320: 10-26 MB free, the system "unhealthy", jetsam at work), and
 * three and a half minutes of every boot spent reading it (11 MB/s).
 *
 * Nothing is set up here: LK has powered the card, set its bus up and left it in the transfer
 * state, and mtkloader has read the GPT through it the same way (mtkloader/msdc.h) -- MSDC0 in PIO
 * mode, plain block reads (CMD17, or CMD18 then CMD12). Registers as Linux's
 * drivers/mmc/host/mtk-sd.c has them.
 *
 * F22 Pro adapter (HakiOS overlay; this phone has no "xnusys" partition). On darwin-board=f22pro
 * the image lives in an audited unallocated span of the Android "super" partition. Fail closed:
 * the GPT's "super" entry must start at block 1900544 and span 16777216 blocks, and the first
 * MiB of super (both LP metadata slots' headers and geometry) must still hash, FNV-1a 64, to the
 * value recorded when the span was audited (0x9f761196672270d5). The span starts 0x120000000
 * bytes into super, past every allocated extent of both LP slots, and is at most 2684354560
 * bytes long (2.5 GiB, ending 7.5 GB into super's 8 GiB). An OTA that reallocates super changes the metadata, and the root is then refused.
 * kern.redwood.f22.emmc (f22_emmc=1) runs the same checks read-only and reports them.
 *
 * Read only, by construction: the strategy routine refuses writes and opening for writing is
 * refused. One request at a time, under a mutex, in pieces of EMMC_MAX_BLOCKS.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/redwood_emmc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define MSDC0_PHYS       0x11230000u
#define EMMC_PART        "xnusys"
#define EMMC_MAX_BLOCKS  256                /* 128 KB a command */

#define MSDC_CFG         0x00
#define MSDC_CFG_PIO     (1u << 3)
#define MSDC_INT         0x0c
#define MSDC_FIFOCS      0x14
#define MSDC_FIFOCS_CLR  (1u << 31)
#define MSDC_RXDATA      0x1c
#define SDC_CMD          0x34
#define SDC_ARG          0x38
#define SDC_STS          0x3c
#define SDC_STS_BUSY     3u                 /* SDCBUSY, CMDBUSY */
#define SDC_BLK_NUM      0x50

#define INT_CMDRDY       (1u << 8)
#define INT_CMDTMO       (1u << 9)
#define INT_RSPCRCERR    (1u << 10)
#define INT_XFER_COMPL   (1u << 12)
#define INT_DATTMO       (1u << 14)
#define INT_DATCRCERR    (1u << 15)

#define CMD_RSP_R1       (1u << 7)
#define CMD_RSP_R1B      (6u << 7)
#define CMD_DTYPE_SINGLE (1u << 11)
#define CMD_DTYPE_MULTI  (2u << 11)
#define CMD_STOP         (1u << 14)
#define CMD_BLKLEN(n)    (((n) & 0xfffu) << 16)

static vm_offset_t msdc;
static uint64_t emmc_lba, emmc_blocks;      /* the partition: its first block, and the image's length in blocks */
static int emmc_bmajor = -1, emmc_cmajor = -1;
static uint32_t emmc_int_seen;              /* MSDC_INT bits read (reading clears them) but not yet used */
static const char *emmc_failed;
static uint32_t emmc_failed_status;
static uint64_t emmc_reads, emmc_read_blocks, emmc_errors;
static LCK_GRP_DECLARE(emmc_lck_grp, "redwood-emmc");
static LCK_MTX_DECLARE(emmc_lock, &emmc_lck_grp);

static inline uint32_t
rd(uint32_t reg)
{
	return *(volatile uint32_t *)(msdc + reg);
}

static inline void
wr(uint32_t reg, uint32_t value)
{
	*(volatile uint32_t *)(msdc + reg) = value;
}

static bool
fail(const char *what, uint32_t status)
{
	emmc_failed = what;
	emmc_failed_status = status;
	return false;
}

/* (spins are counted in register reads, as the loader does: about a microsecond each, give or take) */
static bool
wait_idle(void)
{
	for (uint32_t i = 0; i < 2000000; i++) {
		if (!(rd(SDC_STS) & SDC_STS_BUSY)) {
			return true;
		}
	}
	return fail("controller busy", rd(SDC_STS));
}

static bool
wait_int(uint32_t want, uint32_t bad, const char *what)
{
	for (uint32_t i = 0; i < 20000000; i++) {
		uint32_t status = rd(MSDC_INT);

		if (status) {
			wr(MSDC_INT, status);
			emmc_int_seen |= status;
		}
		if (emmc_int_seen & bad) {
			status = emmc_int_seen;
			emmc_int_seen = 0;
			return fail(what, status);
		}
		if (emmc_int_seen & want) {
			emmc_int_seen &= ~want;
			return true;
		}
	}
	return fail(what, emmc_int_seen);
}

static void
pio_mode(void)
{
	wr(MSDC_CFG, rd(MSDC_CFG) | MSDC_CFG_PIO);
	wr(MSDC_INT, rd(MSDC_INT));
	emmc_int_seen = 0;
	wr(MSDC_FIFOCS, rd(MSDC_FIFOCS) | MSDC_FIFOCS_CLR);
	for (uint32_t i = 0; i < 100000 && (rd(MSDC_FIFOCS) & MSDC_FIFOCS_CLR); i++) {
	}
}

static bool
stop(void)
{
	wr(SDC_ARG, 0);
	wr(SDC_CMD, 12 | CMD_RSP_R1B | CMD_STOP);
	return wait_int(INT_CMDRDY, INT_CMDTMO | INT_RSPCRCERR, "stop") && wait_idle();
}

/* blocks of 512 bytes from the card's block lba into dst (4-aligned) */
static bool
read_blocks(uint64_t lba, uint32_t blocks, uint32_t *dst)
{
	if (!wait_idle()) {
		return false;
	}
	pio_mode();
	wr(SDC_BLK_NUM, blocks);
	wr(SDC_ARG, (uint32_t)lba);                 /* high capacity: the unit is a block */
	wr(SDC_CMD, (blocks == 1 ? 17 : 18) | CMD_RSP_R1 | (blocks == 1 ? CMD_DTYPE_SINGLE : CMD_DTYPE_MULTI) | CMD_BLKLEN(512));
	if (!wait_int(INT_CMDRDY, INT_CMDTMO | INT_RSPCRCERR, "command")) {
		return false;
	}
	for (uint32_t left = blocks * 512 / 4; left;) {
		uint32_t fifo = rd(MSDC_FIFOCS) & 0xff, spin = 0, words;

		while (fifo < 4) {
			uint32_t status = rd(MSDC_INT);

			if (status & (INT_DATTMO | INT_DATCRCERR)) {
				wr(MSDC_INT, status);
				if (blocks > 1) {
					(void)stop();
				}
				return fail("data", status);
			}
			if (++spin > 20000000) {
				return fail("data stalled", rd(MSDC_FIFOCS));
			}
			fifo = rd(MSDC_FIFOCS) & 0xff;
		}
		words = fifo / 4 < left ? fifo / 4 : left;
		for (uint32_t i = 0; i < words; i++) {
			*dst++ = rd(MSDC_RXDATA);
		}
		left -= words;
	}
	if (!wait_int(INT_XFER_COMPL, INT_DATTMO | INT_DATCRCERR, "transfer end")) {
		return false;
	}
	return blocks == 1 || stop();
}

/* the same, tried again once after a failure (the controller cleared and the card told to stop) */
static bool
read_retrying(uint64_t lba, uint32_t blocks, uint32_t *dst)
{
	if (read_blocks(lba, blocks, dst)) {
		return true;
	}
	emmc_errors++;
	printf("emmc: reading %u blocks at %llu: %s (%#x); trying again\n", blocks, lba, emmc_failed, emmc_failed_status);
	pio_mode();
	(void)stop();
	return read_blocks(lba, blocks, dst);
}

/* ---- the F22 Pro span ---- */

#define F22_SUPER_LBA      1900544ull
#define F22_SUPER_BLOCKS   16777216ull
#define F22_META_FNV       0x9f761196672270d5ull
#define F22_SPAN_LBA       (F22_SUPER_LBA + 0x120000000ull / 512)
#define F22_SPAN_BLOCKS    (2684354560ull / 512)   /* 2.5 GiB (was 2476736512: locationd needed 10 MB more) */

static bool
f22_board(void)
{
	DTEntry chosen;
	const void *board;
	unsigned length;

	return SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	       SecureDTGetProperty(chosen, "darwin-board", &board, &length) == kSuccess &&
	       length == sizeof("f22pro") && memcmp(board, "f22pro", sizeof("f22pro")) == 0;
}

static uint64_t
fnv1a(uint64_t h, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		h = (h ^ p[i]) * 0x100000001b3ull;
	}
	return h;
}

/* FNV-1a 64 of blocks [lba, lba+blocks), read in EMMC_MAX_BLOCKS pieces into buf. */
static bool
hash_blocks(uint64_t lba, uint32_t blocks, uint32_t *buf, uint64_t *out)
{
	uint64_t h = 0xcbf29ce484222325ull;

	for (uint32_t at = 0; at < blocks;) {
		uint32_t n = blocks - at < EMMC_MAX_BLOCKS ? blocks - at : EMMC_MAX_BLOCKS;

		if (!read_retrying(lba + at, n, buf)) {
			return false;
		}
		h = fnv1a(h, (const uint8_t *)buf, n * 512);
		at += n;
	}
	*out = h;
	return true;
}

static uint32_t sector[128] __attribute__((aligned(16)));
static uint32_t entries[128 * 128 / 4] __attribute__((aligned(16)));

/* Stage bits: 1 GPT, 2 super entry matches, 4 metadata hash matches, 8 span readable,
 * 16 APFS container at the span's start. Values: super entry, both hashes, timing. */
struct f22_check { uint32_t stages; uint64_t super_first, super_blocks, meta_hash, span_hash, span_nx_blocks, ns; };

static void
f22_check_span(struct f22_check *c)
{
	const uint8_t *s = (const uint8_t *)sector;
	uint64_t entries_lba, t0 = mach_absolute_time();
	uint32_t count, size, *buf;

	bzero(c, sizeof(*c));
	if (!read_retrying(1, 1, sector) || memcmp(s, "EFI PART", 8) != 0) {
		return;
	}
	c->stages |= 1;
	memcpy(&entries_lba, s + 72, 8);
	memcpy(&count, s + 80, 4);
	memcpy(&size, s + 84, 4);
	if (count > 128 || size != 128 || !read_retrying(entries_lba, count * size / 512, entries)) {
		return;
	}
	for (uint32_t i = 0; i < count; i++) {
		const uint8_t *e = (const uint8_t *)entries + i * size;
		static const char name[] = "super";
		size_t k;
		uint64_t first, last;

		for (k = 0; name[k] && e[56 + 2 * k] == (uint8_t)name[k] && e[57 + 2 * k] == 0; k++) {
		}
		if (name[k] != 0 || e[56 + 2 * k] != 0 || e[57 + 2 * k] != 0) {
			continue;
		}
		memcpy(&first, e + 32, 8);
		memcpy(&last, e + 40, 8);
		c->super_first = first;
		c->super_blocks = last >= first ? last - first + 1 : 0;
		break;
	}
	if (c->super_first != F22_SUPER_LBA || c->super_blocks != F22_SUPER_BLOCKS) {
		return;
	}
	c->stages |= 2;
	buf = kalloc_data(EMMC_MAX_BLOCKS * 512, Z_WAITOK);
	if (buf == NULL) {
		return;
	}
	if (hash_blocks(F22_SUPER_LBA, 2048, buf, &c->meta_hash) && c->meta_hash == F22_META_FNV) {
		c->stages |= 4;
		if (hash_blocks(F22_SPAN_LBA, 2048, buf, &c->span_hash)) {
			c->stages |= 8;
			if (read_retrying(F22_SPAN_LBA, 1, sector) && sector[8] == 0x4253584eu) {
				uint32_t bs = sector[9];
				uint64_t n;

				memcpy(&n, s + 40, 8);
				if (bs >= 512 && bs <= 65536 && n && n * bs <= F22_SPAN_BLOCKS * 512) {
					c->stages |= 16;
					c->span_nx_blocks = n * bs / 512;
				}
			}
		}
	}
	kfree_data(buf, EMMC_MAX_BLOCKS * 512);
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &c->ns);
}

int redwood_f22_emmc_probe(uint32_t out[16]);
int
redwood_f22_emmc_probe(uint32_t out[16])
{
	struct f22_check c;
	uint32_t on = 0;

	if (!PE_parse_boot_argn("f22_emmc", &on, sizeof(on)) || on != 1 || !f22_board()) {
		return ENXIO;
	}
	lck_mtx_lock(&emmc_lock);
	if (!msdc) {
		msdc = ml_io_map(MSDC0_PHYS, 0x1000);
	}
	emmc_failed = NULL;
	f22_check_span(&c);
	lck_mtx_unlock(&emmc_lock);
	bzero(out, 16 * sizeof(*out));
	out[0] = 1;
	out[1] = c.stages;
	out[2] = (uint32_t)c.super_first;
	out[3] = (uint32_t)c.super_blocks;
	out[4] = (uint32_t)(c.meta_hash >> 32);
	out[5] = (uint32_t)c.meta_hash;
	out[6] = (uint32_t)(c.span_hash >> 32);
	out[7] = (uint32_t)c.span_hash;
	out[8] = (uint32_t)c.span_nx_blocks;
	out[9] = (uint32_t)(c.ns / 1000000);
	out[10] = (uint32_t)emmc_errors;
	out[11] = emmc_failed_status;
	out[12] = (uint32_t)emmc_reads;
	return 0;
}

/* Native read check of the whole span: FNV-1a 64 of [start_mib, start_mib + mibs) MiB of the span,
 * read through read_retrying() as the block device does. Needs f22_emmchash=1; at most 64 MiB a call.
 * out: 1, error flag, hash high, hash low, ms, retries so far, failure status. */
int redwood_f22_emmc_hash(uint32_t start_mib, uint32_t mibs, uint32_t out[8]);
int
redwood_f22_emmc_hash(uint32_t start_mib, uint32_t mibs, uint32_t out[8])
{
	uint32_t on = 0, *buf;
	uint64_t h = 0, ns, t0 = mach_absolute_time();
	bool ok;

	if (!PE_parse_boot_argn("f22_emmchash", &on, sizeof(on)) || on != 1 || !f22_board()) {
		return ENXIO;
	}
	if (mibs == 0 || mibs > 64 || (uint64_t)start_mib + mibs > F22_SPAN_BLOCKS / 2048) {
		return EINVAL;
	}
	buf = kalloc_data(EMMC_MAX_BLOCKS * 512, Z_WAITOK);
	if (buf == NULL) {
		return ENOMEM;
	}
	lck_mtx_lock(&emmc_lock);
	if (!msdc) {
		msdc = ml_io_map(MSDC0_PHYS, 0x1000);
	}
	emmc_failed = NULL;
	ok = hash_blocks(F22_SPAN_LBA + (uint64_t)start_mib * 2048, mibs * 2048, buf, &h);
	lck_mtx_unlock(&emmc_lock);
	kfree_data(buf, EMMC_MAX_BLOCKS * 512);
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	bzero(out, 8 * sizeof(*out));
	out[0] = 1;
	out[1] = ok ? 0 : 1;
	out[2] = (uint32_t)(h >> 32);
	out[3] = (uint32_t)h;
	out[4] = (uint32_t)(ns / 1000000);
	out[5] = (uint32_t)emmc_errors;
	out[6] = emmc_failed_status;
	return 0;
}

static bool
f22_region(void)
{
	struct f22_check c;

	f22_check_span(&c);
	printf("emmc: f22 span checks %#x, super %llu+%llu, metadata %#llx\n", c.stages, c.super_first, c.super_blocks,
	    c.meta_hash);
	if ((c.stages & 31) != 31) {
		printf("emmc: f22 span refused (GPT, LP metadata or APFS check failed)\n");
		return false;
	}
	emmc_lba = F22_SPAN_LBA;
	emmc_blocks = c.span_nx_blocks;
	printf("emmc: f22 span at block %llu, %llu MB APFS container\n", emmc_lba, (emmc_blocks * 512) >> 20);
	return true;
}

/* ---- the partition ---- */

static bool
find_partition(void)
{
	const uint8_t *s = (const uint8_t *)sector;
	uint64_t entries_lba, at;
	uint32_t count, size;

	if (f22_board()) {
		return f22_region();
	}
	if (!read_retrying(1, 1, sector) || memcmp(s, "EFI PART", 8) != 0) {
		printf("emmc: no GPT (%s)\n", emmc_failed ? emmc_failed : "no signature");
		return false;
	}
	memcpy(&entries_lba, s + 72, 8);
	memcpy(&count, s + 80, 4);
	memcpy(&size, s + 84, 4);
	if (count > 128 || size != 128 || !read_retrying(entries_lba, count * size / 512, entries)) {
		printf("emmc: the GPT's entries: %u of %u bytes\n", count, size);
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		const uint8_t *e = (const uint8_t *)entries + i * size;
		size_t k;
		uint64_t first, last;

		for (k = 0; EMMC_PART[k] && e[56 + 2 * k] == (uint8_t)EMMC_PART[k] && e[57 + 2 * k] == 0; k++) {
		}
		if (EMMC_PART[k] != 0 || e[56 + 2 * k] != 0 || e[57 + 2 * k] != 0) {
			continue;
		}
		memcpy(&first, e + 32, 8);
		memcpy(&last, e + 40, 8);
		if (first == 0 || last < first) {
			return false;
		}
		emmc_lba = first;
		emmc_blocks = last - first + 1;
		break;
	}
	if (emmc_lba == 0) {
		printf("emmc: no " EMMC_PART " partition\n");
		return false;
	}
	/* as long as its APFS containers, back to back, as the loader measured it for md0 */
	for (at = 0; at < emmc_blocks * 512;) {
		uint32_t bs;
		uint64_t n;

		if (!read_retrying(emmc_lba + at / 512, 1, sector) || sector[8] != 0x4253584eu) {   /* "NXSB" */
			break;
		}
		bs = sector[9];
		memcpy(&n, s + 40, 8);
		if (bs < 512 || bs > 65536 || n == 0 || n * bs > emmc_blocks * 512 - at) {
			break;
		}
		at += n * bs;
	}
	if (at == 0) {
		printf("emmc: no APFS container in " EMMC_PART " (tools/system-flash.sh writes it)\n");
		return false;
	}
	printf("emmc: " EMMC_PART " at block %llu, %llu MB of %llu MB in its APFS containers\n", emmc_lba, at >> 20,
	    (emmc_blocks * 512) >> 20);
	emmc_blocks = at / 512;
	return true;
}

/* ---- the devices ---- */

static int
emmc_open(__unused dev_t dev, int flags, __unused int devtype, __unused proc_t p)
{
	return (flags & FWRITE) ? EROFS : 0;
}

static int
emmc_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused proc_t p)
{
	return 0;
}

static void
emmc_strategy(buf_t bp)
{
	uint64_t block = (uint64_t)buf_blkno(bp);
	uint32_t count = buf_count(bp), done = 0;
	uint8_t *data = (uint8_t *)buf_dataptr(bp);
	int error = 0;

	if (!(buf_flags(bp) & B_READ)) {
		error = EROFS;                      /* this device never writes */
		goto out;
	}
	if (block >= emmc_blocks) {
		buf_setresid(bp, count);
		error = block == emmc_blocks ? 0 : EINVAL;
		goto out;
	}
	if (count > (emmc_blocks - block) * 512) {
		count = (uint32_t)((emmc_blocks - block) * 512);
	}
	lck_mtx_lock(&emmc_lock);
	while (done < count && error == 0) {
		uint32_t blocks = (count - done) / 512;

		if (blocks == 0 || ((uintptr_t)(data + done) & 3)) {
			/* a part block, or a buffer not 4-aligned: one block at a time through the sector buffer */
			uint32_t n = count - done < 512 ? count - done : 512;

			if (!read_retrying(emmc_lba + block + done / 512, 1, sector)) {
				error = EIO;
				break;
			}
			memcpy(data + done, sector, n);
			done += n;
			continue;
		}
		if (blocks > EMMC_MAX_BLOCKS) {
			blocks = EMMC_MAX_BLOCKS;
		}
		if (!read_retrying(emmc_lba + block + done / 512, blocks, (uint32_t *)(void *)(data + done))) {
			error = EIO;
			break;
		}
		emmc_reads++;
		emmc_read_blocks += blocks;
		done += blocks * 512;
	}
	lck_mtx_unlock(&emmc_lock);
	buf_setresid(bp, buf_count(bp) - done);
	if (error) {
		printf("emmc: block %llu, %u bytes: %s (%#x)\n", block, count, emmc_failed, emmc_failed_status);
	}
out:
	if (error) {
		buf_seterror(bp, error);
	}
	buf_biodone(bp);
}

static int
emmc_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag, __unused proc_t p)
{
	switch (cmd) {
	case DKIOCGETBLOCKSIZE:
		*(uint32_t *)data = 512;
		return 0;
	case DKIOCSETBLOCKSIZE:
		/* (spec_open sets 512 and back again, and takes a refusal for a broken device) */
		return *(uint32_t *)data == 512 ? 0 : EINVAL;
	case DKIOCGETBLOCKCOUNT:
		*(uint64_t *)data = emmc_blocks;
		return 0;
	case DKIOCISWRITABLE:
		*(uint32_t *)data = 0;
		return 0;
	case DKIOCGETMAXBLOCKCOUNTREAD:
		*(uint64_t *)data = EMMC_MAX_BLOCKS;
		return 0;
	default:
		return ENOTTY;
	}
}

static int
emmc_size(__unused dev_t dev)
{
	return 512;
}

static int
emmc_read(dev_t dev, struct uio *uio, __unused int ioflag)
{
	return physio(emmc_strategy, NULL, dev, B_READ, (u_int (*)(buf_t))emmc_size, uio, 512);
}

static const struct bdevsw emmc_bdevsw = {
	.d_open     = emmc_open,
	.d_close    = emmc_close,
	.d_strategy = emmc_strategy,
	.d_ioctl    = emmc_ioctl,
	.d_dump     = eno_dump,
	.d_psize    = emmc_size,
	.d_type     = D_DISK,
};

static const struct cdevsw emmc_cdevsw = {
	.d_open       = emmc_open,
	.d_close      = emmc_close,
	.d_read       = emmc_read,
	.d_write      = eno_rdwrt,
	.d_ioctl      = emmc_ioctl,
	.d_stop       = eno_stop,
	.d_reset      = eno_reset,
	.d_ttys       = NULL,
	.d_select     = eno_select,
	.d_mmap       = eno_mmap,
	.d_strategy   = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type       = D_DISK,
};

int
redwood_emmc_root(dev_t *root)
{
	uint64_t t0 = mach_absolute_time(), ns;
	uint32_t *probe;

	if (emmc_bmajor >= 0) {
		*root = makedev(emmc_bmajor, 0);
		return 0;
	}
	msdc = ml_io_map(MSDC0_PHYS, 0x1000);
	if (!find_partition()) {
		return ENXIO;
	}
	/* how fast: the first 4 MB, which the root's mount reads anyway */
	probe = kalloc_data(EMMC_MAX_BLOCKS * 512, Z_WAITOK);
	if (probe != NULL) {
		for (uint32_t at = 0; at < 4 * 2048 && at + EMMC_MAX_BLOCKS <= emmc_blocks; at += EMMC_MAX_BLOCKS) {
			if (!read_retrying(emmc_lba + at, EMMC_MAX_BLOCKS, probe)) {
				break;
			}
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		printf("emmc: 4 MB in %llu ms\n", ns / 1000000);
		kfree_data(probe, EMMC_MAX_BLOCKS * 512);
	}
	emmc_bmajor = bdevsw_add(-1, &emmc_bdevsw);
	if (emmc_bmajor < 0 || (emmc_cmajor = cdevsw_add_with_bdev(-1, &emmc_cdevsw, emmc_bmajor)) < 0) {
		printf("emmc: no room among the devices (%d, %d)\n", emmc_bmajor, emmc_cmajor);
		return ENXIO;
	}
	*root = makedev(emmc_bmajor, 0);
	return 0;
}

void
redwood_emmc_devfs(void)
{
	if (emmc_bmajor < 0 || emmc_cmajor < 0) {
		return;
	}
	if (devfs_make_node(makedev(emmc_bmajor, 0), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "emmc0") == NULL ||
	    devfs_make_node(makedev(emmc_cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "remmc0") == NULL) {
		printf("emmc: no /dev nodes\n");
	}
}

/* sysctl kern.redwood.emmc: how much it has read, and its errors */
static int
emmc_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char line[160];

	snprintf(line, sizeof(line), "emmc: %llu reads, %llu MB, %llu errors%s%s", emmc_reads, emmc_read_blocks >> 11,
	    emmc_errors, emmc_failed ? "; last: " : "", emmc_failed ? emmc_failed : "");
	return SYSCTL_OUT(req, line, strlen(line) + 1);
}

SYSCTL_DECL(_kern_redwood);
SYSCTL_PROC(_kern_redwood, OID_AUTO, emmc, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, emmc_sysctl, "A",
    "the eMMC's reads so far");
