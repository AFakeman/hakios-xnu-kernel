/* SPDX-License-Identifier: APSL-2.0
 * F22 Pro microphone: what the phone's main microphone hears, for iOS (/dev/redwood-mic, as the reference's
 * redwood_mic.c gives it to RedwoodAudio.driver's device "Codec": 16-bit samples, one channel, 48 kHz).
 *
 * The path, as Android records (seen on the phone: tinyalsa's Capture_1 with the mixer's "ADC L/R Mux" on the
 * preamplifiers, "PGA L/R Mux" AIN0 and "UL1_CH1/2 ADDA_UL_CH1/2" on; the kernel's Audio_Debug_Setting and
 * Audio_Codec_Debug_Setting dumps; the pins' modes from mt_gpio):
 *   The microphone is at AIN0 of the MT6358 PMIC's audio codec, biased by MICBIAS0 (1.9 V). Both preamplifiers take
 *   AIN0 at 18 dB ("mic_gain 3"), each feeds its ADC, and the codec's uplink sends both channels to the SoC over
 *   MTKAIF (protocol 1) on GPIO140..143 (function 1: AUD_CLK_MISO, AUD_SYNC_MISO, AUD_DAT_MISO0/1). There the AFE's
 *   ADDA uplink (48 kHz, its 35 Hz high-pass IIR on) is joined to VUL12 (AFE_CONN21 bit 3, AFE_CONN22 bit 4), a
 *   memory interface that writes 16-bit stereo frames into a ring. Android puts the ring in the audio SRAM when it
 *   records alone and in DRAM when DL1 has the SRAM (seen: 0xff300000); here it is always DRAM, one 16 KiB page.
 * Register facts: the codec's sequence is the MT6358 vendor driver's (sound/soc/codecs/mt6358.c in MediaTek's kernel
 * for the MT6768; the same as mainline's for an ACC microphone: mt6358_amic_enable(), mt_adc_supply_event(),
 * capture_gpio_set(), mt6358_mtkaif_tx_enable()); the AFE's, mt6768-dai-adda.c's mtk_dai_adda_hw_params() and the
 * memif table of mt6768-afe-pcm.c (VUL12: AFE_DAC_CON0 bit 9 on, bits 20..23 the rate; AFE_VUL_D2_BASE/END/CUR
 * 0x350/0x358/0x35c). The values are what Android's registers held while it recorded. The codec's registers are the
 * PMIC's, reached through the PMIC wrapper (0x1000d000) as redwood_f22gpu.c reaches them.
 *
 * Seen on the phone: the room as Android hears it (RMS about 100 of 32768 with music playing), and iOS recording it
 * while the speaker plays. The AFE's clocks are set up only when the AFE is off (here and in redwood_f22audio.c):
 * set up again while the other runs, the update of the clock muxes slips MTKAIF and the samples come bit-shifted.
 *
 * f22_mic=1   read only: the codec's and the AFE's registers, the pins. "f22mic:" lines.
 * f22_mic=2   ... and 5 s heard 20 s after the drivers start, each second's peak and RMS in the log; then all down again.
 * f22_mic=3   /dev/redwood-mic for iOS: up while the audio server has it open, down when it closes it.
 * f22_mic_shift=N   the samples made N bits louder, saturating (default 0: as the ADC gives them).
 * f22_mic_sram=1    VUL12's ring in the audio SRAM where DL1's is (0x11221000), as Android has it when it records
 *                   alone: only while the speaker is quiet (a test).
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <stdarg.h>
#include <vm/vm_kern.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern bool redwood_f22_board(void);
extern void redwood_pwrap_lock(void);
extern void redwood_pwrap_unlock(void);
void redwood_f22_mic_init(void);
void redwood_f22_mic_quiesce(void);

#define N(a) (sizeof(a) / sizeof((a)[0]))
#define HW_BYTES  0x4000u                       /* VUL12's ring: 4096 stereo frames, 85 ms */
#define HW_FRAMES (HW_BYTES / 4)
#define TICK_US   5000u

