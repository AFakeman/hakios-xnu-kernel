/* SPDX-License-Identifier: APSL-2.0
 * F22 Pro speaker: the sound iOS plays (/dev/redwood-audio, redwood_audio.c), out of the phone's loudspeaker.
 *
 * The path, as Android plays music (seen on the phone: tinyalsa's Playback_1 with "I2S3_CH1 DL1_CH1" and
 * "I2S3_CH2 DL1_CH2" on, the kernel's Audio_Debug_Setting dump, the amplifier's sysfs registers):
 *   DL1, a memory interface of the MT6768's audio front end (AFE, 0x11220000), reads 16-bit stereo frames at 48 kHz
 *   from a ring in the audio SRAM (0x11221000, 16 KiB); the interconnect sends its two channels to I2S3 (AFE_CONN0
 *   bit 5, AFE_CONN1 bit 6), which sends them as 32-bit I2S at 48 kHz (AFE_I2S_CON3 0xa0b) out of GPIO36 (BCK), 37
 *   (LRCK) and 38 (DO), function 2; there an Awinic AW88395 smart amplifier (chip ID 0x2049) drives the speaker. The
 *   amplifier is set up over I2C7 (GPIO175 SCL, GPIO176 SDA, address 0x34; done by hand here, as the camera's and
 *   the touch panel's buses are); GPIO152 is its reset, low to reset (LK leaves the pin in function 5, low, so
 *   the chip stays in reset until the pin is made a GPIO and driven high).
 * Register facts:
 *   MediaTek's MT6768 vendor kernel (sound/soc/mediatek/mt6768: mt6768-reg.h, mt6768-afe-clk.c): AUDIO_TOP_CON0
 *     0x000, AUDIO_TOP_CON3 0x00c, AFE_DAC_CON0 0x010 (bit 0 AFE on, bit 1 DL1 on), AFE_DAC_CON1 0x014 (DL1 rate,
 *     bits 0..3, 10 = 48 kHz), AFE_CONN0/1 0x020/0x024, AFE_DL1_BASE/CUR/END 0x040/0x044/0x048, AFE_I2S_CON3 0x04c,
 *     AFE_MEMIF_MSB 0x0cc, AFE_MEMIF_PBUF_SIZE 0x3d8, AFE_MEMIF_HDALIGN 0x3fc. The AFE's clocks: infracfg_ao
 *     (0x10001000) gates ifr_audio (CG3: clear 0x8c, status 0x94, bit 25) and ifr_audio26m (CG4: clear 0xa8,
 *     status 0xac, bit 4); topckgen (0x10000000) audio_sel CLK_CFG_3 0x70 bits 24..25 (clk26m) and aud_intbus_sel
 *     CLK_CFG_4 0x80 bits 0..1 (1, syspll1_d4), each with SET +4 and CLR +8 (clk-mt6768.c). The values below are
 *     what Android's registers held while it played.
 *   Mainline Linux's AW88395 driver (sound/soc/codecs/aw88395): ID 0x00, SYSST 0x01 (bit 0 PLL locked, 4 clocks
 *     stable, 8 switching, 9 boost finished), SYSINT 0x02, SYSCTRL 0x04 (bit 0 power down, 1 amplifier power down,
 *     2 DSP bypass, 8 mute), SYSCTRL2 0x05 (bits 6..15 the volume: 6 dB steps above bit 6, eighths of a dB below),
 *     I2SCFG1 0x07 (bit 0 the feedback's TX); start: power-down off, 2 ms, PLL locked; amplifier power-down off,
 *     1 ms, SYSST as above; unmute.
 * The amplifier's registers are Android's own: the "Music" profile of the phone's /vendor/firmware/aw883xx_acf.bin,
 * made into redwood_f22audio_amp.h by tools/audiotable_f22pro.py and never kept in git (as the camera's tables).
 * Without it f22_audio=1 still reads the chip; 2 and 3 say so and do nothing.
 *
 * What is not done yet, compared with Android: the amplifier's DSP (Awinic's speaker protection and tuning, the
 * acf's DSP firmware and configuration) is bypassed, so the speaker plays the samples as they come, at a level
 * kept under Android's (f22_audio_below); the microphone, the earpiece and headphones (the MT6358's codec).
 *
 * f22_audio=1   read only: the clocks, the AFE, the pins; the amplifier's ID and state over I2C. "f22audio:" lines.
 * f22_audio=2   ... then the AFE and the amplifier up, 2 s of a 1 kHz tone at -24 dBFS, everything down again.
 * f22_audio=3   the speaker as the sink of /dev/redwood-audio: up at the first write, down 2 s after the last.
 * f22_audio_below=N   the amplifier's volume N eighths of a dB under the profile's (default 48: 6 dB); iOS's volume
 *               comes on top (REDWOOD_AUDIO_SET_VOLUME).
 * kern.redwood.f22.audio: 16 words of state (level, chip ID, SYSST, SYSCTRL, frames played, underruns, ...).
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/redwood_audio.h>
#include <sys/sysctl.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern bool redwood_f22_board(void);
void redwood_f22_audio_init(void);
void redwood_f22_audio_quiesce(void);

struct amp_reg { uint8_t at; uint16_t v; };
#if __has_include("redwood_f22audio_amp.h")
#include "redwood_f22audio_amp.h"       /* static const struct amp_reg amp_music[] */
#define AMP_TABLE 1
#else
#define AMP_TABLE 0
static const struct amp_reg amp_music[1];
#endif
#define N(a) (sizeof(a) / sizeof((a)[0]))

