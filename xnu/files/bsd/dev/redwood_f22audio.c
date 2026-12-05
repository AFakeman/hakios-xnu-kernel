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
 * The amplifier's DSP (Awinic's speaker protection and tuning) runs the acf's firmware and configuration, as
 * mainline's aw88395_dev_fw_update and aw88395_dev_start load and start them: the configuration's voltage
 * calibration made from the chip's eFuses, the speaker's resistance from the phone's aw_cali.bin, a crc32c over
 * them; the DSP checks the CRC once and runs (its watchdog counts). Not done, compared with Android: the monitor that
 * lowers VMAX as the battery runs down, and the feedback the amplifier sends back (I2S0's input) is not read.
 * Still to do: the microphone (the MT6358's codec).
 *
 * f22_audio=1   read only: the clocks, the AFE, the pins; the amplifier's ID and state over I2C. "f22audio:" lines.
 * f22_audio=2   ... then the AFE and the amplifier up, 2 s of a 1 kHz tone at -24 dBFS, everything down again; twice.
 * f22_audio=3   the speaker as the sink of /dev/redwood-audio: up at the first write, down 2 s after the last.
 * f22_audio_dsp=0     the DSP bypassed, as before it was loaded: the samples as they come.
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
#include "redwood_f22audio_amp.h"       /* amp_music[], amp_dsp_fw[], amp_dsp_cfg[], AMP_CALI_RE */
#define AMP_TABLE 1
#else
#define AMP_TABLE 0
static const struct amp_reg amp_music[1];
#endif
#ifdef AMP_CALI_RE
#define AMP_DSP 1
#else
#define AMP_DSP 0                       /* no table, or one from before the DSP was taken */
static const uint16_t amp_dsp_fw[1], amp_dsp_cfg[1];
#define AMP_CALI_RE 0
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
#define HAGCCFG7    0x0f                        /* bit 15: the DSP checks its configuration's CRC */
#define I2SCFG3     0x12                        /* bit 0: the voltage sense from the speaker (1) or the DAC (0) */
#define DBGCTRL     0x13                        /* bit 3: the DSP memory's clock, the PLL (1) or the oscillator */
#define DSPMADD     0x40
#define DSPMDAT     0x41
#define WDT         0x42                        /* bits 0..7: the DSP's watchdog count, not 0 while it runs */
#define EFRH        0x78                        /* eFuses: the voltage sense's gain, bits 0..9 */
#define EFRM2       0x79                        /* ... the current sense's, bits 0..9; the DAC's, bits 10..15 */
#define ST_DSPS     (1u << 12)                  /* SYSST: the DSP in trouble (its CRC, at the check) */
#define PWDN        (1u << 0)
#define AMPPD       (1u << 1)
#define DSPBY       (1u << 2)
#define HMUTE       (1u << 8)
#define ST_PLL      0x0011u                     /* PLL locked, clocks stable */
#define ST_RUN      0x0311u                     /* ... switching, boost finished */
#define ST_FAULT    0x480au                     /* under-voltage, boost over-current, over-current, over-temperature */

/* --- the amplifier's DSP (mainline aw88395_device.c): its memory through DSPMADD (the address) and DSPMDAT (the
 * word there, the address going up by one each time); the firmware at 0x8c00, the configuration at 0x9c80. --- */
#define DSP_FW_ADDR  0x8c00u
#define DSP_CFG_ADDR 0x9c80u
#define CFG_VCALB    (0x9cf7u - DSP_CFG_ADDR)
#define CFG_RE       (0x9d00u - DSP_CFG_ADDR)   /* 32 bits, low half first: ohms << 12 */
#define CFG_RA       (0x9d02u - DSP_CFG_ADDR)
#define CFG_CRC      (0x9f42u - DSP_CFG_ADDR)   /* crc32c of the words before it */
static uint16_t dsp_cfg[N(amp_dsp_cfg)];
static bool dsp_wanted, dsp_loaded, dsp_crc_ok;

/* Many words in one transfer each 64 words, as mainline's regmap_raw_write. */
static bool dsp_write_words(uint16_t at, const uint16_t *w, unsigned n) {
    for (unsigned k = 0; k < n; k += 64) {
        unsigned m = n - k < 64 ? n - k : 64;
        int ok = amp_write(DSPMADD, (uint16_t)(at + k)) && start_bus() && send_byte(AMP_ADDR << 1) && send_byte(DSPMDAT);
        for (unsigned i = 0; ok && i < m; i++) ok = send_byte(w[k + i] >> 8) && send_byte(w[k + i] & 0xff);
        stop_bus();
        if (!ok) { state[S_I2CERR]++; return false; }
    }
    uint16_t id;
    return amp_read(0x00, &id);                 /* as mainline after each DSP access */
}
static bool dsp_read(uint16_t at, uint16_t *v) {
    uint16_t id;
    return amp_write(DSPMADD, at) && amp_read(DSPMDAT, v) && amp_read(0x00, &id);
}

static uint32_t crc32c(const uint16_t *w, unsigned words) {
    uint32_t c = 0xffffffffu;
    for (unsigned i = 0; i < words * 2; i++) {
        c ^= (i & 1) ? w[i / 2] >> 8 : w[i / 2] & 0xff;
        for (unsigned b = 0; b < 8; b++) c = (c >> 1) ^ (0x82f63b78u & (0u - (c & 1)));
    }
    return c ^ 0xffffffffu;
}

static int16_t sext(uint32_t v, unsigned bits) {
    v &= (1u << bits) - 1;
    return (int16_t)((v & (1u << (bits - 1))) ? v - (1u << bits) : v);
}

/* The configuration as it goes to the chip: the voltage calibration made from the chip's eFuses (aw_dev_set_vcalb),
 * the speaker's calibrated resistance (AMP_CALI_RE), and the CRC over them both. */
static bool dsp_make_cfg(void) {
    uint16_t sel = 0, efrh = 0, efrm2 = 0;
    int32_t icalk, vcalk, vcalb;
    memcpy(dsp_cfg, amp_dsp_cfg, sizeof(dsp_cfg));
    if (!amp_read(I2SCFG3, &sel) || !amp_read(EFRH, &efrh) || !amp_read(EFRM2, &efrm2)) return false;
    icalk = 1000 + sext(efrm2, 10);
    if (sel & 1) {
        vcalk = 1000 + sext(efrh, 10);
        vcalb = 4096 * 16500 / 3667 * icalk / vcalk * dsp_cfg[CFG_VCALB];
    } else {
        vcalk = 1000 + 2 * sext(efrm2 >> 10, 6);
        vcalb = 4096 * 11790 / 3667 * icalk / vcalk * dsp_cfg[CFG_VCALB];
    }
    dsp_cfg[CFG_VCALB] = (uint16_t)(vcalb >> 12);
    if (AMP_CALI_RE > 4000 && AMP_CALI_RE < 15000) {
        uint32_t ra = ((uint32_t)dsp_cfg[CFG_RA] | (uint32_t)dsp_cfg[CFG_RA + 1] << 16) * 1000 >> 12;
        uint32_t re = (((uint32_t)AMP_CALI_RE + ra) << 12) / 1000;
        dsp_cfg[CFG_RE] = (uint16_t)re;
        dsp_cfg[CFG_RE + 1] = (uint16_t)(re >> 16);
    }
    uint32_t crc = crc32c(dsp_cfg, CFG_CRC);
    dsp_cfg[CFG_CRC] = (uint16_t)crc;
    dsp_cfg[CFG_CRC + 1] = (uint16_t)(crc >> 16);
    printf("f22audio: dsp: vcalb %#x (sense %s, eFuses %#x %#x), re %#x%04x, crc %#x\n", dsp_cfg[CFG_VCALB],
        (sel & 1) ? "speaker" : "dac", efrh, efrm2, dsp_cfg[CFG_RE + 1], dsp_cfg[CFG_RE], crc);
    return true;
}

/* With the DSP bypassed and its memory on the oscillator (aw88395_dev_fw_update). Powered up meanwhile (the amplifier
 * itself still down), as mainline is when it loads them: it writes the profile's SYSCTRL, power-down off. Powered down,
 * the chip holds the clock line low at the first access to the DSP's memory, and DSPMADD reads 0 (seen on the phone). */
static bool dsp_load(void) {
    uint16_t v = 0, w = 0;
    bool ok;
    if (!dsp_make_cfg()) return false;
    amp_bits(SYSCTRL, PWDN, 0);
    sleep_us(2000);
    amp_bits(DBGCTRL, 1u << 3, 0);
    ok = amp_write(DSPMADD, 0x5555) && amp_read(DSPMADD, &v) && v == 0x5555 &&
        amp_write(DSPMADD, 0xaaaa) && amp_read(DSPMADD, &w) && w == 0xaaaa;
    if (!ok) printf("f22audio: dsp: DSPMADD does not hold what is written (%#x, %#x; %u bus errors)\n", v, w,
        state[S_I2CERR]);
    ok = ok && dsp_write_words(DSP_FW_ADDR, amp_dsp_fw, N(amp_dsp_fw)) &&
        dsp_write_words(DSP_CFG_ADDR, dsp_cfg, N(dsp_cfg));
    amp_bits(DBGCTRL, 1u << 3, 1u << 3);
    amp_bits(SYSCTRL, PWDN, PWDN);
    return ok;
}

/* Ten firmware words, spread over it, read back (aw_dev_dsp_fw_check). */
static bool dsp_fw_check(void) {
    for (unsigned k = 0; k < 10; k++) {
        unsigned at = k * (N(amp_dsp_fw) / 10);
        uint16_t v = 0;
        if (!dsp_read((uint16_t)(DSP_FW_ADDR + at), &v) || v != amp_dsp_fw[at]) {
            printf("f22audio: dsp: firmware word %#x reads %#x, not %#x\n", DSP_FW_ADDR + at, v, amp_dsp_fw[at]);
            return false;
        }
    }
    return true;
}

/* Once the amplifier is on (aw88395_dev_start): the CRC checked once, then the DSP run and its watchdog seen. */
static bool dsp_run(void) {
    uint16_t st = 0, wdt = 0;
    unsigned i;
    amp_bits(SYSCTRL, DSPBY, DSPBY);
    if (!dsp_fw_check()) return false;
    if (!dsp_crc_ok) {
        amp_bits(HAGCCFG7, 1u << 15, 1u << 15);
        amp_bits(SYSCTRL, DSPBY, 0);
        sleep_us(5000);
        for (i = 0; i < 2 && amp_read(SYSST, &st) && (st & ST_DSPS); i++) sleep_us(1000);
        if (st & ST_DSPS) { printf("f22audio: dsp: CRC check failed, SYSST %#x\n", st); return false; }
        amp_bits(HAGCCFG7, 1u << 15, 0);
        dsp_crc_ok = true;
    }
    amp_bits(SYSCTRL, DSPBY, DSPBY);
    amp_bits(SYSCTRL, DSPBY, 0);
    sleep_us(1000);
    for (i = 0; i < 5 && amp_read(WDT, &wdt) && !(wdt & 0xff); i++) sleep_us(2000);
    if (!(wdt & 0xff)) { printf("f22audio: dsp: not running (WDT %#x)\n", wdt); return false; }
    amp_read(SYSST, &st);
    printf("f22audio: dsp: running (WDT %#x, SYSST %#x)\n", wdt, st);
    return true;
}

static void amp_log(const char *when) {
    static const uint8_t regs[] = {0x00, 0x01, 0x02, 0x04, 0x05, 0x06, 0x07, 0x0f, 0x13, 0x21, 0x22, 0x40, 0x42};
    printf("f22audio: amp %s:", when);
    for (unsigned i = 0; i < N(regs); i++) {
        uint16_t v = 0;
        if (amp_read(regs[i], &v)) printf(" %02x=%04x", regs[i], v);
        else printf(" %02x=NAK", regs[i]);
    }
    printf("\n");
}

/* f22_audio_dump=1: every register Android's driver lists, as its regmap dump shows them, at the start of each
 * stretch and before its end (to compare with Android's while it plays). */
static uint32_t dump_regs;
static void amp_dump(const char *when) {
    static const uint8_t regs[] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12,
        0x13, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x38, 0x39, 0x40, 0x41, 0x42,
        0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x60, 0x61,
        0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x6b, 0x6c, 0x6d, 0x6e, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75,
        0x76, 0x77, 0x78, 0x79, 0x7a, 0x7b,
    };
    if (!dump_regs) return;
    for (unsigned i = 0; i < N(regs); i += 12) {
        char line[200];
        int at = snprintf(line, sizeof(line), "f22audio: amp regs %s:", when);
        for (unsigned j = i; j < i + 12 && j < N(regs); j++) {
            uint16_t v = 0;
            at += snprintf(line + at, sizeof(line) - (size_t)at, amp_read(regs[j], &v) ? " %02x=%04x" : " %02x=NAK",
                regs[j], v);
        }
        printf("%s\n", line);
    }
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

/* Reset, the profile's registers with everything powered down, muted and the DSP bypassed, and the DSP's firmware
 * and configuration loaded (2 s over this bus: f22_audio=3 does it when it starts, not at the first sound). The DSP's
 * memory lasts through power-down, so once it is loaded later stretches start from here without a reset. */
static bool amp_prepare(void) {
    uint16_t id = 0, v = 0;
    if (dsp_loaded) return amp_set_volume(base_below + 90 * 8);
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
    if (dsp_wanted) {
        uint64_t t0 = mach_absolute_time(), ns = 0;
        dsp_loaded = dsp_load();
        absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
        printf("f22audio: dsp: %s in %llu ms\n", dsp_loaded ? "loaded" : "NOT loaded, bypassed", ns / 1000000);
        dsp_crc_ok = false;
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
    if (dsp_loaded && !dsp_run()) {
        amp_bits(SYSCTRL, DSPBY, DSPBY);
        dsp_loaded = false;                     /* reset and loaded again next time */
        state[S_FAULTS]++;
    }
    if (dsp_loaded) amp_bits(I2SCFG1, 1, 1);   /* the feedback (current and voltage) out to the SoC */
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
    amp_bits(I2SCFG1, 1, 0);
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
    if (!(rd(afe, 0x010) & 1u)) afe_clocks_on();  /* not again while VUL12 (redwood_f22mic.c) runs: the clock
                                                   * muxes' update slips the microphone's MTKAIF */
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
    if (!(rd(afe, 0x010) & (1u << 9))) wr(afe, 0x010, rd(afe, 0x010) & ~1u);  /* unless VUL12 records */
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
    amp_dump("playing");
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
    amp_dump("before stop");
    amp_stop();
    { uint16_t st = 0; if (amp_read(SYSST, &st)) state[S_SYSST] = st; }
    bus_give();
    afe_stop();
    printf("f22audio: stopped: %u frames played, %u underruns\n", played, state[S_UNDERRUNS]);
}

static void feeder_thread(__unused void *p, __unused wait_result_t w) {
    if (dsp_wanted) {                           /* the DSP loaded now, not at the first sound: it takes 2 s */
        bus_take();
        if (!quiesced) amp_prepare();
        bus_give();
    }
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
    sleep_us(1000000);
    tone_test();                                /* again: the DSP already loaded, or loaded again */
}

void redwood_f22_audio_quiesce(void) {
    quiesced = true;
    if (!afe) return;
    if (bus_held) {
        amp_write(SYSCTRL, (uint16_t)(PWDN | AMPPD | DSPBY | HMUTE));
        amp_bits(I2SCFG1, 1, 0);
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
    {
        uint32_t want = 1;
        PE_parse_boot_argn("f22_audio_dsp", &want, sizeof(want));
        dsp_wanted = AMP_DSP && want;
    }
    PE_parse_boot_argn("f22_audio_dump", &dump_regs, sizeof(dump_regs));
    state[S_LEVEL] = level;
    afe = ml_io_map(AFE_PA, 0x1000);
    sram = ml_io_map(SRAM_PA, RING_BYTES);
    gpio = ml_io_map(0x10005000, 0x1000);
    topck = ml_io_map(0x10000000, 0x1000);
    infra = ml_io_map(0x10001000, 0x1000);
    printf("f22audio: level %u, amp table %s (%u registers), %u/8 dB under the profile, DSP %s\n", level,
        AMP_TABLE ? "built in" : "MISSING", AMP_TABLE ? (unsigned)N(amp_music) : 0, base_below,
        dsp_wanted ? "on" : AMP_DSP ? "bypassed (f22_audio_dsp=0)" : "bypassed (no firmware in the table)");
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