static vm_offset_t afe, gpio, topck, infra, pwrap;
static vm_offset_t hw_ring;                     /* VUL12's ring, kernel address */
static uint64_t hw_phys;
static uint32_t level, shift, in_sram;
static uint32_t state[16];                      /* kern.redwood.f22.mic */
enum { S_LEVEL, S_UPS, S_FRAMES, S_PEAK, S_ERRORS, S_CUR, S_OPEN, S_SKIPPED, S_DRY };
static volatile bool quiesced, path_is_up;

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

/* What f22_mic=1 and 2 find and f22_mic=3 records, kept and said again every 15 s until the run ends: the USB log drops lines while the
 * system starts, and the console's tail (pstore) keeps only the last minutes. */
static char kept[48][120];
static unsigned kept_n;
static void say(const char *fmt, ...) __printflike(1, 2);
static void say(const char *fmt, ...) {
    va_list ap;
    char line[120];
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    printf("%s", line);
    if (kept_n < N(kept)) strlcpy(kept[kept_n++], line, sizeof(kept[0]));
}
static void say_again_forever(void) {
    for (unsigned round = 1; !quiesced; round++) {
        sleep_us(15000000);
        for (unsigned i = 0; i < kept_n && !quiesced; i++) printf("f22mic: (again %u) %s", round, kept[i] + 8);
    }
}

/* --- the PMIC, through the wrapper's WACS2 (redwood_f22gpu.c) --- */
static int pwrap_wait(uint32_t st) {
    for (unsigned i = 0; i < 200000; i++) if (((rd(pwrap, 0xc24) >> 16) & 7u) == st) return 1;
    return 0;
}
static bool pmic_read(uint32_t reg, uint16_t *v) {
    int ok = 0;
    redwood_pwrap_lock();
    if (pwrap_wait(0)) {
        wr(pwrap, 0xc20, (reg >> 1) << 16);
        if (pwrap_wait(6)) { *v = (uint16_t)rd(pwrap, 0xc24); wr(pwrap, 0xc28, 1); ok = 1; }
    }
    redwood_pwrap_unlock();
    if (!ok) state[S_ERRORS]++;
    return ok;
}
static bool pmic_write(uint32_t reg, uint16_t v) {
    int ok = 0;
    redwood_pwrap_lock();
    if (pwrap_wait(0)) { wr(pwrap, 0xc20, (1u << 31) | ((reg >> 1) << 16) | v); ok = pwrap_wait(0); }
    redwood_pwrap_unlock();
    if (!ok) state[S_ERRORS]++;
    return ok;
}
static bool pmic_bits(uint32_t reg, uint16_t mask, uint16_t v) {
    uint16_t old = 0;
    return pmic_read(reg, &old) && pmic_write(reg, (uint16_t)((old & ~mask) | (v & mask)));
}

/* the MT6358's (mt6358.h, registers.h) */
#define DCXO_CW14            0x07ac             /* bit 13: the 26 MHz clock to the audio codec */
#define GPIO_MODE3           0x00de             /* the codec's MTKAIF pads: 0x249, their audio functions */
#define GPIO_MODE3_SET       0x00e0
#define GPIO_MODE3_CLR       0x00e2
#define AUD_TOP_CKPDN_CON0   0x220c
#define AFE_UL_DL_CON0       0x2288
#define AFE_UL_SRC_CON0_H    0x228c
#define AFE_UL_SRC_CON0_L    0x228e
#define AUDIO_TOP_CON0       0x2292
#define CODEC_MTKAIF_CFG0    0x22b4
#define CODEC_AUD_PAD_TOP    0x22cc             /* bits 8..15: 0x31, the MTKAIF TX FIFO on */
#define AUDENC_ANA_CON0      0x2388             /* left: bit 0 preamplifier on, 6..7 its input, 8..10 its gain, */
#define AUDENC_ANA_CON1      0x238a             /*   12 the ADC up, 13..14 the ADC's input; right the same */
#define AUDENC_ANA_CON3      0x238e
#define AUDENC_ANA_CON6      0x2394             /* bit 0: CLKSQ (26 MHz) on; bit 1: its test input */
#define AUDENC_ANA_CON9      0x239a             /* MICBIAS0: 0x21 on at 1.9 V */
#define AUDDEC_ANA_CON13     0x2422             /* bit 4: the global bias powered down; bit 5: the ADC's CLKGEN */
#define AUDDEC_ANA_CON14     0x2424             /* 0x2500: LCLDO_ENC on, remote sense */