#define AFE_PA      0x11220000ul
#define SRAM_PA     0x11221000ul
#define RING_BYTES  0x4000u                     /* DL1's ring, as Android had it */
#define RING_FRAMES (RING_BYTES / REDWOOD_AUDIO_FRAME)
#define AHEAD       (48000u * 30 / 1000)        /* frames kept written ahead of the hardware: 30 ms */
#define FIFO_FRAMES 16384u                      /* between the writer and the feeder: 341 ms */
#define TICK_US     4000u

#define PIN_BCK  36u
#define PIN_LRCK 37u
#define PIN_DO   38u
#define PIN_RST  152u
#define PIN_SCL  175u
#define PIN_SDA  176u
#define AMP_ADDR 0x34u

static vm_offset_t afe, sram, gpio, topck, infra;
static uint32_t level;
static uint32_t base_below = 48;
static uint32_t state[16];              /* kern.redwood.f22.audio */
enum { S_LEVEL, S_CHIP, S_SYSST, S_SYSCTRL, S_PLAYED, S_UNDERRUNS, S_STARTS, S_FAULTS, S_CUR, S_VOLREG, S_I2CERR };

static inline uint32_t rd(vm_offset_t b, uint32_t at) { return *(volatile uint32_t *)(b + at); }
static inline void wr(vm_offset_t b, uint32_t at, uint32_t v) {
    *(volatile uint32_t *)(b + at) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
static void sleep_us(uint32_t us) {
    if (us < 1000) { delay(us); return; }
    assert_wait_timeout((event_t)&sleep_us, THREAD_UNINT, us, NSEC_PER_USEC);
    thread_block(THREAD_CONTINUE_NULL);
}

/* --- GPIO (as redwood_imx219.c: DIR 0x000, DOUT 0x100, DIN 0x200, MODE 0x300; SET +4, CLR +8) --- */
static inline uint32_t bank(unsigned pin) { return (pin / 32) * 0x10; }
static inline uint32_t bit(unsigned pin) { return 1u << (pin % 32); }
static unsigned pin_mode(unsigned pin) { return (rd(gpio, 0x300 + (pin / 8) * 0x10) >> ((pin % 8) * 4)) & 15u; }
static void pin_set_mode(unsigned pin, unsigned mode) {
    uint32_t at = 0x300 + (pin / 8) * 0x10, shift = (pin % 8) * 4;
    wr(gpio, at + 8, 15u << shift);
    wr(gpio, at + 4, (mode & 15u) << shift);
}
static void pin_out(unsigned pin, int high) {
    wr(gpio, 0x100 + bank(pin) + (high ? 4 : 8), bit(pin));
    wr(gpio, bank(pin) + 4, bit(pin));
}
static uint32_t pin_state(unsigned pin) {
    return pin_mode(pin) << 4 | ((rd(gpio, bank(pin)) & bit(pin)) ? 4u : 0) |
        ((rd(gpio, 0x100 + bank(pin)) & bit(pin)) ? 2u : 0) | ((rd(gpio, 0x200 + bank(pin)) & bit(pin)) ? 1u : 0);
}

/* --- I2C7 by hand: a line is released (input, pulled up) or driven low; about 100 kHz --- */
static void line(unsigned pin, int release) {
    if (release) wr(gpio, bank(pin) + 8, bit(pin));
    else { wr(gpio, 0x100 + bank(pin) + 8, bit(pin)); wr(gpio, bank(pin) + 4, bit(pin)); }
    delay(4);
}
static int lvl(unsigned pin) { return (rd(gpio, 0x200 + bank(pin)) & bit(pin)) != 0; }
static int clock_up(void) {
    line(PIN_SCL, 1);
    for (unsigned i = 0; i < 200; i++) { if (lvl(PIN_SCL)) return 1; delay(4); }
    return 0;
}
static int start_bus(void) { line(PIN_SDA, 1); if (!clock_up()) return 0; line(PIN_SDA, 0); line(PIN_SCL, 0); return 1; }
static void stop_bus(void) { line(PIN_SDA, 0); (void)clock_up(); line(PIN_SDA, 1); }
static int send_byte(uint8_t v) {
    for (unsigned i = 0; i < 8; i++) { line(PIN_SDA, (v & 0x80) != 0); if (!clock_up()) return 0; line(PIN_SCL, 0); v <<= 1; }
    line(PIN_SDA, 1);
    if (!clock_up()) return 0;
    int ack = !lvl(PIN_SDA);
    line(PIN_SCL, 0);
    return ack;
}
static int read_byte(uint8_t *v, int ack) {
    *v = 0;
    line(PIN_SDA, 1);
    for (unsigned i = 0; i < 8; i++) {
        if (!clock_up()) return 0;
        *v = (uint8_t)((*v << 1) | lvl(PIN_SDA));
        line(PIN_SCL, 0);
    }
    line(PIN_SDA, !ack);
    if (!clock_up()) return 0;
    line(PIN_SCL, 0);
    line(PIN_SDA, 1);
    return 1;
}
static unsigned scl_mode, sda_mode;
static bool bus_held;
static void bus_take(void) {
    if (bus_held) return;
    scl_mode = pin_mode(PIN_SCL); sda_mode = pin_mode(PIN_SDA);
    line(PIN_SCL, 1); line(PIN_SDA, 1);
    pin_set_mode(PIN_SCL, 0); pin_set_mode(PIN_SDA, 0);
    delay(10);
    bus_held = true;
}
static void bus_give(void) {
    if (!bus_held) return;
    line(PIN_SCL, 1); line(PIN_SDA, 1);
    pin_set_mode(PIN_SCL, scl_mode); pin_set_mode(PIN_SDA, sda_mode);
    bus_held = false;
}
/* 8-bit register address, 16-bit values, most significant byte first */
static bool amp_read(uint8_t reg, uint16_t *v) {
    uint8_t hi = 0, lo = 0;
    int ok = start_bus() && send_byte(AMP_ADDR << 1) && send_byte(reg) && start_bus() &&
        send_byte((AMP_ADDR << 1) | 1) && read_byte(&hi, 1) && read_byte(&lo, 0);
    stop_bus();
    if (!ok) { state[S_I2CERR]++; return false; }
    *v = (uint16_t)(hi << 8 | lo);
    return true;
}
static bool amp_write(uint8_t reg, uint16_t v) {
    int ok = start_bus() && send_byte(AMP_ADDR << 1) && send_byte(reg) && send_byte(v >> 8) && send_byte(v & 0xff);
    stop_bus();
    if (!ok) state[S_I2CERR]++;
    return ok;
}
static bool amp_bits(uint8_t reg, uint16_t mask, uint16_t v) {
    uint16_t old;
    return amp_read(reg, &old) && amp_write(reg, (uint16_t)((old & ~mask) | (v & mask)));
}

#define SYSST       0x01
#define SYSINT      0x02
#define SYSCTRL     0x04
#define SYSCTRL2    0x05
#define I2SCFG1     0x07
#define PWDN        (1u << 0)
#define AMPPD       (1u << 1)
#define DSPBY       (1u << 2)
#define HMUTE       (1u << 8)
#define ST_PLL      0x0011u                     /* PLL locked, clocks stable */
#define ST_RUN      0x0311u                     /* ... switching, boost finished */
#define ST_FAULT    0x480au                     /* under-voltage, boost over-current, over-current, over-temperature */

static void amp_log(const char *when) {
    static const uint8_t regs[] = {0x00, 0x01, 0x02, 0x04, 0x05, 0x06, 0x07, 0x21, 0x22};
    printf("f22audio: amp %s:", when);
    for (unsigned i = 0; i < N(regs); i++) {
        uint16_t v = 0;
        if (amp_read(regs[i], &v)) printf(" %02x=%04x", regs[i], v);
        else printf(" %02x=NAK", regs[i]);
    }
    printf("\n");
}

/* The volume field of SYSCTRL2: 6 dB steps from bit 6 up, eighths of a dB under 48 in the low six bits. */
static uint16_t vol_field(uint32_t below) {
    if (below > 90 * 8) below = 90 * 8;
    return (uint16_t)(((below / 48) << 6) + below % 48);
}

static bool amp_set_volume(uint32_t below) {
    uint16_t v = vol_field(below);
    state[S_VOLREG] = v;
    return amp_bits(SYSCTRL2, 0xffc0, (uint16_t)(v << 6));
}

/* Reset, the profile's registers with everything powered down, muted and the DSP bypassed. */
static bool amp_prepare(void) {
    uint16_t id = 0, v = 0;
    pin_set_mode(PIN_RST, 0);                   /* LK leaves it in function 5, low: the chip held in reset */
    pin_out(PIN_RST, 0);
    sleep_us(2000);
    pin_out(PIN_RST, 1);
    sleep_us(3000);
    if (!amp_read(0x00, &id) || id != 0x2049) {
        printf("f22audio: amp: chip ID %#x, not an AW88395 (0x2049)\n", id);
        return false;
    }
    state[S_CHIP] = id;
    for (unsigned i = 0; i < N(amp_music); i++) {
        uint16_t want = amp_music[i].v;
        if (amp_music[i].at == SYSCTRL) want = (uint16_t)(want | PWDN | AMPPD | DSPBY | HMUTE);
        if (amp_music[i].at == I2SCFG1) want = (uint16_t)(want & ~1u);       /* the feedback's TX off */
        if (!amp_write(amp_music[i].at, want) || !amp_read(amp_music[i].at, &v)) {
            printf("f22audio: amp: register %#x: no answer\n", amp_music[i].at);
            return false;
        }
        if (v != want && amp_music[i].at != 0x03)
            printf("f22audio: amp: register %#x reads %#x, written %#x\n", amp_music[i].at, v, want);
    }
    return amp_set_volume(base_below + 90 * 8);  /* the lowest until it plays */
}

/* Only while I2S3's clocks run. */
static bool amp_start(uint32_t below) {
    uint16_t st = 0;
    unsigned i;
    amp_bits(SYSCTRL, PWDN, 0);
    sleep_us(2000);
    for (i = 0; i < 10 && amp_read(SYSST, &st) && (st & ST_PLL) != ST_PLL; i++) sleep_us(2000);
    if ((st & ST_PLL) != ST_PLL) { printf("f22audio: amp: no PLL lock, SYSST %#x\n", st); goto fail; }
    amp_bits(SYSCTRL, AMPPD, 0);
    sleep_us(1000);
    for (i = 0; i < 10 && amp_read(SYSST, &st) && (st & ST_RUN) != ST_RUN; i++) sleep_us(2000);
    if ((st & ST_RUN) != ST_RUN || (st & ST_FAULT)) { printf("f22audio: amp: SYSST %#x after start\n", st); goto fail; }
    amp_read(SYSINT, &st);                      /* read away */
    amp_set_volume(below);
    amp_bits(SYSCTRL, HMUTE, 0);
    amp_read(SYSST, &st);
    state[S_SYSST] = st;
    amp_read(SYSCTRL, &st);
    state[S_SYSCTRL] = st;
    return true;
fail:
    amp_bits(SYSCTRL, AMPPD | PWDN, AMPPD | PWDN);
    state[S_FAULTS]++;
    return false;
}

static void amp_stop(void) {
    amp_bits(SYSCTRL, HMUTE, HMUTE);
    sleep_us(4000);
    amp_bits(SYSCTRL, AMPPD, AMPPD);
    amp_bits(SYSCTRL, PWDN, PWDN);
}

/* --- the AFE --- */
static void afe_log(const char *when) {
    printf("f22audio: %s: infra cg3 %#x cg4 %#x; topck cfg3 %#x cfg4 %#x; afe top0 %#x top3 %#x dac0 %#x dac1 %#x "
        "conn0 %#x conn1 %#x i2s3 %#x dl1 %#x..%#x cur %#x msb %#x\n", when, rd(infra, 0x94), rd(infra, 0xac),
        rd(topck, 0x70), rd(topck, 0x80), rd(afe, 0x000), rd(afe, 0x00c), rd(afe, 0x010), rd(afe, 0x014),
        rd(afe, 0x020), rd(afe, 0x024), rd(afe, 0x04c), rd(afe, 0x040), rd(afe, 0x048), rd(afe, 0x044),
        rd(afe, 0x0cc));
    printf("f22audio: %s: pins (mode<<4 | dir 4 | out 2 | in 1): bck %#x lrck %#x do %#x rst %#x scl %#x sda %#x\n",
        when, pin_state(PIN_BCK), pin_state(PIN_LRCK), pin_state(PIN_DO), pin_state(PIN_RST), pin_state(PIN_SCL),
        pin_state(PIN_SDA));
}

static void afe_clocks_on(void) {
    wr(infra, 0x8c, 1u << 25);                  /* ifr_audio */
    wr(infra, 0xa8, 1u << 4);                   /* ifr_audio26m */
    wr(topck, 0x78, 3u << 24);                  /* audio_sel = clk26m */
    wr(topck, 0x88, 3u << 0);                   /* aud_intbus_sel = syspll1_d4 */
    wr(topck, 0x84, 1u << 0);
    wr(topck, 0x004, 0xffffffffu);              /* CLK_CFG_UPDATE */
    delay(10);
}

/* What Android's AFE held while DL1 played into I2S3, in an order that leaves the switches for last. */
static const struct { uint16_t at; uint32_t v; } afe_setup[] = {
    {0x000, 0xa0fd4038},        /* AUDIO_TOP_CON0: the AFE's own power-downs */
    {0x00c, 0x60000004},        /* AUDIO_TOP_CON3 */
    {0x06c, 0xffffffff},        /* AFE_CONN_24BIT */
    {0x994, 0xffffffff},        /* AFE_CONN_24BIT_1 */
    {0x0cc, 0x01ff0000},        /* AFE_MEMIF_MSB */
    {0x3d0, 0x33333333},        /* AFE_MEMIF_MINLEN */
    {0x3d4, 0x11111115},        /* AFE_MEMIF_MAXLEN */
    {0x3d8, 0x0000bfff},        /* AFE_MEMIF_PBUF_SIZE */
    {0x3fc, 0x7fff0000},        /* AFE_MEMIF_HDALIGN */
    {0x4f0, 0x02400024},        /* AFE_SRAM_DELSEL_CON0 */
    {0x4f8, 0x00009024},        /* AFE_SRAM_DELSEL_CON2 */
    {0x4fc, 0x002a4024},        /* AFE_SRAM_DELSEL_CON3 */
    {0x840, 0xffff0037},        /* AFE_CBIP_CFG0 */
    {0x040, SRAM_PA},           /* AFE_DL1_BASE */
    {0x048, SRAM_PA + RING_BYTES - 1},      /* AFE_DL1_END */
    {0x014, 0x0000000a},        /* AFE_DAC_CON1: DL1 at 48 kHz, stereo */
    {0x020, 0x00000020},        /* AFE_CONN0: I2S3's left from DL1's left */
    {0x024, 0x00000040},        /* AFE_CONN1: I2S3's right from DL1's right */
};

static bool afe_running;
static void afe_start(void) {
    afe_clocks_on();
    for (unsigned i = 0; i < N(afe_setup); i++) wr(afe, afe_setup[i].at, afe_setup[i].v);
    for (uint32_t o = 0; o < RING_BYTES; o += 4) wr(sram, o, 0);
    pin_set_mode(PIN_BCK, 2);
    pin_set_mode(PIN_LRCK, 2);
    pin_set_mode(PIN_DO, 2);
    wr(afe, 0x04c, 0xa0b);                      /* AFE_I2S_CON3: on, 32-bit I2S, 48 kHz */
    wr(afe, 0x010, rd(afe, 0x010) | 3u);        /* AFE_DAC_CON0: AFE on, DL1 on */
    afe_running = true;
}
static void afe_stop(void) {
    wr(afe, 0x010, rd(afe, 0x010) & ~2u);       /* DL1 off */
    wr(afe, 0x04c, rd(afe, 0x04c) & ~1u);       /* I2S3 off */
    wr(afe, 0x010, rd(afe, 0x010) & ~1u);
    pin_set_mode(PIN_BCK, 0);
    pin_set_mode(PIN_LRCK, 0);
    pin_set_mode(PIN_DO, 0);
    afe_running = false;
}
static uint32_t hw_frame(void) {
    uint32_t cur = rd(afe, 0x044);
    if (cur < SRAM_PA || cur >= SRAM_PA + RING_BYTES) return 0;
    return (cur - (uint32_t)SRAM_PA) / REDWOOD_AUDIO_FRAME;
}

/* --- the writer's FIFO and the feeder --- */
static LCK_GRP_DECLARE(f22audio_grp, "f22audio");
static LCK_MTX_DECLARE(fifo_lock, &f22audio_grp);
static uint32_t *fifo;                          /* frames, 2 x 16 bits each */
static uint32_t fifo_head, fifo_tail;           /* in frames; head - tail is what waits */
static uint64_t last_write;                     /* mach_absolute_time() */
static bool feeder_wanted;
static volatile bool quiesced;

static uint32_t sink(const int16_t *frames, uint32_t count) {
    uint32_t taken = 0;
    lck_mtx_lock(&fifo_lock);
    while (taken < count && fifo_head - fifo_tail < FIFO_FRAMES) {
        uint32_t f;
        memcpy(&f, frames + 2 * taken, 4);
        fifo[fifo_head++ % FIFO_FRAMES] = f;
        taken++;
    }
    last_write = mach_absolute_time();
    if (!feeder_wanted) { feeder_wanted = true; thread_wakeup((event_t)&feeder_wanted); }
    lck_mtx_unlock(&fifo_lock);
    return taken;
}

static uint32_t current_below(void) {
    uint32_t below = 0, gen = 0;
    bool muted = false;
    if (redwood_audio_volume(&below, &muted, &gen) && muted) return 90 * 8;
    return base_below + below;
}

/* One stretch of playing: up, fed until 2 s without a write, down. */
static void play_stretch(void) {
    uint32_t wpos, played = 0, gen0 = 0, gen = 0, below = 0;
    bool muted = false;
    bus_take();
    if (!amp_prepare()) { bus_give(); return; }
    afe_start();
    wpos = (hw_frame() + AHEAD) % RING_FRAMES;
    sleep_us(10000);
    if (!amp_start(current_below())) { amp_stop(); bus_give(); afe_stop(); return; }
    redwood_audio_volume(&below, &muted, &gen0);
    state[S_STARTS]++;
    printf("f22audio: playing (amp SYSST %#x, volume %#x)\n", state[S_SYSST], state[S_VOLREG]);
    for (;;) {
        uint64_t idle = 0;
        uint32_t hw = hw_frame(), ahead = (wpos + RING_FRAMES - hw) % RING_FRAMES, want;
        if (quiesced) break;
        state[S_CUR] = hw;
        if (ahead > AHEAD + 1024) {             /* the hardware passed us: start again behind it */
            state[S_UNDERRUNS]++;
            wpos = (hw + AHEAD) % RING_FRAMES;
            ahead = AHEAD;
        }
        want = AHEAD > ahead ? AHEAD - ahead : 0;
        lck_mtx_lock(&fifo_lock);
        for (uint32_t i = 0; i < want; i++) {
            uint32_t f = 0;
            if (fifo_head != fifo_tail) { f = fifo[fifo_tail++ % FIFO_FRAMES]; played++; }
            wr(sram, wpos * REDWOOD_AUDIO_FRAME, f);
            wpos = (wpos + 1) % RING_FRAMES;
        }
        if (fifo_head == fifo_tail) absolutetime_to_nanoseconds(mach_absolute_time() - last_write, &idle);
        lck_mtx_unlock(&fifo_lock);
        if (idle > 2 * NSEC_PER_SEC) break;
        if (redwood_audio_volume(&below, &muted, &gen) && gen != gen0) { gen0 = gen; amp_set_volume(current_below()); }
        sleep_us(TICK_US);
    }
    state[S_PLAYED] += played;
    amp_stop();
    { uint16_t st = 0; if (amp_read(SYSST, &st)) state[S_SYSST] = st; }
    bus_give();
    afe_stop();
    printf("f22audio: stopped: %u frames played, %u underruns\n", played, state[S_UNDERRUNS]);
}

static void feeder_thread(__unused void *p, __unused wait_result_t w) {
    for (;;) {
        lck_mtx_lock(&fifo_lock);
        while (!feeder_wanted) {
            lck_mtx_sleep(&fifo_lock, LCK_SLEEP_DEFAULT, (event_t)&feeder_wanted, THREAD_UNINT);
        }
        lck_mtx_unlock(&fifo_lock);
        if (!quiesced) play_stretch();
        lck_mtx_lock(&fifo_lock);
        feeder_wanted = fifo_head != fifo_tail;
        lck_mtx_unlock(&fifo_lock);
    }
}

/* f22_audio=2: two seconds of 1 kHz, a 48-sample cycle, at -24 dBFS, straight into the ring. */
static const int16_t sine48[48] = {
    0, 214, 424, 627, 819, 996, 1156, 1295, 1411, 1501, 1564, 1599, 1638, 1599, 1564, 1501, 1411, 1295, 1156, 996, 819,
    627, 424, 214, 0, -214, -424, -627, -819, -996, -1156, -1295, -1411, -1501, -1564, -1599, -1638, -1599, -1564,
    -1501, -1411, -1295, -1156, -996, -819, -627, -424, -214,
};
static void tone_test(void) {
    uint32_t wpos, phase = 0, first, moved = 0, last;
    bus_take();
    amp_log("before");
    if (!amp_prepare()) { bus_give(); return; }
    amp_log("prepared");
    afe_start();
    afe_log("afe started");
    first = last = hw_frame();
    wpos = (first + AHEAD) % RING_FRAMES;
    sleep_us(10000);
    if (!amp_start(base_below)) { amp_log("start failed"); amp_stop(); bus_give(); afe_stop(); return; }
    amp_log("playing");
    for (unsigned t = 0; t < 2000000 / TICK_US; t++) {
        uint32_t hw = hw_frame(), ahead = (wpos + RING_FRAMES - hw) % RING_FRAMES;
        moved += (hw + RING_FRAMES - last) % RING_FRAMES;
        last = hw;
        if (ahead > AHEAD + 1024) { state[S_UNDERRUNS]++; wpos = (hw + AHEAD) % RING_FRAMES; ahead = AHEAD; }
        for (uint32_t i = ahead; i < AHEAD; i++) {
            uint16_t s = (uint16_t)sine48[phase];
            wr(sram, wpos * REDWOOD_AUDIO_FRAME, (uint32_t)s << 16 | s);
            phase = (phase + 1) % 48;
            wpos = (wpos + 1) % RING_FRAMES;
        }
        if (t == 250) amp_log("1 s in");
        sleep_us(TICK_US);
    }
    afe_log("after 2 s");
    printf("f22audio: tone: DL1 moved %u frames in 2 s (want ~96000), %u underruns\n", moved, state[S_UNDERRUNS]);
    state[S_PLAYED] = moved;
    amp_stop();
    amp_log("stopped");
    bus_give();
    afe_stop();
}

static void test_thread(__unused void *p, __unused wait_result_t w) {
    sleep_us(1000000);
    tone_test();
}

void redwood_f22_audio_quiesce(void) {
    quiesced = true;
    if (!afe) return;
    if (bus_held) {
        amp_write(SYSCTRL, (uint16_t)(PWDN | AMPPD | DSPBY | HMUTE));
        bus_give();
    }
    if (afe_running) afe_stop();
}

static int f22_audio_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    return SYSCTL_OUT(req, state, sizeof(state));
}
SYSCTL_DECL(_kern_redwood_f22);
SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, audio, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, f22_audio_sysctl,
    "S", "F22 Pro speaker state, f22_audio=N");