/* the SoC's AFE (mt6768-reg.h) */
#define AFE_DAC_CON0         0x010              /* bit 0 the AFE, bit 1 DL1, bit 9 VUL12, bits 20..23 VUL12's rate */
#define AFE_ADDA_UL_SRC_CON0 0x114
#define AFE_ADDA_TOP_CON0    0x120
#define AFE_ADDA_UL_DL_CON0  0x124
#define AFE_VUL_D2_BASE      0x350
#define AFE_VUL_D2_END       0x358
#define AFE_VUL_D2_CUR       0x35c
#define AFE_CONN21           0x470
#define AFE_CONN22           0x474
#define AFE_MTKAIF_CFG0      0xe00
#define AFE_MTKAIF_RX_CFG0   0xe20
#define AFE_MTKAIF_RX_CFG1   0xe24
#define AFE_MTKAIF_RX_CFG2   0xe28
#define AFE_AUD_PAD_TOP      0xe40

static const struct { uint32_t at; const char *name; } codec_look_regs[] = {
    {DCXO_CW14, "DCXO_CW14"}, {GPIO_MODE3, "GPIO_MODE3"}, {AUD_TOP_CKPDN_CON0, "AUD_TOP_CKPDN_CON0"},
    {AFE_UL_DL_CON0, "AFE_UL_DL_CON0"}, {AFE_UL_SRC_CON0_L, "AFE_UL_SRC_CON0_L"}, {AUDIO_TOP_CON0, "AUDIO_TOP_CON0"},
    {CODEC_MTKAIF_CFG0, "MTKAIF_CFG0"}, {CODEC_AUD_PAD_TOP, "AFE_AUD_PAD_TOP"}, {AUDENC_ANA_CON0, "AUDENC_ANA_CON0"},
    {AUDENC_ANA_CON1, "AUDENC_ANA_CON1"}, {AUDENC_ANA_CON3, "AUDENC_ANA_CON3"}, {AUDENC_ANA_CON6, "AUDENC_ANA_CON6"},
    {AUDENC_ANA_CON9, "AUDENC_ANA_CON9"}, {AUDDEC_ANA_CON13, "AUDDEC_ANA_CON13"},
    {AUDDEC_ANA_CON14, "AUDDEC_ANA_CON14"}, {0x2200, "AUD_TOP_ID"},
};

static void look(const char *when) {
    for (unsigned i = 0; i < N(codec_look_regs); i++) {           /* short lines: the USB log drops long ones */
        uint16_t v = 0;
        bool ok = pmic_read(codec_look_regs[i].at, &v);
        say("f22mic: %s: codec %s %#x%s\n", when, codec_look_regs[i].name, v, ok ? "" : " (no answer)");
    }
    say("f22mic: %s: afe top0 %#x dac0 %#x dac1 %#x ul_src %#x ul_dl %#x conn_24bit %#x %#x\n", when, rd(afe, 0x000),
        rd(afe, AFE_DAC_CON0), rd(afe, 0x014), rd(afe, AFE_ADDA_UL_SRC_CON0), rd(afe, AFE_ADDA_UL_DL_CON0), rd(afe, 0x06c),
        rd(afe, 0x994));
    say("f22mic: %s: afe vul12 %#x..%#x cur %#x conn21 %#x conn22 %#x\n", when, rd(afe, AFE_VUL_D2_BASE),
        rd(afe, AFE_VUL_D2_END), rd(afe, AFE_VUL_D2_CUR), rd(afe, AFE_CONN21), rd(afe, AFE_CONN22));
    say("f22mic: %s: afe ul mon %#x %#x mtkaif mon %#x %#x\n", when, rd(afe, 0x148), rd(afe, 0x14c), rd(afe, 0xe34),
        rd(afe, 0xe38));
    say("f22mic: %s: afe mtkaif cfg0 %#x rx %#x %#x %#x pad %#x pins 140-143 %#x\n", when, rd(afe, AFE_MTKAIF_CFG0),
        rd(afe, AFE_MTKAIF_RX_CFG0), rd(afe, AFE_MTKAIF_RX_CFG1), rd(afe, AFE_MTKAIF_RX_CFG2), rd(afe, AFE_AUD_PAD_TOP),
        (rd(gpio, 0x300 + (140 / 8) * 0x10) >> ((140 % 8) * 4)) & 0xffffu);
}

static void pins_mode(unsigned mode) {
    for (unsigned pin = 140; pin <= 143; pin++) {
        uint32_t at = 0x300 + (pin / 8) * 0x10, sh = (pin % 8) * 4;
        wr(gpio, at + 8, 15u << sh);
        wr(gpio, at + 4, (mode & 15u) << sh);
    }
}

static void afe_clocks_on(void) {                /* as redwood_f22audio.c */
    wr(infra, 0x8c, 1u << 25);
    wr(infra, 0xa8, 1u << 4);
    wr(topck, 0x78, 3u << 24);
    wr(topck, 0x88, 3u << 0);
    wr(topck, 0x84, 1u << 0);
    wr(topck, 0x004, 0xffffffffu);
    delay(10);
}

/* The codec's side, in the order Android's driver takes it (DAPM: the clocks and supplies, then the microphone). */
static bool codec_up(void) {
    bool ok = true;
    ok &= pmic_bits(DCXO_CW14, 1u << 13, 1u << 13);
    ok &= pmic_bits(AUDDEC_ANA_CON13, 1u << 4, 0);                 /* the global bias */
    ok &= pmic_bits(AUDENC_ANA_CON6, 1u << 1, 0);                  /* CLKSQ from the internal DCXO ... */
    ok &= pmic_bits(AUDENC_ANA_CON6, 1u << 0, 1u << 0);            /* ... on */
    ok &= pmic_bits(AUD_TOP_CKPDN_CON0, 0x0066, 0x0060);           /* the codec's clocks (Android: 0x60) */
    ok &= pmic_write(AUDIO_TOP_CON0, 0x0042);                      /* its ADC side's power-downs off */
    ok &= pmic_write(AFE_UL_DL_CON0, 0x0001);
    ok &= pmic_write(GPIO_MODE3_CLR, 0xffff);                      /* capture_gpio_set() */
    ok &= pmic_write(GPIO_MODE3_SET, 0x0249);
    ok &= pmic_bits(AUDDEC_ANA_CON13, 1u << 5, 1u << 5);           /* mt_adc_supply_event(): CLKGEN */
    ok &= pmic_write(AUDENC_ANA_CON3, 0x0000);                     /* the ADC's clock from it, 13 MHz */
    ok &= pmic_bits(AUDDEC_ANA_CON14, 0x2500, 0x0100);             /* LCLDO_ENC */
    ok &= pmic_bits(AUDDEC_ANA_CON14, 0x2500, 0x2500);
    ok &= pmic_bits(AUDENC_ANA_CON9, 0xff00, 0x0000);              /* mt6358_amic_enable(): MICBIAS0 at 1.9 V */
    ok &= pmic_bits(AUDENC_ANA_CON9, 0x00ff, 0x0021);
    for (uint32_t reg = AUDENC_ANA_CON0; reg <= AUDENC_ANA_CON1; reg += 2) {
        ok &= pmic_bits(reg, 0x0700, 3u << 8);                     /* the preamplifier's gain: 18 dB */
        ok &= pmic_bits(reg, 0xf8ff, 0x0000);
        ok &= pmic_bits(reg, 0x00c0, 1u << 6);                     /* its input: AIN0 */
        ok &= pmic_bits(reg, 0x0001, 0x0001);                      /* on */
        ok &= pmic_bits(reg, 0x6000, 2u << 13);                    /* the ADC's input: the preamplifier */
        ok &= pmic_bits(reg, 0x1000, 0x1000);                      /* the ADC up */
    }
    ok &= pmic_write(CODEC_MTKAIF_CFG0, 0x0000);                         /* mt6358_mtkaif_tx_enable(), protocol 1 */
    ok &= pmic_bits(CODEC_AUD_PAD_TOP, 0xff00, 0x3100);
    ok &= pmic_write(AFE_UL_SRC_CON0_H, 0x0000);
    ok &= pmic_write(AFE_UL_SRC_CON0_L, 0x0001);                   /* the uplink on */
    return ok;
}