void redwood_f22_audio_init(void) {
    thread_t thread;
    if (!PE_parse_boot_argn("f22_audio", &level, sizeof(level)) || level < 1 || level > 3 || !redwood_f22_board()) return;
    PE_parse_boot_argn("f22_audio_below", &base_below, sizeof(base_below));
    state[S_LEVEL] = level;
    afe = ml_io_map(AFE_PA, 0x1000);
    sram = ml_io_map(SRAM_PA, RING_BYTES);
    gpio = ml_io_map(0x10005000, 0x1000);
    topck = ml_io_map(0x10000000, 0x1000);
    infra = ml_io_map(0x10001000, 0x1000);
    printf("f22audio: level %u, amp table %s (%u registers), %u/8 dB under the profile\n", level,
        AMP_TABLE ? "built in" : "MISSING", AMP_TABLE ? (unsigned)N(amp_music) : 0, base_below);
    afe_log("at boot");
    if (level == 1) {
        bus_take();
        amp_log("at boot");
        bus_give();
        return;
    }
    if (!AMP_TABLE) {
        printf("f22audio: no redwood_f22audio_amp.h (tools/audiotable_f22pro.py): nothing played\n");
        return;
    }
    if (level == 2) {
        if (kernel_thread_start(test_thread, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
        return;
    }
    fifo = kalloc_data(FIFO_FRAMES * sizeof(uint32_t), Z_WAITOK | Z_ZERO);
    if (fifo == NULL || kernel_thread_start(feeder_thread, NULL, &thread) != KERN_SUCCESS) {
        printf("f22audio: cannot start the feeder\n");
        return;
    }
    thread_deallocate(thread);
    redwood_audio_set_sink("the F22 Pro's speaker", sink);
}