static void codec_down(void) {                   /* mt6358_amic_disable() and the supplies, reversed */
    pmic_bits(AFE_UL_SRC_CON0_L, 0x0001, 0);
    pmic_bits(CODEC_AUD_PAD_TOP, 0xff00, 0x3000);
    for (uint32_t reg = AUDENC_ANA_CON0; reg <= AUDENC_ANA_CON1; reg += 2) {
        pmic_bits(reg, 0xf000, 0);
        pmic_bits(reg, 0xfffb, 0);
    }
    pmic_bits(AUDENC_ANA_CON9, 0x00ff, 0);
    pmic_bits(AUDDEC_ANA_CON14, 0x2500, 0x0100);
    pmic_bits(AUDDEC_ANA_CON14, 0x2500, 0);
    pmic_write(AUDENC_ANA_CON3, 0);
    pmic_bits(AUDDEC_ANA_CON13, 1u << 5, 0);
    pmic_write(GPIO_MODE3_CLR, 0xffff);                            /* capture_gpio_reset() */
    pmic_write(AFE_UL_DL_CON0, 0);
    pmic_write(AUDIO_TOP_CON0, 0x00ef);
    pmic_bits(AUD_TOP_CKPDN_CON0, 0x0066, 0x0066);
    pmic_bits(AUDENC_ANA_CON6, 1u << 0, 0);
    pmic_bits(AUDDEC_ANA_CON13, 1u << 4, 1u << 4);
    pmic_bits(DCXO_CW14, 1u << 13, 0);
}

/* The AFE's side (mtk_dai_adda_hw_params(), set_mtkaif_rx(), the ADDA supplies, VUL12). */
static void afe_up(void) {
    if (!(rd(afe, 0x010) & 1u)) afe_clocks_on();  /* not again while DL1 (redwood_f22audio.c) runs: the clock
                                                   * muxes' update slips the microphone's MTKAIF */
    for (uint32_t o = 0; o < HW_BYTES; o += 4) *(volatile uint32_t *)(hw_ring + o) = 0;
    if (!in_sram)
        for (uint32_t o = 0; o < HW_BYTES; o += 64) __asm__ volatile("dc civac, %0" :: "r"(hw_ring + o) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    wr(afe, 0x000, 0xa0fd4038);                 /* AUDIO_TOP_CON0, as for the speaker */
    wr(afe, 0x00c, 0x60000004);
    wr(afe, 0x0cc, 0x01ff0000);                 /* AFE_MEMIF_MSB */
    wr(afe, 0x3d0, 0x33333333);
    wr(afe, 0x3d4, 0x11111115);
    wr(afe, 0x3d8, 0x0000bfff);
    wr(afe, 0x3fc, 0x7fff0000);
    pins_mode(1);
    wr(afe, AFE_ADDA_UL_DL_CON0, rd(afe, AFE_ADDA_UL_DL_CON0) | 1u);      /* "ADDA Enable" */
    wr(afe, AFE_AUD_PAD_TOP, 0x31);
    wr(afe, AFE_MTKAIF_CFG0, 0);
    wr(afe, AFE_MTKAIF_RX_CFG0, 0x730);
    wr(afe, AFE_MTKAIF_RX_CFG1, 0x34330);
    wr(afe, AFE_MTKAIF_RX_CFG2, 0x30);
    wr(afe, AFE_ADDA_TOP_CON0, rd(afe, AFE_ADDA_TOP_CON0) & ~1u);         /* the internal ADC */
    wr(afe, 0x290, 0x00000000);                 /* AFE_ADDA_IIR_COEF_02_01 .. 10_09: 35 Hz at 48 kHz */
    wr(afe, 0x294, 0x00003fb8);
    wr(afe, 0x298, 0x3fb80000);
    wr(afe, 0x29c, 0x3fb80000);
    wr(afe, 0x2a0, 0x0000c048);
    wr(afe, AFE_ADDA_UL_SRC_CON0, (3u << 17) | (1u << 10));             /* 48 kHz, the IIR on */
    wr(afe, AFE_MTKAIF_RX_CFG0, rd(afe, AFE_MTKAIF_RX_CFG0) & ~1u);      /* an analog microphone */
    wr(afe, AFE_ADDA_UL_SRC_CON0, rd(afe, AFE_ADDA_UL_SRC_CON0) | 1u);   /* "ADDA Capture Enable" */
    wr(afe, AFE_VUL_D2_BASE, (uint32_t)hw_phys);
    wr(afe, AFE_VUL_D2_END, (uint32_t)(hw_phys + HW_BYTES - 1));
    wr(afe, AFE_CONN21, rd(afe, AFE_CONN21) | (1u << 3));                /* VUL12's left from ADDA_UL_CH1 */
    wr(afe, AFE_CONN22, rd(afe, AFE_CONN22) | (1u << 4));                /* its right from ADDA_UL_CH2 */
    wr(afe, AFE_DAC_CON0, (rd(afe, AFE_DAC_CON0) & ~(0xfu << 20) & ~(1u << 10)) | (0xau << 20));
    wr(afe, AFE_DAC_CON0, rd(afe, AFE_DAC_CON0) | (1u << 9) | 1u);       /* VUL12 on, the AFE on */
}

static void afe_down(void) {
    wr(afe, AFE_DAC_CON0, rd(afe, AFE_DAC_CON0) & ~(1u << 9));
    if (!(rd(afe, AFE_DAC_CON0) & 2u)) wr(afe, AFE_DAC_CON0, rd(afe, AFE_DAC_CON0) & ~1u);  /* unless DL1 plays */
    wr(afe, AFE_CONN21, rd(afe, AFE_CONN21) & ~(1u << 3));
    wr(afe, AFE_CONN22, rd(afe, AFE_CONN22) & ~(1u << 4));
    delay(125);                                  /* "1/fs (8 kHz at the least) before the AFE is off" */
    wr(afe, AFE_ADDA_UL_SRC_CON0, rd(afe, AFE_ADDA_UL_SRC_CON0) & ~1u);
    wr(afe, AFE_ADDA_UL_DL_CON0, rd(afe, AFE_ADDA_UL_DL_CON0) & ~1u);
    pins_mode(0);
}

static bool path_up(void) {
    bool ok = codec_up();
    afe_up();
    path_is_up = true;
    state[S_UPS]++;
    return ok;
}
static void path_down(void) {
    if (!path_is_up) return;
    afe_down();
    codec_down();
    path_is_up = false;
}

/* --- frames from VUL12's ring: the left channel, made louder by `shift` --- */
static uint32_t hw_pos(void) {
    uint32_t cur = rd(afe, AFE_VUL_D2_CUR);
    state[S_CUR] = cur;
    if (cur < hw_phys || cur >= hw_phys + HW_BYTES) return 0;
    return (uint32_t)(cur - hw_phys) / 4;
}
static int16_t louder(int32_t s) {
    s *= 1 << shift;
    return (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
}
/* What came between *at and the hardware's position, given to `put` a piece at a time. */
static uint32_t take(uint32_t *at, void (*put)(const int16_t *, uint32_t)) {
    uint32_t now = hw_pos(), n = (now + HW_FRAMES - *at) % HW_FRAMES, done = 0;
    int16_t buf[256];
    while (done < n) {
        uint32_t m = n - done < N(buf) ? n - done : (uint32_t)N(buf);
        for (uint32_t i = 0; i < m; i++) {
            vm_offset_t a = hw_ring + ((*at + i) % HW_FRAMES) * 4;
            if (!in_sram && ((a & 63) == 0 || i == 0)) __asm__ volatile("dc ivac, %0" :: "r"(a & ~(vm_offset_t)63) : "memory");
        }
        __asm__ volatile("dsb sy" ::: "memory");
        for (uint32_t i = 0; i < m; i++) {
            int16_t s = *(volatile int16_t *)(hw_ring + ((*at + i) % HW_FRAMES) * 4);
            int32_t a = s < 0 ? -s : s;
            if ((uint32_t)a > state[S_PEAK]) state[S_PEAK] = (uint32_t)a;
            buf[i] = louder(s);
        }
        put(buf, m);
        *at = (*at + m) % HW_FRAMES;
        done += m;
    }
    state[S_FRAMES] += n;
    return n;
}

/* --- f22_mic=2: five seconds at boot, each second's level --- */
static uint32_t sec_n, sec_peak;
static uint64_t sec_sq;
static int64_t sec_sum;
static void measure(const int16_t *s, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        int32_t a = s[i] < 0 ? -s[i] : s[i];
        if ((uint32_t)a > sec_peak) sec_peak = (uint32_t)a;
        sec_sq += (uint64_t)((int64_t)s[i] * s[i]);
        sec_sum += s[i];
        if (++sec_n == 48000) {
            uint64_t ms = sec_sq / sec_n, r = 0;
            while ((r + 1) * (r + 1) <= ms) r++;
            say("f22mic: a second: peak %u, rms %llu, mean %lld (of 32768)\n", sec_peak, r, sec_sum / (int64_t)sec_n);
            sec_n = sec_peak = 0;
            sec_sq = 0;
            sec_sum = 0;
        }
    }
}
static void listen_test(void) {
    uint32_t at = 0;
    uint64_t t0 = mach_absolute_time(), ns = 0;
    look("before");
    bool ok = path_up();
    say("f22mic: the path up (codec writes %s, %u wrapper errors)\n", ok ? "ok" : "FAILED", state[S_ERRORS]);
    sleep_us(20000);
    look("listening");
    at = hw_pos();
    while (ns < 5ull * NSEC_PER_SEC && !quiesced) {
        sleep_us(TICK_US);
        take(&at, measure);
        absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    }
    say("f22mic: %u frames in 5 s (want ~240000), peak %u\n", state[S_FRAMES], state[S_PEAK]);
    path_down();
    look("after");
}

/* --- f22_mic=3: /dev/redwood-mic, read as redwood_mic.c's is --- */
#define RING_FRAMES 16384                       /* 341 ms; a power of two */
#define RING_KEEP   1920                        /* 40 ms: how far behind a reader is kept */
#define RING_MOST   4800                        /* 100 ms: more than this waiting, and the oldest is skipped */
static int16_t *ring;
static volatile uint64_t ring_written;
static uint64_t ring_read;
static bool ring_primed;
static volatile uint32_t ios_wants;

static void ring_put(const int16_t *s, uint32_t n) {
    uint64_t at = ring_written;
    for (uint32_t i = 0; i < n; i++) ring[(at + i) % RING_FRAMES] = s[i];
    __atomic_store_n(&ring_written, at + n, __ATOMIC_RELEASE);
}

static int mic_dev_read(__unused dev_t dev, struct uio *uio, __unused int ioflag) {
    uint64_t written = __atomic_load_n(&ring_written, __ATOMIC_ACQUIRE), avail, want;
    int error = 0;
    if (ring == NULL || uio_resid(uio) < 2) return 0;
    want = (uint64_t)uio_resid(uio) / 2;
    avail = written - ring_read;
    if (avail > RING_MOST) {
        state[S_SKIPPED] += (uint32_t)(avail - RING_KEEP);
        ring_read = written - RING_KEEP;
        avail = RING_KEEP;
    }
    if (!ring_primed) {
        if (avail < RING_KEEP) return 0;
        ring_primed = true;
    }
    if (avail < want) { state[S_DRY]++; ring_primed = false; }
    while (want > 0 && avail > 0 && error == 0) {
        uint64_t at = ring_read % RING_FRAMES, n = want < avail ? want : avail;
        n = n < RING_FRAMES - at ? n : RING_FRAMES - at;
        error = uiomove((caddr_t)&ring[at], (int)(n * 2), uio);
        ring_read += n;
        want -= n;
        avail -= n;
    }
    return error;
}
static int mic_dev_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p) {
    ios_wants = 1;
    thread_wakeup((event_t)&ios_wants);
    return 0;
}
static int mic_dev_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p) {
    ios_wants = 0;
    return 0;
}
static const struct cdevsw mic_cdevsw = {
    .d_open = mic_dev_open, .d_close = mic_dev_close, .d_read = mic_dev_read, .d_write = eno_rdwrt,
    .d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
    .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void ios_put(const int16_t *s, uint32_t n) {   /* each second's level said, as f22_mic=2 says it */
    measure(s, n);
    ring_put(s, n);
}

static void for_ios(void) {
    int major = cdevsw_add(-1, &mic_cdevsw);
    ring = kalloc_data(RING_FRAMES * sizeof(int16_t), Z_WAITOK | Z_ZERO);
    if (ring == NULL || major < 0 ||
        devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "redwood-mic") == NULL) {
        printf("f22mic: /dev/redwood-mic cannot be made\n");
        return;
    }
    say("f22mic: /dev/redwood-mic made: the microphone listens while iOS records\n");
    uint64_t said = mach_absolute_time(), every;
    unsigned round = 0;
    nanoseconds_to_absolutetime(15ull * NSEC_PER_SEC, &every);
    while (!quiesced) {
        uint32_t at;
        uint64_t t0, ns = 0;
        if (!ios_wants) {
            if (mach_absolute_time() - said > every) {      /* the kept lines again, as f22_mic=1 and 2 say them */
                round++;
                for (unsigned i = 0; i < kept_n; i++) printf("f22mic: (again %u) %s", round, kept[i] + 8);
                said = mach_absolute_time();
            }
            assert_wait_timeout((event_t)&ios_wants, THREAD_UNINT, 100, NSEC_PER_MSEC);
            thread_block(THREAD_CONTINUE_NULL);
            continue;
        }
        state[S_OPEN]++;
        state[S_FRAMES] = state[S_PEAK] = state[S_SKIPPED] = state[S_DRY] = 0;
        sec_n = sec_peak = 0;
        sec_sq = 0;
        sec_sum = 0;
        ring_primed = false;
        ring_read = __atomic_load_n(&ring_written, __ATOMIC_ACQUIRE);
        t0 = mach_absolute_time();
        bool ok = path_up();
        say("f22mic: iOS records (%u): the path up (codec writes %s)\n", state[S_OPEN], ok ? "ok" : "FAILED");
        sleep_us(50000);                        /* the codec's start, near full scale (Android's too), left out */
        at = hw_pos();
        while (ios_wants && !quiesced) {
            sleep_us(TICK_US);
            take(&at, ios_put);
        }
        path_down();
        absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
        say("f22mic: iOS stopped after %llu ms: %u frames, peak %u, %u skipped, %u reads short\n", ns / 1000000,
            state[S_FRAMES], state[S_PEAK], state[S_SKIPPED], state[S_DRY]);
    }
}

static void mic_thread(__unused void *p, __unused wait_result_t w) {
    if (level == 1) { look("at boot"); say_again_forever(); return; }
    if (level == 2) { sleep_us(20000000); listen_test(); say_again_forever(); return; }
    for_ios();
}

void redwood_f22_mic_quiesce(void) {
    quiesced = true;
    if (afe && path_is_up) afe_down();          /* the codec is left (its writes go through the wrapper's lock) */
}

static int f22_mic_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    return SYSCTL_OUT(req, state, sizeof(state));
}
SYSCTL_DECL(_kern_redwood_f22);
SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, mic, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, f22_mic_sysctl,
    "S", "F22 Pro microphone state, f22_mic=N");

void redwood_f22_mic_init(void) {
    thread_t thread;
    vm_offset_t page = 0;
    if (!PE_parse_boot_argn("f22_mic", &level, sizeof(level)) || level < 1 || level > 3 || !redwood_f22_board()) return;
    PE_parse_boot_argn("f22_mic_shift", &shift, sizeof(shift));
    if (shift > 8) shift = 8;
    state[S_LEVEL] = level;
    afe = ml_io_map(0x11220000, 0x1000);
    gpio = ml_io_map(0x10005000, 0x1000);
    topck = ml_io_map(0x10000000, 0x1000);
    infra = ml_io_map(0x10001000, 0x1000);
    pwrap = ml_io_map(0x1000d000, 0x1000);
    PE_parse_boot_argn("f22_mic_sram", &in_sram, sizeof(in_sram));
    if (in_sram) {
        hw_ring = ml_io_map(0x11221000, HW_BYTES);
        hw_phys = 0x11221000;
    } else if (kmem_alloc_contig(kernel_map, &page, HW_BYTES, PAGE_MASK, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
        VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
        printf("f22mic: no memory for VUL12's ring\n");
        return;
    } else {
        hw_ring = page;
        hw_phys = kvtophys(page);
    }
    printf("f22mic: level %u, VUL12's ring at %#llx, %u bits louder\n", level, hw_phys, shift);
    if (kernel_thread_start(mic_thread, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
